#ifndef MEP_CAD_ARRANGEMENT_H
#define MEP_CAD_ARRANGEMENT_H

#include "cad_curve.h"
#include "cad_math.h"

#include <stdbool.h>
#include <stddef.h>

// A planar arrangement: a set of curves in the plane, cut at every
// crossing, assembled into a half-edge structure, and read back as the
// regions they divide the plane into (plans/CAD_FEM_PLAN.md Parts C.4 and
// D.4).
//
// Two very different callers need exactly this. A boolean cuts a face
// along the curves where the other solid meets it, and the pieces the
// face falls into are the regions of the arrangement of its trimming
// loops and those new curves, in the face's own parameter space. A
// sketcher finds the closed profiles the user has drawn, and those are
// the regions of the arrangement of the sketch's curves. The two differ
// only in what they hang off each curve, which is what `tag` is for.
//
// Writing it twice would mean finding the same handful of subtle bugs
// twice -- a closed curve having only one endpoint and so never becoming
// a half-edge, a curve's two cycles being mistaken for a region and its
// own hole, the unbounded outer face being mistaken for a hole, an
// interior point that is on the boundary by round-off. Each of those
// produced a plausible-looking wrong answer rather than a failure, and
// each is recorded where it is handled below.
//
// Curves are curves confined to z = 0, which is the p-curve convention
// Part B.2 already uses, so a face's p-curves need no conversion and a
// sketch's curves are built that way to begin with. The arrangement
// borrows them: every curve handed in must outlive it.

#ifdef __cplusplus
extern "C" {
#endif

// One input curve, or one piece of it after splitting.
typedef struct CadArrangementSegment {
    const CadCurve3 *curve;  // borrowed
    double t0;
    double t1;
    // The caller's own identifier for whatever this curve came from: a
    // face's coedge, a sketch entity. Carried through splitting and
    // reversal untouched, so a region's boundary can be traced back to
    // the geometry that produced it.
    int tag;
} CadArrangementSegment;

typedef struct CadArrangementSegments {
    CadArrangementSegment *items;
    size_t len, cap;
} CadArrangementSegments;

typedef struct CadArrangementVertex {
    CadVec2 position;
} CadArrangementVertex;

typedef struct CadArrangementHalfEdge {
    int origin;
    int twin;
    int next;
    // Oriented from `origin` toward the twin's origin, so t0 is the end
    // this half-edge leaves from even when that reverses the curve.
    CadArrangementSegment segment;
    bool visited;
} CadArrangementHalfEdge;

typedef struct CadArrangementCycle {
    CadInts half_edges;
    // Positive for a cycle bounding a region, negative for one bounding a
    // hole in a region or for the arrangement's unbounded outer face.
    double signed_area;
} CadArrangementCycle;

// A region of the arrangement: a bounded area with a counter-clockwise
// outer boundary and any number of holes.
typedef struct CadArrangementRegion {
    int outer_cycle;
    CadInts hole_cycles;
    // Points in the region's interior, deepest first -- see
    // cad_interior_points for why more than one is kept.
    CadVec2s interior;
    double area;
} CadArrangementRegion;

typedef struct CadArrangementRegions {
    CadArrangementRegion *items;
    size_t len, cap;
} CadArrangementRegions;

typedef struct CadArrangement {
    double vertex_tolerance;
    CadArrangementSegments input;
    CadArrangementSegments pieces;
    struct {
        CadArrangementVertex *items;
        size_t len, cap;
    } vertices;
    struct {
        CadArrangementHalfEdge *items;
        size_t len, cap;
    } half_edges;
    struct {
        CadArrangementCycle *items;
        size_t len, cap;
    } cycles;
} CadArrangement;

void cad_arrangement_init(CadArrangement *a);
void cad_arrangement_free(CadArrangement *a);

void cad_arrangement_add_segment(CadArrangement *a, const CadArrangementSegment *segment);
// The whole of `curve`'s domain.
void cad_arrangement_add_curve(CadArrangement *a, const CadCurve3 *curve, int tag);

// `samples` (the C++ default is 64) is passed to the curve-curve
// intersector when looking for crossings. The vertex-merging tolerance
// is derived from the curves' own extent rather than taken from the
// caller, so that it means the same distance whether the plane is
// parameterized 0..1 or 0..2*pi.
//
// A second build appends to the first's pieces, vertices, half-edges and
// cycles rather than starting over.
bool cad_arrangement_build(CadArrangement *a, int samples);

// A polygon approximating one cycle, for containment tests and area (the
// C++ default samples_per_edge is 8). The cycle's half-edge indices must
// be valid; the indexed form gives an empty polygon for an unknown cycle.
void cad_arrangement_cycle_polygon(const CadArrangement *a, const CadArrangementCycle *cycle,
                                   int samples_per_edge, CadVec2s *out);
void cad_arrangement_cycle_polygon_at(const CadArrangement *a, int cycle, int samples_per_edge, CadVec2s *out);

// The regions, each with its holes attached and interior points found.
// `interior_candidates` is how many interior points to look for per
// region; a caller that will classify the region against something else
// wants several, one that only needs to know where the region is wants
// one. Replaces `out`'s contents; free with cad_arrangement_regions_free.
void cad_arrangement_regions(const CadArrangement *a, int interior_candidates, CadArrangementRegions *out);
void cad_arrangement_regions_free(CadArrangementRegions *regions);

// Whether two cycles trace the same edges in opposite directions.
bool cad_arrangement_is_twin_cycle(const CadArrangement *a, const CadArrangementCycle *x,
                                   const CadArrangementCycle *y);

// The segments of one cycle, in traversal order (replaces `out`).
void cad_arrangement_cycle_segments(const CadArrangement *a, int cycle, CadArrangementSegments *out);

// --- Polygon helpers, shared by everything that reads an arrangement ---

// Crossing parity. Answers by round-off for a point on the boundary,
// which is why callers probe with interior points rather than with
// whatever vertex is to hand.
bool cad_point_in_polygon2(CadVec2 p, const CadVec2 *polygon, size_t count);

// The distance from a point to a polygon's boundary.
double cad_distance_to_polygon(CadVec2 p, const CadVec2 *polygon, size_t count);

// Points strictly inside `outer` and outside every hole, deepest first
// and spread apart.
//
// The centroid works for a convex region and not otherwise, so a grid is
// swept -- but taking the first candidate the parity test accepts is not
// enough. Grid lines land on the region's own edges (an L-shaped piece
// cut from a square has its reflex corner at a round coordinate, and so
// does every grid), and there the parity test's answer is a coin flip.
// The candidate is chosen by depth instead: the grid point furthest from
// every bounding segment. That is the one place a rounding error cannot
// reach, and it is stable under refinement rather than dependent on scan
// order.
//
// More than one is returned because one is not always usable. A point
// that happens to lie on *another* solid's boundary classifies as neither
// inside nor outside it, and the region gets dropped -- a coincidence of
// position, not a coincident face, so the answer is to ask somewhere else
// rather than to give up.
//
// `out` is replaced on success and untouched on failure.
bool cad_interior_points(const CadVec2 *outer, size_t outer_count, const CadVec2s *holes, size_t hole_count,
                         int wanted, CadVec2s *out);
bool cad_interior_point(const CadVec2 *outer, size_t outer_count, const CadVec2s *holes, size_t hole_count,
                        CadVec2 *out);

// The signed area of a polygon: positive counter-clockwise.
double cad_polygon_signed_area(const CadVec2 *polygon, size_t count);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// Arrangement keeps HEAD's members, which callers read through the const
// accessors, and runs on a CadArrangement held beside them. Each input
// curve gets a C view that lives as long as the Arrangement (the C side
// borrows it); after a build the C state is copied out into the C++
// members, each segment's view mapped back to the shared_ptr it came
// from. An Arrangement can be moved but not copied.
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cad {

struct ArrangementSegment {
    std::shared_ptr<const Curve3> curve;
    double t0 = 0.0;
    double t1 = 1.0;
    int tag = -1;
};

struct ArrangementVertex {
    Vec2d position;
};

struct ArrangementHalfEdge {
    int origin = -1;
    int twin = -1;
    int next = -1;
    ArrangementSegment segment;
    bool visited = false;
};

struct ArrangementCycle {
    std::vector<int> half_edges;
    double signed_area = 0.0;
};

struct ArrangementRegion {
    int outer_cycle = -1;
    std::vector<int> hole_cycles;
    std::vector<Vec2d> interior;
    double area = 0.0;
};

namespace arrangement_detail {
inline const CadVec2 *C(const std::vector<Vec2d> &v) { return reinterpret_cast<const CadVec2 *>(v.data()); }
inline std::vector<Vec2d> Take(CadVec2s &v) {
    std::vector<Vec2d> out;
    out.reserve(v.len);
    for (std::size_t i = 0; i < v.len; ++i) out.push_back(FromC(v.items[i]));
    std::free(v.items);
    v = CadVec2s{nullptr, 0, 0};
    return out;
}
inline std::vector<CadVec2s> Holes(const std::vector<std::vector<Vec2d>> &holes) {
    std::vector<CadVec2s> out;
    out.reserve(holes.size());
    for (const std::vector<Vec2d> &h : holes)
        out.push_back(CadVec2s{const_cast<CadVec2 *>(C(h)), h.size(), 0});
    return out;
}
inline CadArrangementCycle View(const ArrangementCycle &c) {
    return CadArrangementCycle{CadInts{const_cast<int *>(c.half_edges.data()), c.half_edges.size(), 0},
                               c.signed_area};
}
}  // namespace arrangement_detail

class Arrangement {
public:
    Arrangement() { cad_arrangement_init(&c_); }
    ~Arrangement() { cad_arrangement_free(&c_); }
    Arrangement(const Arrangement &) = delete;
    Arrangement &operator=(const Arrangement &) = delete;
    Arrangement(Arrangement &&o) noexcept
        : vertex_tolerance_(o.vertex_tolerance_),
          input_(std::move(o.input_)),
          pieces_(std::move(o.pieces_)),
          vertices_(std::move(o.vertices_)),
          half_edges_(std::move(o.half_edges_)),
          cycles_(std::move(o.cycles_)),
          c_(o.c_),
          views_(std::move(o.views_)),
          by_curve_(std::move(o.by_curve_)),
          owners_(std::move(o.owners_)) {
        cad_arrangement_init(&o.c_);
    }
    Arrangement &operator=(Arrangement &&o) noexcept {
        if (this != &o) {
            cad_arrangement_free(&c_);
            vertex_tolerance_ = o.vertex_tolerance_;
            input_ = std::move(o.input_);
            pieces_ = std::move(o.pieces_);
            vertices_ = std::move(o.vertices_);
            half_edges_ = std::move(o.half_edges_);
            cycles_ = std::move(o.cycles_);
            c_ = o.c_;
            views_ = std::move(o.views_);
            by_curve_ = std::move(o.by_curve_);
            owners_ = std::move(o.owners_);
            cad_arrangement_init(&o.c_);
        }
        return *this;
    }

    void AddSegment(const ArrangementSegment &segment) {
        input_.push_back(segment);
        const CadArrangementSegment s{ViewOf(segment.curve), segment.t0, segment.t1, segment.tag};
        cad_arrangement_add_segment(&c_, &s);
    }
    void AddSegment(std::shared_ptr<const Curve3> curve, int tag) {
        ArrangementSegment segment;
        segment.curve = std::move(curve);
        segment.curve->Domain(&segment.t0, &segment.t1);
        segment.tag = tag;
        AddSegment(segment);
    }

    bool Build(int samples = 64) {
        const bool ok = cad_arrangement_build(&c_, samples);
        vertex_tolerance_ = c_.vertex_tolerance;
        pieces_.clear();
        for (std::size_t i = 0; i < c_.pieces.len; ++i) pieces_.push_back(FromC(c_.pieces.items[i]));
        vertices_.clear();
        for (std::size_t i = 0; i < c_.vertices.len; ++i)
            vertices_.push_back(ArrangementVertex{cad::FromC(c_.vertices.items[i].position)});
        half_edges_.clear();
        for (std::size_t i = 0; i < c_.half_edges.len; ++i) {
            const CadArrangementHalfEdge &h = c_.half_edges.items[i];
            ArrangementHalfEdge e;
            e.origin = h.origin;
            e.twin = h.twin;
            e.next = h.next;
            e.segment = FromC(h.segment);
            e.visited = h.visited;
            half_edges_.push_back(std::move(e));
        }
        cycles_.clear();
        for (std::size_t i = 0; i < c_.cycles.len; ++i) {
            const CadArrangementCycle &c = c_.cycles.items[i];
            ArrangementCycle cycle;
            cycle.half_edges.assign(c.half_edges.items, c.half_edges.items + c.half_edges.len);
            cycle.signed_area = c.signed_area;
            cycles_.push_back(std::move(cycle));
        }
        return ok;
    }

    const std::vector<ArrangementCycle> &Cycles() const { return cycles_; }
    const std::vector<ArrangementHalfEdge> &HalfEdges() const { return half_edges_; }
    const std::vector<ArrangementVertex> &Vertices() const { return vertices_; }
    double VertexTolerance() const { return vertex_tolerance_; }

    std::vector<Vec2d> CyclePolygon(const ArrangementCycle &cycle, int samples_per_edge = 8) const {
        const CadArrangementCycle v = arrangement_detail::View(cycle);
        CadVec2s out{nullptr, 0, 0};
        cad_arrangement_cycle_polygon(&c_, &v, samples_per_edge, &out);
        return arrangement_detail::Take(out);
    }
    std::vector<Vec2d> CyclePolygon(int cycle, int samples_per_edge = 8) const {
        CadVec2s out{nullptr, 0, 0};
        cad_arrangement_cycle_polygon_at(&c_, cycle, samples_per_edge, &out);
        return arrangement_detail::Take(out);
    }

    std::vector<ArrangementRegion> Regions(int interior_candidates = 4) const {
        CadArrangementRegions c{nullptr, 0, 0};
        cad_arrangement_regions(&c_, interior_candidates, &c);
        std::vector<ArrangementRegion> out;
        for (std::size_t i = 0; i < c.len; ++i) {
            CadArrangementRegion &r = c.items[i];
            ArrangementRegion region;
            region.outer_cycle = r.outer_cycle;
            region.hole_cycles.assign(r.hole_cycles.items, r.hole_cycles.items + r.hole_cycles.len);
            region.interior = arrangement_detail::Take(r.interior);
            region.area = r.area;
            out.push_back(std::move(region));
        }
        cad_arrangement_regions_free(&c);
        return out;
    }

    bool IsTwinCycle(const ArrangementCycle &a, const ArrangementCycle &b) const {
        const CadArrangementCycle x = arrangement_detail::View(a), y = arrangement_detail::View(b);
        return cad_arrangement_is_twin_cycle(&c_, &x, &y);
    }

    std::vector<ArrangementSegment> CycleSegments(int cycle) const {
        CadArrangementSegments c{nullptr, 0, 0};
        cad_arrangement_cycle_segments(&c_, cycle, &c);
        std::vector<ArrangementSegment> out;
        for (std::size_t i = 0; i < c.len; ++i) out.push_back(FromC(c.items[i]));
        std::free(c.items);
        return out;
    }

private:
    // One view per distinct curve, at a stable address, and the way back.
    const CadCurve3 *ViewOf(const std::shared_ptr<const Curve3> &curve) {
        if (curve == nullptr) return nullptr;
        const auto found = by_curve_.find(curve.get());
        if (found != by_curve_.end()) return found->second;
        views_.push_back(std::make_unique<CadCurve3>(curve->View()));
        const CadCurve3 *view = views_.back().get();
        by_curve_.emplace(curve.get(), view);
        owners_.emplace(view, curve);
        return view;
    }
    ArrangementSegment FromC(const CadArrangementSegment &s) const {
        ArrangementSegment out;
        const auto found = owners_.find(s.curve);
        if (found != owners_.end()) out.curve = found->second;
        out.t0 = s.t0;
        out.t1 = s.t1;
        out.tag = s.tag;
        return out;
    }

    double vertex_tolerance_ = 1e-9;
    std::vector<ArrangementSegment> input_;
    std::vector<ArrangementSegment> pieces_;
    std::vector<ArrangementVertex> vertices_;
    std::vector<ArrangementHalfEdge> half_edges_;
    std::vector<ArrangementCycle> cycles_;
    CadArrangement c_;
    std::vector<std::unique_ptr<CadCurve3>> views_;
    std::unordered_map<const Curve3 *, const CadCurve3 *> by_curve_;
    std::unordered_map<const CadCurve3 *, std::shared_ptr<const Curve3>> owners_;
};

inline bool PointInPolygon2(const Vec2d &p, const std::vector<Vec2d> &polygon) {
    return cad_point_in_polygon2(ToC(p), arrangement_detail::C(polygon), polygon.size());
}
inline double DistanceToPolygon(const Vec2d &p, const std::vector<Vec2d> &polygon) {
    return cad_distance_to_polygon(ToC(p), arrangement_detail::C(polygon), polygon.size());
}
inline bool InteriorPoints(const std::vector<Vec2d> &outer, const std::vector<std::vector<Vec2d>> &holes, int wanted,
                           std::vector<Vec2d> *out) {
    const std::vector<CadVec2s> h = arrangement_detail::Holes(holes);
    CadVec2s c{nullptr, 0, 0};
    if (!cad_interior_points(arrangement_detail::C(outer), outer.size(), h.data(), h.size(), wanted, &c)) return false;
    *out = arrangement_detail::Take(c);
    return true;
}
inline bool InteriorPoint(const std::vector<Vec2d> &outer, const std::vector<std::vector<Vec2d>> &holes, Vec2d *out) {
    const std::vector<CadVec2s> h = arrangement_detail::Holes(holes);
    CadVec2 p{0.0, 0.0};
    if (!cad_interior_point(arrangement_detail::C(outer), outer.size(), h.data(), h.size(), &p)) return false;
    *out = FromC(p);
    return true;
}
inline double PolygonSignedArea(const std::vector<Vec2d> &polygon) {
    return cad_polygon_signed_area(arrangement_detail::C(polygon), polygon.size());
}

}  // namespace cad
#endif

#endif  // MEP_CAD_ARRANGEMENT_H
