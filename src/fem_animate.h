#ifndef MEP_FEM_ANIMATE_H
#define MEP_FEM_ANIMATE_H

#include "fem_modal.h"
#include "fem_study.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Animation (plans/CAD_FEM_PLAN.md Part J.3).
//
// Produces the *frames* -- one displacement field per frame, at known
// times -- and nothing else. The keyframe track, the camera and the video
// encoder already exist for the 3D modeller
// (`Model3DRenderAnimationToVideoFile`), and a second copy of any of them
// built for results would be a second copy to keep working.
//
// WHY A MODE SHAPE NEEDS A SCALE IMPOSED ON IT, which is the one thing
// here that is not obvious. A mode shape is an eigenvector: it has a
// direction and no magnitude. `fem_solve_modal` returns it mass-normalised,
// so `phi^T M phi = 1`, which is what makes a modal superposition's
// participation factors mean anything -- and which makes its amplitude a
// number in units of one over the square root of mass, with no physical
// interpretation as a displacement at all. A mode animation that drew it
// at "true scale" would draw whatever that number happened to be: a
// invisible for a heavy model and off the screen for a light one, with
// the *same mode shape* in both. So the amplitude is chosen from the
// geometry, exactly as the deformed-shape scale is, and the frames say
// what scale was used.

typedef struct FemAnimationOptions {
    int frames;
    // Peak displacement as a fraction of the model's bounding diagonal.
    double amplitude_fraction;
    // A full cycle returns to where it started, so the last frame is not
    // a repeat of the first and the loop is seamless. A half sweep goes
    // from one extreme to the other and back is the viewer's problem --
    // useful for a still sequence rather than a loop.
    bool full_cycle;
} FemAnimationOptions;

#define FEM_ANIMATION_OPTIONS_INIT {36, 0.08, true}

// fem_animation_init gives an empty animation (scale 1, period 0);
// fem_animation_free releases it and leaves it as init does.
typedef struct FemAnimation {
    // Seconds. For a mode, real seconds at the mode's own frequency, so
    // two modes animated side by side move at their true relative speeds
    // -- which is most of what a modal animation is for.
    CadDoubles time;
    // One displacement field per frame.
    FemModeShapes displacement;
    double amplitude_scale;
    double period;
    int frames;
} FemAnimation;

void fem_animation_init(FemAnimation *a);
void fem_animation_free(FemAnimation *a);

// One mode, animated over a cycle of its own period. `*out` is replaced
// (freeing what it held) at the start; on failure it is left empty and
// `*error` is written.
bool fem_animate_mode(const FemAnalysisModel *model, const FemModalResult *modes, int mode,
                      const FemAnimationOptions *options, FemAnimation *out, Str *error);

// Rows of numbers, each owned (fem_history_rows_free).
typedef struct FemHistoryRows {
    CadDoubles *items;
    size_t len, cap;
} FemHistoryRows;

void fem_history_rows_free(FemHistoryRows *r);

// A recorded time history, resampled onto evenly spaced frames.
//
// `times` and `states` (`count` of each, or the counts disagree) come
// from a transient solve's `sample_times` and `samples`. Linear between
// samples, clamped outside them. `*out` is replaced (freeing what it
// held) at the start -- one row per entry of `at` on success, empty on
// failure, when `*error` is written.
bool fem_resample_history(const double *times, size_t time_count, const CadDoubles *states, size_t state_count,
                          const double *at, size_t at_count, FemHistoryRows *out, Str *error);

// The same for one scalar, which is what a probe's time history is
// (Part J.4). 0 when the history is empty or the counts disagree.
//
// A time that falls nowhere in the history -- a NaN, or one the
// recorded times, being out of order or NaN themselves, cannot place --
// takes the nearer end's value: the last when the search runs off the
// end, the first when it stops before the first sample.
double fem_sample_at(const double *times, size_t time_count, const double *values, size_t value_count, double at);

// Evenly spaced times covering a history, for driving a fixed frame rate.
// `*out` is replaced (freeing what it held); none when `frames` <= 0.
void fem_frame_times(double from, double to, int frames, CadDoubles *out);

#endif
