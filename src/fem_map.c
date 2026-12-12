#include "fem_map.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

static int imin(int a, int b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }

void fem_map_report_init(FemMapReport *r) {
    memset(r, 0, sizeof *r);
    str_init(&r->error);
}

void fem_map_report_free(FemMapReport *r) {
    str_free(&r->error);
    fem_map_report_init(r);
}

bool fem_inside_reference(FemElementShape shape, CadVec3 reference, double tolerance) {
    const double r = reference.x;
    const double s = reference.y;
    const double t = reference.z;
    switch (shape) {
        case FEM_SHAPE_TRI3:
        case FEM_SHAPE_TRI6:
            return r >= -tolerance && s >= -tolerance && r + s <= 1.0 + tolerance;
        case FEM_SHAPE_QUAD4:
        case FEM_SHAPE_QUAD8:
            return fabs(r) <= 1.0 + tolerance && fabs(s) <= 1.0 + tolerance;
        case FEM_SHAPE_TET4:
        case FEM_SHAPE_TET10:
            return r >= -tolerance && s >= -tolerance && t >= -tolerance && r + s + t <= 1.0 + tolerance;
        case FEM_SHAPE_HEX8:
        case FEM_SHAPE_HEX20:
            return fabs(r) <= 1.0 + tolerance && fabs(s) <= 1.0 + tolerance && fabs(t) <= 1.0 + tolerance;
        case FEM_SHAPE_WEDGE6:
        case FEM_SHAPE_WEDGE15:
            return r >= -tolerance && s >= -tolerance && r + s <= 1.0 + tolerance && fabs(t) <= 1.0 + tolerance;
        case FEM_SHAPE_PYR5:
            // The base shrinks to the apex, so the bound on the base
            // coordinates depends on the height.
            return t >= -tolerance && t <= 1.0 + tolerance && fabs(r) <= 1.0 - t + tolerance &&
                   fabs(s) <= 1.0 - t + tolerance;
    }
    return false;
}

static double det3(const double m[3][3]) {
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

bool fem_inverse_map(FemElementShape shape, const CadVec3 *nodes, size_t node_count, CadVec3 point,
                     CadVec3 *out_reference, double *out_distance) {
    const int count = fem_element_node_count(shape);
    if ((int)node_count != count) return false;
    // Started at the reference element's own centre, which is inside it
    // whatever the shape -- including the pyramid, whose centre is not the
    // average of its corners.
    CadVec3s reference = {NULL, 0, 0};
    fem_reference_nodes(shape, &reference);
    CadVec3 at = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < reference.len; ++i) at = cad_v3_add(at, reference.items[i]);
    at = cad_v3_scale(at, 1.0 / (double)reference.len);
    array_free(&reference);

    CadDoubles shape_values = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    double best = HUGE_VAL;
    CadVec3 best_at = at;
    for (int step = 0; step < 40; ++step) {
        fem_shape_functions(shape, at, &shape_values, &dn);
        CadVec3 mapped = {0.0, 0.0, 0.0};
        for (int a = 0; a < count; ++a) mapped = cad_v3_add(mapped, cad_v3_scale(nodes[a], shape_values.items[a]));
        const CadVec3 error = cad_v3_sub(point, mapped);
        const double distance = cad_v3_length(error);
        if (distance < best) {
            best = distance;
            best_at = at;
        }
        // The Jacobian of the map, which is the transpose of the one
        // fem_element_jacobian builds -- there the reference index comes
        // first.
        double jacobian[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
        for (int a = 0; a < count; ++a) {
            const double position[3] = {nodes[a].x, nodes[a].y, nodes[a].z};
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    jacobian[i][j] += position[i] * dn.items[a * 3 + j];
                }
            }
        }
        const double determinant = det3((const double(*)[3])jacobian);
        if (!(fabs(determinant) > 0.0)) break;
        const double rhs[3] = {error.x, error.y, error.z};
        double correction[3] = {0.0, 0.0, 0.0};
        // Cramer, which for three unknowns is shorter than an elimination
        // and has no pivoting to get wrong.
        for (int column = 0; column < 3; ++column) {
            double m[3][3];
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) m[i][j] = jacobian[i][j];
            }
            for (int i = 0; i < 3; ++i) m[i][column] = rhs[i];
            correction[column] = det3((const double(*)[3])m) / determinant;
        }
        at = cad_v3_add(at, cad_v3(correction[0], correction[1], correction[2]));
        const double size = fabs(correction[0]) + fabs(correction[1]) + fabs(correction[2]);
        if (size < 1e-13) break;
    }
    array_free(&shape_values);
    array_free(&dn);
    *out_reference = best_at;
    *out_distance = best;
    // Converged means the point really is where the map says it is, in
    // units of the element's own size rather than absolute ones.
    double span = 0.0;
    for (size_t a = 0; a < node_count; ++a) {
        for (size_t b = 0; b < node_count; ++b) span = dmax(span, cad_v3_length(cad_v3_sub(nodes[a], nodes[b])));
    }
    return best <= dmax(span, 1e-300) * 1e-9;
}

// The bucket grid MapField searches through.
typedef struct Grid {
    int buckets;
    CadBox3 extent;
    double step_x, step_y, step_z;
} Grid;

// A bucket coordinate. Clamped in double before the conversion: HEAD
// converted first, which is undefined for a NaN or out-of-range quotient
// (a NaN or infinite target point); a finite in-range quotient converts
// exactly as before, and the others now land in the nearest bucket (NaN
// in the first).
static int bucket(double q, int buckets) {
    if (!(q > 0.0)) return 0;
    if (q >= (double)(buckets - 1)) return buckets - 1;
    return imax(0, imin(buckets - 1, (int)q));
}

static int cell_of(const Grid *g, CadVec3 p) {
    const int i = bucket((p.x - g->extent.x.lo) / g->step_x, g->buckets);
    const int j = bucket((p.y - g->extent.y.lo) / g->step_y, g->buckets);
    const int k = bucket((p.z - g->extent.z.lo) / g->step_z, g->buckets);
    return (k * g->buckets + j) * g->buckets + i;
}

static int cmp_int(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

// Visits every cell an element's box covers, in HEAD's order.
typedef struct CellRange {
    int lo_i, lo_j, lo_k, hi_i, hi_j, hi_k;
} CellRange;

static CellRange range_of(const Grid *g, const CadBox3 *box) {
    const int b = g->buckets;
    const int lo = cell_of(g, cad_v3(box->x.lo, box->y.lo, box->z.lo));
    const int hi = cell_of(g, cad_v3(box->x.hi, box->y.hi, box->z.hi));
    const CellRange r = {lo % b, (lo / b) % b, lo / (b * b), hi % b, (hi / b) % b, hi / (b * b)};
    return r;
}

bool fem_map_field(const CadVec3 *from_nodes, size_t from_count, const FemBoundElement *from_elements,
                   size_t element_count, const double *values, size_t value_count, const CadVec3 *to,
                   size_t to_count, CadDoubles *out, FemMapReport *report) {
    fem_map_report_free(report);
    array_clear(out);
    array_resize(out, to_count);
    if (from_count != value_count) {
        str_set(&report->error, sv_from_cstr("the field does not have one value per node of the mesh it came from"));
        return false;
    }
    if (element_count == 0) {
        str_set(&report->error, sv_from_cstr("the mesh the field came from has no elements"));
        return false;
    }

    // A uniform grid over the source elements' bounding boxes, so that a
    // target node only tries the elements near it. Brute force is
    // quadratic and this is the same problem the mesher's crowding test
    // had.
    Grid g;
    g.extent = cad_box3_empty();
    for (size_t i = 0; i < from_count; ++i) cad_box3_expand(&g.extent, from_nodes[i]);
    for (size_t i = 0; i < to_count; ++i) cad_box3_expand(&g.extent, to[i]);
    g.buckets = imax(1, imin(64, (int)(cbrt((double)element_count) + 1.0)));
    g.step_x = dmax(cad_interval_width(g.extent.x) / g.buckets, 1e-300);
    g.step_y = dmax(cad_interval_width(g.extent.y) / g.buckets, 1e-300);
    g.step_z = dmax(cad_interval_width(g.extent.z) / g.buckets, 1e-300);

    // The cells as lists of elements, in element order: counted, then
    // filled.
    const size_t cells = (size_t)g.buckets * (size_t)g.buckets * (size_t)g.buckets;
    size_t *cell_start = calloc(cells + 1, sizeof *cell_start);
    int *cell_list = NULL;
    size_t *fill = NULL;
    CadVec3s corner = {NULL, 0, 0};
    FemInts candidates = {NULL, 0, 0};
    CadDoubles shape = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    bool ok = false;
    for (size_t e = 0; e < element_count; ++e) {
        CadBox3 box = cad_box3_empty();
        for (size_t k = 0; k < from_elements[e].nodes.len; ++k) {
            const int node = from_elements[e].nodes.items[k];
            if (node < 0 || node >= (int)from_count) {
                str_set(&report->error, sv_from_cstr("an element of the source mesh names a node that does not exist"));
                goto done;
            }
            cad_box3_expand(&box, from_nodes[node]);
        }
        const CellRange r = range_of(&g, &box);
        for (int k = r.lo_k; k <= r.hi_k; ++k) {
            for (int j = r.lo_j; j <= r.hi_j; ++j) {
                for (int i = r.lo_i; i <= r.hi_i; ++i) cell_start[(k * g.buckets + j) * g.buckets + i + 1]++;
            }
        }
    }
    for (size_t c = 0; c < cells; ++c) cell_start[c + 1] += cell_start[c];
    cell_list = malloc((cell_start[cells] + 1) * sizeof *cell_list);
    fill = calloc(cells + 1, sizeof *fill);
    for (size_t e = 0; e < element_count; ++e) {
        CadBox3 box = cad_box3_empty();
        for (size_t k = 0; k < from_elements[e].nodes.len; ++k) {
            cad_box3_expand(&box, from_nodes[from_elements[e].nodes.items[k]]);
        }
        const CellRange r = range_of(&g, &box);
        for (int k = r.lo_k; k <= r.hi_k; ++k) {
            for (int j = r.lo_j; j <= r.hi_j; ++j) {
                for (int i = r.lo_i; i <= r.hi_i; ++i) {
                    const size_t c = (size_t)((k * g.buckets + j) * g.buckets + i);
                    cell_list[cell_start[c] + fill[c]++] = (int)e;
                }
            }
        }
    }

    for (size_t target = 0; target < to_count; ++target) {
        const CadVec3 point = to[target];
        int chosen = -1;
        CadVec3 reference = {0.0, 0.0, 0.0};
        double nearest = HUGE_VAL;
        CadVec3 nearest_reference = {0.0, 0.0, 0.0};
        int nearest_element = -1;

        // The cell the point is in first, then its neighbours, then
        // everything -- which only happens for a point well outside.
        array_clear(&candidates);
        const int cell = cell_of(&g, point);
        const int ci = cell % g.buckets;
        const int cj = (cell / g.buckets) % g.buckets;
        const int ck = cell / (g.buckets * g.buckets);
        for (int dk = -1; dk <= 1 && chosen < 0; ++dk) {
            for (int dj = -1; dj <= 1; ++dj) {
                for (int di = -1; di <= 1; ++di) {
                    const int i = ci + di;
                    const int j = cj + dj;
                    const int k = ck + dk;
                    if (i < 0 || j < 0 || k < 0 || i >= g.buckets || j >= g.buckets || k >= g.buckets) continue;
                    const size_t c = (size_t)((k * g.buckets + j) * g.buckets + i);
                    for (size_t x = cell_start[c]; x < cell_start[c + 1]; ++x) array_push(&candidates, cell_list[x]);
                }
            }
        }
        sort_stable(candidates.items, candidates.len, sizeof(int), cmp_int, NULL);
        {
            size_t kept = 0;
            for (size_t i = 0; i < candidates.len; ++i) {
                if (kept > 0 && candidates.items[kept - 1] == candidates.items[i]) continue;
                candidates.items[kept++] = candidates.items[i];
            }
            candidates.len = kept;
        }
        for (int attempt = 0; attempt < 2 && chosen < 0; ++attempt) {
            if (attempt == 1) {
                array_clear(&candidates);
                for (size_t e = 0; e < element_count; ++e) array_push(&candidates, (int)e);
            }
            for (size_t x = 0; x < candidates.len; ++x) {
                const int e = candidates.items[x];
                const FemBoundElement *element = &from_elements[e];
                array_clear(&corner);
                for (size_t k = 0; k < element->nodes.len; ++k) array_push(&corner, from_nodes[element->nodes.items[k]]);
                CadVec3 local = {0.0, 0.0, 0.0};
                double distance = 0.0;
                fem_inverse_map(element->shape, corner.items, corner.len, point, &local, &distance);
                if (distance < nearest) {
                    nearest = distance;
                    nearest_reference = local;
                    nearest_element = e;
                }
                // A tolerance in *reference* units, which are the same size
                // whatever the element's physical size -- so this means the
                // same thing on a millimetre part and a metre one, which an
                // absolute distance would not.
                if (!fem_inside_reference(element->shape, local, 1e-8)) continue;
                chosen = e;
                reference = local;
                break;
            }
        }
        if (chosen < 0) {
            if (nearest_element < 0) {
                str_set(&report->error, sv_from_cstr("a target point could not be placed in the source mesh at all"));
                goto done;
            }
            ++report->extrapolated;
            chosen = nearest_element;
            reference = nearest_reference;
            // Clamped back onto the element, so a node a hair outside gets
            // the boundary value rather than an extrapolated one -- which
            // for a field that is about to be differentiated matters more
            // than the hair does.
            const FemElementShape shape_of = from_elements[chosen].shape;
            for (int guard = 0; guard < 40; ++guard) {
                if (fem_inside_reference(shape_of, reference, 0.0)) break;
                reference = cad_v3_scale(reference, 0.9);
            }
            // HOW FAR OUTSIDE, MEASURED IN METRES, and this used to be
            // the Newton residual instead. The two look alike -- both
            // come back from `fem_inverse_map` and both are small when all
            // is well -- and they are not the same quantity at all: the
            // residual says whether the inverse map *converged*, and an
            // isoparametric map extrapolates perfectly happily, so a
            // point two whole units clear of the model converges to a
            // reference coordinate outside the element with a residual of
            // zero. The field reported no distance for it, which is the
            // one case the field exists for. The distance is from the
            // point to where it landed after clamping, which is the
            // closest point of the element it actually took its value
            // from.
            array_clear(&corner);
            for (size_t k = 0; k < from_elements[chosen].nodes.len; ++k) {
                array_push(&corner, from_nodes[from_elements[chosen].nodes.items[k]]);
            }
            fem_shape_functions(shape_of, reference, &shape, &dn);
            CadVec3 landed = {0.0, 0.0, 0.0};
            for (size_t a = 0; a < corner.len; ++a) landed = cad_v3_add(landed, cad_v3_scale(corner.items[a], shape.items[a]));
            report->worst_distance = dmax(report->worst_distance, cad_v3_length(cad_v3_sub(point, landed)));
        } else {
            ++report->inside;
        }
        const FemBoundElement *element = &from_elements[chosen];
        fem_shape_functions(element->shape, reference, &shape, &dn);
        double value = 0.0;
        for (size_t a = 0; a < element->nodes.len; ++a) value += shape.items[a] * values[element->nodes.items[a]];
        out->items[target] = value;
    }
    report->ok = true;
    ok = true;

done:
    free(cell_start);
    free(cell_list);
    free(fill);
    array_free(&corner);
    array_free(&candidates);
    array_free(&shape);
    array_free(&dn);
    return ok;
}
