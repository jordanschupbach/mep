// mep.sketch_*, mep.cad_* (the part pane) and mep.view_* (the viewer):
// editor_cad.c, cad_sketch.h, view_scene.h, cad_fem_api.h.

#include "lua_bind_cad.h"

#include "cad_fem_api.h"
#include "editor_bridge.h"
#include "editor_cad.h"
#include "editor_state.h"
#include "lua_env.h"
#include "view_scene.h"

#include "lauxlib.h"
#include "lua.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int cad_int_arg(lua_State *L, int idx) { return (int)luaL_checkinteger(L, idx); }

// --- The 2D sketcher (plans/CAD_FEM_PLAN.md Part D) --------------------
//
// One function per editor_cad_sketch_* function, with the same names and
// the same arguments. The sketcher's own key handling calls those same
// functions, so a sketch built by a script and one built by hand go through
// the same code -- which is what the plan means by the interactive tool
// having no logic of its own.

// Reads a Lua array of integers into a malloc'd array (*n entries). Missing
// or nil is empty, which is what most constraints want for the argument
// list they do not use. Raises nothing.
static int *cad_read_id_array(lua_State *L, int index, size_t *n) {
    *n = 0;
    if (!lua_istable(L, index)) return NULL;
    const lua_Integer count = (lua_Integer)lua_rawlen(L, index);
    if (count <= 0) return NULL;
    int *ids = (int *)malloc((size_t)count * sizeof *ids);
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(L, index, i);
        ids[i - 1] = (int)lua_tointeger(L, -1);
        lua_pop(L, 1);
    }
    *n = (size_t)count;
    return ids;
}

static const CadSketchSession *cad_require_sketch(lua_State *L, int buffer_id) {
    const CadSketchSession *sess = editor_cad_sketch_find(lua_env_editor(L), buffer_id);
    if (sess == NULL) luaL_error(L, "not a sketch buffer: %d", buffer_id);
    return sess;
}

static void cad_push_ints(lua_State *L, const int *ids, size_t n) {
    lua_newtable(L);
    for (size_t i = 0; i < n; ++i) {
        lua_pushinteger(L, ids[i]);
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
}

// mep.sketch_new() -> buffer_id.
int l_sketch_new(lua_State *L) {
    lua_pushinteger(L, editor_cad_sketch_new(lua_env_editor(L)));
    return 1;
}

// mep.sketch_add_point(buffer_id, x, y[, fixed]) -> point_id.
int l_sketch_add_point(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const double x = luaL_checknumber(L, 2);
    const double y = luaL_checknumber(L, 3);
    const int id = editor_cad_sketch_add_point(lua_env_editor(L), buffer_id, x, y, lua_toboolean(L, 4) != 0);
    if (id < 0) return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_line(buffer_id, x0, y0, x1, y1[, construction]) -> entity_id.
int l_sketch_add_line(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const double x0 = luaL_checknumber(L, 2);
    const double y0 = luaL_checknumber(L, 3);
    const double x1 = luaL_checknumber(L, 4);
    const double y1 = luaL_checknumber(L, 5);
    const int id =
        editor_cad_sketch_add_line(lua_env_editor(L), buffer_id, x0, y0, x1, y1, lua_toboolean(L, 6) != 0);
    if (id < 0) return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_line_from_points(buffer_id, start_point, end_point[, construction]) -> entity_id.
int l_sketch_add_line_from_points(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int start = cad_int_arg(L, 2);
    const int end = cad_int_arg(L, 3);
    const int id =
        editor_cad_sketch_add_line_from_points(lua_env_editor(L), buffer_id, start, end, lua_toboolean(L, 4) != 0);
    if (id < 0) return luaL_error(L, "no such points, or not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_arc(buffer_id, cx, cy, sx, sy, ex, ey[, ccw[, construction]]) -> entity_id.
int l_sketch_add_arc(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const bool ccw = lua_isnoneornil(L, 8) ? true : lua_toboolean(L, 8) != 0;
    double v[6];
    for (int i = 0; i < 6; ++i) v[i] = luaL_checknumber(L, i + 2);
    const int id = editor_cad_sketch_add_arc(lua_env_editor(L), buffer_id, v[0], v[1], v[2], v[3], v[4], v[5], ccw,
                                             lua_toboolean(L, 9) != 0);
    if (id < 0) return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_circle(buffer_id, cx, cy, radius[, construction]) -> entity_id.
int l_sketch_add_circle(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const double cx = luaL_checknumber(L, 2);
    const double cy = luaL_checknumber(L, 3);
    const double radius = luaL_checknumber(L, 4);
    const int id =
        editor_cad_sketch_add_circle(lua_env_editor(L), buffer_id, cx, cy, radius, lua_toboolean(L, 5) != 0);
    if (id < 0) return luaL_error(L, "bad radius, or not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_ellipse(buffer_id, cx, cy, major, minor, rotation[, construction]) -> entity_id.
int l_sketch_add_ellipse(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    double v[5];
    for (int i = 0; i < 5; ++i) v[i] = luaL_checknumber(L, i + 2);
    const int id = editor_cad_sketch_add_ellipse(lua_env_editor(L), buffer_id, v[0], v[1], v[2], v[3], v[4],
                                                 lua_toboolean(L, 7) != 0);
    if (id < 0) return luaL_error(L, "bad axes, or not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_rectangle(buffer_id, x0, y0, x1, y1[, construction]) -> {line_ids}.
int l_sketch_add_rectangle(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    double v[4];
    for (int i = 0; i < 4; ++i) v[i] = luaL_checknumber(L, i + 2);
    int ids[4];
    if (!editor_cad_sketch_add_rectangle(lua_env_editor(L), buffer_id, v[0], v[1], v[2], v[3],
                                         lua_toboolean(L, 6) != 0, ids)) {
        return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    }
    cad_push_ints(L, ids, 4);
    return 1;
}

// mep.sketch_constrain(buffer_id, kind[, points[, entities[, value]]]) -> constraint_id.
int l_sketch_constrain(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const char *kind = luaL_checkstring(L, 2);
    // Reading the id lists raises nothing, so the value is checked first
    // and nothing is held when it fails.
    const double value = luaL_optnumber(L, 5, 0.0);
    size_t npoints = 0, nentities = 0;
    int *points = cad_read_id_array(L, 3, &npoints);
    int *entities = cad_read_id_array(L, 4, &nentities);
    const int id = editor_cad_sketch_constrain(lua_env_editor(L), buffer_id, sv_from_cstr(kind), points, npoints,
                                               entities, nentities, value);
    free(points);
    free(entities);
    if (id < 0) return luaL_error(L, "cannot apply '%s' to that geometry in buffer %d", kind, buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_remove_constraint(buffer_id, constraint_id) -> bool.
int l_sketch_remove_constraint(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int constraint_id = cad_int_arg(L, 2);
    lua_pushboolean(L, editor_cad_sketch_remove_constraint(lua_env_editor(L), buffer_id, constraint_id));
    return 1;
}

// mep.sketch_delete_entity(buffer_id, entity_id) -> bool.
int l_sketch_delete_entity(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int entity_id = cad_int_arg(L, 2);
    lua_pushboolean(L, editor_cad_sketch_delete_entity(lua_env_editor(L), buffer_id, entity_id));
    return 1;
}

// mep.sketch_set_point(buffer_id, point_id, x, y) -> bool. Moves without solving.
int l_sketch_set_point(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int point_id = cad_int_arg(L, 2);
    const double x = luaL_checknumber(L, 3);
    const double y = luaL_checknumber(L, 4);
    lua_pushboolean(L, editor_cad_sketch_set_point(lua_env_editor(L), buffer_id, point_id, x, y));
    return 1;
}

// mep.sketch_set_point_fixed(buffer_id, point_id, fixed) -> bool.
int l_sketch_set_point_fixed(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int point_id = cad_int_arg(L, 2);
    lua_pushboolean(L,
                    editor_cad_sketch_set_point_fixed(lua_env_editor(L), buffer_id, point_id, lua_toboolean(L, 3) != 0));
    return 1;
}

// mep.sketch_set_construction(buffer_id, entity_id, construction) -> bool.
int l_sketch_set_construction(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int entity_id = cad_int_arg(L, 2);
    lua_pushboolean(
        L, editor_cad_sketch_set_construction(lua_env_editor(L), buffer_id, entity_id, lua_toboolean(L, 3) != 0));
    return 1;
}

// mep.sketch_set_constraint_value(buffer_id, constraint_id, value) -> bool.
int l_sketch_set_constraint_value(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int constraint_id = cad_int_arg(L, 2);
    const double value = luaL_checknumber(L, 3);
    lua_pushboolean(L, editor_cad_sketch_set_constraint_value(lua_env_editor(L), buffer_id, constraint_id, value));
    return 1;
}

// mep.sketch_drag_point(buffer_id, point_id, x, y) -> bool.
int l_sketch_drag_point(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int point_id = cad_int_arg(L, 2);
    const double x = luaL_checknumber(L, 3);
    const double y = luaL_checknumber(L, 4);
    lua_pushboolean(L, editor_cad_sketch_drag_point(lua_env_editor(L), buffer_id, point_id, x, y));
    return 1;
}

// mep.sketch_select(buffer_id[, points[, entities]]) -> bool. Replaces
// the selection, which is what a constraint keystroke acts on.
int l_sketch_select(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    size_t npoints = 0, nentities = 0;
    int *points = cad_read_id_array(L, 2, &npoints);
    int *entities = cad_read_id_array(L, 3, &nentities);
    const bool ok = editor_cad_sketch_select(lua_env_editor(L), buffer_id, points, npoints, entities, nentities);
    free(points);
    free(entities);
    lua_pushboolean(L, ok);
    return 1;
}

// mep.sketch_selection(buffer_id) -> {points=, entities=}.
int l_sketch_selection(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    CadInts points = {NULL, 0, 0};
    CadInts entities = {NULL, 0, 0};
    editor_cad_sketch_get_selection(lua_env_editor(L), buffer_id, &points, &entities);
    lua_newtable(L);
    cad_push_ints(L, points.items, points.len);
    lua_setfield(L, -2, "points");
    cad_push_ints(L, entities.items, entities.len);
    lua_setfield(L, -2, "entities");
    free(points.items);
    free(entities.items);
    return 1;
}

// mep.sketch_solve(buffer_id) -> table. The diagnosis: the same numbers
// the status line shows, so a script can check whether the sketch it just
// built is fully constrained instead of assuming so.
int l_sketch_solve(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    editor_cad_sketch_solve(lua_env_editor(L), buffer_id);
    const CadSketchSession *sess = cad_require_sketch(L, buffer_id);
    const CadSketchDiagnosis *d = &sess->diagnosis;
    lua_newtable(L);
    lua_pushstring(L, cad_sketch_status_name((int)d->status));
    lua_setfield(L, -2, "status");
    lua_pushinteger(L, d->degrees_of_freedom);
    lua_setfield(L, -2, "degrees_of_freedom");
    lua_pushinteger(L, d->parameters);
    lua_setfield(L, -2, "parameters");
    lua_pushinteger(L, d->residuals);
    lua_setfield(L, -2, "residuals");
    lua_pushinteger(L, d->rank);
    lua_setfield(L, -2, "rank");
    lua_pushinteger(L, d->clusters);
    lua_setfield(L, -2, "clusters");
    lua_pushnumber(L, d->residual_norm);
    lua_setfield(L, -2, "residual_norm");
    cad_push_ints(L, d->redundant.items, d->redundant.len);
    lua_setfield(L, -2, "redundant");
    cad_push_ints(L, d->conflicting.items, d->conflicting.len);
    lua_setfield(L, -2, "conflicting");
    return 1;
}

// mep.sketch_list(buffer_id) -> {points=, entities=, constraints=}.
int l_sketch_list(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const CadSketchSession *sess = cad_require_sketch(L, buffer_id);
    const CadSketch *sketch = &sess->sketch;
    lua_newtable(L);

    lua_newtable(L);
    for (size_t i = 0; i < sketch->points.len; ++i) {
        const CadSketchPoint *point = &sketch->points.items[i];
        lua_newtable(L);
        lua_pushinteger(L, point->id);
        lua_setfield(L, -2, "id");
        lua_pushnumber(L, point->position.x);
        lua_setfield(L, -2, "x");
        lua_pushnumber(L, point->position.y);
        lua_setfield(L, -2, "y");
        lua_pushboolean(L, point->fixed);
        lua_setfield(L, -2, "fixed");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "points");

    lua_newtable(L);
    for (size_t i = 0; i < sketch->entities.len; ++i) {
        const CadSketchEntity *entity = &sketch->entities.items[i];
        lua_newtable(L);
        lua_pushinteger(L, entity->id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, cad_sketch_entity_kind_name(entity->kind));
        lua_setfield(L, -2, "kind");
        lua_pushboolean(L, entity->construction);
        lua_setfield(L, -2, "construction");
        cad_push_ints(L, entity->points.items, entity->points.len);
        lua_setfield(L, -2, "points");
        double radius = 0.0;
        if (cad_sketch_radius(sketch, entity->id, &radius)) {
            lua_pushnumber(L, radius);
            lua_setfield(L, -2, "radius");
        }
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "entities");

    lua_newtable(L);
    for (size_t i = 0; i < sketch->constraints.len; ++i) {
        const CadSketchConstraint *constraint = &sketch->constraints.items[i];
        lua_newtable(L);
        lua_pushinteger(L, constraint->id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, cad_constraint_kind_name(constraint->kind));
        lua_setfield(L, -2, "kind");
        lua_pushnumber(L, constraint->value);
        lua_setfield(L, -2, "value");
        lua_pushboolean(L, constraint->driving);
        lua_setfield(L, -2, "driving");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "constraints");
    return 1;
}

// mep.sketch_profiles(buffer_id) -> array of {area=, holes=, interior={x,y}}.
int l_sketch_profiles(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const CadSketchSession *sess = cad_require_sketch(L, buffer_id);
    lua_newtable(L);
    for (size_t i = 0; i < sess->profiles.len; ++i) {
        const CadSketchProfile *profile = &sess->profiles.items[i];
        lua_newtable(L);
        lua_pushnumber(L, profile->area);
        lua_setfield(L, -2, "area");
        lua_pushinteger(L, (lua_Integer)profile->holes.len);
        lua_setfield(L, -2, "holes");
        lua_pushnumber(L, profile->interior.x);
        lua_setfield(L, -2, "interior_x");
        lua_pushnumber(L, profile->interior.y);
        lua_setfield(L, -2, "interior_y");
        lua_newtable(L);
        for (size_t k = 0; k < profile->outer.len; ++k) {
            lua_pushinteger(L, profile->outer.items[k].entity);
            lua_rawseti(L, -2, (lua_Integer)(k + 1));
        }
        lua_setfield(L, -2, "outer_entities");
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    return 1;
}

// --- Part F.5: the CAD part pane ---------------------------------------
//
// One function per editor_cad_* function, and nothing that is not one.
// Same rule as the sketcher's bindings above: a part built from Lua and
// one built by hand go through exactly the same code.

// mep.cad_new() -> buffer_id.
int l_cad_new(lua_State *L) {
    lua_pushinteger(L, editor_cad_new(lua_env_editor(L)));
    return 1;
}

// mep.cad_open(path) -> ok.
int l_cad_open(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    lua_pushboolean(L, editor_cad_open(lua_env_editor(L), sv_from_cstr(path)) ? 1 : 0);
    return 1;
}

// mep.cad_save(buffer_id, path) -> ok.
int l_cad_save(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const char *path = luaL_checkstring(L, 2);
    lua_pushboolean(L, editor_cad_save(lua_env_editor(L), buffer_id, sv_from_cstr(path)) ? 1 : 0);
    return 1;
}

// mep.cad_rebuild(buffer_id) -> ok.
int l_cad_rebuild(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    lua_pushboolean(L, editor_cad_rebuild(lua_env_editor(L), buffer_id) ? 1 : 0);
    return 1;
}

// mep.cad_add_sketch(buffer_id, sketch_buffer_id[, name]) -> feature_id.
int l_cad_add_sketch(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int sketch_buffer_id = cad_int_arg(L, 2);
    const char *name = luaL_optstring(L, 3, "sketch");
    lua_pushinteger(L, editor_cad_add_sketch_from(lua_env_editor(L), buffer_id, sketch_buffer_id, sv_from_cstr(name)));
    return 1;
}

// mep.cad_add_extrude(buffer_id, sketch_feature, distance[, combine[, name]]) -> feature_id.
int l_cad_add_extrude(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int sketch_feature = cad_int_arg(L, 2);
    const double distance = luaL_checknumber(L, 3);
    const char *combine = luaL_optstring(L, 4, "new");
    const char *name = luaL_optstring(L, 5, "extrude");
    lua_pushinteger(L, editor_cad_add_extrude(lua_env_editor(L), buffer_id, sketch_feature, distance,
                                              sv_from_cstr(combine), sv_from_cstr(name)));
    return 1;
}

// mep.cad_add_revolve(buffer_id, sketch_feature, axis_entity, angle[, combine[, name]]) -> feature_id.
int l_cad_add_revolve(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int sketch_feature = cad_int_arg(L, 2);
    const int axis_entity = cad_int_arg(L, 3);
    const double angle = luaL_checknumber(L, 4);
    const char *combine = luaL_optstring(L, 5, "new");
    const char *name = luaL_optstring(L, 6, "revolve");
    lua_pushinteger(L, editor_cad_add_revolve(lua_env_editor(L), buffer_id, sketch_feature, axis_entity, angle,
                                              sv_from_cstr(combine), sv_from_cstr(name)));
    return 1;
}

// mep.cad_set(buffer_id, feature_id, field, value) -> ok.
int l_cad_set(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int feature = cad_int_arg(L, 2);
    const char *field = luaL_checkstring(L, 3);
    const double value = luaL_checknumber(L, 4);
    lua_pushboolean(
        L, editor_cad_set_feature_number(lua_env_editor(L), buffer_id, feature, sv_from_cstr(field), value) ? 1 : 0);
    return 1;
}

// mep.cad_suppress(buffer_id, feature_id, suppressed) -> ok.
int l_cad_suppress(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int feature = cad_int_arg(L, 2);
    lua_pushboolean(
        L, editor_cad_suppress_feature(lua_env_editor(L), buffer_id, feature, lua_toboolean(L, 3) != 0) ? 1 : 0);
    return 1;
}

// mep.cad_remove(buffer_id, feature_id) -> ok.
int l_cad_remove(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int feature = cad_int_arg(L, 2);
    lua_pushboolean(L, editor_cad_remove_feature(lua_env_editor(L), buffer_id, feature) ? 1 : 0);
    return 1;
}

// mep.cad_select(buffer_id, feature_id) -> ok.
int l_cad_select(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const int feature = cad_int_arg(L, 2);
    lua_pushboolean(L, editor_cad_select_feature(lua_env_editor(L), buffer_id, feature) ? 1 : 0);
    return 1;
}

// mep.cad_export(buffer_id, format, path) -> ok.
int l_cad_export(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const char *format = luaL_checkstring(L, 2);
    const char *path = luaL_checkstring(L, 3);
    lua_pushboolean(
        L, editor_cad_export(lua_env_editor(L), buffer_id, sv_from_cstr(format), sv_from_cstr(path)) ? 1 : 0);
    return 1;
}

// mep.cad_view(buffer_id, view) -- shaded, wireframe or drawing.
int l_cad_view(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const char *view = luaL_checkstring(L, 2);
    editor_cad_set_view(lua_env_editor(L), buffer_id, sv_from_cstr(view));
    return 0;
}

// mep.cad_orbit(buffer_id, yaw, pitch).
int l_cad_orbit(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const float yaw = (float)luaL_checknumber(L, 2);
    const float pitch = (float)luaL_checknumber(L, 3);
    editor_cad_orbit(lua_env_editor(L), buffer_id, yaw, pitch);
    return 0;
}

// mep.cad_zoom(buffer_id, factor).
int l_cad_zoom(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    const float factor = (float)luaL_checknumber(L, 2);
    editor_cad_zoom(lua_env_editor(L), buffer_id, factor);
    return 0;
}

// mep.cad_frame_all(buffer_id).
int l_cad_frame_all(lua_State *L) {
    editor_cad_frame_all(lua_env_editor(L), cad_int_arg(L, 1));
    return 0;
}

// mep.cad_info(buffer_id) -> table.
int l_cad_info(lua_State *L) {
    const int buffer_id = cad_int_arg(L, 1);
    EditorState *ed = lua_env_editor(L);
    const CadSession *sess = editor_cad_find(ed, buffer_id);
    if (sess == NULL) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    Str summary = STR_INIT;
    editor_cad_summary(ed, buffer_id, &summary);
    lua_pushstring(L, str_cstr(&summary));
    str_free(&summary);
    lua_setfield(L, -2, "summary");
    lua_pushnumber(L, sess->volume);
    lua_setfield(L, -2, "volume");
    lua_pushinteger(L, sess->triangle_count);
    lua_setfield(L, -2, "triangles");
    lua_pushboolean(L, sess->from_import ? 1 : 0);
    lua_setfield(L, -2, "imported");
    const CadFeatures *features = &sess->document.tree.features;
    lua_pushinteger(L, (lua_Integer)features->len);
    lua_setfield(L, -2, "features");
    lua_pushinteger(L, (lua_Integer)sess->failed_features.len);
    lua_setfield(L, -2, "failed");
    lua_pushstring(L, str_cstr(&sess->message));
    lua_setfield(L, -2, "message");
    lua_newtable(L);
    for (size_t i = 0; i < features->len; ++i) {
        const CadFeature *feature = &features->items[i];
        lua_newtable(L);
        lua_pushinteger(L, feature->id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, str_cstr(&feature->name));
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, feature->suppressed ? 1 : 0);
        lua_setfield(L, -2, "suppressed");
        lua_pushnumber(L, feature->distance);
        lua_setfield(L, -2, "distance");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "tree");
    return 1;
}

// --- The viewer (plans/CAD_FEM_PLAN.md Part L) ---------------------------
//
// Every one of these takes the viewer's buffer id *last* and optional,
// because a bound script never chose one: the viewer a script is running
// for is the viewer its calls belong to. The friendlier `view.part{...}`
// form is Lua built on top of these (kBuiltinViewer), not a second C
// surface -- one place for a thing to go wrong is better than two.

// The viewer a script is currently running for, or the current pane's.
static int view_buffer_for(lua_State *L, int index) {
    EditorState *editor = lua_env_editor(L);
    if (!lua_isnoneornil(L, index)) return cad_int_arg(L, index);
    const int running = editor->viewer_running_;
    if (running >= 0) return running;
    return editor_current_buffer_id(editor);
}

static int view_not_a_viewer(lua_State *L) {
    lua_pushnil(L);
    lua_pushstring(L, "this buffer is not a viewer");
    return 2;
}

// mep.view_new() -> buffer_id.
int l_view_new(lua_State *L) {
    lua_pushinteger(L, editor_cad_viewer_new(lua_env_editor(L)));
    return 1;
}

// mep.view_current([buffer_id]) -> buffer_id or nil.
int l_view_current(lua_State *L) {
    const int buffer_id = view_buffer_for(L, 1);
    if (editor_cad_viewer_find(lua_env_editor(L), buffer_id) == NULL) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, buffer_id);
    return 1;
}

// mep.view_clear([buffer_id]).
int l_view_clear(lua_State *L) {
    editor_cad_viewer_clear(lua_env_editor(L), view_buffer_for(L, 1));
    return 0;
}

// mep.view_time_range(from, to, [buffer_id]).
int l_view_time_range(lua_State *L) {
    const double from = luaL_checknumber(L, 1);
    const double to = luaL_checknumber(L, 2);
    editor_cad_viewer_set_time_range(lua_env_editor(L), view_buffer_for(L, 3), from, to);
    return 0;
}

// mep.view_time([t], [buffer_id]) -> t. With no argument it reads.
int l_view_time(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    const int buffer_id = view_buffer_for(L, 2);
    if (!lua_isnoneornil(L, 1)) editor_cad_viewer_set_time(editor, buffer_id, luaL_checknumber(L, 1));
    const ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    lua_pushnumber(L, sess != NULL ? sess->time : 0.0);
    return 1;
}

// mep.view_play(playing, [buffer_id]).
int l_view_play(lua_State *L) {
    const bool playing = lua_toboolean(L, 1) != 0;
    editor_cad_viewer_play(lua_env_editor(L), view_buffer_for(L, 2), playing);
    return 0;
}

// mep.view_on_frame(fn, [buffer_id]).
//
// THE ONE CALL ON THIS SURFACE THAT IS LUA-ONLY, and the reason is that
// it takes a *function*. A function is not a JSON value, so it cannot
// cross the agent socket or an MCP tool call, and pretending otherwise
// -- by taking a string of Lua to compile, say -- would be a worse API
// than admitting the asymmetry. Everything else a script does to a
// viewer is on the RPC surface too.
int l_view_on_frame(lua_State *L) {
    const int buffer_id = view_buffer_for(L, 2);
    ViewerSession *sess = editor_cad_viewer_find(lua_env_editor(L), buffer_id);
    if (sess == NULL) return view_not_a_viewer(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    sess->on_frame_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pushboolean(L, 1);
    return 1;
}

static float view_clampf(float v, float lo, float hi) { return v < lo ? lo : (hi < v ? hi : v); }

// mep.view_camera({yaw=, pitch=, distance=, target={x,y,z}}, [buffer_id]).
int l_view_camera(lua_State *L) {
    const int buffer_id = view_buffer_for(L, 2);
    ViewerSession *sess = editor_cad_viewer_find(lua_env_editor(L), buffer_id);
    if (sess == NULL) return 0;
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "yaw");
    if (!lua_isnil(L, -1)) sess->camera_yaw = (float)lua_tonumber(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 1, "pitch");
    if (!lua_isnil(L, -1)) sess->camera_pitch = view_clampf((float)lua_tonumber(L, -1), -89.0f, 89.0f);
    lua_pop(L, 1);
    lua_getfield(L, 1, "distance");
    if (!lua_isnil(L, -1)) {
        sess->camera_distance = (float)lua_tonumber(L, -1);
        sess->camera_distance_pinned = true;
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "target");
    if (lua_istable(L, -1)) {
        float xyz[3] = {sess->camera_target.x, sess->camera_target.y, sess->camera_target.z};
        for (int i = 0; i < 3; ++i) {
            lua_rawgeti(L, -1, i + 1);
            if (!lua_isnil(L, -1)) xyz[i] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
        sess->camera_target.x = xyz[0];
        sess->camera_target.y = xyz[1];
        sess->camera_target.z = xyz[2];
        sess->camera_target_pinned = true;
    }
    lua_pop(L, 1);
    return 0;
}

// mep.view_frame_all([buffer_id]).
int l_view_frame_all(lua_State *L) {
    editor_cad_viewer_frame_all(lua_env_editor(L), view_buffer_for(L, 1));
    return 0;
}

// mep.view_caption(text, [buffer_id]).
int l_view_caption(lua_State *L) {
    const char *text = luaL_checkstring(L, 1);
    ViewScene *scene = editor_cad_viewer_scene(lua_env_editor(L), view_buffer_for(L, 2));
    if (scene != NULL) str_set(&scene->caption, sv_from_cstr(text));
    return 0;
}

// --- Scene builders ------------------------------------------------------
//
// None of these readers raises (no luaL_check*), so a builder's C memory
// cannot leak through a Lua error once its own argument checks are done.

static double view_clamp_byte(double v) { return v < 0.0 ? 0.0 : (255.0 < v ? 255.0 : v); }

static void view_color_at(lua_State *L, int index, unsigned char color[4]) {
    if (!lua_istable(L, index)) return;
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, index, i + 1);
        if (!lua_isnil(L, -1)) color[i] = (unsigned char)view_clamp_byte(lua_tonumber(L, -1));
        lua_pop(L, 1);
    }
}

static void view_color_field(lua_State *L, int table, const char *name, unsigned char color[4]) {
    lua_getfield(L, table, name);
    view_color_at(L, lua_gettop(L), color);
    lua_pop(L, 1);
}

static double view_number_field(lua_State *L, int table, const char *name, double fallback) {
    lua_getfield(L, table, name);
    if (!lua_isnil(L, -1)) fallback = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return fallback;
}

static bool view_bool_field(lua_State *L, int table, const char *name, bool fallback) {
    lua_getfield(L, table, name);
    if (!lua_isnil(L, -1)) fallback = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return fallback;
}

// A string field (up to its first NUL, as the C++ std::string read it), or
// "" when it is not a string. The value is left on the stack, which keeps
// it alive -- a number converted by lua_tostring exists nowhere else.
static StrView view_text_field(lua_State *L, int table, const char *name) {
    lua_getfield(L, table, name);
    if (lua_isstring(L, -1) != 0) return sv_from_cstr(lua_tostring(L, -1));
    return sv_from_cstr("");
}

static CadVec3 view_point_at(lua_State *L, int index) {
    CadVec3 p = {0, 0, 0};
    if (!lua_istable(L, index)) return p;
    double xyz[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        lua_rawgeti(L, index, i + 1);
        if (!lua_isnil(L, -1)) xyz[i] = lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    p.x = xyz[0];
    p.y = xyz[1];
    p.z = xyz[2];
    return p;
}

static int view_push_error(lua_State *L, Str *error) {
    lua_pushnil(L);
    lua_pushlstring(L, error->ptr ? error->ptr : "", error->len);
    str_free(error);
    return 2;
}

// mep.view_add_part({document=, body=, color=, facets=, name=}, [buffer_id]).
int l_view_add_part(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = view_buffer_for(L, 2);
    ViewScene *scene = editor_cad_viewer_scene(editor, buffer_id);
    if (scene == NULL) return view_not_a_viewer(L);
    const int document = (int)view_number_field(L, 1, "document", -1.0);
    const CadEntityId body = (CadEntityId)view_number_field(L, 1, "body", 0.0);
    const CadModel *model = cad_fem_session_look_up_document(cad_fem_shared_session(), document);
    if (model == NULL) {
        lua_pushnil(L);
        lua_pushstring(L, "no such document");
        return 2;
    }
    ViewPartOptions options = VIEW_PART_OPTIONS_INIT;
    view_color_field(L, 1, "color", options.color);
    options.chord_tolerance = view_number_field(L, 1, "tolerance", 0.0);
    options.facets = view_bool_field(L, 1, "facets", false);
    options.name = view_text_field(L, 1, "name");
    Str error = STR_INIT;
    if (!view_scene_add_part(scene, model, body, &options, &error)) return view_push_error(L, &error);
    str_free(&error);
    editor_cad_viewer_scene_changed(editor, buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_add_result({result=, field=, scale=, undeformed=, strength=, name=}, [buffer_id]).
int l_view_add_result(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = view_buffer_for(L, 2);
    ViewScene *scene = editor_cad_viewer_scene(editor, buffer_id);
    if (scene == NULL) return view_not_a_viewer(L);
    CadFemResultView held;
    memset(&held, 0, sizeof held);
    const int handle = (int)view_number_field(L, 1, "result", -1.0);
    if (!cad_fem_session_look_up_result(cad_fem_shared_session(), handle, &held)) {
        lua_pushnil(L);
        lua_pushstring(L, "no such result");
        return 2;
    }
    if (held.has_modes) {
        lua_pushnil(L);
        lua_pushstring(L, "that is a modal result; view_add_mode draws one of its modes");
        return 2;
    }
    ViewResultOptions options = VIEW_RESULT_OPTIONS_INIT;
    bool known = false;
    lua_getfield(L, 1, "field");
    options.field = cad_fem_field_by_name(
        lua_isstring(L, -1) != 0 ? sv_from_cstr(lua_tostring(L, -1)) : sv_from_cstr("von_mises"), &known);
    lua_pop(L, 1);
    if (!known) {
        lua_pushnil(L);
        lua_pushstring(L, "no field by that name");
        return 2;
    }
    options.strength = view_number_field(L, 1, "strength", 250e6);
    options.name = view_text_field(L, 1, "name");
    options.render.undeformed = view_bool_field(L, 1, "undeformed", false);
    lua_getfield(L, 1, "scale");
    if (!lua_isnil(L, -1)) {
        options.render.auto_scale = false;
        options.render.displacement_scale = lua_tonumber(L, -1);
    }
    lua_pop(L, 1);
    options.render.auto_scale_fraction = view_number_field(L, 1, "amplitude", 0.08);
    Str error = STR_INIT;
    if (!view_scene_add_result(scene, held.model, held.statics->displacement.items, held.statics->displacement.len,
                               &held.statics->stress, &options, &error)) {
        return view_push_error(L, &error);
    }
    str_free(&error);
    editor_cad_viewer_scene_changed(editor, buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_add_mode({result=, mode=, phase=, amplitude=, name=}, [buffer_id]).
int l_view_add_mode(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = view_buffer_for(L, 2);
    ViewScene *scene = editor_cad_viewer_scene(editor, buffer_id);
    if (scene == NULL) return view_not_a_viewer(L);
    CadFemResultView held;
    memset(&held, 0, sizeof held);
    const int handle = (int)view_number_field(L, 1, "result", -1.0);
    if (!cad_fem_session_look_up_result(cad_fem_shared_session(), handle, &held) || !held.has_modes) {
        lua_pushnil(L);
        lua_pushstring(L, "no such modal result");
        return 2;
    }
    const int mode = (int)view_number_field(L, 1, "mode", 0.0);
    const double phase = view_number_field(L, 1, "phase", 0.0);
    const double amplitude = view_number_field(L, 1, "amplitude", 0.08);
    const FemRenderOptions render = FEM_RENDER_OPTIONS_INIT;
    const StrView name = view_text_field(L, 1, "name");
    Str error = STR_INIT;
    if (!view_scene_add_mode(scene, held.model, held.modes, mode, phase, amplitude, &render, name, &error)) {
        return view_push_error(L, &error);
    }
    str_free(&error);
    editor_cad_viewer_scene_changed(editor, buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// Reads the numeric array field `name` of the table at 1 into a GC-owned
// userdata (left on the stack), *count entries. luaL_len may raise; nothing
// C-allocated is held yet when it does.
static double *view_read_numbers(lua_State *L, const char *name, size_t *count) {
    *count = 0;
    double *into = NULL;
    lua_getfield(L, 1, name);
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        const size_t len = n > 0 ? (size_t)n : 0;
        into = (double *)lua_newuserdatauv(L, len * sizeof *into, 0);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, -2, i);
            into[i - 1] = lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
        *count = len;
        lua_remove(L, -2);  // the field; the userdata stays
    }
    // A non-table field stays on the stack too; harmless.
    return into;
}

// The same as integers, ONE-BASED IN LUA, ZERO-BASED HERE. A script written
// in Lua indexes its own positions from one, and silently taking them as
// zero-based would draw a mesh that is subtly wrong -- every triangle
// shifted by one vertex -- rather than failing.
static int *view_read_ints(lua_State *L, const char *name, size_t *count) {
    const double *numbers = view_read_numbers(L, name, count);
    int *into = (int *)lua_newuserdatauv(L, *count * sizeof *into, 0);
    for (size_t i = 0; i < *count; ++i) into[i] = (int)numbers[i] - 1;
    return into;
}

// mep.view_add_mesh({positions=, indices=, lines=, colors=, color=, name=}, [buffer_id]).
int l_view_add_mesh(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = view_buffer_for(L, 2);
    ViewScene *scene = editor_cad_viewer_scene(editor, buffer_id);
    if (scene == NULL) return view_not_a_viewer(L);
    ViewRawMesh raw = VIEW_RAW_MESH_INIT;
    raw.positions = view_read_numbers(L, "positions", &raw.position_count);
    raw.indices = view_read_ints(L, "indices", &raw.index_count);
    raw.line_indices = view_read_ints(L, "lines", &raw.line_index_count);
    size_t ncolors = 0;
    const double *colors = view_read_numbers(L, "colors", &ncolors);
    unsigned char *bytes = (unsigned char *)lua_newuserdatauv(L, ncolors, 0);
    for (size_t i = 0; i < ncolors; ++i) bytes[i] = (unsigned char)view_clamp_byte(colors[i]);
    raw.colors = bytes;
    raw.color_count = ncolors;
    view_color_field(L, 1, "color", raw.color);
    raw.name = view_text_field(L, 1, "name");
    Str error = STR_INIT;
    if (!view_scene_add_mesh(scene, &raw, &error)) return view_push_error(L, &error);
    str_free(&error);
    editor_cad_viewer_scene_changed(editor, buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_add_line({x,y,z}, {x,y,z}, [{r,g,b,a}], [buffer_id]).
int l_view_add_line(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    const int buffer_id = view_buffer_for(L, 4);
    ViewScene *scene = editor_cad_viewer_scene(editor, buffer_id);
    if (scene == NULL) return 0;
    const CadVec3 a = view_point_at(L, 1);
    const CadVec3 b = view_point_at(L, 2);
    unsigned char color[4] = {220, 120, 90, 255};
    view_color_at(L, 3, color);
    view_scene_add_line(scene, a, b, color, sv_from_cstr(""));
    editor_cad_viewer_scene_changed(editor, buffer_id);
    return 0;
}

// mep.view_add_point({x,y,z}, [size], [{r,g,b,a}], [buffer_id]).
int l_view_add_point(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    const int buffer_id = view_buffer_for(L, 4);
    ViewScene *scene = editor_cad_viewer_scene(editor, buffer_id);
    if (scene == NULL) return 0;
    double size = lua_isnoneornil(L, 2) ? 0.0 : lua_tonumber(L, 2);
    // A size of zero means "work it out": a fiftieth of what is already
    // in the scene, which reads at the zoom that scene is framed at.
    if (!(size > 0.0)) {
        CadVec3 low, high;
        if (view_scene_bounds(scene, &low, &high)) {
            const double dx = high.x - low.x, dy = high.y - low.y, dz = high.z - low.z;
            size = sqrt(dx * dx + dy * dy + dz * dz) * 0.02;
        }
        if (!(size > 0.0)) size = 0.1;
    }
    const CadVec3 at = view_point_at(L, 1);
    unsigned char color[4] = {255, 220, 90, 255};
    view_color_at(L, 3, color);
    view_scene_add_point(scene, at, size, color, sv_from_cstr(""));
    editor_cad_viewer_scene_changed(editor, buffer_id);
    return 0;
}

// mep.view_add_label({x,y,z}, text, [{r,g,b,a}], [buffer_id]).
int l_view_add_label(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    const int buffer_id = view_buffer_for(L, 4);
    ViewScene *scene = editor_cad_viewer_scene(editor, buffer_id);
    if (scene == NULL) return 0;
    const char *text = luaL_checkstring(L, 2);
    const CadVec3 at = view_point_at(L, 1);
    unsigned char color[4] = {235, 235, 240, 255};
    view_color_at(L, 3, color);
    view_scene_add_label(scene, at, sv_from_cstr(text), color);
    editor_cad_viewer_scene_changed(editor, buffer_id);
    return 0;
}

// mep.view_info([buffer_id]) -> table.
int l_view_info(lua_State *L) {
    const int buffer_id = view_buffer_for(L, 1);
    const ViewerSession *sess = editor_cad_viewer_find(lua_env_editor(L), buffer_id);
    if (sess == NULL) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, buffer_id);
    lua_setfield(L, -2, "buffer_id");
    lua_pushinteger(L, (lua_Integer)sess->scene.items.len);
    lua_setfield(L, -2, "items");
    lua_pushinteger(L, view_scene_triangle_count(&sess->scene));
    lua_setfield(L, -2, "triangles");
    lua_pushnumber(L, sess->time);
    lua_setfield(L, -2, "time");
    lua_pushnumber(L, sess->time_from);
    lua_setfield(L, -2, "time_from");
    lua_pushnumber(L, sess->time_to);
    lua_setfield(L, -2, "time_to");
    lua_pushboolean(L, sess->playing ? 1 : 0);
    lua_setfield(L, -2, "playing");
    lua_pushboolean(L, sess->scene.has_field ? 1 : 0);
    lua_setfield(L, -2, "has_field");
    lua_pushnumber(L, sess->scene.field_min);
    lua_setfield(L, -2, "field_min");
    lua_pushnumber(L, sess->scene.field_max);
    lua_setfield(L, -2, "field_max");
    lua_pushnumber(L, (double)sess->camera_yaw);
    lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, (double)sess->camera_pitch);
    lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, (double)sess->camera_distance);
    lua_setfield(L, -2, "distance");
    lua_pushlstring(L, sess->script_path.ptr ? sess->script_path.ptr : "", sess->script_path.len);
    lua_setfield(L, -2, "script");
    lua_pushlstring(L, sess->message.ptr ? sess->message.ptr : "", sess->message.len);
    lua_setfield(L, -2, "message");
    return 1;
}
