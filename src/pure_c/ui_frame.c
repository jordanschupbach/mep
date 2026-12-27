#include "ui_state.h"
#include "embedded_fonts.h"
#include "base/thread.h"

#ifdef __EMSCRIPTEN__
EM_JS(void, mep_js_request_native_quit, (), {
    if (window.mepQuit) window.mepQuit();
});
#endif

static void refresh_glyphs(void) {
    static unsigned long seen;
    static TtFontInfo face;
    static bool initialized, valid;
    unsigned long generation = ed_mepml_glyph_generation(&g_editor);
    if (seen != generation) {
        seen = generation;
        if (!initialized) {
            valid = tt_init_font(&face, kJetBrainsMonoRegularBytes.data, (int)kJetBrainsMonoRegularBytes.size, 0);
            initialized = true;
        }
        EdIntList glyphs = ed_mepml_glyphs(&g_editor);
        bool added = false;
        for (size_t i = 0; i < glyphs.len; ++i) {
            int cp = glyphs.items[i];
            if (cp < 0x80 || IsIconCodepoint(cp) || IsSymbolCodepoint(cp) || IsMathCodepoint(cp)) continue;
            if (!valid || !tt_find_glyph_index(&face, cp)) continue;
            AddMathExtraCodepoint(cp);
            added = true;
        }
        array_free(&glyphs);
        if (added) BakeMathFont();
    }
    if (g_math_rebake_pending) {
        g_math_rebake_pending = false;
        BakeMathFont();
    }
}

static void begin_pane_pick(void) {
    if (g_pane_pick_active) return;
    Str path = {0};
    if (!ed_take_pane_pick_request(&g_editor, &path)) return;
    int active = ed_active_pane_id(&g_editor);
    for (size_t i = 0; i < g_pane_screen_rects.len; ++i) {
        int id = g_pane_screen_rects.items[i].pane_id;
        if (id == active) continue;
        PanePickTarget target = {.pane_id = id};
        str_push(&target.label, (char)('a' + (int)g_pane_pick_targets.len));
        array_push(&g_pane_pick_targets, target);
    }
    if (g_pane_pick_targets.len <= 1) {
        if (g_pane_pick_targets.len) ed_focus_pane_by_id(&g_editor, g_pane_pick_targets.items[0].pane_id);
        CancelPanePick();
        ed_load_file(&g_editor, str_view(&path), false);
        str_free(&path);
    } else {
        str_free(&g_pane_pick_path);
        g_pane_pick_path = path;
        g_pane_pick_active = true;
        while (gfx_get_char_pressed() > 0) {}
    }
}

static double since_ms(int64_t start) { return (double)(time_monotonic_ns() - start) / 1e6; }

#define TIMED(label, stmt) do { \
    int64_t before = profile ? time_monotonic_ns() : 0; \
    stmt; \
    if (profile) { \
        double duration = since_ms(before); \
        if (duration > 500.0) fprintf(stderr, "[PDFPROF] %s: %.0f ms\n", label, duration); \
    } \
} while (0)

void UpdateDrawFrame(void) {
    static int profile = -1;
    if (profile < 0) profile = getenv("MEP_PDF_PROF") != NULL;
    int64_t start = time_monotonic_ns();
    FrameStats stats = {0};
    TIMED("JobManager::PollAll", job_manager_poll_all());
    ed_youtube_poll_offscreen(&g_editor);
    ed_inline_videos_tick(&g_editor);
    ed_mepml_video_reveal_tick(&g_editor);
    ed_mail_tick(&g_editor);
    TIMED("MepmlTerminalsTick", ed_mepml_terminals_tick(&g_editor));
    refresh_glyphs();
    ed_mepml_present_tick(&g_editor);
    TIMED("TcpJsonRpc::PollAll", tcp_manager_poll_all());
    TIMED("agent::PollOnce", agent_rpc_poll_once(&g_editor));
    TIMED("DrainUiInputQueue", DrainUiInputQueueOneStep());
    TIMED("PollTerminals", ed_poll_terminals(&g_editor));
    TIMED("ReapExitedTerminals", ed_reap_exited_terminals(&g_editor));
    ed_prune_expired_toasts(&g_editor, gfx_get_time());
    ed_set_now(&g_editor, gfx_get_time());
    LuaEnvState *lua = ed_lua(&g_editor);
    if (lua) {
        int64_t hooks = time_monotonic_ns();
        TIMED("Lua::RunFrameHooks", lua_env_run_frame_hooks(lua));
        stats.hooks_ms = since_ms(hooks);
    }
    TIMED("HandleFontSizeShortcuts", HandleFontSizeShortcuts());
    if (ed_consume_mod1_tap(&g_editor) && ed_menu_bar_tap_toggle_enabled(&g_editor)) ed_toggle_menu_bar(&g_editor);
    if (!ed_is_menu_bar_visible(&g_editor)) g_open_menu = -1;

    bool hint;
    if (!g_hint_mode_active && ModeAllowsHintTrigger(ed_current_mode(&g_editor)) && ed_is_mod1_down(&g_editor) &&
        gfx_is_key_pressed(GFX_KEY_F)) {
        CollectHintTargets();
        if (g_hint_targets.len) {
            g_hint_mode_active = true;
            while (gfx_get_char_pressed() > 0) {}
        }
        hint = g_hint_mode_active;
    } else hint = HandleHintModeInput();
    bool pick, pip, menu;
    TIMED("HandlePanePickInput", pick = !hint && HandlePanePickInput());
    TIMED("HandleYoutubePipInput", pip = !hint && !pick && HandleYoutubePipInput());
    TIMED("HandleMenuInput", menu = !hint && !pick && !pip && HandleMenuInput());
    UpdateWheelHoverTarget();
    if (!hint && !pick && !pip && !menu) TIMED("HandleInput", ed_handle_input(&g_editor));
    if (!g_hint_mode_active && ed_take_link_hint_request(&g_editor)) {
        CollectLinkHintTargets(ed_active_pane_id(&g_editor));
        if (g_hint_targets.len) g_hint_mode_active = true;
        else ed_set_status_message(&g_editor, SV_LIT("No links visible"));
    }
    begin_pane_pick();

    int64_t draw = time_monotonic_ns();
    g_frame_swap_ms = 0;
    TIMED("DrawEditor", DrawEditor());
    stats.swap_ms = g_frame_swap_ms;
    stats.draw_ms = since_ms(draw) - stats.swap_ms;
    ed_mepml_guis_end_frame(&g_editor);
    if (editor_html_count(&g_editor) || intmap_len(&g_html_media_playback)) SyncHtmlMediaPlayback();
    if (g_pending_gantt_raster_export.buffer_id >= 0) {
        ExportGanttRaster(g_pending_gantt_raster_export.buffer_id, str_cstr(&g_pending_gantt_raster_export.format));
        str_free(&g_pending_gantt_raster_export.format);
        g_pending_gantt_raster_export = (PendingGanttRasterExport)PENDING_GANTT_RASTER_EXPORT_INIT;
        g_clean_gantt_export_buffer = -1;
    }
    if (!hint && !menu) {
        TIMED("DispatchHtmlLinkClicks", DispatchHtmlLinkClicks());
        TIMED("DispatchChromeClicks", DispatchChromeClicks());
        TIMED("UpdatePaneMouseInteraction", UpdatePaneMouseInteraction());
        UpdateTerminalMouseInteraction();
        UpdateKanbanMouseInteraction();
        UpdateSheetMouseInteraction();
        UpdateGanttMouseInteraction();
        UpdateOfficeScrollbarInteraction();
    }
#ifdef __EMSCRIPTEN__
    if (ed_should_quit(&g_editor)) {
        mep_js_request_native_quit();
        emscripten_cancel_main_loop();
    }
#endif
    stats.work_ms = since_ms(start) - stats.swap_ms;
    stats.end = (double)time_monotonic_ns() / 1e9;
    stats.frames = ed_last_frame_stats(&g_editor)->frames + 1;
    ed_set_last_frame_stats(&g_editor, &stats);
}
