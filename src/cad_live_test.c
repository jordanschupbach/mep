// mep-cad-live-test: builds a CAD part inside a real, running mep by
// driving its agent socket, exactly as an external agent would
// (plans/CAD_FEM_PLAN.md Part F.5).
//
// What this covers that the windowless tests cannot. Those exercise the
// kernel directly and prove the geometry is right. This one goes through
// the whole stack the pane is built on -- JSON-RPC over the socket, the
// dispatch in agent_rpc.cpp, the Editor::Cad* methods, the feature tree,
// the exporters, and back out as JSON -- and so is the test that would
// catch an argument transposed in a binding, a session not rebuilt after
// a change, or a failure reported as a success. Mode::Cad's keys call
// those same Editor methods, which is why testing this surface tests
// both.
//
// Usage: mep-cad-live-test /path/to/mep

#include "agent_rpc_test_harness.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/fs.h"

static int g_fd = -1;
static Str g_buf;
static int g_next_id = 1;

// One request whose response must be a result: that result. Frees `params`.
static JsonValue call(const char *method, JsonValue params) {
    JsonValue r;
    json_init(&r);
    agent_test_call(g_fd, g_next_id++, method, &params, &g_buf, NULL, &r);
    CHECK_CTX(tjson_has(&r, "result"), "%s failed: %s", method, tjson_dump(&r));
    JsonValue result = tjson_take(&r, "result");
    json_free(&r);
    json_free(&params);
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

static JsonValue buffer_params(int buffer_id) {
    JsonValue p = tjson_object();
    tjson_set_int(&p, "buffer_id", buffer_id);
    return p;
}

static int g_sketch = -1;

static void line(double x0, double y0, double x1, double y1) {
    JsonValue p = buffer_params(g_sketch);
    tjson_set_num(&p, "x0", x0);
    tjson_set_num(&p, "y0", y0);
    tjson_set_num(&p, "x1", x1);
    tjson_set_num(&p, "y1", y1);
    call_ignore("sketch.addLine", p);
}

static JsonValue cad_info(int buffer_id) { return call("cad.info", buffer_params(buffer_id)); }

// The size of the file at `path` (0 when it cannot be read).
static uint64_t file_size(const char *path) {
    uint64_t size = 0;
    fs_file_size(path, &size);
    return size;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: mep-cad-live-test /path/to/mep\n");
        return 2;
    }
    const char *mep_path = argv[1];
    Str out_dir = str_printf("/tmp/mep-cad-live-%ld", (long)getpid());
    fs_mkdir_p(str_cstr(&out_dir));

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        execl(mep_path, mep_path, "--no-session", (char *)NULL);
        _exit(127);
    }

    Str socket_path = agent_test_socket_path(pid);
    g_fd = agent_test_wait_connect(str_cstr(&socket_path), 100);
    CHECK_CTX(g_fd >= 0, "mep never bound its agent socket within 10s");

    // --- A sketch, then a part built on it -------------------------------
    g_sketch = call_int("sketch.new", tjson_object(), "buffer_id");
    CHECK(g_sketch >= 0);
    line(0.0, 0.0, 10.0, 0.0);
    line(10.0, 0.0, 10.0, 6.0);
    line(10.0, 6.0, 0.0, 6.0);
    line(0.0, 6.0, 0.0, 0.0);

    const int part = call_int("cad.new", tjson_object(), "buffer_id");
    CHECK(part >= 0);
    JsonValue params = buffer_params(part);
    tjson_set_int(&params, "sketch_buffer_id", g_sketch);
    tjson_set_str(&params, "name", "outline");
    const int sketch_feature = call_int("cad.addSketch", params, "feature");
    CHECK(sketch_feature >= 0);
    params = buffer_params(part);
    tjson_set_int(&params, "sketch", sketch_feature);
    tjson_set_num(&params, "distance", 3.0);
    tjson_set_str(&params, "name", "plate");
    const int extrude = call_int("cad.addExtrude", params, "feature");
    CHECK(extrude >= 0);

    JsonValue info = cad_info(part);
    printf("after the extrude: %s\n", tjson_get_str(&info, "summary", ""));
    CHECK_CTX(fabs(tjson_get_num(&info, "volume", 0.0) - 180.0) < 1e-6, "a 10 x 6 plate 3 thick should be 180, not %f",
              tjson_get_num(&info, "volume", 0.0));
    CHECK(tjson_get_int(&info, "triangles", 0) == 12);
    CHECK(json_size(tjson_get(&info, "tree")) == 2);
    CHECK(!tjson_get_bool(&info, "imported", true));
    json_free(&info);

    // --- Change a dimension, which is the whole point of a feature tree ---
    params = buffer_params(part);
    tjson_set_int(&params, "feature", extrude);
    tjson_set_str(&params, "field", "distance");
    tjson_set_num(&params, "value", 7.0);
    call_ignore("cad.set", params);
    info = cad_info(part);
    printf("after thickening to 7: %s\n", tjson_get_str(&info, "summary", ""));
    CHECK_CTX(fabs(tjson_get_num(&info, "volume", 0.0) - 420.0) < 1e-6, "thickening to 7 should give 420, not %f",
              tjson_get_num(&info, "volume", 0.0));
    json_free(&info);

    // --- Suppressing it takes the body away and unsuppressing brings it back
    params = buffer_params(part);
    tjson_set_int(&params, "feature", extrude);
    tjson_set_bool(&params, "suppressed", true);
    call_ignore("cad.suppress", params);
    info = cad_info(part);
    CHECK(tjson_get_int(&info, "triangles", -1) == 0);
    CHECK(tjson_get_bool(tjson_at(tjson_get(&info, "tree"), 1), "suppressed", false));
    json_free(&info);
    params = buffer_params(part);
    tjson_set_int(&params, "feature", extrude);
    tjson_set_bool(&params, "suppressed", false);
    call_ignore("cad.suppress", params);
    info = cad_info(part);
    CHECK(tjson_get_int(&info, "triangles", 0) == 12);
    printf("suppressed and restored: %s\n", tjson_get_str(&info, "summary", ""));
    json_free(&info);

    // --- Every export, and each one has to be readable ---------------------
    static const char *const kFormats[] = {"mepcad", "step", "stl", "obj", "gltf", "svg"};
    for (size_t f = 0; f < sizeof kFormats / sizeof kFormats[0]; f++) {
        const char *format = kFormats[f];
        Str path = str_printf("%s/part.%s", str_cstr(&out_dir), format);
        params = buffer_params(part);
        tjson_set_str(&params, "format", format);
        tjson_set_str(&params, "path", str_cstr(&path));
        JsonValue result = call("cad.export", params);
        CHECK_CTX(tjson_get_bool(&result, "ok", false), "export %s failed", format);
        CHECK_CTX(fs_exists(str_cstr(&path)), "export %s wrote nothing", format);
        CHECK_CTX(file_size(str_cstr(&path)) > 40, "export %s wrote almost nothing", format);
        printf("  %-7s %zu bytes\n", format, (size_t)file_size(str_cstr(&path)));
        json_free(&result);
        str_free(&path);
    }
    {
        Str path = str_printf("%s/x", str_cstr(&out_dir));
        params = buffer_params(part);
        tjson_set_str(&params, "format", "nonsense");
        tjson_set_str(&params, "path", str_cstr(&path));
        JsonValue result = call("cad.export", params);
        CHECK(!tjson_get_bool(&result, "ok", true));
        json_free(&result);
        str_free(&path);
    }

    // --- Reopen the .mepcad: the tree comes back, parametric ---------------
    Str mepcad = str_printf("%s/part.mepcad", str_cstr(&out_dir));
    params = tjson_object();
    tjson_set_str(&params, "path", str_cstr(&mepcad));
    str_free(&mepcad);
    JsonValue reopened = call("cad.open", params);
    CHECK_CTX(tjson_get_bool(&reopened, "ok", false), "reopening the .mepcad failed");
    const int reopened_buffer = tjson_get_int(&reopened, "buffer_id", -1);
    json_free(&reopened);
    CHECK(reopened_buffer >= 0 && reopened_buffer != part);
    JsonValue again = cad_info(reopened_buffer);
    printf("reopened: %s\n", tjson_get_str(&again, "summary", ""));
    CHECK(!tjson_get_bool(&again, "imported", true));
    CHECK(json_size(tjson_get(&again, "tree")) == 2);
    CHECK_CTX(fabs(tjson_get_num(&again, "volume", 0.0) - 420.0) < 1e-6, "the reopened part should still be 420");
    // ...and it is still a tree, not a lump: change the dimension again.
    int reopened_extrude = -1;
    const JsonValue *tree = tjson_get(&again, "tree");
    for (size_t i = 0; i < tjson_len(tree); i++) {
        const JsonValue *feature = tjson_at(tree, i);
        if (strcmp(tjson_get_str(feature, "name", ""), "plate") == 0)
            reopened_extrude = tjson_get_int(feature, "id", -1);
    }
    json_free(&again);
    CHECK(reopened_extrude >= 0);
    params = buffer_params(reopened_buffer);
    tjson_set_int(&params, "feature", reopened_extrude);
    tjson_set_str(&params, "field", "distance");
    tjson_set_num(&params, "value", 1.5);
    call_ignore("cad.set", params);
    again = cad_info(reopened_buffer);
    CHECK_CTX(fabs(tjson_get_num(&again, "volume", 0.0) - 90.0) < 1e-6,
              "the reopened part is not parametric: changing its distance did nothing");
    printf("the reopened part is still parametric: %s\n", tjson_get_str(&again, "summary", ""));
    json_free(&again);

    // --- Reopen the STEP: geometry, and it says so -------------------------
    Str step = str_printf("%s/part.step", str_cstr(&out_dir));
    params = tjson_object();
    tjson_set_str(&params, "path", str_cstr(&step));
    str_free(&step);
    JsonValue imported = call("cad.open", params);
    CHECK_CTX(tjson_get_bool(&imported, "ok", false), "reopening the .step failed");
    JsonValue imported_info = cad_info(tjson_get_int(&imported, "buffer_id", -1));
    json_free(&imported);
    printf("reopened the STEP: %s\n", tjson_get_str(&imported_info, "summary", ""));
    CHECK(tjson_get_bool(&imported_info, "imported", false));
    CHECK(json_size(tjson_get(&imported_info, "tree")) == 0);
    CHECK_CTX(fabs(tjson_get_num(&imported_info, "volume", 0.0) - 420.0) < 1e-6,
              "the STEP should carry the 420 the part was when it was written");
    json_free(&imported_info);

    // --- The camera and the view are drivable too --------------------------
    params = buffer_params(part);
    tjson_set_num(&params, "yaw", 30.0);
    tjson_set_num(&params, "pitch", 10.0);
    call_ignore("cad.camera", params);
    params = buffer_params(part);
    tjson_set_num(&params, "zoom", 1.5);
    call_ignore("cad.camera", params);
    params = buffer_params(part);
    tjson_set_bool(&params, "frame_all", true);
    call_ignore("cad.camera", params);
    params = buffer_params(part);
    tjson_set_str(&params, "view", "wireframe");
    call_ignore("cad.view", params);

    // --- Removing the extrude leaves the sketch ----------------------------
    params = buffer_params(part);
    tjson_set_int(&params, "feature", extrude);
    JsonValue removed = call("cad.remove", params);
    CHECK(tjson_get_bool(&removed, "ok", false));
    json_free(&removed);
    info = cad_info(part);
    CHECK(json_size(tjson_get(&info, "tree")) == 1);
    CHECK(tjson_get_int(&info, "triangles", -1) == 0);
    json_free(&info);

    params = tjson_object();
    tjson_set_str(&params, "cmd", "qa!");
    JsonValue quit;
    json_init(&quit);
    agent_test_call(g_fd, g_next_id++, "command.run", &params, &g_buf, NULL, &quit);
    json_free(&quit);
    json_free(&params);
    int status = 0;
    for (int i = 0; i < 100; i++) {
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        agent_test_sleep_ms(100);
    }
    close(g_fd);
    fs_remove_all(str_cstr(&out_dir));
    printf("cad_live_test passed\n");
    str_free(&socket_path);
    str_free(&out_dir);
    str_free(&g_buf);
    return 0;
}
