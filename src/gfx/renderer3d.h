#ifndef MEP_GFX_RENDERER3D_H
#define MEP_GFX_RENDERER3D_H

// Facade over GfxRenderer3DBackend (see gfx/backend.h). Backs
// DrawModel3DPane's viewport, Model3DRenderToImageFile, and
// model3d_doc.cpp's import/procgen utility calls.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "gfx/backend.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

MEP_BEGIN_C_STRUCT_RETURNS

void gfx_begin_mode_3d(GfxCamera3D camera, int render_width, int render_height);
void gfx_end_mode_3d(void);
void gfx_draw_grid(int slices, float spacing);
void gfx_draw_line_3d(GfxVector3 start, GfxVector3 end, GfxColor color);
void gfx_draw_cube(GfxVector3 position, float width, float height, float length, GfxColor color);
void gfx_draw_sphere(GfxVector3 center, float radius, GfxColor color);
void gfx_draw_cylinder_ex(GfxVector3 start, GfxVector3 end, float start_radius, float end_radius, int sides, GfxColor color);
void gfx_draw_bounding_box(GfxBoundingBox box, GfxColor color);
GfxRay gfx_get_screen_to_world_ray_ex(GfxVector2 position, GfxCamera3D camera, int width, int height);
GfxVector2 gfx_get_world_to_screen_ex(GfxVector3 position, GfxCamera3D camera, int width, int height);
GfxModel gfx_load_model(const char *file_name);
void gfx_unload_model(GfxModel model);
void gfx_unload_mesh(GfxMesh mesh);
void gfx_upload_mesh(GfxMesh *mesh, bool dynamic);
void gfx_draw_mesh(GfxMesh mesh, GfxMaterial material, GfxMatrix transform);
GfxMaterial gfx_load_material_default(void);
GfxMesh gfx_gen_mesh_cube(float width, float height, float length);
GfxMesh gfx_gen_mesh_sphere(float radius, int rings, int slices);
GfxMesh gfx_gen_mesh_cylinder(float radius, float height, int slices);
GfxMesh gfx_gen_mesh_cone(float radius, float height, int slices);
GfxMesh gfx_gen_mesh_plane(float width, float length, int res_x, int res_z);
GfxMesh gfx_gen_mesh_torus(float radius, float size, int rad_seg, int sides);
GfxRayCollision gfx_get_ray_collision_mesh(GfxRay ray, GfxMesh mesh, GfxMatrix transform);
GfxRayCollision gfx_get_ray_collision_box(GfxRay ray, GfxBoundingBox box);
void gfx_enable_wire_mode(void);
void gfx_disable_wire_mode(void);
void gfx_set_unlit_mode(bool unlit);
void gfx_set_scene_lights(const GfxSceneLight *lights, int count);
void gfx_begin_shadow_pass(GfxVector3 light_dir, GfxVector3 scene_min, GfxVector3 scene_max);
void gfx_draw_mesh_shadow(GfxMesh mesh, GfxMatrix transform);
void gfx_end_shadow_pass(void);
void gfx_push_matrix(void);
void gfx_pop_matrix(void);
void gfx_translate_matrix(float x, float y, float z);
void gfx_mult_matrix(const float *matrix_16_column_major);

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---

namespace gfx {
inline void BeginMode3D(Camera3D camera, int render_width = 0, int render_height = 0) {
    gfx_begin_mode_3d(camera, render_width, render_height);
}
inline void EndMode3D() {
    gfx_end_mode_3d();
}
inline void DrawGrid(int slices, float spacing) {
    gfx_draw_grid(slices, spacing);
}
inline void DrawLine3D(Vector3 start, Vector3 end, Color color) {
    gfx_draw_line_3d(start, end, color);
}
inline void DrawCube(Vector3 position, float width, float height, float length, Color color) {
    gfx_draw_cube(position, width, height, length, color);
}
inline void DrawSphere(Vector3 center, float radius, Color color) {
    gfx_draw_sphere(center, radius, color);
}
inline void DrawCylinderEx(Vector3 start, Vector3 end, float start_radius, float end_radius, int sides, Color color) {
    gfx_draw_cylinder_ex(start, end, start_radius, end_radius, sides, color);
}
inline void DrawBoundingBox(BoundingBox box, Color color) {
    gfx_draw_bounding_box(box, color);
}
inline Ray GetScreenToWorldRayEx(Vector2 position, Camera3D camera, int width, int height) {
    return gfx_get_screen_to_world_ray_ex(position, camera, width, height);
}
inline Vector2 GetWorldToScreenEx(Vector3 position, Camera3D camera, int width, int height) {
    return gfx_get_world_to_screen_ex(position, camera, width, height);
}
inline Model LoadModel(const char *file_name) {
    return gfx_load_model(file_name);
}
inline void UnloadModel(Model model) {
    gfx_unload_model(model);
}
inline void UnloadMesh(Mesh mesh) {
    gfx_unload_mesh(mesh);
}
inline void UploadMesh(Mesh *mesh, bool dynamic) {
    gfx_upload_mesh(mesh, dynamic);
}
inline void DrawMesh(Mesh mesh, Material material, Matrix transform) {
    gfx_draw_mesh(mesh, material, transform);
}
inline Material LoadMaterialDefault() {
    return gfx_load_material_default();
}
inline Mesh GenMeshCube(float width, float height, float length) {
    return gfx_gen_mesh_cube(width, height, length);
}
inline Mesh GenMeshSphere(float radius, int rings, int slices) {
    return gfx_gen_mesh_sphere(radius, rings, slices);
}
inline Mesh GenMeshCylinder(float radius, float height, int slices) {
    return gfx_gen_mesh_cylinder(radius, height, slices);
}
inline Mesh GenMeshCone(float radius, float height, int slices) {
    return gfx_gen_mesh_cone(radius, height, slices);
}
inline Mesh GenMeshPlane(float width, float length, int res_x, int res_z) {
    return gfx_gen_mesh_plane(width, length, res_x, res_z);
}
inline Mesh GenMeshTorus(float radius, float size, int rad_seg, int sides) {
    return gfx_gen_mesh_torus(radius, size, rad_seg, sides);
}
inline RayCollision GetRayCollisionMesh(Ray ray, Mesh mesh, Matrix transform) {
    return gfx_get_ray_collision_mesh(ray, mesh, transform);
}
inline RayCollision GetRayCollisionBox(Ray ray, BoundingBox box) {
    return gfx_get_ray_collision_box(ray, box);
}
inline void EnableWireMode() {
    gfx_enable_wire_mode();
}
inline void DisableWireMode() {
    gfx_disable_wire_mode();
}
inline void SetUnlitMode(bool unlit) {
    gfx_set_unlit_mode(unlit);
}
inline void SetSceneLights(const SceneLight *lights, int count) {
    gfx_set_scene_lights(lights, count);
}
inline void BeginShadowPass(Vector3 light_dir, Vector3 scene_min, Vector3 scene_max) {
    gfx_begin_shadow_pass(light_dir, scene_min, scene_max);
}
inline void DrawMeshShadow(Mesh mesh, Matrix transform) {
    gfx_draw_mesh_shadow(mesh, transform);
}
inline void EndShadowPass() {
    gfx_end_shadow_pass();
}
inline void PushMatrix() {
    gfx_push_matrix();
}
inline void PopMatrix() {
    gfx_pop_matrix();
}
inline void TranslateMatrix(float x, float y, float z) {
    gfx_translate_matrix(x, y, z);
}
inline void MultMatrix(const float *matrix_16_column_major) {
    gfx_mult_matrix(matrix_16_column_major);
}
}  // namespace gfx
#endif

#endif  // MEP_GFX_RENDERER3D_H
