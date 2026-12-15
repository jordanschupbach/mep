// The 3D modeler's document: value types, mesh editing, the scene, loading
// through the gfx importers, procedural primitives and glTF export. See
// model3d_doc.h.

#include "model3d_doc.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base64.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "json.h"

static const float kPi = 3.14159265358979323846f;

// std::min/std::max, exactly.
static float fmin_(float a, float b) { return b < a ? b : a; }
static float fmax_(float a, float b) { return a < b ? b : a; }

// --- Value types ------------------------------------------------------------------------

static void floats_copy(Model3DFloats *dst, const Model3DFloats *src) {
    *dst = (Model3DFloats){NULL, 0, 0};
    if (!src->len) return;
    array_reserve(dst, src->len);
    memcpy(dst->items, src->items, src->len * sizeof *src->items);
    dst->len = src->len;
}

static void indices_copy(Model3DIndices *dst, const Model3DIndices *src) {
    *dst = (Model3DIndices){NULL, 0, 0};
    if (!src->len) return;
    array_reserve(dst, src->len);
    memcpy(dst->items, src->items, src->len * sizeof *src->items);
    dst->len = src->len;
}

void model3d_mesh_init(Model3DMesh *m) { memset(m, 0, sizeof *m); }

void model3d_mesh_free(Model3DMesh *m) {
    str_free(&m->name);
    array_free(&m->positions);
    array_free(&m->normals);
    array_free(&m->texcoords);
    array_free(&m->indices);
}

void model3d_mesh_copy(Model3DMesh *dst, const Model3DMesh *src) {
    dst->name = str_from(str_view(&src->name));
    floats_copy(&dst->positions, &src->positions);
    floats_copy(&dst->normals, &src->normals);
    floats_copy(&dst->texcoords, &src->texcoords);
    indices_copy(&dst->indices, &src->indices);
}

void model3d_texture_init(Model3DTexture *t) { memset(t, 0, sizeof *t); }

void model3d_texture_free(Model3DTexture *t) {
    str_free(&t->name);
    array_free(&t->pixels);
}

void model3d_texture_copy(Model3DTexture *dst, const Model3DTexture *src) {
    *dst = *src;
    dst->name = str_from(str_view(&src->name));
    dst->pixels = (Model3DBytes){NULL, 0, 0};
    if (src->pixels.len) {
        array_reserve(&dst->pixels, src->pixels.len);
        memcpy(dst->pixels.items, src->pixels.items, src->pixels.len);
        dst->pixels.len = src->pixels.len;
    }
}

void model3d_object_init(Model3DObject *o) {
    memset(o, 0, sizeof *o);
    o->mesh_index = -1;
    o->kind = MODEL3D_PRIM_NONE;
    o->scale = (Model3DVec3){1.0f, 1.0f, 1.0f};
    o->color = (Model3DColor){0.8f, 0.8f, 0.8f, 1.0f};
    o->texture_index = o->normal_map_index = o->roughness_map_index = o->metallic_map_index = -1;
    o->roughness = 0.5f;
    o->metallic = 0.0f;
    o->visible = true;
    o->parent = -1;
}

void model3d_object_free(Model3DObject *o) { str_free(&o->name); }

void model3d_object_copy(Model3DObject *dst, const Model3DObject *src) {
    *dst = *src;
    dst->name = str_from(str_view(&src->name));
}

void model3d_light_init(Model3DLight *l) {
    memset(l, 0, sizeof *l);
    l->type = MODEL3D_LIGHT_DIRECTIONAL;
    l->direction = (Model3DVec3){0.4f, 0.8f, 0.5f};
    l->color = (Model3DColor){1.0f, 1.0f, 1.0f, 1.0f};
    l->intensity = 1.0f;
    l->range = 10.0f;
    l->visible = true;
}

void model3d_light_free(Model3DLight *l) { str_free(&l->name); }

void model3d_light_copy(Model3DLight *dst, const Model3DLight *src) {
    *dst = *src;
    dst->name = str_from(str_view(&src->name));
}

void model3d_scene_init(Model3DScene *s) {
    memset(s, 0, sizeof *s);
    s->next_object_id = 1;
}

void model3d_scene_free(Model3DScene *s) {
    for (size_t i = 0; i < s->meshes.len; i++) model3d_mesh_free(&s->meshes.items[i]);
    array_free(&s->meshes);
    for (size_t i = 0; i < s->textures.len; i++) model3d_texture_free(&s->textures.items[i]);
    array_free(&s->textures);
    for (size_t i = 0; i < s->objects.len; i++) model3d_object_free(&s->objects.items[i]);
    array_free(&s->objects);
    for (size_t i = 0; i < s->lights.len; i++) model3d_light_free(&s->lights.items[i]);
    array_free(&s->lights);
    str_free(&s->source_path);
}

void model3d_scene_copy(Model3DScene *dst, const Model3DScene *src) {
    model3d_scene_init(dst);
    for (size_t i = 0; i < src->meshes.len; i++) {
        Model3DMesh m;
        model3d_mesh_copy(&m, &src->meshes.items[i]);
        array_push(&dst->meshes, m);
    }
    for (size_t i = 0; i < src->textures.len; i++) {
        Model3DTexture t;
        model3d_texture_copy(&t, &src->textures.items[i]);
        array_push(&dst->textures, t);
    }
    for (size_t i = 0; i < src->objects.len; i++) {
        Model3DObject o;
        model3d_object_copy(&o, &src->objects.items[i]);
        array_push(&dst->objects, o);
    }
    for (size_t i = 0; i < src->lights.len; i++) {
        Model3DLight l;
        model3d_light_copy(&l, &src->lights.items[i]);
        array_push(&dst->lights, l);
    }
    dst->next_object_id = src->next_object_id;
    dst->source_path = str_from(str_view(&src->source_path));
}

// --- Mesh editing --------------------------------------------------------------------

static int vertex_count(const Model3DMesh *m) { return (int)(m->positions.len / 3); }

static void push3(Model3DFloats *f, float a, float b, float c) {
    array_push(f, a);
    array_push(f, b);
    array_push(f, c);
}

static void push_tri(Model3DIndices *ix, unsigned int a, unsigned int b, unsigned int c) {
    array_push(ix, a);
    array_push(ix, b);
    array_push(ix, c);
}

// A per-vertex flag set from an index list (out-of-range values ignored).
static bool *flags_of(int count, const int *vertices, size_t n) {
    bool *f = (bool *)xcalloc(count > 0 ? (size_t)count : 1, sizeof *f);
    for (size_t i = 0; i < n; i++)
        if (vertices[i] >= 0 && vertices[i] < count) f[vertices[i]] = true;
    return f;
}

// Drops every vertex flagged in `remove` (old_count of them) from the
// attribute arrays, compacting in order; `remap` (old_count) receives the
// new index of each kept vertex, -1 for a removed one.
static void compact_vertices(Model3DMesh *m, int old_count, const bool *remove, int *remap) {
    int next = 0;
    for (int v = 0; v < old_count; v++) remap[v] = remove[v] ? -1 : next++;
    const bool has_normals = m->normals.len != 0, has_texcoords = m->texcoords.len != 0;
    Model3DFloats np = {NULL, 0, 0}, nn = {NULL, 0, 0}, nt = {NULL, 0, 0};
    array_reserve(&np, (size_t)next * 3 + 1);
    if (has_normals) array_reserve(&nn, (size_t)next * 3 + 1);
    if (has_texcoords) array_reserve(&nt, (size_t)next * 2 + 1);
    for (int v = 0; v < old_count; v++) {
        if (remove[v]) continue;
        const size_t b3 = (size_t)v * 3, b2 = (size_t)v * 2;
        push3(&np, m->positions.items[b3], m->positions.items[b3 + 1], m->positions.items[b3 + 2]);
        if (has_normals) push3(&nn, m->normals.items[b3], m->normals.items[b3 + 1], m->normals.items[b3 + 2]);
        if (has_texcoords) {
            array_push(&nt, m->texcoords.items[b2]);
            array_push(&nt, m->texcoords.items[b2 + 1]);
        }
    }
    array_free(&m->positions);
    array_free(&m->normals);
    array_free(&m->texcoords);
    m->positions = np;
    m->normals = nn;
    m->texcoords = nt;
}

void model3d_mesh_remove_vertices(Model3DMesh *m, const int *vertices, size_t n) {
    const int old_count = vertex_count(m);
    bool *remove = flags_of(old_count, vertices, n);
    int *remap = (int *)xmalloc((old_count > 0 ? (size_t)old_count : 1) * sizeof *remap);
    compact_vertices(m, old_count, remove, remap);
    Model3DIndices ni = {NULL, 0, 0};
    array_reserve(&ni, m->indices.len + 1);
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        const unsigned int a = m->indices.items[t], b = m->indices.items[t + 1], c = m->indices.items[t + 2];
        // A malformed/out-of-range triangle can't be remapped: drop it.
        if ((int)a >= old_count || (int)b >= old_count || (int)c >= old_count) continue;
        if (remove[a] || remove[b] || remove[c]) continue;  // the whole triangle goes if any corner did
        push_tri(&ni, (unsigned int)remap[a], (unsigned int)remap[b], (unsigned int)remap[c]);
    }
    array_free(&m->indices);
    m->indices = ni;
    free(remove);
    free(remap);
}

// Remaps every triangle through `target` (old_count entries), dropping
// out-of-range ones and any that became degenerate.
static Model3DIndices weld_triangles(const Model3DMesh *m, int old_count, const int *target) {
    Model3DIndices out = {NULL, 0, 0};
    array_reserve(&out, m->indices.len + 1);
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        const unsigned int a = m->indices.items[t], b = m->indices.items[t + 1], c = m->indices.items[t + 2];
        if ((int)a >= old_count || (int)b >= old_count || (int)c >= old_count) continue;
        const unsigned int ra = (unsigned int)target[a], rb = (unsigned int)target[b], rc = (unsigned int)target[c];
        if (ra == rb || rb == rc || ra == rc) continue;  // degenerate after the weld -- drop it
        push_tri(&out, ra, rb, rc);
    }
    return out;
}

// Averages the attributes of `group` (n vertices) into vertex `keep`.
static void average_into(Model3DMesh *m, const int *group, size_t n, int keep) {
    const bool has_normals = m->normals.len != 0, has_texcoords = m->texcoords.len != 0;
    float sp[3] = {0.0f, 0.0f, 0.0f}, sn[3] = {0.0f, 0.0f, 0.0f}, su[2] = {0.0f, 0.0f};
    for (size_t g = 0; g < n; g++) {
        const size_t v = (size_t)group[g];
        for (size_t k = 0; k < 3; k++) sp[k] += m->positions.items[v * 3 + k];
        if (has_normals)
            for (size_t k = 0; k < 3; k++) sn[k] += m->normals.items[v * 3 + k];
        if (has_texcoords)
            for (size_t k = 0; k < 2; k++) su[k] += m->texcoords.items[v * 2 + k];
    }
    const float count = (float)n;
    const size_t kv = (size_t)keep;
    for (size_t k = 0; k < 3; k++) m->positions.items[kv * 3 + k] = sp[k] / count;
    if (has_normals)
        for (size_t k = 0; k < 3; k++) m->normals.items[kv * 3 + k] = sn[k] / count;
    if (has_texcoords)
        for (size_t k = 0; k < 2; k++) m->texcoords.items[kv * 2 + k] = su[k] / count;
}

// The welded triangles, then the merged-away vertices compacted out (every
// vertex whose target is not itself).
static void finish_weld(Model3DMesh *m, int old_count, const int *target) {
    Model3DIndices welded = weld_triangles(m, old_count, target);
    bool *remove = (bool *)xcalloc(old_count > 0 ? (size_t)old_count : 1, sizeof *remove);
    for (int v = 0; v < old_count; v++) remove[v] = target[v] != v;
    int *remap = (int *)xmalloc((old_count > 0 ? (size_t)old_count : 1) * sizeof *remap);
    compact_vertices(m, old_count, remove, remap);
    for (size_t i = 0; i < welded.len; i++) welded.items[i] = (unsigned int)remap[welded.items[i]];
    array_free(&m->indices);
    m->indices = welded;
    free(remove);
    free(remap);
}

static int cmp_int(const void *a, const void *b) {
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

void model3d_mesh_merge_vertices(Model3DMesh *m, const int *vertices, size_t n) {
    const int old_count = vertex_count(m);
    bool *in_group = (bool *)xcalloc(old_count > 0 ? (size_t)old_count : 1, sizeof *in_group);
    Model3DInts group = {NULL, 0, 0};
    for (size_t i = 0; i < n; i++) {
        const int v = vertices[i];
        if (v >= 0 && v < old_count && !in_group[v]) {
            in_group[v] = true;
            array_push(&group, v);
        }
    }
    free(in_group);
    if (group.len < 2) {  // nothing to merge
        array_free(&group);
        return;
    }
    qsort(group.items, group.len, sizeof *group.items, cmp_int);
    const int keep = group.items[0];
    average_into(m, group.items, group.len, keep);
    int *target = (int *)xmalloc((size_t)old_count * sizeof *target);
    for (int v = 0; v < old_count; v++) target[v] = v;
    for (size_t g = 0; g < group.len; g++) target[group.items[g]] = keep;
    finish_weld(m, old_count, target);
    free(target);
    array_free(&group);
}

void model3d_mesh_recalculate_normals(Model3DMesh *m) {
    const int count = vertex_count(m);
    if (count == 0 || m->indices.len == 0) return;
    array_resize(&m->normals, (size_t)count * 3);
    memset(m->normals.items, 0, (size_t)count * 3 * sizeof(float));
    const float *p = m->positions.items;
    float *nrm = m->normals.items;
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        const unsigned int ia = m->indices.items[t], ib = m->indices.items[t + 1], ic = m->indices.items[t + 2];
        // A malformed/out-of-range triangle contributes nothing.
        if ((int)ia >= count || (int)ib >= count || (int)ic >= count) continue;
        const float ax = p[ia * 3 + 0], ay = p[ia * 3 + 1], az = p[ia * 3 + 2];
        const float bx = p[ib * 3 + 0], by = p[ib * 3 + 1], bz = p[ib * 3 + 2];
        const float cx = p[ic * 3 + 0], cy = p[ic * 3 + 1], cz = p[ic * 3 + 2];
        const float e1x = bx - ax, e1y = by - ay, e1z = bz - az;
        const float e2x = cx - ax, e2y = cy - ay, e2z = cz - az;
        // Unnormalized: its magnitude is proportional to the triangle's
        // area, so summing gives an area-weighted average for free.
        const float nx = e1y * e2z - e1z * e2y;
        const float ny = e1z * e2x - e1x * e2z;
        const float nz = e1x * e2y - e1y * e2x;
        const unsigned int corners[3] = {ia, ib, ic};
        for (int k = 0; k < 3; k++) {
            const size_t base = (size_t)corners[k] * 3;
            nrm[base + 0] += nx;
            nrm[base + 1] += ny;
            nrm[base + 2] += nz;
        }
    }
    for (int v = 0; v < count; v++) {
        const size_t base = (size_t)v * 3;
        const float x = nrm[base + 0], y = nrm[base + 1], z = nrm[base + 2];
        const float len = sqrtf(x * x + y * y + z * z);
        if (len > 1e-8f) {
            nrm[base + 0] = x / len;
            nrm[base + 1] = y / len;
            nrm[base + 2] = z / len;
        } else {
            // Referenced by zero (or only degenerate) triangles: a fixed up-normal rather than NaN.
            nrm[base + 0] = 0.0f;
            nrm[base + 1] = 0.0f;
            nrm[base + 2] = 1.0f;
        }
    }
}

static bool tri_selected(const bool *selected, int count, unsigned int a, unsigned int b, unsigned int c) {
    return (int)a < count && (int)b < count && (int)c < count && selected[a] && selected[b] && selected[c];
}

void model3d_mesh_subdivide_faces(Model3DMesh *m, const int *vertices, size_t n, Model3DInts *out) {
    const int count = vertex_count(m);
    bool *selected = flags_of(count, vertices, n);
    const bool has_normals = m->normals.len != 0, has_texcoords = m->texcoords.len != 0;
    Model3DIndices ni = {NULL, 0, 0};
    array_reserve(&ni, m->indices.len + 1);
    const size_t triangles = m->indices.len / 3;
    for (size_t tri = 0; tri < triangles; tri++) {
        const size_t t = tri * 3;
        const unsigned int a = m->indices.items[t], b = m->indices.items[t + 1], c = m->indices.items[t + 2];
        if (!tri_selected(selected, count, a, b, c)) {
            push_tri(&ni, a, b, c);
            continue;
        }
        const int centroid_index = vertex_count(m);
        // Read before pushing: the push may move the array.
        float cp[3];
        for (int k = 0; k < 3; k++)
            cp[k] = (m->positions.items[a * 3 + (unsigned)k] + m->positions.items[b * 3 + (unsigned)k] +
                     m->positions.items[c * 3 + (unsigned)k]) /
                    3.0f;
        push3(&m->positions, cp[0], cp[1], cp[2]);
        if (has_normals) {
            float cn[3];
            for (int k = 0; k < 3; k++)
                cn[k] = (m->normals.items[a * 3 + (unsigned)k] + m->normals.items[b * 3 + (unsigned)k] +
                         m->normals.items[c * 3 + (unsigned)k]) /
                        3.0f;
            push3(&m->normals, cn[0], cn[1], cn[2]);
        }
        if (has_texcoords) {
            float cu[2];
            for (int k = 0; k < 2; k++)
                cu[k] = (m->texcoords.items[a * 2 + (unsigned)k] + m->texcoords.items[b * 2 + (unsigned)k] +
                         m->texcoords.items[c * 2 + (unsigned)k]) /
                        3.0f;
            array_push(&m->texcoords, cu[0]);
            array_push(&m->texcoords, cu[1]);
        }
        array_push(out, centroid_index);
        const unsigned int centroid = (unsigned int)centroid_index;
        push_tri(&ni, a, b, centroid);
        push_tri(&ni, b, c, centroid);
        push_tri(&ni, c, a, centroid);
    }
    array_free(&m->indices);
    m->indices = ni;
    free(selected);
}

typedef struct DirectedEdge {
    unsigned int a, b;
} DirectedEdge;

typedef struct DirectedEdges {
    DirectedEdge *items;
    size_t len, cap;
} DirectedEdges;

static int cmp_edge(const void *x, const void *y) {
    const DirectedEdge *p = (const DirectedEdge *)x, *q = (const DirectedEdge *)y;
    if (p->a != q->a) return p->a < q->a ? -1 : 1;
    if (p->b != q->b) return p->b < q->b ? -1 : 1;
    return 0;
}

// The selected faces' directed edges as an ordered set (std::set order).
static void edge_set(const Model3DIndices *faces, DirectedEdges *edges) {
    for (size_t f = 0; f + 2 < faces->len; f += 3) {
        const unsigned int a = faces->items[f], b = faces->items[f + 1], c = faces->items[f + 2];
        const DirectedEdge e[3] = {{a, b}, {b, c}, {c, a}};
        for (int k = 0; k < 3; k++) array_push(edges, e[k]);
    }
    if (edges->len == 0) return;
    qsort(edges->items, edges->len, sizeof *edges->items, cmp_edge);
    size_t w = 1;
    for (size_t r = 1; r < edges->len; r++)
        if (cmp_edge(&edges->items[r], &edges->items[w - 1]) != 0) edges->items[w++] = edges->items[r];
    edges->len = w;
}

static bool edge_has(const DirectedEdges *edges, unsigned int a, unsigned int b) {
    const DirectedEdge key = {a, b};
    return bsearch(&key, edges->items, edges->len, sizeof *edges->items, cmp_edge) != NULL;
}

// The fully-selected triangles' corners, three per face, in index order.
static Model3DIndices selected_faces(const Model3DMesh *m, const bool *selected, int count) {
    Model3DIndices faces = {NULL, 0, 0};
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        const unsigned int a = m->indices.items[t], b = m->indices.items[t + 1], c = m->indices.items[t + 2];
        if (tri_selected(selected, count, a, b, c)) push_tri(&faces, a, b, c);
    }
    return faces;
}

// The shared tail of extrude and inset: point the selected triangles at
// their duplicated vertices, then wall every boundary edge (one whose
// reverse is not also a selected directed edge) with two triangles.
static void cap_and_wall(Model3DMesh *m, const Model3DIndices *faces, const bool *selected, int count, const int *dup) {
    DirectedEdges edges = {NULL, 0, 0};
    edge_set(faces, &edges);
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        const unsigned int a = m->indices.items[t], b = m->indices.items[t + 1], c = m->indices.items[t + 2];
        if (tri_selected(selected, count, a, b, c)) {
            m->indices.items[t] = (unsigned int)dup[a];
            m->indices.items[t + 1] = (unsigned int)dup[b];
            m->indices.items[t + 2] = (unsigned int)dup[c];
        }
    }
    for (size_t i = 0; i < edges.len; i++) {
        const unsigned int a = edges.items[i].a, b = edges.items[i].b;
        if (edge_has(&edges, b, a)) continue;  // interior edge, shared by two selected triangles
        const unsigned int a2 = (unsigned int)dup[a], b2 = (unsigned int)dup[b];
        push_tri(&m->indices, a, b, b2);
        push_tri(&m->indices, a, b2, a2);
    }
    array_free(&edges);
}

// Duplicates every vertex the faces use (in vertex order) at the position
// `place` gives, copying its normal/texcoord; `dup` maps old to new and
// the new indices go to `*out` (ascending already).
typedef void (*PlaceFn)(const float *old_pos, float *new_pos, const void *ctx);

static void duplicate_used(Model3DMesh *m, int count, const bool *used, PlaceFn place, const void *ctx, int *dup, Model3DInts *out) {
    const bool has_normals = m->normals.len != 0, has_texcoords = m->texcoords.len != 0;
    for (int v = 0; v < count; v++) {
        if (!used[v]) continue;
        const int new_idx = vertex_count(m);
        dup[v] = new_idx;
        array_push(out, new_idx);
        const size_t b3 = (size_t)v * 3, b2 = (size_t)v * 2;
        const float old_pos[3] = {m->positions.items[b3], m->positions.items[b3 + 1], m->positions.items[b3 + 2]};
        float np[3];
        place(old_pos, np, ctx);
        push3(&m->positions, np[0], np[1], np[2]);
        if (has_normals) {
            const float nv[3] = {m->normals.items[b3], m->normals.items[b3 + 1], m->normals.items[b3 + 2]};
            push3(&m->normals, nv[0], nv[1], nv[2]);
        }
        if (has_texcoords) {
            const float uv[2] = {m->texcoords.items[b2], m->texcoords.items[b2 + 1]};
            array_push(&m->texcoords, uv[0]);
            array_push(&m->texcoords, uv[1]);
        }
    }
}

typedef struct ExtrudeCtx {
    float dirx, diry, dirz, distance;
} ExtrudeCtx;

static void place_extrude(const float *p, float *out, const void *ctx) {
    const ExtrudeCtx *e = (const ExtrudeCtx *)ctx;
    out[0] = p[0] + e->dirx * e->distance;
    out[1] = p[1] + e->diry * e->distance;
    out[2] = p[2] + e->dirz * e->distance;
}

static bool *used_by(const Model3DIndices *faces, int count) {
    bool *used = (bool *)xcalloc(count > 0 ? (size_t)count : 1, sizeof *used);
    for (size_t i = 0; i < faces->len; i++) used[faces->items[i]] = true;
    return used;
}

void model3d_mesh_extrude_faces(Model3DMesh *m, const int *vertices, size_t n, float distance, Model3DInts *out) {
    const int count = vertex_count(m);
    bool *selected = flags_of(count, vertices, n);
    Model3DIndices faces = selected_faces(m, selected, count);
    if (faces.len == 0) {
        free(selected);
        return;
    }
    // Area-weighted average of every selected triangle's own cross-product
    // normal: the geometric extrude direction (not the possibly stale
    // `normals`).
    float sum[3] = {0.0f, 0.0f, 0.0f};
    const float *p = m->positions.items;
    for (size_t f = 0; f + 2 < faces.len; f += 3) {
        const unsigned int fa = faces.items[f], fb = faces.items[f + 1], fc = faces.items[f + 2];
        const float ax = p[fa * 3 + 0], ay = p[fa * 3 + 1], az = p[fa * 3 + 2];
        const float bx = p[fb * 3 + 0], by = p[fb * 3 + 1], bz = p[fb * 3 + 2];
        const float cx = p[fc * 3 + 0], cy = p[fc * 3 + 1], cz = p[fc * 3 + 2];
        const float e1x = bx - ax, e1y = by - ay, e1z = bz - az;
        const float e2x = cx - ax, e2y = cy - ay, e2z = cz - az;
        sum[0] += e1y * e2z - e1z * e2y;
        sum[1] += e1z * e2x - e1x * e2z;
        sum[2] += e1x * e2y - e1y * e2x;
    }
    const float len = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
    if (len < 1e-8f) {  // degenerate (zero-area) selection: no sane direction
        array_free(&faces);
        free(selected);
        return;
    }
    const ExtrudeCtx ctx = {sum[0] / len, sum[1] / len, sum[2] / len, distance};
    bool *used = used_by(&faces, count);
    int *dup = (int *)xmalloc((size_t)count * sizeof *dup);
    for (int v = 0; v < count; v++) dup[v] = -1;
    duplicate_used(m, count, used, place_extrude, &ctx, dup, out);
    cap_and_wall(m, &faces, selected, count, dup);
    free(dup);
    free(used);
    array_free(&faces);
    free(selected);
}

bool model3d_mesh_dissolve_vertex(Model3DMesh *m, int vertex) {
    const int count = vertex_count(m);
    if (vertex < 0 || vertex >= count) return false;
    const unsigned int v = (unsigned int)vertex;
    // Every incident triangle's "opposite" directed edge, in the rotational
    // order the triangle already had relative to v (so the fan below keeps
    // the winding).
    DirectedEdges ring_edges = {NULL, 0, 0};
    Model3DInts starts = {NULL, 0, 0};
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        const unsigned int p[3] = {m->indices.items[t], m->indices.items[t + 1], m->indices.items[t + 2]};
        for (int i = 0; i < 3; i++) {
            if (p[i] == v) {
                const DirectedEdge e = {p[(i + 1) % 3], p[(i + 2) % 3]};
                array_push(&ring_edges, e);
                array_push(&starts, (int)t);
                break;
            }
        }
    }
    bool ok = ring_edges.len != 0;
    Model3DIndices ring = {NULL, 0, 0};
    if (ok) {
        // Walk ring_edges into one closed loop -- a proper manifold fan.
        // Any failure means v isn't a clean interior vertex: fall back to a
        // plain removal rather than risk a malformed retriangulation.
        DirectedEdges remaining = {NULL, 0, 0};
        array_reserve(&remaining, ring_edges.len);
        memcpy(remaining.items, ring_edges.items, ring_edges.len * sizeof *ring_edges.items);
        remaining.len = ring_edges.len;
        array_push(&ring, remaining.items[0].a);
        unsigned int cur = remaining.items[0].b;
        array_remove(&remaining, 0);
        while (remaining.len) {
            size_t k = 0;
            while (k < remaining.len && remaining.items[k].a != cur) k++;
            if (k == remaining.len) {
                ok = false;
                break;
            }
            array_push(&ring, cur);
            cur = remaining.items[k].b;
            array_remove(&remaining, k);
        }
        if (!ok || cur != ring.items[0] || ring.len != ring_edges.len || ring.len < 3) ok = false;
        array_free(&remaining);
    }
    if (ok) {
        for (size_t i = starts.len; i-- > 0;) array_remove_n(&m->indices, (size_t)starts.items[i], 3);
        for (size_t i = 1; i + 1 < ring.len; i++) push_tri(&m->indices, ring.items[0], ring.items[i], ring.items[i + 1]);
    }
    model3d_mesh_remove_vertices(m, &vertex, 1);
    array_free(&ring);
    array_free(&starts);
    array_free(&ring_edges);
    return true;
}

typedef struct InsetCtx {
    float centroid[3], amount;
} InsetCtx;

static void place_inset(const float *p, float *out, const void *ctx) {
    const InsetCtx *c = (const InsetCtx *)ctx;
    for (int k = 0; k < 3; k++) out[k] = p[k] + (c->centroid[k] - p[k]) * c->amount;
}

void model3d_mesh_inset_faces(Model3DMesh *m, const int *vertices, size_t n, float amount, Model3DInts *out) {
    amount = fmax_(0.0f, fmin_(1.0f, amount));
    const int count = vertex_count(m);
    bool *selected = flags_of(count, vertices, n);
    Model3DIndices faces = selected_faces(m, selected, count);
    if (faces.len == 0) {
        free(selected);
        return;
    }
    bool *used = used_by(&faces, count);
    // The face group's own centroid -- the average of every vertex it uses.
    InsetCtx ctx = {{0.0f, 0.0f, 0.0f}, amount};
    int used_count = 0;
    for (int v = 0; v < count; v++) {
        if (!used[v]) continue;
        for (size_t k = 0; k < 3; k++) ctx.centroid[k] += m->positions.items[(size_t)v * 3 + k];
        used_count++;
    }
    for (int k = 0; k < 3; k++) ctx.centroid[k] /= (float)used_count;
    int *dup = (int *)xmalloc((size_t)count * sizeof *dup);
    for (int v = 0; v < count; v++) dup[v] = -1;
    duplicate_used(m, count, used, place_inset, &ctx, dup, out);
    cap_and_wall(m, &faces, selected, count, dup);
    free(dup);
    free(used);
    array_free(&faces);
    free(selected);
}

int model3d_mesh_add_vertex(Model3DMesh *m, float x, float y, float z) {
    const int index = vertex_count(m);
    push3(&m->positions, x, y, z);
    if (m->normals.len) push3(&m->normals, 0.0f, 0.0f, 1.0f);
    if (m->texcoords.len) {
        array_push(&m->texcoords, 0.0f);
        array_push(&m->texcoords, 0.0f);
    }
    return index;
}

bool model3d_mesh_make_face(Model3DMesh *m, const int *vertices, size_t n) {
    const int count = vertex_count(m);
    bool *seen = (bool *)xcalloc(count > 0 ? (size_t)count : 1, sizeof *seen);
    Model3DInts distinct = {NULL, 0, 0};
    for (size_t i = 0; i < n; i++) {
        const int v = vertices[i];
        if (v >= 0 && v < count && !seen[v]) {
            seen[v] = true;
            array_push(&distinct, v);
        }
    }
    free(seen);
    const bool ok = distinct.len >= 3;
    if (ok) {
        const unsigned int pivot = (unsigned int)distinct.items[0];
        for (size_t i = 1; i + 1 < distinct.len; i++)
            push_tri(&m->indices, pivot, (unsigned int)distinct.items[i], (unsigned int)distinct.items[i + 1]);
    }
    array_free(&distinct);
    return ok;
}

static int find_root(const int *parent, int x) {
    while (parent[x] != x) x = parent[x];
    return x;
}

int model3d_mesh_merge_by_distance(Model3DMesh *m, float threshold) {
    threshold = fmax_(threshold, 0.0f);
    const int count = vertex_count(m);
    if (count < 2) return 0;
    // Union-find over every pair within threshold -- grouping is transitive
    // through a chain of close-enough pairs; the lower index is the root.
    int *parent = (int *)xmalloc((size_t)count * sizeof *parent);
    for (int i = 0; i < count; i++) parent[i] = i;
    const float threshold_sq = threshold * threshold;
    const float *p = m->positions.items;
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            const float dx = p[(size_t)i * 3 + 0] - p[(size_t)j * 3 + 0];
            const float dy = p[(size_t)i * 3 + 1] - p[(size_t)j * 3 + 1];
            const float dz = p[(size_t)i * 3 + 2] - p[(size_t)j * 3 + 2];
            if (dx * dx + dy * dy + dz * dz > threshold_sq) continue;
            const int ri = find_root(parent, i), rj = find_root(parent, j);
            if (ri != rj) parent[ri > rj ? ri : rj] = ri < rj ? ri : rj;
        }
    }
    // Group members by root, each group in ascending vertex order.
    int *root = (int *)xmalloc((size_t)count * sizeof *root);
    int *group_start = (int *)xcalloc((size_t)count + 1, sizeof *group_start);
    for (int i = 0; i < count; i++) {
        root[i] = find_root(parent, i);
        group_start[root[i] + 1]++;
    }
    for (int r = 0; r < count; r++) group_start[r + 1] += group_start[r];
    int *members = (int *)xmalloc((size_t)count * sizeof *members);
    int *fill = (int *)xmalloc((size_t)count * sizeof *fill);
    for (int r = 0; r < count; r++) fill[r] = group_start[r];
    for (int i = 0; i < count; i++) members[fill[root[i]]++] = i;

    int *target = (int *)xmalloc((size_t)count * sizeof *target);
    for (int i = 0; i < count; i++) target[i] = i;
    int removed = 0;
    for (int r = 0; r < count; r++) {
        const size_t size = (size_t)(group_start[r + 1] - group_start[r]);
        if (size < 2) continue;
        const int *group = members + group_start[r];
        average_into(m, group, size, r);
        for (size_t g = 0; g < size; g++) {
            target[group[g]] = r;
            if (group[g] != r) removed++;
        }
    }
    if (removed) finish_weld(m, count, target);
    free(target);
    free(fill);
    free(members);
    free(group_start);
    free(root);
    free(parent);
    return removed;
}

void model3d_mesh_flip_normals(Model3DMesh *m) {
    for (size_t t = 0; t + 2 < m->indices.len; t += 3) {
        const unsigned int tmp = m->indices.items[t + 1];
        m->indices.items[t + 1] = m->indices.items[t + 2];
        m->indices.items[t + 2] = tmp;
    }
    for (size_t i = 0; i + 2 < m->normals.len; i += 3) {
        m->normals.items[i + 0] = -m->normals.items[i + 0];
        m->normals.items[i + 1] = -m->normals.items[i + 1];
        m->normals.items[i + 2] = -m->normals.items[i + 2];
    }
}

// --- Scene -------------------------------------------------------------------------

int model3d_scene_add_object(Model3DScene *s, Model3DObject *obj) {
    obj->id = s->next_object_id++;
    array_push(&s->objects, *obj);
    model3d_object_init(obj);
    return array_last(&s->objects).id;
}

Model3DObject *model3d_scene_find_object(const Model3DScene *s, int id) {
    for (size_t i = 0; i < s->objects.len; i++)
        if (s->objects.items[i].id == id) return &s->objects.items[i];
    return NULL;
}

bool model3d_scene_remove_object(Model3DScene *s, int id) {
    for (size_t i = 0; i < s->objects.len; i++) {
        if (s->objects.items[i].id != id) continue;
        model3d_object_free(&s->objects.items[i]);
        array_remove(&s->objects, i);
        return true;
    }
    return false;
}

int model3d_scene_add_light(Model3DScene *s, Model3DLight *light) {
    light->id = s->next_object_id++;
    array_push(&s->lights, *light);
    model3d_light_init(light);
    return array_last(&s->lights).id;
}

Model3DLight *model3d_scene_find_light(const Model3DScene *s, int id) {
    for (size_t i = 0; i < s->lights.len; i++)
        if (s->lights.items[i].id == id) return &s->lights.items[i];
    return NULL;
}

bool model3d_scene_remove_light(Model3DScene *s, int id) {
    for (size_t i = 0; i < s->lights.len; i++) {
        if (s->lights.items[i].id != id) continue;
        model3d_light_free(&s->lights.items[i]);
        array_remove(&s->lights, i);
        return true;
    }
    return false;
}

static bool ints_has(const Model3DInts *l, int v) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == v) return true;
    return false;
}

void model3d_scene_descendants(const Model3DScene *s, int object_id, Model3DInts *out) {
    Model3DInts frontier = {NULL, 0, 0}, visited = {NULL, 0, 0};
    array_push(&frontier, object_id);
    array_push(&visited, object_id);
    while (frontier.len) {
        Model3DInts next = {NULL, 0, 0};
        for (size_t i = 0; i < s->objects.len; i++) {
            const Model3DObject *obj = &s->objects.items[i];
            if (!ints_has(&frontier, obj->parent)) continue;
            if (ints_has(&visited, obj->id)) continue;
            array_push(out, obj->id);
            array_push(&visited, obj->id);
            array_push(&next, obj->id);
        }
        array_free(&frontier);
        frontier = next;
    }
    array_free(&frontier);
    array_free(&visited);
}

int model3d_scene_ensure_unique_mesh(Model3DScene *s, int object_id) {
    Model3DObject *obj = model3d_scene_find_object(s, object_id);
    if (!obj || obj->mesh_index < 0 || obj->mesh_index >= (int)s->meshes.len) return -1;
    int share_count = 0;
    for (size_t i = 0; i < s->objects.len; i++)
        if (s->objects.items[i].mesh_index == obj->mesh_index) share_count++;
    if (share_count <= 1) return obj->mesh_index;  // already exclusively this object's own
    Model3DMesh clone;
    model3d_mesh_copy(&clone, &s->meshes.items[obj->mesh_index]);
    const int index = (int)s->meshes.len;
    array_push(&s->meshes, clone);
    obj->mesh_index = index;
    return index;
}

int model3d_scene_total_triangles(const Model3DScene *s) {
    int total = 0;
    for (size_t i = 0; i < s->objects.len; i++) {
        const int mi = s->objects.items[i].mesh_index;
        if (mi >= 0 && mi < (int)s->meshes.len) total += (int)(s->meshes.items[mi].indices.len / 3);
    }
    return total;
}

// --- Builders ------------------------------------------------------------------------

// Copies a gfx mesh's CPU-side vertex arrays into a Model3DMesh -- the one
// place this module reads gfx's backend-facing mesh, converted away at
// once.
static void extract_mesh(const GfxMesh *g, Model3DMesh *out) {
    const size_t vc = (size_t)g->vertexCount;
    array_resize(&out->positions, vc * 3);
    if (vc) memcpy(out->positions.items, g->vertices, vc * 3 * sizeof(float));
    if (g->normals) {
        array_resize(&out->normals, vc * 3);
        if (vc) memcpy(out->normals.items, g->normals, vc * 3 * sizeof(float));
    }
    if (g->texcoords) {
        array_resize(&out->texcoords, vc * 2);
        if (vc) memcpy(out->texcoords.items, g->texcoords, vc * 2 * sizeof(float));
    }
    if (g->indices) {
        for (int k = 0; k < g->triangleCount * 3; k++) array_push(&out->indices, g->indices[k]);
    } else {
        // No index buffer: the vertex stream is already triangle-list order.
        array_resize(&out->indices, vc);
        for (size_t k = 0; k < vc; k++) out->indices.items[k] = (unsigned int)k;
    }
}

// A right-triangular prism ("wedge"/ramp), hand-built in the style of the
// gfx cube: flat non-indexed triangles so each carries its own face normal.
// Base-pivoted like Cylinder/Cone: the vertical face at Z=-length/2 (full
// height), ramping down to Y=0 at Z=+length/2.
static GfxMesh gen_mesh_wedge(float width, float height, float length) {
    GfxMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    const float hw = width * 0.5f, hl = length * 0.5f;
    const GfxVector3 a = {-hw, 0.0f, -hl}, b = {hw, 0.0f, -hl}, c = {hw, 0.0f, hl}, d = {-hw, 0.0f, hl};
    const GfxVector3 e = {-hw, height, -hl}, f = {hw, height, -hl};
    typedef struct Tri {
        GfxVector3 v0, v1, v2, n;
    } Tri;
    const Tri tris[8] = {
        {a, b, c, {0, -1, 0}},  {a, c, d, {0, -1, 0}},  // bottom
        {a, e, f, {0, 0, -1}},  {a, f, b, {0, 0, -1}},  // front (vertical) wall
        {e, d, c, {0, 0, 0}},   {e, c, f, {0, 0, 0}},   // ramp (normal below)
        {a, d, e, {-1, 0, 0}},  {b, f, c, {1, 0, 0}},   // end caps
    };
    // Ramp outward normal: proportional to (0, length, height).
    const float ramp_len = sqrtf(length * length + height * height);
    const GfxVector3 ramp_n = ramp_len > 1e-6f ? (GfxVector3){0.0f, length / ramp_len, height / ramp_len} : (GfxVector3){0.0f, 1.0f, 0.0f};
    enum { kVertexCount = 24 };
    mesh.vertices = (float *)xmalloc(sizeof(float) * kVertexCount * 3);
    mesh.normals = (float *)xmalloc(sizeof(float) * kVertexCount * 3);
    mesh.texcoords = (float *)xmalloc(sizeof(float) * kVertexCount * 2);
    int vi = 0;
    for (int t = 0; t < 8; t++) {
        const GfxVector3 n = (t == 4 || t == 5) ? ramp_n : tris[t].n;
        const GfxVector3 corners[3] = {tris[t].v0, tris[t].v1, tris[t].v2};
        const float uvs[3][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}};
        for (int k = 0; k < 3; k++) {
            mesh.vertices[vi * 3 + 0] = corners[k].x;
            mesh.vertices[vi * 3 + 1] = corners[k].y;
            mesh.vertices[vi * 3 + 2] = corners[k].z;
            mesh.normals[vi * 3 + 0] = n.x;
            mesh.normals[vi * 3 + 1] = n.y;
            mesh.normals[vi * 3 + 2] = n.z;
            mesh.texcoords[vi * 2 + 0] = uvs[k][0];
            mesh.texcoords[vi * 2 + 1] = uvs[k][1];
            vi++;
        }
    }
    mesh.vertexCount = kVertexCount;
    mesh.triangleCount = 8;
    gfx_upload_mesh(&mesh, false);
    return mesh;
}

// A gfx image's pixels as RGBA8 in a Model3DTexture (the caller unloads the image).
static void extract_image(GfxImage img, StrView name, Model3DTexture *out) {
    gfx_image_format(&img, GFX_PIXEL_FORMAT_R8G8B8A8);
    str_set(&out->name, name);
    out->width = img.width;
    out->height = img.height;
    const size_t bytes = (size_t)img.width * (size_t)img.height * 4;
    array_resize(&out->pixels, bytes);
    if (bytes) memcpy(out->pixels.items, img.data, bytes);
}

static StrView base_name(StrView path) {
    for (size_t i = path.len; i-- > 0;)
        if (path.ptr[i] == '/') return sv_make(path.ptr + i + 1, path.len - i - 1);
    return path;
}

static int add_mesh_object(Model3DScene *scene, Model3DMesh *md, StrView name, Model3DPrimitiveKind kind) {
    const int mesh_index = (int)scene->meshes.len;
    array_push(&scene->meshes, *md);
    model3d_mesh_init(md);
    Model3DObject obj;
    model3d_object_init(&obj);
    str_set(&obj.name, name);
    obj.mesh_index = mesh_index;
    obj.kind = kind;
    return model3d_scene_add_object(scene, &obj);
}

int model3d_add_primitive(Model3DScene *scene, Model3DPrimitiveKind kind) {
    GfxMesh g;
    const char *name = "";
    switch (kind) {
        case MODEL3D_PRIM_CUBE:
            g = gfx_gen_mesh_cube(1.0f, 1.0f, 1.0f);
            name = "Cube";
            break;
        case MODEL3D_PRIM_SPHERE:
            g = gfx_gen_mesh_sphere(0.5f, 16, 16);
            name = "Sphere";
            break;
        case MODEL3D_PRIM_CYLINDER:
            g = gfx_gen_mesh_cylinder(0.5f, 1.0f, 16);
            name = "Cylinder";
            break;
        case MODEL3D_PRIM_CONE:
            g = gfx_gen_mesh_cone(0.5f, 1.0f, 16);
            name = "Cone";
            break;
        case MODEL3D_PRIM_PLANE:
            g = gfx_gen_mesh_plane(1.0f, 1.0f, 1, 1);
            name = "Plane";
            break;
        case MODEL3D_PRIM_TORUS:
            // Ring radius 0.35, tube diameter 0.15: a real hole in the middle.
            g = gfx_gen_mesh_torus(0.35f, 0.15f, 16, 16);
            name = "Torus";
            break;
        case MODEL3D_PRIM_WEDGE:
            g = gen_mesh_wedge(1.0f, 1.0f, 1.0f);
            name = "Wedge";
            break;
        case MODEL3D_PRIM_NONE:
        case MODEL3D_PRIM_IMPORTED:
        default:
            return -1;
    }
    Model3DMesh md;
    model3d_mesh_init(&md);
    str_set(&md.name, sv_from_cstr(name));
    extract_mesh(&g, &md);
    gfx_unload_mesh(g);
    return add_mesh_object(scene, &md, sv_from_cstr(name), kind);
}

// Revolves `profile` around Y into a WELDED/indexed mesh (unlike the
// unwelded gfx primitives), so the result can be selected/extruded around
// its real connectivity. segments+1 columns give the seam distinct u=0/u=1
// vertices; normals come analytically from the profile's tangent.
int model3d_add_lathe(Model3DScene *scene, const Model3DVec2 *profile, size_t np, int segments, bool cap_top, bool cap_bottom) {
    const int n = (int)np;
    if (n < 2 || segments < 3) return -1;
    Model3DMesh md;
    model3d_mesh_init(&md);
    str_set(&md.name, SV_LIT("Lathe"));
    const int cols = segments + 1;
    array_resize(&md.positions, (size_t)cols * (size_t)n * 3);
    array_resize(&md.normals, (size_t)cols * (size_t)n * 3);
    array_resize(&md.texcoords, (size_t)cols * (size_t)n * 2);
#define VERTEX_INDEX(row, col) ((row) * cols + (col))
    for (int row = 0; row < n; row++) {
        // The profile's local tangent (central-differenced except at the
        // ends); the outward normal is it rotated -90 degrees.
        float dr, dh;
        if (row == 0) {
            dr = profile[1].radius - profile[0].radius;
            dh = profile[1].height - profile[0].height;
        } else if (row == n - 1) {
            dr = profile[row].radius - profile[row - 1].radius;
            dh = profile[row].height - profile[row - 1].height;
        } else {
            dr = profile[row + 1].radius - profile[row - 1].radius;
            dh = profile[row + 1].height - profile[row - 1].height;
        }
        const float tangent_len = sqrtf(dr * dr + dh * dh);
        const float n_r = tangent_len > 1e-6f ? dh / tangent_len : 1.0f;
        const float n_h = tangent_len > 1e-6f ? -dr / tangent_len : 0.0f;
        for (int col = 0; col < cols; col++) {
            const float theta = 2.0f * kPi * (float)col / (float)segments;
            const float c = cosf(theta), s = sinf(theta);
            const size_t vi = (size_t)VERTEX_INDEX(row, col);
            md.positions.items[vi * 3 + 0] = profile[row].radius * c;
            md.positions.items[vi * 3 + 1] = profile[row].height;
            md.positions.items[vi * 3 + 2] = profile[row].radius * s;
            md.normals.items[vi * 3 + 0] = n_r * c;
            md.normals.items[vi * 3 + 1] = n_h;
            md.normals.items[vi * 3 + 2] = n_r * s;
            md.texcoords.items[vi * 2 + 0] = (float)col / (float)segments;
            md.texcoords.items[vi * 2 + 1] = (float)row / (float)(n - 1);
        }
    }
    for (int row = 0; row + 1 < n; row++) {
        for (int col = 0; col < segments; col++) {
            const unsigned int a = (unsigned int)VERTEX_INDEX(row, col);
            const unsigned int b = (unsigned int)VERTEX_INDEX(row, col + 1);
            const unsigned int c = (unsigned int)VERTEX_INDEX(row + 1, col + 1);
            const unsigned int d = (unsigned int)VERTEX_INDEX(row + 1, col);
            push_tri(&md.indices, a, b, c);
            push_tri(&md.indices, a, c, d);
        }
    }
    // Caps: a fan from a new centre vertex, only where the ring's radius is
    // non-zero (a profile tapering to a point needs none).
    for (int pass = 0; pass < 2; pass++) {
        const bool is_bottom = pass == 0;
        if (is_bottom ? !cap_bottom : !cap_top) continue;
        const int row = is_bottom ? 0 : n - 1;
        if (profile[row].radius <= 1e-6f) continue;
        const unsigned int center = (unsigned int)(md.positions.len / 3);
        push3(&md.positions, 0.0f, profile[row].height, 0.0f);
        push3(&md.normals, 0.0f, is_bottom ? -1.0f : 1.0f, 0.0f);
        array_push(&md.texcoords, 0.5f);
        array_push(&md.texcoords, 0.5f);
        for (int col = 0; col < segments; col++) {
            const unsigned int a = (unsigned int)VERTEX_INDEX(row, col);
            const unsigned int b = (unsigned int)VERTEX_INDEX(row, col + 1);
            if (is_bottom) push_tri(&md.indices, center, b, a);
            else push_tri(&md.indices, center, a, b);
        }
    }
#undef VERTEX_INDEX
    // No PrimitiveKind for a lathe: a variable profile isn't "regenerate at
    // a new size"-safe the way the fixed primitives are.
    return add_mesh_object(scene, &md, SV_LIT("Lathe"), MODEL3D_PRIM_IMPORTED);
}

int model3d_add_custom_mesh(Model3DScene *scene, const Model3DVec3 *positions, size_t npositions, const unsigned int *indices,
                            size_t nindices, StrView name, const float *texcoords, size_t ntexcoords) {
    if (npositions == 0 || nindices == 0 || nindices % 3 != 0) return -1;
    if (ntexcoords != 0 && ntexcoords != npositions * 2) return -1;
    for (size_t i = 0; i < nindices; i++)
        if (indices[i] >= npositions) return -1;
    Model3DMesh md;
    model3d_mesh_init(&md);
    str_set(&md.name, name);
    for (size_t i = 0; i < npositions; i++) push3(&md.positions, positions[i].x, positions[i].y, positions[i].z);
    for (size_t i = 0; i < ntexcoords; i++) array_push(&md.texcoords, texcoords[i]);
    for (size_t i = 0; i < nindices; i++) array_push(&md.indices, indices[i]);
    model3d_mesh_recalculate_normals(&md);
    return add_mesh_object(scene, &md, name, MODEL3D_PRIM_IMPORTED);
}

int model3d_load_texture(Model3DScene *scene, StrView path, Str *error) {
    Str p = str_from(path);
    GfxImage img = gfx_load_image(str_cstr(&p));
    str_free(&p);
    if (!img.data) {
        if (error) {
            str_set(error, SV_LIT("failed to load image (missing file, or unsupported/corrupt format): "));
            str_append(error, path);
        }
        return -1;
    }
    Model3DTexture td;
    model3d_texture_init(&td);
    extract_image(img, base_name(path), &td);
    gfx_unload_image(img);
    const int index = (int)scene->textures.len;
    array_push(&scene->textures, td);
    return index;
}

bool model3d_describe_primitive(Model3DPrimitiveKind kind, const char **pivot, const char **dimensions) {
    switch (kind) {
        case MODEL3D_PRIM_CUBE:
            *pivot = "centered";
            *dimensions = "1 x 1 x 1";
            return true;
        case MODEL3D_PRIM_SPHERE:
            *pivot = "centered";
            *dimensions = "radius 0.5";
            return true;
        case MODEL3D_PRIM_CYLINDER:
            *pivot = "base (extends +Y)";
            *dimensions = "radius 0.5, height 1";
            return true;
        case MODEL3D_PRIM_CONE:
            *pivot = "base (extends +Y, apex at top)";
            *dimensions = "radius 0.5, height 1";
            return true;
        case MODEL3D_PRIM_PLANE:
            *pivot = "centered, lies flat in XZ";
            *dimensions = "1 x 1";
            return true;
        case MODEL3D_PRIM_TORUS:
            *pivot = "centered, lies flat in XZ (hole faces +Y)";
            *dimensions = "ring radius 0.35, tube diameter 0.15";
            return true;
        case MODEL3D_PRIM_WEDGE:
            *pivot = "base (extends +Y); vertical face at local Z=-0.5, ramps down to Y=0 at Z=+0.5";
            *dimensions = "width 1, height 1, length 1";
            return true;
        case MODEL3D_PRIM_NONE:
        case MODEL3D_PRIM_IMPORTED:
        default:
            return false;
    }
}

static bool ext_is(StrView path, const char *const *exts, size_t n) {
    size_t dot = path.len;
    for (size_t i = path.len; i-- > 0;)
        if (path.ptr[i] == '.') {
            dot = i;
            break;
        }
    if (dot == path.len) return false;
    const StrView ext = sv_make(path.ptr + dot + 1, path.len - dot - 1);
    for (size_t k = 0; k < n; k++) {
        const size_t len = strlen(exts[k]);
        if (len != ext.len) continue;
        size_t i = 0;
        while (i < len && tolower((unsigned char)ext.ptr[i]) == exts[k][i]) i++;
        if (i == len) return true;
    }
    return false;
}

bool model3d_is_path(StrView path) {
    static const char *const kExts[] = {"obj", "gltf", "glb", "iqm", "vox", "m3d"};
    return ext_is(path, kExts, sizeof kExts / sizeof kExts[0]);
}

// --- Loading -------------------------------------------------------------------------

static Model3DVec3 read_vec3(const JsonValue *arr, Model3DVec3 fallback) {
    if (!arr || arr->type != JSON_ARRAY || arr->len != 3) return fallback;
    const float f[3] = {fallback.x, fallback.y, fallback.z};
    float out[3];
    for (int i = 0; i < 3; i++) out[i] = arr->items[i].type == JSON_NUMBER ? (float)arr->items[i].number : f[i];
    return (Model3DVec3){out[0], out[1], out[2]};
}

static double num_or(const JsonValue *v, double fallback) { return v && v->type == JSON_NUMBER ? v->number : fallback; }

// Reads back the `extras.mep_lights` array model3d_save_gltf writes: the
// gfx importers are lights-unaware, so this re-parses a saved .gltf's own
// JSON for that one field. A no-op for anything else.
static void load_gltf_lights(StrView path, Model3DScene *out) {
    static const char *const kGltf[] = {"gltf"};
    if (!ext_is(path, kGltf, 1)) return;  // .glb is binary; saves are always plain .gltf
    Str p = str_from(path), text = STR_INIT;
    const bool read = fs_read_file(str_cstr(&p), &text);
    str_free(&p);
    if (!read) {
        str_free(&text);
        return;
    }
    JsonValue doc;
    json_init(&doc);
    if (json_parse(str_view(&text), &doc)) {
        const JsonValue *extras = json_object_get(&doc, SV_LIT("extras"));
        const JsonValue *lights = extras ? json_object_get(extras, SV_LIT("mep_lights")) : NULL;
        for (size_t i = 0; lights && lights->type == JSON_ARRAY && i < lights->len; i++) {
            const JsonValue *lj = &lights->items[i];
            Model3DLight light;
            model3d_light_init(&light);
            const JsonValue *name = json_object_get(lj, SV_LIT("name"));
            if (name && name->type == JSON_STRING) str_set(&light.name, str_view(&name->string));
            const JsonValue *type = json_object_get(lj, SV_LIT("type"));
            light.type = type && type->type == JSON_STRING && sv_eq_cstr(str_view(&type->string), "point") ? MODEL3D_LIGHT_POINT
                                                                                                          : MODEL3D_LIGHT_DIRECTIONAL;
            const JsonValue *pos = json_object_get(lj, SV_LIT("position"));
            if (pos) light.position = read_vec3(pos, light.position);
            const JsonValue *dir = json_object_get(lj, SV_LIT("direction"));
            if (dir) light.direction = read_vec3(dir, light.direction);
            const JsonValue *col = json_object_get(lj, SV_LIT("color"));
            if (col && col->type == JSON_ARRAY && col->len == 4)
                light.color = (Model3DColor){(float)num_or(&col->items[0], 1.0), (float)num_or(&col->items[1], 1.0),
                                             (float)num_or(&col->items[2], 1.0), (float)num_or(&col->items[3], 1.0)};
            const JsonValue *intensity = json_object_get(lj, SV_LIT("intensity"));
            light.intensity = intensity ? (float)num_or(intensity, 1.0) : 1.0f;
            const JsonValue *range = json_object_get(lj, SV_LIT("range"));
            light.range = range ? (float)num_or(range, 10.0) : 10.0f;
            const JsonValue *visible = json_object_get(lj, SV_LIT("visible"));
            light.visible = visible ? (visible->type == JSON_BOOL ? visible->boolean : true) : true;
            model3d_scene_add_light(out, &light);
            model3d_light_free(&light);
        }
    }
    json_free(&doc);
    str_free(&text);
}

// Reads a material map's texture back from the GPU into a new scene texture; -1 for none.
static int import_map(Model3DScene *out, const GfxMaterial *mat, int slot, StrView base) {
    const GfxTexture2D tex = mat->maps[slot].texture;
    if (tex.id == 0) return -1;
    GfxImage img = gfx_load_image_from_texture(tex);
    if (!img.data) return -1;
    Model3DTexture td;
    model3d_texture_init(&td);
    Str name = str_from(base);
    str_append(&name, SV_LIT("_tex"));
    extract_image(img, str_view(&name), &td);
    str_free(&name);
    gfx_unload_image(img);
    const int index = (int)out->textures.len;
    array_push(&out->textures, td);
    return index;
}

bool model3d_load_file(StrView path, Model3DScene *out, Str *error) {
    Str p = str_from(path);
    GfxModel model = gfx_load_model(str_cstr(&p));
    str_free(&p);
    if (model.meshCount <= 0) {
        if (error) {
            str_set(error, SV_LIT("no meshes loaded (missing file, or unsupported/corrupt format): "));
            str_append(error, path);
        }
        gfx_unload_model(model);
        return false;
    }
    const StrView base = base_name(path);
    for (int i = 0; i < model.meshCount; i++) {
        Model3DMesh md;
        model3d_mesh_init(&md);
        Str mesh_name = str_from(base), obj_name = str_from(base);
        if (model.meshCount > 1) {
            str_appendf(&mesh_name, "#%d", i);
            str_appendf(&obj_name, " %d", i + 1);
        }
        md.name = mesh_name;
        extract_mesh(&model.meshes[i], &md);
        const int mesh_index = (int)out->meshes.len;
        array_push(&out->meshes, md);

        Model3DObject obj;
        model3d_object_init(&obj);
        obj.name = obj_name;
        obj.mesh_index = mesh_index;
        obj.kind = MODEL3D_PRIM_IMPORTED;
        // Base colour, roughness/metallic scalars and up to four texture
        // maps (only the glTF importer fills the non-albedo slots).
        if (model.meshMaterial && model.materialCount > 0) {
            const int mat_idx = model.meshMaterial[i];
            if (mat_idx >= 0 && mat_idx < model.materialCount) {
                const GfxMaterial *src = &model.materials[mat_idx];
                const GfxColor c = src->maps[GFX_MATERIAL_MAP_ALBEDO].color;
                obj.color = (Model3DColor){(float)c.r / 255.0f, (float)c.g / 255.0f, (float)c.b / 255.0f, (float)c.a / 255.0f};
                obj.roughness = src->maps[GFX_MATERIAL_MAP_ROUGHNESS].value;
                obj.metallic = src->maps[GFX_MATERIAL_MAP_METALNESS].value;
                obj.texture_index = import_map(out, src, GFX_MATERIAL_MAP_ALBEDO, base);
                obj.normal_map_index = import_map(out, src, GFX_MATERIAL_MAP_NORMAL, base);
                obj.roughness_map_index = import_map(out, src, GFX_MATERIAL_MAP_ROUGHNESS, base);
                obj.metallic_map_index = import_map(out, src, GFX_MATERIAL_MAP_METALNESS, base);
            }
        }
        model3d_scene_add_object(out, &obj);
        model3d_object_free(&obj);
    }
    str_set(&out->source_path, path);
    gfx_unload_model(model);
    load_gltf_lights(path, out);
    return true;
}

// --- glTF export ---------------------------------------------------------------------

// Composite XYZ Euler degrees to the quaternion glTF's node.rotation wants.
static void euler_xyz_deg_to_quat(Model3DVec3 deg, float q[4]) {
    const float rx = deg.x * (kPi / 180.0f) * 0.5f;
    const float ry = deg.y * (kPi / 180.0f) * 0.5f;
    const float rz = deg.z * (kPi / 180.0f) * 0.5f;
    const float cx = cosf(rx), sx = sinf(rx), cy = cosf(ry), sy = sinf(ry), cz = cosf(rz), sz = sinf(rz);
    q[0] = sx * cy * cz - cx * sy * sz;
    q[1] = cx * sy * cz + sx * cy * sz;
    q[2] = cx * cy * sz - sx * sy * cz;
    q[3] = cx * cy * cz + sx * sy * sz;
}

static void set_num(JsonValue *obj, const char *key, double v) { json_set_number(json_object_set(obj, sv_from_cstr(key)), v); }
static void set_str(JsonValue *obj, const char *key, StrView v) { json_set_string(json_object_set(obj, sv_from_cstr(key)), v); }
static void push_num(JsonValue *arr, double v) { json_set_number(json_array_push(arr), v); }
// Moves `*v` into `obj[key]` (left null).
static void set_take(JsonValue *obj, const char *key, JsonValue *v) {
    JsonValue *slot = json_object_set(obj, sv_from_cstr(key));
    json_free(slot);
    *slot = *v;
    json_init(v);
}
static void push_take(JsonValue *arr, JsonValue *v) {
    JsonValue *slot = json_array_push(arr);
    *slot = *v;
    json_init(v);
}

typedef struct Gltf {
    Model3DBytes buffer;
    JsonValue buffer_views, accessors;
} Gltf;

static int append_view(Gltf *g, const void *data, size_t bytes, int target) {
    const size_t offset = g->buffer.len;
    if (bytes) {
        array_reserve(&g->buffer, g->buffer.len + bytes);
        memcpy(g->buffer.items + g->buffer.len, data, bytes);
        g->buffer.len += bytes;
    }
    JsonValue bv;
    json_init(&bv);
    json_set_object(&bv);
    set_num(&bv, "buffer", 0);
    set_num(&bv, "byteOffset", (int)offset);
    set_num(&bv, "byteLength", (int)bytes);
    set_num(&bv, "target", target);
    const int index = (int)json_size(&g->buffer_views);
    push_take(&g->buffer_views, &bv);
    return index;
}

static int append_float_accessor(Gltf *g, const Model3DFloats *f, int components, bool with_min_max) {
    if (f->len == 0) return -1;
    const int count = (int)f->len / components;
    const int bv = append_view(g, f->items, f->len * sizeof(float), 34962);  // ARRAY_BUFFER
    JsonValue acc;
    json_init(&acc);
    json_set_object(&acc);
    set_num(&acc, "bufferView", bv);
    set_num(&acc, "componentType", 5126);  // FLOAT
    set_num(&acc, "count", count);
    set_str(&acc, "type", components == 3 ? SV_LIT("VEC3") : SV_LIT("VEC2"));
    if (with_min_max && components == 3) {
        float lo[3] = {f->items[0], f->items[1], f->items[2]};
        float hi[3] = {f->items[0], f->items[1], f->items[2]};
        for (int v = 0; v < count; v++) {
            for (int c = 0; c < 3; c++) {
                const float val = f->items[(size_t)v * 3 + (size_t)c];
                lo[c] = fmin_(lo[c], val);
                hi[c] = fmax_(hi[c], val);
            }
        }
        JsonValue minj, maxj;
        json_init(&minj);
        json_init(&maxj);
        json_set_array(&minj);
        json_set_array(&maxj);
        for (int c = 0; c < 3; c++) {
            push_num(&minj, (double)lo[c]);
            push_num(&maxj, (double)hi[c]);
        }
        set_take(&acc, "min", &minj);
        set_take(&acc, "max", &maxj);
    }
    const int index = (int)json_size(&g->accessors);
    push_take(&g->accessors, &acc);
    return index;
}

static int append_index_accessor(Gltf *g, const Model3DIndices *ix) {
    if (ix->len == 0) return -1;
    const int bv = append_view(g, ix->items, ix->len * sizeof(unsigned int), 34963);  // ELEMENT_ARRAY_BUFFER
    JsonValue acc;
    json_init(&acc);
    json_set_object(&acc);
    set_num(&acc, "bufferView", bv);
    set_num(&acc, "componentType", 5125);  // UNSIGNED_INT
    set_num(&acc, "count", (int)ix->len);
    set_str(&acc, "type", SV_LIT("SCALAR"));
    const int index = (int)json_size(&g->accessors);
    push_take(&g->accessors, &acc);
    return index;
}

static void vec_array(JsonValue *arr, const float *v, int n) {
    json_init(arr);
    json_set_array(arr);
    for (int i = 0; i < n; i++) push_num(arr, (double)v[i]);
}

void model3d_gltf_text(const Model3DScene *scene, Str *out) {
    Gltf g;
    memset(&g, 0, sizeof g);
    json_init(&g.buffer_views);
    json_init(&g.accessors);
    json_set_array(&g.buffer_views);
    json_set_array(&g.accessors);
    JsonValue meshes_json, materials_json, nodes_json, scene_nodes, images_json, textures_json;
    JsonValue *arrays[] = {&meshes_json, &materials_json, &nodes_json, &scene_nodes, &images_json, &textures_json};
    for (size_t i = 0; i < sizeof arrays / sizeof arrays[0]; i++) {
        json_init(arrays[i]);
        json_set_array(arrays[i]);
    }

    // One accessor set per mesh, shared by every object referencing it --
    // but a separate glTF mesh + material per object, so objects sharing a
    // mesh keep their own colour.
    const size_t nm = scene->meshes.len;
    int *acc = (int *)xmalloc((nm ? nm : 1) * 4 * sizeof *acc);
    for (size_t mi = 0; mi < nm; mi++) {
        const Model3DMesh *md = &scene->meshes.items[mi];
        int *a = acc + mi * 4;
        a[0] = a[1] = a[2] = a[3] = -1;
        if (md->positions.len / 3 == 0) continue;
        a[0] = append_float_accessor(&g, &md->positions, 3, true);
        a[1] = append_float_accessor(&g, &md->normals, 3, false);
        a[2] = append_float_accessor(&g, &md->texcoords, 2, false);
        a[3] = append_index_accessor(&g, &md->indices);
    }

    // One glTF image + texture per scene texture, encoded as PNG.
    const size_t nt = scene->textures.len;
    int *tex_index = (int *)xmalloc((nt ? nt : 1) * sizeof *tex_index);
    for (size_t ti = 0; ti < nt; ti++) {
        tex_index[ti] = -1;
        const Model3DTexture *td = &scene->textures.items[ti];
        if (td->width <= 0 || td->height <= 0 || td->pixels.len < (size_t)td->width * (size_t)td->height * 4) continue;
        GfxImage img;
        memset(&img, 0, sizeof img);
        img.data = td->pixels.items;
        img.width = td->width;
        img.height = td->height;
        img.mipmaps = 1;
        img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
        size_t png_len = 0;
        unsigned char *png = gfx_export_image_to_memory(img, ".png", &png_len);
        if (!png || png_len == 0) {
            free(png);
            continue;
        }
        Str uri = str_from_cstr("data:image/png;base64,");
        base64_encode(&uri, png, png_len);
        free(png);
        JsonValue image_entry;
        json_init(&image_entry);
        json_set_object(&image_entry);
        set_str(&image_entry, "uri", str_view(&uri));
        str_free(&uri);
        const int image_index = (int)json_size(&images_json);
        push_take(&images_json, &image_entry);
        JsonValue texture_entry;
        json_init(&texture_entry);
        json_set_object(&texture_entry);
        set_num(&texture_entry, "source", image_index);
        tex_index[ti] = (int)json_size(&textures_json);
        push_take(&textures_json, &texture_entry);
    }

    for (size_t oi = 0; oi < scene->objects.len; oi++) {
        const Model3DObject *obj = &scene->objects.items[oi];
        JsonValue node, v;
        json_init(&node);
        json_set_object(&node);
        set_str(&node, "name", str_view(&obj->name));
        json_init(&v);
        json_set_object(&v);
        json_set_bool(json_object_set(&v, SV_LIT("visible")), obj->visible);
        set_take(&node, "extras", &v);
        const float t[3] = {obj->position.x, obj->position.y, obj->position.z};
        vec_array(&v, t, 3);
        set_take(&node, "translation", &v);
        float q[4];
        euler_xyz_deg_to_quat(obj->rotation_deg, q);
        vec_array(&v, q, 4);
        set_take(&node, "rotation", &v);
        const float s[3] = {obj->scale.x, obj->scale.y, obj->scale.z};
        vec_array(&v, s, 3);
        set_take(&node, "scale", &v);

        if (obj->mesh_index >= 0 && obj->mesh_index < (int)nm && acc[(size_t)obj->mesh_index * 4] >= 0) {
            const int *a = acc + (size_t)obj->mesh_index * 4;
            JsonValue pbr, material;
            json_init(&pbr);
            json_set_object(&pbr);
            const float col[4] = {obj->color.r, obj->color.g, obj->color.b, obj->color.a};
            vec_array(&v, col, 4);
            set_take(&pbr, "baseColorFactor", &v);
            set_num(&pbr, "metallicFactor", (double)obj->metallic);
            set_num(&pbr, "roughnessFactor", (double)obj->roughness);
            if (obj->texture_index >= 0 && obj->texture_index < (int)nt && tex_index[obj->texture_index] >= 0) {
                json_init(&v);
                json_set_object(&v);
                set_num(&v, "index", tex_index[obj->texture_index]);
                set_take(&pbr, "baseColorTexture", &v);
            }
            json_init(&material);
            json_set_object(&material);
            set_take(&material, "pbrMetallicRoughness", &pbr);
            // normalTexture round-trips; roughness/metallic *maps* have no
            // 1:1 glTF slot (only a combined texture) -- a documented scope cut.
            if (obj->normal_map_index >= 0 && obj->normal_map_index < (int)nt && tex_index[obj->normal_map_index] >= 0) {
                json_init(&v);
                json_set_object(&v);
                set_num(&v, "index", tex_index[obj->normal_map_index]);
                set_take(&material, "normalTexture", &v);
            }
            const int material_index = (int)json_size(&materials_json);
            push_take(&materials_json, &material);

            JsonValue attributes, primitive, primitives, mesh_json;
            json_init(&attributes);
            json_set_object(&attributes);
            set_num(&attributes, "POSITION", a[0]);
            if (a[1] >= 0) set_num(&attributes, "NORMAL", a[1]);
            if (a[2] >= 0) set_num(&attributes, "TEXCOORD_0", a[2]);
            json_init(&primitive);
            json_set_object(&primitive);
            set_take(&primitive, "attributes", &attributes);
            set_num(&primitive, "indices", a[3]);
            set_num(&primitive, "material", material_index);
            json_init(&primitives);
            json_set_array(&primitives);
            push_take(&primitives, &primitive);
            json_init(&mesh_json);
            json_set_object(&mesh_json);
            set_take(&mesh_json, "primitives", &primitives);
            const int mesh_json_index = (int)json_size(&meshes_json);
            push_take(&meshes_json, &mesh_json);
            set_num(&node, "mesh", mesh_json_index);
        }
        const int node_index = (int)json_size(&nodes_json);
        push_take(&nodes_json, &node);
        push_num(&scene_nodes, node_index);
    }

    JsonValue doc, v;
    json_init(&doc);
    json_set_object(&doc);
    json_init(&v);
    json_set_object(&v);
    set_str(&v, "version", SV_LIT("2.0"));
    set_str(&v, "generator", SV_LIT("mep 3D modeler"));
    set_take(&doc, "asset", &v);
    set_num(&doc, "scene", 0);
    // Lights round-trip through a custom `extras.mep_lights` array (a direct
    // field-for-field dump, read back by load_gltf_lights) rather than
    // KHR_lights_punctual's node-rotation encoding.
    if (scene->lights.len) {
        JsonValue lights_arr;
        json_init(&lights_arr);
        json_set_array(&lights_arr);
        for (size_t li = 0; li < scene->lights.len; li++) {
            const Model3DLight *l = &scene->lights.items[li];
            JsonValue lj;
            json_init(&lj);
            json_set_object(&lj);
            set_str(&lj, "name", str_view(&l->name));
            set_str(&lj, "type", l->type == MODEL3D_LIGHT_POINT ? SV_LIT("point") : SV_LIT("directional"));
            const float pos[3] = {l->position.x, l->position.y, l->position.z};
            vec_array(&v, pos, 3);
            set_take(&lj, "position", &v);
            const float dir[3] = {l->direction.x, l->direction.y, l->direction.z};
            vec_array(&v, dir, 3);
            set_take(&lj, "direction", &v);
            const float col[4] = {l->color.r, l->color.g, l->color.b, l->color.a};
            vec_array(&v, col, 4);
            set_take(&lj, "color", &v);
            set_num(&lj, "intensity", (double)l->intensity);
            set_num(&lj, "range", (double)l->range);
            json_set_bool(json_object_set(&lj, SV_LIT("visible")), l->visible);
            push_take(&lights_arr, &lj);
        }
        json_init(&v);
        json_set_object(&v);
        set_take(&v, "mep_lights", &lights_arr);
        set_take(&doc, "extras", &v);
    }
    JsonValue scene0, scenes_arr;
    json_init(&scene0);
    json_set_object(&scene0);
    set_take(&scene0, "nodes", &scene_nodes);
    json_init(&scenes_arr);
    json_set_array(&scenes_arr);
    push_take(&scenes_arr, &scene0);
    set_take(&doc, "scenes", &scenes_arr);
    set_take(&doc, "nodes", &nodes_json);
    set_take(&doc, "meshes", &meshes_json);
    set_take(&doc, "materials", &materials_json);
    if (json_size(&images_json)) {
        set_take(&doc, "images", &images_json);
        set_take(&doc, "textures", &textures_json);
    }
    set_take(&doc, "accessors", &g.accessors);
    set_take(&doc, "bufferViews", &g.buffer_views);
    JsonValue buf, buffers_arr;
    json_init(&buf);
    json_set_object(&buf);
    set_num(&buf, "byteLength", (int)g.buffer.len);
    Str uri = str_from_cstr("data:application/octet-stream;base64,");
    base64_encode(&uri, g.buffer.items, g.buffer.len);
    set_str(&buf, "uri", str_view(&uri));
    str_free(&uri);
    json_init(&buffers_arr);
    json_set_array(&buffers_arr);
    push_take(&buffers_arr, &buf);
    set_take(&doc, "buffers", &buffers_arr);

    json_dump(out, &doc);
    json_free(&doc);
    json_free(&images_json);
    json_free(&textures_json);
    array_free(&g.buffer);
    free(tex_index);
    free(acc);
}

bool model3d_save_gltf(const Model3DScene *scene, StrView path, Str *error) {
    Str text = STR_INIT;
    model3d_gltf_text(scene, &text);
    Str p = str_from(path);
    FILE *f = fopen(str_cstr(&p), "wb");
    bool ok = f != NULL;
    if (!ok) {
        if (error) {
            str_set(error, SV_LIT("could not open for writing: "));
            str_append(error, path);
        }
    } else {
        ok = fwrite(text.ptr ? text.ptr : "", 1, text.len, f) == text.len;
        if (fclose(f) != 0) ok = false;
        if (!ok && error) {
            str_set(error, SV_LIT("write failed: "));
            str_append(error, path);
        }
    }
    str_free(&p);
    str_free(&text);
    return ok;
}
