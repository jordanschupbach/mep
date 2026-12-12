#include "cad_drawing.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"

// std::max / std::min, NaN handling included.
static double dmax(double a, double b) { return a < b ? b : a; }
static int imax(int a, int b) { return a < b ? b : a; }
static int imin(int a, int b) { return b < a ? b : a; }

// HEAD's default-constructed Interval: [0, 0], not empty.
static CadInterval zero_interval(void) { return cad_interval(0.0, 0.0); }

// A ray/triangle intersection, Moller-Trumbore. Used to ask "is there
// material between this point and the viewer", which is the only question
// hidden-line removal asks.
static bool ray_hits_triangle(CadVec3 origin, CadVec3 direction, CadVec3 a, CadVec3 b, CadVec3 c, double *out_t) {
    const CadVec3 edge1 = cad_v3_sub(b, a);
    const CadVec3 edge2 = cad_v3_sub(c, a);
    const CadVec3 h = cad_v3_cross(direction, edge2);
    const double determinant = cad_v3_dot(edge1, h);
    if (fabs(determinant) < 1e-15) return false;
    const double inverse = 1.0 / determinant;
    const CadVec3 s = cad_v3_sub(origin, a);
    const double u = inverse * cad_v3_dot(s, h);
    if (u < 0.0 || u > 1.0) return false;
    const CadVec3 q = cad_v3_cross(s, edge1);
    const double v = inverse * cad_v3_dot(direction, q);
    if (v < 0.0 || u + v > 1.0) return false;
    const double t = inverse * cad_v3_dot(edge2, q);
    if (t <= 0.0) return false;
    *out_t = t;
    return true;
}

typedef struct Sizes {
    size_t *items;
    size_t len, cap;
} Sizes;

typedef struct Box2 {
    CadInterval x, y;
} Box2;

// A uniform grid over the projected triangles, so that a point is tested
// against the few triangles that could cover it rather than all of them.
// Without it a drawing of anything real is quadratic and unusably slow.
typedef struct ProjectedIndex {
    const CadTessellationMesh *mesh;
    struct {
        Box2 *items;
        size_t len, cap;
    } boxes;
    struct {
        Sizes *items;
        size_t len, cap;
    } buckets;
    CadInterval extent_x;
    CadInterval extent_y;
    int cells;
} ProjectedIndex;

static void index_cells(const ProjectedIndex *index, CadInterval x, CadInterval y, int *x0, int *x1, int *y0,
                        int *y1) {
    const double width = dmax(1e-12, index->extent_x.hi - index->extent_x.lo);
    const double height = dmax(1e-12, index->extent_y.hi - index->extent_y.lo);
    const int top = index->cells - 1;
    *x0 = imax(0, imin(top, (int)((x.lo - index->extent_x.lo) / width * index->cells)));
    *x1 = imax(0, imin(top, (int)((x.hi - index->extent_x.lo) / width * index->cells)));
    *y0 = imax(0, imin(top, (int)((y.lo - index->extent_y.lo) / height * index->cells)));
    *y1 = imax(0, imin(top, (int)((y.hi - index->extent_y.lo) / height * index->cells)));
}

static CadVec3 mesh_corner(const CadTessellationMesh *mesh, size_t t, size_t k) {
    return mesh->positions.items[(size_t)mesh->indices.items[t * 3 + k]];
}

static void index_build(ProjectedIndex *index, const CadTessellationMesh *mesh, CadVec3 right, CadVec3 up) {
    memset(index, 0, sizeof *index);
    index->extent_x = cad_interval_empty();
    index->extent_y = cad_interval_empty();
    index->mesh = mesh;
    const size_t triangles = (size_t)cad_tessellation_mesh_triangle_count(mesh);
    for (size_t t = 0; t < triangles; ++t) {
        // (Starting from [0, 0], as HEAD's default Interval did: every
        // box reaches the origin.)
        Box2 box = {zero_interval(), zero_interval()};
        for (size_t k = 0; k < 3; ++k) {
            const CadVec3 p = mesh_corner(mesh, t, k);
            cad_interval_expand(&box.x, cad_v3_dot(p, right));
            cad_interval_expand(&box.y, cad_v3_dot(p, up));
        }
        array_push(&index->boxes, box);
        cad_interval_expand(&index->extent_x, box.x.lo);
        cad_interval_expand(&index->extent_x, box.x.hi);
        cad_interval_expand(&index->extent_y, box.y.lo);
        cad_interval_expand(&index->extent_y, box.y.hi);
    }
    if (triangles == 0) return;
    index->cells = imax(1, (int)(sqrt((double)triangles) / 2.0));
    const size_t count = (size_t)(index->cells * index->cells);
    for (size_t i = 0; i < count; ++i) {
        const Sizes empty = {NULL, 0, 0};
        array_push(&index->buckets, empty);
    }
    for (size_t t = 0; t < triangles; ++t) {
        int x0 = 0;
        int x1 = 0;
        int y0 = 0;
        int y1 = 0;
        index_cells(index, index->boxes.items[t].x, index->boxes.items[t].y, &x0, &x1, &y0, &y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) array_push(&index->buckets.items[(size_t)(y * index->cells + x)], t);
        }
    }
}

static void index_free(ProjectedIndex *index) {
    for (size_t i = 0; i < index->buckets.len; ++i) array_free(&index->buckets.items[i]);
    array_free(&index->buckets);
    array_free(&index->boxes);
}

// Is `point` behind any triangle, looking along `direction`?
static bool index_occluded(const ProjectedIndex *index, CadVec3 point, CadVec3 direction, CadVec3 right, CadVec3 up,
                           double bias) {
    if (index->mesh == NULL || index->cells == 0) return false;
    const double px = cad_v3_dot(point, right);
    const double py = cad_v3_dot(point, up);
    CadInterval x = zero_interval();
    cad_interval_expand(&x, px);
    CadInterval y = zero_interval();
    cad_interval_expand(&y, py);
    int x0 = 0;
    int x1 = 0;
    int y0 = 0;
    int y1 = 0;
    index_cells(index, x, y, &x0, &x1, &y0, &y1);
    // The ray runs *backwards* along the view direction: from the point
    // towards the viewer. Anything it hits is in front.
    const CadVec3 towards_viewer = cad_v3_scale(direction, -1.0);
    const CadVec3 origin = cad_v3_add(point, cad_v3_scale(towards_viewer, bias));
    const CadTessellationMesh *mesh = index->mesh;
    for (int cy = y0; cy <= y1; ++cy) {
        for (int cx = x0; cx <= x1; ++cx) {
            const Sizes *bucket = &index->buckets.items[(size_t)(cy * index->cells + cx)];
            for (size_t i = 0; i < bucket->len; ++i) {
                const size_t t = bucket->items[i];
                const Box2 *box = &index->boxes.items[t];
                if (px < box->x.lo || px > box->x.hi) continue;
                if (py < box->y.lo || py > box->y.hi) continue;
                double distance = 0.0;
                if (ray_hits_triangle(origin, towards_viewer, mesh_corner(mesh, t, 0), mesh_corner(mesh, t, 1),
                                      mesh_corner(mesh, t, 2), &distance)) {
                    return true;
                }
            }
        }
    }
    return false;
}

void cad_drawing_view_init(CadDrawingView *view) {
    memset(view, 0, sizeof *view);
    view->x = zero_interval();
    view->y = zero_interval();
}

void cad_drawing_view_free(CadDrawingView *view) { array_free(&view->segments); }

typedef struct Projection {
    CadVec3 right, up;
    double size;
    CadDrawingView *out;
} Projection;

static CadVec2 project(const Projection *p, CadVec3 v) { return cad_v2(cad_v3_dot(v, p->right), cad_v3_dot(v, p->up)); }

static void add_segment(const Projection *p, CadVec3 a, CadVec3 b, bool hidden, CadEntityId edge) {
    CadDrawingSegment segment;
    segment.a = project(p, a);
    segment.b = project(p, b);
    // An edge pointing straight at the viewer projects to a point, and a
    // drawing does not draw those. A cube seen square on has four of them
    // -- the ones running away from you -- and leaving them in gives a
    // view with twelve lines in it, four of which are invisible and all of
    // which confuse anything counting.
    if (cad_v2_length(cad_v2_sub(segment.b, segment.a)) <= p->size * 1e-9) return;
    segment.hidden = hidden;
    segment.edge = edge;
    CadDrawingView *out = p->out;
    cad_interval_expand(&out->x, segment.a.x);
    cad_interval_expand(&out->x, segment.b.x);
    cad_interval_expand(&out->y, segment.a.y);
    cad_interval_expand(&out->y, segment.b.y);
    if (hidden) {
        ++out->hidden;
    } else {
        ++out->visible;
    }
    array_push(&out->segments, segment);
}

// A mesh edge between two welded vertices, and the triangle it came from.
typedef struct MeshEdge {
    int a, b;
    size_t triangle;
} MeshEdge;

typedef struct MeshEdges {
    MeshEdge *items;
    size_t len, cap;
} MeshEdges;

static int compare_mesh_edges(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const MeshEdge *p = x;
    const MeshEdge *q = y;
    if (p->a != q->a) return p->a < q->a ? -1 : 1;
    if (p->b != q->b) return p->b < q->b ? -1 : 1;
    return 0;
}

static double facing(const CadTessellationMesh *mesh, size_t t, CadVec3 forward) {
    const CadVec3 a = mesh_corner(mesh, t, 0);
    const CadVec3 b = mesh_corner(mesh, t, 1);
    const CadVec3 c = mesh_corner(mesh, t, 2);
    return cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), forward);
}

static void append_mesh(CadTessellationMesh *mesh, const CadTessellationMesh *one) {
    const int base = cad_tessellation_mesh_vertex_count(mesh);
    for (size_t i = 0; i < one->positions.len; ++i) array_push(&mesh->positions, one->positions.items[i]);
    for (size_t i = 0; i < one->normals.len; ++i) array_push(&mesh->normals, one->normals.items[i]);
    for (size_t i = 0; i < one->indices.len; ++i) array_push(&mesh->indices, base + one->indices.items[i]);
    for (size_t i = 0; i < one->triangle_face.len; ++i) array_push(&mesh->triangle_face, one->triangle_face.items[i]);
}

bool cad_make_drawing_view(const CadModel *model, const CadEntityId *bodies, size_t body_count,
                           const CadDrawingViewOptions *options, CadDrawingView *out, Str *error) {
    str_clear(error);
    cad_drawing_view_free(out);
    cad_drawing_view_init(out);
    if (body_count == 0) {
        str_append_cstr(error, "there are no bodies to draw");
        return false;
    }
    const double length = cad_v3_length(options->direction);
    if (!(length > 0.0)) {
        str_append_cstr(error, "the view direction has no direction");
        return false;
    }
    const CadVec3 forward = cad_v3_scale(options->direction, 1.0 / length);
    CadVec3 up = cad_v3_sub(options->up, cad_v3_scale(forward, cad_v3_dot(forward, options->up)));
    if (!(cad_v3_length(up) > 1e-12)) up = cad_vec3_any_perpendicular(forward);
    up = cad_v3_normalized(up);
    const CadVec3 right = cad_v3_normalized(cad_v3_cross(up, forward));

    // One mesh for the whole view: hiding is a question about the scene,
    // not about each body separately, so a body behind another has to be
    // hidden by it.
    CadTessellationMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    for (size_t i = 0; i < body_count; ++i) {
        CadTessellationMesh one;
        memset(&one, 0, sizeof one);
        const bool ok = cad_tessellate_body(model, bodies[i], &options->tessellation, &one, error);
        if (ok) append_mesh(&mesh, &one);
        cad_tessellation_mesh_free(&one);
        if (!ok) {
            cad_tessellation_mesh_free(&mesh);
            return false;
        }
    }
    CadBox3 extent = cad_box3_empty();
    for (size_t i = 0; i < mesh.positions.len; ++i) cad_box3_expand(&extent, mesh.positions.items[i]);
    double size = 1.0;
    if (!cad_box3_is_empty(&extent)) {
        // std::max({...}): the first of the largest.
        size = cad_interval_width(extent.x);
        if (size < cad_interval_width(extent.y)) size = cad_interval_width(extent.y);
        if (size < cad_interval_width(extent.z)) size = cad_interval_width(extent.z);
        if (size < 1e-9) size = 1e-9;
    }
    const double bias = size * options->relative_bias;

    ProjectedIndex index;
    index_build(&index, &mesh, right, up);
    const Projection projection = {right, up, size, out};

    // The edges, cut into pieces, each piece kept whole and marked by
    // where its middle is. Consecutive pieces of the same visibility are
    // joined back up, so a fully visible edge is one segment again rather
    // than sixty-four.
    const int pieces = imax(1, options->pieces_per_edge);
    CadEntityIds seen = CAD_ENTITY_IDS_INIT;
    CadEntityIds of_shell = CAD_ENTITY_IDS_INIT;
    for (size_t bi = 0; bi < body_count; ++bi) {
        const CadBody *solid = cad_model_body(model, bodies[bi]);
        if (solid == NULL) continue;
        for (size_t si = 0; si < solid->shells.len; ++si) {
            cad_model_edges_of_shell(model, solid->shells.items[si], &of_shell);
            for (size_t ei = 0; ei < of_shell.len; ++ei) {
                const CadEntityId edge_id = of_shell.items[ei];
                bool already = false;
                for (size_t k = 0; k < seen.len && !already; ++k) already = seen.items[k] == edge_id;
                if (already) continue;
                array_push(&seen, edge_id);
                const CadEdge *edge = cad_model_edge(model, edge_id);
                // (HEAD dereferenced a missing edge; it is skipped here.)
                if (edge == NULL) continue;
                const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
                if (curve == NULL) continue;
                CadVec3 run_start = cad_curve3_point(curve, edge->t_start);
                bool run_hidden = false;
                bool have_run = false;
                for (int i = 0; i < pieces; ++i) {
                    const double t0 =
                        edge->t_start + (edge->t_end - edge->t_start) * (double)i / (double)pieces;
                    const double t1 =
                        edge->t_start + (edge->t_end - edge->t_start) * (double)(i + 1) / (double)pieces;
                    const CadVec3 a = cad_curve3_point(curve, t0);
                    const CadVec3 b = cad_curve3_point(curve, t1);
                    const bool hidden =
                        index_occluded(&index, cad_v3_scale(cad_v3_add(a, b), 0.5), forward, right, up, bias);
                    if (!have_run) {
                        run_start = a;
                        run_hidden = hidden;
                        have_run = true;
                    } else if (hidden != run_hidden) {
                        add_segment(&projection, run_start, a, run_hidden, edge_id);
                        run_start = a;
                        run_hidden = hidden;
                    }
                    if (i + 1 == pieces) add_segment(&projection, run_start, b, run_hidden, edge_id);
                }
            }
        }
    }
    array_free(&seen);
    array_free(&of_shell);

    // Silhouettes: where a curved face turns away from the viewer there is
    // an outline that is not an edge of the body at all. A cylinder seen
    // from the side is two straight lines and neither is in its topology.
    // They are found on the mesh, as the triangle edges whose two
    // triangles face opposite ways.
    if (options->silhouettes) {
        const size_t triangles = (size_t)cad_tessellation_mesh_triangle_count(&mesh);
        // Weld by position, since each face's vertices are its own.
        StrMap welded;
        strmap_init(&welded, sizeof(int));
        CadInts vertex_key = {NULL, 0, 0};
        for (size_t i = 0; i < mesh.positions.len; ++i) {
            const long long key[3] = {llround(mesh.positions.items[i].x * 1e7), llround(mesh.positions.items[i].y * 1e7),
                                      llround(mesh.positions.items[i].z * 1e7)};
            const StrView k = sv_make((const char *)key, sizeof key);
            const int *found = strmap_get(&welded, k);
            if (found == NULL) {
                const int next = (int)strmap_len(&welded);
                *(int *)strmap_put(&welded, k, NULL) = next;
                array_push(&vertex_key, next);
            } else {
                array_push(&vertex_key, *found);
            }
        }
        strmap_free(&welded);
        // Every triangle edge, then sorted by its welded ends: the order
        // a std::map keyed by them visited them in, each key's triangles
        // in the order they were added.
        MeshEdges edges = {NULL, 0, 0};
        for (size_t t = 0; t < triangles; ++t) {
            for (size_t k = 0; k < 3; ++k) {
                int a = vertex_key.items[(size_t)mesh.indices.items[t * 3 + k]];
                int b = vertex_key.items[(size_t)mesh.indices.items[t * 3 + (k + 1) % 3]];
                if (a > b) {
                    const int s = a;
                    a = b;
                    b = s;
                }
                const MeshEdge e = {a, b, t};
                array_push(&edges, e);
            }
        }
        sort_stable(edges.items, edges.len, sizeof(MeshEdge), compare_mesh_edges, NULL);
        for (size_t begin = 0; begin < edges.len;) {
            size_t end = begin + 1;
            while (end < edges.len && compare_mesh_edges(&edges.items[begin], &edges.items[end], NULL) == 0) ++end;
            const MeshEdge *entry = &edges.items[begin];
            const size_t count = end - begin;
            begin = end;
            if (count != 2) continue;
            const double first = facing(&mesh, entry[0].triangle, forward);
            const double second = facing(&mesh, entry[1].triangle, forward);
            if (first == 0.0 || second == 0.0) continue;
            if ((first > 0.0) == (second > 0.0)) continue;
            // A silhouette edge. Find its two endpoints again.
            CadVec3 a = cad_v3(0.0, 0.0, 0.0);
            CadVec3 b = cad_v3(0.0, 0.0, 0.0);
            bool have_a = false;
            for (size_t i = 0; i < mesh.positions.len; ++i) {
                if (vertex_key.items[i] == entry->a && !have_a) {
                    a = mesh.positions.items[i];
                    have_a = true;
                }
                if (vertex_key.items[i] == entry->b) b = mesh.positions.items[i];
            }
            const CadVec3 middle = cad_v3_scale(cad_v3_add(a, b), 0.5);
            add_segment(&projection, a, b, index_occluded(&index, middle, forward, right, up, bias), CAD_NO_ENTITY);
        }
        array_free(&edges);
        array_free(&vertex_key);
    }
    index_free(&index);
    cad_tessellation_mesh_free(&mesh);
    return true;
}

Str cad_drawing_view_to_svg(const CadDrawingView *view, double width_mm, double margin_mm) {
    const double width = dmax(1e-9, view->x.hi - view->x.lo);
    const double height = dmax(1e-9, view->y.hi - view->y.lo);
    const double scale = (width_mm - 2.0 * margin_mm) / width;
    const double sheet_height = height * scale + 2.0 * margin_mm;
    // Formatted through a 256-byte buffer, as HEAD did: a line that does
    // not fit is cut there.
    char buffer[256];
    snprintf(buffer, sizeof(buffer),
             "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%.3fmm\" height=\"%.3fmm\" "
             "viewBox=\"0 0 %.3f %.3f\">\n",
             width_mm, sheet_height, width_mm, sheet_height);
    Str out = str_from_cstr(buffer);
    str_append_cstr(&out, "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>\n");
    // SVG's y runs down the page and a drawing's runs up it.
    for (size_t i = 0; i < view->segments.len; ++i) {
        const CadDrawingSegment *segment = &view->segments.items[i];
        const CadVec2 a = cad_v2(margin_mm + (segment->a.x - view->x.lo) * scale,
                                 sheet_height - margin_mm - (segment->a.y - view->y.lo) * scale);
        const CadVec2 b = cad_v2(margin_mm + (segment->b.x - view->x.lo) * scale,
                                 sheet_height - margin_mm - (segment->b.y - view->y.lo) * scale);
        snprintf(buffer, sizeof(buffer),
                 "<line x1=\"%.4f\" y1=\"%.4f\" x2=\"%.4f\" y2=\"%.4f\" stroke=\"black\" "
                 "stroke-width=\"%.3f\"%s/>\n",
                 a.x, a.y, b.x, b.y, segment->hidden ? 0.18 : 0.35,
                 segment->hidden ? " stroke-dasharray=\"1.2 0.8\"" : "");
        str_append_cstr(&out, buffer);
    }
    str_append_cstr(&out, "</svg>\n");
    return out;
}
