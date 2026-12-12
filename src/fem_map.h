#ifndef MEP_FEM_MAP_H
#define MEP_FEM_MAP_H

#include "fem_study.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Mapping a field from one mesh onto another (plans/CAD_FEM_PLAN.md I.3).
//
// WHY THIS IS THE POINT OF THE SEQUENTIAL COUPLING. Solving a thermal
// problem and then a structural one on the *same* mesh needs no mapping at
// all -- the temperatures are already indexed by the nodes the stiffness
// wants. That is also the case that teaches nothing and hides everything:
// every later multiphysics step has the two fields on different meshes,
// because the mesh a thermal problem wants and the mesh a stress problem
// wants are not the same. A thermal gradient needs elements through the
// thickness of a wall; a stress concentration needs them around a fillet
// and does not care about the wall. So the mapping is built and tested
// first, on meshes that deliberately differ.
//
// WHAT IT HAS TO GET RIGHT. A mapped field must reproduce a linear field
// exactly, for the same reason an element must: a rigid translation of the
// temperature -- adding ten degrees everywhere -- has to arrive as ten
// degrees everywhere, and a linear gradient has to arrive as the same
// gradient. An interpolation that loses either turns a thermal-stress
// answer into a plausible one that is wrong by the amount it lost, and
// nothing downstream can tell.
#ifdef __cplusplus
extern "C" {
#endif

// fem_map_report_init: not ok, nothing counted; fem_map_report_free.
typedef struct FemMapReport {
    bool ok;
    Str error;
    // Target nodes found inside a source element.
    int inside;
    // Target nodes outside every source element, which is not an error:
    // two meshes of the same body disagree about its boundary by the
    // faceting of each, so a node of one lands just outside the other
    // routinely. Those take the value of the nearest source element,
    // evaluated at the closest point of it -- which is the right answer
    // for a node a hair outside and the wrong one for a node genuinely
    // elsewhere, so the distance is reported.
    int extrapolated;
    // METRES, from the point to the closest point of the element it took
    // its value from. Not the inverse map's residual, which is what this
    // used to hold: an isoparametric map extrapolates happily, so a point
    // far outside converges with a residual of zero and this read zero for
    // exactly the case it exists to report.
    double worst_distance;
} FemMapReport;

void fem_map_report_init(FemMapReport *r);
void fem_map_report_free(FemMapReport *r);

// Interpolates `values`, one per node of the source mesh, onto the
// positions in `to`.
// `*out` is replaced (one value per target, zero until mapped) and
// `*report` reset first.
bool fem_map_field(const CadVec3 *from_nodes, size_t from_count, const FemBoundElement *from_elements,
                   size_t element_count, const double *values, size_t value_count, const CadVec3 *to,
                   size_t to_count, CadDoubles *out, FemMapReport *report);

// The reference coordinates of a physical point within one element, by
// Newton on the isoparametric map. Returns false if it does not converge,
// which for a badly distorted element is possible and is worth knowing
// about rather than accepting a wrong answer from.
//
// Exposed because it is the piece worth testing on its own: everything
// else in this file is bookkeeping around it.
// `nodes` holds `count` positions.
bool fem_inverse_map(FemElementShape shape, const CadVec3 *nodes, size_t count, CadVec3 point,
                     CadVec3 *out_reference, double *out_distance);

// Whether a reference coordinate is inside the reference element, with a
// tolerance in reference units -- which are the same size whatever the
// element's physical size, so the tolerance means the same thing on a
// millimetre part and a metre one.
bool fem_inside_reference(FemElementShape shape, CadVec3 reference, double tolerance);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

namespace fem {

struct MapReport {
    bool ok = false;
    std::string error;
    int inside = 0;
    int extrapolated = 0;
    double worst_distance = 0.0;
};

namespace map_detail {
// C copies of bound elements whose node lists borrow the vectors' storage:
// free only the returned array, while the elements live.
inline FemBoundElement *Elements(const std::vector<BoundElement> &v) {
    FemBoundElement *out = static_cast<FemBoundElement *>(std::malloc((v.size() + 1) * sizeof(FemBoundElement)));
    for (size_t i = 0; i < v.size(); ++i) {
        out[i].shape = static_cast<FemElementShape>(v[i].shape);
        out[i].nodes = FemInts{const_cast<int *>(v[i].nodes.data()), v[i].nodes.size(), 0};
        out[i].material = v[i].material;
    }
    return out;
}
}  // namespace map_detail

inline bool MapField(const std::vector<cad::Vec3d> &from_nodes, const std::vector<BoundElement> &from_elements,
                     const std::vector<double> &values, const std::vector<cad::Vec3d> &to, std::vector<double> *out,
                     MapReport *report) {
    // The elements' node lists are borrowed, so only the array is freed.
    FemBoundElement *elements = map_detail::Elements(from_elements);
    CadDoubles c = {nullptr, 0, 0};
    FemMapReport r;
    fem_map_report_init(&r);
    const bool ok = fem_map_field(reinterpret_cast<const CadVec3 *>(from_nodes.data()), from_nodes.size(), elements,
                                  from_elements.size(), values.data(), values.size(),
                                  reinterpret_cast<const CadVec3 *>(to.data()), to.size(), &c, &r);
    std::free(elements);
    out->assign(c.items, c.items + c.len);
    std::free(c.items);
    *report = MapReport{};
    report->ok = r.ok;
    report->error = mepc::to_std(r.error);
    report->inside = r.inside;
    report->extrapolated = r.extrapolated;
    report->worst_distance = r.worst_distance;
    fem_map_report_free(&r);
    return ok;
}

inline bool InverseMap(ElementShape shape, const std::vector<cad::Vec3d> &nodes, const cad::Vec3d &point,
                       cad::Vec3d *out_reference, double *out_distance) {
    CadVec3 reference = cad::ToC(*out_reference);
    const bool ok = fem_inverse_map(static_cast<FemElementShape>(shape),
                                    reinterpret_cast<const CadVec3 *>(nodes.data()), nodes.size(), cad::ToC(point),
                                    &reference, out_distance);
    *out_reference = cad::FromC(reference);
    return ok;
}

inline bool InsideReference(ElementShape shape, const cad::Vec3d &reference, double tolerance) {
    return fem_inside_reference(static_cast<FemElementShape>(shape), cad::ToC(reference), tolerance);
}

}  // namespace fem
#endif

#endif
