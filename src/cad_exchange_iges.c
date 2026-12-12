// IGES read (Part F.4).
//
// IGES IS A PUNCHED-CARD FORMAT and reads like one. Every line is exactly
// eighty columns: seventy-two of content, a section letter in column
// seventy-three, and a sequence number after it. There are five sections
// -- Start, Global, Directory Entry, Parameter Data, Terminate -- and the
// two that matter are the last two before the end: the directory is a
// fixed-width table with two eighty-column lines per entity, and the
// parameter data is free-form, comma-separated, terminated by a
// semicolon, with each record pointing back at its directory line.
//
// An entity is referred to by its *directory line number*, which is odd
// (1, 3, 5, ...) because each entry takes two lines. Getting that wrong
// is the classic IGES reader bug: the pointers are line numbers, not
// entity indices, and they are one-based.
//
// WHAT IS READ is the B-rep family -- 186 manifold solid, 514 shell, 510
// face, 508 loop, 504 edge list, 502 vertex list -- and the geometry
// under it. Trimmed-surface files (type 144) are far more common in the
// wild and are a different shape of problem; they are counted and named
// rather than half-read. IGES is not written at all: files arrive in it,
// and nothing is improved by sending one back when STEP says the same
// things better.
//
// HOSTILE COUNTS. A count read from the file drives a loop that reads
// its record's fields, falling back to defaults past the end. Past the
// end every pass reads the same defaults, so only a corrupt count gets
// there; each loop is cut short after kSlack such passes (or refused, for
// the NURBS arrays), where it would otherwise build without bound.

#include "cad_exchange.h"
#include "cad_pcurve.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"

// Passes a loop may make past the end of its record's fields.
#define kSlack 64

typedef struct DirectoryEntry {
    int type;
    int parameter_line;  // first line of its parameter record
    int line_count;
    int form;
    Str label;
} DirectoryEntry;

// One parameter record's fields, each NUL-terminated (atoi and strtod
// read them as they read c_str()).
typedef struct IgesFields {
    Str *items;
    size_t len, cap;
} IgesFields;

typedef struct IgesData {
    // By directory line number: entry k is line 2k + 1.
    struct {
        DirectoryEntry *items;
        size_t len, cap;
    } directory;
    // By directory line number, a record index.
    IntMap parameter_index;
    struct {
        IgesFields *items;
        size_t len, cap;
    } parameters;
} IgesData;

static void fields_free(IgesFields *f) {
    for (size_t i = 0; i < f->len; ++i) str_free(&f->items[i]);
    free(f->items);
}

static void data_free(IgesData *d) {
    for (size_t i = 0; i < d->directory.len; ++i) str_free(&d->directory.items[i].label);
    free(d->directory.items);
    for (size_t i = 0; i < d->parameters.len; ++i) fields_free(&d->parameters.items[i]);
    free(d->parameters.items);
    intmap_free(&d->parameter_index);
}

static uint64_t int_key(long long key) { return (uint64_t)key; }

static StrView trim(StrView text) {
    size_t begin = 0;
    size_t end = text.len;
    while (begin < end && (text.ptr[begin] == ' ' || text.ptr[begin] == '\t' || text.ptr[begin] == '\r')) ++begin;
    while (end > begin && (text.ptr[end - 1] == ' ' || text.ptr[end - 1] == '\t' || text.ptr[end - 1] == '\r')) --end;
    return sv_make(text.ptr + begin, end - begin);
}

static int field_of(StrView line, int from, int width) {
    const size_t at = (size_t)from;
    if (at >= line.len) return 0;
    Str s = str_from(trim(sv_sub(line, at, (size_t)width)));
    const int value = atoi(str_cstr(&s));
    str_free(&s);
    return value;
}

static double as_real(const Str *text) {
    // IGES writes exponents with D as often as with E, being older than
    // the convention that settled on E.
    Str fixed = str_from(str_view(text));
    for (size_t i = 0; i < fixed.len; ++i) {
        if (fixed.ptr[i] == 'D' || fixed.ptr[i] == 'd') fixed.ptr[i] = 'E';
    }
    const double value = strtod(str_cstr(&fixed), NULL);
    str_free(&fixed);
    return value;
}

static bool parse(StrView text, IgesData *out, Str *error) {
    if (text.len == 0) {
        str_set(error, SV_LIT("the file is empty"));
        return false;
    }

    ARRAY(StrView) directory_lines = ARRAY_INIT;
    Str parameter_text = STR_INIT;
    CadInts parameter_owner = {NULL, 0, 0};  // the directory pointer of each parameter line
    bool any_section = false;
    size_t at = 0;
    while (at < text.len) {
        size_t newline = sv_find_char(text, '\n', at);
        if (newline == SV_NPOS) newline = text.len;
        StrView line = sv_make(text.ptr + at, newline - at);
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') --line.len;
        at = newline + 1;
        if (line.len < 73) continue;
        const char section = line.ptr[72];
        any_section = true;
        if (section == 'G') {
            // The global section's third-from-last useful field is the
            // model space scale; reading it properly needs the Hollerith
            // parser, and every file in practice uses 1.0 there. The
            // units flag is what actually matters and it is not applied
            // here -- see the note in the header about what is read.
            continue;
        }
        if (section == 'D') {
            array_push(&directory_lines, sv_make(line.ptr, 72));
        } else if (section == 'P') {
            str_append(&parameter_text, sv_sub(line, 0, 64));
            array_push(&parameter_owner, field_of(line, 64, 8));
        }
    }
    bool ok = true;
    if (!any_section) {
        str_set(error, SV_LIT("no line of this file has a section letter in column 73, so it is not IGES"));
        ok = false;
    } else if (directory_lines.len % 2 != 0) {
        str_set(error, SV_LIT("the directory section has an odd number of lines; every entry takes two"));
        ok = false;
    }
    if (ok) {
        for (size_t i = 0; i + 1 < directory_lines.len; i += 2) {
            DirectoryEntry entry;
            entry.type = field_of(directory_lines.items[i], 0, 8);
            entry.parameter_line = field_of(directory_lines.items[i], 8, 8);
            entry.line_count = field_of(directory_lines.items[i + 1], 24, 8);
            entry.form = field_of(directory_lines.items[i + 1], 32, 8);
            entry.label = str_from(trim(sv_sub(directory_lines.items[i + 1], 56, 8)));
            // Directory pointers are *line* numbers, one-based and odd.
            array_push(&out->directory, entry);
        }

        // Parameter records: split the accumulated text on semicolons, and
        // attribute each record to the directory entry its lines pointed at.
        size_t record_start = 0;
        size_t line_index = 0;
        size_t consumed = 0;
        for (size_t i = 0; i < parameter_text.len; ++i) {
            ++consumed;
            if (consumed == 64) {
                consumed = 0;
                ++line_index;
            }
            if (parameter_text.ptr[i] != ';') continue;
            const int owner = line_index < parameter_owner.len
                                  ? parameter_owner.items[line_index]
                                  : (parameter_owner.len == 0 ? 0 : parameter_owner.items[parameter_owner.len - 1]);
            IgesFields fields = {NULL, 0, 0};
            size_t field_start = record_start;
            for (size_t k = record_start; k <= i; ++k) {
                const char c = parameter_text.ptr[k];
                if (c == ',' || c == ';') {
                    array_push(&fields, str_from(trim(sv_make(parameter_text.ptr + field_start, k - field_start))));
                    field_start = k + 1;
                }
            }
            bool added = false;
            size_t *slot = (size_t *)intmap_put(&out->parameter_index, int_key(owner), &added);
            if (added) {
                *slot = out->parameters.len;
                array_push(&out->parameters, fields);
            } else {
                fields_free(&out->parameters.items[*slot]);
                out->parameters.items[*slot] = fields;
            }
            record_start = i + 1;
        }
    }
    free(directory_lines.items);
    str_free(&parameter_text);
    free(parameter_owner.items);
    return ok;
}

typedef struct IgesReader {
    const IgesData *data;
    CadModel *model;
    CadIgesReadReport *report;
    IntMap curves;    // pointer -> curve index
    IntMap surfaces;  // pointer -> surface index
    IntMap vertices;  // list pointer * 100000 + index -> vertex
    IntMap edges;     // list pointer * 100000 + index -> edge
} IgesReader;

static const DirectoryEntry *entry_of(const IgesReader *r, int pointer) {
    if (pointer < 1 || (pointer & 1) == 0) return NULL;
    const size_t k = (size_t)(pointer - 1) / 2;
    return k < r->data->directory.len ? &r->data->directory.items[k] : NULL;
}

static const IgesFields *params_of(const IgesReader *r, int pointer) {
    const size_t *slot = (const size_t *)intmap_get(&r->data->parameter_index, int_key(pointer));
    return slot == NULL ? NULL : &r->data->parameters.items[*slot];
}

static double real_at(const IgesFields *fields, size_t index, double fallback) {
    return index < fields->len ? as_real(&fields->items[index]) : fallback;
}

static int integer_at(const IgesFields *fields, size_t index, int fallback) {
    return index < fields->len ? atoi(str_cstr(&fields->items[index])) : fallback;
}

static CadVec3 vec_at(const IgesFields *fields, size_t index, double z_fallback) {
    // Sequenced left to right, as the braced initialisers were.
    const double x = real_at(fields, index, 0.0);
    const double y = real_at(fields, index + 1, 0.0);
    const double z = real_at(fields, index + 2, z_fallback);
    return cad_v3(x, y, z);
}

// A loop bound a record can honestly ask for.
static bool count_fits(const IgesFields *fields, long long count) {
    return count <= (long long)fields->len + kSlack;
}

static void count_unsupported(IgesReader *r, int type) {
    // Kept in ascending type order, as std::map<int, int> listed them.
    size_t lo = 0;
    size_t hi = r->report->unsupported.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (r->report->unsupported.items[mid].type < type) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < r->report->unsupported.len && r->report->unsupported.items[lo].type == type) {
        ++r->report->unsupported.items[lo].count;
        return;
    }
    const CadIgesUnsupported added = {type, 1};
    array_insert(&r->report->unsupported, lo, added);
}

static int nurbs_curve_of(IgesReader *r, const IgesFields *fields) {
    // Rational B-spline curve: K, M, flags, then knots, weights,
    // control points.
    const int last = integer_at(fields, 1, 0);
    const int degree = integer_at(fields, 2, 3);
    const int rational = integer_at(fields, 4, 0) == 0 ? 1 : 0;
    const long long count = (long long)last + 1;
    const long long knot_count = count + degree + 1;
    if (!count_fits(fields, count) || !count_fits(fields, knot_count)) return -1;
    size_t at = 7;
    CadDoubles knots = {NULL, 0, 0};
    for (long long i = 0; i < knot_count; ++i) array_push(&knots, real_at(fields, at++, 0.0));
    CadDoubles weights = {NULL, 0, 0};
    for (long long i = 0; i < count; ++i) array_push(&weights, real_at(fields, at++, 1.0));
    CadVec4s control = {NULL, 0, 0};
    for (long long i = 0; i < count; ++i) {
        const double x = real_at(fields, at++, 0.0);
        const double y = real_at(fields, at++, 0.0);
        const double z = real_at(fields, at++, 0.0);
        const double w = rational != 0 ? weights.items[i] : 1.0;
        const CadVec4 c = {x * w, y * w, z * w, w};
        array_push(&control, c);
    }
    int index = -1;
    CadCurve3 curve;
    Str error = STR_INIT;
    if (cad_nurbs_curve3_create(degree, knots.items, knots.len, control.items, control.len, &curve, &error)) {
        index = cad_model_add_curve(r->model, curve);
    }
    str_free(&error);
    free(knots.items);
    free(weights.items);
    free(control.items);
    return index;
}

static int curve_of(IgesReader *r, int pointer) {
    const int *found = (const int *)intmap_get(&r->curves, int_key(pointer));
    if (found != NULL) return *found;
    const DirectoryEntry *entry = entry_of(r, pointer);
    const IgesFields *fields = params_of(r, pointer);
    int index = -1;
    if (entry != NULL && fields != NULL) {
        if (entry->type == 110) {
            // Line: x1,y1,z1,x2,y2,z2.
            const CadVec3 a = vec_at(fields, 1, 0.0);
            const CadVec3 b = vec_at(fields, 4, 0.0);
            index = cad_model_add_curve(r->model, cad_line3_from_points(a, b));
        } else if (entry->type == 100) {
            // Circular arc, in a plane z = ZT, by centre and two ends.
            const double z = real_at(fields, 1, 0.0);
            const double cx = real_at(fields, 2, 0.0);
            const double cy = real_at(fields, 3, 0.0);
            const double sx = real_at(fields, 4, 0.0);
            const double sy = real_at(fields, 5, 0.0);
            const CadVec2 centre = cad_v2(cx, cy);
            const double radius = cad_v2_length(cad_v2_sub(cad_v2(sx, sy), centre));
            index = cad_model_add_curve(r->model, cad_circle3_make(cad_v3(centre.x, centre.y, z), cad_v3(1.0, 0.0, 0.0),
                                                                   cad_v3(0.0, 1.0, 0.0), radius, 0.0, CAD_TWO_PI));
        } else if (entry->type == 126) {
            index = nurbs_curve_of(r, fields);
        }
    }
    if (index < 0 && entry != NULL) count_unsupported(r, entry->type);
    *(int *)intmap_put(&r->curves, int_key(pointer), NULL) = index;
    return index;
}

static int nurbs_surface_of(IgesReader *r, const IgesFields *fields) {
    // Rational B-spline surface.
    const int last_u = integer_at(fields, 1, 0);
    const int last_v = integer_at(fields, 2, 0);
    const int degree_u = integer_at(fields, 3, 3);
    const int degree_v = integer_at(fields, 4, 3);
    const int rational = integer_at(fields, 7, 0) == 0 ? 1 : 0;
    const long long count_u = (long long)last_u + 1;
    const long long count_v = (long long)last_v + 1;
    const long long knot_count_u = count_u + degree_u + 1;
    const long long knot_count_v = count_v + degree_v + 1;
    if (!count_fits(fields, count_u) || !count_fits(fields, count_v) || !count_fits(fields, knot_count_u) ||
        !count_fits(fields, knot_count_v) || !count_fits(fields, count_u * count_v)) {
        return -1;
    }
    // A negative grid size made HEAD's std::vector throw (and the program
    // stop); here it is a surface that could not be read.
    if (count_u * count_v < 0) return -1;
    size_t at = 10;
    CadDoubles knots_u = {NULL, 0, 0};
    for (long long i = 0; i < knot_count_u; ++i) array_push(&knots_u, real_at(fields, at++, 0.0));
    CadDoubles knots_v = {NULL, 0, 0};
    for (long long i = 0; i < knot_count_v; ++i) array_push(&knots_v, real_at(fields, at++, 0.0));
    CadDoubles weights = {NULL, 0, 0};
    for (long long i = 0; i < count_u * count_v; ++i) array_push(&weights, real_at(fields, at++, 1.0));
    // IGES stores the grid v-major; this kernel wants u-major.
    const size_t cells = (size_t)(count_u * count_v);
    CadVec4 *control = (CadVec4 *)calloc(cells == 0 ? 1 : cells, sizeof(CadVec4));
    for (long long j = 0; j < count_v; ++j) {
        for (long long i = 0; i < count_u; ++i) {
            const double x = real_at(fields, at++, 0.0);
            const double y = real_at(fields, at++, 0.0);
            const double z = real_at(fields, at++, 0.0);
            const double w = rational != 0 ? weights.items[j * count_u + i] : 1.0;
            const CadVec4 c = {x * w, y * w, z * w, w};
            control[i * count_v + j] = c;
        }
    }
    int index = -1;
    CadSurface surface;
    Str error = STR_INIT;
    if (cad_nurbs_surface_create(degree_u, degree_v, knots_u.items, knots_u.len, knots_v.items, knots_v.len, control,
                                 cells, (int)count_u, (int)count_v, &surface, &error)) {
        index = cad_model_add_surface(r->model, surface);
    }
    str_free(&error);
    free(knots_u.items);
    free(knots_v.items);
    free(weights.items);
    free(control);
    return index;
}

static int surface_of(IgesReader *r, int pointer) {
    const int *found = (const int *)intmap_get(&r->surfaces, int_key(pointer));
    if (found != NULL) return *found;
    const DirectoryEntry *entry = entry_of(r, pointer);
    const IgesFields *fields = params_of(r, pointer);
    int index = -1;
    if (entry != NULL && fields != NULL) {
        if (entry->type == 190) {
            // Plane surface: a point and a normal, by pointer.
            const int point_pointer = integer_at(fields, 1, 0);
            const int normal_pointer = integer_at(fields, 2, 0);
            const IgesFields *point = params_of(r, point_pointer);
            const IgesFields *normal = params_of(r, normal_pointer);
            if (point != NULL && normal != NULL) {
                const CadVec3 origin = vec_at(point, 1, 0.0);
                const CadVec3 n = cad_v3_normalized(vec_at(normal, 1, 1.0));
                const CadVec3 x = cad_vec3_any_perpendicular(n);
                index = cad_model_add_surface(
                    r->model, cad_plane_surface_make(origin, x, cad_v3_cross(n, x), -1e5, 1e5, -1e5, 1e5));
            }
        } else if (entry->type == 192) {
            // Right circular cylindrical surface: a point, an axis and a
            // radius.
            const IgesFields *point = params_of(r, integer_at(fields, 1, 0));
            const IgesFields *axis = params_of(r, integer_at(fields, 2, 0));
            if (point != NULL && axis != NULL) {
                const CadVec3 origin = vec_at(point, 1, 0.0);
                const CadVec3 a = cad_v3_normalized(vec_at(axis, 1, 1.0));
                index = cad_model_add_surface(r->model,
                                              cad_cylinder_surface_make(origin, cad_vec3_any_perpendicular(a), a,
                                                                        real_at(fields, 3, 1.0), 0.0, CAD_TWO_PI,
                                                                        -1e5, 1e5));
            }
        } else if (entry->type == 196) {
            const IgesFields *point = params_of(r, integer_at(fields, 1, 0));
            if (point != NULL) {
                const CadVec3 centre = vec_at(point, 1, 0.0);
                index = cad_model_add_surface(r->model,
                                              cad_sphere_surface_make(centre, real_at(fields, 2, 1.0),
                                                                      cad_v3(1, 0, 0), cad_v3(0, 0, 1), 0.0,
                                                                      CAD_TWO_PI, -CAD_HALF_PI, CAD_HALF_PI));
            }
        } else if (entry->type == 128) {
            index = nurbs_surface_of(r, fields);
        }
    }
    if (index < 0 && entry != NULL) count_unsupported(r, entry->type);
    *(int *)intmap_put(&r->surfaces, int_key(pointer), NULL) = index;
    return index;
}

static CadEntityId vertex_of(IgesReader *r, int list_pointer, int index) {
    const long long key = (long long)list_pointer * 100000 + index;
    const CadEntityId *found = (const CadEntityId *)intmap_get(&r->vertices, int_key(key));
    if (found != NULL) return *found;
    const IgesFields *fields = params_of(r, list_pointer);
    CadEntityId id = CAD_NO_ENTITY;
    if (fields != NULL && index >= 1) {
        // 502: type, count, then x,y,z per vertex. Index is one-based.
        const size_t at = 2 + (size_t)(index - 1) * 3;
        const double x = real_at(fields, at, 0.0);
        const double y = real_at(fields, at + 1, 0.0);
        const double z = real_at(fields, at + 2, 0.0);
        id = cad_model_add_vertex(r->model, cad_v3(x, y, z), 1e-7);
    }
    *(CadEntityId *)intmap_put(&r->vertices, int_key(key), NULL) = id;
    return id;
}

static CadEntityId edge_of(IgesReader *r, int list_pointer, int index) {
    const long long key = (long long)list_pointer * 100000 + index;
    const CadEntityId *found = (const CadEntityId *)intmap_get(&r->edges, int_key(key));
    if (found != NULL) return *found;
    const IgesFields *fields = params_of(r, list_pointer);
    CadEntityId id = CAD_NO_ENTITY;
    if (fields != NULL && index >= 1) {
        // 504: type, count, then five fields per edge -- the curve, the
        // start vertex list and index, the end vertex list and index.
        const size_t at = 2 + (size_t)(index - 1) * 5;
        const int curve_pointer = integer_at(fields, at, 0);
        const CadEntityId start = vertex_of(r, integer_at(fields, at + 1, 0), integer_at(fields, at + 2, 0));
        const CadEntityId end = vertex_of(r, integer_at(fields, at + 3, 0), integer_at(fields, at + 4, 0));
        const int curve = curve_of(r, curve_pointer);
        if (curve >= 0 && start != CAD_NO_ENTITY && end != CAD_NO_ENTITY) {
            const CadCurve3 *c = cad_model_curve_at(r->model, curve);
            double lo = 0.0;
            double hi = 1.0;
            cad_curve3_domain(c, &lo, &hi);
            double t_start = lo;
            double t_end = hi;
            CadVec3 hit;
            const CadTolerance tolerance = CAD_TOLERANCE_INIT;
            cad_curve3_closest_point(c, cad_model_vertex(r->model, start)->point, &t_start, &hit, &tolerance, 64);
            cad_curve3_closest_point(c, cad_model_vertex(r->model, end)->point, &t_end, &hit, &tolerance, 64);
            if (start == end) {
                t_end = t_start + (c->kind == CAD_CURVE_CIRCLE ? CAD_TWO_PI : hi - lo);
            } else if (c->kind == CAD_CURVE_CIRCLE && t_end <= t_start) {
                t_end += CAD_TWO_PI;
            }
            id = cad_model_add_edge(r->model, curve, start, end, t_start, t_end, 1e-7);
        }
    }
    *(CadEntityId *)intmap_put(&r->edges, int_key(key), NULL) = id;
    return id;
}

static bool loop_of(IgesReader *r, int pointer, CadEntityIds *coedges) {
    const IgesFields *fields = params_of(r, pointer);
    if (fields == NULL) return false;
    // 508: type, n, then per edge: type flag, edge list pointer, index,
    // orientation, and a count of parameter-space curves (followed by
    // that many pairs, which are skipped).
    const int count = integer_at(fields, 1, 0);
    size_t at = 2;
    for (int i = 0; i < count; ++i) {
        // Only a corrupt count (negative skips walking back over the
        // record) gets this far.
        if (!count_fits(fields, i)) return false;
        const int list_pointer = integer_at(fields, at + 1, 0);
        const int index = integer_at(fields, at + 2, 0);
        const bool forward = integer_at(fields, at + 3, 1) != 0;
        const int isop_count = integer_at(fields, at + 4, 0);
        at += 5 + (size_t)isop_count * 2;
        const CadEntityId edge = edge_of(r, list_pointer, index);
        if (edge == CAD_NO_ENTITY) return false;
        array_push(coedges, cad_model_add_coedge(r->model, edge, forward ? CAD_FORWARD : CAD_REVERSED, -1));
    }
    return coedges->len != 0;
}

static CadEntityId face_of(IgesReader *r, int pointer) {
    const IgesFields *fields = params_of(r, pointer);
    if (fields == NULL) return CAD_NO_ENTITY;
    // 510: surface pointer, loop count, outer-loop flag, then the loops.
    const int surface = surface_of(r, integer_at(fields, 1, 0));
    if (surface < 0) return CAD_NO_ENTITY;
    const int loop_count = integer_at(fields, 2, 0);
    const bool outer_first = integer_at(fields, 3, 1) != 0;
    CadEntityIds loops = CAD_ENTITY_IDS_INIT;
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    for (int i = 0; i < loop_count && count_fits(fields, i); ++i) {
        coedges.len = 0;
        if (!loop_of(r, integer_at(fields, 4 + (size_t)i, 0), &coedges)) {
            Str warning = STR_INIT;
            str_appendf(&warning, "a loop of face %d could not be built", pointer);
            strlist_push(&r->report->warnings, str_view(&warning));
            str_free(&warning);
            continue;
        }
        array_push(&loops, cad_model_add_loop(r->model, coedges.items, coedges.len, i == 0 && outer_first));
    }
    free(coedges.items);
    if (loops.len == 0) {
        free(loops.items);
        return CAD_NO_ENTITY;
    }
    if (!outer_first) cad_model_loop_mut(r->model, loops.items[0])->is_outer = true;
    const CadEntityId face = cad_model_add_face(r->model, surface, CAD_FORWARD, loops.items, loops.len, "iges", 1e-7);
    free(loops.items);
    return face;
}

static bool run(IgesReader *r) {
    CadEntityIds built = CAD_ENTITY_IDS_INIT;
    for (size_t k = 0; k < r->data->directory.len; ++k) {
        const DirectoryEntry *entry = &r->data->directory.items[k];
        if (entry->type != 186) continue;  // manifold solid B-rep
        const IgesFields *fields = params_of(r, (int)(2 * k + 1));
        if (fields == NULL) continue;
        const IgesFields *shell = params_of(r, integer_at(fields, 1, 0));
        if (shell == NULL) continue;
        // 514: type, face count, then (face pointer, orientation) pairs.
        const int faces = integer_at(shell, 1, 0);
        built.len = 0;
        for (int i = 0; i < faces && count_fits(shell, i); ++i) {
            const CadEntityId face = face_of(r, integer_at(shell, 2 + (size_t)i * 2, 0));
            if (face != CAD_NO_ENTITY) array_push(&built, face);
        }
        if (built.len == 0) continue;
        const CadEntityId shell_id = cad_model_add_shell(r->model, built.items, built.len, true);
        array_push(&r->report->bodies, cad_model_add_body(r->model, &shell_id, 1, str_cstr(&entry->label)));
    }
    free(built.items);
    if (r->report->bodies.len == 0) {
        str_set(&r->report->error,
                SV_LIT("this file has no solid (IGES type 186) that could be built. Trimmed-surface files -- "
                       "type 144, which is what most IGES exporters produce -- are not read"));
        return false;
    }
    Str error = STR_INIT;
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    cad_build_all_pcurves(r->model, &options, &error);
    str_free(&error);
    r->report->ok = true;
    return true;
}

void cad_iges_read_report_init(CadIgesReadReport *report) { memset(report, 0, sizeof *report); }

void cad_iges_read_report_free(CadIgesReadReport *report) {
    str_free(&report->error);
    free(report->bodies.items);
    free(report->unsupported.items);
    strlist_free(&report->warnings);
    memset(report, 0, sizeof *report);
}

bool cad_read_iges_text(StrView text, CadModel *out, CadIgesReadReport *report) {
    cad_iges_read_report_free(report);
    IgesData data;
    memset(&data, 0, sizeof data);
    intmap_init(&data.parameter_index, sizeof(size_t));
    if (!parse(text, &data, &report->error)) {
        data_free(&data);
        return false;
    }
    IgesReader reader;
    reader.data = &data;
    reader.model = out;
    reader.report = report;
    intmap_init(&reader.curves, sizeof(int));
    intmap_init(&reader.surfaces, sizeof(int));
    intmap_init(&reader.vertices, sizeof(CadEntityId));
    intmap_init(&reader.edges, sizeof(CadEntityId));
    const bool ok = run(&reader);
    intmap_free(&reader.curves);
    intmap_free(&reader.surfaces);
    intmap_free(&reader.vertices);
    intmap_free(&reader.edges);
    data_free(&data);
    return ok;
}
