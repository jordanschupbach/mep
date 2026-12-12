#ifndef MEP_CAD_PCURVE_H
#define MEP_CAD_PCURVE_H

#include "cad_math.h"
#include "cad_topology.h"

#include <stdbool.h>

#include "base/str.h"

// P-curves (plans/CAD_FEM_PLAN.md Part B.2): an edge's curve expressed in
// the parameter space of the face that uses it.
//
// Every face is a region of a surface, and the region is described by
// loops drawn in that surface's (u,v) plane. So each coedge needs the
// edge's 3D curve written as a 2D curve in *its own face's* parameters --
// and the two faces along an edge need different ones, which is why the
// p-curve belongs to the coedge rather than to the edge.
//
// REPRESENTATION: a p-curve is a CadCurve3 confined to the z = 0 plane,
// with x holding u and y holding v. That is not a hack for its own sake --
// it means a straight p-curve is an exact line, a circular one an exact
// circle, and everything else a NURBS curve, all evaluated, split,
// refined and inverted by machinery that already exists and is already
// tested. A separate 2D curve type would duplicate cad_curve.h almost
// line for line to save one unused coordinate.
//
// The two cases that make this hard, both of which the plan calls out:
//
//   * SEAMS. On a surface closed in u (a cylinder, sphere or torus), the
//     parameters u and u + 2*pi name the same 3D point. Projecting a
//     seam edge therefore has two equally valid answers, and the two
//     coedges of that edge need *different* ones -- the face's boundary
//     runs up one side of the parameter rectangle and down the other.
//     Choosing per coedge in isolation cannot work; the choice is made by
//     requiring the loop to close in parameter space.
//   * POLES. At a sphere's pole the surface is degenerate: every u maps
//     to the same point, so projection returns an arbitrary one. The
//     value has to come from the neighbouring samples instead.

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CadPCurveOptions {
    // Samples taken along the edge before fitting. More costs time and
    // buys accuracy on a curve whose image in parameter space is not one
    // of the exact families below.
    int sample_count;
    // Degree of the fitted NURBS, used only when the samples are not
    // recognised as a line or a circle.
    int fit_degree;
    // A fitted p-curve is accepted when every sample lies within this
    // distance of it, measured in parameter space.
    double fit_tolerance;
    CadTolerance tolerance;
} CadPCurveOptions;

#define CAD_PCURVE_OPTIONS_INIT {64, 3, 1e-7, CAD_TOLERANCE_INIT}

// Builds (or rebuilds) the p-curves of every coedge of one loop, together.
// Together is the only way that works: the seam choice for one coedge is
// fixed by its neighbours, not by anything intrinsic to it.
//
// Appends to the model's p-curve table, which must be owned (see
// cad_topology.h), and points each coedge at its new p-curve. On a fit
// failure the coedges before the failing one keep the p-curves already
// attached. `error` is replaced on failure only.
bool cad_build_loop_pcurves(CadModel *model, CadEntityId loop, const CadPCurveOptions *options, Str *error);

// Every loop of every face that is missing at least one p-curve.
bool cad_build_all_pcurves(CadModel *model, const CadPCurveOptions *options, Str *error);

// Evaluates a p-curve as a 2D parameter-space point. Trivial, but it
// reads far better than a point followed by dropping z, and it is the
// only place the z = 0 convention is assumed.
CadVec2 cad_pcurve_point(const CadCurve3 *pcurve, double t);
CadVec2 cad_pcurve_tangent(const CadCurve3 *pcurve, double t);

// The signed area enclosed by a loop in its face's parameter space,
// positive when the loop runs counter-clockwise (the C++ default
// samples_per_coedge is 16). An outer loop must be positive and an inner
// (hole) loop negative; this is what the validity checker tests loop
// orientation with.
//
// The value is a *polygonal* approximation -- the p-curves are sampled
// and the shoelace formula applied -- so it is exact for a loop of
// straight p-curves (every planar face, every seam) and low for a curved
// one: a circle of radius r sampled 16 times reads 6.888 rather than
// pi*r^2 = 7.069. That is fine for the only thing it is used for, which
// is the sign. Anything wanting a real area should integrate, as
// cad_mass.h does.
//
// Gaps between one coedge's p-curve end and the next one's start are
// bridged with a straight segment. That is not papering over a defect: a
// sphere's face is bounded by a seam used twice, and the two ends of the
// parameter rectangle at the poles are genuinely degenerate -- they have
// no edge because they collapse to a point. Bridging them is what makes
// the area come out as the rectangle it actually is.
double cad_loop_signed_area(const CadModel *model, CadEntityId loop, int samples_per_coedge);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The builders run on a ModelCView whose p-curve table is swapped for an
// owned copy, so the C side can append to it; the coedges they point at
// their new p-curves are the Model's own (the view borrows them). The
// p-curves appended are then added to the Model, in order, which gives
// them the indices the coedges were given.
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

struct PCurveOptions {
    int sample_count = 64;
    int fit_degree = 3;
    double fit_tolerance = 1e-7;
    Tolerance tolerance;
};

namespace pcurve_detail {
inline CadPCurveOptions ToC(const PCurveOptions &o) {
    return CadPCurveOptions{o.sample_count, o.fit_degree, o.fit_tolerance, cad::ToC(o.tolerance)};
}
template <class F>
bool Build(Model *model, std::string *error, F build) {
    const ModelCView view(*model);
    CadModel m = *view.get();
    const std::size_t before = m.pcurves.len;
    const std::size_t cap = before > 0 ? before : 1;
    CadCurve3 **table = static_cast<CadCurve3 **>(std::malloc(cap * sizeof(CadCurve3 *)));
    if (before > 0) std::memcpy(table, m.pcurves.items, before * sizeof(CadCurve3 *));
    m.pcurves = CadCurvePtrs{table, before, cap};
    Str e = STR_INIT;
    const bool ok = build(&m, &e);
    for (std::size_t i = before; i < m.pcurves.len; ++i) {
        CadCurve3 *made = m.pcurves.items[i];
        model->AddPCurve(std::shared_ptr<const Curve3>(CurveFromC(*made)));
        cad_curve3_free(made);
        std::free(made);
    }
    std::free(m.pcurves.items);
    if (!ok) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
}  // namespace pcurve_detail

inline bool BuildLoopPCurves(Model *model, EntityId loop, const PCurveOptions &options, std::string *error) {
    const CadPCurveOptions o = pcurve_detail::ToC(options);
    return pcurve_detail::Build(model, error,
                                [&](CadModel *m, Str *e) { return cad_build_loop_pcurves(m, loop, &o, e); });
}

inline bool BuildAllPCurves(Model *model, const PCurveOptions &options, std::string *error) {
    const CadPCurveOptions o = pcurve_detail::ToC(options);
    return pcurve_detail::Build(model, error, [&](CadModel *m, Str *e) { return cad_build_all_pcurves(m, &o, e); });
}

inline Vec2d PCurvePoint(const Curve3 &pcurve, double t) {
    const CadCurve3 v = pcurve.View();
    return FromC(cad_pcurve_point(&v, t));
}
inline Vec2d PCurveTangent(const Curve3 &pcurve, double t) {
    const CadCurve3 v = pcurve.View();
    return FromC(cad_pcurve_tangent(&v, t));
}

inline double LoopSignedArea(const Model &model, EntityId loop, int samples_per_coedge = 16) {
    const ModelCView view(model, ModelCView::kLoops);
    return cad_loop_signed_area(view.get(), loop, samples_per_coedge);
}

}  // namespace cad
#endif

#endif  // MEP_CAD_PCURVE_H
