#include "fem_animate.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

// std::min / std::max semantics: the first argument unless the second is
// strictly smaller (larger).
static int imax(int a, int b) { return (a < b) ? b : a; }
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }

static double diagonal_of(const FemAnalysisModel *model) {
    if (model->nodes.len == 0) return 0.0;
    CadVec3 low = model->nodes.items[0];
    CadVec3 high = low;
    for (size_t i = 0; i < model->nodes.len; ++i) {
        const CadVec3 p = model->nodes.items[i];
        low = cad_v3(dmin(low.x, p.x), dmin(low.y, p.y), dmin(low.z, p.z));
        high = cad_v3(dmax(high.x, p.x), dmax(high.y, p.y), dmax(high.z, p.z));
    }
    return cad_v3_length(cad_v3_sub(high, low));
}

void fem_animation_init(FemAnimation *a) {
    memset(a, 0, sizeof *a);
    a->amplitude_scale = 1.0;
}

void fem_animation_free(FemAnimation *a) {
    array_free(&a->time);
    fem_mode_shapes_free(&a->displacement);
    fem_animation_init(a);
}

void fem_history_rows_free(FemHistoryRows *r) {
    for (size_t i = 0; i < r->len; ++i) array_free(&r->items[i]);
    array_free(r);
}

void fem_frame_times(double from, double to, int frames, CadDoubles *out) {
    array_free(out);
    if (frames <= 0) return;
    if (frames == 1) {
        array_push(out, from);
        return;
    }
    for (int i = 0; i < frames; ++i) {
        array_push(out, from + (to - from) * (double)i / (double)(frames - 1));
    }
}

bool fem_animate_mode(const FemAnalysisModel *model, const FemModalResult *modes, int mode,
                      const FemAnimationOptions *options, FemAnimation *out, Str *error) {
    fem_animation_free(out);
    if (mode < 0 || mode >= (int)modes->shape.len) {
        str_set(error, sv_from_cstr("no such mode"));
        return false;
    }
    const CadVec3s *shape = &modes->shape.items[mode];
    if (shape->len != model->nodes.len) {
        str_set(error, sv_from_cstr("the mode shape is not one vector per node"));
        return false;
    }
    if (options->frames <= 0) {
        str_set(error, sv_from_cstr("an animation needs at least one frame"));
        return false;
    }
    double largest = 0.0;
    for (size_t i = 0; i < shape->len; ++i) largest = dmax(largest, cad_v3_length(shape->items[i]));
    if (!(largest > 0.0)) {
        str_set(error, sv_from_cstr("the mode shape is everywhere zero"));
        return false;
    }
    const double diagonal = diagonal_of(model);
    out->amplitude_scale = diagonal > 0.0 ? options->amplitude_fraction * diagonal / largest : 1.0;
    // A RIGID-BODY MODE HAS NO PERIOD, and dividing by its zero frequency
    // would give an animation of infinite length rather than an error.
    // Giving it a period of one second is the useful answer: the shape is
    // still worth looking at -- it is how you see that a model is not held
    // -- and one second is as good a speed as any for a motion that has
    // no natural one.
    const double frequency = mode < (int)modes->frequency.len ? modes->frequency.items[mode] : 0.0;
    out->period = frequency > 0.0 ? 1.0 / frequency : 1.0;
    out->frames = options->frames;
    for (int frame = 0; frame < options->frames; ++frame) {
        // The last frame of a full cycle is one step short of the first,
        // not a copy of it, so playing the frames on a loop is seamless.
        const double fraction =
            (double)frame / (double)(options->full_cycle ? options->frames : imax(1, options->frames - 1));
        const double angle = 2.0 * CAD_PI * (options->full_cycle ? fraction : fraction * 0.5);
        const double amplitude = cos(angle) * out->amplitude_scale;
        array_push(&out->time, fraction * out->period * (options->full_cycle ? 1.0 : 0.5));
        CadVec3s field = {NULL, 0, 0};
        array_resize(&field, shape->len);
        for (size_t i = 0; i < shape->len; ++i) field.items[i] = cad_v3_scale(shape->items[i], amplitude);
        array_push(&out->displacement, field);
    }
    return true;
}

double fem_sample_at(const double *times, size_t time_count, const double *values, size_t value_count, double at) {
    if (time_count == 0 || value_count != time_count) return 0.0;
    if (at <= times[0]) return values[0];
    if (at >= times[time_count - 1]) return values[time_count - 1];
    // CLAMPED AT BOTH ENDS RATHER THAN EXTRAPOLATED. A probe asked for a
    // time before the history starts is a caller's mistake, and answering
    // it with a straight line run backwards out of the first two samples
    // invents a value that looks like data.
    //
    // The first time greater than `at`, by std::upper_bound's own halving
    // search, so a history the search cannot place lands where HEAD's did.
    size_t first = 0;
    size_t len = time_count;
    while (len > 0) {
        const size_t half = len >> 1;
        if (at < times[first + half]) {
            len = half;
        } else {
            first += half + 1;
            len -= half + 1;
        }
    }
    const size_t after = first;
    // Off either end, which only a NaN or a disordered history reaches
    // (HEAD read outside the arrays there).
    if (after >= time_count) return values[time_count - 1];
    if (after == 0) return values[0];
    const size_t before = after - 1;
    const double span = times[after] - times[before];
    if (!(span > 0.0)) return values[before];
    const double alpha = (at - times[before]) / span;
    return values[before] + (values[after] - values[before]) * alpha;
}

bool fem_resample_history(const double *times, size_t time_count, const CadDoubles *states, size_t state_count,
                          const double *at, size_t at_count, FemHistoryRows *out, Str *error) {
    fem_history_rows_free(out);
    if (time_count != state_count) {
        str_set(error, sv_from_cstr("there is not one recorded state per recorded time"));
        return false;
    }
    if (time_count == 0) {
        str_set(error, sv_from_cstr("the history is empty"));
        return false;
    }
    for (size_t i = 1; i < time_count; ++i) {
        if (times[i] < times[i - 1]) {
            str_set(error, sv_from_cstr("the recorded times are not ascending"));
            return false;
        }
    }
    const size_t width = states[0].len;
    for (size_t i = 0; i < state_count; ++i) {
        if (states[i].len != width) {
            str_set(error, sv_from_cstr("the recorded states are not all the same length"));
            return false;
        }
    }
    double *column = calloc(time_count + 1, sizeof *column);
    array_reserve(out, at_count);
    for (size_t f = 0; f < at_count; ++f) {
        CadDoubles row = {NULL, 0, 0};
        array_resize(&row, width);
        for (size_t c = 0; c < width; ++c) row.items[c] = 0.0;
        array_push(out, row);
    }
    // Walked one field component at a time so the interpolation is the
    // same code the scalar probe uses, rather than a second copy of it
    // written for vectors.
    for (size_t c = 0; c < width; ++c) {
        for (size_t i = 0; i < time_count; ++i) column[i] = states[i].items[c];
        for (size_t f = 0; f < at_count; ++f) {
            out->items[f].items[c] = fem_sample_at(times, time_count, column, time_count, at[f]);
        }
    }
    free(column);
    return true;
}
