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
#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdlib>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace fem {

struct Probe {
    cad::Vec3d at;
    double value = 0.0;
    bool inside = true;
    double distance = 0.0;
};

struct PathSample {
    double distance = 0.0;
    cad::Vec3d at;
    double value = 0.0;
    bool inside = true;
};

struct TimeHistory {
    std::vector<double> time;
    std::vector<std::vector<double>> value;
    std::vector<cad::Vec3d> at;
    std::vector<bool> inside;
};

struct Table {
    std::vector<std::string> columns;
    std::vector<std::vector<double>> rows;
};

namespace probe_detail {
// A C view of the parts of an AnalysisModel the probes read: its nodes and
// its elements, whose node lists borrow the model's storage.
class ModelView {
public:
    explicit ModelView(const AnalysisModel &m) : elements_(m.elements.size()) {
        fem_analysis_model_init(&c_);
        c_.nodes = CadVec3s{reinterpret_cast<CadVec3 *>(const_cast<cad::Vec3d *>(m.nodes.data())), m.nodes.size(), 0};
        for (size_t i = 0; i < m.elements.size(); ++i) {
            elements_[i].shape = static_cast<FemElementShape>(m.elements[i].shape);
            elements_[i].nodes = FemInts{const_cast<int *>(m.elements[i].nodes.data()), m.elements[i].nodes.size(), 0};
            elements_[i].material = m.elements[i].material;
        }
        c_.elements = FemBoundElements{elements_.data(), elements_.size(), 0};
    }
    ModelView(const ModelView &) = delete;
    ModelView &operator=(const ModelView &) = delete;
    const FemAnalysisModel *get() const { return &c_; }

private:
    FemAnalysisModel c_;
    std::vector<FemBoundElement> elements_;
};
inline const CadVec3 *Points(const std::vector<cad::Vec3d> &v) { return reinterpret_cast<const CadVec3 *>(v.data()); }
inline std::vector<std::vector<double>> Rows(const FemProbeRows &r) {
    std::vector<std::vector<double>> out;
    for (size_t i = 0; i < r.len; ++i) out.emplace_back(r.items[i].items, r.items[i].items + r.items[i].len);
    return out;
}
// Read-only views of each row, valid while `v` is unchanged.
inline std::vector<CadDoubles> Views(const std::vector<std::vector<double>> &v) {
    std::vector<CadDoubles> out;
    for (const std::vector<double> &row : v) out.push_back(CadDoubles{const_cast<double *>(row.data()), row.size(), 0});
    return out;
}
inline Table FromC(FemTable &t) {
    Table out;
    out.columns = mepc::to_std(t.columns);
    out.rows = Rows(t.rows);
    fem_table_free(&t);
    return out;
}
}  // namespace probe_detail

inline bool ProbePoints(const AnalysisModel &model, const std::vector<double> &values,
                        const std::vector<cad::Vec3d> &at, std::vector<Probe> *out, std::string *error) {
    const probe_detail::ModelView m(model);
    FemProbes c = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_probe_points(m.get(), values.data(), values.size(), probe_detail::Points(at), at.size(), &c,
                                     e.get());
    out->clear();
    for (size_t i = 0; i < c.len; ++i) {
        Probe p;
        p.at = cad::FromC(c.items[i].at);
        p.value = c.items[i].value;
        p.inside = c.items[i].inside;
        p.distance = c.items[i].distance;
        out->push_back(p);
    }
    std::free(c.items);
    return ok;
}

inline bool ProbePath(const AnalysisModel &model, const std::vector<double> &values,
                      const std::vector<cad::Vec3d> &through, int samples, std::vector<PathSample> *out,
                      std::string *error) {
    const probe_detail::ModelView m(model);
    FemPathSamples c = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_probe_path(m.get(), values.data(), values.size(), probe_detail::Points(through),
                                   through.size(), samples, &c, e.get());
    out->clear();
    for (size_t i = 0; i < c.len; ++i) {
        PathSample p;
        p.distance = c.items[i].distance;
        p.at = cad::FromC(c.items[i].at);
        p.value = c.items[i].value;
        p.inside = c.items[i].inside;
        out->push_back(p);
    }
    std::free(c.items);
    return ok;
}

inline bool ProbeTimeHistory(const AnalysisModel &model, const std::vector<double> &times,
                             const std::vector<std::vector<double>> &states, const std::vector<cad::Vec3d> &at,
                             TimeHistory *out, std::string *error) {
    const probe_detail::ModelView m(model);
    const std::vector<CadDoubles> views = probe_detail::Views(states);
    FemTimeHistory c = {{nullptr, 0, 0}, {nullptr, 0, 0}, {nullptr, 0, 0}, {nullptr, 0, 0}};
    model_detail::ErrorIO e(error);
    const bool ok = fem_probe_time_history(m.get(), times.data(), times.size(), views.data(), views.size(),
                                           probe_detail::Points(at), at.size(), &c, e.get());
    *out = TimeHistory{};
    out->time.assign(c.time.items, c.time.items + c.time.len);
    out->value = probe_detail::Rows(c.value);
    for (size_t i = 0; i < c.at.len; ++i) out->at.push_back(cad::FromC(c.at.items[i]));
    out->inside.assign(c.inside.items, c.inside.items + c.inside.len);
    fem_time_history_free(&c);
    return ok;
}

inline Table PathTable(const std::vector<PathSample> &path, const std::string &field) {
    std::vector<FemPathSample> c;
    for (const PathSample &p : path) c.push_back(FemPathSample{p.distance, cad::ToC(p.at), p.value, p.inside});
    FemTable t = {{nullptr, 0, 0}, {nullptr, 0, 0}};
    fem_path_table(c.data(), c.size(), mepc::sv(field), &t);
    return probe_detail::FromC(t);
}

inline Table HistoryTable(const TimeHistory &history, const std::string &field) {
    // A view of the history; `inside` is not read, so it is left empty.
    const std::vector<CadDoubles> rows = probe_detail::Views(history.value);
    FemTimeHistory c = {CadDoubles{const_cast<double *>(history.time.data()), history.time.size(), 0},
                        FemProbeRows{const_cast<CadDoubles *>(rows.data()), rows.size(), 0},
                        CadVec3s{const_cast<CadVec3 *>(probe_detail::Points(history.at)), history.at.size(), 0},
                        FemProbeFlags{nullptr, 0, 0}};
    FemTable t = {{nullptr, 0, 0}, {nullptr, 0, 0}};
    fem_history_table(&c, mepc::sv(field), &t);
    return probe_detail::FromC(t);
}

namespace probe_detail {
// An owned C copy of a Table (fem_table_free).
inline FemTable ToC(const Table &table) {
    FemTable t = {mepc::to_strlist(table.columns), {nullptr, 0, 0}};
    t.rows.items = static_cast<CadDoubles *>(std::malloc((table.rows.size() + 1) * sizeof(CadDoubles)));
    t.rows.len = table.rows.size();
    t.rows.cap = table.rows.size() + 1;
    for (size_t i = 0; i < table.rows.size(); ++i) {
        const std::vector<double> &row = table.rows[i];
        t.rows.items[i].items = static_cast<double *>(std::malloc((row.size() + 1) * sizeof(double)));
        t.rows.items[i].len = row.size();
        t.rows.items[i].cap = row.size() + 1;
        for (size_t k = 0; k < row.size(); ++k) t.rows.items[i].items[k] = row[k];
    }
    return t;
}
}  // namespace probe_detail

inline std::string ToCsv(const Table &table) {
    FemTable t = probe_detail::ToC(table);
    Str out = STR_INIT;
    fem_table_to_csv(&t, &out);
    fem_table_free(&t);
    return mepc::take_std(out);
}

inline std::string ToOrgTable(const Table &table) {
    FemTable t = probe_detail::ToC(table);
    Str out = STR_INIT;
    fem_table_to_org(&t, &out);
    fem_table_free(&t);
    return mepc::take_std(out);
}

}  // namespace fem
#endif

#endif
