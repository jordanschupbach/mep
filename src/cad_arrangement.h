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

#endif  // MEP_CAD_ARRANGEMENT_H
