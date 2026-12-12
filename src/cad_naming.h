#ifndef MEP_CAD_NAMING_H
#define MEP_CAD_NAMING_H

#include "cad_math.h"
#include "cad_topology.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Persistent naming (plans/CAD_FEM_PLAN.md Part B.4).
//
// This is the problem that breaks parametric CAD, and it is worth being
// precise about what it is. A feature history says "fillet that edge" and
// "put a hole through that face". When a dimension changes, the whole
// history replays and produces an entirely new set of topological
// entities -- new ids, possibly a different count, possibly in a
// different order. "That face" has to be found again in the new model,
// and nothing about an integer id survives the rebuild.
//
// No system solves this completely; the literature is clear that it
// cannot be solved completely, because a rebuild can genuinely destroy
// the thing a later feature referred to. What a system can do is:
//
//   * get the common cases right, by recording enough about an entity
//     that it can be recognised rather than merely indexed; and
//   * know when it is unsure, and say so, instead of silently picking the
//     wrong face and quietly moving a hole to the other side of a part.
//
// The second is the design constraint here. Resolving returns AMBIGUOUS
// or LOST as first-class outcomes, and a caller that treats them as
// errors worth surfacing will behave better than one that takes the best
// guess -- which is why there is no "just give me the best match"
// convenience function.
//
// The signature recorded is deliberately redundant: the generating
// feature and role, the kind of geometry, a point that lies on the entity,
// and the features that generated its neighbours. Any one of these can
// survive a rebuild that destroys the others, and the scoring below
// weighs them so that agreement on several outvotes disagreement on one.

#ifdef __cplusplus
extern "C" {
#endif

// What a name records. Built by cad_capture_*_name at the moment an
// entity is created (or selected), and used later against a rebuilt
// model. Owns its role and neighbour list: cad_entity_name_free.
typedef struct CadEntityName {
    // The feature that produced this entity, and its role within that
    // feature. Together these are the strongest signal -- a box's "top"
    // face is the top face after any dimension change.
    int generating_feature;
    Str role;

    // What kind of geometry underlies it. A face that was a cylinder and
    // is now a plane is almost certainly not the same face.
    CadSurfaceKind surface_kind;
    CadCurveKind curve_kind;
    bool is_face;

    // A point on the entity, in model space. Weak on its own -- the whole
    // point of a parametric change is that geometry moves -- but a strong
    // tiebreaker between candidates that are otherwise equal.
    CadVec3 sample_point;
    // The entity's outward direction where that is meaningful (a face's
    // normal at the sample point). Survives scaling, which the point does
    // not.
    CadVec3 sample_direction;

    // Generating features of the entities adjacent to this one, sorted.
    // This is what distinguishes two faces that are alike in every other
    // respect: they have different neighbours.
    CadInts neighbour_features;
    // Counts, as a cheap structural fingerprint.
    int loop_count;
    int edge_count;
} CadEntityName;

// The C++ defaults: feature -1, a plane face, everything else empty.
CadEntityName cad_entity_name_init(void);
void cad_entity_name_free(CadEntityName *name);

typedef enum CadResolveStatus {
    // Exactly one candidate scored well and clearly better than the rest.
    CAD_RESOLVED,
    // Several candidates scored comparably. The reference cannot be
    // honoured without guessing, so the caller is told rather than given
    // a guess.
    CAD_AMBIGUOUS,
    // Nothing scored well enough. The entity the name referred to is most
    // likely gone -- a face consumed by a boolean, an edge that a fillet
    // removed.
    CAD_LOST,
} CadResolveStatus;

typedef struct CadResolveResult {
    CadResolveStatus status;
    CadEntityId entity;
    double score;
    // Every candidate that scored above the acceptance threshold, best
    // first. Populated for AMBIGUOUS so a UI can offer a choice, and for
    // RESOLVED so a caller can see what it beat.
    CadEntityIds candidates;
    CadDoubles scores;
    Str explanation;
} CadResolveResult;

void cad_resolve_result_free(CadResolveResult *result);

typedef struct CadNamingOptions {
    // A candidate must reach this fraction of the maximum possible score
    // to be considered at all.
    double accept_threshold;
    // The best candidate must beat the runner-up by this much (as a
    // fraction of the best score) to count as unambiguous. Set
    // deliberately high: reporting AMBIGUOUS costs a user one click,
    // while resolving wrongly costs them a part that is silently
    // incorrect.
    double dominance_margin;
    CadTolerance tolerance;
} CadNamingOptions;

#define CAD_NAMING_OPTIONS_INIT {0.45, 0.15, CAD_TOLERANCE_INIT}

// Records a name for a face or an edge of the given model.
CadEntityName cad_capture_face_name(const CadModel *model, CadEntityId face, int generating_feature, StrView role);
CadEntityName cad_capture_edge_name(const CadModel *model, CadEntityId edge, int generating_feature, StrView role);

// Finds the entity in `model` that the name refers to. `out` is
// overwritten (not freed first).
void cad_resolve_face(const CadModel *model, const CadEntityName *name, const CadNamingOptions *options,
                      CadResolveResult *out);
void cad_resolve_edge(const CadModel *model, const CadEntityName *name, const CadNamingOptions *options,
                      CadResolveResult *out);

// The neighbour fingerprint of a face name: libstdc++'s
// std::hash<std::string> of the bytes, masked to 31 bits. Fixed to that
// function on every platform, because names are saved in documents.
int cad_naming_name_hash(StrView name);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ structs keep HEAD's members (callers fill and read them, and
// cad_doc.cpp saves them); each call converts them to the C structs and
// runs on one ModelCView of the model.
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

struct EntityName {
    int generating_feature = -1;
    std::string role;
    SurfaceKind surface_kind = SurfaceKind::Plane;
    CurveKind curve_kind = CurveKind::Line;
    bool is_face = true;
    Vec3d sample_point;
    Vec3d sample_direction;
    std::vector<int> neighbour_features;
    int loop_count = 0;
    int edge_count = 0;
};

enum class ResolveStatus { Resolved, Ambiguous, Lost };

struct ResolveResult {
    ResolveStatus status = ResolveStatus::Lost;
    EntityId entity = kNoEntity;
    double score = 0.0;
    std::vector<EntityId> candidates;
    std::vector<double> scores;
    std::string explanation;
};

struct NamingOptions {
    double accept_threshold = 0.45;
    double dominance_margin = 0.15;
    Tolerance tolerance;
};

namespace naming_detail {
// An owned C copy: free with cad_entity_name_free.
inline CadEntityName ToC(const EntityName &n) {
    CadEntityName c = cad_entity_name_init();
    c.generating_feature = n.generating_feature;
    str_set(&c.role, mepc::sv(n.role));
    c.surface_kind = static_cast<CadSurfaceKind>(n.surface_kind);
    c.curve_kind = static_cast<CadCurveKind>(n.curve_kind);
    c.is_face = n.is_face;
    c.sample_point = cad::ToC(n.sample_point);
    c.sample_direction = cad::ToC(n.sample_direction);
    if (!n.neighbour_features.empty()) {
        c.neighbour_features.items = static_cast<int *>(std::malloc(n.neighbour_features.size() * sizeof(int)));
        for (std::size_t i = 0; i < n.neighbour_features.size(); ++i)
            c.neighbour_features.items[i] = n.neighbour_features[i];
        c.neighbour_features.len = c.neighbour_features.cap = n.neighbour_features.size();
    }
    c.loop_count = n.loop_count;
    c.edge_count = n.edge_count;
    return c;
}
inline EntityName FromC(const CadEntityName &c) {
    EntityName n;
    n.generating_feature = c.generating_feature;
    n.role = mepc::to_std(c.role);
    n.surface_kind = static_cast<SurfaceKind>(c.surface_kind);
    n.curve_kind = static_cast<CurveKind>(c.curve_kind);
    n.is_face = c.is_face;
    n.sample_point = cad::FromC(c.sample_point);
    n.sample_direction = cad::FromC(c.sample_direction);
    n.neighbour_features.assign(c.neighbour_features.items, c.neighbour_features.items + c.neighbour_features.len);
    n.loop_count = c.loop_count;
    n.edge_count = c.edge_count;
    return n;
}
inline EntityName Take(CadEntityName c) {
    EntityName n = FromC(c);
    cad_entity_name_free(&c);
    return n;
}
template <class F>
ResolveResult Resolve(const Model &model, const EntityName &name, const NamingOptions &options, F resolve) {
    const ModelCView view(model);
    CadEntityName c = ToC(name);
    const CadNamingOptions o{options.accept_threshold, options.dominance_margin, cad::ToC(options.tolerance)};
    CadResolveResult r;
    resolve(view.get(), &c, &o, &r);
    ResolveResult out;
    out.status = static_cast<ResolveStatus>(r.status);
    out.entity = r.entity;
    out.score = r.score;
    out.candidates.assign(r.candidates.items, r.candidates.items + r.candidates.len);
    out.scores.assign(r.scores.items, r.scores.items + r.scores.len);
    out.explanation = mepc::to_std(r.explanation);
    cad_resolve_result_free(&r);
    cad_entity_name_free(&c);
    return out;
}
}  // namespace naming_detail

inline EntityName CaptureFaceName(const Model &model, EntityId face, int generating_feature, const std::string &role) {
    const ModelCView view(model);
    return naming_detail::Take(cad_capture_face_name(view.get(), face, generating_feature, mepc::sv(role)));
}
inline EntityName CaptureEdgeName(const Model &model, EntityId edge, int generating_feature, const std::string &role) {
    const ModelCView view(model);
    return naming_detail::Take(cad_capture_edge_name(view.get(), edge, generating_feature, mepc::sv(role)));
}
inline ResolveResult ResolveFace(const Model &model, const EntityName &name, const NamingOptions &options = {}) {
    return naming_detail::Resolve(model, name, options, cad_resolve_face);
}
inline ResolveResult ResolveEdge(const Model &model, const EntityName &name, const NamingOptions &options = {}) {
    return naming_detail::Resolve(model, name, options, cad_resolve_edge);
}

}  // namespace cad
#endif

#endif  // MEP_CAD_NAMING_H
