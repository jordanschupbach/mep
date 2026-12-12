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

#ifdef __cplusplus
extern "C" {
#endif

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
// but items != NULL is a borrowed view (the C++ shim builds those over its
// vectors): read it, never free or grow it.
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <array>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace fem {

enum class ElementType { Hex8 };

struct Element {
    ElementType type = ElementType::Hex8;
    std::array<int, 8> nodes{};
};

struct Material {
    std::string name = "default";
    double youngs_modulus = 210e9;  // Pa (structural steel)
    double poissons_ratio = 0.3;
    double density = 7850.0;  // kg/m^3

    bool IsValid(std::string *error) const;
};

struct Constraint {
    int node = 0;
    bool fixed[3] = {false, false, false};
    double value[3] = {0.0, 0.0, 0.0};
};

struct NodalLoad {
    int node = 0;
    cad::Vec3d force;  // N
};

// Shared layouts: a C view of a Model points straight into its vectors.
static_assert(sizeof(Element) == sizeof(FemElement) && offsetof(Element, nodes) == offsetof(FemElement, nodes) &&
                  sizeof(ElementType) == sizeof(FemElementType),
              "fem::Element must match FemElement");
static_assert(sizeof(Constraint) == sizeof(FemConstraint) && offsetof(Constraint, fixed) == offsetof(FemConstraint, fixed) &&
                  offsetof(Constraint, value) == offsetof(FemConstraint, value),
              "fem::Constraint must match FemConstraint");
static_assert(sizeof(NodalLoad) == sizeof(FemNodalLoad) && offsetof(NodalLoad, force) == offsetof(FemNodalLoad, force),
              "fem::NodalLoad must match FemNodalLoad");

struct Model {
    std::vector<cad::Vec3d> nodes;
    std::vector<Element> elements;
    Material material;
    std::vector<Constraint> constraints;
    std::vector<NodalLoad> loads;

    int NodeCount() const { return static_cast<int>(nodes.size()); }
    int ElementCount() const { return static_cast<int>(elements.size()); }
    int DofCount() const { return NodeCount() * 3; }

    bool Validate(std::string *error) const;
    cad::Box3d BoundingBox() const;
};

namespace model_detail {
template <class C, class T>
inline C *Cast(const std::vector<T> &v) {
    return reinterpret_cast<C *>(const_cast<T *>(v.data()));
}
// A C copy of a Material (the caller frees it with fem_material_free).
inline FemMaterial ToC(const Material &m) {
    return FemMaterial{str_from(mepc::sv(m.name)), m.youngs_modulus, m.poissons_ratio, m.density};
}
inline Material FromC(const FemMaterial &m) {
    Material out;
    out.name = mepc::to_std(m.name);
    out.youngs_modulus = m.youngs_modulus;
    out.poissons_ratio = m.poissons_ratio;
    out.density = m.density;
    return out;
}
// A read-only C view of a Model, valid while this and the model live.
struct ModelView {
    FemModel c;
    explicit ModelView(const Model &m) {
        c.nodes = CadVec3s{Cast<CadVec3>(m.nodes), m.nodes.size(), 0};
        c.elements = FemElements{Cast<FemElement>(m.elements), m.elements.size(), 0};
        c.material = ToC(m.material);
        c.constraints = FemConstraints{Cast<FemConstraint>(m.constraints), m.constraints.size(), 0};
        c.loads = FemNodalLoads{Cast<FemNodalLoad>(m.loads), m.loads.size(), 0};
    }
    ~ModelView() { fem_material_free(&c.material); }
    ModelView(const ModelView &) = delete;
    ModelView &operator=(const ModelView &) = delete;
    const FemModel *get() const { return &c; }
};
// Moves a C model into a Model, freeing the C one.
inline Model Take(FemModel &m) {
    Model out;
    out.nodes.resize(m.nodes.len);
    for (size_t i = 0; i < m.nodes.len; ++i) out.nodes[i] = cad::FromC(m.nodes.items[i]);
    out.elements.resize(m.elements.len);
    for (size_t i = 0; i < m.elements.len; ++i)
        for (int n = 0; n < 8; ++n) out.elements[i].nodes[static_cast<size_t>(n)] = m.elements.items[i].nodes[n];
    out.material = FromC(m.material);
    out.constraints.resize(m.constraints.len);
    for (size_t i = 0; i < m.constraints.len; ++i) {
        const FemConstraint &c = m.constraints.items[i];
        out.constraints[i].node = c.node;
        for (int a = 0; a < 3; ++a) {
            out.constraints[i].fixed[a] = c.fixed[a];
            out.constraints[i].value[a] = c.value[a];
        }
    }
    out.loads.resize(m.loads.len);
    for (size_t i = 0; i < m.loads.len; ++i) {
        out.loads[i].node = m.loads.items[i].node;
        out.loads[i].force = cad::FromC(m.loads.items[i].force);
    }
    fem_model_free(&m);
    return out;
}
// An error string passed through a C call: the C side sees the current
// text and its writes (or the lack of them) come back, so "left untouched"
// stays exactly that.
class ErrorIO {
public:
    explicit ErrorIO(std::string *out) : s_(str_from(mepc::sv(out ? *out : std::string()))), out_(out) {}
    ~ErrorIO() {
        if (out_) *out_ = mepc::to_std(s_);
        str_free(&s_);
    }
    ErrorIO(const ErrorIO &) = delete;
    ErrorIO &operator=(const ErrorIO &) = delete;
    Str *get() { return &s_; }

private:
    Str s_;
    std::string *out_;
};
inline bool Fail(bool ok, Str &e, std::string *error) {
    if (!ok) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
}  // namespace model_detail

inline bool Material::IsValid(std::string *error) const {
    FemMaterial c = model_detail::ToC(*this);
    Str e = STR_INIT;
    const bool ok = fem_material_is_valid(&c, &e);
    fem_material_free(&c);
    return model_detail::Fail(ok, e, error);
}

inline bool Model::Validate(std::string *error) const {
    const model_detail::ModelView v(*this);
    Str e = STR_INIT;
    return model_detail::Fail(fem_model_validate(v.get(), &e), e, error);
}

inline cad::Box3d Model::BoundingBox() const {
    const model_detail::ModelView v(*this);
    return cad::FromC(fem_model_bounding_box(v.get()));
}

inline Model MakeBoxMesh(const cad::Vec3d &min_corner, const cad::Vec3d &size, const std::array<int, 3> &divisions,
                         const Material &material) {
    FemMaterial m = model_detail::ToC(material);
    FemModel out;
    fem_model_init(&out);
    fem_make_box_mesh(cad::ToC(min_corner), cad::ToC(size), divisions.data(), &m, &out);
    fem_material_free(&m);
    return model_detail::Take(out);
}

inline std::vector<int> BoxMeshFaceNodes(const std::array<int, 3> &divisions, int axis, bool max_side) {
    FemInts out = {nullptr, 0, 0};
    fem_box_mesh_face_nodes(divisions.data(), axis, max_side, &out);
    std::vector<int> result(out.items, out.items + out.len);
    std::free(out.items);
    return result;
}

inline std::string ModelToJson(const Model &model) {
    const model_detail::ModelView v(model);
    Str out = STR_INIT;
    fem_model_to_json(v.get(), &out);
    return mepc::take_std(out);
}

inline bool ModelFromJson(const std::string &text, Model *out, std::string *error) {
    FemModel m;
    fem_model_init(&m);
    Str e = STR_INIT;
    const bool ok = fem_model_from_json(mepc::sv(text), &m, &e);
    if (ok) *out = model_detail::Take(m);
    else fem_model_free(&m);
    return model_detail::Fail(ok, e, error);
}

}  // namespace fem
#endif

#endif
