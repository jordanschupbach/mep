#ifndef MEP_FEM_CONTACT_H
#define MEP_FEM_CONTACT_H

#include "fem_study.h"
#include "num_sparse.h"

#include <stdbool.h>
#include <stddef.h>

// Contact (plans/CAD_FEM_PLAN.md Part I.8).
//
// WHAT MAKES CONTACT THE HARDEST PART OF THE PLAN, and why this is the
// easy corner of it. A contact problem is not merely nonlinear, it is
// *non-smooth*: the constraint is an inequality, so the stiffness changes
// discontinuously the instant a node touches, and Newton's quadratic
// convergence assumes a derivative that does not jump. Everything in
// contact -- penalty, Lagrange multipliers, augmentation, active-set
// strategies -- is a way of living with that.
//
// WHAT IS HERE: node-to-surface against a rigid plane, by penalty. A node
// that crosses the plane is pushed back with a force proportional to how
// far it crossed. It is the simplest thing that is genuinely contact, it
// is exactly right in the limit of a large penalty, and its error is
// visible and measurable -- the penetration -- rather than hidden.
//
// WHAT IS NOT, and it is most of the subject: deformable-to-deformable
// contact, where both surfaces move and the pairing has to be found each
// iteration; segment-to-segment mortar, which integrates the constraint
// over the surface rather than sampling it at nodes and is what makes a
// pressure distribution come out smooth; augmented Lagrangian, which
// removes the penetration the penalty leaves; friction, which makes the
// tangent unsymmetric; and self-contact, which needs the search to
// consider a body against itself. Each is listed in the plan and none is
// written.
#ifdef __cplusplus
extern "C" {
#endif

// A rigid obstacle: material may not cross to the negative side of the
// plane through `point` with outward `normal`.
typedef struct FemRigidPlane {
    CadVec3 point;
    CadVec3 normal;  // (0, 0, 1) by default
} FemRigidPlane;

typedef struct FemRigidPlanes {
    FemRigidPlane *items;
    size_t len, cap;
} FemRigidPlanes;

typedef struct FemContactSet {
    FemRigidPlanes planes;
    // The nodes that may touch. Naming them rather than testing every
    // node is not an optimisation: a node on the far side of the body
    // that happens to lie beyond the plane is not in contact, it is
    // somewhere else, and a search that cannot tell the difference is a
    // search that glues the model to the obstacle.
    FemInts nodes;
    // Force per unit penetration. Relative to the largest diagonal of the
    // stiffness, so that the same number means the same thing whatever
    // the model is made of or measured in.
    double penalty_scale;
} FemContactSet;

#define FEM_CONTACT_SET_INIT {{NULL, 0, 0}, {NULL, 0, 0}, 1e3}

void fem_contact_set_free(FemContactSet *c);

// A growable list of matrix entries.
typedef struct FemTriplets {
    NumTriplet *items;
    size_t len, cap;
} FemTriplets;

// Adds the contact force and stiffness at a displacement state. Returns
// how many nodes are touching, which is the active set and is worth
// seeing: a solve whose active set is still changing at the last
// iteration has not converged whatever its residual says. `force` (three
// per node), `tangent` (appended to) and `out_worst_penetration` may each
// be NULL. Reads only the model's nodes.
int fem_add_contact(const FemAnalysisModel *model, const FemContactSet *contact, double penalty,
                    const double *displacement, double *force, FemTriplets *tangent, double *out_worst_penetration);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <vector>

namespace fem {

struct RigidPlane {
    cad::Vec3d point;
    cad::Vec3d normal{0, 0, 1};
};
static_assert(sizeof(RigidPlane) == sizeof(FemRigidPlane), "fem::RigidPlane must match");

struct ContactSet {
    std::vector<RigidPlane> planes;
    std::vector<int> nodes;
    double penalty_scale = 1e3;
};

namespace contact_detail {
// A read-only C view of a contact set, valid while it lives.
inline FemContactSet View(const ContactSet &c) {
    return FemContactSet{
        FemRigidPlanes{reinterpret_cast<FemRigidPlane *>(const_cast<RigidPlane *>(c.planes.data())), c.planes.size(), 0},
        FemInts{const_cast<int *>(c.nodes.data()), c.nodes.size(), 0}, c.penalty_scale};
}
}  // namespace contact_detail

inline int AddContact(const AnalysisModel &model, const ContactSet &contact, double penalty,
                      const std::vector<double> &displacement, std::vector<double> *force,
                      std::vector<num::Triplet> *tangent, double *out_worst_penetration) {
    // Only the nodes are read, so only they are viewed.
    FemAnalysisModel m;
    fem_analysis_model_init(&m);
    m.nodes = CadVec3s{reinterpret_cast<CadVec3 *>(const_cast<cad::Vec3d *>(model.nodes.data())), model.nodes.size(), 0};
    const FemContactSet c = contact_detail::View(contact);
    FemTriplets t = {nullptr, 0, 0};
    const int touching = fem_add_contact(&m, &c, penalty, displacement.data(), force ? force->data() : nullptr,
                                         tangent ? &t : nullptr, out_worst_penetration);
    if (tangent) tangent->insert(tangent->end(), t.items, t.items + t.len);
    std::free(t.items);
    return touching;
}

}  // namespace fem
#endif

#endif
