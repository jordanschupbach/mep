// Native driver for the C editor.
#include "driver.h"
#include "startup.h"
#include "embedded_fonts.h"
#include "base/thread.h"
#include "pres_doc.h"
#include "lua.h"
#include "lauxlib.h"

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define MEP_SANITIZER_BUILD 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define MEP_SANITIZER_BUILD 1
#endif
#endif

EditorState g_editor;
#if !defined(__EMSCRIPTEN__)
WindowState g_window_state = {kInitialWidth, kInitialHeight, true, kDefaultFontSize};
WindowState g_window_state_written;
WindowState g_window_state_last;

bool SameWindowState(const WindowState *a, const WindowState *b) {
    return a->width == b->width && a->height == b->height && a->maximized == b->maximized &&
           a->font_size == b->font_size;
}

void TickWindowStatePersistence(void) {
    if (!g_window_state_persist) return;
    int width = gfx_get_screen_width(), height = gfx_get_screen_height();
    if (!persist_valid_window_size(width, height)) return;

    // Preserve the unmaximized dimensions when saving a maximized window.
    g_window_state.maximized = gfx_is_window_maximized();
    if (!g_window_state.maximized) {
        g_window_state.width = width;
        g_window_state.height = height;
    }
    g_window_state.font_size = g_font_size;
    double now = gfx_get_time();
    if (!g_window_state_primed || !SameWindowState(&g_window_state, &g_window_state_last)) {
        g_window_state_primed = true;
        g_window_state_last = g_window_state;
        g_window_state_settled_since = now;
        return;
    }
    if (SameWindowState(&g_window_state, &g_window_state_written) || now - g_window_state_settled_since < 0.5) return;
    Str dir = persist_data_dir();
    if (persist_write_window_state(str_view(&dir), &g_window_state)) g_window_state_written = g_window_state;
    str_free(&dir);
}

Str ConfigFilePath(void) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return str_printf("%s/mep/init.lua", xdg);
    const char *home = getenv("HOME");
    if (home && *home) return str_printf("%s/.config/mep/init.lua", home);
    return (Str){0};
}
#endif

MenuList g_menus;
UiFloatList g_menu_starts, g_menu_widths;
SidebarGroupTabRectList g_sidebar_group_tab_rects;
LinkHintRectList g_link_hint_rects;
HtmlClickRectList g_html_click_rects;
HintTargetList g_hint_targets;
Str g_hint_typed;
PanePickTargetList g_pane_pick_targets;
Str g_pane_pick_path;
PendingGanttRasterExport g_pending_gantt_raster_export = PENDING_GANTT_RASTER_EXPORT_INIT;
PaneDragState g_pane_drag = PANE_DRAG_STATE_INIT;
IntMap g_toast_preview_textures = UI_INTMAP_INIT(GfxTexture2D);
IntMap g_html_max_content = UI_INTMAP_INIT(float);
IntMap g_html_media_playback = UI_INTMAP_INIT(HtmlMediaPlayback);
IntMap g_embedded_frames = UI_INTMAP_INIT(EmbeddedFrameTexture);

void ui_state_init_globals(void) {
    ed_init(&g_editor);
    g_ui_editor = &g_editor;
}

float GetCharWidthPx(void) { return g_char_width; }
float GetFontSizePx(void) { return g_font_size; }
bool MathRenderFastPng(StrView body, float px, StrView path) { return RenderMathFastPng(body, px, path); }

void SetFontSizePx(float px) {
    PreviewFontSize(px);
    RecomputeMenuLabelLayout();
}

void InvalidateOrgInlineImageTexture(StrView path) {
    EvictOrgInlineImageTexture(path);
    ed_inline_video_invalidate(&g_editor, path);
}

static FILE *trace_file;

static void trace_log(int level, const char *text, va_list args) {
    if (!trace_file) return;
    const char *prefix = "";
    switch (level) {
        case GFX_LOG_TRACE: prefix = "TRACE: "; break;
        case GFX_LOG_DEBUG: prefix = "DEBUG: "; break;
        case GFX_LOG_INFO: prefix = "INFO: "; break;
        case GFX_LOG_WARNING: prefix = "WARNING: "; break;
        case GFX_LOG_ERROR: prefix = "ERROR: "; break;
        case GFX_LOG_FATAL: prefix = "FATAL: "; break;
        default: break;
    }
    fputs(prefix, trace_file);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
    vfprintf(trace_file, text, args);
#pragma GCC diagnostic pop
    fputc('\n', trace_file);
}

static void setup_trace(void) {
    Str dir = persist_data_dir();
    if (dir.len) {
        Str path = str_printf("%s/mep.log", str_cstr(&dir));
        trace_file = fopen(str_cstr(&path), "w");
        if (trace_file) {
            gfx_set_trace_log_callback(trace_log);
            printf("mep: logging to %s\n", str_cstr(&path));
        }
        str_free(&path);
    }
    str_free(&dir);
}

static int measure_html(void *ctx, StrView html, StrView base_dir, int cols) {
    (void)ctx;
    return MeasureMepmlHtml(html, base_dir, cols);
}

static bool math_picture(void *ctx, StrView tex, bool display, double pt, MepmlMathPicture *out) {
    (void)ctx;
    return RenderMathPicture(tex, display, pt, out);
}

static bool pres_picture(void *ctx, StrView tex, double pt, Str *png, double *width, double *height) {
    MepmlMathPicture pic = {0};
    if (!math_picture(ctx, tex, true, pt, &pic)) {
        str_free(&pic.png);
        return false;
    }
    str_free(png);
    *png = pic.png;
    *width = pic.width_pt;
    *height = pic.height_pt;
    return true;
}

static LuaEnvState *start_lua(void) {
    static LuaEnvState env;
    lua_env_init(&env, &g_editor);
    lua_bind_register(env.L);
    ed_set_lua_env(&g_editor, &env);
    return &env;
}

#if !defined(__EMSCRIPTEN__)
// Pass paths directly as Lua arguments. Quotes, backslashes and newlines
// in filenames must not be interpreted as source.
static int run_lua(const char *path) {
    lua_State *L = start_lua()->L;
    lua_getglobal(L, "dofile");
    lua_pushstring(L, path);
    if (lua_pcall(L, 1, 0, 0) == LUA_OK) return 0;
    fprintf(stderr, "mep --run-lua: %s\nmep --run-lua: %s did not run cleanly\n",
            luaL_tolstring(L, -1, NULL), path);
    return 1;
}

static int export_org(const char *input, const char *output) {
    LuaEnvState *env = start_lua();
    if (!lua_env_do_string(env, kBuiltinEditHooks) || !lua_env_do_string(env, kBuiltinSyntax) ||
        !lua_env_do_string(env, kBuiltinOrgExport)) {
        fprintf(stderr, "mep --export-org: could not load the Org exporter\n");
        return 1;
    }
    lua_State *L = env->L;
    lua_getglobal(L, "mep");
    lua_getfield(L, -1, "org_export_html_file");
    lua_pushstring(L, input);
    lua_pushstring(L, output);
    if (lua_pcall(L, 2, 2, 0) == LUA_OK && lua_toboolean(L, -2)) return 0;
    fprintf(stderr, "mep --export-org: %s\n", luaL_tolstring(L, -1, NULL));
    return 1;
}

static double idle_wait(void) {
    static double last_input, last_activity;
    static unsigned long last_epoch;
    static int frames_due;
    double now = gfx_get_time();
    if (gfx_events_this_frame()) last_input = now;
    unsigned long epoch = activity_epoch();
    // Whatever happened is drawn by the next frame, and once more for what a
    // frame lays out for the one after it. More would keep mep drawing flat out
    // beside anything that updates steadily (a spinner in a terminal); the next
    // thing to happen ends the wait at once.
    if (epoch != last_epoch) {
        last_epoch = epoch;
        last_activity = now;
        frames_due = 2;
    }
    int fps = ed_idle_fps(&g_editor);
    if (fps <= 0 || ed_wants_full_frame_rate(&g_editor)) return 0;
    if (now - last_input < 1.0) return 0;
    if (frames_due > 0) {
        frames_due--;
        return 0;
    }
    if (fps > 2 && now - last_input > 10.0 && now - last_activity > 10.0 && !ed_terminal_run_timer_active(&g_editor))
        fps = 2;
    return 1.0 / (double)fps;
}

static void restore_window(int argc, char **argv) {
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "--no-session")) g_window_state_persist = false;
    if (!g_window_state_persist) return;
    Str dir = persist_data_dir();
    if (persist_read_window_state(str_view(&dir), &g_window_state)) {
        g_window_state_written = g_window_state;
        if (g_window_state.font_size <= 0.0f) g_window_state.font_size = kDefaultFontSize;
        g_font_size = g_window_state.font_size;
    }
    str_free(&dir);
}

static bool restore_project(int argc, char **argv, LuaEnvState *lua) {
    const char *file = "", *project = getenv("MEP_PROJECT");
    if (!project) project = "";
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "--project") && i + 1 < argc) project = argv[++i];
        else if (!strncmp(a, "--project=", 10)) project = a + 10;
        else if (!strcmp(a, "--no-session")) ed_set_session_persistence(&g_editor, false);
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            printf("usage: mep [--project <dir>] [--no-session] [file]\n"
                        "       mep --export-org <in.org> <out.html>\n"
                        "       mep --run-mepml [options] <file.mepml>...\n"
                        "  --project <dir>  open <dir> as the project (default: the current directory;\n"
                        "                   $MEP_PROJECT is honoured too)\n"
                        "  --no-session     neither restore nor save the project's workspaces/tabs,\n"
                        "                   nor the window size and zoom\n"
                        "  --export-org     render one Org file to standalone HTML and exit, with no\n"
                        "                   window (what `just help` runs over help/*.org)\n"
                        "  --run-mepml      run every code block of mepml documents, as C-c C-c does,\n"
                        "                   with no window, and write their results (--run-mepml -h)\n");
            return false;
        } else if (!*file) file = a;
    }
    if (*project && !ed_reroot_initial_project(&g_editor, sv_from_cstr(project)))
        fprintf(stderr, "mep: not a directory: %s\n", project);
    if (*file) {
        ed_load_file(&g_editor, sv_from_cstr(file), false);
        ed_drop_unused_initial_buffer(&g_editor);
    }
    Str config = ConfigFilePath();
    FILE *f = config.len ? fopen(str_cstr(&config), "rb") : NULL;
    if (f) {
        fclose(f);
        lua_env_do_string(lua, "if mep.settings_before_config then mep.settings_before_config() end");
        lua_env_do_file(lua, str_cstr(&config));
    }
    str_free(&config);
    lua_env_do_string(lua, "if mep.settings_after_config then mep.settings_after_config() end");
    if (ed_restore_workspaces(&g_editor)) {
        int id = ed_active_project(&g_editor)->id;
        if (*project) {
            ed_restore_workspace_state(&g_editor, id, *file != 0, ed_restore_layouts(&g_editor));
            lua_env_do_string(lua, *file ? "mep.project_apply_default_layout_to_empty_workspaces(true)" :
                                           "mep.project_apply_default_layout_to_empty_workspaces(false)");
        } else ed_restore_folds_only(&g_editor, id);
    }
    ed_project_detect_git(&g_editor, ed_active_project(&g_editor)->id);
    return true;
}
#endif

int main(int argc, char **argv) {
    ui_state_init_globals();
    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);
    ed_set_svg_font(&g_editor, kLiberationSansRegularBytes.data, kLiberationSansRegularBytes.size);
#if !defined(__EMSCRIPTEN__)
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "--run-mepml")) return RunHeadlessMepml(argc - i - 1, argv + i + 1);
    for (int i = 1; i + 2 < argc; ++i) {
        if (!strcmp(argv[i], "--export-org")) return export_org(argv[i+1], argv[i+2]);
        if (!strcmp(argv[i], "--cad-export")) return RunHeadlessCadExport(argv[i+1], argv[i+2]);
    }
    for (int i = 1; i + 1 < argc; ++i)
        if (!strcmp(argv[i], "--run-lua")) return run_lua(argv[i+1]);
    for (int i = 1; i + 1 < argc; ++i)
        if (!strcmp(argv[i], "--cad-fem") || !strcmp(argv[i], "--fem-solve"))
            return RunHeadlessCadFem(argv[i+1], i + 2 < argc ? argv[i+2] : NULL);
#endif
    setup_trace();
#if !defined(__EMSCRIPTEN__)
    restore_window(argc, argv);
    StartFontBakesAsync(IconFontBaseSize());
    ed_compile_builtin_scripts_async();
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);
#endif
#endif
    ed_apply_theme(&g_editor, SV_LIT("mep-dark"));
    gfx_set_window_resizable();
#if defined(__EMSCRIPTEN__)
    gfx_init_window(kInitialWidth, kInitialHeight, "mep");
#else
    gfx_init_window(g_window_state.width, g_window_state.height, "mep");
#endif
    gfx_set_exit_key(GFX_KEY_NONE);
#if defined(__EMSCRIPTEN__)
    ApplyFontSize(kDefaultFontSize);
#else
    if (g_window_state.maximized) gfx_maximize_window();
    ApplyFontSize(g_font_size);
#endif
    LoadOfficeFonts();
    LoadMathFonts();
    ed_set_html_measure_hook(&g_editor, (EditorHtmlMeasureCallback){.fn = measure_html});
    mepml_set_math_picture_renderer(math_picture, NULL);
    pres_set_math_picture_renderer(pres_picture, NULL);
    BuildMenus();
    RecomputeMenuLabelLayout();
    LuaEnvState *lua = start_lua();
    Str dictionary = DashboardAssetPath("spell/en_US.words");
    ed_load_builtin_scripts(&g_editor, lua, str_view(&dictionary));
    str_free(&dictionary);
#if defined(__EMSCRIPTEN__)
    (void)argc;
    (void)argv;
    emscripten_set_main_loop(UpdateDrawFrame, 0, 0);
#else
    if (!restore_project(argc, argv, lua)) return 0;
    agent_rpc_start();
    agent_ui_init(gfx_get_native_window_handle());
    ed_set_native_window_handle(&g_editor, gfx_get_native_window_handle());
    RegisterUiAutomationMethods();
    RegisterModel3DAgentMethods();
    gfx_set_target_fps(ed_max_fps(&g_editor));
    bool profile = getenv("MEP_PDF_PROF") != NULL;
    int frame = 0;
    while (!gfx_window_should_close() && !ed_should_quit(&g_editor)) {
        int64_t start = profile ? time_monotonic_ns() : 0;
        UpdateDrawFrame();
        if (profile) {
            double ms = (double)(time_monotonic_ns() - start) / 1e6;
            if (ms > 100.0) fprintf(stderr, "[PDFPROF] frame %d: %.0f ms\n", frame, ms);
            ++frame;
        }
        TickWindowStatePersistence();
        double wait = idle_wait();
        if (wait > 0) gfx_wait_events(wait, activity_wake_fd());
        activity_drain_wakes();
    }
    ed_save_all_workspace_state(&g_editor);
    if (g_window_state_persist) {
        Str dir = persist_data_dir();
        persist_write_window_state(str_view(&dir), &g_window_state);
        str_free(&dir);
    }
    ClearMepmlHtmlCache();
    ClearHtmlSvgLabels();
    ClearHtmlRemoteImages();
    ClearHtmlMediaPlayback();
    intmap_free(&g_html_max_content);
    ed_shutdown_media(&g_editor);
    job_manager_shutdown_all(500);
    tcp_manager_shutdown_all();
    agent_rpc_stop();
    gfx_unload_font(g_font);
    gfx_close_window();
#if !defined(MEP_SANITIZER_BUILD)
    fflush(NULL);
    _exit(0);
#endif
#endif
    return 0;
}
