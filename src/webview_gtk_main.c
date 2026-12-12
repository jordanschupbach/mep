// mep-webview: the web page behind a :Browser pane on Linux -- WebKitGTK
// (the system's WebKit, as GTK 4 ships it) in a window of its own, which
// mep's X11 embed backend takes into the pane (gui_embed_webview_x11.c).
//
// A program of its own rather than a WebKitGTK view inside mep's process,
// for the reasons gui_embed_webview_x11.c's header gives: GTK's own GL
// renderer and main loop would have to share a thread with mep's GLX
// drawing, and whatever WebKit needs of its environment (software GL,
// say) must never be mep's. In return the window is a top-level one, and
// mep adopts it the way it adopts any program's (gui_embed_x11.c):
// reparented into the pane, clipped to it, focused by a click or `i`,
// let go with Ctrl-\ -- a passive grab mep holds, so this program never
// sees that key.
//
// mep talks to it over its standard streams, a line each way:
//
//   stdin  (from mep)   load <target>      a URL, path, host or search, as the
//                                          address bar takes them (url_for)
//                       back | forward | reload
//                       address            the keyboard into the address bar
//                       theme <k=v ...>    mep's colours (apply_theme)
//                       close              quit
//   stdout (to mep)     url <url>          the page has moved on
//                       title <title>      its title (the host, if it has none)
//
// The window: a bar across the top (back, forward, reload/stop, the
// address) over the web view. The theme (web_theme_script.h, run in a
// script world of its own in every page) recolours the page the way
// mep's other rendered documents are; the bar is styled with the same
// colours through a GtkCssProvider.

#include <glib-unix.h>
#include <gtk/gtk.h>
#include <webkit/webkit.h>

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <unistd.h>

#include "base/fs.h"
#include "base/str.h"
#include "web_theme_script.h"

#define THEME_WORLD "mep-theme"

static StrView trim(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && strchr(" \t\r\n", s.ptr[b]) && s.ptr[b]) ++b;
    while (e > b && strchr(" \t\r\n", s.ptr[e - 1]) && s.ptr[e - 1]) --e;
    return sv_make(s.ptr ? s.ptr + b : "", e - b);
}

static Str lower(StrView s) {
    Str out = str_from(s);
    for (size_t k = 0; k < out.len; k++) out.ptr[k] = (char)tolower((unsigned char)out.ptr[k]);
    return out;
}

static bool is_all_digits(StrView s) {
    if (s.len == 0) return false;
    for (size_t k = 0; k < s.len; k++)
        if (!isdigit((unsigned char)s.ptr[k])) return false;
    return true;
}

static StrView sv_or_empty(const char *s) { return sv_from_cstr(s ? s : ""); }

// A line to mep. (Nothing mep is sent may hold a line break.)
static void emit(const char *kind, StrView value) {
    Str v = STR_INIT;
    for (size_t k = 0; k < value.len; k++)
        if (value.ptr[k] != '\n' && value.ptr[k] != '\r') str_push(&v, value.ptr[k]);
    printf("%s %s\n", kind, str_cstr(&v));
    fflush(stdout);
    str_free(&v);
}

static void file_uri(const char *path, Str *out) {
    gchar *uri = g_filename_to_uri(path, NULL, NULL);
    if (uri && *uri) {
        str_set(out, sv_from_cstr(uri));
    } else {
        str_set(out, SV_LIT("file://"));
        str_append_cstr(out, path);
    }
    g_free(uri);
}

static bool sv_starts_with_cstr(StrView s, const char *prefix) { return sv_starts_with(s, sv_from_cstr(prefix)); }

// What the address bar (and `load`) makes of what was typed -- the same
// reading as gui_embed_webkit_macos.mm's UrlFor. Into `*out` (replaced).
static void url_for(StrView typed, Str *out) {
    Str t = str_from(trim(typed));
    if (t.len == 0) {
        str_set(out, SV_LIT("about:blank"));
        str_free(&t);
        return;
    }
    if (t.ptr[0] == '~') {
        const char *home = getenv("HOME");
        if (home) {
            Str h = str_from_cstr(home);
            str_append(&h, sv_tail(str_view(&t), 1));
            str_free(&t);
            t = h;
        }
    }
    const char first = t.len ? t.ptr[0] : '\0';
    if (first == '/') {
        file_uri(str_cstr(&t), out);
        str_free(&t);
        return;
    }
    Str low = lower(str_view(&t));
    const StrView l = str_view(&low);
    // A scheme of its own: as it is.
    if (sv_find(l, SV_LIT("://"), 0) != SV_NPOS || sv_starts_with_cstr(l, "about:") || sv_starts_with_cstr(l, "data:") ||
        sv_starts_with_cstr(l, "file:") || sv_starts_with_cstr(l, "javascript:")) {
        str_set(out, str_view(&t));
        str_free(&low);
        str_free(&t);
        return;
    }
    const bool has_space = sv_find_any(str_view(&t), " \t", 0) != SV_NPOS;
    if (!has_space) {
        // ":8000/app" and "localhost:8000": a server on this machine.
        if (first == ':') {
            str_set(out, SV_LIT("http://localhost"));
            str_append(out, str_view(&t));
            str_free(&low);
            str_free(&t);
            return;
        }
        const StrView host = sv_sub(l, 0, sv_find_any(l, "/?#", 0));
        const size_t colon = sv_find_char(host, ':', 0);
        const StrView name = sv_sub(host, 0, colon);
        const StrView port = colon == SV_NPOS ? sv_make("", 0) : sv_tail(host, colon + 1);
        if (sv_eq(name, SV_LIT("localhost")) || sv_starts_with_cstr(name, "127.") || sv_eq(name, SV_LIT("0.0.0.0"))) {
            str_set(out, SV_LIT("http://"));
            str_append(out, str_view(&t));
            str_free(&low);
            str_free(&t);
            return;
        }
        // A file under the working directory ("index.html" is one before
        // it is a host name).
        if (fs_exists(str_cstr(&t))) {
            Str abs = STR_INIT;
            if (path_is_absolute(str_view(&t))) {
                abs = str_from(str_view(&t));
            } else {
                Str cwd = STR_INIT;
                fs_cwd(&cwd);
                abs = path_join(str_view(&cwd), str_view(&t));
                str_free(&cwd);
            }
            file_uri(str_cstr(&abs), out);
            str_free(&abs);
            str_free(&low);
            str_free(&t);
            return;
        }
        // "example.com", "news.ycombinator.com/item?id=1": a host name.
        const size_t dot = sv_rfind_char(name, '.');
        if (dot != SV_NPOS && dot > 0 && dot + 2 <= name.len && (port.len == 0 || is_all_digits(port))) {
            str_set(out, SV_LIT("https://"));
            str_append(out, str_view(&t));
            str_free(&low);
            str_free(&t);
            return;
        }
    }
    // Anything else is a search.
    gchar *q = g_uri_escape_string(str_cstr(&t), NULL, FALSE);
    str_set(out, SV_LIT("https://duckduckgo.com/?q="));
    str_append(out, sv_or_empty(q));
    g_free(q);
    str_free(&low);
    str_free(&t);
}

// mep's theme, as the `theme` line carries it: "#rrggbb" strings and flags.
typedef struct Theme {
    bool recolor, dark;
    char bg[8], fg[8], dim[8], selection[8], border[8], bar[8];
    char red[8], green[8], yellow[8], blue[8], purple[8], cyan[8], orange[8];
} Theme;

static const Theme kDefaultTheme = {true,      false,     "#ffffff", "#000000", "#888888", "#b4d5fe", "#cccccc", "#eeeeee",
                                    "#cc0000", "#008800", "#aa8800", "#0044cc", "#8800aa", "#008888", "#cc6600"};

static bool is_color(StrView v) {
    if (v.len != 7 || v.ptr[0] != '#') return false;
    for (size_t k = 1; k < 7; k++)
        if (!isxdigit((unsigned char)v.ptr[k])) return false;
    return true;
}

static void parse_theme(StrView line, Theme *t) {
    size_t k = 0;
    while (k < line.len) {
        while (k < line.len && (line.ptr[k] == ' ' || line.ptr[k] == '\t')) ++k;
        const size_t start = k;
        while (k < line.len && line.ptr[k] != ' ' && line.ptr[k] != '\t') ++k;
        const StrView f = sv_make(line.ptr + start, k - start);
        if (f.len == 0) continue;
        const size_t eq = sv_find_char(f, '=', 0);
        if (eq == SV_NPOS) continue;
        const StrView key = sv_sub(f, 0, eq), v = sv_tail(f, eq + 1);
        if (sv_eq(key, SV_LIT("recolor"))) {
            t->recolor = sv_eq(v, SV_LIT("1"));
            continue;
        }
        if (sv_eq(key, SV_LIT("dark"))) {
            t->dark = sv_eq(v, SV_LIT("1"));
            continue;
        }
        if (!is_color(v)) continue;
        static const char *const kNames[] = {"bg",  "fg",    "dim",    "selection", "border", "bar",  "red",
                                             "green", "yellow", "blue", "purple",    "cyan",   "orange"};
        char *const slots[] = {t->bg,  t->fg,     t->dim,  t->selection, t->border, t->bar,   t->red,
                               t->green, t->yellow, t->blue, t->purple,    t->cyan,   t->orange};
        for (size_t n = 0; n < sizeof kNames / sizeof kNames[0]; n++)
            if (sv_eq(key, sv_from_cstr(kNames[n]))) {
                memcpy(slots[n], v.ptr, 7);
                slots[n][7] = '\0';
                break;
            }
    }
}

// web_theme_script.h's MEP_THEME, appended to `out`.
static void theme_json(const Theme *t, Str *out) {
    str_appendf(out,
                "{\"recolor\":%s,\"dark\":%s,\"bg\":\"%s\",\"fg\":\"%s\",\"dim\":\"%s\",\"selection\":\"%s\",\"border\":\"%s\","
                "\"pal\":{\"red\":\"%s\",\"green\":\"%s\",\"yellow\":\"%s\",\"blue\":\"%s\",\"purple\":\"%s\",\"cyan\":\"%s\","
                "\"orange\":\"%s\"}}",
                t->recolor ? "true" : "false", t->dark ? "true" : "false", t->bg, t->fg, t->dim, t->selection, t->border, t->red,
                t->green, t->yellow, t->blue, t->purple, t->cyan, t->orange);
}

static void html_escape(StrView s, Str *out) {
    for (size_t k = 0; k < s.len; k++) {
        if (s.ptr[k] == '<') str_append_cstr(out, "&lt;");
        else if (s.ptr[k] == '&') str_append_cstr(out, "&amp;");
        else str_push(out, s.ptr[k]);
    }
}

typedef struct App {
    GtkWindow *window;
    GtkWidget *bar;
    GtkWidget *back, *forward, *reload;
    GtkWidget *address;
    WebKitWebView *web;
    GtkCssProvider *css;
    GMainLoop *loop;
    Str stdin_buf;
    bool system_prefers_dark;  // GTK's own setting, before any theme
    bool address_pending;      // `address` before the window showed
    bool quitting;
    Str last_url_sent, last_title_sent;
} App;

// True while the address bar is being typed into.
static bool app_editing(const App *app) {
    GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(app->window));
    return focus && (focus == app->address || gtk_widget_is_ancestor(focus, app->address));
}

static StrView app_uri(const App *app) { return sv_or_empty(webkit_web_view_get_uri(app->web)); }

static void app_update_buttons(App *app) {
    gtk_widget_set_sensitive(app->back, webkit_web_view_can_go_back(app->web));
    gtk_widget_set_sensitive(app->forward, webkit_web_view_can_go_forward(app->web));
    const bool loading = webkit_web_view_is_loading(app->web);
    gtk_button_set_label(GTK_BUTTON(app->reload), loading ? "\xe2\x9c\x95" : "\xe2\x86\xbb");  // ✕ / ↻
    gtk_widget_set_tooltip_text(app->reload, loading ? "Stop" : "Reload (Ctrl-R)");
}

static void app_title_changed(App *app) {
    Str t = str_from(trim(sv_or_empty(webkit_web_view_get_title(app->web))));
    if (t.len == 0) {
        Str uri = str_from(app_uri(app));
        GUri *u = g_uri_parse(str_cstr(&uri), G_URI_FLAGS_NONE, NULL);
        str_free(&uri);
        if (u) {
            str_set(&t, sv_or_empty(g_uri_get_host(u)));
            g_uri_unref(u);
        }
    }
    if (t.len == 0 && app->last_title_sent.len > 0 && webkit_web_view_is_loading(app->web)) {
        str_free(&t);
        return;
    }
    if (!sv_eq(str_view(&t), str_view(&app->last_title_sent))) {
        str_set(&app->last_title_sent, str_view(&t));
        gtk_window_set_title(app->window, t.len == 0 ? "Browser" : str_cstr(&t));
        emit("title", str_view(&t));
    }
    str_free(&t);
}

// The page has moved on (a link, a redirect, history, pushState): the
// address bar shows where it is now, unless the user is typing in it.
static void app_navigation_changed(App *app) {
    Str uri = str_from(app_uri(app));
    if (!app_editing(app) && !sv_eq(sv_or_empty(gtk_editable_get_text(GTK_EDITABLE(app->address))), str_view(&uri)))
        gtk_editable_set_text(GTK_EDITABLE(app->address), str_cstr(&uri));
    app_update_buttons(app);
    if (uri.len > 0 && !sv_eq(str_view(&uri), str_view(&app->last_url_sent))) {
        str_set(&app->last_url_sent, str_view(&uri));
        emit("url", str_view(&uri));
    }
    str_free(&uri);
    app_title_changed(app);
}

static void app_load(App *app, StrView target) {
    Str uri = STR_INIT;
    url_for(target, &uri);
    webkit_web_view_load_uri(app->web, str_cstr(&uri));
    gtk_editable_set_text(GTK_EDITABLE(app->address), str_cstr(&uri));
    app_update_buttons(app);
    str_free(&uri);
}

static void app_back(App *app) {
    if (webkit_web_view_can_go_back(app->web)) webkit_web_view_go_back(app->web);
}
static void app_forward(App *app) {
    if (webkit_web_view_can_go_forward(app->web)) webkit_web_view_go_forward(app->web);
}
// Loads the page again, or stops it while it is still loading.
static void app_reload_or_stop(App *app) {
    if (webkit_web_view_is_loading(app->web)) webkit_web_view_stop_loading(app->web);
    else if (webkit_web_view_get_uri(app->web)) webkit_web_view_reload(app->web);
    app_update_buttons(app);
}

// The keyboard into the address bar, its text selected.
static void app_edit_address(App *app) {
    if (!gtk_widget_get_mapped(app->address)) {
        app->address_pending = true;
        return;
    }
    gtk_widget_grab_focus(app->address);
    gtk_editable_select_region(GTK_EDITABLE(app->address), 0, -1);
}

static void app_focus_page(App *app) { gtk_widget_grab_focus(GTK_WIDGET(app->web)); }

static void app_address_entered(App *app) {
    Str typed = str_from(sv_or_empty(gtk_editable_get_text(GTK_EDITABLE(app->address))));
    if (trim(str_view(&typed)).len > 0) {
        app_load(app, str_view(&typed));
        app_focus_page(app);
    }
    str_free(&typed);
}

// Escape in the address bar: back to what the page is, and into it.
static void app_address_cancelled(App *app) {
    Str uri = str_from(app_uri(app));
    gtk_editable_set_text(GTK_EDITABLE(app->address), str_cstr(&uri));
    str_free(&uri);
    app_focus_page(app);
}

static void app_zoom(App *app, double factor) {
    double z = 1.0;
    if (factor > 0) {
        z = webkit_web_view_get_zoom_level(app->web) * factor;
        if (z < 0.25) z = 0.25;
        if (z > 5.0) z = 5.0;
    }
    webkit_web_view_set_zoom_level(app->web, z);
}

static void app_apply_theme(App *app, const Theme *t) {
    // The bar and the address field: always mep's colours. (GTK's
    // entry is `entry > text > placeholder|selection`.)
    Str css = STR_INIT;
    str_appendf(&css, "window, #mep-page { background-color: %s; }\n", t->bar);
    str_appendf(&css, "#mep-bar { background-color: %s; padding: 3px 6px; }\n", t->bar);
    str_appendf(&css,
                "#mep-bar button { color: %s; background: none; border: none; box-shadow: none; padding: 0; min-width: 24px; "
                "min-height: 24px; font-size: 15px; -gtk-icon-shadow: none; text-shadow: none; }\n",
                t->fg);
    str_appendf(&css, "#mep-bar button:hover { background-color: alpha(%s, 0.12); border-radius: 4px; }\n", t->fg);
    str_appendf(&css, "#mep-bar button:disabled { color: %s; }\n", t->dim);
    str_appendf(&css,
                "#mep-address { background-color: %s; color: %s; caret-color: %s; border: 1px solid %s; border-radius: 5px; "
                "box-shadow: none; min-height: 22px; font-size: 12px; outline: none; }\n",
                t->bg, t->fg, t->fg, t->border);
    str_appendf(&css, "#mep-address:focus-within { border-color: %s; }\n", t->blue);
    str_appendf(&css, "#mep-address text { color: %s; caret-color: %s; }\n", t->fg, t->fg);
    str_appendf(&css, "#mep-address text placeholder { color: %s; }\n", t->dim);
    str_appendf(&css, "#mep-address text selection { background-color: %s; color: %s; }\n", t->selection, t->fg);
    gtk_css_provider_load_from_string(app->css, str_cstr(&css));
    str_free(&css);
    // The page: prefers-color-scheme says what mep's theme is (or,
    // recolouring off, what the system's is), and the script does the
    // rest -- in pages to come, and in this one.
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
                 (gboolean)(t->recolor ? t->dark : app->system_prefers_dark), NULL);
    GdkRGBA under;
    if (!t->recolor || !gdk_rgba_parse(&under, t->bg)) gdk_rgba_parse(&under, "#ffffff");
    webkit_web_view_set_background_color(app->web, &under);
    Str source = str_from(SV_LIT("{ const MEP_THEME = "));
    theme_json(t, &source);
    str_append_cstr(&source, ";\n");
    str_append_cstr(&source, kWebThemeScript);
    str_append_cstr(&source, "}\n");
    WebKitUserContentManager *ucm = webkit_web_view_get_user_content_manager(app->web);
    webkit_user_content_manager_remove_all_scripts(ucm);
    WebKitUserScript *script = webkit_user_script_new_for_world(str_cstr(&source), WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                                                WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, THEME_WORLD, NULL,
                                                                NULL);
    webkit_user_content_manager_add_script(ucm, script);
    webkit_user_script_unref(script);
    if (webkit_web_view_get_uri(app->web))
        webkit_web_view_evaluate_javascript(app->web, str_cstr(&source), -1, THEME_WORLD, NULL, NULL, NULL, NULL);
    str_free(&source);
}

static void app_quit(App *app) {
    if (app->quitting) return;
    app->quitting = true;
    webkit_web_view_stop_loading(app->web);
    if (app->loop) g_main_loop_quit(app->loop);
}

// One line from mep.
static void app_command(App *app, StrView line_in) {
    const StrView line = trim(line_in);
    if (line.len == 0) return;
    const size_t sp = sv_find_char(line, ' ', 0);
    const StrView cmd = sv_sub(line, 0, sp);
    const StrView arg = sp == SV_NPOS ? sv_make("", 0) : trim(sv_tail(line, sp + 1));
    if (sv_eq(cmd, SV_LIT("load"))) {
        app_load(app, arg);
    } else if (sv_eq(cmd, SV_LIT("back"))) {
        app_back(app);
    } else if (sv_eq(cmd, SV_LIT("forward"))) {
        app_forward(app);
    } else if (sv_eq(cmd, SV_LIT("reload"))) {
        app_reload_or_stop(app);
    } else if (sv_eq(cmd, SV_LIT("address"))) {
        app_edit_address(app);
    } else if (sv_eq(cmd, SV_LIT("focus"))) {
        app_focus_page(app);
    } else if (sv_eq(cmd, SV_LIT("theme"))) {
        Theme t = kDefaultTheme;
        parse_theme(arg, &t);
        app_apply_theme(app, &t);
    } else if (sv_eq(cmd, SV_LIT("close"))) {
        app_quit(app);
    } else {
        Str c = str_from(cmd);
        fprintf(stderr, "mep-webview: unknown command '%s'\n", str_cstr(&c));
        str_free(&c);
    }
}

// --- Signals ----------------------------------------------------------------

static gboolean on_stdin(gint fd, GIOCondition cond, gpointer data) {
    App *app = (App *)data;
    if (cond & G_IO_IN) {
        char buf[4096];
        for (;;) {
            const ssize_t n = read(fd, buf, sizeof buf);
            if (n > 0) {
                str_append_n(&app->stdin_buf, buf, (size_t)n);
                continue;
            }
            if (n == 0) {
                // mep has gone (or closed its end): so does this window.
                app_quit(app);
                return G_SOURCE_REMOVE;
            }
            if (errno == EINTR) continue;
            break;  // EAGAIN: all there is for now
        }
        size_t nl;
        while ((nl = sv_find_char(str_view(&app->stdin_buf), '\n', 0)) != SV_NPOS) {
            Str line = str_from(sv_make(app->stdin_buf.ptr, nl));
            str_erase(&app->stdin_buf, 0, nl + 1);
            app_command(app, str_view(&line));
            str_free(&line);
        }
    }
    if (cond & (G_IO_HUP | G_IO_ERR)) {
        app_quit(app);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void on_load_changed(WebKitWebView *web, WebKitLoadEvent event, gpointer data) {
    (void)web;
    (void)event;
    app_navigation_changed((App *)data);
}
static void on_uri_changed(GObject *obj, GParamSpec *spec, gpointer data) {
    (void)obj;
    (void)spec;
    app_navigation_changed((App *)data);
}
static void on_title_changed(GObject *obj, GParamSpec *spec, gpointer data) {
    (void)obj;
    (void)spec;
    app_title_changed((App *)data);
}
static void on_loading_changed(GObject *obj, GParamSpec *spec, gpointer data) {
    (void)obj;
    (void)spec;
    app_update_buttons((App *)data);
}

static gboolean on_load_failed(WebKitWebView *web, WebKitLoadEvent event, gchar *failing_uri, GError *error, gpointer data) {
    (void)event;
    App *app = (App *)data;
    app_update_buttons(app);
    // A link that started a download, or a page left before it loaded.
    if (g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED)) return TRUE;
    if (g_error_matches(error, WEBKIT_POLICY_ERROR, WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE)) return TRUE;
    Str html = str_from(SV_LIT("<html><body style='font:14px system-ui,sans-serif;color:#888;padding:3em'><h3>Cannot open this "
                               "page</h3><p>"));
    html_escape(sv_or_empty(error ? error->message : NULL), &html);
    str_append_cstr(&html, "</p><p style='word-break:break-all'>");
    html_escape(sv_or_empty(failing_uri), &html);
    str_append_cstr(&html, "</p></body></html>");
    webkit_web_view_load_alternate_html(web, str_cstr(&html), failing_uri, NULL);
    gtk_editable_set_text(GTK_EDITABLE(app->address), failing_uri ? failing_uri : "");
    str_free(&html);
    return TRUE;
}

static gboolean on_decide_policy(WebKitWebView *web, WebKitPolicyDecision *decision, WebKitPolicyDecisionType type, gpointer data) {
    (void)web;
    App *app = (App *)data;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION || type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
        gchar *scheme_c = uri ? g_uri_parse_scheme(uri) : NULL;
        Str scheme = lower(sv_or_empty(scheme_c));
        g_free(scheme_c);
        // A link to something that is not the web's (mailto:, an app's own
        // scheme) goes to whatever handles it on this desktop.
        static const char *const kWeb[] = {"http", "https", "file", "about", "data", "blob", "javascript"};
        bool web_scheme = false;
        for (size_t k = 0; k < sizeof kWeb / sizeof kWeb[0]; k++) web_scheme = web_scheme || sv_eq_cstr(str_view(&scheme), kWeb[k]);
        const bool other = scheme.len > 0 && !web_scheme;
        str_free(&scheme);
        if (other) {
            GtkUriLauncher *launcher = gtk_uri_launcher_new(uri);
            gtk_uri_launcher_launch(launcher, app->window, NULL, NULL, NULL);
            g_object_unref(launcher);
            webkit_policy_decision_ignore(decision);
            return TRUE;
        }
        return FALSE;
    }
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        // Something the view cannot show (a PDF without the plugin, an
        // archive): saved instead (on_download_started).
        if (!webkit_response_policy_decision_is_mime_type_supported(WEBKIT_RESPONSE_POLICY_DECISION(decision))) {
            webkit_policy_decision_download(decision);
            return TRUE;
        }
    }
    return FALSE;
}

// target=_blank and window.open(): one page per pane, so it opens here.
static GtkWidget *on_create(WebKitWebView *web, WebKitNavigationAction *action, gpointer data) {
    (void)data;
    WebKitURIRequest *req = webkit_navigation_action_get_request(action);
    if (req && webkit_uri_request_get_uri(req)) webkit_web_view_load_request(web, req);
    return NULL;
}

// The file name's stem and extension, as std::filesystem splits them: a
// leading dot (".bashrc") is no extension, nor is "." or "..".
static void split_name(StrView file, StrView *stem, StrView *ext) {
    const size_t dot = sv_rfind_char(file, '.');
    if (sv_eq(file, SV_LIT(".")) || sv_eq(file, SV_LIT("..")) || dot == SV_NPOS || dot == 0) {
        *stem = file;
        *ext = sv_make("", 0);
        return;
    }
    *stem = sv_sub(file, 0, dot);
    *ext = sv_tail(file, dot);
}

static gboolean on_decide_destination(WebKitDownload *download, gchar *suggested, gpointer data) {
    (void)data;
    const char *dir = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    if (!dir) dir = g_get_home_dir();
    Str name = str_from(sv_or_empty(suggested));
    if (name.len == 0) str_set(&name, SV_LIT("download"));
    Str dest = path_join(sv_from_cstr(dir), str_view(&name));
    for (int k = 1; fs_exists(str_cstr(&dest)) && k < 1000; ++k) {
        StrView stem, ext;
        split_name(path_basename(str_view(&name)), &stem, &ext);
        Str file = str_from(stem);
        str_appendf(&file, " (%d)", k);
        str_append(&file, ext);
        str_free(&dest);
        dest = path_join(sv_from_cstr(dir), str_view(&file));
        str_free(&file);
    }
    webkit_download_set_destination(download, str_cstr(&dest));
    str_free(&dest);
    str_free(&name);
    return TRUE;
}

static void on_download_started(WebKitNetworkSession *session, WebKitDownload *download, gpointer data) {
    (void)session;
    g_signal_connect(download, "decide-destination", G_CALLBACK(on_decide_destination), data);
}

static void on_back(GtkButton *b, gpointer data) {
    (void)b;
    app_back((App *)data);
}
static void on_forward(GtkButton *b, gpointer data) {
    (void)b;
    app_forward((App *)data);
}
static void on_reload(GtkButton *b, gpointer data) {
    (void)b;
    app_reload_or_stop((App *)data);
}
static void on_address_activate(GtkEntry *e, gpointer data) {
    (void)e;
    app_address_entered((App *)data);
}

// The browser's usual keys, wherever in the window the keyboard is. (Ctrl-\
// never arrives: mep holds a grab on it.)
static gboolean on_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data) {
    (void)c;
    (void)keycode;
    App *app = (App *)data;
    const bool ctrl = state & GDK_CONTROL_MASK, alt = state & GDK_ALT_MASK, super = state & GDK_SUPER_MASK;
    if (keyval == GDK_KEY_Escape && app_editing(app)) {
        app_address_cancelled(app);
        return TRUE;
    }
    if (alt && !ctrl && !super) {
        if (keyval == GDK_KEY_Left) {
            app_back(app);
            return TRUE;
        }
        if (keyval == GDK_KEY_Right) {
            app_forward(app);
            return TRUE;
        }
        return FALSE;
    }
    if (keyval == GDK_KEY_F5) {
        app_reload_or_stop(app);
        return TRUE;
    }
    if (!ctrl || alt || super) return FALSE;
    switch (gdk_keyval_to_lower(keyval)) {
        case GDK_KEY_l: app_edit_address(app); return TRUE;
        case GDK_KEY_bracketleft: app_back(app); return TRUE;
        case GDK_KEY_bracketright: app_forward(app); return TRUE;
        case GDK_KEY_r:
            if (webkit_web_view_get_uri(app->web)) webkit_web_view_reload(app->web);
            return TRUE;
        case GDK_KEY_equal:
        case GDK_KEY_plus:
        case GDK_KEY_KP_Add: app_zoom(app, 1.1); return TRUE;
        case GDK_KEY_minus:
        case GDK_KEY_KP_Subtract: app_zoom(app, 1.0 / 1.1); return TRUE;
        case GDK_KEY_0:
        case GDK_KEY_KP_0: app_zoom(app, 0); return TRUE;
        default: return FALSE;
    }
}

static gboolean on_close_request(GtkWindow *w, gpointer data) {
    (void)w;
    app_quit((App *)data);
    return TRUE;
}

// (The address bar can only take the keyboard once it is on screen.)
static void on_mapped(GtkWidget *w, gpointer data) {
    (void)w;
    App *app = (App *)data;
    if (app->address_pending) {
        app->address_pending = false;
        app_edit_address(app);
    }
}

static GtkWidget *bar_button(const char *label, const char *tip, GCallback cb, App *app) {
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_widget_set_tooltip_text(b, tip);
    gtk_widget_set_can_focus(b, FALSE);
    gtk_widget_set_focus_on_click(b, FALSE);
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    g_signal_connect(b, "clicked", cb, app);
    return b;
}

int main(int argc, char **argv) {
    // The window has to be an X window for mep to take it in; and GTK's
    // client-side frame would otherwise be drawn inside the pane.
    g_setenv("GTK_CSD", "0", FALSE);
    // GIO's TLS module, where GIO would not find it on its own (Nix:
    // CMakeLists.txt's MEP_GIO_MODULES_DIR). An environment variable
    // rather than a scan here, since WebKit's network process -- the one
    // that speaks TLS -- is a process of its own that inherits this one's.
#ifdef MEP_GIO_MODULES_DIR
    if (!g_getenv("GIO_EXTRA_MODULES") && g_file_test(MEP_GIO_MODULES_DIR, G_FILE_TEST_IS_DIR))
        g_setenv("GIO_EXTRA_MODULES", MEP_GIO_MODULES_DIR, FALSE);
#endif
#ifdef MEP_MESA_DIR
    // WebKit draws through EGL, and a Nix-built libglvnd only looks for EGL
    // vendors under /run/opengl-driver (NixOS alone): elsewhere, name the
    // build's own Mesa (CMakeLists.txt's MEP_MESA_DIR). Its vendor file
    // holds an absolute library path, so nothing else needs redirecting,
    // and WebKit's web process inherits it like GIO_EXTRA_MODULES above.
    if (!g_file_test("/run/opengl-driver/lib", G_FILE_TEST_EXISTS)) {
        g_setenv("__EGL_VENDOR_LIBRARY_FILENAMES", MEP_MESA_DIR "/share/glvnd/egl_vendor.d/50_mesa.json", FALSE);
        g_setenv("GBM_BACKENDS_PATH", MEP_MESA_DIR "/lib/gbm", FALSE);
    }
#endif
    // (No accessibility bus to speak to from inside a pane: GTK would
    // otherwise warn about it on every start.)
    g_setenv("GTK_A11Y", "none", FALSE);
    gdk_set_allowed_backends("x11");
    g_set_prgname("mep-webview");
    gtk_init();

    static App app;
    app.loop = g_main_loop_new(NULL, FALSE);

    gboolean prefer_dark = FALSE;
    g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", &prefer_dark, NULL);
    app.system_prefers_dark = prefer_dark;

    app.css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(app.css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    app.window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_title(app.window, "Browser");
    gtk_window_set_decorated(app.window, FALSE);
    gtk_window_set_default_size(app.window, 1024, 720);
    gtk_widget_set_name(GTK_WIDGET(app.window), "mep-page");

    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(app.window, page);

    app.bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_name(app.bar, "mep-bar");
    app.back = bar_button("\xe2\x80\xb9", "Back (Ctrl-[, Alt-Left)", G_CALLBACK(on_back), &app);          // ‹
    app.forward = bar_button("\xe2\x80\xba", "Forward (Ctrl-], Alt-Right)", G_CALLBACK(on_forward), &app);  // ›
    app.reload = bar_button("\xe2\x86\xbb", "Reload (Ctrl-R)", G_CALLBACK(on_reload), &app);              // ↻
    app.address = gtk_entry_new();
    gtk_widget_set_name(app.address, "mep-address");
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.address), "Search or enter address");
    gtk_widget_set_hexpand(app.address, TRUE);
    gtk_widget_set_valign(app.address, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(app.address, 6);
    g_signal_connect(app.address, "activate", G_CALLBACK(on_address_activate), &app);
    GtkWidget *const bar_items[] = {app.back, app.forward, app.reload, app.address};
    for (size_t k = 0; k < sizeof bar_items / sizeof bar_items[0]; k++) gtk_box_append(GTK_BOX(app.bar), bar_items[k]);
    gtk_box_append(GTK_BOX(page), app.bar);

    WebKitSettings *settings = webkit_settings_new_with_settings(
        // "Inspect Element" in the page's context menu.
        "enable-developer-extras", TRUE, "javascript-can-open-windows-automatically", TRUE,
        "enable-back-forward-navigation-gestures", TRUE, "enable-smooth-scrolling", TRUE, NULL);
    WebKitUserContentManager *ucm = webkit_user_content_manager_new();
    app.web = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "settings", settings, "user-content-manager", ucm, NULL));
    g_object_unref(settings);
    g_object_unref(ucm);
    gtk_widget_set_vexpand(GTK_WIDGET(app.web), TRUE);
    gtk_widget_set_hexpand(GTK_WIDGET(app.web), TRUE);
    gtk_box_append(GTK_BOX(page), GTK_WIDGET(app.web));

    g_signal_connect(app.web, "load-changed", G_CALLBACK(on_load_changed), &app);
    g_signal_connect(app.web, "load-failed", G_CALLBACK(on_load_failed), &app);
    g_signal_connect(app.web, "decide-policy", G_CALLBACK(on_decide_policy), &app);
    g_signal_connect(app.web, "create", G_CALLBACK(on_create), &app);
    g_signal_connect(app.web, "notify::uri", G_CALLBACK(on_uri_changed), &app);
    g_signal_connect(app.web, "notify::title", G_CALLBACK(on_title_changed), &app);
    g_signal_connect(app.web, "notify::is-loading", G_CALLBACK(on_loading_changed), &app);
    g_signal_connect(webkit_web_view_get_network_session(app.web), "download-started", G_CALLBACK(on_download_started), &app);

    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), &app);
    gtk_widget_add_controller(GTK_WIDGET(app.window), keys);
    g_signal_connect(app.window, "close-request", G_CALLBACK(on_close_request), &app);
    g_signal_connect(app.window, "map", G_CALLBACK(on_mapped), &app);

    app_apply_theme(&app, &kDefaultTheme);
    app_update_buttons(&app);

    // mep's commands, as they come.
    const int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags >= 0) fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
    g_unix_fd_add(STDIN_FILENO, (GIOCondition)(G_IO_IN | G_IO_HUP | G_IO_ERR), on_stdin, &app);

    // Run by hand: `mep-webview <target>` shows it.
    if (argc > 1) app_load(&app, sv_from_cstr(argv[1]));
    else gtk_widget_grab_focus(GTK_WIDGET(app.web));

    gtk_window_present(app.window);
    g_main_loop_run(app.loop);
    gtk_window_destroy(app.window);
    g_main_loop_unref(app.loop);
    str_free(&app.stdin_buf);
    str_free(&app.last_url_sent);
    str_free(&app.last_title_sent);
    return 0;
}
