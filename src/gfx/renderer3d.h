#ifndef MEP_GFX_RENDERER3D_H
#define MEP_GFX_RENDERER3D_H

// Facade over GfxRenderer3DBackend (see gfx/backend.h). Backs
// DrawModel3DPane's viewport, Model3DRenderToImageFile, and
// model3d_doc.cpp's import/procgen utility calls.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx/backend.h"
#include "gfx/types.h"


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


#endif  // MEP_GFX_RENDERER3D_H
