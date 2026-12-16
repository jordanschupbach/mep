#ifndef MEP_FEM_PROBE_H
#define MEP_FEM_PROBE_H

#include "fem_map.h"
#include "fem_study.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Probes, path plots and time histories (plans/CAD_FEM_PLAN.md Part J.4).
//
// A PROBE IS A FIELD MAPPING ONTO ONE POINT, and that is not a glib
// remark -- it is the reason there is no point-location code here. Part
// I.3 already had to find which element a physical point falls in, invert
// the isoparametric map onto it by Newton, and decide what to do about a
// point that lands just outside a faceted boundary, because a
// thermal-to-structural coupling needs exactly that. Writing a second
// point locator for the results pane would be writing the harder half of
// I.3 again, and the copy that is only exercised interactively is the one
// that would be wrong.
//
// So `fem_probe_points` is `fem_map_field` with a different name for its
// target, and the interesting content here is the rest: arc length along a
// path, histories through time, and getting the numbers out in a form the
// spreadsheet and org tooling already read.
//
// Every function here reads only the model's `nodes` and `elements`.

typedef struct FemProbe {
    CadVec3 at;
    double value;
    // False when the point fell outside every element. The value is then
    // the nearest element's, evaluated at its closest point, and
    // `distance` says how far that was -- which is the difference between
    // a point a hair outside a faceted boundary and a point somewhere
    // else entirely, and only the caller can judge which it has.
    bool inside;
    double distance;
} FemProbe;

typedef struct FemProbes {
    FemProbe *items;
    size_t len, cap;
} FemProbes;

// `values` holds `value_count` values, one per node; `at` holds `at_count`
// points. `*out` is cleared first; `*error` is written only on failure.
bool fem_probe_points(const FemAnalysisModel *model, const double *values, size_t value_count, const CadVec3 *at,
                      size_t at_count, FemProbes *out, Str *error);

typedef struct FemPathSample {
    // Arc length from the start of the path, which is the x axis of the
    // plot this exists to draw.
    double distance;
    CadVec3 at;
    double value;
    bool inside;
} FemPathSample;

typedef struct FemPathSamples {
    FemPathSample *items;
    size_t len, cap;
} FemPathSamples;

// Evenly spaced samples along a polyline. EVENLY IN ARC LENGTH, NOT PER
// SEGMENT: a polyline whose segments differ in length would otherwise be
// sampled densely on the short ones and sparsely on the long, and the
// plot would show a feature moving as the path was re-drawn.
// `*out` is cleared first; `*error` is written only on failure.
bool fem_probe_path(const FemAnalysisModel *model, const double *values, size_t value_count, const CadVec3 *through,
                    size_t through_count, int samples, FemPathSamples *out, Str *error);

// Rows of numbers (each owned; fem_probe_rows_free).
typedef struct FemProbeRows {
    CadDoubles *items;
    size_t len, cap;
} FemProbeRows;

void fem_probe_rows_free(FemProbeRows *r);

typedef struct FemProbeFlags {
    bool *items;
    size_t len, cap;
} FemProbeFlags;

// Zero-initialised is empty; fem_time_history_free releases it.
typedef struct FemTimeHistory {
    CadDoubles time;
    // One row per time, one column per probe point.
    FemProbeRows value;
    CadVec3s at;
    // Per point, as `FemProbe` reports it -- constant through the history,
    // since the points do not move.
    FemProbeFlags inside;
} FemTimeHistory;

void fem_time_history_free(FemTimeHistory *h);

// A recorded transient (a solve's `sample_times` and `samples`) read at
// fixed points. `times` holds `time_count` times and `states` holds
// `state_count` fields. `*out` is reset first, and on failure keeps what it
// had reached (the points and times, and the rows before a bad state);
// `*error` is written only on failure.
bool fem_probe_time_history(const FemAnalysisModel *model, const double *times, size_t time_count,
                            const CadDoubles *states, size_t state_count, const CadVec3 *at, size_t at_count,
                            FemTimeHistory *out, Str *error);

// --- Getting the numbers out ----------------------------------------------
//
// A result that cannot leave the program is half a result. Both formats
// are written here rather than reached for through the editor because
// they are the *contents* of a table, and the editor's spreadsheet and
// org buffers read text.
// Zero-initialised is empty; fem_table_free releases it.
typedef struct FemTable {
    StrList columns;
    FemProbeRows rows;
} FemTable;

void fem_table_free(FemTable *t);

// Both replace `*out` (freeing what it held).
void fem_path_table(const FemPathSample *path, size_t count, StrView field, FemTable *out);
// A history whose `value` has fewer rows than it has times gives the
// missing rows as the time alone.
void fem_history_table(const FemTimeHistory *history, StrView field, FemTable *out);

// Comma-separated, which is what the spreadsheet reads.
//
// SEVENTEEN SIGNIFICANT DIGITS, not six. A result exported to be plotted
// can spare the characters, and a result exported to be *compared* --
// against another run, another code, an earlier version of this one --
// is worthless rounded: the difference being looked for is usually
// smaller than what six digits keeps. Seventeen is what round-trips a
// double exactly.
// Appends to `out`.
void fem_table_to_csv(const FemTable *table, Str *out);

// An org-mode table, which lands in a notebook as a table rather than as
// a block of text, and which org's own spreadsheet can then compute on.
// Appends to `out`.
void fem_table_to_org(const FemTable *table, Str *out);

#endif
