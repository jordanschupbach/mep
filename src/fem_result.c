#include "fem_result.h"

#include "fem_elem.h"
#include "fem_static.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static double dmax(double a, double b) { return (a < b) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

static int basis_terms(FemRecoveryBasis basis, FemElementShape shape) {
    switch (basis) {
        case FEM_RECOVERY_BASIS_CONSTANT: return 1;
        // A two-dimensional element has zeta zero at every one of its
        // points, so a {1, xi, eta, zeta} basis has an identically zero
        // column and a singular normal matrix. Three terms, not four.
        case FEM_RECOVERY_BASIS_LINEAR: return fem_element_dimension(shape) == 2 ? 3 : 4;
        case FEM_RECOVERY_BASIS_SHAPE: return fem_element_node_count(shape);
    }
    return 1;
}

static void evaluate_basis(FemRecoveryBasis basis, FemElementShape shape, CadVec3 at, CadDoubles *out,
                           CadDoubles *scratch_dn) {
    array_clear(out);
    switch (basis) {
        case FEM_RECOVERY_BASIS_CONSTANT:
            array_push(out, 1.0);
            return;
        case FEM_RECOVERY_BASIS_LINEAR:
            array_push(out, 1.0);
            array_push(out, at.x);
            array_push(out, at.y);
            if (fem_element_dimension(shape) != 2) array_push(out, at.z);
            return;
        case FEM_RECOVERY_BASIS_SHAPE:
            fem_shape_functions(shape, at, out, scratch_dn);
            return;
    }
}

// Cholesky of a small dense symmetric matrix, in place, lower triangle.
// Returns false the moment a pivot is not positive, which is the signal
// that the quadrature points cannot support this many basis terms --
// they are too few, or they lie on a plane the basis needs them off.
static bool cholesky(double *a, int n) {
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
            double sum = a[i * n + j];
            for (int k = 0; k < j; ++k) sum -= a[i * n + k] * a[j * n + k];
            if (i == j) {
                // The scale here is set by the basis values themselves,
                // which are order one on a reference element, so an
                // absolute floor is meaningful and a relative one would
                // need a scale there is nothing to measure.
                if (!(sum > 1e-12)) return false;
                a[i * n + j] = sqrt(sum);
            } else {
                a[i * n + j] = sum / a[j * n + j];
            }
        }
    }
    return true;
}

static void cholesky_solve(const double *factor, int n, const double *rhs, double *out) {
    double *y = calloc((size_t)n + 1, sizeof *y);
    for (int i = 0; i < n; ++i) {
        double sum = rhs[i];
        for (int k = 0; k < i; ++k) sum -= factor[i * n + k] * y[k];
        y[i] = sum / factor[i * n + i];
    }
    for (int i = n - 1; i >= 0; --i) {
        double sum = y[i];
        for (int k = i + 1; k < n; ++k) sum -= factor[k * n + i] * out[k];
        out[i] = sum / factor[i * n + i];
    }
    free(y);
}

static int element_order(FemElementShape shape) {
    switch (shape) {
        case FEM_SHAPE_TRI6:
        case FEM_SHAPE_QUAD8:
        case FEM_SHAPE_TET10:
        case FEM_SHAPE_HEX20:
        case FEM_SHAPE_WEDGE15: return 2;
        default: return 1;
    }
}

// WHERE A PATCH TAKES ITS SAMPLES, WHICH IS NOT WHERE THE ELEMENT IS
// INTEGRATED. This distinction cost me a rewrite and is the one thing in
// this file most worth reading. A Hex8 is integrated at its 2x2x2 Gauss
// points because one point would leave it rank deficient -- but the
// point where a trilinear element's strain is superconvergent is its
// *centre*, and the 2x2x2 points are a distance h/(2 sqrt 3) away from
// it, where the strain error is O(h) rather than O(h^2). Sampling at the
// integration points because they are already there is the obvious
// shortcut, and it throws away the entire order the recovery exists to
// gain: it measured a convergence rate of 1.19 where the correct points
// give 2.
//
// The rule is the *reduced* one -- a rule of the element's own order,
// which is p points per direction for a tensor-product shape and the
// classical low rule for a simplex. One point for a Hex8 or a Tet4,
// 2x2x2 for a Hex20, four for a Tet10.
static int barlow_degree(FemElementShape shape) { return element_order(shape); }

static int polynomial_terms(int degree) { return degree == 2 ? 10 : (degree == 1 ? 4 : 1); }

// The polynomial the patch is fitted in, in coordinates centred on the
// node and scaled by the patch's own size. CENTRING AND SCALING ARE NOT
// TIDINESS. A patch a tenth of a millimetre across on a part positioned
// a metre from the origin gives a normal matrix whose entries span
// sixteen orders of magnitude, and Cholesky on that reports a singular
// patch for a perfectly good one -- so a model would recover stress
// correctly at the origin and fall back to averaging everywhere else.
static void polynomial_at(int degree, CadVec3 offset, CadDoubles *out) {
    array_clear(out);
    array_push(out, 1.0);
    if (degree < 1) return;
    array_push(out, offset.x);
    array_push(out, offset.y);
    array_push(out, offset.z);
    if (degree < 2) return;
    array_push(out, offset.x * offset.x);
    array_push(out, offset.y * offset.y);
    array_push(out, offset.z * offset.z);
    array_push(out, offset.x * offset.y);
    array_push(out, offset.y * offset.z);
    array_push(out, offset.z * offset.x);
}

const char *fem_recovery_basis_name(FemRecoveryBasis basis) {
    switch (basis) {
        case FEM_RECOVERY_BASIS_CONSTANT: return "constant";
        case FEM_RECOVERY_BASIS_LINEAR: return "linear";
        case FEM_RECOVERY_BASIS_SHAPE: return "shape functions";
    }
    return "?";
}

void fem_stress_field_free(FemStressField *f) {
    array_free(&f->element_offset);
    array_free(&f->element_nodal);
    array_free(&f->element_centre);
    array_free(&f->nodal);
    array_free(&f->contributions);
    array_free(&f->discontinuity);
    array_free(&f->element_basis);
    f->shortfalls = 0;
    f->own_patch = 0;
    f->borrowed_patch = 0;
    f->reduced_order = 0;
    f->averaged = 0;
}

#define COPY_ARRAY(dst, src)                                                                       \
    do {                                                                                           \
        array_clear(dst);                                                                          \
        array_reserve((dst), (src)->len + 1);                                                      \
        if ((src)->len) memcpy((dst)->items, (src)->items, (src)->len * sizeof *(src)->items);     \
        (dst)->len = (src)->len;                                                                   \
    } while (0)

void fem_stress_field_copy(FemStressField *dst, const FemStressField *src) {
    if (dst == src) return;
    fem_stress_field_free(dst);
    COPY_ARRAY(&dst->element_offset, &src->element_offset);
    COPY_ARRAY(&dst->element_nodal, &src->element_nodal);
    COPY_ARRAY(&dst->element_centre, &src->element_centre);
    COPY_ARRAY(&dst->nodal, &src->nodal);
    COPY_ARRAY(&dst->contributions, &src->contributions);
    COPY_ARRAY(&dst->discontinuity, &src->discontinuity);
    COPY_ARRAY(&dst->element_basis, &src->element_basis);
    dst->shortfalls = src->shortfalls;
    dst->own_patch = src->own_patch;
    dst->borrowed_patch = src->borrowed_patch;
    dst->reduced_order = src->reduced_order;
    dst->averaged = src->averaged;
}

// One node's fitted patch polynomial, kept so that a boundary node whose
// own patch is too small can borrow it.
typedef struct Patch {
    bool fitted;
    int degree;
    int wanted;
    CadVec3 centre;
    double scale;  // 1 until a patch is sized
    // terms x 6, component-major.
    CadDoubles coefficients;
} Patch;

static FemStressTensor evaluate_patch(const Patch *patch, CadVec3 at, CadDoubles *basis) {
    polynomial_at(patch->degree, cad_v3_scale(cad_v3_sub(at, patch->centre), 1.0 / patch->scale), basis);
    const int terms = (int)basis->len;
    FemStressTensor out = {{0, 0, 0, 0, 0, 0}};
    for (int component = 0; component < 6; ++component) {
        double sum = 0.0;
        for (int i = 0; i < terms; ++i) sum += patch->coefficients.items[component * terms + i] * basis->items[i];
        out.s[component] = sum;
    }
    return out;
}

typedef struct PatchFit {
    const FemInts *elements_of_node;
    const int *element_sample_offset;
    const CadVec3s *sample_at;
    const FemStressTensors *sample_stress;
    Patch *patches;
    CadDoubles normal;
    CadDoubles rhs;
    CadDoubles basis;
    CadDoubles factor;
} PatchFit;

static bool fit(PatchFit *f, int node, int degree) {
    const FemInts *around = &f->elements_of_node[node];
    Patch *patch = &f->patches[node];
    const int terms = polynomial_terms(degree);
    int samples = 0;
    for (size_t k = 0; k < around->len; ++k) {
        const int e = around->items[k];
        samples += f->element_sample_offset[e + 1] - f->element_sample_offset[e];
    }
    if (terms > samples) return false;
    array_clear(&f->normal);
    array_resize(&f->normal, (size_t)(terms * terms));
    for (size_t k = 0; k < around->len; ++k) {
        const int e = around->items[k];
        for (int g = f->element_sample_offset[e]; g < f->element_sample_offset[e + 1]; ++g) {
            polynomial_at(degree, cad_v3_scale(cad_v3_sub(f->sample_at->items[g], patch->centre), 1.0 / patch->scale),
                          &f->basis);
            for (int i = 0; i < terms; ++i) {
                for (int j = 0; j <= i; ++j) f->normal.items[i * terms + j] += f->basis.items[i] * f->basis.items[j];
            }
        }
    }
    for (int i = 0; i < terms; ++i) {
        for (int j = i + 1; j < terms; ++j) f->normal.items[i * terms + j] = f->normal.items[j * terms + i];
    }
    COPY_ARRAY(&f->factor, &f->normal);
    // A PATCH CAN HAVE ENOUGH SAMPLES AND STILL NOT DETERMINE THE
    // FIT. The four elements meeting at a node on a flat face of a
    // hex mesh have coplanar centres, so a linear polynomial's
    // coefficient off that plane is unconstrained however many
    // samples there are. Counting points would call that patch fine;
    // only the factorisation knows.
    if (!cholesky(f->factor.items, terms)) return false;
    array_clear(&patch->coefficients);
    array_resize(&patch->coefficients, (size_t)(terms * 6));
    for (int component = 0; component < 6; ++component) {
        array_clear(&f->rhs);
        array_resize(&f->rhs, (size_t)terms);
        for (size_t k = 0; k < around->len; ++k) {
            const int e = around->items[k];
            for (int g = f->element_sample_offset[e]; g < f->element_sample_offset[e + 1]; ++g) {
                polynomial_at(degree,
                              cad_v3_scale(cad_v3_sub(f->sample_at->items[g], patch->centre), 1.0 / patch->scale),
                              &f->basis);
                for (int i = 0; i < terms; ++i) {
                    f->rhs.items[i] += f->basis.items[i] * f->sample_stress->items[g].s[component];
                }
            }
        }
        cholesky_solve(f->factor.items, terms, f->rhs.items, &patch->coefficients.items[component * terms]);
    }
    patch->degree = degree;
    patch->fitted = true;
    return true;
}

static bool recover_by_patch(const FemAnalysisModel *model, const double *displacement, FemStressField *out,
                             Str *error) {
    const int node_count = fem_analysis_model_node_count(model);
    const int element_count = fem_analysis_model_element_count(model);
    // Every element's quadrature points, in real coordinates, with the
    // stress there. These are the superconvergent samples and they are
    // the only input the fits get.
    CadVec3s sample_at = {NULL, 0, 0};
    FemStressTensors sample_stress = {NULL, 0, 0};
    int *element_sample_offset = calloc(model->elements.len + 1, sizeof *element_sample_offset);
    FemInts *elements_of_node = calloc(model->nodes.len + 1, sizeof *elements_of_node);
    FemQuadraturePoints rule = {NULL, 0, 0};
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    Patch *patches = NULL;
    PatchFit f;
    memset(&f, 0, sizeof f);
    bool ok = false;
    for (int e = 0; e < element_count; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        element_sample_offset[e] = (int)sample_at.len;
        if (!fem_quadrature(element->shape, barlow_degree(element->shape), &rule, error)) goto done;
        for (size_t q = 0; q < rule.len; ++q) {
            const FemQuadraturePoint *point = &rule.items[q];
            fem_shape_functions(element->shape, point->at, &n, &dn);
            CadVec3 where = cad_v3(0.0, 0.0, 0.0);
            for (size_t a = 0; a < element->nodes.len; ++a) {
                where = cad_v3_add(where, cad_v3_scale(model->nodes.items[element->nodes.items[a]], n.items[a]));
            }
            FemStressTensor stress;
            if (!fem_element_stress_at(model, e, point->at, displacement, &stress, error)) goto done;
            array_push(&sample_at, where);
            array_push(&sample_stress, stress);
        }
        for (size_t a = 0; a < element->nodes.len; ++a) array_push(&elements_of_node[element->nodes.items[a]], e);
    }
    element_sample_offset[model->elements.len] = (int)sample_at.len;

    patches = calloc(model->nodes.len + 1, sizeof *patches);
    for (size_t i = 0; i < model->nodes.len; ++i) patches[i].scale = 1.0;
    f.elements_of_node = elements_of_node;
    f.element_sample_offset = element_sample_offset;
    f.sample_at = &sample_at;
    f.sample_stress = &sample_stress;
    f.patches = patches;

    // Pass one: every node at its elements' own order. ONE ATTEMPT, AND
    // NO STEPPING DOWN HERE -- falling back to a lower degree on this
    // node's own patch looks like the graceful thing and is the wrong
    // order of preference. A Hex20 corner touches one element and so has
    // eight Barlow samples against a quadratic's ten terms, so a
    // step-down succeeds, reports itself as a perfectly good fit, and
    // quietly makes the recovery linear all over the surface -- which is
    // exactly where stresses are read. It cost the whole order the
    // recovery exists to gain. Lower degrees get their turn below, after
    // borrowing.
    for (int node = 0; node < node_count; ++node) {
        const FemInts *around = &elements_of_node[node];
        if (around->len == 0) continue;
        int degree = 1;
        double radius = 0.0;
        for (size_t k = 0; k < around->len; ++k) {
            const int e = around->items[k];
            degree = imax(degree, element_order(model->elements.items[e].shape));
            for (int g = element_sample_offset[e]; g < element_sample_offset[e + 1]; ++g) {
                radius = dmax(radius, cad_v3_length(cad_v3_sub(sample_at.items[g], model->nodes.items[node])));
            }
        }
        if (!(radius > 0.0)) continue;
        patches[node].centre = model->nodes.items[node];
        patches[node].scale = radius;
        patches[node].wanted = degree;
        fit(&f, node, degree);
    }

    // `out->nodal` arrives holding the plain average, which is what a
    // node with no usable patch anywhere near it keeps.
    for (int node = 0; node < node_count; ++node) {
        if (patches[node].fitted) {
            out->nodal.items[node] = evaluate_patch(&patches[node], model->nodes.items[node], &f.basis);
            ++out->own_patch;
            continue;
        }
        if (patches[node].scale <= 0.0) {
            ++out->averaged;
            continue;
        }
        // BORROW A NEIGHBOUR'S PATCH RATHER THAN DROP THE ORDER. A corner
        // node touches one element, which is where a stress concentration
        // most often is, and a lower-order fit exactly there would make
        // the recovery worst where it matters most. Extending a
        // neighbour's polynomial out to this node keeps the order; the
        // cost is that the fit is being used slightly outside the data it
        // was made from, which is a far smaller error than the
        // alternative.
        const Patch *best = NULL;
        double nearest = 0.0;
        for (size_t k = 0; k < elements_of_node[node].len; ++k) {
            const FemBoundElement *element = &model->elements.items[elements_of_node[node].items[k]];
            for (size_t a = 0; a < element->nodes.len; ++a) {
                const int other = element->nodes.items[a];
                if (other == node || !patches[other].fitted) continue;
                const double distance = cad_v3_length(cad_v3_sub(model->nodes.items[other], model->nodes.items[node]));
                if (best != NULL && distance >= nearest) continue;
                best = &patches[other];
                nearest = distance;
            }
        }
        if (best != NULL) {
            out->nodal.items[node] = evaluate_patch(best, model->nodes.items[node], &f.basis);
            ++out->borrowed_patch;
            continue;
        }
        // Only now, with no neighbour to borrow from -- a mesh of one
        // element, or a node whose whole neighbourhood is degenerate --
        // is a lower-degree fit better than nothing. It is counted
        // separately so that a result which quietly lost an order
        // somewhere says so.
        bool recovered = false;
        for (int degree = patches[node].wanted - 1; degree >= 0 && !recovered; --degree) {
            recovered = fit(&f, node, degree);
        }
        if (recovered) {
            out->nodal.items[node] = evaluate_patch(&patches[node], model->nodes.items[node], &f.basis);
            ++out->reduced_order;
            continue;
        }
        ++out->averaged;
    }
    ok = true;
done:
    array_free(&sample_at);
    array_free(&sample_stress);
    free(element_sample_offset);
    for (size_t i = 0; i < model->nodes.len; ++i) array_free(&elements_of_node[i]);
    free(elements_of_node);
    if (patches) {
        for (size_t i = 0; i < model->nodes.len; ++i) array_free(&patches[i].coefficients);
        free(patches);
    }
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    array_free(&f.normal);
    array_free(&f.rhs);
    array_free(&f.basis);
    array_free(&f.factor);
    return ok;
}

bool fem_recover_stress(const FemAnalysisModel *model, const double *displacement, size_t count, FemRecovery how,
                        FemStressField *out, Str *error) {
    fem_stress_field_free(out);
    const int node_count = fem_analysis_model_node_count(model);
    const int element_count = fem_analysis_model_element_count(model);
    if (count != (size_t)(node_count * 3)) {
        str_set(error, sv_from_cstr("the displacement vector is not three per node"));
        return false;
    }
    array_resize(&out->nodal, model->nodes.len);
    array_resize(&out->contributions, model->nodes.len);
    array_resize(&out->discontinuity, model->nodes.len);
    array_resize(&out->element_centre, model->elements.len);
    array_resize(&out->element_offset, model->elements.len + 1);
    array_resize(&out->element_basis, model->elements.len);
    for (size_t i = 0; i < model->elements.len; ++i) out->element_basis.items[i] = FEM_RECOVERY_BASIS_SHAPE;

    CadVec3s reference_nodes = {NULL, 0, 0};
    FemQuadraturePoints rule = {NULL, 0, 0};
    CadDoubles values = {NULL, 0, 0};
    CadDoubles normal = {NULL, 0, 0};
    CadDoubles rhs = {NULL, 0, 0};
    CadDoubles coefficients = {NULL, 0, 0};
    CadDoubles factor = {NULL, 0, 0};
    CadDoubles scratch = {NULL, 0, 0};
    FemStressTensors at_node = {NULL, 0, 0};
    FemStressTensors sampled = {NULL, 0, 0};
    bool ok = false;

    for (int e = 0; e < element_count; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        const int nodes_here = (int)element->nodes.len;
        out->element_offset.items[e] = (int)out->element_nodal.len;
        fem_reference_nodes(element->shape, &reference_nodes);

        CadVec3 centre = cad_v3(0.0, 0.0, 0.0);
        for (size_t i = 0; i < reference_nodes.len; ++i) centre = cad_v3_add(centre, reference_nodes.items[i]);
        centre = cad_v3_scale(centre, 1.0 / (double)reference_nodes.len);
        if (!fem_element_stress_at(model, e, centre, displacement, &out->element_centre.items[e], error)) goto done;

        array_clear(&at_node);
        array_resize(&at_node, (size_t)nodes_here);
        if (how != FEM_RECOVERY_EXTRAPOLATED) {
            for (int a = 0; a < nodes_here; ++a) {
                if (!fem_element_stress_at(model, e, reference_nodes.items[a], displacement, &at_node.items[a],
                                           error)) {
                    goto done;
                }
            }
        } else {
            if (!fem_quadrature(element->shape, 0, &rule, error)) goto done;
            const int points = (int)rule.len;
            array_clear(&sampled);
            array_resize(&sampled, (size_t)points);
            for (int g = 0; g < points; ++g) {
                if (!fem_element_stress_at(model, e, rule.items[g].at, displacement, &sampled.items[g], error)) {
                    goto done;
                }
            }
            // THE FIT CANNOT CARRY MORE INFORMATION THAN THE POINTS HOLD,
            // and the honest thing is to step down rather than to
            // regularise. A Tet4 is integrated at one point, so the only
            // field its samples determine is a constant -- which is also
            // the exact answer, since a Tet4's stress *is* constant. A
            // Tet10 has four points and ten nodes, and four points
            // determine a linear field exactly, which is again what that
            // element's stress is. The step-down is not a degradation in
            // either case; it is the fit matching the element.
            FemRecoveryBasis basis = FEM_RECOVERY_BASIS_SHAPE;
            array_clear(&factor);
            int terms = 0;
            for (;;) {
                terms = basis_terms(basis, element->shape);
                if (terms <= points) {
                    array_clear(&normal);
                    array_resize(&normal, (size_t)(terms * terms));
                    for (int g = 0; g < points; ++g) {
                        evaluate_basis(basis, element->shape, rule.items[g].at, &values, &scratch);
                        for (int i = 0; i < terms; ++i) {
                            for (int j = 0; j <= i; ++j) normal.items[i * terms + j] += values.items[i] * values.items[j];
                        }
                    }
                    for (int i = 0; i < terms; ++i) {
                        for (int j = i + 1; j < terms; ++j) normal.items[i * terms + j] = normal.items[j * terms + i];
                    }
                    COPY_ARRAY(&factor, &normal);
                    if (cholesky(factor.items, terms)) break;
                }
                if (basis == FEM_RECOVERY_BASIS_SHAPE) {
                    basis = FEM_RECOVERY_BASIS_LINEAR;
                } else if (basis == FEM_RECOVERY_BASIS_LINEAR) {
                    basis = FEM_RECOVERY_BASIS_CONSTANT;
                } else {
                    str_set(error, sv_from_cstr("the quadrature rule has no points to recover stress from"));
                    goto done;
                }
            }
            out->element_basis.items[e] = basis;
            if (basis != FEM_RECOVERY_BASIS_SHAPE) ++out->shortfalls;

            array_clear(&coefficients);
            array_resize(&coefficients, (size_t)(terms * 6));
            array_clear(&rhs);
            array_resize(&rhs, (size_t)terms);
            for (int component = 0; component < 6; ++component) {
                for (int i = 0; i < terms; ++i) rhs.items[i] = 0.0;
                for (int g = 0; g < points; ++g) {
                    evaluate_basis(basis, element->shape, rule.items[g].at, &values, &scratch);
                    for (int i = 0; i < terms; ++i) rhs.items[i] += values.items[i] * sampled.items[g].s[component];
                }
                cholesky_solve(factor.items, terms, rhs.items, &coefficients.items[component * terms]);
            }
            for (int a = 0; a < nodes_here; ++a) {
                evaluate_basis(basis, element->shape, reference_nodes.items[a], &values, &scratch);
                for (int component = 0; component < 6; ++component) {
                    double sum = 0.0;
                    for (int i = 0; i < terms; ++i) sum += coefficients.items[component * terms + i] * values.items[i];
                    at_node.items[a].s[component] = sum;
                }
            }
        }

        for (int a = 0; a < nodes_here; ++a) {
            array_push(&out->element_nodal, at_node.items[a]);
            const int node = element->nodes.items[a];
            for (int i = 0; i < 6; ++i) out->nodal.items[node].s[i] += at_node.items[a].s[i];
            ++out->contributions.items[node];
        }
    }
    out->element_offset.items[model->elements.len] = (int)out->element_nodal.len;

    for (int node = 0; node < node_count; ++node) {
        const int c = out->contributions.items[node];
        if (c == 0) continue;
        const double share = 1.0 / (double)c;
        for (int i = 0; i < 6; ++i) out->nodal.items[node].s[i] *= share;
    }
    // PATCH RECOVERY REPLACES THE AVERAGE RATHER THAN REFINING IT. The
    // averaged field is built here first because a node the patches
    // cannot reach keeps it, and because `element_nodal` -- each
    // element's own opinion, which the discontinuity is measured against
    // -- is the same either way.
    if (how == FEM_RECOVERY_PATCH) {
        array_clear(&out->element_basis);
        if (!recover_by_patch(model, displacement, out, error)) goto done;
    }
    // THE SECOND PASS IS WHAT MAKES THIS AN ERROR MAP: the disagreement
    // can only be measured once the average it is measured against
    // exists. The shear terms are counted twice because the tensor has
    // them twice -- Voigt storage keeps one of each off-diagonal pair and
    // the Frobenius norm wants both.
    for (int e = 0; e < element_count; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        const int base = out->element_offset.items[e];
        for (size_t a = 0; a < element->nodes.len; ++a) {
            const int node = element->nodes.items[a];
            const FemStressTensor *mine = &out->element_nodal.items[(size_t)base + a];
            const FemStressTensor *average = &out->nodal.items[node];
            double sum = 0.0;
            for (int i = 0; i < 3; ++i) {
                const double d = mine->s[i] - average->s[i];
                sum += d * d;
            }
            for (int i = 3; i < 6; ++i) {
                const double d = mine->s[i] - average->s[i];
                sum += 2.0 * d * d;
            }
            out->discontinuity.items[node] = dmax(out->discontinuity.items[node], sqrt(sum));
        }
    }
    ok = true;
done:
    array_free(&reference_nodes);
    array_free(&rule);
    array_free(&values);
    array_free(&normal);
    array_free(&rhs);
    array_free(&coefficients);
    array_free(&factor);
    array_free(&scratch);
    array_free(&at_node);
    array_free(&sampled);
    return ok;
}

FemStressInvariants fem_invariants(const FemStressTensor *stress) {
    FemStressInvariants out;
    memset(&out, 0, sizeof out);
    fem_stress_principal(stress, out.principal);
    out.von_mises = fem_stress_von_mises(stress);
    out.tresca = out.principal[0] - out.principal[2];
    out.max_shear = 0.5 * out.tresca;
    out.hydrostatic = (stress->s[0] + stress->s[1] + stress->s[2]) / 3.0;
    if (out.von_mises > 0.0) out.triaxiality = out.hydrostatic / out.von_mises;
    return out;
}

const char *fem_failure_criterion_name(FemFailureCriterion criterion) {
    switch (criterion) {
        case FEM_FAILURE_VON_MISES: return "von Mises";
        case FEM_FAILURE_TRESCA: return "Tresca";
        case FEM_FAILURE_MAX_PRINCIPAL: return "maximum principal";
        case FEM_FAILURE_MOHR_COULOMB: return "Mohr-Coulomb";
    }
    return "?";
}

double fem_safety_factor(const FemStressTensor *stress, const FemStrength *strength, FemFailureCriterion criterion) {
    const double tensile = strength->tensile;
    const double compressive = strength->compressive > 0.0 ? strength->compressive : tensile;
    if (!(tensile > 0.0)) return (double)NAN;
    const FemStressInvariants at = fem_invariants(stress);
    double effective = 0.0;
    switch (criterion) {
        case FEM_FAILURE_VON_MISES:
            effective = at.von_mises / tensile;
            break;
        case FEM_FAILURE_TRESCA:
            effective = at.tresca / tensile;
            break;
        case FEM_FAILURE_MAX_PRINCIPAL:
            // Compression does not break a brittle material in this
            // criterion's view, so a wholly compressive state is safe
            // however large it is. That is the criterion's opinion, not a
            // missing case: Mohr-Coulomb is the one that disagrees.
            effective = ((0.0 < at.principal[0]) ? at.principal[0] : 0.0) / tensile;
            break;
        case FEM_FAILURE_MOHR_COULOMB:
            // sigma_1/St - sigma_3/Sc = 1 at failure, with sigma_3
            // negative in compression so the second term adds. Reduces to
            // Tresca exactly when the two strengths are equal, which is
            // the check the tests make of it.
            effective = ((0.0 < at.principal[0]) ? at.principal[0] : 0.0) / tensile -
                        ((at.principal[2] < 0.0) ? at.principal[2] : 0.0) / compressive;
            break;
    }
    if (!(effective > 0.0)) return (double)INFINITY;
    return 1.0 / effective;
}

static const FemScalarField all_fields[] = {
    FEM_SCALAR_DISPLACEMENT_MAGNITUDE, FEM_SCALAR_DISPLACEMENT_X, FEM_SCALAR_DISPLACEMENT_Y, FEM_SCALAR_DISPLACEMENT_Z,
    FEM_SCALAR_VON_MISES,              FEM_SCALAR_TRESCA,         FEM_SCALAR_MAX_PRINCIPAL,  FEM_SCALAR_MIN_PRINCIPAL,
    FEM_SCALAR_MAX_SHEAR,              FEM_SCALAR_HYDROSTATIC,    FEM_SCALAR_TRIAXIALITY,    FEM_SCALAR_STRESS_XX,
    FEM_SCALAR_STRESS_YY,              FEM_SCALAR_STRESS_ZZ,      FEM_SCALAR_STRESS_XY,      FEM_SCALAR_STRESS_YZ,
    FEM_SCALAR_STRESS_ZX,              FEM_SCALAR_SAFETY_FACTOR,  FEM_SCALAR_DISCONTINUITY,
};

const FemScalarField *fem_all_scalar_fields(size_t *count) {
    *count = sizeof all_fields / sizeof all_fields[0];
    return all_fields;
}

const char *fem_scalar_field_name(FemScalarField field) {
    switch (field) {
        case FEM_SCALAR_DISPLACEMENT_MAGNITUDE: return "displacement";
        case FEM_SCALAR_DISPLACEMENT_X: return "displacement x";
        case FEM_SCALAR_DISPLACEMENT_Y: return "displacement y";
        case FEM_SCALAR_DISPLACEMENT_Z: return "displacement z";
        case FEM_SCALAR_VON_MISES: return "von Mises";
        case FEM_SCALAR_TRESCA: return "Tresca";
        case FEM_SCALAR_MAX_PRINCIPAL: return "max principal";
        case FEM_SCALAR_MIN_PRINCIPAL: return "min principal";
        case FEM_SCALAR_MAX_SHEAR: return "max shear";
        case FEM_SCALAR_HYDROSTATIC: return "hydrostatic";
        case FEM_SCALAR_TRIAXIALITY: return "triaxiality";
        case FEM_SCALAR_STRESS_XX: return "stress xx";
        case FEM_SCALAR_STRESS_YY: return "stress yy";
        case FEM_SCALAR_STRESS_ZZ: return "stress zz";
        case FEM_SCALAR_STRESS_XY: return "stress xy";
        case FEM_SCALAR_STRESS_YZ: return "stress yz";
        case FEM_SCALAR_STRESS_ZX: return "stress zx";
        case FEM_SCALAR_SAFETY_FACTOR: return "safety factor";
        case FEM_SCALAR_DISCONTINUITY: return "stress discontinuity";
    }
    return "?";
}

bool fem_larger_is_worse(FemScalarField field) { return field != FEM_SCALAR_SAFETY_FACTOR; }

bool fem_sample_field(const FemAnalysisModel *model, const CadVec3 *displacement, size_t count,
                      const FemStressField *stress, FemScalarField field, const FemStrength *strength, CadDoubles *out,
                      Str *error) {
    if (count != model->nodes.len) {
        str_set(error, sv_from_cstr("the displacement vector is not one per node"));
        return false;
    }
    if (field != FEM_SCALAR_DISPLACEMENT_MAGNITUDE && field != FEM_SCALAR_DISPLACEMENT_X &&
        field != FEM_SCALAR_DISPLACEMENT_Y && field != FEM_SCALAR_DISPLACEMENT_Z && stress->nodal.len != model->nodes.len) {
        str_set(error, sv_from_cstr("the stress field does not match the model"));
        return false;
    }
    array_clear(out);
    array_resize(out, model->nodes.len);
    const int node_count = fem_analysis_model_node_count(model);
    for (int node = 0; node < node_count; ++node) {
        const CadVec3 u = displacement[node];
        double value = 0.0;
        switch (field) {
            case FEM_SCALAR_DISPLACEMENT_MAGNITUDE: value = cad_v3_length(u); break;
            case FEM_SCALAR_DISPLACEMENT_X: value = u.x; break;
            case FEM_SCALAR_DISPLACEMENT_Y: value = u.y; break;
            case FEM_SCALAR_DISPLACEMENT_Z: value = u.z; break;
            case FEM_SCALAR_DISCONTINUITY: value = stress->discontinuity.items[node]; break;
            default: {
                const FemStressTensor *s = &stress->nodal.items[node];
                if (field == FEM_SCALAR_SAFETY_FACTOR) {
                    value = fem_safety_factor(s, strength, FEM_FAILURE_VON_MISES);
                    break;
                }
                if (field >= FEM_SCALAR_STRESS_XX && field <= FEM_SCALAR_STRESS_ZX) {
                    const int component = (int)field - (int)FEM_SCALAR_STRESS_XX;
                    value = s->s[component];
                    break;
                }
                const FemStressInvariants at = fem_invariants(s);
                switch (field) {
                    case FEM_SCALAR_VON_MISES: value = at.von_mises; break;
                    case FEM_SCALAR_TRESCA: value = at.tresca; break;
                    case FEM_SCALAR_MAX_PRINCIPAL: value = at.principal[0]; break;
                    case FEM_SCALAR_MIN_PRINCIPAL: value = at.principal[2]; break;
                    case FEM_SCALAR_MAX_SHEAR: value = at.max_shear; break;
                    case FEM_SCALAR_HYDROSTATIC: value = at.hydrostatic; break;
                    case FEM_SCALAR_TRIAXIALITY: value = at.triaxiality; break;
                    default: break;
                }
                break;
            }
        }
        out->items[node] = value;
    }
    return true;
}
