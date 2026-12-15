// mep-cad-sketch-live-test: builds a CAD sketch inside a real, running
// mep by driving its agent socket, exactly as an external agent would
// (plans/CAD_FEM_PLAN.md Part D.5).
//
// What this covers that mep-cad-sketch-test cannot. That test exercises
// cad_sketch.h and cad_constraint.h directly and proves the geometry is
// right. This one goes through the whole stack the interactive tool is
// built on -- JSON-RPC over the socket, the dispatch in agent_rpc.cpp,
// the Editor::CadSketch* methods, the solver, and back out as JSON -- and
// so is the test that would catch an argument transposed in a binding, a
// session not being refreshed after a change, or a failure reported as a
// success. The keyboard path in Mode::CadSketch calls those same Editor
// methods, which is why testing this surface tests both.
//
// Needs a live display, same requirement as mep-agent-rpc-test and for
// the same reason: it launches the real `mep` binary.
//
// Two sections, each against its own freshly spawned mep:
//
//   OVER THE SOCKET -- the sketch.* methods alone, building a plate with
//   two holes and then changing one of its dimensions.
//   KEYBOARD AND MOUSE -- Mode::CadSketch's own input: the rectangle tool
//   driven by real clicks, a constraint applied with a keystroke, and a
//   dimension typed into the prompt. That the two agree is the point --
//   both end in the same Editor::CadSketch* calls.
//
// Usage: mep-cad-sketch-live-test /path/to/mep

#include "agent_rpc_test_harness.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fd = -1;
static Str g_buf;
static int g_next_id = 1;
// The prefix of a failed call's context: "<method> failed: " over the
// socket, "<method>: " in the keyboard section, as the two sections have
// always worded it.
static const char *g_call_sep = " failed: ";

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
    CHECK_CTX(tjson_has(&r, "result"), "%s%s%s", method, g_call_sep, tjson_dump(&r));
    JsonValue result = tjson_take(&r, "result");
    json_free(&r);
    return result;
}

static void call_ignore(const char *method, JsonValue params) {
    JsonValue r = call(method, params);
    json_free(&r);
}

static JsonValue buffer_params(int buffer_id) {
    JsonValue p = tjson_object();
    tjson_set_int(&p, "buffer_id", buffer_id);
    return p;
}

static JsonValue ids(const int *v, size_t n) {
    JsonValue a = tjson_array();
    for (size_t i = 0; i < n; i++) tjson_push_int(&a, v[i]);
    return a;
}

static JsonValue ids2(int a, int b) {
    const int v[2] = {a, b};
    return ids(v, 2);
}

static JsonValue ids1(int a) { return ids(&a, 1); }

// sketch.constrain {buffer_id, kind, <members>: <list>[, value]}.
static void constrain(int sk, const char *kind, const char *members, JsonValue list, bool has_value, double value) {
    JsonValue p = buffer_params(sk);
    tjson_set_str(&p, "kind", kind);
    tjson_set(&p, members, list);
    if (has_value) tjson_set_num(&p, "value", value);
    call_ignore("sketch.constrain", p);
}

static pid_t spawn_and_connect(const char *mep_path, const char *no_socket_message) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        execl(mep_path, mep_path, "--no-session", (char *)NULL);
        _exit(127);
    }
    Str socket_path = agent_test_socket_path(pid);
    g_fd = agent_test_wait_connect(str_cstr(&socket_path), 100);
    str_free(&socket_path);
    CHECK_CTX(g_fd >= 0, "%s", no_socket_message);
    str_clear(&g_buf);
    g_next_id = 1;
    return pid;
}

static bool point_of(const JsonValue *listing, int id, double *x, double *y) {
    const JsonValue *points = tjson_get(listing, "points");
    for (size_t i = 0; i < tjson_len(points); i++) {
        const JsonValue *p = tjson_at(points, i);
        if (tjson_get_int(p, "id", -1) == id) {
            *x = tjson_get_num(p, "x", 0);
            *y = tjson_get_num(p, "y", 0);
            return true;
        }
    }
    return false;
}

// Drives a live mep's sketch.* methods the way an agent would: build a
// plate with two holes entirely over the socket, then check that what
// comes back is the plate that was asked for.
static void test_over_the_socket(const char *mep_path) {
    g_call_sep = " failed: ";
    pid_t pid = spawn_and_connect(mep_path, "mep never bound its agent socket within 10s");

    JsonValue r = call("sketch.new", tjson_object());
    const int sk = tjson_get_int(&r, "buffer_id", -1);
    json_free(&r);
    CHECK(sk >= 0);
    printf("  sketch buffer %d\n", sk);

    // A plate, roughly placed: the rectangle helper already constrains it
    // horizontal/vertical, so only the two dimensions are left.
    JsonValue p = buffer_params(sk);
    tjson_set_num(&p, "x0", 0.0);
    tjson_set_num(&p, "y0", 0.0);
    tjson_set_num(&p, "x1", 9.3);
    tjson_set_num(&p, "y1", 5.2);
    JsonValue rect = call("sketch.addRectangle", p);
    CHECK(tjson_len(tjson_get(&rect, "entity_ids")) == 4);
    json_free(&rect);

    JsonValue listing = call("sketch.list", buffer_params(sk));
    // The origin is point id 0 and fixed; the rectangle's corners follow.
    int corner[8];
    size_t ncorner = 0;
    const JsonValue *points = tjson_get(&listing, "points");
    for (size_t i = 0; i < tjson_len(points); i++) {
        const JsonValue *pt = tjson_at(points, i);
        if (!tjson_get_bool(pt, "fixed", false)) {
            if (ncorner < 8) corner[ncorner] = tjson_get_int(pt, "id", -1);
            ncorner++;
        }
    }
    CHECK_CTX(ncorner == 4, "expected 4 free corners, got %zu", ncorner);
    json_free(&listing);

    // Pin the lower-left corner to the origin, then dimension the sides.
    constrain(sk, "coincident", "points", ids2(0, corner[0]), false, 0);
    constrain(sk, "horizontal_distance", "points", ids2(corner[0], corner[1]), true, 10.0);
    constrain(sk, "vertical_distance", "points", ids2(corner[1], corner[2]), true, 6.0);

    // Two holes, equal, dimensioned from the corner.
    p = buffer_params(sk);
    tjson_set_num(&p, "cx", 2.4);
    tjson_set_num(&p, "cy", 2.9);
    tjson_set_num(&p, "radius", 0.8);
    r = call("sketch.addCircle", p);
    const int hole_a = tjson_get_int(&r, "entity_id", -1);
    json_free(&r);
    p = buffer_params(sk);
    tjson_set_num(&p, "cx", 7.7);
    tjson_set_num(&p, "cy", 3.1);
    tjson_set_num(&p, "radius", 1.2);
    r = call("sketch.addCircle", p);
    const int hole_b = tjson_get_int(&r, "entity_id", -1);
    json_free(&r);
    listing = call("sketch.list", buffer_params(sk));
    int centre_a = -1, centre_b = -1;
    const JsonValue *entities = tjson_get(&listing, "entities");
    for (size_t i = 0; i < tjson_len(entities); i++) {
        const JsonValue *e = tjson_at(entities, i);
        if (tjson_get_int(e, "id", -1) == hole_a) centre_a = tjson_int(tjson_at(tjson_get(e, "points"), 0), -1);
        if (tjson_get_int(e, "id", -1) == hole_b) centre_b = tjson_int(tjson_at(tjson_get(e, "points"), 0), -1);
    }
    json_free(&listing);
    CHECK(centre_a >= 0 && centre_b >= 0);
    constrain(sk, "equal", "entities", ids2(hole_a, hole_b), false, 0);
    constrain(sk, "radius", "entities", ids1(hole_a), true, 1.0);
    constrain(sk, "horizontal_distance", "points", ids2(corner[0], centre_a), true, 2.5);
    constrain(sk, "vertical_distance", "points", ids2(corner[0], centre_a), true, 3.0);
    constrain(sk, "horizontal_distance", "points", ids2(centre_a, centre_b), true, 5.0);
    constrain(sk, "vertical_distance", "points", ids2(centre_a, centre_b), true, 0.0);

    JsonValue d = call("sketch.solve", buffer_params(sk));
    printf("  solve: status=%s dof=%d residual=%.3e\n", tjson_get_str(&d, "status", ""),
           tjson_get_int(&d, "degrees_of_freedom", -1), tjson_get_num(&d, "residual_norm", 0));
    CHECK_CTX(strcmp(tjson_get_str(&d, "status", ""), "solved") == 0, "expected solved, got %s", tjson_dump(&d));
    CHECK(tjson_get_int(&d, "degrees_of_freedom", -1) == 0);
    json_free(&d);

    // The geometry is where it was asked to be.
    listing = call("sketch.list", buffer_params(sk));
    double ax = 0, ay = 0, bx = 0, by = 0;
    CHECK(point_of(&listing, centre_a, &ax, &ay) && point_of(&listing, centre_b, &bx, &by));
    printf("  hole centres (%.6f, %.6f) and (%.6f, %.6f)\n", ax, ay, bx, by);
    CHECK(fabs(ax - 2.5) < 1e-6 && fabs(ay - 3.0) < 1e-6);
    CHECK(fabs(bx - 7.5) < 1e-6 && fabs(by - 3.0) < 1e-6);

    JsonValue profiles = call("sketch.profiles", buffer_params(sk));
    double plate = 0.0;
    int holes = 0;
    for (size_t i = 0; i < tjson_len(&profiles); i++) {
        const JsonValue *pr = tjson_at(&profiles, i);
        if (tjson_get_int(pr, "holes", 0) == 2) {
            plate = tjson_get_num(pr, "area", 0);
            holes = 2;
        }
    }
    json_free(&profiles);
    const double exact = 60.0 - 2.0 * 3.14159265358979323846;
    printf("  plate area %.6f (exactly %.6f), %d holes\n", plate, exact, holes);
    CHECK(holes == 2);
    CHECK(fabs(plate - exact) < 5e-3);

    // A parametric change, the way a real edit happens: widen the plate
    // and confirm everything downstream follows.
    int width_constraint = -1;
    const JsonValue *constraints = tjson_get(&listing, "constraints");
    for (size_t i = 0; i < tjson_len(constraints); i++) {
        const JsonValue *c = tjson_at(constraints, i);
        if (strcmp(tjson_get_str(c, "kind", ""), "horizontal_distance") == 0 &&
            fabs(tjson_get_num(c, "value", 0) - 10.0) < 1e-9) {
            width_constraint = tjson_get_int(c, "id", -1);
        }
    }
    json_free(&listing);
    CHECK(width_constraint >= 0);
    p = buffer_params(sk);
    tjson_set_int(&p, "constraint_id", width_constraint);
    tjson_set_num(&p, "value", 14.0);
    call_ignore("sketch.setConstraintValue", p);
    profiles = call("sketch.profiles", buffer_params(sk));
    double widened = 0.0;
    for (size_t i = 0; i < tjson_len(&profiles); i++) {
        const JsonValue *pr = tjson_at(&profiles, i);
        if (tjson_get_int(pr, "holes", 0) == 2) widened = tjson_get_num(pr, "area", 0);
    }
    json_free(&profiles);
    const double widened_exact = 14.0 * 6.0 - 2.0 * 3.14159265358979323846;
    printf("  after widening to 14: area %.6f (exactly %.6f)\n", widened, widened_exact);
    CHECK(fabs(widened - widened_exact) < 5e-3);

    // A conflict is reported as one, not as a failure to converge.
    constrain(sk, "horizontal_distance", "points", ids2(centre_a, centre_b), true, 9.0);
    d = call("sketch.solve", buffer_params(sk));
    printf("  after a contradictory dimension: status=%s, %zu conflicting\n", tjson_get_str(&d, "status", ""),
           tjson_len(tjson_get(&d, "conflicting")));
    CHECK_CTX(strcmp(tjson_get_str(&d, "status", ""), "conflicting") == 0, "expected conflicting, got %s",
              tjson_dump(&d));
    CHECK(tjson_len(tjson_get(&d, "conflicting")) != 0);
    json_free(&d);

    // A constraint that does not fit its arguments is refused, not ignored.
    p = buffer_params(sk);
    tjson_set_str(&p, "kind", "radius");
    tjson_set(&p, "entities", ids1(corner[0]));
    tjson_set_num(&p, "value", 1.0);
    JsonValue bad = raw_call("sketch.constrain", p);
    CHECK_CTX(tjson_has(&bad, "error"), "a radius on a point should be refused: %s", tjson_dump(&bad));
    printf("  a radius applied to a point is refused: %s\n",
           tjson_get_str(tjson_get(&bad, "error"), "message", ""));
    json_free(&bad);

    p = tjson_object();
    tjson_set_str(&p, "cmd", "qa!");
    JsonValue quit = raw_call("command.run", p);
    CHECK(tjson_has(&quit, "result"));
    json_free(&quit);
    close(g_fd);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void key(const char *k) {
    JsonValue p = tjson_object();
    tjson_set_str(&p, "key", k);
    call_ignore("ui.key_press", p);
    agent_test_sleep_ms(150);
}

static void click(int px, int py) {
    JsonValue p = tjson_object();
    tjson_set_int(&p, "x", px);
    tjson_set_int(&p, "y", py);
    tjson_set_str(&p, "button", "left");
    call_ignore("ui.mouse_click", p);
    agent_test_sleep_ms(220);
}

static void test_keyboard_and_mouse(const char *mep_path) {
    g_call_sep = ": ";
    pid_t pid = spawn_and_connect(mep_path, "no socket");

    JsonValue r = call("sketch.new", tjson_object());
    const int sk = tjson_get_int(&r, "buffer_id", -1);
    json_free(&r);
    printf("sketch buffer %d\n", sk);
    agent_test_sleep_ms(900);

    // --- The mouse: '4' picks the rectangle tool, two clicks draw one ---
    key("4");
    click(700, 400);
    click(1100, 650);
    JsonValue listing = call("sketch.list", buffer_params(sk));
    printf("mouse drew: %zu points, %zu entities, %zu constraints\n", tjson_len(tjson_get(&listing, "points")),
           tjson_len(tjson_get(&listing, "entities")), tjson_len(tjson_get(&listing, "constraints")));
    CHECK_CTX(tjson_len(tjson_get(&listing, "entities")) == 4, "the rectangle tool should have made 4 lines");
    CHECK_CTX(tjson_len(tjson_get(&listing, "constraints")) == 4, "and 4 horizontal/vertical constraints");
    int lines[4];
    for (size_t i = 0; i < 4; i++) lines[i] = tjson_get_int(tjson_at(tjson_get(&listing, "entities"), i), "id", -1);

    // The corners came out where the clicks were, in sketch units. The
    // mapping is 48 px per unit about the pane centre, so a 400x250 pixel
    // drag is 8.33 x 5.21 units -- checked to confirm the mouse path
    // really went through the tool rather than landing somewhere by luck.
    double width = 0.0;
    double height = 0.0;
    {
        double lo_x = 1e9, hi_x = -1e9, lo_y = 1e9, hi_y = -1e9;
        const JsonValue *points = tjson_get(&listing, "points");
        for (size_t i = 0; i < tjson_len(points); i++) {
            const JsonValue *p = tjson_at(points, i);
            if (tjson_get_bool(p, "fixed", false)) continue;  // the origin
            lo_x = fmin(lo_x, tjson_get_num(p, "x", 0));
            hi_x = fmax(hi_x, tjson_get_num(p, "x", 0));
            lo_y = fmin(lo_y, tjson_get_num(p, "y", 0));
            hi_y = fmax(hi_y, tjson_get_num(p, "y", 0));
        }
        width = hi_x - lo_x;
        height = hi_y - lo_y;
    }
    json_free(&listing);
    printf("rectangle is %.3f x %.3f sketch units (400 x 250 px at 48 px/unit)\n", width, height);
    CHECK_CTX(fabs(width - 400.0 / 48.0) < 0.3, "width should match the drag");
    CHECK_CTX(fabs(height - 250.0 / 48.0) < 0.3, "height should match the drag");

    // --- The keyboard: select two edges, press 'e' ----------------------
    key("1");
    JsonValue p = buffer_params(sk);
    tjson_set(&p, "entities", ids2(lines[0], lines[1]));
    call_ignore("sketch.select", p);
    key("e");
    listing = call("sketch.list", buffer_params(sk));
    int equals = 0;
    const JsonValue *constraints = tjson_get(&listing, "constraints");
    for (size_t i = 0; i < tjson_len(constraints); i++) {
        if (strcmp(tjson_get_str(tjson_at(constraints, i), "kind", ""), "equal") == 0) ++equals;
    }
    printf("'e' on two selected edges -> %d equal constraint(s)\n", equals);
    CHECK_CTX(equals == 1, "the 'e' key should have applied one equal constraint");
    // And the selection was consumed, as applying a constraint should.
    JsonValue sel = call("sketch.selection", buffer_params(sk));
    CHECK_CTX(tjson_len(tjson_get(&sel, "entities")) == 0, "applying a constraint should clear the selection");
    json_free(&sel);

    // --- A dimension, through Mode::Prompt -------------------------------
    int corners[2] = {-1, -1};
    size_t ncorners = 0;
    const JsonValue *points = tjson_get(&listing, "points");
    for (size_t i = 0; i < tjson_len(points); i++) {
        const JsonValue *pt = tjson_at(points, i);
        if (!tjson_get_bool(pt, "fixed", false)) {
            if (ncorners < 2) corners[ncorners] = tjson_get_int(pt, "id", -1);
            ncorners++;
        }
    }
    json_free(&listing);
    CHECK(ncorners >= 2);
    p = buffer_params(sk);
    tjson_set(&p, "points", ids2(corners[0], corners[1]));
    call_ignore("sketch.select", p);
    // 'd' opens Mode::Prompt pre-filled with what the selection currently
    // measures. That the prompt really took the keystrokes is checked by
    // the value that comes back, not by asking for the mode: typing into
    // the sketch pane instead of into a prompt would have applied some
    // other constraint, or none.
    key("d");
    for (int i = 0; i < 12; ++i) key("BackSpace");
    p = tjson_object();
    tjson_set_str(&p, "text", "7.5");
    call_ignore("ui.type_text", p);
    key("Return");
    listing = call("sketch.list", buffer_params(sk));
    double dimension = -1.0;
    constraints = tjson_get(&listing, "constraints");
    for (size_t i = 0; i < tjson_len(constraints); i++) {
        const JsonValue *c = tjson_at(constraints, i);
        if (strcmp(tjson_get_str(c, "kind", ""), "distance") == 0) dimension = tjson_get_num(c, "value", 0);
    }
    json_free(&listing);
    printf("typed dimension came back as %g\n", dimension);
    CHECK_CTX(fabs(dimension - 7.5) < 1e-9, "the typed dimension should be 7.5");

    JsonValue d = call("sketch.solve", buffer_params(sk));
    printf("solve: %s, %d dof, residual %.3e\n", tjson_get_str(&d, "status", ""),
           tjson_get_int(&d, "degrees_of_freedom", -1), tjson_get_num(&d, "residual_norm", 0));
    CHECK(tjson_get_num(&d, "residual_norm", 1) < 1e-8);
    json_free(&d);
    // The dimension really took effect on the geometry.
    listing = call("sketch.list", buffer_params(sk));
    double ax = 0, ay = 0, bx = 0, by = 0;
    points = tjson_get(&listing, "points");
    for (size_t i = 0; i < tjson_len(points); i++) {
        const JsonValue *pt = tjson_at(points, i);
        if (tjson_get_int(pt, "id", -1) == corners[0]) {
            ax = tjson_get_num(pt, "x", 0);
            ay = tjson_get_num(pt, "y", 0);
        }
        if (tjson_get_int(pt, "id", -1) == corners[1]) {
            bx = tjson_get_num(pt, "x", 0);
            by = tjson_get_num(pt, "y", 0);
        }
    }
    json_free(&listing);
    const double measured = sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
    printf("the two dimensioned corners are %.9f apart\n", measured);
    CHECK(fabs(measured - 7.5) < 1e-7);

    p = tjson_object();
    tjson_set_str(&p, "cmd", "qa!");
    JsonValue quit = raw_call("command.run", p);
    json_free(&quit);
    close(g_fd);
    int status = 0;
    waitpid(pid, &status, 0);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2) {
        fprintf(stderr, "usage: mep-cad-sketch-live-test /path/to/mep\n");
        return 2;
    }
    printf("-- over the socket --\n");
    test_over_the_socket(argv[1]);
    printf("-- keyboard and mouse --\n");
    test_keyboard_and_mouse(argv[1]);
    printf("cad_sketch_live_test passed\n");
    str_free(&g_buf);
    return 0;
}
