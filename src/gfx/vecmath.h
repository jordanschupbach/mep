#ifndef MEP_GFX_VECMATH_H
#define MEP_GFX_VECMATH_H

// Vector/matrix math mirroring the subset of raylib's raymath.h actually
// used in src/ (the 3D gizmo code in ui_model3d.c, model3d_doc.c). Unlike the
// rest of gfx/, this has no backend dependency at all -- it's plain
// arithmetic with no OS/GPU involvement -- so it's implemented directly
// here rather than dispatched through a backend interface. This is
// already fully in-house as of Stage A; Stage B needs no changes here.

#include "gfx/types.h"


#define GFX_PI 3.14159265358979323846f
#define GFX_DEG2RAD (GFX_PI / 180.0f)
#define GFX_RAD2DEG (180.0f / GFX_PI)

GfxVector3 gfx_vector3_add(GfxVector3 a, GfxVector3 b);
GfxVector3 gfx_vector3_subtract(GfxVector3 a, GfxVector3 b);
GfxVector3 gfx_vector3_scale(GfxVector3 v, float s);
float gfx_vector3_dot_product(GfxVector3 a, GfxVector3 b);
GfxVector3 gfx_vector3_cross_product(GfxVector3 a, GfxVector3 b);
float gfx_vector3_length(GfxVector3 v);
GfxVector3 gfx_vector3_normalize(GfxVector3 v);
float gfx_vector3_distance(GfxVector3 a, GfxVector3 b);
GfxVector3 gfx_vector3_min(GfxVector3 a, GfxVector3 b);
GfxVector3 gfx_vector3_max(GfxVector3 a, GfxVector3 b);
float gfx_lerp(float a, float b, float t);
// Rotates `v` about unit axis `axis` by `angle` radians (Rodrigues' formula).
GfxVector3 gfx_vector3_rotate_by_axis_angle(GfxVector3 v, GfxVector3 axis, float angle);
GfxVector3 gfx_vector3_transform(GfxVector3 v, GfxMatrix m);
GfxVector2 gfx_vector2_subtract(GfxVector2 a, GfxVector2 b);
float gfx_vector2_dot_product(GfxVector2 a, GfxVector2 b);
float gfx_vector2_distance(GfxVector2 a, GfxVector2 b);
GfxMatrix gfx_matrix_identity(void);
GfxMatrix gfx_matrix_multiply(GfxMatrix l, GfxMatrix r);
GfxMatrix gfx_matrix_translate(float x, float y, float z);
GfxMatrix gfx_matrix_scale(float x, float y, float z);
GfxMatrix gfx_matrix_rotate_xyz(GfxVector3 angle);
// Determinant-adjugate inverse; sufficient for the affine
// (rotation+translation, no shear/projective) matrices this app builds.
GfxMatrix gfx_matrix_invert(GfxMatrix m);
// Right-handed perspective projection, symmetric frustum. `fovy` in
// radians. Verified against gfx_matrix_multiply's own convention (see its
// call sites' comments): gfx_matrix_multiply(A, B) means "apply A first, then
// B", so a model-view-projection combine is
// gfx_matrix_multiply(gfx_matrix_multiply(model, view), projection).
GfxMatrix gfx_matrix_perspective(float fovy, float aspect, float near_plane, float far_plane);
// Right-handed orthographic projection (OpenGL NDC z in [-1,1], same
// convention as gfx_matrix_perspective above) -- used by the shadow-map pass's
// directional-light projection (CHESS_REALISM_PLAN.md Phase 3): a
// directional light has no single eye position/FOV, so its "camera" is an
// orthographic box tightly fit around the scene instead of a perspective
// frustum.
GfxMatrix gfx_matrix_ortho(float left, float right, float bottom, float top, float near_plane, float far_plane);
GfxMatrix gfx_matrix_look_at(GfxVector3 eye, GfxVector3 target, GfxVector3 up);
GfxColor gfx_fade(GfxColor c, float alpha);
GfxColor gfx_color_alpha(GfxColor c, float alpha);


#endif  // MEP_GFX_VECMATH_H
