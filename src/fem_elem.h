#ifndef MEP_FEM_ELEM_H
#define MEP_FEM_ELEM_H

#include "cad_math.h"
#include "cad_nurbs.h"
#include "fem_model.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The element library (plans/CAD_FEM_PLAN.md Part H.1).
//
// Shape functions, their derivatives, quadrature rules and element
// stiffness for every element type the mesher can produce and the shell
// and 2D work will want. Part 0.6's solver had Hex8's shape functions
// written into it directly, which was right for one element and is the
// wrong shape for eleven.
//
// WHAT AN ELEMENT HAS TO GET RIGHT, AND HOW IT IS CHECKED. Almost every
// mistake in an element -- a sign in a derivative, a node in the wrong
// place, a quadrature weight that does not sum to the reference volume --
// produces a solver that runs, converges, and is wrong by ten or twenty
// percent. None of it shows up as a crash. So each element here is held
// to properties that follow from what an element *is*, every one of
// which can be checked without knowing the right answer to any problem:
//
//   * The shape functions sum to one everywhere, so a constant is
//     represented exactly.
//   * Each is one at its own node and zero at the others, so the nodal
//     values are the nodal values.
//   * Their derivatives sum to zero, which is the same statement
//     differentiated, and is what makes rigid-body motion strain-free.
//   * The isoparametric map reproduces a linear field exactly, which is
//     what makes constant strain representable and is the whole content
//     of the patch test.
//   * The quadrature weights sum to the reference element's volume, and
//     the rule integrates polynomials to its stated degree exactly.
//   * The element stiffness matrix is symmetric and has exactly six zero
//     eigenvalues in three dimensions -- three translations and three
//     rotations -- and no more. One too many is a spurious mechanism,
//     which is what reduced integration buys and is worse than the
//     locking it cures.
//
// The last of those is the one worth dwelling on. A rank-deficient
// element does not fail loudly: it produces a solution with a
// zero-energy mode in it, which looks like a plausible deformation and is
// not one.
#ifdef __cplusplus
extern "C" {
#endif

typedef enum FemElementShape {
    // Two-dimensional: plane stress, plane strain, and the shells of
    // Part I when they arrive.
    FEM_SHAPE_TRI3,
    FEM_SHAPE_TRI6,
    FEM_SHAPE_QUAD4,
    FEM_SHAPE_QUAD8,
    // Three-dimensional solids.
    FEM_SHAPE_TET4,
    FEM_SHAPE_TET10,
    FEM_SHAPE_HEX8,
    FEM_SHAPE_HEX20,
    FEM_SHAPE_WEDGE6,
    FEM_SHAPE_WEDGE15,
    FEM_SHAPE_PYR5,
} FemElementShape;

// Every shape, in order, for tests and for anything that wants to sweep
// the library rather than name its members. `*count` gets how many.
const FemElementShape *fem_all_element_shapes(size_t *count);

const char *fem_element_shape_name(FemElementShape shape);
int fem_element_node_count(FemElementShape shape);
// Two or three. A two-dimensional element ignores the third reference
// coordinate and the third component of its node positions.
int fem_element_dimension(FemElementShape shape);

// The nodes' own reference coordinates, three per node whatever the
// dimension, so that one signature serves both. Replaces `*out`'s contents.
void fem_reference_nodes(FemElementShape shape, CadVec3s *out);

// The shape functions and their derivatives with respect to the
// reference coordinates, at one reference point.
//
// `out_n` gets fem_element_node_count values; `out_dn` gets
// fem_element_node_count * 3, row-major by node, with the unused third
// column zero for a two-dimensional element. Both are replaced.
void fem_shape_functions(FemElementShape shape, CadVec3 at, CadDoubles *out_n, CadDoubles *out_dn);

typedef struct FemQuadraturePoint {
    CadVec3 at;
    double weight;
} FemQuadraturePoint;

typedef struct FemQuadraturePoints {
    FemQuadraturePoint *items;
    size_t len, cap;
} FemQuadraturePoints;

// A rule that integrates polynomials of total degree `degree` exactly
// over the reference element. Degree zero asks for the default for the
// shape, which is the lowest that integrates that element's own
// stiffness exactly on an undistorted geometry. `*out` is replaced and
// `*error` cleared first.
//
// Returns false, with a reason, for a degree no rule here reaches --
// rather than quietly returning a lower-order rule, which would turn a
// request for accuracy into a silent loss of it.
bool fem_quadrature(FemElementShape shape, int degree, FemQuadraturePoints *out, Str *error);

// The Jacobian of the map from reference to real coordinates at one
// point: fills `out_dn_xyz` (node-major, three per node) with the shape
// derivatives in real coordinates and returns the determinant. A
// non-positive determinant means the element is turned inside out or
// folded, and the caller is expected to treat that as an error rather
// than as a number. `nodes` holds fem_element_node_count positions and
// `dn_ref` three derivatives per node.
double fem_element_jacobian(FemElementShape shape, const CadVec3 *nodes, const double *dn_ref,
                            CadDoubles *out_dn_xyz);

// How a two-dimensional element treats the third direction. There is no
// sensible default: plane stress is a thin plate free to thin, plane
// strain is a long body that cannot, and the two differ by far more than
// rounding.
typedef enum FemPlaneKind { FEM_PLANE_STRAIN, FEM_PLANE_STRESS } FemPlaneKind;

typedef struct FemElementOptions {
    // Zero means the shape's own default.
    int integration_degree;
    // B-bar: integrate the volumetric part of the strain over the whole
    // element rather than at each point.
    //
    // WHAT IT CURES, AND WHAT IT DOES NOT. As Poisson's ratio approaches
    // a half the material stops being able to change volume, and each
    // quadrature point of each element then imposes its own
    // incompressibility constraint. Count them: a mesh of low-order
    // elements has more such constraints than it has degrees of freedom
    // to satisfy them with, so the only displacement field left is nearly
    // nothing. That is volumetric locking, and it is severe -- at
    // Poisson's ratio 0.4999 a fully integrated mesh can be several times
    // too stiff. B-bar imposes the constraint once per element instead of
    // once per point, which is enough constraints to be right and few
    // enough to be satisfiable.
    //
    // It does *not* cure shear locking, which is a different fault with a
    // similar name: a trilinear hexahedron in bending cannot represent
    // the bending mode without a spurious shear along with it, and
    // averaging the volumetric part does nothing about that. The cure
    // there is incompatible modes or an assumed strain field, and neither
    // is here yet. Reduced integration would cure either and buys a
    // zero-energy mode in exchange, which is worse than what it cures,
    // because a spurious mechanism is not conservative and does not
    // announce itself.
    bool b_bar;
    FemPlaneKind plane;
    // Out-of-plane thickness for a two-dimensional element. Ignored in
    // three dimensions.
    double thickness;
} FemElementOptions;

#define FEM_ELEMENT_OPTIONS_INIT {0, false, FEM_PLANE_STRAIN, 1.0}

// The strain-displacement matrix at one point, from the real-coordinate
// shape derivatives: six rows in three dimensions (Voigt order xx, yy,
// zz, xy, yz, zx), three in two (xx, yy, xy). `out` is row-major,
// rows x (nodes * dimension), and replaced.
void fem_strain_displacement(FemElementShape shape, const double *dn_xyz, CadDoubles *out);

// The constitutive matrix: 6x6 in three dimensions (fem_solve.h's
// fem_constitutive_matrix), 3x3 in two.
void fem_constitutive_matrix_2d(const FemMaterial *material, FemPlaneKind plane, double out[3][3]);

// One element's stiffness matrix, row-major, (nodes * dimension) square,
// replacing `*out`. `*error` is cleared first.
bool fem_element_stiffness(FemElementShape shape, const CadVec3 *nodes, size_t node_count,
                           const FemMaterial *material, const FemElementOptions *options, CadDoubles *out,
                           Str *error);

// The same, given the constitutive matrix directly. Three-dimensional
// only, and the form an orthotropic or temperature-dependent material
// reaches: those have no single modulus and Poisson's ratio to pass, and
// reducing them to one would be inventing a material that is not there.
bool fem_element_stiffness_with(FemElementShape shape, const CadVec3 *nodes, size_t node_count,
                                const double constitutive[6][6], const FemElementOptions *options,
                                CadDoubles *out, Str *error);

// The volume (or area, in two dimensions) the quadrature rule sees. Not
// the same question as the geometric volume for a curved element, and
// that is the point: it is what the stiffness is actually integrated
// over, so it is what a test should compare against.
bool fem_element_volume(FemElementShape shape, const CadVec3 *nodes, size_t node_count,
                        const FemElementOptions *options, double *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdlib>
#include <string>
#include <vector>

namespace fem {

enum class ElementShape {
    Tri3,
    Tri6,
    Quad4,
    Quad8,
    Tet4,
    Tet10,
    Hex8,
    Hex20,
    Wedge6,
    Wedge15,
    Pyr5,
};

struct QuadraturePoint {
    cad::Vec3d at;
    double weight = 0.0;
};
static_assert(sizeof(QuadraturePoint) == sizeof(FemQuadraturePoint), "fem::QuadraturePoint must match");

enum class PlaneKind { Strain, Stress };

struct ElementOptions {
    int integration_degree = 0;
    bool b_bar = false;
    PlaneKind plane = PlaneKind::Strain;
    double thickness = 1.0;
};

namespace elem_detail {
inline FemElementShape C(ElementShape s) { return static_cast<FemElementShape>(s); }
inline FemElementOptions C(const ElementOptions &o) {
    return FemElementOptions{o.integration_degree, o.b_bar,
                             o.plane == PlaneKind::Stress ? FEM_PLANE_STRESS : FEM_PLANE_STRAIN, o.thickness};
}
inline const CadVec3 *C(const std::vector<cad::Vec3d> &v) { return reinterpret_cast<const CadVec3 *>(v.data()); }
// A C copy of a vector, for an output the C side may leave untouched.
inline CadDoubles Give(const std::vector<double> &v) {
    CadDoubles c = {static_cast<double *>(std::malloc((v.size() + 1) * sizeof(double))), v.size(), v.size() + 1};
    for (size_t i = 0; i < v.size(); ++i) c.items[i] = v[i];
    return c;
}
// Moves a C array into a vector, freeing the C one.
template <class T, class A>
inline void Take(A &a, std::vector<T> *out) {
    out->assign(a.items, a.items + a.len);
    std::free(a.items);
}
}  // namespace elem_detail

inline const std::vector<ElementShape> &AllElementShapes() {
    static const std::vector<ElementShape> all = [] {
        size_t n = 0;
        const FemElementShape *shapes = fem_all_element_shapes(&n);
        std::vector<ElementShape> v;
        for (size_t i = 0; i < n; ++i) v.push_back(static_cast<ElementShape>(shapes[i]));
        return v;
    }();
    return all;
}

inline const char *ElementShapeName(ElementShape shape) { return fem_element_shape_name(elem_detail::C(shape)); }
inline int ElementNodeCount(ElementShape shape) { return fem_element_node_count(elem_detail::C(shape)); }
inline int ElementDimension(ElementShape shape) { return fem_element_dimension(elem_detail::C(shape)); }

inline void ReferenceNodes(ElementShape shape, std::vector<cad::Vec3d> *out) {
    CadVec3s c = {nullptr, 0, 0};
    fem_reference_nodes(elem_detail::C(shape), &c);
    out->resize(c.len);
    for (size_t i = 0; i < c.len; ++i) (*out)[i] = cad::FromC(c.items[i]);
    std::free(c.items);
}

inline void ShapeFunctions(ElementShape shape, const cad::Vec3d &at, std::vector<double> *out_n,
                           std::vector<double> *out_dn) {
    CadDoubles n = {nullptr, 0, 0}, dn = {nullptr, 0, 0};
    fem_shape_functions(elem_detail::C(shape), cad::ToC(at), &n, &dn);
    elem_detail::Take(n, out_n);
    elem_detail::Take(dn, out_dn);
}

inline bool Quadrature(ElementShape shape, int degree, std::vector<QuadraturePoint> *out, std::string *error) {
    FemQuadraturePoints c = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_quadrature(elem_detail::C(shape), degree, &c, e.get());
    out->resize(c.len);
    for (size_t i = 0; i < c.len; ++i) (*out)[i] = QuadraturePoint{cad::FromC(c.items[i].at), c.items[i].weight};
    std::free(c.items);
    return ok;
}

inline double ElementJacobian(ElementShape shape, const std::vector<cad::Vec3d> &nodes,
                              const std::vector<double> &dn_ref, std::vector<double> *out_dn_xyz) {
    CadDoubles c = {nullptr, 0, 0};
    const double det = fem_element_jacobian(elem_detail::C(shape), elem_detail::C(nodes), dn_ref.data(), &c);
    elem_detail::Take(c, out_dn_xyz);
    return det;
}

inline void StrainDisplacement(ElementShape shape, const std::vector<double> &dn_xyz, std::vector<double> *out) {
    CadDoubles c = {nullptr, 0, 0};
    fem_strain_displacement(elem_detail::C(shape), dn_xyz.data(), &c);
    elem_detail::Take(c, out);
}

inline void ConstitutiveMatrix2D(const Material &material, PlaneKind plane, double out[3][3]) {
    FemMaterial m = model_detail::ToC(material);
    fem_constitutive_matrix_2d(&m, plane == PlaneKind::Stress ? FEM_PLANE_STRESS : FEM_PLANE_STRAIN, out);
    fem_material_free(&m);
}

inline bool ElementStiffness(ElementShape shape, const std::vector<cad::Vec3d> &nodes, const Material &material,
                             const ElementOptions &options, std::vector<double> *out, std::string *error) {
    FemMaterial m = model_detail::ToC(material);
    const FemElementOptions o = elem_detail::C(options);
    CadDoubles c = elem_detail::Give(*out);
    model_detail::ErrorIO e(error);
    const bool ok =
        fem_element_stiffness(elem_detail::C(shape), elem_detail::C(nodes), nodes.size(), &m, &o, &c, e.get());
    fem_material_free(&m);
    elem_detail::Take(c, out);
    return ok;
}

inline bool ElementStiffness(ElementShape shape, const std::vector<cad::Vec3d> &nodes,
                             const double constitutive[6][6], const ElementOptions &options,
                             std::vector<double> *out, std::string *error) {
    const FemElementOptions o = elem_detail::C(options);
    CadDoubles c = elem_detail::Give(*out);
    model_detail::ErrorIO e(error);
    const bool ok = fem_element_stiffness_with(elem_detail::C(shape), elem_detail::C(nodes), nodes.size(),
                                               constitutive, &o, &c, e.get());
    elem_detail::Take(c, out);
    return ok;
}

inline bool ElementVolume(ElementShape shape, const std::vector<cad::Vec3d> &nodes, const ElementOptions &options,
                          double *out, std::string *error) {
    const FemElementOptions o = elem_detail::C(options);
    model_detail::ErrorIO e(error);
    return fem_element_volume(elem_detail::C(shape), elem_detail::C(nodes), nodes.size(), &o, out, e.get());
}

}  // namespace fem
#endif

#endif
