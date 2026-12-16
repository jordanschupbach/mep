#include "ui_pane_internal.h"

void DrawPaneBorder(float x, float y, float w, float h, bool is_active) {
    const float top_thick = is_active ? 3.0f : 1.0f;
    const float side_thick = is_active ? 6.0f : 1.0f;
    const GfxColor border_color =
        is_active ? ResolveHlGroup(SV_LIT("BorderActive")) : ResolveHlGroup(SV_LIT("BorderInactive"));
    gfx_draw_rectangle((int)(x), (int)(y), (int)(w), (int)(top_thick), border_color);
    gfx_draw_rectangle((int)(x), (int)(y), (int)(side_thick), (int)(h), border_color);
    gfx_draw_rectangle((int)(x + w - side_thick), (int)(y), (int)(side_thick), (int)(h), border_color);
    gfx_draw_rectangle((int)(x), (int)(y + h - side_thick), (int)(w), (int)(side_thick), border_color);
}

// A small hand-drawn robot glyph (COLLAB_CURSORS_PLAN.md) for AI-agent
// participants -- raylib primitives, not a font glyph: the embedded icon
// font (icon_font_data.h) is a hard-subsetted ~59-glyph set with no robot
// codepoint in it, and regenerating it needs fonttools/pyftsubset (not
// available in this environment, and not worth a new build-time
// dependency for one icon -- confirmed with the user before building
// this instead). `pos` is the icon's top-left corner; `size` is its
// overall square footprint (head + antenna included).
/**
 * @brief Draws a small hand-drawn robot glyph (antenna, rounded head, two dot eyes) using raylib
 * primitives, for AI-agent participant chips.
 * @param pos Top-left corner of the icon's overall square footprint (antenna included).
 * @param size Side length of the icon's overall square footprint.
 * @param color Color to draw the icon in.
 */
void DrawRobotIcon(GfxVector2 pos, float size, GfxColor color) {
    const float antenna_h = size * 0.18f;
    const float head_y = pos.y + antenna_h;
    const float head_size = size - antenna_h;
    const float antenna_x = pos.x + size / 2.0f;

    gfx_draw_line_ex((GfxVector2){antenna_x, pos.y}, (GfxVector2){antenna_x, head_y}, fmaxf(1.0f, size * 0.06f), color);
    gfx_draw_circle((int)(antenna_x), (int)(pos.y), fmaxf(1.0f, size * 0.07f), color);

    gfx_draw_rectangle_rounded((GfxRectangle){pos.x, head_y, head_size, head_size}, 0.3f, 4, color);

    // Eyes: two small dark dots punched through the head, so they read
    // clearly against the head's own (participant-identity) color rather
    // than needing a second color parameter.
    const float eye_r = head_size * 0.09f;
    const float eye_y = head_y + head_size * 0.42f;
    gfx_draw_circle((int)(pos.x + head_size * 0.32f), (int)(eye_y), eye_r, (GfxColor){0, 0, 0, 255});
    gfx_draw_circle((int)(pos.x + head_size * 0.68f), (int)(eye_y), eye_r, (GfxColor){0, 0, 0, 255});
}

// Small vector "microphone" icon for the tab bar's speech-to-text
// recording indicator (bespoke-drawn, like DrawRobotIcon above, so it
// doesn't depend on the loaded font having a mic glyph): a rounded
// capsule head, a cradling stand, and a short base post/foot.
/**
 * @brief Draws a small hand-drawn microphone icon (rounded capsule head, cradling stand, base
 * post) using raylib primitives, for the tab bar's speech-to-text recording indicator.
 * @param pos Top-left corner of the icon's overall square footprint.
 * @param size Side length of the icon's overall square footprint.
 * @param color Color to draw the icon in.
 */
void DrawMicIcon(GfxVector2 pos, float size, GfxColor color) {
    const float capsule_w = size * 0.42f;
    const float capsule_h = size * 0.56f;
    const float capsule_x = pos.x + (size - capsule_w) / 2.0f;
    gfx_draw_rectangle_rounded((GfxRectangle){capsule_x, pos.y, capsule_w, capsule_h}, 1.0f, 6, color);

    const float stand_cx = capsule_x + capsule_w / 2.0f;
    const float stand_cy = pos.y + capsule_h * 0.78f;
    const float stand_r = capsule_w * 0.85f;
    const float stand_thick = fmaxf(1.0f, size * 0.07f);
    gfx_draw_ring((GfxVector2){stand_cx, stand_cy}, stand_r - stand_thick, stand_r, 0.0f, 180.0f, 16, color);

    gfx_draw_line_ex((GfxVector2){stand_cx, stand_cy + stand_r}, (GfxVector2){stand_cx, pos.y + size}, stand_thick,
                     color);
    gfx_draw_line_ex((GfxVector2){stand_cx - size * 0.18f, pos.y + size},
                     (GfxVector2){stand_cx + size * 0.18f, pos.y + size}, stand_thick, color);
}

// Small status badge overlaid on an AI agent's tab-bar chip
// (COLLAB_CURSORS_PLAN.md Phase 1g) -- a distinct shape/symbol per
// status, not color alone, so it stays legible in a static screenshot
// and for colorblind users. No badge at all for "" (idle/never
// reported) -- an agent that predates this feature, or hasn't called
// session.setStatus / made an edit yet, renders exactly as it did
// before this feature existed. `center` is the badge's own center, not
// the chip's -- callers position it (bottom-right corner of the chip).
/**
 * @brief Draws a small status badge (a distinct shape/symbol per status, plus a dark outline)
 * overlaid on an AI agent's tab-bar chip; draws nothing for an empty or "idle" status.
 * @param center Center point of the badge (not the chip's own center -- callers position this
 * at, e.g., the chip's bottom-right corner).
 * @param radius Radius of the badge.
 * @param status The agent's reported status string ("thinking", "writing", "awaiting_input",
 * or others handled further below; "" or "idle" draws nothing).
 */
void DrawAgentStatusBadge(GfxVector2 center, float radius, StrView status) {
    if (!status.len || sv_eq_cstr(status, "idle")) return;
    const int cx = (int)(center.x);
    const int cy = (int)(center.y);
    // Dark outline first so the badge pops against any of the chip's own
    // per-identity FNV-hash background color (ParticipantColor) behind
    // it, regardless of hue.
    gfx_draw_circle(cx, cy, radius + 1.5f, (GfxColor){0, 0, 0, 255});
    if (sv_eq_cstr(status, "thinking")) {
        // A slowly pulsing dot -- deliberating, no observable output yet.
        const float pulse = 0.6f + 0.4f * sinf((float)(gfx_get_time()) * 3.0f);
        GfxColor c = (GfxColor){255, 193, 7, 255};
        c.a = (unsigned char)(255 * pulse);
        gfx_draw_circle(cx, cy, radius, c);
    } else if (sv_eq_cstr(status, "writing")) {
        // A solid dot with a diagonal pencil-stroke through it -- actively
        // producing edits right now (set automatically by any
        // buffer.insertText/setLine/replaceLines call, see agent_rpc_methods.c).
        GfxColor c = (GfxColor){76, 175, 80, 255};
        gfx_draw_circle(cx, cy, radius, c);
        const float r = radius * 0.6f;
        gfx_draw_line_ex((GfxVector2){center.x - r, center.y + r}, (GfxVector2){center.x + r, center.y - r},
                         fmaxf(1.0f, radius * 0.28f), (GfxColor)GFX_WHITE_INIT);
    } else if (sv_eq_cstr(status, "awaiting_input")) {
        // A question mark -- needs the human to respond to something
        // (elsewhere, in the agent's own conversation -- not observable
        // by mep itself, always explicitly reported via session.setStatus).
        GfxColor c = (GfxColor){229, 57, 53, 255};
        gfx_draw_circle(cx, cy, radius, c);
        const char *q = "?";
        const float qs = radius * 1.7f;
        const GfxVector2 qsz = gfx_measure_text_ex(g_font, q, qs, 0);
        gfx_draw_text_ex(g_font, q, (GfxVector2){center.x - qsz.x / 2.0f, center.y - qsz.y / 2.0f}, qs, 0,
                         (GfxColor)GFX_WHITE_INIT);
    } else if (sv_eq_cstr(status, "done")) {
        // A checkmark -- finished whatever it was doing.
        GfxColor c = (GfxColor){66, 165, 245, 255};
        gfx_draw_circle(cx, cy, radius, c);
        GfxVector2 p1 = {center.x - radius * 0.5f, center.y};
        GfxVector2 p2 = {center.x - radius * 0.1f, center.y + radius * 0.45f};
        GfxVector2 p3 = {center.x + radius * 0.55f, center.y - radius * 0.4f};
        const float t = fmaxf(1.0f, radius * 0.28f);
        gfx_draw_line_ex(p1, p2, t, (GfxColor)GFX_WHITE_INIT);
        gfx_draw_line_ex(p2, p3, t, (GfxColor)GFX_WHITE_INIT);
    }
}

bool RunButtonSupportsExtension(StrView ext) {
    static const char *const kExts[] = {
        "py",   "r",      "R",   "c",    "cpp",   "cc",   "cxx", "org",   "tex",  "Rmd",  "rmd",   "Rnw",
        "rnw",  "mepml",  "cs",  "f",    "for",   "f90",  "f95", "f03",   "f08",  "F",    "F90",   "d",
        "kt",   "kts",    "hs",  "jl",   "rb",    "lua",  "nim", "nix",   "m",    "sh",   "bash",  "js",
        "mjs",  "cjs",    "ts",  "mts",  "clj",   "cr",   "exs", "ex",    "erl",  "go",   "java",  "ml",
        "pl",   "pm",     "php", "rs",   "scala", "zig",  "scm", "ss",    "tcl",  "dart", "fish",  "groovy",
        "sql",  "g",      "gap", "mac",  "max",   "lisp", "lsp", "cl",    "vb",   "t",    "swift", "apl",
        "apls", "dyalog", "cob", "cbl",  "cobol", "COB",  "CBL", "COBOL", "pas",  "pp",   "lpr",   "dpr",
        "adb",  "zsh",    "bb",  "cljc", "jsx",   "tsx",  "cts", "nims",  "just", "mm",   "pro",   "prolog"};

    for (size_t i = 0; i < sizeof kExts / sizeof kExts[0]; ++i)
        if (sv_eq_cstr(ext, kExts[i])) return true;
    return false;
}
typedef enum { ADD_CODE, ADD_MARKDOWN, RUN_ALL, INTERRUPT, RESTART, CLEAR_OUTPUTS } NotebookAction;
typedef struct {
    int pane, buffer;
    NotebookAction action;
} NotebookClick;
static void notebook_click(void *ctx) {
    NotebookClick *c = ctx;
    switch (c->action) {
        case ADD_CODE:
        case ADD_MARKDOWN:
            ed_focus_pane_by_id(&g_editor, c->pane);
            ed_notebook_insert_cell(&g_editor, -1, true, c->action == ADD_CODE ? NB_CELL_CODE : NB_CELL_MARKDOWN);
            break;
        case RUN_ALL: ed_notebook_run_all(&g_editor, c->buffer); break;
        case INTERRUPT: ed_notebook_interrupt(&g_editor, c->buffer); break;
        case RESTART: ed_notebook_restart_kernel(&g_editor, c->buffer); break;
        case CLEAR_OUTPUTS: ed_notebook_clear_outputs(&g_editor, c->buffer, -1); break;
    }
}
void DrawNotebookToolbar(const Pane *pane, float x, float ty, float w, float th) {
    const int buffer_id = pane->buffer_id;
    const int pane_id = pane->id;
    const float font_size = MenuFontSize();
    gfx_draw_rectangle((int)(x), (int)(ty), (int)(w), (int)(th), ResolveHlGroup(SV_LIT("MenuBar")));
    gfx_draw_rectangle((int)(x), (int)(ty + th - 1.0f), (int)(w), 1, ResolveHlGroup(SV_LIT("Border")));
    const GfxVector2 mouse = gfx_get_mouse_position();
    const float bh = th - 8.0f;
    const float by = ty + 4.0f;

    const bool rmd = ed_is_rmd_notebook(&g_editor, buffer_id);
    const struct {
        const char *label, *color;
        NotebookAction action;
    } buttons[] = {{rmd ? "+ Chunk" : "+ Code", "Green", ADD_CODE},
                   {"+ Markdown", "Purple", ADD_MARKDOWN},
                   {"Run All", "Cyan", RUN_ALL},
                   {"Interrupt", "Yellow", INTERRUPT},
                   {"Restart", "Red", RESTART},
                   {"Clear", "Comment", CLEAR_OUTPUTS}};
    float bx = x + 6;
    for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; ++i) {
        if (rmd && buttons[i].action == ADD_MARKDOWN) continue;
        StrView label = sv_from_cstr(buttons[i].label), color = sv_from_cstr(buttons[i].color);
        float bw = MeasureUiText(label, font_size) + 14;
        if (bx + bw > x + w - 4) break;
        GfxRectangle r = {bx, by, bw, bh};
        bool hov = PointInRect(mouse, &r);
        gfx_draw_rectangle_rounded(
            r, 0.3f, 4,
            gfx_fade(ResolveHlGroup(hov ? SV_LIT("MenuHighlight") : SV_LIT("Comment")), hov ? 0.9f : 0.12f));
        gfx_draw_rectangle_rounded_lines(r, 0.3f, 4, gfx_fade(ResolveHlGroup(color), 0.55f));
        DrawUiText(label, (GfxVector2){r.x + 7, by + (bh - font_size) / 2}, font_size,
                   ResolveHlGroup(hov ? SV_LIT("Normal") : color), false);
        NotebookClick click = {pane_id, buffer_id, buttons[i].action};
        RegisterClickRegion(r, ui_action_with_data(notebook_click, &click, sizeof click));
        bx += bw + 6;
    }
}
static void focus_terminal(void *ctx) {
    ed_mepml_terminal_focus(&g_editor, *(int *)ctx);
}
typedef struct {
    int pane, buffer;
} ExecClick;
static void focus_exec(void *ctx) {
    ExecClick *c = ctx;
    ed_focus_pane_by_id(&g_editor, c->pane);
    ed_exec_app_focus(&g_editor, c->buffer);
}
void DrawMepmlTerminal(int run_id, float x, float y, float h) {
    const EditorTerminalSession *sess = ed_mepml_terminal_session(&g_editor, run_id);
    if (!sess || !sess->vterm) return;
    const float grid_w = (float)(vt_cols(sess->vterm)) * g_char_width;
    const GfxRectangle rect = {x - 2.0f, y, grid_w + 4.0f, h};
    // The terminal's own paper: its default background, a shade off the page.
    gfx_draw_rectangle((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                       ResolveHlGroup(SV_LIT("NormalBg")));
    gfx_draw_rectangle((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                       gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.06f));
    DrawTerminalGrid(sess, x, y, grid_w, h);
    const bool focused = ed_mepml_terminal_focused(&g_editor) == run_id;
    gfx_draw_rectangle_lines((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                             focused ? ResolveHlGroup(SV_LIT("Accent"))
                                     : gfx_fade(ResolveHlGroup(SV_LIT("Border")), 0.6f));
    // A click hands it the keyboard (Ctrl-\ Ctrl-N gives it back).
    RegisterClickRegionOnTop(rect, ui_action_with_data(focus_terminal, &run_id, sizeof run_id));
}

/**
 * @brief Draws a program's own picture over its area, when mep is what draws it (nothing, for a window the windowing
 * system shows).
 * @param app The program (null: none).
 * @param full Its whole area.
 * @param clip The part of mep's window it may cover.
 */
void DrawEmbeddedFrame(GuiEmbedApp *app, const GuiEmbedRect *full, const GfxRectangle *clip) {
    const double now = gfx_get_time();

    for (size_t i = 0; i < intmap_len(&g_embedded_frames);) {
        EmbeddedFrameTexture *old = intmap_value_at(&g_embedded_frames, i);
        if (now - old->used > 5.0) {
            gfx_unload_texture(old->tex);
            intmap_remove(&g_embedded_frames, intmap_key_at(&g_embedded_frames, i), NULL);
        } else
            ++i;
    }
    if (!app || !gui_embed_app_drawn_by_mep(app)) return;
    uint64_t version = 0;
    const GuiEmbedSnapshot *frame = gui_embed_app_live_frame(app, &version);
    if (!frame) return;
    bool fresh;
    EmbeddedFrameTexture *e = intmap_put(&g_embedded_frames, (uintptr_t)app, &fresh);
    if (fresh) *e = (EmbeddedFrameTexture){0};
    e->used = now;
    if (e->tex.id == 0 || e->tex.width != frame->width || e->tex.height != frame->height) {
        if (e->tex.id != 0) gfx_unload_texture(e->tex);
        GfxImage img = {frame->rgba, frame->width, frame->height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
        e->tex = gfx_load_texture_from_image(img);
        e->version = version;
    } else if (version != e->version) {
        gfx_update_texture(e->tex, frame->rgba);
        e->version = version;
    }
    // Only the part inside the pane: a texture is not clipped by itself.
    const float x0 = fmaxf((float)(full->x), clip->x), y0 = fmaxf((float)(full->y), clip->y);
    const float x1 = fminf((float)((float)full->x + fminf((float)full->w, (float)frame->width)), clip->x + clip->width);
    const float y1 =
        fminf((float)((float)full->y + fminf((float)full->h, (float)frame->height)), clip->y + clip->height);
    if (x1 <= x0 || y1 <= y0) return;
    gfx_draw_texture_rec(e->tex, (GfxRectangle){x0 - (float)(full->x), y0 - (float)(full->y), x1 - x0, y1 - y0},
                         (GfxVector2){x0, y0}, (GfxColor)GFX_WHITE_INIT);
}

/**
 * @brief Draws the area a mepml exec-gui block's program window sits in, and puts the window there.
 * @param run_id The GUI run.
 * @param x The text column's left edge.
 * @param y The first reserved row's top.
 * @param w The width available (the program's window fills it unless the block sets cols=).
 * @param h The reserved rows' height.
 * @param clip The pane's text area: the window is clipped to it.
 */
void DrawMepmlGui(int run_id, float x, float y, float w, float h, const GfxRectangle *clip) {
    MepmlGuiView view = {0};
    if (!ed_mepml_gui_view_of(&g_editor, run_id, &view)) return;
    const float gw = view.cols > 0 ? fminf(w, (float)(view.cols) * g_char_width) : w;
    const GfxRectangle rect = {x - 2.0f, y, gw + 4.0f, h};
    gfx_draw_rectangle((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                       gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.08f));
    if (view.status.len) {
        const GfxVector2 ts = gfx_measure_text_ex(g_font, str_cstr(&view.status), g_font_size, 0.0f);
        gfx_draw_text_ex(
            g_font, str_cstr(&view.status),
            (GfxVector2){rect.x + fmaxf(8.0f, (rect.width - ts.x) / 2.0f), rect.y + (rect.height - ts.y) / 2.0f},
            g_font_size, 0.0f, ResolveHlGroup(SV_LIT("MutedFg")));
    }
    // The program's own window covers the inside of the frame.
    const GuiEmbedRect full = {(int)(x), (int)(y) + 1, (int)(gw), (int)(h)-2};
    const GuiEmbedRect pane_clip = {(int)(clip->x), (int)(clip->y), (int)(clip->width), (int)(clip->height)};
    ed_mepml_gui_place(&g_editor, run_id, &full, &pane_clip);
    DrawEmbeddedFrame(ed_mepml_gui_app_of(&g_editor, run_id), &full, clip);
    gfx_draw_rectangle_lines((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                             view.focused ? ResolveHlGroup(SV_LIT("Accent"))
                                          : gfx_fade(ResolveHlGroup(SV_LIT("Border")), 0.6f));
    // A click on it (mep sees clicks there until the program has the
    // keyboard) hands it the keyboard.
    if (view.shown) RegisterClickRegionOnTop(rect, ui_action_with_data(focus_terminal, &run_id, sizeof run_id));
    mepml_gui_view_free(&view);
}

/**
 * @brief Draws an :exec pane (ed_open_exec_in_place): the program's own window over its text area, or what is
 * happening while there is none.
 * @param pane The pane.
 * @param view What the editor says about it (ed_exec_app_view_of).
 * @param x The content area's left edge.
 * @param y The content area's top.
 * @param w The content area's width.
 * @param h The content area's height.
 */
void DrawExecAppPane(const Pane *pane, const ExecAppView *view, float x, float y, float w, float h) {
    const GfxRectangle rect = {x, y, w, h};
    gfx_draw_rectangle((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                       ResolveHlGroup(SV_LIT("NormalBg")));
    gfx_draw_rectangle((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                       gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.08f));
    if (view->status.len) {
        const GfxVector2 ts = gfx_measure_text_ex(g_font, str_cstr(&view->status), g_font_size, 0.0f);
        gfx_draw_text_ex(
            g_font, str_cstr(&view->status),
            (GfxVector2){rect.x + fmaxf(8.0f, (rect.width - ts.x) / 2.0f), rect.y + (rect.height - ts.y) / 2.0f},
            g_font_size, 0.0f, ResolveHlGroup(SV_LIT("MutedFg")));
    }
    // The program's window covers the whole area, inside a one-pixel frame
    // that shows whether it has the keyboard.
    const GuiEmbedRect full = {(int)(x) + 1, (int)(y) + 1, (int)(w)-2, (int)(h)-2};
    ed_exec_app_place(&g_editor, pane->buffer_id, &full, &full);
    DrawEmbeddedFrame(ed_exec_app_of(&g_editor, pane->buffer_id), &full,
                      &(GfxRectangle){(float)(full.x), (float)(full.y), (float)(full.w), (float)(full.h)});
    gfx_draw_rectangle_lines((int)(rect.x), (int)(rect.y), (int)(rect.width), (int)(rect.height),
                             view->focused ? ResolveHlGroup(SV_LIT("Accent"))
                                           : gfx_fade(ResolveHlGroup(SV_LIT("Border")), 0.6f));
    // A click on it (mep sees clicks there until the program has the
    // keyboard) focuses the pane and hands the program the keyboard.
    if (view->shown && !view->focused) {
        ExecClick c = {pane->id, pane->buffer_id};
        RegisterClickRegionOnTop(rect, ui_action_with_data(focus_exec, &c, sizeof c));
    }
}
