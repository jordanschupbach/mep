#include "ui_state.h"
#include "editor_helpers.h"
#include "base/sort.h"
#include "base/mem.h"

bool IsModalOverlayMode(EditorMode m) {
    switch (m) {
        case EDITOR_MODE_PICKER:
        case EDITOR_MODE_ROAM_GRAPH:
        case EDITOR_MODE_SIDEBAR:
        case EDITOR_MODE_PROMPT:
        case EDITOR_MODE_CONFIRM:
        case EDITOR_MODE_SELECT:
        case EDITOR_MODE_WHICH_KEY:
        case EDITOR_MODE_PREVIEW:
        case EDITOR_MODE_ORG_BLOCK_SETTINGS:
        case EDITOR_MODE_HOVER_FOCUS:
            return true;
        default:
            return false;
    }
}
bool ModeAllowsHintTrigger(EditorMode m) {
    switch (m) {
        case EDITOR_MODE_INSERT:
        case EDITOR_MODE_COMMAND:
        case EDITOR_MODE_SEARCH_FORWARD:
        case EDITOR_MODE_SEARCH_BACKWARD:
        case EDITOR_MODE_PROMPT:
        case EDITOR_MODE_CONFIRM:
        case EDITOR_MODE_SELECT:
        case EDITOR_MODE_PICKER:
        case EDITOR_MODE_ROAM_GRAPH:
        case EDITOR_MODE_WHICH_KEY:
        case EDITOR_MODE_HINT_CHAR:
        case EDITOR_MODE_HINT_LABEL:
        case EDITOR_MODE_QUICK_JUMP:
        case EDITOR_MODE_TERMINAL:
        case EDITOR_MODE_OFFICE_INSERT:
        case EDITOR_MODE_SHEET_INSERT:
        case EDITOR_MODE_KANBAN_INSERT:
        case EDITOR_MODE_GANTT_INSERT:
        case EDITOR_MODE_PREVIEW:
        case EDITOR_MODE_ORG_BLOCK_SETTINGS:
        case EDITOR_MODE_HOVER_FOCUS:
            return false;
        default:
            return true;
    }
}

int UiHintLabelWidthFor(size_t count) {
    int width = 1;
    for (size_t n = count ? count - 1 : 0; n >= kUiHintPoolSize; n /= kUiHintPoolSize) ++width;
    return width;
}

Str UiHintLabelForIndex(int index, int width) {
    Str label = {0};
    for (int i = 0; i < width; ++i) str_push(&label, kUiHintLabelPool[0]);
    for (int i = width - 1; i >= 0; --i) {
        label.ptr[i] = kUiHintLabelPool[index % kUiHintPoolSize];
        index /= kUiHintPoolSize;
    }
    return label;
}

typedef struct LinkChoice {
    int pane, buffer, page;
    bool pdf;
    char uri[];
} LinkChoice;

static void follow_link(void *ctx) {
    LinkChoice *link = ctx;
    ed_focus_pane_by_id(&g_editor, link->pane);
    if (!link->pdf) NavigateHtmlLink(link->buffer, sv_from_cstr(link->uri));
    else if (link->page >= 0) ed_goto_pdf_page_pane(&g_editor, link->pane, link->page);
    else if (*link->uri) {
        Str url = edh_lua_quote(sv_from_cstr(link->uri));
        Str cmd = str_printf("lua mep.open_url(%s)", str_cstr(&url));
        ed_run_command(&g_editor, str_view(&cmd));
        str_free(&cmd);
        str_free(&url);
    }
}

HintTarget HintTargetForLink(const LinkHintRect *link) {
    size_t size = sizeof(LinkChoice) + link->uri.len + 1;
    LinkChoice *choice = xcalloc(1, size);
    choice->pane = link->pane_id;
    choice->buffer = link->buffer_id;
    choice->page = link->target_page;
    choice->pdf = link->is_pdf;
    memcpy(choice->uri, str_cstr(&link->uri), link->uri.len + 1);
    UiAction action = ui_action_with_data(follow_link, choice, size);
    free(choice);
    return (HintTarget){.rect = link->rect, .action = action};
}

GfxRectangle HintBadgeRect(const HintTarget *t) {
    float w = gfx_measure_text_ex(g_font, str_cstr(&t->label), g_font_size, 0).x + 4.0f;
    float h = g_font_size + 2.0f;
    float x = t->rect.x + t->rect.width / 2.0f - w / 2.0f;
    float y = t->rect.y + t->rect.height * 0.75f - h / 2.0f;
    x = fmaxf(0, fminf(x, (float)gfx_get_screen_width() - w));
    y = fmaxf(0, fminf(y, (float)gfx_get_screen_height() - h));
    return (GfxRectangle){x,y,w,h};
}

void AssignHintLabels(HintTargetList *targets) {
    int width = UiHintLabelWidthFor(targets->len);
    for (size_t i = 0; i < targets->len; ++i) {
        str_free(&targets->items[i].label);
        targets->items[i].label = UiHintLabelForIndex((int)i, width);
    }
}

static void clear_targets(void) {
    for (size_t i = 0; i < g_hint_targets.len; ++i) HintTargetFree(&g_hint_targets.items[i]);
    g_hint_targets.len = 0;
}

static void add_hint(GfxRectangle rect, UiAction action) {
    HintTarget t = {.rect = rect, .action = action};
    array_push(&g_hint_targets, t);
}

static void open_menu(void *ctx) { g_open_menu = *(int *)ctx; }
static void open_panel(void *ctx) { ed_open_sidebar(&g_editor, *(int *)ctx, true); }
static void focus_pane(void *ctx) { ed_focus_pane_by_id(&g_editor, *(int *)ctx); }

static void choose_item(void *ctx) {
    const MenuItem *item = ctx;
    ui_action_run(item->action);
    g_open_menu = -1;
}

static void choose_sidebar_row(void *ctx) {
    const SidebarRowRect *row = ctx;
    ed_focus_sidebar_row(&g_editor, row->sidebar_id, row->line_index);
    ed_activate_sidebar_line(&g_editor, row->sidebar_id, row->line_index);
}

void CollectHintTargets(void) {
    clear_targets();
    if (g_open_menu >= 0 && (size_t)g_open_menu < g_menus.len) {
        const Menu *menu = &g_menus.items[g_open_menu];
        float x = g_menu_starts.items[g_open_menu], y = (float)MenuBarHeight();
        float h = (float)MenuItemHeight(), w = DropdownWidth(menu);
        for (size_t i = 0; i < menu->items.len; ++i)
            add_hint((GfxRectangle){x, y + (float)i * h, w, h}, (UiAction){.fn = choose_item, .ctx = &menu->items.items[i]});
    } else if (ed_is_menu_bar_visible(&g_editor) && !ed_is_zen_mode(&g_editor)) {
        for (size_t i = 0; i < g_menus.len && i < g_menu_starts.len && i < g_menu_widths.len; ++i) {
            int id = (int)i;
            add_hint((GfxRectangle){g_menu_starts.items[i], 0, g_menu_widths.items[i], (float)MenuBarHeight()},
                     ui_action_with_data(open_menu, &id, sizeof id));
        }
    }
    for (size_t i = 0; i < g_ui_click_regions.len; ++i) {
        const UiClickRegion *r = &g_ui_click_regions.items[i];
        add_hint(r->rect, ui_action_copy(r->action));
    }
    for (size_t i = 0; i < g_sidebar_row_rects.len; ++i) {
        const SidebarRowRect *r = &g_sidebar_row_rects.items[i];
        add_hint(r->rect, ui_action_with_data(choose_sidebar_row, r, sizeof *r));
    }
    for (size_t i = 0; i < g_sidebar_panel_rects.len; ++i) {
        const SidebarPanelRect *p = &g_sidebar_panel_rects.items[i];
        add_hint(p->rect, ui_action_with_data(open_panel, &p->sidebar_id, sizeof p->sidebar_id));
    }
    for (size_t i = 0; i < g_pane_screen_rects.len; ++i) {
        const PaneScreenRect *p = &g_pane_screen_rects.items[i];
        add_hint(p->rect, ui_action_with_data(focus_pane, &p->pane_id, sizeof p->pane_id));
    }
    for (size_t i = 0; i < g_link_hint_rects.len; ++i) {
        HintTarget t = HintTargetForLink(&g_link_hint_rects.items[i]);
        array_push(&g_hint_targets, t);
    }
    AssignHintLabels(&g_hint_targets);
}

static int by_position(const void *a, const void *b, void *ctx) {
    (void)ctx;
    GfxRectangle x = ((const HintTarget *)a)->rect, y = ((const HintTarget *)b)->rect;
    if (x.y != y.y) return x.y < y.y ? -1 : 1;
    return (x.x > y.x) - (x.x < y.x);
}

void CollectLinkHintTargets(int pane_id) {
    clear_targets();
    for (size_t i = 0; i < g_link_hint_rects.len; ++i) {
        const LinkHintRect *r = &g_link_hint_rects.items[i];
        if (r->pane_id != pane_id) continue;
        HintTarget t = HintTargetForLink(r);
        array_push(&g_hint_targets, t);
    }
    sort_stable(g_hint_targets.items, g_hint_targets.len, sizeof(HintTarget), by_position, NULL);
    AssignHintLabels(&g_hint_targets);
}

void CancelHintMode(void) {
    g_hint_mode_active = false;
    clear_targets();
    str_clear(&g_hint_typed);
}

bool HintModeTypeChar(int cp) {
    if (!g_hint_mode_active) return true;
    if (cp >= 'A' && cp <= 'Z') cp += 'a' - 'A';
    if (cp < 32 || cp >= 127) return false;
    str_push(&g_hint_typed, (char)cp);
    bool prefix = false;
    for (size_t i = 0; i < g_hint_targets.len; ++i) {
        HintTarget *t = &g_hint_targets.items[i];
        if (!sv_starts_with(str_view(&t->label), str_view(&g_hint_typed))) continue;
        if (t->label.len == g_hint_typed.len) {
            UiAction action = ui_action_copy(t->action);
            CancelHintMode();
            ui_action_run(action);
            ui_action_release(&action);
            return true;
        }
        prefix = true;
    }
    if (!prefix) CancelHintMode();
    return !prefix;
}

bool HandleHintModeInput(void) {
    if (!g_hint_mode_active) return false;
    for (GfxKey k = gfx_get_key_pressed(); k != GFX_KEY_NONE; k = gfx_get_key_pressed()) {
        if (k == GFX_KEY_ESCAPE) {
            CancelHintMode();
            return true;
        }
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed())
        if (HintModeTypeChar(cp)) break;
    return true;
}

void DrawHintOverlay(void) {
    for (size_t i = 0; i < g_hint_targets.len; ++i) {
        const HintTarget *t = &g_hint_targets.items[i];
        if (!sv_starts_with(str_view(&t->label), str_view(&g_hint_typed))) continue;
        GfxRectangle badge = HintBadgeRect(t);
        gfx_draw_rectangle((int)badge.x, (int)badge.y, (int)badge.width, (int)badge.height, (GfxColor){255,215,0,255});
        gfx_draw_text_ex(g_font, str_cstr(&t->label), (GfxVector2){badge.x + 2.0f,badge.y}, g_font_size, 0, (GfxColor){0,0,0,255});
    }
}

void CancelPanePick(void) {
    g_pane_pick_active = false;
    for (size_t i = 0; i < g_pane_pick_targets.len; ++i) str_free(&g_pane_pick_targets.items[i].label);
    g_pane_pick_targets.len = 0;
    str_clear(&g_pane_pick_path);
}

bool HandlePanePickInput(void) {
    if (!g_pane_pick_active) return false;
    for (GfxKey k = gfx_get_key_pressed(); k != GFX_KEY_NONE; k = gfx_get_key_pressed()) {
        if (k == GFX_KEY_ESCAPE) {
            CancelPanePick();
            return true;
        }
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp >= 'A' && cp <= 'Z') cp += 'a' - 'A';
        if (cp < 32 || cp >= 127) continue;
        for (size_t i = 0; i < g_pane_pick_targets.len; ++i) {
            const PanePickTarget *t = &g_pane_pick_targets.items[i];
            if (t->label.len != 1 || (unsigned char)t->label.ptr[0] != cp) continue;
            int id = t->pane_id;
            Str path = g_pane_pick_path;
            g_pane_pick_path = (Str){0};
            CancelPanePick();
            ed_focus_pane_by_id(&g_editor, id);
            ed_load_file(&g_editor, str_view(&path), false);
            str_free(&path);
            return true;
        }
        CancelPanePick();
        break;
    }
    return true;
}

void DrawPanePickOverlay(void) {
    if (!g_pane_pick_active) return;
    float size = g_font_size * 1.75f, pad = size * 0.3f;
    for (size_t i = 0; i < g_pane_pick_targets.len; ++i) {
        const PanePickTarget *target = &g_pane_pick_targets.items[i];
        for (size_t j = 0; j < g_pane_screen_rects.len; ++j) {
            const PaneScreenRect *pr = &g_pane_screen_rects.items[j];
            if (pr->pane_id != target->pane_id) continue;
            GfxRectangle r = pr->rect;
            gfx_draw_rectangle((int)r.x,(int)r.y,(int)r.width,(int)r.height,gfx_fade((GfxColor){0,0,0,255},0.35f));
            GfxVector2 sz = gfx_measure_text_ex(g_font, str_cstr(&target->label), size, 0);
            GfxVector2 pos = {r.x + (r.width - sz.x) / 2.0f, r.y + (r.height - sz.y) / 2.0f};
            GfxRectangle badge = {pos.x - pad, pos.y - pad * 0.5f, sz.x + pad * 2.0f, sz.y + pad};
            gfx_draw_rectangle_rounded(badge, 0.35f, 6, ResolveHlGroup(SV_LIT("AccentTint")));
            gfx_draw_rectangle_rounded_lines_ex(badge, 0.35f, 6, 1.0f, ResolveHlGroup(SV_LIT("Accent")));
            gfx_draw_text_ex(g_font, str_cstr(&target->label), pos, size, 0, ResolveHlGroup(SV_LIT("Normal")));
            break;
        }
    }
}
