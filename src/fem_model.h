#ifndef MEP_FEM_MODEL_H
#define MEP_FEM_MODEL_H

#include "cad_math.h"
#include "cad_nurbs.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The finite-element analysis model (plans/CAD_FEM_PLAN.md Parts 0.6 and
// H.2), and the JSON encoding the mep-fem solver process reads it through.
//
// This is deliberately the *narrow* version of what Part H.2 eventually
// describes. The full model binds every boundary condition to a CAD face,
// edge or vertex id resolved through persistent naming, so that editing a
// dimension and remeshing re-applies the constraints automatically -- that
// is the whole argument for coupling the two halves. None of that exists
// yet: there is no B-rep to name and no mesher to remesh with. So the
// conditions here attach to node indices, which is what a mesh alone can
// offer, and the topology binding is layered on top later rather than
// retrofitted into the solver. The solver never needs to know the
// difference: by the time a model reaches it, every condition has been
// resolved to nodes either way.

// Only one element type so far. Hex8 rather than Tet4 for the first pass
// because a structured box mesh is trivially hexahedral, and because Tet4
// is the worst-behaved element in the library for bending -- starting
// with it would have made the cantilever check below look like a solver
// bug rather than the known stiffness of a linear tetrahedron.
typedef enum FemElementType { FEM_ELEMENT_HEX8 } FemElementType;

// Node ordering for Hex8 follows the standard isoparametric convention:
// nodes 0-3 are the -zeta face counter-clockwise seen from +zeta, nodes
// 4-7 the +zeta face in the same rotational order. Every shape function
// in fem_solve.c is written against this, and a mesh that violates it
// produces inverted elements rather than wrong-but-plausible answers --
// which is why fem_model_validate checks element Jacobians.
typedef struct FemElement {
    FemElementType type;
    int nodes[8];
} FemElement;

// Isotropic linear elastic material. Young's modulus and Poisson's ratio
// are the inputs a person has; Lame parameters are derived where needed.
// `density` is unused by a static solve and carried anyway, because modal
// analysis (Part I.4) needs it and a model file that loses it on a
// round-trip would be a nuisance to re-specify.
//
// fem_material_init gives "default" structural steel; fem_material_free
// releases the name.
typedef struct FemMaterial {
    Str name;
    double youngs_modulus;  // Pa (structural steel: 210e9)
    double poissons_ratio;  // 0.3
    double density;         // kg/m^3 (7850)
} FemMaterial;

void fem_material_init(FemMaterial *m);
void fem_material_free(FemMaterial *m);

// Poisson's ratio must be in (-1, 0.5): at exactly 0.5 the material is
// incompressible and the isotropic constitutive matrix is singular,
// which is a real modelling situation (rubber) needing a mixed
// formulation rather than a value this solver can accept.
// `*error` is replaced only when this returns false.
bool fem_material_is_valid(const FemMaterial *m, Str *error);

// A prescribed displacement on one node. Each axis is independently free
// or fixed; a fixed axis holds `value` (usually zero, but a prescribed
// non-zero displacement is how a "move this face by 1 mm" load case is
// expressed, so it is supported from the start).
typedef struct FemConstraint {
    int node;
    bool fixed[3];
    double value[3];
} FemConstraint;

typedef struct FemNodalLoad {
    int node;
    CadVec3 force;  // N
} FemNodalLoad;

typedef struct FemElements {
    FemElement *items;
    size_t len, cap;
} FemElements;

typedef struct FemConstraints {
    FemConstraint *items;
    size_t len, cap;
} FemConstraints;

typedef struct FemNodalLoads {
    FemNodalLoad *items;
    size_t len, cap;
} FemNodalLoads;

typedef struct FemInts {
    int *items;
    size_t len, cap;
} FemInts;

// The model. fem_model_init gives an empty one with the default material;
// fem_model_free releases every array. A model whose arrays have cap == 0
// but items != NULL is a borrowed view (built over arrays the caller
// owns): read it, never free or grow it.
typedef struct FemModel {
    CadVec3s nodes;
    FemElements elements;
    FemMaterial material;
    FemConstraints constraints;
    FemNodalLoads loads;
} FemModel;

void fem_model_init(FemModel *m);
void fem_model_free(FemModel *m);

int fem_model_node_count(const FemModel *m);
int fem_model_element_count(const FemModel *m);
// Three translational degrees of freedom per node; DOF index for node
// n's axis a is 3n+a throughout the solver.
int fem_model_dof_count(const FemModel *m);

// Structural checks that are cheap and catch the mistakes that would
// otherwise surface as a singular matrix or a nonsensical answer:
// out-of-range node references, degenerate or inverted elements
// (negative Jacobian anywhere in the element), an invalid material,
// and the absence of any constraint at all. Returns false with a
// description; never modifies the model.
bool fem_model_validate(const FemModel *m, Str *error);

CadBox3 fem_model_bounding_box(const FemModel *m);

// Generates a structured hexahedral mesh of an axis-aligned box: the
// "hardcode a box" half of Part 0.6's vertical slice, and genuinely
// useful afterwards as the reference mesh every solver check in Part H is
// written against (a structured mesh has no mesher bugs in it, so a
// failure is unambiguously the solver's).
//
// `divisions` is the element count along each axis, each at least 1.
// Nodes are generated in x-fastest order, so node (i,j,k) is at index
// i + (nx+1)*(j + (ny+1)*k) -- callers pick boundary node sets by walking
// that indexing rather than by searching coordinates. `*out` is replaced
// (freeing what it held); the material is copied.
void fem_make_box_mesh(CadVec3 min_corner, CadVec3 size, const int divisions[3], const FemMaterial *material,
                       FemModel *out);

// Node indices on one face of a box mesh built by fem_make_box_mesh,
// selected by axis (0/1/2) and side (false = minimum, true = maximum),
// appended to `out`. The stand-in for real topology-based selection
// (Part H.2) that keeps the vertical slice honest: a caller says "the
// x = 0 face", not "nodes 0 through 24".
void fem_box_mesh_face_nodes(const int divisions[3], int axis, bool max_side, FemInts *out);

// JSON encoding, the wire format between the editor and the mep-fem
// process. Text rather than a packed binary format: a solve request for a
// mesh of any size this pass produces is well under a megabyte, and being
// able to read a failing request by eye is worth more than the bytes.
// fem_model_to_json appends to `out`; fem_model_from_json replaces `*out`
// (freeing what it held) only on success.
void fem_model_to_json(const FemModel *m, Str *out);
bool fem_model_from_json(StrView text, FemModel *out, Str *error);

#endif
