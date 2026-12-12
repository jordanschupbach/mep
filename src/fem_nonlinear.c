#include "fem_nonlinear.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static double dmax(double a, double b) { return (a < b) ? b : a; }
static double dmin(double a, double b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

void fem_nonlinear_step_free(FemNonlinearStep *s) { array_free(&s->displacement); }

void fem_nonlinear_result_free(FemNonlinearResult *r) {
    str_free(&r->error);
    strlist_free(&r->warnings);
    for (size_t i = 0; i < r->path.len; ++i) fem_nonlinear_step_free(&r->path.items[i]);
    array_free(&r->path);
    array_free(&r->displacement);
    array_free(&r->last_residuals);
    memset(r, 0, sizeof *r);
}

bool fem_internal_force(const FemAnalysisModel *model, const double *displacement, size_t count,
                        const FemSparsityPattern *pattern, CadDoubles *out_force, NumCsr *out_tangent, Str *error) {
    str_clear(error);
    const int dofs = pattern->dofs;
    if ((int)count != dofs) {
        str_set(error, sv_from_cstr("the displacement does not cover the model's degrees of freedom"));
        return false;
    }
    array_clear(out_force);
    array_resize(out_force, (size_t)dofs);
    double *values = calloc(pattern->col_index.len + 1, sizeof *values);

    FemQuadraturePoints rule = {NULL, 0, 0};
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles dn_dx = {NULL, 0, 0};
    CadVec3s corner = {NULL, 0, 0};
    CadDoubles b = {NULL, 0, 0};
    NumTriplet *triplets = NULL;
    bool ok = false;
    for (size_t el = 0; el < model->elements.len; ++el) {
        const FemBoundElement *element = &model->elements.items[el];
        if (element->material < 0 || element->material >= (int)model->materials.len) {
            str_set(error, sv_from_cstr("an element names a material the model does not have"));
            goto done;
        }
        double d[6][6];
        if (!fem_study_material_constitutive_matrix(
                &model->materials.items[element->material],
                fem_analysis_model_mean_temperature(model, element->nodes.items, element->nodes.len), d, error)) {
            goto done;
        }
        array_clear(&corner);
        for (size_t k = 0; k < element->nodes.len; ++k) array_push(&corner, model->nodes.items[element->nodes.items[k]]);
        if (!fem_quadrature(element->shape, 0, &rule, error)) goto done;
        const int count_here = (int)element->nodes.len;
        const int columns = count_here * 3;
        array_clear(&b);
        array_resize(&b, (size_t)(6 * columns));
        for (size_t qp = 0; qp < rule.len; ++qp) {
            const FemQuadraturePoint *point = &rule.items[qp];
            fem_shape_functions(element->shape, point->at, &n, &dn);
            // THE DERIVATIVES ARE WITH RESPECT TO THE *REFERENCE*
            // COORDINATES, which is what makes this total Lagrangian:
            // the integral is over the undeformed body and never moves.
            const double determinant = fem_element_jacobian(element->shape, corner.items, dn.items, &dn_dx);
            if (!(determinant > 0.0)) {
                str_set(error, sv_from_cstr("an element of the undeformed mesh is turned inside out"));
                goto done;
            }
            const double *dx = dn_dx.items;
            // The displacement gradient, and F = I + H.
            double h[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
            for (int a = 0; a < count_here; ++a) {
                for (int i = 0; i < 3; ++i) {
                    const double u = displacement[element->nodes.items[a] * 3 + i];
                    for (int j = 0; j < 3; ++j) h[i][j] += u * dx[a * 3 + j];
                }
            }
            double f[3][3];
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) f[i][j] = (i == j ? 1.0 : 0.0) + h[i][j];
            }
            // GREEN-LAGRANGE FROM THE GRADIENT, NOT FROM `(F^T F - I)/2`.
            // The two are the same algebra and not the same arithmetic.
            // Written the textbook way, a strain of 1e-8 is computed by
            // subtracting one from 1.00000002, which throws away eight of
            // the sixteen digits available -- so the residual of a lightly
            // loaded model stalls at 5e-8 and Newton looks as though it
            // will not converge. Expanding it,
            //     E = (H + H^T + H^T H)/2
            // has no such subtraction: the linear part is exact and the
            // quadratic part is a small correction to it. The large-strain
            // answer is identical and the small-strain one is eight digits
            // better.
            double e[3][3];
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    double quadratic = 0.0;
                    for (int k = 0; k < 3; ++k) quadratic += h[k][i] * h[k][j];
                    e[i][j] = 0.5 * (h[i][j] + h[j][i] + quadratic);
                }
            }
            const double strain[6] = {e[0][0], e[1][1], e[2][2], 2.0 * e[0][1], 2.0 * e[1][2], 2.0 * e[2][0]};
            double stress[6] = {0, 0, 0, 0, 0, 0};
            for (int r = 0; r < 6; ++r) {
                for (int q = 0; q < 6; ++q) stress[r] += d[r][q] * strain[q];
            }
            // The deformation-dependent strain-displacement matrix.
            static const int pair[6][2] = {{0, 0}, {1, 1}, {2, 2}, {0, 1}, {1, 2}, {2, 0}};
            for (int r = 0; r < 6; ++r) {
                const int p = pair[r][0];
                const int q = pair[r][1];
                for (int a = 0; a < count_here; ++a) {
                    for (int k = 0; k < 3; ++k) {
                        const double value = r < 3 ? f[k][p] * dx[a * 3 + p]
                                                   : f[k][p] * dx[a * 3 + q] + f[k][q] * dx[a * 3 + p];
                        b.items[r * columns + a * 3 + k] = value;
                    }
                }
            }
            const double weight = determinant * point->weight;
            for (int i = 0; i < columns; ++i) {
                double sum = 0.0;
                for (int r = 0; r < 6; ++r) sum += b.items[r * columns + i] * stress[r];
                out_force->items[element->nodes.items[i / 3] * 3 + i % 3] += sum * weight;
            }
            if (out_tangent == NULL) continue;
            // The material part, B^T D B, and the geometric part, which is
            // the same stress-stiffness term Part I.5 assembles -- with
            // the second Piola-Kirchhoff stress and the reference
            // derivatives, because that is the configuration everything
            // here lives in.
            const double sigma[3][3] = {{stress[0], stress[3], stress[5]},
                                        {stress[3], stress[1], stress[4]},
                                        {stress[5], stress[4], stress[2]}};
            for (int a = 0; a < count_here; ++a) {
                for (int bb = 0; bb < count_here; ++bb) {
                    double geometric = 0.0;
                    for (int k = 0; k < 3; ++k) {
                        for (int l = 0; l < 3; ++l) geometric += dx[a * 3 + k] * sigma[k][l] * dx[bb * 3 + l];
                    }
                    for (int i = 0; i < 3; ++i) {
                        for (int j = 0; j < 3; ++j) {
                            double material = 0.0;
                            for (int r = 0; r < 6; ++r) {
                                for (int q = 0; q < 6; ++q) {
                                    material += b.items[r * columns + a * 3 + i] * d[r][q] *
                                                b.items[q * columns + bb * 3 + j];
                                }
                            }
                            const double total = (material + (i == j ? geometric : 0.0)) * weight;
                            if (total == 0.0) continue;
                            const int at = fem_sparsity_pattern_find(pattern, element->nodes.items[a] * 3 + i,
                                                                     element->nodes.items[bb] * 3 + j);
                            if (at < 0) {
                                str_set(error, sv_from_cstr("the sparsity pattern has no entry the tangent needs"));
                                goto done;
                            }
                            values[at] += total;
                        }
                    }
                }
            }
        }
    }
    if (out_tangent != NULL) {
        size_t used = 0;
        triplets = malloc((pattern->col_index.len + 1) * sizeof *triplets);
        for (int row = 0; row < dofs; ++row) {
            for (int at = pattern->row_start.items[row]; at < pattern->row_start.items[row + 1]; ++at) {
                if (values[at] == 0.0) continue;
                triplets[used++] = (NumTriplet){row, pattern->col_index.items[at], values[at]};
            }
        }
        num_csr_free(out_tangent);
        num_csr_from_triplets(dofs, dofs, triplets, used, out_tangent);
    }
    ok = true;
done:
    free(values);
    free(triplets);
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    array_free(&dn_dx);
    array_free(&corner);
    array_free(&b);
    return ok;
}

// The machinery both solvers share: which degrees of freedom are free,
// what the prescribed values are, and how to reduce a full-length vector
// or matrix onto the free ones. Zeroed is empty; freedom_free releases it.
typedef struct Freedom {
    bool ok;
    Str error;
    FemSparsityPattern pattern;
    FemInts dof_of_row;
    int *row_of_dof;
    FemBools fixed;
    CadDoubles prescribed;
    CadDoubles external;
    int size;
} Freedom;

static void freedom_free(Freedom *f) {
    str_free(&f->error);
    fem_sparsity_pattern_free(&f->pattern);
    array_free(&f->dof_of_row);
    free(f->row_of_dof);
    array_free(&f->fixed);
    array_free(&f->prescribed);
    array_free(&f->external);
}

static void prepare(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                    const FemAssemblyOptions *assembly, Freedom *out) {
    memset(out, 0, sizeof *out);
    FemSystem system;
    memset(&system, 0, sizeof system);
    if (!fem_build_system(model, constraints, count, assembly, &system, &out->error)) goto done;
    if (system.multipliers > 0) {
        str_set(&out->error, sv_from_cstr("multi-point constraints in a nonlinear solve need the constraint applied at "
                                          "every iteration, which is not written; use elimination or a penalty"));
        goto done;
    }
    if (!fem_sparsity_pattern_build(&out->pattern, model, &out->error)) goto done;
    // The system's arrays are taken over rather than copied.
    out->dof_of_row = system.dof_of_row;
    out->fixed = system.fixed;
    out->prescribed = system.prescribed;
    system.dof_of_row = (FemInts){NULL, 0, 0};
    system.fixed = (FemBools){NULL, 0, 0};
    system.prescribed = (CadDoubles){NULL, 0, 0};
    out->size = (int)out->dof_of_row.len;
    out->row_of_dof = malloc(((size_t)out->pattern.dofs + 1) * sizeof *out->row_of_dof);
    for (int i = 0; i < out->pattern.dofs; ++i) out->row_of_dof[i] = -1;
    for (int i = 0; i < out->size; ++i) out->row_of_dof[out->dof_of_row.items[i]] = i;
    fem_assemble_loads(model, &out->external);
    out->ok = true;
done:
    fem_system_free(&system);
}

typedef struct Triplets {
    NumTriplet *items;
    size_t len, cap;
} Triplets;

// `full` reduced onto the free degrees of freedom, replacing `*out`.
static void reduce_matrix(const NumCsr *full, const Freedom *freedom, NumCsr *out) {
    Triplets triplets = {NULL, 0, 0};
    for (int row = 0; row < full->rows; ++row) {
        const int reduced_row = freedom->row_of_dof[row];
        if (reduced_row < 0) continue;
        for (int at = full->row_start[row]; at < full->row_start[row + 1]; ++at) {
            const int reduced_column = freedom->row_of_dof[full->col_index[at]];
            if (reduced_column < 0) continue;
            const NumTriplet t = {reduced_row, reduced_column, full->values[at]};
            array_push(&triplets, t);
        }
    }
    num_csr_free(out);
    num_csr_from_triplets(freedom->size, freedom->size, triplets.items, triplets.len, out);
    array_free(&triplets);
}

static void as_nodes(const double *flat, int nodes, CadVec3s *out) {
    array_clear(out);
    array_resize(out, (size_t)nodes);
    for (int node = 0; node < nodes; ++node) {
        out->items[node] = cad_v3(flat[node * 3 + 0], flat[node * 3 + 1], flat[node * 3 + 2]);
    }
}

static void copy_doubles(CadDoubles *dst, const double *src, size_t n) {
    array_clear(dst);
    array_resize(dst, n);
    if (n) memcpy(dst->items, src, n * sizeof *src);
}

static void push_step(FemNonlinearResult *out, double load_factor, const double *displacement, int nodes,
                      const CadDoubles *residuals) {
    FemNonlinearStep step;
    memset(&step, 0, sizeof step);
    step.load_factor = load_factor;
    as_nodes(displacement, nodes, &step.displacement);
    step.iterations = (int)residuals->len;
    step.residual = array_last(residuals);
    array_push(&out->path, step);
}

// The "%f" std::to_string(double) gives.
static void push_warning_text(StrList *warnings, Str *text) {
    strlist_push(warnings, str_view(text));
    str_free(text);
}

bool fem_solve_nonlinear(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                         const FemNonlinearOptions *options, FemNonlinearResult *out) {
    fem_nonlinear_result_free(out);
    Freedom freedom;
    prepare(model, constraints, count, &options->assembly, &freedom);
    if (!freedom.ok) {
        str_set(&out->error, str_view(&freedom.error));
        freedom_free(&freedom);
        return false;
    }
    const int node_count = fem_analysis_model_node_count(model);
    const int dofs = freedom.pattern.dofs;
    const int size = freedom.size;
    double *displacement = calloc((size_t)dofs + 1, sizeof *displacement);
    double *start = calloc((size_t)dofs + 1, sizeof *start);
    double *candidate = calloc((size_t)dofs + 1, sizeof *candidate);
    double *residual = calloc((size_t)size + 1, sizeof *residual);
    CadDoubles residuals = {NULL, 0, 0};
    CadDoubles force = {NULL, 0, 0};
    CadDoubles trial_force = {NULL, 0, 0};
    NumCsr tangent = NUM_CSR_INIT;
    NumCsr merged = NUM_CSR_INIT;
    NumCsr reduced = NUM_CSR_INIT;
    FemTriplets extra = {NULL, 0, 0};
    Triplets all = {NULL, 0, 0};
    NumDoubles step = {NULL, 0, 0};
    bool ok = false;
    for (int i = 0; i < dofs; ++i) {
        if (freedom.fixed.items[i]) displacement[i] = 0.0;
    }
    // MEASURED AGAINST THE FORCES IN PLAY, NOT AGAINST THE APPLIED LOAD.
    // A model driven entirely by prescribed displacement -- a press, a
    // contact rig, anything pushed rather than pulled -- has no applied
    // load at all, so normalising by it falls back to one newton and the
    // test becomes "is the residual below a nanonewton", which no model
    // in newtons and metres ever satisfies.
    //
    // The scale that is always available is the out-of-balance the
    // increment *starts* with: moving the prescribed freedoms to their
    // new values and leaving the rest where they were is a state out of
    // equilibrium by a definite amount, and driving that down by nine
    // orders is the same demand as before for a load-driven model. It is
    // not the internal force -- with no applied load the residual IS the
    // internal force on the free rows, so that ratio is identically one,
    // which the first attempt at this duly printed thirty times.
    double external_norm = 0.0;
    for (size_t i = 0; i < freedom.external.len; ++i) external_norm += freedom.external.items[i] * freedom.external.items[i];
    external_norm = sqrt(external_norm);

    double factor = 0.0;
    double increment = 1.0 / imax(1, options->steps);
    int cuts = 0;
    while (factor < 1.0 - 1e-12) {
        const double target = dmin(1.0, factor + increment);
        memcpy(start, displacement, (size_t)dofs * sizeof *start);
        // A PRESCRIBED DISPLACEMENT IS RAMPED WITH THE LOAD, because a
        // nonlinear path depends on how it was travelled: applying the
        // whole of a large prescribed displacement at the first step is a
        // different problem from reaching it gradually, and usually one
        // Newton cannot solve.
        for (int i = 0; i < dofs; ++i) {
            if (freedom.fixed.items[i]) displacement[i] = target * freedom.prescribed.items[i];
        }
        bool converged = false;
        array_clear(&residuals);
        double opening_norm = 0.0;
        double penalty = 0.0;
        for (int iteration = 0; iteration < options->max_iterations; ++iteration) {
            if (!fem_internal_force(model, displacement, (size_t)dofs, &freedom.pattern, &force, &tangent,
                                    &out->error)) {
                goto done;
            }
            array_clear(&extra);
            if (options->contact.nodes.len != 0) {
                if (penalty == 0.0) {
                    // Scaled to the stiffness, so that the same number
                    // means the same thing whatever the model is made of.
                    double largest = 0.0;
                    for (int i = 0; i < tangent.rows; ++i) largest = dmax(largest, fabs(num_csr_at(&tangent, i, i)));
                    penalty = largest * options->contact.penalty_scale;
                }
                out->touching = fem_add_contact(model, &options->contact, penalty, displacement, force.items, &extra,
                                                &out->worst_penetration);
            }
            for (int i = 0; i < size; ++i) {
                const int dof = freedom.dof_of_row.items[i];
                residual[i] = target * freedom.external.items[dof] - force.items[dof];
            }
            double norm = 0.0;
            for (int i = 0; i < size; ++i) norm += residual[i] * residual[i];
            norm = sqrt(norm);
            if (residuals.len == 0) opening_norm = norm;
            const double scale = dmax(dmax(external_norm, opening_norm), 1e-300);
            norm /= scale;
            array_push(&residuals, norm);
            ++out->total_iterations;
            if (norm < options->tolerance) {
                converged = true;
                break;
            }
            const NumCsr *with_contact = &tangent;
            if (extra.len != 0) {
                array_clear(&all);
                for (int row = 0; row < tangent.rows; ++row) {
                    for (int p = tangent.row_start[row]; p < tangent.row_start[row + 1]; ++p) {
                        const NumTriplet t = {row, tangent.col_index[p], tangent.values[p]};
                        array_push(&all, t);
                    }
                }
                for (size_t k = 0; k < extra.len; ++k) array_push(&all, extra.items[k]);
                num_csr_free(&merged);
                num_csr_from_triplets(tangent.rows, tangent.cols, all.items, all.len, &merged);
                with_contact = &merged;
            }
            reduce_matrix(with_contact, &freedom, &reduced);
            NumLdlt *solver = num_ldlt_new();
            if (!num_ldlt_factorize(solver, &reduced, options->ordering, 1e-13)) {
                Str warning = {NULL, 0, 0};
                str_appendf(&warning, "the tangent could not be factored at load factor %f: ", target);
                str_append(&warning, num_ldlt_error(solver));
                push_warning_text(&out->warnings, &warning);
                num_ldlt_free(solver);
                break;
            }
            const bool solved = num_ldlt_solve(solver, residual, (size_t)size, &step);
            num_ldlt_free(solver);
            if (!solved) break;

            // LINE SEARCH ON THE ENERGY, not on the residual norm. The
            // quantity Newton is driving to zero is the projection of the
            // residual onto the step it proposed, and backtracking on that
            // keeps the direction's descent property; backtracking on the
            // norm can reject a good step that happens to overshoot.
            double alpha = 1.0;
            if (options->line_search) {
                double reference = 0.0;
                for (int i = 0; i < size; ++i) reference += step.items[i] * residual[i];
                for (int trial = 0; trial < 8; ++trial) {
                    memcpy(candidate, displacement, (size_t)dofs * sizeof *candidate);
                    for (int i = 0; i < size; ++i) candidate[freedom.dof_of_row.items[i]] += alpha * step.items[i];
                    array_clear(&trial_force);
                    if (!fem_internal_force(model, candidate, (size_t)dofs, &freedom.pattern, &trial_force, NULL,
                                            &out->error)) {
                        goto done;
                    }
                    // WITH THE CONTACT FORCE INCLUDED, because a line
                    // search that judges a different problem from the one
                    // being solved will reject good steps and accept bad
                    // ones -- and the contact force is most of the
                    // residual near an obstacle.
                    if (options->contact.nodes.len != 0) {
                        fem_add_contact(model, &options->contact, penalty, candidate, trial_force.items, NULL, NULL);
                    }
                    double projected = 0.0;
                    for (int i = 0; i < size; ++i) {
                        const int dof = freedom.dof_of_row.items[i];
                        projected += step.items[i] * (target * freedom.external.items[dof] - trial_force.items[dof]);
                    }
                    if (fabs(projected) <= fabs(reference) * 0.5 || trial == 7) break;
                    alpha *= 0.5;
                }
            }
            for (int i = 0; i < size; ++i) displacement[freedom.dof_of_row.items[i]] += alpha * step.items[i];
        }
        if (!converged) {
            if (cuts >= options->max_cuts) {
                str_clear(&out->error);
                str_appendf(&out->error,
                            "the step at load factor %f would not converge, and the increment has been halved %d "
                            "times; past a limit point there is no equilibrium to find under load control, and arc "
                            "length is what walks round one",
                            target, cuts);
                copy_doubles(&out->last_residuals, residuals.items, residuals.len);
                goto done;
            }
            ++cuts;
            ++out->cuts;
            increment *= 0.5;
            memcpy(displacement, start, (size_t)dofs * sizeof *displacement);
            continue;
        }
        factor = target;
        copy_doubles(&out->last_residuals, residuals.items, residuals.len);
        push_step(out, factor, displacement, node_count, &residuals);
    }
    as_nodes(displacement, node_count, &out->displacement);
    out->load_factor = factor;
    out->ok = true;
    ok = true;
done:
    freedom_free(&freedom);
    free(displacement);
    free(start);
    free(candidate);
    free(residual);
    array_free(&residuals);
    array_free(&force);
    array_free(&trial_force);
    num_csr_free(&tangent);
    num_csr_free(&merged);
    num_csr_free(&reduced);
    array_free(&extra);
    array_free(&all);
    array_free(&step);
    return ok;
}

bool fem_solve_arc_length(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                          const FemArcLengthOptions *options, FemNonlinearResult *out) {
    fem_nonlinear_result_free(out);
    Freedom freedom;
    prepare(model, constraints, count, &options->assembly, &freedom);
    if (!freedom.ok) {
        str_set(&out->error, str_view(&freedom.error));
        freedom_free(&freedom);
        return false;
    }
    const int node_count = fem_analysis_model_node_count(model);
    const int dofs = freedom.pattern.dofs;
    const int size = freedom.size;
    double *displacement = calloc((size_t)dofs + 1, sizeof *displacement);
    double *start = calloc((size_t)dofs + 1, sizeof *start);
    double *residual = calloc((size_t)size + 1, sizeof *residual);
    double *reference = calloc((size_t)size + 1, sizeof *reference);
    double *total = calloc((size_t)size + 1, sizeof *total);
    double *previous_step = calloc((size_t)size + 1, sizeof *previous_step);
    CadDoubles residuals = {NULL, 0, 0};
    CadDoubles force = {NULL, 0, 0};
    NumCsr tangent = NUM_CSR_INIT;
    NumCsr reduced = NUM_CSR_INIT;
    NumDoubles from_residual = {NULL, 0, 0};
    NumDoubles from_load = {NULL, 0, 0};
    NumDoubles linear = {NULL, 0, 0};
    bool ok = false;
    double factor = 0.0;
    double external_norm = 0.0;
    for (size_t i = 0; i < freedom.external.len; ++i) external_norm += freedom.external.items[i] * freedom.external.items[i];
    external_norm = sqrt(external_norm);
    if (!(external_norm > 0.0)) external_norm = 1.0;

    // The arc length, set from what a linear solve under the whole load
    // would give -- which is the only length scale the problem offers
    // before anything has been solved.
    double arc = 0.0;
    {
        if (!fem_internal_force(model, displacement, (size_t)dofs, &freedom.pattern, &force, &tangent, &out->error)) {
            goto finish;
        }
        reduce_matrix(&tangent, &freedom, &reduced);
        NumLdlt *solver = num_ldlt_new();
        if (!num_ldlt_factorize(solver, &reduced, options->ordering, 1e-13)) {
            str_set(&out->error, num_ldlt_error(solver));
            num_ldlt_free(solver);
            goto finish;
        }
        for (int i = 0; i < size; ++i) residual[i] = freedom.external.items[freedom.dof_of_row.items[i]];
        const bool solved = num_ldlt_solve(solver, residual, (size_t)size, &linear);
        num_ldlt_free(solver);
        if (!solved) {
            str_set(&out->error, sv_from_cstr("the initial tangent would not solve"));
            goto finish;
        }
        double norm = 0.0;
        for (size_t i = 0; i < linear.len; ++i) norm += linear.items[i] * linear.items[i];
        const double whole = sqrt(norm);
        const double fraction = options->first_step > 0.0 ? options->first_step : 1.0 / imax(1, options->steps);
        arc = whole * fraction;
    }
    // Which way along the path to set off. The first step follows the
    // linear solution; afterwards the sign is chosen to keep going the
    // same way, which is what stops the method turning round at a limit
    // point and retracing its own steps.
    double previous_sign = 1.0;

    for (int step = 0; step < options->steps; ++step) {
        memcpy(start, displacement, (size_t)dofs * sizeof *start);
        const double start_factor = factor;
        bool converged = false;
        array_clear(&residuals);
        double trial_arc = arc;
        for (int attempt = 0; attempt < 8 && !converged; ++attempt) {
            memcpy(displacement, start, (size_t)dofs * sizeof *displacement);
            factor = start_factor;
            for (int i = 0; i < size; ++i) total[i] = 0.0;
            array_clear(&residuals);
            for (int iteration = 0; iteration < options->max_iterations; ++iteration) {
                if (!fem_internal_force(model, displacement, (size_t)dofs, &freedom.pattern, &force, &tangent,
                                        &out->error)) {
                    goto finish;
                }
                for (int i = 0; i < size; ++i) {
                    const int dof = freedom.dof_of_row.items[i];
                    reference[i] = freedom.external.items[dof];
                    residual[i] = factor * reference[i] - force.items[dof];
                }
                double norm = 0.0;
                for (int i = 0; i < size; ++i) norm += residual[i] * residual[i];
                norm = sqrt(norm) / external_norm;
                array_push(&residuals, norm);
                ++out->total_iterations;
                if (iteration > 0 && norm < options->tolerance) {
                    converged = true;
                    break;
                }
                reduce_matrix(&tangent, &freedom, &reduced);
                NumLdlt *solver = num_ldlt_new();
                // PAST A LIMIT POINT THE TANGENT IS INDEFINITE, which is
                // the whole reason arc length exists, so a negative pivot
                // is expected here rather than a failure. Only a singular
                // one -- exactly at the limit point -- is a problem.
                if (!num_ldlt_factorize(solver, &reduced, options->ordering, 1e-300)) {
                    num_ldlt_free(solver);
                    array_push(&residuals, 1e30);
                    break;
                }
                const bool solved = num_ldlt_solve(solver, residual, (size_t)size, &from_residual) &&
                                    num_ldlt_solve(solver, reference, (size_t)size, &from_load);
                num_ldlt_free(solver);
                if (!solved) break;
                // The cylindrical constraint: the increment's length over
                // the whole step is the arc length. Substituting
                // `du = du_R + dlambda du_F` gives a quadratic in
                // dlambda, and the root to take is the one that keeps
                // going the way the path was going.
                double a = 0.0;
                double b = 0.0;
                double c = 0.0;
                for (int i = 0; i < size; ++i) {
                    const double sum = total[i] + from_residual.items[i];
                    a += from_load.items[i] * from_load.items[i];
                    b += 2.0 * sum * from_load.items[i];
                    c += sum * sum;
                }
                c -= trial_arc * trial_arc;
                double delta = 0.0;
                if (fabs(a) < 1e-300) {
                    delta = fabs(b) > 1e-300 ? -c / b : 0.0;
                } else {
                    const double discriminant = b * b - 4.0 * a * c;
                    if (discriminant < 0.0) {
                        // No point on the path at this radius: shorten and
                        // try the step again.
                        array_push(&residuals, 1e30);
                        break;
                    }
                    const double root = sqrt(discriminant);
                    const double first = (-b + root) / (2.0 * a);
                    const double second = (-b - root) / (2.0 * a);
                    // Whichever continues the direction of travel.
                    double best = first;
                    double best_score = -1e300;
                    const double candidates[2] = {first, second};
                    for (int k = 0; k < 2; ++k) {
                        const double candidate = candidates[k];
                        double score = 0.0;
                        for (int i = 0; i < size; ++i) {
                            score += previous_step[i] * (total[i] + from_residual.items[i] + candidate * from_load.items[i]);
                        }
                        score *= previous_sign;
                        if (score <= best_score) continue;
                        best_score = score;
                        best = candidate;
                    }
                    delta = best;
                }
                for (int i = 0; i < size; ++i) {
                    const double change = from_residual.items[i] + delta * from_load.items[i];
                    total[i] += change;
                    displacement[freedom.dof_of_row.items[i]] += change;
                }
                factor += delta;
            }
            if (converged) {
                memcpy(previous_step, total, (size_t)size * sizeof *previous_step);
                previous_sign = 1.0;
                break;
            }
            trial_arc *= 0.5;
            ++out->cuts;
        }
        if (!converged) {
            Str warning = {NULL, 0, 0};
            str_appendf(&warning,
                        "the arc-length step %d would not converge even at a sixteenth of the arc length; the path "
                        "stops here",
                        step);
            push_warning_text(&out->warnings, &warning);
            memcpy(displacement, start, (size_t)dofs * sizeof *displacement);
            factor = start_factor;
            break;
        }
        if (options->adaptive) {
            // GROWN FROM WHAT ACTUALLY WORKED, NOT FROM WHAT WAS ASKED.
            // The retry loop shortens the arc until a step converges;
            // adapting the persistent arc length from its own previous
            // value instead means the shortening is forgotten and then
            // repeated, and near a limit point -- where every step is
            // hard -- it collapses towards nothing. The path then
            // "converges" step after step with no increment at all: on a
            // shallow arch it climbed to its limit load and then produced
            // a hundred and thirty identical steps.
            const double wanted = 4.0;
            const double used = dmax(1.0, (double)residuals.len);
            const double factor_change = dmax(0.6, dmin(options->max_factor, sqrt(wanted / used)));
            arc = trial_arc * factor_change;
        }
        // A STEP THAT MOVES NOWHERE IS A STALL, NOT A CONVERGENCE. It is
        // what a collapsing arc length looks like from the outside, and
        // silently returning a path made of identical points would be the
        // worst of the available answers.
        {
            double moved = 0.0;
            double travelled = 0.0;
            for (int i = 0; i < dofs; ++i) {
                moved = dmax(moved, fabs(displacement[i] - start[i]));
                travelled = dmax(travelled, fabs(displacement[i]));
            }
            if (moved <= dmax(travelled, 1e-300) * 1e-10) {
                Str warning = {NULL, 0, 0};
                str_appendf(&warning,
                            "the arc-length path stopped moving at step %d, at load factor %f; the arc length has "
                            "collapsed, which is what happens at a limit point the step control cannot get past",
                            step, factor);
                push_warning_text(&out->warnings, &warning);
                break;
            }
        }
        copy_doubles(&out->last_residuals, residuals.items, residuals.len);
        push_step(out, factor, displacement, node_count, &residuals);
    }
    as_nodes(displacement, node_count, &out->displacement);
    out->load_factor = factor;
    out->ok = out->path.len != 0;
    if (!out->ok) str_set(&out->error, sv_from_cstr("no arc-length step converged"));
    ok = out->ok;
finish:
    freedom_free(&freedom);
    free(displacement);
    free(start);
    free(residual);
    free(reference);
    free(total);
    free(previous_step);
    array_free(&residuals);
    array_free(&force);
    num_csr_free(&tangent);
    num_csr_free(&reduced);
    array_free(&from_residual);
    array_free(&from_load);
    array_free(&linear);
    return ok;
}
