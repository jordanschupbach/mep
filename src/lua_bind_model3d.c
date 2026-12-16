// mep.model_* -- the in-pane 3D modeler (editor_model3d.c, model3d_doc.h),
// and mep.model3d_set_blend_importer.

#include "lua_bind_model3d.h"

#include "editor_model3d.h"
#include "editor_state.h"
#include "lua_env.h"
#include "model3d_blend_import.h"
#include "model3d_doc.h"

#include "lauxlib.h"
#include "lua.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/** @brief Implements mep.model3d_set_blend_importer(name): backs mep.opt.blend_importer ('builtin', 'auto' or 'blender'). */
int l_model3d_set_blend_importer(lua_State *L) {
    // builtin: mep's own .blend reader (the default); auto: the reader, then
    // the Blender CLI when it fails; blender: always the CLI. Returns the
    // importer now in effect; an unknown name raises an error.
    Model3DBlendImporter mode = MODEL3D_BLEND_BUILTIN;
    const char *name = lua_tostring(L, 1);
    if (!model3d_parse_blend_importer(sv_from_cstr(name ? name : ""), &mode)) {
        return luaL_error(L, "blend_importer: expected 'builtin', 'auto' or 'blender', got '%s'", name ? name : "?");
    }
    model3d_set_blend_importer(mode);
    lua_pushstring(L, model3d_blend_importer_name(mode));
    return 1;
}

// --- In-pane 3D modeler (MODEL3D.md) -- unlike the raster image editor
// (which has no mep.* surface at all, only UI automation), the modeler
// gets a real Lua API so a scene can be built/queried/saved without any
// mouse/keyboard automation -- see MEP_AGENT_API.md's "in-pane 3D modeler"
// section. Every l_model_* function below is a thin wrapper around one
// editor_model3d_* function; each has a matching agent_rpc_model.c `model.*`
// method (thin RPC wrapper around the same function) and mcp_bridge.c
// `mep_model_*` tool.

static int m3d_int_arg(lua_State *L, int idx) { return (int)luaL_checkinteger(L, idx); }

// Reads an optional {x=,y=,z=} table field into *out, leaving *out untouched
// if the field is absent (any component defaults to 0 if the sub-table omits
// it). Returns whether the field was present (a table).
static bool m3d_read_vec3_field(lua_State *L, int idx, const char *name, Model3DVec3 *out) {
    lua_getfield(L, idx, name);
    bool present = lua_istable(L, -1);
    if (present) {
        lua_getfield(L, -1, "x");
        out->x = (float)luaL_optnumber(L, -1, 0);
        lua_pop(L, 1);
        lua_getfield(L, -1, "y");
        out->y = (float)luaL_optnumber(L, -1, 0);
        lua_pop(L, 1);
        lua_getfield(L, -1, "z");
        out->z = (float)luaL_optnumber(L, -1, 0);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return present;
}

// Reads x/y/z of the table at `idx` (each defaulting to 0).
static Model3DVec3 m3d_read_xyz(lua_State *L, int idx) {
    Model3DVec3 pos = {0.0f, 0.0f, 0.0f};
    lua_getfield(L, idx, "x");
    pos.x = (float)luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    lua_getfield(L, idx, "y");
    pos.y = (float)luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    lua_getfield(L, idx, "z");
    pos.z = (float)luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    return pos;
}

// Pushes a vector as an {x=,y=,z=} Lua table.
static void m3d_push_vec3(lua_State *L, Model3DVec3 v) {
    lua_newtable(L);
    lua_pushnumber(L, (lua_Number)v.x);
    lua_setfield(L, -2, "x");
    lua_pushnumber(L, (lua_Number)v.y);
    lua_setfield(L, -2, "y");
    lua_pushnumber(L, (lua_Number)v.z);
    lua_setfield(L, -2, "z");
}

// Maps a primitive-kind name ("cube"/"sphere"/"cylinder"/"cone"/"plane"/
// "torus"/"wedge", case-insensitive) to its kind, MODEL3D_PRIM_NONE if
// unrecognized.
static Model3DPrimitiveKind m3d_parse_primitive_kind(const char *name) {
    static const struct {
        const char *name;
        Model3DPrimitiveKind kind;
    } kinds[] = {{"cube", MODEL3D_PRIM_CUBE},   {"sphere", MODEL3D_PRIM_SPHERE}, {"cylinder", MODEL3D_PRIM_CYLINDER},
                 {"cone", MODEL3D_PRIM_CONE},   {"plane", MODEL3D_PRIM_PLANE},   {"torus", MODEL3D_PRIM_TORUS},
                 {"wedge", MODEL3D_PRIM_WEDGE}};
    char lower[16];
    size_t n = strlen(name);
    if (n >= sizeof lower) return MODEL3D_PRIM_NONE;
    for (size_t i = 0; i <= n; i++) lower[i] = (char)tolower((unsigned char)name[i]);
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        if (strcmp(lower, kinds[i].name) == 0) return kinds[i].kind;
    }
    return MODEL3D_PRIM_NONE;
}

// Pushes one object as a Lua table (id, name, visible, position/rotation/
// scale, color, tri_count).
static void m3d_push_object(lua_State *L, const Model3DScene *scene, const Model3DObject *obj) {
    lua_newtable(L);
    lua_pushinteger(L, obj->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, str_cstr(&obj->name));
    lua_setfield(L, -2, "name");
    lua_pushboolean(L, obj->visible);
    lua_setfield(L, -2, "visible");
    m3d_push_vec3(L, obj->position);
    lua_setfield(L, -2, "position");
    m3d_push_vec3(L, obj->rotation_deg);
    lua_setfield(L, -2, "rotation");
    m3d_push_vec3(L, obj->scale);
    lua_setfield(L, -2, "scale");
    lua_newtable(L);
    lua_pushnumber(L, (lua_Number)obj->color.r);
    lua_setfield(L, -2, "r");
    lua_pushnumber(L, (lua_Number)obj->color.g);
    lua_setfield(L, -2, "g");
    lua_pushnumber(L, (lua_Number)obj->color.b);
    lua_setfield(L, -2, "b");
    lua_pushnumber(L, (lua_Number)obj->color.a);
    lua_setfield(L, -2, "a");
    lua_setfield(L, -2, "color");
    int tri_count = (obj->mesh_index >= 0 && (size_t)obj->mesh_index < scene->meshes.len)
                        ? (int)(scene->meshes.items[obj->mesh_index].indices.len / 3)
                        : 0;
    lua_pushinteger(L, tri_count);
    lua_setfield(L, -2, "tri_count");
}

// The buffer's session, or a Lua error.
static const Model3DSession *m3d_require(lua_State *L, int buffer_id) {
    const Model3DSession *sess = editor_model3d_find(lua_env_editor(L), buffer_id);
    if (!sess) luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    return sess;
}

// Validates the array of integers at `idx` (luaL_optinteger per element,
// nil read as -1) and returns its length. Nothing is allocated, so a bad
// element raises its error before any C memory is held; m3d_fill_ints then
// reads the same raw elements again (no metamethods run either time).
static size_t m3d_check_ints(lua_State *L, int idx) {
    lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        (void)luaL_optinteger(L, -1, -1);
        lua_pop(L, 1);
    }
    return n > 0 ? (size_t)n : 0;
}

static int *m3d_fill_ints(lua_State *L, int idx, size_t n) {
    int *out = n ? (int *)malloc(n * sizeof *out) : NULL;
    for (size_t i = 0; i < n; i++) {
        lua_rawgeti(L, idx, (lua_Integer)i + 1);
        out[i] = (int)lua_tointeger(L, -1);
        if (lua_isnil(L, -1)) out[i] = -1;
        lua_pop(L, 1);
    }
    return out;
}

static void m3d_push_ints(lua_State *L, const Model3DInts *values) {
    lua_newtable(L);
    for (size_t i = 0; i < values->len; i++) {
        lua_pushinteger(L, values->items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
}

// mep.model_new() -> buffer_id. Creates a fresh, empty 3D-modeler scene
// (no source file) and switches to it -- the "build from scratch" entry
// point, since every other way into Mode::Model3D goes through importing
// an existing file.
int l_model_new(lua_State *L) {
    lua_pushinteger(L, editor_model3d_new_scene(lua_env_editor(L)));
    return 1;
}

// mep.model_list_objects(buffer_id) -> array of object tables (see PushObject3DTable).
int l_model_list_objects(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    const Model3DSession *sess = m3d_require(L, buffer_id);
    lua_newtable(L);
    for (size_t i = 0; i < sess->scene.objects.len; i++) {
        m3d_push_object(L, &sess->scene, &sess->scene.objects.items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// mep.model_scene_stats(buffer_id) -> {object_count=, triangle_count=}.
int l_model_scene_stats(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    const Model3DSession *sess = m3d_require(L, buffer_id);
    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)sess->scene.objects.len);
    lua_setfield(L, -2, "object_count");
    lua_pushinteger(L, model3d_scene_total_triangles(&sess->scene));
    lua_setfield(L, -2, "triangle_count");
    return 1;
}

static void m3d_push_primitive_info(lua_State *L, Model3DPrimitiveKind kind) {
    const char *pivot = "", *dimensions = "";
    if (!model3d_describe_primitive(kind, &pivot, &dimensions)) pivot = dimensions = "";
    lua_newtable(L);
    lua_pushstring(L, pivot);
    lua_setfield(L, -2, "pivot");
    lua_pushstring(L, dimensions);
    lua_setfield(L, -2, "dimensions");
}

// mep.model_primitive_info([kind]) -> table. With no `kind`, returns
// {cube={pivot=,dimensions=}, sphere={...}, ...} for every primitive kind;
// with `kind`, returns just that one kind's {pivot=,dimensions=} table.
// No buffer_id -- this is static reference data, not scene state (MODEL3D.md
// Phase 1.5's "not queryable at runtime" gap, closed here).
int l_model_primitive_info(lua_State *L) {
    static const struct {
        const char *name;
        Model3DPrimitiveKind kind;
    } all[] = {{"cube", MODEL3D_PRIM_CUBE}, {"sphere", MODEL3D_PRIM_SPHERE}, {"cylinder", MODEL3D_PRIM_CYLINDER},
               {"cone", MODEL3D_PRIM_CONE}, {"plane", MODEL3D_PRIM_PLANE},   {"torus", MODEL3D_PRIM_TORUS},
               {"wedge", MODEL3D_PRIM_WEDGE}};
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) {
        const char *kind_name = luaL_checkstring(L, 1);
        Model3DPrimitiveKind kind = m3d_parse_primitive_kind(kind_name);
        if (kind == MODEL3D_PRIM_NONE) return luaL_error(L, "unknown primitive kind: %s", kind_name);
        m3d_push_primitive_info(L, kind);
        return 1;
    }
    lua_newtable(L);
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        m3d_push_primitive_info(L, all[i].kind);
        lua_setfield(L, -2, all[i].name);
    }
    return 1;
}

// mep.model_add_primitive(buffer_id, kind[, transform]) -> object_id.
// `transform`, if given, is a {position=, rotation=, scale=} table applied
// right after creation (each sub-field optional, {x=,y=,z=} tables).
int l_model_add_primitive(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    const char *kind_name = luaL_checkstring(L, 2);
    Model3DPrimitiveKind kind = m3d_parse_primitive_kind(kind_name);
    if (kind == MODEL3D_PRIM_NONE) return luaL_error(L, "unknown primitive kind: %s", kind_name);
    EditorState *ed = lua_env_editor(L);
    int id = editor_model3d_add_primitive(ed, buffer_id, kind);
    if (id < 0) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    if (lua_istable(L, 3)) {
        Model3DVec3 position = {0.0f, 0.0f, 0.0f}, rotation = {0.0f, 0.0f, 0.0f}, scale = {1.0f, 1.0f, 1.0f};
        bool has_position = m3d_read_vec3_field(L, 3, "position", &position);
        bool has_rotation = m3d_read_vec3_field(L, 3, "rotation", &rotation);
        bool has_scale = m3d_read_vec3_field(L, 3, "scale", &scale);
        if (has_position || has_rotation || has_scale) {
            editor_model3d_set_transform(ed, buffer_id, id, has_position, position, has_rotation, rotation, has_scale,
                                         scale);
        }
    }
    lua_pushinteger(L, id);
    return 1;
}

// mep.model_delete_object(buffer_id, object_id) -> bool.
// mep.model_delete_object(buffer_id, object_id, cascade?) -> bool. cascade (default false) also
// deletes every transitive descendant instead of just un-parenting them.
int l_model_delete_object(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    bool cascade = lua_toboolean(L, 3) != 0;
    lua_pushboolean(L, editor_model3d_delete_object(lua_env_editor(L), buffer_id, object_id, cascade));
    return 1;
}

// mep.model_duplicate_object(buffer_id, object_id, cascade?) -> new_object_id (-1 on failure). cascade
// (default false) also duplicates every transitive descendant, re-parented to mirror the original
// hierarchy under the new copy.
int l_model_duplicate_object(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    bool cascade = lua_toboolean(L, 3) != 0;
    lua_pushinteger(L, editor_model3d_duplicate_object(lua_env_editor(L), buffer_id, object_id, cascade));
    return 1;
}

// mep.model_set_transform(buffer_id, object_id, {position=, rotation=, scale=}) -> bool.
// Each of position/rotation/scale is optional -- only the ones given are
// applied (see ed_model3_d_set_transform's own has_* flags).
int l_model_set_transform(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    Model3DVec3 position = {0.0f, 0.0f, 0.0f}, rotation = {0.0f, 0.0f, 0.0f}, scale = {0.0f, 0.0f, 0.0f};
    bool has_position = m3d_read_vec3_field(L, 3, "position", &position);
    bool has_rotation = m3d_read_vec3_field(L, 3, "rotation", &rotation);
    bool has_scale = m3d_read_vec3_field(L, 3, "scale", &scale);
    lua_pushboolean(L, editor_model3d_set_transform(lua_env_editor(L), buffer_id, object_id, has_position, position,
                                                    has_rotation, rotation, has_scale, scale));
    return 1;
}

// Reads r/g/b/a (0, 0, 0, 1 by default) from the table at `idx`.
static Model3DColor m3d_read_color(lua_State *L, int idx) {
    Model3DColor color = {0.0f, 0.0f, 0.0f, 1.0f};
    lua_getfield(L, idx, "r");
    color.r = (float)luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    lua_getfield(L, idx, "g");
    color.g = (float)luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    lua_getfield(L, idx, "b");
    color.b = (float)luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    lua_getfield(L, idx, "a");
    color.a = (float)luaL_optnumber(L, -1, 1.0);
    lua_pop(L, 1);
    return color;
}

// mep.model_set_material(buffer_id, object_id, {r=, g=, b=, a=}) -> bool. r/g/b/a are 0..1 floats;
// a defaults to 1.0 if omitted.
int l_model_set_material(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    Model3DColor color = m3d_read_color(L, 3);
    lua_pushboolean(L,
                    editor_model3d_set_material(lua_env_editor(L), buffer_id, object_id, color, false, 0.0f, false, 0.0f));
    return 1;
}

// mep.model_set_texture(buffer_id, object_id, path) -> bool. `path` is an image file
// (PNG/JPG/BMP/...); pass "" to clear the texture (falls back to flat color). The texture is
// sampled and then tinted by the object's own color, same as glTF's baseColorTexture +
// baseColorFactor.
int l_model_set_texture(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    const char *path = luaL_checkstring(L, 3);
    lua_pushboolean(L, editor_model3d_set_texture(lua_env_editor(L), buffer_id, object_id, sv_from_cstr(path), 0));
    return 1;
}

// mep.model_rename_object(buffer_id, object_id, name) -> bool.
int l_model_rename_object(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    const char *name = luaL_checkstring(L, 3);
    lua_pushboolean(L, editor_model3d_rename_object(lua_env_editor(L), buffer_id, object_id, sv_from_cstr(name)));
    return 1;
}

// mep.model_set_visible(buffer_id, object_id, visible) -> bool.
int l_model_set_visible(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    bool visible = lua_toboolean(L, 3);
    lua_pushboolean(L, editor_model3d_set_visible(lua_env_editor(L), buffer_id, object_id, visible));
    return 1;
}

// mep.model_select(buffer_id, {object_id, ...}) -- replaces the current selection, silently
// dropping any id that doesn't exist.
int l_model_select(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 2);
    int *ids = m3d_fill_ints(L, 2, n);
    editor_model3d_set_selection(lua_env_editor(L), buffer_id, ids, n);
    free(ids);
    return 0;
}

// mep.model_get_selection(buffer_id) -> array of currently selected object ids.
int l_model_get_selection(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    const Model3DSession *sess = m3d_require(L, buffer_id);
    lua_newtable(L);
    for (size_t i = 0; i < sess->selection.len; i++) {
        lua_pushinteger(L, sess->selection.items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// Reads an optional number field: whether it was non-nil, and its value
// (0 when nil).
static bool m3d_opt_number_field(lua_State *L, int idx, const char *name, float *out) {
    lua_getfield(L, idx, name);
    bool has = !lua_isnil(L, -1);
    *out = (float)luaL_optnumber(L, -1, 0);
    lua_pop(L, 1);
    return has;
}

// mep.model_camera_set(buffer_id, {target=, yaw=, pitch=, distance=, fov=}) -- each field
// optional, only given ones are applied.
int l_model_camera_set(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    Model3DCameraParams params;
    memset(&params, 0, sizeof params);
    params.has_target = m3d_read_vec3_field(L, 2, "target", &params.target);
    params.has_yaw = m3d_opt_number_field(L, 2, "yaw", &params.yaw);
    params.has_pitch = m3d_opt_number_field(L, 2, "pitch", &params.pitch);
    params.has_distance = m3d_opt_number_field(L, 2, "distance", &params.distance);
    params.has_fov = m3d_opt_number_field(L, 2, "fov", &params.fov);
    editor_model3d_set_camera(lua_env_editor(L), buffer_id, &params);
    return 0;
}

// mep.model_camera_get(buffer_id) -> {target=, yaw=, pitch=, distance=, fov=}.
int l_model_camera_get(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    const Model3DSession *sess = m3d_require(L, buffer_id);
    lua_newtable(L);
    m3d_push_vec3(L, sess->camera_target);
    lua_setfield(L, -2, "target");
    lua_pushnumber(L, (lua_Number)sess->camera_yaw);
    lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, (lua_Number)sess->camera_pitch);
    lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, (lua_Number)sess->camera_distance);
    lua_setfield(L, -2, "distance");
    lua_pushnumber(L, (lua_Number)sess->camera_fov);
    lua_setfield(L, -2, "fov");
    return 1;
}

// mep.model_undo(buffer_id) / mep.model_redo(buffer_id).
int l_model_undo(lua_State *L) {
    editor_model3d_undo(lua_env_editor(L), m3d_int_arg(L, 1));
    return 0;
}
int l_model_redo(lua_State *L) {
    editor_model3d_redo(lua_env_editor(L), m3d_int_arg(L, 1));
    return 0;
}

// Reads an optional boolean field: whether it was non-nil, and its truth.
static bool m3d_opt_bool_field(lua_State *L, int idx, const char *name, bool *out) {
    lua_getfield(L, idx, name);
    bool has = !lua_isnil(L, -1);
    *out = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return has;
}

// mep.model_set_view(buffer_id, {show_grid=, wireframe=, snap=, show_textures=, unlit=}) -- each
// field optional, not undoable.
int l_model_set_view(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    bool show_grid, wireframe, snap, show_textures, unlit;
    bool has_show_grid = m3d_opt_bool_field(L, 2, "show_grid", &show_grid);
    bool has_wireframe = m3d_opt_bool_field(L, 2, "wireframe", &wireframe);
    bool has_snap = m3d_opt_bool_field(L, 2, "snap", &snap);
    bool has_show_textures = m3d_opt_bool_field(L, 2, "show_textures", &show_textures);
    bool has_unlit = m3d_opt_bool_field(L, 2, "unlit", &unlit);
    editor_model3d_set_view(lua_env_editor(L), buffer_id, has_show_grid, show_grid, has_wireframe, wireframe, has_snap,
                            snap, has_show_textures, show_textures, has_unlit, unlit);
    return 0;
}

// mep.model_frame_all(buffer_id) -- reframes the orbit camera to fit the whole scene.
int l_model_frame_all(lua_State *L) {
    editor_model3d_frame_all(lua_env_editor(L), m3d_int_arg(L, 1));
    return 0;
}

// mep.model_set_transforms(buffer_id, {{object_id=, position=, rotation=, scale=}, ...}) -> count
// actually applied. One round-trip for many objects, added after live dogfooding found repositioning
// an 11-object scene one call per object too slow.
int l_model_set_transforms(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 2);
    // A userdata, so an error in a later element leaves nothing to free.
    lua_settop(L, 2);
    Model3DTransformUpdate *updates =
        (Model3DTransformUpdate *)lua_newuserdatauv(L, (size_t)(n > 0 ? n : 0) * sizeof(Model3DTransformUpdate), 0);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        int idx = lua_gettop(L);
        Model3DTransformUpdate *u = &updates[i - 1];
        memset(u, 0, sizeof *u);
        lua_getfield(L, idx, "object_id");
        u->object_id = (int)luaL_optinteger(L, -1, -1);
        lua_pop(L, 1);
        u->has_position = m3d_read_vec3_field(L, idx, "position", &u->position);
        u->has_rotation = m3d_read_vec3_field(L, idx, "rotation", &u->rotation_deg);
        u->has_scale = m3d_read_vec3_field(L, idx, "scale", &u->scale);
        lua_pop(L, 1);
    }
    lua_pushinteger(L, editor_model3d_set_transforms_batch(lua_env_editor(L), buffer_id, updates, (size_t)(n > 0 ? n : 0)));
    return 1;
}

// mep.model_set_materials(buffer_id, {{object_id=, r=, g=, b=, a=}, ...}) -> count actually applied.
// Same batching motivation as mep.model_set_transforms above.
int l_model_set_materials(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 2);
    lua_settop(L, 2);
    Model3DMaterialUpdate *updates =
        (Model3DMaterialUpdate *)lua_newuserdatauv(L, (size_t)(n > 0 ? n : 0) * sizeof(Model3DMaterialUpdate), 0);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        int idx = lua_gettop(L);
        Model3DMaterialUpdate *u = &updates[i - 1];
        memset(u, 0, sizeof *u);
        lua_getfield(L, idx, "object_id");
        u->object_id = (int)luaL_optinteger(L, -1, -1);
        lua_pop(L, 1);
        u->color = m3d_read_color(L, idx);
        lua_pop(L, 1);
    }
    lua_pushinteger(L, editor_model3d_set_materials_batch(lua_env_editor(L), buffer_id, updates, (size_t)(n > 0 ? n : 0)));
    return 1;
}

// mep.model_delete_objects(buffer_id, {object_id, ...}, cascade?) -> count actually deleted.
int l_model_delete_objects(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 2);
    bool cascade = lua_toboolean(L, 3) != 0;
    int *ids = m3d_fill_ints(L, 2, n);
    lua_pushinteger(L, editor_model3d_delete_objects_batch(lua_env_editor(L), buffer_id, ids, n, cascade));
    free(ids);
    return 1;
}

// mep.model_duplicate_mirrored(buffer_id, object_id, axis) -> new_object_id (-1 on failure). axis is
// "x"/"y"/"z" -- mirrors position across that axis through the origin, and reflects the copy's own
// rotation to match (exact for a simple single-axis rotation, see editor_model3d.c for the general caveat).
int l_model_duplicate_mirrored(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    const char *axis = luaL_checkstring(L, 3);
    lua_pushinteger(L, editor_model3d_duplicate_mirrored(lua_env_editor(L), buffer_id, object_id, axis[0]));
    return 1;
}

// mep.model_radial_array(buffer_id, object_id, count, axis) -> array of the `count - 1` new object
// ids (the original is left as-is and not included). Evenly arrays copies around `axis` through the
// origin -- e.g. a fin offset from the origin on X, arrayed 4x around Y, lands one at each 90-degree
// step, each still facing outward the way the original did.
int l_model_radial_array(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    int count = m3d_int_arg(L, 3);
    const char *axis = luaL_checkstring(L, 4);
    Model3DInts ids = {NULL, 0, 0};
    editor_model3d_radial_array(lua_env_editor(L), buffer_id, object_id, count, axis[0], &ids);
    m3d_push_ints(L, &ids);
    free(ids.items);
    return 1;
}

// mep.model_group_objects(buffer_id, object_ids) -> new group_id (-1 on failure). Creates an empty
// group node (no mesh, invisible in the viewport) at the centroid of object_ids and parents each of
// them under it -- Object3D::parent is an organizational/group-move link only, never composed into a
// child's own transform, so this doesn't move or change how anything renders.
int l_model_group_objects(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 2);
    int *ids = m3d_fill_ints(L, 2, n);
    lua_pushinteger(L, editor_model3d_group_objects(lua_env_editor(L), buffer_id, ids, n));
    free(ids);
    return 1;
}

// mep.model_set_parent(buffer_id, object_id, parent_id) -> bool. parent_id may be -1/nil to clear
// (un-parent). Fails (returns false) on a nonexistent object/parent, parent_id == object_id, or a
// parent_id that's already a descendant of object_id (would create a cycle).
int l_model_set_parent(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    int parent_id = lua_isnoneornil(L, 3) ? -1 : m3d_int_arg(L, 3);
    lua_pushboolean(L, editor_model3d_set_parent(lua_env_editor(L), buffer_id, object_id, parent_id));
    return 1;
}

// The object's mesh (NULL for an empty group node); raises for a bad buffer or object.
static const Model3DMesh *m3d_require_mesh(lua_State *L, int buffer_id, int object_id) {
    const Model3DSession *sess = m3d_require(L, buffer_id);
    const Model3DObject *obj = model3d_scene_find_object(&sess->scene, object_id);
    if (!obj) luaL_error(L, "no such object: %d", object_id);
    if (obj->mesh_index >= 0 && (size_t)obj->mesh_index < sess->scene.meshes.len)
        return &sess->scene.meshes.items[obj->mesh_index];
    return NULL;
}

// mep.model_list_vertices(buffer_id, object_id) -> array of {index=, x=, y=, z=} (local mesh space,
// pre-object-transform). Empty for an object with no mesh (an empty group node).
int l_model_list_vertices(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    const Model3DMesh *md = m3d_require_mesh(L, buffer_id, object_id);
    lua_newtable(L);
    if (md) {
        bool has_normals = md->normals.len != 0;
        int count = (int)(md->positions.len / 3);
        for (int v = 0; v < count; v++) {
            const float *p = &md->positions.items[(size_t)v * 3];
            lua_newtable(L);
            lua_pushinteger(L, v);
            lua_setfield(L, -2, "index");
            lua_pushnumber(L, (lua_Number)p[0]);
            lua_setfield(L, -2, "x");
            lua_pushnumber(L, (lua_Number)p[1]);
            lua_setfield(L, -2, "y");
            lua_pushnumber(L, (lua_Number)p[2]);
            lua_setfield(L, -2, "z");
            if (has_normals) {
                const float *nrm = &md->normals.items[(size_t)v * 3];
                lua_pushnumber(L, (lua_Number)nrm[0]);
                lua_setfield(L, -2, "nx");
                lua_pushnumber(L, (lua_Number)nrm[1]);
                lua_setfield(L, -2, "ny");
                lua_pushnumber(L, (lua_Number)nrm[2]);
                lua_setfield(L, -2, "nz");
            }
            lua_rawseti(L, -2, v + 1);
        }
    }
    return 1;
}

// mep.model_list_triangles(buffer_id, object_id) -> array of {index, a, b, c} (vertex-unit indices of
// each triangle's 3 corners). Read-only mesh-connectivity introspection -- without this, an agent has
// no way to discover which vertices actually form a triangle together (the thing subdivide/extrude/
// inset/make_face all key off of) besides the positions alone.
int l_model_list_triangles(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    const Model3DMesh *md = m3d_require_mesh(L, buffer_id, object_id);
    lua_newtable(L);
    if (md) {
        int count = (int)(md->indices.len / 3);
        for (int t = 0; t < count; t++) {
            const unsigned int *tri = &md->indices.items[(size_t)t * 3];
            lua_newtable(L);
            lua_pushinteger(L, t);
            lua_setfield(L, -2, "index");
            lua_pushinteger(L, tri[0]);
            lua_setfield(L, -2, "a");
            lua_pushinteger(L, tri[1]);
            lua_setfield(L, -2, "b");
            lua_pushinteger(L, tri[2]);
            lua_setfield(L, -2, "c");
            lua_rawseti(L, -2, t + 1);
        }
    }
    return 1;
}

// mep.model_set_vertex_position(buffer_id, object_id, vertex_index, {x=, y=, z=}) -> bool. Position
// is local mesh space (pre-object-transform). Transparently gives the object its own private mesh
// copy first if it currently shares one with another object (see Scene::EnsureUniqueMesh).
int l_model_set_vertex_position(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    int vertex_index = m3d_int_arg(L, 3);
    luaL_checktype(L, 4, LUA_TTABLE);
    Model3DVec3 pos = m3d_read_xyz(L, 4);
    lua_pushboolean(L, editor_model3d_set_vertex_position(lua_env_editor(L), buffer_id, object_id, vertex_index, pos));
    return 1;
}

// mep.model_delete_vertices(buffer_id, object_id, vertex_indices) -> bool. Deletes the given
// vertices (vertex-units indices) and every triangle referencing any of them, leaving a hole rather
// than retriangulating. Safely clones a shared mesh first, same as mep.model_set_vertex_position.
int l_model_delete_vertices(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 3);
    int *v = m3d_fill_ints(L, 3, n);
    lua_pushboolean(L, editor_model3d_delete_vertices(lua_env_editor(L), buffer_id, object_id, v, n));
    free(v);
    return 1;
}

// mep.model_merge_vertices(buffer_id, object_id, vertex_indices) -> bool. Welds the given vertices
// (vertex-units indices) into a single vertex at their averaged position/normal/texcoord, dropping any
// triangle that becomes degenerate as a result. Safely clones a shared mesh first, same as
// mep.model_set_vertex_position. Fewer than 2 distinct valid indices is a harmless no-op.
int l_model_merge_vertices(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 3);
    int *v = m3d_fill_ints(L, 3, n);
    lua_pushboolean(L, editor_model3d_merge_vertices(lua_env_editor(L), buffer_id, object_id, v, n));
    free(v);
    return 1;
}

// mep.model_recalculate_normals(buffer_id, object_id) -> bool. Recomputes an object's mesh's per-vertex
// normals from its current triangle geometry (smooth/averaged, see MeshData::RecalculateNormals). Has
// zero visible effect on this app's own rendering (its shaders never read normals) -- fixes up normals
// left stale by vertex edits for tools that do read them on export, e.g. Blender.
int l_model_recalculate_normals(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    lua_pushboolean(L, editor_model3d_recalculate_normals(lua_env_editor(L), buffer_id, object_id));
    return 1;
}

// mep.model_subdivide_faces(buffer_id, object_id, vertex_indices) -> table of new centroid vertex
// indices (empty if nothing was subdivided). Centroid-subdivides every triangle whose all 3 corners are
// in vertex_indices -- this app's stand-in for real face-selection tooling, same as merge/extrude.
int l_model_subdivide_faces(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 3);
    int *v = m3d_fill_ints(L, 3, n);
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_subdivide_faces(lua_env_editor(L), buffer_id, object_id, v, n, &out);
    free(v);
    m3d_push_ints(L, &out);
    free(out.items);
    return 1;
}

// mep.model_extrude_faces(buffer_id, object_id, vertex_indices, distance) -> table of new "cap" vertex
// indices (empty on no-op/failure). Extrudes the face formed by every triangle whose all 3 corners are
// in vertex_indices, along that face's own geometrically-derived normal.
int l_model_extrude_faces(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 3);
    float distance = (float)luaL_checknumber(L, 4);
    int *v = m3d_fill_ints(L, 3, n);
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_extrude_faces(lua_env_editor(L), buffer_id, object_id, v, n, distance, &out);
    free(v);
    m3d_push_ints(L, &out);
    free(out.items);
    return 1;
}

// mep.model_dissolve_vertex(buffer_id, object_id, vertex_index) -> bool. Removes one vertex and patches
// the surrounding faces back together where possible (falls back to a plain hole-leaving removal
// otherwise -- see ed_model3_d_dissolve_vertex).
int l_model_dissolve_vertex(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    int vertex_index = m3d_int_arg(L, 3);
    lua_pushboolean(L, editor_model3d_dissolve_vertex(lua_env_editor(L), buffer_id, object_id, vertex_index));
    return 1;
}

// mep.model_inset_faces(buffer_id, object_id, vertex_indices, amount) -> table of new cap vertex
// indices (empty on no-op/failure). Insets the face formed by every triangle whose all 3 corners are in
// vertex_indices, moving each duplicate toward the face group's own centroid by amount (0..1, clamped).
int l_model_inset_faces(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 3);
    float amount = (float)luaL_checknumber(L, 4);
    int *v = m3d_fill_ints(L, 3, n);
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_inset_faces(lua_env_editor(L), buffer_id, object_id, v, n, amount, &out);
    free(v);
    m3d_push_ints(L, &out);
    free(out.items);
    return 1;
}

// mep.model_add_vertex(buffer_id, object_id, {x,y,z}) -> vertex_index (-1 on failure). Appends one new,
// isolated vertex -- no triangle references it until connected via mep.model_make_face or similar.
int l_model_add_vertex(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    Model3DVec3 pos = m3d_read_xyz(L, 3);
    lua_pushinteger(L, editor_model3d_add_vertex(lua_env_editor(L), buffer_id, object_id, pos));
    return 1;
}

// mep.model_make_face(buffer_id, object_id, vertex_indices) -> bool. Connects existing vertices into
// new triangle(s), fan-triangulated from the first one -- Blender's own "Make Edge/Face" in spirit.
int l_model_make_face(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    size_t n = m3d_check_ints(L, 3);
    int *v = m3d_fill_ints(L, 3, n);
    lua_pushboolean(L, editor_model3d_make_face(lua_env_editor(L), buffer_id, object_id, v, n));
    free(v);
    return 1;
}

// mep.model_merge_by_distance(buffer_id, object_id, threshold) -> removed_count. Automatically welds
// every group of vertices whose positions are all mutually within threshold of each other -- Blender's
// own "Merge by Distance"/"Remove Doubles". threshold=0 welds only exact position duplicates.
int l_model_merge_by_distance(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    float threshold = (float)luaL_checknumber(L, 3);
    lua_pushinteger(L, editor_model3d_merge_by_distance(lua_env_editor(L), buffer_id, object_id, threshold));
    return 1;
}

// mep.model_flip_normals(buffer_id, object_id) -> bool. Reverses every triangle's winding and negates
// every vertex normal -- the fix for geometry that renders inside-out.
int l_model_flip_normals(lua_State *L) {
    int buffer_id = m3d_int_arg(L, 1);
    int object_id = m3d_int_arg(L, 2);
    lua_pushboolean(L, editor_model3d_flip_normals(lua_env_editor(L), buffer_id, object_id));
    return 1;
}
