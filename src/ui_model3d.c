// 3D modeler pane drawing, mouse, GPU caches and off-screen renders. See ui_model3d.h.

#include "ui_model3d.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/text.h"
#include "gfx/vecmath.h"
#include "jpeg_codec.h"
#include "mov_container.h"
#include "ui_click.h"
#include "ui_globals.h"
#include "ui_parse.h"
#include "ui_text.h"

#define M3D_PI 3.14159265358979323846f
#define M3D_DEG2RAD (M3D_PI / 180.0f)

// Gizmo/free-drag snapping steps (Model3DSession::snap_enabled).
#define M3D_POS_SNAP_STEP 0.25f
#define M3D_ROT_SNAP_STEP 15.0f
#define M3D_SCALE_SNAP_STEP 0.25f

typedef ARRAY(Model3DVec3) M3dVec3Array;
typedef ARRAY(GfxMesh) M3dMeshArray;
typedef ARRAY(GfxTexture2D) M3dTextureArray;

// Orbit/pan camera drag, grabbed at mouse-down.
typedef struct Model3DCameraDragState {
    bool active;
    bool panning;  // false = orbiting
    int buffer_id;
    float start_mouse_x, start_mouse_y;
    float start_yaw, start_pitch;
    Model3DVec3 start_target;
} Model3DCameraDragState;

// Move/Rotate/Scale drag on the current selection, grabbed at mouse-down --
// snapshots every selected object's starting transform so the whole drag
// is relative to mouse movement since press, not accumulated per-frame
// delta (which would drift with frame-rate-dependent step sizes).
typedef struct Model3DGizmoDragState {
    bool active;
    int buffer_id;
    EditorModel3DTool tool;
    float start_mouse_x, start_mouse_y;
    Model3DInts object_ids;
    M3dVec3Array start_positions, start_rotations, start_scales;
    // Parallel to object_ids: -1 for a directly-selected object (the
    // transform's own target, no orbiting needed); otherwise the index
    // (into object_ids/start_positions) of the selected ancestor whose
    // own start position this cascaded descendant's position should
    // orbit/scale around as the parent rotates/scales. Populated only for
    // Move (unused there -- translation is pivot-independent, so it just
    // adds the same delta to every dragged object's position) and for the
    // Rotate/Scale cascade cases that actually need a pivot to orbit/scale
    // a descendant's position around (see the drag-start cascade comment
    // below).
    Model3DInts cascade_pivot_index;
    // -1 = free drag (view-plane translate / uniform scale / screen-drag
    // yaw+pitch -- the original Phase 1 fallback, still used for a
    // multi-object selection or when the drag didn't start on a gizmo
    // handle/ring); 0/1/2 = X/Y/Z -- the drag started on that axis's
    // on-screen gizmo handle or rotation ring (single-object selection
    // only), constraining it to that world axis. `start_axis_param`'s
    // meaning depends on `tool`: for Move/Scale it's the drag ray's
    // starting position along the axis line (see m3d_closest_param_on_axis); for
    // Rotate it's the drag's starting angle (radians, see m3d_angle_point_on_plane)
    // around the ring's plane. Either way, movement is measured as a delta
    // from where the drag began, not an absolute per-frame value.
    int axis;
    float start_axis_param;
} Model3DGizmoDragState;

// Phase 3 vertex editing's own drag state, mirroring Model3DGizmoDragState's
// "one undo push at drag-start, then direct mutation every frame" shape --
// deliberately a separate struct/global rather than folding into the object
// gizmo's own, since it tracks *vertex* indices on *one mesh*, not object
// ids on the scene.
typedef struct Model3DVertexDragState {
    bool active;
    int buffer_id;
    int object_id;
    int mesh_index;  // resolved once at drag-start, after ensure_unique_mesh
    float start_mouse_x, start_mouse_y;
    Model3DInts vertex_indices;
    M3dVec3Array start_positions;  // local (pre-object-transform) space, parallel to vertex_indices
} Model3DVertexDragState;

static Model3DCameraDragState g_model3d_camera_drag = {.active = false, .panning = false, .buffer_id = 0};
static Model3DGizmoDragState g_model3d_gizmo_drag = {.active = false, .buffer_id = 0, .tool = EDITOR_MODEL3D_TOOL_SELECT, .axis = -1};
static Model3DVertexDragState g_model3d_vertex_drag = {.active = false, .buffer_id = 0, .object_id = 0, .mesh_index = -1};

// Per-buffer GPU mesh cache -- rebuilt wholesale whenever the scene's mesh
// count changes (a new primitive/import added, or an undo/redo swapped in a
// snapshot with a different mesh list), *or* whenever Model3DSession::
// scene_generation changes (the scene was wholesale-replaced -- a new blank
// scene or a file import/reopen; see that field's own comment). The
// generation check exists because the count check alone isn't sufficient:
// reopening a saved file into an already-open buffer can coincidentally
// produce the same mesh count as whatever was there before, which used to
// fool this cache into keeping the *previous* scene's stale, wrong
// GPU-uploaded geometry (a real bug, found live). Entries are boxed
// (IntMap of Model3DGpuCache *), so a returned list survives other inserts.
typedef struct Model3DGpuCache {
    M3dMeshArray meshes;
    size_t mesh_count_synced;
    int mesh_generation_synced;
    // Parallel GPU-texture cache for the scene's textures (Phase 3
    // materials), same invalidation convention as `meshes` above -- an
    // existing texture's pixels never change in place either.
    M3dTextureArray textures;
    size_t texture_count_synced;
    int texture_generation_synced;
} Model3DGpuCache;

// One off-screen render target per pane buffer, recreated on a size change.
typedef struct Model3DRenderTarget {
    GfxRenderTexture2D rt;
    int w, h;
    bool valid;
} Model3DRenderTarget;

static IntMap g_model3d_gpu_cache;        // buffer id -> Model3DGpuCache *
static IntMap g_model3d_render_targets;   // buffer id -> Model3DRenderTarget *
static bool g_model3d_maps_ready = false;

static void m3d_maps_init(void) {
    if (g_model3d_maps_ready) return;
    intmap_init(&g_model3d_gpu_cache, sizeof(Model3DGpuCache *));
    intmap_init(&g_model3d_render_targets, sizeof(Model3DRenderTarget *));
    g_model3d_maps_ready = true;
}

static GfxColor m3d_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// std::max / std::min / std::clamp with their operand order (the first argument wins a tie).
static float m3d_maxf(float a, float b) { return (a < b) ? b : a; }
static float m3d_minf(float a, float b) { return (b < a) ? b : a; }
static float m3d_clampf(float v, float lo, float hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }
static int m3d_maxi(int a, int b) { return (a < b) ? b : a; }

static const GfxColor kM3dWhite = GFX_WHITE_INIT;
static const GfxColor kM3dYellow = GFX_YELLOW_INIT;

static GfxVector3 m3d_v3(Model3DVec3 v) { return (GfxVector3){v.x, v.y, v.z}; }

static bool m3d_ints_contains(const Model3DInts *l, int v) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == v) return true;
    return false;
}

static void m3d_ints_set_one(Model3DInts *l, int v) {
    l->len = 0;
    array_push(l, v);
}

static void m3d_ints_assign(Model3DInts *dst, const int *src, size_t n) {
    dst->len = 0;
    array_reserve(dst, n);
    if (n) memcpy(dst->items, src, n * sizeof *src);
    dst->len = n;
}

// Toggles `v`'s membership the way the selection clicks do: erase the
// first occurrence, or append.
static void m3d_ints_toggle(Model3DInts *l, int v) {
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i] == v) {
            array_remove(l, i);
            return;
        }
    }
    array_push(l, v);
}

static void m3d_set_tooltip(const char *text, GfxRectangle anchor) {
    str_set(&g_pane_control_tooltip_text, sv_from_cstr(text));
    g_pane_control_tooltip_anchor = anchor;
}

// Draws a Nerd Font glyph centered in `rect`.
static void m3d_draw_glyph_centered(int codepoint, GfxRectangle rect, float icon_size, GfxColor tint) {
    char glyph[4];
    const size_t n = utf8_encode((uint32_t)codepoint, glyph);
    const StrView gv = sv_make(glyph, n);
    const float gw = ui_measure_text(gv, icon_size);
    ui_draw_text(gv, (GfxVector2){rect.x + (rect.width - gw) / 2.0f, rect.y + (rect.height - icon_size) / 2.0f}, icon_size, tint, false);
}

// On-screen gizmo arrow length, in world units, at the current camera
// distance -- kept in one place so the draw code and the hit-test code
// agree exactly on where the handles are. Scales with camera_distance so
// the gizmo stays a sensible screen size regardless of zoom.
static float m3d_gizmo_length(float camera_distance) { return m3d_clampf(camera_distance * 0.15f, 0.3f, 20.0f); }

// Closest point (as a signed distance along `axis_dir`, a unit vector) on
// the infinite 3D line (axis_origin, axis_dir) to the given ray -- the
// standard closest-point-between-two-skew-lines formula. Used to turn 2D
// mouse movement into "how far did the drag move along this one world
// axis", the same technique any 3-axis translate/scale gizmo uses.
static float m3d_closest_param_on_axis(GfxRay ray, GfxVector3 axis_origin, GfxVector3 axis_dir) {
    const GfxVector3 r = gfx_vector3_subtract(ray.position, axis_origin);
    const float a = gfx_vector3_dot_product(ray.direction, ray.direction);
    const float b = gfx_vector3_dot_product(ray.direction, axis_dir);
    const float e = gfx_vector3_dot_product(axis_dir, axis_dir);
    const float c = gfx_vector3_dot_product(ray.direction, r);
    const float f = gfx_vector3_dot_product(axis_dir, r);
    const float denom = a * e - b * b;
    if (fabsf(denom) < 1e-6f) return 0.0f;  // ray parallel to axis -- degenerate, leave unmoved
    return (a * f - b * c) / denom;
}

// 2D point-to-segment distance, for hit-testing a mouse click against a
// gizmo handle's on-screen projection.
static float m3d_distance_point_to_segment_2d(GfxVector2 p, GfxVector2 a, GfxVector2 b) {
    const GfxVector2 ab = gfx_vector2_subtract(b, a);
    const float len_sq = ab.x * ab.x + ab.y * ab.y;
    const float t = len_sq > 1e-6f ? m3d_clampf(gfx_vector2_dot_product(gfx_vector2_subtract(p, a), ab) / len_sq, 0.0f, 1.0f) : 0.0f;
    const GfxVector2 closest = {a.x + ab.x * t, a.y + ab.y * t};
    return gfx_vector2_distance(p, closest);
}

// Intersects `ray` with the plane through `plane_point` whose normal is
// `plane_normal` (unit vector), writing the intersection point to `*out` and
// returning true -- or returning false if the ray is (near-)parallel to the
// plane, which has no well-defined intersection. Used by the Rotate tool's
// ring gizmo: dragging on a ring is really "where does the mouse ray cross
// the plane that ring lies in".
static bool m3d_ray_plane_intersect(GfxRay ray, GfxVector3 plane_point, GfxVector3 plane_normal, GfxVector3 *out) {
    const float denom = gfx_vector3_dot_product(ray.direction, plane_normal);
    if (fabsf(denom) < 1e-6f) return false;
    const float t = gfx_vector3_dot_product(gfx_vector3_subtract(plane_point, ray.position), plane_normal) / denom;
    if (t < 0.0f) return false;  // plane is behind the camera
    *out = gfx_vector3_add(ray.position, gfx_vector3_scale(ray.direction, t));
    return true;
}

// The two world-axis unit vectors spanning the plane perpendicular to axis
// `i` (0/1/2 = X/Y/Z) -- e.g. the X rotation ring lies in the Y/Z plane, so
// its basis is (Y, Z). Used both to draw that ring and to measure an angle
// within it (m3d_angle_point_on_plane below); the two always agree since they share
// this one function.
static void m3d_gizmo_ring_basis(int axis, GfxVector3 *out_u, GfxVector3 *out_v) {
    if (axis == 0) {
        *out_u = (GfxVector3){0, 1, 0};
        *out_v = (GfxVector3){0, 0, 1};
    } else if (axis == 1) {
        *out_u = (GfxVector3){0, 0, 1};
        *out_v = (GfxVector3){1, 0, 0};
    } else {
        *out_u = (GfxVector3){1, 0, 0};
        *out_v = (GfxVector3){0, 1, 0};
    }
}

// Angle (radians) of `point` around `origin` within the plane spanned by
// (u, v) -- atan2 of point's (u, v) coordinates. Used to turn "where the
// drag ray crosses the ring's plane" into a single rotation angle, both at
// drag-start (the anchor) and on every subsequent frame (the delta from that
// anchor becomes the rotation applied since the drag began).
static float m3d_angle_point_on_plane(GfxVector3 point, GfxVector3 origin, GfxVector3 u, GfxVector3 v) {
    const GfxVector3 d = gfx_vector3_subtract(point, origin);
    return atan2f(gfx_vector3_dot_product(d, v), gfx_vector3_dot_product(d, u));
}

// Draws one ring (circle outline) of `radius` centered at `center`, lying in
// the plane spanned by unit vectors (u, v) -- a hand-rolled loop so the
// exact same (u, v) basis used here is guaranteed to match
// m3d_gizmo_ring_basis/m3d_angle_point_on_plane's hit-test and drag math.
static void m3d_draw_gizmo_ring(GfxVector3 center, float radius, GfxVector3 u, GfxVector3 v, GfxColor color) {
    enum { kSegments = 48 };
    GfxVector3 prev = gfx_vector3_add(center, gfx_vector3_scale(u, radius));
    for (int i = 1; i <= kSegments; i++) {
        const float t = (2.0f * M3D_PI) * (float)i / (float)kSegments;
        const GfxVector3 pt =
            gfx_vector3_add(center, gfx_vector3_add(gfx_vector3_scale(u, cosf(t) * radius), gfx_vector3_scale(v, sinf(t) * radius)));
        gfx_draw_line_3d(prev, pt, color);
        prev = pt;
    }
}

// Rounds `v` to the nearest multiple of `step` (step > 0). Applied to the
// final transform value each frame, not accumulated, so it can't drift
// off-grid over a long drag.
static float m3d_snap(float v, float step) { return roundf(v / step) * step; }

// --- GPU caches -----------------------------------------------------------

// A GPU-uploaded mesh from the scene's CPU mesh, expanding indexed geometry
// into a flat (non-indexed) triangle list and synthesizing flat
// per-triangle normals when the source has none. Caller owns it.
static GfxMesh m3d_build_gpu_mesh(const Model3DMesh *md) {
    GfxMesh m;
    memset(&m, 0, sizeof m);
    const int vcount = (int)(md->indices.len == 0 ? md->positions.len / 3 : md->indices.len);
    if (vcount <= 0) return m;
    const bool has_normals = md->normals.len != 0;
    const bool has_uvs = md->texcoords.len != 0;
    m.vertexCount = vcount;
    m.triangleCount = vcount / 3;
    m.vertices = malloc(sizeof(float) * 3 * (size_t)vcount);
    m.normals = malloc(sizeof(float) * 3 * (size_t)vcount);
    m.texcoords = malloc(sizeof(float) * 2 * (size_t)vcount);
    for (int i = 0; i < vcount; i++) {
        const unsigned int src = md->indices.len == 0 ? (unsigned int)i : md->indices.items[(size_t)i];
        for (int c = 0; c < 3; c++) m.vertices[i * 3 + c] = md->positions.items[(size_t)src * 3 + (size_t)c];
        if (has_normals) {
            for (int c = 0; c < 3; c++) m.normals[i * 3 + c] = md->normals.items[(size_t)src * 3 + (size_t)c];
        } else {
            m.normals[i * 3 + 0] = 0.0f;
            m.normals[i * 3 + 1] = 1.0f;
            m.normals[i * 3 + 2] = 0.0f;
        }
        if (has_uvs) {
            for (int c = 0; c < 2; c++) m.texcoords[i * 2 + c] = md->texcoords.items[(size_t)src * 2 + (size_t)c];
        } else {
            m.texcoords[i * 2 + 0] = 0.0f;
            m.texcoords[i * 2 + 1] = 0.0f;
        }
    }
    if (!has_normals) {
        for (int t = 0; t + 2 < vcount; t += 3) {
            const GfxVector3 a = {m.vertices[t * 3], m.vertices[t * 3 + 1], m.vertices[t * 3 + 2]};
            const GfxVector3 b = {m.vertices[(t + 1) * 3], m.vertices[(t + 1) * 3 + 1], m.vertices[(t + 1) * 3 + 2]};
            const GfxVector3 c = {m.vertices[(t + 2) * 3], m.vertices[(t + 2) * 3 + 1], m.vertices[(t + 2) * 3 + 2]};
            const GfxVector3 n = gfx_vector3_normalize(gfx_vector3_cross_product(gfx_vector3_subtract(b, a), gfx_vector3_subtract(c, a)));
            for (int k = 0; k < 3; k++) {
                m.normals[(t + k) * 3 + 0] = n.x;
                m.normals[(t + k) * 3 + 1] = n.y;
                m.normals[(t + k) * 3 + 2] = n.z;
            }
        }
    }
    gfx_upload_mesh(&m, false);
    return m;
}

static Model3DGpuCache *m3d_gpu_cache(int buffer_id) {
    m3d_maps_init();
    bool added = false;
    Model3DGpuCache **slot = intmap_put(&g_model3d_gpu_cache, (uint64_t)(int64_t)buffer_id, &added);
    if (added) {
        Model3DGpuCache *c = xcalloc(1, sizeof *c);
        c->mesh_generation_synced = -1;
        c->texture_generation_synced = -1;
        *slot = c;
    }
    return *slot;
}

// The GPU mesh cache for a buffer, rebuilt wholesale if the scene's mesh
// count or scene_generation changed since the last build.
static M3dMeshArray *m3d_get_or_build_meshes(int buffer_id, const Model3DScene *scene, int generation) {
    Model3DGpuCache *cache = m3d_gpu_cache(buffer_id);
    if (cache->mesh_count_synced != scene->meshes.len || cache->mesh_generation_synced != generation) {
        for (size_t i = 0; i < cache->meshes.len; i++) gfx_unload_mesh(cache->meshes.items[i]);
        cache->meshes.len = 0;
        array_reserve(&cache->meshes, scene->meshes.len);
        for (size_t i = 0; i < scene->meshes.len; i++) array_push(&cache->meshes, m3d_build_gpu_mesh(&scene->meshes.items[i]));
        cache->mesh_count_synced = scene->meshes.len;
        cache->mesh_generation_synced = generation;
    }
    return &cache->meshes;
}

// The GPU texture cache for a buffer, same invalidation as the meshes.
static M3dTextureArray *m3d_get_or_build_textures(int buffer_id, const Model3DScene *scene, int generation) {
    Model3DGpuCache *cache = m3d_gpu_cache(buffer_id);
    if (cache->texture_count_synced != scene->textures.len || cache->texture_generation_synced != generation) {
        for (size_t i = 0; i < cache->textures.len; i++) gfx_unload_texture(cache->textures.items[i]);
        cache->textures.len = 0;
        array_reserve(&cache->textures, scene->textures.len);
        for (size_t i = 0; i < scene->textures.len; i++) {
            const Model3DTexture *td = &scene->textures.items[i];
            // Defensive: a degenerate texture would otherwise hand
            // gfx_load_texture_from_image a null/undersized buffer -- push an
            // empty placeholder (id 0) instead, which the material setup
            // treats the same as "no texture".
            if (td->width <= 0 || td->height <= 0 || td->pixels.len < (size_t)td->width * (size_t)td->height * 4) {
                GfxTexture2D empty;
                memset(&empty, 0, sizeof empty);
                array_push(&cache->textures, empty);
                continue;
            }
            GfxImage img;
            memset(&img, 0, sizeof img);
            img.data = td->pixels.items;  // only read (uploaded to the GPU)
            img.width = td->width;
            img.height = td->height;
            img.mipmaps = 1;
            img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
            array_push(&cache->textures, gfx_load_texture_from_image(img));
        }
        cache->texture_count_synced = scene->textures.len;
        cache->texture_generation_synced = generation;
    }
    return &cache->textures;
}

// The off-screen render target a pane draws its viewport into, (re)created
// on a size change.
static GfxRenderTexture2D *m3d_get_or_create_render_texture(int buffer_id, int w, int h) {
    m3d_maps_init();
    bool added = false;
    Model3DRenderTarget **slot = intmap_put(&g_model3d_render_targets, (uint64_t)(int64_t)buffer_id, &added);
    if (added) *slot = xcalloc(1, sizeof **slot);
    Model3DRenderTarget *entry = *slot;
    if (!entry->valid || entry->w != w || entry->h != h) {
        if (entry->valid) gfx_unload_render_texture(entry->rt);
        entry->rt = gfx_load_render_texture(m3d_maxi(1, w), m3d_maxi(1, h));
        entry->w = w;
        entry->h = h;
        entry->valid = true;
    }
    return &entry->rt;
}

// An object's position/rotation/scale composed into one world transform
// (scale, then rotate, then translate).
static GfxMatrix m3d_object_matrix(const Model3DObject *obj) {
    const GfxMatrix scale = gfx_matrix_scale(obj->scale.x, obj->scale.y, obj->scale.z);
    const GfxMatrix rotate = gfx_matrix_rotate_xyz(
        (GfxVector3){obj->rotation_deg.x * M3D_DEG2RAD, obj->rotation_deg.y * M3D_DEG2RAD, obj->rotation_deg.z * M3D_DEG2RAD});
    const GfxMatrix translate = gfx_matrix_translate(obj->position.x, obj->position.y, obj->position.z);
    return gfx_matrix_multiply(gfx_matrix_multiply(scale, rotate), translate);
}

static unsigned char m3d_unit_byte(float v) { return (unsigned char)(m3d_clampf(v, 0.0f, 1.0f) * 255.0f); }

// One material slot's texture: the object's own GPU texture when it has a
// valid one (and textures are on), else an empty texture (id 0).
static GfxTexture2D m3d_resolve_map(int texture_index, const M3dTextureArray *gpu_textures, bool apply_textures) {
    GfxTexture2D none;
    memset(&none, 0, sizeof none);
    if (!apply_textures) return none;
    const bool has = texture_index >= 0 && texture_index < (int)gpu_textures->len && gpu_textures->items[(size_t)texture_index].id > 0;
    return has ? gpu_textures->items[(size_t)texture_index] : none;
}

// Fills in `material`'s albedo/normal/roughness/metallic maps from an
// object, shared by the live viewport and the off-screen render so the two
// draw loops can't drift apart (CHESS_SET_BENCHMARK_PLAN.md's Phase 1
// basic-PBR material model). `apply_textures` false ("Toggle Textures")
// forces every map slot to its solid fallback; roughness/metallic scalars
// still apply.
static void m3d_set_object_material(GfxMaterial *material, const Model3DObject *obj, const M3dTextureArray *gpu_textures,
                                    GfxTexture2D white_texture, bool apply_textures) {
    material->maps[GFX_MATERIAL_MAP_ALBEDO].color =
        (GfxColor){m3d_unit_byte(obj->color.r), m3d_unit_byte(obj->color.g), m3d_unit_byte(obj->color.b), m3d_unit_byte(obj->color.a)};
    // A textured object binds its own GPU texture (sampled, then tinted by
    // the color set above); reset to the default white texture otherwise so
    // a textured object earlier in this frame's draw loop can't leak onto an
    // untextured one later.
    material->maps[GFX_MATERIAL_MAP_ALBEDO].texture = m3d_resolve_map(obj->texture_index, gpu_textures, apply_textures);
    if (material->maps[GFX_MATERIAL_MAP_ALBEDO].texture.id == 0) material->maps[GFX_MATERIAL_MAP_ALBEDO].texture = white_texture;
    material->maps[GFX_MATERIAL_MAP_NORMAL].texture = m3d_resolve_map(obj->normal_map_index, gpu_textures, apply_textures);
    material->maps[GFX_MATERIAL_MAP_ROUGHNESS].texture = m3d_resolve_map(obj->roughness_map_index, gpu_textures, apply_textures);
    material->maps[GFX_MATERIAL_MAP_ROUGHNESS].value = obj->roughness;
    material->maps[GFX_MATERIAL_MAP_METALNESS].texture = m3d_resolve_map(obj->metallic_map_index, gpu_textures, apply_textures);
    material->maps[GFX_MATERIAL_MAP_METALNESS].value = obj->metallic;
}

// The orbit camera for the session's yaw/pitch/distance/target.
static GfxCamera3D m3d_build_camera(const Model3DSession *sess) {
    const float yaw = sess->camera_yaw * M3D_DEG2RAD;
    const float pitch = sess->camera_pitch * M3D_DEG2RAD;
    const GfxVector3 target = {sess->camera_target.x, sess->camera_target.y, sess->camera_target.z};
    const GfxVector3 offset = {sess->camera_distance * cosf(pitch) * sinf(yaw), sess->camera_distance * sinf(pitch),
                               sess->camera_distance * cosf(pitch) * cosf(yaw)};
    GfxCamera3D cam;
    memset(&cam, 0, sizeof cam);
    cam.position = gfx_vector3_add(target, offset);
    cam.target = target;
    cam.up = (GfxVector3){0.0f, 1.0f, 0.0f};
    cam.fovy = sess->camera_fov;
    cam.projection = GFX_CAMERA_PROJECTION_PERSPECTIVE;
    return cam;
}

// A mesh's local-space bounding box from its raw vertex positions.
static void m3d_local_bounds(const Model3DMesh *md, GfxVector3 *out_min, GfxVector3 *out_max) {
    if (md->positions.len < 3) {
        *out_min = *out_max = (GfxVector3){0, 0, 0};
        return;
    }
    const float *p = md->positions.items;
    *out_min = *out_max = (GfxVector3){p[0], p[1], p[2]};
    for (size_t v = 0; v + 2 < md->positions.len; v += 3) {
        out_min->x = m3d_minf(out_min->x, p[v]);
        out_min->y = m3d_minf(out_min->y, p[v + 1]);
        out_min->z = m3d_minf(out_min->z, p[v + 2]);
        out_max->x = m3d_maxf(out_max->x, p[v]);
        out_max->y = m3d_maxf(out_max->y, p[v + 1]);
        out_max->z = m3d_maxf(out_max->z, p[v + 2]);
    }
}

// An object's world-space bounding box: its mesh's local box's 8 corners
// transformed and re-enclosed (not the tightest box under rotation, but
// enough for picking and the selection outline). A meshless object (an
// empty group node) gets a degenerate box at its own position.
static GfxBoundingBox m3d_world_bounds(const Model3DScene *scene, const Model3DObject *obj) {
    if (obj->mesh_index < 0 || obj->mesh_index >= (int)scene->meshes.len) {
        const GfxVector3 p = {obj->position.x, obj->position.y, obj->position.z};
        return (GfxBoundingBox){p, p};
    }
    GfxBoundingBox box;
    memset(&box, 0, sizeof box);
    GfxVector3 lmin, lmax;
    m3d_local_bounds(&scene->meshes.items[(size_t)obj->mesh_index], &lmin, &lmax);
    const GfxMatrix mat = m3d_object_matrix(obj);
    const GfxVector3 corners[8] = {
        {lmin.x, lmin.y, lmin.z}, {lmax.x, lmin.y, lmin.z}, {lmin.x, lmax.y, lmin.z}, {lmax.x, lmax.y, lmin.z},
        {lmin.x, lmin.y, lmax.z}, {lmax.x, lmin.y, lmax.z}, {lmin.x, lmax.y, lmax.z}, {lmax.x, lmax.y, lmax.z},
    };
    GfxVector3 wmin = gfx_vector3_transform(corners[0], mat);
    GfxVector3 wmax = wmin;
    for (int i = 1; i < 8; i++) {
        const GfxVector3 wc = gfx_vector3_transform(corners[i], mat);
        wmin = gfx_vector3_min(wmin, wc);
        wmax = gfx_vector3_max(wmax, wc);
    }
    box.min = wmin;
    box.max = wmax;
    return box;
}

// One Outliner row: an object id and how deep to indent it.
typedef struct M3dOutlinerRow {
    int object_id, depth;
} M3dOutlinerRow;
typedef ARRAY(M3dOutlinerRow) M3dOutlinerRows;

static void m3d_outliner_append_children(const Model3DScene *scene, int parent_id, int depth, M3dOutlinerRows *order) {
    for (size_t i = 0; i < scene->objects.len; i++) {
        const Model3DObject *obj = &scene->objects.items[i];
        if (obj->parent != parent_id) continue;
        const M3dOutlinerRow row = {obj->id, depth};
        array_push(order, row);
        m3d_outliner_append_children(scene, obj->id, depth + 1, order);
    }
}

// Outliner display order for Phase 3's object parenting/grouping: root
// objects (parent == -1) in their original scene order, each immediately
// followed by its own descendants (depth-first, same original-order
// tiebreak at every level) -- the usual file-tree layout. A child whose
// parent id doesn't currently exist in the scene is treated as a root
// rather than silently dropped.
static void m3d_build_outliner_order(const Model3DScene *scene, M3dOutlinerRows *order) {
    for (size_t i = 0; i < scene->objects.len; i++) {
        const Model3DObject *obj = &scene->objects.items[i];
        const bool parent_exists = obj->parent != -1 && model3d_scene_find_object(scene, obj->parent) != NULL;
        if (parent_exists) continue;  // appended when we reach its parent below
        const M3dOutlinerRow row = {obj->id, 0};
        array_push(order, row);
        m3d_outliner_append_children(scene, obj->id, 1, order);
    }
}

// The scene's visible lights as the renderer's lights (malloc'd; NULL when
// the scene has none at all, as the empty vector's data() was).
static GfxSceneLight *m3d_build_scene_lights(const Model3DScene *scene, int *out_count) {
    *out_count = 0;
    if (scene->lights.len == 0) return NULL;
    GfxSceneLight *out = xmalloc(scene->lights.len * sizeof *out);
    int n = 0;
    for (size_t i = 0; i < scene->lights.len; i++) {
        const Model3DLight *l = &scene->lights.items[i];
        if (!l->visible) continue;
        GfxSceneLight gl;
        memset(&gl, 0, sizeof gl);
        gl.type = l->type == MODEL3D_LIGHT_POINT ? GFX_LIGHT_TYPE_POINT : GFX_LIGHT_TYPE_DIRECTIONAL;
        gl.direction_or_position = l->type == MODEL3D_LIGHT_POINT ? m3d_v3(l->position) : m3d_v3(l->direction);
        gl.color = (GfxVector3){l->color.r, l->color.g, l->color.b};
        gl.intensity = l->intensity;
        gl.range = l->range;
        out[n++] = gl;
    }
    *out_count = n;
    return out;
}

// The shadow-map depth pass (CHESS_REALISM_PLAN.md Phase 3): the shadow
// caster is light 0 when it's a visible directional light, else the legacy
// key-light direction; the light frustum fits the scene's world bounds.
// Must run before begin_mode_3d/draw_mesh for the same frame.
static void m3d_run_shadow_pass(const Model3DSession *sess, const M3dMeshArray *gpu_meshes) {
    // Light convention (model3d_doc.h): direction points FROM a lit surface
    // TOWARD the light. The shadow pass wants the direction light travels.
    Model3DVec3 surface_to_light = {0.4f, 0.8f, 0.5f};  // legacy key light's own raw (unnormalized) direction
    if (sess->scene.lights.len != 0 && sess->scene.lights.items[0].visible &&
        sess->scene.lights.items[0].type == MODEL3D_LIGHT_DIRECTIONAL) {
        surface_to_light = sess->scene.lights.items[0].direction;
    }
    Model3DVec3 mn = {0, 0, 0}, mx = {0, 0, 0};
    editor_model3d_world_bounds(&sess->scene, &mn, &mx);
    gfx_begin_shadow_pass((GfxVector3){-surface_to_light.x, -surface_to_light.y, -surface_to_light.z}, m3d_v3(mn), m3d_v3(mx));
    for (size_t i = 0; i < sess->scene.objects.len; i++) {
        const Model3DObject *obj = &sess->scene.objects.items[i];
        if (!obj->visible) continue;
        if (obj->mesh_index < 0 || obj->mesh_index >= (int)gpu_meshes->len) continue;
        gfx_draw_mesh_shadow(gpu_meshes->items[(size_t)obj->mesh_index], m3d_object_matrix(obj));
    }
    gfx_end_shadow_pass();
}

static void m3d_ensure_default_material(void) {
    if (!g_model3d_default_material_loaded) {
        g_model3d_default_material = gfx_load_material_default();
        g_model3d_default_white_texture = g_model3d_default_material.maps[GFX_MATERIAL_MAP_ALBEDO].texture;
        g_model3d_default_material_loaded = true;
    }
}

// Draws every visible object with its material (shared by the viewport and
// the off-screen render).
static void m3d_draw_objects(const Model3DSession *sess, const M3dMeshArray *gpu_meshes, const M3dTextureArray *gpu_textures,
                             bool show_textures) {
    for (size_t i = 0; i < sess->scene.objects.len; i++) {
        const Model3DObject *obj = &sess->scene.objects.items[i];
        if (!obj->visible) continue;
        if (obj->mesh_index < 0 || obj->mesh_index >= (int)gpu_meshes->len) continue;
        const GfxMatrix mat = m3d_object_matrix(obj);
        m3d_set_object_material(&g_model3d_default_material, obj, gpu_textures, g_model3d_default_white_texture, show_textures);
        gfx_draw_mesh(gpu_meshes->items[(size_t)obj->mesh_index], g_model3d_default_material, mat);
    }
}

// Renders one frame of the scene from `camera` into a malloc'd RGBA8 buffer
// (`width*height*4` bytes, top-down rows -- already flipped from the
// render texture's bottom-up order).
static unsigned char *m3d_render_frame_to_pixels(Model3DSession *sess, GfxCamera3D camera, int width, int height, bool transparent,
                                                 bool show_grid, bool wireframe, bool show_textures, bool unlit) {
    M3dMeshArray *gpu_meshes = m3d_get_or_build_meshes(sess->buffer_id, &sess->scene, sess->scene_generation);
    M3dTextureArray *gpu_textures = m3d_get_or_build_textures(sess->buffer_id, &sess->scene, sess->scene_generation);
    m3d_ensure_default_material();

    m3d_run_shadow_pass(sess, gpu_meshes);

    const GfxRenderTexture2D rt = gfx_load_render_texture(width, height);
    gfx_begin_texture_mode(rt);
    if (transparent) gfx_clear_background((GfxColor){0, 0, 0, 0});
    else gfx_clear_background(m3d_hl("NormalBg"));
    gfx_begin_mode_3d(camera, width, height);
    if (show_grid) gfx_draw_grid(20, 1.0f);
    if (wireframe) gfx_enable_wire_mode();
    gfx_set_unlit_mode(unlit);
    int nlights = 0;
    GfxSceneLight *lights = m3d_build_scene_lights(&sess->scene, &nlights);
    gfx_set_scene_lights(lights, nlights);
    free(lights);
    m3d_draw_objects(sess, gpu_meshes, gpu_textures, show_textures);
    gfx_set_unlit_mode(false);
    if (wireframe) gfx_disable_wire_mode();
    gfx_end_mode_3d();
    gfx_end_texture_mode();

    GfxImage img = gfx_load_image_from_texture(rt.texture);
    gfx_image_flip_vertical(&img);  // render-texture textures are stored bottom-up (OpenGL convention)
    const size_t size = (size_t)width * (size_t)height * 4;
    unsigned char *pixels = xmalloc(size);
    memcpy(pixels, img.data, size);
    gfx_unload_image(img);
    gfx_unload_render_texture(rt);
    return pixels;
}

// Box-downsamples an RGBA8 buffer whose dimensions are exact integer
// multiples of the destination's (the supersampled render's contract):
// each destination pixel is the straight per-channel average of its block.
// Takes `src` (returned as is when the sizes match, freed otherwise).
static unsigned char *m3d_box_downsample(unsigned char *src, int src_w, int src_h, int dst_w, int dst_h) {
    if (src_w == dst_w && src_h == dst_h) return src;
    const int factor_x = src_w / dst_w;
    const int factor_y = src_h / dst_h;
    unsigned char *out = xmalloc((size_t)dst_w * (size_t)dst_h * 4);
    const int sample_count = factor_x * factor_y;
    for (int dy = 0; dy < dst_h; dy++) {
        for (int dx = 0; dx < dst_w; dx++) {
            int sum[4] = {0, 0, 0, 0};
            for (int fy = 0; fy < factor_y; fy++) {
                const int sy = dy * factor_y + fy;
                for (int fx = 0; fx < factor_x; fx++) {
                    const int sx = dx * factor_x + fx;
                    const size_t src_idx = ((size_t)sy * (size_t)src_w + (size_t)sx) * 4;
                    sum[0] += src[src_idx + 0];
                    sum[1] += src[src_idx + 1];
                    sum[2] += src[src_idx + 2];
                    sum[3] += src[src_idx + 3];
                }
            }
            const size_t dst_idx = ((size_t)dy * (size_t)dst_w + (size_t)dx) * 4;
            out[dst_idx + 0] = (unsigned char)(sum[0] / sample_count);
            out[dst_idx + 1] = (unsigned char)(sum[1] / sample_count);
            out[dst_idx + 2] = (unsigned char)(sum[2] / sample_count);
            out[dst_idx + 3] = (unsigned char)(sum[3] / sample_count);
        }
    }
    free(src);
    return out;
}

bool ui_model3d_render_to_image_file(int buffer_id, const char *path, int width, int height, bool transparent, bool show_grid,
                                     bool wireframe, bool show_textures, bool unlit, int supersample) {
    Model3DSession *sess = editor_model3d_find(g_ui_editor, buffer_id);
    if (!sess) return false;
    const int s = supersample > 0 ? supersample : 1;
    const GfxCamera3D camera = m3d_build_camera(sess);
    unsigned char *pixels =
        m3d_render_frame_to_pixels(sess, camera, width * s, height * s, transparent, show_grid, wireframe, show_textures, unlit);
    pixels = m3d_box_downsample(pixels, width * s, height * s, width, height);
    const GfxImage img = {pixels, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    const bool ok = gfx_export_image(img, path);
    free(pixels);
    return ok;
}

// An object transform saved across one animation frame's render.
typedef struct M3dSavedTransform {
    int object_id;
    Model3DVec3 position, rotation_deg, scale;
} M3dSavedTransform;
typedef ARRAY(M3dSavedTransform) M3dSavedTransforms;
typedef ARRAY(Str) M3dFrames;

static bool m3d_fail(Str *out_error, const char *msg) {
    if (out_error) str_set(out_error, sv_from_cstr(msg));
    return false;
}

static void m3d_frames_free(M3dFrames *frames) {
    for (size_t i = 0; i < frames->len; i++) str_free(&frames->items[i]);
    array_free(frames);
}

bool ui_model3d_render_animation_to_video_file(int buffer_id, const char *path, int fps, int width, int height, int quality,
                                               bool show_grid, bool wireframe, bool show_textures, bool unlit, int supersample,
                                               Str *out_error) {
    Model3DSession *sess = editor_model3d_find(g_ui_editor, buffer_id);
    if (!sess) return m3d_fail(out_error, "not a 3D-modeler buffer");
    // MULTILIGHT_ANIMATION_PLAN.md Part B: a camera-only animation, an
    // object-only animation (a static camera, one or more moving objects),
    // or both together are all valid -- only reject if there's genuinely
    // nothing to animate.
    const bool has_camera_anim = sess->camera_keyframes.len >= 2;
    bool has_object_anim = false;
    for (size_t i = 0; i < sess->object_keyframes.len; i++) {
        if (sess->object_keyframes.items[i].keyframes.len >= 2) {
            has_object_anim = true;
            break;
        }
    }
    if (!has_camera_anim && !has_object_anim) {
        return m3d_fail(out_error, "scene has no animation (need >=2 camera keyframes, or >=2 keyframes on at least one object)");
    }
    if (fps <= 0) return m3d_fail(out_error, "fps must be positive");
    const int s = supersample > 0 ? supersample : 1;

    // Duration is the max end time across the camera track and every object
    // track; a shorter track holds its last value (the samplers clamp).
    float duration = has_camera_anim ? sess->camera_keyframes.items[sess->camera_keyframes.len - 1].time : 0.0f;
    for (size_t i = 0; i < sess->object_keyframes.len; i++) {
        const Model3DObjectKeyframes *kfs = &sess->object_keyframes.items[i].keyframes;
        if (kfs->len != 0) duration = m3d_maxf(duration, kfs->items[kfs->len - 1].time);
    }
    const int num_frames = m3d_maxi(1, (int)lroundf(duration * (float)fps) + 1);
    M3dFrames jpeg_frames = ARRAY_INIT;
    array_reserve(&jpeg_frames, (size_t)num_frames);
    M3dSavedTransforms saved = ARRAY_INIT;
    for (int i = 0; i < num_frames; i++) {
        const float t = (float)i / (float)fps;

        // The camera build reads the session's camera fields directly, so
        // substitute the sampled values, build, then restore: the live
        // viewport camera is never disturbed by an export. An object-only
        // animation keeps the live (static) camera.
        GfxCamera3D camera;
        if (has_camera_anim) {
            Model3DCameraKeyframe sample;
            memset(&sample, 0, sizeof sample);
            editor_model3d_sample_camera(sess, t, &sample);
            const Model3DVec3 saved_target = sess->camera_target;
            const float saved_yaw = sess->camera_yaw, saved_pitch = sess->camera_pitch, saved_distance = sess->camera_distance,
                        saved_fov = sess->camera_fov;
            sess->camera_target = sample.target;
            sess->camera_yaw = sample.yaw;
            sess->camera_pitch = sample.pitch;
            sess->camera_distance = sample.distance;
            sess->camera_fov = sample.fov;
            camera = m3d_build_camera(sess);
            sess->camera_target = saved_target;
            sess->camera_yaw = saved_yaw;
            sess->camera_pitch = saved_pitch;
            sess->camera_distance = saved_distance;
            sess->camera_fov = saved_fov;
        } else {
            camera = m3d_build_camera(sess);
        }

        // Same save/sample-write/render/restore shape, applied to every
        // animated object's transform.
        saved.len = 0;
        for (size_t k = 0; k < sess->object_keyframes.len; k++) {
            const Model3DObjectTrack *track = &sess->object_keyframes.items[k];
            if (track->keyframes.len < 2) continue;
            Model3DObject *obj = model3d_scene_find_object(&sess->scene, track->object_id);
            if (!obj) continue;
            const M3dSavedTransform st = {track->object_id, obj->position, obj->rotation_deg, obj->scale};
            array_push(&saved, st);
            Model3DObjectKeyframe sample;
            editor_model3d_object_keyframe_init(&sample);
            editor_model3d_sample_object(sess, track->object_id, t, &sample);
            obj->position = sample.position;
            obj->rotation_deg = sample.rotation_deg;
            obj->scale = sample.scale;
        }

        unsigned char *pixels = m3d_render_frame_to_pixels(sess, camera, width * s, height * s, /*transparent=*/false, show_grid,
                                                           wireframe, show_textures, unlit);
        pixels = m3d_box_downsample(pixels, width * s, height * s, width, height);

        for (size_t k = 0; k < saved.len; k++) {
            Model3DObject *obj = model3d_scene_find_object(&sess->scene, saved.items[k].object_id);
            if (!obj) continue;
            obj->position = saved.items[k].position;
            obj->rotation_deg = saved.items[k].rotation_deg;
            obj->scale = saved.items[k].scale;
        }

        Str frame_jpeg = STR_INIT;
        jpeg_encode(width, height, 4, pixels, width * 4, quality, &frame_jpeg);
        free(pixels);
        if (frame_jpeg.len == 0) {
            str_free(&frame_jpeg);
            array_free(&saved);
            m3d_frames_free(&jpeg_frames);
            return m3d_fail(out_error, "JPEG encode failed for a frame");
        }
        array_push(&jpeg_frames, frame_jpeg);
    }
    array_free(&saved);

    StrView *views = xmalloc((jpeg_frames.len ? jpeg_frames.len : 1) * sizeof *views);
    for (size_t i = 0; i < jpeg_frames.len; i++) views[i] = str_view(&jpeg_frames.items[i]);
    Str e = STR_INIT;
    const bool ok = mov_write_file(path, width, height, fps, 1, views, jpeg_frames.len, &e);
    if (!ok && out_error) str_set(out_error, str_view(&e));
    str_free(&e);
    free(views);
    m3d_frames_free(&jpeg_frames);
    return ok;
}

// ---- Prompts -----------------------------------------------------------------

// A NUL-terminated copy of a prompt answer.
static Str m3d_text(StrView text) { return str_from(text); }

static void m3d_prompt(const char *title, const char *default_text, void (*fn)(void *ctx, StrView text), const void *ctx, size_t size) {
    void *copy = xmalloc(size ? size : 1);
    if (size) memcpy(copy, ctx, size);
    const EditorPromptCallback cb = {fn, copy, free};
    editor_prompt_begin_native(g_ui_editor, title, default_text, cb);
}

static void m3d_notify(const char *msg, EditorNotifyLevel level) {
    editor_notify_push(g_ui_editor, sv_from_cstr(msg), level, sv_from_cstr(""), NULL, 0, 0, 0, false);
}

typedef struct M3dObjectCtx {
    int buffer_id, object_id;
} M3dObjectCtx;

static void m3d_save_as_done(void *ctx, StrView path) {
    (void)ctx;
    if (path.len == 0) return;
    Str p = m3d_text(path);
    editor_save_file(g_ui_editor, str_cstr(&p));
    str_free(&p);
}

static void m3d_render_image_done(void *ctx, StrView path) {
    const int buffer_id = *(const int *)ctx;
    if (path.len == 0) return;
    // Reads show_grid/wireframe/show_textures/unlit live (not captured when
    // the menu was drawn) so the render matches whatever the viewport looks
    // like at the moment the path prompt is confirmed.
    Model3DSession *s = editor_model3d_find(g_ui_editor, buffer_id);
    if (!s) return;
    Str p = m3d_text(path);
    const bool ok = ui_model3d_render_to_image_file(buffer_id, str_cstr(&p), 1024, 768, /*transparent=*/false, s->show_grid,
                                                    s->wireframe, s->show_textures, s->unlit, UI_MODEL3D_DEFAULT_SUPERSAMPLE);
    Str msg = STR_INIT;
    if (!ok) {
        str_appendf(&msg, "Failed to render \"%s\"", str_cstr(&p));
        m3d_notify(str_cstr(&msg), EDITOR_NOTIFY_ERROR);
    } else {
        str_appendf(&msg, "\"%s\" written", str_cstr(&p));
        m3d_notify(str_cstr(&msg), EDITOR_NOTIFY_INFO);
    }
    str_free(&msg);
    str_free(&p);
}

static void m3d_mirror_done(void *ctx, StrView text) {
    const M3dObjectCtx *c = ctx;
    if (text.len != 1) return;
    const char axis = (char)tolower((unsigned char)text.ptr[0]);
    if (axis != 'x' && axis != 'y' && axis != 'z') return;
    editor_model3d_duplicate_mirrored(g_ui_editor, c->buffer_id, c->object_id, axis);
}

static void m3d_radial_done(void *ctx, StrView text) {
    const M3dObjectCtx *c = ctx;
    int count = 0;
    char axis = 0;
    Str t = m3d_text(text);
    const int got = sscanf(str_cstr(&t), "%d %c", &count, &axis);
    str_free(&t);
    if (got != 2 || count < 2) return;
    axis = (char)tolower((unsigned char)axis);
    if (axis != 'x' && axis != 'y' && axis != 'z') return;
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_radial_array(g_ui_editor, c->buffer_id, c->object_id, count, axis, &out);
    array_free(&out);
}

// Extrude/Inset: the object, then the vertex indices captured at click time.
typedef struct M3dFacesCtx {
    int buffer_id, object_id;
    bool inset;
    size_t count;
} M3dFacesCtx;

static void m3d_faces_done(void *ctx, StrView text) {
    const M3dFacesCtx *c = ctx;
    const int *verts = (const int *)(c + 1);
    float amount = 0.0f;
    Str t = m3d_text(text);
    const bool parsed = ui_parse_float(str_cstr(&t), &amount);
    str_free(&t);
    if (!parsed) return;
    Model3DInts cap = {NULL, 0, 0};
    if (c->inset) editor_model3d_inset_faces(g_ui_editor, c->buffer_id, c->object_id, verts, c->count, amount, &cap);
    else editor_model3d_extrude_faces(g_ui_editor, c->buffer_id, c->object_id, verts, c->count, amount, &cap);
    Model3DSession *s2 = editor_model3d_find(g_ui_editor, c->buffer_id);
    if (s2) {
        array_free(&s2->vertex_selection);
        s2->vertex_selection = cap;
    } else {
        array_free(&cap);
    }
}

static void m3d_faces_prompt(int pane_id, int buffer_id, int object_id, const Model3DInts *verts, bool inset) {
    const size_t size = sizeof(M3dFacesCtx) + verts->len * sizeof(int);
    M3dFacesCtx *c = xmalloc(size);
    c->buffer_id = buffer_id;
    c->object_id = object_id;
    c->inset = inset;
    c->count = verts->len;
    if (verts->len) memcpy(c + 1, verts->items, verts->len * sizeof(int));
    editor_pane_focus(g_ui_editor, pane_id);
    // Unlike the 'e'/'i' hotkeys' fixed steps, prompts for an exact amount.
    const EditorPromptCallback cb = {m3d_faces_done, c, free};
    editor_prompt_begin_native(g_ui_editor, inset ? "Inset amount (0-1)" : "Extrude distance", inset ? "0.3" : "0.5", cb);
}

static void m3d_rename_done(void *ctx, StrView text) {
    const M3dObjectCtx *c = ctx;
    if (text.len != 0) editor_model3d_rename_object(g_ui_editor, c->buffer_id, c->object_id, text);
}

static void m3d_color_done(void *ctx, StrView text) {
    const M3dObjectCtx *c = ctx;
    float r, g, b;
    Str t = m3d_text(text);
    const int got = sscanf(str_cstr(&t), "%f %f %f", &r, &g, &b);
    str_free(&t);
    if (got == 3) {
        const Model3DColor color = {r, g, b, 1.0f};
        editor_model3d_set_material(g_ui_editor, c->buffer_id, c->object_id, color, false, 0.0f, false, 0.0f);
    }
}

static void m3d_texture_done(void *ctx, StrView text) {
    const M3dObjectCtx *c = ctx;
    editor_model3d_set_texture(g_ui_editor, c->buffer_id, c->object_id, text, 0);
}

// ---- Menu and button actions --------------------------------------------

typedef enum M3dAct {
    M3D_ACT_NEW,
    M3D_ACT_SAVE,
    M3D_ACT_SAVE_AS,
    M3D_ACT_RENDER_IMAGE,
    M3D_ACT_UNDO,
    M3D_ACT_REDO,
    M3D_ACT_DELETE,
    M3D_ACT_DELETE_CASCADE,
    M3D_ACT_DUPLICATE,
    M3D_ACT_DUPLICATE_CASCADE,
    M3D_ACT_DUPLICATE_MIRRORED,
    M3D_ACT_RADIAL_ARRAY,
    M3D_ACT_GROUP,
    M3D_ACT_CLEAR_PARENT,
    M3D_ACT_RECALC_NORMALS,
    M3D_ACT_MERGE_BY_DISTANCE,
    M3D_ACT_FLIP_NORMALS,
    M3D_ACT_ADD_CUBE,
    M3D_ACT_ADD_SPHERE,
    M3D_ACT_ADD_CYLINDER,
    M3D_ACT_ADD_CONE,
    M3D_ACT_ADD_PLANE,
    M3D_ACT_ADD_TORUS,
    M3D_ACT_ADD_WEDGE,
    M3D_ACT_TOGGLE_GRID,
    M3D_ACT_TOGGLE_WIREFRAME,
    M3D_ACT_TOGGLE_TEXTURES,
    M3D_ACT_TOGGLE_LIGHTING,
    M3D_ACT_FRAME_ALL,
    M3D_ACT_MERGE_VERTICES,
    M3D_ACT_SUBDIVIDE,
    M3D_ACT_EXTRUDE,
    M3D_ACT_INSET,
    M3D_ACT_MAKE_FACE,
    M3D_ACT_DISSOLVE_VERTEX,
    M3D_ACT_DELETE_VERTICES,
} M3dAct;

typedef struct M3dActCtx {
    int pane_id, buffer_id;
    M3dAct act;
} M3dActCtx;

// The selection copied first, as the edits below may change it.
static Model3DInts m3d_selection_copy(const Model3DSession *s) {
    Model3DInts ids = {NULL, 0, 0};
    m3d_ints_assign(&ids, s->selection.items, s->selection.len);
    return ids;
}

static void m3d_do(int pane_id, int buffer_id, M3dAct act) {
    EditorState *ed = g_ui_editor;
    Model3DSession *s = NULL;
    Model3DInts ids = {NULL, 0, 0};
    switch (act) {
        case M3D_ACT_NEW:
            editor_pane_focus(ed, pane_id);
            editor_model3d_new_scene(ed);
            break;
        case M3D_ACT_SAVE: {
            editor_pane_focus(ed, pane_id);
            Str name = STR_INIT;
            editor_buffer_filename(ed, buffer_id, &name);
            editor_save_file(ed, str_cstr(&name));
            str_free(&name);
            break;
        }
        case M3D_ACT_SAVE_AS: {
            editor_pane_focus(ed, pane_id);
            Str current = STR_INIT;
            editor_buffer_filename(ed, buffer_id, &current);
            m3d_prompt("Save scene as (.gltf)", str_cstr(&current), m3d_save_as_done, NULL, 0);
            str_free(&current);
            break;
        }
        case M3D_ACT_RENDER_IMAGE: {
            // Fixed 1024x768/opaque defaults (matching model.renderToImage's
            // own RPC defaults) rather than a multi-field dialog -- one
            // prompt, like Save As.
            editor_pane_focus(ed, pane_id);
            Str current = STR_INIT;
            editor_buffer_filename(ed, buffer_id, &current);
            size_t dir_len = 0;
            for (size_t i = current.len; i > 0; i--) {
                if (current.ptr[i - 1] == '/') {
                    dir_len = i;
                    break;
                }
            }
            Str def = STR_INIT;
            str_append_n(&def, current.ptr ? current.ptr : "", dir_len);
            str_append_cstr(&def, "render.png");
            m3d_prompt("Render to (.png)", str_cstr(&def), m3d_render_image_done, &buffer_id, sizeof buffer_id);
            str_free(&def);
            str_free(&current);
            break;
        }
        case M3D_ACT_UNDO: editor_model3d_undo(ed, buffer_id); break;
        case M3D_ACT_REDO: editor_model3d_redo(ed, buffer_id); break;
        case M3D_ACT_DELETE:
        case M3D_ACT_DELETE_CASCADE:
            // The cascade variant (Part XXIX/XXX) removes each selected
            // object's whole descendant subtree instead of un-parenting
            // direct children.
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL) break;
            ids = m3d_selection_copy(s);
            for (size_t i = 0; i < ids.len; i++)
                editor_model3d_delete_object(ed, buffer_id, ids.items[i], act == M3D_ACT_DELETE_CASCADE);
            break;
        case M3D_ACT_DUPLICATE:
        case M3D_ACT_DUPLICATE_CASCADE:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL) break;
            ids = m3d_selection_copy(s);
            for (size_t i = 0; i < ids.len; i++)
                editor_model3d_duplicate_object(ed, buffer_id, ids.items[i], act == M3D_ACT_DUPLICATE_CASCADE);
            break;
        case M3D_ACT_DUPLICATE_MIRRORED:
        case M3D_ACT_RADIAL_ARRAY: {
            // Single-object ops: only for exactly one selected object.
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len != 1) break;
            const M3dObjectCtx c = {buffer_id, s->selection.items[0]};
            editor_pane_focus(ed, pane_id);
            if (act == M3D_ACT_DUPLICATE_MIRRORED) m3d_prompt("Mirror axis (x/y/z)", "x", m3d_mirror_done, &c, sizeof c);
            else m3d_prompt("Count Axis (e.g. \"6 y\")", "6 y", m3d_radial_done, &c, sizeof c);
            break;
        }
        case M3D_ACT_GROUP:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len == 0) break;
            editor_model3d_group_objects(ed, buffer_id, s->selection.items, s->selection.len);
            break;
        case M3D_ACT_CLEAR_PARENT:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL) break;
            ids = m3d_selection_copy(s);
            for (size_t i = 0; i < ids.len; i++) editor_model3d_set_parent(ed, buffer_id, ids.items[i], -1);
            break;
        case M3D_ACT_RECALC_NORMALS:
            // No visible effect in this app's own viewport (its shaders never
            // read vertex normals) -- for a glTF export another tool shades.
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL) break;
            for (size_t i = 0; i < s->selection.len; i++) editor_model3d_recalculate_normals(ed, buffer_id, s->selection.items[i]);
            break;
        case M3D_ACT_MERGE_BY_DISTANCE:
            // Blender's own "Merge by Distance" default threshold (0.0001).
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL) break;
            for (size_t i = 0; i < s->selection.len; i++) editor_model3d_merge_by_distance(ed, buffer_id, s->selection.items[i], 0.0001f);
            break;
        case M3D_ACT_FLIP_NORMALS:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL) break;
            for (size_t i = 0; i < s->selection.len; i++) editor_model3d_flip_normals(ed, buffer_id, s->selection.items[i]);
            break;
        case M3D_ACT_ADD_CUBE: editor_model3d_add_primitive(ed, buffer_id, MODEL3D_PRIM_CUBE); break;
        case M3D_ACT_ADD_SPHERE: editor_model3d_add_primitive(ed, buffer_id, MODEL3D_PRIM_SPHERE); break;
        case M3D_ACT_ADD_CYLINDER: editor_model3d_add_primitive(ed, buffer_id, MODEL3D_PRIM_CYLINDER); break;
        case M3D_ACT_ADD_CONE: editor_model3d_add_primitive(ed, buffer_id, MODEL3D_PRIM_CONE); break;
        case M3D_ACT_ADD_PLANE: editor_model3d_add_primitive(ed, buffer_id, MODEL3D_PRIM_PLANE); break;
        case M3D_ACT_ADD_TORUS: editor_model3d_add_primitive(ed, buffer_id, MODEL3D_PRIM_TORUS); break;
        case M3D_ACT_ADD_WEDGE: editor_model3d_add_primitive(ed, buffer_id, MODEL3D_PRIM_WEDGE); break;
        case M3D_ACT_TOGGLE_GRID:
            if ((s = editor_model3d_find(ed, buffer_id)) != NULL) s->show_grid = !s->show_grid;
            break;
        case M3D_ACT_TOGGLE_WIREFRAME:
            if ((s = editor_model3d_find(ed, buffer_id)) != NULL) s->wireframe = !s->wireframe;
            break;
        case M3D_ACT_TOGGLE_TEXTURES:
            if ((s = editor_model3d_find(ed, buffer_id)) != NULL) s->show_textures = !s->show_textures;
            break;
        case M3D_ACT_TOGGLE_LIGHTING:
            if ((s = editor_model3d_find(ed, buffer_id)) != NULL) s->unlit = !s->unlit;
            break;
        case M3D_ACT_FRAME_ALL: editor_model3d_frame_all(ed, buffer_id); break;
        // Edit Mesh mode's items: each re-checks its hotkey's own guard
        // (editor_model3d_handle_input) and no-ops if unsatisfied.
        case M3D_ACT_MERGE_VERTICES:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len != 1 || s->vertex_selection.len < 2) break;
            editor_model3d_merge_vertices(ed, buffer_id, s->selection.items[0], s->vertex_selection.items, s->vertex_selection.len);
            s->vertex_selection.len = 0;
            break;
        case M3D_ACT_SUBDIVIDE: {
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len != 1 || s->vertex_selection.len < 3) break;
            Model3DInts out = {NULL, 0, 0};
            editor_model3d_subdivide_faces(ed, buffer_id, s->selection.items[0], s->vertex_selection.items, s->vertex_selection.len,
                                           &out);
            array_free(&out);
            s->vertex_selection.len = 0;
            break;
        }
        case M3D_ACT_EXTRUDE:
        case M3D_ACT_INSET:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len != 1 || s->vertex_selection.len < 3) break;
            m3d_faces_prompt(pane_id, buffer_id, s->selection.items[0], &s->vertex_selection, act == M3D_ACT_INSET);
            break;
        case M3D_ACT_MAKE_FACE:
            // Leaves vertex_selection untouched: nothing was added, removed
            // or reindexed (the 'f' hotkey's behaviour).
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len != 1 || s->vertex_selection.len < 3) break;
            editor_model3d_make_face(ed, buffer_id, s->selection.items[0], s->vertex_selection.items, s->vertex_selection.len);
            break;
        case M3D_ACT_DISSOLVE_VERTEX:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len != 1 || s->vertex_selection.len != 1) break;
            editor_model3d_dissolve_vertex(ed, buffer_id, s->selection.items[0], s->vertex_selection.items[0]);
            s->vertex_selection.len = 0;
            break;
        case M3D_ACT_DELETE_VERTICES:
            if ((s = editor_model3d_find(ed, buffer_id)) == NULL || s->selection.len != 1 || s->vertex_selection.len == 0) break;
            editor_model3d_delete_vertices(ed, buffer_id, s->selection.items[0], s->vertex_selection.items, s->vertex_selection.len);
            s->vertex_selection.len = 0;
            break;
    }
    array_free(&ids);
}

// A dropdown item: run it, then close the dropdown.
static void m3d_run_menu_item(void *ctx) {
    const M3dActCtx *c = ctx;
    m3d_do(c->pane_id, c->buffer_id, c->act);
    g_model3d_dropdown_open = -1;
}

typedef struct M3dMenuItem {
    const char *label;
    M3dAct act;
} M3dMenuItem;

typedef struct M3dMenu {
    const char *label;
    const M3dMenuItem *items;
    size_t count;
} M3dMenu;

static const M3dMenuItem kM3dFileItems[] = {
    {"New", M3D_ACT_NEW}, {"Save", M3D_ACT_SAVE}, {"Save As...", M3D_ACT_SAVE_AS}, {"Render Image...", M3D_ACT_RENDER_IMAGE}};
static const M3dMenuItem kM3dEditItems[] = {
    {"Undo", M3D_ACT_UNDO},
    {"Redo", M3D_ACT_REDO},
    {"Delete Selected", M3D_ACT_DELETE},
    {"Delete Selected (With Children)", M3D_ACT_DELETE_CASCADE},
    {"Duplicate Selected", M3D_ACT_DUPLICATE},
    {"Duplicate Selected (With Children)", M3D_ACT_DUPLICATE_CASCADE},
    {"Duplicate Mirrored...", M3D_ACT_DUPLICATE_MIRRORED},
    {"Radial Array...", M3D_ACT_RADIAL_ARRAY},
    {"Group Selected", M3D_ACT_GROUP},
    {"Clear Parent", M3D_ACT_CLEAR_PARENT},
    {"Recalculate Normals", M3D_ACT_RECALC_NORMALS},
    {"Merge by Distance", M3D_ACT_MERGE_BY_DISTANCE},
    {"Flip Normals", M3D_ACT_FLIP_NORMALS},
};
static const M3dMenuItem kM3dAddItems[] = {{"Cube", M3D_ACT_ADD_CUBE},   {"Sphere", M3D_ACT_ADD_SPHERE}, {"Cylinder", M3D_ACT_ADD_CYLINDER},
                                           {"Cone", M3D_ACT_ADD_CONE},   {"Plane", M3D_ACT_ADD_PLANE},   {"Torus", M3D_ACT_ADD_TORUS},
                                           {"Wedge", M3D_ACT_ADD_WEDGE}};
static const M3dMenuItem kM3dViewItems[] = {{"Toggle Grid", M3D_ACT_TOGGLE_GRID},
                                            {"Toggle Wireframe", M3D_ACT_TOGGLE_WIREFRAME},
                                            {"Toggle Textures", M3D_ACT_TOGGLE_TEXTURES},
                                            {"Toggle Lighting", M3D_ACT_TOGGLE_LIGHTING},
                                            {"Frame All", M3D_ACT_FRAME_ALL}};
// Only shown while in Edit Mesh mode -- mirrors Blender's mode-dependent
// menu bar. Every item was previously reachable only through a hotkey
// (m/s/e/i/f/Ctrl-X/Delete, editor_model3d_handle_input); the hotkeys stay
// the fast path, this is the discoverable one (MODEL3D_PLAN.md Part XXXI).
static const M3dMenuItem kM3dMeshItems[] = {{"Merge Vertices", M3D_ACT_MERGE_VERTICES},   {"Subdivide", M3D_ACT_SUBDIVIDE},
                                            {"Extrude Faces...", M3D_ACT_EXTRUDE},        {"Inset Faces...", M3D_ACT_INSET},
                                            {"Make Face", M3D_ACT_MAKE_FACE},             {"Dissolve Vertex", M3D_ACT_DISSOLVE_VERTEX},
                                            {"Delete Vertices", M3D_ACT_DELETE_VERTICES}};
#define M3D_COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void m3d_toggle_dropdown(void *ctx) {
    const int idx = (int)(intptr_t)ctx;
    g_model3d_dropdown_open = g_model3d_dropdown_open == idx ? -1 : idx;
}

typedef struct M3dToolCtx {
    int buffer_id;
    EditorModel3DTool tool;
} M3dToolCtx;

static void m3d_set_tool(void *ctx) {
    const M3dToolCtx *c = ctx;
    Model3DSession *s = editor_model3d_find(g_ui_editor, c->buffer_id);
    if (s) s->tool = c->tool;
}

typedef enum M3dToggle { M3D_TOGGLE_GRID, M3D_TOGGLE_WIREFRAME, M3D_TOGGLE_SNAP } M3dToggle;

static bool *m3d_toggle_field(Model3DSession *s, M3dToggle t) {
    switch (t) {
        case M3D_TOGGLE_GRID: return &s->show_grid;
        case M3D_TOGGLE_WIREFRAME: return &s->wireframe;
        case M3D_TOGGLE_SNAP: return &s->snap_enabled;
    }
    return &s->show_grid;
}

typedef struct M3dToggleCtx {
    int buffer_id;
    M3dToggle toggle;
} M3dToggleCtx;

static void m3d_flip_toggle(void *ctx) {
    const M3dToggleCtx *c = ctx;
    Model3DSession *s = editor_model3d_find(g_ui_editor, c->buffer_id);
    if (!s) return;
    bool *field = m3d_toggle_field(s, c->toggle);
    *field = !*field;
}

static void m3d_toggle_edit_mesh(void *ctx) {
    Model3DSession *s = editor_model3d_find(g_ui_editor, (int)(intptr_t)ctx);
    if (!s) return;
    s->mesh_edit_mode = !s->mesh_edit_mode;
    s->vertex_selection.len = 0;
}

static void m3d_add_cube(void *ctx) { editor_model3d_add_primitive(g_ui_editor, (int)(intptr_t)ctx, MODEL3D_PRIM_CUBE); }

typedef struct M3dVisibleCtx {
    int buffer_id, object_id;
    bool visible;  // the value to set
} M3dVisibleCtx;

static void m3d_set_visible(void *ctx) {
    const M3dVisibleCtx *c = ctx;
    editor_model3d_set_visible(g_ui_editor, c->buffer_id, c->object_id, c->visible);
}

typedef struct M3dRowCtx {
    int buffer_id, object_id;
    bool shift_held;  // as at draw time
} M3dRowCtx;

static void m3d_outliner_select(void *ctx) {
    const M3dRowCtx *c = ctx;
    Model3DSession *s = editor_model3d_find(g_ui_editor, c->buffer_id);
    if (!s) return;
    if (c->shift_held) m3d_ints_toggle(&s->selection, c->object_id);
    else m3d_ints_set_one(&s->selection, c->object_id);
}

// The Inspector's name: the context is a M3dObjectCtx followed by the name
// as it was drawn (NUL-terminated).
typedef struct M3dRenameClickCtx {
    int pane_id, buffer_id, object_id;
} M3dRenameClickCtx;

static void m3d_rename_click(void *ctx) {
    const M3dRenameClickCtx *c = ctx;
    const char *cur_name = (const char *)(c + 1);
    editor_pane_focus(g_ui_editor, c->pane_id);
    const M3dObjectCtx oc = {c->buffer_id, c->object_id};
    m3d_prompt("Rename object", cur_name, m3d_rename_done, &oc, sizeof oc);
}

// One Inspector number field (single selection): which transform part and
// component, the transform as drawn, and the field's value.
typedef enum M3dPart { M3D_PART_POSITION, M3D_PART_ROTATION, M3D_PART_SCALE } M3dPart;

typedef struct M3dNumberCtx {
    int pane_id, buffer_id, object_id;
    M3dPart part;
    int component;  // 0/1/2 = x/y/z
    Model3DVec3 cur;
    float value;
} M3dNumberCtx;

static void m3d_number_done(void *ctx, StrView text) {
    const M3dNumberCtx *c = ctx;
    float v = 0.0f;
    Str t = m3d_text(text);
    const bool parsed = ui_parse_float(str_cstr(&t), &v);
    str_free(&t);
    if (!parsed) return;
    Model3DVec3 next = c->cur;
    if (c->component == 0) next.x = v;
    else if (c->component == 1) next.y = v;
    else next.z = v;
    const Model3DVec3 none = {0.0f, 0.0f, 0.0f};
    editor_model3d_set_transform(g_ui_editor, c->buffer_id, c->object_id, c->part == M3D_PART_POSITION,
                                 c->part == M3D_PART_POSITION ? next : none, c->part == M3D_PART_ROTATION,
                                 c->part == M3D_PART_ROTATION ? next : none, c->part == M3D_PART_SCALE,
                                 c->part == M3D_PART_SCALE ? next : none);
}

static void m3d_number_click(void *ctx) {
    const M3dNumberCtx *c = ctx;
    editor_pane_focus(g_ui_editor, c->pane_id);
    char cur[32];
    snprintf(cur, sizeof(cur), "%g", (double)c->value);
    m3d_prompt("Value", cur, m3d_number_done, c, sizeof *c);
}

typedef struct M3dColorClickCtx {
    int pane_id, buffer_id, object_id;
    Model3DColor color;
} M3dColorClickCtx;

static void m3d_color_click(void *ctx) {
    const M3dColorClickCtx *c = ctx;
    editor_pane_focus(g_ui_editor, c->pane_id);
    char cur[64];
    snprintf(cur, sizeof(cur), "%.3g %.3g %.3g", (double)c->color.r, (double)c->color.g, (double)c->color.b);
    const M3dObjectCtx oc = {c->buffer_id, c->object_id};
    m3d_prompt("Color (r g b, 0-1)", cur, m3d_color_done, &oc, sizeof oc);
}

typedef struct M3dPaneObjectCtx {
    int pane_id, buffer_id, object_id;
} M3dPaneObjectCtx;

static void m3d_texture_click(void *ctx) {
    const M3dPaneObjectCtx *c = ctx;
    editor_pane_focus(g_ui_editor, c->pane_id);
    const M3dObjectCtx oc = {c->buffer_id, c->object_id};
    m3d_prompt("Texture image path (empty to clear)", "", m3d_texture_done, &oc, sizeof oc);
}

// A multi-selection delta field: the selection ids follow the struct.
typedef struct M3dDeltaCtx {
    int pane_id, buffer_id;
    char component;
    int mode;  // 0 = position (add), 1 = rotation (add), 2 = scale (multiply)
    size_t count;
} M3dDeltaCtx;

static void m3d_delta_done(void *ctx, StrView text) {
    const M3dDeltaCtx *c = ctx;
    const int *sel_ids = (const int *)(c + 1);
    float v = 0.0f;
    Str t = m3d_text(text);
    const bool parsed = ui_parse_float(str_cstr(&t), &v);
    str_free(&t);
    if (!parsed) return;
    const Model3DSession *cur_sess = editor_model3d_find(g_ui_editor, c->buffer_id);
    if (!cur_sess) return;
    ARRAY(Model3DTransformUpdate) updates = ARRAY_INIT;
    for (size_t i = 0; i < c->count; i++) {
        const int id = sel_ids[i];
        const Model3DObject *o = model3d_scene_find_object(&cur_sess->scene, id);
        if (!o) continue;
        Model3DTransformUpdate u;
        memset(&u, 0, sizeof u);
        u.object_id = id;
        if (c->mode == 0) {
            u.has_position = true;
            u.position = o->position;
            if (c->component == 'x') u.position.x += v;
            else if (c->component == 'y') u.position.y += v;
            else u.position.z += v;
        } else if (c->mode == 1) {
            u.has_rotation = true;
            u.rotation_deg = o->rotation_deg;
            if (c->component == 'x') u.rotation_deg.x += v;
            else if (c->component == 'y') u.rotation_deg.y += v;
            else u.rotation_deg.z += v;
        } else {
            u.has_scale = true;
            u.scale = o->scale;
            if (c->component == 'x') u.scale.x *= v;
            else if (c->component == 'y') u.scale.y *= v;
            else u.scale.z *= v;
        }
        array_push(&updates, u);
    }
    editor_model3d_set_transforms_batch(g_ui_editor, c->buffer_id, updates.items, updates.len);
    array_free(&updates);
}

static void m3d_delta_click(void *ctx) {
    const M3dDeltaCtx *c = ctx;
    editor_pane_focus(g_ui_editor, c->pane_id);
    const char *prompt_label = c->mode == 2 ? "Scale factor (x, applied to each selected object)" : "Delta (added to each selected object)";
    m3d_prompt(prompt_label, c->mode == 2 ? "1" : "0", m3d_delta_done, c, sizeof *c + c->count * sizeof(int));
}

// ---- The pane ---------------------------------------------------------------

typedef struct M3dInspector {
    int pane_id, buffer_id;
    GfxRectangle rect;
    float font_size;
    float iy;
} M3dInspector;

static void m3d_inspector_heading(M3dInspector *in, const char *text) {
    gfx_draw_text_ex(g_font, text, (GfxVector2){in->rect.x + 10.0f, in->iy}, in->font_size * 0.8f, 0, m3d_hl("MutedFg"));
    in->iy += in->font_size * 0.8f + 4.0f;
}

static void m3d_edit_number(M3dInspector *in, const char *label, int object_id, M3dPart part, int component, Model3DVec3 cur) {
    const float value = component == 0 ? cur.x : component == 1 ? cur.y : cur.z;
    gfx_draw_text_ex(g_font, label, (GfxVector2){in->rect.x + 10.0f, in->iy + 2.0f}, in->font_size * 0.85f, 0, m3d_hl("MutedFg"));
    const GfxRectangle field_rect = {in->rect.x + 30.0f, in->iy, in->rect.width - 40.0f, 20.0f};
    gfx_draw_rectangle_rec(field_rect, m3d_hl("Picker"));
    char buf[32];
    snprintf(buf, sizeof(buf), "%.3g", (double)value);
    gfx_draw_text_ex(g_font, buf, (GfxVector2){field_rect.x + 6.0f, field_rect.y + 2.0f}, in->font_size * 0.85f, 0, m3d_hl("Normal"));
    const M3dNumberCtx c = {in->pane_id, in->buffer_id, object_id, part, component, cur, value};
    ui_click_register(field_rect, ui_action_with_data(m3d_number_click, &c, sizeof c));
    in->iy += 22.0f;
}

static void m3d_edit_delta(M3dInspector *in, const char *label_text, char component, int mode, const Model3DInts *sel_ids) {
    gfx_draw_text_ex(g_font, label_text, (GfxVector2){in->rect.x + 10.0f, in->iy + 2.0f}, in->font_size * 0.85f, 0, m3d_hl("MutedFg"));
    const GfxRectangle field_rect = {in->rect.x + 30.0f, in->iy, in->rect.width - 40.0f, 20.0f};
    gfx_draw_rectangle_rec(field_rect, m3d_hl("Picker"));
    const char *placeholder = mode == 2 ? "x1" : "+0";
    gfx_draw_text_ex(g_font, placeholder, (GfxVector2){field_rect.x + 6.0f, field_rect.y + 2.0f}, in->font_size * 0.85f, 0,
                     m3d_hl("Normal"));
    const size_t size = sizeof(M3dDeltaCtx) + sel_ids->len * sizeof(int);
    M3dDeltaCtx *c = xmalloc(size);
    memset(c, 0, sizeof *c);
    c->pane_id = in->pane_id;
    c->buffer_id = in->buffer_id;
    c->component = component;
    c->mode = mode;
    c->count = sel_ids->len;
    if (sel_ids->len) memcpy(c + 1, sel_ids->items, sel_ids->len * sizeof(int));
    ui_click_register(field_rect, ui_action_with_data(m3d_delta_click, c, size));
    free(c);
    in->iy += 22.0f;
}

// The tool sidebar (left): icon buttons with hover tooltips in a 2-column
// grid -- the tools, then the Grid/Wireframe/Snap toggles and Edit Mesh.
static void m3d_draw_tool_sidebar(int buffer_id, Model3DSession *sess, GfxRectangle tool_sidebar, float font_size) {
    const GfxVector2 mouse = gfx_get_mouse_position();
    enum { kCols = 2 };
    const float kGap = 4.0f;
    const float bs = (tool_sidebar.width - kGap * (float)(kCols + 1)) / (float)kCols;
    const float grid_x = tool_sidebar.x + kGap;
    const float grid_y = tool_sidebar.y + 6.0f;
    const float icon_size = font_size * 1.15f;

    static const struct {
        EditorModel3DTool tool;
        int icon_codepoint;
        const char *tooltip;
    } kTools[] = {
        {EDITOR_MODEL3D_TOOL_SELECT, 0xf245, "Select"},     // nf-fa-mouse_pointer
        {EDITOR_MODEL3D_TOOL_MOVE, 0xf047, "Move"},         // nf-fa-arrows
        {EDITOR_MODEL3D_TOOL_ROTATE, 0xf021, "Rotate"},     // nf-fa-refresh
        {EDITOR_MODEL3D_TOOL_SCALE, 0xf065, "Scale"},       // nf-fa-expand
        {EDITOR_MODEL3D_TOOL_ORBIT_CAM, 0xf0ac, "Orbit"},   // nf-fa-globe
        {EDITOR_MODEL3D_TOOL_PAN_CAM, 0xf256, "Pan"},       // nf-fa-hand_paper_o
    };
    const int ntools = (int)M3D_COUNT(kTools);
    for (int idx = 0; idx < ntools; idx++) {
        const int col = idx % kCols, row = idx / kCols;
        const GfxRectangle rect = {grid_x + (float)col * (bs + kGap), grid_y + (float)row * (bs + kGap), bs, bs};
        const bool active_tool = sess->tool == kTools[idx].tool;
        const bool hovered = gfx_check_collision_point_rec(mouse, rect);
        if (active_tool) gfx_draw_rectangle_rounded(rect, 0.25f, 6, m3d_hl("AccentTint"));
        else if (hovered) gfx_draw_rectangle_rounded(rect, 0.25f, 6, m3d_hl("Picker"));
        m3d_draw_glyph_centered(kTools[idx].icon_codepoint, rect, icon_size, active_tool ? m3d_hl("Accent") : m3d_hl("Normal"));
        if (hovered) m3d_set_tooltip(kTools[idx].tooltip, rect);
        const M3dToolCtx tc = {buffer_id, kTools[idx].tool};
        ui_click_register(rect, ui_action_with_data(m3d_set_tool, &tc, sizeof tc));
    }
    const int tool_rows = (ntools + kCols - 1) / kCols;
    const float by = grid_y + (float)tool_rows * (bs + kGap) + 8.0f;

    // Grid/Wireframe/Snap toggles, plus "Edit Mesh" (Phase 3 vertex
    // editing) as a 4th slot in the same grid -- Edit Mesh alone needs a
    // guard (exactly one object selected) and a side effect on toggle
    // (clearing vertex_selection), so it stays a separate block.
    static const struct {
        int icon_codepoint;
        const char *tooltip;
        M3dToggle toggle;
    } kToggles[] = {
        {0xf00a, "Grid", M3D_TOGGLE_GRID},            // nf-fa-th
        {0xf1b2, "Wireframe", M3D_TOGGLE_WIREFRAME},  // nf-fa-cube
        {0xf05b, "Snap", M3D_TOGGLE_SNAP},            // nf-fa-crosshairs
    };
    int tidx = 0;
    for (; tidx < (int)M3D_COUNT(kToggles); tidx++) {
        const int col = tidx % kCols, row = tidx / kCols;
        const GfxRectangle rect = {grid_x + (float)col * (bs + kGap), by + (float)row * (bs + kGap), bs, bs};
        const bool on = *m3d_toggle_field(sess, kToggles[tidx].toggle);
        const bool hovered = gfx_check_collision_point_rec(mouse, rect);
        if (on) gfx_draw_rectangle_rounded(rect, 0.25f, 6, m3d_hl("AccentTint"));
        else if (hovered) gfx_draw_rectangle_rounded(rect, 0.25f, 6, m3d_hl("Picker"));
        m3d_draw_glyph_centered(kToggles[tidx].icon_codepoint, rect, icon_size, on ? m3d_hl("Accent") : m3d_hl("Normal"));
        if (hovered) m3d_set_tooltip(kToggles[tidx].tooltip, rect);
        const M3dToggleCtx tc = {buffer_id, kToggles[tidx].toggle};
        ui_click_register(rect, ui_action_with_data(m3d_flip_toggle, &tc, sizeof tc));
    }
    {
        const bool can_edit_mesh = sess->selection.len == 1;
        const int col = tidx % kCols, row = tidx / kCols;
        const GfxRectangle rect = {grid_x + (float)col * (bs + kGap), by + (float)row * (bs + kGap), bs, bs};
        const bool on = sess->mesh_edit_mode;
        const bool hovered = can_edit_mesh && gfx_check_collision_point_rec(mouse, rect);
        if (on) {
            GfxColor bg = m3d_hl("AccentTint");
            if (!can_edit_mesh) bg = gfx_fade(bg, 0.5f);
            gfx_draw_rectangle_rounded(rect, 0.25f, 6, bg);
        } else if (hovered) {
            gfx_draw_rectangle_rounded(rect, 0.25f, 6, m3d_hl("Picker"));
        }
        GfxColor fg = on ? m3d_hl("Accent") : m3d_hl("Normal");
        if (!can_edit_mesh) fg = gfx_fade(fg, 0.5f);
        m3d_draw_glyph_centered(0xf1b3, rect, icon_size, fg);  // nf-fa-cubes
        if (hovered) m3d_set_tooltip("Edit Mesh", rect);
        if (can_edit_mesh) ui_click_register(rect, (UiAction){m3d_toggle_edit_mesh, (void *)(intptr_t)buffer_id, NULL, NULL});
    }
}

// The right sidebar: Outliner (top half) + Inspector (bottom half).
static void m3d_draw_right_sidebar(int pane_id, int buffer_id, Model3DSession *sess, GfxRectangle sidebar, float font_size) {
    gfx_draw_rectangle_rec(sidebar, m3d_hl("MenuBar"));
    gfx_draw_line_ex((GfxVector2){sidebar.x, sidebar.y}, (GfxVector2){sidebar.x, sidebar.y + sidebar.height}, 1.0f, m3d_hl("Border"));

    const float outliner_h = sidebar.height * 0.5f;
    const GfxRectangle outliner = {sidebar.x, sidebar.y, sidebar.width, outliner_h};
    float oy = outliner.y + 8.0f;
    gfx_draw_text_ex(g_font, "Outliner", (GfxVector2){outliner.x + 10.0f, oy}, font_size, 0, m3d_hl("Normal"));
    const GfxRectangle add_rect = {outliner.x + outliner.width - 28.0f, outliner.y + 4.0f, 20.0f, 20.0f};
    gfx_draw_rectangle_rounded(add_rect, 0.3f, 6, m3d_hl("Picker"));
    {
        char glyph[4];
        const size_t n = utf8_encode(0xf067, glyph);  // nf-fa-plus
        const StrView gv = sv_make(glyph, n);
        const float add_gw = ui_measure_text(gv, font_size * 0.9f);
        ui_draw_text(gv,
                     (GfxVector2){add_rect.x + (add_rect.width - add_gw) / 2.0f, add_rect.y + (add_rect.height - font_size * 0.9f) / 2.0f},
                     font_size * 0.9f, m3d_hl("Normal"), false);
    }
    if (gfx_check_collision_point_rec(gfx_get_mouse_position(), add_rect)) m3d_set_tooltip("Add Cube", add_rect);
    ui_click_register(add_rect, (UiAction){m3d_add_cube, (void *)(intptr_t)buffer_id, NULL, NULL});
    oy += font_size + 6.0f;

    const GfxRectangle list_rect = {outliner.x, oy, outliner.width, m3d_maxf(0.0f, outliner.y + outliner.height - oy)};
    gfx_begin_scissor_mode((int)list_rect.x, (int)list_rect.y, (int)list_rect.width, (int)list_rect.height);
    const float row_h = 24.0f;
    float ry = oy;
    const bool shift_held = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    // Depth-indented so a group's children render nested under it.
    const float kOutlinerIndentPx = 14.0f;
    M3dOutlinerRows order = ARRAY_INIT;
    m3d_build_outliner_order(&sess->scene, &order);
    Str name = STR_INIT;
    Str probe = STR_INIT;
    for (size_t oi = 0; oi < order.len; oi++) {
        const Model3DObject *obj = model3d_scene_find_object(&sess->scene, order.items[oi].object_id);
        if (!obj) continue;
        const float indent = (float)order.items[oi].depth * kOutlinerIndentPx;
        const GfxRectangle row = {outliner.x, ry, outliner.width, row_h};
        const bool selected = m3d_ints_contains(&sess->selection, obj->id);
        if (selected) gfx_draw_rectangle_rec(row, m3d_hl("AccentTint"));
        const GfxRectangle vis_rect = {row.x + 6.0f + indent, row.y + (row_h - 16.0f) / 2.0f, 16.0f, 16.0f};
        gfx_draw_rectangle_lines_ex(vis_rect, 1.2f, m3d_hl("MutedFg"));
        if (obj->visible) {
            gfx_draw_line_ex((GfxVector2){vis_rect.x + 2.0f, vis_rect.y + 8.0f}, (GfxVector2){vis_rect.x + 14.0f, vis_rect.y + 8.0f}, 1.5f,
                             m3d_hl("Green"));
        }
        const int object_id = obj->id;
        const M3dVisibleCtx vc = {buffer_id, object_id, !obj->visible};
        ui_click_register(vis_rect, ui_action_with_data(m3d_set_visible, &vc, sizeof vc));
        const float name_x = vis_rect.x + vis_rect.width + 8.0f;
        const float name_w = m3d_maxf(0.0f, outliner.x + outliner.width - name_x - 8.0f);
        str_set(&name, str_view(&obj->name));
        // An ellipsis on truncation -- without one, two objects whose names
        // differ only past the cutoff render identically in a narrow sidebar
        // (MODEL3D_PLAN.md Part VII).
        bool truncated = false;
        for (;;) {
            if (name.len == 0) break;
            str_set(&probe, str_view(&name));
            str_append_cstr(&probe, "...");
            if (!(gfx_measure_text_ex(g_font, str_cstr(&probe), font_size * 0.85f, 0).x > name_w)) break;
            str_truncate(&name, name.len - 1);
            truncated = true;
        }
        if (truncated) str_append_cstr(&name, "...");
        gfx_draw_text_ex(g_font, str_cstr(&name), (GfxVector2){name_x, row.y + (row_h - font_size * 0.85f) / 2.0f}, font_size * 0.85f, 0,
                         selected ? m3d_hl("Accent") : m3d_hl("Normal"));
        const GfxRectangle name_rect = {name_x, row.y, name_w, row_h};
        const M3dRowCtx rc = {buffer_id, object_id, shift_held};
        ui_click_register(name_rect, ui_action_with_data(m3d_outliner_select, &rc, sizeof rc));
        ry += row_h;
    }
    str_free(&probe);
    str_free(&name);
    array_free(&order);
    gfx_end_scissor_mode();

    // --- Inspector (bottom half) ---
    M3dInspector in = {pane_id, buffer_id, {sidebar.x, sidebar.y + outliner_h, sidebar.width, sidebar.height - outliner_h}, font_size, 0.0f};
    gfx_draw_line_ex((GfxVector2){in.rect.x, in.rect.y}, (GfxVector2){in.rect.x + in.rect.width, in.rect.y}, 1.0f, m3d_hl("Border"));
    in.iy = in.rect.y + 8.0f;
    gfx_draw_text_ex(g_font, "Inspector", (GfxVector2){in.rect.x + 10.0f, in.iy}, font_size, 0, m3d_hl("Normal"));
    in.iy += font_size + 8.0f;
    if (sess->selection.len == 1) {
        const Model3DObject *obj = model3d_scene_find_object(&sess->scene, sess->selection.items[0]);
        if (obj) {
            const int object_id = obj->id;
            const Model3DVec3 cur_pos = obj->position, cur_rot = obj->rotation_deg, cur_scale = obj->scale;
            const Model3DColor cur_color = obj->color;

            const GfxRectangle name_click = {in.rect.x + 10.0f, in.iy, in.rect.width - 20.0f, font_size + 6.0f};
            {
                Str cur_name = str_from(str_view(&obj->name));
                gfx_draw_text_ex(g_font, str_cstr(&cur_name), (GfxVector2){name_click.x, name_click.y}, font_size * 0.95f, 0,
                                 m3d_hl("Normal"));
                const size_t size = sizeof(M3dRenameClickCtx) + cur_name.len + 1;
                M3dRenameClickCtx *rc = xmalloc(size);
                rc->pane_id = pane_id;
                rc->buffer_id = buffer_id;
                rc->object_id = object_id;
                memcpy(rc + 1, str_cstr(&cur_name), cur_name.len + 1);
                ui_click_register(name_click, ui_action_with_data(m3d_rename_click, rc, size));
                free(rc);
                str_free(&cur_name);
            }
            in.iy += font_size + 10.0f;

            m3d_inspector_heading(&in, "Position");
            m3d_edit_number(&in, "X", object_id, M3D_PART_POSITION, 0, cur_pos);
            m3d_edit_number(&in, "Y", object_id, M3D_PART_POSITION, 1, cur_pos);
            m3d_edit_number(&in, "Z", object_id, M3D_PART_POSITION, 2, cur_pos);
            in.iy += 4.0f;
            m3d_inspector_heading(&in, "Rotation");
            m3d_edit_number(&in, "X", object_id, M3D_PART_ROTATION, 0, cur_rot);
            m3d_edit_number(&in, "Y", object_id, M3D_PART_ROTATION, 1, cur_rot);
            m3d_edit_number(&in, "Z", object_id, M3D_PART_ROTATION, 2, cur_rot);
            in.iy += 4.0f;
            m3d_inspector_heading(&in, "Scale");
            m3d_edit_number(&in, "X", object_id, M3D_PART_SCALE, 0, cur_scale);
            m3d_edit_number(&in, "Y", object_id, M3D_PART_SCALE, 1, cur_scale);
            m3d_edit_number(&in, "Z", object_id, M3D_PART_SCALE, 2, cur_scale);
            in.iy += 4.0f;
            m3d_inspector_heading(&in, "Color");
            const GfxRectangle color_rect = {in.rect.x + 10.0f, in.iy, in.rect.width - 20.0f, 20.0f};
            gfx_draw_rectangle_rec(color_rect,
                                   (GfxColor){m3d_unit_byte(cur_color.r), m3d_unit_byte(cur_color.g), m3d_unit_byte(cur_color.b), 255});
            gfx_draw_rectangle_lines_ex(color_rect, 1.0f, m3d_hl("Border"));
            const M3dColorClickCtx cc = {pane_id, buffer_id, object_id, cur_color};
            ui_click_register(color_rect, ui_action_with_data(m3d_color_click, &cc, sizeof cc));
            in.iy += 24.0f + 8.0f;
            m3d_inspector_heading(&in, "Texture");
            const GfxRectangle tex_rect = {in.rect.x + 10.0f, in.iy, in.rect.width - 20.0f, 20.0f};
            gfx_draw_rectangle_rec(tex_rect, m3d_hl("Picker"));
            const int cur_texture_index = obj->texture_index;
            Str tex_label = STR_INIT;
            if (cur_texture_index >= 0 && cur_texture_index < (int)sess->scene.textures.len) {
                str_set(&tex_label, str_view(&sess->scene.textures.items[(size_t)cur_texture_index].name));
            } else {
                str_set(&tex_label, sv_from_cstr("(none -- click to set)"));
            }
            gfx_draw_text_ex(g_font, str_cstr(&tex_label), (GfxVector2){tex_rect.x + 6.0f, tex_rect.y + 2.0f}, font_size * 0.85f, 0,
                             m3d_hl("Normal"));
            str_free(&tex_label);
            const M3dPaneObjectCtx tc = {pane_id, buffer_id, object_id};
            ui_click_register(tex_rect, ui_action_with_data(m3d_texture_click, &tc, sizeof tc));
        }
    } else if (sess->selection.len > 1) {
        // Multi-select: every field is a *relative* edit applied to each
        // selected object's own current value (position/rotation add a
        // delta, scale multiplies), prompted from a neutral placeholder.
        // Each object's live transform is read at apply time, and the
        // edits go through one transforms batch (one undo step per object).
        char label[64];
        snprintf(label, sizeof label, "%zu objects selected", sess->selection.len);
        gfx_draw_text_ex(g_font, label, (GfxVector2){in.rect.x + 10.0f, in.iy}, font_size * 0.9f, 0, m3d_hl("MutedFg"));
        in.iy += font_size * 0.9f + 10.0f;

        Model3DInts sel_ids = m3d_selection_copy(sess);
        m3d_inspector_heading(&in, "Move by");
        m3d_edit_delta(&in, "X", 'x', 0, &sel_ids);
        m3d_edit_delta(&in, "Y", 'y', 0, &sel_ids);
        m3d_edit_delta(&in, "Z", 'z', 0, &sel_ids);
        in.iy += 4.0f;
        m3d_inspector_heading(&in, "Rotate by (deg)");
        m3d_edit_delta(&in, "X", 'x', 1, &sel_ids);
        m3d_edit_delta(&in, "Y", 'y', 1, &sel_ids);
        m3d_edit_delta(&in, "Z", 'z', 1, &sel_ids);
        in.iy += 4.0f;
        m3d_inspector_heading(&in, "Scale by (factor)");
        m3d_edit_delta(&in, "X", 'x', 2, &sel_ids);
        m3d_edit_delta(&in, "Y", 'y', 2, &sel_ids);
        m3d_edit_delta(&in, "Z", 'z', 2, &sel_ids);
        array_free(&sel_ids);
    } else {
        gfx_draw_text_ex(g_font, "No selection", (GfxVector2){in.rect.x + 10.0f, in.iy}, font_size * 0.9f, 0, m3d_hl("MutedFg"));
    }
}

static bool m3d_shift_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT); }

// The view-plane basis (right, up) of `camera`.
static void m3d_view_basis(GfxCamera3D camera, GfxVector3 *right, GfxVector3 *up) {
    const GfxVector3 forward = gfx_vector3_normalize(gfx_vector3_subtract(camera.target, camera.position));
    *right = gfx_vector3_normalize(gfx_vector3_cross_product(forward, camera.up));
    *up = gfx_vector3_cross_product(*right, forward);
}

// Click-to-select (Select tool only): every visible object whose bounding
// box the ray hits; one hit is used as is, several are resolved with an
// exact per-triangle test, falling back to the nearest box if every exact
// test misses.
static void m3d_click_select(Model3DSession *sess, GfxRay ray, const M3dMeshArray *gpu_meshes) {
    typedef struct BoxHit {
        int object_id;
        float box_distance;
        int mesh_index;
    } BoxHit;
    ARRAY(BoxHit) box_hits = ARRAY_INIT;
    for (size_t i = 0; i < sess->scene.objects.len; i++) {
        const Model3DObject *obj = &sess->scene.objects.items[i];
        if (!obj->visible) continue;
        const GfxRayCollision hit = gfx_get_ray_collision_box(ray, m3d_world_bounds(&sess->scene, obj));
        if (hit.hit) {
            const BoxHit bh = {obj->id, hit.distance, obj->mesh_index};
            array_push(&box_hits, bh);
        }
    }
    int best_id = -1;
    if (box_hits.len == 1) {
        best_id = box_hits.items[0].object_id;
    } else if (box_hits.len > 1) {
        float best_dist = FLT_MAX;
        for (size_t i = 0; i < box_hits.len; i++) {
            const BoxHit *bh = &box_hits.items[i];
            const Model3DObject *obj = model3d_scene_find_object(&sess->scene, bh->object_id);
            if (!obj || bh->mesh_index < 0 || bh->mesh_index >= (int)gpu_meshes->len) continue;
            const GfxRayCollision mesh_hit = gfx_get_ray_collision_mesh(ray, gpu_meshes->items[(size_t)bh->mesh_index], m3d_object_matrix(obj));
            if (mesh_hit.hit && mesh_hit.distance < best_dist) {
                best_dist = mesh_hit.distance;
                best_id = bh->object_id;
            }
        }
        if (best_id < 0) {
            float best_box_dist = FLT_MAX;
            for (size_t i = 0; i < box_hits.len; i++) {
                if (box_hits.items[i].box_distance < best_box_dist) {
                    best_box_dist = box_hits.items[i].box_distance;
                    best_id = box_hits.items[i].object_id;
                }
            }
        }
    }
    array_free(&box_hits);
    const bool shift = m3d_shift_down();
    if (best_id >= 0) {
        if (shift) m3d_ints_toggle(&sess->selection, best_id);
        else m3d_ints_set_one(&sess->selection, best_id);
    } else if (!shift) {
        sess->selection.len = 0;
    }
}

static Model3DVec3 m3d_snap3(Model3DVec3 v, float step) { return (Model3DVec3){m3d_snap(v.x, step), m3d_snap(v.y, step), m3d_snap(v.z, step)}; }

// Snapped scale, never zero or negative.
static Model3DVec3 m3d_snap_scale(Model3DVec3 v) {
    Model3DVec3 s = m3d_snap3(v, M3D_SCALE_SNAP_STEP);
    if (s.x <= 0.0f) s.x = M3D_SCALE_SNAP_STEP;
    if (s.y <= 0.0f) s.y = M3D_SCALE_SNAP_STEP;
    if (s.z <= 0.0f) s.z = M3D_SCALE_SNAP_STEP;
    return s;
}

void ui_model3d_draw_pane(int pane_id, int buffer_id, Model3DSession *sess, float x, float y, float w, float h, bool is_active) {
    EditorState *ed = g_ui_editor;
    const float font_size = ui_menu_font_size();
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, m3d_hl("NormalBg"));

    // --- Menubar ---
    const GfxRectangle menubar = {x, y, w, UI_MODEL3D_MENUBAR_H};
    gfx_draw_rectangle_rec(menubar, m3d_hl("MenuBar"));
    M3dMenu menus[5] = {
        {"File", kM3dFileItems, M3D_COUNT(kM3dFileItems)},
        {"Edit", kM3dEditItems, M3D_COUNT(kM3dEditItems)},
        {"Add", kM3dAddItems, M3D_COUNT(kM3dAddItems)},
        {"View", kM3dViewItems, M3D_COUNT(kM3dViewItems)},
        {"Mesh", kM3dMeshItems, M3D_COUNT(kM3dMeshItems)},
    };
    const size_t nmenus = sess->mesh_edit_mode ? 5 : 4;

    float menu_x = x;
    float menu_starts[5] = {0};
    for (size_t i = 0; i < nmenus; i++) {
        const float mw = gfx_measure_text_ex(g_font, menus[i].label, font_size, 0).x + 16.0f;
        menu_starts[i] = menu_x;
        const GfxRectangle item_rect = {menu_x, y, mw, UI_MODEL3D_MENUBAR_H};
        const bool open = g_model3d_dropdown_open == (int)i;
        if (open) gfx_draw_rectangle_rec(item_rect, m3d_hl("MenuHighlight"));
        gfx_draw_text_ex(g_font, menus[i].label, (GfxVector2){menu_x + 8.0f, y + (UI_MODEL3D_MENUBAR_H - font_size) / 2.0f}, font_size, 0,
                         m3d_hl("MenuBarFg"));
        ui_click_register(item_rect, (UiAction){m3d_toggle_dropdown, (void *)(intptr_t)(int)i, NULL, NULL});
        menu_x += mw;
    }
    // The dropdown's item regions are registered here, before whatever is
    // visually underneath them (first match wins), and the dropdown is
    // drawn at the very end, on top of everything else in the pane.
    const bool dropdown_open = g_model3d_dropdown_open >= 0 && g_model3d_dropdown_open < (int)nmenus;
    float dd_x = 0.0f, dd_y = 0.0f, dd_w = 0.0f, dd_h = 0.0f, dd_item_h = 0.0f;
    if (dropdown_open) {
        const M3dMenu *menu = &menus[(size_t)g_model3d_dropdown_open];
        dd_x = menu_starts[(size_t)g_model3d_dropdown_open];
        dd_y = y + UI_MODEL3D_MENUBAR_H;
        for (size_t i = 0; i < menu->count; i++) dd_w = m3d_maxf(dd_w, gfx_measure_text_ex(g_font, menu->items[i].label, font_size, 0).x);
        dd_w += 24.0f;
        dd_item_h = font_size + 12.0f;
        dd_h = dd_item_h * (float)menu->count;
        for (size_t i = 0; i < menu->count; i++) {
            const GfxRectangle item_rect = {dd_x, dd_y + (float)i * dd_item_h, dd_w, dd_item_h};
            const M3dActCtx c = {pane_id, buffer_id, menu->items[i].act};
            ui_click_register(item_rect, ui_action_with_data(m3d_run_menu_item, &c, sizeof c));
        }
    }

    const float content_y = y + UI_MODEL3D_MENUBAR_H;
    const float content_h = h - UI_MODEL3D_MENUBAR_H;

    // A .blend source converts on a background job; while it runs the scene
    // is empty, so skip the sidebars and viewport and show the status
    // centered instead (the menubar above still works).
    if (sess->blend_import_pending) {
        gfx_draw_rectangle((int)x, (int)content_y, (int)w, (int)content_h, m3d_hl("NormalBg"));
        const char *msg = sess->blend_import_status.len == 0 ? "Converting via Blender..." : str_cstr(&sess->blend_import_status);
        const GfxVector2 msg_size = gfx_measure_text_ex(g_font, msg, font_size, 0);
        gfx_draw_text_ex(g_font, msg, (GfxVector2){x + (w - msg_size.x) / 2.0f, content_y + (content_h - msg_size.y) / 2.0f}, font_size, 0,
                         m3d_hl("Normal"));
        return;
    }

    // --- Tool sidebar (left) ---
    const GfxRectangle tool_sidebar = {x, content_y, UI_MODEL3D_TOOL_SIDEBAR_W, content_h};
    gfx_draw_rectangle_rec(tool_sidebar, m3d_hl("MenuBar"));
    gfx_draw_line_ex((GfxVector2){tool_sidebar.x + tool_sidebar.width, tool_sidebar.y},
                     (GfxVector2){tool_sidebar.x + tool_sidebar.width, tool_sidebar.y + tool_sidebar.height}, 1.0f, m3d_hl("Border"));
    m3d_draw_tool_sidebar(buffer_id, sess, tool_sidebar, font_size);

    // --- Right sidebar: Outliner (top half) + Inspector (bottom half) ---
    const float sidebar_w = (w - UI_MODEL3D_TOOL_SIDEBAR_W - UI_MODEL3D_SIDEBAR_W > 200.0f) ? UI_MODEL3D_SIDEBAR_W : 0.0f;
    const GfxRectangle sidebar = {x + w - sidebar_w, content_y, sidebar_w, content_h};
    if (sidebar_w > 0.0f) m3d_draw_right_sidebar(pane_id, buffer_id, sess, sidebar, font_size);

    // Defensive: if the selection stopped being exactly one object since
    // mesh_edit_mode was turned on, there's no single mesh to edit -- drop
    // back to object mode rather than misapply a stale vertex index.
    if (sess->mesh_edit_mode && sess->selection.len != 1) {
        sess->mesh_edit_mode = false;
        sess->vertex_selection.len = 0;
    }

    // --- Viewport ---
    const GfxRectangle viewport = {x + UI_MODEL3D_TOOL_SIDEBAR_W, content_y, w - UI_MODEL3D_TOOL_SIDEBAR_W - sidebar_w, content_h};
    if (viewport.width > 0.0f && viewport.height > 0.0f) {
        const int vw = (int)viewport.width, vh = (int)viewport.height;
        editor_model3d_resize_viewport(ed, buffer_id, vw, vh);
        const GfxCamera3D camera = m3d_build_camera(sess);
        const GfxRenderTexture2D *rt = m3d_get_or_create_render_texture(buffer_id, vw, vh);
        M3dMeshArray *gpu_meshes = m3d_get_or_build_meshes(buffer_id, &sess->scene, sess->scene_generation);
        M3dTextureArray *gpu_textures = m3d_get_or_build_textures(buffer_id, &sess->scene, sess->scene_generation);
        m3d_ensure_default_material();

        // Gizmo geometry, computed once so the draw and the hit-test/drag
        // code agree exactly. Only for a single-object selection with
        // Move/Scale/Rotate, and never in mesh_edit_mode.
        bool show_gizmo = !sess->mesh_edit_mode &&
                          (sess->tool == EDITOR_MODEL3D_TOOL_MOVE || sess->tool == EDITOR_MODEL3D_TOOL_SCALE ||
                           sess->tool == EDITOR_MODEL3D_TOOL_ROTATE) &&
                          sess->selection.len == 1;
        GfxVector3 gizmo_origin = {0, 0, 0};
        float gizmo_len = 0.0f;
        const GfxVector3 gizmo_axis_dir[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        if (show_gizmo) {
            const Model3DObject *gizmo_obj = model3d_scene_find_object(&sess->scene, sess->selection.items[0]);
            show_gizmo = gizmo_obj != NULL;
            if (show_gizmo) {
                gizmo_origin = m3d_v3(gizmo_obj->position);
                gizmo_len = m3d_gizmo_length(sess->camera_distance);
            }
        }

        m3d_run_shadow_pass(sess, gpu_meshes);

        gfx_begin_texture_mode(*rt);
        gfx_clear_background(m3d_hl("NormalBg"));
        gfx_begin_mode_3d(camera, 0, 0);
        if (sess->show_grid) gfx_draw_grid(20, 1.0f);
        if (sess->wireframe) gfx_enable_wire_mode();
        gfx_set_unlit_mode(sess->unlit);
        int nlights = 0;
        GfxSceneLight *live_scene_lights = m3d_build_scene_lights(&sess->scene, &nlights);
        gfx_set_scene_lights(live_scene_lights, nlights);
        free(live_scene_lights);
        m3d_draw_objects(sess, gpu_meshes, gpu_textures, sess->show_textures);
        gfx_set_unlit_mode(false);
        if (sess->wireframe) gfx_disable_wire_mode();
        for (size_t i = 0; i < sess->selection.len; i++) {
            const Model3DObject *sel_obj = model3d_scene_find_object(&sess->scene, sess->selection.items[i]);
            if (!sel_obj) continue;
            gfx_draw_bounding_box(m3d_world_bounds(&sess->scene, sel_obj), m3d_hl("Accent"));
        }
        // Phase 3 vertex editing: a small marker per vertex of the one
        // selected object instead of the object gizmo, sized off the camera
        // distance. The world positions are kept for hit-testing below.
        ARRAY(GfxVector3) edit_vertex_world = ARRAY_INIT;
        if (sess->mesh_edit_mode && sess->selection.len == 1) {
            const Model3DObject *edit_obj = model3d_scene_find_object(&sess->scene, sess->selection.items[0]);
            if (edit_obj && edit_obj->mesh_index >= 0 && edit_obj->mesh_index < (int)sess->scene.meshes.len) {
                const Model3DMesh *md = &sess->scene.meshes.items[(size_t)edit_obj->mesh_index];
                const GfxMatrix mat = m3d_object_matrix(edit_obj);
                const float point_radius = m3d_clampf(sess->camera_distance * 0.012f, 0.01f, 0.5f);
                const int vcount = (int)(md->positions.len / 3);
                array_reserve(&edit_vertex_world, (size_t)vcount);
                for (int v = 0; v < vcount; v++) {
                    const GfxVector3 local = {md->positions.items[(size_t)v * 3 + 0], md->positions.items[(size_t)v * 3 + 1],
                                              md->positions.items[(size_t)v * 3 + 2]};
                    const GfxVector3 world = gfx_vector3_transform(local, mat);
                    array_push(&edit_vertex_world, world);
                    const bool selected = m3d_ints_contains(&sess->vertex_selection, v);
                    gfx_draw_sphere(world, point_radius, selected ? kM3dYellow : m3d_hl("Accent"));
                }
            }
        } else if (show_gizmo) {
            // Drawn last (no depth consideration) so the handles stay
            // clickable/visible even through the object's own geometry.
            static const GfxColor kAxisColor[3] = {GFX_RED_INIT, GFX_GREEN_INIT, GFX_BLUE_INIT};
            for (int i = 0; i < 3; i++) {
                const bool active_axis = g_model3d_gizmo_drag.active && g_model3d_gizmo_drag.buffer_id == buffer_id && g_model3d_gizmo_drag.axis == i;
                const GfxColor c = active_axis ? kM3dYellow : kAxisColor[i];
                if (sess->tool == EDITOR_MODEL3D_TOOL_ROTATE) {
                    GfxVector3 u, v;
                    m3d_gizmo_ring_basis(i, &u, &v);
                    m3d_draw_gizmo_ring(gizmo_origin, gizmo_len, u, v, c);
                    continue;
                }
                const GfxVector3 tip = gfx_vector3_add(gizmo_origin, gfx_vector3_scale(gizmo_axis_dir[i], gizmo_len));
                const GfxVector3 shaft_end = gfx_vector3_add(gizmo_origin, gfx_vector3_scale(gizmo_axis_dir[i], gizmo_len * 0.85f));
                gfx_draw_line_3d(gizmo_origin, shaft_end, c);
                if (sess->tool == EDITOR_MODEL3D_TOOL_MOVE) {
                    gfx_draw_cylinder_ex(shaft_end, tip, gizmo_len * 0.06f, 0.0f, 8, c);  // arrowhead cone
                } else {
                    gfx_draw_cube(tip, gizmo_len * 0.12f, gizmo_len * 0.12f, gizmo_len * 0.12f, c);  // scale handle
                }
            }
        }
        gfx_end_mode_3d();
        gfx_end_texture_mode();

        gfx_begin_scissor_mode((int)viewport.x, (int)viewport.y, (int)viewport.width, (int)viewport.height);
        gfx_draw_texture_rec(rt->texture, (GfxRectangle){0, 0, (float)rt->texture.width, -(float)rt->texture.height},
                             (GfxVector2){viewport.x, viewport.y}, kM3dWhite);

        const GfxVector2 mouse = gfx_get_mouse_position();
        const bool mouse_in_viewport = gfx_check_collision_point_rec(mouse, viewport);
        const GfxVector2 local_mouse = {mouse.x - viewport.x, mouse.y - viewport.y};

        // Orbit: OrbitCam tool + left-drag, or middle-drag with any tool.
        // Pan: PanCam tool + left-drag, or right-drag with any tool.
        const bool want_orbit =
            is_active && mouse_in_viewport &&
            ((sess->tool == EDITOR_MODEL3D_TOOL_ORBIT_CAM && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) ||
             gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE));
        const bool want_pan = is_active && mouse_in_viewport &&
                              ((sess->tool == EDITOR_MODEL3D_TOOL_PAN_CAM && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) ||
                               gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT));
        if (want_orbit || want_pan) {
            const Model3DCameraDragState d = {true,           want_orbit ? false : true, buffer_id, mouse.x, mouse.y, sess->camera_yaw,
                                              sess->camera_pitch, sess->camera_target};
            g_model3d_camera_drag = d;
        }
        if (g_model3d_camera_drag.active && g_model3d_camera_drag.buffer_id == buffer_id) {
            const bool still_down = g_model3d_camera_drag.panning
                                        ? (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_RIGHT) ||
                                           (sess->tool == EDITOR_MODEL3D_TOOL_PAN_CAM && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)))
                                        : (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_MIDDLE) ||
                                           (sess->tool == EDITOR_MODEL3D_TOOL_ORBIT_CAM && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)));
            if (still_down) {
                const float dxp = mouse.x - g_model3d_camera_drag.start_mouse_x;
                const float dyp = mouse.y - g_model3d_camera_drag.start_mouse_y;
                if (g_model3d_camera_drag.panning) {
                    GfxVector3 right, up;
                    m3d_view_basis(camera, &right, &up);
                    const float pan_scale = sess->camera_distance * 0.0015f;
                    const GfxVector3 start = m3d_v3(g_model3d_camera_drag.start_target);
                    const GfxVector3 delta = gfx_vector3_add(gfx_vector3_scale(right, -dxp * pan_scale), gfx_vector3_scale(up, dyp * pan_scale));
                    const GfxVector3 new_target = gfx_vector3_add(start, delta);
                    sess->camera_target = (Model3DVec3){new_target.x, new_target.y, new_target.z};
                } else {
                    sess->camera_yaw = g_model3d_camera_drag.start_yaw - dxp * 0.3f;
                    sess->camera_pitch = m3d_clampf(g_model3d_camera_drag.start_pitch - dyp * 0.3f, -89.0f, 89.0f);
                }
            } else {
                g_model3d_camera_drag.active = false;
            }
        }

        // Click-to-select (Select tool only -- Move/Rotate/Scale interpret
        // any viewport drag as a transform of the current selection).
        if (is_active && mouse_in_viewport && !sess->mesh_edit_mode && sess->tool == EDITOR_MODEL3D_TOOL_SELECT &&
            gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            m3d_click_select(sess, gfx_get_screen_to_world_ray_ex(local_mouse, camera, vw, vh), gpu_meshes);
        }

        // Phase 3 vertex editing: click-to-select + drag-to-move vertices
        // (screen-projected nearest within tolerance, shift toggles,
        // view-plane drag), or a rubber-band box when the press misses.
        if (sess->mesh_edit_mode && sess->selection.len == 1 && edit_vertex_world.len != 0) {
            const Model3DObject *edit_obj = model3d_scene_find_object(&sess->scene, sess->selection.items[0]);
            if (is_active && mouse_in_viewport && edit_obj && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
                float best_px = 12.0f;  // hit-test tolerance, screen pixels
                int hit_vertex = -1;
                for (size_t v = 0; v < edit_vertex_world.len; v++) {
                    const GfxVector2 p = gfx_get_world_to_screen_ex(edit_vertex_world.items[v], camera, vw, vh);
                    const float d = gfx_vector2_distance(local_mouse, p);
                    if (d < best_px) {
                        best_px = d;
                        hit_vertex = (int)v;
                    }
                }
                const bool shift = m3d_shift_down();
                if (hit_vertex >= 0) {
                    const bool already_selected = m3d_ints_contains(&sess->vertex_selection, hit_vertex);
                    if (shift) {
                        if (already_selected) {
                            // std::remove: every occurrence goes.
                            size_t out = 0;
                            for (size_t i = 0; i < sess->vertex_selection.len; i++)
                                if (sess->vertex_selection.items[i] != hit_vertex) sess->vertex_selection.items[out++] = sess->vertex_selection.items[i];
                            sess->vertex_selection.len = out;
                        } else {
                            array_push(&sess->vertex_selection, hit_vertex);
                        }
                    } else if (!already_selected) {
                        m3d_ints_set_one(&sess->vertex_selection, hit_vertex);
                    }
                    // A drag starts whenever the click landed on a vertex
                    // that is (still) selected.
                    if (m3d_ints_contains(&sess->vertex_selection, hit_vertex)) {
                        editor_model3d_push_undo(ed, buffer_id);
                        const int mesh_index = model3d_scene_ensure_unique_mesh(&sess->scene, sess->selection.items[0]);
                        g_model3d_vertex_drag.active = true;
                        g_model3d_vertex_drag.buffer_id = buffer_id;
                        g_model3d_vertex_drag.object_id = sess->selection.items[0];
                        g_model3d_vertex_drag.mesh_index = mesh_index;
                        g_model3d_vertex_drag.start_mouse_x = mouse.x;
                        g_model3d_vertex_drag.start_mouse_y = mouse.y;
                        m3d_ints_assign(&g_model3d_vertex_drag.vertex_indices, sess->vertex_selection.items, sess->vertex_selection.len);
                        g_model3d_vertex_drag.start_positions.len = 0;
                        const Model3DMesh *md = &sess->scene.meshes.items[(size_t)mesh_index];
                        for (size_t k = 0; k < g_model3d_vertex_drag.vertex_indices.len; k++) {
                            const int vi = g_model3d_vertex_drag.vertex_indices.items[k];
                            const Model3DVec3 sp = {md->positions.items[(size_t)vi * 3 + 0], md->positions.items[(size_t)vi * 3 + 1],
                                                    md->positions.items[(size_t)vi * 3 + 2]};
                            array_push(&g_model3d_vertex_drag.start_positions, sp);
                        }
                    }
                } else {
                    // Missed every vertex: a plain click or a box select,
                    // decided on release.
                    g_model3d_vertex_box_select.active = true;
                    g_model3d_vertex_box_select.buffer_id = buffer_id;
                    g_model3d_vertex_box_select.start_x = local_mouse.x;
                    g_model3d_vertex_box_select.start_y = local_mouse.y;
                }
            }
        }
        if (g_model3d_vertex_box_select.active && g_model3d_vertex_box_select.buffer_id == buffer_id) {
            const float box_x0 = m3d_minf(g_model3d_vertex_box_select.start_x, local_mouse.x);
            const float box_y0 = m3d_minf(g_model3d_vertex_box_select.start_y, local_mouse.y);
            const float box_x1 = m3d_maxf(g_model3d_vertex_box_select.start_x, local_mouse.x);
            const float box_y1 = m3d_maxf(g_model3d_vertex_box_select.start_y, local_mouse.y);
            if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
                // Screen coordinates, under the viewport's scissor.
                const GfxRectangle box = {viewport.x + box_x0, viewport.y + box_y0, box_x1 - box_x0, box_y1 - box_y0};
                gfx_draw_rectangle_rec(box, gfx_color_alpha(m3d_hl("Accent"), 0.15f));
                gfx_draw_rectangle_lines_ex(box, 1.0f, m3d_hl("Accent"));
            } else {
                const bool shift = m3d_shift_down();
                const bool real_drag = (box_x1 - box_x0) > UI_MODEL3D_BOX_SELECT_MIN_PX || (box_y1 - box_y0) > UI_MODEL3D_BOX_SELECT_MIN_PX;
                if (real_drag) {
                    Model3DInts caught = {NULL, 0, 0};
                    for (size_t v = 0; v < edit_vertex_world.len; v++) {
                        const GfxVector2 p = gfx_get_world_to_screen_ex(edit_vertex_world.items[v], camera, vw, vh);
                        if (p.x >= box_x0 && p.x <= box_x1 && p.y >= box_y0 && p.y <= box_y1) array_push(&caught, (int)v);
                    }
                    if (shift) {
                        for (size_t k = 0; k < caught.len; k++)
                            if (!m3d_ints_contains(&sess->vertex_selection, caught.items[k])) array_push(&sess->vertex_selection, caught.items[k]);
                    } else {
                        m3d_ints_assign(&sess->vertex_selection, caught.items, caught.len);
                    }
                    array_free(&caught);
                } else if (!shift) {
                    sess->vertex_selection.len = 0;
                }
                g_model3d_vertex_box_select.active = false;
            }
        }
        if (g_model3d_vertex_drag.active && g_model3d_vertex_drag.buffer_id == buffer_id) {
            if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
                const float dxp = mouse.x - g_model3d_vertex_drag.start_mouse_x;
                const float dyp = mouse.y - g_model3d_vertex_drag.start_mouse_y;
                const Model3DObject *drag_obj = model3d_scene_find_object(&sess->scene, g_model3d_vertex_drag.object_id);
                if (drag_obj && g_model3d_vertex_drag.mesh_index >= 0 && g_model3d_vertex_drag.mesh_index < (int)sess->scene.meshes.len) {
                    GfxVector3 right, up;
                    m3d_view_basis(camera, &right, &up);
                    const float move_scale = sess->camera_distance * 0.0015f;
                    const GfxVector3 delta_world = gfx_vector3_add(gfx_vector3_scale(right, dxp * move_scale), gfx_vector3_scale(up, -dyp * move_scale));
                    // Vertices are in local space: convert the view-space
                    // delta through the inverse of the object's
                    // rotation+scale (translation-free, so safe for a delta).
                    const GfxMatrix scale = gfx_matrix_scale(drag_obj->scale.x, drag_obj->scale.y, drag_obj->scale.z);
                    const GfxMatrix rotate =
                        gfx_matrix_rotate_xyz((GfxVector3){drag_obj->rotation_deg.x * M3D_DEG2RAD, drag_obj->rotation_deg.y * M3D_DEG2RAD,
                                                           drag_obj->rotation_deg.z * M3D_DEG2RAD});
                    const GfxMatrix rs_inv = gfx_matrix_invert(gfx_matrix_multiply(scale, rotate));
                    const GfxVector3 delta_local = gfx_vector3_transform(delta_world, rs_inv);
                    Model3DMesh *md = &sess->scene.meshes.items[(size_t)g_model3d_vertex_drag.mesh_index];
                    for (size_t i = 0; i < g_model3d_vertex_drag.vertex_indices.len; i++) {
                        const int vi = g_model3d_vertex_drag.vertex_indices.items[i];
                        const Model3DVec3 start = g_model3d_vertex_drag.start_positions.items[i];
                        md->positions.items[(size_t)vi * 3 + 0] = start.x + delta_local.x;
                        md->positions.items[(size_t)vi * 3 + 1] = start.y + delta_local.y;
                        md->positions.items[(size_t)vi * 3 + 2] = start.z + delta_local.z;
                    }
                    editor_model3d_bump_scene_generation(ed, buffer_id);
                    sess->dirty = true;
                    sess->modified = true;
                }
            } else {
                g_model3d_vertex_drag.active = false;
            }
        }

        // Move/Rotate/Scale: a 3-axis gizmo for a single selection (axis
        // drags via m3d_closest_param_on_axis, ring drags via
        // m3d_angle_point_on_plane), the free drag otherwise. Deltas are
        // relative to the drag's start transform, so nothing drifts.
        const bool transform_tool =
            sess->tool == EDITOR_MODEL3D_TOOL_MOVE || sess->tool == EDITOR_MODEL3D_TOOL_ROTATE || sess->tool == EDITOR_MODEL3D_TOOL_SCALE;
        if (is_active && mouse_in_viewport && !sess->mesh_edit_mode && transform_tool && sess->selection.len != 0 &&
            gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            int hit_axis = -1;
            if (show_gizmo && sess->tool == EDITOR_MODEL3D_TOOL_ROTATE) {
                // Ring hit-test: where the click ray crosses each ring's
                // plane, and how close that is to the ring's radius.
                const GfxRay ray = gfx_get_screen_to_world_ray_ex(local_mouse, camera, vw, vh);
                float best_dist = gizmo_len * 0.18f;  // hit-test tolerance, world units
                for (int i = 0; i < 3; i++) {
                    GfxVector3 hit;
                    if (!m3d_ray_plane_intersect(ray, gizmo_origin, gizmo_axis_dir[i], &hit)) continue;
                    const float d = fabsf(gfx_vector3_distance(hit, gizmo_origin) - gizmo_len);
                    if (d < best_dist) {
                        best_dist = d;
                        hit_axis = i;
                    }
                }
            } else if (show_gizmo) {
                float best_px = 10.0f;  // hit-test tolerance, screen pixels
                const GfxVector2 p0 = gfx_get_world_to_screen_ex(gizmo_origin, camera, vw, vh);
                for (int i = 0; i < 3; i++) {
                    const GfxVector3 tip = gfx_vector3_add(gizmo_origin, gfx_vector3_scale(gizmo_axis_dir[i], gizmo_len));
                    const GfxVector2 p1 = gfx_get_world_to_screen_ex(tip, camera, vw, vh);
                    const float d = m3d_distance_point_to_segment_2d(local_mouse, p0, p1);
                    if (d < best_px) {
                        best_px = d;
                        hit_axis = i;
                    }
                }
            }
            editor_model3d_push_undo(ed, buffer_id);
            g_model3d_gizmo_drag.active = true;
            g_model3d_gizmo_drag.buffer_id = buffer_id;
            g_model3d_gizmo_drag.tool = sess->tool;
            g_model3d_gizmo_drag.start_mouse_x = mouse.x;
            g_model3d_gizmo_drag.start_mouse_y = mouse.y;
            g_model3d_gizmo_drag.axis = hit_axis;
            if (hit_axis >= 0 && sess->tool == EDITOR_MODEL3D_TOOL_ROTATE) {
                const GfxRay ray = gfx_get_screen_to_world_ray_ex(local_mouse, camera, vw, vh);
                GfxVector3 u, v, hit;
                m3d_gizmo_ring_basis(hit_axis, &u, &v);
                if (m3d_ray_plane_intersect(ray, gizmo_origin, gizmo_axis_dir[hit_axis], &hit)) {
                    g_model3d_gizmo_drag.start_axis_param = m3d_angle_point_on_plane(hit, gizmo_origin, u, v);
                } else {
                    g_model3d_gizmo_drag.axis = -1;  // degenerate ray/plane -- fall back to free drag
                }
            } else if (hit_axis >= 0) {
                const GfxRay ray = gfx_get_screen_to_world_ray_ex(local_mouse, camera, vw, vh);
                g_model3d_gizmo_drag.start_axis_param = m3d_closest_param_on_axis(ray, gizmo_origin, gizmo_axis_dir[hit_axis]);
            }
            // Move/Scale/axis-constrained Rotate cascade to every selected
            // object's descendants ("group move/rotate/scale" for Phase 3's
            // parenting): a descendant's position orbits/scales around its
            // selected ancestor's start position (cascade_pivot_index).
            // Free-drag Rotate is not cascaded: it has no single delta
            // angle+axis to orbit a pivot by. Deduplicated, so selecting a
            // group and one of its children doesn't transform that child
            // twice.
            Model3DInts *drag_ids = &g_model3d_gizmo_drag.object_ids;
            Model3DInts *cascade_pivot_index = &g_model3d_gizmo_drag.cascade_pivot_index;
            m3d_ints_assign(drag_ids, sess->selection.items, sess->selection.len);
            cascade_pivot_index->len = 0;
            for (size_t i = 0; i < drag_ids->len; i++) array_push(cascade_pivot_index, -1);  // directly selected -- no pivot needed
            const bool cascade_this_drag = sess->tool == EDITOR_MODEL3D_TOOL_MOVE || sess->tool == EDITOR_MODEL3D_TOOL_SCALE ||
                                           (sess->tool == EDITOR_MODEL3D_TOOL_ROTATE && hit_axis >= 0);
            if (cascade_this_drag) {
                for (size_t sel_i = 0; sel_i < sess->selection.len; sel_i++) {
                    Model3DInts desc = {NULL, 0, 0};
                    model3d_scene_descendants(&sess->scene, sess->selection.items[sel_i], &desc);
                    for (size_t k = 0; k < desc.len; k++) {
                        if (!m3d_ints_contains(drag_ids, desc.items[k])) {
                            array_push(drag_ids, desc.items[k]);
                            array_push(cascade_pivot_index, (int)sel_i);
                        }
                    }
                    array_free(&desc);
                }
            }
            g_model3d_gizmo_drag.start_positions.len = 0;
            g_model3d_gizmo_drag.start_rotations.len = 0;
            g_model3d_gizmo_drag.start_scales.len = 0;
            for (size_t i = 0; i < drag_ids->len; i++) {
                const Model3DObject *o = model3d_scene_find_object(&sess->scene, drag_ids->items[i]);
                const Model3DVec3 zero = {0, 0, 0}, one = {1, 1, 1};
                array_push(&g_model3d_gizmo_drag.start_positions, o ? o->position : zero);
                array_push(&g_model3d_gizmo_drag.start_rotations, o ? o->rotation_deg : zero);
                array_push(&g_model3d_gizmo_drag.start_scales, o ? o->scale : one);
            }
        }
        if (g_model3d_gizmo_drag.active && g_model3d_gizmo_drag.buffer_id == buffer_id) {
            if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
                const float dxp = mouse.x - g_model3d_gizmo_drag.start_mouse_x;
                const float dyp = mouse.y - g_model3d_gizmo_drag.start_mouse_y;
                const int axis = g_model3d_gizmo_drag.axis;
                float axis_delta = 0.0f;
                float angle_delta_deg = 0.0f;
                if (axis >= 0 && g_model3d_gizmo_drag.tool == EDITOR_MODEL3D_TOOL_ROTATE) {
                    const GfxRay ray = gfx_get_screen_to_world_ray_ex(local_mouse, camera, vw, vh);
                    GfxVector3 u, v, hit;
                    m3d_gizmo_ring_basis(axis, &u, &v);
                    if (m3d_ray_plane_intersect(ray, gizmo_origin, gizmo_axis_dir[axis], &hit)) {
                        const float now = m3d_angle_point_on_plane(hit, gizmo_origin, u, v);
                        float delta_rad = now - g_model3d_gizmo_drag.start_axis_param;
                        // Wrap to (-PI, PI] so crossing the atan2 seam
                        // doesn't snap the rotation by a full turn.
                        while (delta_rad > M3D_PI) delta_rad -= 2.0f * M3D_PI;
                        while (delta_rad < -M3D_PI) delta_rad += 2.0f * M3D_PI;
                        angle_delta_deg = delta_rad * (180.0f / M3D_PI);
                    }
                } else if (axis >= 0) {
                    const GfxRay ray = gfx_get_screen_to_world_ray_ex(local_mouse, camera, vw, vh);
                    const float now = m3d_closest_param_on_axis(ray, gizmo_origin, gizmo_axis_dir[axis]);
                    axis_delta = now - g_model3d_gizmo_drag.start_axis_param;
                }
                GfxVector3 right, up;
                m3d_view_basis(camera, &right, &up);
                for (size_t i = 0; i < g_model3d_gizmo_drag.object_ids.len; i++) {
                    Model3DObject *o = model3d_scene_find_object(&sess->scene, g_model3d_gizmo_drag.object_ids.items[i]);
                    if (!o) continue;
                    const int pivot_i = g_model3d_gizmo_drag.cascade_pivot_index.items[i];
                    if (g_model3d_gizmo_drag.tool == EDITOR_MODEL3D_TOOL_MOVE) {
                        const Model3DVec3 start = g_model3d_gizmo_drag.start_positions.items[i];
                        if (axis >= 0) {
                            const GfxVector3 ax = gizmo_axis_dir[axis];
                            o->position = (Model3DVec3){start.x + ax.x * axis_delta, start.y + ax.y * axis_delta, start.z + ax.z * axis_delta};
                        } else {
                            const float move_scale = sess->camera_distance * 0.0015f;
                            const GfxVector3 delta = gfx_vector3_add(gfx_vector3_scale(right, dxp * move_scale), gfx_vector3_scale(up, -dyp * move_scale));
                            o->position = (Model3DVec3){start.x + delta.x, start.y + delta.y, start.z + delta.z};
                        }
                        if (sess->snap_enabled) o->position = m3d_snap3(o->position, M3D_POS_SNAP_STEP);
                    } else if (g_model3d_gizmo_drag.tool == EDITOR_MODEL3D_TOOL_ROTATE) {
                        const Model3DVec3 start = g_model3d_gizmo_drag.start_rotations.items[i];
                        if (axis >= 0) {
                            // Ring drag: adds the ring's angle delta to that
                            // axis's own Euler component (exact from a
                            // zero/simple start rotation; within +-180
                            // degrees of the drag start).
                            Model3DVec3 delta = {0, 0, 0};
                            if (axis == 0) delta.x = angle_delta_deg;
                            else if (axis == 1) delta.y = angle_delta_deg;
                            else delta.z = angle_delta_deg;
                            o->rotation_deg = (Model3DVec3){start.x + delta.x, start.y + delta.y, start.z + delta.z};
                            // A cascaded descendant also sweeps its position
                            // around the dragged ancestor's start position.
                            if (pivot_i >= 0) {
                                const Model3DVec3 pivot = g_model3d_gizmo_drag.start_positions.items[(size_t)pivot_i];
                                const Model3DVec3 start_pos = g_model3d_gizmo_drag.start_positions.items[i];
                                const GfxVector3 offset = gfx_vector3_subtract(m3d_v3(start_pos), m3d_v3(pivot));
                                const GfxVector3 rotated =
                                    gfx_vector3_rotate_by_axis_angle(offset, gizmo_axis_dir[axis], angle_delta_deg * (M3D_PI / 180.0f));
                                o->position = (Model3DVec3){pivot.x + rotated.x, pivot.y + rotated.y, pivot.z + rotated.z};
                            }
                        } else {
                            o->rotation_deg = (Model3DVec3){start.x - dyp * 0.5f, start.y + dxp * 0.5f, start.z};
                        }
                        if (sess->snap_enabled) o->rotation_deg = m3d_snap3(o->rotation_deg, M3D_ROT_SNAP_STEP);
                    } else if (g_model3d_gizmo_drag.tool == EDITOR_MODEL3D_TOOL_SCALE) {
                        const Model3DVec3 start = g_model3d_gizmo_drag.start_scales.items[i];
                        if (axis >= 0) {
                            // Scales just the dragged axis (non-uniform).
                            const float factor = m3d_maxf(0.05f, 1.0f + axis_delta / m3d_maxf(0.001f, gizmo_len));
                            Model3DVec3 scaled = start;
                            Model3DVec3 factor_vec = {1.0f, 1.0f, 1.0f};
                            if (axis == 0) {
                                scaled.x *= factor;
                                factor_vec.x = factor;
                            } else if (axis == 1) {
                                scaled.y *= factor;
                                factor_vec.y = factor;
                            } else {
                                scaled.z *= factor;
                                factor_vec.z = factor;
                            }
                            if (sess->snap_enabled) scaled = m3d_snap_scale(scaled);
                            o->scale = scaled;
                            // A cascaded descendant's offset from the dragged
                            // ancestor scales by the same (pre-snap) factor.
                            if (pivot_i >= 0) {
                                const Model3DVec3 pivot = g_model3d_gizmo_drag.start_positions.items[(size_t)pivot_i];
                                const Model3DVec3 start_pos = g_model3d_gizmo_drag.start_positions.items[i];
                                o->position = (Model3DVec3){pivot.x + (start_pos.x - pivot.x) * factor_vec.x,
                                                            pivot.y + (start_pos.y - pivot.y) * factor_vec.y,
                                                            pivot.z + (start_pos.z - pivot.z) * factor_vec.z};
                            }
                        } else {
                            const float factor = m3d_maxf(0.05f, 1.0f - dyp * 0.01f);
                            Model3DVec3 uniform = {start.x * factor, start.y * factor, start.z * factor};
                            if (sess->snap_enabled) uniform = m3d_snap_scale(uniform);
                            o->scale = uniform;
                            if (pivot_i >= 0) {
                                const Model3DVec3 pivot = g_model3d_gizmo_drag.start_positions.items[(size_t)pivot_i];
                                const Model3DVec3 start_pos = g_model3d_gizmo_drag.start_positions.items[i];
                                o->position = (Model3DVec3){pivot.x + (start_pos.x - pivot.x) * factor, pivot.y + (start_pos.y - pivot.y) * factor,
                                                            pivot.z + (start_pos.z - pivot.z) * factor};
                            }
                        }
                    }
                    sess->dirty = true;
                    sess->modified = true;
                }
            } else {
                g_model3d_gizmo_drag.active = false;
                g_model3d_gizmo_drag.axis = -1;
            }
        }
        array_free(&edit_vertex_world);

        const char *tool_name = sess->tool == EDITOR_MODEL3D_TOOL_SELECT      ? "Select"
                                : sess->tool == EDITOR_MODEL3D_TOOL_MOVE      ? "Move"
                                : sess->tool == EDITOR_MODEL3D_TOOL_ROTATE    ? "Rotate"
                                : sess->tool == EDITOR_MODEL3D_TOOL_SCALE     ? "Scale"
                                : sess->tool == EDITOR_MODEL3D_TOOL_ORBIT_CAM ? "Orbit"
                                                                              : "Pan";
        Str status = STR_INIT;
        str_appendf(&status, "%s  %zu objects  %d tris", tool_name, sess->scene.objects.len, model3d_scene_total_triangles(&sess->scene));
        if (sess->selection.len == 1) {
            const Model3DObject *o = model3d_scene_find_object(&sess->scene, sess->selection.items[0]);
            if (o) {
                str_append_cstr(&status, "  sel: ");
                str_append(&status, str_view(&o->name));
            }
        } else if (sess->selection.len > 1) {
            str_appendf(&status, "  %zu selected", sess->selection.len);
        }
        const float status_font = font_size * 0.85f;
        const GfxVector2 st = gfx_measure_text_ex(g_font, str_cstr(&status), status_font, 0);
        const GfxRectangle status_bg = {viewport.x + 4.0f, viewport.y + viewport.height - st.y - 10.0f, st.x + 12.0f, st.y + 6.0f};
        gfx_draw_rectangle_rounded(status_bg, 0.3f, 4, (GfxColor){0, 0, 0, 140});
        gfx_draw_text_ex(g_font, str_cstr(&status), (GfxVector2){status_bg.x + 6.0f, status_bg.y + 3.0f}, status_font, 0, kM3dWhite);
        str_free(&status);

        gfx_end_scissor_mode();
    }

    // The open dropdown (if any), drawn on top of everything else in the
    // pane; its click regions were registered with the menubar.
    if (dropdown_open) {
        const M3dMenu *menu = &menus[(size_t)g_model3d_dropdown_open];
        gfx_draw_rectangle((int)dd_x, (int)dd_y, (int)dd_w, (int)dd_h, m3d_hl("Picker"));
        gfx_draw_rectangle_lines_ex((GfxRectangle){dd_x, dd_y, dd_w, dd_h}, 1.0f, m3d_hl("Border"));
        const GfxVector2 dd_mouse = gfx_get_mouse_position();
        for (size_t i = 0; i < menu->count; i++) {
            const GfxRectangle item_rect = {dd_x, dd_y + (float)i * dd_item_h, dd_w, dd_item_h};
            const bool hovered = gfx_check_collision_point_rec(dd_mouse, item_rect);
            if (hovered) gfx_draw_rectangle_rec(item_rect, m3d_hl("MenuHighlight"));
            gfx_draw_text_ex(g_font, menu->items[i].label, (GfxVector2){dd_x + 10.0f, item_rect.y + 6.0f}, font_size, 0, m3d_hl("MenuBarFg"));
        }
    }
}
