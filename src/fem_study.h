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

#endif
