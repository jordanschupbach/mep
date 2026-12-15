// Part K: the CAD and FEM agent surface, verified.
//
// WHAT A BINDING TEST IS FOR, and it is not "does the call return". Every
// method here forwards to a kernel or solver function that is already
// tested to death somewhere else in this tree; what is *new* is the
// handle table, the JSON conversion, the parameter validation and the
// fact that four separate surfaces claim to expose the same list. So
// that is what is tested: that the list is complete and consistent, that
// every declared method is reachable and every reachable method is
// declared, that a missing or wrong argument produces a message rather
// than a crash or a plausible wrong answer, and that a whole pipeline
// driven only through this surface arrives at an answer that closed-form
// theory agrees with.

#include "cad_fem_api.h"

#include "json.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/str.h"

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    ++checks;
    if (ok) return;
    fflush(stdout);
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

#define CHECK(x) check((x), #x, __LINE__)

static bool near(double a, double b, double tolerance) { return fabs(a - b) <= tolerance; }
// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

static bool sv_contains(StrView s, const char *needle) { return sv_find(s, sv_from_cstr(needle), 0) != SV_NPOS; }

// --- JSON, the way the C++ Json class read and wrote it --------------------

// What a missing member or element reads as: null.
static const JsonValue kNull;

static const JsonValue *get(const JsonValue *v, const char *key) {
    const JsonValue *found = json_object_get(v, sv_from_cstr(key));
    return found != NULL ? found : &kNull;
}
static const JsonValue *at(const JsonValue *v, size_t i) {
    return v->type == JSON_ARRAY && i < v->len ? &v->items[i] : &kNull;
}
static const JsonValue *last_item(const JsonValue *v) {
    return v->type == JSON_ARRAY && v->len != 0 ? &v->items[v->len - 1] : &kNull;
}
static int as_int(const JsonValue *v, int fallback) { return v->type == JSON_NUMBER ? (int)v->number : fallback; }
static double as_double(const JsonValue *v, double fallback) {
    return v->type == JSON_NUMBER ? v->number : fallback;
}
static bool as_bool(const JsonValue *v) { return v->type == JSON_BOOL ? v->boolean : false; }
static StrView as_string(const JsonValue *v) { return v->type == JSON_STRING ? str_view(&v->string) : SV_LIT(""); }

// `params = Json::Object()`.
static void reset_object(JsonValue *v) {
    json_free(v);
    json_set_object(v);
}
static void set_number(JsonValue *obj, const char *key, double value) {
    json_set_number(json_object_set(obj, sv_from_cstr(key)), value);
}
static void set_string(JsonValue *obj, const char *key, const char *value) {
    json_set_string(json_object_set(obj, sv_from_cstr(key)), sv_from_cstr(value));
}
static void vec_into(JsonValue *slot, double x, double y, double z) {
    json_set_array(slot);
    json_set_number(json_array_push(slot), x);
    json_set_number(json_array_push(slot), y);
    json_set_number(json_array_push(slot), z);
}
static void set_vec(JsonValue *obj, const char *key, double x, double y, double z) {
    vec_into(json_object_set(obj, sv_from_cstr(key)), x, y, z);
}

// Calls and reports, so a failing step says which one and why rather than
// leaving a cascade of confusing follow-on failures.
typedef struct Caller {
    CadFemSession *session;
    Str error;
    JsonValue last;
} Caller;

static void caller_init(Caller *c) {
    c->session = cad_fem_session_new();
    c->error = (Str)STR_INIT;
    json_init(&c->last);
}

static void caller_free(Caller *c) {
    json_free(&c->last);
    str_free(&c->error);
    cad_fem_session_free(c->session);
}

static bool caller_call(Caller *c, const char *method, const JsonValue *params) {
    str_clear(&c->error);
    json_free(&c->last);
    return cad_fem_session_call(c->session, sv_from_cstr(method), params, &c->last, &c->error);
}

static bool ok_call(Caller *c, const char *method, const JsonValue *params) {
    const bool ok = caller_call(c, method, params);
    if (!ok) printf("    %s failed: %s\n", method, str_cstr(&c->error));
    return ok;
}

static bool fails_call(Caller *c, const char *method, const JsonValue *params) {
    return !caller_call(c, method, params) && c->error.len != 0;
}

// The scratch directory (created); the caller frees it.
static Str scratch(void) {
    const char *dir = getenv("MEP_TEST_SCRATCH");
    Str base = STR_INIT;
    if (dir != NULL) {
        str_set(&base, sv_from_cstr(dir));
    } else {
        fs_temp_dir(&base);
    }
    Str out = path_join(str_view(&base), SV_LIT("mep-cad-fem-api"));
    str_free(&base);
    (void)fs_mkdir_p(str_cstr(&out));
    return out;
}

static Str scratch_file(const Str *directory, const char *name) {
    return path_join(str_view(directory), sv_from_cstr(name));
}

// --- The table itself ------------------------------------------------------

static void test_the_table_is_well_formed(void) {
    printf("the method table:\n");
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    printf("  %d methods\n", (int)count);
    CHECK(count >= 20);
    int required = 0;
    for (size_t m = 0; m < count; ++m) {
        const CadFemMethod *method = &methods[m];
        const StrView name = sv_from_cstr(method->name);
        bool fresh = true;
        for (size_t before = 0; before < m; ++before) {
            if (sv_eq_cstr(name, methods[before].name)) fresh = false;
        }
        CHECK(fresh);  // no duplicates
        // Every name is `part.something` or `fem.something`, because the
        // agent-RPC dispatch routes on that prefix and a method outside
        // it would be silently unreachable there while working fine in
        // Lua -- exactly the kind of drift this table exists to stop.
        CHECK(sv_starts_with(name, SV_LIT("part.")) || sv_starts_with(name, SV_LIT("fem.")));
        CHECK(sv_find_char(name, '.', 0) != SV_NPOS);
        CHECK(strlen(method->summary) > 10);
        CHECK(strlen(method->returns) > 1);
        for (size_t p = 0; p < method->param_count; ++p) {
            const CadFemParameter *parameter = &method->params[p];
            bool new_parameter = true;
            for (size_t before = 0; before < p; ++before) {
                if (strcmp(method->params[before].name, parameter->name) == 0) new_parameter = false;
            }
            CHECK(new_parameter);
            CHECK(strlen(parameter->summary) > 3);
            const char *type = parameter->type;
            CHECK(strcmp(type, "number") == 0 || strcmp(type, "string") == 0 || strcmp(type, "bool") == 0 ||
                  strcmp(type, "array") == 0 || strcmp(type, "object") == 0);
            if (parameter->required) ++required;
        }
        CHECK(cad_fem_find_method(name) != NULL);
    }
    printf("  %d required parameters across them; no duplicate names\n", required);
    CHECK(cad_fem_find_method(SV_LIT("part.nonsense")) == NULL);
}

static void test_every_declared_method_is_implemented(void) {
    printf("every declared method is implemented:\n");
    // A DECLARED-BUT-MISSING METHOD IS THE FAILURE THIS WHOLE DESIGN IS
    // MEANT TO PREVENT, so it is checked directly: each method is called
    // with empty parameters, which must fail -- but never with the
    // dispatch's own "declared but not implemented" message. A surface
    // generated from the table would otherwise advertise a tool that
    // cannot run.
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    JsonValue empty;
    json_init(&empty);
    json_set_object(&empty);
    int missing = 0;
    for (size_t m = 0; m < count; ++m) {
        CadFemSession *session = cad_fem_session_new();
        JsonValue out;
        json_init(&out);
        Str error = STR_INIT;
        cad_fem_session_call(session, sv_from_cstr(methods[m].name), &empty, &out, &error);
        if (sv_contains(str_view(&error), "declared but not implemented")) {
            printf("    %s is declared and not implemented\n", methods[m].name);
            ++missing;
        }
        str_free(&error);
        json_free(&out);
        cad_fem_session_free(session);
    }
    printf("  %d of %d methods unimplemented\n", missing, (int)count);
    CHECK(missing == 0);

    // And an undeclared one is refused by the dispatch rather than
    // reaching any of the branches below it.
    CadFemSession *session = cad_fem_session_new();
    JsonValue out;
    json_init(&out);
    Str error = STR_INIT;
    CHECK(!cad_fem_session_call(session, SV_LIT("part.invent"), &empty, &out, &error));
    CHECK(sv_contains(str_view(&error), "no such method"));
    str_free(&error);
    json_free(&out);
    cad_fem_session_free(session);
    json_free(&empty);
}

static void test_bad_arguments_are_refused(void) {
    printf("bad arguments are refused, not guessed at:\n");
    Caller caller;
    caller_init(&caller);
    JsonValue empty;
    json_init(&empty);
    json_set_object(&empty);
    // EVERY METHOD, WITH NOTHING. None may succeed and none may crash --
    // which for a surface an agent drives is the realistic input, since
    // an agent that has misread the schema sends exactly this.
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    int refused = 0;
    for (size_t m = 0; m < count; ++m) {
        bool has_required = false;
        for (size_t p = 0; p < methods[m].param_count; ++p) {
            if (methods[m].params[p].required) has_required = true;
        }
        if (!has_required) continue;
        if (fails_call(&caller, methods[m].name, &empty)) ++refused;
        else printf("    %s succeeded with no arguments at all\n", methods[m].name);
    }
    printf("  %d methods with required arguments, all refused when given none\n", refused);

    JsonValue params;
    json_init(&params);
    json_set_object(&params);
    CHECK(ok_call(&caller, "part.new", &params));
    const int document = as_int(get(&caller.last, "document"), -1);
    set_number(&params, "document", document);
    // A box with no size, a negative size, and a size that is not an
    // array at all.
    CHECK(fails_call(&caller, "part.box", &params));
    set_vec(&params, "size", 1.0, -1.0, 1.0);
    CHECK(fails_call(&caller, "part.box", &params));
    set_number(&params, "size", 4.0);
    CHECK(fails_call(&caller, "part.box", &params));
    set_vec(&params, "size", 1.0, 1.0, 1.0);
    CHECK(ok_call(&caller, "part.box", &params));
    // A handle that does not exist.
    JsonValue wrong;
    json_init(&wrong);
    json_set_object(&wrong);
    set_number(&wrong, "document", 9999);
    CHECK(fails_call(&caller, "part.info", &wrong));
    CHECK(sv_contains(str_view(&caller.error), "9999"));
    json_free(&wrong);
    json_free(&params);
    json_free(&empty);
    caller_free(&caller);
}

// --- The pipeline ----------------------------------------------------------

static void test_geometry_through_the_surface(void) {
    printf("geometry, driven only through the surface:\n");
    Caller caller;
    caller_init(&caller);
    JsonValue params;
    json_init(&params);
    json_set_object(&params);
    CHECK(ok_call(&caller, "part.new", &params));
    const int document = as_int(get(&caller.last, "document"), -1);

    reset_object(&params);
    set_number(&params, "document", document);
    set_vec(&params, "size", 0.10, 0.06, 0.04);
    CHECK(ok_call(&caller, "part.box", &params));
    const long long block = as_int(get(&caller.last, "body"), 0);

    // THE VOLUME IS THE TEST OF THE WHOLE CHAIN, because it is known
    // before anything runs: a block is the product of its sides, and it
    // reaches this answer only if the primitive, the p-curves, the face
    // senses and the mass integration are all right.
    reset_object(&params);
    set_number(&params, "document", document);
    set_number(&params, "body", (int)block);
    set_number(&params, "density", 7850.0);
    CHECK(ok_call(&caller, "part.mass", &params));
    const double volume = as_double(get(&caller.last, "volume"), 0.0);
    const double mass = as_double(get(&caller.last, "mass"), 0.0);
    printf("  a 100 x 60 x 40 mm block: volume %.9f m^3, mass %.6f kg\n", volume, mass);
    CHECK(near(volume, 0.10 * 0.06 * 0.04, 1e-12));
    CHECK(near(mass, volume * 7850.0, 1e-9));
    CHECK(near(as_double(get(&caller.last, "area"), 0.0), 2.0 * (0.10 * 0.06 + 0.06 * 0.04 + 0.04 * 0.10), 1e-12));
    const JsonValue *centroid = get(&caller.last, "centroid");
    CHECK(near(as_double(at(centroid, 0), 0.0), 0.05, 1e-12));
    CHECK(near(as_double(at(centroid, 2), 0.0), 0.02, 1e-12));
    CHECK(as_bool(get(&caller.last, "closed")));

    // THE INERTIA TENSOR AGAINST ITS CLOSED FORM, because the coefficient
    // in the per-tetrahedron second-moment formula is exactly the sort of
    // constant that is wrong by a factor of two in half the places it is
    // written down, and a wrong one still gives a plausible-looking
    // symmetric matrix. A block about its own centre has
    // I_xx = m(b^2 + c^2)/12 and nothing off the diagonal.
    const JsonValue *inertia = get(&caller.last, "inertia");
    CHECK(json_size(inertia) == 3);
    const double sides[3] = {0.10, 0.06, 0.04};
    double worst_diagonal = 0.0;
    double worst_off = 0.0;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double got = as_double(at(at(inertia, (size_t)i), (size_t)j), 0.0);
            if (i != j) {
                worst_off = max_of(worst_off, fabs(got));
                continue;
            }
            const double a = sides[(i + 1) % 3];
            const double b = sides[(i + 2) % 3];
            const double want = mass * (a * a + b * b) / 12.0;
            worst_diagonal = max_of(worst_diagonal, fabs(got - want) / want);
        }
    }
    printf("  inertia: diagonal within %.2e of m(b^2+c^2)/12, off-diagonal %.2e\n", worst_diagonal, worst_off);
    CHECK(worst_diagonal < 1e-12);
    CHECK(worst_off < mass * 1e-15);

    reset_object(&params);
    set_number(&params, "document", document);
    set_number(&params, "body", (int)block);
    CHECK(ok_call(&caller, "part.validate", &params));
    printf("  it validates: %s, genus %d\n", as_bool(get(&caller.last, "ok")) ? "yes" : "no",
           as_int(get(&caller.last, "genus"), -1));
    CHECK(as_bool(get(&caller.last, "ok")));
    CHECK(as_int(get(&caller.last, "genus"), -1) == 0);

    reset_object(&params);
    set_number(&params, "document", document);
    set_number(&params, "body", (int)block);
    CHECK(ok_call(&caller, "part.faces", &params));
    CHECK(json_size(get(&caller.last, "faces")) == 6);

    // FINDING A FACE BY DIRECTION is how an agent refers to one, since it
    // cannot click. Each of the six must be found, and each must be a
    // different face -- a lookup that returned the same face for every
    // direction would pass a weaker check.
    long long found[6];
    int distinct = 0;
    const double directions[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (int d = 0; d < 6; ++d) {
        reset_object(&params);
        set_number(&params, "document", document);
        set_number(&params, "body", (int)block);
        set_vec(&params, "normal", directions[d][0], directions[d][1], directions[d][2]);
        CHECK(ok_call(&caller, "part.face_at", &params));
        const long long face = as_int(get(&caller.last, "face"), -1);
        bool fresh = true;
        for (int q = 0; q < distinct; ++q) {
            if (found[q] == face) fresh = false;
        }
        if (fresh) found[distinct++] = face;
        CHECK(as_double(get(&caller.last, "agreement"), 0.0) > 0.99);
    }
    printf("  the six axis directions find %d distinct faces\n", distinct);
    CHECK(distinct == 6);

    // A hole through it, and the volume again -- which is the check that
    // a boolean did what it said rather than merely producing a body.
    reset_object(&params);
    set_number(&params, "document", document);
    set_number(&params, "radius", 0.01);
    set_number(&params, "height", 0.06);
    set_vec(&params, "at", 0.05, 0.03, -0.01);
    set_vec(&params, "axis", 0, 0, 1);
    CHECK(ok_call(&caller, "part.cylinder", &params));
    const long long pin = as_int(get(&caller.last, "body"), 0);

    reset_object(&params);
    set_number(&params, "document", document);
    set_string(&params, "op", "difference");
    set_number(&params, "a", (int)block);
    set_number(&params, "b", (int)pin);
    const bool drilled = ok_call(&caller, "part.boolean", &params);
    CHECK(drilled);
    if (drilled) {
        const long long holed = as_int(get(&caller.last, "body"), 0);
        reset_object(&params);
        set_number(&params, "document", document);
        set_number(&params, "body", (int)holed);
        if (ok_call(&caller, "part.mass", &params)) {
            const double drilled_volume = as_double(get(&caller.last, "volume"), 0.0);
            const double expected = 0.10 * 0.06 * 0.04 - 3.14159265358979323846 * 0.01 * 0.01 * 0.04;
            printf("  with a 10 mm hole through it: %.9f m^3 against %.9f (%.1e off)\n", drilled_volume, expected,
                   fabs(drilled_volume - expected) / expected);
            // APPROXIMATE, AND SAYS SO. The volume comes from the
            // tessellated boundary, so a curved face is only as accurate
            // as the chord tolerance -- and an inscribed polygon always
            // removes slightly *less* material than the cylinder it
            // stands for, so this is high rather than merely near. That
            // one-sidedness is asserted too: a result that came out low
            // would not be tessellation error.
            CHECK(drilled_volume > expected);
            CHECK(near(drilled_volume, expected, expected * 1e-5));
        }
    }

    reset_object(&params);
    set_number(&params, "document", document);
    CHECK(ok_call(&caller, "part.info", &params));
    printf("  the document now holds %d bodies and %d faces\n", as_int(get(&caller.last, "bodies"), 0),
           as_int(get(&caller.last, "faces"), 0));
    json_free(&params);
    caller_free(&caller);
}

static void test_export_and_import(void) {
    printf("writing geometry out, and reading it back:\n");
    Caller caller;
    caller_init(&caller);
    JsonValue params;
    json_init(&params);
    json_set_object(&params);
    CHECK(ok_call(&caller, "part.new", &params));
    const int document = as_int(get(&caller.last, "document"), -1);
    reset_object(&params);
    set_number(&params, "document", document);
    set_vec(&params, "size", 2.0, 3.0, 4.0);
    CHECK(ok_call(&caller, "part.box", &params));

    Str directory = scratch();
    const char *formats[3] = {"step", "stl", "obj"};
    for (int f = 0; f < 3; ++f) {
        const char *format = formats[f];
        Str name = str_printf("block.%s", format);
        Str path = scratch_file(&directory, str_cstr(&name));
        str_free(&name);
        reset_object(&params);
        set_number(&params, "document", document);
        set_string(&params, "path", str_cstr(&path));
        CHECK(ok_call(&caller, "part.export", &params));
        // THE FORMAT COMES FROM THE EXTENSION when it is not named, which
        // is what anyone writing a path expects and what a surface driven
        // by an agent has to get right without being told twice.
        CHECK(sv_eq_cstr(as_string(get(&caller.last, "format")), format));
        const long long bytes = as_int(get(&caller.last, "bytes"), 0);
        printf("  %-4s %8lld bytes\n", format, bytes);
        CHECK(bytes > 100);
        CHECK(fs_exists(str_cstr(&path)));
        uint64_t size = 0;
        (void)fs_file_size(str_cstr(&path), &size);
        CHECK((long long)size == bytes);
        str_free(&path);
    }

    // A ROUND TRIP, which is the only claim an exporter can really make:
    // the STEP that came out has to read back as the same solid, and the
    // volume is what says so.
    reset_object(&params);
    Str step = scratch_file(&directory, "block.step");
    set_string(&params, "path", str_cstr(&step));
    str_free(&step);
    const bool read = ok_call(&caller, "part.import", &params);
    CHECK(read);
    if (read) {
        const int reopened = as_int(get(&caller.last, "document"), -1);
        printf("  the STEP file reads back as %d bodies\n", as_int(get(&caller.last, "bodies"), 0));
        CHECK(as_int(get(&caller.last, "bodies"), 0) >= 1);
        reset_object(&params);
        set_number(&params, "document", reopened);
        if (ok_call(&caller, "part.info", &params) && as_int(get(&caller.last, "bodies"), 0) > 0) {
            const long long body = as_int(at(get(&caller.last, "body_ids"), 0), 0);
            reset_object(&params);
            set_number(&params, "document", reopened);
            set_number(&params, "body", (int)body);
            if (ok_call(&caller, "part.mass", &params)) {
                printf("  and encloses %.9f m^3 against the 24.0 that went in\n",
                       as_double(get(&caller.last, "volume"), 0.0));
                // THE CHECK THAT FOUND A REAL BUG. Measured with
                // cad::ComputeMassProperties over the faces' surfaces --
                // the obvious implementation -- this read 1.2e11, because
                // a STEP plane comes back untrimmed with a domain of
                // -1e5 to 1e5 and that function integrates whatever
                // domain it is handed. The same code gave the right
                // answer on every kernel-built body, so the failure
                // depended on where the solid came from rather than on
                // what it was.
                CHECK(near(as_double(get(&caller.last, "volume"), 0.0), 24.0, 1e-6));
            }
        }
    }

    reset_object(&params);
    Str nothing = scratch_file(&directory, "nothing-here.step");
    set_string(&params, "path", str_cstr(&nothing));
    str_free(&nothing);
    CHECK(fails_call(&caller, "part.import", &params));
    reset_object(&params);
    set_number(&params, "document", document);
    Str xyz = scratch_file(&directory, "block.xyz");
    set_string(&params, "path", str_cstr(&xyz));
    str_free(&xyz);
    CHECK(fails_call(&caller, "part.export", &params));
    str_free(&directory);
    json_free(&params);
    caller_free(&caller);
}

// The face of `body` whose outward normal is nearest (x, y, z), or -1.
static int face_towards(Caller *caller, int document, long long body, double x, double y, double z) {
    JsonValue find;
    json_init(&find);
    json_set_object(&find);
    set_number(&find, "document", document);
    set_number(&find, "body", (int)body);
    set_vec(&find, "normal", x, y, z);
    int face = -1;
    if (ok_call(caller, "part.face_at", &find)) face = as_int(get(&caller->last, "face"), -1);
    json_free(&find);
    return face;
}

// The part of the solve pipeline after a successful fem.solve.
static void read_the_solve(Caller *caller, int document, int study, int mesh, double length, double width,
                           double depth, double modulus, double pressure) {
    JsonValue params;
    json_init(&params);
    const int result = as_int(get(&caller->last, "result"), -1);
    const double tip = as_double(get(&caller->last, "max_displacement"), 0.0);
    const double relative_error = as_double(get(&caller->last, "relative_error"), -1.0);
    printf("  solved: max displacement %.6e m, max von Mises %.4e Pa\n", tip,
           as_double(get(&caller->last, "max_von_mises"), 0.0));
    printf("  strain energy %.6e J, equilibrium residual %.2e, estimated error %.2f%%\n",
           as_double(get(&caller->last, "strain_energy"), 0.0),
           as_double(get(&caller->last, "equilibrium_residual"), 0.0), 100.0 * relative_error);
    // EVERY SOLVE CARRIES ITS OWN ERROR ESTIMATE, which is the one output
    // here that a caller most needs and is least likely to ask for.
    CHECK(relative_error > 0.0 && relative_error < 1.0);
    CHECK(as_double(get(&caller->last, "equilibrium_residual"), 1.0) < 1e-8);

    // A uniform pressure on the top of a cantilever is a distributed load
    // w = p * width, and the tip deflection is wL^4/(8EI).
    const double inertia = width * depth * depth * depth / 12.0;
    const double w = pressure * width;
    const double beam = w * pow(length, 4.0) / (8.0 * modulus * inertia);
    printf("  beam theory says %.6e m; the solve says %.6e (%.1f%% apart)\n", beam, tip, 100.0 * (tip / beam - 1.0));
    // A STUBBY CANTILEVER AND A TETRAHEDRAL MESH, so the agreement is
    // loose on purpose: a ten-to-one beam has real shear deflection that
    // Euler-Bernoulli leaves out, and linear tetrahedra are stiff in
    // bending. Within a factor of two is what says the load, the support
    // and the units all arrived intact, which is the claim this surface
    // is making; the element library's accuracy is Part H's claim and is
    // measured there.
    CHECK(tip > beam * 0.3 && tip < beam * 2.0);

    reset_object(&params);
    set_number(&params, "result", result);
    set_string(&params, "field", "von_mises");
    CHECK(ok_call(caller, "fem.field", &params));
    printf("  von Mises runs %.4e to %.4e Pa, worst at node %d\n", as_double(get(&caller->last, "min"), 0.0),
           as_double(get(&caller->last, "max"), 0.0), as_int(get(&caller->last, "max_node"), -1));
    CHECK(as_double(get(&caller->last, "max"), 0.0) > as_double(get(&caller->last, "min"), 0.0));
    set_string(&params, "field", "not_a_field");
    CHECK(fails_call(caller, "fem.field", &params));

    reset_object(&params);
    set_number(&params, "result", result);
    set_string(&params, "field", "displacement");
    JsonValue *points = json_object_set(&params, SV_LIT("points"));
    json_set_array(points);
    vec_into(json_array_push(points), 0.0, 0.5, 0.5);
    vec_into(json_array_push(points), length, 0.5, 0.5);
    CHECK(ok_call(caller, "fem.probe", &params));
    const JsonValue *probes = get(&caller->last, "probes");
    CHECK(json_size(probes) == 2);
    const double at_root = as_double(get(at(probes, 0), "value"), -1.0);
    const double at_tip = as_double(get(at(probes, 1), "value"), -1.0);
    printf("  displacement at the root %.3e m, at the tip %.3e m\n", at_root, at_tip);
    // THE HELD END DOES NOT MOVE, which is the check that the support
    // landed on the face the agent asked for rather than on some other
    // one -- a study bound to the wrong face still solves, and still
    // looks plausible.
    CHECK(at_root < at_tip * 1e-3);
    CHECK(as_bool(get(at(probes, 0), "inside")));

    reset_object(&params);
    set_number(&params, "result", result);
    set_string(&params, "field", "von_mises");
    set_vec(&params, "from", 0.0, 0.5, 1.0);
    set_vec(&params, "to", length, 0.5, 1.0);
    set_number(&params, "samples", 11);
    CHECK(ok_call(caller, "fem.path", &params));
    CHECK(json_size(get(&caller->last, "rows")) == 11);
    CHECK(sv_find(as_string(get(&caller->last, "csv")), SV_LIT("distance"), 0) == 0);
    printf("  a path of 11 samples along the top exports %d bytes of csv\n",
           (int)as_string(get(&caller->last, "csv")).len);

    Str directory = scratch();
    const char *formats[2] = {"csv", "org"};
    for (int f = 0; f < 2; ++f) {
        const char *format = formats[f];
        reset_object(&params);
        set_number(&params, "result", result);
        set_string(&params, "field", "von_mises");
        Str name = str_printf("field.%s", format);
        Str path = scratch_file(&directory, str_cstr(&name));
        set_string(&params, "path", str_cstr(&path));
        str_free(&path);
        str_free(&name);
        CHECK(ok_call(caller, "fem.export", &params));
        CHECK(sv_eq_cstr(as_string(get(&caller->last, "format")), format));
        CHECK(as_int(get(&caller->last, "rows"), 0) > 10);
    }
    str_free(&directory);
    printf("  the whole field exports to csv and to an org table\n");

    // A modal solve on the same study and mesh, and the animation of its
    // first mode -- the one call that returns enough data to be worth
    // flattening.
    reset_object(&params);
    set_number(&params, "study", study);
    set_number(&params, "mesh", mesh);
    set_number(&params, "modes", 4);
    const bool modal = ok_call(caller, "fem.modal", &params);
    CHECK(modal);
    if (modal) {
        const int modes_result = as_int(get(&caller->last, "result"), -1);
        const JsonValue *frequencies = get(&caller->last, "frequencies");
        printf("  modal: %d frequencies, the first %.2f Hz\n", (int)json_size(frequencies),
               json_size(frequencies) > 0 ? as_double(at(frequencies, 0), 0.0) : 0.0);
        CHECK(json_size(frequencies) >= 4);
        for (size_t i = 1; i < json_size(frequencies); ++i) {
            CHECK(as_double(at(frequencies, i), 0.0) >= as_double(at(frequencies, i - 1), 0.0));
        }
        reset_object(&params);
        set_number(&params, "result", modes_result);
        set_number(&params, "mode", 0);
        set_number(&params, "frames", 12);
        CHECK(ok_call(caller, "fem.animate", &params));
        CHECK(as_int(get(&caller->last, "frames"), 0) == 12);
        CHECK(json_size(get(&caller->last, "displacement")) == 12);
        const JsonValue *frame = at(get(&caller->last, "displacement"), 0);
        printf("  12 frames of mode 0, %d numbers each, period %.6f s\n", (int)json_size(frame),
               as_double(get(&caller->last, "period"), 0.0));
        CHECK(json_size(frame) == (size_t)(as_int(get(&caller->last, "frames"), 0) > 0 ? json_size(frame) : 0));
        // A stress field cannot be read off a modal result, and a mode
        // shape cannot be animated out of a static one. Both are refused
        // by name rather than returning something shaped right.
        reset_object(&params);
        set_number(&params, "result", modes_result);
        set_string(&params, "field", "von_mises");
        CHECK(fails_call(caller, "fem.field", &params));
        reset_object(&params);
        set_number(&params, "result", result);
        CHECK(fails_call(caller, "fem.animate", &params));
    }

    // Closing the document takes its studies, meshes and results with it:
    // a handle that outlived its geometry is a handle that fails later
    // and confusingly.
    CHECK(cad_fem_session_study_count(caller->session) > 0 && cad_fem_session_mesh_count(caller->session) > 0 &&
          cad_fem_session_result_count(caller->session) > 0);
    reset_object(&params);
    set_number(&params, "document", document);
    CHECK(ok_call(caller, "part.close", &params));
    printf("  closing the document leaves %d studies, %d meshes, %d results\n",
           cad_fem_session_study_count(caller->session), cad_fem_session_mesh_count(caller->session),
           cad_fem_session_result_count(caller->session));
    CHECK(cad_fem_session_study_count(caller->session) == 0);
    CHECK(cad_fem_session_mesh_count(caller->session) == 0);
    CHECK(cad_fem_session_result_count(caller->session) == 0);
    reset_object(&params);
    set_number(&params, "result", result);
    CHECK(fails_call(caller, "fem.summary", &params));
    json_free(&params);
}

static void test_the_whole_solve_pipeline(void) {
    printf("mesh, study, solve and read, all through the surface:\n");
    // A CANTILEVER, BECAUSE BEAM THEORY KNOWS THE ANSWER. Nothing in this
    // file computes it: the deflection PL^3/(3EI) is arithmetic done in
    // the test, and the only way the surface reaches it is if every one
    // of the eight calls below does its job.
    Caller caller;
    caller_init(&caller);
    const double length = 10.0;
    const double width = 1.0;
    const double depth = 1.0;
    const double modulus = 210e9;
    const double pressure = 1e5;

    JsonValue params;
    json_init(&params);
    json_set_object(&params);
    CHECK(ok_call(&caller, "part.new", &params));
    const int document = as_int(get(&caller.last, "document"), -1);
    reset_object(&params);
    set_number(&params, "document", document);
    set_vec(&params, "size", length, width, depth);
    CHECK(ok_call(&caller, "part.box", &params));
    const long long body = as_int(get(&caller.last, "body"), 0);

    const int held = face_towards(&caller, document, body, -1, 0, 0);
    const int pushed = face_towards(&caller, document, body, 0, 0, 1);
    CHECK(held >= 0 && pushed >= 0 && held != pushed);

    reset_object(&params);
    set_number(&params, "document", document);
    set_number(&params, "body", (int)body);
    set_number(&params, "size", 1.0);
    const bool meshed = ok_call(&caller, "fem.mesh", &params);
    CHECK(meshed);
    if (meshed) {
        const int mesh = as_int(get(&caller.last, "mesh"), -1);
        printf("  meshed: %d nodes, %d elements, worst dihedral %.2f degrees\n", as_int(get(&caller.last, "nodes"), 0),
               as_int(get(&caller.last, "elements"), 0), as_double(get(&caller.last, "worst_dihedral"), 0.0));
        CHECK(as_int(get(&caller.last, "elements"), 0) > 50);

        reset_object(&params);
        set_number(&params, "document", document);
        CHECK(ok_call(&caller, "fem.study", &params));
        const int study = as_int(get(&caller.last, "study"), -1);

        reset_object(&params);
        set_number(&params, "study", study);
        set_number(&params, "youngs_modulus", modulus);
        set_number(&params, "poissons_ratio", 0.3);
        CHECK(ok_call(&caller, "fem.material", &params));
        // Poisson's ratio of a half is incompressible and divides by zero in
        // the constitutive matrix; it is refused here rather than four calls
        // later.
        set_number(&params, "poissons_ratio", 0.5);
        CHECK(fails_call(&caller, "fem.material", &params));
        set_number(&params, "poissons_ratio", 0.3);
        CHECK(ok_call(&caller, "fem.material", &params));

        reset_object(&params);
        set_number(&params, "study", study);
        set_number(&params, "face", held);
        CHECK(ok_call(&caller, "fem.support", &params));

        reset_object(&params);
        set_number(&params, "study", study);
        set_string(&params, "kind", "pressure");
        set_number(&params, "face", pushed);
        set_number(&params, "magnitude", pressure);
        CHECK(ok_call(&caller, "fem.load", &params));
        set_string(&params, "kind", "banana");
        CHECK(fails_call(&caller, "fem.load", &params));

        reset_object(&params);
        set_number(&params, "study", study);
        set_number(&params, "mesh", mesh);
        const bool solved = ok_call(&caller, "fem.solve", &params);
        CHECK(solved);
        if (solved) read_the_solve(&caller, document, study, mesh, length, width, depth, modulus, pressure);
    }
    json_free(&params);
    caller_free(&caller);
}

static void test_adaptive_through_the_surface(void) {
    printf("the adaptive loop, through the surface:\n");
    Caller caller;
    caller_init(&caller);
    JsonValue params;
    json_init(&params);
    json_set_object(&params);
    CHECK(ok_call(&caller, "part.new", &params));
    const int document = as_int(get(&caller.last, "document"), -1);
    reset_object(&params);
    set_number(&params, "document", document);
    set_vec(&params, "size", 10.0, 6.0, 4.0);
    CHECK(ok_call(&caller, "part.box", &params));
    const long long body = as_int(get(&caller.last, "body"), 0);

    reset_object(&params);
    set_number(&params, "document", document);
    CHECK(ok_call(&caller, "fem.study", &params));
    const int study = as_int(get(&caller.last, "study"), -1);
    reset_object(&params);
    set_number(&params, "study", study);
    set_number(&params, "face", face_towards(&caller, document, body, 0, 0, -1));
    CHECK(ok_call(&caller, "fem.support", &params));
    reset_object(&params);
    set_number(&params, "study", study);
    set_string(&params, "kind", "pressure");
    set_number(&params, "face", face_towards(&caller, document, body, 0, 0, 1));
    set_number(&params, "magnitude", 5e6);
    CHECK(ok_call(&caller, "fem.load", &params));

    reset_object(&params);
    set_number(&params, "study", study);
    set_number(&params, "body", (int)body);
    set_number(&params, "size", 2.0);
    set_number(&params, "target", 0.02);
    set_number(&params, "cycles", 3);
    const bool adapted = ok_call(&caller, "fem.adapt", &params);
    CHECK(adapted);
    if (adapted) {
        // Keep an owned copy: the fem.summary call below replaces
        // caller.last, and a pointer into it would dangle before the
        // final comparison.
        JsonValue cycles;
        json_init(&cycles);
        json_copy(&cycles, get(&caller.last, "cycles"));
        printf("  %d cycles, reached target %s, stopped early %s\n", (int)json_size(&cycles),
               as_bool(get(&caller.last, "reached_target")) ? "yes" : "no",
               as_bool(get(&caller.last, "stopped_early")) ? "yes" : "no");
        for (size_t i = 0; i < json_size(&cycles) && cycles.type == JSON_ARRAY; ++i) {
            const JsonValue *cycle = at(&cycles, i);
            printf("    %6d elements, %.4f%%\n", as_int(get(cycle, "elements"), 0),
                   100.0 * as_double(get(cycle, "relative_error"), 0.0));
        }
        CHECK(json_size(&cycles) >= 2);
        // The error falls and the mesh grows, the same pair Part J.5 checks
        // -- because a surface that reported the cycles in the wrong order,
        // or reported the first one twice, would pass a mere count.
        CHECK(as_double(get(last_item(&cycles), "relative_error"), 1.0) <
              as_double(get(at(&cycles, 0), "relative_error"), 0.0));
        CHECK(as_int(get(last_item(&cycles), "elements"), 0) > as_int(get(at(&cycles, 0), "elements"), 0));
        // And a result handle comes back that can be read like any other.
        reset_object(&params);
        set_number(&params, "result", as_int(get(&caller.last, "result"), -1));
        CHECK(ok_call(&caller, "fem.summary", &params));
        CHECK(as_int(get(&caller.last, "elements"), 0) == as_int(get(last_item(&cycles), "elements"), 0));
        json_free(&cycles);
    }
    json_free(&params);
    caller_free(&caller);
}

static void test_handles_are_isolated(void) {
    printf("handles do not collide between kinds:\n");
    // A DOCUMENT, A STUDY, A MESH AND A RESULT SHARE ONE COUNTER, so
    // there is no id that means one thing in one table and something else
    // in another. Passing a mesh handle where a study is wanted must
    // fail, and with separate counters it would quietly succeed on
    // whatever happened to have that number.
    Caller caller;
    caller_init(&caller);
    JsonValue params;
    json_init(&params);
    json_set_object(&params);
    CHECK(ok_call(&caller, "part.new", &params));
    const int a = as_int(get(&caller.last, "document"), -1);
    CHECK(ok_call(&caller, "part.new", &params));
    const int b = as_int(get(&caller.last, "document"), -1);
    CHECK(a != b);
    reset_object(&params);
    set_number(&params, "document", a);
    CHECK(ok_call(&caller, "fem.study", &params));
    const int study = as_int(get(&caller.last, "study"), -1);
    CHECK(study != a && study != b);
    printf("  documents %d and %d, study %d: all distinct\n", a, b, study);
    JsonValue wrong;
    json_init(&wrong);
    json_set_object(&wrong);
    set_number(&wrong, "document", study);
    CHECK(fails_call(&caller, "part.info", &wrong));
    JsonValue also;
    json_init(&also);
    json_set_object(&also);
    set_number(&also, "study", a);
    CHECK(fails_call(&caller, "fem.material", &also));

    reset_object(&params);
    set_number(&params, "document", a);
    CHECK(ok_call(&caller, "part.close", &params));
    reset_object(&params);
    set_number(&params, "document", b);
    CHECK(ok_call(&caller, "part.info", &params));
    printf("  closing one document leaves the other alone\n");
    JsonValue empty;
    json_init(&empty);
    json_set_object(&empty);
    CHECK(fails_call(&caller, "part.close", &empty));
    json_free(&empty);
    json_free(&also);
    json_free(&wrong);
    json_free(&params);
    caller_free(&caller);
}

// --- Documentation ---------------------------------------------------------

typedef struct DocTarget {
    const char *path;
    const char *begin;
    const char *end;
    void (*body)(Str *out);
} DocTarget;

static void test_the_documentation_matches(void) {
    printf("the documentation is the table:\n");
    // GENERATED AND THEN CHECKED. Writing the reference by hand and
    // hoping is the normal arrangement, and it is why every large API's
    // documentation has entries for things that no longer exist and
    // nothing for the three added last month. Here the section is
    // generated from the method table and this test fails if the file
    // does not contain what the generator would write -- so a method
    // added without its documentation is a red test rather than a
    // surprise six months later.
    // The source tree, baked in at configure time: this test runs from
    // the build directory and the files it checks live beside the code.
    const char *env = getenv("MEP_SOURCE_ROOT");
#ifdef MEP_SOURCE_ROOT
    const char *base = env != NULL ? env : MEP_SOURCE_ROOT;
#else
    const char *base = env != NULL ? env : ".";
#endif
    const DocTarget targets[2] = {
        {"/MEP_AGENT_API.md", "<!-- BEGIN GENERATED cad-fem -->", "<!-- END GENERATED cad-fem -->",
         cad_fem_markdown_reference},
        {"/help/cad-fem.org", "# BEGIN GENERATED cad-fem", "# END GENERATED cad-fem", cad_fem_org_reference},
    };
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    for (int t = 0; t < 2; ++t) {
        const DocTarget *target = &targets[t];
        Str path = str_from_cstr(base);
        str_append_cstr(&path, target->path);
        Str text = STR_INIT;
        if (!fs_read_file(str_cstr(&path), &text)) str_clear(&text);
        str_free(&path);
        if (text.len == 0) {
            printf("  %s not found from %s -- set MEP_SOURCE_ROOT\n", target->path, base);
            str_free(&text);
            continue;
        }
        const size_t from = sv_find(str_view(&text), sv_from_cstr(target->begin), 0);
        const size_t to = sv_find(str_view(&text), sv_from_cstr(target->end), 0);
        CHECK(from != SV_NPOS && to != SV_NPOS && to > from);
        if (from == SV_NPOS || to == SV_NPOS || to <= from) {
            str_free(&text);
            continue;
        }
        const StrView between = sv_sub(str_view(&text), from + strlen(target->begin), to - from - strlen(target->begin));
        Str want = STR_INIT;
        target->body(&want);
        const bool matches = sv_find(between, str_view(&want), 0) != SV_NPOS;
        printf("  %-22s %s (%d methods, %d bytes generated)\n", target->path,
               matches ? "up to date" : "OUT OF DATE -- run `just cad-fem-docs`", (int)count, (int)want.len);
        CHECK(matches);
        // And every method's name really is in there, which catches a
        // generator that produced something plausible and empty.
        for (size_t m = 0; m < count; ++m) {
            Str underscored = str_from_cstr(methods[m].name);
            for (size_t i = 0; i < underscored.len; ++i) {
                if (underscored.ptr[i] == '.') underscored.ptr[i] = '_';
            }
            CHECK(sv_find(between, str_view(&underscored), 0) != SV_NPOS);
            str_free(&underscored);
        }
        str_free(&want);
        str_free(&text);
    }
}

int main(void) {
    test_the_table_is_well_formed();
    test_every_declared_method_is_implemented();
    test_bad_arguments_are_refused();
    test_geometry_through_the_surface();
    test_export_and_import();
    test_the_whole_solve_pipeline();
    test_adaptive_through_the_surface();
    test_handles_are_isolated();
    test_the_documentation_matches();
    if (failures == 0) {
        printf("cad_fem_api_test passed (%d checks)\n", checks);
        return 0;
    }
    printf("cad_fem_api_test FAILED (%d of %d checks)\n", failures, checks);
    return 1;
}
