#include "cad_naming.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

// Weights for each piece of evidence. Chosen so that no single signal can
// resolve a name by itself: the generating feature and role together are
// worth less than the acceptance threshold, so a rebuild that keeps the
// role but produces geometry of a different kind in a different place
// will not resolve. That is deliberate -- the failure mode worth avoiding
// is confident wrongness.
#define WEIGHT_FEATURE 0.25
#define WEIGHT_ROLE 0.20
#define WEIGHT_KIND 0.15
#define WEIGHT_NEIGHBOURS 0.20
#define WEIGHT_DIRECTION 0.12
#define WEIGHT_POINT 0.08
#define WEIGHT_TOTAL (WEIGHT_FEATURE + WEIGHT_ROLE + WEIGHT_KIND + WEIGHT_NEIGHBOURS + WEIGHT_DIRECTION + WEIGHT_POINT)

void cad_entity_name_init(CadEntityName *n) {
    memset(n, 0, sizeof *n);
    n->generating_feature = -1;
    n->surface_kind = CAD_SURFACE_PLANE;
    n->curve_kind = CAD_CURVE_LINE;
    n->is_face = true;
}

void cad_entity_name_free(CadEntityName *name) {
    str_free(&name->role);
    array_free(&name->neighbour_features);
}

void cad_entity_name_copy(CadEntityName *dst, const CadEntityName *src) {
    memcpy(dst, src, sizeof *dst);
    dst->role = str_from(str_view(&src->role));
    dst->neighbour_features = (CadInts){NULL, 0, 0};
    array_resize(&dst->neighbour_features, src->neighbour_features.len);
    if (src->neighbour_features.len != 0)
        memcpy(dst->neighbour_features.items, src->neighbour_features.items,
               src->neighbour_features.len * sizeof *src->neighbour_features.items);
}

void cad_resolve_result_free(CadResolveResult *result) {
    array_free(&result->candidates);
    array_free(&result->scores);
    str_free(&result->explanation);
}

// libstdc++'s _Hash_bytes for a 64-bit size_t (MurmurHash2-derived), with
// std::hash<std::string>'s seed.
static uint64_t shift_mix(uint64_t v) { return v ^ (v >> 47); }

static uint64_t std_hash_bytes(const unsigned char *buf, size_t len) {
    const uint64_t mul = (((uint64_t)0xc6a4a793u) << 32u) + (uint64_t)0x5bd1e995u;
    const uint64_t seed = 0xc70f6907u;
    const size_t len_aligned = len & ~(size_t)0x7;
    uint64_t hash = seed ^ ((uint64_t)len * mul);
    for (size_t p = 0; p < len_aligned; p += 8) {
        uint64_t word = 0;
        for (int k = 7; k >= 0; --k) word = (word << 8) + buf[p + (size_t)k];
        const uint64_t data = shift_mix(word * mul) * mul;
        hash ^= data;
        hash *= mul;
    }
    if ((len & 0x7) != 0) {
        uint64_t data = 0;
        for (size_t k = len & 0x7; k-- > 0;) data = (data << 8) + buf[len_aligned + k];
        hash ^= data;
        hash *= mul;
    }
    hash = shift_mix(hash) * mul;
    hash = shift_mix(hash);
    return hash;
}

int cad_naming_name_hash(StrView name) {
    return (int)(std_hash_bytes((const unsigned char *)(name.ptr != NULL ? name.ptr : ""), name.len) & 0x7fffffff);
}

static StrView face_name(const CadFace *f) { return sv_from_cstr(str_cstr(&f->name)); }

// Jaccard similarity of two sorted multisets of feature ids (counted as
// std::set_intersection and std::set_union would merge them).
static double neighbour_similarity(const CadInts *a, const CadInts *b) {
    if (a->len == 0 && b->len == 0) return 1.0;
    if (a->len == 0 || b->len == 0) return 0.0;
    size_t i = 0, j = 0, intersection = 0;
    while (i < a->len && j < b->len) {
        if (a->items[i] < b->items[j]) ++i;
        else if (b->items[j] < a->items[i]) ++j;
        else {
            ++intersection;
            ++i;
            ++j;
        }
    }
    size_t union_size = 0;
    i = 0;
    j = 0;
    while (i < a->len && j < b->len) {
        if (a->items[i] < b->items[j]) ++i;
        else if (b->items[j] < a->items[i]) ++j;
        else {
            ++i;
            ++j;
        }
        ++union_size;
    }
    union_size += (a->len - i) + (b->len - j);
    if (union_size == 0) return 1.0;
    return (double)intersection / (double)union_size;
}

// Distance similarity, scaled by the model so it means the same thing for
// a part measured in millimetres and one in metres. Falls off smoothly
// rather than as a threshold: a face that moved a little is a better
// match than one that moved a lot, and both are worse than one that did
// not move.
static double point_similarity(CadVec3 a, CadVec3 b, double scale) {
    if (scale <= 0.0) return 1.0;
    const double distance = cad_v3_length(cad_v3_sub(a, b)) / scale;
    return 1.0 / (1.0 + distance * distance);
}

static double direction_similarity(CadVec3 a, CadVec3 b) {
    if (cad_v3_length_squared(a) <= 0.0 || cad_v3_length_squared(b) <= 0.0) return 0.5;
    // Maps the dot product from [-1,1] to [0,1], so opposite directions
    // score zero rather than negative.
    return 0.5 * (1.0 + cad_clamp(cad_v3_dot(cad_v3_normalized(a), cad_v3_normalized(b)), -1.0, 1.0));
}

static int int_less(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const int a = *(const int *)x, b = *(const int *)y;
    return a < b ? -1 : (b < a ? 1 : 0);
}

// Sorted, duplicates dropped.
static void sort_unique(CadInts *v) {
    sort_stable(v->items, v->len, sizeof(int), int_less, NULL);
    size_t out = 0;
    for (size_t i = 0; i < v->len; ++i) {
        if (out == 0 || v->items[out - 1] != v->items[i]) v->items[out++] = v->items[i];
    }
    v->len = out;
}

static void neighbour_features_of_face(const CadModel *model, CadEntityId face_id, CadInts *features) {
    CadEntityIds edges = CAD_ENTITY_IDS_INIT, faces = CAD_ENTITY_IDS_INIT;
    cad_model_edges_of_face(model, face_id, &edges);
    for (size_t i = 0; i < edges.len; ++i) {
        cad_model_faces_of_edge(model, edges.items[i], &faces);
        for (size_t j = 0; j < faces.len; ++j) {
            const CadEntityId f = faces.items[j];
            if (f == face_id) continue;
            const CadFace *neighbour = cad_model_face(model, f);
            if (neighbour == NULL) continue;
            // The neighbour's own generating feature is not stored on the
            // face (features arrive in Part E), so its name stands in --
            // stable across a rebuild for exactly the same reason.
            array_push(features, cad_naming_name_hash(face_name(neighbour)));
        }
    }
    array_free(&edges);
    array_free(&faces);
    sort_unique(features);
}

static void neighbour_features_of_edge(const CadModel *model, CadEntityId edge_id, CadInts *features) {
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    cad_model_faces_of_edge(model, edge_id, &faces);
    for (size_t j = 0; j < faces.len; ++j) {
        const CadFace *face = cad_model_face(model, faces.items[j]);
        if (face == NULL) continue;
        array_push(features, cad_naming_name_hash(face_name(face)));
    }
    array_free(&faces);
    sort_unique(features);
}

static double score_candidate(const CadEntityName *name, const CadEntityName *candidate, double scale) {
    double score = 0.0;
    if (name->generating_feature == candidate->generating_feature) score += WEIGHT_FEATURE;
    if (sv_eq(str_view(&name->role), str_view(&candidate->role)) && name->role.len > 0) score += WEIGHT_ROLE;
    if (name->is_face == candidate->is_face) {
        const bool same_kind = name->is_face ? (name->surface_kind == candidate->surface_kind)
                                             : (name->curve_kind == candidate->curve_kind);
        if (same_kind) score += WEIGHT_KIND;
    }
    score += WEIGHT_NEIGHBOURS * neighbour_similarity(&name->neighbour_features, &candidate->neighbour_features);
    score += WEIGHT_DIRECTION * direction_similarity(name->sample_direction, candidate->sample_direction);
    score += WEIGHT_POINT * point_similarity(name->sample_point, candidate->sample_point, scale);
    return score / WEIGHT_TOTAL;
}

typedef struct Scored {
    double score;
    CadEntityId entity;
} Scored;

// Best first (std::sort with `a.score > b.score`).
static int scored_better(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const double a = ((const Scored *)x)->score, b = ((const Scored *)y)->score;
    return a > b ? -1 : (b > a ? 1 : 0);
}

typedef struct ScoredList {
    Scored *items;
    size_t len, cap;
} ScoredList;

static void resolve_against(ScoredList *scored, const CadNamingOptions *options, CadResolveResult *result) {
    memset(result, 0, sizeof *result);
    result->status = CAD_LOST;
    result->entity = CAD_NO_ENTITY;
    sort_like_std(scored->items, scored->len, sizeof *scored->items, scored_better, NULL);
    for (size_t i = 0; i < scored->len; ++i) {
        array_push(&result->candidates, scored->items[i].entity);
        array_push(&result->scores, scored->items[i].score);
    }
    if (scored->len == 0) {
        result->status = CAD_LOST;
        str_append_cstr(&result->explanation,
                        "no entity scored above the acceptance threshold; the referenced entity has most likely been "
                        "removed by a later operation");
        return;
    }
    result->entity = scored->items[0].entity;
    result->score = scored->items[0].score;
    if (scored->len == 1) {
        result->status = CAD_RESOLVED;
        str_append_cstr(&result->explanation, "one candidate matched");
        return;
    }
    const double best = scored->items[0].score;
    const double runner_up = scored->items[1].score;
    // AN EXACT MATCH WINS OUTRIGHT, WHATEVER THE RUNNER-UP SCORED. The
    // margin below exists to choose between *approximations*: when
    // nothing matches the recorded name exactly, two similar candidates
    // really are too close to call and asking is better than guessing. A
    // score of one is a different situation -- every recorded trait
    // matched -- and no candidate that matched fewer of them has a better
    // claim to being the entity that was named, however close its score
    // came.
    //
    // Without this an L-bracket cannot carry a study. Its held face
    // scored 1.000000 against a runner-up of 0.873604, a gap of 12.6%
    // where the margin asks for 15%, so a support attached to that face
    // and resolved against *the very model it was captured from* came
    // back ambiguous. Simple boxes never showed it because their
    // runners-up score far lower.
    //
    // Two candidates both scoring one is a different thing again -- two
    // entities the recorded name genuinely cannot tell apart -- and that
    // stays ambiguous, which is the case the caution was written for.
    const bool exact = best >= 1.0 - 1e-9 && runner_up < 1.0 - 1e-9;
    if (exact || best - runner_up >= options->dominance_margin * best) {
        result->status = CAD_RESOLVED;
        if (exact) {
            str_append_cstr(&result->explanation, "one candidate matched the recorded name exactly");
        } else {
            str_appendf(&result->explanation, "best candidate scored %f against %f for the runner-up", best,
                        runner_up);
        }
        return;
    }
    result->status = CAD_AMBIGUOUS;
    str_appendf(&result->explanation,
                "the best two candidates scored %f and %f, too close to choose between; a caller should ask "
                "rather than guess",
                best, runner_up);
}

static double model_scale(const CadModel *model) {
    const CadBox3 bounds = cad_model_bounds(model);
    if (cad_box3_is_empty(&bounds)) return 1.0;
    const double diagonal = cad_box3_diagonal(&bounds);
    return (1e-12 < diagonal) ? diagonal : 1e-12;
}

static CadEntityName capture_face_name(const CadModel *model, CadEntityId face_id, int generating_feature, StrView role) {
    CadEntityName name;
    cad_entity_name_init(&name);
    name.is_face = true;
    name.generating_feature = generating_feature;
    str_set(&name.role, role);
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) return name;
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface != NULL) {
        name.surface_kind = surface->kind;
        double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
        cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
        const double u = 0.5 * (u_lo + u_hi);
        const double v = 0.5 * (v_lo + v_hi);
        name.sample_point = cad_surface_point(surface, u, v);
        name.sample_direction = cad_model_face_normal(model, face_id, u, v);
    }
    name.loop_count = (int)face->loops.len;
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    cad_model_edges_of_face(model, face_id, &edges);
    name.edge_count = (int)edges.len;
    array_free(&edges);
    neighbour_features_of_face(model, face_id, &name.neighbour_features);
    return name;
}

static CadEntityName capture_edge_name(const CadModel *model, CadEntityId edge_id, int generating_feature, StrView role) {
    CadEntityName name;
    cad_entity_name_init(&name);
    name.is_face = false;
    name.generating_feature = generating_feature;
    str_set(&name.role, role);
    const CadEdge *edge = cad_model_edge(model, edge_id);
    if (edge == NULL) return name;
    const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
    if (curve != NULL) {
        name.curve_kind = curve->kind;
        const double t = 0.5 * (edge->t_start + edge->t_end);
        name.sample_point = cad_curve3_point(curve, t);
        name.sample_direction = cad_curve3_tangent(curve, t);
    }
    name.edge_count = 1;
    neighbour_features_of_edge(model, edge_id, &name.neighbour_features);
    return name;
}

void cad_capture_face_name(const CadModel *model, CadEntityId face, int generating_feature, StrView role,
                           CadEntityName *out) {
    *out = capture_face_name(model, face, generating_feature, role);
}

void cad_capture_edge_name(const CadModel *model, CadEntityId edge, int generating_feature, StrView role,
                           CadEntityName *out) {
    *out = capture_edge_name(model, edge, generating_feature, role);
}

void cad_resolve_face(const CadModel *model, const CadEntityName *name, const CadNamingOptions *options,
                      CadResolveResult *out) {
    const double scale = model_scale(model);
    ScoredList scored = {NULL, 0, 0};
    for (size_t i = 0; i < model->faces.len; ++i) {
        const CadFace *face = &model->faces.items[i];
        // The candidate's own name is captured with the *sought* name's
        // feature and role, so that those two signals compare equal only
        // when the candidate genuinely carries them -- which for a face
        // is recorded in its name until Part E gives features real ids.
        CadEntityName candidate = capture_face_name(model, face->id, name->generating_feature, face_name(face));
        const double score = score_candidate(name, &candidate, scale);
        if (score >= options->accept_threshold) {
            const Scored s = {score, face->id};
            array_push(&scored, s);
        }
        cad_entity_name_free(&candidate);
    }
    resolve_against(&scored, options, out);
    array_free(&scored);
}

void cad_resolve_edge(const CadModel *model, const CadEntityName *name, const CadNamingOptions *options,
                      CadResolveResult *out) {
    const double scale = model_scale(model);
    ScoredList scored = {NULL, 0, 0};
    for (size_t i = 0; i < model->edges.len; ++i) {
        const CadEdge *edge = &model->edges.items[i];
        CadEntityName candidate =
            capture_edge_name(model, edge->id, name->generating_feature, str_view(&name->role));
        const double score = score_candidate(name, &candidate, scale);
        if (score >= options->accept_threshold) {
            const Scored s = {score, edge->id};
            array_push(&scored, s);
        }
        cad_entity_name_free(&candidate);
    }
    resolve_against(&scored, options, out);
    array_free(&scored);
}
