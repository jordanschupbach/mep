// CAD and finite-element workloads, driven through the same session API as the
// agent tools and the Lua bindings.
#include "bench/fixtures.h"
#include "bench/register.h"

#include "base/fs.h"
#include "cad_fem_api.h"
#include "json.h"

#include <stdio.h>

typedef struct Session {
    CadFemSession *cad;
    JsonValue result;
    bool failed;
} Session;

// One call with its parameters written as JSON; the number `key` of the answer, or -1.
static int call(Session *s, const char *method, const char *key, const char *params) {
    JsonValue in = {0};
    Str error = STR_INIT;
    const bool ok = json_parse(sv_from_cstr(params), &in) &&
                    cad_fem_session_call(s->cad, sv_from_cstr(method), &in, &s->result, &error);
    if (!ok) {
        fprintf(stderr, "compute: %s %s: %s\n", method, params, str_cstr(&error));
        s->failed = true;
    }
    json_free(&in);
    str_free(&error);
    const JsonValue *value = ok && key ? json_object_get(&s->result, sv_from_cstr(key)) : NULL;
    return value && value->type == JSON_NUMBER ? (int)value->number : -1;
}

#define CALL(s, method, key, ...)                       \
    (snprintf(params, sizeof params, __VA_ARGS__), call((s), (method), (key), params))

static Session session_new(void) { return (Session){.cad = cad_fem_session_new()}; }
static void session_free(Session *s) {
    json_free(&s->result);
    cad_fem_session_free(s->cad);
}

// A plate drilled `holes` times. More than one hole at this size, or a longer plate, is
// refused by the boolean today ("not a valid solid"), so the benchmarks use one.
static int drilled_plate(Session *s, int holes, int *body) {
    char params[256];
    const int doc = call(s, "part.new", "document", "{}");
    *body = CALL(s, "part.box", "body", "{\"document\":%d,\"size\":[0.1,0.06,0.04]}", doc);
    for (int i = 0; i < holes && !s->failed; i++) {
        const int tool = CALL(s, "part.cylinder", "body",
                              "{\"document\":%d,\"radius\":0.01,\"height\":0.06,\"at\":[%g,0.03,-0.01]}", doc, 0.05 + i * 0.03);
        *body = CALL(s, "part.boolean", "body", "{\"document\":%d,\"a\":%d,\"b\":%d,\"op\":\"difference\"}", doc, *body, tool);
    }
    return doc;
}

static bool last_failed;

static void drill_work(void *context) {
    Session s = session_new();
    int body;
    drilled_plate(&s, *(const int *)context, &body);
    last_failed = s.failed;
    session_free(&s);
}

// Times `run` only if one trial call goes through.
static void measure_checked(BenchSession *session, const char *scenario, long long n, BenchFn run, void *context) {
    last_failed = false;
    run(context);
    if (last_failed) fprintf(stderr, "%s/%s fails; not measured\n", session->entry, scenario);
    else bench_measure(session, scenario, n, run, context);
}

static void bench_boolean(void *context) {
    int holes = 1;
    measure_checked(context, "drill_1_hole", holes, drill_work, &holes);
}

static void import_work(void *context) {
    Session s = session_new();
    call(&s, "part.import", "document", context);
    last_failed = s.failed;
    session_free(&s);
}

typedef struct ExportWork {
    Session *session;
    char params[512];
} ExportWork;

static void export_work(void *context) {
    ExportWork *work = context;
    work->session->failed = false;
    call(work->session, "part.export", NULL, work->params);
    last_failed = work->session->failed;
}

static void bench_exchange(void *context) {
    Str dir = STR_INIT;
    fs_temp_dir(&dir);
    Session s = session_new();
    int body;
    const int doc = drilled_plate(&s, 1, &body);
    static const char *const formats[] = {"step", "stl", "obj", "gltf"};
    char params[512];
    for (int i = 0; i < 4 && !s.failed; i++) {
        ExportWork work = {.session = &s};
        snprintf(work.params, sizeof work.params, "{\"document\":%d,\"path\":\"%s/mep-bench-part.%s\"}", doc,
                 str_cstr(&dir), formats[i]);
        char name[32];
        snprintf(name, sizeof name, "%s_export", formats[i]);
        measure_checked(context, name, 1, export_work, &work);
    }
    snprintf(params, sizeof params, "{\"path\":\"%s/mep-bench-part.step\"}", str_cstr(&dir));
    measure_checked(context, "step_import", 1, import_work, params);
    Str path = bench_repo_path(SV_LIT("examples/nafems/le10.mepcad"));
    snprintf(params, sizeof params, "{\"path\":\"%s\"}", str_cstr(&path));
    measure_checked(context, "mepcad_rebuild_le10", 1, import_work, params);
    for (int i = 0; i < 4; i++) {
        Str file = str_from(str_view(&dir));
        str_appendf(&file, "/mep-bench-part.%s", formats[i]);
        fs_remove(str_cstr(&file));
        str_free(&file);
    }
    str_free(&path);
    session_free(&s);
    str_free(&dir);
}

typedef struct FemWork {
    Session s;
    int doc, body, study, mesh, order;
    double size;
    const char *method;
} FemWork;

static void mesh_work(void *context) {
    FemWork *work = context;
    char params[256];
    work->s.failed = false;
    work->mesh = CALL(&work->s, "fem.mesh", "mesh",
                      "{\"document\":%d,\"body\":%d,\"size\":%g,\"order\":%d,\"method\":\"%s\"}", work->doc, work->body,
                      work->size, work->order, work->method);
    last_failed = work->s.failed;
}

static void solve_work(void *context) {
    FemWork *work = context;
    char params[256];
    work->s.failed = false;
    CALL(&work->s, "fem.solve", "result", "{\"study\":%d,\"mesh\":%d}", work->study, work->mesh);
    last_failed = work->s.failed;
}

static void modal_work(void *context) {
    FemWork *work = context;
    char params[256];
    work->s.failed = false;
    CALL(&work->s, "fem.modal", "result", "{\"study\":%d,\"mesh\":%d,\"modes\":6}", work->study, work->mesh);
    last_failed = work->s.failed;
}

static void bench_fem(void *context) {
    char params[256];
    FemWork work = {.s = session_new(), .order = 1, .size = 1.0, .method = "tetrahedra"};
    work.doc = call(&work.s, "part.new", "document", "{}");
    work.body = CALL(&work.s, "part.box", "body", "{\"document\":%d,\"size\":[20,4,4]}", work.doc);
    work.study = CALL(&work.s, "fem.study", "study", "{\"document\":%d}", work.doc);
    CALL(&work.s, "fem.material", NULL, "{\"study\":%d}", work.study);
    const int held = CALL(&work.s, "part.face_at", "face", "{\"document\":%d,\"body\":%d,\"normal\":[-1,0,0]}", work.doc, work.body);
    const int loaded = CALL(&work.s, "part.face_at", "face", "{\"document\":%d,\"body\":%d,\"normal\":[1,0,0]}", work.doc, work.body);
    CALL(&work.s, "fem.support", NULL, "{\"study\":%d,\"face\":%d}", work.study, held);
    CALL(&work.s, "fem.load", NULL, "{\"study\":%d,\"kind\":\"force\",\"face\":%d,\"vector\":[0,0,-1000]}", work.study, loaded);
    if (work.s.failed) {
        session_free(&work.s);
        return;
    }
    const struct {
        const char *mesh, *solve, *modal, *method;
        int order;
        double size;
    } cases[] = {{"mesh_tet4", "solve_tet4", "modal_tet4", "tetrahedra", 1, 0.8},
                 {"mesh_tet10", "solve_tet10", "modal_tet10", "tetrahedra", 2, 1.2},
                 {"mesh_hex8", "solve_hex8", "modal_hex8", "sweep", 1, 1.5}};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        work.order = cases[i].order;
        work.size = cases[i].size;
        work.method = cases[i].method;
        mesh_work(&work);
        const JsonValue *nodes = json_object_get(&work.s.result, SV_LIT("nodes"));
        const long long n = nodes && nodes->type == JSON_NUMBER ? (long long)nodes->number : 0;
        measure_checked(context, cases[i].mesh, n, mesh_work, &work);
        if (last_failed) continue;
        measure_checked(context, cases[i].solve, n, solve_work, &work);
        measure_checked(context, cases[i].modal, n, modal_work, &work);
    }
    session_free(&work.s);
}

void bench_register_compute(BenchSession *session) {
    bench_add(session, "compute/cad_boolean", bench_boolean, session);
    bench_add(session, "compute/cad_exchange", bench_exchange, session);
    bench_add(session, "compute/fem", bench_fem, session);
}
