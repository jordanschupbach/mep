// mep.pres_* -- the presentation editor (editor_pres.c, pres_doc.h).

#include "lua_bind_pres.h"

#include "editor_bridge.h"
#include "editor_pres.h"
#include "editor_state.h"
#include "lua_env.h"
#include "pres_doc.h"

#include "lauxlib.h"
#include "lua.h"

#include <string.h>

// The current buffer's presentation session; raises a Lua error if none.
static PresSession *lua_pres(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    PresSession *s = editor_pres_find(ed, editor_current_buffer_id(ed));
    if (!s) luaL_error(L, "not a presentation buffer (open a .pptx or .odp, or :PresNew)");
    return s;
}

static const char *pres_kind_name(PresShapeKind k) {
    switch (k) {
        case PRES_SHAPE_TEXT: return "text";
        case PRES_SHAPE_RECT: return "rect";
        case PRES_SHAPE_ROUND_RECT: return "roundrect";
        case PRES_SHAPE_ELLIPSE: return "ellipse";
        case PRES_SHAPE_LINE: return "line";
        case PRES_SHAPE_IMAGE: return "image";
    }
    return "shape";
}

static void set_int(lua_State *L, const char *k, long v) {
    lua_pushinteger(L, (lua_Integer)v);
    lua_setfield(L, -2, k);
}

static void set_str(lua_State *L, const char *k, const Str *s) {
    lua_pushstring(L, str_cstr(s));
    lua_setfield(L, -2, k);
}

// mep.pres_info() -> {slide, slides, selected, mode, width, height, modified,
// caret_para, caret_off, shapes = {{kind, name, x, y, w, h, text, fill,
// line, font_pt, title, bold}}} for the current slide, or nil.
int l_pres_info(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    PresSession *s = editor_pres_find(ed, editor_current_buffer_id(ed));
    if (!s) {
        lua_pushnil(L);
        return 1;
    }
    const PresSlide *slide = editor_pres_current_slide(s);
    lua_newtable(L);
    set_int(L, "slide", s->slide + 1);
    set_int(L, "slides", (long)s->doc.slides.len);
    set_int(L, "selected", s->selected + 1);
    set_int(L, "width", s->doc.width);
    set_int(L, "height", s->doc.height);
    set_int(L, "caret_para", s->caret_para + 1);
    set_int(L, "caret_off", s->caret_off);
    lua_pushstring(L, ed->mode_ == EDITOR_MODE_PRES_INSERT ? "insert" : "normal");
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, s->modified);
    lua_setfield(L, -2, "modified");
    set_str(L, "background", &slide->background);
    lua_newtable(L);
    for (size_t i = 0; i < slide->shapes.len; ++i) {
        const PresShape *sh = &slide->shapes.items[i];
        lua_newtable(L);
        lua_pushstring(L, pres_kind_name(sh->kind));
        lua_setfield(L, -2, "kind");
        set_str(L, "name", &sh->name);
        set_int(L, "x", sh->x);
        set_int(L, "y", sh->y);
        set_int(L, "w", sh->w);
        set_int(L, "h", sh->h);
        Str text = STR_INIT;
        pres_shape_plain_text(sh, &text);
        lua_pushstring(L, str_cstr(&text));
        str_free(&text);
        lua_setfield(L, -2, "text");
        set_str(L, "fill", &sh->fill);
        set_str(L, "line", &sh->line);
        set_str(L, "text_color", &sh->text_color);
        lua_pushnumber(L, sh->font_pt);
        lua_setfield(L, -2, "font_pt");
        lua_pushboolean(L, sh->is_title);
        lua_setfield(L, -2, "title");
        bool bold = sh->paras.len != 0, any = false;
        for (size_t p = 0; p < sh->paras.len; p++)
            for (size_t r = 0; r < sh->paras.items[p].runs.len; r++) {
                bold = bold && sh->paras.items[p].runs.items[r].bold;
                any = true;
            }
        lua_pushboolean(L, bold && any);
        lua_setfield(L, -2, "bold");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "shapes");
    return 1;
}

int l_pres_new(lua_State *L) {
    lua_pushinteger(L, editor_pres_new_buffer(lua_env_editor(L), luaL_optstring(L, 1, "")));
    return 1;
}

int l_pres_goto(lua_State *L) {
    PresSession *s = lua_pres(L);
    editor_pres_goto_slide(lua_env_editor(L), s, (int)luaL_checkinteger(L, 1) - 1);
    return 0;
}

int l_pres_select(lua_State *L) {
    PresSession *s = lua_pres(L);
    editor_pres_select(lua_env_editor(L), s, (int)luaL_optinteger(L, 1, 0) - 1);
    return 0;
}

int l_pres_add_slide(lua_State *L) {
    editor_pres_add_slide(lua_env_editor(L), lua_pres(L), lua_toboolean(L, 1) != 0);
    return 0;
}

int l_pres_delete_slide(lua_State *L) {
    editor_pres_delete_slide(lua_env_editor(L), lua_pres(L));
    return 0;
}

// mep.pres_add_shape("text"|"rect"|"roundrect"|"ellipse"|"line") -- selected.
int l_pres_add_shape(lua_State *L) {
    const char *k = luaL_checkstring(L, 1);
    PresShapeKind kind = PRES_SHAPE_RECT;
    if (strcmp(k, "text") == 0) kind = PRES_SHAPE_TEXT;
    else if (strcmp(k, "ellipse") == 0 || strcmp(k, "oval") == 0) kind = PRES_SHAPE_ELLIPSE;
    else if (strcmp(k, "roundrect") == 0) kind = PRES_SHAPE_ROUND_RECT;
    else if (strcmp(k, "line") == 0) kind = PRES_SHAPE_LINE;
    EditorState *ed = lua_env_editor(L);
    PresSession *s = lua_pres(L);
    editor_pres_add_shape(ed, s, kind);
    editor_pres_end_text(ed, s);
    lua_pushinteger(L, s->selected + 1);
    return 1;
}

int l_pres_delete_shape(lua_State *L) {
    editor_pres_delete_shape(lua_env_editor(L), lua_pres(L));
    return 0;
}

int l_pres_set_text(lua_State *L) {
    PresSession *s = lua_pres(L);
    editor_pres_set_shape_text(lua_env_editor(L), s, sv_from_cstr(luaL_checkstring(L, 1)));
    return 0;
}

int l_pres_set_geometry(lua_State *L) {
    PresSession *s = lua_pres(L);
    PresShape *sh = editor_pres_selected_shape(s);
    if (!sh) return luaL_error(L, "no shape selected");
    editor_pres_push_undo(s);
    sh->x = (long)luaL_checkinteger(L, 1);
    sh->y = (long)luaL_checkinteger(L, 2);
    sh->w = (long)luaL_checkinteger(L, 3);
    sh->h = (long)luaL_checkinteger(L, 4);
    editor_pres_mark_modified(lua_env_editor(L), s);
    return 0;
}

// mep.pres_style("b"|"i"|"u"|"s")
int l_pres_style(lua_State *L) {
    PresSession *s = lua_pres(L);
    editor_pres_toggle_style(lua_env_editor(L), s, luaL_checkstring(L, 1)[0]);
    return 0;
}

int l_pres_font_size(lua_State *L) {
    PresSession *s = lua_pres(L);
    editor_pres_step_font_size(lua_env_editor(L), s, luaL_checknumber(L, 1));
    return 0;
}

int l_pres_align(lua_State *L) {
    const char *a = luaL_checkstring(L, 1);
    const PresAlign align = strcmp(a, "center") == 0 ? PRES_ALIGN_CENTER
                            : strcmp(a, "right") == 0 ? PRES_ALIGN_RIGHT
                                                      : PRES_ALIGN_LEFT;
    editor_pres_set_align(lua_env_editor(L), lua_pres(L), align);
    return 0;
}

// mep.pres_color("fill"|"text"|"outline"|"background", "#rrggbb" or "")
int l_pres_color(lua_State *L) {
    const char *which = luaL_checkstring(L, 1);
    const char *color = luaL_optstring(L, 2, "");
    EditorState *ed = lua_env_editor(L);
    PresSession *s = lua_pres(L);
    Str rgb = pres_normalize_color(sv_from_cstr(color));  // after every check: nothing to leak
    if (strcmp(which, "background") == 0)
        editor_pres_set_background(ed, s, sv_make(rgb.ptr, rgb.len));
    else
        editor_pres_set_color(ed, s, strcmp(which, "fill") == 0 ? 1 : strcmp(which, "outline") == 0 ? 3 : 2,
                              sv_make(rgb.ptr, rgb.len));
    str_free(&rgb);
    return 0;
}

// mep.pres_math(tex) -- :PresMath: inline maths at the caret while typing,
// else the selected equation's TeX, or a new equation.
int l_pres_math(lua_State *L) {
    PresSession *s = lua_pres(L);
    editor_pres_math(lua_env_editor(L), s, sv_from_cstr(luaL_checkstring(L, 1)));
    return 0;
}

// mep.pres_theme([on]) -> on: theme colours (Ctrl-R) set, or read.
int l_pres_theme(lua_State *L) {
    PresSession *s = lua_pres(L);
    if (!lua_isnoneornil(L, 1)) s->theme_colors = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, s->theme_colors);
    return 1;
}

int l_pres_undo(lua_State *L) {
    editor_pres_undo(lua_env_editor(L), lua_pres(L));
    return 0;
}

int l_pres_redo(lua_State *L) {
    editor_pres_redo(lua_env_editor(L), lua_pres(L));
    return 0;
}
