// The native backend's 3D renderer: the in-house 3D rendering engine for Stage B's
// native backend, backing DrawModel3DPane's viewport and the gizmo/debug
// primitives main.cpp draws directly (DrawCube/DrawSphere/DrawLine3D/
// DrawCylinderEx for the translate/rotate/scale gizmo rings). Two
// shaders: a flat position-only one for those debug primitives (uniform
// color, no texture, no lighting -- gizmos are UI chrome, not scene
// geometry) and a lit, simplified-metallic-roughness one for DrawMesh
// (CHESS_SET_BENCHMARK_PLAN.md's Phase 1 -- see kMeshFragmentSrc's own
// comment for exactly what "simplified" means here).
//
// Model file import (LoadModel) dispatches to the format parsers in
// backend_native_model_<format>.c; procedural generation (GenMeshCube
// etc.) is here.

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "embed/shaders/depth.frag.h"
#include "embed/shaders/depth.vert.h"
#include "embed/shaders/flat.frag.h"
#include "embed/shaders/flat.vert.h"
#include "embed/shaders/mesh.frag.h"
#include "embed/shaders/mesh.vert.h"
#include "gfx/backend_native_internal.h"
#include "gfx/gl_shader.h"
#include "gfx/model_loaders.h"
#include "gfx/renderer2d.h"
#include "gfx/vecmath.h"

// No #version line in any of these four shader bodies -- gl_shader.c's
// gfxgl_compile_shader_stage prepends the right one for the target platform.
static const char *const kFlatVertexSrc = kEmbed_shaders_flat_vert;

static const char *const kFlatFragmentSrc = kEmbed_shaders_flat_frag;

// aVertColor: per-vertex RGBA (mesh.colors -- see gfx/types.h's own
// comment on Mesh). Used by the VOX importer (backend_native_model_vox.c)
// to carry each voxel's palette color, since DrawMesh's `material` only
// offers one uniform tint for the whole mesh -- everything else that
// builds a Mesh leaves colors null, which UploadMesh below fills with
// opaque white so this attribute is always meaningful to multiply by.
//
// aNormal/aTangent (locations 3/4): CHESS_SET_BENCHMARK_PLAN.md's Phase 1
// -- previously absent entirely (this shader was flat/unlit, "texelColor *
// tint, nothing more", per this file's own now-stale top comment). uModel
// and uNormalMatrix (the model matrix's upper-3x3 inverse-transpose,
// computed CPU-side once per DrawMesh call -- upload_normal_matrix below)
// transform normal/tangent into world space correctly under non-uniform
// scale; the bitangent is reconstructed in the fragment shader via
// cross(normal, tangent) rather than carried as a 6th attribute.
static const char *const kMeshVertexSrc = kEmbed_shaders_mesh_vert;

// Simplified/approximate metallic-roughness shading -- deliberately NOT
// full Cook-Torrance/GGX PBR (CHESS_SET_BENCHMARK_PLAN.md's own Non-goals):
// Lambertian diffuse scaled by (1-metallic) (metals have no diffuse
// response), Blinn-Phong specular with roughness mapped to a shininess
// exponent and metallic blending the specular tint from a flat 4%
// dielectric reflectance toward the albedo color (the standard cheap
// metallic-workflow approximation many non-PBR-correct renderers use) --
// summed over a small fixed-size array of lights (MULTILIGHT_ANIMATION_
// PLAN.md Part A; MEP_MAX_LIGHTS below, matching kMaxSceneLights here
// exactly) plus a flat ambient floor so a surface facing away from every
// light is dimly lit, never pure black. Point lights get a simple linear
// (not inverse-square/physically-based) falloff over uLightRange --
// deliberately cheap, matching this shader's existing non-PBR ethos
// throughout. uNormalMap/uHasNormalMap: an optional tangent-space normal
// map, sampled through a TBN basis built from the interpolated normal/
// tangent/reconstructed bitangent; uRoughnessMap/uMetallicMap read their
// scalar from the red channel when bound (uHasRoughnessMap/
// uHasMetallicMap), else the material carries a uniform scalar for the
// whole mesh.
//
// Backward compatibility, by construction not by special-casing: a
// single Directional light with color=(1,1,1) and intensity=1 (exactly
// what SetSceneLights uploads as light 0 when a scene has no lights of
// its own) reduces this loop to precisely the single-light formula this
// shader had before Part A -- same ambient floor, same diffuse/specular
// terms, same result.
static const char *const kMeshFragmentSrc = kEmbed_shaders_mesh_frag;

// Depth-only shader for the shadow-map pass (CHESS_REALISM_PLAN.md Phase
// 3) -- transforms position by the light-space MVP and writes nothing
// meaningful to color (a dummy opaque white; the shadow pass only ever
// reads the depth attachment back). Position-only: no texcoord/normal/
// tangent/vertcolor attributes needed, but the shared mesh VAO already
// has them bound at their usual locations, so binding it here for a
// position-only draw is harmless (the other attributes are simply
// unused by this program).
static const char *const kDepthVertexSrc = kEmbed_shaders_depth_vert;

static const char *const kDepthFragmentSrc = kEmbed_shaders_depth_frag;

typedef GfxVector3 FlatVtx;

static int max_i(int a, int b) { return a < b ? b : a; }

static GfxVector3 v3(float x, float y, float z) {
    const GfxVector3 v = {x, y, z};
    return v;
}

void gfx_native3d_append_cube_tris(GfxVec3Array *out, GfxVector3 c, float hw, float hh, float hl) {
    // 8 corners, 12 triangles (2 per face), CCW when viewed from outside.
    const GfxVector3 p[8] = {
        {c.x - hw, c.y - hh, c.z - hl}, {c.x + hw, c.y - hh, c.z - hl}, {c.x + hw, c.y + hh, c.z - hl},
        {c.x - hw, c.y + hh, c.z - hl}, {c.x - hw, c.y - hh, c.z + hl}, {c.x + hw, c.y - hh, c.z + hl},
        {c.x + hw, c.y + hh, c.z + hl}, {c.x - hw, c.y + hh, c.z + hl},
    };
    const int faces[6][4] = {{0, 1, 2, 3}, {5, 4, 7, 6}, {4, 0, 3, 7}, {1, 5, 6, 2}, {3, 2, 6, 7}, {4, 5, 1, 0}};
    for (int f = 0; f < 6; f++) {
        array_push(out, p[faces[f][0]]);
        array_push(out, p[faces[f][1]]);
        array_push(out, p[faces[f][2]]);
        array_push(out, p[faces[f][0]]);
        array_push(out, p[faces[f][2]]);
        array_push(out, p[faces[f][3]]);
    }
}

static GfxVector3 sphere_pt(GfxVector3 center, float radius, float lat, float lon) {
    return v3(center.x + radius * cosf(lat) * cosf(lon), center.y + radius * sinf(lat), center.z + radius * cosf(lat) * sinf(lon));
}

static void append_sphere_tris(GfxVec3Array *out, GfxVector3 center, float radius, int rings, int slices) {
    for (int r = 0; r < rings; r++) {
        const float lat0 = GFX_PI * (-0.5f + (float)r / (float)rings);
        const float lat1 = GFX_PI * (-0.5f + (float)(r + 1) / (float)rings);
        for (int s = 0; s < slices; s++) {
            const float lon0 = 2.0f * GFX_PI * (float)s / (float)slices;
            const float lon1 = 2.0f * GFX_PI * (float)(s + 1) / (float)slices;
            const GfxVector3 a = sphere_pt(center, radius, lat0, lon0), b = sphere_pt(center, radius, lat1, lon0),
                             c = sphere_pt(center, radius, lat1, lon1), d = sphere_pt(center, radius, lat0, lon1);
            array_push(out, a);
            array_push(out, b);
            array_push(out, c);
            array_push(out, a);
            array_push(out, c);
            array_push(out, d);
        }
    }
}

void gfx_native3d_append_sphere_tris(GfxVec3Array *out, GfxVector3 center, float radius) { append_sphere_tris(out, center, radius, 16, 16); }

static GfxVector3 ring_pt(GfxVector3 base, GfxVector3 u, GfxVector3 v, float radius, float ang) {
    return gfx_vector3_add(base, gfx_vector3_add(gfx_vector3_scale(u, radius * cosf(ang)), gfx_vector3_scale(v, radius * sinf(ang))));
}

void gfx_native3d_append_cylinder_tris(GfxVec3Array *out, GfxVector3 start, GfxVector3 end, float r0, float r1, int sides) {
    const GfxVector3 axis = gfx_vector3_normalize(gfx_vector3_subtract(end, start));
    // Any vector not parallel to axis, to build a perpendicular basis.
    const GfxVector3 helper = fabsf(axis.y) < 0.99f ? v3(0, 1, 0) : v3(1, 0, 0);
    const GfxVector3 u = gfx_vector3_normalize(gfx_vector3_cross_product(axis, helper));
    const GfxVector3 v = gfx_vector3_cross_product(axis, u);
    sides = max_i(sides, 3);
    for (int i = 0; i < sides; i++) {
        const float a0 = 2.0f * GFX_PI * (float)i / (float)sides;
        const float a1 = 2.0f * GFX_PI * (float)(i + 1) / (float)sides;
        const GfxVector3 p0 = ring_pt(start, u, v, r0, a0), p1 = ring_pt(start, u, v, r0, a1);
        const GfxVector3 p2 = ring_pt(end, u, v, r1, a1), p3 = ring_pt(end, u, v, r1, a0);
        array_push(out, p0);
        array_push(out, p1);
        array_push(out, p2);
        array_push(out, p0);
        array_push(out, p2);
        array_push(out, p3);
    }
}

// GfxMatrix's fields are declared grouped by row (m0,m4,m8,m12 is "row
// 0", see gfx/types.h) for layout-compatibility with raylib's own Matrix
// -- so its in-memory field order is m0,m4,m8,m12,m1,m5,m9,m13,..., NOT
// the sequential m0,m1,m2,...,m15 a flat column-major float[16] needs.
// `&matrix.m0` therefore is *not* valid to hand to glUniformMatrix4fv
// directly; every field must be placed into a real array by name first
// (matching what raylib's own MatrixToFloatV does before *its*
// glUniformMatrix4fv calls).
static void upload_matrix(GLint loc, const GfxMatrix *m) {
    const float v[16] = {m->m0, m->m1, m->m2, m->m3, m->m4, m->m5, m->m6, m->m7, m->m8, m->m9, m->m10, m->m11, m->m12, m->m13, m->m14, m->m15};
    gfxglUniformMatrix4fv(loc, 1, GL_FALSE_, v);
}

// The lighting normal matrix (CHESS_SET_BENCHMARK_PLAN.md Phase 1):
// transpose(inverse(model's upper-left 3x3)) -- the standard fix for
// normals under non-uniform scale (multiplying by the model matrix
// itself skews a normal off-perpendicular whenever scale isn't uniform).
// gfx_matrix_invert's upper-left 3x3 already *is* the inverse of just
// that 3x3 block (true for any affine matrix with no perspective row,
// which every model matrix built by Model3DObjectMatrix -- scale*rotate*
// translate -- is); the explicit transpose is applied for free by
// passing GL_TRUE to UniformMatrix3fv rather than manually swapping
// fields, same "let GL do it" trick upload_matrix's own row/column
// reordering deliberately does NOT use (that one needs GL_FALSE because
// its source is already laid out for a straight sequential copy -- see
// its own comment; this one benefits from the transpose flag because the
// values would otherwise need actual index-swapping first).
static void upload_normal_matrix(GLint loc, GfxMatrix model) {
    const GfxMatrix inv = gfx_matrix_invert(model);
    const float v[9] = {inv.m0, inv.m1, inv.m2, inv.m4, inv.m5, inv.m6, inv.m8, inv.m9, inv.m10};
    gfxglUniformMatrix3fv(loc, 1, GL_TRUE_, v);
}

// Standard Moller-Trumbore ray/triangle intersection.
static bool ray_triangle_intersect(GfxRay ray, GfxVector3 v0, GfxVector3 v1, GfxVector3 v2, float *out_t) {
    const float kEps = 1e-7f;
    const GfxVector3 edge1 = gfx_vector3_subtract(v1, v0);
    const GfxVector3 edge2 = gfx_vector3_subtract(v2, v0);
    const GfxVector3 pvec = gfx_vector3_cross_product(ray.direction, edge2);
    const float det = gfx_vector3_dot_product(edge1, pvec);
    if (fabsf(det) < kEps) return false;
    const float inv_det = 1.0f / det;
    const GfxVector3 tvec = gfx_vector3_subtract(ray.position, v0);
    const float u = gfx_vector3_dot_product(tvec, pvec) * inv_det;
    if (u < 0.0f || u > 1.0f) return false;
    const GfxVector3 qvec = gfx_vector3_cross_product(tvec, edge1);
    const float v = gfx_vector3_dot_product(ray.direction, qvec) * inv_det;
    if (v < 0.0f || u + v > 1.0f) return false;
    const float t = gfx_vector3_dot_product(edge2, qvec) * inv_det;
    if (t < kEps) return false;
    *out_t = t;
    return true;
}

// Accumulates a procedural mesh's positions/normals/texcoords/indices as
// growing arrays, then hands ownership of freshly malloc'd flat arrays to
// a GfxMesh (freed by UnloadMesh above) -- shared by every GenMesh* below
// rather than each hand-rolling its own array bookkeeping.
typedef struct FloatArray {
    float *items;
    size_t len, cap;
} FloatArray;

typedef struct MeshBuilder {
    FloatArray positions, normals, texcoords;
    struct {
        unsigned int *items;
        size_t len, cap;
    } indices;
} MeshBuilder;

static void mb_add_vertex(MeshBuilder *b, GfxVector3 p, GfxVector3 n, float u, float v) {
    array_push(&b->positions, p.x);
    array_push(&b->positions, p.y);
    array_push(&b->positions, p.z);
    array_push(&b->normals, n.x);
    array_push(&b->normals, n.y);
    array_push(&b->normals, n.z);
    array_push(&b->texcoords, u);
    array_push(&b->texcoords, v);
}

static void mb_add_triangle(MeshBuilder *b, int a, int c1, int c2) {
    array_push(&b->indices, (unsigned int)a);
    array_push(&b->indices, (unsigned int)c1);
    array_push(&b->indices, (unsigned int)c2);
}

static int mb_vertex_count(const MeshBuilder *b) { return (int)(b->positions.len / 3); }

static void *copy_out(const void *src, size_t n, size_t size) {
    void *p = xmalloc(xmul(n, size));
    if (n) memcpy(p, src, n * size);
    return p;
}

static GfxMesh mb_build(MeshBuilder *b) {
    GfxMesh m;
    memset(&m, 0, sizeof m);
    m.vertexCount = (int)(b->positions.len / 3);
    m.triangleCount = (int)(b->indices.len / 3);
    m.vertices = (float *)copy_out(b->positions.items, b->positions.len, sizeof(float));
    m.normals = (float *)copy_out(b->normals.items, b->normals.len, sizeof(float));
    m.texcoords = (float *)copy_out(b->texcoords.items, b->texcoords.len, sizeof(float));
    m.indices = (unsigned int *)copy_out(b->indices.items, b->indices.len, sizeof(unsigned int));
    array_free(&b->positions);
    array_free(&b->normals);
    array_free(&b->texcoords);
    array_free(&b->indices);
    return m;
}

enum {
    kShadowMapSize = 2048,
    kMaxSceneLights = 8,  // matches the shader's own MEP_MAX_LIGHTS
};

struct Native3DImpl {
    GfxNativeContext *ctx;

    GLuint flat_program;
    GLint flat_mvp_loc, flat_color_loc;
    GLuint mesh_program;
    GLint mesh_mvp_loc, mesh_tex_loc, mesh_color_loc;
    GLint mesh_model_loc, mesh_normal_matrix_loc;
    GLint mesh_normal_map_loc, mesh_roughness_map_loc, mesh_metallic_map_loc;
    GLint mesh_has_normal_map_loc, mesh_has_roughness_map_loc, mesh_has_metallic_map_loc;
    GLint mesh_roughness_loc, mesh_metallic_loc;
    GLint mesh_view_pos_loc;
    GLint mesh_unlit_loc;
    // Shadow-map pass (CHESS_REALISM_PLAN.md Phase 3).
    GLuint depth_program;
    GLint depth_mvp_loc;
    GLint mesh_light_space_matrix_loc, mesh_shadow_map_loc, mesh_has_shadow_map_loc;
    GLuint shadow_fbo;
    GLuint shadow_depth_tex;
    GLuint shadow_color_tex;  // throwaway color attachment, framebuffer completeness only
    GfxMatrix light_space_matrix;
    // Set by BeginShadowPass, consumed by every DrawMesh call until the
    // next BeginShadowPass -- mirrors unlit_mode's/the light buffers' own
    // per-frame-until-changed statefulness. false until the first
    // BeginShadowPass/EndShadowPass pair of the process completes, so a
    // DrawMesh call before any shadow pass ever ran (shouldn't happen
    // given where it's called from, but cheap to make safe) just skips
    // the shadow term instead of sampling a never-rendered-into texture.
    bool has_shadow_map;
    // Multi-light array uniforms (MULTILIGHT_ANIMATION_PLAN.md Part A) --
    // base locations only; GetUniformLocation on an array uniform's plain
    // name (no "[0]") resolves element 0, and the driver packs the rest
    // contiguously right after it, which is what lets Uniform{1i,1f,3f}v's
    // `count` parameter address the whole array from that one location.
    GLint mesh_light_count_loc;
    GLint mesh_light_type_loc, mesh_light_pos_or_dir_loc;
    GLint mesh_light_color_loc, mesh_light_intensity_loc, mesh_light_range_loc;
    // "Toggle Lighting" (SetUnlitMode): applies to every DrawMesh call
    // until toggled again, the same statefulness as GL's own wire-mode
    // polygon toggle -- unlike wire mode this isn't real GL state though
    // (there's no fixed-function "unlit" mode), so it's tracked here and
    // uploaded as a uniform each DrawMesh call instead.
    bool unlit_mode;

    GLuint flat_vao, flat_vbo;
    // Bound to uTex whenever a material has no albedo texture, AND to
    // uNormalMap/uRoughnessMap/uMetallicMap whenever a material has no
    // map for those slots -- the shader's uHasNormalMap/uHasRoughnessMap/
    // uHasMetallicMap flags always gate whether a sampled value from
    // those last three is ever actually used, so what's bound there when
    // "has" is false is irrelevant; reusing this one placeholder avoids
    // creating 3 more near-identical 1x1 textures.
    GLuint white_texture;

    GfxMatrix view;
    GfxMatrix proj;
    GfxVector3 camera_pos;
    struct {
        GfxMatrix *items;
        size_t len, cap;
    } matrix_stack;
    // Flattened, upload-ready light data -- baked once per frame by
    // SetSceneLights (mirrors unlit_mode's own per-frame-until-changed
    // statefulness) rather than re-flattened on every single DrawMesh
    // call, since a scene can have many more meshes than lights. Always
    // holds at least 1 light (SetSceneLights substitutes the legacy key
    // light when given none), so DrawMesh never needs its own empty-light
    // special case. Defaults to the legacy key light's own values (not
    // zero) so a DrawMesh call before the first SetSceneLights of a
    // session -- shouldn't happen given where SetSceneLights is called
    // from, but cheap to make impossible to get wrong -- still lights
    // correctly instead of rendering black.
    int light_count;
    int light_type_buf[kMaxSceneLights];
    float light_pos_or_dir_buf[kMaxSceneLights * 3];
    float light_color_buf[kMaxSceneLights * 3];
    float light_intensity_buf[kMaxSceneLights];
    float light_range_buf[kMaxSceneLights];
};

// The renderer's original (pre-Part-A) single hardcoded key light -- a
// "studio light from upper-front-right" convention, white, normalized --
// kept exactly as it was as the fallback for any scene with no lights of
// its own.
GfxSceneLight gfx_native3d_legacy_key_light(void) {
    GfxSceneLight light;
    light.type = GFX_LIGHT_TYPE_DIRECTIONAL;
    light.direction_or_position = gfx_vector3_normalize(v3(0.4f, 0.8f, 0.5f));
    light.color = v3(1.0f, 1.0f, 1.0f);
    light.intensity = 1.0f;
    light.range = 10.0f;
    return light;
}

static struct Native3DImpl *impl_of(GfxRenderer3DBackend *self) { return ((GfxNativeRenderer3D *)(void *)self)->impl; }

static GfxMatrix *stack_top(struct Native3DImpl *m) { return &m->matrix_stack.items[m->matrix_stack.len - 1]; }

static void ensure_init(struct Native3DImpl *m) {
    if (m->flat_program != 0) return;
    m->flat_program = gfxgl_build_program(kFlatVertexSrc, kFlatFragmentSrc);
    m->flat_mvp_loc = gfxglGetUniformLocation(m->flat_program, "uMvp");
    m->flat_color_loc = gfxglGetUniformLocation(m->flat_program, "uColor");
    m->mesh_program = gfxgl_build_program(kMeshVertexSrc, kMeshFragmentSrc);
    m->mesh_mvp_loc = gfxglGetUniformLocation(m->mesh_program, "uMvp");
    m->mesh_tex_loc = gfxglGetUniformLocation(m->mesh_program, "uTex");
    m->mesh_color_loc = gfxglGetUniformLocation(m->mesh_program, "uColor");
    m->mesh_model_loc = gfxglGetUniformLocation(m->mesh_program, "uModel");
    m->mesh_normal_matrix_loc = gfxglGetUniformLocation(m->mesh_program, "uNormalMatrix");
    m->mesh_normal_map_loc = gfxglGetUniformLocation(m->mesh_program, "uNormalMap");
    m->mesh_roughness_map_loc = gfxglGetUniformLocation(m->mesh_program, "uRoughnessMap");
    m->mesh_metallic_map_loc = gfxglGetUniformLocation(m->mesh_program, "uMetallicMap");
    m->mesh_has_normal_map_loc = gfxglGetUniformLocation(m->mesh_program, "uHasNormalMap");
    m->mesh_has_roughness_map_loc = gfxglGetUniformLocation(m->mesh_program, "uHasRoughnessMap");
    m->mesh_has_metallic_map_loc = gfxglGetUniformLocation(m->mesh_program, "uHasMetallicMap");
    m->mesh_roughness_loc = gfxglGetUniformLocation(m->mesh_program, "uRoughness");
    m->mesh_metallic_loc = gfxglGetUniformLocation(m->mesh_program, "uMetallic");
    m->mesh_light_count_loc = gfxglGetUniformLocation(m->mesh_program, "uLightCount");
    m->mesh_light_type_loc = gfxglGetUniformLocation(m->mesh_program, "uLightType");
    m->mesh_light_pos_or_dir_loc = gfxglGetUniformLocation(m->mesh_program, "uLightPosOrDir");
    m->mesh_light_color_loc = gfxglGetUniformLocation(m->mesh_program, "uLightColor");
    m->mesh_light_intensity_loc = gfxglGetUniformLocation(m->mesh_program, "uLightIntensity");
    m->mesh_light_range_loc = gfxglGetUniformLocation(m->mesh_program, "uLightRange");
    m->mesh_view_pos_loc = gfxglGetUniformLocation(m->mesh_program, "uViewPos");
    m->mesh_unlit_loc = gfxglGetUniformLocation(m->mesh_program, "uUnlit");
    m->mesh_light_space_matrix_loc = gfxglGetUniformLocation(m->mesh_program, "uLightSpaceMatrix");
    m->mesh_shadow_map_loc = gfxglGetUniformLocation(m->mesh_program, "uShadowMap");
    m->mesh_has_shadow_map_loc = gfxglGetUniformLocation(m->mesh_program, "uHasShadowMap");

    m->depth_program = gfxgl_build_program(kDepthVertexSrc, kDepthFragmentSrc);
    m->depth_mvp_loc = gfxglGetUniformLocation(m->depth_program, "uMvp");

    // Shadow-map FBO: a real depth *texture* (sampleable in the main
    // shader), unlike LoadRenderTexture's depth attachment (a
    // renderbuffer, write-only). Paired with a throwaway color
    // texture -- some drivers require a color attachment for
    // framebuffer completeness even when only depth is ever read.
    gfxglGenTextures(1, &m->shadow_depth_tex);
    gfxglBindTexture(GL_TEXTURE_2D, m->shadow_depth_tex);
    gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_DEPTH_COMPONENT24, kShadowMapSize, kShadowMapSize, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)GL_NEAREST);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)GL_NEAREST);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (GLint)GL_CLAMP_TO_EDGE);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (GLint)GL_CLAMP_TO_EDGE);

    gfxglGenTextures(1, &m->shadow_color_tex);
    gfxglBindTexture(GL_TEXTURE_2D, m->shadow_color_tex);
    gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_RGBA8, kShadowMapSize, kShadowMapSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)GL_NEAREST);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)GL_NEAREST);

    gfxglGenFramebuffers(1, &m->shadow_fbo);
    gfxglBindFramebuffer(GL_FRAMEBUFFER, m->shadow_fbo);
    gfxglFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m->shadow_color_tex, 0);
    gfxglFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m->shadow_depth_tex, 0);
    if (gfxglCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "gfx native: shadow FBO: incomplete framebuffer\n");
    }
    gfxglBindFramebuffer(GL_FRAMEBUFFER, 0);

    gfxglGenVertexArrays(1, &m->flat_vao);
    gfxglBindVertexArray(m->flat_vao);
    gfxglGenBuffers(1, &m->flat_vbo);
    gfxglBindBuffer(GL_ARRAY_BUFFER, m->flat_vbo);
    gfxglEnableVertexAttribArray(0);
    gfxglVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE_, sizeof(FlatVtx), NULL);

    const unsigned char white_pixels[4] = {255, 255, 255, 255};
    gfxglGenTextures(1, &m->white_texture);
    gfxglBindTexture(GL_TEXTURE_2D, m->white_texture);
    gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white_pixels);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)GL_NEAREST);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)GL_NEAREST);
}

// "Apply `local` first, then whatever's already been accumulated" --
// matches OpenGL's own glTranslatef/glMultMatrixf post-multiply
// semantics, so main.cpp's mechanically-ported rlTranslatef/
// rlMultMatrixf gizmo code (now gfx::TranslateMatrix/MultMatrix)
// composes the same way it did against raylib's real rlgl stack.
static void compose_into_top(struct Native3DImpl *m, GfxMatrix local) { *stack_top(m) = gfx_matrix_multiply(local, *stack_top(m)); }

static GfxMatrix current_mvp(struct Native3DImpl *m, GfxMatrix model) {
    const GfxMatrix mm = gfx_matrix_multiply(model, *stack_top(m));
    return gfx_matrix_multiply(mm, gfx_matrix_multiply(m->view, m->proj));
}

static void flush_flat(struct Native3DImpl *m, const GfxVec3Array *verts, GfxColor color, GLenum mode) {
    if (verts->len == 0) return;
    const GfxMatrix mvp = current_mvp(m, gfx_matrix_identity());
    gfxglUseProgram(m->flat_program);
    upload_matrix(m->flat_mvp_loc, &mvp);
    gfxglUniform4f(m->flat_color_loc, (float)color.r / 255.0f, (float)color.g / 255.0f, (float)color.b / 255.0f, (float)color.a / 255.0f);
    gfxglBindVertexArray(m->flat_vao);
    gfxglBindBuffer(GL_ARRAY_BUFFER, m->flat_vbo);
    gfxglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(FlatVtx) * (GLsizeiptr)verts->len, verts->items, GL_STREAM_DRAW);
    gfxglDrawArrays(mode, 0, (GLsizei)verts->len);
}

static void flush_flat_and_free(struct Native3DImpl *m, GfxVec3Array *verts, GfxColor color, GLenum mode) {
    flush_flat(m, verts, color, mode);
    array_free(verts);
}

static void n3_begin_mode_3d(GfxRenderer3DBackend *self, GfxCamera3D camera, int render_width, int render_height) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    ensure_init(m);
    int w = render_width, h = render_height;
    if (w <= 0 || h <= 0) gfx_native_context_framebuffer_size(m->ctx, &w, &h);
    const float aspect = h != 0 ? (float)w / (float)h : 1.0f;
    m->view = gfx_matrix_look_at(camera.position, camera.target, camera.up);
    m->proj = gfx_matrix_perspective(camera.fovy * GFX_DEG2RAD, aspect, 0.05f, 4000.0f);
    m->camera_pos = camera.position;
    gfxglEnable(GL_DEPTH_TEST);
}

static void n3_end_mode_3d(GfxRenderer3DBackend *self) {
    gfx_native_context_flush_2d(impl_of(self)->ctx);
    gfxglDisable(GL_DEPTH_TEST);
}

// Shadow-map pass (CHESS_REALISM_PLAN.md Phase 3): a self-contained
// depth-only pass that must run entirely (BeginShadowPass, every
// DrawMeshShadow, EndShadowPass) *before* the frame's normal
// BeginMode3D/DrawMesh sequence -- not nested inside it, since both
// write to their own framebuffer and the main pass's own BeginMode3D/
// BeginTextureMode calls always reset viewport+FBO state unconditionally
// right before drawing, so there's nothing to restore *into* other than
// "whatever the caller sets up next." `light_dir` points *from* the
// light *toward* the scene (i.e. the direction light travels, the
// opposite convention from `uLightPosOrDir`'s "surface toward light" --
// callers pass in whichever raw scene-light direction they have and this
// negates internally). `scene_min`/`scene_max` (world-space, from
// ComputeSceneWorldBounds) fit the orthographic frustum tightly to the
// actual scene instead of guessing a fixed size.
static void n3_begin_shadow_pass(GfxRenderer3DBackend *self, GfxVector3 light_dir, GfxVector3 scene_min, GfxVector3 scene_max) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    ensure_init(m);
    const GfxVector3 center = gfx_vector3_scale(gfx_vector3_add(scene_min, scene_max), 0.5f);
    float radius = 0.5f * gfx_vector3_length(gfx_vector3_subtract(scene_max, scene_min));
    radius = radius < 0.5f ? 0.5f : radius;  // degenerate/empty scene guard
    const GfxVector3 to_light = gfx_vector3_normalize(gfx_vector3_scale(light_dir, -1.0f));
    const GfxVector3 eye = gfx_vector3_add(center, gfx_vector3_scale(to_light, radius * 2.0f));
    const GfxVector3 up = fabsf(to_light.y) > 0.99f ? v3(0, 0, 1) : v3(0, 1, 0);
    const GfxMatrix light_view = gfx_matrix_look_at(eye, center, up);
    const GfxMatrix light_proj = gfx_matrix_ortho(-radius, radius, -radius, radius, 0.05f, radius * 4.0f);
    m->light_space_matrix = gfx_matrix_multiply(light_view, light_proj);

    gfxglBindFramebuffer(GL_FRAMEBUFFER, m->shadow_fbo);
    gfxglViewport(0, 0, kShadowMapSize, kShadowMapSize);
    gfxglClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
    gfxglEnable(GL_DEPTH_TEST);
    gfxglUseProgram(m->depth_program);
}

static void n3_draw_mesh_shadow(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMatrix transform) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    if (mesh.vaoId == 0) return;
    const GfxMatrix mvp = gfx_matrix_multiply(transform, m->light_space_matrix);
    upload_matrix(m->depth_mvp_loc, &mvp);
    gfxglBindVertexArray((GLuint)mesh.vaoId);
    if (mesh.indices != NULL) {
        gfxglDrawElements(GL_TRIANGLES, mesh.triangleCount * 3, GL_UNSIGNED_INT, NULL);
    } else {
        gfxglDrawArrays(GL_TRIANGLES, 0, mesh.vertexCount);
    }
}

static void n3_end_shadow_pass(GfxRenderer3DBackend *self) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    m->has_shadow_map = true;
    gfxglDisable(GL_DEPTH_TEST);
    gfxglBindFramebuffer(GL_FRAMEBUFFER, 0);
    int w = 0, h = 0;
    gfx_native_context_framebuffer_size(m->ctx, &w, &h);
    gfxglViewport(0, 0, w, h);
}

void gfx_native3d_grid_lines(GfxVec3Array *verts, int slices, float spacing) {
    const float half = (float)slices * spacing * 0.5f;
    for (int i = 0; i <= slices; i++) {
        const float pos = -half + (float)i * spacing;
        array_push(verts, v3(pos, 0, -half));
        array_push(verts, v3(pos, 0, half));
        array_push(verts, v3(-half, 0, pos));
        array_push(verts, v3(half, 0, pos));
    }
}

static void n3_draw_grid(GfxRenderer3DBackend *self, int slices, float spacing) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_grid_lines(&verts, slices, spacing);
    const GfxColor grey = {130, 130, 130, 255};
    flush_flat_and_free(m, &verts, grey, GL_LINES);
}

static void n3_draw_line_3d(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, GfxColor color) {
    GfxVec3Array verts = {NULL, 0, 0};
    array_push(&verts, start);
    array_push(&verts, end);
    flush_flat_and_free(impl_of(self), &verts, color, GL_LINES);
}

static void n3_draw_cube(GfxRenderer3DBackend *self, GfxVector3 position, float width, float height, float length, GfxColor color) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_append_cube_tris(&verts, position, width * 0.5f, height * 0.5f, length * 0.5f);
    flush_flat_and_free(m, &verts, color, GL_TRIANGLES);
}

static void n3_draw_sphere(GfxRenderer3DBackend *self, GfxVector3 center, float radius, GfxColor color) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_append_sphere_tris(&verts, center, radius);
    flush_flat_and_free(m, &verts, color, GL_TRIANGLES);
}

static void n3_draw_cylinder_ex(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, float start_radius, float end_radius,
                                int sides, GfxColor color) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_append_cylinder_tris(&verts, start, end, start_radius, end_radius, sides);
    flush_flat_and_free(m, &verts, color, GL_TRIANGLES);
}

void gfx_native3d_box_lines(GfxVec3Array *verts, GfxBoundingBox box) {
    const GfxVector3 p[8] = {
        {box.min.x, box.min.y, box.min.z}, {box.max.x, box.min.y, box.min.z}, {box.max.x, box.max.y, box.min.z},
        {box.min.x, box.max.y, box.min.z}, {box.min.x, box.min.y, box.max.z}, {box.max.x, box.min.y, box.max.z},
        {box.max.x, box.max.y, box.max.z}, {box.min.x, box.max.y, box.max.z},
    };
    const int edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (int e = 0; e < 12; e++) {
        array_push(verts, p[edges[e][0]]);
        array_push(verts, p[edges[e][1]]);
    }
}

static void n3_draw_bounding_box(GfxRenderer3DBackend *self, GfxBoundingBox box, GfxColor color) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_box_lines(&verts, box);
    flush_flat_and_free(m, &verts, color, GL_LINES);
}

static GfxRay n3_get_screen_to_world_ray_ex(GfxRenderer3DBackend *self, GfxVector2 position, GfxCamera3D camera, int width, int height) {
    (void)self;
    const GfxVector3 forward = gfx_vector3_normalize(gfx_vector3_subtract(camera.target, camera.position));
    const GfxVector3 right = gfx_vector3_normalize(gfx_vector3_cross_product(forward, camera.up));
    const GfxVector3 up = gfx_vector3_cross_product(right, forward);
    const float top = tanf(camera.fovy * 0.5f * GFX_DEG2RAD);
    const float aspect = height != 0 ? (float)width / (float)height : 1.0f;
    const float right_extent = top * aspect;
    const float ndc_x = (2.0f * position.x / (float)width - 1.0f) * right_extent;
    const float ndc_y = (1.0f - 2.0f * position.y / (float)height) * top;
    const GfxVector3 dir = gfx_vector3_normalize(gfx_vector3_add(gfx_vector3_add(forward, gfx_vector3_scale(right, ndc_x)), gfx_vector3_scale(up, ndc_y)));
    const GfxRay ray = {camera.position, dir};
    return ray;
}

static GfxVector2 n3_get_world_to_screen_ex(GfxRenderer3DBackend *self, GfxVector3 position, GfxCamera3D camera, int width, int height) {
    (void)self;
    const GfxVector3 forward = gfx_vector3_normalize(gfx_vector3_subtract(camera.target, camera.position));
    const GfxVector3 right = gfx_vector3_normalize(gfx_vector3_cross_product(forward, camera.up));
    const GfxVector3 up = gfx_vector3_cross_product(right, forward);
    const GfxVector3 rel = gfx_vector3_subtract(position, camera.position);
    const float dist = gfx_vector3_dot_product(rel, forward);
    if (dist <= 1e-5f) {
        const GfxVector2 behind = {-1.0f, -1.0f};  // behind the camera
        return behind;
    }
    const float view_x = gfx_vector3_dot_product(rel, right);
    const float view_y = gfx_vector3_dot_product(rel, up);
    const float top = tanf(camera.fovy * 0.5f * GFX_DEG2RAD);
    const float aspect = height != 0 ? (float)width / (float)height : 1.0f;
    const float ndc_x = view_x / (dist * top * aspect);
    const float ndc_y = view_y / (dist * top);
    const GfxVector2 out = {(ndc_x * 0.5f + 0.5f) * (float)width, (1.0f - (ndc_y * 0.5f + 0.5f)) * (float)height};
    return out;
}

// True if `name` ends with `suffix`, case-insensitively -- file extension
// matching for LoadModel's format dispatch below.
static bool ends_with_ci(const char *name, const char *suffix) {
    const size_t n = strlen(name), len = strlen(suffix);
    if (n < len) return false;
    for (size_t i = 0; i < len; i++) {
        if (tolower((unsigned char)name[n - len + i]) != suffix[i]) return false;
    }
    return true;
}

static GfxModel n3_load_model(GfxRenderer3DBackend *self, const char *file_name) {
    (void)self;
    // Each format's parser lives in its own file
    // (backend_native_model_<format>.c, see gfx/model_loaders.h).
    if (ends_with_ci(file_name, ".obj")) return gfx_load_obj_model(file_name);
    if (ends_with_ci(file_name, ".iqm")) return gfx_load_iqm_model(file_name);
    if (ends_with_ci(file_name, ".vox")) return gfx_load_vox_model(file_name);
    if (ends_with_ci(file_name, ".m3d")) return gfx_load_m3d_model(file_name);
    if (ends_with_ci(file_name, ".gltf") || ends_with_ci(file_name, ".glb")) return gfx_load_gltf_model(file_name);
    fprintf(stderr, "gfx native: LoadModel: unsupported or not-yet-implemented format for '%s'\n", file_name);
    GfxModel none;
    memset(&none, 0, sizeof none);
    return none;
}

static void n3_unload_model(GfxRenderer3DBackend *self, GfxModel model) {
    gfx_native_context_flush_2d(impl_of(self)->ctx);
    // model3d_doc.cpp reads .meshes and, per-material, .maps[ALBEDO]
    // (color and, if present, a GPU texture it reads back via
    // LoadImageFromTexture) from an import, then discards the Model -- so
    // this frees the CPU-side mesh arrays LoadModel's format parsers
    // allocated (none of these meshes have been through UploadMesh, no
    // GPU mesh resources to release at this point) and, unlike raylib's
    // own UnloadModel (which deliberately leaks a model's material
    // textures -- see its own comment on shared-texture ownership), does
    // unload each material's texture too: every texture here was
    // freshly uploaded by this same LoadModel call, never shared, so
    // there's no aliasing risk in owning its cleanup.
    for (int i = 0; i < model.meshCount; i++) {
        free(model.meshes[i].vertices);
        free(model.meshes[i].texcoords);
        free(model.meshes[i].normals);
        free(model.meshes[i].colors);
        free(model.meshes[i].indices);
    }
    free(model.meshes);
    for (int i = 0; i < model.materialCount; i++) {
        if (model.materials[i].maps == NULL) continue;
        const GfxTexture2D tex = model.materials[i].maps[GFX_MATERIAL_MAP_ALBEDO].texture;
        if (tex.id != 0) gfx_unload_texture(tex);
        free(model.materials[i].maps);
    }
    free(model.materials);
    free(model.meshMaterial);
}

static void n3_unload_mesh(GfxRenderer3DBackend *self, GfxMesh mesh) {
    gfx_native_context_flush_2d(impl_of(self)->ctx);
    if (mesh.vaoId != 0) {
        const GLuint vao = (GLuint)mesh.vaoId;
        gfxglDeleteVertexArrays(1, &vao);
    }
    if (mesh.vboId != NULL) {
        gfxglDeleteBuffers(6, mesh.vboId);
        free(mesh.vboId);
    }
    // CPU-side arrays: owned by whichever GenMesh*/import call produced
    // this Mesh (see mb_build below for the procedural-gen side) -- freed
    // here same as raylib's own UnloadMesh does, since GetRayCollisionMesh
    // needs them to stay valid (readable) for the Mesh's whole lifetime,
    // not just until UploadMesh runs. tangents: most meshes never set this
    // (UploadMesh computes a fallback that's never written back to *mesh,
    // only uploaded), so this is usually a no-op free(NULL) -- harmless,
    // and correct for the callers that do set it.
    free(mesh.vertices);
    free(mesh.texcoords);
    free(mesh.normals);
    free(mesh.tangents);
    free(mesh.colors);
    free(mesh.indices);
}

// Per-vertex normal/tangent, accumulated (area-weighted, via the
// unnormalized cross product) across every triangle that references each
// vertex then normalized -- the same "accumulate then normalize"
// convention as MeshData::RecalculateNormals (model3d_doc.h), just
// operating on a GPU-upload-shaped GfxMesh (flat arrays, optionally
// indexed) instead of a MeshData. Used by UploadMesh below as a defensive
// fallback for any caller that didn't already populate normals/tangents
// itself -- BuildModel3DGpuMesh (main.cpp) already does for the main
// document-editing path, so this mostly covers direct GfxMesh builders
// (import parsers, smoke-test mains) that don't. Tangents need real UVs
// to mean anything; a texcoord-less mesh gets an arbitrary-but-consistent
// {1,0,0} fallback (irrelevant in practice -- nothing binds a normal map
// to a mesh with no UVs to sample it through). The outputs are
// malloc'd, vertexCount*3 floats each.
static void compute_fallback_normals_and_tangents(const GfxMesh *mesh, bool need_normals, bool need_tangents, float **out_normals,
                                                  float **out_tangents) {
    const int vcount = mesh->vertexCount;
    const size_t nv = (size_t)(vcount > 0 ? vcount : 0);
    GfxVector3 *normal_accum = need_normals ? (GfxVector3 *)xcalloc(nv, sizeof(GfxVector3)) : NULL;
    GfxVector3 *tangent_accum = need_tangents ? (GfxVector3 *)xcalloc(nv, sizeof(GfxVector3)) : NULL;
    // The cast is explicit now that GfxMesh::indices is 32-bit unsigned
    // (Part 0.4): it used to be a silent widening from unsigned short.
    // int stays the local index type because GfxMesh::vertexCount is
    // itself an int, so the whole interface is bounded there anyway --
    // and a mesh large enough to overflow it would exhaust memory long
    // before the index type became the constraint.
#define IDX(t, k) (mesh->indices != NULL ? (int)mesh->indices[(t) * 3 + (k)] : (t) * 3 + (k))
#define POS(i) v3(mesh->vertices[(i) * 3], mesh->vertices[(i) * 3 + 1], mesh->vertices[(i) * 3 + 2])
    for (int t = 0; t < mesh->triangleCount; t++) {
        const int i0 = IDX(t, 0), i1 = IDX(t, 1), i2 = IDX(t, 2);
        const GfxVector3 p0 = POS(i0), p1 = POS(i1), p2 = POS(i2);
        const GfxVector3 e1 = gfx_vector3_subtract(p1, p0), e2 = gfx_vector3_subtract(p2, p0);
        if (need_normals) {
            const GfxVector3 n = gfx_vector3_cross_product(e1, e2);
            normal_accum[i0] = gfx_vector3_add(normal_accum[i0], n);
            normal_accum[i1] = gfx_vector3_add(normal_accum[i1], n);
            normal_accum[i2] = gfx_vector3_add(normal_accum[i2], n);
        }
        if (need_tangents && mesh->texcoords != NULL) {
            const float u0 = mesh->texcoords[i0 * 2], tv0 = mesh->texcoords[i0 * 2 + 1];
            const float u1 = mesh->texcoords[i1 * 2], tv1 = mesh->texcoords[i1 * 2 + 1];
            const float u2 = mesh->texcoords[i2 * 2], tv2 = mesh->texcoords[i2 * 2 + 1];
            const float du1 = u1 - u0, dv1 = tv1 - tv0, du2 = u2 - u0, dv2 = tv2 - tv0;
            const float det = du1 * dv2 - du2 * dv1;
            if (fabsf(det) > 1e-8f) {
                const float r = 1.0f / det;
                const GfxVector3 tangent = gfx_vector3_scale(gfx_vector3_subtract(gfx_vector3_scale(e1, dv2), gfx_vector3_scale(e2, dv1)), r);
                tangent_accum[i0] = gfx_vector3_add(tangent_accum[i0], tangent);
                tangent_accum[i1] = gfx_vector3_add(tangent_accum[i1], tangent);
                tangent_accum[i2] = gfx_vector3_add(tangent_accum[i2], tangent);
            }
        }
    }
#undef IDX
#undef POS
    if (need_normals) {
        float *out = (float *)xmalloc(xmul(nv * 3, sizeof(float)));
        for (int i = 0; i < vcount; i++) {
            const GfxVector3 n = normal_accum[i];
            const GfxVector3 result = gfx_vector3_dot_product(n, n) > 1e-12f ? gfx_vector3_normalize(n) : v3(0, 1, 0);
            out[(size_t)i * 3 + 0] = result.x;
            out[(size_t)i * 3 + 1] = result.y;
            out[(size_t)i * 3 + 2] = result.z;
        }
        *out_normals = out;
    }
    if (need_tangents) {
        float *out = (float *)xmalloc(xmul(nv * 3, sizeof(float)));
        for (int i = 0; i < vcount; i++) {
            const GfxVector3 t = tangent_accum[i];
            const GfxVector3 result = gfx_vector3_dot_product(t, t) > 1e-12f ? gfx_vector3_normalize(t) : v3(1, 0, 0);
            out[(size_t)i * 3 + 0] = result.x;
            out[(size_t)i * 3 + 1] = result.y;
            out[(size_t)i * 3 + 2] = result.z;
        }
        *out_tangents = out;
    }
    free(normal_accum);
    free(tangent_accum);
}

float *gfx_native3d_fallback_normals(const GfxMesh *mesh) {
    float *normals = NULL;
    compute_fallback_normals_and_tangents(mesh, true, false, &normals, NULL);
    return normals;
}

static void n3_upload_mesh(GfxRenderer3DBackend *self, GfxMesh *mesh, bool dynamic) {
    gfx_native_context_flush_2d(impl_of(self)->ctx);
    const GLenum usage = dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
    GLuint vao = 0;
    gfxglGenVertexArrays(1, &vao);
    gfxglBindVertexArray(vao);

    unsigned int *vbos = (unsigned int *)xcalloc(6, sizeof(unsigned int));
    gfxglGenBuffers(6, vbos);

    gfxglBindBuffer(GL_ARRAY_BUFFER, vbos[0]);
    gfxglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(float) * 3 * mesh->vertexCount, mesh->vertices, usage);
    gfxglEnableVertexAttribArray(0);
    gfxglVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE_, 0, NULL);

    const size_t nv = (size_t)(mesh->vertexCount > 0 ? mesh->vertexCount : 0);
    float *zeros_uv = NULL;
    const float *texcoords = mesh->texcoords;
    if (texcoords == NULL) {
        zeros_uv = (float *)xcalloc(nv * 2, sizeof(float));
        texcoords = zeros_uv;
    }
    gfxglBindBuffer(GL_ARRAY_BUFFER, vbos[1]);
    gfxglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(float) * 2 * mesh->vertexCount, texcoords, usage);
    gfxglEnableVertexAttribArray(1);
    gfxglVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE_, 0, NULL);

    // aVertColor (see kMeshVertexSrc's own comment): defaults to opaque
    // white when mesh->colors is null, so every mesh (not just VOX
    // imports, the only importer that sets real per-vertex colors today)
    // multiplies by a meaningful value.
    unsigned char *white_colors = NULL;
    const unsigned char *colors = mesh->colors;
    if (colors == NULL) {
        white_colors = (unsigned char *)xmalloc(nv * 4);
        if (nv) memset(white_colors, 255, nv * 4);
        colors = white_colors;
    }
    gfxglBindBuffer(GL_ARRAY_BUFFER, vbos[2]);
    gfxglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)4 * mesh->vertexCount, colors, usage);
    gfxglEnableVertexAttribArray(2);
    gfxglVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE_, 0, NULL);

    if (mesh->indices != NULL) {
        gfxglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, vbos[3]);
        // 32-bit indices (plans/CAD_FEM_PLAN.md Part 0.4, and see
        // GfxMesh::indices' own note on why the 16-bit cap had to go).
        // GL_UNSIGNED_INT is core in desktop GL and in WebGL2 -- only
        // WebGL1 needed OES_element_index_uint for it -- so both of this
        // backend's targets support it unconditionally.
        gfxglBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)sizeof(unsigned int) * 3 * mesh->triangleCount, mesh->indices, usage);
    }

    // aNormal/aTangent (locations 3/4, CHESS_SET_BENCHMARK_PLAN.md Phase 1):
    // computed once here if the caller didn't already provide them, so
    // every UploadMesh caller gets sane lighting/normal-mapping inputs
    // without each having to compute its own fallback (see
    // compute_fallback_normals_and_tangents' own comment).
    const bool need_normals = mesh->normals == NULL;
    const bool need_tangents = mesh->tangents == NULL;
    float *fallback_normals = NULL, *fallback_tangents = NULL;
    if (need_normals || need_tangents) {
        compute_fallback_normals_and_tangents(mesh, need_normals, need_tangents, &fallback_normals, &fallback_tangents);
    }
    const float *normals = need_normals ? fallback_normals : mesh->normals;
    gfxglBindBuffer(GL_ARRAY_BUFFER, vbos[4]);
    gfxglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(float) * 3 * mesh->vertexCount, normals, usage);
    gfxglEnableVertexAttribArray(3);
    gfxglVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE_, 0, NULL);

    const float *tangents = need_tangents ? fallback_tangents : mesh->tangents;
    gfxglBindBuffer(GL_ARRAY_BUFFER, vbos[5]);
    gfxglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(float) * 3 * mesh->vertexCount, tangents, usage);
    gfxglEnableVertexAttribArray(4);
    gfxglVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE_, 0, NULL);

    free(zeros_uv);
    free(white_colors);
    free(fallback_normals);
    free(fallback_tangents);
    mesh->vaoId = vao;
    mesh->vboId = vbos;
}

static void n3_draw_mesh(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMaterial material, GfxMatrix transform) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    if (mesh.vaoId == 0) return;
    // The composed model matrix (transform * whatever PushMatrix/
    // MultMatrix accumulated on the stack) -- current_mvp computes this
    // same product internally for the MVP, but Phase 1's lighting needs
    // the model matrix (and its normal matrix) on its own too, not just
    // folded into one combined MVP.
    const GfxMatrix model = gfx_matrix_multiply(transform, *stack_top(m));
    const GfxMatrix mvp = gfx_matrix_multiply(model, gfx_matrix_multiply(m->view, m->proj));
    gfxglUseProgram(m->mesh_program);
    upload_matrix(m->mesh_mvp_loc, &mvp);
    upload_matrix(m->mesh_model_loc, &model);
    upload_normal_matrix(m->mesh_normal_matrix_loc, model);
    gfxglUniform1i(m->mesh_light_count_loc, m->light_count);
    gfxglUniform1iv(m->mesh_light_type_loc, m->light_count, m->light_type_buf);
    gfxglUniform3fv(m->mesh_light_pos_or_dir_loc, m->light_count, m->light_pos_or_dir_buf);
    gfxglUniform3fv(m->mesh_light_color_loc, m->light_count, m->light_color_buf);
    gfxglUniform1fv(m->mesh_light_intensity_loc, m->light_count, m->light_intensity_buf);
    gfxglUniform1fv(m->mesh_light_range_loc, m->light_count, m->light_range_buf);
    gfxglUniform3f(m->mesh_view_pos_loc, m->camera_pos.x, m->camera_pos.y, m->camera_pos.z);
    gfxglUniform1i(m->mesh_unlit_loc, m->unlit_mode ? 1 : 0);
    upload_matrix(m->mesh_light_space_matrix_loc, &m->light_space_matrix);
    gfxglUniform1i(m->mesh_has_shadow_map_loc, m->has_shadow_map ? 1 : 0);

    GfxColor tint = GFX_WHITE_INIT;
    GLuint tex_id = m->white_texture;
    GLuint normal_tex_id = m->white_texture, roughness_tex_id = m->white_texture, metallic_tex_id = m->white_texture;
    bool has_normal_map = false, has_roughness_map = false, has_metallic_map = false;
    float roughness = 0.5f, metallic = 0.0f;
    if (material.maps != NULL) {
        tint = material.maps[GFX_MATERIAL_MAP_ALBEDO].color;
        if (material.maps[GFX_MATERIAL_MAP_ALBEDO].texture.id != 0) tex_id = material.maps[GFX_MATERIAL_MAP_ALBEDO].texture.id;
        if (material.maps[GFX_MATERIAL_MAP_NORMAL].texture.id != 0) {
            normal_tex_id = material.maps[GFX_MATERIAL_MAP_NORMAL].texture.id;
            has_normal_map = true;
        }
        if (material.maps[GFX_MATERIAL_MAP_ROUGHNESS].texture.id != 0) {
            roughness_tex_id = material.maps[GFX_MATERIAL_MAP_ROUGHNESS].texture.id;
            has_roughness_map = true;
        }
        roughness = material.maps[GFX_MATERIAL_MAP_ROUGHNESS].value;
        if (material.maps[GFX_MATERIAL_MAP_METALNESS].texture.id != 0) {
            metallic_tex_id = material.maps[GFX_MATERIAL_MAP_METALNESS].texture.id;
            has_metallic_map = true;
        }
        metallic = material.maps[GFX_MATERIAL_MAP_METALNESS].value;
    }
    gfxglUniform4f(m->mesh_color_loc, (float)tint.r / 255.0f, (float)tint.g / 255.0f, (float)tint.b / 255.0f, (float)tint.a / 255.0f);
    gfxglUniform1i(m->mesh_has_normal_map_loc, has_normal_map ? 1 : 0);
    gfxglUniform1i(m->mesh_has_roughness_map_loc, has_roughness_map ? 1 : 0);
    gfxglUniform1i(m->mesh_has_metallic_map_loc, has_metallic_map ? 1 : 0);
    gfxglUniform1f(m->mesh_roughness_loc, roughness);
    gfxglUniform1f(m->mesh_metallic_loc, metallic);

    gfxglActiveTexture(GL_TEXTURE0);
    gfxglBindTexture(GL_TEXTURE_2D, tex_id);
    gfxglUniform1i(m->mesh_tex_loc, 0);
    gfxglActiveTexture(GL_TEXTURE0 + 1);
    gfxglBindTexture(GL_TEXTURE_2D, normal_tex_id);
    gfxglUniform1i(m->mesh_normal_map_loc, 1);
    gfxglActiveTexture(GL_TEXTURE0 + 2);
    gfxglBindTexture(GL_TEXTURE_2D, roughness_tex_id);
    gfxglUniform1i(m->mesh_roughness_map_loc, 2);
    gfxglActiveTexture(GL_TEXTURE0 + 3);
    gfxglBindTexture(GL_TEXTURE_2D, metallic_tex_id);
    gfxglUniform1i(m->mesh_metallic_map_loc, 3);
    gfxglActiveTexture(GL_TEXTURE0 + 4);
    gfxglBindTexture(GL_TEXTURE_2D, m->shadow_depth_tex);
    gfxglUniform1i(m->mesh_shadow_map_loc, 4);

    gfxglBindVertexArray((GLuint)mesh.vaoId);
    if (mesh.indices != NULL) {
        gfxglDrawElements(GL_TRIANGLES, mesh.triangleCount * 3, GL_UNSIGNED_INT, NULL);
    } else {
        gfxglDrawArrays(GL_TRIANGLES, 0, mesh.vertexCount);
    }
}

static GfxMaterial n3_load_material_default(GfxRenderer3DBackend *self) {
    (void)self;
    GfxMaterialMap *maps = gfx_material_maps_new(GFX_MAX_MATERIAL_MAPS);
    const GfxColor white = GFX_WHITE_INIT;
    maps[GFX_MATERIAL_MAP_ALBEDO].color = white;
    // A plausible semi-matte default (mix(128,4,roughness) shininess, see
    // kMeshFragmentSrc) rather than GfxMaterialMap::value's own 0.0f
    // default, which would read as mirror-smooth -- callers that draw
    // straight from this default (the gfx-native/model smoke tests;
    // model3d_doc.cpp's own SetModel3DObjectMaterial overwrites this
    // per-object every frame regardless) get a reasonable look without
    // having to opt in.
    maps[GFX_MATERIAL_MAP_ROUGHNESS].value = 0.5f;
    GfxMaterial mat;
    memset(&mat, 0, sizeof mat);
    mat.maps = maps;
    return mat;
}

static GfxVector3 scale_by_half(GfxVector3 v, GfxVector3 half) { return v3(v.x * half.x, v.y * half.y, v.z * half.z); }

static GfxMesh n3_gen_mesh_cube(GfxRenderer3DBackend *self, float width, float height, float length) {
    (void)self;
    MeshBuilder b;
    memset(&b, 0, sizeof b);
    const float hw = width * 0.5f, hh = height * 0.5f, hl = length * 0.5f;
    typedef struct Face {
        GfxVector3 normal, u_dir, v_dir;
    } Face;
    const Face faces[6] = {
        {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},    // front (+Z)
        {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}},  // back (-Z)
        {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},   // right (+X)
        {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},   // left (-X)
        {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},   // top (+Y)
        {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},   // bottom (-Y)
    };
    const GfxVector3 half = {hw, hh, hl};
    for (int fi = 0; fi < 6; fi++) {
        const Face *f = &faces[fi];
        const GfxVector3 center = scale_by_half(f->normal, half);
        const GfxVector3 u = scale_by_half(f->u_dir, half);
        const GfxVector3 v = scale_by_half(f->v_dir, half);
        const int base = mb_vertex_count(&b);
        mb_add_vertex(&b, gfx_vector3_subtract(gfx_vector3_subtract(center, u), v), f->normal, 0, 0);
        mb_add_vertex(&b, gfx_vector3_subtract(gfx_vector3_add(center, u), v), f->normal, 1, 0);
        mb_add_vertex(&b, gfx_vector3_add(gfx_vector3_add(center, u), v), f->normal, 1, 1);
        mb_add_vertex(&b, gfx_vector3_add(gfx_vector3_subtract(center, u), v), f->normal, 0, 1);
        mb_add_triangle(&b, base, base + 1, base + 2);
        mb_add_triangle(&b, base, base + 2, base + 3);
    }
    return mb_build(&b);
}

static GfxMesh n3_gen_mesh_sphere(GfxRenderer3DBackend *self, float radius, int rings, int slices) {
    (void)self;
    rings = max_i(rings, 2);
    slices = max_i(slices, 3);
    MeshBuilder b;
    memset(&b, 0, sizeof b);
    for (int r = 0; r <= rings; r++) {
        const float lat = GFX_PI * (-0.5f + (float)r / (float)rings);
        for (int s = 0; s <= slices; s++) {
            const float lon = 2.0f * GFX_PI * (float)s / (float)slices;
            const GfxVector3 n = v3(cosf(lat) * cosf(lon), sinf(lat), cosf(lat) * sinf(lon));
            const float u = (float)s / (float)slices;
            const float v = (float)r / (float)rings;
            mb_add_vertex(&b, gfx_vector3_scale(n, radius), n, u, v);
        }
    }
    const int stride = slices + 1;
    for (int r = 0; r < rings; r++) {
        for (int s = 0; s < slices; s++) {
            const int i0 = r * stride + s, i1 = i0 + 1, i2 = i0 + stride, i3 = i2 + 1;
            mb_add_triangle(&b, i0, i2, i1);
            mb_add_triangle(&b, i1, i2, i3);
        }
    }
    return mb_build(&b);
}

static void add_cap(MeshBuilder *b, float radius, int slices, float y, GfxVector3 normal, bool flip) {
    const int center = mb_vertex_count(b);
    mb_add_vertex(b, v3(0, y, 0), normal, 0.5f, 0.5f);
    const int start = center + 1;
    for (int s = 0; s <= slices; s++) {
        const float ang = 2.0f * GFX_PI * (float)s / (float)slices;
        mb_add_vertex(b, v3(cosf(ang) * radius, y, sinf(ang) * radius), normal, cosf(ang) * 0.5f + 0.5f, sinf(ang) * 0.5f + 0.5f);
    }
    for (int s = 0; s < slices; s++) {
        if (flip) mb_add_triangle(b, center, start + s, start + s + 1);
        else mb_add_triangle(b, center, start + s + 1, start + s);
    }
}

static GfxMesh n3_gen_mesh_cylinder(GfxRenderer3DBackend *self, float radius, float height, int slices) {
    (void)self;
    slices = max_i(slices, 3);
    MeshBuilder b;
    memset(&b, 0, sizeof b);
    for (int s = 0; s <= slices; s++) {
        const float ang = 2.0f * GFX_PI * (float)s / (float)slices;
        const GfxVector3 n = v3(cosf(ang), 0, sinf(ang));
        const float u = (float)s / (float)slices;
        mb_add_vertex(&b, v3(n.x * radius, 0, n.z * radius), n, u, 1);
        mb_add_vertex(&b, v3(n.x * radius, height, n.z * radius), n, u, 0);
    }
    for (int s = 0; s < slices; s++) {
        const int i0 = s * 2, i1 = i0 + 1, i2 = i0 + 2, i3 = i0 + 3;
        mb_add_triangle(&b, i0, i2, i1);
        mb_add_triangle(&b, i1, i2, i3);
    }
    add_cap(&b, radius, slices, 0, v3(0, -1, 0), false);
    add_cap(&b, radius, slices, height, v3(0, 1, 0), true);
    return mb_build(&b);
}

static GfxMesh n3_gen_mesh_cone(GfxRenderer3DBackend *self, float radius, float height, int slices) {
    (void)self;
    slices = max_i(slices, 3);
    MeshBuilder b;
    memset(&b, 0, sizeof b);
    for (int s = 0; s < slices; s++) {
        const float ang0 = 2.0f * GFX_PI * (float)s / (float)slices;
        const float ang1 = 2.0f * GFX_PI * (float)(s + 1) / (float)slices;
        const GfxVector3 p0 = v3(cosf(ang0) * radius, 0, sinf(ang0) * radius);
        const GfxVector3 p1 = v3(cosf(ang1) * radius, 0, sinf(ang1) * radius);
        const GfxVector3 apex = v3(0, height, 0);
        const GfxVector3 normal = gfx_vector3_normalize(gfx_vector3_cross_product(gfx_vector3_subtract(p1, p0), gfx_vector3_subtract(apex, p0)));
        const int base = mb_vertex_count(&b);
        mb_add_vertex(&b, p0, normal, (float)s / (float)slices, 1);
        mb_add_vertex(&b, p1, normal, (float)(s + 1) / (float)slices, 1);
        mb_add_vertex(&b, apex, normal, ((float)s + 0.5f) / (float)slices, 0);
        mb_add_triangle(&b, base, base + 1, base + 2);
    }
    const int center = mb_vertex_count(&b);
    mb_add_vertex(&b, v3(0, 0, 0), v3(0, -1, 0), 0.5f, 0.5f);
    const int start = center + 1;
    for (int s = 0; s <= slices; s++) {
        const float ang = 2.0f * GFX_PI * (float)s / (float)slices;
        mb_add_vertex(&b, v3(cosf(ang) * radius, 0, sinf(ang) * radius), v3(0, -1, 0), cosf(ang) * 0.5f + 0.5f, sinf(ang) * 0.5f + 0.5f);
    }
    for (int s = 0; s < slices; s++) mb_add_triangle(&b, center, start + s + 1, start + s);
    return mb_build(&b);
}

static GfxMesh n3_gen_mesh_plane(GfxRenderer3DBackend *self, float width, float length, int res_x, int res_z) {
    (void)self;
    res_x = max_i(res_x, 1);
    res_z = max_i(res_z, 1);
    MeshBuilder b;
    memset(&b, 0, sizeof b);
    for (int z = 0; z <= res_z; z++) {
        for (int x = 0; x <= res_x; x++) {
            const float px = ((float)x / (float)res_x - 0.5f) * width;
            const float pz = ((float)z / (float)res_z - 0.5f) * length;
            const float u = (float)x / (float)res_x;
            const float v = (float)z / (float)res_z;
            mb_add_vertex(&b, v3(px, 0, pz), v3(0, 1, 0), u, v);
        }
    }
    for (int z = 0; z < res_z; z++) {
        for (int x = 0; x < res_x; x++) {
            const int i0 = z * (res_x + 1) + x, i1 = i0 + 1, i2 = i0 + res_x + 1, i3 = i2 + 1;
            mb_add_triangle(&b, i0, i2, i1);
            mb_add_triangle(&b, i1, i2, i3);
        }
    }
    return mb_build(&b);
}

static GfxMesh n3_gen_mesh_torus(GfxRenderer3DBackend *self, float radius, float size, int rad_seg, int sides) {
    (void)self;
    rad_seg = max_i(rad_seg, 3);
    sides = max_i(sides, 3);
    MeshBuilder b;
    memset(&b, 0, sizeof b);
    for (int i = 0; i <= rad_seg; i++) {
        const float u = 2.0f * GFX_PI * (float)i / (float)rad_seg;
        const GfxVector3 center = v3(cosf(u) * radius, 0, sinf(u) * radius);
        for (int j = 0; j <= sides; j++) {
            const float v = 2.0f * GFX_PI * (float)j / (float)sides;
            const GfxVector3 dir = v3(cosf(u) * cosf(v), sinf(v), sinf(u) * cosf(v));
            const GfxVector3 p = gfx_vector3_add(center, gfx_vector3_scale(dir, size));
            mb_add_vertex(&b, p, dir, (float)i / (float)rad_seg, (float)j / (float)sides);
        }
    }
    const int stride = sides + 1;
    for (int i = 0; i < rad_seg; i++) {
        for (int j = 0; j < sides; j++) {
            const int i0 = i * stride + j, i1 = i0 + 1, i2 = i0 + stride, i3 = i2 + 1;
            mb_add_triangle(&b, i0, i1, i2);
            mb_add_triangle(&b, i1, i3, i2);
        }
    }
    return mb_build(&b);
}

static GfxVector3 vertex_at(const GfxMesh *mesh, GfxMatrix transform, int idx) {
    const GfxVector3 v = {mesh->vertices[idx * 3], mesh->vertices[idx * 3 + 1], mesh->vertices[idx * 3 + 2]};
    return gfx_vector3_transform(v, transform);
}

static GfxRayCollision n3_get_ray_collision_mesh(GfxRenderer3DBackend *self, GfxRay ray, GfxMesh mesh, GfxMatrix transform) {
    (void)self;
    GfxRayCollision closest;
    memset(&closest, 0, sizeof closest);
    closest.hit = false;
    float closest_t = 1e30f;
    const int tri_count = mesh.indices != NULL ? mesh.triangleCount : mesh.vertexCount / 3;
    for (int i = 0; i < tri_count; i++) {
        int i0, i1, i2;
        if (mesh.indices != NULL) {
            // Explicit since Part 0.4 widened the index type; see
            // compute_fallback_normals_and_tangents' own note on why int.
            i0 = (int)mesh.indices[i * 3 + 0];
            i1 = (int)mesh.indices[i * 3 + 1];
            i2 = (int)mesh.indices[i * 3 + 2];
        } else {
            i0 = i * 3;
            i1 = i * 3 + 1;
            i2 = i * 3 + 2;
        }
        const GfxVector3 v0 = vertex_at(&mesh, transform, i0), v1 = vertex_at(&mesh, transform, i1), v2 = vertex_at(&mesh, transform, i2);
        float t = 0.0f;
        if (ray_triangle_intersect(ray, v0, v1, v2, &t) && t < closest_t) {
            closest_t = t;
            closest.hit = true;
            closest.distance = t;
            closest.point = gfx_vector3_add(ray.position, gfx_vector3_scale(ray.direction, t));
            closest.normal = gfx_vector3_normalize(gfx_vector3_cross_product(gfx_vector3_subtract(v1, v0), gfx_vector3_subtract(v2, v0)));
        }
    }
    return closest;
}

static GfxRayCollision n3_get_ray_collision_box(GfxRenderer3DBackend *self, GfxRay ray, GfxBoundingBox box) {
    (void)self;
    GfxRayCollision none;
    memset(&none, 0, sizeof none);
    // Standard slab test.
    float tmin = -1e30f, tmax = 1e30f;
    const float origin[3] = {ray.position.x, ray.position.y, ray.position.z};
    const float dir[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
    const float bmin[3] = {box.min.x, box.min.y, box.min.z};
    const float bmax[3] = {box.max.x, box.max.y, box.max.z};
    for (int i = 0; i < 3; i++) {
        if (fabsf(dir[i]) < 1e-8f) {
            if (origin[i] < bmin[i] || origin[i] > bmax[i]) return none;
            continue;
        }
        float t1 = (bmin[i] - origin[i]) / dir[i];
        float t2 = (bmax[i] - origin[i]) / dir[i];
        if (t1 > t2) {
            const float tmp = t1;
            t1 = t2;
            t2 = tmp;
        }
        tmin = tmin < t1 ? t1 : tmin;  // std::max(tmin, t1)
        tmax = t2 < tmax ? t2 : tmax;  // std::min(tmax, t2)
        if (tmin > tmax) return none;
    }
    if (tmax < 0.0f) return none;
    const float t = tmin >= 0.0f ? tmin : tmax;
    GfxRayCollision hit = none;
    hit.hit = true;
    hit.distance = t;
    hit.point = gfx_vector3_add(ray.position, gfx_vector3_scale(ray.direction, t));
    return hit;
}

// glPolygonMode doesn't exist on OpenGL ES/WebGL (only real desktop GL);
// raylib's own rlEnableWireMode/rlDisableWireMode no-op there for exactly
// this reason (see its rlgl.h), so matching that on Emscripten is full
// parity with this app's existing web build, not a regression.
static void n3_enable_wire_mode(GfxRenderer3DBackend *self) {
    gfx_native_context_flush_2d(impl_of(self)->ctx);
#ifndef __EMSCRIPTEN__
    gfxglPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
#endif
}

static void n3_disable_wire_mode(GfxRenderer3DBackend *self) {
    gfx_native_context_flush_2d(impl_of(self)->ctx);
#ifndef __EMSCRIPTEN__
    gfxglPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
#endif
}

static void n3_set_unlit_mode(GfxRenderer3DBackend *self, bool unlit) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    m->unlit_mode = unlit;
}

static void n3_set_scene_lights(GfxRenderer3DBackend *self, const GfxSceneLight *lights, int count) {
    struct Native3DImpl *m = impl_of(self);
    gfx_native_context_flush_2d(m->ctx);
    static bool legacy_ready = false;
    static GfxSceneLight legacy;
    if (!legacy_ready) {
        legacy = gfx_native3d_legacy_key_light();
        legacy_ready = true;
    }
    const GfxSceneLight *src = (count > 0 && lights != NULL) ? lights : &legacy;
    int n = (count > 0 && lights != NULL) ? count : 1;
    n = n < kMaxSceneLights ? n : kMaxSceneLights;
    m->light_count = n;
    for (int i = 0; i < n; i++) {
        const GfxSceneLight *l = &src[i];
        const GfxVector3 pos_or_dir = l->type == GFX_LIGHT_TYPE_DIRECTIONAL ? gfx_vector3_normalize(l->direction_or_position) : l->direction_or_position;
        m->light_type_buf[i] = (int)l->type;
        m->light_pos_or_dir_buf[i * 3 + 0] = pos_or_dir.x;
        m->light_pos_or_dir_buf[i * 3 + 1] = pos_or_dir.y;
        m->light_pos_or_dir_buf[i * 3 + 2] = pos_or_dir.z;
        m->light_color_buf[i * 3 + 0] = l->color.x;
        m->light_color_buf[i * 3 + 1] = l->color.y;
        m->light_color_buf[i * 3 + 2] = l->color.z;
        m->light_intensity_buf[i] = l->intensity;
        m->light_range_buf[i] = l->range;
    }
}

static void n3_push_matrix(GfxRenderer3DBackend *self) {
    struct Native3DImpl *m = impl_of(self);
    const GfxMatrix top = *stack_top(m);
    array_push(&m->matrix_stack, top);
}

static void n3_pop_matrix(GfxRenderer3DBackend *self) {
    struct Native3DImpl *m = impl_of(self);
    if (m->matrix_stack.len > 1) m->matrix_stack.len--;
}

static void n3_translate_matrix(GfxRenderer3DBackend *self, float x, float y, float z) {
    compose_into_top(impl_of(self), gfx_matrix_translate(x, y, z));
}

static void n3_mult_matrix(GfxRenderer3DBackend *self, const float *matrix_16_column_major) {
    GfxMatrix mm;
    memcpy(&mm, matrix_16_column_major, sizeof(float) * 16);
    compose_into_top(impl_of(self), mm);
}

static const GfxRenderer3DBackendOps kNative3DOps = {
    .begin_mode_3d = n3_begin_mode_3d,
    .end_mode_3d = n3_end_mode_3d,
    .draw_grid = n3_draw_grid,
    .draw_line_3d = n3_draw_line_3d,
    .draw_cube = n3_draw_cube,
    .draw_sphere = n3_draw_sphere,
    .draw_cylinder_ex = n3_draw_cylinder_ex,
    .draw_bounding_box = n3_draw_bounding_box,
    .get_screen_to_world_ray_ex = n3_get_screen_to_world_ray_ex,
    .get_world_to_screen_ex = n3_get_world_to_screen_ex,
    .load_model = n3_load_model,
    .unload_model = n3_unload_model,
    .unload_mesh = n3_unload_mesh,
    .upload_mesh = n3_upload_mesh,
    .draw_mesh = n3_draw_mesh,
    .load_material_default = n3_load_material_default,
    .gen_mesh_cube = n3_gen_mesh_cube,
    .gen_mesh_sphere = n3_gen_mesh_sphere,
    .gen_mesh_cylinder = n3_gen_mesh_cylinder,
    .gen_mesh_cone = n3_gen_mesh_cone,
    .gen_mesh_plane = n3_gen_mesh_plane,
    .gen_mesh_torus = n3_gen_mesh_torus,
    .get_ray_collision_mesh = n3_get_ray_collision_mesh,
    .get_ray_collision_box = n3_get_ray_collision_box,
    .enable_wire_mode = n3_enable_wire_mode,
    .disable_wire_mode = n3_disable_wire_mode,
    .set_unlit_mode = n3_set_unlit_mode,
    .set_scene_lights = n3_set_scene_lights,
    .begin_shadow_pass = n3_begin_shadow_pass,
    .draw_mesh_shadow = n3_draw_mesh_shadow,
    .end_shadow_pass = n3_end_shadow_pass,
    .push_matrix = n3_push_matrix,
    .pop_matrix = n3_pop_matrix,
    .translate_matrix = n3_translate_matrix,
    .mult_matrix = n3_mult_matrix,
};

const GfxRenderer3DBackendOps *gfx_native_renderer3d_ops(void) { return &kNative3DOps; }

GfxNativeRenderer3D *gfx_native_renderer3d_new(GfxNativeContext *ctx, const GfxRenderer3DBackendOps *ops) {
    GfxNativeRenderer3D *r = (GfxNativeRenderer3D *)xcalloc(1, sizeof *r);
    r->base.ops = ops ? ops : &kNative3DOps;
    struct Native3DImpl *m = (struct Native3DImpl *)xcalloc(1, sizeof *m);
    r->impl = m;
    m->ctx = ctx;
    m->flat_mvp_loc = m->flat_color_loc = -1;
    m->mesh_mvp_loc = m->mesh_tex_loc = m->mesh_color_loc = -1;
    m->mesh_model_loc = m->mesh_normal_matrix_loc = -1;
    m->mesh_normal_map_loc = m->mesh_roughness_map_loc = m->mesh_metallic_map_loc = -1;
    m->mesh_has_normal_map_loc = m->mesh_has_roughness_map_loc = m->mesh_has_metallic_map_loc = -1;
    m->mesh_roughness_loc = m->mesh_metallic_loc = -1;
    m->mesh_view_pos_loc = -1;
    m->mesh_unlit_loc = -1;
    m->depth_mvp_loc = -1;
    m->mesh_light_space_matrix_loc = m->mesh_shadow_map_loc = m->mesh_has_shadow_map_loc = -1;
    m->mesh_light_count_loc = -1;
    m->mesh_light_type_loc = m->mesh_light_pos_or_dir_loc = -1;
    m->mesh_light_color_loc = m->mesh_light_intensity_loc = m->mesh_light_range_loc = -1;
    m->light_space_matrix = gfx_matrix_identity();
    m->view = gfx_matrix_identity();
    m->proj = gfx_matrix_identity();
    array_push(&m->matrix_stack, gfx_matrix_identity());
    m->light_count = 1;
    m->light_pos_or_dir_buf[0] = 0.39035f;
    m->light_pos_or_dir_buf[1] = 0.78070f;
    m->light_pos_or_dir_buf[2] = 0.48794f;
    m->light_color_buf[0] = m->light_color_buf[1] = m->light_color_buf[2] = 1.0f;
    m->light_intensity_buf[0] = 1.0f;
    m->light_range_buf[0] = 10.0f;
    return r;
}
