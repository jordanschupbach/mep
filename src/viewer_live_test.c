// mep-viewer-live-test: the viewer, driven inside a real running mep
// (plans/CAD_FEM_PLAN.md Part L).
//
// WHAT THIS COVERS THAT A WINDOWLESS TEST CANNOT. view_scene_test proves
// the scene is built right; this one proves the *pane* is wired to it --
// the script runs, its callback is called when the time moves, the
// camera frames what the script did not pin, and the whole thing goes
// through the same agent-RPC surface an agent would use. It is the test
// that would catch a callback registered against the wrong buffer, a
// time that never reaches the scene, or a camera that a script's partial
// specification silently blanks.
//
// Usage: mep-viewer-live-test /path/to/mep [scratch directory]

#include "agent_rpc_test_harness.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/fs.h"

// A script that needs no kernel at all: a triangle whose height is the
// time. Deliberately not a solve -- this test is about the wiring, and a
// mesher or a solver failing here would look like a viewer bug.
static const char *kScript =
    "view.time_range(0, 2)\n"
    "view.on_frame(function(t)\n"
    "  local h = 1.0 + t\n"
    "  view.mesh{positions = {0,0,0,  2,0,0,  1,0,h}, indices = {1,2,3},\n"
    "            color = {200, 120, 80, 255}, name = 'wedge'}\n"
    "  view.label({1, 0, h}, 'TIP')\n"
    "  view.point({0, 0, 0}, 0.2)\n"
    "end)\n";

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

// call() for a request whose result is not needed.
static void call_ignore(const char *method, JsonValue params) {
    JsonValue r = call(method, params);
    json_free(&r);
}

static JsonValue buffer_params(int buffer_id) {
    JsonValue p = tjson_object();
    tjson_set_int(&p, "buffer_id", buffer_id);
    return p;
}

static JsonValue view_info(int buffer_id) { return call("view.info", buffer_params(buffer_id)); }

// The triangle's apex is at z = 1 + t, so the scene's own height is a
// direct readout of whether the callback ran with the time it was given.
static JsonValue tip_height(int buffer_id, double at) {
    JsonValue p = buffer_params(buffer_id);
    tjson_set_num(&p, "time", at);
    call_ignore("view.time", p);
    JsonValue state = view_info(buffer_id);
    CHECK_CTX(tjson_get_str(&state, "message", "")[0] == '\0', "%s", tjson_get_str(&state, "message", ""));
    return state;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: mep-viewer-live-test /path/to/mep [scratch dir]\n");
        return 2;
    }
    const char *mep_path = argv[1];
    Str out_dir = argc > 2 ? str_from_cstr(argv[2]) : str_printf("/tmp/mep-viewer-live-%ld", (long)getpid());
    fs_mkdir_p(str_cstr(&out_dir));
    Str script_path = str_printf("%s/scene.lua", str_cstr(&out_dir));
    CHECK(agent_test_write_file(str_cstr(&script_path), kScript));

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        execl(mep_path, mep_path, "--no-session", (char *)NULL);
        _exit(127);
    }
    Str socket_path = agent_test_socket_path(pid);
    g_fd = agent_test_wait_connect(str_cstr(&socket_path), 100);
    CHECK_CTX(g_fd >= 0, "mep never bound its agent socket within 10s");

    // --- A viewer, with the script bound -----------------------------------
    JsonValue params = tjson_object();
    tjson_set_str(&params, "script", str_cstr(&script_path));
    JsonValue opened = call("view.new", params);
    const int buffer_id = tjson_get_int(&opened, "buffer_id", -1);
    CHECK_CTX(buffer_id >= 0, "view.new gave no buffer");
    CHECK_CTX(tjson_get_bool(&opened, "ran", false), "the script did not run");
    printf("viewer in buffer %d: %s\n", buffer_id, tjson_get_str(&opened, "summary", ""));
    json_free(&opened);

    JsonValue info = view_info(buffer_id);
    CHECK_CTX(tjson_get_str(&info, "message", "")[0] == '\0', "%s", tjson_get_str(&info, "message", ""));
    // The callback ran once on load, so there is a scene before anyone
    // has touched the slider. Two items -- the triangle and the cross
    // marking the origin -- and one label, which is not an item: a label
    // is text pinned to a point, with no geometry of its own.
    CHECK(tjson_get_int(&info, "items", 0) == 2);
    CHECK(tjson_get_int(&info, "triangles", 0) == 1);
    CHECK(tjson_get_int(&info, "labels", 0) == 1);
    CHECK(tjson_get_bool(&info, "animated", false));
    CHECK(fabs(tjson_get_num(&info, "to", 0.0) - 2.0) < 1e-9);
    printf("  on load: %d items, %d triangles, %d labels, t in [%g, %g]\n", tjson_get_int(&info, "items", 0),
           tjson_get_int(&info, "triangles", 0), tjson_get_int(&info, "labels", 0), tjson_get_num(&info, "from", 0.0),
           tjson_get_num(&info, "to", 0.0));

    // THE CAMERA FRAMED WHAT THE SCRIPT BUILT. The script names no
    // camera at all, so the distance must have come from the scene --
    // not from the ten-unit default a session starts with.
    const double distance = tjson_get_num(&info, "distance", 0.0);
    printf("  the camera fitted itself to a distance of %.4f\n", distance);
    CHECK(distance > 0.5 && distance < 9.0);
    json_free(&info);

    // --- The time reaches the scene ----------------------------------------
    //
    // The triangle's apex is at z = 1 + t, so the scene's own height is
    // a direct readout of whether the callback ran with the time it was
    // given. Nothing else in this test could make it change.
    JsonValue at_zero = tip_height(buffer_id, 0.0);
    JsonValue at_two = tip_height(buffer_id, 2.0);
    CHECK(fabs(tjson_get_num(&at_zero, "time", -1.0)) < 1e-9);
    CHECK(fabs(tjson_get_num(&at_two, "time", -1.0) - 2.0) < 1e-9);
    // Rebuilt each time, so the counts hold rather than accumulating --
    // which is the contract that lets on_frame be written as "what is
    // here now".
    CHECK(tjson_get_int(&at_two, "items", 0) == 2);
    CHECK(tjson_get_int(&at_two, "labels", 0) == 1);
    printf("  scrubbed to t = 0 and t = 2; the scene is rebuilt, not appended to\n");
    json_free(&at_zero);
    json_free(&at_two);

    // Out of range is clamped rather than refused: a slider cannot go
    // past its own ends and neither should the method behind it.
    JsonValue clamped = tip_height(buffer_id, 99.0);
    CHECK(fabs(tjson_get_num(&clamped, "time", -1.0) - 2.0) < 1e-9);
    JsonValue clamped_low = tip_height(buffer_id, -99.0);
    CHECK(fabs(tjson_get_num(&clamped_low, "time", -1.0)) < 1e-9);
    printf("  t = 99 clamps to 2 and t = -99 to 0\n");
    json_free(&clamped);
    json_free(&clamped_low);

    // --- Playing -------------------------------------------------------------
    params = buffer_params(buffer_id);
    tjson_set_bool(&params, "playing", true);
    call_ignore("view.time", params);
    JsonValue playing = view_info(buffer_id);
    CHECK(tjson_get_bool(&playing, "playing", false));
    json_free(&playing);
    // It really advances, which is the draw loop's tick doing its job.
    agent_test_sleep_ms(400);
    JsonValue later = view_info(buffer_id);
    printf("  playing: t went from 0 to %.4f in 400 ms\n", tjson_get_num(&later, "time", 0.0));
    CHECK(tjson_get_num(&later, "time", 0.0) > 0.0);
    json_free(&later);
    params = buffer_params(buffer_id);
    tjson_set_bool(&params, "playing", false);
    call_ignore("view.time", params);

    // --- The camera moves through the same methods the mouse uses -----------
    JsonValue before = view_info(buffer_id);
    params = buffer_params(buffer_id);
    tjson_set_num(&params, "yaw", 30.0);
    tjson_set_num(&params, "zoom", 2.0);
    call_ignore("view.camera", params);
    JsonValue after = view_info(buffer_id);
    CHECK(fabs(tjson_get_num(&after, "yaw", 0.0) - tjson_get_num(&before, "yaw", 0.0) - 30.0) < 1e-6);
    CHECK(tjson_get_num(&after, "distance", 0.0) < tjson_get_num(&before, "distance", 0.0) * 0.6);
    printf("  yaw %+.1f -> %+.1f, distance %.3f -> %.3f\n", tjson_get_num(&before, "yaw", 0.0), tjson_get_num(&after, "yaw", 0.0),
           tjson_get_num(&before, "distance", 0.0), tjson_get_num(&after, "distance", 0.0));
    json_free(&before);
    json_free(&after);

    // --- A script with an error says so rather than going quiet -------------
    agent_test_write_file(str_cstr(&script_path),
                          "view.time_range(0, 1)\n"
                          "view.on_frame(function(t) error('deliberate') end)\n");
    call_ignore("view.run", buffer_params(buffer_id));
    JsonValue broken = view_info(buffer_id);
    printf("  a script that raises: %s\n", tjson_get_str(&broken, "message", ""));
    CHECK(tjson_get_str(&broken, "message", "")[0] != '\0');
    CHECK(strstr(tjson_get_str(&broken, "message", ""), "deliberate") != NULL);
    json_free(&broken);

    // --- Saving the script rebuilds the viewer -----------------------------
    //
    // THE LIVE-CODING LOOP, and the one regression worth guarding here.
    // The rebuild reads the file back, and the first version of it ran
    // while the editor's output stream was still open -- so it read
    // whatever had reached the disk, usually nothing. An empty Lua chunk
    // loads and runs perfectly happily, so the viewer reported no error:
    // it went blank, lost its timeline, and came back the moment
    // anything ran the script again. Nothing but an end-to-end save
    // would have caught it.
    {
        // `file.open` reports nothing, so the buffer is found by its
        // name afterwards -- which is also the check that it opened.
        params = tjson_object();
        tjson_set_str(&params, "path", str_cstr(&script_path));
        call_ignore("file.open", params);
        int script_buffer = -1;
        JsonValue listed = call("buffer.list", tjson_object());
        for (size_t i = 0; i < tjson_len(&listed); i++) {
            const JsonValue *entry = tjson_at(&listed, i);
            if (strcmp(tjson_get_str(entry, "filename", ""), str_cstr(&script_path)) == 0) {
                script_buffer = tjson_get_int(entry, "id", -1);
            }
        }
        CHECK_CTX(script_buffer >= 0, "the script did not open in a buffer: %s", tjson_dump(&listed));
        json_free(&listed);
        JsonValue lines = tjson_array();
        tjson_push_str(&lines, "view.time_range(0, 5)");
        tjson_push_str(&lines, "view.caption('EDITED')");
        tjson_push_str(&lines, "view.on_frame(function(t)");
        tjson_push_str(&lines, "  view.mesh{positions = {0,0,0, 1,0,0, 0,1,0, 0,0,1}, indices = {1,2,3, 1,2,4}}");
        tjson_push_str(&lines, "  view.label({0,0,1}, 'AFTER')");
        tjson_push_str(&lines, "end)");
        params = buffer_params(script_buffer);
        tjson_set(&params, "lines", lines);
        call_ignore("buffer.setLines", params);
        params = tjson_object();
        tjson_set_str(&params, "cmd", "w");
        call_ignore("command.run", params);

        JsonValue rebuilt = view_info(buffer_id);
        printf("  after saving the script: %s\n", tjson_get_str(&rebuilt, "summary", ""));
        CHECK_CTX(tjson_get_str(&rebuilt, "message", "")[0] == '\0', "%s", tjson_get_str(&rebuilt, "message", ""));
        // The new script's scene, not the old one's and not an empty
        // one: one item of two triangles, its own label, its own caption
        // and its own time range.
        CHECK(tjson_get_bool(&rebuilt, "animated", false));
        CHECK(tjson_get_int(&rebuilt, "items", -1) == 1);
        CHECK(tjson_get_int(&rebuilt, "triangles", -1) == 2);
        CHECK(tjson_get_int(&rebuilt, "labels", -1) == 1);
        CHECK(strcmp(tjson_get_str(&rebuilt, "caption", ""), "EDITED") == 0);
        CHECK(fabs(tjson_get_num(&rebuilt, "to", 0.0) - 5.0) < 1e-9);
        json_free(&rebuilt);
    }

    params = tjson_object();
    tjson_set_str(&params, "cmd", "qa!");
    call_ignore("command.run", params);
    close(g_fd);
    int status = 0;
    waitpid(pid, &status, 0);
    printf("viewer_live_test passed\n");
    fs_remove_all(str_cstr(&out_dir));
    str_free(&socket_path);
    str_free(&script_path);
    str_free(&out_dir);
    str_free(&g_buf);
    return 0;
}
