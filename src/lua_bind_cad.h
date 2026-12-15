#ifndef MEP_LUA_BIND_CAD_H
#define MEP_LUA_BIND_CAD_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_sketch_new(struct lua_State *lua);
int l_sketch_add_point(struct lua_State *lua);
int l_sketch_add_line(struct lua_State *lua);
int l_sketch_add_line_from_points(struct lua_State *lua);
int l_sketch_add_arc(struct lua_State *lua);
int l_sketch_add_circle(struct lua_State *lua);
int l_sketch_add_ellipse(struct lua_State *lua);
int l_sketch_add_rectangle(struct lua_State *lua);
int l_sketch_constrain(struct lua_State *lua);
int l_sketch_remove_constraint(struct lua_State *lua);
int l_sketch_delete_entity(struct lua_State *lua);
int l_sketch_set_point(struct lua_State *lua);
int l_sketch_set_point_fixed(struct lua_State *lua);
int l_sketch_set_construction(struct lua_State *lua);
int l_sketch_set_constraint_value(struct lua_State *lua);
int l_sketch_drag_point(struct lua_State *lua);
int l_sketch_select(struct lua_State *lua);
int l_sketch_selection(struct lua_State *lua);
int l_sketch_solve(struct lua_State *lua);
int l_sketch_list(struct lua_State *lua);
int l_sketch_profiles(struct lua_State *lua);
int l_cad_new(struct lua_State *lua);
int l_cad_open(struct lua_State *lua);
int l_cad_save(struct lua_State *lua);
int l_cad_rebuild(struct lua_State *lua);
int l_cad_add_sketch(struct lua_State *lua);
int l_cad_add_extrude(struct lua_State *lua);
int l_cad_add_revolve(struct lua_State *lua);
int l_cad_set(struct lua_State *lua);
int l_cad_suppress(struct lua_State *lua);
int l_cad_remove(struct lua_State *lua);
int l_cad_select(struct lua_State *lua);
int l_cad_export(struct lua_State *lua);
int l_cad_view(struct lua_State *lua);
int l_cad_orbit(struct lua_State *lua);
int l_cad_zoom(struct lua_State *lua);
int l_cad_frame_all(struct lua_State *lua);
int l_cad_info(struct lua_State *lua);
int l_view_new(struct lua_State *lua);
int l_view_current(struct lua_State *lua);
int l_view_clear(struct lua_State *lua);
int l_view_time_range(struct lua_State *lua);
int l_view_time(struct lua_State *lua);
int l_view_play(struct lua_State *lua);
int l_view_on_frame(struct lua_State *lua);
int l_view_camera(struct lua_State *lua);
int l_view_frame_all(struct lua_State *lua);
int l_view_caption(struct lua_State *lua);
int l_view_add_part(struct lua_State *lua);
int l_view_add_result(struct lua_State *lua);
int l_view_add_mode(struct lua_State *lua);
int l_view_add_mesh(struct lua_State *lua);
int l_view_add_line(struct lua_State *lua);
int l_view_add_point(struct lua_State *lua);
int l_view_add_label(struct lua_State *lua);
int l_view_info(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
