#include "cad_doc.h"

#include <limits.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "json.h"

// --- Reading JSON the way the C++ Json accessors did -------------------
//
// A missing member reads as null, and a value of the wrong type gives the
// fallback.

static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};

static const JsonValue *get(const JsonValue *j, const char *key) {
    const JsonValue *v = json_object_get(j, sv_from_cstr(key));
    return v != NULL ? v : &kNull;
}
static double as_double(const JsonValue *j, double fallback) { return j->type == JSON_NUMBER ? j->number : fallback; }
static bool as_bool(const JsonValue *j, bool fallback) { return j->type == JSON_BOOL ? j->boolean : fallback; }
// Truncated; a number no int holds (undefined in C++) gives INT_MIN, as
// x86 did.
static int as_int(const JsonValue *j, int fallback) {
    if (j->type != JSON_NUMBER) return fallback;
    const double d = j->number;
    if (!(d > (double)INT_MIN - 1.0 && d < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)d;
}
static StrView as_string(const JsonValue *j, const char *fallback) {
    return j->type == JSON_STRING ? str_view(&j->string) : sv_from_cstr(fallback);
}
// An array's elements; nothing for anything else.
static size_t item_count(const JsonValue *j) { return j->type == JSON_ARRAY ? j->len : 0; }

// --- Writing ---------------------------------------------------------------

static JsonValue *member(JsonValue *obj, const char *key) { return json_object_set(obj, sv_from_cstr(key)); }
static void put_number(JsonValue *obj, const char *key, double v) { json_set_number(member(obj, key), v); }
static void put_bool(JsonValue *obj, const char *key, bool v) { json_set_bool(member(obj, key), v); }
static void put_string(JsonValue *obj, const char *key, StrView v) { json_set_string(member(obj, key), v); }
static void put_cstr(JsonValue *obj, const char *key, const char *v) { put_string(obj, key, sv_from_cstr(v)); }

// --- Small conversions --------------------------------------------------
//
// Written out rather than generic. There are six of them, they are read
// far more often than they are changed, and a reader that says which
// field was missing is worth more here than one that is clever.

static void vec2_to_json(JsonValue *out, CadVec2 v) {
    json_set_array(out);
    json_set_number(json_array_push(out), v.x);
    json_set_number(json_array_push(out), v.y);
}
static void vec3_to_json(JsonValue *out, CadVec3 v) {
    json_set_array(out);
    json_set_number(json_array_push(out), v.x);
    json_set_number(json_array_push(out), v.y);
    json_set_number(json_array_push(out), v.z);
}
static void doubles_to_json(JsonValue *out, const CadDoubles *values) {
    json_set_array(out);
    for (size_t i = 0; i < values->len; ++i) json_set_number(json_array_push(out), values->items[i]);
}
static void ints_to_json(JsonValue *out, const CadInts *values) {
    json_set_array(out);
    for (size_t i = 0; i < values->len; ++i) json_set_number(json_array_push(out), values->items[i]);
}
static void bools_to_json(JsonValue *out, const CadBools *values) {
    json_set_array(out);
    for (size_t i = 0; i < values->len; ++i) json_set_bool(json_array_push(out), values->items[i]);
}

static void set_error(Str *error, const char *message) {
    str_clear(error);
    str_append_cstr(error, message);
}

// A point is an array of exactly two (three) numbers. (HEAD also let an
// object of two members past the count and then read elements it did not
// have; that is refused with the same message.)
static bool vec2_from_json(const JsonValue *j, CadVec2 *out, Str *error) {
    if (json_size(j) != 2 || j->type != JSON_ARRAY) {
        set_error(error, "expected two numbers for a 2D point");
        return false;
    }
    out->x = as_double(&j->items[0], 0.0);
    out->y = as_double(&j->items[1], 0.0);
    return true;
}
static bool vec3_from_json(const JsonValue *j, CadVec3 *out, Str *error) {
    if (json_size(j) != 3 || j->type != JSON_ARRAY) {
        set_error(error, "expected three numbers for a 3D point");
        return false;
    }
    out->x = as_double(&j->items[0], 0.0);
    out->y = as_double(&j->items[1], 0.0);
    out->z = as_double(&j->items[2], 0.0);
    return true;
}
// Each replaces `out` (freeing what it held).
static void doubles_from(const JsonValue *j, CadDoubles *out) {
    out->len = 0;
    for (size_t i = 0; i < item_count(j); ++i) array_push(out, as_double(&j->items[i], 0.0));
}
static void ints_from(const JsonValue *j, CadInts *out) {
    out->len = 0;
    for (size_t i = 0; i < item_count(j); ++i) array_push(out, as_int(&j->items[i], 0));
}
static void bools_from(const JsonValue *j, CadBools *out) {
    out->len = 0;
    for (size_t i = 0; i < item_count(j); ++i) array_push(out, as_bool(&j->items[i], false));
}

// --- Enumerations -------------------------------------------------------
//
// Written as names, not numbers. A number would make the file smaller and
// would silently change meaning the day a kind is inserted in the middle
// of an enum -- which is the sort of change nobody thinks of as a format
// change until a year-old file opens as the wrong shape.

static const char *const kSurfaceKinds[] = {"plane", "cylinder", "cone",       "sphere", "torus",
                                            "nurbs", "extrusion", "revolution", "ruled",  "offset"};
static const char *const kCurveKinds[] = {"line", "circle", "ellipse", "nurbs"};
static const char *const kEntityKinds[] = {"point", "line", "arc", "circle", "ellipse", "spline"};
static const char *const kFeatureKinds[] = {"sketch", "extrude", "revolve", "loft", "sweep"};
static const char *const kCombines[] = {"new", "add", "cut", "intersect"};
static const char *const kExtrudeEnds[] = {"blind", "symmetric", "through"};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// The name of `value` in `names`, or names[0] for a value out of range.
static const char *name_of(const char *const *names, size_t count, int value) {
    return value >= 0 && (size_t)value < count ? names[value] : names[0];
}
static bool from_name(const char *const *names, size_t count, StrView name, int *out) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(name, names[i])) {
            *out = (int)i;
            return true;
        }
    }
    return false;
}

// error = before + name + after.
static void name_error(Str *error, const char *before, StrView name, const char *after) {
    str_clear(error);
    str_append_cstr(error, before);
    str_append(error, name);
    str_append_cstr(error, after);
}

// --- Persistent names ----------------------------------------------------
//
// Part B.4's EntityName, which is what makes a reference survive a
// rebuild. Storing it is the difference between a document that reopens
// and one that reopens with its references broken.

static void name_to_json(JsonValue *out, const CadEntityName *name) {
    json_set_object(out);
    put_number(out, "feature", name->generating_feature);
    put_string(out, "role", str_view(&name->role));
    put_bool(out, "is_face", name->is_face);
    put_cstr(out, "surface", name_of(kSurfaceKinds, COUNT(kSurfaceKinds), (int)name->surface_kind));
    put_cstr(out, "curve", name_of(kCurveKinds, COUNT(kCurveKinds), (int)name->curve_kind));
    vec3_to_json(member(out, "point"), name->sample_point);
    vec3_to_json(member(out, "direction"), name->sample_direction);
    ints_to_json(member(out, "neighbours"), &name->neighbour_features);
    put_number(out, "loops", name->loop_count);
    put_number(out, "edges", name->edge_count);
}

static bool name_from_json(const JsonValue *j, CadEntityName *out, Str *error) {
    out->generating_feature = as_int(get(j, "feature"), -1);
    str_set(&out->role, as_string(get(j, "role"), ""));
    out->is_face = as_bool(get(j, "is_face"), true);
    int kind = 0;
    if (!from_name(kSurfaceKinds, COUNT(kSurfaceKinds), as_string(get(j, "surface"), "plane"), &kind)) {
        name_error(error, "unknown surface kind '", as_string(get(j, "surface"), ""), "' in a stored name");
        return false;
    }
    out->surface_kind = (CadSurfaceKind)kind;
    if (!from_name(kCurveKinds, COUNT(kCurveKinds), as_string(get(j, "curve"), "line"), &kind)) {
        name_error(error, "unknown curve kind '", as_string(get(j, "curve"), ""), "' in a stored name");
        return false;
    }
    out->curve_kind = (CadCurveKind)kind;
    if (!vec3_from_json(get(j, "point"), &out->sample_point, error)) return false;
    if (!vec3_from_json(get(j, "direction"), &out->sample_direction, error)) return false;
    ints_from(get(j, "neighbours"), &out->neighbour_features);
    out->loop_count = as_int(get(j, "loops"), 0);
    out->edge_count = as_int(get(j, "edges"), 0);
    return true;
}

// --- Sketches -------------------------------------------------------------

static void plane_to_json(JsonValue *out, const CadSketchPlane *plane) {
    json_set_object(out);
    vec3_to_json(member(out, "origin"), plane->origin);
    vec3_to_json(member(out, "x"), plane->x_axis);
    vec3_to_json(member(out, "y"), plane->y_axis);
    put_number(out, "offset", plane->offset);
    put_bool(out, "attached", plane->attached);
    if (plane->attached) name_to_json(member(out, "face"), &plane->face);
}

// Fills the fields of `out` (a default plane) it reads.
static bool plane_from_json(const JsonValue *j, CadSketchPlane *out, Str *error) {
    if (!vec3_from_json(get(j, "origin"), &out->origin, error)) return false;
    if (!vec3_from_json(get(j, "x"), &out->x_axis, error)) return false;
    if (!vec3_from_json(get(j, "y"), &out->y_axis, error)) return false;
    out->offset = as_double(get(j, "offset"), 0.0);
    out->attached = as_bool(get(j, "attached"), false);
    if (out->attached && !name_from_json(get(j, "face"), &out->face, error)) return false;
    return true;
}

static void sketch_to_json(JsonValue *out, const CadSketch *sketch) {
    json_set_object(out);
    plane_to_json(member(out, "plane"), &sketch->plane);
    put_number(out, "origin_point", sketch->origin);
    put_number(out, "next_id", sketch->next_id);

    JsonValue *points = member(out, "points");
    json_set_array(points);
    for (size_t i = 0; i < sketch->points.len; ++i) {
        const CadSketchPoint *point = &sketch->points.items[i];
        JsonValue *p = json_array_push(points);
        json_set_object(p);
        put_number(p, "id", point->id);
        vec2_to_json(member(p, "at"), point->position);
        put_bool(p, "fixed", point->fixed);
    }

    JsonValue *entities = member(out, "entities");
    json_set_array(entities);
    for (size_t i = 0; i < sketch->entities.len; ++i) {
        const CadSketchEntity *entity = &sketch->entities.items[i];
        JsonValue *e = json_array_push(entities);
        json_set_object(e);
        put_number(e, "id", entity->id);
        put_cstr(e, "kind", cad_sketch_entity_kind_name(entity->kind));
        put_bool(e, "construction", entity->construction);
        ints_to_json(member(e, "points"), &entity->points);
        doubles_to_json(member(e, "scalars"), &entity->scalars);
        bools_to_json(member(e, "scalar_fixed"), &entity->scalar_fixed);
        put_bool(e, "arc_ccw", entity->arc_ccw);
        put_number(e, "degree", entity->degree);
        doubles_to_json(member(e, "knots"), &entity->knots);
    }

    JsonValue *constraints = member(out, "constraints");
    json_set_array(constraints);
    for (size_t i = 0; i < sketch->constraints.len; ++i) {
        const CadSketchConstraint *constraint = &sketch->constraints.items[i];
        JsonValue *c = json_array_push(constraints);
        json_set_object(c);
        put_number(c, "id", constraint->id);
        put_cstr(c, "kind", cad_constraint_kind_name(constraint->kind));
        ints_to_json(member(c, "points"), &constraint->points);
        ints_to_json(member(c, "entities"), &constraint->entities);
        put_number(c, "value", constraint->value);
        put_bool(c, "driving", constraint->driving);
    }
}

// Replaces `out` (initialised) with the sketch read; leaves it alone on
// failure.
static bool sketch_from_json(const JsonValue *j, CadSketch *out, Str *error) {
    CadSketch read;
    memset(&read, 0, sizeof read);
    cad_sketch_plane_init(&read.plane);
    bool ok = false;
    if (!plane_from_json(get(j, "plane"), &read.plane, error)) goto done;

    const JsonValue *points = get(j, "points");
    for (size_t i = 0; i < item_count(points); ++i) {
        const JsonValue *p = &points->items[i];
        CadSketchPoint point;
        memset(&point, 0, sizeof point);
        point.id = as_int(get(p, "id"), CAD_NO_SKETCH_ID);
        if (!vec2_from_json(get(p, "at"), &point.position, error)) goto done;
        point.fixed = as_bool(get(p, "fixed"), false);
        array_push(&read.points, point);
    }

    const JsonValue *entities = get(j, "entities");
    for (size_t i = 0; i < item_count(entities); ++i) {
        const JsonValue *e = &entities->items[i];
        CadSketchEntity entity;
        cad_sketch_entity_init(&entity);
        entity.id = as_int(get(e, "id"), CAD_NO_SKETCH_ID);
        int kind = 0;
        if (!from_name(kEntityKinds, COUNT(kEntityKinds), as_string(get(e, "kind"), ""), &kind)) {
            name_error(error, "unknown sketch entity kind '", as_string(get(e, "kind"), ""), "'");
            cad_sketch_entity_free(&entity);
            goto done;
        }
        entity.kind = (CadSketchEntityKind)kind;
        entity.construction = as_bool(get(e, "construction"), false);
        ints_from(get(e, "points"), &entity.points);
        doubles_from(get(e, "scalars"), &entity.scalars);
        bools_from(get(e, "scalar_fixed"), &entity.scalar_fixed);
        entity.arc_ccw = as_bool(get(e, "arc_ccw"), true);
        entity.degree = as_int(get(e, "degree"), 3);
        doubles_from(get(e, "knots"), &entity.knots);
        array_push(&read.entities, entity);
    }

    const JsonValue *constraints = get(j, "constraints");
    for (size_t i = 0; i < item_count(constraints); ++i) {
        const JsonValue *c = &constraints->items[i];
        CadSketchConstraint constraint;
        cad_sketch_constraint_init(&constraint);
        constraint.id = as_int(get(c, "id"), CAD_NO_SKETCH_ID);
        CadConstraintKind kind;
        if (!cad_constraint_kind_from_name(as_string(get(c, "kind"), ""), &kind)) {
            name_error(error, "unknown constraint kind '", as_string(get(c, "kind"), ""), "'");
            cad_sketch_constraint_free(&constraint);
            goto done;
        }
        constraint.kind = kind;
        ints_from(get(c, "points"), &constraint.points);
        ints_from(get(c, "entities"), &constraint.entities);
        constraint.value = as_double(get(c, "value"), 0.0);
        constraint.driving = as_bool(get(c, "driving"), true);
        array_push(&read.constraints, constraint);
    }

    read.origin = as_int(get(j, "origin_point"), CAD_NO_SKETCH_ID);
    read.next_id = as_int(get(j, "next_id"), 0);
    cad_sketch_free(out);
    *out = read;
    return true;

done:
    cad_sketch_free(&read);
    return ok;
}

// --- Features --------------------------------------------------------------

static void feature_to_json(JsonValue *out, const CadFeature *feature) {
    json_set_object(out);
    put_number(out, "id", feature->id);
    put_cstr(out, "kind", name_of(kFeatureKinds, COUNT(kFeatureKinds), (int)feature->kind));
    put_string(out, "name", str_view(&feature->name));
    put_bool(out, "suppressed", feature->suppressed);
    put_number(out, "sketch", feature->sketch);
    put_number(out, "profile", feature->profile_index);
    put_cstr(out, "combine", name_of(kCombines, COUNT(kCombines), (int)feature->combine));
    put_cstr(out, "end", name_of(kExtrudeEnds, COUNT(kExtrudeEnds), (int)feature->end));
    put_number(out, "distance", feature->distance);
    put_bool(out, "reverse", feature->reverse);
    put_number(out, "axis_entity", feature->axis_entity);
    put_number(out, "angle", feature->angle);
    ints_to_json(member(out, "sections"), &feature->sections);
    put_number(out, "spine", feature->spine);
    put_number(out, "spine_entity", feature->spine_entity);
    put_number(out, "spine_sections", feature->spine_sections);
    put_number(out, "twist", feature->twist);
    put_number(out, "end_scale", feature->end_scale);
    // Only a Sketch feature carries one, and writing an empty sketch for
    // every extrude would treble the size of a typical file for nothing.
    if (feature->kind == CAD_FEATURE_SKETCH) sketch_to_json(member(out, "geometry"), &feature->sketch_geometry);
}

// Fills `out` (an initialised feature).
static bool feature_from_json(const JsonValue *j, CadFeature *out, Str *error) {
    out->id = as_int(get(j, "id"), -1);
    int value = 0;
    if (!from_name(kFeatureKinds, COUNT(kFeatureKinds), as_string(get(j, "kind"), ""), &value)) {
        name_error(error, "unknown feature kind '", as_string(get(j, "kind"), ""), "'");
        return false;
    }
    out->kind = (CadFeatureKind)value;
    str_set(&out->name, as_string(get(j, "name"), ""));
    out->suppressed = as_bool(get(j, "suppressed"), false);
    out->sketch = as_int(get(j, "sketch"), -1);
    out->profile_index = as_int(get(j, "profile"), -1);
    if (!from_name(kCombines, COUNT(kCombines), as_string(get(j, "combine"), "new"), &value)) {
        name_error(error, "unknown combine '", as_string(get(j, "combine"), ""), "'");
        return false;
    }
    out->combine = (CadFeatureCombine)value;
    if (!from_name(kExtrudeEnds, COUNT(kExtrudeEnds), as_string(get(j, "end"), "blind"), &value)) {
        name_error(error, "unknown extrude end '", as_string(get(j, "end"), ""), "'");
        return false;
    }
    out->end = (CadExtrudeEnd)value;
    out->distance = as_double(get(j, "distance"), 1.0);
    out->reverse = as_bool(get(j, "reverse"), false);
    out->axis_entity = as_int(get(j, "axis_entity"), CAD_NO_SKETCH_ID);
    out->angle = as_double(get(j, "angle"), CAD_TWO_PI);
    ints_from(get(j, "sections"), &out->sections);
    out->spine = as_int(get(j, "spine"), -1);
    out->spine_entity = as_int(get(j, "spine_entity"), CAD_NO_SKETCH_ID);
    out->spine_sections = as_int(get(j, "spine_sections"), 12);
    out->twist = as_double(get(j, "twist"), 0.0);
    out->end_scale = as_double(get(j, "end_scale"), 1.0);
    if (out->kind == CAD_FEATURE_SKETCH && !sketch_from_json(get(j, "geometry"), &out->sketch_geometry, error)) {
        return false;
    }
    return true;
}

// --- The document ------------------------------------------------------

void cad_doc_init(CadDoc *doc) {
    str_init(&doc->title);
    str_init(&doc->notes);
    cad_feature_tree_init(&doc->tree);
}

void cad_doc_free(CadDoc *doc) {
    str_free(&doc->title);
    str_free(&doc->notes);
    cad_feature_tree_free(&doc->tree);
}

void cad_doc_copy(CadDoc *dst, const CadDoc *src) {
    dst->title = str_from(str_view(&src->title));
    dst->notes = str_from(str_view(&src->notes));
    cad_feature_tree_copy(&dst->tree, &src->tree);
}

void cad_doc_write(const CadDoc *doc, Str *out) {
    JsonValue root;
    json_init(&root);
    json_set_object(&root);
    put_cstr(&root, "format", "mepcad");
    put_number(&root, "version", CAD_DOCUMENT_VERSION);
    put_string(&root, "title", str_view(&doc->title));
    put_string(&root, "notes", str_view(&doc->notes));
    JsonValue *features = member(&root, "features");
    json_set_array(features);
    for (size_t i = 0; i < doc->tree.features.len; ++i)
        feature_to_json(json_array_push(features), &doc->tree.features.items[i]);
    json_dump(out, &root);
    json_free(&root);
}

// The version of a parsed document (see cad_doc_version).
static bool version_of(bool parsed, const JsonValue *root, int *out_version, Str *error) {
    str_clear(error);
    if (!parsed) {
        set_error(error, "this is not a document at all: it did not parse");
        return false;
    }
    if (!sv_eq_cstr(as_string(get(root, "format"), ""), "mepcad")) {
        set_error(error, "this is not a .mepcad document");
        return false;
    }
    *out_version = as_int(get(root, "version"), -1);
    return true;
}

bool cad_doc_version(StrView text, int *out_version, Str *error) {
    JsonValue root;
    json_init(&root);
    const bool parsed = json_parse(text, &root);
    const bool ok = version_of(parsed, &root, out_version, error);
    json_free(&root);
    return ok;
}

bool cad_doc_read(StrView text, CadDoc *out, Str *error) {
    str_clear(error);
    cad_doc_free(out);
    cad_doc_init(out);
    JsonValue root;
    json_init(&root);
    int version = -1;
    bool ok = false;
    if (!version_of(json_parse(text, &root), &root, &version, error)) goto done;
    if (version < 1) {
        set_error(error, "the document does not say which version it is");
        goto done;
    }
    if (version > CAD_DOCUMENT_VERSION) {
        str_clear(error);
        str_appendf(error, "this document is version %d and this build reads up to %d; it was written by a newer mep",
                    version, CAD_DOCUMENT_VERSION);
        goto done;
    }
    str_set(&out->title, as_string(get(&root, "title"), ""));
    str_set(&out->notes, as_string(get(&root, "notes"), ""));

    // Features go back in through cad_feature_tree_add_*, which is what
    // keeps the tree's own bookkeeping -- the next id, and everything
    // being marked dirty -- consistent with what was read. A document is
    // a list of operations, and putting them back one at a time is how
    // they were put in.
    const JsonValue *features = get(&root, "features");
    for (size_t i = 0; i < item_count(features); ++i) {
        CadFeature feature;
        cad_feature_init(&feature);
        if (!feature_from_json(&features->items[i], &feature, error)) {
            cad_feature_free(&feature);
            goto done;
        }
        const int stored = feature.id;
        const int given = feature.kind == CAD_FEATURE_SKETCH
                              ? cad_feature_tree_add_sketch(&out->tree, &feature.sketch_geometry, str_view(&feature.name))
                              : cad_feature_tree_add_feature(&out->tree, &feature);
        if (given != stored) {
            str_clear(error);
            str_appendf(error,
                        "feature %d came back as %d; the file's features are out of order, and every reference "
                        "between them would be wrong",
                        stored, given);
            cad_feature_free(&feature);
            goto done;
        }
        // Adding a sketch does not carry the rest of a Sketch feature's
        // fields, and a Sketch feature has few, but suppression is one of
        // them.
        if (feature.kind == CAD_FEATURE_SKETCH) cad_feature_tree_get_mutable(&out->tree, given)->suppressed = feature.suppressed;
        cad_feature_free(&feature);
    }
    ok = true;

done:
    json_free(&root);
    return ok;
}

void cad_doc_write_sketch(const CadSketch *sketch, Str *out) {
    JsonValue root;
    json_init(&root);
    json_set_object(&root);
    put_cstr(&root, "format", "mepsketch");
    put_number(&root, "version", CAD_DOCUMENT_VERSION);
    sketch_to_json(member(&root, "sketch"), sketch);
    json_dump(out, &root);
    json_free(&root);
}

bool cad_doc_read_sketch(StrView text, CadSketch *out, Str *error) {
    str_clear(error);
    JsonValue root;
    json_init(&root);
    bool ok = false;
    if (!json_parse(text, &root)) {
        set_error(error, "this is not a sketch at all: it did not parse");
        goto done;
    }
    if (!sv_eq_cstr(as_string(get(&root, "format"), ""), "mepsketch")) {
        set_error(error, "this is not a sketch document");
        goto done;
    }
    const int version = as_int(get(&root, "version"), -1);
    if (version > CAD_DOCUMENT_VERSION) {
        str_clear(error);
        str_appendf(error, "this sketch is version %d and this build reads up to %d", version, CAD_DOCUMENT_VERSION);
        goto done;
    }
    ok = sketch_from_json(get(&root, "sketch"), out, error);

done:
    json_free(&root);
    return ok;
}
