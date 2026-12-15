#include "ui_state.h"
#ifdef _WIN32
#include <windows.h>
#endif

Str DashboardAssetPath(const char *filename) {
    Str exe = {0};
#ifdef _WIN32
    wchar_t wide[32768];
    DWORD n = GetModuleFileNameW(NULL, wide, 32768);
    if (n > 0 && n < 32768) {
        char buf[4 * 32768];
        int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, (int)n, buf, (int)sizeof buf, NULL, NULL);
        if (bytes > 0) str_set(&exe, sv_make(buf, (size_t)bytes));
    }
#elif defined(__linux__)
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf);
    if (n > 0 && (size_t)n < sizeof buf) str_set(&exe, sv_make(buf, (size_t)n));
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t n = sizeof buf;
    if (!_NSGetExecutablePath(buf, &n)) str_append_cstr(&exe, buf);
#endif
    if (exe.len) {
        Str assets = path_join(path_dirname(path_dirname(str_view(&exe))), SV_LIT("share/mep/assets"));
        Str installed = path_join(str_view(&assets), sv_from_cstr(filename));
        str_free(&assets);
        str_free(&exe);
        if (fs_is_file(str_cstr(&installed))) return installed;
        str_free(&installed);
    }
#ifdef MEP_SOURCE_ASSETS_DIR
    return path_join(SV_LIT(MEP_SOURCE_ASSETS_DIR), sv_from_cstr(filename));
#else
    return path_join(SV_LIT("assets"), sv_from_cstr(filename));
#endif
}

PaneDropZone ComputePaneDropZone(GfxVector2 mouse, const GfxRectangle *rect) {
    float fx = fminf(1.0f, fmaxf(0.0f, (mouse.x - rect->x) / rect->width));
    float fy = fminf(1.0f, fmaxf(0.0f, (mouse.y - rect->y) / rect->height));
    float m = fx;
    PaneDropZone zone = PANE_DROP_ZONE_LEFT;
    if (1.0f - fx < m) { m = 1.0f - fx; zone = PANE_DROP_ZONE_RIGHT; }
    if (fy < m) { m = fy; zone = PANE_DROP_ZONE_TOP; }
    if (1.0f - fy < m) { m = 1.0f - fy; zone = PANE_DROP_ZONE_BOTTOM; }
    return m > 0.25f ? PANE_DROP_ZONE_CENTER : zone;
}

// Hit testing and drawing traverse the same visible children. Only the
// geometry pass receives mutable nodes for the draggable border handles.
static void walk_split(const SplitNode *node, SplitNode *mutable_node, GfxRectangle r, int active) {
    if (node->dir == SPLIT_LEAF) {
        if (node->pane.hidden) return;
        if (mutable_node) {
            PaneScreenRect screen = {node->pane.id, r};
            array_push(&g_pane_screen_rects, screen);
        } else DrawPane(&node->pane, r.x, r.y, r.width, r.height, node->pane.id == active);
        return;
    }
    VisibleSplitChildrenList vis = VisibleSplitChildren(node);
    bool vertical = node->dir == SPLIT_VERTICAL;
    float pos = vertical ? r.x : r.y;
    float span = vertical ? r.width : r.height;
    float end = pos + span;
    float avail = fmaxf(0, span - kPaneGapPx * (float)(vis.len ? vis.len - 1 : 0));
    for (size_t i = 0; i < vis.len; ++i) {
        VisibleSplitChild c = vis.items[i];
        bool last = i + 1 == vis.len;
        float size = avail * c.share;
        float next = last ? end : pos + size;
        GfxRectangle child = vertical ? (GfxRectangle){pos, r.y, next - pos, r.height}
                                      : (GfxRectangle){r.x, pos, r.width, next - pos};
        SplitNode *sub = node->children.items[c.index];
        walk_split(sub, mutable_node ? sub : NULL, child, active);
        if (mutable_node && !last && vis.items[i + 1].index == c.index + 1) {
            float grab = next + kPaneGapPx / 2.0f - kBorderGrabPx / 2.0f;
            float pair = size + kPaneGapPx + avail * vis.items[i + 1].share;
            PaneBorderRect border = {.node = mutable_node, .child_index = c.index, .vertical = vertical};
            border.grab_rect = vertical ? (GfxRectangle){grab, r.y, kBorderGrabPx, r.height}
                                        : (GfxRectangle){r.x, grab, r.width, kBorderGrabPx};
            border.pair_rect = vertical ? (GfxRectangle){pos, r.y, pair, r.height}
                                        : (GfxRectangle){r.x, pos, r.width, pair};
            array_push(&g_pane_border_rects, border);
        }
        pos = next + kPaneGapPx;
    }
    array_free(&vis);
}

void ComputePaneScreenRects(SplitNode *node, float x, float y, float w, float h) {
    walk_split(node, node, (GfxRectangle){x,y,w,h}, -1);
}

void DrawPaneTree(const SplitNode *node, float x, float y, float w, float h, int active) {
    walk_split(node, NULL, (GfxRectangle){x,y,w,h}, active);
}

const SplitNode *FindLeafNodeById(const SplitNode *node, int id) {
    if (node->dir == SPLIT_LEAF) return node->pane.id == id ? node : NULL;
    for (size_t i = 0; i < node->children.len; ++i) {
        const SplitNode *leaf = FindLeafNodeById(node->children.items[i], id);
        if (leaf) return leaf;
    }
    return NULL;
}

static void clear_pane_rects(void) {
    g_sidebar_row_rects.len = 0;
    g_sidebar_panel_rects.len = 0;
    g_sidebar_tab_rects.len = 0;
    for (size_t i = 0; i < g_sidebar_group_tab_rects.len; ++i) str_free(&g_sidebar_group_tab_rects.items[i].group);
    g_sidebar_group_tab_rects.len = 0;
    g_sidebar_border_rects.len = 0;
    g_sidebar_stack_rects.len = 0;
    g_pane_border_rects.len = 0;
    g_pane_tab_chip_rects.len = 0;
    g_pane_screen_rects.len = 0;
    ui_click_clear();
}

void DrawFloatPane(void) {
    if (!ed_is_float_pane_open(&g_editor)) return;
    clear_pane_rects();
    int w = (int)((float)gfx_get_screen_width() * 0.8f);
    int h = (int)((float)gfx_get_screen_height() * 0.8f);
    FloatFrame f = DrawFloatFrame(w < 400 ? 400 : w, h < 300 ? 300 : h, SV_LIT(""), -1, true);
    g_float_pane_rect = (GfxRectangle){(float)f.box_x, (float)f.box_y, (float)f.box_w, (float)f.box_h};
    DrawPane(ed_float_pane(&g_editor), (float)f.box_x + 4, (float)f.box_y + 4, (float)f.box_w - 8,
             (float)f.box_h - 8, ed_current_mode(&g_editor) != EDITOR_MODE_SIDEBAR);
}

void DrawSimpleTooltip(StrView text, float anchor_x, float below_y, float row_h) {
    if (!text.len) return;
    Str label = str_from(text);
    float size = MenuFontSize();
    float tw = gfx_measure_text_ex(g_font, str_cstr(&label), size, 0).x;
    GfxRectangle r = {anchor_x - tw / 2.0f - 4.0f, below_y, tw + 8.0f, row_h};
    r.x = fminf(fmaxf(0, r.x), (float)gfx_get_screen_width() - r.width);
    gfx_draw_rectangle_rounded(r, 0.3f, 4, ResolveHlGroup(SV_LIT("PickerSelected")));
    gfx_draw_text_ex(g_font, str_cstr(&label), (GfxVector2){r.x + 4, r.y + (row_h - size) / 2.0f}, size, 0,
                     ResolveHlGroup(SV_LIT("StatusLineFg")));
    str_free(&label);
}

#include "base/thread.h"
#include "youtube_player.h"

static GfxColor hl(const char *name) { return ResolveHlGroup(sv_from_cstr(name)); }

static void draw_command(int w, int y, int h) {
    gfx_draw_rectangle(0, y, w, h, hl("NormalBg"));
    EditorMode mode = ed_current_mode(&g_editor);
    bool command = IsCommandLineMode(mode);
    bool jump = !command && ed_is_quick_jump_active(&g_editor);
    Str line = {0};
    if (command) {
        str_push(&line, mode == EDITOR_MODE_COMMAND ? ':' : mode == EDITOR_MODE_SEARCH_FORWARD ? '/' : '?');
        str_append(&line, mode == EDITOR_MODE_COMMAND ? ed_command_line(&g_editor) : ed_search_query(&g_editor));
    } else if (jump) {
        str_append_cstr(&line, "jump: ");
        str_append(&line, ed_quick_jump_query(&g_editor));
    } else str_set(&line, ed_status_message(&g_editor));
    GfxVector2 pos = {(float)kMarginX, (float)(y + 3)};
    if (line.len) gfx_draw_text_ex(g_font, str_cstr(&line), pos, g_font_size, 0, hl("Normal"));
    if (command || jump) {
        float x = pos.x + gfx_measure_text_ex(g_font, str_cstr(&line), g_font_size, 0).x;
        gfx_draw_rectangle((int)x, y + 3, 2, (int)g_font_size, hl("Normal"));
        if (jump && ed_quick_jump_query(&g_editor).len && !ed_quick_jump_matches(&g_editor)->len)
            gfx_draw_text_ex(g_font, "  (no matches)", (GfxVector2){x + 4, pos.y}, g_font_size, 0, hl("Comment"));
    }
    str_free(&line);
}

static void toggle_lua(void *ctx) {
    LuaEnvState *env = ed_lua(&g_editor);
    if (env) lua_env_do_string(env, ctx);
}
static void toggle_timer(void *ctx) { (void)ctx; ed_pomodoro_toggle_pause(&g_editor); }
static void toggle_player(void *ctx) {
    YoutubeSession *s = ed_get_youtube_mutable(&g_editor, *(int *)ctx);
    if (s) ed_youtube_toggle_pause(&g_editor, s);
}
static void jump_to_peer(void *ctx) { ed_jump_to_participant(&g_editor, sv_from_cstr(ctx)); }

typedef struct StatusBar {
    float left, size;
    int y, height;
} StatusBar;

static GfxRectangle status_box(StatusBar *bar, float width, const char *group, UiAction action) {
    GfxRectangle box = {bar->left - width, (float)(bar->y + 2), width, (float)(bar->height - 4)};
    gfx_draw_rectangle_rounded(box, 0.3f, 4, hl(group));
    RegisterClickRegion(box, action);
    bar->left = box.x - 12.0f;
    return box;
}

static void status_chip(StatusBar *bar, Str *text, const char *group, UiAction action, bool icons) {
    float w = icons ? MeasureUiText(str_view(text), bar->size) : gfx_measure_text_ex(g_font, str_cstr(text), bar->size, 0).x;
    GfxRectangle box = status_box(bar, w + 14.0f, group, action);
    GfxVector2 pos = {box.x + 7, (float)(bar->y + 3)};
    if (icons) DrawUiText(str_view(text), pos, bar->size, hl("StatusLineFg"), false);
    else gfx_draw_text_ex(g_font, str_cstr(text), pos, bar->size, 0, hl("StatusLineFg"));
    str_free(text);
}

static void activity_chips(StatusBar *bar) {
    Str chip = {0};
    bool active = ed_has_active_todo(&g_editor);
    if (active) {
        StrView title = ed_active_todo_text(&g_editor);
        if (title.len > 48) {
            size_t cut = 48;
            while (cut && ((unsigned char)title.ptr[cut] & 0xc0) == 0x80) --cut;
            str_append(&chip, sv_sub(title, 0, cut));
            str_append_cstr(&chip, "...");
        } else str_append(&chip, title);
        long long secs = (long long)time(NULL) - ed_active_todo_start_epoch(&g_editor);
        if (secs < 0) secs = 0;
        str_appendf(&chip, "  %lld:%02lld:%02lld", secs / 3600, (secs / 60) % 60, secs % 60);
    } else str_append_cstr(&chip, "[No active TODO]");
    status_chip(bar, &chip, active ? "TodoActive" : "TodoInactive", (UiAction){.fn=toggle_lua, .ctx="mep.activity_todo_toggle()"}, false);

    ed_pomodoro_check_rollover(&g_editor);
    PomodoroPhase phase = ed_pomodoro_current_phase(&g_editor);
    long long remaining = ed_pomodoro_seconds_left(&g_editor);
    bool idle = phase == POMODORO_PHASE_IDLE, work = phase == POMODORO_PHASE_WORK;
    str_push_codepoint(&chip, idle ? 0xf017 : work ? (ed_pomodoro_running(&g_editor) ? 0xf04c : 0xf04b) : 0xf0f4);
    str_appendf(&chip, "  %lld:%02lld", remaining / 60, remaining % 60);
    status_chip(bar, &chip, idle ? "PomodoroIdle" : work ? "PomodoroWork" : "PomodoroBreak", (UiAction){.fn=toggle_timer}, true);

    bool enabled = ed_direnv_active(&g_editor), pending = ed_direnv_pending(&g_editor);
    str_push_codepoint(&chip, pending ? 0xf252 : enabled ? 0xf205 : 0xf204);
    str_append_cstr(&chip,pending ? "  direnv loading" : "  direnv");
    status_chip(bar, &chip, enabled ? "DirenvActive" : "DirenvInactive", (UiAction){.fn=toggle_lua,.ctx="mep.direnv_toggle()"}, true);
}

static void youtube_chip(StatusBar *bar) {
    int id = ed_youtube_buffer_id(&g_editor);
    if (id < 0) return;
    YoutubeSession *yt = ed_get_youtube_mutable(&g_editor, id);
    if (!yt || !yt->now_title.len || (!yt->playback.playing && !yt->playback.ended)) return;
    bool running = yt->playback.playing && !yt->playback.paused;
    Str icon = {0}, times = {0}, duration = {0};
    str_push_codepoint(&icon, running ? 0xf04c : 0xf04b);
    Str title = YoutubeUiText(str_view(&yt->now_title));
    double dur = ed_youtube_duration(&g_editor, yt);
    yt_format_duration(yt->playback.playing ? yt->playback.position_sec : 0.0, &times);
    if (dur > 0) yt_format_duration(dur, &duration);
    str_appendf(&times," / %s",dur > 0 ? str_cstr(&duration) : "live");
    float iw = MeasureUiText(str_view(&icon),bar->size), tw = MeasureUiText(str_view(&times),bar->size);
    float width = MeasureUiText(str_view(&title),bar->size), window = fminf(width,120.0f);
    GfxRectangle box = status_box(bar,7+iw+8+tw+14+window+7,running ? "YoutubePlaying" : "YoutubePaused",
                                  ui_action_with_data(toggle_player,&id,sizeof id));
    GfxColor fg = hl("StatusLineFg");
    float y = (float)(bar->y+3), x = box.x+7+iw+8+tw+14;
    DrawUiText(str_view(&icon),(GfxVector2){box.x+7,y},bar->size,fg,false);
    DrawUiText(str_view(&times),(GfxVector2){box.x+7+iw+8,y},bar->size,fg,false);
    if (!sv_eq(str_view(&g_youtube_chip_title),str_view(&title))) {
        str_set(&g_youtube_chip_title,str_view(&title));
        g_youtube_chip_title_since = gfx_get_time();
    }
    float offset = 0;
    if (width > window + 0.5f) {
        double cycle = 1.5 + (double)(width + 36.0f) / 36.0;
        double t = fmod(gfx_get_time() - g_youtube_chip_title_since, cycle);
        if (t < 0) t += cycle;
        if (t > 1.5) offset = (float)((t - 1.5) * 36.0);
    }
    gfx_begin_scissor_mode((int)floorf(x),bar->y + 2,(int)ceilf(window),bar->height - 4);
    DrawUiText(str_view(&title),(GfxVector2){x-offset,y},bar->size,fg,false);
    if (offset > 0) DrawUiText(str_view(&title),(GfxVector2){x-offset+width+36,y},bar->size,fg,false);
    gfx_end_scissor_mode();
    if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT) && PointInRect(gfx_get_mouse_position(),&box))
        g_youtube_mini_open = !g_youtube_mini_open;
    g_youtube_mini_anchor = box;
    g_youtube_mini_pill_drawn = true;
    str_free(&title);
    str_free(&icon);
    str_free(&times);
    str_free(&duration);
}

static const char *mode_group(const char *mode) {
    if (!strcmp(mode,"NORMAL")) return "ModeNormal";
    if (!strcmp(mode,"INSERT")) return "ModeInsert";
    if (!strcmp(mode,"REPLACE")) return "ModeReplace";
    if (!strcmp(mode,"VISUAL") || !strcmp(mode,"V-LINE") || !strcmp(mode,"V-BLOCK") || !strcmp(mode,"SELECT")) return "ModeVisual";
    if (!strcmp(mode,"COMMAND") || !strcmp(mode,"SEARCH")) return "ModeCommand";
    if (!strcmp(mode,"PDF-NAV")) return "ModePdfNav";
    return "ModeOther";
}

static Str location_text(CursorPos cursor) {
    const PdfSession *pdf = ed_get_pdf(&g_editor, ed_active_pane_id(&g_editor));
    if (!pdf || !pdf->doc) return str_printf("Ln %d, Col %d", cursor.row+1, cursor.col+1);
    Str text = {0};
    if (pdf->search_query.len) {
        str_appendf(&text,"/%s ",str_cstr(&pdf->search_query));
        if (pdf->search_matches.len)
            str_appendf(&text,"(%d/%zu, N/P)  ",pdf->search_current+1,pdf->search_matches.len);
        else str_append_cstr(&text,"(no matches)  ");
    }
    str_appendf(&text,"Page %d/%d  %d%%  %s",pdf->page+1,pdf_file_page_count(pdf->doc->file),
                (int)lroundf(pdf->zoom*100.0f),pdf->theme_colors ? "[theme, Ctrl-R]" : "[original, Ctrl-R]");
    return text;
}

static void default_status(const StatusBar *bar, const BufferCore *buf, CursorPos cursor) {
    Str special = ed_special_buffer_name(&g_editor, ed_current_buffer_id(&g_editor));
    const char *label = special.len ? str_cstr(&special) : buf->scratch ? "[Scratch]" :
                        buf->filename.len ? str_cstr(&buf->filename) : "[No Name]";
    const char *mode = ModeName(ed_current_mode(&g_editor), ed_is_replace_mode(&g_editor), ed_in_settings_panel(&g_editor));
    Str chip = str_printf(" %s ",mode), rest = str_from_cstr("  ");
    int count = ed_pending_count(&g_editor);
    char reg = ed_pending_register(&g_editor);
    if (reg) str_appendf(&rest,"\"%c  ",reg);
    if (count > 0) str_appendf(&rest,"%d  ",count);
    str_appendf(&rest,"%s%s",label,buf->modified ? " [+]" : "");
    Str left = str_printf("%s%s",str_cstr(&chip),str_cstr(&rest)), right = location_text(cursor);
    float size = bar->size, y = (float)(bar->y+3), height = (float)(bar->height-4);
    float peer_x = (float)kMarginX + gfx_measure_text_ex(g_font,str_cstr(&left),size,0).x + 18;
    float right_x = bar->left - gfx_measure_text_ex(g_font,str_cstr(&right),size,0).x;
    CollaborationPeerInfoList peers = ed_collaboration_peers(&g_editor);
    for (size_t i = 0; i < peers.len; ++i) {
        const CollaborationPeerInfo *peer = &peers.items[i];
        Str name = str_from_cstr(peer->name.len ? str_cstr(&peer->name) : "Anonymous");
        if (peer->has_location) str_appendf(&name," @%d:%d",peer->row+1,peer->col+1);
        else str_append_cstr(&name," connecting");
        float width = gfx_measure_text_ex(g_font,str_cstr(&name),size,0).x + 14;
        if (peer_x + width + 8 >= right_x) {str_free(&name); break;}
        GfxRectangle box = {peer_x, y-1, width,height};
        gfx_draw_rectangle_rec(box,hl("Visual"));
        gfx_draw_text_ex(g_font,str_cstr(&name),(GfxVector2){peer_x+7,y},size,0,hl("StatusLineFg"));
        RegisterClickRegion(box, ui_action_with_data(jump_to_peer,str_cstr(&peer->id),peer->id.len+1));
        peer_x += width+5;
        str_free(&name);
    }
    collaboration_peer_info_list_free(&peers);
    float mw = gfx_measure_text_ex(g_font,str_cstr(&chip),size,0).x;
    gfx_draw_rectangle_rounded((GfxRectangle){kMarginX,y-1,mw,height},0.3f,4,hl(mode_group(mode)));
    GfxColor fg = hl("StatusLineFg");
    gfx_draw_text_ex(g_font,str_cstr(&chip),(GfxVector2){kMarginX,y},size,0,fg);
    gfx_draw_text_ex(g_font,str_cstr(&rest),(GfxVector2){kMarginX+mw,y},size,0,fg);
    gfx_draw_text_ex(g_font,str_cstr(&right),(GfxVector2){right_x,y},size,0,fg);
    str_free(&special);
    str_free(&chip);
    str_free(&rest);
    str_free(&left);
    str_free(&right);
}

static void draw_status(int width, int y, int height) {
    const BufferCore *buf = ed_current_buffer(&g_editor);
    CursorPos cursor = ed_cursor(&g_editor);
    gfx_draw_rectangle(0,y,width,height,hl("StatusLine"));
    StatusBar bar = {(float)(width-kMarginX), fmaxf(kMinFontSize, g_font_size-2), y, height};
    activity_chips(&bar);
    youtube_chip(&bar);
    StrList texts = {0}, groups = {0};
    LuaEnvState *lua = ed_lua(&g_editor);
    if (lua && lua_env_call_ref_for_widgets(lua,ed_statusline_ref(&g_editor),&texts,&groups)) {
        float x = kMarginX;
        for (size_t i = 0; i < texts.len; ++i) {
            GfxColor c = groups.items[i].len ? ResolveHlGroup(str_view(&groups.items[i])) : hl("StatusLineFg");
            const char *text = str_cstr(&texts.items[i]);
            gfx_draw_text_ex(g_font,text,(GfxVector2){x,(float)(y+3)},bar.size,0,c);
            x += gfx_measure_text_ex(g_font,text,bar.size,0).x;
        }
    } else default_status(&bar,buf,cursor);
    strlist_free(&texts);
    strlist_free(&groups);
}
void DrawEditor(void) {
    ui_textures_prune_image_editor();
    clear_pane_rects();
    str_clear(&g_pane_control_tooltip_text);
    g_terminal_grid = (TerminalGridCapture){.buffer_id = -1};
    g_buffer_drag_row_rects.len = 0;
    g_sidebar_pane_row_rects.len = 0;
    for (size_t i=0;i<g_link_hint_rects.len;++i) str_free(&g_link_hint_rects.items[i].uri);
    g_link_hint_rects.len = 0;
    for (size_t i=0;i<g_html_click_rects.len;++i) str_free(&g_html_click_rects.items[i].link_href);
    g_html_click_rects.len = 0;
    ed_validate_float_pane(&g_editor);
    int screen_w = gfx_get_screen_width();
    int screen_h = gfx_get_screen_height();
    int line_height = LineHeight();
    bool zen = ed_is_zen_mode(&g_editor);
    const bool show_status = !zen && ed_is_status_bar_visible(&g_editor);
    int status_bar_height = show_status ? line_height : 0;
    const bool present_full = ed_mepml_present_fullscreen(&g_editor);
    const EditorMode draw_mode = ed_current_mode(&g_editor);
    int command_bar_height =
        present_full && draw_mode != EDITOR_MODE_COMMAND && draw_mode != EDITOR_MODE_SEARCH_FORWARD && draw_mode != EDITOR_MODE_SEARCH_BACKWARD
            ? 0
            : line_height;
    int menu_bar_height = (zen || !ed_is_menu_bar_visible(&g_editor)) ? 0 : MenuBarHeight();
    bool show_tabs = !zen && ed_is_tab_bar_visible(&g_editor);
    int tab_bar_height = show_tabs ? TabBarHeight() : 0;
    int content_top = menu_bar_height + tab_bar_height;
    int pane_area_h = screen_h - content_top - status_bar_height - command_bar_height;
    gfx_begin_drawing();
    gfx_clear_background(ResolveHlGroup(SV_LIT("NormalBg")));
    float pane_x = 0.0f, pane_w;  // both branches below set pane_w before any read
    if (present_full) {
        pane_w = (float)(screen_w);
    } else if (zen) {
        float pad = fmaxf(0.0f, ((float)(screen_w) - 900.0f) / 2.0f);
        pane_x = pad;
        pane_w = (float)(screen_w) - 2 * pad;
    } else {
        const float left_w = (float)(ed_dock_size(&g_editor, SV_LIT("left"))) * g_char_width;
        const float right_w = (float)(ed_dock_size(&g_editor, SV_LIT("right"))) * g_char_width;
        pane_x = left_w;
        pane_w = fmaxf(100.0f, (float)(screen_w) - left_w - right_w);
    }
    if (pane_area_h > 0) {
        if (ed_should_show_dashboard(&g_editor)) {
            DrawDashboard(pane_x, (float)(content_top), pane_w, (float)(pane_area_h));
        } else {
            ed_reveal_active_pane_if_hidden(&g_editor);
            ComputePaneScreenRects(ed_mutable_active_tab_root(&g_editor), pane_x, (float)(content_top), pane_w,
                                    (float)(pane_area_h));
            int highlighted_pane_id =
                (ed_current_mode(&g_editor) == EDITOR_MODE_SIDEBAR || ed_is_float_pane_open(&g_editor)) ? -1 : ed_active_pane_id(&g_editor);
            g_hover_popup_pending = false;
            int zoomed_id = ed_zoomed_pane_id(&g_editor);
            const SplitNode *zoomed_leaf =
                (zoomed_id != -1 && zoomed_id == highlighted_pane_id) ? FindLeafNodeById(ed_active_tab_root(&g_editor), zoomed_id)
                                                                       : NULL;
            if (zoomed_leaf) {
                DrawPane(&zoomed_leaf->pane, pane_x, (float)(content_top), pane_w, (float)(pane_area_h),
                         true);
            } else {
                DrawPaneTree(ed_active_tab_root(&g_editor), pane_x, (float)(content_top), pane_w,
                             (float)(pane_area_h), highlighted_pane_id);
            }
            DrawPaneDragOverlay();
            const GfxRectangle tt = g_pane_control_tooltip_anchor;
            DrawSimpleTooltip(str_view(&g_pane_control_tooltip_text), tt.x + tt.width / 2.0f, tt.y + tt.height, tt.height);
        }
    }
    if (show_status) draw_status(screen_w, screen_h - command_bar_height - status_bar_height, status_bar_height);
    int cmd_y = screen_h - command_bar_height;
    draw_command(screen_w, cmd_y, command_bar_height);
    if (show_tabs) DrawTabBar(menu_bar_height);
    if (!zen) DrawSidebars();
    if (!zen && ed_is_menu_bar_visible(&g_editor)) DrawMenuBar();
    DrawRunButtonMenu();
    DrawNotebookKernelMenu();
    DrawOrgInsertBlockMenu();
    DrawOrgExportMenu();
    DrawYoutubeMiniplayer();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_COMMAND && ed_is_cmdline_completion_open(&g_editor)) {
        DrawCmdlineCompletionPopup((float)(kMarginX), (float)(cmd_y));
    }
    if (g_hover_popup_pending) {
        DrawHoverPopup(g_hover_popup_x, g_hover_popup_y, g_hover_popup_row_top, g_hover_popup_prefer_above);
    }
    DrawFilePreviewFloat();
    DrawFloatPane();
    DrawSidebarPopout();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_PROMPT) DrawPromptOverlay();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_CONFIRM) DrawConfirmOverlay();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_SELECT) DrawSelectOverlay();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_ORG_BLOCK_SETTINGS) {
        DrawOrgBlockSettingsOverlay();
    } else {
        g_org_settings_overlay_armed = false;
    }
    if (ed_current_mode(&g_editor) == EDITOR_MODE_PREVIEW) DrawPreviewOverlay();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_PICKER) DrawPickerOverlay();
    if (ed_current_mode(&g_editor) != EDITOR_MODE_PICKER || ed_get_picker_doc_preview(&g_editor)->kind != PICKER_DOC_PREVIEW_KIND_PDF)
        ReleasePickerDocPreview();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_ROAM_GRAPH) DrawRoamGraphOverlay();
    if (ed_current_mode(&g_editor) == EDITOR_MODE_WHICH_KEY) DrawWhichKeyOverlay();
    if (ed_fold_prefix_pending(&g_editor) && gfx_get_time() - ed_fold_prefix_pending_since(&g_editor) >= kFoldHintDelay) {
        DrawFoldPrefixOverlay();
    }
    if (g_show_help_overlay) DrawHelpOverlay();
    DrawToastStack();
    DrawYoutubePip();
    if (g_hint_mode_active) DrawHintOverlay();
    if (g_pane_pick_active) DrawPanePickOverlay();
    int64_t swap_start = time_monotonic_ns();
    gfx_end_drawing();
    g_frame_swap_ms = (double)(time_monotonic_ns() - swap_start) / 1e6;
}

static GfxTexture2D load_logo(const char *filename) {
    Str path = DashboardAssetPath(filename);
    GfxImage image = gfx_load_image(str_cstr(&path));
    str_free(&path);
    GfxTexture2D texture = {0};
    if (image.data) {
        texture = gfx_load_texture_from_image(image);
        gfx_unload_image(image);
    }
    return texture;
}

const GfxTexture2D *DashboardLogoTexture(bool light_theme) {
    static bool loaded;
    static GfxTexture2D light, dark;
    if (!loaded) {
        light = load_logo("mep-light.png");
        dark = load_logo("mep-dark.png");
        loaded = true;
    }
    return light_theme ? &light : &dark;
}

static void dashboard_command(void *ctx) { ed_run_command(&g_editor, sv_from_cstr(ctx)); }

static float dashboard_width(const char *s) { return gfx_measure_text_ex(g_font, s, g_font_size, 0).x; }

void DrawDashboard(float x, float y, float w, float h) {
    static const struct { char *shortcut, *label, *command; } buttons[] = {
        {"p", "Projects", "MepProjects"}, {"h", "Help", "MepHelp"}
    };
    size_t count = sizeof buttons / sizeof *buttons;
    StrList lines = SplitLines(sv_from_cstr(kAboutText));
    strlist_push_cstr(&lines, "");
    size_t hints = lines.len;
    strlist_push_cstr(&lines, "i to start typing  :e to open a file  <Space> for keys  :q to quit");
    Str bar = str_printf("%s to %s the menu bar", ed_menu_bar_tap_toggle_enabled(&g_editor) ? "tap Alt" : ":Menu",
                         ed_is_menu_bar_visible(&g_editor) ? "hide" : "show");
    array_push(&lines, bar);
    float size = g_font_size, line_h = (float)((int)size + 8);
    float bh = line_h + 4.0f, gap = 6.0f, bw = 0, actions = 0;
    for (size_t i = 0; i < lines.len; ++i) bw = fmaxf(bw, dashboard_width(str_cstr(&lines.items[i])));
    for (size_t i = 0; i < count; ++i) {
        Str label = str_printf("%s %s", buttons[i].shortcut, buttons[i].label);
        actions = fmaxf(actions, dashboard_width(str_cstr(&label)));
        str_free(&label);
    }
    bw = fmaxf(bw, actions + 28);
    GfxColor bg = hl("NormalBg");
    float luminance = 0.2126f * bg.r + 0.7152f * bg.g + 0.0722f * bg.b;
    GfxTexture2D logo = *DashboardLogoTexture(luminance >= 128);
    float content = (float)lines.len * line_h + (float)count * (bh + gap);
    float lh = 0, lw = 0;
    if (logo.id && logo.width > 0 && logo.height > 0) {
        float aspect = (float)logo.width / (float)logo.height;
        lh = fminf(fminf(440, h * 0.64f), fminf(fmaxf(0,h-content-16), w*1.30f/aspect));
        if (lh < 64) lh = 0;
        lw = lh * aspect;
    }
    float logo_gap = lh > 0 ? 16 : 0;
    float top = y + fmaxf(0,(h-(lh+logo_gap+content))/2);
    if (lh > 0)
        gfx_draw_texture_pro(logo,(GfxRectangle){0,0,(float)logo.width,(float)logo.height},
                             (GfxRectangle){x+(w-lw)/2,top,lw,lh},(GfxVector2){0,0},0,(GfxColor)GFX_WHITE_INIT);
    top += lh + logo_gap;
    float bx = x + fmaxf(0,(w-bw)/2), ax = x + fmaxf(0,(w-actions)/2);
    float by = top + (float)hints * line_h;
    for (size_t i = 0; i < lines.len; ++i) {
        const char *text = str_cstr(&lines.items[i]);
        float row = i < hints ? top + (float)i * line_h : by + (float)count * (bh+gap) + (float)(i-hints)*line_h;
        gfx_draw_text_ex(g_font,text,(GfxVector2){x+fmaxf(0,(w-dashboard_width(text))/2),row},size,0,hl("Comment"));
    }
    for (size_t i = 0; i < count; ++i) {
        GfxRectangle rect = {bx,by+(float)i*(bh+gap),bw,bh};
        float row = rect.y + (bh-size)/2;
        if (ed_dashboard_selection(&g_editor) == (int)i)
            gfx_draw_rectangle((int)x,(int)rect.y,(int)w,(int)bh,hl("CursorLine"));
        const char *key = buttons[i].shortcut;
        gfx_draw_text_ex(g_font,key,(GfxVector2){ax,row},size,0,hl("Accent"));
        gfx_draw_text_ex(g_font,key,(GfxVector2){ax+1,row},size,0,hl("Accent"));
        gfx_draw_text_ex(g_font,buttons[i].label,(GfxVector2){ax+dashboard_width(key)+dashboard_width(" "),row},
                         size,0,hl("StatusLineFg"));
        RegisterClickRegion(rect,(UiAction){.fn=dashboard_command,.ctx=buttons[i].command});
    }
    strlist_free(&lines);
}

void DrawPaneDragOverlay(void) {
    bool file = g_pane_drag.kind == PANE_DRAG_FILE_DROP;
    if ((!file && g_pane_drag.kind != PANE_DRAG_TAB_MOVE) || !g_pane_drag.threshold_passed) return;
    int id = g_pane_drag.target_pane_id;
    if (id < 0 && !file) return;
    if (id >= 0) {
        size_t i = 0;
        while (i < g_pane_screen_rects.len && g_pane_screen_rects.items[i].pane_id != id) ++i;
        if (i == g_pane_screen_rects.len) return;
        GfxRectangle r = g_pane_screen_rects.items[i].rect;
        switch (g_pane_drag.drop_zone) {
            case PANE_DROP_ZONE_LEFT: r.width /= 2; break;
            case PANE_DROP_ZONE_RIGHT: r.width /= 2; r.x += r.width; break;
            case PANE_DROP_ZONE_TOP: r.height /= 2; break;
            case PANE_DROP_ZONE_BOTTOM: r.height /= 2; r.y += r.height; break;
            case PANE_DROP_ZONE_CENTER: break;
        }
        GfxColor tint = hl("IncSearch");
        tint.a = 90;
        gfx_draw_rectangle((int)r.x,(int)r.y,(int)r.width,(int)r.height,tint);
        tint.a = 220;
        gfx_draw_rectangle_lines_ex(r,2,tint);
    }
    Str label = {0};
    if (file) {
        label = id < 0 && g_pane_drag.dragged_label.len ? str_from(str_view(&g_pane_drag.dragged_label)) :
                                                        Basename(str_view(&g_pane_drag.dragged_path));
    } else {
        const BufferCore *buf = ed_get_buffer(&g_editor,g_pane_drag.dragged_buffer_id);
        label = ed_special_buffer_name(&g_editor,g_pane_drag.dragged_buffer_id);
        if (!label.len) {
            str_free(&label);
            label = buf->scratch ? str_from_cstr("[Scratch]") : buf->filename.len ?
                    Basename(str_view(&buf->filename)) : str_from_cstr("[No Name]");
        }
    }
    GfxVector2 mouse = gfx_get_mouse_position();
    float size = MenuFontSize(), width = gfx_measure_text_ex(g_font,str_cstr(&label),size,0).x;
    GfxRectangle box = {mouse.x+12,mouse.y+12,width+12,size+8};
    gfx_draw_rectangle_rec(box,hl("MenuBar"));
    gfx_draw_rectangle_lines_ex(box,1,hl("Border"));
    gfx_draw_text_ex(g_font,str_cstr(&label),(GfxVector2){box.x+6,box.y+4},size,0,hl("Normal"));
    str_free(&label);
}
