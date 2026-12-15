// Parts J.3 and J.4: animation, probes, path plots, time histories and
// the tables they leave in.

#include "fem_animate.h"
#include "fem_probe.h"

#include "fem_thermal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    ++checks;
    if (ok) return;
    fflush(stdout);
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

#define CHECK(x) check((x), #x, __LINE__)

static size_t idx(int i) { return (size_t)i; }
static bool near(double a, double b, double tolerance) { return fabs(a - b) <= tolerance; }
// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

typedef ARRAY(CadDoubles) DoubleRows;

static void push_double_row(DoubleRows *rows, const double *values, size_t count) {
    CadDoubles row = {NULL, 0, 0};
    for (size_t i = 0; i < count; ++i) array_push(&row, values[i]);
    array_push(rows, row);
}

static void free_double_rows(DoubleRows *rows) {
    for (size_t i = 0; i < rows->len; ++i) array_free(&rows->items[i]);
    array_free(rows);
}

static void push_element(FemBoundElements *elements, FemElementShape shape, const int *nodes, int count) {
    FemBoundElement element = {shape, {NULL, 0, 0}, 0};
    for (int n = 0; n < count; ++n) array_push(&element.nodes, nodes[n]);
    array_push(elements, element);
}

static void bar(int nx, int ny, int nz, CadVec3 size, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(210e9, &material.youngs_modulus);
    fem_material_curve_constant(0.3, &material.poissons_ratio);
    material.density = 7850.0;
    array_push(&model->materials, material);
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model->nodes, cad_v3(size.x * i / nx, size.y * j / ny, size.z * k / nz));
            }
        }
    }
#define AT(i, j, k) (((k) * (ny + 1) + (j)) * (nx + 1) + (i))
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                const int nodes[8] = {AT(i, j, k),         AT(i + 1, j, k),
                                      AT(i + 1, j + 1, k), AT(i, j + 1, k),
                                      AT(i, j, k + 1),     AT(i + 1, j, k + 1),
                                      AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                push_element(&model->elements, FEM_SHAPE_HEX8, nodes, 8);
            }
        }
    }
#undef AT
}

// --- J.3: animation --------------------------------------------------------

static void test_mode_animation(void) {
    printf("mode shape animation:\n");
    FemAnalysisModel model;
    bar(8, 2, 2, cad_v3(0.4, 0.05, 0.05), &model);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        if (!near(model.nodes.items[idx(node)].x, 0.0, 1e-12)) continue;
        const FemConstraint constraint = {node, {true, true, true}, {0.0, 0.0, 0.0}};
        array_push(&model.constraints, constraint);
    }
    FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
    options.modes = 3;
    FemModalResult modes;
    fem_modal_result_init(&modes);
    CHECK(fem_solve_modal(&model, NULL, 0, &options, &modes));
    if (!modes.ok) {
        printf("  %s\n", str_cstr(&modes.error));
        fem_modal_result_free(&modes);
        fem_analysis_model_free(&model);
        return;
    }
    printf("  a cantilever's first three frequencies: %.2f, %.2f, %.2f Hz\n", modes.frequency.items[0],
           modes.frequency.items[1], modes.frequency.items[2]);

    FemAnimationOptions animation = FEM_ANIMATION_OPTIONS_INIT;
    animation.frames = 24;
    animation.amplitude_fraction = 0.08;
    FemAnimation out;
    fem_animation_init(&out);
    Str error = STR_INIT;
    CHECK(fem_animate_mode(&model, &modes, 0, &animation, &out, &error));
    CHECK(out.frames == 24);
    CHECK((int)out.displacement.len == 24);

    // THE PERIOD IS THE MODE'S OWN, so two modes animated side by side
    // move at their true relative speeds -- which is most of what a
    // modal animation is for and is lost the moment every mode is given
    // the same one-second loop.
    printf("  frame times span %.6f s against the mode's period %.6f s\n", array_last(&out.time), out.period);
    CHECK(near(out.period, 1.0 / modes.frequency.items[0], 1e-12));

    // Peak displacement is the requested fraction of the diagonal. A mode
    // shape is an eigenvector with no magnitude of its own -- mass
    // normalised, its amplitude is in units of one over root mass -- so
    // this is the only scale it can have.
    const double diagonal = cad_v3_length(cad_v3(0.4, 0.05, 0.05));
    double peak = 0.0;
    for (size_t f = 0; f < out.displacement.len; ++f) {
        const CadVec3s *frame = &out.displacement.items[f];
        for (size_t i = 0; i < frame->len; ++i) peak = max_of(peak, cad_v3_length(frame->items[i]));
    }
    printf("  peak movement %.6f of the diagonal (asked for %.2f)\n", peak / diagonal, animation.amplitude_fraction);
    CHECK(near(peak / diagonal, animation.amplitude_fraction, 1e-12));

    // Frame k is cos(2 pi k / N) times the shape, exactly: a mode
    // animation is a cosine and nothing else, and the extremes half a
    // cycle apart are exact negatives of each other.
    const CadVec3s *shape = &modes.shape.items[0];
    double worst = 0.0;
    for (int frame = 0; frame < 24; ++frame) {
        const double expected = cos(2.0 * CAD_PI * (double)frame / 24.0) * out.amplitude_scale;
        for (size_t i = 0; i < shape->len; ++i) {
            worst = max_of(worst, cad_v3_length(cad_v3_sub(out.displacement.items[idx(frame)].items[i],
                                                           cad_v3_scale(shape->items[i], expected))));
        }
    }
    printf("  every frame is cos(2 pi k / N) times the shape, to %.2e of a peak %.2e\n", worst, peak);
    CHECK(worst < peak * 1e-14);
    for (size_t i = 0; i < shape->len; ++i) {
        CHECK(cad_v3_length(cad_v3_add(out.displacement.items[0].items[i], out.displacement.items[12].items[i])) <
              peak * 1e-14);
    }

    // THE LOOP CLOSES: the last frame is one step short of the first
    // rather than a copy of it, so playing the frames round on a loop
    // does not stutter. Checked by continuing the cosine one frame past
    // the end and finding the first frame there.
    const double next = cos(2.0 * CAD_PI * 24.0 / 24.0) * out.amplitude_scale;
    for (size_t i = 0; i < shape->len; ++i) {
        CHECK(cad_v3_length(cad_v3_sub(out.displacement.items[0].items[i], cad_v3_scale(shape->items[i], next))) <
              peak * 1e-14);
    }
    printf("  the 24th frame continues into the 0th exactly, so the loop is seamless\n");

    FemAnimation ignored;
    fem_animation_init(&ignored);
    CHECK(!fem_animate_mode(&model, &modes, 99, &animation, &ignored, &error));
    FemAnimationOptions none = animation;
    none.frames = 0;
    fem_animation_free(&ignored);
    fem_animation_init(&ignored);
    CHECK(!fem_animate_mode(&model, &modes, 0, &none, &ignored, &error));
    fem_animation_free(&ignored);
    fem_animation_free(&out);
    str_free(&error);
    fem_modal_result_free(&modes);
    fem_analysis_model_free(&model);
}

static bool resample(const CadDoubles *times, const DoubleRows *states, const CadDoubles *at, FemHistoryRows *out,
                     Str *error) {
    fem_history_rows_free(out);
    return fem_resample_history(times->items, times->len, states->items, states->len, at->items, at->len, out, error);
}

static double decay(double t) { return exp(-3.0 * t); }

static void test_history_resampling(void) {
    printf("resampling a recorded history onto a frame rate:\n");
    // AN EXPONENTIAL DECAY, whose value at any time is known, sampled
    // coarsely and then resampled finely. The error is the linear
    // interpolation's and must fall as the square of the sample spacing:
    // a routine that snapped to the nearest recorded frame instead --
    // which is the obvious implementation and produces an animation that
    // holds still and jumps -- converges at first order and is caught by
    // the rate rather than by the values.
    double error_at[3] = {0, 0, 0};
    const int counts[3] = {9, 17, 33};
    for (int c = 0; c < 3; ++c) {
        CadDoubles times = {NULL, 0, 0};
        DoubleRows states = ARRAY_INIT;
        for (int i = 0; i < counts[c]; ++i) {
            const double t = (double)i / (counts[c] - 1);
            array_push(&times, t);
            const double state[2] = {decay(t), 2.0 * decay(t)};
            push_double_row(&states, state, 2);
        }
        CadDoubles frames = {NULL, 0, 0};
        fem_frame_times(0.0, 1.0, 101, &frames);
        FemHistoryRows out = {NULL, 0, 0};
        Str error = STR_INIT;
        CHECK(resample(&times, &states, &frames, &out, &error));
        CHECK(out.len == frames.len);
        double worst = 0.0;
        for (size_t f = 0; f < frames.len; ++f) {
            worst = max_of(worst, fabs(out.items[f].items[0] - decay(frames.items[f])));
            // The second column is twice the first at every recorded
            // time, and must stay so at every resampled one: a
            // resampling that mixed columns up would still converge.
            CHECK(near(out.items[f].items[1], 2.0 * out.items[f].items[0], 1e-15));
        }
        error_at[c] = worst;
        printf("  %2d samples -> 101 frames: worst error %.4e\n", counts[c], worst);
        str_free(&error);
        fem_history_rows_free(&out);
        array_free(&frames);
        free_double_rows(&states);
        array_free(&times);
    }
    const double rate = 0.5 * (log2(error_at[0] / error_at[1]) + log2(error_at[1] / error_at[2]));
    printf("  the interpolation error falls at rate %.3f\n", rate);
    CHECK(rate > 1.8 && rate < 2.2);

    // At a recorded time the answer is the recorded value, exactly.
    const double times[3] = {0.0, 1.0, 3.0};
    const double values[3] = {10.0, 20.0, 60.0};
    CHECK(fem_sample_at(times, 3, values, 3, 0.0) == 10.0);
    CHECK(fem_sample_at(times, 3, values, 3, 1.0) == 20.0);
    CHECK(fem_sample_at(times, 3, values, 3, 3.0) == 60.0);
    CHECK(near(fem_sample_at(times, 3, values, 3, 2.0), 40.0, 1e-15));
    // Clamped rather than extrapolated: answering for a time before the
    // history starts by running a line backwards invents a number that
    // looks like data.
    CHECK(fem_sample_at(times, 3, values, 3, -5.0) == 10.0);
    CHECK(fem_sample_at(times, 3, values, 3, 99.0) == 60.0);

    FemHistoryRows ignored = {NULL, 0, 0};
    Str error = STR_INIT;
    CadDoubles half = {NULL, 0, 0};
    array_push(&half, 0.5);
    CadDoubles t01 = {NULL, 0, 0};
    array_push(&t01, 0.0);
    array_push(&t01, 1.0);
    CadDoubles t10 = {NULL, 0, 0};
    array_push(&t10, 1.0);
    array_push(&t10, 0.0);
    const double one = 1.0;
    const double two = 2.0;
    DoubleRows one_state = ARRAY_INIT;
    push_double_row(&one_state, &one, 1);
    DoubleRows two_states = ARRAY_INIT;
    push_double_row(&two_states, &one, 1);
    push_double_row(&two_states, &two, 1);
    const CadDoubles no_times = {NULL, 0, 0};
    const DoubleRows no_states = ARRAY_INIT;
    CHECK(!resample(&t01, &one_state, &half, &ignored, &error));
    CHECK(!resample(&t10, &two_states, &half, &ignored, &error));
    CHECK(!resample(&no_times, &no_states, &half, &ignored, &error));
    fem_history_rows_free(&ignored);
    free_double_rows(&one_state);
    free_double_rows(&two_states);
    array_free(&t10);
    array_free(&t01);
    array_free(&half);
    str_free(&error);
}

static void test_transient_records_its_history(void) {
    printf("a transient recorded at asked-for times rather than at its own steps:\n");
    // A BAR COOLING FROM A UNIFORM TEMPERATURE with both ends held: the
    // adaptive integrator takes short steps at the start and long ones
    // later, so a history recorded at *its* steps is unevenly spaced and
    // changes shape with the tolerance. Asking for fixed times is the
    // point, and the test is that the recorded fields are the ones the
    // solve actually passed through.
    FemAnalysisModel model;
    bar(20, 1, 1, cad_v3(0.5, 0.02, 0.02), &model);
    FemThermalModel thermal;
    fem_thermal_model_init(&thermal);
    for (size_t i = 0; i < model.nodes.len; ++i) array_push(&thermal.nodes, model.nodes.items[i]);
    for (size_t e = 0; e < model.elements.len; ++e) {
        push_element(&thermal.elements, model.elements.items[e].shape, model.elements.items[e].nodes.items,
                     (int)model.elements.items[e].nodes.len);
        array_last(&thermal.elements).material = model.elements.items[e].material;
    }
    FemThermalMaterial heat;
    fem_thermal_material_init(&heat);
    heat.density = 7850.0;
    fem_material_curve_constant(460.0, &heat.specific_heat);
    fem_material_curve_constant(50.0, &heat.conductivity);
    array_push(&thermal.materials, heat);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        const double x = model.nodes.items[idx(node)].x;
        if (near(x, 0.0, 1e-12) || near(x, 0.5, 1e-12)) {
            const FemFixedTemperature fixed = {node, 0.0};
            array_push(&thermal.fixed, fixed);
        }
    }
    CadDoubles initial = {NULL, 0, 0};
    for (size_t i = 0; i < model.nodes.len; ++i) array_push(&initial, 100.0);
    FemTransientOptions options = FEM_TRANSIENT_OPTIONS_INIT;
    options.theta = 0.5;
    // FOUR THOUSAND SECONDS, BECAUSE STEEL IS SLOW. The diffusivity is
    // k over rho c, 1.39e-05 m^2/s, so a half-metre bar has a
    // fundamental time constant of L^2/(pi^2 alpha) = 1830 s. I first
    // wrote forty and the centre of the bar was still at its initial
    // hundred degrees at the end -- correct physics, and a test measuring
    // nothing.
    options.end_time = 4000.0;
    options.step = 20.0;
    options.adaptive = true;
    fem_frame_times(0.0, 4000.0, 21, &options.sample_times);
    FemTransientResult result;
    fem_transient_result_init(&result);
    CHECK(fem_solve_transient_heat(&thermal, initial.items, initial.len, &options, &result));
    if (!result.ok) {
        printf("  %s\n", str_cstr(&result.error));
    } else {
        printf("  %d steps between %.4f and %.4f s, %d samples asked for and %d recorded\n", result.steps,
               result.smallest_step, result.largest_step, (int)options.sample_times.len, (int)result.samples.len);
        CHECK(result.samples.len == options.sample_times.len);
        // The frame rate is finer than the steps in places and coarser in
        // others, which is the situation this exists for.
        CHECK(result.largest_step > 200.0);

        // The first sample is the initial condition and the last is the
        // solution the solve returned -- the two the history shares with the
        // rest of the result, and the two that would show a recorder that was
        // off by one step.
        const CadDoubles *first = &result.samples.items[0];
        const CadDoubles *last = &array_last(&result.samples);
        double worst_first = 0.0;
        double worst_last = 0.0;
        double worst_held = 0.0;
        for (size_t i = 0; i < model.nodes.len; ++i) {
            const double x = model.nodes.items[i].x;
            const bool held = near(x, 0.0, 1e-12) || near(x, 0.5, 1e-12);
            // AT THE FREE NODES ONLY. A prescribed temperature is imposed at
            // the first step rather than blended in -- a body at one
            // temperature with a face suddenly held at another is the
            // commonest transient there is, and that disagreement is the
            // problem rather than an inconsistency to smooth away -- so the
            // held nodes are *not* at the initial value in the first sample,
            // and asserting that they are tests the wrong thing. What they
            // must be is the prescribed value, which is the sharper check.
            if (held) {
                worst_held = max_of(worst_held, fabs(first->items[i]));
            } else {
                worst_first = max_of(worst_first, fabs(first->items[i] - initial.items[i]));
            }
            worst_last = max_of(worst_last, fabs(last->items[i] - result.temperature.items[i]));
        }
        printf("  first sample: free nodes at the initial 100 K to %.2e, held nodes at 0 K"
               " to %.2e\n",
               worst_first, worst_held);
        printf("  last sample is the returned answer to %.2e\n", worst_last);
        CHECK(worst_first < 1e-12);
        CHECK(worst_held < 1e-12);
        CHECK(worst_last < 1e-12);

        // AND IT COOLS MONOTONICALLY, which the closed form says and which a
        // recorder that interpolated across the wrong pair of states would
        // break. The centre of a bar held at zero at both ends decays towards
        // zero without ever turning back.
        // BY POSITION, NOT BY INDEX. Half way through the node array of a
        // bar meshed 20 by 1 by 1 is node 42, which is on the *end* face and
        // is one of the two held at zero -- so the history there is zero
        // throughout and every check of it passes for the wrong reason.
        int centre = 0;
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            if (near(model.nodes.items[idx(node)].x, 0.25, 1e-9)) centre = node;
        }
        double previous = first->items[idx(centre)];
        bool monotone = true;
        for (size_t f = 1; f < result.samples.len; ++f) {
            const double now = result.samples.items[f].items[idx(centre)];
            if (now > previous + 1e-9) monotone = false;
            previous = now;
        }
        printf("  the centre goes %.3f -> %.3f K, monotonically: %s\n", first->items[idx(centre)],
               last->items[idx(centre)], monotone ? "yes" : "no");
        CHECK(monotone);
        CHECK(last->items[idx(centre)] < first->items[idx(centre)] * 0.5);
    }
    fem_transient_result_free(&result);
    array_free(&options.sample_times);
    array_free(&initial);
    fem_thermal_model_free(&thermal);
    fem_analysis_model_free(&model);
}

// --- J.4: probes -----------------------------------------------------------

static double probe_field(CadVec3 p) { return 3.0 + 2.0 * p.x - 1.5 * p.y + 0.75 * p.z; }

static bool probe_points(const FemAnalysisModel *model, const CadDoubles *field, const CadVec3 *at, size_t count,
                         FemProbes *out, Str *error) {
    array_free(out);
    return fem_probe_points(model, field->items, field->len, at, count, out, error);
}

static void test_probes(void) {
    printf("point probes:\n");
    FemAnalysisModel model;
    bar(4, 2, 2, cad_v3(1.0, 1.0, 1.0), &model);
    // A GENERAL LINEAR FIELD. Every element in the library reproduces a
    // linear field exactly, so a probe anywhere inside must return the
    // exact value -- not nearly. That is the strongest statement
    // available about an interpolation and it holds at arbitrary points
    // rather than only at nodes, which is what distinguishes a probe from
    // a lookup.
    CadDoubles field = {NULL, 0, 0};
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        array_push(&field, probe_field(model.nodes.items[idx(node)]));
    }
    const CadVec3 at[6] = {{0.0, 0.0, 0.0},    {1.0, 1.0, 1.0},   {0.5, 0.5, 0.5},
                           {0.137, 0.911, 0.42}, {0.25, 0.0, 0.625}, {0.999, 0.001, 0.5}};
    FemProbes probes = {NULL, 0, 0};
    Str error = STR_INIT;
    CHECK(probe_points(&model, &field, at, 6, &probes, &error));
    double worst = 0.0;
    for (size_t i = 0; i < probes.len; ++i) {
        const FemProbe *probe = &probes.items[i];
        worst = max_of(worst, fabs(probe->value - probe_field(probe->at)));
        CHECK(probe->inside);
    }
    printf("  %d points, including corners and interior: worst error %.2e\n", (int)probes.len, worst);
    CHECK(worst < 1e-13);

    // A point outside says so, and reports how far -- which is the
    // difference between a point a hair beyond a faceted boundary and a
    // point somewhere else entirely, and only the caller can judge which
    // it has.
    FemProbes outside = {NULL, 0, 0};
    const CadVec3 far_point = {3.0, 0.5, 0.5};
    CHECK(probe_points(&model, &field, &far_point, 1, &outside, &error));
    printf("  a point two units clear of the model: inside %s, distance %.6f\n", outside.items[0].inside ? "yes" : "no",
           outside.items[0].distance);
    CHECK(!outside.items[0].inside);
    CHECK(outside.items[0].distance > 1.5);

    CadDoubles short_field = {NULL, 0, 0};
    array_resize(&short_field, 3);
    CHECK(!probe_points(&model, &short_field, at, 6, &probes, &error));
    array_free(&short_field);
    array_free(&outside);
    array_free(&probes);
    str_free(&error);
    array_free(&field);
    fem_analysis_model_free(&model);
}

static double path_field(CadVec3 p) { return 10.0 * p.x + p.y; }

static bool probe_path(const FemAnalysisModel *model, const CadDoubles *field, const CadVec3 *through, size_t count,
                       int samples, FemPathSamples *out, Str *error) {
    array_free(out);
    return fem_probe_path(model, field->items, field->len, through, count, samples, out, error);
}

static void test_path_plot(void) {
    printf("path plots:\n");
    FemAnalysisModel model;
    bar(6, 2, 2, cad_v3(1.0, 1.0, 1.0), &model);
    CadDoubles field = {NULL, 0, 0};
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        array_push(&field, path_field(model.nodes.items[idx(node)]));
    }
    // A polyline whose two segments differ in length by three to one:
    // sampling per segment rather than by arc length would put three
    // quarters of the points on a quarter of the path, and the plot would
    // show a feature moving as the path was redrawn.
    const CadVec3 through[3] = {{0.0, 0.5, 0.5}, {0.25, 0.5, 0.5}, {1.0, 0.5, 0.5}};
    FemPathSamples path = {NULL, 0, 0};
    Str error = STR_INIT;
    CHECK(probe_path(&model, &field, through, 3, 41, &path, &error));
    CHECK(path.len == 41);
    CHECK(near(path.items[0].distance, 0.0, 1e-15));
    CHECK(near(array_last(&path).distance, 1.0, 1e-15));
    double worst_spacing = 0.0;
    double worst_value = 0.0;
    for (size_t i = 0; i < path.len; ++i) {
        if (i > 0) {
            worst_spacing = max_of(worst_spacing, fabs(path.items[i].distance - path.items[i - 1].distance - 0.025));
        }
        worst_value = max_of(worst_value, fabs(path.items[i].value - path_field(path.items[i].at)));
        CHECK(path.items[i].inside);
    }
    printf("  41 samples over a 1.0 m path in two unequal segments:\n");
    printf("    spacing even to %.2e, values exact to %.2e\n", worst_spacing, worst_value);
    CHECK(worst_spacing < 1e-15);
    CHECK(worst_value < 1e-13);

    FemTable table = {STRLIST_INIT, {NULL, 0, 0}};
    fem_path_table(path.items, path.len, SV_LIT("von Mises"), &table);
    CHECK(table.columns.len == 5);
    CHECK(table.rows.len == 41);
    fem_table_free(&table);

    FemPathSamples ignored = {NULL, 0, 0};
    const CadVec3 origin = {0.0, 0.0, 0.0};
    CHECK(!probe_path(&model, &field, &origin, 1, 10, &ignored, &error));
    CHECK(!probe_path(&model, &field, through, 3, 1, &ignored, &error));
    const CadVec3 same[2] = {{0.5, 0.5, 0.5}, {0.5, 0.5, 0.5}};
    CHECK(!probe_path(&model, &field, same, 2, 10, &ignored, &error));
    array_free(&ignored);
    array_free(&path);
    str_free(&error);
    array_free(&field);
    fem_analysis_model_free(&model);
}

static bool probe_history(const FemAnalysisModel *model, const CadDoubles *times, const DoubleRows *states,
                          const CadVec3 *at, size_t count, FemTimeHistory *out, Str *error) {
    fem_time_history_free(out);
    return fem_probe_time_history(model, times->items, times->len, states->items, states->len, at, count, out, error);
}

static void test_time_history(void) {
    printf("time histories at fixed points:\n");
    FemAnalysisModel model;
    bar(4, 1, 1, cad_v3(1.0, 0.2, 0.2), &model);
    CadDoubles times = {NULL, 0, 0};
    DoubleRows states = ARRAY_INIT;
    for (int frame = 0; frame < 11; ++frame) {
        const double t = 0.1 * frame;
        array_push(&times, t);
        CadDoubles state = {NULL, 0, 0};
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            array_push(&state, model.nodes.items[idx(node)].x * exp(-t));
        }
        array_push(&states, state);
    }
    const CadVec3 at[2] = {{0.25, 0.1, 0.1}, {0.75, 0.1, 0.1}};
    FemTimeHistory history;
    memset(&history, 0, sizeof history);
    Str error = STR_INIT;
    CHECK(probe_history(&model, &times, &states, at, 2, &history, &error));
    CHECK(history.time.len == 11);
    CHECK(history.value.len == 11);
    CHECK(history.value.items[0].len == 2);
    double worst = 0.0;
    for (size_t frame = 0; frame < times.len; ++frame) {
        for (size_t p = 0; p < 2; ++p) {
            const double want = at[p].x * exp(-times.items[frame]);
            worst = max_of(worst, fabs(history.value.items[frame].items[p] - want));
        }
    }
    printf("  2 points over 11 frames: worst error %.2e against the closed form\n", worst);
    CHECK(worst < 1e-14);
    CHECK(history.inside.items[0] && history.inside.items[1]);

    FemTable table = {STRLIST_INIT, {NULL, 0, 0}};
    fem_history_table(&history, SV_LIT("temperature"), &table);
    CHECK(table.columns.len == 3);
    CHECK(table.rows.len == 11);
    printf("  exported columns: %s | %s | %s\n", str_cstr(&table.columns.items[0]), str_cstr(&table.columns.items[1]),
           str_cstr(&table.columns.items[2]));
    fem_table_free(&table);

    const DoubleRows no_states = ARRAY_INIT;
    const CadDoubles no_times = {NULL, 0, 0};
    CHECK(!probe_history(&model, &times, &no_states, at, 2, &history, &error));
    CHECK(!probe_history(&model, &no_times, &no_states, at, 2, &history, &error));
    fem_time_history_free(&history);
    str_free(&error);
    free_double_rows(&states);
    array_free(&times);
    fem_analysis_model_free(&model);
}

// --- Export ----------------------------------------------------------------

static void test_export(void) {
    printf("the tables a result leaves in:\n");
    FemTable table = {STRLIST_INIT, {NULL, 0, 0}};
    strlist_push_cstr(&table.columns, "distance");
    strlist_push_cstr(&table.columns, "von Mises at (1, 2, 3)");
    const double rows[3][2] = {{0.0, 1.0 / 3.0}, {0.5, 1e-18}, {1.0, -2.5e8}};
    for (int r = 0; r < 3; ++r) {
        CadDoubles row = {NULL, 0, 0};
        array_push(&row, rows[r][0]);
        array_push(&row, rows[r][1]);
        array_push(&table.rows, row);
    }

    Str csv_text = STR_INIT;
    fem_table_to_csv(&table, &csv_text);
    const StrView csv = str_view(&csv_text);
    // A COLUMN NAME WITH A COMMA IN IT is not a hypothetical: every
    // history column is named after a point, and a point has three. Left
    // unquoted, "von Mises at (1, 2, 3)" becomes three columns and the
    // file still parses -- into a table with the wrong shape.
    CHECK(sv_find(csv, SV_LIT("\"von Mises at (1, 2, 3)\""), 0) != SV_NPOS);
    size_t lines = 0;
    for (size_t i = 0; i < csv.len; ++i) {
        if (csv.ptr[i] == '\n') ++lines;
    }
    CHECK(lines == 4);

    // SEVENTEEN SIGNIFICANT DIGITS, so the numbers come back exactly.
    // Exported at six, a third would return as 0.333333 and a comparison
    // against another run would be measuring the formatting.
    CadDoubles parsed = {NULL, 0, 0};
    size_t start = sv_find_char(csv, '\n', 0) + 1;
    Str piece = STR_INIT;
    while (start < csv.len) {
        const size_t stop = sv_find_char(csv, '\n', start);
        const StrView row = sv_sub(csv, start, stop == SV_NPOS ? SV_NPOS : stop - start);
        size_t comma = 0;
        while (true) {
            const size_t next = sv_find_char(row, ',', comma);
            str_set(&piece, sv_sub(row, comma, next == SV_NPOS ? SV_NPOS : next - comma));
            array_push(&parsed, strtod(str_cstr(&piece), NULL));
            if (next == SV_NPOS) break;
            comma = next + 1;
        }
        start = stop == SV_NPOS ? csv.len : stop + 1;
    }
    str_free(&piece);
    CHECK(parsed.len == 6);
    double worst = 0.0;
    for (size_t r = 0; r < table.rows.len; ++r) {
        for (size_t c = 0; c < 2; ++c) {
            const double want = table.rows.items[r].items[c];
            const double got = parsed.items[r * 2 + c];
            worst = max_of(worst, want == got ? 0.0 : 1.0);
        }
    }
    printf("  csv: %d values, all of them bit-exact on the way back: %s\n", (int)parsed.len,
           worst == 0.0 ? "yes" : "no");
    CHECK(worst == 0.0);

    Str org_text = STR_INIT;
    fem_table_to_org(&table, &org_text);
    const StrView org = str_view(&org_text);
    printf("%s", str_cstr(&org_text));
    // Four lines: a header, org's separator, and three rows.
    size_t org_lines = 0;
    size_t first_width = SV_NPOS;
    bool aligned = true;
    start = 0;
    while (start < org.len) {
        const size_t stop = sv_find_char(org, '\n', start);
        const StrView row = sv_sub(org, start, stop == SV_NPOS ? SV_NPOS : stop - start);
        ++org_lines;
        if (first_width == SV_NPOS) first_width = row.len;
        if (row.len != first_width) aligned = false;
        CHECK(row.len != 0 && row.ptr[0] == '|');
        CHECK(row.ptr[row.len - 1] == '|');
        start = stop == SV_NPOS ? org.len : stop + 1;
    }
    CHECK(org_lines == 5);
    // Every line the same width, which is what makes it readable as text
    // as well as parseable as a table -- and an org table that does not
    // line up is exactly as valid and no use at all in a notebook.
    CHECK(aligned);
    CHECK(sv_find(org, SV_LIT("|---"), 0) == sv_find_char(org, '\n', 0) + 1);
    str_free(&org_text);
    array_free(&parsed);
    str_free(&csv_text);
    fem_table_free(&table);
}

int main(void) {
    test_mode_animation();
    test_history_resampling();
    test_transient_records_its_history();
    test_probes();
    test_path_plot();
    test_time_history();
    test_export();
    if (failures == 0) {
        printf("fem_report_test passed (%d checks)\n", checks);
        return 0;
    }
    printf("fem_report_test FAILED (%d of %d checks)\n", failures, checks);
    return 1;
}
