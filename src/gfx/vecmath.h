#ifndef MEP_GFX_VECMATH_H
#define MEP_GFX_VECMATH_H

// Vector/matrix math mirroring the subset of raylib's raymath.h actually
// used in src/ (main.cpp's 3D gizmo code, model3d_doc.cpp). Unlike the
// rest of gfx/, this has no backend dependency at all -- it's plain
// arithmetic with no OS/GPU involvement -- so it's implemented directly
// here rather than dispatched through a backend interface. This is
// already fully in-house as of Stage A; Stage B needs no changes here.

#include "base/defaults.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

MEP_BEGIN_C_STRUCT_RETURNS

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

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace gfx {
inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDeg2Rad = kPi / 180.0f;
inline constexpr float kRad2Deg = 180.0f / kPi;
inline Vector3 Vector3Add(Vector3 a, Vector3 b) { return gfx_vector3_add(a, b); }
inline Vector3 Vector3Subtract(Vector3 a, Vector3 b) { return gfx_vector3_subtract(a, b); }
inline Vector3 Vector3Scale(Vector3 v, float s) { return gfx_vector3_scale(v, s); }
inline float Vector3DotProduct(Vector3 a, Vector3 b) { return gfx_vector3_dot_product(a, b); }
inline Vector3 Vector3CrossProduct(Vector3 a, Vector3 b) { return gfx_vector3_cross_product(a, b); }
inline float Vector3Length(Vector3 v) { return gfx_vector3_length(v); }
inline Vector3 Vector3Normalize(Vector3 v) { return gfx_vector3_normalize(v); }
inline float Vector3Distance(Vector3 a, Vector3 b) { return gfx_vector3_distance(a, b); }
inline Vector3 Vector3Min(Vector3 a, Vector3 b) { return gfx_vector3_min(a, b); }
inline Vector3 Vector3Max(Vector3 a, Vector3 b) { return gfx_vector3_max(a, b); }
inline float Lerp(float a, float b, float t) { return gfx_lerp(a, b, t); }
inline Vector3 Vector3RotateByAxisAngle(Vector3 v, Vector3 axis, float angle) { return gfx_vector3_rotate_by_axis_angle(v, axis, angle); }
inline Vector3 Vector3Transform(Vector3 v, Matrix m) { return gfx_vector3_transform(v, m); }
inline Vector2 Vector2Subtract(Vector2 a, Vector2 b) { return gfx_vector2_subtract(a, b); }
inline float Vector2DotProduct(Vector2 a, Vector2 b) { return gfx_vector2_dot_product(a, b); }
inline float Vector2Distance(Vector2 a, Vector2 b) { return gfx_vector2_distance(a, b); }
inline Matrix MatrixIdentity() { return gfx_matrix_identity(); }
inline Matrix MatrixMultiply(Matrix l, Matrix r) { return gfx_matrix_multiply(l, r); }
inline Matrix MatrixTranslate(float x, float y, float z) { return gfx_matrix_translate(x, y, z); }
inline Matrix MatrixScale(float x, float y, float z) { return gfx_matrix_scale(x, y, z); }
inline Matrix MatrixRotateXYZ(Vector3 angle) { return gfx_matrix_rotate_xyz(angle); }
inline Matrix MatrixInvert(Matrix m) { return gfx_matrix_invert(m); }
inline Matrix MatrixPerspective(float fovy, float aspect, float near_plane, float far_plane) { return gfx_matrix_perspective(fovy, aspect, near_plane, far_plane); }
inline Matrix MatrixOrtho(float left, float right, float bottom, float top, float near_plane, float far_plane) { return gfx_matrix_ortho(left, right, bottom, top, near_plane, far_plane); }
inline Matrix MatrixLookAt(Vector3 eye, Vector3 target, Vector3 up) { return gfx_matrix_look_at(eye, target, up); }
inline Color Fade(Color c, float alpha) { return gfx_fade(c, alpha); }
inline Color ColorAlpha(Color c, float alpha) { return gfx_color_alpha(c, alpha); }
}  // namespace gfx
#endif

#endif  // MEP_GFX_VECMATH_H
