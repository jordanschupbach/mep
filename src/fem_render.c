#include "fem_render.h"

#include "fem_elem.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

// std::min / std::max semantics: the first argument unless the second is
// strictly smaller (larger).
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }

// The arrays are floats because that is what a renderer wants; the
// geometry checks below are doubles because an area summed over ten
// thousand triangles in single precision is not worth checking. The cast
// is explicit throughout because -Wdouble-promotion is on, and it is on
// for the good reason that a silent widening usually means someone
// forgot which precision they were in.
static double D(float v) { return (double)v; }

// Corner-node splits. Each row indexes into the element's node list.
//
// THE SIX-TETRAHEDRON HEXAHEDRON SPLIT IS NOT ARBITRARY: all six share
// the 0-6 diagonal, which makes the split *compatible* -- neighbouring
// hexahedra cut their shared face along the same diagonal, so the tets
// meet face to face and the interior faces cancel when the boundary is
// extracted. A split chosen per element would leave the boundary
// extraction reporting interior faces as surface, which draws a solid
// full of internal walls.
static const int kHexSplit[6][4] = {{0, 1, 2, 6}, {0, 2, 3, 6}, {0, 3, 7, 6},
                                    {0, 7, 4, 6}, {0, 4, 5, 6}, {0, 5, 1, 6}};
static const int kWedgeSplit[3][4] = {{0, 1, 2, 5}, {0, 1, 5, 4}, {0, 4, 5, 3}};
static const int kPyramidSplit[2][4] = {{0, 1, 2, 4}, {0, 2, 3, 4}};
// A quadratic tetrahedron on its own mid-edge nodes: four corner tets and
// an octahedron in the middle cut into four. Node order is the element
// library's -- corners 0..3 then edges (0,1), (1,2), (0,2), (0,3), (1,3),
// (2,3) as nodes 4..9.
static const int kTet10Split[8][4] = {{0, 4, 6, 7}, {4, 1, 5, 8}, {6, 5, 2, 9}, {7, 8, 9, 3},
                                      {4, 6, 7, 8}, {4, 6, 8, 5}, {6, 7, 8, 9}, {6, 8, 5, 9}};

static double volume(CadVec3 a, CadVec3 b, CadVec3 c, CadVec3 d) {
    return cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(d, a)) / 6.0;
}

void fem_tet_view_init(FemTetView *v) { memset(v, 0, sizeof *v); }

void fem_tet_view_free(FemTetView *v) {
    array_free(&v->tets);
    array_free(&v->element_of_tet);
}

void fem_render_mesh_init(FemRenderMesh *m) {
    memset(m, 0, sizeof *m);
    m->scale_used = 1.0;
}

void fem_render_mesh_free(FemRenderMesh *m) {
    array_free(&m->positions);
    array_free(&m->normals);
    array_free(&m->colors);
    array_free(&m->indices);
    array_free(&m->line_indices);
    fem_render_mesh_init(m);
}

#define RENDER_COPY_ARRAY(dst, src)                                                  \
    do {                                                                             \
        (dst)->items = NULL;                                                         \
        (dst)->len = (dst)->cap = 0;                                                 \
        if ((src)->len > 0) {                                                        \
            array_reserve((dst), (src)->len);                                        \
            memcpy((dst)->items, (src)->items, (src)->len * sizeof *(src)->items);   \
            (dst)->len = (src)->len;                                                 \
        }                                                                            \
    } while (0)

void fem_render_mesh_copy(FemRenderMesh *dst, const FemRenderMesh *src) {
    *dst = *src;
    RENDER_COPY_ARRAY(&dst->positions, &src->positions);
    RENDER_COPY_ARRAY(&dst->normals, &src->normals);
    RENDER_COPY_ARRAY(&dst->colors, &src->colors);
    RENDER_COPY_ARRAY(&dst->indices, &src->indices);
    RENDER_COPY_ARRAY(&dst->line_indices, &src->line_indices);
}

typedef struct Builder {
    FemRenderMesh *out;
    // THE SAME POINTS IN FULL PRECISION. The arrays a renderer wants are
    // floats, and an area summed back out of them over ten thousand
    // triangles carries about seven digits -- which is plenty to draw
    // with and not enough to check against a closed form. The section
    // area of a unit cube came out 2.5e-09 wrong for no reason but that.
    // These are the numbers the self-checks are computed from.
    CadVec3s exact;
    FemColorMap map;
    double low;
    double high;
} Builder;

static void builder_init(Builder *b, FemRenderMesh *out, FemColorMap map) {
    b->out = out;
    b->exact = (CadVec3s){NULL, 0, 0};
    b->map = map;
    b->low = 0.0;
    b->high = 1.0;
}

static unsigned int builder_vertex(Builder *b, CadVec3 position, double value) {
    FemRenderMesh *out = b->out;
    const unsigned int index = (unsigned int)(out->positions.len / 3);
    array_push(&b->exact, position);
    array_push(&out->positions, (float)position.x);
    array_push(&out->positions, (float)position.y);
    array_push(&out->positions, (float)position.z);
    for (int i = 0; i < 3; ++i) array_push(&out->normals, 0.0f);
    unsigned char rgba[4];
    const double span = b->high - b->low;
    // A CONSTANT FIELD IS NOT AN ERROR AND MUST NOT DIVIDE BY ZERO.
    // It happens on every uniform-stress model and on every
    // isosurface coloured by the field it is an isosurface of, and
    // the sensible picture is the middle of the map rather than
    // whichever end a NaN lands on.
    const double t = span > 0.0 ? (value - b->low) / span : 0.5;
    fem_map_color(b->map, t, rgba);
    for (int i = 0; i < 4; ++i) array_push(&out->colors, rgba[i]);
    return index;
}

static void builder_triangle(Builder *b, unsigned int x, unsigned int y, unsigned int z) {
    array_push(&b->out->indices, x);
    array_push(&b->out->indices, y);
    array_push(&b->out->indices, z);
}

static void finish_normals(FemRenderMesh *out, const CadVec3s *exact) {
    const size_t vertices = out->positions.len / 3;
    array_resize(&out->normals, vertices * 3);
    for (size_t i = 0; i < vertices * 3; ++i) out->normals.items[i] = 0.0f;
    out->area = 0.0;
    out->enclosed_volume = 0.0;
    for (size_t t = 0; t + 2 < out->indices.len; t += 3) {
        const unsigned int ia = out->indices.items[t], ib = out->indices.items[t + 1], ic = out->indices.items[t + 2];
        const CadVec3 a = exact->items[ia], b = exact->items[ib], c = exact->items[ic];
        const CadVec3 cross = cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a));
        out->area += 0.5 * cad_v3_length(cross);
        // The divergence theorem, as a sum over triangles: the enclosed
        // volume of a closed surface is the sum of a.(b x c)/6. On an
        // open surface it is meaningless, which is why the callers that
        // produce one say so rather than this trying to guess.
        out->enclosed_volume += cad_v3_dot(a, cad_v3_cross(b, c)) / 6.0;
        const unsigned int corners[3] = {ia, ib, ic};
        for (int k = 0; k < 3; ++k) {
            const size_t i = corners[k];
            // Weighted by the cross product's length, which is twice the
            // triangle's area: a vertex where a sliver meets a large
            // triangle should take its normal mostly from the large one.
            out->normals.items[i * 3 + 0] += (float)cross.x;
            out->normals.items[i * 3 + 1] += (float)cross.y;
            out->normals.items[i * 3 + 2] += (float)cross.z;
        }
    }
    for (size_t i = 0; i < vertices; ++i) {
        const double x = D(out->normals.items[i * 3]), y = D(out->normals.items[i * 3 + 1]),
                     z = D(out->normals.items[i * 3 + 2]);
        const double length = sqrt(x * x + y * y + z * z);
        if (!(length > 0.0)) continue;
        out->normals.items[i * 3 + 0] = (float)(x / length);
        out->normals.items[i * 3 + 1] = (float)(y / length);
        out->normals.items[i * 3 + 2] = (float)(z / length);
    }
    out->vertex_count = (int)vertices;
    out->triangle_count = (int)(out->indices.len / 3);
}

static void range_of(const double *values, size_t count, bool auto_range, double range_min, double range_max,
                     double *low, double *high) {
    if (!auto_range) {
        *low = range_min;
        *high = range_max;
        return;
    }
    *low = 0.0;
    *high = 0.0;
    bool first = true;
    for (size_t i = 0; i < count; ++i) {
        const double value = values[i];
        if (!isfinite(value)) continue;
        if (first) {
            *low = *high = value;
            first = false;
            continue;
        }
        *low = dmin(*low, value);
        *high = dmax(*high, value);
    }
}

// The length of the model's bounding-box diagonal, over its nodes (from
// the origin when there are none).
static double node_diagonal(const FemAnalysisModel *model) {
    CadVec3 low = model->nodes.len == 0 ? cad_v3(0.0, 0.0, 0.0) : model->nodes.items[0];
    CadVec3 high = low;
    for (size_t i = 0; i < model->nodes.len; ++i) {
        const CadVec3 p = model->nodes.items[i];
        low = cad_v3(dmin(low.x, p.x), dmin(low.y, p.y), dmin(low.z, p.z));
        high = cad_v3(dmax(high.x, p.x), dmax(high.y, p.y), dmax(high.z, p.z));
    }
    return cad_v3_length(cad_v3_sub(high, low));
}

static double choose_scale(const FemAnalysisModel *model, const CadVec3 *displacement, size_t count, bool auto_scale,
                           double fraction, double fixed) {
    if (!auto_scale) return fixed;
    double largest = 0.0;
    for (size_t i = 0; i < count; ++i) largest = dmax(largest, cad_v3_length(displacement[i]));
    const double diagonal = node_diagonal(model);
    if (!(largest > 0.0) || !(diagonal > 0.0)) return 1.0;
    return fraction * diagonal / largest;
}

static CadVec3 *deformed(const FemAnalysisModel *model, const CadVec3 *displacement, size_t count, double scale) {
    CadVec3 *out = malloc((model->nodes.len + 1) * sizeof *out);
    for (size_t i = 0; i < model->nodes.len; ++i) {
        out[i] = cad_v3_add(model->nodes.items[i],
                            i < count ? cad_v3_scale(displacement[i], scale) : cad_v3(0.0, 0.0, 0.0));
    }
    return out;
}

// --- Marching tetrahedra ---------------------------------------------------
//
// One tetrahedron, four nodal values, one level. THE WHOLE OF THE
// SUBJECT IS THAT THERE IS NO AMBIGUOUS CASE: with one vertex on one side
// the surface is a triangle, with two on each side it is a quadrilateral,
// and neither admits a second topology to choose wrongly. The vertices of
// the polygon lie on edges, at a position linear in the values, so a
// shared edge produces the same point in both tets that own it and the
// result is watertight by construction rather than by care.

typedef struct March {
    const CadVec3 *corner;
    const double *value;
    const double *colour;
    double level;
    CadVec3 p[4];
    double s[4];
} March;

static void march_cross(March *m, int a, int b, int at) {
    const double span = m->value[b] - m->value[a];
    const double t = span != 0.0 ? (m->level - m->value[a]) / span : 0.5;
    m->p[at] = cad_v3_add(m->corner[a], cad_v3_scale(cad_v3_sub(m->corner[b], m->corner[a]), t));
    m->s[at] = m->colour[a] + (m->colour[b] - m->colour[a]) * t;
}

static void swap_v3(CadVec3 *a, CadVec3 *b) {
    const CadVec3 t = *a;
    *a = *b;
    *b = t;
}

static void swap_d(double *a, double *b) {
    const double t = *a;
    *a = *b;
    *b = t;
}

static void march_orient(March *m, int count, CadVec3 outward) {
    const CadVec3 *p = m->p;
    if (cad_v3_dot(cad_v3_cross(cad_v3_sub(p[1], p[0]), cad_v3_sub(p[2], p[0])), outward) >= 0.0) return;
    swap_v3(&m->p[0], &m->p[count - 1]);
    swap_d(&m->s[0], &m->s[count - 1]);
    if (count == 4) {
        swap_v3(&m->p[1], &m->p[2]);
        swap_d(&m->s[1], &m->s[2]);
    }
}

// Fills m->p and m->s with the polygon's corners and returns how many
// there are: 0 (the level misses the tet), 3 or 4.
static int march_tet(March *m) {
    int below[4];
    int above[4];
    int below_count = 0;
    int above_count = 0;
    for (int i = 0; i < 4; ++i) {
        if (m->value[i] < m->level) {
            below[below_count++] = i;
        } else {
            above[above_count++] = i;
        }
    }
    if (below_count == 0 || above_count == 0) return 0;
    // WOUND TOWARDS INCREASING FIELD, EVERY TIME. Without this the
    // triangles come out with whatever orientation the case analysis
    // happened to give, which is invisible in a picture with two-sided
    // lighting and makes the enclosed volume meaningless -- the sphere
    // below reported 0.044 against its true 0.113 while its area was
    // right to a fraction of a percent. The direction from a vertex
    // below the level to one above it is the direction the surface
    // normal must have, and that needs no case analysis at all.
    const CadVec3 outward = cad_v3_sub(m->corner[above[0]], m->corner[below[0]]);
    if (below_count == 1 || above_count == 1) {
        const int alone = below_count == 1 ? below[0] : above[0];
        const int *others = below_count == 1 ? above : below;
        for (int i = 0; i < 3; ++i) march_cross(m, alone, others[i], i);
        march_orient(m, 3, outward);
        return 3;
    }
    // Two and two: the quadrilateral's corners must go round it rather
    // than criss-cross, so the edges are listed in an order that walks
    // the loop -- below0-above0, above0-below1, below1-above1,
    // above1-below0.
    march_cross(m, below[0], above[0], 0);
    march_cross(m, below[1], above[0], 1);
    march_cross(m, below[1], above[1], 2);
    march_cross(m, below[0], above[1], 3);
    march_orient(m, 4, outward);
    return 4;
}

bool fem_decompose(const FemAnalysisModel *model, FemTetView *out, Str *error) {
    fem_tet_view_free(out);
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        const int *n = element->nodes.items;
        const int (*split)[4] = NULL;
        size_t count = 0;
        switch (element->shape) {
            case FEM_SHAPE_TET4: {
                static const int kTet4[1][4] = {{0, 1, 2, 3}};
                split = kTet4;
                count = 1;
                break;
            }
            case FEM_SHAPE_TET10:
                split = kTet10Split;
                count = 8;
                break;
            case FEM_SHAPE_HEX8:
            case FEM_SHAPE_HEX20:
                split = kHexSplit;
                count = 6;
                break;
            case FEM_SHAPE_WEDGE6:
            case FEM_SHAPE_WEDGE15:
                split = kWedgeSplit;
                count = 3;
                break;
            case FEM_SHAPE_PYR5:
                split = kPyramidSplit;
                count = 2;
                break;
            default:
                str_clear(error);
                str_append_cstr(error, "cannot draw a ");
                str_append_cstr(error, fem_element_shape_name(element->shape));
                str_append_cstr(error, ": it has no volume to decompose");
                return false;
        }
        for (size_t k = 0; k < count; ++k) {
            FemTet tet = {{n[split[k][0]], n[split[k][1]], n[split[k][2]], n[split[k][3]]}};
            // Wound so that the volume is positive, always. Everything
            // downstream -- the outward face test, the marching cases --
            // is easier to reason about when that is guaranteed here once
            // than when each caller has to allow for either.
            if (volume(model->nodes.items[tet.v[0]], model->nodes.items[tet.v[1]], model->nodes.items[tet.v[2]],
                       model->nodes.items[tet.v[3]]) < 0.0) {
                const int t = tet.v[1];
                tet.v[1] = tet.v[2];
                tet.v[2] = t;
            }
            array_push(&out->tets, tet);
            array_push(&out->element_of_tet, (int)e);
        }
    }
    return true;
}

// One tet face met during boundary extraction: its sorted vertices (the
// key every tet sharing it agrees on), and its three vertices followed by
// the tet's fourth as the first tet to meet it listed them.
typedef struct FaceSeen {
    int key[3];
    int face[4];
} FaceSeen;

typedef struct FacesSeen {
    FaceSeen *items;
    size_t len, cap;
} FacesSeen;

// Lexicographic order on the keys: the order a std::map of them iterates in.
static int cmp_face_key(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const FaceSeen *x = a, *y = b;
    for (int i = 0; i < 3; ++i) {
        if (x->key[i] != y->key[i]) return x->key[i] < y->key[i] ? -1 : 1;
    }
    return 0;
}

static void sort3(int k[3]) {
    for (int i = 1; i < 3; ++i) {
        for (int j = i; j > 0 && k[j] < k[j - 1]; --j) {
            const int t = k[j];
            k[j] = k[j - 1];
            k[j - 1] = t;
        }
    }
}

bool fem_boundary_triangles(const FemAnalysisModel *model, const FemTetView *view, FemTris *out, Str *error) {
    out->len = 0;
    (void)error;
    static const int kFaces[4][3] = {{1, 2, 3}, {0, 3, 2}, {0, 1, 3}, {0, 2, 1}};
    // Each face keyed by its sorted vertices, carrying, for the first tet
    // to claim it, its three vertices followed by the tet's fourth -- the
    // vertex opposite the face, which is what says which way is out and
    // which the second pass has no other way to find. Sorted stably by
    // key, every face's claims sit together with the first one first, so
    // a group of one is a face exactly one tet claimed.
    FacesSeen seen = {NULL, 0, 0};
    array_reserve(&seen, view->tets.len * 4);
    for (size_t t = 0; t < view->tets.len; ++t) {
        const int *tet = view->tets.items[t].v;
        for (int f = 0; f < 4; ++f) {
            FaceSeen rec;
            rec.face[0] = tet[kFaces[f][0]];
            rec.face[1] = tet[kFaces[f][1]];
            rec.face[2] = tet[kFaces[f][2]];
            rec.face[3] = tet[f];
            memcpy(rec.key, rec.face, sizeof rec.key);
            sort3(rec.key);
            array_push(&seen, rec);
        }
    }
    sort_stable(seen.items, seen.len, sizeof(FaceSeen), cmp_face_key, NULL);
    for (size_t i = 0; i < seen.len;) {
        size_t j = i + 1;
        while (j < seen.len && cmp_face_key(&seen.items[i], &seen.items[j], NULL) == 0) ++j;
        if (j - i == 1) {
            const int *face = seen.items[i].face;
            const CadVec3 a = model->nodes.items[face[0]];
            const CadVec3 b = model->nodes.items[face[1]];
            const CadVec3 c = model->nodes.items[face[2]];
            const CadVec3 inside = model->nodes.items[face[3]];
            FemTri triangle = {{face[0], face[1], face[2]}};
            // FLIPPED BY TEST RATHER THAN BY CONVENTION. Working out which
            // winding a face table gives for a tet of known orientation is
            // the kind of reasoning that is right four times out of five, and
            // the fifth shows up as a black patch in a render. Pointing the
            // normal away from the vertex that is definitely inside cannot be
            // got wrong.
            if (cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(a, inside)) < 0.0) {
                const int t = triangle.v[1];
                triangle.v[1] = triangle.v[2];
                triangle.v[2] = t;
            }
            array_push(out, triangle);
        }
        i = j;
    }
    array_free(&seen);
    return true;
}

static const FemRenderOptions kDefaultRender = FEM_RENDER_OPTIONS_INIT;

bool fem_render_surface(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                        const double *values, size_t value_count, const FemRenderOptions *options,
                        FemRenderMesh *out, Str *error) {
    if (options == NULL) options = &kDefaultRender;
    fem_render_mesh_free(out);
    if (value_count != model->nodes.len) {
        str_set(error, sv_from_cstr("the field is not one value per node"));
        return false;
    }
    FemTetView view;
    fem_tet_view_init(&view);
    FemTris triangles = {NULL, 0, 0};
    if (!fem_decompose(model, &view, error) || !fem_boundary_triangles(model, &view, &triangles, error)) {
        fem_tet_view_free(&view);
        array_free(&triangles);
        return false;
    }

    const double scale = options->undeformed
                             ? 0.0
                             : choose_scale(model, displacement, displacement_count, options->auto_scale,
                                            options->auto_scale_fraction, options->displacement_scale);
    CadVec3 *moved = deformed(model, displacement, displacement_count, scale);
    out->scale_used = scale;
    Builder build;
    builder_init(&build, out, options->color_map);
    range_of(values, value_count, options->auto_range, options->range_min, options->range_max, &build.low,
             &build.high);
    out->field_min = build.low;
    out->field_max = build.high;

    const CadVec3 normal = cad_v3_length_squared(options->clip_normal) > 0.0 ? cad_v3_normalized(options->clip_normal)
                                                                             : cad_v3(1.0, 0.0, 0.0);
    // One vertex per node, shared between the triangles that meet there,
    // so the colour and the normal interpolate smoothly across the
    // surface. De-indexing -- giving every triangle its own three
    // vertices, as every importer in this tree used to do to dodge a
    // 16-bit index cap -- would turn a smooth contour into a faceted one.
    unsigned int *index_of_node = malloc((model->nodes.len + 1) * sizeof *index_of_node);
    for (size_t i = 0; i < model->nodes.len; ++i) index_of_node[i] = 0xFFFFFFFFu;
    for (size_t t = 0; t < triangles.len; ++t) {
        const int *triangle = triangles.items[t].v;
        if (options->clip) {
            // WHOLLY ON THE KEPT SIDE, not merely touching it. Keeping
            // every triangle with one vertex across leaves a slab of the
            // discarded half attached -- on a cube cut down the middle,
            // an extra ring of area one. Triangles are not cut, so the
            // exposed edge is ragged wherever the mesh does not line up
            // with the plane; the clean flat face is what
            // fem_render_section is for, and the two are meant to be
            // drawn together.
            bool keep = true;
            for (int i = 0; i < 3; ++i) {
                if (cad_v3_dot(cad_v3_sub(model->nodes.items[triangle[i]], options->clip_point), normal) < 0.0) {
                    keep = false;
                }
            }
            if (!keep) continue;
        }
        unsigned int corner[3];
        for (int i = 0; i < 3; ++i) {
            const int node = triangle[i];
            if (index_of_node[node] == 0xFFFFFFFFu) {
                index_of_node[node] = builder_vertex(&build, moved[node], values[node]);
            }
            corner[i] = index_of_node[node];
        }
        builder_triangle(&build, corner[0], corner[1], corner[2]);
    }
    finish_normals(out, &build.exact);
    free(index_of_node);
    free(moved);
    array_free(&build.exact);
    fem_tet_view_free(&view);
    array_free(&triangles);
    return true;
}

static bool render_level_set(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                             const double *values, size_t value_count, double level, const double *colour_by,
                             size_t colour_count, const FemRenderOptions *options, FemRenderMesh *out,
                             Str *error) {
    fem_render_mesh_free(out);
    if (value_count != model->nodes.len) {
        str_set(error, sv_from_cstr("the field is not one value per node"));
        return false;
    }
    const double *shade = colour_count == 0 ? values : colour_by;
    const size_t shade_count = colour_count == 0 ? value_count : colour_count;
    if (shade_count != model->nodes.len) {
        str_set(error, sv_from_cstr("the colouring field is not one value per node"));
        return false;
    }
    FemTetView view;
    fem_tet_view_init(&view);
    if (!fem_decompose(model, &view, error)) {
        fem_tet_view_free(&view);
        return false;
    }
    const double scale = options->undeformed
                             ? 0.0
                             : choose_scale(model, displacement, displacement_count, options->auto_scale,
                                            options->auto_scale_fraction, options->displacement_scale);
    CadVec3 *moved = deformed(model, displacement, displacement_count, scale);
    out->scale_used = scale;
    Builder build;
    builder_init(&build, out, options->color_map);
    range_of(shade, shade_count, options->auto_range, options->range_min, options->range_max, &build.low,
             &build.high);
    out->field_min = build.low;
    out->field_max = build.high;

    for (size_t t = 0; t < view.tets.len; ++t) {
        const int *tet = view.tets.items[t].v;
        CadVec3 corner[4];
        double value[4];
        double colour[4];
        for (int i = 0; i < 4; ++i) {
            corner[i] = moved[tet[i]];
            value[i] = values[tet[i]];
            colour[i] = shade[tet[i]];
        }
        March m;
        m.corner = corner;
        m.value = value;
        m.colour = colour;
        m.level = level;
        const int count = march_tet(&m);
        if (count == 0) continue;
        unsigned int index[4];
        for (int i = 0; i < count; ++i) index[i] = builder_vertex(&build, m.p[i], m.s[i]);
        builder_triangle(&build, index[0], index[1], index[2]);
        if (count == 4) builder_triangle(&build, index[0], index[2], index[3]);
    }
    finish_normals(out, &build.exact);
    free(moved);
    array_free(&build.exact);
    fem_tet_view_free(&view);
    return true;
}

bool fem_render_isosurface(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                           const double *values, size_t value_count, double level, const double *colour_by,
                           size_t colour_count, const FemRenderOptions *options, FemRenderMesh *out, Str *error) {
    if (options == NULL) options = &kDefaultRender;
    return render_level_set(model, displacement, displacement_count, values, value_count, level, colour_by,
                            colour_count, options, out, error);
}

bool fem_render_section(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                        const double *values, size_t value_count, CadVec3 point, CadVec3 normal,
                        const FemRenderOptions *options, FemRenderMesh *out, Str *error) {
    if (options == NULL) options = &kDefaultRender;
    if (cad_v3_length_squared(normal) <= 0.0) {
        str_set(error, sv_from_cstr("the cutting plane has no normal"));
        return false;
    }
    // A SECTION IS AN ISOSURFACE OF THE SIGNED DISTANCE TO THE PLANE, at
    // level zero. Writing it any other way would be writing the
    // polygon-through-a-tetrahedron code a second time, and the second
    // copy is where the two would come to disagree about a degenerate
    // case.
    const CadVec3 unit = cad_v3_normalized(normal);
    double *distance = malloc((model->nodes.len + 1) * sizeof *distance);
    for (size_t i = 0; i < model->nodes.len; ++i) {
        distance[i] = cad_v3_dot(cad_v3_sub(model->nodes.items[i], point), unit);
    }
    const bool ok = render_level_set(model, displacement, displacement_count, distance, model->nodes.len, 0.0,
                                     values, value_count, options, out, error);
    free(distance);
    return ok;
}

static const FemVectorOptions kDefaultVectors = FEM_VECTOR_OPTIONS_INIT;

bool fem_render_vectors(const FemAnalysisModel *model, const CadVec3 *at, size_t at_count, const CadVec3 *vectors,
                        size_t vector_count, const FemVectorOptions *options, FemRenderMesh *out, Str *error) {
    if (options == NULL) options = &kDefaultVectors;
    fem_render_mesh_free(out);
    if (at_count != vector_count) {
        str_set(error, sv_from_cstr("there is not one position per vector"));
        return false;
    }
    const int stride = options->stride < 1 ? 1 : options->stride;
    double largest = 0.0;
    for (size_t i = 0; i < vector_count; ++i) largest = dmax(largest, cad_v3_length(vectors[i]));
    double scale = options->scale;
    if (options->auto_scale) {
        const double diagonal = node_diagonal(model);
        scale = largest > 0.0 && diagonal > 0.0 ? options->auto_scale_fraction * diagonal / largest : 1.0;
    }
    out->scale_used = scale;
    double *magnitude = malloc((vector_count + 1) * sizeof *magnitude);
    for (size_t i = 0; i < vector_count; ++i) magnitude[i] = cad_v3_length(vectors[i]);
    Builder build;
    builder_init(&build, out, options->color_map);
    if (options->auto_range) {
        range_of(magnitude, vector_count, true, 0.0, 0.0, &build.low, &build.high);
    } else {
        build.low = options->range_min;
        build.high = options->range_max;
    }
    out->field_min = build.low;
    out->field_max = build.high;

    for (size_t i = 0; i < at_count; i += (size_t)stride) {
        const CadVec3 tail = at[i];
        const CadVec3 arrow = cad_v3_scale(vectors[i], scale);
        if (!(cad_v3_length_squared(arrow) > 0.0)) continue;
        const CadVec3 tip = cad_v3_add(tail, arrow);
        const unsigned int a = builder_vertex(&build, tail, magnitude[i]);
        const unsigned int b = builder_vertex(&build, tip, magnitude[i]);
        array_push(&out->line_indices, a);
        array_push(&out->line_indices, b);
        // A head made of two barbs in a plane containing the shaft. Two
        // is enough to read the direction from any angle that is not
        // exactly along the shaft, and it costs four vertices rather than
        // the dozens a cone would.
        CadVec3 sideways = cad_v3_cross(arrow, cad_v3(0.0, 0.0, 1.0));
        if (cad_v3_length_squared(sideways) < cad_v3_length_squared(arrow) * 1e-12) {
            sideways = cad_v3_cross(arrow, cad_v3(0.0, 1.0, 0.0));
        }
        if (cad_v3_length_squared(sideways) <= 0.0) continue;
        sideways = cad_v3_scale(cad_v3_normalized(sideways), cad_v3_length(arrow) * options->head_fraction * 0.5);
        const CadVec3 back = cad_v3_sub(tip, cad_v3_scale(arrow, options->head_fraction));
        const CadVec3 barbs[2] = {cad_v3_add(back, sideways), cad_v3_sub(back, sideways)};
        for (int k = 0; k < 2; ++k) {
            const unsigned int c = builder_vertex(&build, barbs[k], magnitude[i]);
            array_push(&out->line_indices, b);
            array_push(&out->line_indices, c);
        }
    }
    out->vertex_count = (int)(out->positions.len / 3);
    array_resize(&out->normals, out->positions.len);
    for (size_t i = 0; i < out->normals.len; ++i) out->normals.items[i] = 0.0f;
    free(magnitude);
    array_free(&build.exact);
    return true;
}
