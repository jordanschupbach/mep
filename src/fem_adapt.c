#include "fem_adapt.h"

#include "fem_elem.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static double dmax(double a, double b) { return (a < b) ? b : a; }
static double dmin(double a, double b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

// The compliance matrix, by Gauss-Jordan on the constitutive one.
//
// INVERTED RATHER THAN WRITTEN OUT, because the closed form for the
// compliance of an isotropic material is only the closed form for an
// isotropic material, and the study's materials may be orthotropic or
// temperature dependent. Six by six once per element is nothing next to
// the solve that produced the field.
static bool invert6(const double in[6][6], double out[6][6]) {
    double a[6][12];
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) {
            a[i][j] = in[i][j];
            a[i][6 + j] = i == j ? 1.0 : 0.0;
        }
    }
    for (int column = 0; column < 6; ++column) {
        int pivot = column;
        for (int row = column + 1; row < 6; ++row) {
            if (fabs(a[row][column]) > fabs(a[pivot][column])) pivot = row;
        }
        if (fabs(a[pivot][column]) < 1e-300) return false;
        if (pivot != column) {
            for (int j = 0; j < 12; ++j) {
                const double t = a[column][j];
                a[column][j] = a[pivot][j];
                a[pivot][j] = t;
            }
        }
        const double scale = 1.0 / a[column][column];
        for (int j = 0; j < 12; ++j) a[column][j] *= scale;
        for (int row = 0; row < 6; ++row) {
            if (row == column) continue;
            const double factor = a[row][column];
            if (factor == 0.0) continue;
            for (int j = 0; j < 12; ++j) a[row][j] -= factor * a[column][j];
        }
    }
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) out[i][j] = a[i][6 + j];
    }
    return true;
}

static double quadratic(const double matrix[6][6], const double v[6]) {
    double sum = 0.0;
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) sum += v[i] * matrix[i][j] * v[j];
    }
    return sum;
}

void fem_error_estimate_init(FemErrorEstimate *e) {
    memset(e, 0, sizeof *e);
    e->worst_element = -1;
}

void fem_error_estimate_free(FemErrorEstimate *e) {
    array_free(&e->element_error);
    array_free(&e->element_energy);
    array_free(&e->element_size);
    fem_error_estimate_init(e);
}

bool fem_estimate_error(const FemAnalysisModel *model, const double *displacement, size_t count,
                        const FemStressField *recovered, FemErrorEstimate *out, Str *error) {
    fem_error_estimate_free(out);
    const int node_count = fem_analysis_model_node_count(model);
    if (count != (size_t)(node_count * 3)) {
        str_set(error, sv_from_cstr("the displacement vector is not three per node"));
        return false;
    }
    if (recovered->nodal.len != model->nodes.len) {
        str_set(error, sv_from_cstr("the recovered field does not match the model"));
        return false;
    }
    array_resize(&out->element_error, model->elements.len);
    array_resize(&out->element_energy, model->elements.len);
    array_resize(&out->element_size, model->elements.len);

    FemQuadraturePoints rule = {NULL, 0, 0};
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles dn_xyz = {NULL, 0, 0};
    CadVec3s corner = {NULL, 0, 0};
    Str ignored = {NULL, 0, 0};
    double error_squared = 0.0;
    double energy_squared = 0.0;
    bool ok = false;

    const int element_count = fem_analysis_model_element_count(model);
    for (int e = 0; e < element_count; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        if (element->material < 0 || element->material >= (int)model->materials.len) {
            str_set(error, sv_from_cstr("the element names a material the model does not have"));
            goto done;
        }
        double constitutive[6][6];
        if (!fem_study_material_constitutive_matrix(&model->materials.items[element->material], model->temperature,
                                                    constitutive, error)) {
            goto done;
        }
        double compliance[6][6];
        if (!invert6((const double(*)[6])constitutive, compliance)) {
            str_set(error, sv_from_cstr("a material's constitutive matrix is singular"));
            goto done;
        }
        array_clear(&corner);
        for (size_t k = 0; k < element->nodes.len; ++k) array_push(&corner, model->nodes.items[element->nodes.items[k]]);
        for (size_t a = 0; a < corner.len; ++a) {
            for (size_t b = a + 1; b < corner.len; ++b) {
                out->element_size.items[e] =
                    dmax(out->element_size.items[e], cad_v3_length(cad_v3_sub(corner.items[b], corner.items[a])));
            }
        }
        // INTEGRATED TWO DEGREES ABOVE THE ELEMENT'S OWN RULE. The
        // integrand is a difference of two stress fields of different
        // polynomial order, so it is not what the element's own rule was
        // chosen to integrate exactly, and under-integrating an error
        // estimate makes it look better on exactly the elements where the
        // two fields disagree most.
        int degree = 0;
        for (degree = 4; degree >= 1; --degree) {
            str_clear(&ignored);
            if (fem_quadrature(element->shape, degree, &rule, &ignored)) break;
        }
        if (degree < 1) {
            str_set(error, sv_from_cstr("no quadrature rule for an element the error estimate was asked about"));
            goto done;
        }
        for (size_t q = 0; q < rule.len; ++q) {
            const FemQuadraturePoint *point = &rule.items[q];
            fem_shape_functions(element->shape, point->at, &n, &dn);
            const double determinant = fem_element_jacobian(element->shape, corner.items, dn.items, &dn_xyz);
            if (!(determinant > 0.0)) {
                str_set(error, sv_from_cstr("the element is turned inside out where the error was asked for"));
                goto done;
            }
            FemStressTensor element_stress;
            if (!fem_element_stress_at(model, e, point->at, displacement, &element_stress, error)) goto done;
            // The recovered field is the *continuous* one: its nodal
            // values interpolated with the element's own shape functions.
            double difference[6] = {0, 0, 0, 0, 0, 0};
            double smooth[6] = {0, 0, 0, 0, 0, 0};
            for (size_t a = 0; a < element->nodes.len; ++a) {
                const FemStressTensor *at = &recovered->nodal.items[element->nodes.items[a]];
                for (int i = 0; i < 6; ++i) smooth[i] += n.items[a] * at->s[i];
            }
            for (int i = 0; i < 6; ++i) difference[i] = smooth[i] - element_stress.s[i];
            const double weight = determinant * point->weight;
            out->element_error.items[e] += weight * quadratic((const double(*)[6])compliance, difference);
            out->element_energy.items[e] += weight * quadratic((const double(*)[6])compliance, smooth);
        }
        out->element_error.items[e] = sqrt(dmax(0.0, out->element_error.items[e]));
        out->element_energy.items[e] = sqrt(dmax(0.0, out->element_energy.items[e]));
        error_squared += out->element_error.items[e] * out->element_error.items[e];
        energy_squared += out->element_energy.items[e] * out->element_energy.items[e];
        if (out->worst_element < 0 || out->element_error.items[e] > out->element_error.items[out->worst_element]) {
            out->worst_element = e;
        }
    }
    out->global_error = sqrt(error_squared);
    out->global_energy = sqrt(energy_squared);
    const double total = sqrt(energy_squared + error_squared);
    out->relative_error = total > 0.0 ? out->global_error / total : 0.0;
    ok = true;
done:
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    array_free(&dn_xyz);
    array_free(&corner);
    str_free(&ignored);
    return ok;
}

void fem_refinement_plan_free(FemRefinementPlan *p) {
    array_free(&p->refinements);
    memset(p, 0, sizeof *p);
}

bool fem_plan_refinement(const FemAnalysisModel *model, const FemErrorEstimate *estimate,
                         const FemAdaptOptions *options, FemRefinementPlan *out, Str *error) {
    fem_refinement_plan_free(out);
    if (estimate->element_error.len != model->elements.len) {
        str_set(error, sv_from_cstr("the estimate does not match the model"));
        return false;
    }
    if (model->elements.len == 0) {
        str_set(error, sv_from_cstr("there is nothing to refine"));
        return false;
    }
    // THE ERROR IS SPREAD EVENLY OVER THE ELEMENTS, which is what an
    // optimal mesh looks like: a mesh where one element carries most of
    // the error is a mesh with the wrong elements somewhere, whether it
    // is too coarse there or too fine everywhere else. The permitted
    // error per element is therefore the target share of the total.
    const double total = sqrt(estimate->global_energy * estimate->global_energy +
                              estimate->global_error * estimate->global_error);
    const double count = (double)model->elements.len;
    out->target_element_error = options->target_relative_error * total / sqrt(count);
    if (!(out->target_element_error > 0.0)) {
        str_set(error, sv_from_cstr("the model has no strain energy in it to measure an error against"));
        return false;
    }
    const int element_count = fem_analysis_model_element_count(model);
    for (int e = 0; e < element_count; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        const double ratio = estimate->element_error.items[e] / out->target_element_error;
        if (!(ratio > 1.0)) continue;
        const int order = element->shape == FEM_SHAPE_TET10 || element->shape == FEM_SHAPE_HEX20 ||
                                  element->shape == FEM_SHAPE_WEDGE15 || element->shape == FEM_SHAPE_TRI6 ||
                                  element->shape == FEM_SHAPE_QUAD8
                              ? 2
                              : 1;
        const double factor = dmin(options->max_reduction, pow(ratio, 1.0 / (double)order));
        double size = estimate->element_size.items[e] / factor;
        if (options->min_size > 0.0) size = dmax(size, options->min_size);
        CadVec3 centre = cad_v3(0.0, 0.0, 0.0);
        for (size_t k = 0; k < element->nodes.len; ++k) {
            centre = cad_v3_add(centre, model->nodes.items[element->nodes.items[k]]);
        }
        centre = cad_v3_scale(centre, 1.0 / (double)element->nodes.len);
        FemRefinement refinement;
        refinement.centre = centre;
        // Half the element's own size: enough to cover the element that
        // asked for it and not so much that it refines its neighbours'
        // neighbours, which the growth limit will grade towards anyway.
        refinement.radius = estimate->element_size.items[e] * 0.5;
        refinement.size = size;
        array_push(&out->refinements, refinement);
        ++out->refined;
        out->smallest_requested = out->smallest_requested > 0.0 ? dmin(out->smallest_requested, size) : size;
    }
    return true;
}

void fem_adapt_report_free(FemAdaptReport *r) {
    str_free(&r->error);
    array_free(&r->cycles);
    str_free(&r->stop_reason);
    memset(r, 0, sizeof *r);
}

// "cycle <n>: <why>".
static void cycle_message(Str *out, int cycle, const Str *why) {
    str_clear(out);
    str_appendf(out, "cycle %d: ", cycle);
    str_append(out, str_view(why));
}

bool fem_adaptive_solve(const CadModel *model, const CadEntityId *bodies, size_t body_count, const FemStudy *study,
                        const FemAdaptOptions *options, FemAnalysisModel *out_model, FemStaticResult *out_result,
                        FemAdaptReport *report) {
    fem_adapt_report_free(report);
    FemVolumeMeshOptions mesh_options = options->mesh;
    mesh_options.surface.sizing.refinements = (FemRefinements){NULL, 0, 0};
    fem_sizing_options_copy(&mesh_options.surface.sizing, &options->mesh.surface.sizing);
    const FemBindOptions bind_options = FEM_BIND_OPTIONS_INIT;
    bool ok = false;
    const int cycles = imax(1, options->cycles);
    for (int cycle = 0; cycle < cycles; ++cycle) {
        FemVolumeMesh mesh;
        memset(&mesh, 0, sizeof mesh);
        FemMeshReport mesh_report;
        fem_mesh_report_init(&mesh_report);
        FemAnalysisModel analysis;
        fem_analysis_model_init(&analysis);
        FemBindReport bind;
        fem_bind_report_init(&bind);
        FemStaticResult result;
        fem_static_result_init(&result);
        FemErrorEstimate estimate;
        fem_error_estimate_init(&estimate);
        FemRefinementPlan plan;
        memset(&plan, 0, sizeof plan);
        double *flat = NULL;
        // 0 carry on, 1 stop the loop, 2 fail.
        int stop = 0;
        bool met = false;
        if (!fem_mesh_body(model, bodies, body_count, &mesh_options, &mesh, &mesh_report)) {
            if (report->cycles.len == 0) {
                cycle_message(&report->error, cycle, &mesh_report.error);
                stop = 2;
            } else {
                // A later cycle failing is not the same kind of event as
                // the first one failing. The first means the problem
                // cannot be meshed at all; a later one means the
                // refinement asked for something this mesher cannot grade
                // to, and there is a perfectly good answer from the cycle
                // before it.
                report->stopped_early = true;
                cycle_message(&report->stop_reason, cycle, &mesh_report.error);
                stop = 1;
            }
            goto cycle_done;
        }
        if (!fem_bind_study(model, &mesh, study, &bind_options, &analysis, &bind)) {
            if (report->cycles.len == 0) {
                cycle_message(&report->error, cycle, &bind.error);
                stop = 2;
            } else {
                report->stopped_early = true;
                cycle_message(&report->stop_reason, cycle, &bind.error);
                stop = 1;
            }
            goto cycle_done;
        }
        if (!fem_solve_static(&analysis, NULL, 0, &options->solve, &result)) {
            if (report->cycles.len == 0) {
                cycle_message(&report->error, cycle, &result.error);
                stop = 2;
            } else {
                report->stopped_early = true;
                cycle_message(&report->stop_reason, cycle, &result.error);
                stop = 1;
            }
            goto cycle_done;
        }
        {
            const int node_count = fem_analysis_model_node_count(&analysis);
            flat = calloc((size_t)(node_count * 3) + 1, sizeof *flat);
            for (int node = 0; node < node_count; ++node) {
                flat[node * 3 + 0] = result.displacement.items[node].x;
                flat[node * 3 + 1] = result.displacement.items[node].y;
                flat[node * 3 + 2] = result.displacement.items[node].z;
            }
            if (!fem_estimate_error(&analysis, flat, (size_t)(node_count * 3), &result.stress, &estimate,
                                    &report->error)) {
                stop = 2;
                goto cycle_done;
            }
        }
        {
            FemAdaptCycle record;
            memset(&record, 0, sizeof record);
            record.elements = fem_analysis_model_element_count(&analysis);
            record.nodes = fem_analysis_model_node_count(&analysis);
            record.relative_error = estimate.relative_error;
            record.global_error = estimate.global_error;
            record.strain_energy = result.strain_energy;
            record.max_von_mises = result.max_von_mises;
            if (estimate.element_size.len != 0) {
                // The first smallest, as std::min_element finds it.
                double smallest = estimate.element_size.items[0];
                for (size_t i = 1; i < estimate.element_size.len; ++i) {
                    if (estimate.element_size.items[i] < smallest) smallest = estimate.element_size.items[i];
                }
                record.smallest_element = smallest;
            }
            met = estimate.relative_error <= options->target_relative_error;
            const bool last = cycle + 1 >= cycles;
            if (!met && !last) {
                // (The model and result become the outputs whether or not
                // the plan works, as HEAD assigned them first.)
                if (!fem_plan_refinement(&analysis, &estimate, options, &plan, &report->error)) stop = 2;
                if (stop == 0) {
                    record.refined = plan.refined;
                    // ADDED TO THE ORIGINAL OPTIONS, NOT TO THE LAST
                    // CYCLE'S. The refinements are absolute sizes at
                    // absolute places, so accumulating them across cycles
                    // would leave an earlier cycle's coarser request
                    // sitting on top of a later cycle's finer one -- and
                    // since a sizing field takes the smaller of what it is
                    // told, the stale ones are harmless but the list grows
                    // without bound. Rebuilding from the original each
                    // time keeps a cycle's mesh a function of that cycle's
                    // estimate.
                    FemRefinements *refinements = &mesh_options.surface.sizing.refinements;
                    array_clear(refinements);
                    for (size_t i = 0; i < options->mesh.surface.sizing.refinements.len; ++i) {
                        array_push(refinements, options->mesh.surface.sizing.refinements.items[i]);
                    }
                    for (size_t i = 0; i < plan.refinements.len; ++i) array_push(refinements, plan.refinements.items[i]);
                }
            }
            // The cycle's model and result are the outputs now: moved, not
            // copied, since nothing below reads them.
            fem_analysis_model_free(out_model);
            *out_model = analysis;
            fem_analysis_model_init(&analysis);
            fem_static_result_free(out_result);
            *out_result = result;
            fem_static_result_init(&result);
            if (stop == 0) {
                array_push(&report->cycles, record);
                if (met) {
                    report->reached_target = options->stop_at_target;
                    if (options->stop_at_target) stop = 1;
                }
            }
        }
    cycle_done:
        fem_volume_mesh_free(&mesh);
        fem_mesh_report_free(&mesh_report);
        fem_analysis_model_free(&analysis);
        fem_bind_report_free(&bind);
        fem_static_result_free(&result);
        fem_error_estimate_free(&estimate);
        fem_refinement_plan_free(&plan);
        free(flat);
        if (stop == 2) goto finish;
        if (stop == 1) break;
    }
    report->ok = true;
    ok = true;
finish:
    fem_volume_mesh_options_free(&mesh_options);
    return ok;
}
