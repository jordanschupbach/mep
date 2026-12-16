// mep-cad-fem-api-live-test: drives Part K's CAD and FEM surface inside a
// real, running mep -- over the agent socket as an external agent would,
// and through Lua as a script in the editor would.
//
// WHAT THIS COVERS THAT mep-cad-fem-api-test CANNOT. That one exercises
// the session (cad_fem_session_*) directly and proves the methods do what they say.
// This one goes through the parts Part K actually added: the prefix
// routing in agent_rpc_methods.c, the generated closures in
// lua_bind_lsp_util.c, the
// JSON-to-Lua conversion in both directions, and the fact that all of it
// is linked into the editor at all. It is the test that would catch a
// binding generated under the wrong name, a session that is per-call
// instead of per-process, or a surface that works in the test harness
// and is simply absent from the shipped binary.
//
// Usage: mep-cad-fem-api-live-test /path/to/mep

#include "agent_rpc_test_harness.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/fs.h"
#include "cad_fem_methods.h"

static int g_fd = -1;
static Str g_buf;
static int g_next_id = 1;

static JsonValue raw_call(const char *method, JsonValue params) {
    JsonValue r;
    json_init(&r);
    agent_test_call(g_fd, g_next_id++, method, &params, &g_buf, NULL, &r);
    json_free(&params);
    return r;
}

// One request whose response must be a result: that result. Frees `params`.
static JsonValue call(const char *method, JsonValue params) {
    JsonValue r = raw_call(method, params);
    CHECK_CTX(tjson_has(&r, "result"), "%s failed: %s", method, tjson_dump(&r));
    JsonValue result = tjson_take(&r, "result");
    json_free(&r);
    return result;
}

static void call_ignore(const char *method, JsonValue params) {
    JsonValue r = call(method, params);
    json_free(&r);
}

// The int member `key` of call(method, params)'s result.
static int call_int(const char *method, JsonValue params, const char *key) {
    JsonValue r = call(method, params);
    const int n = tjson_get_int(&r, key, -1);
    json_free(&r);
    return n;
}

static bool fails(const char *method, JsonValue params) {
    JsonValue r = raw_call(method, params);
    const bool failed = tjson_has(&r, "error");
    json_free(&r);
    return failed;
}

static JsonValue vec(double x, double y, double z) {
    JsonValue j = tjson_array();
    tjson_push(&j, tjson_number(x));
    tjson_push(&j, tjson_number(y));
    tjson_push(&j, tjson_number(z));
    return j;
}

static JsonValue int_params(const char *key, int value) {
    JsonValue p = tjson_object();
    tjson_set_int(&p, key, value);
    return p;
}

static int g_scratch = -1;

// Runs `chunk` through `:lua` and returns the scratch buffer's lines,
// joined (malloc'd).
static char *lua(const char *chunk) {
    JsonValue p = tjson_object();
    Str cmd = str_printf("lua %s", chunk);
    tjson_set_str(&p, "cmd", str_cstr(&cmd));
    str_free(&cmd);
    call_ignore("command.run", p);
    JsonValue lines = call("buffer.getLines", int_params("buffer_id", g_scratch));
    Str joined = STR_INIT;
    const JsonValue *list = tjson_get(&lines, "lines");
    for (size_t i = 0; i < tjson_len(list); i++) str_append_cstr(&joined, tjson_str(tjson_at(list, i), ""));
    json_free(&lines);
    return str_take(&joined);
}

// A chunk that evaluates `expression` and writes its JSON (or "ERR ...")
// into the scratch buffer.
static char *report(const char *expression) {
    Str chunk = str_printf("local ok, err = %s mep.buffer_set_lines(%d, {ok and mep_ai_json_encode(ok) or ('ERR ' .. "
                           "tostring(err))})",
                           expression, g_scratch);
    char *out = lua(str_cstr(&chunk));
    str_free(&chunk);
    return out;
}

static bool read_json_file(const char *path, JsonValue *out) {
    Str produced = STR_INIT;
    fs_read_file(path, &produced);  // a missing file reads as "", which does not parse
    const bool ok = json_parse(str_view(&produced), out);
    str_free(&produced);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: mep-cad-fem-api-live-test /path/to/mep\n");
        return 2;
    }
    const char *mep_path = argv[1];

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        execl(mep_path, mep_path, "--no-session", (char *)NULL);
        _exit(127);
    }
    Str socket_path = agent_test_socket_path(pid);
    g_fd = agent_test_wait_connect(str_cstr(&socket_path), 100);
    CHECK_CTX(g_fd >= 0, "mep never bound its agent socket within 10s");

    // --- Over the socket ----------------------------------------------------
    printf("part.* and fem.* over the agent socket:\n");
    JsonValue p = tjson_object();
    tjson_set_str(&p, "title", "live");
    const int document = call_int("part.new", p, "document");
    CHECK(document > 0);
    p = int_params("document", document);
    tjson_set(&p, "size", vec(10, 6, 4));
    const int body = call_int("part.box", p, "body");
    CHECK(body >= 0);

    p = int_params("document", document);
    tjson_set_int(&p, "body", body);
    tjson_set_num(&p, "density", 7850.0);
    JsonValue mass = call("part.mass", p);
    printf("  a 10x6x4 block weighs %.1f kg and encloses %.6f\n", tjson_get_num(&mass, "mass", 0.0),
           tjson_get_num(&mass, "volume", 0.0));
    CHECK(fabs(tjson_get_num(&mass, "volume", 0.0) - 240.0) < 1e-9);
    json_free(&mass);

    // THE SESSION SURVIVES BETWEEN CALLS, which is the single thing the
    // socket surface adds over the in-process one and the thing a
    // per-call session would break while every individual call still
    // worked.
    JsonValue info = call("part.info", int_params("document", document));
    CHECK(tjson_get_int(&info, "bodies", 0) == 1);
    CHECK(tjson_get_int(&info, "faces", 0) == 6);
    json_free(&info);

    p = int_params("document", document);
    tjson_set_int(&p, "body", body);
    tjson_set(&p, "normal", vec(0, 0, -1));
    const int base = call_int("part.face_at", p, "face");
    p = int_params("document", document);
    tjson_set_int(&p, "body", body);
    tjson_set(&p, "normal", vec(0, 0, 1));
    const int top = call_int("part.face_at", p, "face");
    CHECK(base >= 0 && top >= 0 && base != top);

    p = int_params("document", document);
    tjson_set_int(&p, "body", body);
    tjson_set_num(&p, "size", 2.0);
    JsonValue mesh = call("fem.mesh", p);
    const int mesh_id = tjson_get_int(&mesh, "mesh", -1);
    printf("  meshed to %d nodes and %d elements\n", tjson_get_int(&mesh, "nodes", 0),
           tjson_get_int(&mesh, "elements", 0));
    CHECK(mesh_id > 0);
    json_free(&mesh);

    const int study = call_int("fem.study", int_params("document", document), "study");
    p = int_params("study", study);
    tjson_set_int(&p, "face", base);
    call_ignore("fem.support", p);
    p = int_params("study", study);
    tjson_set_str(&p, "kind", "pressure");
    tjson_set_int(&p, "face", top);
    tjson_set_num(&p, "magnitude", 5e6);
    call_ignore("fem.load", p);
    p = int_params("study", study);
    tjson_set_int(&p, "mesh", mesh_id);
    JsonValue solved = call("fem.solve", p);
    printf("  solved: %.4e m, %.4e Pa, estimated error %.2f%%\n", tjson_get_num(&solved, "max_displacement", 0.0),
           tjson_get_num(&solved, "max_von_mises", 0.0), 100.0 * tjson_get_num(&solved, "relative_error", 0.0));
    CHECK(tjson_get_num(&solved, "max_displacement", 0.0) > 0.0);
    CHECK(tjson_get_num(&solved, "relative_error", 0.0) > 0.0);
    const int result = tjson_get_int(&solved, "result", -1);

    p = int_params("result", result);
    tjson_set_str(&p, "field", "von_mises");
    JsonValue field = call("fem.field", p);
    CHECK(tjson_get_num(&field, "max", 0.0) > tjson_get_num(&field, "min", 0.0));
    json_free(&field);

    // An error comes back as a JSON-RPC error rather than as a result
    // with a flag in it, which is what a client is entitled to expect and
    // is easy to get wrong when forwarding from a boolean-returning
    // dispatch.
    CHECK(fails("fem.field", int_params("result", 9999)));
    CHECK(fails("part.box", int_params("document", document)));
    CHECK(fails("part.nonexistent", tjson_object()));
    printf("  a bad handle, a missing argument and an unknown method all come back"
           " as errors\n");

    // --- EVERY DECLARED METHOD IS ROUTED --------------------------------------
    //
    // The table routing in agent_rpc_methods.c means a method reaches the
    // dispatch without being listed there, and this is what proves it:
    // each one is called with no parameters and must come back with a
    // *parameter* complaint, never "unknown method". A method that the
    // socket could not see at all would be indistinguishable from one
    // that merely failed, without this.
    size_t method_count = 0;
    const CadFemMethod *methods = cad_fem_methods(&method_count);
    int unreachable = 0;
    for (size_t m = 0; m < method_count; m++) {
        JsonValue r = raw_call(methods[m].name, tjson_object());
        const char *message = tjson_has(&r, "error") ? tjson_get_str(tjson_get(&r, "error"), "message", "") : "";
        if (strstr(message, "no such method") != NULL) {
            printf("    %s is not routed over the socket\n", methods[m].name);
            ++unreachable;
        }
        json_free(&r);
    }
    printf("  %d of %d methods unreachable over the socket\n", unreachable, (int)method_count);
    CHECK(unreachable == 0);

    // --- Through Lua -----------------------------------------------------------
    printf("mep.part_* and mep.fem_* from Lua, in the same editor:\n");
    p = tjson_object();
    tjson_set_str(&p, "name", "cadfem");
    g_scratch = call_int("buffer.create", p, "buffer_id");
    CHECK(g_scratch >= 0);

    // A DIFFERENT DOCUMENT IN THE SAME PROCESS. Lua gets its own session
    // rather than sharing the socket's, which is deliberate -- a script
    // in the editor and an agent on the socket should not tread on each
    // other's handles -- and this is where that would show up as a
    // document number that unexpectedly already exists.
    char *out = report("mep.part_new{title='from lua'}");
    printf("  mep.part_new -> %s\n", out);
    CHECK(strstr(out, "document") != NULL);
    CHECK(strstr(out, "ERR") == NULL);
    free(out);

    out = report("mep.part_box{document=1, size={2,3,4}}");
    printf("  mep.part_box -> %s\n", out);
    CHECK(strstr(out, "body") != NULL);
    free(out);

    out = report("mep.part_mass{document=1, body=0}");
    printf("  mep.part_mass -> %s\n", out);
    CHECK(strstr(out, "volume") != NULL);
    // 2 x 3 x 4, computed in the editor's own Lua and read back here.
    CHECK(strstr(out, "24") != NULL);
    free(out);

    // NIL PLUS A MESSAGE ON FAILURE, this file's convention for an
    // operation that can legitimately fail on its input -- not a raised
    // error, which would need every caller to wrap the call in pcall.
    out = report("mep.part_box{document=99}");
    printf("  a bad handle from Lua -> %s\n", out);
    CHECK(strncmp(out, "ERR", 3) == 0);
    free(out);

    // And every method is bound under the name the documentation states.
    Str missing = STR_INIT;
    for (size_t m = 0; m < method_count; m++) {
        Str name = str_from_cstr(methods[m].name);
        for (size_t c = 0; c < name.len; c++) {
            if (name.ptr[c] == '.') name.ptr[c] = '_';
        }
        Str chunk = str_printf("mep.buffer_set_lines(%d, {type(mep.%s)})", g_scratch, str_cstr(&name));
        out = lua(str_cstr(&chunk));
        if (strcmp(out, "function") != 0) str_appendf(&missing, " %s", str_cstr(&name));
        free(out);
        str_free(&chunk);
        str_free(&name);
    }
    printf("  every method bound in Lua:%s\n", missing.len == 0 ? " yes" : str_cstr(&missing));
    CHECK(missing.len == 0);
    str_free(&missing);

    // --- And headless, with no editor at all (Part K.5) -----------------------
    //
    // The same methods again, from the command line. Run here rather than
    // in the windowless test because it needs the built `mep` binary,
    // which only a live test is given the path to -- and because the
    // point of it is that the *shipped* binary does this, not that a
    // library call works.
    printf("the same pipeline headless, through `mep --cad-fem`:\n");
    Str dir = str_printf("/tmp/mep-cad-fem-cli-%ld", (long)getpid());
    fs_mkdir_p(str_cstr(&dir));
    Str script_path = str_printf("%s/study.json", str_cstr(&dir));
    agent_test_write_file(str_cstr(&script_path),
                          "[\n"
                          "  {\"method\": \"part.new\", \"as\": \"doc\"},\n"
                          "  {\"method\": \"part.box\", \"as\": \"block\", \"params\": {\"document\": \"$doc.document\", \"size\": [10, 6, 4]}},\n"
                          "  {\"method\": \"part.face_at\", \"as\": \"base\", \"params\": {\"document\": \"$doc.document\", \"body\": \"$block.body\", \"normal\": [0, 0, -1]}},\n"
                          "  {\"method\": \"part.face_at\", \"as\": \"top\", \"params\": {\"document\": \"$doc.document\", \"body\": \"$block.body\", \"normal\": [0, 0, 1]}},\n"
                          "  {\"method\": \"fem.mesh\", \"as\": \"mesh\", \"params\": {\"document\": \"$doc.document\", \"body\": \"$block.body\", \"size\": 2.0}},\n"
                          "  {\"method\": \"fem.study\", \"as\": \"study\", \"params\": {\"document\": \"$doc.document\"}},\n"
                          "  {\"method\": \"fem.support\", \"params\": {\"study\": \"$study.study\", \"face\": \"$base.face\"}},\n"
                          "  {\"method\": \"fem.load\", \"params\": {\"study\": \"$study.study\", \"kind\": \"pressure\", \"face\": \"$top.face\", \"magnitude\": 5000000}},\n"
                          "  {\"method\": \"fem.solve\", \"as\": \"result\", \"params\": {\"study\": \"$study.study\", \"mesh\": \"$mesh.mesh\"}}\n"
                          "]");
    Str out_path = str_printf("%s/out.json", str_cstr(&dir));
    Str command = str_printf("%s --cad-fem %s %s >/dev/null 2>&1", mep_path, str_cstr(&script_path),
                             str_cstr(&out_path));
    CHECK_CTX(system(str_cstr(&command)) == 0, "mep --cad-fem exited non-zero");
    str_free(&command);
    JsonValue summary;
    json_init(&summary);
    CHECK(read_json_file(str_cstr(&out_path), &summary));
    CHECK(tjson_get_bool(&summary, "ok", false));
    CHECK(tjson_get_int(&summary, "calls", 0) == 9);
    const JsonValue *results = tjson_get(&summary, "results");
    // results.items().back(): the last call's result.
    const JsonValue *last = tjson_get(tjson_at(results, tjson_len(results) - 1), "result");
    printf("  9 calls with no display: %.4e m, %.4e Pa, error %.2f%%\n", tjson_get_num(last, "max_displacement", 0.0),
           tjson_get_num(last, "max_von_mises", 0.0), 100.0 * tjson_get_num(last, "relative_error", 0.0));
    // THE SAME ANSWER AS OVER THE SOCKET, to the last digit: the same
    // methods on the same geometry with no editor in the picture. A
    // headless path that quietly used different defaults would still look
    // plausible on its own.
    CHECK(fabs(tjson_get_num(last, "max_displacement", 0.0) - tjson_get_num(&solved, "max_displacement", 0.0)) < 1e-15);
    CHECK(fabs(tjson_get_num(last, "max_von_mises", 0.0) - tjson_get_num(&solved, "max_von_mises", 0.0)) < 1e-6);
    json_free(&solved);

    // A script that fails says which call and why, and still writes what
    // it got -- a CI job needs the partial results to diagnose from.
    Str bad_path = str_printf("%s/bad.json", str_cstr(&dir));
    agent_test_write_file(str_cstr(&bad_path), "[{\"method\": \"part.new\"}, {\"method\": \"part.box\", \"params\": {\"document\": 1}}]");
    Str bad = str_printf("%s --cad-fem %s %s/bad-out.json >/dev/null 2>&1", mep_path, str_cstr(&bad_path),
                         str_cstr(&dir));
    CHECK(system(str_cstr(&bad)) != 0);
    str_free(&bad);
    Str bad_out = str_printf("%s/bad-out.json", str_cstr(&dir));
    CHECK(read_json_file(str_cstr(&bad_out), &summary));
    str_free(&bad_out);
    CHECK(!tjson_get_bool(&summary, "ok", true));
    CHECK(tjson_get_int(&summary, "failed", -1) == 1);
    CHECK(json_size(tjson_get(&summary, "results")) == 1);
    printf("  a bad script fails at call %d (%s) and keeps the %d results before it\n",
           tjson_get_int(&summary, "failed", -1), tjson_get_str(&summary, "method", ""),
           (int)json_size(tjson_get(&summary, "results")));
    json_free(&summary);
    fs_remove_all(str_cstr(&dir));

    p = tjson_object();
    tjson_set_str(&p, "cmd", "qa!");
    JsonValue quit = raw_call("command.run", p);
    json_free(&quit);
    int status = 0;
    for (int i = 0; i < 100; i++) {
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        agent_test_sleep_ms(100);
    }
    close(g_fd);
    printf("cad_fem_api_live_test passed\n");
    str_free(&bad_path);
    str_free(&out_path);
    str_free(&script_path);
    str_free(&dir);
    str_free(&socket_path);
    str_free(&g_buf);
    return 0;
}
