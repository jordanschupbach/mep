#include "cad_fem_api.h"

#include "base/array.h"
#include "base/mem.h"
#include "cad_boolean.h"
#include "cad_exchange.h"
#include "cad_mass.h"
#include "cad_modify.h"
#include "cad_pcurve.h"
#include "cad_step.h"
#include "cad_tessellate.h"
#include "cad_validate.h"
#include "fem_animate.h"
#include "fem_movie.h"
#include "fem_probe.h"
#include "json.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TWO_PI 6.283185307179586
// Degrees on the surface, radians underneath. A camera bearing written
// into a script by hand is written in degrees, every time.
#define DEGREES 0.017453292519943295

// --- The records a handle names ------------------------------------------

typedef struct Document {
    CadModel model;
    Str title;
    Str path;
} Document;

typedef struct StudyRecord {
    int document;
    FemStudy study;
} StudyRecord;

typedef struct MeshRecord {
    int document;
    FemVolumeMesh mesh;
    double worst_dihedral;
} MeshRecord;

typedef struct ResultRecord {
    int document;
    int study;
    int mesh;
    FemAnalysisModel model;
    FemStaticResult result;
    FemModalResult modes;
    bool has_modes;
} ResultRecord;

static void document_free(Document *d) {
    cad_model_free(&d->model);
    str_free(&d->title);
    str_free(&d->path);
}

static void study_record_free(StudyRecord *s) { fem_study_free(&s->study); }

static void mesh_record_free(MeshRecord *m) { fem_volume_mesh_free(&m->mesh); }

static void result_record_init(ResultRecord *r) {
    r->document = 0;
    r->study = 0;
    r->mesh = 0;
    fem_analysis_model_init(&r->model);
    fem_static_result_init(&r->result);
    fem_modal_result_init(&r->modes);
    r->has_modes = false;
}

static void result_record_free(ResultRecord *r) {
    fem_analysis_model_free(&r->model);
    fem_static_result_free(&r->result);
    fem_modal_result_free(&r->modes);
}

// A handle table: records by id, kept in ascending id order (which is the
// order every list reports them in). Each record is its own allocation,
// so a pointer to one survives the table growing.
typedef struct Handle {
    int id;
    void *record;
} Handle;

typedef struct Handles {
    Handle *items;
    size_t len, cap;
} Handles;

// The index of the first handle whose id is not below `id`.
static size_t handles_lower_bound(const Handles *h, int id) {
    size_t lo = 0, hi = h->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (h->items[mid].id < id) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static void *handles_find(const Handles *h, int id) {
    const size_t i = handles_lower_bound(h, id);
    return i < h->len && h->items[i].id == id ? h->items[i].record : NULL;
}

// Takes ownership of `record` (heap-allocated).
static void handles_put(Handles *h, int id, void *record) {
    const size_t i = handles_lower_bound(h, id);
    const Handle entry = {id, record};
    array_insert(h, i, entry);
}

struct CadFemSession {
    Handles documents;
    Handles studies;
    Handles meshes;
    Handles results;
    int next_id;
};

CadFemSession *cad_fem_session_new(void) {
    CadFemSession *s = xcalloc(1, sizeof *s);
    s->next_id = 1;
    return s;
}

void cad_fem_session_free(CadFemSession *s) {
    if (s == NULL) return;
    for (size_t i = 0; i < s->documents.len; ++i) {
        document_free(s->documents.items[i].record);
        free(s->documents.items[i].record);
    }
    for (size_t i = 0; i < s->studies.len; ++i) {
        study_record_free(s->studies.items[i].record);
        free(s->studies.items[i].record);
    }
    for (size_t i = 0; i < s->meshes.len; ++i) {
        mesh_record_free(s->meshes.items[i].record);
        free(s->meshes.items[i].record);
    }
    for (size_t i = 0; i < s->results.len; ++i) {
        result_record_free(s->results.items[i].record);
        free(s->results.items[i].record);
    }
    array_free(&s->documents);
    array_free(&s->studies);
    array_free(&s->meshes);
    array_free(&s->results);
    free(s);
}

CadFemSession *cad_fem_shared_session(void) {
    static CadFemSession *session = NULL;
    if (session == NULL) session = cad_fem_session_new();
    return session;
}

bool cad_fem_session_look_up_result(const CadFemSession *s, int handle, CadFemResultView *out) {
    const ResultRecord *found = handles_find(&s->results, handle);
    if (found == NULL || out == NULL) return false;
    out->model = &found->model;
    out->statics = &found->result;
    out->modes = &found->modes;
    out->has_modes = found->has_modes;
    return true;
}

const CadModel *cad_fem_session_look_up_document(const CadFemSession *s, int handle) {
    const Document *found = handles_find(&s->documents, handle);
    return found == NULL ? NULL : &found->model;
}

int cad_fem_session_document_count(const CadFemSession *s) { return (int)s->documents.len; }
int cad_fem_session_study_count(const CadFemSession *s) { return (int)s->studies.len; }
int cad_fem_session_mesh_count(const CadFemSession *s) { return (int)s->meshes.len; }
int cad_fem_session_result_count(const CadFemSession *s) { return (int)s->results.len; }

// --- Reading the parameters ------------------------------------------------
// The JSON surface's own rules: a missing member, or one of the wrong
// type, reads as the fallback.

static const JsonValue *get(const JsonValue *params, const char *key) {
    return json_object_get(params, sv_from_cstr(key));
}

static bool contains(const JsonValue *params, const char *key) { return get(params, key) != NULL; }

static double as_double(const JsonValue *v, double fallback) {
    return v != NULL && v->type == JSON_NUMBER ? v->number : fallback;
}

// A number truncated to an int. Out of range (or NaN) gives INT_MIN,
// which is what x86's conversion gives and what the C++ surface's cast
// did.
static int number_to_int(double n) {
    if (n > -2147483649.0 && n < 2147483648.0) return (int)n;
    return INT_MIN;
}

static int as_int(const JsonValue *v, int fallback) {
    return v != NULL && v->type == JSON_NUMBER ? number_to_int(v->number) : fallback;
}

static bool as_bool(const JsonValue *v, bool fallback) {
    return v != NULL && v->type == JSON_BOOL ? v->boolean : fallback;
}

static StrView as_string(const JsonValue *v, const char *fallback) {
    return v != NULL && v->type == JSON_STRING ? str_view(&v->string) : sv_from_cstr(fallback);
}

static bool is_array(const JsonValue *v) { return v != NULL && v->type == JSON_ARRAY; }

static size_t item_count(const JsonValue *v) { return is_array(v) ? v->len : 0; }

static CadVec3 read_vec(const JsonValue *value, CadVec3 fallback) {
    if (!is_array(value) || value->len < 3) return fallback;
    const JsonValue *items = value->items;
    return cad_v3(as_double(&items[0], fallback.x), as_double(&items[1], fallback.y),
                  as_double(&items[2], fallback.z));
}

// --- Writing the result ------------------------------------------------------

static void put_number(JsonValue *out, const char *key, double n) {
    json_set_number(json_object_set(out, sv_from_cstr(key)), n);
}

static void put_bool(JsonValue *out, const char *key, bool b) {
    json_set_bool(json_object_set(out, sv_from_cstr(key)), b);
}

static void put_string(JsonValue *out, const char *key, StrView s) {
    json_set_string(json_object_set(out, sv_from_cstr(key)), s);
}

static void put_cstr(JsonValue *out, const char *key, const char *s) { put_string(out, key, sv_from_cstr(s)); }

// Moves `*value` in (it is left null).
static void put_value(JsonValue *out, const char *key, JsonValue *value) {
    JsonValue *slot = json_object_set(out, sv_from_cstr(key));
    json_free(slot);
    *slot = *value;
    json_init(value);
}

static void write_vec(JsonValue *slot, CadVec3 v) {
    json_set_array(slot);
    json_set_number(json_array_push(slot), v.x);
    json_set_number(json_array_push(slot), v.y);
    json_set_number(json_array_push(slot), v.z);
}

static void put_vec(JsonValue *out, const char *key, CadVec3 v) {
    write_vec(json_object_set(out, sv_from_cstr(key)), v);
}

static void push_number(JsonValue *array, double n) { json_set_number(json_array_push(array), n); }

static void push_string(JsonValue *array, StrView s) { json_set_string(json_array_push(array), s); }

static void set_error(Str *error, const char *message) { str_set(error, sv_from_cstr(message)); }

// `before` + `middle` + `after`, the shape of most of the messages that
// quote what the caller passed.
static void set_error3(Str *error, const char *before, StrView middle, const char *after) {
    str_clear(error);
    str_append_cstr(error, before);
    str_append(error, middle);
    str_append_cstr(error, after);
}

// Replaces `*error` with `*with`, which is consumed.
static void take_error(Str *error, Str *with) {
    str_free(error);
    *error = *with;
    str_init(with);
}

// --- Geometry helpers ---------------------------------------------------------

// std::min / std::max, NaN handling included: each returns its first
// argument unless the second is strictly better.
static double min_of(double a, double b) { return b < a ? b : a; }
static double max_of(double a, double b) { return a < b ? b : a; }
static int max_int(int a, int b) { return a < b ? b : a; }

// A face's outward normal and a point on it, at the middle of its
// parameter domain. Used for reporting faces and for picking one by
// direction, which is how an agent that cannot click refers to a face.
static bool face_sample(const CadModel *model, CadEntityId face, CadVec3 *out_point, CadVec3 *out_normal) {
    const CadFace *f = cad_model_face(model, face);
    if (f == NULL) return false;
    const CadSurface *surface = cad_model_surface_at(model, f->surface);
    if (surface == NULL) return false;
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double u = (u_lo + u_hi) * 0.5;
    const double v = (v_lo + v_hi) * 0.5;
    *out_point = cad_surface_point(surface, u, v);
    *out_normal = cad_model_face_normal(model, face, u, v);
    return true;
}

// A point on an edge, and the direction it runs in there. The midpoint
// of its own parameter range rather than of its endpoints, so a
// half-circle is sampled on the arc and not at the centre of the chord.
static bool edge_sample(const CadModel *model, CadEntityId edge, CadVec3 *out_point, CadVec3 *out_direction,
                        CadVec3 *out_start, CadVec3 *out_end, double *out_length) {
    const CadEdge *e = cad_model_edge(model, edge);
    if (e == NULL) return false;
    const CadCurve3 *curve = cad_model_curve_at(model, e->curve);
    if (curve == NULL) return false;
    const double middle = (e->t_start + e->t_end) * 0.5;
    *out_point = cad_curve3_point(curve, middle);
    *out_start = cad_curve3_point(curve, e->t_start);
    *out_end = cad_curve3_point(curve, e->t_end);
    const double step = max_of(1e-9, (e->t_end - e->t_start) * 1e-4);
    const CadVec3 ahead = cad_curve3_point(curve, min_of(e->t_end, middle + step));
    const CadVec3 behind = cad_curve3_point(curve, max_of(e->t_start, middle - step));
    CadVec3 direction = cad_v3_sub(ahead, behind);
    if (cad_v3_length_squared(direction) > 0.0) direction = cad_v3_normalized(direction);
    *out_direction = direction;
    // Polyline length over a modest number of samples: enough to tell a
    // short edge from a long one, which is what picking one needs.
    double length = 0.0;
    CadVec3 previous = *out_start;
    for (int i = 1; i <= 16; ++i) {
        const double t = e->t_start + (e->t_end - e->t_start) * i / 16.0;
        const CadVec3 here = cad_curve3_point(curve, t);
        length += cad_v3_length(cad_v3_sub(here, previous));
        previous = here;
    }
    *out_length = length;
    return true;
}

// Every edge of a body, each once, in the order its shells meet them.
static void edges_of_body(const CadModel *model, CadEntityId body, CadEntityIds *out) {
    const CadBody *b = cad_model_body(model, body);
    if (b == NULL) return;
    CadEntityIds of_shell = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < b->shells.len; ++s) {
        cad_model_edges_of_shell(model, b->shells.items[s], &of_shell);
        for (size_t i = 0; i < of_shell.len; ++i) {
            const CadEntityId edge = of_shell.items[i];
            bool seen = false;
            for (size_t j = 0; j < out->len && !seen; ++j) seen = out->items[j] == edge;
            if (!seen) array_push(out, edge);
        }
    }
    array_free(&of_shell);
}

static void faces_of_body(const CadModel *model, CadEntityId body, CadEntityIds *out) {
    const CadBody *b = cad_model_body(model, body);
    if (b == NULL) return;
    for (size_t s = 0; s < b->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, b->shells.items[s]);
        if (shell == NULL) continue;
        for (size_t i = 0; i < shell->faces.len; ++i) array_push(out, shell->faces.items[i]);
    }
}

// Mass properties from the *tessellated* boundary, by the divergence
// theorem over its triangles.
//
// AND NOT FROM `cad_compute_mass_properties`, WHICH IS THE OBVIOUS THING
// AND IS WRONG HERE. That function takes a list of bare surfaces and
// integrates each over its whole parameter domain -- it has no way to
// know which part of a surface a face actually uses, because nothing in
// its arguments says. For a body the kernel just built that happens to
// be right, since cad_make_box hands each face a plane whose domain is
// the face. For the same box written to STEP and read back it is
// catastrophically wrong: a STEP plane is untrimmed, its domain comes
// back as -1e5 to 1e5, and a 24 m^3 block measured 1.2e11. The failure
// is silent, it depends on where the body came from rather than on what
// it is, and the analytic answer looks exactly as authoritative as the
// correct one.
//
// The tessellation honours trimming by construction, because trimming is
// what it is for. The cost is that a curved face is only as accurate as
// the chord tolerance, which is a real and stateable limitation where
// "wrong by ten orders of magnitude depending on provenance" is not.
typedef struct BodyMass {
    double volume;
    double area;
    CadVec3 centroid;
    double inertia[3][3];  // about the centroid, per unit density
} BodyMass;

static bool compute_body_mass(const CadModel *model, CadEntityId body, double chord, BodyMass *out,
                              bool *out_closed, Str *error) {
    CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    options.chord_tolerance = chord;
    CadTessellationMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    if (!cad_tessellate_body(model, body, &options, &mesh, error)) {
        cad_tessellation_mesh_free(&mesh);
        return false;
    }
    *out_closed = cad_tessellation_mesh_is_closed(&mesh);
    memset(out, 0, sizeof *out);
    double covariance[3][3] = {{0}};
    const CadVec3 *positions = mesh.positions.items;
    const int *indices = mesh.indices.items;
    for (int t = 0; t + 2 < (int)mesh.indices.len; t += 3) {
        const CadVec3 a = positions[indices[t]];
        const CadVec3 b = positions[indices[t + 1]];
        const CadVec3 c = positions[indices[t + 2]];
        out->area += 0.5 * cad_v3_length(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)));
        // The tetrahedron this triangle makes with the origin, signed.
        // Summed over a closed surface the outside cancels and what is
        // left is the solid, wherever the origin happens to be.
        const double v = cad_v3_dot(a, cad_v3_cross(b, c)) / 6.0;
        out->volume += v;
        out->centroid = cad_v3_add(out->centroid, cad_v3_scale(cad_v3_add(cad_v3_add(a, b), c), v * 0.25));
        const double corner[3][3] = {{a.x, a.y, a.z}, {b.x, b.y, b.z}, {c.x, c.y, c.z}};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                // The second moment of that tetrahedron about the origin.
                // The 2s on the diagonal terms and the 1s on the cross
                // terms are the integral of the barycentric products over
                // a simplex, and the whole coefficient is checked against
                // a block's closed-form inertia in the test rather than
                // trusted from memory -- it is exactly the sort of
                // constant that is wrong by a factor of two in half the
                // places it is written down.
                double sum = 0.0;
                for (int k = 0; k < 3; ++k) {
                    for (int l = 0; l < 3; ++l) {
                        sum += (k == l ? 2.0 : 1.0) * 0.5 *
                               (corner[k][i] * corner[l][j] + corner[l][i] * corner[k][j]);
                    }
                }
                covariance[i][j] += v * sum / 20.0;
            }
        }
    }
    cad_tessellation_mesh_free(&mesh);
    if (!(fabs(out->volume) > 0.0)) {
        set_error(error, "the body tessellated to a surface enclosing no volume");
        return false;
    }
    out->centroid = cad_v3_scale(out->centroid, 1.0 / out->volume);
    // Shift the second moments to the centroid, then turn them into an
    // inertia tensor: I = trace(C) * identity - C.
    const CadVec3 g = out->centroid;
    const double gv[3] = {g.x, g.y, g.z};
    double centred[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            centred[i][j] = covariance[i][j] - out->volume * gv[i] * gv[j];
        }
    }
    const double trace = centred[0][0] + centred[1][1] + centred[2][2];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            out->inertia[i][j] = (i == j ? trace : 0.0) - centred[i][j];
        }
    }
    return true;
}

// --- Files --------------------------------------------------------------------

static bool write_text_file(StrView path, StrView text, Str *error) {
    Str name = str_from(path);
    FILE *file = fopen(str_cstr(&name), "wb");
    str_free(&name);
    if (file == NULL) {
        set_error3(error, "cannot write ", path, "");
        return false;
    }
    const bool written = text.len == 0 || fwrite(text.ptr, 1, text.len, file) == text.len;
    fclose(file);
    if (!written) {
        set_error3(error, "failed while writing ", path, "");
        return false;
    }
    return true;
}

// A directory opens and reads as empty, as it did through an ifstream.
static bool read_text_file(StrView path, Str *out, Str *error) {
    Str name = str_from(path);
    FILE *file = fopen(str_cstr(&name), "rb");
    str_free(&name);
    if (file == NULL) {
        set_error3(error, "cannot read ", path, "");
        return false;
    }
    str_clear(out);
    char buffer[65536];
    size_t got;
    while ((got = fread(buffer, 1, sizeof buffer, file)) > 0) str_append_n(out, buffer, got);
    fclose(file);
    return true;
}

// --- Fields -------------------------------------------------------------------

static FemScalarField resolve_field(StrView name, bool *ok) {
    *ok = true;
    size_t count = 0;
    const FemScalarField *all = fem_all_scalar_fields(&count);
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(name, fem_scalar_field_name(all[i]))) return all[i];
    }
    // Also accept the compact spellings an agent is likelier to type than
    // the display names, which have spaces in them.
    static const struct {
        const char *name;
        FemScalarField field;
    } aliases[] = {
        {"displacement", FEM_SCALAR_DISPLACEMENT_MAGNITUDE},
        {"von_mises", FEM_SCALAR_VON_MISES},
        {"vonmises", FEM_SCALAR_VON_MISES},
        {"tresca", FEM_SCALAR_TRESCA},
        {"max_principal", FEM_SCALAR_MAX_PRINCIPAL},
        {"min_principal", FEM_SCALAR_MIN_PRINCIPAL},
        {"max_shear", FEM_SCALAR_MAX_SHEAR},
        {"hydrostatic", FEM_SCALAR_HYDROSTATIC},
        {"triaxiality", FEM_SCALAR_TRIAXIALITY},
        {"safety_factor", FEM_SCALAR_SAFETY_FACTOR},
        {"discontinuity", FEM_SCALAR_DISCONTINUITY},
        // The components. Missing until an example asked for
        // `stress_yy` -- which is the spelling of the *target quantity*
        // of two of the NAFEMS benchmarks -- and got "no field called
        // 'stress_yy'" back. The display names have spaces in them and
        // nobody types a space into a field name.
        {"displacement_x", FEM_SCALAR_DISPLACEMENT_X},
        {"displacement_y", FEM_SCALAR_DISPLACEMENT_Y},
        {"displacement_z", FEM_SCALAR_DISPLACEMENT_Z},
        {"stress_xx", FEM_SCALAR_STRESS_XX},
        {"stress_yy", FEM_SCALAR_STRESS_YY},
        {"stress_zz", FEM_SCALAR_STRESS_ZZ},
        {"stress_xy", FEM_SCALAR_STRESS_XY},
        {"stress_yz", FEM_SCALAR_STRESS_YZ},
        {"stress_zx", FEM_SCALAR_STRESS_ZX},
    };
    for (size_t i = 0; i < sizeof aliases / sizeof aliases[0]; ++i) {
        if (sv_eq_cstr(name, aliases[i].name)) return aliases[i].field;
    }
    *ok = false;
    return FEM_SCALAR_VON_MISES;
}

// The same resolver, on the outside. A caller that is not an adapter --
// the viewer, which takes a field name from a script -- has to accept
// exactly the spellings `fem.field` accepts, and a second table of
// aliases would drift from this one the first time either grew.
FemScalarField cad_fem_field_by_name(StrView name, bool *ok) { return resolve_field(name, ok); }

// --- Handles --------------------------------------------------------------------

static Document *doc_of(CadFemSession *s, const JsonValue *params, Str *error) {
    const int id = as_int(get(params, "document"), -1);
    Document *found = handles_find(&s->documents, id);
    if (found == NULL) {
        str_clear(error);
        str_appendf(error, "no document %d is open", id);
    }
    return found;
}

static StudyRecord *study_of(CadFemSession *s, const JsonValue *params, Str *error) {
    const int id = as_int(get(params, "study"), -1);
    StudyRecord *found = handles_find(&s->studies, id);
    if (found == NULL) {
        str_clear(error);
        str_appendf(error, "no study %d", id);
    }
    return found;
}

static MeshRecord *mesh_of(CadFemSession *s, const JsonValue *params, Str *error) {
    const int id = as_int(get(params, "mesh"), -1);
    MeshRecord *found = handles_find(&s->meshes, id);
    if (found == NULL) {
        str_clear(error);
        str_appendf(error, "no mesh %d", id);
    }
    return found;
}

static ResultRecord *result_of(CadFemSession *s, const JsonValue *params, Str *error) {
    const int id = as_int(get(params, "result"), -1);
    ResultRecord *found = handles_find(&s->results, id);
    if (found == NULL) {
        str_clear(error);
        str_appendf(error, "no result %d", id);
    }
    return found;
}

// A handle's worth of a document's geometry, rebuilt after any change to
// it. THE PCURVES MATTER: every downstream user -- meshing, persistent
// naming, tessellation -- asks a face for the curve of its boundary in
// parameter space, and a body built by a primitive or a boolean has none
// until they are computed. Forgetting this gives a body that looks
// correct in every count and cannot be meshed.
static bool finish(CadModel *model, Str *error) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Str e = STR_INIT;
    const bool ok = cad_build_all_pcurves(model, &options, &e);
    if (!ok) take_error(error, &e);
    str_free(&e);
    return ok;
}

static double model_scale(const CadModel *model) {
    CadBox3 box = cad_box3_empty();
    for (size_t f = 0; f < model->faces.len; ++f) {
        const CadSurface *surface = cad_model_surface_at(model, model->faces.items[f].surface);
        if (surface == NULL) continue;
        double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
        cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
        for (int i = 0; i <= 2; ++i) {
            for (int j = 0; j <= 2; ++j) {
                cad_box3_expand(&box, cad_surface_point(surface, u_lo + (u_hi - u_lo) * i * 0.5,
                                                        v_lo + (v_hi - v_lo) * j * 0.5));
            }
        }
    }
    const double diagonal = cad_v3_length(cad_v3_sub(cad_box3_max(&box), cad_box3_min(&box)));
    return diagonal > 0.0 ? diagonal : 1.0;
}

// Everything after the last dot, lower-cased; empty when there is no dot.
static void lower_extension(StrView path, Str *out) {
    str_clear(out);
    const size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS) return;
    str_append(out, sv_tail(path, dot + 1));
    str_ascii_lower(out);
}

// The parts of an analysis model the probes and the renderer read: its
// nodes, and its elements, whose node lists borrow the model's storage.
// Free the element array with free().
static FemAnalysisModel nodes_and_elements_view(const FemAnalysisModel *m) {
    FemAnalysisModel v;
    fem_analysis_model_init(&v);
    v.nodes = (CadVec3s){m->nodes.items, m->nodes.len, 0};
    FemBoundElement *elements = xmalloc((m->elements.len + 1) * sizeof *elements);
    for (size_t i = 0; i < m->elements.len; ++i) {
        elements[i].shape = m->elements.items[i].shape;
        elements[i].nodes = (FemInts){m->elements.items[i].nodes.items, m->elements.items[i].nodes.len, 0};
        elements[i].material = m->elements.items[i].material;
    }
    v.elements = (FemBoundElements){elements, m->elements.len, 0};
    return v;
}

// Only the nodes, which is all sampling a field and animating a mode
// read of a model.
static FemAnalysisModel nodes_view(const FemAnalysisModel *m) {
    FemAnalysisModel v;
    fem_analysis_model_init(&v);
    v.nodes = (CadVec3s){m->nodes.items, m->nodes.len, 0};
    return v;
}

// Only the shapes and frequencies, which is all animating a mode reads of
// a modal result.
static FemModalResult shapes_view(const FemModalResult *r) {
    FemModalResult v;
    memset(&v, 0, sizeof v);
    v.frequency = (CadDoubles){r->frequency.items, r->frequency.len, 0};
    v.shape = (FemModeShapes){r->shape.items, r->shape.len, 0};
    return v;
}

static bool sample_field(const ResultRecord *record, FemScalarField which, double tensile, CadDoubles *out,
                         Str *error) {
    const FemAnalysisModel m = nodes_view(&record->model);
    const FemStrength strength = {tensile, 0.0};
    CadDoubles values = CAD_DOUBLES_INIT;
    const bool ok = fem_sample_field(&m, record->result.displacement.items, record->result.displacement.len,
                                     &record->result.stress, which, &strength, &values, error);
    if (ok) {
        array_free(out);
        *out = values;
    } else {
        array_free(&values);
    }
    return ok;
}

static bool animate_mode(const ResultRecord *record, int mode, const FemAnimationOptions *options,
                         FemAnimation *out, Str *error) {
    const FemAnalysisModel m = nodes_view(&record->model);
    const FemModalResult r = shapes_view(&record->modes);
    return fem_animate_mode(&m, &r, mode, options, out, error);
}

// --- The methods ----------------------------------------------------------------

static bool part_close(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    if (doc_of(s, params, error) == NULL) return false;
    const int id = as_int(get(params, "document"), -1);
    // EVERYTHING BUILT ON IT GOES TOO. A mesh of a body that no longer
    // exists is not a mesh, and a result naming a document that has
    // been closed is a handle that will fail confusingly later rather
    // than clearly now.
    for (size_t i = 0; i < s->results.len;) {
        ResultRecord *r = s->results.items[i].record;
        if (r->document == id) {
            result_record_free(r);
            free(r);
            array_remove(&s->results, i);
        } else {
            ++i;
        }
    }
    for (size_t i = 0; i < s->meshes.len;) {
        MeshRecord *m = s->meshes.items[i].record;
        if (m->document == id) {
            mesh_record_free(m);
            free(m);
            array_remove(&s->meshes, i);
        } else {
            ++i;
        }
    }
    for (size_t i = 0; i < s->studies.len;) {
        StudyRecord *st = s->studies.items[i].record;
        if (st->document == id) {
            study_record_free(st);
            free(st);
            array_remove(&s->studies, i);
        } else {
            ++i;
        }
    }
    const size_t at = handles_lower_bound(&s->documents, id);
    if (at < s->documents.len && s->documents.items[at].id == id) {
        document_free(s->documents.items[at].record);
        free(s->documents.items[at].record);
        array_remove(&s->documents, at);
    }
    put_number(out, "closed", id);
    return true;
}

static void part_list(const CadFemSession *s, JsonValue *out) {
    JsonValue documents, studies, meshes, results;
    json_init(&documents);
    json_set_array(&documents);
    for (size_t i = 0; i < s->documents.len; ++i) {
        const Document *d = s->documents.items[i].record;
        JsonValue *one = json_array_push(&documents);
        json_set_object(one);
        put_number(one, "document", s->documents.items[i].id);
        put_string(one, "title", str_view(&d->title));
        put_number(one, "bodies", (int)d->model.bodies.len);
    }
    json_init(&studies);
    json_set_array(&studies);
    for (size_t i = 0; i < s->studies.len; ++i) {
        const StudyRecord *st = s->studies.items[i].record;
        JsonValue *one = json_array_push(&studies);
        json_set_object(one);
        put_number(one, "study", s->studies.items[i].id);
        put_number(one, "document", st->document);
        put_string(one, "name", str_view(&st->study.name));
        put_number(one, "supports", (int)st->study.supports.len);
        put_number(one, "loads", (int)st->study.loads.len);
    }
    json_init(&meshes);
    json_set_array(&meshes);
    for (size_t i = 0; i < s->meshes.len; ++i) {
        const MeshRecord *m = s->meshes.items[i].record;
        JsonValue *one = json_array_push(&meshes);
        json_set_object(one);
        put_number(one, "mesh", s->meshes.items[i].id);
        put_number(one, "document", m->document);
        put_number(one, "nodes", (int)m->mesh.nodes.len);
        put_number(one, "elements", (int)m->mesh.tets.len);
    }
    json_init(&results);
    json_set_array(&results);
    for (size_t i = 0; i < s->results.len; ++i) {
        const ResultRecord *r = s->results.items[i].record;
        JsonValue *one = json_array_push(&results);
        json_set_object(one);
        put_number(one, "result", s->results.items[i].id);
        put_number(one, "study", r->study);
        put_bool(one, "modal", r->has_modes);
    }
    put_value(out, "documents", &documents);
    put_value(out, "studies", &studies);
    put_value(out, "meshes", &meshes);
    put_value(out, "results", &results);
}

static bool part_primitive(CadFemSession *s, StrView method, const JsonValue *params, JsonValue *out, Str *error) {
    Document *document = doc_of(s, params, error);
    if (document == NULL) return false;
    CadModel built;
    cad_model_init(&built);
    CadEntityId body = CAD_NO_ENTITY;
    bool made = false;
    if (sv_eq_cstr(method, "part.box")) {
        const CadVec3 size = read_vec(get(params, "size"), cad_v3(0, 0, 0));
        if (!(size.x > 0.0 && size.y > 0.0 && size.z > 0.0)) {
            cad_model_free(&built);
            set_error(error, "a box needs a positive size in all three directions");
            return false;
        }
        made = cad_make_box(read_vec(get(params, "at"), cad_v3(0, 0, 0)), size, &built, &body);
    } else if (sv_eq_cstr(method, "part.cylinder")) {
        const double radius = as_double(get(params, "radius"), 0.0);
        const double height = as_double(get(params, "height"), 0.0);
        if (!(radius > 0.0) || !(height > 0.0)) {
            cad_model_free(&built);
            set_error(error, "a cylinder needs a positive radius and height");
            return false;
        }
        made = cad_make_cylinder(read_vec(get(params, "at"), cad_v3(0, 0, 0)),
                                 read_vec(get(params, "axis"), cad_v3(0, 0, 1)), radius, height, &built, &body);
    } else {
        const double radius = as_double(get(params, "radius"), 0.0);
        if (!(radius > 0.0)) {
            cad_model_free(&built);
            set_error(error, "a sphere needs a positive radius");
            return false;
        }
        made = cad_make_sphere(read_vec(get(params, "at"), cad_v3(0, 0, 0)), radius, &built, &body);
    }
    if (!made) {
        cad_model_free(&built);
        set_error(error, "the primitive could not be built");
        return false;
    }
    // A primitive arrives in a model of its own, because that is the
    // signature the kernel offers. Merging it in is a boolean union
    // with nothing, which the kernel also offers -- but only if there
    // is already something to union with.
    if (document->model.bodies.len == 0) {
        cad_model_free(&document->model);
        document->model = built;
    } else {
        CadModel merged;
        cad_model_copy(&merged, &document->model);
        CadEntityId copied = CAD_NO_ENTITY;
        Str e = STR_INIT;
        const bool ok = cad_copy_body_into(&built, body, &merged, &copied, false, false, "", &e);
        cad_model_free(&built);
        if (!ok) {
            take_error(error, &e);
            cad_model_free(&merged);
            return false;
        }
        str_free(&e);
        cad_model_free(&document->model);
        document->model = merged;
        body = copied;
    }
    if (!finish(&document->model, error)) return false;
    put_number(out, "body", (double)(long long)body);
    return true;
}

static bool part_boolean(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    Document *document = doc_of(s, params, error);
    if (document == NULL) return false;
    const StrView op = as_string(get(params, "op"), "");
    CadBooleanOp kind = CAD_BOOLEAN_UNION;
    if (sv_eq_cstr(op, "union")) {
        kind = CAD_BOOLEAN_UNION;
    } else if (sv_eq_cstr(op, "difference") || sv_eq_cstr(op, "subtract")) {
        kind = CAD_BOOLEAN_DIFFERENCE;
    } else if (sv_eq_cstr(op, "intersection") || sv_eq_cstr(op, "intersect")) {
        kind = CAD_BOOLEAN_INTERSECTION;
    } else {
        set_error3(error, "op must be union, difference or intersection, not '", op, "'");
        return false;
    }
    const CadEntityId a = as_int(get(params, "a"), 0);
    const CadEntityId b = as_int(get(params, "b"), 0);
    if (cad_model_body(&document->model, a) == NULL || cad_model_body(&document->model, b) == NULL) {
        set_error(error, "both a and b must be bodies of this document");
        return false;
    }
    CadModel result;
    cad_model_init(&result);
    CadBooleanReport report;
    cad_boolean_report_init(&report);
    const CadBooleanOptions options = CAD_BOOLEAN_OPTIONS_INIT;
    if (!cad_boolean_operation(&document->model, a, &document->model, b, kind, &result, &report, &options)) {
        if (report.error.len == 0) {
            set_error(error, "the boolean failed");
        } else {
            str_set(error, str_view(&report.error));
        }
        cad_boolean_report_free(&report);
        cad_model_free(&result);
        return false;
    }
    if (report.body == CAD_NO_ENTITY) {
        set_error(error, "the boolean produced nothing at all, which usually means the two bodies"
                         " do not overlap the way the operation needs");
        cad_boolean_report_free(&report);
        cad_model_free(&result);
        return false;
    }
    cad_model_free(&document->model);
    document->model = result;
    const CadEntityId body = report.body;
    const int pieces_kept = report.pieces_kept;
    cad_boolean_report_free(&report);
    if (!finish(&document->model, error)) return false;
    put_number(out, "body", (double)(long long)body);
    put_number(out, "pieces_kept", pieces_kept);
    return true;
}

static bool part_shell(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    Document *document = doc_of(s, params, error);
    if (document == NULL) return false;
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(&document->model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    CadEntityIds open = CAD_ENTITY_IDS_INIT;
    const JsonValue *faces = get(params, "open_faces");
    for (size_t i = 0; i < item_count(faces); ++i) array_push(&open, as_int(&faces->items[i], 0));
    CadModel fresh;
    cad_model_init(&fresh);
    CadEntityId made_body = INT_MIN;  // the C sets it when it empties its output
    const CadModifyOptions options = {CAD_TOLERANCE_INIT};
    Str e = STR_INIT;
    const bool ok = cad_shell_body(&document->model, body, open.items, open.len,
                                   as_double(get(params, "thickness"), 0.0), &options, &fresh, &made_body, &e);
    array_free(&open);
    take_error(error, &e);
    CadEntityId made = CAD_NO_ENTITY;
    CadModel result;
    cad_model_init(&result);
    if (made_body != INT_MIN) {
        result = fresh;
        made = made_body;
    } else {
        cad_model_free(&fresh);
    }
    if (!ok) {
        cad_model_free(&result);
        return false;
    }
    cad_model_free(&document->model);
    document->model = result;
    if (!finish(&document->model, error)) return false;
    put_number(out, "body", (double)(long long)made);
    return true;
}

static void part_info(const Document *document, JsonValue *out) {
    put_string(out, "title", str_view(&document->title));
    put_number(out, "bodies", (int)document->model.bodies.len);
    put_number(out, "faces", (int)document->model.faces.len);
    put_number(out, "edges", (int)document->model.edges.len);
    put_number(out, "vertices", (int)document->model.vertices.len);
    JsonValue ids;
    json_init(&ids);
    json_set_array(&ids);
    for (size_t i = 0; i < document->model.bodies.len; ++i) {
        push_number(&ids, (double)(long long)document->model.bodies.items[i].id);
    }
    put_value(out, "body_ids", &ids);
}

static bool part_edges(const Document *document, const JsonValue *params, JsonValue *out, Str *error) {
    const CadModel *model = &document->model;
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    // WHY AN EDGE IS ON THIS SURFACE AT ALL, given that a face was
    // thought to be enough. A simple support is a *line*: a beam on
    // two knife edges, a plate resting on its four sides. Expressed
    // as a face it becomes a built-in end, which is a stiffer
    // structure and a different benchmark -- NAFEMS FV5 and FV52 are
    // both simply supported and neither can be stated without this.
    const CadVec3 along = read_vec(get(params, "along"), cad_v3(0, 0, 0));
    const bool filtering = cad_v3_length_squared(along) > 0.0;
    const CadVec3 unit = filtering ? cad_v3_normalized(along) : cad_v3(0, 0, 1);
    JsonValue list;
    json_init(&list);
    json_set_array(&list);
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    edges_of_body(model, body, &edges);
    for (size_t i = 0; i < edges.len; ++i) {
        const CadEntityId edge = edges.items[i];
        CadVec3 point, direction, start, end;
        double length = 0.0;
        if (!edge_sample(model, edge, &point, &direction, &start, &end, &length)) continue;
        // An edge has no preferred sense, so "runs along this
        // direction" has to ignore the sign.
        if (filtering && fabs(cad_v3_dot(direction, unit)) < 0.999) continue;
        JsonValue *one = json_array_push(&list);
        json_set_object(one);
        put_number(one, "id", (double)(long long)edge);
        put_vec(one, "point", point);
        put_vec(one, "direction", direction);
        put_vec(one, "from", start);
        put_vec(one, "to", end);
        put_number(one, "length", length);
    }
    array_free(&edges);
    put_value(out, "edges", &list);
    return true;
}

static bool part_edge_at(const Document *document, const JsonValue *params, JsonValue *out, Str *error) {
    const CadModel *model = &document->model;
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    // NEAREST TO A POINT, not "nearest a direction" as a face is
    // picked. A face has one outward normal and a body rarely has
    // two faces sharing it; a box has four edges running along x and
    // a direction cannot tell them apart. Where an edge is, is the
    // only thing that distinguishes it.
    const CadVec3 want = read_vec(get(params, "point"), cad_v3(0, 0, 0));
    const CadVec3 along = read_vec(get(params, "along"), cad_v3(0, 0, 0));
    const bool filtering = cad_v3_length_squared(along) > 0.0;
    const CadVec3 unit = filtering ? cad_v3_normalized(along) : cad_v3(0, 0, 1);
    CadEntityId best = CAD_NO_ENTITY;
    double nearest = 0.0;
    CadVec3 best_point = {0, 0, 0}, best_direction = {0, 0, 0}, best_from = {0, 0, 0}, best_to = {0, 0, 0};
    double best_length = 0.0;
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    edges_of_body(model, body, &edges);
    for (size_t i = 0; i < edges.len; ++i) {
        const CadEntityId edge = edges.items[i];
        CadVec3 point, direction, from, to;
        double length = 0.0;
        if (!edge_sample(model, edge, &point, &direction, &from, &to, &length)) continue;
        if (filtering && fabs(cad_v3_dot(direction, unit)) < 0.999) continue;
        // Measured to the whole edge, sampled along it, rather than
        // to its midpoint: the midpoint of a long edge can be
        // further from the point asked for than the *end* of a
        // completely different one.
        const CadEdge *e = cad_model_edge(model, edge);
        const CadCurve3 *curve = cad_model_curve_at(model, e->curve);
        double distance = cad_v3_length(cad_v3_sub(point, want));
        for (int k = 0; k <= 16; ++k) {
            const double t = e->t_start + (e->t_end - e->t_start) * k / 16.0;
            distance = min_of(distance, cad_v3_length(cad_v3_sub(cad_curve3_point(curve, t), want)));
        }
        if (best == CAD_NO_ENTITY || distance < nearest) {
            best = edge;
            nearest = distance;
            best_point = point;
            best_direction = direction;
            best_from = from;
            best_to = to;
            best_length = length;
        }
    }
    array_free(&edges);
    if (best == CAD_NO_ENTITY) {
        set_error(error, "this body has no edge matching that description");
        return false;
    }
    put_number(out, "edge", (double)(long long)best);
    put_vec(out, "point", best_point);
    put_vec(out, "direction", best_direction);
    put_vec(out, "from", best_from);
    put_vec(out, "to", best_to);
    put_number(out, "length", best_length);
    put_number(out, "distance", nearest);
    return true;
}

static bool part_faces(const Document *document, bool listing, const JsonValue *params, JsonValue *out,
                       Str *error) {
    const CadModel *model = &document->model;
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    faces_of_body(model, body, &faces);
    if (listing) {
        JsonValue list;
        json_init(&list);
        json_set_array(&list);
        for (size_t i = 0; i < faces.len; ++i) {
            const CadEntityId face = faces.items[i];
            CadVec3 point, normal;
            if (!face_sample(model, face, &point, &normal)) continue;
            JsonValue *one = json_array_push(&list);
            json_set_object(one);
            put_number(one, "id", (double)(long long)face);
            put_vec(one, "point", point);
            put_vec(one, "normal", normal);
            // THE SAMPLE POINT ABOVE IS NOT ALWAYS ON THE FACE, which
            // is the trap this addition exists for. `point` is the
            // surface evaluated at the middle of its own parameter
            // domain, and a face is a *trimmed* piece of a surface:
            // a quarter of an elliptical tube reports a point at the
            // far side of the whole ellipse, outside the part
            // entirely. That is right for asking which way a face
            // looks and useless for asking where it is -- and a
            // caller picking "the face nearest here" gets a
            // completely different face without anything going
            // wrong.
            //
            // The centroid and the box come from the face's own
            // tessellation, which honours the trimming by
            // construction, so they are always on or around the face
            // itself.
            CadTessellationMesh tessellation;
            memset(&tessellation, 0, sizeof tessellation);
            Str ignored = STR_INIT;
            const CadTessellationOptions tessellation_options = CAD_TESSELLATION_OPTIONS_INIT;
            if (cad_tessellate_face(model, face, &tessellation_options, &tessellation, &ignored) &&
                tessellation.positions.len > 0) {
                CadVec3 low = tessellation.positions.items[0];
                CadVec3 high = low;
                CadVec3 centre = {0, 0, 0};
                for (size_t k = 0; k < tessellation.positions.len; ++k) {
                    const CadVec3 p = tessellation.positions.items[k];
                    low.x = min_of(low.x, p.x);
                    low.y = min_of(low.y, p.y);
                    low.z = min_of(low.z, p.z);
                    high.x = max_of(high.x, p.x);
                    high.y = max_of(high.y, p.y);
                    high.z = max_of(high.z, p.z);
                    centre = cad_v3_add(centre, p);
                }
                const double count = (double)tessellation.positions.len;
                put_vec(one, "centroid", cad_v3(centre.x / count, centre.y / count, centre.z / count));
                put_vec(one, "low", low);
                put_vec(one, "high", high);
            }
            str_free(&ignored);
            cad_tessellation_mesh_free(&tessellation);
        }
        array_free(&faces);
        put_value(out, "faces", &list);
        return true;
    }
    // PICKING A FACE BY DIRECTION, because an agent cannot click on
    // one. Every study in the tests names its held face and its
    // loaded face this way, and it is the only addressing scheme that
    // survives the body being rebuilt at a different size.
    const CadVec3 want = read_vec(get(params, "normal"), cad_v3(0, 0, 1));
    if (!(cad_v3_length_squared(want) > 0.0)) {
        array_free(&faces);
        set_error(error, "the direction to look along cannot be zero");
        return false;
    }
    const CadVec3 unit = cad_v3_normalized(want);
    CadEntityId best = CAD_NO_ENTITY;
    double agreement = -2.0;
    CadVec3 best_point = {0, 0, 0}, best_normal = {0, 0, 0};
    for (size_t i = 0; i < faces.len; ++i) {
        const CadEntityId face = faces.items[i];
        CadVec3 point, normal;
        if (!face_sample(model, face, &point, &normal)) continue;
        if (!(cad_v3_length_squared(normal) > 0.0)) continue;
        const double dot = cad_v3_dot(cad_v3_normalized(normal), unit);
        if (dot <= agreement) continue;
        agreement = dot;
        best = face;
        best_point = point;
        best_normal = normal;
    }
    array_free(&faces);
    if (best == CAD_NO_ENTITY) {
        set_error(error, "the body has no face with a usable normal");
        return false;
    }
    put_number(out, "face", (double)(long long)best);
    put_vec(out, "point", best_point);
    put_vec(out, "normal", best_normal);
    put_number(out, "agreement", agreement);
    return true;
}

static bool part_mass(const Document *document, const JsonValue *params, JsonValue *out, Str *error) {
    const CadModel *model = &document->model;
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    const double density = as_double(get(params, "density"), 1.0);
    BodyMass properties;
    memset(&properties, 0, sizeof properties);
    bool closed = false;
    // RELATIVE TO THE BODY, NOT ABSOLUTE. The tessellator's default
    // chord tolerance is 1e-2 in model units, which on a part
    // measured in metres is a centimetre -- so a 10 mm hole gets a
    // handful of facets and the volume came out 0.035% high because
    // an inscribed polygon removes less material than the cylinder
    // does. An absolute default is right for exactly one size of
    // model, and it is never the one in front of you.
    const double chord = as_double(get(params, "chord_tolerance"), model_scale(model) * 1e-5);
    if (!compute_body_mass(model, body, chord, &properties, &closed, error)) return false;
    put_number(out, "chord_tolerance", chord);
    put_number(out, "volume", properties.volume);
    put_number(out, "area", properties.area);
    put_number(out, "mass", properties.volume * density);
    put_number(out, "density", density);
    put_vec(out, "centroid", properties.centroid);
    // REPORTED, BECAUSE THE NUMBERS MEAN NOTHING WITHOUT IT. An open
    // surface still produces a volume from the divergence theorem;
    // it is just not the volume of anything.
    put_bool(out, "closed", closed);
    JsonValue inertia;
    json_init(&inertia);
    json_set_array(&inertia);
    for (int i = 0; i < 3; ++i) {
        JsonValue *row = json_array_push(&inertia);
        json_set_array(row);
        for (int j = 0; j < 3; ++j) push_number(row, properties.inertia[i][j] * density);
    }
    put_value(out, "inertia", &inertia);
    return true;
}

static bool part_validate(const Document *document, const JsonValue *params, JsonValue *out, Str *error) {
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(&document->model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    CadValidationReport report;
    cad_validation_report_init(&report);
    const CadValidationOptions options = cad_validation_options_default();
    const bool ok = cad_validate_body(&document->model, body, &report, &options);
    put_bool(out, "ok", ok);
    put_number(out, "errors", cad_validation_report_error_count(&report));
    put_number(out, "warnings", cad_validation_report_warning_count(&report));
    JsonValue problems;
    json_init(&problems);
    json_set_array(&problems);
    for (size_t i = 0; i < report.diagnostics.len; ++i) {
        const CadDiagnostic *diagnostic = &report.diagnostics.items[i];
        JsonValue *one = json_array_push(&problems);
        json_set_object(one);
        put_cstr(one, "severity", diagnostic->severity == CAD_SEVERITY_ERROR ? "error" : "warning");
        put_string(one, "category", str_view(&diagnostic->category));
        put_string(one, "what", str_view(&diagnostic->message));
        put_number(one, "entity", (double)(long long)diagnostic->entity);
    }
    put_value(out, "problems", &problems);
    if (report.body_genus.len > 0) put_number(out, "genus", report.body_genus.items[0]);
    cad_validation_report_free(&report);
    return true;
}

static bool part_export(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    Document *document = doc_of(s, params, error);
    if (document == NULL) return false;
    const StrView path = as_string(get(params, "path"), "");
    if (path.len == 0) {
        set_error(error, "an export needs a path");
        return false;
    }
    Str format = str_from(as_string(get(params, "format"), ""));
    if (format.len == 0) lower_extension(path, &format);
    if (sv_eq_cstr(str_view(&format), "stp")) str_set(&format, SV_LIT("step"));
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    if (contains(params, "body")) {
        array_push(&bodies, as_int(get(params, "body"), 0));
    } else {
        for (size_t i = 0; i < document->model.bodies.len; ++i) array_push(&bodies, document->model.bodies.items[i].id);
    }
    bool ok = false;
    Str text = STR_INIT;
    if (bodies.len == 0) {
        set_error(error, "there is nothing in this document to export");
        goto done;
    }
    const StrView f = str_view(&format);
    Str e = STR_INIT;
    bool made = false;
    if (sv_eq_cstr(f, "step")) {
        const CadStepWriteOptions options = {SV_LIT("mep"), SV_LIT(""), SV_LIT("mep CAD export"), SV_LIT(""),
                                             SV_LIT("AUTOMOTIVE_DESIGN { 1 0 10303 214 3 1 1 }")};
        made = cad_write_step_shapes(&document->model, bodies.items, bodies.len, &text, &e, &options);
    } else if (sv_eq_cstr(f, "stl") || sv_eq_cstr(f, "obj") || sv_eq_cstr(f, "gltf")) {
        const CadMeshExportOptions options = {CAD_TESSELLATION_OPTIONS_INIT, SV_LIT("mep"), false};
        if (sv_eq_cstr(f, "stl")) {
            made = cad_write_stl(&document->model, bodies.items, bodies.len, &text, &e, &options);
        } else if (sv_eq_cstr(f, "obj")) {
            made = cad_write_obj(&document->model, bodies.items, bodies.len, &text, &e, &options);
        } else {
            made = cad_write_gltf(&document->model, bodies.items, bodies.len, &text, &e, &options);
        }
    } else {
        set_error3(error, "unknown export format '", f, "'; step, stl, obj and gltf are written");
        goto done;
    }
    take_error(error, &e);
    if (!made) goto done;
    if (!write_text_file(path, str_view(&text), error)) goto done;
    put_string(out, "path", path);
    put_string(out, "format", f);
    put_number(out, "bytes", (double)(long long)text.len);
    put_number(out, "bodies", (int)bodies.len);
    ok = true;
done:
    str_free(&text);
    str_free(&format);
    array_free(&bodies);
    return ok;
}

static bool part_import(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    const StrView path = as_string(get(params, "path"), "");
    Str format = str_from(as_string(get(params, "format"), ""));
    if (format.len == 0) lower_extension(path, &format);
    if (sv_eq_cstr(str_view(&format), "stp")) str_set(&format, SV_LIT("step"));
    Str text = STR_INIT;
    if (!read_text_file(path, &text, error)) {
        str_free(&format);
        return false;
    }
    Document *document = xcalloc(1, sizeof *document);
    cad_model_init(&document->model);
    document->title = str_from(path);
    document->path = str_from(path);
    JsonValue warnings;
    json_init(&warnings);
    json_set_array(&warnings);
    int features = 0;
    double volume = 0.0;
    bool ok = false;
    const StrView f = str_view(&format);
    if (sv_eq_cstr(f, "step")) {
        CadStepReadReport report;
        cad_step_read_report_init(&report);
        const CadStepReadOptions options = CAD_STEP_READ_OPTIONS_INIT;
        if (!cad_read_step_text(str_view(&text), &document->model, &report, &options)) {
            if (report.error.len == 0) {
                set_error(error, "the STEP file could not be read");
            } else {
                str_set(error, str_view(&report.error));
            }
            cad_step_read_report_free(&report);
            goto done;
        }
        for (size_t i = 0; i < report.warnings.len; ++i) push_string(&warnings, str_view(&report.warnings.items[i]));
        cad_step_read_report_free(&report);
        if (!finish(&document->model, error)) goto done;
    } else if (sv_eq_cstr(f, "mepcad")) {
        // A `.mepcad` FILE IS A FEATURE TREE AND NOTHING ELSE -- no
        // faces, no surfaces, no geometry at all -- so reading one is
        // reading the operations and then replaying them. That is
        // what makes this worth having here rather than routing
        // through STEP: the same file opens in the editor's CAD pane
        // as an editable part, and opens here as the body it builds.
        // A STEP export of it would be neither.
        //
        // Nothing is *written* back. The headless session holds an
        // evaluated model built by primitives and booleans, with no
        // history to record; Part K.5 says so and this does not
        // change it. The traffic is one way on purpose.
        CadDoc read;
        cad_doc_init(&read);
        if (!cad_doc_read(str_view(&text), &read, error)) {
            cad_doc_free(&read);
            goto done;
        }
        Str rebuild_error = STR_INIT;
        if (!cad_feature_tree_rebuild(&read.tree, &rebuild_error)) {
            if (rebuild_error.len == 0) {
                set_error(error, "the feature tree would not rebuild");
            } else {
                take_error(error, &rebuild_error);
            }
            str_free(&rebuild_error);
            cad_doc_free(&read);
            goto done;
        }
        str_free(&rebuild_error);
        cad_model_free(&document->model);
        cad_model_copy(&document->model, &read.tree.model);
        if (read.title.len > 0) str_set(&document->title, str_view(&read.title));
        features = (int)read.tree.features.len;
        volume = cad_feature_tree_volume(&read.tree);
        cad_doc_free(&read);
        // Deliberately NOT run through finish: the tree's own rebuild
        // has already produced a finished model, and re-running the
        // topology fixups over it is at best wasted work and at worst
        // a second opinion about a model that already had one.
    } else {
        set_error3(error, "unknown import format '", f, "'; step and mepcad are read into a model");
        goto done;
    }
    const int id = s->next_id++;
    put_number(out, "document", id);
    put_number(out, "bodies", (int)document->model.bodies.len);
    put_value(out, "warnings", &warnings);
    if (features > 0) {
        put_number(out, "features", features);
        put_number(out, "volume", volume);
    }
    handles_put(&s->documents, id, document);
    document = NULL;
    ok = true;
done:
    if (document != NULL) {
        document_free(document);
        free(document);
    }
    json_free(&warnings);
    str_free(&text);
    str_free(&format);
    return ok;
}

static bool fem_mesh_method(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    Document *document = doc_of(s, params, error);
    if (document == NULL) return false;
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(&document->model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    // A TARGET SIZE IN THE MODEL'S OWN UNITS, defaulting to a tenth
    // of its diagonal. An absolute default would be wrong for every
    // model but one, and the commonest way to get an unusable mesh
    // out of any mesher is to ask it for the wrong size without
    // realising the units are not what you thought.
    const double scale = model_scale(&document->model);
    const double size = as_double(get(params, "size"), scale * 0.1);
    const int order = as_int(get(params, "order"), 1);
    const StrView how = as_string(get(params, "method"), "tetrahedra");

    // SWEEPING WAS ON THE INSIDE AND NOT ON THE SURFACE, which meant
    // the one mesher that suits a prismatic part was unreachable by
    // anybody driving mep rather than linking it. Part G.6 built it
    // for exactly the case the tetrahedral pipeline is worst at:
    // Hex8 under bending against Tet4 under bending is not a close
    // contest, and an extruded profile is precisely the sort of part
    // that gets bent. Every plate, beam and membrane benchmark in
    // examples/nafems is an extruded profile.
    MeshRecord *record = xcalloc(1, sizeof *record);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    bool ok = false;
    if (sv_eq_cstr(how, "sweep") || sv_eq_cstr(how, "hexahedra") || sv_eq_cstr(how, "hex")) {
        FemSweepMeshOptions sweep = FEM_SWEEP_MESH_OPTIONS_INIT;
        sweep.sizing.target = size;
        sweep.surface.sizing.target = size;
        sweep.layers = as_int(get(params, "layers"), 0);
        const bool made = fem_mesh_sweep(&document->model, body, &sweep, &record->mesh, &report);
        fem_sweep_mesh_options_free(&sweep);
        if (!made) {
            if (report.error.len == 0) {
                set_error(error, "the body could not be swept into hexahedra; it has to be one"
                                 " planar face swept onto a parallel one");
            } else {
                str_set(error, str_view(&report.error));
            }
            goto done;
        }
    } else if (sv_eq_cstr(how, "tetrahedra") || sv_eq_cstr(how, "tet") || sv_eq_cstr(how, "tets")) {
        FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
        options.surface.sizing.target = size;
        const bool made = fem_mesh_body(&document->model, &body, 1, &options, &record->mesh, &report);
        fem_volume_mesh_options_free(&options);
        if (!made) {
            if (report.error.len == 0) {
                set_error(error, "the body could not be meshed");
            } else {
                str_set(error, str_view(&report.error));
            }
            goto done;
        }
    } else {
        set_error3(error, "no meshing method called '", how, "'; tetrahedra and sweep are offered");
        goto done;
    }
    if (order >= 2 && record->mesh.hexes.len == 0) {
        FemMeshReport curved;
        fem_mesh_report_init(&curved);
        if (!fem_make_second_order(&document->model, &record->mesh, &curved)) {
            if (curved.error.len == 0) {
                set_error(error, "the mesh could not be made second order");
            } else {
                str_set(error, str_view(&curved.error));
            }
            fem_mesh_report_free(&curved);
            goto done;
        }
        fem_mesh_report_free(&curved);
    }
    const int id = s->next_id++;
    record->document = as_int(get(params, "document"), -1);
    record->worst_dihedral = report.min_dihedral;
    put_number(out, "mesh", id);
    put_number(out, "nodes", (int)record->mesh.nodes.len);
    put_number(out, "elements",
               record->mesh.hexes.len == 0 ? (int)record->mesh.tets.len : (int)record->mesh.hexes.len);
    put_cstr(out, "shape", record->mesh.hexes.len == 0 ? "tetrahedra" : "hexahedra");
    put_number(out, "order", record->mesh.tets10.len == 0 ? 1 : 2);
    put_number(out, "worst_dihedral", record->worst_dihedral);
    put_number(out, "target_size", size);
    handles_put(&s->meshes, id, record);
    record = NULL;
    ok = true;
done:
    if (record != NULL) {
        mesh_record_free(record);
        free(record);
    }
    fem_mesh_report_free(&report);
    return ok;
}

static bool fem_study_method(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    if (doc_of(s, params, error) == NULL) return false;
    const int id = s->next_id++;
    StudyRecord *record = xcalloc(1, sizeof *record);
    record->document = as_int(get(params, "document"), -1);
    fem_study_init(&record->study);
    str_set(&record->study.name, as_string(get(params, "name"), "study"));
    // A DEFAULT MATERIAL, so that a study is solvable the moment it
    // has a support and a load. Steel rather than nothing, because a
    // study with no material at all fails at bind time with a message
    // about an index, and the commonest thing anyone wants is steel.
    FemStudyMaterial steel;
    fem_study_material_init(&steel);
    str_set(&steel.name, SV_LIT("steel"));
    array_push(&record->study.materials, steel);
    put_number(out, "study", id);
    put_string(out, "material", str_view(&steel.name));
    handles_put(&s->studies, id, record);
    return true;
}

static bool fem_material_method(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    StudyRecord *study = study_of(s, params, error);
    if (study == NULL) return false;
    FemStudyMaterial material;
    fem_study_material_init(&material);
    str_set(&material.name, as_string(get(params, "name"), "material"));
    fem_material_curve_constant(as_double(get(params, "youngs_modulus"), 210e9), &material.youngs_modulus);
    fem_material_curve_constant(as_double(get(params, "poissons_ratio"), 0.3), &material.poissons_ratio);
    material.density = as_double(get(params, "density"), 7850.0);
    fem_material_curve_constant(as_double(get(params, "thermal_expansion"), 1.2e-5), &material.thermal_expansion);
    if (!(fem_material_curve_at(&material.youngs_modulus, 20.0) > 0.0)) {
        fem_study_material_free(&material);
        set_error(error, "the modulus must be positive");
        return false;
    }
    const double nu = fem_material_curve_at(&material.poissons_ratio, 20.0);
    // HALF IS INCOMPRESSIBLE AND THE CONSTITUTIVE MATRIX DIVIDES BY
    // (1 - 2 nu). Refusing it here says so; letting it through gives
    // an infinity that surfaces as a solver failure four calls later.
    if (!(nu > -1.0 && nu < 0.5)) {
        fem_study_material_free(&material);
        set_error(error, "Poisson's ratio must be between -1 and 0.5, exclusive");
        return false;
    }
    FemStudyMaterials *materials = &study->study.materials;
    for (size_t i = 0; i < materials->len; ++i) fem_study_material_free(&materials->items[i]);
    array_clear(materials);
    array_push(materials, material);
    put_number(out, "materials", (int)materials->len);
    put_string(out, "name", str_view(&materials->items[0].name));
    return true;
}

static bool fem_condition(CadFemSession *s, bool support_method, const JsonValue *params, JsonValue *out,
                          Str *error) {
    StudyRecord *study = study_of(s, params, error);
    if (study == NULL) return false;
    const Document *document = handles_find(&s->documents, study->document);
    if (document == NULL) {
        set_error(error, "the study's document has been closed");
        return false;
    }
    const bool gravity = sv_eq_cstr(as_string(get(params, "kind"), ""), "gravity");
    FemTarget target;
    fem_target_init(&target);
    if (contains(params, "edge")) {
        const CadEntityId edge = as_int(get(params, "edge"), 0);
        if (cad_model_edge(&document->model, edge) == NULL) {
            set_error(error, "no such edge in the study's document");
            return false;
        }
        fem_edge_target(&document->model, edge, 1, &target);
    } else if (!gravity) {
        const CadEntityId face = as_int(get(params, "face"), 0);
        if (cad_model_face(&document->model, face) == NULL) {
            set_error(error, "no such face in the study's document");
            return false;
        }
        // CAPTURED AS A PERSISTENT NAME, not as an id. That is the
        // whole of Part B.4 and the reason a study survives the body
        // being rebuilt at a different size -- which an adaptive loop
        // does on every cycle.
        fem_face_target(&document->model, face, 1, &target);
    }
    if (support_method) {
        FemSupport support;
        fem_support_init(&support);
        str_set(&support.label, as_string(get(params, "label"), "support"));
        fem_target_free(&support.where);
        support.where = target;
        const JsonValue *fixed = get(params, "fixed");
        if (is_array(fixed)) {
            for (int axis = 0; axis < 3; ++axis) {
                support.fixed[axis] = axis < (int)fixed->len ? as_bool(&fixed->items[axis], true) : false;
            }
        }
        array_push(&study->study.supports, support);
        put_number(out, "supports", (int)study->study.supports.len);
        return true;
    }
    FemLoad load;
    fem_load_init(&load);
    str_set(&load.label, as_string(get(params, "label"), "load"));
    fem_target_free(&load.where);
    load.where = target;
    const StrView kind = as_string(get(params, "kind"), "");
    if (sv_eq_cstr(kind, "force")) {
        load.kind = FEM_LOAD_FORCE;
    } else if (sv_eq_cstr(kind, "pressure")) {
        load.kind = FEM_LOAD_PRESSURE;
    } else if (sv_eq_cstr(kind, "traction")) {
        load.kind = FEM_LOAD_TRACTION;
    } else if (sv_eq_cstr(kind, "gravity")) {
        load.kind = FEM_LOAD_GRAVITY;
    } else {
        set_error3(error, "kind must be force, pressure, traction or gravity, not '", kind, "'");
        fem_load_free(&load);
        return false;
    }
    load.magnitude = as_double(get(params, "magnitude"), 0.0);
    load.vector = read_vec(get(params, "vector"), cad_v3(0, 0, 0));
    if (load.kind == FEM_LOAD_PRESSURE && load.magnitude == 0.0) {
        set_error(error, "a pressure needs a magnitude");
        fem_load_free(&load);
        return false;
    }
    if (load.kind != FEM_LOAD_PRESSURE && !(cad_v3_length_squared(load.vector) > 0.0)) {
        set_error(error, "a force, traction or gravity load needs a vector");
        fem_load_free(&load);
        return false;
    }
    array_push(&study->study.loads, load);
    put_number(out, "loads", (int)study->study.loads.len);
    return true;
}

static bool fem_solve_method(CadFemSession *s, bool modal, const JsonValue *params, JsonValue *out, Str *error) {
    StudyRecord *study = study_of(s, params, error);
    if (study == NULL) return false;
    MeshRecord *mesh = mesh_of(s, params, error);
    if (mesh == NULL) return false;
    if (mesh->document != study->document) {
        set_error(error, "the mesh and the study are of different documents");
        return false;
    }
    const Document *document = handles_find(&s->documents, study->document);
    if (document == NULL) {
        set_error(error, "the study's document has been closed");
        return false;
    }
    ResultRecord *record = xmalloc(sizeof *record);
    result_record_init(record);
    record->document = study->document;
    record->study = as_int(get(params, "study"), -1);
    record->mesh = as_int(get(params, "mesh"), -1);
    FemBindReport bind;
    fem_bind_report_init(&bind);
    const FemBindOptions bind_options = FEM_BIND_OPTIONS_INIT;
    JsonValue warnings;
    json_init(&warnings);
    bool ok = false;
    if (!fem_bind_study(&document->model, &mesh->mesh, &study->study, &bind_options, &record->model, &bind)) {
        if (bind.error.len == 0) {
            set_error(error, "the study could not be attached to the mesh");
        } else {
            str_set(error, str_view(&bind.error));
        }
        goto done;
    }
    json_set_array(&warnings);
    for (size_t i = 0; i < bind.warnings.len; ++i) push_string(&warnings, str_view(&bind.warnings.items[i]));

    if (!modal) {
        const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
        if (!fem_solve_static(&record->model, NULL, 0, &options, &record->result)) {
            str_set(error, str_view(&record->result.error));
            goto done;
        }
        const int node_count = fem_analysis_model_node_count(&record->model);
        double *flat = xcalloc((size_t)(node_count * 3) + 1, sizeof *flat);
        for (int node = 0; node < node_count; ++node) {
            flat[node * 3 + 0] = record->result.displacement.items[node].x;
            flat[node * 3 + 1] = record->result.displacement.items[node].y;
            flat[node * 3 + 2] = record->result.displacement.items[node].z;
        }
        FemErrorEstimate estimate;
        fem_error_estimate_init(&estimate);
        Str ignored = STR_INIT;
        // THE ERROR ESTIMATE COMES BACK WITH EVERY SOLVE, not only
        // from the adaptive loop. A stress number without any idea of
        // how converged it is, handed to something that will act on
        // it, is the single most dangerous output this whole system
        // produces; it costs one pass over the elements to say.
        if (fem_estimate_error(&record->model, flat, (size_t)(node_count * 3), &record->result.stress, &estimate,
                               &ignored)) {
            put_number(out, "relative_error", estimate.relative_error);
        }
        str_free(&ignored);
        fem_error_estimate_free(&estimate);
        free(flat);
        put_number(out, "max_displacement", record->result.max_displacement);
        put_number(out, "max_displacement_node", record->result.max_displacement_node);
        put_number(out, "max_von_mises", record->result.max_von_mises);
        put_number(out, "max_von_mises_node", record->result.max_von_mises_node);
        put_number(out, "strain_energy", record->result.strain_energy);
        put_number(out, "equilibrium_residual", record->result.equilibrium_residual);
        put_string(out, "solver", str_view(&record->result.solver_used));
    } else {
        FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
        options.modes = max_int(1, as_int(get(params, "modes"), 6));
        if (!fem_solve_modal(&record->model, NULL, 0, &options, &record->modes)) {
            str_set(error, str_view(&record->modes.error));
            goto done;
        }
        record->has_modes = true;
        JsonValue frequencies;
        json_init(&frequencies);
        json_set_array(&frequencies);
        for (size_t i = 0; i < record->modes.frequency.len; ++i) {
            push_number(&frequencies, record->modes.frequency.items[i]);
        }
        put_value(out, "frequencies", &frequencies);
        put_number(out, "rigid_body_modes", record->modes.rigid_body_modes);
        put_bool(out, "sturm_agrees", record->modes.sturm_agrees);
    }
    const int id = s->next_id++;
    put_number(out, "result", id);
    put_number(out, "nodes", fem_analysis_model_node_count(&record->model));
    put_number(out, "elements", fem_analysis_model_element_count(&record->model));
    put_value(out, "warnings", &warnings);
    handles_put(&s->results, id, record);
    record = NULL;
    ok = true;
done:
    if (record != NULL) {
        result_record_free(record);
        free(record);
    }
    json_free(&warnings);
    fem_bind_report_free(&bind);
    return ok;
}

static bool fem_adapt_method(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    StudyRecord *study = study_of(s, params, error);
    if (study == NULL) return false;
    const Document *document = handles_find(&s->documents, study->document);
    if (document == NULL) {
        set_error(error, "the study's document has been closed");
        return false;
    }
    const CadEntityId body = as_int(get(params, "body"), 0);
    if (cad_model_body(&document->model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    FemAdaptOptions options = FEM_ADAPT_OPTIONS_INIT;
    options.cycles = max_int(1, as_int(get(params, "cycles"), 3));
    options.target_relative_error = as_double(get(params, "target"), 0.05);
    const double scale = model_scale(&document->model);
    options.mesh.surface.sizing.target = as_double(get(params, "size"), scale * 0.1);
    ResultRecord *record = xmalloc(sizeof *record);
    result_record_init(record);
    record->document = study->document;
    record->study = as_int(get(params, "study"), -1);
    FemAdaptReport report;
    memset(&report, 0, sizeof report);
    if (!fem_adaptive_solve(&document->model, &body, 1, &study->study, &options, &record->model, &record->result,
                            &report)) {
        str_set(error, str_view(&report.error));
        fem_adapt_report_free(&report);
        result_record_free(record);
        free(record);
        return false;
    }
    JsonValue cycles;
    json_init(&cycles);
    json_set_array(&cycles);
    for (size_t i = 0; i < report.cycles.len; ++i) {
        const FemAdaptCycle *cycle = &report.cycles.items[i];
        JsonValue *one = json_array_push(&cycles);
        json_set_object(one);
        put_number(one, "elements", cycle->elements);
        put_number(one, "nodes", cycle->nodes);
        put_number(one, "relative_error", cycle->relative_error);
        put_number(one, "strain_energy", cycle->strain_energy);
        put_number(one, "max_von_mises", cycle->max_von_mises);
        put_number(one, "refined", cycle->refined);
    }
    const int id = s->next_id++;
    put_number(out, "result", id);
    put_value(out, "cycles", &cycles);
    put_bool(out, "reached_target", report.reached_target);
    put_bool(out, "stopped_early", report.stopped_early);
    if (report.stopped_early) put_string(out, "stop_reason", str_view(&report.stop_reason));
    put_number(out, "nodes", fem_analysis_model_node_count(&record->model));
    put_number(out, "elements", fem_analysis_model_element_count(&record->model));
    fem_adapt_report_free(&report);
    handles_put(&s->results, id, record);
    return true;
}

static bool fem_summary(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    const ResultRecord *record = result_of(s, params, error);
    if (record == NULL) return false;
    put_number(out, "nodes", fem_analysis_model_node_count(&record->model));
    put_number(out, "elements", fem_analysis_model_element_count(&record->model));
    put_bool(out, "modal", record->has_modes);
    if (record->has_modes) {
        JsonValue frequencies;
        json_init(&frequencies);
        json_set_array(&frequencies);
        for (size_t i = 0; i < record->modes.frequency.len; ++i) {
            push_number(&frequencies, record->modes.frequency.items[i]);
        }
        put_value(out, "frequencies", &frequencies);
        return true;
    }
    put_number(out, "max_displacement", record->result.max_displacement);
    put_number(out, "max_von_mises", record->result.max_von_mises);
    put_number(out, "strain_energy", record->result.strain_energy);
    put_number(out, "equilibrium_residual", record->result.equilibrium_residual);
    return true;
}

// fem.field, fem.probe, fem.path and fem.export: everything that reads
// one scalar field of a static result.
static bool fem_field_methods(CadFemSession *s, StrView method, const JsonValue *params, JsonValue *out,
                              Str *error) {
    const ResultRecord *record = result_of(s, params, error);
    if (record == NULL) return false;
    if (record->has_modes) {
        set_error(error, "this result is a modal one; it has frequencies and mode shapes rather"
                         " than a stress field");
        return false;
    }
    bool known = false;
    const StrView name = as_string(get(params, "field"), "von_mises");
    const FemScalarField which = resolve_field(name, &known);
    if (!known) {
        set_error3(error, "no field called '", name, "'");
        return false;
    }
    const char *field_name = fem_scalar_field_name(which);
    CadDoubles values = CAD_DOUBLES_INIT;
    if (!sample_field(record, which, as_double(get(params, "strength"), 250e6), &values, error)) return false;
    const FemAnalysisModel *model = &record->model;
    const int node_count = fem_analysis_model_node_count(model);
    bool ok = false;
    FemTable table = {STRLIST_INIT, {NULL, 0, 0}};
    Str text = STR_INIT;
    Str format = STR_INIT;

    if (sv_eq_cstr(method, "fem.field")) {
        int lowest = -1;
        int highest = -1;
        for (int node = 0; node < node_count; ++node) {
            if (!isfinite(values.items[node])) continue;
            if (lowest < 0 || values.items[node] < values.items[lowest]) lowest = node;
            if (highest < 0 || values.items[node] > values.items[highest]) highest = node;
        }
        put_cstr(out, "field", field_name);
        put_bool(out, "larger_is_worse", fem_larger_is_worse(which));
        if (lowest >= 0) {
            put_number(out, "min", values.items[lowest]);
            put_number(out, "min_node", lowest);
            put_vec(out, "at_min", model->nodes.items[lowest]);
        }
        if (highest >= 0) {
            put_number(out, "max", values.items[highest]);
            put_number(out, "max_node", highest);
            put_vec(out, "at_max", model->nodes.items[highest]);
        }
        ok = true;
        goto done;
    }

    if (sv_eq_cstr(method, "fem.probe")) {
        CadVec3s at = {NULL, 0, 0};
        const JsonValue *points = get(params, "points");
        for (size_t i = 0; i < item_count(points); ++i) array_push(&at, read_vec(&points->items[i], cad_v3(0, 0, 0)));
        if (at.len == 0) {
            set_error(error, "probe needs at least one point");
            goto done;
        }
        FemAnalysisModel view = nodes_and_elements_view(model);
        FemProbes probes = {NULL, 0, 0};
        const bool probed = fem_probe_points(&view, values.items, values.len, at.items, at.len, &probes, error);
        free(view.elements.items);
        array_free(&at);
        if (!probed) {
            array_free(&probes);
            goto done;
        }
        JsonValue list;
        json_init(&list);
        json_set_array(&list);
        for (size_t i = 0; i < probes.len; ++i) {
            JsonValue *one = json_array_push(&list);
            json_set_object(one);
            put_vec(one, "at", probes.items[i].at);
            put_number(one, "value", probes.items[i].value);
            put_bool(one, "inside", probes.items[i].inside);
            put_number(one, "distance", probes.items[i].distance);
        }
        array_free(&probes);
        put_cstr(out, "field", field_name);
        put_value(out, "probes", &list);
        ok = true;
        goto done;
    }

    const bool exporting = sv_eq_cstr(method, "fem.export");
    const bool along_a_path = contains(params, "from") && contains(params, "to");
    if (along_a_path || !exporting) {
        const CadVec3 through[2] = {read_vec(get(params, "from"), cad_v3(0, 0, 0)),
                                    read_vec(get(params, "to"), cad_v3(0, 0, 0))};
        FemAnalysisModel view = nodes_and_elements_view(model);
        FemPathSamples path = {NULL, 0, 0};
        const bool sampled = fem_probe_path(&view, values.items, values.len, through, 2,
                                            max_int(2, as_int(get(params, "samples"), 20)), &path, error);
        free(view.elements.items);
        if (!sampled) {
            array_free(&path);
            goto done;
        }
        fem_path_table(path.items, path.len, sv_from_cstr(field_name), &table);
        if (!exporting) {
            JsonValue rows;
            json_init(&rows);
            json_set_array(&rows);
            for (size_t i = 0; i < path.len; ++i) {
                JsonValue *one = json_array_push(&rows);
                json_set_object(one);
                put_number(one, "distance", path.items[i].distance);
                put_vec(one, "at", path.items[i].at);
                put_number(one, "value", path.items[i].value);
                put_bool(one, "inside", path.items[i].inside);
            }
            array_free(&path);
            put_cstr(out, "field", field_name);
            put_value(out, "rows", &rows);
            fem_table_to_csv(&table, &text);
            put_string(out, "csv", str_view(&text));
            ok = true;
            goto done;
        }
        array_free(&path);
    } else {
        // Every node, when no path was named: the whole field, which
        // is what someone exporting to plot elsewhere usually wants.
        strlist_push_cstr(&table.columns, "node");
        strlist_push_cstr(&table.columns, "x");
        strlist_push_cstr(&table.columns, "y");
        strlist_push_cstr(&table.columns, "z");
        strlist_push_cstr(&table.columns, field_name);
        for (int node = 0; node < node_count; ++node) {
            const CadVec3 p = model->nodes.items[node];
            CadDoubles row = CAD_DOUBLES_INIT;
            array_push(&row, (double)node);
            array_push(&row, p.x);
            array_push(&row, p.y);
            array_push(&row, p.z);
            array_push(&row, values.items[node]);
            array_push(&table.rows, row);
        }
    }
    const StrView path = as_string(get(params, "path"), "");
    if (path.len == 0) {
        set_error(error, "an export needs a path");
        goto done;
    }
    str_set(&format, as_string(get(params, "format"), ""));
    if (format.len == 0) lower_extension(path, &format);
    if (sv_eq_cstr(str_view(&format), "csv")) {
        fem_table_to_csv(&table, &text);
    } else if (sv_eq_cstr(str_view(&format), "org")) {
        fem_table_to_org(&table, &text);
    } else {
        set_error3(error, "unknown export format '", str_view(&format), "'; csv and org are written");
        goto done;
    }
    if (!write_text_file(path, str_view(&text), error)) goto done;
    put_string(out, "path", path);
    put_string(out, "format", str_view(&format));
    put_number(out, "rows", (int)table.rows.len);
    put_number(out, "bytes", (double)(long long)text.len);
    ok = true;
done:
    str_free(&format);
    str_free(&text);
    fem_table_free(&table);
    array_free(&values);
    return ok;
}

static bool fem_animate_method(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    const ResultRecord *record = result_of(s, params, error);
    if (record == NULL) return false;
    if (!record->has_modes) {
        set_error(error, "only a modal result has mode shapes to animate");
        return false;
    }
    FemAnimationOptions options = FEM_ANIMATION_OPTIONS_INIT;
    options.frames = max_int(1, as_int(get(params, "frames"), 24));
    options.amplitude_fraction = as_double(get(params, "amplitude"), 0.08);
    FemAnimation animation;
    fem_animation_init(&animation);
    if (!animate_mode(record, as_int(get(params, "mode"), 0), &options, &animation, error)) {
        fem_animation_free(&animation);
        return false;
    }
    put_number(out, "frames", animation.frames);
    put_number(out, "period", animation.period);
    put_number(out, "amplitude_scale", animation.amplitude_scale);
    JsonValue times;
    json_init(&times);
    json_set_array(&times);
    for (size_t i = 0; i < animation.time.len; ++i) push_number(&times, animation.time.items[i]);
    put_value(out, "time", &times);
    JsonValue frames;
    json_init(&frames);
    json_set_array(&frames);
    for (size_t f = 0; f < animation.displacement.len; ++f) {
        const CadVec3s *frame = &animation.displacement.items[f];
        JsonValue *one = json_array_push(&frames);
        json_set_array(one);
        for (size_t n = 0; n < frame->len; ++n) {
            push_number(one, frame->items[n].x);
            push_number(one, frame->items[n].y);
            push_number(one, frame->items[n].z);
        }
    }
    // FLATTENED, THREE NUMBERS PER NODE. A frame of ten thousand
    // nodes as ten thousand three-element arrays is an order of
    // magnitude more JSON than the same numbers laid end to end, and
    // an animation is the one call here that returns enough data for
    // that to matter.
    put_value(out, "displacement", &frames);
    fem_animation_free(&animation);
    return true;
}

static bool fem_nodes(CadFemSession *s, const JsonValue *params, JsonValue *out, Str *error) {
    const ResultRecord *record = result_of(s, params, error);
    if (record == NULL) return false;
    // FLATTENED, THREE NUMBERS PER NODE, matching fem.animate's own
    // layout -- which is the whole point of having this at all. A
    // mode shape identified by what it *is* rather than by where it
    // sits in the list needs the shape and the coordinates in the
    // same indexing, and until now the surface handed out the first
    // and kept the second.
    JsonValue nodes;
    json_init(&nodes);
    json_set_array(&nodes);
    for (size_t i = 0; i < record->model.nodes.len; ++i) {
        const CadVec3 p = record->model.nodes.items[i];
        push_number(&nodes, p.x);
        push_number(&nodes, p.y);
        push_number(&nodes, p.z);
    }
    put_number(out, "count", fem_analysis_model_node_count(&record->model));
    put_value(out, "nodes", &nodes);
    return true;
}

// The frames a movie or a still is drawn from: one displacement and one
// value per node, per frame.
typedef struct Frames {
    FemModeShapes displacement;
    struct {
        CadDoubles *items;
        size_t len, cap;
    } values;
} Frames;

static void frames_free(Frames *f) {
    fem_mode_shapes_free(&f->displacement);
    for (size_t i = 0; i < f->values.len; ++i) array_free(&f->values.items[i]);
    array_free(&f->values);
}

static bool fem_picture(CadFemSession *s, bool still, const JsonValue *params, JsonValue *out, Str *error) {
    const ResultRecord *record = result_of(s, params, error);
    if (record == NULL) return false;
    const StrView path = as_string(get(params, "path"), "");
    if (path.len == 0) {
        set_error(error, "a picture needs a path to be written to");
        return false;
    }

    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = max_int(64, as_int(get(params, "width"), 720));
    options.height = max_int(64, as_int(get(params, "height"), 540));
    options.fps = max_int(1, as_int(get(params, "fps"), 20));
    options.camera.orbit = as_bool(get(params, "orbit"), false);
    Str caption = str_from(as_string(get(params, "caption"), ""));
    Str units = STR_INIT;
    if (contains(params, "yaw")) options.camera.yaw = as_double(get(params, "yaw"), 0.0) * DEGREES;
    if (contains(params, "pitch")) options.camera.pitch = as_double(get(params, "pitch"), 0.0) * DEGREES;
    options.render.auto_scale_fraction = as_double(get(params, "amplitude"), 0.08);
    const StrView map = as_string(get(params, "color_map"), "viridis");
    bool ok = false;
    Frames frames;
    memset(&frames, 0, sizeof frames);
    if (sv_eq_cstr(map, "blue_to_red")) {
        options.render.color_map = FEM_COLOR_MAP_BLUE_TO_RED;
    } else if (sv_eq_cstr(map, "greyscale") || sv_eq_cstr(map, "grayscale")) {
        options.render.color_map = FEM_COLOR_MAP_GREYSCALE;
    } else if (!sv_eq_cstr(map, "viridis") && map.len != 0) {
        set_error3(error, "no colour map called '", map, "'");
        goto done;
    }

    const int frame_count = max_int(1, as_int(get(params, "frames"), 36));

    if (record->has_modes) {
        // A MODE HAS NO STRESS FIELD, so it is coloured by how far
        // each point moves. Colouring it by a stress would mean
        // inventing an amplitude for an eigenvector, and the whole
        // point of fem_animate.h's amplitude note is that there is
        // not one.
        FemAnimationOptions animation_options = FEM_ANIMATION_OPTIONS_INIT;
        animation_options.frames = frame_count;
        animation_options.amplitude_fraction = options.render.auto_scale_fraction;
        FemAnimation animation;
        fem_animation_init(&animation);
        const int mode = as_int(get(params, "mode"), 0);
        if (!animate_mode(record, mode, &animation_options, &animation, error)) {
            fem_animation_free(&animation);
            goto done;
        }
        if (units.len == 0) str_set(&units, SV_LIT("MOVEMENT"));
        if (caption.len == 0 && mode < (int)record->modes.frequency.len) {
            char text[96];
            snprintf(text, sizeof(text), "MODE %d   %.4g HZ", mode + 1, record->modes.frequency.items[mode]);
            str_set(&caption, sv_from_cstr(text));
        }
        // The animation's frames are taken over as they are.
        frames.displacement = animation.displacement;
        animation.displacement = (FemModeShapes){NULL, 0, 0};
        for (size_t f = 0; f < frames.displacement.len; ++f) {
            const CadVec3s *frame = &frames.displacement.items[f];
            CadDoubles magnitude = CAD_DOUBLES_INIT;
            for (size_t n = 0; n < frame->len; ++n) {
                const CadVec3 u = frame->items[n];
                array_push(&magnitude, sqrt(u.x * u.x + u.y * u.y + u.z * u.z));
            }
            array_push(&frames.values, magnitude);
        }
        fem_animation_free(&animation);
        // A still of a mode is that mode at its extreme, which is
        // frame zero: fem_animate_mode starts a cycle at the peak.
        if (still) {
            while (frames.displacement.len > 1) {
                --frames.displacement.len;
                array_free(&frames.displacement.items[frames.displacement.len]);
            }
            while (frames.values.len > 1) {
                --frames.values.len;
                array_free(&frames.values.items[frames.values.len]);
            }
        }
    } else {
        bool known = false;
        const StrView name = as_string(get(params, "field"), "von_mises");
        const FemScalarField which = resolve_field(name, &known);
        if (!known) {
            set_error3(error, "no field called '", name, "'");
            goto done;
        }
        CadDoubles field = CAD_DOUBLES_INIT;
        if (!sample_field(record, which, as_double(get(params, "strength"), 250e6), &field, error)) {
            array_free(&field);
            goto done;
        }
        if (units.len == 0) str_set(&units, sv_from_cstr(fem_scalar_field_name(which)));
        const CadVec3s *displacement = &record->result.displacement;
        if (still) {
            CadVec3s copy = {NULL, 0, 0};
            for (size_t n = 0; n < displacement->len; ++n) array_push(&copy, displacement->items[n]);
            array_push(&frames.displacement, copy);
            array_push(&frames.values, field);
            field = (CadDoubles)CAD_DOUBLES_INIT;
        } else {
            // THE LOAD GOING ON AND COMING OFF AGAIN, rather than a
            // still held for two seconds. A linear static result
            // scales exactly with the load, so every intermediate
            // frame is a real answer to a real load case rather than
            // an interpolation -- and a full cycle loops seamlessly,
            // which a ramp that stops at full load does not.
            for (int f = 0; f < frame_count; ++f) {
                const double phase = TWO_PI * (double)f / (double)frame_count;
                const double factor = 0.5 * (1.0 - cos(phase));
                CadVec3s step = {NULL, 0, 0};
                for (size_t n = 0; n < displacement->len; ++n) {
                    array_push(&step, cad_v3_scale(displacement->items[n], factor));
                }
                CadDoubles scaled = CAD_DOUBLES_INIT;
                for (size_t n = 0; n < field.len; ++n) array_push(&scaled, field.items[n] * factor);
                array_push(&frames.displacement, step);
                array_push(&frames.values, scaled);
            }
        }
        array_free(&field);
    }

    options.caption = str_view(&caption);
    options.units = str_view(&units);
    FemMovieReport report = FEM_MOVIE_REPORT_INIT;
    const FemAnalysisModel view = nodes_and_elements_view(&record->model);
    const bool made =
        still ? fem_write_still(&view, frames.displacement.items[0].items, frames.displacement.items[0].len,
                                frames.values.items[0].items, frames.values.items[0].len, &options, path, &report,
                                error)
              : fem_write_movie(&view, frames.displacement.items, frames.displacement.len, frames.values.items,
                                frames.values.len, &options, path, &report, error);
    free(view.elements.items);
    if (!made) goto done;
    put_string(out, "path", path);
    put_number(out, "width", report.width);
    put_number(out, "height", report.height);
    put_number(out, "field_min", report.field_min);
    put_number(out, "field_max", report.field_max);
    put_number(out, "bytes", (double)report.bytes);
    if (!still) {
        put_number(out, "frames", report.frames);
        put_number(out, "seconds", report.seconds);
    }
    ok = true;
done:
    frames_free(&frames);
    str_free(&caption);
    str_free(&units);
    return ok;
}

bool cad_fem_session_call(CadFemSession *s, StrView method, const JsonValue *params, JsonValue *out, Str *error) {
    json_set_object(out);
    str_clear(error);
    if (cad_fem_find_method(method) == NULL) {
        set_error3(error, "no such method: ", method, "");
        return false;
    }
#define IS(name) sv_eq_cstr(method, name)

    // --- Documents ---------------------------------------------------------
    if (IS("part.new")) {
        const int id = s->next_id++;
        Document *document = xcalloc(1, sizeof *document);
        cad_model_init(&document->model);
        document->title = str_from(as_string(get(params, "title"), "part"));
        handles_put(&s->documents, id, document);
        put_number(out, "document", id);
        return true;
    }
    if (IS("part.close")) return part_close(s, params, out, error);
    if (IS("part.list")) {
        part_list(s, out);
        return true;
    }

    // --- Primitives --------------------------------------------------------
    if (IS("part.box") || IS("part.cylinder") || IS("part.sphere")) return part_primitive(s, method, params, out, error);
    if (IS("part.boolean")) return part_boolean(s, params, out, error);
    if (IS("part.shell")) return part_shell(s, params, out, error);

    // --- Interrogation ------------------------------------------------------
    if (IS("part.info") || IS("part.edges") || IS("part.edge_at") || IS("part.faces") || IS("part.face_at") ||
        IS("part.mass") || IS("part.validate")) {
        const Document *document = doc_of(s, params, error);
        if (document == NULL) return false;
        if (IS("part.info")) {
            part_info(document, out);
            return true;
        }
        if (IS("part.edges")) return part_edges(document, params, out, error);
        if (IS("part.edge_at")) return part_edge_at(document, params, out, error);
        if (IS("part.faces") || IS("part.face_at")) return part_faces(document, IS("part.faces"), params, out, error);
        if (IS("part.mass")) return part_mass(document, params, out, error);
        return part_validate(document, params, out, error);
    }

    // --- Files ---------------------------------------------------------------
    if (IS("part.export")) return part_export(s, params, out, error);
    if (IS("part.import")) return part_import(s, params, out, error);

    // --- Meshing and studies --------------------------------------------------
    if (IS("fem.mesh")) return fem_mesh_method(s, params, out, error);
    if (IS("fem.study")) return fem_study_method(s, params, out, error);
    if (IS("fem.material")) return fem_material_method(s, params, out, error);
    if (IS("fem.support") || IS("fem.load")) return fem_condition(s, IS("fem.support"), params, out, error);

    // --- Solving ---------------------------------------------------------------
    if (IS("fem.solve") || IS("fem.modal")) return fem_solve_method(s, IS("fem.modal"), params, out, error);
    if (IS("fem.adapt")) return fem_adapt_method(s, params, out, error);

    // --- Reading results ----------------------------------------------------------
    if (IS("fem.summary")) return fem_summary(s, params, out, error);
    if (IS("fem.field") || IS("fem.probe") || IS("fem.path") || IS("fem.export")) {
        return fem_field_methods(s, method, params, out, error);
    }
    if (IS("fem.animate")) return fem_animate_method(s, params, out, error);
    if (IS("fem.nodes")) return fem_nodes(s, params, out, error);
    if (IS("fem.movie") || IS("fem.image")) return fem_picture(s, IS("fem.image"), params, out, error);
#undef IS

    set_error3(error, "the method '", method, "' is declared but not implemented");
    return false;
}
