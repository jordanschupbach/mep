#ifndef MEP_CAD_VALIDATE_H
#define MEP_CAD_VALIDATE_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "cad_math.h"
#include "cad_topology.h"

// B-rep validity checking (plans/CAD_FEM_PLAN.md Part B.3).
//
// The plan calls this "the single highest-leverage investment in the
// whole plan", and the reason is about *where failures surface*. A
// boolean operation that produces a body with one edge referenced by
// three faces does not fail. Neither does the fillet applied to it
// afterwards, nor the STEP export. It fails eventually, in the
// tetrahedral mesher, as a boundary-recovery loop that will not
// terminate -- several thousand lines and two parts of the plan away
// from the operation that actually broke, with nothing left of the
// evidence.
//
// So every kernel operation checks its output here, and the cost of
// doing so is the price of being able to debug the kernel at all.
//
// The checks fall into three groups:
//
//   * Structural -- every reference resolves, every face has exactly one
//     outer loop, every loop closes as a vertex chain. Cheap, and catches
//     the majority of construction mistakes.
//   * Combinatorial -- each edge is used by exactly two coedges with
//     opposite senses (the manifold condition), and the Euler-Poincare
//     relation holds. These catch the errors that are structurally
//     well-formed but describe an impossible solid.
//   * Geometric -- edges lie on both of their faces, vertices lie on
//     their edges, p-curves agree with the 3D curves they represent, and
//     loops run the right way round in parameter space. The expensive
//     group, and the one that catches geometry and topology having
//     drifted apart.

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CadSeverity {
    // The model is not a valid B-rep. Downstream operations may do
    // anything at all with it.
    CAD_SEVERITY_ERROR,
    // Suspicious but survivable, or a condition this kernel tolerates
    // deliberately (a non-manifold edge in an open shell, say).
    CAD_SEVERITY_WARNING,
} CadSeverity;

typedef struct CadDiagnostic {
    CadSeverity severity;
    // A short stable slug, so a test can assert that a *specific* check
    // fired rather than matching on prose.
    Str category;
    Str message;
    CadEntityId entity;
} CadDiagnostic;

typedef struct CadDiagnostics {
    CadDiagnostic *items;
    size_t len, cap;
} CadDiagnostics;

typedef struct CadValidationReport {
    CadDiagnostics diagnostics;
    // Genus implied by the Euler-Poincare relation for each body, in the
    // order the bodies appear. Reported rather than merely checked: a
    // torus really does have genus 1, and an operation that was supposed
    // to produce a sphere and produced genus 1 has a specific, nameable
    // bug.
    CadInts body_genus;
} CadValidationReport;

void cad_validation_report_init(CadValidationReport *report);
void cad_validation_report_free(CadValidationReport *report);
bool cad_validation_report_ok(const CadValidationReport *report);
int cad_validation_report_error_count(const CadValidationReport *report);
int cad_validation_report_warning_count(const CadValidationReport *report);
// "valid", or the counts and one line per diagnostic.
Str cad_validation_report_summary(const CadValidationReport *report);

typedef struct CadValidationOptions {
    CadTolerance tolerance;
    // Samples per edge for the geometric checks. The default (16) is
    // enough to catch a p-curve that wanders; raising it costs time
    // linearly.
    int samples_per_edge;
    // Skip the geometric group. Worth doing in an inner loop that is
    // checking structure only -- a boolean's intermediate states are
    // structurally meaningful before they are geometrically settled.
    bool check_geometry;
    // Whether a shell is expected to be closed. An open shell (a surface
    // patch, a sheet body) is a legitimate thing this kernel will
    // eventually carry, and its free edges are not errors.
    bool require_closed_shells;
} CadValidationOptions;

/** @brief The default tolerance, 16 samples, geometry checked, closed shells required. */
CadValidationOptions cad_validation_options_default(void);

// Validates every body in the model into `report` (initialised; its
// contents are replaced). Returns cad_validation_report_ok, so the common
// case reads as `if (!cad_validate(model, &report, &options)) { ... }`.
bool cad_validate(const CadModel *model, CadValidationReport *report, const CadValidationOptions *options);

// One body, when the model holds several and only one is of interest.
bool cad_validate_body(const CadModel *model, CadEntityId body, CadValidationReport *report,
                       const CadValidationOptions *options);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ report keeps HEAD's members (callers walk its vectors and keep
// pointers from OfCategory); validation runs in C on one ModelCView and
// the C report is copied across. Ok/ErrorCount/WarningCount/OfCategory
// are the same one-line loops as the C ones, run on the C++ vectors.
#include <string>
#include <vector>

#include "base/cxx_shim.h"
#include "base/mem.h"

namespace cad {

enum class Severity {
    Error,
    Warning,
};

struct Diagnostic {
    Severity severity = Severity::Error;
    std::string category;
    std::string message;
    EntityId entity = kNoEntity;
};

struct ValidationReport {
    std::vector<Diagnostic> diagnostics;
    std::vector<int> body_genus;

    bool Ok() const { return ErrorCount() == 0; }
    int ErrorCount() const {
        int count = 0;
        for (const Diagnostic &d : diagnostics) {
            if (d.severity == Severity::Error) ++count;
        }
        return count;
    }
    int WarningCount() const { return static_cast<int>(diagnostics.size()) - ErrorCount(); }
    // Every diagnostic of one category, for tests and for a UI that wants
    // to group them.
    std::vector<const Diagnostic *> OfCategory(const std::string &category) const {
        std::vector<const Diagnostic *> result;
        for (const Diagnostic &d : diagnostics) {
            if (d.category == category) result.push_back(&d);
        }
        return result;
    }
    inline std::string Summary() const;
};

struct ValidationOptions {
    Tolerance tolerance;
    int samples_per_edge = 16;
    bool check_geometry = true;
    bool require_closed_shells = true;
};

namespace validate_detail {
inline CadValidationOptions ToC(const ValidationOptions &o) {
    return CadValidationOptions{cad::ToC(o.tolerance), o.samples_per_edge, o.check_geometry, o.require_closed_shells};
}
// Replaces `out`'s contents with the C report's, and frees that.
inline void Take(CadValidationReport &c, ValidationReport *out) {
    out->diagnostics.clear();
    out->body_genus.clear();
    for (std::size_t i = 0; i < c.diagnostics.len; ++i) {
        const CadDiagnostic &d = c.diagnostics.items[i];
        Diagnostic diagnostic;
        diagnostic.severity = static_cast<Severity>(d.severity);
        diagnostic.category = mepc::to_std(d.category);
        diagnostic.message = mepc::to_std(d.message);
        diagnostic.entity = d.entity;
        out->diagnostics.push_back(std::move(diagnostic));
    }
    out->body_genus.assign(c.body_genus.items, c.body_genus.items + c.body_genus.len);
    cad_validation_report_free(&c);
}
}  // namespace validate_detail

inline std::string ValidationReport::Summary() const {
    // The C report, borrowing nothing: diagnostics copied in.
    CadValidationReport c;
    cad_validation_report_init(&c);
    for (const Diagnostic &d : diagnostics) {
        CadDiagnostic cd;
        cd.severity = static_cast<CadSeverity>(d.severity);
        cd.category = str_from(mepc::sv(d.category));
        cd.message = str_from(mepc::sv(d.message));
        cd.entity = d.entity;
        if (c.diagnostics.len == c.diagnostics.cap) {
            c.diagnostics.cap = c.diagnostics.cap ? c.diagnostics.cap * 2 : 8;
            c.diagnostics.items = static_cast<CadDiagnostic *>(
                xrealloc(c.diagnostics.items, c.diagnostics.cap * sizeof(CadDiagnostic)));
        }
        c.diagnostics.items[c.diagnostics.len++] = cd;
    }
    Str text = cad_validation_report_summary(&c);
    cad_validation_report_free(&c);
    return mepc::take_std(text);
}

// Validates every body in the model. Returns report->Ok(), so the common
// case reads as `if (!Validate(model, &report)) { ... }`.
inline bool Validate(const Model &model, ValidationReport *report, const ValidationOptions &options = {}) {
    const ModelCView view(model);
    const CadValidationOptions o = validate_detail::ToC(options);
    CadValidationReport c;
    cad_validation_report_init(&c);
    cad_validate(view.get(), &c, &o);
    validate_detail::Take(c, report);
    return report->Ok();
}

// One body, when the model holds several and only one is of interest.
inline bool ValidateBody(const Model &model, EntityId body, ValidationReport *report,
                         const ValidationOptions &options = {}) {
    const ModelCView view(model);
    const CadValidationOptions o = validate_detail::ToC(options);
    CadValidationReport c;
    cad_validation_report_init(&c);
    const bool ok = cad_validate_body(view.get(), body, &c, &o);
    validate_detail::Take(c, report);
    return ok;
}

}  // namespace cad

#endif

#endif
