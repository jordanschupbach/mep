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



// What a name records. Built by cad_capture_*_name at the moment an
// entity is created (or selected), and used later against a rebuilt
// model. Owns its role and neighbour list: cad_entity_name_free.
//
// Callers fill and read its fields in place, with value semantics
// through the C init/copy/free.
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

// The defaults: feature -1, a plane face, everything else empty.
void cad_entity_name_init(CadEntityName *name);
/** @brief Frees what `name` owns and leaves it empty (as cad_entity_name_init). */
void cad_entity_name_free(CadEntityName *name);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_entity_name_copy(CadEntityName *dst, const CadEntityName *src);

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

// Records a name for a face or an edge of the given model into `out`,
// which is overwritten (initialised here, not freed first).
void cad_capture_face_name(const CadModel *model, CadEntityId face, int generating_feature, StrView role,
                           CadEntityName *out);
void cad_capture_edge_name(const CadModel *model, CadEntityId edge, int generating_feature, StrView role,
                           CadEntityName *out);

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

#endif  // MEP_CAD_NAMING_H
