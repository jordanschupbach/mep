// `mep-fem`: the wire half of mep's finite-element solver
// (plans/CAD_FEM_PLAN.md Part 0.5). Speaks JSON-RPC 2.0 over stdio with
// Content-Length framing, exactly like the language servers this repo
// already ships; every answer comes from fem_solve.h's pure functions,
// which is where the actual mechanics lives.
//
// A separate process rather than a thread inside the editor, for reasons
// that are specific rather than stylistic:
//
//   - mep is deliberately single-threaded. src/job.h's own comment is
//     explicit that callbacks never fire off the main thread, so that
//     editor state can be touched from them without synchronization. A
//     solver thread would be the first thing in the codebase to violate
//     that, and it would do so while holding the largest data structures
//     in the process.
//   - A solve is the one operation here that can legitimately run for
//     minutes and allocate gigabytes. In-process, a model that turns out
//     to be too large takes the editor's unsaved buffers down with it;
//     out of process it costs a subprocess and an error message.
//   - JobManager already runs exactly this shape of child -- fork/exec,
//     Content-Length-framed raw stdout, completion on the main thread --
//     for every language server, so the editor side is a client of
//     machinery that is already load-bearing rather than new code.
//   - It gives a headless CLI solver for free (--solve below), which is
//     what the verification work in Part H needs: NAFEMS benchmarks and
//     convergence studies run in CI, with no display and no editor.
//
// Methods:
//   fem/solve     params: the model object (fem_model.h's JSON encoding)
//                 plus optional "solver" ("direct" | "iterative") and
//                 "ordering" ("natural" | "rcm" | "minimum-degree").
//                 Streams fem/progress notifications while it runs, then
//                 replies with fem_solve.h's result encoding.
//   fem/validate  params: a model. Replies with {ok, error} and solves
//                 nothing -- so the editor can tell someone their model
//                 is unrestrained without waiting for a factorization.
//   shutdown      replies null; exit then ends the process.

#include "fem_model.h"
#include "fem_solve.h"
#include "json.h"
#include "rpc_framing.h"

#include <stdio.h>
#include <string.h>

#include "base/str.h"

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

static void write_message(StrView body) {
    Str framed = STR_INIT;
    rpc_frame_message(&framed, body);
    fwrite(framed.ptr, 1, framed.len, stdout);
    fflush(stdout);
    str_free(&framed);
}

// A JSON null for a missing member, as the C++ Json accessors read one.
static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};

static const JsonValue *member(const JsonValue *obj, const char *key) {
    const JsonValue *v = json_object_get(obj, sv_from_cstr(key));
    return v ? v : &kNull;
}

static StrView as_string(const JsonValue *v) {
    return v->type == JSON_STRING ? str_view(&v->string) : sv_from_cstr("");
}

static void write_result(const JsonValue *id, StrView result_json) {
    // The result is already-serialized JSON (fem_solve.h produces it that
    // way, and for a large mesh it is the bulk of the message), so it is
    // spliced in as text rather than parsed into a JsonValue only to be
    // dumped straight back out.
    Str body = str_from_cstr("{\"jsonrpc\":\"2.0\",\"id\":");
    json_dump(&body, id);
    str_append_cstr(&body, ",\"result\":");
    str_append(&body, result_json);
    str_append_cstr(&body, "}");
    write_message(str_view(&body));
    str_free(&body);
}

static void write_error(const JsonValue *id, int code, StrView message) {
    JsonValue root;
    json_init(&root);
    json_set_string(json_object_set(&root, sv_from_cstr("jsonrpc")), sv_from_cstr("2.0"));
    json_copy(json_object_set(&root, sv_from_cstr("id")), id);
    JsonValue *error = json_object_set(&root, sv_from_cstr("error"));
    json_set_number(json_object_set(error, sv_from_cstr("code")), (double)code);
    json_set_string(json_object_set(error, sv_from_cstr("message")), message);
    Str text = STR_INIT;
    json_dump(&text, &root);
    write_message(str_view(&text));
    str_free(&text);
    json_free(&root);
}

static void write_progress_notification(double fraction, StrView stage, void *ctx) {
    (void)ctx;
    JsonValue root;
    json_init(&root);
    json_set_string(json_object_set(&root, sv_from_cstr("jsonrpc")), sv_from_cstr("2.0"));
    json_set_string(json_object_set(&root, sv_from_cstr("method")), sv_from_cstr("fem/progress"));
    JsonValue *params = json_object_set(&root, sv_from_cstr("params"));
    json_set_number(json_object_set(params, sv_from_cstr("fraction")), fraction);
    json_set_string(json_object_set(params, sv_from_cstr("stage")), stage);
    Str text = STR_INIT;
    json_dump(&text, &root);
    write_message(str_view(&text));
    str_free(&text);
    json_free(&root);
}

static FemSolverKind parse_solver_kind(StrView name) {
    if (sv_eq_cstr(name, "iterative") || sv_eq_cstr(name, "cg")) return FEM_SOLVER_ITERATIVE;
    return FEM_SOLVER_DIRECT;
}

static NumOrdering parse_ordering(StrView name) {
    if (sv_eq_cstr(name, "natural")) return NUM_ORDERING_NATURAL;
    if (sv_eq_cstr(name, "rcm") || sv_eq_cstr(name, "reverse-cuthill-mckee")) return NUM_ORDERING_REVERSE_CUTHILL_MCKEE;
    return NUM_ORDERING_MINIMUM_DEGREE;
}

// Shared by the JSON-RPC handler and the --solve CLI path, so the two can
// never drift into answering the same request differently. Appends the
// result's JSON to `out`.
static void run_solve(const JsonValue *params, bool stream_progress, Str *out) {
    FemModel model;
    fem_model_init(&model);
    FemResult result;
    fem_result_init(&result);
    Str text = STR_INIT;
    json_dump(&text, params);
    if (!fem_model_from_json(str_view(&text), &model, &result.error)) {
        fem_result_to_json(&result, out);
    } else {
        FemSolveOptions options = FEM_SOLVE_OPTIONS_INIT;
        options.solver = parse_solver_kind(as_string(member(params, "solver")));
        options.ordering = parse_ordering(as_string(member(params, "ordering")));
        const JsonValue *tolerance = json_object_get(params, sv_from_cstr("tolerance"));
        if (tolerance) options.iterative_tolerance = tolerance->type == JSON_NUMBER ? tolerance->number : 1e-10;
        if (stream_progress) options.progress = write_progress_notification;
        fem_solve(&model, &options, &result);
        fem_result_to_json(&result, out);
    }
    str_free(&text);
    fem_result_free(&result);
    fem_model_free(&model);
}

static void handle_message(void *ctx, StrView body) {
    bool *should_exit = ctx;
    JsonValue request;
    json_init(&request);
    if (!json_parse(body, &request)) {
        write_error(&kNull, -32700, sv_from_cstr("parse error: request is not valid JSON"));
        return;
    }
    const JsonValue *id = member(&request, "id");
    const StrView method = as_string(member(&request, "method"));
    const JsonValue *params = member(&request, "params");

    if (sv_eq_cstr(method, "fem/solve")) {
        Str result = STR_INIT;
        run_solve(params, true, &result);
        write_result(id, str_view(&result));
        str_free(&result);
    } else if (sv_eq_cstr(method, "fem/validate")) {
        FemModel model;
        fem_model_init(&model);
        Str error = STR_INIT;
        Str text = STR_INIT;
        json_dump(&text, params);
        JsonValue result;
        json_init(&result);
        if (!fem_model_from_json(str_view(&text), &model, &error) || !fem_model_validate(&model, &error)) {
            json_set_bool(json_object_set(&result, sv_from_cstr("ok")), false);
            json_set_string(json_object_set(&result, sv_from_cstr("error")), str_view(&error));
        } else {
            json_set_bool(json_object_set(&result, sv_from_cstr("ok")), true);
            json_set_number(json_object_set(&result, sv_from_cstr("nodes")), (double)fem_model_node_count(&model));
            json_set_number(json_object_set(&result, sv_from_cstr("elements")),
                            (double)fem_model_element_count(&model));
            json_set_number(json_object_set(&result, sv_from_cstr("dofs")), (double)fem_model_dof_count(&model));
        }
        str_clear(&text);
        json_dump(&text, &result);
        write_result(id, str_view(&text));
        json_free(&result);
        str_free(&text);
        str_free(&error);
        fem_model_free(&model);
    } else if (sv_eq_cstr(method, "shutdown")) {
        write_result(id, sv_from_cstr("null"));
    } else if (sv_eq_cstr(method, "exit")) {
        *should_exit = true;
    } else if (id->type != JSON_NULL) {
        // A notification (no id) that we do not understand is ignored, per
        // JSON-RPC; a request with an id gets a proper error back.
        Str message = str_from_cstr("unknown method: ");
        str_append(&message, method);
        write_error(id, -32601, str_view(&message));
        str_free(&message);
    }
    json_free(&request);
}

static int run_stdio_server(void) {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    Str buffer = STR_INIT;
    char chunk[16384];
    bool should_exit = false;
    int status = 0;
    while (!should_exit) {
        const size_t read_bytes = fread(chunk, 1, sizeof(chunk), stdin);
        if (read_bytes == 0) break;  // EOF: the editor went away
        str_append_n(&buffer, chunk, read_bytes);
        if (!rpc_pump_frames(&buffer, handle_message, &should_exit)) {
            fprintf(stderr, "mep-fem: framing error on stdin, exiting\n");
            status = 1;
            break;
        }
    }
    str_free(&buffer);
    return status;
}

static int run_command_line_solve(const char *model_path) {
    FILE *file = fopen(model_path, "rb");
    if (file == NULL) {
        fprintf(stderr, "mep-fem: cannot open '%s'\n", model_path);
        return 1;
    }
    Str text = STR_INIT;
    char chunk[16384];
    size_t read_bytes = 0;
    while ((read_bytes = fread(chunk, 1, sizeof(chunk), file)) > 0) str_append_n(&text, chunk, read_bytes);
    fclose(file);

    JsonValue params;
    json_init(&params);
    const bool parsed_ok = json_parse(str_view(&text), &params);
    str_free(&text);
    if (!parsed_ok) {
        fprintf(stderr, "mep-fem: '%s' is not valid JSON\n", model_path);
        return 1;
    }
    Str result = STR_INIT;
    run_solve(&params, false, &result);
    json_free(&params);
    printf("%s\n", str_cstr(&result));
    // Exit status reflects the solve, so a CI script can branch on it
    // without parsing the output.
    JsonValue parsed;
    json_init(&parsed);
    int status = 1;
    if (json_parse(str_view(&result), &parsed)) {
        const JsonValue *ok = member(&parsed, "ok");
        if (ok->type == JSON_BOOL && ok->boolean) status = 0;
    }
    json_free(&parsed);
    str_free(&result);
    return status;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--help") == 0) {
        printf(
            "mep-fem -- mep's finite-element solver\n"
            "\n"
            "  mep-fem                 speak JSON-RPC 2.0 over stdio (how the editor runs it)\n"
            "  mep-fem --solve <file>  solve one model given as JSON and print the result\n"
            "  mep-fem --help          this text\n");
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "--solve") == 0) return run_command_line_solve(argv[2]);
    return run_stdio_server();
}
