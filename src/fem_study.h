#ifndef MEP_FEM_STUDY_H
#define MEP_FEM_STUDY_H

#include "cad_naming.h"
#include "cad_topology.h"
#include "fem_elem.h"
#include "fem_mesh.h"
#include "fem_model.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The analysis model, bound to topology (plans/CAD_FEM_PLAN.md H.2).
//
// THIS IS THE FEATURE THE WHOLE COUPLING EXISTS FOR. Every mesh-file FEM
// tool in the world attaches its boundary conditions to node numbers,
// because a mesh file is all it has. That works exactly once: change a
// dimension, remesh, and the node numbers mean something else, so every
// constraint and every load has to be picked again by hand. It is the
// single largest cost of using such a tool and it is entirely an
// artefact of where the conditions are attached.
//
// Here a condition is attached to a *named* face or edge of the B-rep --
// a name in the Part B.4 sense, which survives a dimension change
// because it records what generated the face and what it is next to,
// not where it happens to be. Change a dimension, rebuild, remesh, and
// the fixed face is still fixed.
//
// AND WHERE A NAME NO LONGER RESOLVES, THAT IS REPORTED RATHER THAN
// GUESSED AT. A face consumed by a boolean is gone, and a condition on
// it cannot be honoured; two faces that score alike cannot be told
// apart. Both come back named, in a report, because a study that
// silently moved a load onto the wrong face would be worse than one that
// refused to run.
#ifdef __cplusplus
extern "C" {
#endif

// --- Materials ------------------------------------------------------------

// A property that varies with temperature, as a table read by linear
// interpolation and held flat outside its range.
//
// FLAT OUTSIDE, NOT EXTRAPOLATED. A modulus extrapolated past the last
// point in a table goes negative eventually, and a negative modulus is
// not a warning, it is a solver that produces a confident answer of the
// wrong sign. Holding the end value is wrong too, but wrong in a way
// that cannot invert the physics.
typedef struct FemCurvePoint {
    double temperature;
    double value;
} FemCurvePoint;

// The curve is its table of points (owned; array_free / fem_material_curve_free).
typedef struct FemMaterialCurve {
    FemCurvePoint *items;
    size_t len, cap;
} FemMaterialCurve;

// A curve with one point is a constant, which is the common case and
// should not need a table to express.
// Replaces `*out` (freeing what it held).
void fem_material_curve_constant(double value, FemMaterialCurve *out);
void fem_material_curve_free(FemMaterialCurve *c);
double fem_material_curve_at(const FemMaterialCurve *c, double temperature);
// The slope at a temperature: piecewise constant, since the curve is
// piecewise linear, and zero outside the table because the value is
// held flat there. Needed by any Newton iteration on a
// temperature-dependent property -- without it the iteration is a
// fixed point rather than a Newton step, and converges linearly.
double fem_material_curve_slope(const FemMaterialCurve *c, double temperature);
// `*error` is replaced only when this returns false.
bool fem_material_curve_is_valid(const FemMaterialCurve *c, Str *error);

typedef enum FemMaterialKind {
    FEM_MATERIAL_ISOTROPIC,
    // Nine independent constants and a local frame. Wood, laminates,
    // rolled sheet and anything printed have them; treating them as
    // isotropic underestimates deflection along the weak axis by however
    // much the ratio of moduli is.
    FEM_MATERIAL_ORTHOTROPIC,
} FemMaterialKind;

// fem_study_material_init gives HEAD's defaults ("material", isotropic
// structural steel); fem_study_material_free releases the name and curves.
typedef struct FemStudyMaterial {
    Str name;
    FemMaterialKind kind;

    // Isotropic, possibly temperature-dependent.
    FemMaterialCurve youngs_modulus;  // constant 210e9
    FemMaterialCurve poissons_ratio;  // constant 0.3

    // Orthotropic: moduli along the local axes, the three Poisson's
    // ratios and the three shear moduli. The local frame is given by two
    // directions; the third is their cross product.
    double e[3];   // 210e9 each
    double nu[3];  // nu_xy, nu_yz, nu_zx; 0.3 each
    double g[3];   // 80.77e9 each
    CadVec3 axis_x;  // (1, 0, 0)
    CadVec3 axis_y;  // (0, 1, 0)

    double density;  // kg/m^3 (7850)
    // 1/K. A curve for the same reason the modulus is one: it varies with
    // temperature, and over the range a thermal-stress problem covers the
    // variation is not small.
    FemMaterialCurve thermal_expansion;  // constant 1.2e-5
} FemStudyMaterial;

void fem_study_material_init(FemStudyMaterial *m);
void fem_study_material_free(FemStudyMaterial *m);
// Replaces `*dst` (freeing what it held) with a deep copy of `*src`.
void fem_study_material_copy(FemStudyMaterial *dst, const FemStudyMaterial *src);
// The 6x6 constitutive matrix in Voigt order, at a temperature.
// `out` is zeroed first; `*error` is written only when this fails.
bool fem_study_material_constitutive_matrix(const FemStudyMaterial *m, double temperature, double out[6][6],
                                            Str *error);
// The isotropic view, for the parts of the solver that still take one.
// Fails for an orthotropic material rather than averaging it, because
// an averaged orthotropic material is not any material.
bool fem_study_material_as_isotropic(const FemStudyMaterial *m, double temperature, FemMaterial *out, Str *error);

typedef struct FemStudyMaterials {
    FemStudyMaterial *items;
    size_t len, cap;
} FemStudyMaterials;

// --- What a condition is attached to ---------------------------------------

typedef enum FemTargetKind { FEM_TARGET_FACE, FEM_TARGET_EDGE } FemTargetKind;

// Owns its name (fem_target_free).
typedef struct FemTarget {
    FemTargetKind kind;
    // The persistent name, which is what makes this survive a rebuild.
    CadEntityName name;
    // Filled in by binding. Not part of the study: a study saved with a
    // resolved id in it would be a study that had quietly gone back to
    // pointing at a particular build.
    CadEntityId resolved;
} FemTarget;

void fem_target_init(FemTarget *t);
void fem_target_free(FemTarget *t);
void fem_target_copy(FemTarget *dst, const FemTarget *src);

// Captures a target on a face or an edge of the model as it stands.
//
// THE ROLE MUST BE THE ENTITY'S OWN RECORDED NAME, and that is why these
// exist rather than a caller passing a role of its own choosing.
// ResolveFace builds each candidate's name using the candidate face's
// `name` field as its role, so a target captured with any other string
// can never match on that signal -- and the role is a fifth of the whole
// score. Nothing fails when it is wrong; the reference merely resolves
// less certainly, which on a box, whose six faces are alike in every
// other respect, is the difference between resolving and reporting
// ambiguity. It was got wrong here first, and the symptom was a study
// that bound to a block and would not bind to the same block made taller.
// `*out` is replaced (freeing what it held).
void fem_face_target(const CadModel *model, CadEntityId face, int generating_feature, FemTarget *out);
void fem_edge_target(const CadModel *model, CadEntityId edge, int generating_feature, FemTarget *out);

// fem_support_init: "support", fixed in all three axes at zero.
typedef struct FemSupport {
    Str label;
    FemTarget where;
    bool fixed[3];
    double value[3];
} FemSupport;

void fem_support_init(FemSupport *s);
void fem_support_free(FemSupport *s);

typedef enum FemLoadKind {
    // A total force spread over the target, as a consistent load rather
    // than divided equally between its nodes -- see the note on binding.
    FEM_LOAD_FORCE,
    // Pressure, positive into the surface. Pa.
    FEM_LOAD_PRESSURE,
    // Traction: force per unit area, as a vector. Pa.
    FEM_LOAD_TRACTION,
    // Acceleration applied to the whole model, times density. m/s^2.
    FEM_LOAD_GRAVITY,
} FemLoadKind;

// fem_load_init: "load", a force of nothing.
typedef struct FemLoad {
    Str label;
    FemLoadKind kind;
    FemTarget where;  // ignored for FEM_LOAD_GRAVITY
    CadVec3 vector;
    double magnitude;  // pressure only
} FemLoad;

void fem_load_init(FemLoad *l);
void fem_load_free(FemLoad *l);

// A material assigned to a body.
typedef struct FemSection {
    CadEntityId body;
    int material;  // index into FemStudy::materials
} FemSection;

typedef struct FemSections { FemSection *items; size_t len, cap; } FemSections;
typedef struct FemSupports { FemSupport *items; size_t len, cap; } FemSupports;
typedef struct FemLoads { FemLoad *items; size_t len, cap; } FemLoads;

// fem_study_init: "study", empty, at 20 degrees; fem_study_free releases
// everything.
typedef struct FemStudy {
    Str name;
    FemStudyMaterials materials;
    FemSections sections;
    FemSupports supports;
    FemLoads loads;
    double temperature;
    double reference_temperature;
} FemStudy;

void fem_study_init(FemStudy *s);
void fem_study_free(FemStudy *s);

// --- What binding produces -------------------------------------------------

// fem_bound_element_free releases the node list.
typedef struct FemBoundElement {
    FemElementShape shape;
    FemInts nodes;
    int material;
} FemBoundElement;

void fem_bound_element_free(FemBoundElement *e);

typedef struct FemBoundElements {
    FemBoundElement *items;
    size_t len, cap;
} FemBoundElements;

// The analysis model proper: a mesh, materials per element, and every
// condition resolved to nodes and nodal forces. This is what Part H.3's
// assembly consumes.
//
// Part 0.6's FemModel is the narrow ancestor of this and still what
// fem_solve.c takes; it carries Hex8 and nothing else. Retiring it in
// favour of this is H.3's job, because the assembly changes with it.
typedef struct FemAnalysisModel {
    CadVec3s nodes;
    FemBoundElements elements;
    FemStudyMaterials materials;
    FemConstraints constraints;
    FemNodalLoads loads;
    // The uniform temperature, used when `node_temperature` is empty.
    double temperature;
    // A TEMPERATURE PER NODE, WHICH IS WHAT A COUPLING DELIVERS. Empty for
    // an isothermal model. When it is set, each element's constitutive
    // matrix is built at its own mean temperature and the thermal strain is
    // integrated against the field rather than against a constant -- and
    // the difference between those two is the whole of thermal stress,
    // since a uniform temperature on a free body produces none.
    CadDoubles node_temperature;
    // What the model is stress-free at.
    double reference_temperature;
} FemAnalysisModel;

// fem_analysis_model_init: empty, at 20 degrees.
void fem_analysis_model_init(FemAnalysisModel *m);
void fem_analysis_model_free(FemAnalysisModel *m);
double fem_analysis_model_mean_temperature(const FemAnalysisModel *m, const int *nodes, size_t count);
int fem_analysis_model_node_count(const FemAnalysisModel *m);
int fem_analysis_model_element_count(const FemAnalysisModel *m);
CadVec3 fem_analysis_model_total_load(const FemAnalysisModel *m);

// fem_bound_condition_free releases the strings.
typedef struct FemBoundCondition {
    Str label;
    CadResolveStatus status;
    CadEntityId entity;
    int nodes;
    double area;    // for a face target
    CadVec3 force;  // what the load came to, for a load
    Str explanation;
} FemBoundCondition;

typedef struct FemBoundConditions {
    FemBoundCondition *items;
    size_t len, cap;
} FemBoundConditions;

typedef struct FemBindReport {
    bool ok;
    Str error;
    StrList warnings;
    FemBoundConditions conditions;
    int resolved;
    int ambiguous;
    int lost;
} FemBindReport;

void fem_bind_report_init(FemBindReport *r);
void fem_bind_report_free(FemBindReport *r);

// Resolves every condition of `study` against `model`, applies them to
// `mesh`, and writes the analysis model.
//
// Fails, rather than producing a model, when a condition cannot be
// honoured: an unresolved support is a model that is free to fly away,
// and an unresolved load is a model that is not the one that was asked
// for. `options.allow_unresolved` turns those into warnings for a caller
// that would rather see a partial result -- an interactive one, showing
// what is still attached while the user fixes the rest.
typedef struct FemBindOptions {
    CadNamingOptions naming;
    bool allow_unresolved;
} FemBindOptions;

#define FEM_BIND_OPTIONS_INIT {CAD_NAMING_OPTIONS_INIT, false}

// `*out` and `*report` are replaced (freeing what they held).
bool fem_bind_study(const CadModel *model, const FemVolumeMesh *mesh, const FemStudy *study,
                    const FemBindOptions *options, FemAnalysisModel *out, FemBindReport *report);

// The nodes of a mesh that lie on a resolved face or edge. Exposed
// because selecting a set is useful on its own -- highlighting it in the
// viewport is the same question -- and because it is worth testing
// without a study wrapped round it.
// Each replaces `*out`'s contents.
void fem_nodes_on_face(const FemVolumeMesh *mesh, CadEntityId face, FemInts *out);
void fem_nodes_on_edge(const FemVolumeMesh *mesh, CadEntityId edge, FemInts *out);

// The consistent nodal forces of a uniform traction over a face, and the
// area it acted on.
//
// CONSISTENT, NOT DIVIDED EQUALLY. Splitting a face's total force evenly
// between its nodes is wrong wherever the mesh is graded, and wrong in a
// particular way for second-order elements: the correct share for a
// corner node of a quadratic triangle is *negative*. Dividing equally
// there puts the load in the wrong place and the answer is wrong near the
// surface, which is exactly where the stress is read.
// `*out` is cleared and `*out_area` zeroed first. `*error` is written on
// failure, and cleared by the quadrature lookup once a patch is found.
bool fem_face_traction(const FemVolumeMesh *mesh, CadEntityId face, CadVec3 traction, double pressure,
                       FemNodalLoads *out, double *out_area, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// HEAD's structs, unchanged; each call converts to C and back. The
// conversions (study_detail::ToC/FromC) are what the not-yet-converted
// FEM units use to hand these to C.
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace fem {

struct MaterialCurve {
    struct Point {
        double temperature = 0.0;
        double value = 0.0;
    };
    std::vector<Point> points;

    static inline MaterialCurve Constant(double value);
    double At(double temperature) const {
        const FemMaterialCurve v = View();
        return fem_material_curve_at(&v, temperature);
    }
    double Slope(double temperature) const {
        const FemMaterialCurve v = View();
        return fem_material_curve_slope(&v, temperature);
    }
    inline bool IsValid(std::string *error) const;

    // A read-only C view of the table.
    FemMaterialCurve View() const {
        return FemMaterialCurve{reinterpret_cast<FemCurvePoint *>(const_cast<Point *>(points.data())), points.size(), 0};
    }
};
static_assert(sizeof(MaterialCurve::Point) == sizeof(FemCurvePoint), "fem::MaterialCurve::Point must match");

enum class MaterialKind {
    Isotropic,
    Orthotropic,
};

struct StudyMaterial {
    std::string name = "material";
    MaterialKind kind = MaterialKind::Isotropic;
    MaterialCurve youngs_modulus = MaterialCurve::Constant(210e9);
    MaterialCurve poissons_ratio = MaterialCurve::Constant(0.3);
    double e[3] = {210e9, 210e9, 210e9};
    double nu[3] = {0.3, 0.3, 0.3};  // nu_xy, nu_yz, nu_zx
    double g[3] = {80.77e9, 80.77e9, 80.77e9};
    cad::Vec3d axis_x{1, 0, 0};
    cad::Vec3d axis_y{0, 1, 0};
    double density = 7850.0;  // kg/m^3
    MaterialCurve thermal_expansion = MaterialCurve::Constant(1.2e-5);

    inline bool ConstitutiveMatrix(double temperature, double out[6][6], std::string *error) const;
    inline bool AsIsotropic(double temperature, Material *out, std::string *error) const;
};

enum class TargetKind { Face, Edge };

struct Target {
    TargetKind kind = TargetKind::Face;
    cad::EntityName name;
    cad::EntityId resolved = cad::kNoEntity;
};

struct Support {
    std::string label = "support";
    Target where;
    bool fixed[3] = {true, true, true};
    double value[3] = {0.0, 0.0, 0.0};
};

enum class LoadKind {
    Force,
    Pressure,
    Traction,
    Gravity,
};

struct Load {
    std::string label = "load";
    LoadKind kind = LoadKind::Force;
    Target where;  // ignored for Gravity
    cad::Vec3d vector;
    double magnitude = 0.0;  // pressure only
};

struct Section {
    cad::EntityId body = cad::kNoEntity;
    int material = 0;  // index into Study::materials
};

struct Study {
    std::string name = "study";
    std::vector<StudyMaterial> materials;
    std::vector<Section> sections;
    std::vector<Support> supports;
    std::vector<Load> loads;
    double temperature = 20.0;
    double reference_temperature = 20.0;
};

struct BoundElement {
    ElementShape shape = ElementShape::Tet4;
    std::vector<int> nodes;
    int material = 0;
};

struct AnalysisModel {
    std::vector<cad::Vec3d> nodes;
    std::vector<BoundElement> elements;
    std::vector<StudyMaterial> materials;
    std::vector<Constraint> constraints;
    std::vector<NodalLoad> loads;
    double temperature = 20.0;
    std::vector<double> node_temperature;
    double reference_temperature = 20.0;

    inline double MeanTemperature(const std::vector<int> &nodes) const;

    int NodeCount() const { return static_cast<int>(nodes.size()); }
    int ElementCount() const { return static_cast<int>(elements.size()); }
    inline cad::Vec3d TotalLoad() const;
};

struct BoundCondition {
    std::string label;
    cad::ResolveStatus status = cad::ResolveStatus::Lost;
    cad::EntityId entity = cad::kNoEntity;
    int nodes = 0;
    double area = 0.0;  // for a face target
    cad::Vec3d force;   // what the load came to, for a load
    std::string explanation;
};

struct BindReport {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
    std::vector<BoundCondition> conditions;
    int resolved = 0;
    int ambiguous = 0;
    int lost = 0;
};

struct BindOptions {
    cad::NamingOptions naming;
    bool allow_unresolved = false;
};

namespace study_detail {
template <class T, class A>
inline void Fill(A *a, const std::vector<T> &v) {
    a->items = static_cast<decltype(a->items)>(std::malloc((v.size() + 1) * sizeof(*a->items)));
    a->len = v.size();
    a->cap = v.size() + 1;
    for (size_t i = 0; i < v.size(); ++i) std::memcpy(static_cast<void *>(&a->items[i]), &v[i], sizeof(*a->items));
}
template <class T, class A>
inline void Read(std::vector<T> *v, const A &a) {
    v->resize(a.len);
    for (size_t i = 0; i < a.len; ++i) std::memcpy(static_cast<void *>(&(*v)[i]), &a.items[i], sizeof(T));
}
inline FemMaterialCurve ToC(const MaterialCurve &c) {
    FemMaterialCurve out;
    Fill(&out, c.points);
    return out;
}
inline MaterialCurve FromC(const FemMaterialCurve &c) {
    MaterialCurve out;
    Read(&out.points, c);
    return out;
}
// Owned C copies (free with the matching fem_*_free).
inline void ToC(const StudyMaterial &m, FemStudyMaterial *c) {
    c->name = str_from(mepc::sv(m.name));
    c->kind = m.kind == MaterialKind::Orthotropic ? FEM_MATERIAL_ORTHOTROPIC : FEM_MATERIAL_ISOTROPIC;
    c->youngs_modulus = ToC(m.youngs_modulus);
    c->poissons_ratio = ToC(m.poissons_ratio);
    for (int i = 0; i < 3; ++i) {
        c->e[i] = m.e[i];
        c->nu[i] = m.nu[i];
        c->g[i] = m.g[i];
    }
    c->axis_x = cad::ToC(m.axis_x);
    c->axis_y = cad::ToC(m.axis_y);
    c->density = m.density;
    c->thermal_expansion = ToC(m.thermal_expansion);
}
inline StudyMaterial FromC(const FemStudyMaterial &c) {
    StudyMaterial m;
    m.name = mepc::to_std(c.name);
    m.kind = c.kind == FEM_MATERIAL_ORTHOTROPIC ? MaterialKind::Orthotropic : MaterialKind::Isotropic;
    m.youngs_modulus = FromC(c.youngs_modulus);
    m.poissons_ratio = FromC(c.poissons_ratio);
    for (int i = 0; i < 3; ++i) {
        m.e[i] = c.e[i];
        m.nu[i] = c.nu[i];
        m.g[i] = c.g[i];
    }
    m.axis_x = cad::FromC(c.axis_x);
    m.axis_y = cad::FromC(c.axis_y);
    m.density = c.density;
    m.thermal_expansion = FromC(c.thermal_expansion);
    return m;
}
inline void ToC(const std::vector<StudyMaterial> &v, FemStudyMaterials *c) {
    c->items = static_cast<FemStudyMaterial *>(std::malloc((v.size() + 1) * sizeof(FemStudyMaterial)));
    c->len = v.size();
    c->cap = v.size() + 1;
    for (size_t i = 0; i < v.size(); ++i) ToC(v[i], &c->items[i]);
}
inline void FromC(const FemStudyMaterials &c, std::vector<StudyMaterial> *v) {
    v->clear();
    for (size_t i = 0; i < c.len; ++i) v->push_back(FromC(c.items[i]));
}
inline void ToC(const Target &t, FemTarget *c) {
    c->kind = t.kind == TargetKind::Edge ? FEM_TARGET_EDGE : FEM_TARGET_FACE;
    cad_entity_name_copy(&c->name, &t.name);  // c->name may be uninitialised
    c->resolved = t.resolved;
}
inline Target FromC(const FemTarget &c) {
    Target t;
    t.kind = c.kind == FEM_TARGET_EDGE ? TargetKind::Edge : TargetKind::Face;
    t.name = c.name;
    t.resolved = c.resolved;
    return t;
}
inline void ToC(const Study &s, FemStudy *c) {
    fem_study_init(c);
    str_set(&c->name, mepc::sv(s.name));
    ToC(s.materials, &c->materials);
    Fill(&c->sections, s.sections);
    c->supports.items = static_cast<FemSupport *>(std::malloc((s.supports.size() + 1) * sizeof(FemSupport)));
    c->supports.len = s.supports.size();
    c->supports.cap = s.supports.size() + 1;
    for (size_t i = 0; i < s.supports.size(); ++i) {
        FemSupport *out = &c->supports.items[i];
        out->label = str_from(mepc::sv(s.supports[i].label));
        ToC(s.supports[i].where, &out->where);
        for (int a = 0; a < 3; ++a) {
            out->fixed[a] = s.supports[i].fixed[a];
            out->value[a] = s.supports[i].value[a];
        }
    }
    c->loads.items = static_cast<FemLoad *>(std::malloc((s.loads.size() + 1) * sizeof(FemLoad)));
    c->loads.len = s.loads.size();
    c->loads.cap = s.loads.size() + 1;
    for (size_t i = 0; i < s.loads.size(); ++i) {
        FemLoad *out = &c->loads.items[i];
        out->label = str_from(mepc::sv(s.loads[i].label));
        out->kind = static_cast<FemLoadKind>(s.loads[i].kind);
        ToC(s.loads[i].where, &out->where);
        out->vector = cad::ToC(s.loads[i].vector);
        out->magnitude = s.loads[i].magnitude;
    }
    c->temperature = s.temperature;
    c->reference_temperature = s.reference_temperature;
}
static_assert(sizeof(Section) == sizeof(FemSection), "fem::Section must match");
// An owned C copy of an AnalysisModel (fem_analysis_model_free).
inline void ToC(const AnalysisModel &m, FemAnalysisModel *c) {
    fem_analysis_model_init(c);
    Fill(&c->nodes, m.nodes);
    c->elements.items = static_cast<FemBoundElement *>(std::malloc((m.elements.size() + 1) * sizeof(FemBoundElement)));
    c->elements.len = m.elements.size();
    c->elements.cap = m.elements.size() + 1;
    for (size_t i = 0; i < m.elements.size(); ++i) {
        FemBoundElement *out = &c->elements.items[i];
        out->shape = static_cast<FemElementShape>(m.elements[i].shape);
        Fill(&out->nodes, m.elements[i].nodes);
        out->material = m.elements[i].material;
    }
    ToC(m.materials, &c->materials);
    Fill(&c->constraints, m.constraints);
    Fill(&c->loads, m.loads);
    c->temperature = m.temperature;
    Fill(&c->node_temperature, m.node_temperature);
    c->reference_temperature = m.reference_temperature;
}
inline void FromC(const FemAnalysisModel &c, AnalysisModel *m) {
    Read(&m->nodes, c.nodes);
    m->elements.resize(c.elements.len);
    for (size_t i = 0; i < c.elements.len; ++i) {
        m->elements[i].shape = static_cast<ElementShape>(c.elements.items[i].shape);
        Read(&m->elements[i].nodes, c.elements.items[i].nodes);
        m->elements[i].material = c.elements.items[i].material;
    }
    FromC(c.materials, &m->materials);
    Read(&m->constraints, c.constraints);
    Read(&m->loads, c.loads);
    m->temperature = c.temperature;
    Read(&m->node_temperature, c.node_temperature);
    m->reference_temperature = c.reference_temperature;
}
// An owned C copy, released on destruction: for handing an AnalysisModel to C.
class AnalysisModelC {
public:
    explicit AnalysisModelC(const AnalysisModel &m) { ToC(m, &c_); }
    ~AnalysisModelC() { fem_analysis_model_free(&c_); }
    AnalysisModelC(const AnalysisModelC &) = delete;
    AnalysisModelC &operator=(const AnalysisModelC &) = delete;
    const FemAnalysisModel *get() const { return &c_; }
    FemAnalysisModel *mut() { return &c_; }

private:
    FemAnalysisModel c_;
};
inline void FromC(const FemBindReport &c, BindReport *r) {
    r->ok = c.ok;
    r->error = mepc::to_std(c.error);
    r->warnings = mepc::to_std(c.warnings);
    r->conditions.clear();
    for (size_t i = 0; i < c.conditions.len; ++i) {
        const FemBoundCondition &in = c.conditions.items[i];
        BoundCondition out;
        out.label = mepc::to_std(in.label);
        out.status = static_cast<cad::ResolveStatus>(in.status);
        out.entity = in.entity;
        out.nodes = in.nodes;
        out.area = in.area;
        out.force = cad::FromC(in.force);
        out.explanation = mepc::to_std(in.explanation);
        r->conditions.push_back(out);
    }
    r->resolved = c.resolved;
    r->ambiguous = c.ambiguous;
    r->lost = c.lost;
}
inline std::vector<int> TakeInts(FemInts &v) {
    std::vector<int> out(v.items, v.items + v.len);
    std::free(v.items);
    return out;
}
}  // namespace study_detail

inline MaterialCurve MaterialCurve::Constant(double value) {
    MaterialCurve out;
    out.points.push_back({0.0, value});
    return out;
}

inline bool MaterialCurve::IsValid(std::string *error) const {
    const FemMaterialCurve v = View();
    model_detail::ErrorIO e(error);
    return fem_material_curve_is_valid(&v, e.get());
}

inline bool StudyMaterial::ConstitutiveMatrix(double temperature, double out[6][6], std::string *error) const {
    FemStudyMaterial c;
    study_detail::ToC(*this, &c);
    model_detail::ErrorIO err(error);
    const bool ok = fem_study_material_constitutive_matrix(&c, temperature, out, err.get());
    fem_study_material_free(&c);
    return ok;
}

inline bool StudyMaterial::AsIsotropic(double temperature, Material *out, std::string *error) const {
    FemStudyMaterial c;
    study_detail::ToC(*this, &c);
    FemMaterial m = model_detail::ToC(*out);
    model_detail::ErrorIO err(error);
    const bool ok = fem_study_material_as_isotropic(&c, temperature, &m, err.get());
    *out = model_detail::FromC(m);
    fem_material_free(&m);
    fem_study_material_free(&c);
    return ok;
}

inline Target FaceTarget(const cad::Model &model, cad::EntityId face, int generating_feature = 1) {
    const cad::ModelCView view(model);
    FemTarget c;
    fem_target_init(&c);
    fem_face_target(view.get(), face, generating_feature, &c);
    Target out = study_detail::FromC(c);
    fem_target_free(&c);
    return out;
}

inline Target EdgeTarget(const cad::Model &model, cad::EntityId edge, int generating_feature = 1) {
    const cad::ModelCView view(model);
    FemTarget c;
    fem_target_init(&c);
    fem_edge_target(view.get(), edge, generating_feature, &c);
    Target out = study_detail::FromC(c);
    fem_target_free(&c);
    return out;
}

inline double AnalysisModel::MeanTemperature(const std::vector<int> &of) const {
    if (node_temperature.empty() || of.empty()) return temperature;
    // Only the temperatures are read: a view of them is all C needs.
    FemAnalysisModel c;
    fem_analysis_model_init(&c);
    c.temperature = temperature;
    c.node_temperature = CadDoubles{const_cast<double *>(node_temperature.data()), node_temperature.size(), 0};
    return fem_analysis_model_mean_temperature(&c, of.data(), of.size());
}

inline cad::Vec3d AnalysisModel::TotalLoad() const {
    FemAnalysisModel c;
    fem_analysis_model_init(&c);
    c.loads = FemNodalLoads{reinterpret_cast<FemNodalLoad *>(const_cast<NodalLoad *>(loads.data())), loads.size(), 0};
    return cad::FromC(fem_analysis_model_total_load(&c));
}

inline bool BindStudy(const cad::Model &model, const VolumeMesh &mesh, const Study &study, const BindOptions &options,
                      AnalysisModel *out, BindReport *report) {
    const cad::ModelCView view(model);
    const FemVolumeMesh m = mesh_detail::View(mesh);
    FemStudy s;
    study_detail::ToC(study, &s);
    const FemBindOptions o = {
        CadNamingOptions{options.naming.accept_threshold, options.naming.dominance_margin,
                         cad::ToC(options.naming.tolerance)},
        options.allow_unresolved};
    FemAnalysisModel a;
    fem_analysis_model_init(&a);
    FemBindReport r;
    fem_bind_report_init(&r);
    const bool ok = fem_bind_study(view.get(), &m, &s, &o, &a, &r);
    *out = AnalysisModel{};
    study_detail::FromC(a, out);
    *report = BindReport{};
    study_detail::FromC(r, report);
    fem_analysis_model_free(&a);
    fem_bind_report_free(&r);
    fem_study_free(&s);
    return ok;
}

inline std::vector<int> NodesOnFace(const VolumeMesh &mesh, cad::EntityId face) {
    const FemVolumeMesh m = mesh_detail::View(mesh);
    FemInts out = {nullptr, 0, 0};
    fem_nodes_on_face(&m, face, &out);
    return study_detail::TakeInts(out);
}

inline std::vector<int> NodesOnEdge(const VolumeMesh &mesh, cad::EntityId edge) {
    const FemVolumeMesh m = mesh_detail::View(mesh);
    FemInts out = {nullptr, 0, 0};
    fem_nodes_on_edge(&m, edge, &out);
    return study_detail::TakeInts(out);
}

inline bool FaceTraction(const VolumeMesh &mesh, cad::EntityId face, const cad::Vec3d &traction, double pressure,
                         std::vector<NodalLoad> *out, double *out_area, std::string *error) {
    const FemVolumeMesh m = mesh_detail::View(mesh);
    FemNodalLoads loads = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_face_traction(&m, face, cad::ToC(traction), pressure, &loads, out_area, e.get());
    study_detail::Read(out, loads);
    std::free(loads.items);
    return ok;
}

}  // namespace fem
#endif

#endif
