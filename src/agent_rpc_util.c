// The agent_rpc_*.c method files' shared helpers (agent_rpc_internal.h).

#include "agent_rpc_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/array.h"
#include "editor_bridge.h"
#include "editor_layout_state.h"
#include "editor_state.h"
#include "model3d_doc.h"

// --- Errors ---------------------------------------------------------------

bool arpc_fail(AgentRpcCall *call, int code, const char *message) {
    *call->error_code = code;
    str_set(call->error_message, sv_from_cstr(message));
    return false;
}

bool arpc_fail_sv(AgentRpcCall *call, int code, const char *prefix, StrView detail) {
    *call->error_code = code;
    str_set(call->error_message, sv_from_cstr(prefix));
    str_append(call->error_message, detail);
    return false;
}

bool arpc_fail_int(AgentRpcCall *call, int code, const char *prefix, int value) {
    char digits[16];
    snprintf(digits, sizeof digits, "%d", value);
    return arpc_fail_sv(call, code, prefix, sv_from_cstr(digits));
}

// --- Params ---------------------------------------------------------------

const JsonValue *arpc_get(const JsonValue *obj, const char *key) {
    return obj ? json_object_get(obj, sv_from_cstr(key)) : NULL;
}

bool arpc_has(const JsonValue *obj, const char *key) { return arpc_get(obj, key) != NULL; }

int arpc_d2i(double d) {
    if (!(d > -2147483649.0 && d < 2147483648.0)) return INT_MIN;
    return (int)d;
}

int arpc_as_int(const JsonValue *value, int fallback) {
    return value && value->type == JSON_NUMBER ? arpc_d2i(value->number) : fallback;
}

double arpc_as_num(const JsonValue *value, double fallback) {
    return value && value->type == JSON_NUMBER ? value->number : fallback;
}

bool arpc_as_bool(const JsonValue *value, bool fallback) {
    return value && value->type == JSON_BOOL ? value->boolean : fallback;
}

StrView arpc_as_str(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

StrView arpc_as_str_or(const JsonValue *value, const char *fallback) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : sv_from_cstr(fallback);
}

bool arpc_is_number(const JsonValue *value) { return value && value->type == JSON_NUMBER; }
bool arpc_is_string(const JsonValue *value) { return value && value->type == JSON_STRING; }
bool arpc_is_array(const JsonValue *value) { return value && value->type == JSON_ARRAY; }
bool arpc_is_object(const JsonValue *value) { return value && value->type == JSON_OBJECT; }

const JsonValue *arpc_items(const JsonValue *value, size_t *count) {
    if (!arpc_is_array(value)) {
        *count = 0;
        return NULL;
    }
    *count = value->len;
    return value->items;
}

int arpc_int(const JsonValue *obj, const char *key, int fallback) { return arpc_as_int(arpc_get(obj, key), fallback); }
double arpc_num(const JsonValue *obj, const char *key, double fallback) { return arpc_as_num(arpc_get(obj, key), fallback); }
bool arpc_bool(const JsonValue *obj, const char *key, bool fallback) { return arpc_as_bool(arpc_get(obj, key), fallback); }
StrView arpc_str(const JsonValue *obj, const char *key) { return arpc_as_str(arpc_get(obj, key)); }
StrView arpc_str_or(const JsonValue *obj, const char *key, const char *fallback) {
    return arpc_as_str_or(arpc_get(obj, key), fallback);
}

void arpc_ints(const JsonValue *obj, const char *key, AgentRpcInts *out) {
    size_t count = 0;
    const JsonValue *items = arpc_items(arpc_get(obj, key), &count);
    for (size_t i = 0; i < count; i++) array_push(out, arpc_as_int(&items[i], -1));
}

// --- Results --------------------------------------------------------------

JsonValue *arpc_set(JsonValue *obj, const char *key) { return json_object_set(obj, sv_from_cstr(key)); }
void arpc_set_num(JsonValue *obj, const char *key, double value) { json_set_number(arpc_set(obj, key), value); }
void arpc_set_bool(JsonValue *obj, const char *key, bool value) { json_set_bool(arpc_set(obj, key), value); }
void arpc_set_str(JsonValue *obj, const char *key, StrView value) { json_set_string(arpc_set(obj, key), value); }
void arpc_set_cstr(JsonValue *obj, const char *key, const char *value) {
    json_set_string(arpc_set(obj, key), sv_from_cstr(value));
}
void arpc_set_null(JsonValue *obj, const char *key) { json_set_null(arpc_set(obj, key)); }

void arpc_put(JsonValue *obj, const char *key, JsonValue *value) {
    JsonValue *slot = arpc_set(obj, key);
    json_free(slot);
    *slot = *value;
    json_init(value);
}

void arpc_push(JsonValue *arr, JsonValue *value) {
    JsonValue *slot = json_array_push(arr);
    *slot = *value;
    json_init(value);
}

void arpc_push_num(JsonValue *arr, double value) { json_set_number(json_array_push(arr), value); }
void arpc_push_str(JsonValue *arr, StrView value) { json_set_string(json_array_push(arr), value); }

// --- Shared shapes --------------------------------------------------------

void arpc_cursor_json(JsonValue *out, int row, int col) {
    json_set_object(out);
    arpc_set_num(out, "row", row);
    arpc_set_num(out, "col", col);
}

void arpc_pane_json(JsonValue *out, const Pane *pane) {
    json_set_object(out);
    arpc_set_num(out, "id", pane->id);
    arpc_set_num(out, "buffer_id", pane->buffer_id);
    arpc_cursor_json(arpc_set(out, "cursor"), pane->cursor.row, pane->cursor.col);
    arpc_cursor_json(arpc_set(out, "visual_anchor"), pane->visual_anchor.row, pane->visual_anchor.col);
    arpc_set_num(out, "scroll_row", pane->scroll_row);
    // The sub-row part of that scroll position: how many of scroll_row's
    // own visual slots are above the top of the pane (Pane::scroll_sub,
    // nonzero only part-way over a tall org figure). Reported so a test
    // driving j/k over a figure can see the view move at all -- scroll_row
    // alone stays put for the whole slide.
    arpc_set_num(out, "scroll_sub", pane->scroll_sub);
}

void arpc_split_node_json(JsonValue *out, const SplitNode *node) {
    json_set_object(out);
    if (node->dir == SPLIT_LEAF) {
        arpc_set_cstr(out, "dir", "leaf");
        arpc_pane_json(arpc_set(out, "pane"), &node->pane);
        return;
    }
    arpc_set_cstr(out, "dir", node->dir == SPLIT_HORIZONTAL ? "horizontal" : "vertical");
    JsonValue children;
    json_init(&children);
    json_set_array(&children);
    for (size_t i = 0; i < node->children.len; i++) {
        JsonValue child;
        json_init(&child);
        arpc_split_node_json(&child, node->children.items[i]);
        arpc_push(&children, &child);
    }
    arpc_put(out, "children", &children);
    JsonValue shares;
    json_init(&shares);
    json_set_array(&shares);
    for (size_t i = 0; i < node->shares.len; i++) arpc_push_num(&shares, (double)node->shares.items[i]);
    arpc_put(out, "shares", &shares);
}

void arpc_buffer_summary_json(JsonValue *out, EditorState *editor, int buffer_id) {
    const BufferCore *buf = editor_buffer_core_at(editor, buffer_id);
    json_set_object(out);
    arpc_set_num(out, "id", buffer_id);
    arpc_set_str(out, "filename", str_view(&buf->filename));
    arpc_set_bool(out, "modified", buf->modified);
    arpc_set_num(out, "line_count", (int)buf->lines.len);
    arpc_set_num(out, "workspace_id", buf->workspace_id);
}

void arpc_vec3_json(JsonValue *out, const Model3DVec3 *v) {
    json_set_object(out);
    arpc_set_num(out, "x", (double)v->x);
    arpc_set_num(out, "y", (double)v->y);
    arpc_set_num(out, "z", (double)v->z);
}

void arpc_object_json(JsonValue *out, const Model3DScene *scene, const Model3DObject *obj) {
    json_set_object(out);
    arpc_set_num(out, "id", obj->id);
    arpc_set_str(out, "name", str_view(&obj->name));
    arpc_set_bool(out, "visible", obj->visible);
    arpc_vec3_json(arpc_set(out, "position"), &obj->position);
    arpc_vec3_json(arpc_set(out, "rotation"), &obj->rotation_deg);
    arpc_vec3_json(arpc_set(out, "scale"), &obj->scale);
    JsonValue *color = arpc_set(out, "color");
    json_set_object(color);
    arpc_set_num(color, "r", (double)obj->color.r);
    arpc_set_num(color, "g", (double)obj->color.g);
    arpc_set_num(color, "b", (double)obj->color.b);
    arpc_set_num(color, "a", (double)obj->color.a);
    const bool has_mesh = obj->mesh_index >= 0 && obj->mesh_index < (int)scene->meshes.len;
    const Model3DMesh *mesh = has_mesh ? &scene->meshes.items[obj->mesh_index] : NULL;
    arpc_set_num(out, "tri_count", mesh ? (int)(mesh->indices.len / 3) : 0);
    arpc_set_num(out, "parent", obj->parent);                // -1 if none (Phase 3 grouping)
    arpc_set_num(out, "texture_index", obj->texture_index);  // -1 if none (Phase 3 materials/textures)
    arpc_set_num(out, "vertex_count", mesh ? (int)(mesh->positions.len / 3) : 0);
}

// --- Layout ---------------------------------------------------------------

const Project *arpc_active_project(const EditorState *editor) {
    return &editor->projects_.items[editor->active_project_];
}

const Workspace *arpc_active_workspace(const EditorState *editor) {
    const Project *p = arpc_active_project(editor);
    return &p->workspaces.items[p->active_workspace];
}

int arpc_buffer_count(const EditorState *editor) { return (int)editor->buffers_.len; }

const Pane *arpc_cur_pane(const EditorState *editor) {
    if (editor->float_node_) return &editor->float_node_->pane;
    const Workspace *ws = arpc_active_workspace(editor);
    const Tab *tab = &ws->tabs.items[ws->active_tab];
    return &editor_split_find(tab->root, tab->active_pane_id)->pane;
}
