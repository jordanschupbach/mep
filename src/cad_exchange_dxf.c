// DXF, for 2D sketches (Part F.4).
//
// DXF is a list of (group code, value) pairs, two lines each, and an
// entity is a run of them starting at code 0. That is the whole format as
// far as anything here is concerned, and it is why the reader below is
// short: everything hard about DXF is in the parts nobody exchanging a
// profile uses.
//
// WHAT DOES NOT SURVIVE is the constraints. DXF has no way to say "these
// two lines are perpendicular" or "this dimension is 40", so a sketch
// written out and read back is geometry and nothing else -- the same
// geometry, in the same place, and no longer parametric. `.mepcad` is
// the format that keeps them, and this one is for handing a profile to
// somebody whose tools only read DXF.

#include "cad_exchange.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"

static void pair_text(Str *out, int code, StrView value) {
    str_appendf(out, "%d\n", code);
    str_append(out, value);
    str_push(out, '\n');
}

static void pair_number(Str *out, int code, double value) {
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.10g", value);
    pair_text(out, code, sv_from_cstr(buffer));
}

static StrView trim(StrView text) {
    size_t begin = 0;
    size_t end = text.len;
    while (begin < end && (text.ptr[begin] == ' ' || text.ptr[begin] == '\t' || text.ptr[begin] == '\r')) ++begin;
    while (end > begin && (text.ptr[end - 1] == ' ' || text.ptr[end - 1] == '\t' || text.ptr[end - 1] == '\r')) --end;
    return sv_make(text.ptr + begin, end - begin);
}

typedef struct DxfGroup {
    int code;
    Str value;  // NUL-terminated, so strtod reads it as it read c_str()
} DxfGroup;

// One entity: the pairs from its 0/NAME up to the next 0 (a range of
// the group list). Repeated codes are kept in order, because an
// LWPOLYLINE's vertices are a run of 10s and 20s and collapsing them
// would lose the polygon.
typedef struct DxfEntity {
    const DxfGroup *type;
    const DxfGroup *groups;
    size_t count;
} DxfEntity;

static double dxf_get(const DxfEntity *entity, int code, double fallback, int occurrence) {
    int seen = 0;
    for (size_t i = 0; i < entity->count; ++i) {
        if (entity->groups[i].code != code) continue;
        if (seen++ != occurrence) continue;
        return strtod(str_cstr(&entity->groups[i].value), NULL);
    }
    return fallback;
}

// Every value of `code`, in order (dxf_get's occurrences, read once).
static void dxf_all(const DxfEntity *entity, int code, CadDoubles *out) {
    for (size_t i = 0; i < entity->count; ++i) {
        if (entity->groups[i].code == code) array_push(out, strtod(str_cstr(&entity->groups[i].value), NULL));
    }
}

static bool is_type(const DxfEntity *entity, const char *name) {
    return sv_eq_cstr(str_view(&entity->type->value), name);
}

// What (int)v gave on x86-64 (cvttsd2si) where the conversion is
// undefined: INT_MIN for NaN and anything out of range.
static int x86_double_to_int(double v) {
    if (!(v > -2147483649.0 && v < 2147483648.0)) return INT_MIN;
    return (int)v;
}

// The point `id` of the sketch, if there is one.
static bool point_of(const CadSketch *sketch, CadSketchId id, CadVec2 *out) {
    const CadSketchPoint *point = cad_sketch_get_point(sketch, id);
    if (point == NULL) return false;
    *out = point->position;
    return true;
}

bool cad_write_dxf(const CadSketch *sketch, Str *out, Str *error) {
    str_clear(error);
    str_clear(out);
    // The smallest DXF a reader will accept: a header saying which
    // version, then the entities. No tables, no blocks -- both are
    // optional and every reader copes without them.
    pair_text(out, 0, SV_LIT("SECTION"));
    pair_text(out, 2, SV_LIT("HEADER"));
    pair_text(out, 9, SV_LIT("$ACADVER"));
    pair_text(out, 1, SV_LIT("AC1015"));
    pair_text(out, 9, SV_LIT("$INSUNITS"));
    pair_text(out, 70, SV_LIT("4"));
    pair_text(out, 0, SV_LIT("ENDSEC"));
    pair_text(out, 0, SV_LIT("SECTION"));
    pair_text(out, 2, SV_LIT("ENTITIES"));

    for (size_t e = 0; e < sketch->entities.len; ++e) {
        const CadSketchEntity *entity = &sketch->entities.items[e];
        const CadInts *points = &entity->points;
        const CadDoubles *scalars = &entity->scalars;
        // Construction geometry goes on its own layer rather than being
        // dropped: it is what the profile was built against, and a
        // recipient can hide a layer.
        const StrView layer = entity->construction ? SV_LIT("construction") : SV_LIT("profile");
        switch (entity->kind) {
            case CAD_SKETCH_ENTITY_LINE: {
                CadVec2 a;
                CadVec2 b;
                if (points->len < 2 || !point_of(sketch, points->items[0], &a) ||
                    !point_of(sketch, points->items[1], &b)) {
                    continue;
                }
                pair_text(out, 0, SV_LIT("LINE"));
                pair_text(out, 8, layer);
                pair_number(out, 10, a.x);
                pair_number(out, 20, a.y);
                pair_number(out, 30, 0.0);
                pair_number(out, 11, b.x);
                pair_number(out, 21, b.y);
                pair_number(out, 31, 0.0);
                break;
            }
            case CAD_SKETCH_ENTITY_CIRCLE: {
                CadVec2 c;
                if (points->len == 0 || !point_of(sketch, points->items[0], &c)) continue;
                pair_text(out, 0, SV_LIT("CIRCLE"));
                pair_text(out, 8, layer);
                pair_number(out, 10, c.x);
                pair_number(out, 20, c.y);
                pair_number(out, 30, 0.0);
                pair_number(out, 40, scalars->len == 0 ? 1.0 : scalars->items[0]);
                break;
            }
            case CAD_SKETCH_ENTITY_ARC: {
                CadVec2 centre;
                CadVec2 start;
                CadVec2 end;
                if (points->len < 3 || !point_of(sketch, points->items[0], &centre) ||
                    !point_of(sketch, points->items[1], &start) || !point_of(sketch, points->items[2], &end)) {
                    continue;
                }
                // DXF arcs always run counter-clockwise from the start
                // angle to the end angle, so a clockwise one is written
                // with its ends swapped rather than with a negative
                // sweep, which DXF has no way to say.
                const double radius = cad_v2_length(cad_v2_sub(start, centre));
                double from = atan2(start.y - centre.y, start.x - centre.x);
                double to = atan2(end.y - centre.y, end.x - centre.x);
                if (!entity->arc_ccw) {
                    const double swap = from;
                    from = to;
                    to = swap;
                }
                pair_text(out, 0, SV_LIT("ARC"));
                pair_text(out, 8, layer);
                pair_number(out, 10, centre.x);
                pair_number(out, 20, centre.y);
                pair_number(out, 30, 0.0);
                pair_number(out, 40, radius);
                pair_number(out, 50, from * 180.0 / CAD_PI);
                pair_number(out, 51, to * 180.0 / CAD_PI);
                break;
            }
            case CAD_SKETCH_ENTITY_ELLIPSE: {
                CadVec2 centre;
                if (points->len == 0 || !point_of(sketch, points->items[0], &centre)) continue;
                const double major = scalars->len > 0 ? scalars->items[0] : 1.0;
                const double minor = scalars->len > 1 ? scalars->items[1] : 1.0;
                const double rotation = scalars->len > 2 ? scalars->items[2] : 0.0;
                pair_text(out, 0, SV_LIT("ELLIPSE"));
                pair_text(out, 8, layer);
                pair_number(out, 10, centre.x);
                pair_number(out, 20, centre.y);
                pair_number(out, 30, 0.0);
                // The major axis as a vector from the centre, which is
                // how DXF stores it rather than as a length and an angle.
                pair_number(out, 11, major * cos(rotation));
                pair_number(out, 21, major * sin(rotation));
                pair_number(out, 31, 0.0);
                pair_number(out, 40, major > 0.0 ? minor / major : 1.0);
                pair_number(out, 41, 0.0);
                pair_number(out, 42, CAD_TWO_PI);
                break;
            }
            case CAD_SKETCH_ENTITY_SPLINE: {
                // As a polyline through its control points. A DXF SPLINE
                // exists, but its knot conventions are a reliable source
                // of disagreement between writers, and a recipient who
                // wanted the exact curve would be asking for STEP.
                pair_text(out, 0, SV_LIT("LWPOLYLINE"));
                pair_text(out, 8, layer);
                char count[32];
                snprintf(count, sizeof(count), "%zu", points->len);
                pair_text(out, 90, sv_from_cstr(count));
                pair_text(out, 70, SV_LIT("0"));
                for (size_t i = 0; i < points->len; ++i) {
                    CadVec2 p;
                    if (!point_of(sketch, points->items[i], &p)) continue;
                    pair_number(out, 10, p.x);
                    pair_number(out, 20, p.y);
                }
                break;
            }
            case CAD_SKETCH_ENTITY_POINT: {
                CadVec2 p;
                if (points->len == 0 || !point_of(sketch, points->items[0], &p)) continue;
                pair_text(out, 0, SV_LIT("POINT"));
                pair_text(out, 8, layer);
                pair_number(out, 10, p.x);
                pair_number(out, 20, p.y);
                pair_number(out, 30, 0.0);
                break;
            }
        }
    }
    pair_text(out, 0, SV_LIT("ENDSEC"));
    pair_text(out, 0, SV_LIT("EOF"));
    return true;
}

static void free_groups(DxfGroup *groups, size_t count) {
    for (size_t i = 0; i < count; ++i) str_free(&groups[i].value);
    free(groups);
}

bool cad_read_dxf(StrView text, const CadSketchPlane *plane, CadSketch *out, StrList *unsupported, Str *error) {
    str_clear(error);
    strlist_free(unsupported);
    cad_sketch_free(out);
    cad_sketch_init(out);
    if (plane != NULL) {
        cad_sketch_plane_free(&out->plane);
        cad_sketch_plane_copy(&out->plane, plane);
    }

    // Split into (code, value) pairs. A DXF line may have leading spaces
    // on the code, which older writers produce.
    ARRAY(DxfGroup) groups = ARRAY_INIT;
    Str code_text = STR_INIT;
    size_t at = 0;
    while (at < text.len) {
        size_t newline = sv_find_char(text, '\n', at);
        if (newline == SV_NPOS) newline = text.len;
        str_set(&code_text, trim(sv_make(text.ptr + at, newline - at)));
        at = newline + 1;
        if (at > text.len) break;
        size_t value_end = sv_find_char(text, '\n', at);
        if (value_end == SV_NPOS) value_end = text.len;
        const StrView value = trim(sv_make(text.ptr + at, value_end - at));
        at = value_end + 1;
        if (code_text.len == 0) continue;
        char *stop = NULL;
        const char *start = str_cstr(&code_text);
        const long code = strtol(start, &stop, 10);
        if (stop == start) {
            str_set(error, SV_LIT("a group code is not a number: '"));
            str_append(error, str_view(&code_text));
            str_push(error, '\'');
            str_free(&code_text);
            free_groups(groups.items, groups.len);
            return false;
        }
        DxfGroup g = {(int)code, str_from(value)};
        array_push(&groups, g);
    }
    str_free(&code_text);
    if (groups.len == 0) {
        str_set(error, SV_LIT("the file has no group codes in it, so it is not DXF"));
        free(groups.items);
        return false;
    }

    // Entities: a run beginning at each 0, inside the ENTITIES section.
    ARRAY(DxfEntity) entities = ARRAY_INIT;
    bool in_entities = false;
    for (size_t i = 0; i < groups.len; ++i) {
        if (groups.items[i].code != 0) continue;
        const StrView value = str_view(&groups.items[i].value);
        if (sv_eq_cstr(value, "SECTION")) {
            in_entities = i + 1 < groups.len && groups.items[i + 1].code == 2 &&
                          sv_eq_cstr(str_view(&groups.items[i + 1].value), "ENTITIES");
            continue;
        }
        if (sv_eq_cstr(value, "ENDSEC") || sv_eq_cstr(value, "EOF")) {
            in_entities = false;
            continue;
        }
        if (!in_entities) continue;
        size_t j = i + 1;
        while (j < groups.len && groups.items[j].code != 0) ++j;
        DxfEntity entity = {&groups.items[i], groups.items + i + 1, j - i - 1};
        array_push(&entities, entity);
    }

    // The skipped kinds and their counts, named in byte order of the kind
    // as std::map<std::string, int> listed them.
    StrMap skipped;
    strmap_init(&skipped, sizeof(int));
    CadDoubles xs = {NULL, 0, 0};
    CadDoubles ys = {NULL, 0, 0};
    ARRAY(CadSketchId) ids = ARRAY_INIT;
    for (size_t e = 0; e < entities.len; ++e) {
        const DxfEntity *entity = &entities.items[e];
        const bool construction = false;
        if (is_type(entity, "LINE")) {
            cad_sketch_add_line(out, cad_v2(dxf_get(entity, 10, 0.0, 0), dxf_get(entity, 20, 0.0, 0)),
                                cad_v2(dxf_get(entity, 11, 0.0, 0), dxf_get(entity, 21, 0.0, 0)), construction);
        } else if (is_type(entity, "CIRCLE")) {
            cad_sketch_add_circle(out, cad_v2(dxf_get(entity, 10, 0.0, 0), dxf_get(entity, 20, 0.0, 0)),
                                  dxf_get(entity, 40, 1.0, 0), construction);
        } else if (is_type(entity, "ARC")) {
            const CadVec2 centre = cad_v2(dxf_get(entity, 10, 0.0, 0), dxf_get(entity, 20, 0.0, 0));
            const double radius = dxf_get(entity, 40, 1.0, 0);
            const double from = dxf_get(entity, 50, 0.0, 0) * CAD_PI / 180.0;
            const double to = dxf_get(entity, 51, 0.0, 0) * CAD_PI / 180.0;
            cad_sketch_add_arc(out, centre, cad_v2_add(centre, cad_v2(radius * cos(from), radius * sin(from))),
                               cad_v2_add(centre, cad_v2(radius * cos(to), radius * sin(to))), true, construction);
        } else if (is_type(entity, "LWPOLYLINE")) {
            // The i-th vertex is the i-th 10 and the i-th 20 (0 where the
            // 20s run out).
            xs.len = 0;
            ys.len = 0;
            ids.len = 0;
            dxf_all(entity, 10, &xs);
            dxf_all(entity, 20, &ys);
            for (size_t i = 0; i < xs.len; ++i) {
                array_push(&ids, cad_sketch_add_point(out, cad_v2(xs.items[i], i < ys.len ? ys.items[i] : 0.0),
                                                      false));
            }
            // Group code 70 bit 1 says the polyline is closed.
            const bool closed = (x86_double_to_int(dxf_get(entity, 70, 0.0, 0)) & 1) != 0;
            for (size_t i = 0; i + 1 < ids.len; ++i) {
                cad_sketch_add_line_from_points(out, ids.items[i], ids.items[i + 1], construction);
            }
            if (closed && ids.len > 2) {
                cad_sketch_add_line_from_points(out, ids.items[ids.len - 1], ids.items[0], construction);
            }
        } else if (is_type(entity, "POINT")) {
            cad_sketch_add_point(out, cad_v2(dxf_get(entity, 10, 0.0, 0), dxf_get(entity, 20, 0.0, 0)), false);
        } else if (is_type(entity, "ELLIPSE")) {
            const CadVec2 centre = cad_v2(dxf_get(entity, 10, 0.0, 0), dxf_get(entity, 20, 0.0, 0));
            const CadVec2 major_axis = cad_v2(dxf_get(entity, 11, 1.0, 0), dxf_get(entity, 21, 0.0, 0));
            const double major = cad_v2_length(major_axis);
            cad_sketch_add_ellipse(out, centre, major, major * dxf_get(entity, 40, 1.0, 0),
                                   atan2(major_axis.y, major_axis.x), construction);
        } else {
            ++*(int *)strmap_put(&skipped, str_view(&entity->type->value), NULL);
        }
    }
    size_t *order = strmap_sorted_order(&skipped);
    Str line = STR_INIT;
    for (size_t i = 0; i < strmap_len(&skipped); ++i) {
        str_set(&line, strmap_key_at(&skipped, order[i]));
        str_appendf(&line, " x%d", *(const int *)strmap_value_at(&skipped, order[i]));
        strlist_push(unsupported, str_view(&line));
    }
    str_free(&line);
    free(order);
    strmap_free(&skipped);
    free(xs.items);
    free(ys.items);
    free(ids.items);
    free(entities.items);
    free_groups(groups.items, groups.len);
    return true;
}
