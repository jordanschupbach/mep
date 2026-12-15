#ifndef MEP_LUA_BIND_MODEL3D_H
#define MEP_LUA_BIND_MODEL3D_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_model3d_set_blend_importer(struct lua_State *lua);
int l_model_new(struct lua_State *lua);
int l_model_list_objects(struct lua_State *lua);
int l_model_scene_stats(struct lua_State *lua);
int l_model_primitive_info(struct lua_State *lua);
int l_model_add_primitive(struct lua_State *lua);
int l_model_delete_object(struct lua_State *lua);
int l_model_duplicate_object(struct lua_State *lua);
int l_model_set_transform(struct lua_State *lua);
int l_model_set_material(struct lua_State *lua);
int l_model_set_texture(struct lua_State *lua);
int l_model_rename_object(struct lua_State *lua);
int l_model_set_visible(struct lua_State *lua);
int l_model_select(struct lua_State *lua);
int l_model_get_selection(struct lua_State *lua);
int l_model_camera_set(struct lua_State *lua);
int l_model_camera_get(struct lua_State *lua);
int l_model_undo(struct lua_State *lua);
int l_model_redo(struct lua_State *lua);
int l_model_set_view(struct lua_State *lua);
int l_model_frame_all(struct lua_State *lua);
int l_model_set_transforms(struct lua_State *lua);
int l_model_set_materials(struct lua_State *lua);
int l_model_delete_objects(struct lua_State *lua);
int l_model_duplicate_mirrored(struct lua_State *lua);
int l_model_radial_array(struct lua_State *lua);
int l_model_group_objects(struct lua_State *lua);
int l_model_set_parent(struct lua_State *lua);
int l_model_list_vertices(struct lua_State *lua);
int l_model_list_triangles(struct lua_State *lua);
int l_model_set_vertex_position(struct lua_State *lua);
int l_model_delete_vertices(struct lua_State *lua);
int l_model_merge_vertices(struct lua_State *lua);
int l_model_recalculate_normals(struct lua_State *lua);
int l_model_subdivide_faces(struct lua_State *lua);
int l_model_extrude_faces(struct lua_State *lua);
int l_model_dissolve_vertex(struct lua_State *lua);
int l_model_inset_faces(struct lua_State *lua);
int l_model_add_vertex(struct lua_State *lua);
int l_model_make_face(struct lua_State *lua);
int l_model_merge_by_distance(struct lua_State *lua);
int l_model_flip_normals(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
