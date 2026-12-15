#include "ui_state.h"
#include "builtin_lua.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "base/mem.h"
#include <math.h>
#include <string.h>

static void run_command(void *ctx) { ed_run_command(&g_editor, sv_from_cstr(ctx)); }
static void save_as(void *ctx) {
    (void)ctx;
    ed_begin_command(&g_editor, SV_LIT("w "));
}
static void help(void *ctx) { ShowOverlay(sv_from_cstr(*(const char **)ctx)); }

static void menu_new_buffer(void *ctx) {
    (void)ctx;
    ed_new_buffer(&g_editor);
}
static void menu_undo(void *ctx) {
    (void)ctx;
    ed_undo(&g_editor);
}
static void menu_redo(void *ctx) {
    (void)ctx;
    ed_redo(&g_editor);
}
static void menu_cut(void *ctx) {
    (void)ctx;
    ed_cut(&g_editor);
}
static void menu_copy(void *ctx) {
    (void)ctx;
    ed_copy(&g_editor);
}
static void menu_paste(void *ctx) {
    (void)ctx;
    ed_paste(&g_editor);
}

static Menu *add_menu(const char *label) {
    Menu menu = {.label = str_from_cstr(label)};
    array_push(&g_menus, menu);
    return &g_menus.items[g_menus.len - 1];
}

static void add_item(Menu *menu, const char *label, void (*fn)(void *), void *ctx) {
    MenuItem item = {.label = str_from_cstr(label), .action = {.fn = fn, .ctx = ctx}};
    array_push(&menu->items, item);
}

void BuildMenus(void) {
    for (size_t i = 0; i < g_menus.len; ++i) {
        Menu *m = &g_menus.items[i];
        for (size_t j = 0; j < m->items.len; ++j)
            MenuItemFree(&m->items.items[j]);
        array_free(&m->items);
        str_free(&m->label);
    }
    g_menus.len = 0;
    Menu *menu;

    menu = add_menu("File");
    add_item(menu, "New", menu_new_buffer, NULL);
    add_item(menu, "Open...", run_command, "lua mep.open_file_dialog()");
    add_item(menu, "Save", run_command, "w");
    add_item(menu, "Save As...", save_as, NULL);
    add_item(menu, "Quit", run_command, "q");
    menu = add_menu("Edit");
    add_item(menu, "Undo", menu_undo, NULL);
    add_item(menu, "Redo", menu_redo, NULL);
    add_item(menu, "Cut", menu_cut, NULL);
    add_item(menu, "Copy", menu_copy, NULL);
    add_item(menu, "Paste", menu_paste, NULL);
    menu = add_menu("Window");
    add_item(menu, "Split Horizontal", run_command, "split");
    add_item(menu, "Split Vertical", run_command, "vsplit");
    add_item(menu, "Close Pane", run_command, "close");
    add_item(menu, "New Tab", run_command, "tabnew");
    add_item(menu, "Close Tab", run_command, "tabdelete");
    add_item(menu, "Next Tab", run_command, "tabnext");
    add_item(menu, "Previous Tab", run_command, "tabprevious");
    add_item(menu, "New Workspace", run_command, "lua mep.workspace_new_prompt()");
    add_item(menu, "Workspaces...", run_command, "wslist");
    add_item(menu, "Close Workspace", run_command, "wsdelete");
    add_item(menu, "Next Workspace", run_command, "wsnext");
    add_item(menu, "Previous Workspace", run_command, "wsprevious");
    add_item(menu, "Toggle Sidebars", run_command, "MepSidebars");
#ifdef __APPLE__
    add_item(menu, "Toggle Title Bar", run_command, "MepTitleBar");
#endif
    menu = add_menu("Settings");
    add_item(menu, "Settings...", run_command, "MepSettings");
    menu = add_menu("Help");
    add_item(menu, "Keybindings", help, &kKeybindingsText);
    add_item(menu, "About", help, &kAboutText);
}

void RecomputeMenuLabelLayout(void) {
    g_menu_starts.len = g_menu_widths.len = 0;
    float x = kMenuPaddingX;
    for (size_t i = 0; i < g_menus.len; ++i) {
        float width =
            gfx_measure_text_ex(g_font, str_cstr(&g_menus.items[i].label), MenuFontSize(), 0).x + 2 * kMenuPaddingX;
        array_push(&g_menu_starts, x);
        array_push(&g_menu_widths, width);
        x += width;
    }
}

float DropdownWidth(const Menu *menu) {
    float width = 0;
    for (size_t i = 0; i < menu->items.len; ++i)
        width = fmaxf(width, gfx_measure_text_ex(g_font, str_cstr(&menu->items.items[i].label), MenuFontSize(), 0).x);
    return width + 2 * kMenuItemPaddingX;
}

bool HandleMenuInput(void) {
    if (g_show_help_overlay) {
        if (gfx_is_key_pressed(GFX_KEY_ESCAPE) || gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            g_show_help_overlay = false;
        }
        return true;
    }

    // No bar on screen (zen mode, or mod1-tapped away) means no hover, no
    // dropdown and nothing to consume: those pixels belong to whatever
    // moved up into them, and a click there has to reach it.
    if (!ed_is_menu_bar_visible(&g_editor) || ed_is_zen_mode(&g_editor)) return false;

    GfxVector2 mouse = gfx_get_mouse_position();
    bool clicked = gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT);
    int bar_height = MenuBarHeight();

    int hovered = -1;
    for (size_t i = 0; i < g_menus.len; i++) {
        if (mouse.y >= 0 && mouse.y < (float)(bar_height) && mouse.x >= g_menu_starts.items[i] &&
            mouse.x < g_menu_starts.items[i] + g_menu_widths.items[i]) {
            hovered = (int)(i);
        }
    }

    if (g_open_menu >= 0) {
        if (hovered >= 0 && hovered != g_open_menu) g_open_menu = hovered;

        const Menu *menu = &g_menus.items[(size_t)(g_open_menu)];
        float dd_x = g_menu_starts.items[(size_t)(g_open_menu)];
        float dd_y = (float)(bar_height);
        float dd_w = DropdownWidth(menu);
        float dd_h = (float)(menu->items.len * (size_t)(MenuItemHeight()));

        if (clicked) {
            bool inside_dropdown = mouse.x >= dd_x && mouse.x < dd_x + dd_w && mouse.y >= dd_y && mouse.y < dd_y + dd_h;
            if (inside_dropdown) {
                int idx = (int)((mouse.y - dd_y) / (float)(MenuItemHeight()));
                if (idx >= 0 && idx < (int)(menu->items.len)) {
                    ui_action_run(menu->items.items[(size_t)(idx)].action);
                }
                g_open_menu = -1;
            } else if (hovered < 0) {
                g_open_menu = -1;
            }
        }
        if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) g_open_menu = -1;
        return true;
    }

    if (clicked && hovered >= 0) {
        g_open_menu = hovered;
        return true;
    }
    return false;
}

/**
 * @brief Draws the top menu bar and, if a menu is open, its dropdown of items.
 */
void DrawMenuBar(void) {
    int screen_w = gfx_get_screen_width();
    int bar_height = MenuBarHeight();
    float font_size = MenuFontSize();

    gfx_draw_rectangle(0, 0, screen_w, bar_height, ResolveHlGroup(SV_LIT("MenuBar")));

    for (size_t i = 0; i < g_menus.len; i++) {
        bool active = ((int)(i) == g_open_menu);
        if (active) {
            gfx_draw_rectangle((int)(g_menu_starts.items[i]), 0, (int)(g_menu_widths.items[i]), bar_height,
                               ResolveHlGroup(SV_LIT("MenuHighlight")));
        }
        float text_y = ((float)(bar_height)-font_size) / 2.0f;
        gfx_draw_text_ex(g_font, str_cstr(&g_menus.items[i].label),
                         (GfxVector2){g_menu_starts.items[i] + kMenuPaddingX, text_y}, font_size, 0,
                         ResolveHlGroup(SV_LIT("MenuBarFg")));
    }

    if (g_open_menu >= 0) {
        const Menu *menu = &g_menus.items[(size_t)(g_open_menu)];
        float dd_x = g_menu_starts.items[(size_t)(g_open_menu)];
        float dd_y = (float)(bar_height);
        float dd_w = DropdownWidth(menu);
        int item_h = MenuItemHeight();
        GfxVector2 mouse = gfx_get_mouse_position();

        gfx_draw_rectangle((int)(dd_x), (int)(dd_y), (int)(dd_w), (int)(menu->items.len * (size_t)(item_h)),
                           ResolveHlGroup(SV_LIT("Picker")));
        for (size_t i = 0; i < menu->items.len; i++) {
            float item_y = dd_y + (float)(i) * (float)(item_h);
            bool hovered_item =
                mouse.x >= dd_x && mouse.x < dd_x + dd_w && mouse.y >= item_y && mouse.y < item_y + (float)(item_h);
            if (hovered_item) {
                gfx_draw_rectangle((int)(dd_x), (int)(item_y), (int)(dd_w), item_h,
                                   ResolveHlGroup(SV_LIT("MenuHighlight")));
            }
            float text_y = item_y + ((float)(item_h)-font_size) / 2.0f;
            gfx_draw_text_ex(g_font, str_cstr(&menu->items.items[i].label),
                             (GfxVector2){dd_x + kMenuItemPaddingX, text_y}, font_size, 0,
                             ResolveHlGroup(SV_LIT("MenuBarFg")));
        }
        gfx_draw_rectangle_lines((int)(dd_x), (int)(dd_y), (int)(dd_w), (int)(menu->items.len * (size_t)(item_h)),
                                 ResolveHlGroup(SV_LIT("PickerBorder")));
    }
}

static void menu_box(GfxRectangle box, bool border) {
    if (border)
        gfx_draw_rectangle_lines((int)box.x, (int)box.y, (int)box.width, (int)box.height,
                                 ResolveHlGroup(SV_LIT("PickerBorder")));
    else
        gfx_draw_rectangle((int)box.x, (int)box.y, (int)box.width, (int)box.height, ResolveHlGroup(SV_LIT("Picker")));
}

static GfxRectangle menu_row(GfxRectangle box, size_t index, const char *text, StrView group) {
    float h = (float)MenuItemHeight();
    GfxRectangle row = {box.x, box.y + (float)index * h, box.width, h};
    if (PointInRect(gfx_get_mouse_position(), &row))
        gfx_draw_rectangle((int)row.x, (int)row.y, (int)row.width, (int)h, ResolveHlGroup(SV_LIT("MenuHighlight")));
    GfxVector2 pos = {row.x + kMenuItemPaddingX, row.y + (h - MenuFontSize()) / 2.0f};
    gfx_draw_text_ex(g_font, text, pos, MenuFontSize(), 0, ResolveHlGroup(group));
    return row;
}

static void setup_run(void *ctx) {
    (void)ctx;
    ed_focus_pane_by_id(&g_editor, g_run_button_menu_pane);
    ed_run_command(&g_editor, SV_LIT("lua mep.run_button_setup()"));
    g_run_button_menu_pane = -1;
}

void DrawRunButtonMenu(void) {
    if (g_run_button_menu_pane == -1) return;
    GfxRectangle a = g_run_button_menu_anchor;
    float w = gfx_measure_text_ex(g_font, "Setup...", MenuFontSize(), 0).x + 2 * kMenuItemPaddingX;
    GfxRectangle box = {a.x, a.y + a.height, fmaxf(a.width, w), (float)MenuItemHeight()};
    menu_box(box, false);
    menu_row(box, 0, "Setup...", SV_LIT("MenuBarFg"));
    menu_box(box, true);
    RegisterClickRegion(box, (UiAction){.fn = setup_run});
}

// Keep the selected string with the click, even if the menu is rebuilt
// before dispatch. The pane and rectangle pointers refer to UI globals.
typedef struct MenuChoice {
    int id, cell;
    int *pane;
    GfxRectangle *rect;
    char text[];
} MenuChoice;

static void clear_kernel_menu(void) {
    g_notebook_kernel_menu_buffer = -1;
    g_notebook_kernel_menu_cell = -1;
    g_notebook_kernel_menu_rect = (GfxRectangle){0};
}

static void choose_row(void *ctx) {
    MenuChoice *choice = ctx;
    if (choice->pane) {
        ed_focus_pane_by_id(&g_editor, choice->id);
        ed_run_command(&g_editor, sv_from_cstr(choice->text));
        *choice->pane = -1;
        *choice->rect = (GfxRectangle){0};
    } else {
        ed_notebook_set_cell_kernel(&g_editor, choice->id, choice->cell, sv_from_cstr(choice->text));
        clear_kernel_menu();
    }
}

static void register_row(GfxRectangle row, int id, int cell, int *pane, GfxRectangle *rect, const Str *text) {
    size_t size = sizeof(MenuChoice) + text->len + 1;
    MenuChoice *choice = xcalloc(1, size);
    choice->id = id;
    choice->cell = cell;
    choice->pane = pane;
    choice->rect = rect;
    memcpy(choice->text, str_cstr(text), text->len + 1);
    RegisterClickRegionOnTop(row, ui_action_with_data(choose_row, choice, size));
    free(choice);
}

static const char *kernel_label(const NbKernelSpec *spec) {
    return str_cstr(spec->display_name.len ? &spec->display_name : &spec->name);
}

void DrawNotebookKernelMenu(void) {
    int buffer = g_notebook_kernel_menu_buffer, cell = g_notebook_kernel_menu_cell;
    if (buffer == -1) return;
    if (!ed_is_notebook_buffer(&g_editor, buffer)) {
        clear_kernel_menu();
        return;
    }
    const NbKernelSpecArray *specs = ed_notebook_kernels(&g_editor);
    Str current = ed_notebook_cell_kernel_name(&g_editor, buffer, cell);
    GfxRectangle a = g_notebook_kernel_menu_anchor;
    float width = a.width;
    for (size_t i = 0; i < specs->len; ++i) {
        Str label = str_printf("  %s", kernel_label(&specs->items[i]));
        width = fmaxf(width, MeasureUiText(str_view(&label), MenuFontSize()) + 2 * kMenuItemPaddingX + 16.0f);
        str_free(&label);
    }
    GfxRectangle box = {fmaxf((float)kMarginX, a.x + a.width - width), a.y + a.height, width,
                        (float)specs->len * (float)MenuItemHeight()};
    g_notebook_kernel_menu_rect = box;
    menu_box(box, false);
    for (size_t i = 0; i < specs->len; ++i) {
        const NbKernelSpec *spec = &specs->items[i];
        bool active = sv_eq(str_view(&spec->name), str_view(&current));
        Str label = str_printf("%s%s", active ? "✓ " : "  ", kernel_label(spec));
        GfxRectangle row = menu_row(box, i, str_cstr(&label), active ? SV_LIT("Accent") : SV_LIT("MenuBarFg"));
        register_row(row, buffer, cell, NULL, NULL, &spec->name);
        str_free(&label);
    }
    menu_box(box, true);
    str_free(&current);
}

void DrawPaneHeaderMenu(int *pane, const GfxRectangle *a, GfxRectangle *rect, bool *drawn,
                        const PaneHeaderMenuItemList *items) {
    if (*pane == -1 || !items->len) return;
    if (!*drawn) {
        *pane = -1;
        *rect = (GfxRectangle){0};
        return;
    }
    *drawn = false;
    float w = a->width;
    for (size_t i = 0; i < items->len; ++i)
        w = fmaxf(w, MeasureUiText(str_view(&items->items[i].label), MenuFontSize()) + 2 * kMenuItemPaddingX);
    float h = (float)items->len * (float)MenuItemHeight();
    float y = a->y + a->height;
    float bottom = (float)gfx_get_screen_height();
    if (y + h > bottom) y = a->y >= h ? a->y - h : fmaxf(0.0f, bottom - h);
    *rect = (GfxRectangle){fmaxf((float)kMarginX, a->x + a->width - w), y, w, h};
    menu_box(*rect, false);
    for (size_t i = 0; i < items->len; ++i) {
        const PaneHeaderMenuItem *item = &items->items[i];
        GfxRectangle row =
            menu_row(*rect, i, str_cstr(&item->label), item->dim ? SV_LIT("Comment") : SV_LIT("MenuBarFg"));
        register_row(row, *pane, 0, pane, rect, &item->command);
    }
    menu_box(*rect, true);
}

static void free_items(PaneHeaderMenuItemList *items) {
    for (size_t i = 0; i < items->len; ++i) {
        str_free(&items->items[i].label);
        str_free(&items->items[i].command);
    }
    array_free(items);
}

void DrawOrgInsertBlockMenu(void) {
    if (g_org_block_menu_pane == -1) return;
    PaneHeaderMenuItemList items = {0};
    for (size_t i = 0; i < sizeof kOrgBlockLanguages / sizeof *kOrgBlockLanguages; ++i) {
        const OrgBlockLanguage *lang = &kOrgBlockLanguages[i];
        PaneHeaderMenuItem item = {str_from_cstr(lang->label),
                                   str_printf("lua mep.org_insert_src_block('%s')", lang->tag), false};
        array_push(&items, item);
    }
    PaneHeaderMenuItem other = {str_from_cstr(kOrgBlockOtherLabel),
                                str_from_cstr("lua mep.org_insert_src_block_pick()"), true};
    array_push(&items, other);
    DrawPaneHeaderMenu(&g_org_block_menu_pane, &g_org_block_menu_anchor, &g_org_block_menu_rect,
                       &g_org_block_button_drawn, &items);
    free_items(&items);
}

void DrawOrgExportMenu(void) {
    if (g_org_export_menu_pane == -1) return;
    PaneHeaderMenuItemList items = {0};
    for (size_t i = 0; i < sizeof kOrgExportFormats / sizeof *kOrgExportFormats; ++i) {
        const OrgExportFormat *fmt = &kOrgExportFormats[i];
        PaneHeaderMenuItem item = {str_from_cstr(fmt->label), str_printf("lua mep.org_export_open('%s')", fmt->format),
                                   false};
        array_push(&items, item);
    }
    DrawPaneHeaderMenu(&g_org_export_menu_pane, &g_org_export_menu_anchor, &g_org_export_menu_rect,
                       &g_org_export_button_drawn, &items);
    free_items(&items);
}
