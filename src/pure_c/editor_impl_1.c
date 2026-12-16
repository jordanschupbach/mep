// Pure-C core, slice E1: the definitions from the former src/editor.cpp lines 1-1749 --
// the wasm launcher bridges, the file-level helpers (StatDiskStamp,
// LspFiletype, the org export/macro helpers, ...), the org block settings
// popup, the scroll/mouse-wheel forwards, the spell fixes, and
// Editor::Editor / Editor::~Editor (ed_init / ed_free).
// plans/PURE_C_SPRINT_PLAN.md S3, plans/pure_c_translation_brief.md.
// (`namespace editor_internal`'s IsLispFiletype / LispNewlineIndent are in
// editor_internal.c.)

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/sort.h"
#include "editor_buffer_core.h"
#include "editor_cad.h"
#include "editor_collab.h"
#include "editor_complete.h"
#include "editor_git.h"
#include "editor_html.h"
#include "editor_image.h"
#include "editor_imgedit.h"
#include "editor_layout_state.h"
#include "editor_mail.h"
#include "editor_mepml.h"
#include "editor_mepml_runs.h"
#include "editor_model3d.h"
#include "editor_music.h"
#include "editor_normal.h"
#include "editor_notebook.h"
#include "editor_notify.h"
#include "editor_office.h"
#include "editor_org.h"
#include "editor_org_cards.h"
#include "editor_org_render.h"
#include "editor_orgview.h"
#include "editor_picker.h"
#include "editor_pres.h"
#include "editor_rows.h"
#include "editor_sheet.h"
#include "editor_sidebar.h"
#include "editor_syntax.h"
#include "editor_term.h"
#include "editor_theme.h"
#include "editor_video.h"
#include "editor_view.h"
#include "editor_visual.h"
#include "editor_workspace.h"
#include "editor_youtube_state.h"
#include "lua_env.h"
#include "mail_ui_core.h"
#include "mepml_doc.h"
#include "notebook_doc.h"
#include "org_doc.h"
#include "spell.h"

// The views of a StrList's lines (mepc::views): a malloc'd array the
// caller frees (NULL for an empty list).
static StrView *lines_views(const StrList *lines) {
    if (lines->len == 0) return NULL;
    StrView *v = xmalloc(lines->len * sizeof *v);
    for (size_t i = 0; i < lines->len; i++) v[i] = str_view(&lines->items[i]);
    return v;
}

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>

// Bridges to launcher/serve.ts's loopback-only HTTP server, which gives
// this (otherwise sandboxed) wasm build real file access via the Deno
// process hosting the webview window -- but only there; opening mep.html
// directly in a plain browser tab has no bridge port in its URL (see
// web/shell.html), so window.__mepBridgeBase is null and these calls fail
// with an ordinary read/write error rather than a crash.
//
// This talks HTTP rather than going through webview.bind() (the more
// obvious choice): bind()'s reply is delivered back into the page by the
// native webview library calling back into WebKit's JS engine, and that
// delivery reliably never arrived in testing -- the native
// Deno.readTextFile/writeTextFile call underneath a bind()'d function
// completed for real (the file was actually read/written), but the page's
// `await` on the bind() call's promise hung forever, reproduced even with
// a plain non-wasm <script> calling the bound function directly, so it
// wasn't a wasm bug. fetch()'s promise resolution goes through WebKit's
// ordinary networking stack instead, sidestepping whatever's broken in
// that other path.
//
// These use a *synchronous* XMLHttpRequest rather than fetch()+await, so
// they're plain EM_JS, not EM_ASYNC_JS -- deliberately, not just style.
// Emscripten's Asyncify (needed to make an `await` inside EM_ASYNC_JS look
// like an ordinary blocking call to the C caller) instruments the
// *entire* reachable call graph, not just these functions -- and with the
// Lua interpreter loop reachable from here (mep.read_file() and friends
// are Lua-callable), that meant every mep.on_frame Lua callback, called
// 60x/sec from UpdateDrawFrame regardless of whether any file I/O was
// happening at all, ran through Asyncify's instrumentation too. Measured
// directly: an otherwise-idle session with nothing but that per-frame Lua
// polling leaked from ~900MB to 10GB+ resident in under two minutes,
// eventually hitting WebKit's own memory-pressure kill of the WebProcess
// -- see main.cpp's now-removed frame-hook throttle comment (git history)
// for the isolating measurements. A synchronous XHR blocks the JS main
// thread for the (sub-millisecond, loopback-only) duration of the
// request, which looks identical to the C caller as a plain blocking
// call, but needs none of Asyncify's stack-rewinding machinery -- so
// Asyncify is no longer linked at all (CMakeLists.txt), and this whole
// class of leak doesn't exist to begin with. All still return a malloc'd C
// string the caller must free(): "OK\n<content>" / "OK" on success, or
// "ERR\n<message>" on failure -- same contract as before.
/**
 * @brief Reads a text file's contents via the launcher's loopback HTTP bridge (wasm build only).
 * @param path_ptr UTF-8 path to read, as seen by the Deno-hosted launcher process.
 * @return A malloc'd C string: "OK\n<content>" on success, or "ERR\n<message>" on failure; caller must free().
 */
EM_JS(char *, mep_js_read_file, (const char *path_ptr), {
    const path = UTF8ToString(path_ptr);
    let text;
    try {
        if (!window.__mepBridgeBase) throw new Error("no file bridge (not launched via `just run-wasm`)");
        const xhr = new XMLHttpRequest();
        xhr.open("GET", window.__mepBridgeBase + "/read?path=" + encodeURIComponent(path), false);
        xhr.send();
        const result = JSON.parse(xhr.responseText);
        text = result.ok ? ("OK\n" + result.content) : ("ERR\n" + result.error);
    } catch (e) {
        text = "ERR\n" + String(e);
    }
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
});

// Binary-safe counterpart to mep_js_read_file, used only for opening image
// files (LoadFile's IsImagePath branch): the plain /read endpoint round-
// trips through Deno.readTextFile + JSON, which corrupts arbitrary binary
// bytes (invalid UTF-8 sequences get replaced/mangled), so this hits a
// separate /read-binary endpoint (launcher/serve.ts) that base64-encodes
// the raw file instead. Same synchronous-XHR shape and "OK\n<payload>" /
// "ERR\n<message>" contract as mep_js_read_file above (see the comment
// above it for why this is plain EM_JS, not EM_ASYNC_JS) -- the payload
// here is base64 text, not raw file content, decoded back to bytes by
// image_base64_decode (image_doc.c) on the C side.
/**
 * @brief Reads a binary file (e.g. an image) via the launcher bridge's base64-safe endpoint (wasm build only).
 * @param path_ptr UTF-8 path to read, as seen by the Deno-hosted launcher process.
 * @return A malloc'd C string: "OK\n<base64 payload>" on success, or "ERR\n<message>" on failure; caller must free().
 */
EM_JS(char *, mep_js_read_file_binary, (const char *path_ptr), {
    const path = UTF8ToString(path_ptr);
    let text;
    try {
        if (!window.__mepBridgeBase) throw new Error("no file bridge (not launched via `just run-wasm`)");
        const xhr = new XMLHttpRequest();
        xhr.open("GET", window.__mepBridgeBase + "/read-binary?path=" + encodeURIComponent(path), false);
        xhr.send();
        const result = JSON.parse(xhr.responseText);
        text = result.ok ? ("OK\n" + result.content_b64) : ("ERR\n" + result.error);
    } catch (e) {
        text = "ERR\n" + String(e);
    }
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
});

/**
 * @brief Writes a text file's contents via the launcher's loopback HTTP bridge (wasm build only).
 * @param path_ptr UTF-8 path to write, as seen by the Deno-hosted launcher process.
 * @param content_ptr UTF-8 content to write to the file.
 * @return A malloc'd C string: "OK" on success, or "ERR\n<message>" on failure; caller must free().
 */
EM_JS(char *, mep_js_write_file, (const char *path_ptr, const char *content_ptr), {
    const path = UTF8ToString(path_ptr);
    const content = UTF8ToString(content_ptr);
    let text;
    try {
        if (!window.__mepBridgeBase) throw new Error("no file bridge (not launched via `just run-wasm`)");
        const xhr = new XMLHttpRequest();
        xhr.open("POST", window.__mepBridgeBase + "/write", false);
        xhr.setRequestHeader("Content-Type", "application/json");
        xhr.send(JSON.stringify({ path, content }));
        const result = JSON.parse(xhr.responseText);
        text = result.ok ? "OK" : ("ERR\n" + result.error);
    } catch (e) {
        text = "ERR\n" + String(e);
    }
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
});

// Same bridge, for listing a directory (command-line path completion --
// see UpdateCmdlineCompletion below). Result on success is "OK\n" followed
// by a JSON array of {name, is_dir} objects (parsed with json.h on the C
// side) rather than a plain listing, since filenames can contain the
// newlines/tabs a hand-rolled text format would need to escape.
/**
 * @brief Lists a directory's entries via the launcher bridge, for command-line path completion (wasm build only).
 * @param path_ptr UTF-8 directory path to list, as seen by the Deno-hosted launcher process.
 * @return A malloc'd C string: "OK\n<JSON array of {name, is_dir}>" on success, or "ERR\n<message>" on failure; caller must free().
 */
EM_JS(char *, mep_js_list_dir, (const char *path_ptr), {
    const path = UTF8ToString(path_ptr);
    let text;
    try {
        if (!window.__mepBridgeBase) throw new Error("no file bridge (not launched via `just run-wasm`)");
        const xhr = new XMLHttpRequest();
        xhr.open("GET", window.__mepBridgeBase + "/list?path=" + encodeURIComponent(path), false);
        xhr.send();
        const result = JSON.parse(xhr.responseText);
        text = result.ok ? ("OK\n" + JSON.stringify(result.entries)) : ("ERR\n" + result.error);
    } catch (e) {
        text = "ERR\n" + String(e);
    }
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
});

// Same bridge, for the persisted project-bookmark list (mep.projects()
// picker -- see ListProjects/AddProject/RemoveProject below). Deno resolves
// and owns the actual $XDG_DATA_HOME/mep/projects.json path/read/write
// server-side (launcher/serve.ts's /projects endpoint) since the wasm
// sandbox has no env vars of its own to compute it from. Result on success
// is "OK\n" followed by a JSON array of path strings.
/**
 * @brief Fetches the persisted project-bookmark list via the launcher bridge (wasm build only).
 * @return A malloc'd C string: "OK\n<JSON array of path strings>" on success, or "ERR\n<message>" on failure; caller must free().
 */
EM_JS(char *, mep_js_project_list, (), {
    let text;
    try {
        if (!window.__mepBridgeBase) throw new Error("no file bridge (not launched via `just run-wasm`)");
        const xhr = new XMLHttpRequest();
        xhr.open("GET", window.__mepBridgeBase + "/projects", false);
        xhr.send();
        const result = JSON.parse(xhr.responseText);
        text = result.ok ? ("OK\n" + JSON.stringify(result.projects)) : ("ERR\n" + result.error);
    } catch (e) {
        text = "ERR\n" + String(e);
    }
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
});

// action: "add" or "remove". Same result shape as mep_js_project_list --
// the server returns the list post-mutation so the caller doesn't need a
// second round trip to refresh it.
/**
 * @brief Adds or removes a project bookmark via the launcher bridge and returns the list post-mutation (wasm build only).
 * @param action_ptr The mutation to perform: "add" or "remove".
 * @param path_ptr UTF-8 project path to add or remove.
 * @return A malloc'd C string: "OK\n<JSON array of path strings>" on success, or "ERR\n<message>" on failure; caller must free().
 */
EM_JS(char *, mep_js_project_mutate, (const char *action_ptr, const char *path_ptr), {
    const action = UTF8ToString(action_ptr);
    const path = UTF8ToString(path_ptr);
    let text;
    try {
        if (!window.__mepBridgeBase) throw new Error("no file bridge (not launched via `just run-wasm`)");
        const xhr = new XMLHttpRequest();
        xhr.open("POST", window.__mepBridgeBase + "/projects", false);
        xhr.setRequestHeader("Content-Type", "application/json");
        xhr.send(JSON.stringify({ action, path }));
        const result = JSON.parse(xhr.responseText);
        text = result.ok ? ("OK\n" + JSON.stringify(result.projects)) : ("ERR\n" + result.error);
    } catch (e) {
        text = "ERR\n" + String(e);
    }
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
});

// System clipboard bridge for the wasm build (ed_system_clipboard_read/
// write). The underlying backend's web-platform GetClipboardText() is a stub, and
// navigator.clipboard.readText() is async (and permission-gated) -- so,
// same as the file bridge above, nothing here awaits (no Asyncify).
// Instead the JS side keeps a cache, window.__mepClipboardText, fed by:
//   - every write mep itself makes (so a yank/paste round-trip inside mep
//     always works, even where the browser refuses clipboard access);
//   - the document's "paste" event (the browser hands over the real
//     clipboard text on a Ctrl-V/Ctrl-Shift-V keypress without any
//     permission prompt -- the one reliable read path in a webview);
//   - a readText() kicked off on window focus and on every read, whose
//     result lands in the cache for the *next* read (best-effort: it
//     depends on the page being a secure context and the user granting
//     clipboard-read, neither of which a file:// or loopback webview is
//     guaranteed to have).
// Writes try navigator.clipboard.writeText() first (needs a recent user
// activation -- a keypress within the last few seconds counts, which a
// yank always is) and fall back to the hidden-textarea execCommand("copy")
// trick the org HTML export's copy button already uses.
/**
 * @brief Writes text to the system clipboard and the JS-side cache (wasm build only).
 * @param text_ptr UTF-8 text to copy.
 */
EM_JS(void, mep_js_clipboard_write, (const char *text_ptr), {
    const text = UTF8ToString(text_ptr);
    window.__mepClipboardText = text;
    try {
        if (navigator.clipboard && navigator.clipboard.writeText) {
            navigator.clipboard.writeText(text).catch(function() {});
            return;
        }
    } catch (e) {}
    try {
        const ta = document.createElement("textarea");
        ta.value = text;
        ta.style.position = "fixed";
        ta.style.opacity = "0";
        document.body.appendChild(ta);
        ta.select();
        document.execCommand("copy");
        document.body.removeChild(ta);
    } catch (e) {}
});

/**
 * @brief Returns the cached system clipboard text, installing the paste/focus listeners that keep it fresh on first call (wasm build only).
 * @return A malloc'd C string with the cached clipboard text ("" if none); caller must free().
 */
EM_JS(char *, mep_js_clipboard_read, (), {
    if (!window.__mepClipboardRefresh) {
        window.__mepClipboardRefresh = function() {
            try {
                if (navigator.clipboard && navigator.clipboard.readText) {
                    navigator.clipboard.readText().then(function(t) {
                        if (t) window.__mepClipboardText = t;
                    }, function() {});
                }
            } catch (e) {}
        };
        document.addEventListener("paste", function(ev) {
            try {
                const t = ev.clipboardData && ev.clipboardData.getData("text/plain");
                if (t) window.__mepClipboardText = t;
            } catch (e) {}
        });
        window.addEventListener("focus", window.__mepClipboardRefresh);
    }
    window.__mepClipboardRefresh();
    const text = window.__mepClipboardText || "";
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
});
#endif

// See DiskStamp in editor_buffer_core.h for why this is kept at all. Deliberately
// outside the anonymous namespace below: the three readers are spread
// across this translation unit (FindOrCreateBuffer stamps on read,
// SaveBuffer guards and re-stamps on write, ReloadChangedBuffersUnder
// compares), and it is declared in editor_types.h so the reload regression test
// can stat a file the same way mep does.
// (C: the mtime is fs_mtime_ns's nanoseconds since the Unix epoch, where
// the C++ stored libstdc++'s file_clock ticks, whose epoch differs; only
// equality between stamps is ever tested.)
DiskStamp StatDiskStamp(StrView path) {
    DiskStamp stamp;
    stamp.valid = false;
    stamp.mtime = 0;
    stamp.size = -1;
#if defined(__EMSCRIPTEN__)
    // The wasm build reaches files only through the Deno bridge, which
    // exposes no stat at all -- so every buffer there stays unstamped and
    // every guard below it stays inert, exactly as before this existed.
    (void)path;
    return stamp;
#else
    if (path.len == 0) return stamp;
    Str p = str_from(path);
    // A directory is not a file whose bytes could go stale; refusing to
    // stamp one keeps the guard from ever firing on an oil-style
    // directory buffer.
    uint64_t size = 0;
    int64_t mtime = 0;
    if (fs_kind(p.ptr, true) != FS_FILE || !fs_file_size(p.ptr, &size) || !fs_mtime_ns(p.ptr, &mtime)) {
        str_free(&p);
        return stamp;
    }
    str_free(&p);
    stamp.valid = true;
    stamp.size = (long long)size;
    stamp.mtime = (long long)mtime;
    return stamp;
#endif
}

// mep_lsp_filetype's own `'%.([%w_]+)$'` port: the last `.`-delimited
// run of [%w_] characters extending to the end of the string, or "" if
// there is none. Only the *last* dot in the string can ever satisfy this
// (any earlier dot leaves another literal '.' in its own remainder,
// which can't match `[%w_]+$`), so a plain find_last_of already gives
// the same leftmost-successful-match position Lua's :match would find.
//
// The one exception is a justfile, which has no extension: `justfile`,
// `Justfile`, `JUSTFILE` and `.justfile` (any case, just finds them all)
// are "just", the same filetype as a `*.just` module.
Str LspFiletype(StrView fname) {
    const StrView ft = editor_filetype_of(fname);
    return str_from(sv_make(ft.ptr ? ft.ptr : "", ft.len));
}

// mep_lsp_abspath's own port.
Str LspAbspath(StrView fname) {
    if (fname.len != 0 && fname.ptr[0] == '/') return str_from(fname);
    Str cwd = STR_INIT;
#if !defined(__EMSCRIPTEN__)
    if (!fs_cwd(&cwd)) str_clear(&cwd);
#endif
    str_push(&cwd, '/');
    str_append(&cwd, fname);
    return cwd;
}

// The process's current working directory, or "" when it can't be read
// (and always under wasm, which has no meaningful one).
Str edh_process_cwd(void) {
    Str cwd = STR_INIT;
#if !defined(__EMSCRIPTEN__)
    if (!fs_cwd(&cwd)) {
        str_free(&cwd);
        return (Str)STR_INIT;
    }
#endif
    return cwd;
}

Str OrgRoamSlugify(StrView title) {
    Str lower = str_from(title);
    for (size_t k = 0; k < lower.len; k++) lower.ptr[k] = (char)tolower((unsigned char)lower.ptr[k]);
    Str collapsed = STR_INIT;
    size_t i = 0;
    while (i < lower.len) {
        if (isalnum((unsigned char)lower.ptr[i])) {
            str_push(&collapsed, lower.ptr[i]);
            i++;
        } else {
            str_push(&collapsed, '-');
            while (i < lower.len && !isalnum((unsigned char)lower.ptr[i])) i++;
        }
    }
    str_free(&lower);
    size_t start = 0, end = collapsed.len;
    while (start < end && collapsed.ptr[start] == '-') start++;
    while (end > start && collapsed.ptr[end - 1] == '-') end--;
    Str out = str_from(sv_sub(str_view(&collapsed), start, end - start));
    str_free(&collapsed);
    return out;
}

Str OrgExportHeading(StrView format, int level, StrView title) {
    if (sv_eq(format, SV_LIT("html"))) {
        Str out = STR_INIT;
        str_appendf(&out, "<h%d>", level);
        str_append(&out, title);
        str_appendf(&out, "</h%d>", level);
        return out;
    }
    if (sv_eq(format, SV_LIT("markdown"))) {
        Str out = STR_INIT;
        for (int i = 0; i < (level > 0 ? level : 0); i++) str_push(&out, '#');
        str_push(&out, ' ');
        str_append(&out, title);
        return out;
    }
    Str out = STR_INIT;
    const size_t indent = (size_t)(level - 1 > 0 ? level - 1 : 0) * 2;
    for (size_t i = 0; i < indent; i++) str_push(&out, ' ');
    const size_t at = out.len;
    str_append(&out, title);
    for (size_t i = at; i < out.len; i++) out.ptr[i] = (char)toupper((unsigned char)out.ptr[i]);
    return out;
}

Str OrgHtmlEscape(StrView s) {
    Str out = STR_INIT;
    str_reserve(&out, s.len);
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '&') {
            str_append(&out, SV_LIT("&amp;"));
        } else if (c == '<') {
            str_append(&out, SV_LIT("&lt;"));
        } else if (c == '>') {
            str_append(&out, SV_LIT("&gt;"));
        } else {
            str_push(&out, c);
        }
    }
    return out;
}

int OrgSubtreeEndLines(const StrList *lines, int row, const StrList *todo_keywords) {
    int level = 0;
    if (row >= 1 && row <= (int)lines->len) {
        OrgHeadlineParse h = ParseOrgHeadline(str_view(&lines->items[(size_t)(row - 1)]), todo_keywords);
        if (h.is_headline) level = h.level;
        org_headline_parse_free(&h);
    }
    for (int i = row + 1; i <= (int)lines->len; i++) {
        OrgHeadlineParse hi = ParseOrgHeadline(str_view(&lines->items[(size_t)(i - 1)]), todo_keywords);
        const bool ends = hi.is_headline && hi.level <= level;
        org_headline_parse_free(&hi);
        if (ends) return i;
    }
    return (int)lines->len + 1;
}

// kBuiltinOrgExport's own `'^%s*#%+MACRO:%s*([%w_%-]+)%s+(.*)$'` port:
// matches a `#+MACRO: name body` definition line and extracts the macro
// name and body (both replaced on success).
static bool MatchMacroDef(StrView line, Str *name, Str *body) {
    size_t i = ed_internal_skip_ws(line, 0);
    const StrView kTag = SV_LIT("#+MACRO:");
    // line.compare(i, kTag.size(), kTag) != 0
    if (!sv_eq(sv_sub(line, i, kTag.len), kTag)) return false;
    i = ed_internal_skip_ws(line, i + kTag.len);
    const size_t name_start = i;
    while (i < line.len && (isalnum((unsigned char)line.ptr[i]) || line.ptr[i] == '_' || line.ptr[i] == '-')) i++;
    if (i == name_start) return false;
    const size_t name_end = i;
    const size_t ws_start = i;
    i = ed_internal_skip_ws(line, i);
    if (i == ws_start) return false;
    str_set(name, sv_sub(line, name_start, name_end - name_start));
    str_set(body, sv_tail(line, i));
    return true;
}

// The index of `name` in the name-sorted `macros`, or SV_NPOS.
static size_t macro_find(const EdStrPairList *macros, StrView name) {
    for (size_t i = 0; i < macros->len; i++)
        if (sv_eq(str_view(&macros->items[i].first), name)) return i;
    return SV_NPOS;
}

// std::map<std::string, std::string>::operator[](name) = value on a
// name-sorted EdStrPairList.
static void macro_put(EdStrPairList *macros, StrView name, StrView value) {
    size_t at = 0;
    while (at < macros->len && sv_cmp(str_view(&macros->items[at].first), name) < 0) at++;
    if (at < macros->len && sv_eq(str_view(&macros->items[at].first), name)) {
        str_set(&macros->items[at].second, value);
        return;
    }
    EdStrPair p;
    p.first = str_from(name);
    p.second = str_from(value);
    array_insert(macros, at, p);
}

EdStrPairList OrgCollectMacros(const StrList *lines) {
    EdStrPairList macros = ARRAY_INIT;
    for (size_t i = 0; i < lines->len; i++) {
        Str name = STR_INIT, body = STR_INIT;
        if (MatchMacroDef(str_view(&lines->items[i]), &name, &body))
            macro_put(&macros, str_view(&name), str_view(&body));
        str_free(&name);
        str_free(&body);
    }
    return macros;
}

// kBuiltinOrgExport's own `mep_org_split_args` port: splits a
// comma-separated macro argument string into its arguments, in order (an
// empty input yields a single empty argument).
static StrList OrgSplitArgs(StrView s) {
    StrList args = STRLIST_INIT;
    Str with_trailer = str_from(s);
    str_push(&with_trailer, ',');
    size_t start = 0;
    for (size_t i = 0; i < with_trailer.len; i++) {
        if (with_trailer.ptr[i] == ',') {
            strlist_push(&args, sv_sub(str_view(&with_trailer), start, i - start));
            start = i + 1;
        }
    }
    str_free(&with_trailer);
    return args;
}

// kBuiltinOrgExport's own `'%$(%d+)'` port: replaces every `$N` with
// the Nth (1-indexed) element of `args`, or "" if out of range.
static Str ExpandMacroDollarRefs(StrView def, const StrList *args) {
    Str out = STR_INIT;
    size_t pos = 0;
    while (pos < def.len) {
        if (def.ptr[pos] == '$' && pos + 1 < def.len && isdigit((unsigned char)def.ptr[pos + 1])) {
            size_t i = pos + 1;
            while (i < def.len && isdigit((unsigned char)def.ptr[i])) i++;
            // TODO(pure-c): std::stoi threw std::out_of_range for a number
            // past INT_MAX (nothing here caught it); here such a `$N` is
            // simply out of range and expands to "".
            Str digits = str_from(sv_sub(def, pos + 1, i - (pos + 1)));
            errno = 0;
            const long v = strtol(digits.ptr, NULL, 10);
            str_free(&digits);
            const int n = (errno == ERANGE || v > INT_MAX) ? 0 : (int)v;
            if (n >= 1 && n <= (int)args->len) str_append(&out, str_view(&args->items[(size_t)(n - 1)]));
            pos = i;
        } else {
            str_push(&out, def.ptr[pos]);
            pos++;
        }
    }
    return out;
}

static bool macro_name_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

Str OrgExpandMacroLine(StrView line, const EdStrPairList *macros) {
    // Pass 1: {{{name(args)}}}
    Str pass1 = STR_INIT;
    size_t pos = 0;
    while (true) {
        const size_t s = sv_find(line, SV_LIT("{{{"), pos);
        if (s == SV_NPOS) {
            str_append(&pass1, sv_tail(line, pos));
            break;
        }
        str_append(&pass1, sv_sub(line, pos, s - pos));
        size_t i = s + 3;
        const size_t name_start = i;
        while (i < line.len && macro_name_char(line.ptr[i])) i++;
        bool matched = false;
        if (i > name_start && i < line.len && line.ptr[i] == '(') {
            const StrView name = sv_sub(line, name_start, i - name_start);
            const size_t arg_start = i + 1;
            const size_t boundary = sv_find_char(line, '}', arg_start);
            if (boundary != SV_NPOS && boundary >= arg_start + 1 && line.ptr[boundary - 1] == ')' &&
                boundary + 2 < line.len && line.ptr[boundary] == '}' && line.ptr[boundary + 1] == '}' &&
                line.ptr[boundary + 2] == '}') {
                const StrView argstr = sv_sub(line, arg_start, (boundary - 1) - arg_start);
                const size_t it = macro_find(macros, name);
                if (it == SV_NPOS) {
                    str_append(&pass1, SV_LIT("{{{"));
                    str_append(&pass1, name);
                    str_append(&pass1, SV_LIT("("));
                    str_append(&pass1, argstr);
                    str_append(&pass1, SV_LIT(")}}}"));
                } else {
                    StrList args = OrgSplitArgs(argstr);
                    Str expanded = ExpandMacroDollarRefs(str_view(&macros->items[it].second), &args);
                    str_append(&pass1, str_view(&expanded));
                    str_free(&expanded);
                    strlist_free(&args);
                }
                pos = boundary + 3;
                matched = true;
            }
        }
        if (!matched) {
            str_append(&pass1, SV_LIT("{{{"));
            pos = s + 3;
        }
    }
    // Pass 2: {{{name}}}
    const StrView p1 = str_view(&pass1);
    Str out = STR_INIT;
    pos = 0;
    while (true) {
        const size_t s = sv_find(p1, SV_LIT("{{{"), pos);
        if (s == SV_NPOS) {
            str_append(&out, sv_tail(p1, pos));
            break;
        }
        str_append(&out, sv_sub(p1, pos, s - pos));
        size_t i = s + 3;
        const size_t name_start = i;
        while (i < p1.len && macro_name_char(p1.ptr[i])) i++;
        if (i > name_start && i + 2 < p1.len && p1.ptr[i] == '}' && p1.ptr[i + 1] == '}' && p1.ptr[i + 2] == '}') {
            const StrView name = sv_sub(p1, name_start, i - name_start);
            const size_t it = macro_find(macros, name);
            if (it != SV_NPOS) {
                str_append(&out, str_view(&macros->items[it].second));
            } else {
                str_append(&out, SV_LIT("{{{"));
                str_append(&out, name);
                str_append(&out, SV_LIT("}}}"));
            }
            pos = i + 3;
        } else {
            str_append(&out, SV_LIT("{{{"));
            pos = s + 3;
        }
    }
    str_free(&pass1);
    return out;
}

// The babel header helpers are editor_org.c's; these forward.

bool OrgBabelShouldWrapMain(StrView lang_key, StrView args_str) {
    return editor_org_babel_should_wrap_main(lang_key, args_str);
}

Str OrgBabelFormatLiteral(StrView raw) {
    Str out = STR_INIT;
    editor_org_babel_format_literal(raw, &out);
    return out;
}

// TakeStrMap: names/values (consumed) as a std::map -- sorted by name,
// the first of equal names kept (emplace_hint does not overwrite).
static EdStrPairList TakeStrMap(StrList *names, StrList *values) {
    EdStrPairList out = ARRAY_INIT;
    for (size_t i = 0; i < names->len; i++) {
        const StrView name = str_view(&names->items[i]);
        size_t at = 0;
        while (at < out.len && sv_cmp(str_view(&out.items[at].first), name) < 0) at++;
        if (at < out.len && sv_eq(str_view(&out.items[at].first), name)) continue;
        EdStrPair p;
        p.first = str_from(name);
        p.second = str_from(str_view(&values->items[i]));
        array_insert(&out, at, p);
    }
    strlist_free(names);
    strlist_free(values);
    return out;
}

// TakeStrSet: `l` (consumed) as a std::set -- sorted and unique.
static StrList TakeStrSet(StrList *l) {
    StrList out = STRLIST_INIT;
    for (size_t i = 0; i < l->len; i++) {
        const StrView v = str_view(&l->items[i]);
        size_t at = 0;
        while (at < out.len && sv_cmp(str_view(&out.items[at]), v) < 0) at++;
        if (at < out.len && sv_eq(str_view(&out.items[at]), v)) continue;
        Str copy = str_from(v);
        array_insert(&out, at, copy);
    }
    strlist_free(l);
    return out;
}

EdStrPairList OrgParseVars(StrView args_str) {
    StrList names = STRLIST_INIT, values = STRLIST_INIT;
    editor_org_parse_vars(args_str, &names, &values);
    return TakeStrMap(&names, &values);
}

StrList OrgParseResults(StrView args_str) {
    StrList modes = STRLIST_INIT;
    editor_org_parse_results(args_str, &modes);
    return TakeStrSet(&modes);
}

// --- Org block settings popup (a card's gear button, <leader>os) ----------
//
// The state machine behind Mode::OrgBlockSettings. The catalog of
// options, and every rewrite of a header line, live in org_doc.c (pure
// and tested); the drawing lives in DrawOrgBlockSettingsOverlay
// (ui_overlays.c). What's here is the part that needs a buffer: which block
// is being edited, what it currently says, and writing a committed value
// back into it.

// The block settings popup is C (editor_org.c); what it needs of the rest
// of the editor. (C++: struct OrgSettingsHostImpl's static members.)
static BufferCore *OrgSettingsHostBuffer(EditorState *ed, int id) {
    if (id < 0 || (size_t)id >= ed->buffers_.len) return NULL;
    return ed_buffer_at(ed, (size_t)id);
}
static const OrgBlockCard *OrgSettingsHostFindCard(EditorState *ed, int buffer_id, int begin_row) {
    const OrgBlockCardList *cards = ed_org_block_cards(ed, buffer_id);
    for (size_t i = 0; i < cards->len; i++)
        if (cards->items[i].begin_row == begin_row) return &cards->items[i];
    return NULL;
}
static void OrgSettingsHostNotify(EditorState *ed, StrView text, bool warn) {
    ed_notify(ed, text, warn ? EDITOR_NOTIFY_WARN : EDITOR_NOTIFY_INFO);
}
static void OrgSettingsHostRestore(EditorState *ed) { ed_restore_from_overlay(ed); }
static void OrgSettingsHostPushUndo(EditorState *ed, int buffer_id) { ed_push_undo_for_buffer(ed, buffer_id); }
static void OrgSettingsHostLuaChange(EditorState *ed, int ref, StrView key, StrView value, bool commit) {
    LuaEnvState *lua = ed_lua(ed);
    if (lua) lua_env_call_ref_with_2_strings_and_bool(lua, ref, key, value, commit);
}
static void OrgSettingsHostLuaUnref(EditorState *ed, int ref) {
    LuaEnvState *lua = ed_lua(ed);
    if (lua) lua_env_unref(lua, ref);
}
static void OrgSettingsHostBeginMepml(EditorState *ed, int fence_row) { ed_begin_mepml_block_settings(ed, fence_row); }
static void OrgSettingsHostMepmlReload(EditorState *ed) { ed_mepml_settings_reload(ed); }
static void OrgSettingsHostMepmlApply(EditorState *ed, int index, StrView value) {
    ed_mepml_settings_apply(ed, index, value);
}

const EditorOrgSettingsHost *ed_org_settings_host(void) {
    static const EditorOrgSettingsHost host = {
        OrgSettingsHostBuffer,      OrgSettingsHostFindCard,   OrgSettingsHostNotify,
        OrgSettingsHostRestore,     OrgSettingsHostPushUndo,   OrgSettingsHostLuaChange,
        OrgSettingsHostLuaUnref,    OrgSettingsHostBeginMepml, OrgSettingsHostMepmlReload,
        OrgSettingsHostMepmlApply,
    };
    return &host;
}

// Whether the current buffer's LspFiletype is "mepml".
static bool current_buffer_is_mepml_ft(EditorState *e) {
    Str ft = LspFiletype(str_view(&ed_buf(e)->filename));
    const bool mepml = sv_eq(str_view(&ft), SV_LIT("mepml"));
    str_free(&ft);
    return mepml;
}

void ed_begin_org_block_settings(EditorState *e, int begin_row) {
    editor_org_settings_begin(e, ed_org_settings_host(), ed_current_buffer_id(e), current_buffer_is_mepml_ft(e),
                              begin_row);
}

bool ed_open_org_block_settings_at_cursor(EditorState *e) {
    const int buffer_id = ed_current_buffer_id(e);
    const int row = ed_cursor(e).row;
    if (current_buffer_is_mepml_ft(e)) {
        MepmlDocument doc = ed_mepml_parse_buffer(e, ed_buf(e));
        for (size_t i = 0; i < doc.blocks.len; i++) {
            const MepmlBlock *block = &doc.blocks.items[i];
            if (block->origin.len == 0 && block->kind == MEPML_BLOCK_CODE && row >= block->line_start &&
                row <= block->line_end) {
                const int fence_row = block->code_line_start - 1;
                mepml_document_free(&doc);
                ed_begin_mepml_block_settings(e, fence_row);
                return e->mode_ == EDITOR_MODE_ORG_BLOCK_SETTINGS;
            }
        }
        mepml_document_free(&doc);
        ed_notify(e, SV_LIT("Block settings: not in a code block"), EDITOR_NOTIFY_WARN);
        return false;
    }
    int begin_row = -1;
    const OrgBlockCardList *cards = ed_org_block_cards(e, buffer_id);
    for (size_t i = 0; i < cards->len; i++) {
        const OrgBlockCard *card = &cards->items[i];
        // The card's own extent, affiliated `#+HEADER:` lines included:
        // those are part of the block's header (and are where some of
        // these very arguments live), so the cursor sitting on one is
        // still "in" the block. An unterminated block runs to the end of
        // the buffer, matching the card DrawPane draws for it.
        const int last =
            card->end_row >= 0 ? card->end_row : (int)ed_buffer_at(e, (size_t)buffer_id)->lines.len - 1;
        if (row >= card->meta_row && row <= last) {
            begin_row = card->begin_row;
            break;
        }
    }
    if (begin_row < 0) {
        ed_notify(e, SV_LIT("Block settings: not in a block"), EDITOR_NOTIFY_WARN);
        return false;
    }
    ed_begin_org_block_settings(e, begin_row);
    return e->mode_ == EDITOR_MODE_ORG_BLOCK_SETTINGS;
}

void ed_org_settings_reload(EditorState *e) { editor_org_settings_reload(e, ed_org_settings_host()); }

void ed_org_settings_apply(EditorState *e, int index, StrView value) {
    editor_org_settings_apply(e, ed_org_settings_host(), index, value);
}

void ed_org_settings_preview(EditorState *e, int index, StrView value) {
    editor_org_settings_preview(e, ed_org_settings_host(), index, value);
}

EdIntList ed_org_settings_list_matches(EditorState *e) {
    OrgIntArray m = ARRAY_INIT;
    editor_org_settings_list_matches(e, &m);
    EdIntList out = ARRAY_INIT;
    for (size_t i = 0; i < m.len; i++) array_push(&out, m.items[i]);
    array_free(&m);
    return out;
}

void ed_org_settings_list_open_at_focus(EditorState *e) { editor_org_settings_list_open_at_focus(e); }

void ed_org_settings_list_close(EditorState *e, bool commit) {
    editor_org_settings_list_close(e, ed_org_settings_host(), commit);
}

void ed_org_settings_list_step(EditorState *e, int direction) {
    editor_org_settings_list_step(e, ed_org_settings_host(), direction);
}

void ed_org_settings_list_clamp_to_filter(EditorState *e) {
    editor_org_settings_list_clamp_to_filter(e, ed_org_settings_host());
}

void ed_org_settings_list_choose(EditorState *e, int choice_index) {
    editor_org_settings_list_choose(e, ed_org_settings_host(), choice_index);
}

void ed_org_settings_select(EditorState *e, int index, bool begin_edit) {
    editor_org_settings_select(e, ed_org_settings_host(), index, begin_edit);
}

void ed_org_settings_commit_edit(EditorState *e) { editor_org_settings_commit_edit(e, ed_org_settings_host()); }

void ed_set_org_lsp_status_row(EditorState *e, int row, const OrgLspStatus *status) {
    editor_org_lsp_status_set(ed_buf(e), row, status);
}

void ed_clear_org_lsp_status_rows(EditorState *e) { editor_org_lsp_status_clear(ed_buf(e)); }

const OrgLspStatus *ed_org_lsp_status_for_row(EditorState *e, const BufferCore *buf, int row) {
    return editor_org_lsp_status_for_row(e, buf, row);
}

// (C: OrgSrcBlock is the C struct itself, so the C++ field-by-field copy
// and its TakeStrMap / TakeStrSet conversions are gone; a block that was
// not found comes back as a fresh, empty one, as the C++ did.)
OrgSrcBlock ed_org_src_block_at(EditorState *e, int row) {
    const StrList *lines = &ed_buf(e)->lines;
    StrView *views = lines_views(lines);
    EditorOrgSrcBlock b;
    editor_org_src_block_init(&b);
    editor_org_src_block_at(views, lines->len, row, &b);
    free(views);
    if (!b.found) {
        editor_org_src_block_free(&b);
        editor_org_src_block_init(&b);
    }
    return b;
}

StrList LspDiagWrap(StrView text, int width) { return editor_sidebar_wrap(text, width); }

// Whether the character at 1-indexed column `pos1` of `line` (n bytes) is
// a word character -- Lua's `[%w_]` class.
static bool lsp_is_word(StrView line, int n, int pos1) {
    if (pos1 < 1 || pos1 > n) return false;
    const char c = line.ptr[(size_t)(pos1 - 1)];
    return isalnum((unsigned char)c) != 0 || c == '_';
}

bool ed_lsp_word_at_cursor(EditorState *e, Str *word) {
    str_clear(word);
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    row += 1;
    col += 1;
    const BufferCore *buf = ed_buf(e);
    if (row < 1 || row > (int)buf->lines.len) return false;
    const StrView line = str_view(&buf->lines.items[(size_t)(row - 1)]);
    const int n = (int)line.len;
    int s = col, end = col;
    while (s > 1 && lsp_is_word(line, n, s - 1)) s--;
    while (end <= n && lsp_is_word(line, n, end)) end++;
    if (s >= end) return false;
    str_set(word, sv_sub(line, (size_t)(s - 1), (size_t)(end - s)));
    return true;
}

void ed_lsp_apply_text_edit(EditorState *e, int start_line, int start_char, int end_line, int end_char,
                            StrView new_text) {
    const int sl = start_line + 1, sc = start_char + 1;
    const int el = end_line + 1, ec = end_char + 1;
    StrList new_lines = STRLIST_INIT;
    size_t pos = 0;
    while (true) {
        const size_t nl = sv_find_char(new_text, '\n', pos);
        if (nl == SV_NPOS) {
            strlist_push(&new_lines, sv_tail(new_text, pos));
            break;
        }
        strlist_push(&new_lines, sv_sub(new_text, pos, nl - pos));
        pos = nl + 1;
    }
    Str first_line = ed_get_line_for_lua(e, sl - 1);
    Str last_line = (el == sl) ? str_from(str_view(&first_line)) : ed_get_line_for_lua(e, el - 1);
    const size_t want_prefix = (size_t)(sc - 1);
    const size_t prefix_len = want_prefix < first_line.len ? want_prefix : first_line.len;
    const StrView prefix = sv_sub(str_view(&first_line), 0, prefix_len);
    StrView suffix = sv_make("", 0);
    const size_t suffix_start = (size_t)(ec - 1);
    if (suffix_start < last_line.len) suffix = sv_tail(str_view(&last_line), suffix_start);
    str_insert(&new_lines.items[0], 0, prefix);
    str_append(&new_lines.items[new_lines.len - 1], suffix);
    ed_replace_lines_for_lua(e, sl - 1, el, &new_lines);
    strlist_free(&new_lines);
    str_free(&first_line);
    str_free(&last_line);
}

// Reverse document order (latest line/column first).
static int lsp_edit_reverse_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const LspTextEdit *a = pa, *b = pb;
    if (a->start_line != b->start_line) return a->start_line > b->start_line ? -1 : 1;
    if (a->start_char != b->start_char) return a->start_char > b->start_char ? -1 : 1;
    return 0;
}

void ed_lsp_apply_edits_current_buffer(EditorState *e, const LspTextEditList *edits_in) {
    // Sorts edits in reverse document order (latest line/column first) so applying them in order never
    // invalidates the positions of edits still to come. (The C++ took the
    // list by value; this sorts a shallow copy, leaving the caller's alone.)
    const size_t n = edits_in->len;
    LspTextEdit *edits = n ? xmalloc(n * sizeof *edits) : NULL;
    if (n) memcpy(edits, edits_in->items, n * sizeof *edits);
    sort_like_std(edits, n, sizeof *edits, lsp_edit_reverse_cmp, NULL);
    for (size_t i = 0; i < n; i++) {
        const LspTextEdit *te = &edits[i];
        ed_lsp_apply_text_edit(e, te->start_line, te->start_char, te->end_line, te->end_char,
                               str_view(&te->new_text));
    }
    free(edits);
}

OrgHeadlineParse ParseOrgHeadline(StrView line, const StrList *todo_keywords) {
    // (editor_org.c.)
    StrView *kws = lines_views(todo_keywords);
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    editor_org_parse_headline(line, kws, todo_keywords->len, &h);
    free(kws);
    return h;
}

Str ed_buffer_absolute_path(EditorState *e, const BufferCore *buf) {
    const StrView fname = str_view(&buf->filename);
    if (fname.len != 0 && fname.ptr[0] == '/') return str_from(fname);
    // A relative buffer path belongs to the directory it was *reached*
    // from (Buffer::base_dir, recorded at creation), falling back to the
    // buffer's own workspace root (ResolveBufferPath's own rule) and only
    // then to mep's process cwd -- ChdirToActiveRoot moves that on every
    // workspace switch, so LspAbspath alone would silently re-point an
    // already-open document's relative name at the newly-active project.
    Str base = str_from(str_view(&buf->base_dir));
    if (base.len == 0 && buf->workspace_id >= 0) {
        const Workspace *ws = ed_find_workspace(e, buf->workspace_id);
        if (ws && ws->root.len != 0) str_set(&base, str_view(&ws->root));
    }
    if (base.len == 0) {
        str_free(&base);
        base = edh_process_cwd();
    }
    if (base.len == 0) {
        str_free(&base);
        return str_from(fname);
    }
    if (fname.len == 0) return base;
    if (base.ptr[base.len - 1] == '/') {
        str_append(&base, fname);
        return base;
    }
    str_push(&base, '/');
    str_append(&base, fname);
    return base;
}

Str ed_org_document_dir(EditorState *e) {
    const BufferCore *buf = ed_current_buffer(e);
    Str out = STR_INIT;
    Str abs = ed_buffer_absolute_path(e, buf);
    editor_org_document_dir(str_view(&buf->filename), str_view(&abs), &out);
    str_free(&abs);
    return out;
}

Str ed_org_document_base(EditorState *e) {
    Str out = STR_INIT;
    Str dir = ed_org_document_dir(e);
    editor_org_document_base(str_view(&ed_current_buffer(e)->filename), str_view(&dir), &out);
    str_free(&dir);
    return out;
}

Str ed_org_resolve_path(EditorState *e, StrView path) {
    Str out = STR_INIT;
    const bool needs_dir = path.len == 0 || (path.ptr[0] != '/' && path.ptr[0] != '~');
    Str dir = needs_dir ? ed_org_document_dir(e) : (Str)STR_INIT;
    editor_org_resolve_path(path, str_view(&dir), &out);
    str_free(&dir);
    return out;
}

static void org_image_scan_set_row(void *ctx, int row, StrView path) {
    ed_set_org_image_row((EditorState *)ctx, row, path);
}

void ed_org_image_scan(EditorState *e) {
    ed_clear_org_image_rows(e);
    Str ft = LspFiletype(str_view(&ed_current_buffer(e)->filename));
    if (!sv_eq(str_view(&ft), SV_LIT("org")) && !IsMarkdownFiletype(str_view(&ft))) {
        str_free(&ft);
        return;
    }
    const StrList *lines = &ed_buf(e)->lines;
    StrView *views = lines_views(lines);
    Str dir = ed_org_document_dir(e);
    editor_org_image_scan(views, lines->len, IsMarkdownFiletype(str_view(&ft)), str_view(&dir), org_image_scan_set_row,
                          e);
    str_free(&dir);
    free(views);
    str_free(&ft);
}

// (editor_org.c.)
bool edh_matches_org_block_marker(StrView line, const char *keyword) {
    return editor_org_matches_block_marker(line, keyword);
}

// (C: OrgLatexFragments is OrgDocLatexFragments itself, so the C++
// TakeLatexFragments conversion is gone; the caller owns the result.)
OrgDocLatexFragments ed_org_latex_scan_fragments(EditorState *e) {
    if (ed_is_mepml_buffer(e)) return ed_mepml_latex_fragments(e);
    const BufferCore *buf = ed_buf(e);
    StrView *views = lines_views(&buf->lines);
    OrgDocLatexFragments f;
    memset(&f, 0, sizeof f);
    editor_org_latex_scan(views, buf->lines.len, nb_is_rmd_path(str_view(&buf->filename)), &f);
    free(views);
    return f;
}

OrgDocLatexFragments ed_org_latex_scan_delta(EditorState *e, int cursor_row, StrView variant) {
    if (ed_is_mepml_buffer(e)) {
        OrgDocLatexFragments f = ed_org_latex_scan_fragments(e);
        ed_clear_org_latex_inline_spans(e);
        return f;
    }
    BufferCore *buf = ed_buf(e);
    StrView *views = lines_views(&buf->lines);
    OrgDocLatexFragments f;
    memset(&f, 0, sizeof f);
    editor_org_latex_scan(views, buf->lines.len, nb_is_rmd_path(str_view(&buf->filename)), &f);
    free(views);
    editor_org_latex_scan_delta(e, ed_buf(e), cursor_row, ed_cur_pane(e)->cursor.row, variant,
                                intmap_len(&ed_buf(e)->org_table_wrap_rows) != 0, &f);
    return f;
}

// A table row as Editor's table code reads it (editor_org.c's parse).
void edh_org_table_row_free(EdhOrgTableRow *row) {
    strlist_free(&row->cells);
    row->is_row = false;
    row->is_sep = false;
}

EdhOrgTableRow edh_parse_org_table_row_impl(StrView line) {
    EditorOrgTableRow r;
    memset(&r, 0, sizeof r);
    editor_org_table_row_parse(line, &r);
    EdhOrgTableRow result;
    result.is_row = r.is_row;
    result.is_sep = r.is_sep;
    result.cells = (StrList)STRLIST_INIT;
    for (size_t i = 0; i < r.cells.len; i++) strlist_push(&result.cells, r.cells.items[i]);
    editor_org_table_row_free(&r);
    return result;
}

// A cell's width in display columns (org_doc.h's measure).
int edh_org_table_cell_width(StrView cell) { return org_table_display_width(cell); }

// The cursor's row of a wrapped org table (ed_org_table_wrap_scan):
// editor_org_table_cursor_row_layout, converted.
OrgDocTableWrapPosList edh_org_table_cursor_row_layout(StrView line, const EdIntList *widths, int indent,
                                                       OrgDocTableWrapLineArray *lines) {
    OrgDocTableWrapPosList c_map = ARRAY_INIT;
    org_table_wrap_lines_free(lines);
    editor_org_table_cursor_row_layout(line, widths->items, widths->len, indent, lines, &c_map);
    return c_map;
}

// ~EditorState's body (formerly src/editor.cpp:1163), the last step of ed_free.
static void buffer_delete(BufferCore *buffer) {
    editor_buffer_core_free(buffer);
    free(buffer);
}

static void editor_state_body_free(EditorState *e) {
    editor_collab_free(e);
    editor_collab_local_free(e);
    editor_git_gutter_free(e);
    editor_syntax_cache_free(e);
    editor_mail_cache_free(e);
    editor_mail_folders_free(e);
    editor_mail_accounts_free(e);
    editor_mail_drafts_free(e);
    editor_mail_secrets_clear(e);
    editor_mail_sessions_free(e);
    editor_mepml_styles_free(e);
    editor_org_settings_free(e);
    editor_layout_free(e);
    editor_normal_state_free(e);
    editor_buffer_table_free(e, buffer_delete);
}

// Editor::Editor(): the EditorState base, the members' default
// initialisers, then the constructor body.
void ed_init(EditorState *e) {
    editor_state_init(e);
    ed_core_fields_init(e);
    BufferCore *buffer = xmalloc(sizeof *buffer);  // new Buffer
    editor_buffer_core_init(buffer);
    editor_buffer_table_append(e, buffer);
    ed_bootstrap_initial_project(e);
    ed_apply_theme(e, SV_LIT("mep-dark"));
}

// WORKSPACES_PLAN.md Phase 1: the editor always has exactly one project
// with one primary workspace holding one tab before anything else runs --
// every accessor (ActiveTab(), CurPane(), ...) indexes unchecked into
// projects_[active_project_].workspaces[active_workspace].tabs[active_tab]
// and relies on this. The project root is the process cwd (decision 4);
// `mep file.txt` keeps that cwd even when the file lives elsewhere.
void ed_bootstrap_initial_project(EditorState *e) {
    Project project;
    editor_project_init(&project);
    project.id = e->next_project_id_++;
    Str cwd = STR_INIT;
    if (fs_cwd(&cwd)) {
        // std::filesystem::canonical, falling back to the cwd as read.
        Str canon = STR_INIT;
        if (fs_realpath(cwd.ptr ? cwd.ptr : "", &canon)) {
            str_free(&project.root);
            project.root = canon;
        } else {
            str_free(&canon);
            str_set(&project.root, str_view(&cwd));
        }
    }
    str_free(&cwd);
    if (project.root.len == 0) str_set(&project.root, SV_LIT("/"));
    // std::filesystem::path(root).filename(): "" for "/" or a trailing separator.
    str_set(&project.name, path_basename(str_view(&project.root)));
    if (project.name.len == 0) str_set(&project.name, str_view(&project.root));

    Workspace ws;
    editor_workspace_init(&ws);
    ws.id = e->next_workspace_id_++;
    str_set(&ws.name, SV_LIT("main"));
    str_set(&ws.root, str_view(&project.root));
    ws.primary = true;

    Tab tab;
    editor_tab_init(&tab);
    // std::make_unique<SplitNode>()
    tab.root = xmalloc(sizeof *tab.root);
    memset(tab.root, 0, sizeof *tab.root);
    tab.root->dir = SPLIT_LEAF;
    editor_pane_init(&tab.root->pane);
    tab.root->dir = SPLIT_LEAF;
    tab.root->pane.id = e->next_pane_id_++;
    tab.root->pane.buffer_id = 0;
    tab.active_pane_id = tab.root->pane.id;
    tab.id = e->next_tab_id_++;
    editor_workspace_insert_tab(&ws, ws.tabs.len, &tab);

    editor_project_add_workspace(&project, &ws);
    editor_layout_add_project(e, &project);
    e->active_project_ = 0;
    // The moved-from locals' destructors.
    editor_tab_free(&tab);
    editor_workspace_free(&ws);
    editor_project_free(&project);
}

const Workspace *ed_find_workspace(EditorState *e, int id) {
    size_t project, workspace;
    return editor_workspace_indices(e, id, &project, &workspace)
               ? &e->projects_.items[project].workspaces.items[workspace]
               : NULL;
}

Workspace *ed_find_workspace_2(EditorState *e, int id) { return (Workspace *)ed_find_workspace(e, id); }

const Workspace *ed_find_workspace_by_name(EditorState *e, StrView name) {
    return ed_find_workspace_by_name_in(ed_active_project(e), name);
}

const Project *ed_find_project(EditorState *e, int id) {
    const int index = editor_workspace_project_index(e, id);
    return index < 0 ? NULL : &e->projects_.items[(size_t)index];
}

Project *ed_find_project_2(EditorState *e, int id) { return (Project *)ed_find_project(e, id); }

void ed_shutdown_media(EditorState *e) { editor_view_shutdown_media(e); }

// ReplaceEditorCallback<Callback>: `slot = next`, then release what it held.
void edh_replace_prompt_callback(EditorPromptCallback *slot, EditorPromptCallback next) {
    const EditorPromptCallback previous = *slot;
    *slot = next;
    if (previous.ctx_free) previous.ctx_free(previous.ctx);
}

void edh_replace_confirm_callback(EditorConfirmCallback *slot, EditorConfirmCallback next) {
    const EditorConfirmCallback previous = *slot;
    *slot = next;
    if (previous.ctx_free) previous.ctx_free(previous.ctx);
}

void edh_replace_html_measure_callback(EditorHtmlMeasureCallback *slot, EditorHtmlMeasureCallback next) {
    const EditorHtmlMeasureCallback previous = *slot;
    *slot = next;
    if (previous.ctx_free) previous.ctx_free(previous.ctx);
}

// Editor::~Editor(): its body, then the members (ed_core_fields_free),
// then ~EditorState's body.
void ed_free(EditorState *e) {
    // (Before the members go: the runs' windows need gui_backend_.)
    editor_mepml_guis_free(e);
    editor_workspace_fold_index_free(e->saved_folds_);
    str_free(&e->replace_overwritten_);
    str_free(&e->block_insert_typed_);
    str_free(&e->command_line_);
    str_free(&e->prompt_input_);
    str_free(&e->roam_graph_query_);
    str_free(&e->org_settings_pending_);
    str_free(&e->org_settings_list_filter_);
    str_free(&e->picker_query_);
    editor_completion_query_free(&e->completion_query_);
    strlist_free(&e->snip_snapshot_);
    editor_snippet_sessions_free(&e->snip_stack_);
    editor_picker_preview_clear(&e->file_preview_cache_);
    strlist_free(&e->command_history_);
    str_free(&e->cmd_history_saved_);
    ed_shutdown_media(e);
    editor_term_free_all(e);
    editor_image_free_all(e);
    editor_imgedit_free_all(e);
    editor_music_free_all(e);
    editor_video_free_all(e);
    editor_sheet_free_all(e);
    editor_pres_free_all(e);
    editor_office_free_all(e);
    editor_pdf_free_all(e);
    editor_model3d_free_all(e);
    editor_cad_free_all(e);
    editor_html_free_all(e);
    editor_notebook_free_all(e);
    editor_orgview_free_all(e);
    ed_free_exec_app_sessions(e);
    for (size_t i = 0; i < editor_youtube_count(e); ++i) editor_youtube_session_free(editor_youtube_at(e, i));
    editor_youtube_free_map(e);
    editor_notify_free(e);
    editor_theme_free(e);
    edh_replace_confirm_callback(&e->confirm_native_callback_, (EditorConfirmCallback){0});
    edh_replace_prompt_callback(&e->prompt_native_callback_, (EditorPromptCallback){0});
    edh_replace_html_measure_callback(&e->html_measure_, (EditorHtmlMeasureCallback){0});
    ed_core_fields_free(e);
    editor_state_body_free(e);
}

// Once per frame: ticks, the wheel, the global chords, then the mode's
// own handler (editor_view.c).
void ed_handle_input(EditorState *e) { editor_view_handle_input(e); }

// How many visual slots one buffer row occupies. Extracted from
// UpdateScrollForPane's own `row_slots` lambda (below) so the scroll-by-
// slot walks ScrollFigureStep needs measure a row through the exact same
// rule the scroll-follow pass does -- there is no second definition of a
// row's drawn height for them to drift apart on.
//
// The branch order is DrawPane's row loop's own (ui_pane_3.c), which is what
// makes this agree with the render: a closed fold's start row is drawn as
// a single summary line no matter what else that row is or how many rows
// it hides, so it comes first and short-circuits everything; an org
// inline image *expands* one row into however many line-heights the
// figure is drawn at (OrgImageLayoutFor) and replaces the row's own text,
// as do a rendered LaTeX fragment and an over-wide table's wrapped
// layout; only a row none of those claim is measured by soft-wrap, plus
// an org headline's own extra slot.
int ed_pane_row_slots(EditorState *e, const Pane *pane, const BufferCore *buf, int row, int wrap_cols) {
    return editor_view_row_slots(e, pane, buf, row, wrap_cols);
}

int ed_pane_figure_slots(EditorState *e, const Pane *pane, const BufferCore *buf, int row) {
    return editor_view_figure_slots(e, pane, buf, row);
}

int ed_pane_next_drawn_row(EditorState *e, const Pane *pane, const BufferCore *buf, int row) {
    return editor_view_next_drawn_row(e, pane, buf, row);
}

int ed_pane_prev_drawn_row(EditorState *e, const Pane *pane, const BufferCore *buf, int row) {
    return editor_view_prev_drawn_row(e, pane, buf, row);
}

const OrgLatexRender *ed_render_containing(EditorState *e, const Pane *pane, const BufferCore *buf, int row,
                                           int *start) {
    return editor_view_render_containing(e, pane, buf, row, start);
}

int ed_pane_slot_offset_of_row(EditorState *e, const Pane *pane, const BufferCore *buf, int row, int wrap_cols,
                               int cap) {
    return editor_view_slot_offset_of_row(e, pane, buf, row, wrap_cols, cap);
}

void ed_set_pane_scroll_top(EditorState *e, Pane *pane, int row, int sub) {
    (void)e;
    editor_view_set_scroll_top(pane, row, sub);
}

bool ed_scroll_pane_by_slots(EditorState *e, Pane *pane, const BufferCore *buf, int slots, int wrap_cols) {
    return editor_view_scroll_by_slots(e, pane, buf, slots, wrap_cols);
}

int ed_virtual_line_step(EditorState *e, bool down) { return editor_view_virtual_line_step(e, down); }

bool ed_virtual_line_activate(EditorState *e) { return editor_view_virtual_line_activate(e); }

bool ed_scroll_figure_step(EditorState *e, bool down) { return editor_view_scroll_figure_step(e, down); }

void ed_update_scroll_for_pane(EditorState *e, int pane_id, int visible_lines, int wrap_cols) {
    editor_view_update_scroll(e, pane_id, visible_lines, wrap_cols);
}

// Ctrl-D/Ctrl-U/Ctrl-F/Ctrl-B and zz/zt/zb all read `visible_lines` as of
// last frame's render (the same field H/M/L already rely on in
// ResolveMotion) rather than anything computed fresh here -- window size
// essentially never changes frame-to-frame, so that's not a real gap.
void ed_scroll_half_page(EditorState *e, bool down) { editor_view_scroll_half_page(e, down); }

void ed_scroll_full_page(EditorState *e, bool down) { editor_view_scroll_full_page(e, down); }

void ed_scroll_cursor_to(EditorState *e, char where) { editor_view_scroll_cursor_to(e, where); }

// --- Mouse-wheel / trackpad scrolling ---------------------------------------
//
// Sign convention: for every content type below except WheelScrollTerminal,
// "forward" (revealing later content -- a row/scroll position that
// increases) is `-dy`. This matches GLFW/raylib's own mouse-wheel
// convention, where scrolling the wheel *down* (or a trackpad two-finger
// swipe up, i.e. "content follows your fingers") reports a *negative*
// yoffset. WheelScrollTerminal inverts this on purpose -- see its own
// comment, since EditorTerminalSession::scroll_offset counts backward from the
// live tail rather than forward through the content.

int ed_wheel_steps(EditorState *e, float *accum, float delta, float units_per_notch) {
    (void)e;
    return editor_view_wheel_steps(accum, delta, units_per_notch);
}

void ed_wheel_scroll_text_buffer(EditorState *e, float dx, float dy) { editor_view_wheel_text(e, dx, dy); }

void ed_wheel_scroll_sidebar_by_id(EditorState *e, int sidebar_id, float dy) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, sidebar_id);
    if (!sb) return;
    const int steps = ed_wheel_steps(e, &e->wheel_accum_sidebar_, -dy, ED_INTERNAL_WHEEL_LINES_PER_NOTCH);
    if (steps == 0) return;
    SidebarLineList flat = ed_flatten_sidebar(e, sidebar_id);
    const int flat_len = (int)flat.len;
    sidebar_line_list_free(&flat);
    const int max_scroll = flat_len - 1 > 0 ? flat_len - 1 : 0;
    const int v = sb->scroll_offset + steps;
    sb->scroll_offset = v < 0 ? 0 : (v > max_scroll ? max_scroll : v);
}

void ed_wheel_scroll_sidebar(EditorState *e, float dy) { ed_wheel_scroll_sidebar_by_id(e, e->focused_sidebar_id_, dy); }

void ed_wheel_scroll_sidebar_pane(EditorState *e, float dy) {
    ed_wheel_scroll_sidebar_by_id(e, ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id), dy);
}

// Answers "is the window under the pointer allowed to take this wheel
// gesture instead of the focused one" -- see the declaration (old C++ editor.h).
bool ed_wheel_hover_retarget_allowed(EditorState *e) { return editor_view_wheel_retarget_allowed(e); }

// Side-effect-free sibling of SyncModeToActivePaneBuffer -- see the
// declaration (old C++ editor.h) for why this isn't just a call to that.
EditorMode ed_wheel_mode_for_buffer(EditorState *e, int buffer_id) { return editor_view_wheel_mode(e, buffer_id); }

// Scroll follows the mouse: the wheel acts on whichever window the
// pointer is over, focused or not, and never moves focus there -- so
// reading a PDF in one window while an edit is in progress in another is
// just a matter of pointing at it. Only when the pointer is over the
// focused window (or over nothing identifiable) does this fall through to
// the plain focused-window behavior it always had.
//
// The retarget is done by *temporarily* making the hovered pane the
// active one (plus the mode its buffer implies) for the duration of
// DispatchMouseWheel, then restoring both. Every WheelScroll* below
// reaches for CurPane()/Buf()/ClampCursor()/the per-buffer session maps,
// all of which key off exactly those two -- so this makes the whole
// family hover-aware at once, and correctly, rather than threading a
// pane id through a dozen call chains and their helpers. Nothing can
// observe the swap in between: no rendering, no input dispatch and no
// event pump runs inside that window, and both are restored
// unconditionally on every path out.
//
// Deliberately NOT retargeted: a float pane (it is a modal-ish overlay
// that holds the cursor and covers the panes under it), a modal overlay
// owning input (WheelHoverRetargetAllowed), and a hover over the pane
// that is already focused (nothing to do).
void ed_handle_mouse_wheel(EditorState *e, float dx, float dy) { editor_view_handle_wheel(e, dx, dy); }

// Dispatched once per frame from HandleInput() (via HandleMouseWheel
// above), before the mode-specific handler -- see HandleMouseWheel's own
// declaration (old C++ editor.h) for why. Modal overlays
// (Picker/Sidebar/Prompt/Command/etc.) and the Insert-family modes
// (Insert/OfficeInsert/SheetInsert) fall through to `default:` and are
// deliberately excluded: an overlay has its own separate input focus the
// wheel isn't wired into yet, and every content type's scroll position
// here is cursor-derived (see UpdateScrollForPane/the Office and Sheet
// scroll-follow passes in the UI) -- silently relocating the actual
// text-insertion point out from under an actively-typing user via a
// passive scroll gesture would be far more surprising than the wheel
// simply doing nothing while typing. Note that the Insert-family half of
// that only ever applies to the window being typed in: pointing at a
// *different* window while mid-insert retargets to it (HandleMouseWheel
// above), whose own mode is never an insert one, and scrolling over there
// disturbs nothing here.
void ed_dispatch_mouse_wheel(EditorState *e, float dx, float dy) { editor_view_dispatch_wheel(e, dx, dy); }

void ed_increment_number_at_cursor(EditorState *e, long long delta) {
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    Str *line = &ed_buf(e)->lines.items[(size_t)cursor->row];
    const int len = (int)line->len;
    int start = cursor->col;
    while (start < len && !isdigit((unsigned char)line->ptr[(size_t)start])) start++;
    if (start >= len) return;  // no number from the cursor onward on this line
    int a = start;
    while (a > 0 && isdigit((unsigned char)line->ptr[(size_t)(a - 1)])) a--;
    int b = start;
    while (b < len && isdigit((unsigned char)line->ptr[(size_t)b])) b++;
    const bool negative = (a > 0 && line->ptr[(size_t)(a - 1)] == '-');
    const int sign_pos = negative ? a - 1 : a;
    const int width = b - a;
    const bool had_leading_zero = (width > 1 && line->ptr[(size_t)a] == '0');

    long long value = 0;
    for (int i = a; i < b; i++) value = value * 10 + (line->ptr[(size_t)i] - '0');
    if (negative) value = -value;
    value += delta;

    Str digits = str_printf("%lld", value < 0 ? -value : value);
    if (had_leading_zero && (int)digits.len < width) {
        Str zeros = STR_INIT;
        for (size_t i = 0; i < (size_t)width - digits.len; i++) str_push(&zeros, '0');
        str_insert(&digits, 0, str_view(&zeros));
        str_free(&zeros);
    }
    Str replacement = STR_INIT;
    if (value < 0) str_push(&replacement, '-');
    str_append(&replacement, str_view(&digits));
    str_free(&digits);

    ed_push_undo(e);
    // (Re-fetched: the C++ held references across PushUndo.)
    cursor = &ed_cur_pane(e)->cursor;
    line = &ed_buf(e)->lines.items[(size_t)cursor->row];
    str_erase(line, (size_t)sign_pos, (size_t)(b - sign_pos));
    str_insert(line, (size_t)sign_pos, str_view(&replacement));
    ed_buf(e)->modified = true;
    cursor->col = sign_pos + (int)replacement.len - 1;
    str_free(&replacement);
    ed_clamp_cursor(e);
}

void ed_visual_range(EditorState *e, CursorPos *start, CursorPos *end) {
    const Pane *pane = ed_cur_pane(e);
    editor_visual_range(pane->visual_anchor, pane->cursor, start, end);
}

void ed_visual_block_range(EditorState *e, int *top, int *bottom, int *left, int *right) {
    const Pane *pane = ed_cur_pane(e);
    const VisualBlock block =
        editor_visual_block_range(pane->visual_anchor, pane->cursor, ed_block_cursor_col(e), e->block_to_eol_);
    *top = block.top;
    *bottom = block.bottom;
    *left = block.left;
    *right = block.right;
}

int ed_block_cursor_col(EditorState *e) {
    return editor_visual_block_column(ed_buf(e), ed_cur_pane(e)->cursor, e->block_want_col_);
}

Str ed_current_visual_selection_text(EditorState *e) {
    if (!ed_has_visual_selection(e)) return (Str)STR_INIT;
    if (ed_is_visual_block(e)) {
        int top, bottom, left, right;
        ed_visual_block_range(e, &top, &bottom, &left, &right);
        const VisualBlock block = {top, bottom, left, right};
        return editor_visual_block_text(ed_buf(e), block);
    }
    CursorPos s, end;
    ed_visual_range(e, &s, &end);
    const bool linewise = (e->mode_ == EDITOR_MODE_VISUAL_LINE);
    // VisualRange's end is inclusive; ExtractRangeText's charwise end is
    // exclusive (same adjustment ApplyOperatorToSelectionOrCurrentLine
    // already makes before calling into the shared operator/yank path).
    if (!linewise) end.col += 1;
    return ed_extract_range_text(e, s, end, linewise);
}

int ed_line_len(EditorState *e, int row) { return editor_normal_line_len(e, row); }

// A word for spell purposes: a maximal run of ASCII letters and apostrophes,
// trimmed of leading/trailing apostrophes (so "don't" is one word but the
// quotes in 'foo' are not). Hyphens split words, matching the kBuiltinSpell
// Lua tokenizer so what gets underlined is exactly what gets fixed. Returns
// tokens whose *start* column falls in [a, b).
typedef struct SpellTok {
    int start;
    Str word;
} SpellTok;
typedef ARRAY(SpellTok) SpellTokList;

static void spell_tok_list_free(SpellTokList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].word);
    array_free(l);
}

static bool spell_is_word_char(char c) { return isalpha((unsigned char)c) != 0 || c == '\''; }

static SpellTokList TokenizeSpellWords(StrView line, int a, int b) {
    SpellTokList toks = ARRAY_INIT;
    const int n = (int)line.len;
    if (a < 0) a = 0;
    if (b > n) b = n;
    int i = 0;
    while (i < n) {
        if (!spell_is_word_char(line.ptr[(size_t)i])) {
            i++;
            continue;
        }
        const int s = i;
        while (i < n && spell_is_word_char(line.ptr[(size_t)i])) i++;
        int ws = s, we = i;
        while (ws < we && line.ptr[(size_t)ws] == '\'') ws++;
        while (we > ws && line.ptr[(size_t)we - 1] == '\'') we--;
        if (we > ws && ws >= a && ws < b) {
            SpellTok t;
            t.start = ws;
            t.word = str_from(sv_sub(line, (size_t)ws, (size_t)(we - ws)));
            array_push(&toks, t);
        }
    }
    return toks;
}

// A Markdown document's literal spans: every row of a fenced code block,
// its fences included (an .Rmd's knitr chunks are these), and each inline
// `code` span. The same "identifiers are not words" rule OrgLiteralSpans
// applies to org, so the spell checker leaves code alone.
static void md_whole_row(OrgLiteralSpanList *out, const StrList *lines, int r) {
    OrgLiteralSpan sp;
    sp.row = r + 1;
    sp.col_start = 1;
    sp.col_end = (int)lines->items[(size_t)r].len + 1;
    array_push(out, sp);
}

static OrgLiteralSpanList MarkdownLiteralSpans(const StrList *lines) {
    OrgLiteralSpanList out = ARRAY_INIT;
    const int n = (int)lines->len;
    for (int r = 0; r < n; r++) {
        const StrView line = str_view(&lines->items[(size_t)r]);
        Str fence = STR_INIT, info = STR_INIT;
        if (MdFenceOpenLine(line, &fence, &info)) {
            md_whole_row(&out, lines, r);
            int end = r + 1;
            while (end < n && !MdFenceCloseLine(str_view(&lines->items[(size_t)end]), str_view(&fence)))
                md_whole_row(&out, lines, end++);
            if (end < n) md_whole_row(&out, lines, end);
            r = end;
            str_free(&fence);
            str_free(&info);
            continue;
        }
        str_free(&fence);
        str_free(&info);
        // Inline code: a run of N backticks to the next run of exactly N.
        for (size_t i = 0; i < line.len;) {
            if (line.ptr[i] != '`') {
                i++;
                continue;
            }
            size_t run = 0;
            while (i + run < line.len && line.ptr[i + run] == '`') run++;
            size_t j = i + run;
            size_t close = SV_NPOS;
            while (j < line.len) {
                if (line.ptr[j] != '`') {
                    j++;
                    continue;
                }
                size_t k = 0;
                while (j + k < line.len && line.ptr[j + k] == '`') k++;
                if (k == run) {
                    close = j;
                    break;
                }
                j += k;
            }
            if (close == SV_NPOS) break;
            OrgLiteralSpan sp;
            sp.row = r + 1;
            sp.col_start = (int)i + 1;
            sp.col_end = (int)(close + run) + 1;
            array_push(&out, sp);
            i = close + run;
        }
    }
    return out;
}

OrgLiteralSpanList ed_buffer_literal_spans(EditorState *e) {
    if (ed_is_mepml_buffer(e)) return ed_mepml_literal_spans(e);
    Str ft = LspFiletype(str_view(&ed_buf(e)->filename));
    const bool markdown = IsMarkdownFiletype(str_view(&ft));
    str_free(&ft);
    if (markdown) return MarkdownLiteralSpans(&ed_buf(e)->lines);
    OrgLiteralSpanList out = ARRAY_INIT;
    if (!ed_is_org_buffer(e)) return out;
    const StrList *lines = &ed_buf(e)->lines;
    StrView *views = lines_views(lines);
    org_literal_spans(views, lines->len, &out);
    free(views);
    return out;
}

// Whether a word's columns touch any literal span on its row (spans:
// 1-based rows, 1-based half-open columns; row/start 0-based), so spell
// checking must leave it alone.
static bool SpellWordIsLiteral(const OrgLiteralSpanList *spans, int row, int start, size_t len) {
    const int col_start = start + 1;
    const int col_end = start + (int)len + 1;
    for (size_t i = 0; i < spans->len; i++) {
        const OrgLiteralSpan *sp = &spans->items[i];
        if (sp->row != row + 1) continue;
        // Any overlap at all: a word half inside a code span is not a word.
        if (col_start < sp->col_end && col_end > sp->col_start) return true;
    }
    return false;
}

// Replaces each misspelled word whose start is in [a, b) on `row` with its top
// suggestion, right-to-left so earlier columns stay valid. Assumes the caller
// already pushed one undo entry. Returns how many words were changed.
int ed_fix_spelling_in_line_span(EditorState *e, int row, int a, int b, const OrgLiteralSpanList *literal) {
    if (row < 0 || row >= (int)ed_buf(e)->lines.len) return 0;
    Str *line = &ed_buf(e)->lines.items[(size_t)row];
    SpellTokList toks = TokenizeSpellWords(str_view(line), a, b);
    int count = 0;
    for (size_t k = toks.len; k-- > 0;) {
        const SpellTok *t = &toks.items[k];
        if (!spell_is_misspelled(&e->spell_, str_view(&t->word))) continue;
        if (SpellWordIsLiteral(literal, row, t->start, t->word.len)) continue;
        StrList sugg = STRLIST_INIT;
        spell_suggest(&e->spell_, str_view(&t->word), 9, &sugg);
        if (sugg.len == 0) {
            strlist_free(&sugg);
            continue;
        }
        str_erase(line, (size_t)t->start, t->word.len);
        str_insert(line, (size_t)t->start, str_view(&sugg.items[0]));
        strlist_free(&sugg);
        count++;
    }
    spell_tok_list_free(&toks);
    return count;
}

int ed_fix_spelling_in_visual_selection(EditorState *e) {
    if (!spell_ready(&e->spell_) || !ed_has_visual_selection(e)) return 0;
    ed_push_undo(e);
    int total = 0;
    // Scanned once for the whole selection, not once per row: a block's
    // rows are only literal because of the `#+begin_` line above them, so
    // the answer is a property of the buffer rather than of a row.
    OrgLiteralSpanList literal = ed_buffer_literal_spans(e);
    if (ed_is_visual_block(e)) {
        int top, bottom, left, right;
        ed_visual_block_range(e, &top, &bottom, &left, &right);
        for (int r = top; r <= bottom; r++) {
            const int b = (right < 0) ? ed_line_len(e, r) : right + 1;
            total += ed_fix_spelling_in_line_span(e, r, left, b, &literal);
        }
    } else {
        CursorPos s, end;
        ed_visual_range(e, &s, &end);
        const bool linewise = (e->mode_ == EDITOR_MODE_VISUAL_LINE);
        for (int r = s.row; r <= end.row; r++) {
            const int a = (linewise || r > s.row) ? 0 : s.col;
            const int b = (linewise || r < end.row) ? ed_line_len(e, r) : end.col + 1;
            total += ed_fix_spelling_in_line_span(e, r, a, b, &literal);
        }
    }
    array_free(&literal);
    if (total > 0) ed_buf(e)->modified = true;
    ed_clamp_cursor(e);
    return total;
}

int ed_fix_spelling_word_under_cursor(EditorState *e) {
    if (!spell_ready(&e->spell_)) return 0;
    const CursorPos c = ed_cur_pane(e)->cursor;
    if (c.row < 0 || c.row >= (int)ed_buf(e)->lines.len) return 0;
    SpellTokList toks = TokenizeSpellWords(str_view(&ed_buf(e)->lines.items[(size_t)c.row]), 0, ed_line_len(e, c.row));
    // Only ever fixes a word the squiggle pass would have underlined: a
    // word inside a code block or an inline `=verbatim=` span is not
    // marked, so silently rewriting it on a keypress -- with nothing on
    // screen having claimed it was wrong -- would be a way to corrupt code
    // by accident. `zf` there reports nothing to fix, which is the truth.
    OrgLiteralSpanList literal = ed_buffer_literal_spans(e);
    int result = 0;
    for (size_t k = 0; k < toks.len; k++) {
        const SpellTok *t = &toks.items[k];
        const int end = t->start + (int)t->word.len;
        if (c.col < t->start || c.col > end) continue;  // cursor not on this word
        if (!spell_is_misspelled(&e->spell_, str_view(&t->word))) break;
        if (SpellWordIsLiteral(&literal, c.row, t->start, t->word.len)) break;
        StrList sugg = STRLIST_INIT;
        spell_suggest(&e->spell_, str_view(&t->word), 9, &sugg);
        if (sugg.len == 0) {
            strlist_free(&sugg);
            break;
        }
        ed_push_undo(e);
        Str *line = &ed_buf(e)->lines.items[(size_t)c.row];
        str_erase(line, (size_t)t->start, t->word.len);
        str_insert(line, (size_t)t->start, str_view(&sugg.items[0]));
        strlist_free(&sugg);
        ed_buf(e)->modified = true;
        ed_cur_pane(e)->cursor.col = t->start;
        ed_clamp_cursor(e);
        result = 1;
        break;
    }
    array_free(&literal);
    spell_tok_list_free(&toks);
    return result;
}

bool ed_spell_load(EditorState *e, StrView dict_path, StrView good_path, StrView wrong_path) {
    spell_set_personal_files(&e->spell_, good_path, wrong_path);
    Str dict = str_from(dict_path);
    const bool ok = spell_load_dictionary(&e->spell_, dict.ptr ? dict.ptr : "");
    str_free(&dict);
    return ok;
}

void ed_clamp_cursor(EditorState *e) { editor_normal_clamp_cursor(e); }
