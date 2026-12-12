#include "fem_static.h"

#include "fem_result.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static double dmax(double a, double b) { return (a < b) ? b : a; }

void fem_static_result_init(FemStaticResult *r) {
    memset(r, 0, sizeof *r);
    r->max_displacement_node = -1;
    r->max_von_mises_node = -1;
}

void fem_static_result_free(FemStaticResult *r) {
    str_free(&r->error);
    strlist_free(&r->warnings);
    array_free(&r->displacement);
    array_free(&r->element_stress);
    array_free(&r->nodal_stress);
    fem_stress_field_free(&r->stress);
    array_free(&r->reaction);
    str_free(&r->solver_used);
    fem_static_result_init(r);
}

#define COPY_ARRAY(dst, src)                                                                       \
    do {                                                                                           \
        array_clear(dst);                                                                          \
        array_reserve((dst), (src)->len + 1);                                                      \
        if ((src)->len) memcpy((dst)->items, (src)->items, (src)->len * sizeof *(src)->items);     \
        (dst)->len = (src)->len;                                                                   \
    } while (0)

void fem_static_result_copy(FemStaticResult *dst, const FemStaticResult *src) {
    if (dst == src) return;
    fem_static_result_free(dst);
    dst->ok = src->ok;
    dst->error = str_from(str_view(&src->error));
    for (size_t i = 0; i < src->warnings.len; ++i) strlist_push(&dst->warnings, str_view(&src->warnings.items[i]));
    COPY_ARRAY(&dst->displacement, &src->displacement);
    COPY_ARRAY(&dst->element_stress, &src->element_stress);
    COPY_ARRAY(&dst->nodal_stress, &src->nodal_stress);
    fem_stress_field_copy(&dst->stress, &src->stress);
    COPY_ARRAY(&dst->reaction, &src->reaction);
    dst->max_displacement = src->max_displacement;
    dst->max_displacement_node = src->max_displacement_node;
    dst->max_von_mises = src->max_von_mises;
    dst->max_von_mises_node = src->max_von_mises_node;
    dst->strain_energy = src->strain_energy;
    dst->equilibrium_residual = src->equilibrium_residual;
    dst->iterations = src->iterations;
    dst->solver_used = str_from(str_view(&src->solver_used));
}

void fem_rigid_body_modes(const FemAnalysisModel *model, const FemSystem *system, CadDoubles out[6]) {
    const int node_count = fem_analysis_model_node_count(model);
    double *full = malloc(((size_t)(node_count * 3) + 1) * sizeof *full);
    for (int mode = 0; mode < 6; ++mode) {
        for (int i = 0; i < node_count * 3; ++i) full[i] = 0.0;
        for (int node = 0; node < node_count; ++node) {
            const CadVec3 p = model->nodes.items[node];
            CadVec3 motion = cad_v3(0.0, 0.0, 0.0);
            if (mode < 3) {
                double component[3] = {0.0, 0.0, 0.0};
                component[mode] = 1.0;
                motion = cad_v3(component[0], component[1], component[2]);
            } else {
                const CadVec3 about = mode == 3 ? cad_v3(1, 0, 0) : (mode == 4 ? cad_v3(0, 1, 0) : cad_v3(0, 0, 1));
                motion = cad_v3_cross(about, p);
            }
            full[node * 3 + 0] = motion.x;
            full[node * 3 + 1] = motion.y;
            full[node * 3 + 2] = motion.z;
        }
        CadDoubles *reduced = &out[mode];
        array_clear(reduced);
        array_resize(reduced, system->dof_of_row.len);
        for (size_t row = 0; row < system->dof_of_row.len; ++row) {
            if (system->dof_of_row.items[row] < 0) continue;
            reduced->items[row] = full[system->dof_of_row.items[row]];
        }
    }
    free(full);
}

bool fem_thermal_load(const FemAnalysisModel *model, FemNodalLoads *out, Str *error) {
    array_clear(out);
    str_clear(error);
    const int node_count = fem_analysis_model_node_count(model);
    if (model->node_temperature.len == 0) return true;
    if ((int)model->node_temperature.len != node_count) {
        str_set(error, sv_from_cstr("the temperature field does not have one value per node"));
        return false;
    }
    double *accumulated = calloc((size_t)(node_count * 3) + 1, sizeof *accumulated);
    FemQuadraturePoints rule = {NULL, 0, 0};
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles dn_xyz = {NULL, 0, 0};
    CadDoubles b = {NULL, 0, 0};
    CadVec3s corner = {NULL, 0, 0};
    bool ok = false;
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        if (element->material < 0 || element->material >= (int)model->materials.len) {
            str_set(error, sv_from_cstr("an element names a material the model does not have"));
            goto done;
        }
        const FemStudyMaterial *material = &model->materials.items[element->material];
        double d[6][6];
        if (!fem_study_material_constitutive_matrix(
                material, fem_analysis_model_mean_temperature(model, element->nodes.items, element->nodes.len), d,
                error)) {
            goto done;
        }
        array_clear(&corner);
        for (size_t k = 0; k < element->nodes.len; ++k) array_push(&corner, model->nodes.items[element->nodes.items[k]]);
        // A degree above the element's own, since the temperature field
        // varies across it and the strain it wants varies with it.
        if (!fem_quadrature(element->shape, fem_element_node_count(element->shape) > 8 ? 4 : 3, &rule, error)) {
            goto done;
        }
        const int count = (int)element->nodes.len;
        const int columns = count * 3;
        for (size_t q = 0; q < rule.len; ++q) {
            const FemQuadraturePoint *point = &rule.items[q];
            fem_shape_functions(element->shape, point->at, &n, &dn);
            const double determinant = fem_element_jacobian(element->shape, corner.items, dn.items, &dn_xyz);
            if (!(determinant > 0.0)) {
                str_set(error, sv_from_cstr("an element is turned inside out where the thermal load was integrated"));
                goto done;
            }
            double local = 0.0;
            for (int a = 0; a < count; ++a) {
                local += n.items[a] * model->node_temperature.items[element->nodes.items[a]];
            }
            const double expansion = fem_material_curve_at(&material->thermal_expansion, local);
            const double strain = expansion * (local - model->reference_temperature);
            // Volumetric only: a temperature change wants no shear.
            const double thermal[6] = {strain, strain, strain, 0.0, 0.0, 0.0};
            double stress[6] = {0, 0, 0, 0, 0, 0};
            for (int r = 0; r < 6; ++r) {
                for (int c = 0; c < 6; ++c) stress[r] += d[r][c] * thermal[c];
            }
            fem_strain_displacement(element->shape, dn_xyz.items, &b);
            const double weight = determinant * point->weight;
            for (int i = 0; i < columns; ++i) {
                double sum = 0.0;
                for (int r = 0; r < 6; ++r) sum += b.items[r * columns + i] * stress[r];
                accumulated[element->nodes.items[i / 3] * 3 + i % 3] += sum * weight;
            }
        }
    }
    for (int node = 0; node < node_count; ++node) {
        const CadVec3 force = cad_v3(accumulated[node * 3 + 0], accumulated[node * 3 + 1], accumulated[node * 3 + 2]);
        if (cad_v3_length_squared(force) == 0.0) continue;
        const FemNodalLoad load = {node, force};
        array_push(out, load);
    }
    ok = true;
done:
    free(accumulated);
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    array_free(&dn_xyz);
    array_free(&b);
    array_free(&corner);
    return ok;
}

bool fem_element_stress_at(const FemAnalysisModel *model, int element, CadVec3 reference, const double *displacement,
                           FemStressTensor *out, Str *error) {
    memset(out, 0, sizeof *out);
    if (element < 0 || element >= fem_analysis_model_element_count(model)) {
        str_set(error, sv_from_cstr("no such element"));
        return false;
    }
    const FemBoundElement *at = &model->elements.items[element];
    if (at->material < 0 || at->material >= (int)model->materials.len) {
        str_set(error, sv_from_cstr("the element names a material the model does not have"));
        return false;
    }
    double d[6][6];
    if (!fem_study_material_constitutive_matrix(&model->materials.items[at->material], model->temperature, d, error)) {
        return false;
    }
    CadVec3s corner = {NULL, 0, 0};
    for (size_t k = 0; k < at->nodes.len; ++k) array_push(&corner, model->nodes.items[at->nodes.items[k]]);
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles dn_xyz = {NULL, 0, 0};
    CadDoubles b = {NULL, 0, 0};
    double *local = NULL;
    bool ok = false;
    fem_shape_functions(at->shape, reference, &n, &dn);
    const double determinant = fem_element_jacobian(at->shape, corner.items, dn.items, &dn_xyz);
    if (!(determinant > 0.0)) {
        str_set(error, sv_from_cstr("the element is turned inside out where the stress was asked for"));
        goto done;
    }
    fem_strain_displacement(at->shape, dn_xyz.items, &b);
    const int columns = (int)at->nodes.len * 3;
    local = calloc((size_t)columns + 1, sizeof *local);
    for (size_t a = 0; a < at->nodes.len; ++a) {
        for (int axis = 0; axis < 3; ++axis) local[a * 3 + (size_t)axis] = displacement[at->nodes.items[a] * 3 + axis];
    }
    double strain[6] = {0, 0, 0, 0, 0, 0};
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < columns; ++c) strain[r] += b.items[r * columns + c] * local[c];
    }
    // THE THERMAL STRAIN IS TAKEN OUT BEFORE THE STRESS IS COMPUTED, and
    // forgetting to is the classic way a thermal-stress result comes out
    // wrong in a way that looks plausible. Stress is the *elastic* part of
    // the strain times the stiffness: a body free to expand has strain
    // everywhere and stress nowhere, and reading the total strain would
    // report the whole of the expansion as stress -- a large number, of the
    // right order, in the right places.
    if (model->node_temperature.len != 0) {
        double temperature = 0.0;
        for (size_t a = 0; a < at->nodes.len; ++a) {
            temperature += n.items[a] * model->node_temperature.items[at->nodes.items[a]];
        }
        const double expansion = fem_material_curve_at(&model->materials.items[at->material].thermal_expansion,
                                                       temperature);
        const double thermal = expansion * (temperature - model->reference_temperature);
        for (int r = 0; r < 3; ++r) strain[r] -= thermal;
    }
    for (int r = 0; r < 6; ++r) {
        double sum = 0.0;
        for (int c = 0; c < 6; ++c) sum += d[r][c] * strain[c];
        out->s[r] = sum;
    }
    ok = true;
done:
    array_free(&corner);
    array_free(&n);
    array_free(&dn);
    array_free(&dn_xyz);
    array_free(&b);
    free(local);
    return ok;
}

// The "%f" std::to_string(double) gives.
static void append_double(Str *s, double v) { str_appendf(s, "%f", v); }

bool fem_solve_static(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                      const FemStaticOptions *options, FemStaticResult *out) {
    fem_static_result_free(out);
    FemSystem system;
    memset(&system, 0, sizeof system);
    NumDoubles reduced = {NULL, 0, 0};
    CadDoubles full = {NULL, 0, 0};
    FemSparsityPattern pattern = {0, {NULL, 0, 0}, {NULL, 0, 0}};
    bool *held = NULL;
    bool ok = false;
    const int node_count = fem_analysis_model_node_count(model);
    if (!fem_build_system(model, constraints, count, &options->assembly, &system, &out->error)) goto done;

    if (options->solver == FEM_SOLVER_DIRECT) {
        NumLdlt *factor = num_ldlt_new();
        // A Lagrange-multiplier system is indefinite and its multiplier
        // rows must be eliminated last, which a fill-reducing ordering
        // will not respect. The natural order is what the assembly built.
        const NumOrdering ordering = system.multipliers > 0 ? NUM_ORDERING_NATURAL : options->ordering;
        if (!num_ldlt_factorize(factor, &system.matrix, ordering, 1e-13)) {
            str_set(&out->error, num_ldlt_error(factor));
            num_ldlt_free(factor);
            goto done;
        }
        if (!num_ldlt_solve(factor, system.rhs.items, system.rhs.len, &reduced)) {
            str_set(&out->error, sv_from_cstr("the factorization would not solve"));
            num_ldlt_free(factor);
            goto done;
        }
        num_ldlt_free(factor);
        str_set(&out->solver_used, sv_from_cstr("direct LDL^T"));
    } else {
        NumIterativeOptions iterative = NUM_ITERATIVE_OPTIONS_INIT;
        iterative.preconditioner = NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID;
        iterative.multigrid = options->multigrid;
        iterative.multigrid.block_size = 3;
        CadDoubles modes[6] = {{NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}};
        NumVecView views[6];
        const bool rigid = options->rigid_body_near_null_space && system.multipliers == 0;
        if (rigid) {
            fem_rigid_body_modes(model, &system, modes);
            for (int i = 0; i < 6; ++i) views[i] = (NumVecView){modes[i].items, modes[i].len};
            iterative.multigrid.near_null_space = views;
            iterative.multigrid.near_null_count = 6;
        }
        iterative.tolerance = options->iterative_tolerance;
        iterative.max_iterations = options->iterative_max_iterations;
        NumIterativeResult result = {false, 0, 0.0, {NULL, 0, 0}};
        num_conjugate_gradient(&system.matrix, system.rhs.items, system.rhs.len, &reduced, &iterative, &result);
        for (int i = 0; i < 6; ++i) array_free(&modes[i]);
        out->iterations = result.iterations;
        str_set(&out->solver_used, sv_from_cstr("conjugate gradients with algebraic multigrid"));
        if (result.message.len != 0) strlist_push(&out->warnings, str_view(&result.message));
        if (!result.converged) {
            str_set(&out->error, sv_from_cstr("the iterative solver did not converge: relative residual "));
            append_double(&out->error, result.relative_residual);
            str_appendf(&out->error, " after %d iterations", result.iterations);
            num_iterative_result_free(&result);
            goto done;
        }
        num_iterative_result_free(&result);
    }

    fem_system_expand(&system, reduced.items, reduced.len, &full);
    array_resize(&out->displacement, model->nodes.len);
    for (int node = 0; node < node_count; ++node) {
        out->displacement.items[node] = cad_v3(full.items[node * 3 + 0], full.items[node * 3 + 1], full.items[node * 3 + 2]);
        const double magnitude = cad_v3_length(out->displacement.items[node]);
        if (magnitude <= out->max_displacement) continue;
        out->max_displacement = magnitude;
        out->max_displacement_node = node;
    }

    // Stress, recovered by Part J.1 rather than read off at the nodes.
    //
    // The difference is not cosmetic: the quadrature points are where a
    // displacement element's stress is superconvergent, so a fit through
    // them read out at the nodes beats evaluating at the nodes directly,
    // and `FemStaticOptions::recovery` keeps the naive way available to
    // measure that by. The unaveraged per-element values and the
    // disagreement between them come along with it, which is what a
    // result viewer needs to show its own accuracy and what Part J.5's
    // estimator is computed from.
    if (!fem_recover_stress(model, full.items, full.len, options->recovery, &out->stress, &out->error)) goto done;
    COPY_ARRAY(&out->nodal_stress, &out->stress.nodal);
    COPY_ARRAY(&out->element_stress, &out->stress.element_centre);
    for (int node = 0; node < node_count; ++node) {
        if (out->stress.contributions.items[node] == 0) continue;
        const double von_mises = fem_stress_von_mises(&out->nodal_stress.items[node]);
        if (von_mises <= out->max_von_mises) continue;
        out->max_von_mises = von_mises;
        out->max_von_mises_node = node;
    }

    // Reactions, and the equilibrium check they make possible.
    if (!fem_sparsity_pattern_build(&pattern, model, &out->error)) goto done;
    if (!fem_reactions(model, &pattern, full.items, full.len, &out->reaction, &out->error)) goto done;
    // MEASURED AGAINST HOW MUCH FORCE IS IN THE PROBLEM, NOT AGAINST HOW
    // MUCH IT SUMS TO. The sum of the applied forces is the obvious scale
    // and it is wrong for any self-equilibrated load: a body force that
    // pushes one way over half the model and the other way over the rest
    // sums to nothing, so dividing by it turns a residual at round-off
    // into a number in the hundreds. The manufactured solution in the
    // tests is exactly that case, and this reported a broken solve for
    // every mesh of a solve that was correct. The scale is the total
    // magnitude of the forces involved -- applied and reacted -- which is
    // what "how big are the numbers being cancelled" means.
    CadVec3 applied = cad_v3(0.0, 0.0, 0.0);
    double magnitude = 0.0;
    for (size_t i = 0; i < model->loads.len; ++i) {
        applied = cad_v3_add(applied, model->loads.items[i].force);
        magnitude += cad_v3_length(model->loads.items[i].force);
    }
    held = calloc(model->nodes.len + 1, sizeof *held);
    for (size_t i = 0; i < model->constraints.len; ++i) {
        const FemConstraint *constraint = &model->constraints.items[i];
        if (constraint->node < 0 || constraint->node >= node_count) continue;
        if (!constraint->fixed[0] && !constraint->fixed[1] && !constraint->fixed[2]) continue;
        held[constraint->node] = true;
    }
    CadVec3 total = cad_v3(0.0, 0.0, 0.0);
    for (int node = 0; node < node_count; ++node) {
        if (!held[node]) continue;
        total = cad_v3_add(total, out->reaction.items[node]);
        magnitude += cad_v3_length(out->reaction.items[node]);
    }
    out->equilibrium_residual = cad_v3_length(cad_v3_add(total, applied)) / dmax(magnitude, 1e-300);

    // Strain energy, as the work the loads did. For a linear problem this
    // equals twice the stored energy, and it is the scalar two solutions
    // of the same problem are most usefully compared on: it is a global
    // quantity, so a local meshing difference moves it far less than it
    // moves a peak stress.
    //
    // A load on a node the model does not have is skipped, as the
    // assembly skipped it (HEAD read past the displacements there).
    for (size_t i = 0; i < model->loads.len; ++i) {
        const FemNodalLoad *load = &model->loads.items[i];
        if (load->node < 0 || load->node >= node_count) continue;
        out->strain_energy += 0.5 * cad_v3_dot(load->force, out->displacement.items[load->node]);
    }
    out->ok = true;
    ok = true;
done:
    fem_system_free(&system);
    array_free(&reduced);
    array_free(&full);
    fem_sparsity_pattern_free(&pattern);
    free(held);
    return ok;
}
