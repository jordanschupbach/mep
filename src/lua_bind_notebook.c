// mep.notebook_* -- Jupyter/R Markdown notebooks (editor_notebook.c; the
// kernel registry and figure export still go through editor_bridge.h).

#include "lua_bind_notebook.h"

#include "editor_bridge.h"
#include "editor_notebook.h"
#include "editor_state.h"
#include "lua_env.h"
#include "notebook_doc.h"

#include "lauxlib.h"
#include "lua.h"

#include <string.h>

static NbCellType notebook_type_from_string(const char *s) {
    const char *t = s ? s : "code";
    if (strcmp(t, "markdown") == 0 || strcmp(t, "md") == 0) return NB_CELL_MARKDOWN;
    if (strcmp(t, "raw") == 0) return NB_CELL_RAW;
    return NB_CELL_CODE;
}

static int notebook_index_arg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? -1 : (int)luaL_checkinteger(L, idx);
}

static const char *notebook_cell_type_name(NbCellType t) {
    return t == NB_CELL_CODE ? "code" : t == NB_CELL_MARKDOWN ? "markdown" : "raw";
}

// Pushes a Str (up to its first NUL, as the C++ c_str() pushes did) or nil when empty.
static void notebook_push_str_or_nil(lua_State *L, const Str *s) {
    if (s->len == 0) {
        lua_pushnil(L);
    } else {
        lua_pushstring(L, str_cstr(s));
    }
}

/**
 * @brief Implements mep.notebook_is_buffer(buffer_id?): whether a buffer (default: the current one) is an open .ipynb notebook.
 * @param L Lua state; optional arg 1 is a buffer id.
 * @return Number of values pushed (1: boolean).
 */
int l_notebook_is_buffer(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int id = lua_isnoneornil(L, 1) ? editor_current_buffer_id(ed) : (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_notebook_find(ed, id) != NULL);
    return 1;
}

/**
 * @brief Implements mep.notebook_run_cell(index?): queues a code cell (default: the one under the cursor) on the kernel.
 * @param L Lua state; optional arg 1 is a 0-based cell index.
 * @return Number of values pushed (1: true if the cell was queued).
 */
int l_notebook_run_cell(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = editor_current_buffer_id(ed);
    int cell_index = notebook_index_arg(L, 1);
    bool queued = false;
    if (cell_index < 0) {
        // The cursor's cell (the buffer is the current one by construction).
        cell_index = editor_notebook_cell_at_cursor(ed);
        if (cell_index >= 0) queued = editor_notebook_run_cell(ed, buffer_id, cell_index);
    } else {
        queued = editor_notebook_run_cell(ed, buffer_id, cell_index);
    }
    lua_pushboolean(L, queued);
    return 1;
}

/** @brief Implements mep.notebook_run_all(): queues every code cell of the current notebook in order. */
int l_notebook_run_all(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_notebook_run_all(ed, editor_current_buffer_id(ed));
    return 0;
}

/** @brief Implements mep.notebook_run_and_advance(): runs the cell under the cursor and moves to the next (Shift+Enter). */
int l_notebook_run_and_advance(lua_State *L) {
    editor_notebook_run_cell_at_cursor(lua_env_editor(L), /*advance=*/true, /*insert_below=*/false);
    return 0;
}

/** @brief Implements mep.notebook_run_and_insert(): runs the cell under the cursor and inserts a new one below (Alt+Enter). */
int l_notebook_run_and_insert(lua_State *L) {
    editor_notebook_run_cell_at_cursor(lua_env_editor(L), /*advance=*/false, /*insert_below=*/true);
    return 0;
}

/** @brief Implements mep.notebook_interrupt(): sends KeyboardInterrupt to the running cell and drops the queue. */
int l_notebook_interrupt(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_notebook_interrupt(ed, editor_current_buffer_id(ed));
    return 0;
}

/** @brief Implements mep.notebook_restart_kernel(): kills and relaunches the current notebook's kernel. */
int l_notebook_restart_kernel(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_notebook_restart_kernel(ed, editor_current_buffer_id(ed));
    return 0;
}

/**
 * @brief Implements mep.notebook_clear_outputs(index?): clears one cell's outputs (default: the cursor's cell); pass -1 for every cell.
 * @param L Lua state; optional arg 1 is a 0-based cell index or -1.
 * @return Number of values pushed (0).
 */
int l_notebook_clear_outputs(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int idx = lua_isnoneornil(L, 1) ? editor_notebook_cell_at_cursor(ed) : (int)luaL_checkinteger(L, 1);
    if (lua_isnoneornil(L, 1) && idx < 0) return 0;
    editor_notebook_clear_outputs(ed, editor_current_buffer_id(ed), idx);
    return 0;
}

/**
 * @brief Implements mep.notebook_insert_cell(below, type?): inserts an empty cell above/below the cursor's cell and moves into it.
 * @param L Lua state; arg 1 is a boolean (true = below), optional arg 2 is "code"/"markdown"/"raw".
 * @return Number of values pushed (1: the new cell's 0-based index, or -1).
 */
int l_notebook_insert_cell(lua_State *L) {
    bool below = lua_toboolean(L, 1) != 0;
    NbCellType type = notebook_type_from_string(luaL_optstring(L, 2, "code"));
    lua_pushinteger(L, editor_notebook_insert_cell(lua_env_editor(L), -1, below, type));
    return 1;
}

/** @brief Implements mep.notebook_delete_cell(index?): deletes a cell (default: the cursor's). */
int l_notebook_delete_cell(lua_State *L) {
    editor_notebook_delete_cell(lua_env_editor(L), notebook_index_arg(L, 1));
    return 0;
}

/**
 * @brief Implements mep.notebook_set_cell_type(type, index?): changes a cell's type ("code"/"markdown"/"raw").
 * @param L Lua state; arg 1 is the type name, optional arg 2 a 0-based cell index.
 * @return Number of values pushed (0).
 */
int l_notebook_set_cell_type(lua_State *L) {
    NbCellType type = notebook_type_from_string(luaL_checkstring(L, 1));
    editor_notebook_set_cell_type(lua_env_editor(L), notebook_index_arg(L, 2), type);
    return 0;
}

/**
 * @brief Implements mep.notebook_move_cell(delta): swaps the cursor's cell with its neighbor (-1 up, +1 down).
 * @param L Lua state; arg 1 is the delta.
 * @return Number of values pushed (0).
 */
int l_notebook_move_cell(lua_State *L) {
    editor_notebook_move_cell(lua_env_editor(L), -1, (int)luaL_checkinteger(L, 1));
    return 0;
}

/**
 * @brief Implements mep.notebook_cell_index(): the 0-based index of the cell under the cursor, or -1.
 * @param L Lua state.
 * @return Number of values pushed (1: integer).
 */
int l_notebook_cell_index(lua_State *L) {
    lua_pushinteger(L, editor_notebook_cell_at_cursor(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_count(): how many cells the current notebook buffer's text has.
 * @param L Lua state.
 * @return Number of values pushed (1: integer, 0 for a non-notebook buffer).
 */
int l_notebook_cell_count(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const NotebookSession *sess = editor_notebook_refresh(ed, editor_current_buffer_id(ed));
    lua_pushinteger(L, sess ? (lua_Integer)sess->spans.len : 0);
    return 1;
}

/**
 * @brief Implements mep.notebook_format(): "ipynb" or "rmd" for the current notebook buffer, nil otherwise.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_notebook_format(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const NotebookSession *sess = editor_notebook_find(ed, editor_current_buffer_id(ed));
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, sess->format == NB_FORMAT_RMD ? "rmd" : "ipynb");
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_type(index): "code", "markdown" or "raw" for a cell of the current notebook.
 * @param L Lua state; arg 1 is a 0-based cell index.
 * @return Number of values pushed (1: the type, or nil when out of range / not a notebook).
 */
int l_notebook_cell_type(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const NotebookSession *sess = editor_notebook_refresh(ed, editor_current_buffer_id(ed));
    const lua_Integer i = luaL_checkinteger(L, 1);
    if (!sess || i < 0 || i >= (lua_Integer)sess->spans.len) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, notebook_cell_type_name(sess->spans.items[i].type));
    return 1;
}

/**
 * @brief Implements mep.notebook_goto_cell(index): moves the cursor to a cell's first body row (index clamped).
 * @param L Lua state; arg 1 is a 0-based cell index.
 * @return Number of values pushed (1: true if the cursor moved).
 */
int l_notebook_goto_cell(lua_State *L) {
    lua_pushboolean(L, editor_notebook_goto_cell(lua_env_editor(L), (int)luaL_checkinteger(L, 1)));
    return 1;
}

/**
 * @brief Implements mep.notebook_set_python(command): sets the interpreter notebook kernels launch with (default "python3").
 * @param L Lua state; arg 1 is the executable name or path.
 * @return Number of values pushed (0).
 */
int l_notebook_set_python(lua_State *L) {
    editor_notebook_set_python(lua_env_editor(L), luaL_checkstring(L, 1));
    return 0;
}

/**
 * @brief Implements mep.notebook_set_fig_path(prefix): where .Rmd chunk plots are exported (knitr's fig.path; "" = off).
 * @param L Lua state; arg 1 the prefix, relative to the document (default "figures/").
 * @return Number of values pushed (0).
 */
int l_notebook_set_fig_path(lua_State *L) {
    editor_notebook_set_fig_path(lua_env_editor(L), luaL_checkstring(L, 1));
    return 0;
}

/**
 * @brief Implements mep.notebook_open_figure(cell, output): opens a plot output in the image viewer, as clicking it does.
 * @param L Lua state; arg 1 the 0-based cell index, arg 2 the 0-based output index (current buffer).
 * @return Number of values pushed (0).
 */
int l_notebook_open_figure(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = editor_current_buffer_id(ed);
    const int cell = (int)luaL_checkinteger(L, 1);
    const int output = (int)luaL_checkinteger(L, 2);
    editor_notebook_open_figure(ed, buffer_id, cell, output);
    return 0;
}

/**
 * @brief Implements mep.notebook_figure_path(cell, output): the file a plot output is exported to, or nil.
 * @param L Lua state; arg 1 the 0-based cell index, arg 2 the 0-based output index (current buffer).
 * @return Number of values pushed (1).
 */
int l_notebook_figure_path(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = editor_current_buffer_id(ed);
    const int cell = (int)luaL_checkinteger(L, 1);
    const int output = (int)luaL_checkinteger(L, 2);
    Str p = STR_INIT;
    editor_notebook_figure_path(ed, buffer_id, cell, output, &p);
    notebook_push_str_or_nil(L, &p);
    str_free(&p);
    return 1;
}

// Reads a kernel "mode" string into the enum (default Script -- the
// safest for an unknown value, since a stateless run can't corrupt a
// long-lived process's namespace).
static NbKernelMode notebook_mode_from_string(const char *s) {
    const char *m = s ? s : "";
    if (strcmp(m, "python") == 0) return NB_KERNEL_PYTHON;
    if (strcmp(m, "protocol") == 0) return NB_KERNEL_PROTOCOL;
    if (strcmp(m, "r") == 0) return NB_KERNEL_R;
    return NB_KERNEL_SCRIPT;
}

static void notebook_free_spec_box(void *payload) { editor_notebook_specs_free((NbKernelSpecArray *)payload); }

// The string field `name` of the table on top, up to its first NUL ("" when not a string).
static Str notebook_string_field(lua_State *L, const char *name) {
    lua_getfield(L, -1, name);
    Str s = str_from_cstr(lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
    return s;
}

/**
 * @brief Implements mep.notebook_set_kernels(list): replaces the code-cell kernel registry.
 * @param L Lua state; arg 1 is an array of {name=, display_name=, language=, command=<array>, mode=} tables.
 * @return Number of values pushed (0).
 */
int l_notebook_set_kernels(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    // Boxed: a metamethod raising part-way leaves nothing to leak.
    NbKernelSpecArray *specs =
        (NbKernelSpecArray *)lua_env_box_new(L, sizeof(NbKernelSpecArray), notebook_free_spec_box);
    lua_Integer n = luaL_len(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (lua_istable(L, -1)) {
            NbKernelSpec blank;
            memset(&blank, 0, sizeof blank);
            array_push(specs, blank);
            NbKernelSpec *spec = &specs->items[specs->len - 1];
            spec->mode = NB_KERNEL_SCRIPT;
            spec->name = notebook_string_field(L, "name");
            spec->display_name = notebook_string_field(L, "display_name");
            spec->language = notebook_string_field(L, "language");
            lua_getfield(L, -1, "mode");
            spec->mode = notebook_mode_from_string(lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL);
            lua_pop(L, 1);
            lua_getfield(L, -1, "command");
            if (lua_istable(L, -1)) {
                lua_Integer cn = luaL_len(L, -1);
                for (lua_Integer c = 1; c <= cn; c++) {
                    lua_rawgeti(L, -1, c);
                    if (lua_isstring(L, -1)) strlist_push(&spec->command, sv_from_cstr(lua_tostring(L, -1)));
                    lua_pop(L, 1);
                }
            } else if (lua_isstring(L, -1)) {
                strlist_push(&spec->command, sv_from_cstr(lua_tostring(L, -1)));
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    editor_notebook_set_kernels(lua_env_editor(L), specs->items, specs->len);
    lua_env_box_free(specs);
    return 0;
}

/**
 * @brief Implements mep.notebook_kernels(): array of {name=, display_name=, language=} for every registered kernel.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_notebook_kernels(lua_State *L) {
    NbKernelSpecArray specs = {NULL, 0, 0};
    editor_notebook_host_kernels(lua_env_editor(L), false, &specs);
    lua_createtable(L, (int)specs.len, 0);
    for (size_t i = 0; i < specs.len; i++) {
        lua_newtable(L);
        lua_pushstring(L, str_cstr(&specs.items[i].name));
        lua_setfield(L, -2, "name");
        lua_pushstring(L, str_cstr(&specs.items[i].display_name));
        lua_setfield(L, -2, "display_name");
        lua_pushstring(L, str_cstr(&specs.items[i].language));
        lua_setfield(L, -2, "language");
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    editor_notebook_specs_free(&specs);
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_kernel(index?): the kernel name a cell effectively runs on (its own or the default).
 * @param L Lua state; optional arg 1 is a 0-based cell index (default: the cursor's cell).
 * @return Number of values pushed (1: string, or nil outside a notebook).
 */
int l_notebook_cell_kernel(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = editor_current_buffer_id(ed);
    const int cell = notebook_index_arg(L, 1);
    Str name = STR_INIT;
    editor_notebook_cell_kernel_for(ed, buffer_id, cell, &name);
    if (name.len == 0 && editor_notebook_find(ed, editor_current_buffer_id(ed)) == NULL) {
        lua_pushnil(L);
    } else {
        lua_pushstring(L, str_cstr(&name));
    }
    str_free(&name);
    return 1;
}

/**
 * @brief Implements mep.notebook_set_cell_kernel(name, index?): sets which kernel a cell runs on.
 * @param L Lua state; arg 1 is the kernel name (or "" to follow the notebook default), optional arg 2 a 0-based cell index.
 * @return Number of values pushed (1: true on success).
 */
int l_notebook_set_cell_kernel(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const char *name = luaL_optstring(L, 1, "");
    const int buffer_id = editor_current_buffer_id(ed);
    const int cell = notebook_index_arg(L, 2);
    lua_pushboolean(L, editor_notebook_set_cell_kernel(ed, buffer_id, cell, name));
    return 1;
}

/**
 * @brief Implements mep.notebook_default_kernel(): the kernel name cells run on when they pick none.
 * @param L Lua state.
 * @return Number of values pushed (1: string, or nil outside a notebook).
 */
int l_notebook_default_kernel(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    Str name = STR_INIT;
    editor_notebook_default_kernel_name(ed, editor_current_buffer_id(ed), &name);
    notebook_push_str_or_nil(L, &name);
    str_free(&name);
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_language(row): the treesitter filetype for the cell containing a 1-based buffer row.
 * @param L Lua state; arg 1 is a 1-based buffer row.
 * @return Number of values pushed (1: string like "py"/"r"/"md", or nil for none).
 */
int l_notebook_cell_language(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int row = (int)luaL_checkinteger(L, 1) - 1;  // Lua rows are 1-based
    Str lang = STR_INIT;
    editor_notebook_cell_language_at_row(ed, editor_current_buffer_id(ed), row, &lang);
    notebook_push_str_or_nil(L, &lang);
    str_free(&lang);
    return 1;
}

// Returns the current code cell's source bounds and its selected kernel
// language. Bounds are 1-based and end-exclusive, matching replace_lines.
int l_notebook_lsp_context(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int row = (int)luaL_checkinteger(L, 1) - 1;
    int first = 0, end = 0;
    Str language = STR_INIT;
    if (!editor_notebook_cell_lsp_context(ed, editor_current_buffer_id(ed), row, &first, &end, &language)) {
        str_free(&language);
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, first + 1);
    lua_setfield(L, -2, "first_row");
    lua_pushinteger(L, end + 1);
    lua_setfield(L, -2, "end_row");
    lua_pushstring(L, str_cstr(&language));
    lua_setfield(L, -2, "language");
    str_free(&language);
    return 1;
}

/**
 * @brief Implements mep.notebook_status(): {status=, python=, cells=, running=, queued=} for the current notebook, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_notebook_status(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = editor_current_buffer_id(ed);
    const NotebookSession *sess = editor_notebook_refresh(ed, buffer_id);
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    // The reported status/python/error describe the notebook's default
    // kernel (what a cell runs on unless it picks another); `running`/
    // `queued` are notebook-wide since runs are sequential across kernels.
    Str default_kernel = STR_INIT;
    editor_notebook_default_kernel_name(ed, buffer_id, &default_kernel);
    NotebookSession *found = editor_notebook_find(ed, buffer_id);
    const NotebookKernelProc *kp =
        found ? editor_notebook_kernel_find(found, sv_make(default_kernel.ptr, default_kernel.len)) : NULL;
    lua_newtable(L);
    lua_pushstring(L, kp ? str_cstr(&kp->status) : "not started");
    lua_setfield(L, -2, "status");
    lua_pushstring(L, kp ? str_cstr(&kp->version) : "");
    lua_setfield(L, -2, "python");
    lua_pushstring(L, str_cstr(&default_kernel));
    lua_setfield(L, -2, "kernel");
    lua_pushinteger(L, (lua_Integer)sess->doc.cells.len);
    lua_setfield(L, -2, "cells");
    lua_pushboolean(L, sess->running_uid != 0);
    lua_setfield(L, -2, "running");
    lua_pushinteger(L, (lua_Integer)sess->run_queue.len);
    lua_setfield(L, -2, "queued");
    lua_pushstring(L, kp ? str_cstr(&kp->last_error) : "");
    lua_setfield(L, -2, "error");
    str_free(&default_kernel);
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_outputs(index): array of {kind=, name=, text=, has_image=, execution_count=} for a cell's
 * outputs (cell_type/execution_count/source on the table too), or nil -- what tests/agents use to read results back.
 * @param L Lua state; arg 1 is a 0-based cell index.
 * @return Number of values pushed (1).
 */
int l_notebook_cell_outputs(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const NotebookSession *sess = editor_notebook_refresh(ed, editor_current_buffer_id(ed));
    int idx = (int)luaL_checkinteger(L, 1);
    if (!sess || idx < 0 || (size_t)idx >= sess->doc.cells.len) {
        lua_pushnil(L);
        return 1;
    }
    const NbCell *cell = &sess->doc.cells.items[idx];
    lua_newtable(L);
    lua_pushstring(L, notebook_cell_type_name(cell->type));
    lua_setfield(L, -2, "cell_type");
    lua_pushinteger(L, cell->execution_count);
    lua_setfield(L, -2, "execution_count");
    lua_pushstring(L, str_cstr(&cell->source));
    lua_setfield(L, -2, "source");
    lua_pushstring(L, cell->run_state == NB_RUN_IDLE ? "idle" : cell->run_state == NB_RUN_QUEUED ? "queued" : "running");
    lua_setfield(L, -2, "run_state");
    lua_newtable(L);
    for (size_t i = 0; i < cell->outputs.len; i++) {
        const NbOutput *o = &cell->outputs.items[i];
        lua_newtable(L);
        const char *kind = o->kind == NB_OUT_STREAM           ? "stream"
                           : o->kind == NB_OUT_EXECUTE_RESULT ? "execute_result"
                           : o->kind == NB_OUT_DISPLAY_DATA   ? "display_data"
                                                              : "error";
        lua_pushstring(L, kind);
        lua_setfield(L, -2, "kind");
        lua_pushstring(L, str_cstr(&o->name));
        lua_setfield(L, -2, "name");
        lua_pushstring(L, str_cstr(&o->text));
        lua_setfield(L, -2, "text");
        lua_pushboolean(L, o->image_png.len != 0);
        lua_setfield(L, -2, "has_image");
        lua_pushinteger(L, o->execution_count);
        lua_setfield(L, -2, "execution_count");
        lua_pushstring(L, str_cstr(&o->ename));
        lua_setfield(L, -2, "ename");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "outputs");
    return 1;
}
