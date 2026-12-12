#include "fem_thermal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

// std::min/std::max's semantics: the first argument unless the second is
// strictly smaller (min) or strictly larger (max).
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

static size_t Idx(int i) { return (size_t)i; }

// Stefan-Boltzmann, W/(m^2 K^4).
static const double kStefanBoltzmann = 5.670374419e-8;

typedef struct Triplets {
    NumTriplet *items;
    size_t len, cap;
} Triplets;

static void push_triplet(Triplets *t, int row, int col, double value) {
    const NumTriplet entry = {row, col, value};
    array_push(t, entry);
}

// `*d` becomes `n` copies of `value`.
static void assign_doubles(CadDoubles *d, size_t n, double value) {
    array_resize(d, n);
    for (size_t i = 0; i < n; ++i) d->items[i] = value;
}

static void copy_doubles(CadDoubles *d, const double *from, size_t n) {
    array_resize(d, n);
    if (n > 0) memcpy(d->items, from, n * sizeof(double));
}

// --- Types ------------------------------------------------------------------

void fem_thermal_material_init(FemThermalMaterial *m) {
    m->name = str_from_cstr("material");
    m->density = 7850.0;
    m->specific_heat = (FemMaterialCurve){NULL, 0, 0};
    m->conductivity = (FemMaterialCurve){NULL, 0, 0};
    fem_material_curve_constant(460.0, &m->specific_heat);
    fem_material_curve_constant(45.0, &m->conductivity);
}

void fem_thermal_material_free(FemThermalMaterial *m) {
    str_free(&m->name);
    fem_material_curve_free(&m->specific_heat);
    fem_material_curve_free(&m->conductivity);
}

void fem_thermal_facet_init(FemThermalFacet *f) {
    f->shape = FEM_SHAPE_TRI3;
    f->nodes = (FemInts){NULL, 0, 0};
    f->flux = 0.0;
    f->convection = 0.0;
    f->emissivity = 0.0;
    f->ambient = 293.15;
}

void fem_thermal_facet_free(FemThermalFacet *f) { array_free(&f->nodes); }

void fem_thermal_facets_free(FemThermalFacets *f) {
    for (size_t i = 0; i < f->len; ++i) fem_thermal_facet_free(&f->items[i]);
    array_free(f);
}

void fem_thermal_model_init(FemThermalModel *m) { memset(m, 0, sizeof *m); }

void fem_thermal_model_free(FemThermalModel *m) {
    array_free(&m->nodes);
    for (size_t i = 0; i < m->elements.len; ++i) fem_bound_element_free(&m->elements.items[i]);
    array_free(&m->elements);
    for (size_t i = 0; i < m->materials.len; ++i) fem_thermal_material_free(&m->materials.items[i]);
    array_free(&m->materials);
    array_free(&m->source);
    fem_thermal_facets_free(&m->facets);
    array_free(&m->fixed);
}

int fem_thermal_model_node_count(const FemThermalModel *m) { return (int)m->nodes.len; }
int fem_thermal_model_element_count(const FemThermalModel *m) { return (int)m->elements.len; }

void fem_thermal_fields_free(FemThermalFields *f) {
    for (size_t i = 0; i < f->len; ++i) array_free(&f->items[i]);
    array_free(f);
}

void fem_thermal_result_init(FemThermalResult *r) {
    memset(r, 0, sizeof *r);
    str_init(&r->error);
}

void fem_thermal_result_free(FemThermalResult *r) {
    str_free(&r->error);
    array_free(&r->temperature);
    array_free(&r->flux);
    array_free(&r->reaction);
    fem_thermal_fields_free(&r->samples);
    fem_thermal_result_init(r);
}

void fem_transient_result_init(FemTransientResult *r) {
    memset(r, 0, sizeof *r);
    str_init(&r->error);
}

void fem_transient_result_free(FemTransientResult *r) {
    str_free(&r->error);
    strlist_free(&r->warnings);
    array_free(&r->temperature);
    fem_thermal_fields_free(&r->samples);
    fem_transient_result_init(r);
}

// --- Assembly ---------------------------------------------------------------

// The area element of a facet embedded in three dimensions, and its
// normal: the cross product of the two parameter tangents.
static CadVec3 facet_normal(FemElementShape shape, const CadVec3 *nodes, const double *dn) {
    CadVec3 along_u = {0.0, 0.0, 0.0};
    CadVec3 along_v = {0.0, 0.0, 0.0};
    const int count = fem_element_node_count(shape);
    for (int a = 0; a < count; ++a) {
        along_u = cad_v3_add(along_u, cad_v3_scale(nodes[a], dn[a * 3 + 0]));
        along_v = cad_v3_add(along_v, cad_v3_scale(nodes[a], dn[a * 3 + 1]));
    }
    return cad_v3_cross(along_u, along_v);
}

// The steady residual and its tangent at one temperature field.
//
// FACTORED OUT BECAUSE BOTH SOLVERS NEED EXACTLY THIS. The steady solve
// drives the residual to zero; the transient one balances it against the
// heat capacity. Two copies of the assembly would be two places for a
// boundary condition to be integrated differently, and the difference
// would show up as a transient that settles to the wrong steady state --
// which is the hardest kind of disagreement to find, because each solver
// is self-consistent.
//
// `residual` is S(T): everything supplied minus everything conducted away.
// `triplets` is -dS/dT, which is positive definite and symmetric, and is
// the matrix a Newton step solves with.
typedef struct Assembled {
    CadDoubles residual;
    Triplets triplets;
    // The magnitude of every applied heat term, as a scale to measure a
    // residual against.
    double power;
    // The same terms *signed*: the net power entering the body through
    // its surfaces and its sources. Kept separately from `power` because
    // a conservation check needs the sum and a tolerance needs the
    // magnitude, and one cannot be recovered from the other.
    double inflow;
    bool ok;
    Str error;
} Assembled;

static void assembled_free(Assembled *a) {
    array_free(&a->residual);
    array_free(&a->triplets);
    str_free(&a->error);
}

// Scratch shared by the assembly loops.
typedef struct Scratch {
    FemQuadraturePoints rule;
    CadDoubles shape;
    CadDoubles dn;
    CadDoubles dn_xyz;
    CadVec3s corner;
    CadVec3s reference;
} Scratch;

static void scratch_free(Scratch *s) {
    array_free(&s->rule);
    array_free(&s->shape);
    array_free(&s->dn);
    array_free(&s->dn_xyz);
    array_free(&s->corner);
    array_free(&s->reference);
}

static void gather_corners(const FemThermalModel *model, const FemInts *nodes, CadVec3s *corner) {
    array_clear(corner);
    for (size_t i = 0; i < nodes->len; ++i) array_push(corner, model->nodes.items[nodes->items[i]]);
}

static CadVec3 dn_row(const CadDoubles *dn_xyz, int a) {
    return cad_v3(dn_xyz->items[a * 3 + 0], dn_xyz->items[a * 3 + 1], dn_xyz->items[a * 3 + 2]);
}

static void assemble_steady(const FemThermalModel *model, const double *temperature, Assembled *out) {
    memset(out, 0, sizeof *out);
    out->ok = true;
    str_init(&out->error);
    const int n = fem_thermal_model_node_count(model);
    assign_doubles(&out->residual, Idx(n), 0.0);
    Scratch s;
    memset(&s, 0, sizeof s);

    for (int e = 0; e < fem_thermal_model_element_count(model); ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        if (element->material < 0 || element->material >= (int)model->materials.len) {
            out->ok = false;
            str_set(&out->error, sv_from_cstr("an element names a material the model does not have"));
            scratch_free(&s);
            return;
        }
        gather_corners(model, &element->nodes, &s.corner);
        if (!fem_quadrature(element->shape, 0, &s.rule, &out->error)) {
            out->ok = false;
            scratch_free(&s);
            return;
        }
        const int count = (int)element->nodes.len;
        const double heat = e < (int)model->source.len ? model->source.items[e] : 0.0;
        for (size_t q = 0; q < s.rule.len; ++q) {
            const FemQuadraturePoint point = s.rule.items[q];
            fem_shape_functions(element->shape, point.at, &s.shape, &s.dn);
            const double determinant = fem_element_jacobian(element->shape, s.corner.items, s.dn.items, &s.dn_xyz);
            if (!(determinant > 0.0)) {
                out->ok = false;
                str_clear(&out->error);
                str_appendf(&out->error, "element %d is turned inside out", e);
                scratch_free(&s);
                return;
            }
            double local = 0.0;
            CadVec3 gradient = {0.0, 0.0, 0.0};
            for (int a = 0; a < count; ++a) {
                const double t = temperature[element->nodes.items[a]];
                local += s.shape.items[a] * t;
                gradient = cad_v3_add(gradient, cad_v3_scale(dn_row(&s.dn_xyz, a), t));
            }
            // THE CONSISTENT TANGENT FOR A TEMPERATURE-DEPENDENT
            // CONDUCTIVITY IS NOT SYMMETRIC, AND THAT IS WHY IT IS NOT
            // HERE. Differentiating properly adds
            // `dk/dT * N_b * (grad N_a . grad T)`, which carries one index
            // on a shape function and the other on a gradient and so is
            // not the same either way round. It was written, and the solve
            // diverged -- 6400 K on a slab running from 800 to 300 --
            // because the LDL^T factorization factors a symmetric matrix
            // and was handed something that was not one. Fixing it means
            // the non-symmetric solver path, and that is recorded rather
            // than bodged. What is left is a fixed-point iteration on the
            // conductivity: it converges, linearly. Radiation and
            // convection keep their consistent tangents, which are
            // symmetric, and converge quadratically.
            const double k =
                fem_material_curve_at(&model->materials.items[element->material].conductivity, local);
            const double weight = determinant * point.weight;
            for (int a = 0; a < count; ++a) {
                const CadVec3 ga = dn_row(&s.dn_xyz, a);
                const int node_a = element->nodes.items[a];
                out->residual.items[node_a] += (heat * s.shape.items[a] - k * cad_v3_dot(ga, gradient)) * weight;
                out->power += fabs(heat * s.shape.items[a]) * weight;
                out->inflow += heat * s.shape.items[a] * weight;
                for (int b = 0; b < count; ++b) {
                    const CadVec3 gb = dn_row(&s.dn_xyz, b);
                    push_triplet(&out->triplets, node_a, element->nodes.items[b], k * cad_v3_dot(ga, gb) * weight);
                }
            }
        }
    }

    for (size_t f = 0; f < model->facets.len; ++f) {
        const FemThermalFacet *facet = &model->facets.items[f];
        gather_corners(model, &facet->nodes, &s.corner);
        if (!fem_quadrature(facet->shape, 4, &s.rule, &out->error)) {
            out->ok = false;
            scratch_free(&s);
            return;
        }
        const int count = (int)facet->nodes.len;
        for (size_t q = 0; q < s.rule.len; ++q) {
            const FemQuadraturePoint point = s.rule.items[q];
            fem_shape_functions(facet->shape, point.at, &s.shape, &s.dn);
            const double area = cad_v3_length(facet_normal(facet->shape, s.corner.items, s.dn.items)) * point.weight;
            if (!(area > 0.0)) continue;
            double local = 0.0;
            for (int a = 0; a < count; ++a) local += s.shape.items[a] * temperature[facet->nodes.items[a]];
            double flow = facet->flux;
            double tangent = 0.0;
            if (facet->convection != 0.0) {
                flow -= facet->convection * (local - facet->ambient);
                tangent += facet->convection;
            }
            if (facet->emissivity != 0.0) {
                const double sigma = facet->emissivity * kStefanBoltzmann;
                flow -= sigma * (local * local * local * local -
                                 facet->ambient * facet->ambient * facet->ambient * facet->ambient);
                tangent += 4.0 * sigma * local * local * local;
            }
            for (int a = 0; a < count; ++a) {
                const int node_a = facet->nodes.items[a];
                out->residual.items[node_a] += flow * s.shape.items[a] * area;
                out->power += fabs(flow * s.shape.items[a]) * area;
                out->inflow += flow * s.shape.items[a] * area;
                if (tangent == 0.0) continue;
                for (int b = 0; b < count; ++b) {
                    push_triplet(&out->triplets, node_a, facet->nodes.items[b],
                                 tangent * s.shape.items[a] * s.shape.items[b] * area);
                }
            }
        }
    }
    scratch_free(&s);
}

// The heat capacity matrix, consistent rather than lumped: the integral
// of rho * c * N N^T. Assembled once for a constant specific heat, which
// is what the transient solve asks for.
// `*out` and `*out_row_sums` are replaced; on failure `*ok` is false and
// `*error` says why.
static void assemble_capacity(const FemThermalModel *model, const double *temperature, Triplets *out,
                              CadDoubles *out_row_sums, bool *ok, Str *error) {
    array_clear(out);
    assign_doubles(out_row_sums, Idx(fem_thermal_model_node_count(model)), 0.0);
    *ok = true;
    Scratch s;
    memset(&s, 0, sizeof s);
    for (int e = 0; e < fem_thermal_model_element_count(model); ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        gather_corners(model, &element->nodes, &s.corner);
        // A degree above the element's own: N N^T is twice the shape
        // functions' order, where the conductivity matrix needs only twice
        // their derivatives'.
        if (!fem_quadrature(element->shape, fem_element_node_count(element->shape) > 8 ? 4 : 3, &s.rule, error)) {
            *ok = false;
            scratch_free(&s);
            return;
        }
        const int count = (int)element->nodes.len;
        const FemThermalMaterial *material = &model->materials.items[element->material];
        for (size_t q = 0; q < s.rule.len; ++q) {
            const FemQuadraturePoint point = s.rule.items[q];
            fem_shape_functions(element->shape, point.at, &s.shape, &s.dn);
            const double determinant = fem_element_jacobian(element->shape, s.corner.items, s.dn.items, &s.dn_xyz);
            double local = 0.0;
            for (int a = 0; a < count; ++a) local += s.shape.items[a] * temperature[element->nodes.items[a]];
            const double capacity = material->density * fem_material_curve_at(&material->specific_heat, local);
            const double weight = determinant * point.weight * capacity;
            for (int a = 0; a < count; ++a) {
                const int node_a = element->nodes.items[a];
                out_row_sums->items[node_a] += s.shape.items[a] * weight;
                for (int b = 0; b < count; ++b) {
                    push_triplet(out, node_a, element->nodes.items[b], s.shape.items[a] * s.shape.items[b] * weight);
                }
            }
        }
    }
    scratch_free(&s);
}

// HEAD's *std::min_element / *std::max_element on a non-empty array: the
// first of the smallest (largest) by operator<.
static double lowest_of(const double *v, size_t n) {
    double best = v[0];
    for (size_t i = 1; i < n; ++i) {
        if (v[i] < best) best = v[i];
    }
    return best;
}

static double highest_of(const double *v, size_t n) {
    double best = v[0];
    for (size_t i = 1; i < n; ++i) {
        if (best < v[i]) best = v[i];
    }
    return best;
}

// Solves the reduced Newton system `tangent * correction = rhs` with the
// chosen solver, as both the steady and the transient solve do.
static bool solve_reduced(int size, const Triplets *reduced, const double *rhs, FemSolverKind solver,
                          NumOrdering ordering, NumDoubles *correction, Str *error) {
    NumCsr tangent = NUM_CSR_INIT;
    num_csr_from_triplets(size, size, reduced->items, reduced->len, &tangent);
    bool ok = true;
    if (solver == FEM_SOLVER_DIRECT) {
        NumLdlt *factor = num_ldlt_new();
        if (!num_ldlt_factorize(factor, &tangent, ordering, 1e-13)) {
            str_set(error, num_ldlt_error(factor));
            ok = false;
        } else if (!num_ldlt_solve(factor, rhs, Idx(size), correction)) {
            str_set(error, sv_from_cstr("the factorization would not solve"));
            ok = false;
        }
        num_ldlt_free(factor);
    } else {
        NumIterativeOptions iterative = NUM_ITERATIVE_OPTIONS_INIT;
        iterative.preconditioner = NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID;
        iterative.tolerance = 1e-12;
        iterative.max_iterations = 5000;
        NumIterativeResult result = {false, 0, 0.0, STR_INIT};
        num_conjugate_gradient(&tangent, rhs, Idx(size), correction, &iterative, &result);
        if (!result.converged) {
            str_set(error, sv_from_cstr("the iterative solver did not converge: "));
            str_append(error, str_view(&result.message));
            ok = false;
        }
        num_iterative_result_free(&result);
    }
    num_csr_free(&tangent);
    return ok;
}

// --- Public -------------------------------------------------------------------

bool fem_face_conditions(const FemVolumeMesh *mesh, CadEntityId face, FemThermalFacets *out, Str *error) {
    for (size_t i = 0; i < out->len; ++i) fem_thermal_facet_free(&out->items[i]);
    array_clear(out);
    if (mesh->boundary_quads.len != 0) {
        for (size_t i = 0; i < mesh->boundary_quads.len; ++i) {
            const FemSurfaceQuad *quad = &mesh->boundary_quads.items[i];
            if (quad->face != face) continue;
            FemThermalFacet facet;
            fem_thermal_facet_init(&facet);
            facet.shape = FEM_SHAPE_QUAD4;
            array_push(&facet.nodes, quad->a);
            array_push(&facet.nodes, quad->b);
            array_push(&facet.nodes, quad->c);
            array_push(&facet.nodes, quad->d);
            array_push(out, facet);
        }
    } else if (mesh->boundary6.len != 0 && mesh->boundary6.len == mesh->boundary.len) {
        for (size_t i = 0; i < mesh->boundary.len; ++i) {
            if (mesh->boundary.items[i].face != face) continue;
            FemThermalFacet facet;
            fem_thermal_facet_init(&facet);
            facet.shape = FEM_SHAPE_TRI6;
            for (int k = 0; k < 6; ++k) array_push(&facet.nodes, mesh->boundary6.items[i].n[k]);
            array_push(out, facet);
        }
    } else {
        for (size_t i = 0; i < mesh->boundary.len; ++i) {
            const FemSurfaceTriangle *t = &mesh->boundary.items[i];
            if (t->face != face) continue;
            FemThermalFacet facet;
            fem_thermal_facet_init(&facet);
            facet.shape = FEM_SHAPE_TRI3;
            array_push(&facet.nodes, t->a);
            array_push(&facet.nodes, t->b);
            array_push(&facet.nodes, t->c);
            array_push(out, facet);
        }
    }
    if (out->len == 0) {
        str_set(error, sv_from_cstr("no part of the mesh's boundary lies on that face"));
        return false;
    }
    return true;
}

// Which nodes are held, at what, and the numbering of the free ones.
typedef struct Partition {
    bool *fixed;
    CadDoubles prescribed;
    int *row_of;
    FemInts node_of;
} Partition;

static void partition_free(Partition *p) {
    free(p->fixed);
    array_free(&p->prescribed);
    free(p->row_of);
    array_free(&p->node_of);
}

// Fills `*p` from the model's fixed temperatures over a starting field of
// `n` values. False, with HEAD's message, when one names no node.
static bool partition(const FemThermalModel *model, int n, Partition *p, Str *error) {
    for (size_t k = 0; k < model->fixed.len; ++k) {
        const FemFixedTemperature entry = model->fixed.items[k];
        if (entry.node < 0 || entry.node >= n) {
            str_set(error, sv_from_cstr("a fixed temperature names a node that does not exist"));
            return false;
        }
        p->fixed[entry.node] = true;
        p->prescribed.items[entry.node] = entry.value;
    }
    for (int i = 0; i < n; ++i) {
        p->row_of[i] = -1;
        if (p->fixed[i]) continue;
        p->row_of[i] = (int)p->node_of.len;
        array_push(&p->node_of, i);
    }
    return true;
}

static void partition_init(Partition *p, int n) {
    p->fixed = calloc(Idx(n) + 1, sizeof(bool));
    p->prescribed = (CadDoubles){NULL, 0, 0};
    p->row_of = malloc((Idx(n) + 1) * sizeof(int));
    p->node_of = (FemInts){NULL, 0, 0};
}

// The reduced triplets of `from` (scaled by `factor`) appended to `*reduced`.
static void reduce_into(const Triplets *from, const int *row_of, double factor, bool divide, Triplets *reduced) {
    for (size_t k = 0; k < from->len; ++k) {
        const NumTriplet entry = from->items[k];
        const int row = row_of[entry.row];
        const int column = row_of[entry.col];
        if (row < 0 || column < 0) continue;
        push_triplet(reduced, row, column, divide ? entry.value / factor : factor * entry.value);
    }
}

bool fem_solve_steady_heat(const FemThermalModel *model, const FemThermalOptions *options, FemThermalResult *out) {
    fem_thermal_result_free(out);
    const int n = fem_thermal_model_node_count(model);
    if (n == 0 || model->elements.len == 0) {
        str_set(&out->error, sv_from_cstr("the model has no elements"));
        return false;
    }
    if (model->materials.len == 0) {
        str_set(&out->error, sv_from_cstr("the model has no material"));
        return false;
    }
    for (size_t i = 0; i < model->materials.len; ++i) {
        if (fem_material_curve_is_valid(&model->materials.items[i].conductivity, &out->error)) continue;
        return false;
    }

    // The sparsity pattern, from connectivity alone, once. One unknown per
    // node rather than three, and otherwise exactly Part H.3's argument.
    // (Only its checks are observable: the pattern itself is rebuilt by
    // the matrix from its triplets, so the node references are checked
    // here and the sets are not kept.)
    for (size_t k = 0; k < model->elements.len; ++k) {
        const FemInts *nodes = &model->elements.items[k].nodes;
        for (size_t i = 0; i < nodes->len; ++i) {
            const int a = nodes->items[i];
            if (a >= 0 && a < n) continue;
            str_set(&out->error, sv_from_cstr("an element refers to a node that does not exist"));
            return false;
        }
    }
    // A facet couples its own nodes too, through the convection and
    // radiation terms, and those pairs need not already be in the pattern
    // -- a facet of a second-order element has nodes an element shares and
    // a facet of a first-order one does not, but saying so costs nothing.
    for (size_t k = 0; k < model->facets.len; ++k) {
        const FemInts *nodes = &model->facets.items[k].nodes;
        for (size_t i = 0; i < nodes->len; ++i) {
            const int a = nodes->items[i];
            if (a < 0 || a >= n) {
                str_set(&out->error, sv_from_cstr("a facet refers to a node that does not exist"));
                return false;
            }
        }
    }

    Partition p;
    partition_init(&p, n);
    assign_doubles(&p.prescribed, Idx(n), options->initial_temperature);
    if (!partition(model, n, &p, &out->error)) {
        partition_free(&p);
        return false;
    }
    if (p.node_of.len == 0) {
        str_set(&out->error,
                sv_from_cstr("every node's temperature is prescribed, so there is nothing to solve for"));
        partition_free(&p);
        return false;
    }

    CadDoubles temperature = {NULL, 0, 0};
    copy_doubles(&temperature, p.prescribed.items, p.prescribed.len);

    // NEWTON, BECAUSE TWO OF THE FOUR CONDITIONS ARE NONLINEAR. Each
    // sweep assembles the tangent and the residual at the current
    // temperature and solves for a correction. With no radiation and a
    // constant conductivity the residual is linear and the first
    // correction is exact, so the loop costs one extra assembly.
    double scale = 1.0;
    bool ok = true;
    Triplets reduced = {NULL, 0, 0};
    CadDoubles rhs = {NULL, 0, 0};
    NumDoubles correction = {NULL, 0, 0};
    for (int sweep = 0; sweep < imax(1, options->max_iterations); ++sweep) {
        Assembled at;
        assemble_steady(model, temperature.items, &at);
        if (!at.ok) {
            str_set(&out->error, str_view(&at.error));
            assembled_free(&at);
            ok = false;
            break;
        }
        if (sweep == 0) scale = dmax(at.power, 1e-300);
        double worst = 0.0;
        for (size_t i = 0; i < p.node_of.len; ++i) {
            worst = dmax(worst, fabs(at.residual.items[p.node_of.items[i]]));
        }
        out->residual = worst / scale;
        out->iterations = sweep;
        if (out->residual < options->tolerance) {
            assembled_free(&at);
            break;
        }

        const int size = (int)p.node_of.len;
        array_clear(&reduced);
        reduce_into(&at.triplets, p.row_of, 1.0, false, &reduced);
        assign_doubles(&rhs, Idx(size), 0.0);
        for (int i = 0; i < size; ++i) rhs.items[i] = at.residual.items[p.node_of.items[i]];
        assembled_free(&at);
        array_free(&correction);
        if (!solve_reduced(size, &reduced, rhs.items, options->solver, options->ordering, &correction,
                           &out->error)) {
            ok = false;
            break;
        }
        for (int i = 0; i < size; ++i) temperature.items[p.node_of.items[i]] += correction.items[i];
    }
    array_free(&reduced);
    array_free(&rhs);
    array_free(&correction);
    if (!ok) {
        array_free(&temperature);
        partition_free(&p);
        return false;
    }

    copy_doubles(&out->temperature, temperature.items, temperature.len);
    out->lowest = temperature.len == 0 ? 0.0 : lowest_of(temperature.items, temperature.len);
    out->highest = temperature.len == 0 ? 0.0 : highest_of(temperature.items, temperature.len);

    // Flux at each element's centre: -k grad T, which is Fourier's law and
    // the thing an engineer actually reads off a thermal result.
    array_resize(&out->flux, model->elements.len);
    for (size_t e = 0; e < model->elements.len; ++e) out->flux.items[e] = cad_v3(0.0, 0.0, 0.0);
    Scratch s;
    memset(&s, 0, sizeof s);
    for (int e = 0; e < fem_thermal_model_element_count(model); ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        gather_corners(model, &element->nodes, &s.corner);
        fem_reference_nodes(element->shape, &s.reference);
        CadVec3 centre = {0.0, 0.0, 0.0};
        for (size_t i = 0; i < s.reference.len; ++i) centre = cad_v3_add(centre, s.reference.items[i]);
        centre = cad_v3_scale(centre, 1.0 / (double)s.reference.len);
        fem_shape_functions(element->shape, centre, &s.shape, &s.dn);
        fem_element_jacobian(element->shape, s.corner.items, s.dn.items, &s.dn_xyz);
        const int count = (int)element->nodes.len;
        double local = 0.0;
        CadVec3 gradient = {0.0, 0.0, 0.0};
        for (int a = 0; a < count; ++a) {
            const double t = temperature.items[element->nodes.items[a]];
            local += s.shape.items[a] * t;
            gradient = cad_v3_add(gradient, cad_v3_scale(dn_row(&s.dn_xyz, a), t));
        }
        const double k = fem_material_curve_at(&model->materials.items[element->material].conductivity, local);
        out->flux.items[e] = cad_v3_scale(gradient, -k);
    }
    scratch_free(&s);

    // Conservation. The heat flowing in at the fixed nodes plus everything
    // applied must come to zero, and that is the cheapest global check
    // there is that the solve was right: it is a statement about the
    // assembled system rather than about any one element.
    //
    // The reaction at a fixed node is the residual there, which for a
    // converged solve is zero everywhere else.
    assign_doubles(&out->reaction, Idx(n), 0.0);
    double net = 0.0;
    double total = 0.0;
    {
        Assembled at;
        assemble_steady(model, temperature.items, &at);
        if (!at.ok) {
            str_set(&out->error, str_view(&at.error));
            assembled_free(&at);
            array_free(&temperature);
            partition_free(&p);
            return false;
        }
        // WHAT GOES IN MUST COME OUT: the heat the fixed nodes supply,
        // plus the net heat entering through the surfaces and the
        // sources, is zero for a converged steady solve.
        //
        // The obvious thing -- summing the residual vector -- measures
        // something else entirely and looks plausible while doing it.
        // The residual is zero at every free node once Newton has
        // converged and carries the reaction at every fixed one, so its
        // sum is the total heat *supplied* rather than the imbalance;
        // normalised by a total that counts the supply and the loss
        // alike, it lands on exactly one half whenever the solve is
        // perfect. NAFEMS T1 printed 5.00e-01 on three meshes whose
        // temperatures were right to 1e-13 K, which is how it was found.
        // A self-check that reads 0.5 for a correct answer is worse than
        // no self-check, because the number looks like a measurement.
        total = at.power;
        double supplied = 0.0;
        for (int i = 0; i < n; ++i) {
            if (!p.fixed[i]) continue;
            // The heat the fixed node had to supply is the negative of
            // the residual left there.
            out->reaction.items[i] = -at.residual.items[i];
            supplied += out->reaction.items[i];
            total += fabs(at.residual.items[i]);
        }
        net = supplied + at.inflow;
        assembled_free(&at);
    }
    out->energy_residual = fabs(net) / dmax(total, 1e-300);
    out->ok = true;
    array_free(&temperature);
    partition_free(&p);
    return true;
}

double fem_explicit_stability_limit(const FemThermalModel *model, double temperature) {
    // The limit is 2 / max eigenvalue of C^-1 K, and the cheap bound on
    // that eigenvalue is the largest row of K divided by the smallest
    // lumped capacity -- Gershgorin, which over-estimates the eigenvalue
    // and so under-estimates the limit, which is the safe direction.
    const int n = fem_thermal_model_node_count(model);
    CadDoubles uniform = {NULL, 0, 0};
    assign_doubles(&uniform, Idx(n), temperature);
    Assembled at;
    assemble_steady(model, uniform.items, &at);
    if (!at.ok) {
        assembled_free(&at);
        array_free(&uniform);
        return 0.0;
    }
    Triplets capacity = {NULL, 0, 0};
    CadDoubles lumped = {NULL, 0, 0};
    bool ok = true;
    Str error = STR_INIT;
    assemble_capacity(model, uniform.items, &capacity, &lumped, &ok, &error);
    str_free(&error);
    array_free(&capacity);
    array_free(&uniform);
    if (!ok) {
        assembled_free(&at);
        array_free(&lumped);
        return 0.0;
    }
    CadDoubles row = {NULL, 0, 0};
    assign_doubles(&row, Idx(n), 0.0);
    for (size_t k = 0; k < at.triplets.len; ++k) row.items[at.triplets.items[k].row] += fabs(at.triplets.items[k].value);
    double worst = 0.0;
    for (int i = 0; i < n; ++i) {
        if (!(lumped.items[i] > 0.0)) continue;
        worst = dmax(worst, row.items[i] / lumped.items[i]);
    }
    assembled_free(&at);
    array_free(&lumped);
    array_free(&row);
    return worst > 0.0 ? 2.0 / worst : 0.0;
}

// What one theta step needs besides the fields it steps between.
typedef struct Stepper {
    const FemThermalModel *model;
    const FemTransientOptions *options;
    int n;
    int size;
    const int *row_of;
    const FemInts *node_of;
    const bool *fixed;
} Stepper;

// One step of the theta method, from `from` over `dt`, by Newton.
// `*to` is replaced.
static bool take_step(const Stepper *st, const double *from, double dt, CadDoubles *to, Str *error) {
    const FemThermalModel *model = st->model;
    const FemTransientOptions *options = st->options;
    const int n = st->n;
    Assembled before;
    assemble_steady(model, from, &before);
    if (!before.ok) {
        str_set(error, str_view(&before.error));
        assembled_free(&before);
        return false;
    }
    copy_doubles(to, from, Idx(n));
    bool ok = true;
    Triplets capacity = {NULL, 0, 0};
    CadDoubles lumped = {NULL, 0, 0};
    CadDoubles residual = {NULL, 0, 0};
    Triplets reduced = {NULL, 0, 0};
    CadDoubles rhs = {NULL, 0, 0};
    NumDoubles correction = {NULL, 0, 0};
    for (int sweep = 0; sweep < imax(1, options->newton_iterations); ++sweep) {
        Assembled after;
        assemble_steady(model, to->items, &after);
        if (!after.ok) {
            str_set(error, str_view(&after.error));
            assembled_free(&after);
            ok = false;
            break;
        }
        bool assembled = true;
        assemble_capacity(model, to->items, &capacity, &lumped, &assembled, error);
        if (!assembled) {
            assembled_free(&after);
            ok = false;
            break;
        }

        // Residual of the step:
        //   C (T' - T)/dt - theta S(T') - (1 - theta) S(T) = 0
        assign_doubles(&residual, Idx(n), 0.0);
        for (size_t k = 0; k < capacity.len; ++k) {
            const NumTriplet entry = capacity.items[k];
            residual.items[entry.row] -= entry.value * (to->items[entry.col] - from[entry.col]) / dt;
        }
        for (int i = 0; i < n; ++i) {
            residual.items[i] += options->theta * after.residual.items[i] +
                                 (1.0 - options->theta) * before.residual.items[i];
        }
        double worst = 0.0;
        double scale = 0.0;
        for (size_t k = 0; k < st->node_of->len; ++k) {
            const int node = st->node_of->items[k];
            worst = dmax(worst, fabs(residual.items[node]));
            scale = dmax(scale, fabs(lumped.items[node]) / dt);
        }
        // Relative to a capacity over the step, which is the size of
        // the terms being cancelled and has the units the residual
        // does.
        double reference = 0.0;
        for (size_t k = 0; k < st->node_of->len; ++k) {
            reference = dmax(reference, fabs(to->items[st->node_of->items[k]]));
        }
        const double measure = worst / dmax(scale * dmax(reference, 1.0), 1e-300);
        if (measure < options->newton_tolerance) {
            assembled_free(&after);
            break;
        }

        array_clear(&reduced);
        reduce_into(&capacity, st->row_of, dt, true, &reduced);
        if (options->theta != 0.0) reduce_into(&after.triplets, st->row_of, options->theta, false, &reduced);
        assembled_free(&after);
        assign_doubles(&rhs, Idx(st->size), 0.0);
        for (int i = 0; i < st->size; ++i) rhs.items[i] = residual.items[st->node_of->items[i]];
        array_free(&correction);
        if (!solve_reduced(st->size, &reduced, rhs.items, options->solver, options->ordering, &correction, error)) {
            ok = false;
            break;
        }
        for (int i = 0; i < st->size; ++i) to->items[st->node_of->items[i]] += correction.items[i];
    }
    assembled_free(&before);
    array_free(&capacity);
    array_free(&lumped);
    array_free(&residual);
    array_free(&reduced);
    array_free(&rhs);
    array_free(&correction);
    return ok;
}

// The heat a fixed node supplied over one step from `from` to `to`.
static double boundary_heat(const Stepper *st, const double *from, const double *to, double dt) {
    const FemThermalModel *model = st->model;
    const double theta = st->options->theta;
    const int n = st->n;
    Triplets capacity = {NULL, 0, 0};
    CadDoubles lumped = {NULL, 0, 0};
    bool ok = true;
    Str error = STR_INIT;
    assemble_capacity(model, to, &capacity, &lumped, &ok, &error);
    str_free(&error);
    array_free(&lumped);
    if (!ok) {
        array_free(&capacity);
        return 0.0;
    }
    Assembled before;
    Assembled after;
    assemble_steady(model, from, &before);
    assemble_steady(model, to, &after);
    CadDoubles rate = {NULL, 0, 0};
    assign_doubles(&rate, Idx(n), 0.0);
    for (size_t k = 0; k < capacity.len; ++k) {
        const NumTriplet entry = capacity.items[k];
        rate.items[entry.row] += entry.value * (to[entry.col] - from[entry.col]) / dt;
    }
    double total = 0.0;
    for (int i = 0; i < n; ++i) {
        if (!st->fixed[i]) continue;
        total += (rate.items[i] - theta * after.residual.items[i] - (1.0 - theta) * before.residual.items[i]) * dt;
    }
    array_free(&capacity);
    array_free(&rate);
    assembled_free(&before);
    assembled_free(&after);
    return total;
}

// Emits every requested sample time the step just taken has passed.
// INTERPOLATED WITHIN THE STEP rather than snapped to whichever end
// is nearer: a frame rate finer than the step size is the normal case
// for an animation, and snapping would make the picture hold still
// and then jump, which reads as a solver artefact and is not one.
static void record(const FemTransientOptions *options, size_t *next_sample, const double *from, const double *to,
                   size_t count, double t0, double t1, FemThermalFields *samples) {
    while (*next_sample < options->sample_times.len && options->sample_times.items[*next_sample] <= t1 + 1e-15) {
        const double want = options->sample_times.items[*next_sample];
        const double span = t1 - t0;
        const double alpha = span > 0.0 ? cad_clamp((want - t0) / span, 0.0, 1.0) : 1.0;
        CadDoubles field = {NULL, 0, 0};
        assign_doubles(&field, count, 0.0);
        for (size_t i = 0; i < count; ++i) field.items[i] = from[i] + (to[i] - from[i]) * alpha;
        array_push(samples, field);
        ++*next_sample;
    }
}

bool fem_solve_transient_heat(const FemThermalModel *model, const double *initial, size_t initial_count,
                              const FemTransientOptions *options, FemTransientResult *out) {
    fem_transient_result_free(out);
    const int n = fem_thermal_model_node_count(model);
    if (n == 0 || model->elements.len == 0) {
        str_set(&out->error, sv_from_cstr("the model has no elements"));
        return false;
    }
    if ((int)initial_count != n) {
        str_set(&out->error, sv_from_cstr("the initial temperature does not cover every node"));
        return false;
    }
    if (options->theta < 0.0 || options->theta > 1.0) {
        str_set(&out->error, sv_from_cstr("theta must be between zero and one"));
        return false;
    }
    if (!(options->end_time > 0.0)) {
        str_set(&out->error, sv_from_cstr("the end time must be positive"));
        return false;
    }

    Partition p;
    partition_init(&p, n);
    copy_doubles(&p.prescribed, initial, initial_count);
    if (!partition(model, n, &p, &out->error)) {
        partition_free(&p);
        return false;
    }
    if (p.node_of.len == 0) {
        str_set(&out->error, sv_from_cstr("every node's temperature is prescribed, so nothing changes with time"));
        partition_free(&p);
        return false;
    }
    const int size = (int)p.node_of.len;

    // A FIXED TEMPERATURE IS IMPOSED AT THE FIRST STEP, NOT BLENDED IN.
    // The initial field may disagree with it -- a body at room temperature
    // with one face suddenly held hot is the commonest transient there is
    // -- and that disagreement is the problem, not an inconsistency to be
    // smoothed away.
    CadDoubles temperature = {NULL, 0, 0};
    copy_doubles(&temperature, initial, initial_count);
    for (int i = 0; i < n; ++i) {
        if (p.fixed[i]) temperature.items[i] = p.prescribed.items[i];
    }

    if (options->theta == 0.0) {
        const double limit = fem_explicit_stability_limit(model, temperature.items[0]);
        const double asked = options->step > 0.0 ? options->step : options->end_time * 0.01;
        if (limit > 0.0 && asked > limit) {
            str_clear(&out->error);
            str_appendf(&out->error,
                        "forward Euler is stable on this model only up to a step of %f and was asked for %f; this "
                        "is the conditional stability of an explicit method rather than a tolerance to loosen",
                        limit, asked);
            array_free(&temperature);
            partition_free(&p);
            return false;
        }
    }

    const Stepper st = {model, options, n, size, p.row_of, &p.node_of, p.fixed};

    const double first = options->step > 0.0 ? options->step : options->end_time * 0.01;
    const double smallest = options->min_step > 0.0 ? options->min_step : options->end_time * 1e-9;
    const double largest = options->max_step > 0.0 ? options->max_step : options->end_time;
    double dt = dmin(dmax(first, smallest), largest);
    out->smallest_step = dt;
    out->largest_step = dt;
    double time = 0.0;
    // For the energy check: the heat that crossed the boundary, summed
    // over the history with the same theta weighting the solve used.
    //
    // TWO TERMS, AND THE SECOND ONE IS EASY TO MISS. Summing the steady
    // residual over every node gives the *applied* heat and nothing else:
    // the conduction terms cancel internally, because the shape function
    // derivatives sum to zero, so a slab with no source and no surface
    // flow sums to exactly nothing. The heat a *fixed* node supplies to
    // hold itself at its temperature is not in that sum, and for a body
    // being quenched through its faces it is the whole of the energy flow.
    // Left out, the check reported a residual of 1.00 on a solve that was
    // right -- which is worse than no check, because it is a check that
    // cries wolf.
    double supplied = 0.0;
    CadDoubles at_start = {NULL, 0, 0};
    copy_doubles(&at_start, temperature.items, temperature.len);

    size_t next_sample = 0;
    // A sample at or before the start is the initial condition, which no
    // step will ever bracket.
    record(options, &next_sample, temperature.items, temperature.items, temperature.len, 0.0, 0.0, &out->samples);

    const double theta = options->theta;
    CadDoubles before_step = {NULL, 0, 0};
    CadDoubles whole = {NULL, 0, 0};
    CadDoubles half = {NULL, 0, 0};
    CadDoubles halves = {NULL, 0, 0};
    Str error = STR_INIT;
    bool ok = true;
    while (time < options->end_time * (1.0 - 1e-12)) {
        if (out->steps >= options->max_steps) {
            str_clear(&out->error);
            str_appendf(&out->error, "the transient needed more than %d steps to reach the end time",
                        options->max_steps);
            ok = false;
            break;
        }
        dt = dmin(dt, options->end_time - time);
        copy_doubles(&before_step, temperature.items, temperature.len);
        const double step_start = time;
        str_clear(&error);
        if (!take_step(&st, temperature.items, dt, &whole, &error)) {
            str_set(&out->error, str_view(&error));
            ok = false;
            break;
        }
        if (!options->adaptive) {
            // The heat that crossed the boundary over the step, theta
            // weighted the same way the step was.
            Assembled before;
            Assembled after;
            assemble_steady(model, temperature.items, &before);
            assemble_steady(model, whole.items, &after);
            for (int i = 0; i < n; ++i) {
                supplied += dt * (theta * after.residual.items[i] + (1.0 - theta) * before.residual.items[i]);
            }
            assembled_free(&before);
            assembled_free(&after);
            supplied += boundary_heat(&st, temperature.items, whole.items, dt);
            copy_doubles(&temperature, whole.items, whole.len);
            time += dt;
            ++out->steps;
            record(options, &next_sample, before_step.items, temperature.items, before_step.len, step_start, time,
                   &out->samples);
            continue;
        }

        // STEP DOUBLING. One step of dt against two of dt/2: the
        // difference is proportional to the local error, with no need for
        // a second integrator or an embedded formula. It costs three
        // solves per accepted step, which is the price of an estimate that
        // measures the method actually being used.
        if (!take_step(&st, temperature.items, dt * 0.5, &half, &error) ||
            !take_step(&st, half.items, dt * 0.5, &halves, &error)) {
            str_set(&out->error, str_view(&error));
            ok = false;
            break;
        }
        double difference = 0.0;
        double span = 0.0;
        for (size_t k = 0; k < p.node_of.len; ++k) {
            const int node = p.node_of.items[k];
            difference = dmax(difference, fabs(halves.items[node] - whole.items[node]));
            span = dmax(span, fabs(halves.items[node] - at_start.items[node]));
        }
        // The estimate is of the *halved* solution's error, which for a
        // method of order p is the difference over (2^p - 1).
        const double order = theta == 0.5 ? 2.0 : 1.0;
        const double estimate = difference / (pow(2.0, order) - 1.0);
        const double allowed = options->tolerance * dmax(span, 1.0);
        if (estimate > allowed && dt > smallest * (1.0 + 1e-12)) {
            // Rejected: halve and try again. Not a smooth factor, because
            // a rejected step means the estimate was wrong about the step
            // before it too.
            ++out->rejected;
            dt = dmax(dt * 0.5, smallest);
            continue;
        }
        Assembled before;
        Assembled middle;
        Assembled after;
        assemble_steady(model, temperature.items, &before);
        assemble_steady(model, half.items, &middle);
        assemble_steady(model, halves.items, &after);
        for (int i = 0; i < n; ++i) {
            supplied += dt * 0.5 * (theta * middle.residual.items[i] + (1.0 - theta) * before.residual.items[i]);
            supplied += dt * 0.5 * (theta * after.residual.items[i] + (1.0 - theta) * middle.residual.items[i]);
        }
        assembled_free(&before);
        assembled_free(&middle);
        assembled_free(&after);
        supplied += boundary_heat(&st, temperature.items, half.items, dt * 0.5);
        supplied += boundary_heat(&st, half.items, halves.items, dt * 0.5);
        copy_doubles(&temperature, halves.items, halves.len);
        time += dt;
        ++out->steps;
        record(options, &next_sample, before_step.items, temperature.items, before_step.len, step_start, time,
               &out->samples);
        out->smallest_step = dmin(out->smallest_step, dt);
        out->largest_step = dmax(out->largest_step, dt);
        // Grown by the usual safety-factored power law, and capped at
        // doubling: a step that grows faster than that outruns its own
        // error estimate.
        const double growth = estimate > 0.0 ? 0.9 * pow(allowed / estimate, 1.0 / (order + 1.0)) : 2.0;
        dt = dmin(dmin(dt * dmin(growth, 2.0), largest), largest);
    }
    array_free(&before_step);
    array_free(&whole);
    array_free(&half);
    array_free(&halves);

    if (ok) {
        // Anything still outstanding sits at or beyond the end time.
        record(options, &next_sample, temperature.items, temperature.items, temperature.len, time, time,
               &out->samples);
        copy_doubles(&out->temperature, temperature.items, temperature.len);
        out->time = time;
        out->lowest = lowest_of(temperature.items, temperature.len);
        out->highest = highest_of(temperature.items, temperature.len);

        // CONSERVATION OVER THE WHOLE HISTORY, which is a far stronger check
        // than one step's residual: the heat that crossed the boundary must
        // equal the heat now stored, and an integrator that is subtly wrong
        // fails it by an amount that grows with the number of steps.
        Triplets capacity = {NULL, 0, 0};
        CadDoubles lumped = {NULL, 0, 0};
        bool assembled = true;
        str_clear(&error);
        assemble_capacity(model, temperature.items, &capacity, &lumped, &assembled, &error);
        array_free(&capacity);
        if (!assembled) {
            str_set(&out->error, str_view(&error));
            ok = false;
        } else {
            double stored = 0.0;
            double magnitude = 0.0;
            for (int i = 0; i < n; ++i) {
                stored += lumped.items[i] * (temperature.items[i] - at_start.items[i]);
                magnitude += fabs(lumped.items[i] * (temperature.items[i] - at_start.items[i]));
            }
            out->energy_residual =
                fabs(supplied - stored) / dmax(dmax(fabs(stored), magnitude), 1e-300);
            out->ok = true;
        }
        array_free(&lumped);
    }
    str_free(&error);
    array_free(&at_start);
    array_free(&temperature);
    partition_free(&p);
    return ok;
}
