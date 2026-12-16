// Live Unix socket regression test. Run with a real display and the path to mep.
// The harness checks always run, including in builds with NDEBUG.
#include "agent_rpc_test_harness.h"
#include "base/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    int fd, id;
    Str input;
    JsonValue response, events;
} Client;
typedef struct {
    pid_t pid;
    Str socket;
    Client client;
} Instance;

static Client connect_client(const Instance *app) {
    int fd = agent_test_wait_connect(str_cstr(&app->socket), 100);
    CHECK_CTX(fd >= 0, "could not connect to %s within 10s", str_cstr(&app->socket));
    return (Client){.fd = fd};
}
static void disconnect(Client *c) {
    close(c->fd);
    json_free(&c->response);
    json_free(&c->events);
    str_free(&c->input);
}
static Instance start(const char *exe, const char *directory) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        if (chdir(directory)) _exit(126);
        execl(exe, exe, "--no-session", (char *)NULL);
        _exit(127);
    }
    Instance app = {.pid = pid, .socket = agent_test_socket_path(pid)};
    app.client = connect_client(&app);
    return app;
}
static JsonValue string_param(const char *key, const char *value) {
    JsonValue p = tjson_object();
    tjson_set_str(&p, key, value);
    return p;
}
static JsonValue number_param(const char *key, int n) {
    JsonValue p = tjson_object();
    tjson_set_int(&p, key, n);
    return p;
}
// Takes ownership of params. Results and notifications last until the next
// request on this connection. Unexpected errors include the full response.
static const JsonValue *request(Client *c, const char *method, JsonValue params, int error, int drain_ms) {
    json_free(&c->events);
    c->events = tjson_array();
    agent_test_call(c->fd, ++c->id, method, &params, &c->input, drain_ms ? &c->events : NULL, &c->response);
    json_free(&params);
    if (drain_ms) agent_test_drain_events(c->fd, &c->input, &c->events, drain_ms);
    bool ok =
        error ? tjson_get_int(tjson_get(&c->response, "error"), "code", 0) == error : tjson_has(&c->response, "result");
    CHECK_CTX(ok, "%s returned %s", method, tjson_dump(&c->response));
    return tjson_get(&c->response, "result");
}
static const JsonValue *call(Client *c, const char *method, JsonValue params) {
    return request(c, method, params, 0, 0);
}
static const JsonValue *query(Client *c, const char *method) {
    return call(c, method, tjson_object());
}
static const JsonValue *command(Client *c, const char *cmd) {
    return call(c, "command.run", string_param("cmd", cmd));
}
static const char *text(const JsonValue *v, const char *key) {
    return tjson_get_str(v, key, "");
}
static int number(const JsonValue *v, const char *key) {
    CHECK(tjson_get(v, key)->type == JSON_NUMBER);
    return tjson_get_int(v, key, 0);
}
static void stop(Instance *app) {
    command(&app->client, "qa!");
    disconnect(&app->client);
    int status = 0;
    CHECK(waitpid(app->pid, &status, 0) == app->pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(!fs_exists(str_cstr(&app->socket)));
    str_free(&app->socket);
}
static void reset_cursor(Client *c) {
    JsonValue p = number_param("buffer_id", 0);
    tjson_set_int(&p, "row", 0);
    tjson_set_int(&p, "col", 0);
    call(c, "cursor.set", p);
}
static void check_basics(Client *c) {
    reset_cursor(c);
    call(c, "buffer.insertText", string_param("text", "hi"));
    CHECK(number(query(c, "cursor.get"), "col") == 2);
    CHECK(tjson_has(call(c, "pane.split", string_param("dir", "vertical")), "pane_id"));
    const JsonValue *tabs = tjson_get(query(c, "state.dump"), "tabs");
    CHECK(tjson_len(tabs) == 1);
    const JsonValue *tab = tjson_at(tabs, 0), *root = tjson_get(tab, "root");
    CHECK(!strcmp(text(root, "dir"), "vertical"));
    CHECK(tjson_len(tjson_get(root, "children")) == 2);
    int active = number(tab, "active_pane_id");
    CHECK(number(query(c, "pane.get"), "id") == active);
    request(c, "pane.get", number_param("pane_id", -999), -32602, 0);
    const JsonValue *buffers = query(c, "buffer.list");
    CHECK(buffers->type == JSON_ARRAY && buffers->len >= 1);
    int id = number(tjson_at(buffers, 0), "id");
    const JsonValue *lines = tjson_get(call(c, "buffer.getLines", number_param("buffer_id", id)), "lines");
    CHECK(tjson_len(lines) >= 1 && !strcmp(tjson_str(tjson_at(lines, 0), ""), "hi"));
    request(c, "buffer.getLines", number_param("buffer_id", 9999), -32602, 0);
    request(c, "no.such.method", tjson_object(), -32601, 0);
}
static void check_dump(Client *c) {
    static const char *const names[] = {"mode",   "cursor",       "registers", "marks", "folds",        "search",
                                        "picker", "completion",   "terminal",  "pdf",   "html",         "office",
                                        "sheet",  "presentation", "notebook",  "image", "image_editor", "sketch",
                                        "cad",    "model",        "viewer"};
    JsonValue p = tjson_object(), areas = tjson_array();
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        tjson_push_str(&areas, names[i]);
    tjson_push_str(&areas, "mode");
    tjson_set(&p, "areas", areas);
    const JsonValue *dump = tjson_get(call(c, "state.dump", p), "areas");
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
        CHECK(tjson_has(dump, names[i]));
        if (i >= 8) CHECK(tjson_get(dump, names[i])->type == JSON_ARRAY);
    }
    request(c, "state.dump", string_param("areas", "mode"), -32602, 0);
    p = tjson_object();
    areas = tjson_array();
    tjson_push_str(&areas, "unknown");
    tjson_set(&p, "areas", areas);
    request(c, "state.dump", p, -32602, 0);
}
static const JsonValue *event(Client *c, const char *method) {
    for (size_t i = 0; i < c->events.len; i++) {
        const JsonValue *e = tjson_at(&c->events, i);
        if (!strcmp(text(e, "method"), method)) return tjson_get(e, "params");
    }
    CHECK_CTX(false, "missing %s in %s", method, tjson_dump(&c->events));
    return NULL;
}
static void check_events(Instance *app) {
    Client *c = &app->client;
    // An event may arrive in a later read than the matching response.
    request(c, "command.run", string_param("cmd", "split"), 0, 500);
    event(c, "event.paneFocusChanged");
    request(c, "command.run", string_param("cmd", "terminal"), 0, 500);
    CHECK(!strcmp(text(event(c, "event.modeChanged"), "mode"), "TERMINAL"));
    request(c, "command.run", string_param("cmd", "close"), 0, 500);
    CHECK(!strcmp(text(event(c, "event.modeChanged"), "mode"), "NORMAL"));
    request(c, "command.run", string_param("cmd", "lua mep.notify('m3 test notification', 'warn')"), 0, 500);
    const JsonValue *notice = event(c, "event.notification");
    CHECK(!strcmp(text(notice, "level"), "warn"));
    CHECK(!strcmp(text(notice, "message"), "m3 test notification"));
    Client watcher = connect_client(app);
    call(c, "buffer.insertText", string_param("text", "watcher-test"));
    watcher.events = tjson_array();
    agent_test_drain_events(watcher.fd, &watcher.input, &watcher.events, 500);
    CHECK_CTX(watcher.events.len > 0, "idle watcher missed broadcast");
    disconnect(&watcher);
}
static void check_status(Client *c, const char *id, const char *expected) {
    const JsonValue *list = query(c, "session.listParticipants");
    for (size_t i = 0; i < tjson_len(list); i++) {
        const JsonValue *p = tjson_at(list, i);
        if (strcmp(text(p, "id"), id)) continue;
        CHECK(!strcmp(text(p, "status"), expected));
        return;
    }
    CHECK_CTX(false, "participant %s missing", id);
}
static const char *identify(Client *c, const char *name) {
    const char *id = text(call(c, "session.identify", string_param("name", name)), "participant_id");
    CHECK(*id);
    return id;
}
static void check_clients(Instance *app) {
    Client *a = &app->client, b = connect_client(app);
    const char *aid = identify(a, "Agent A");
    CHECK(strcmp(aid, identify(&b, "Agent B")));
    const JsonValue *cursor = tjson_get(query(a, "pane.get"), "cursor");
    int row = number(cursor, "row"), col = number(cursor, "col");
    reset_cursor(a);
    call(a, "buffer.insertText", string_param("text", "AAAA"));
    reset_cursor(&b);
    call(&b, "buffer.insertText", string_param("text", "BBBB"));
    CHECK(number(query(a, "cursor.get"), "col") == 4);
    CHECK(number(query(&b, "cursor.get"), "col") == 4);
    cursor = tjson_get(query(a, "pane.get"), "cursor");
    CHECK(number(cursor, "row") == row && number(cursor, "col") == col);
    int created = number(query(a, "buffer.create"), "buffer_id");
    call(a, "buffer.switch", number_param("buffer_id", created));
    CHECK(number(query(a, "cursor.get"), "buffer_id") == created);
    CHECK(number(query(a, "pane.get"), "buffer_id") != created);
    disconnect(&b);
    Client c = connect_client(app);
    Str id = str_from_cstr(identify(&c, "Agent C"));
    cursor = query(&c, "cursor.get");
    CHECK(number(cursor, "row") == 0 && number(cursor, "col") == 0);
    int readme = number(cursor, "buffer_id");
    const char *file = text(call(&c, "buffer.filename", number_param("buffer_id", readme)), "filename");
    CHECK(!strcmp(file, "README.md") || strstr(file, "/README.md"));
    call(&c, "buffer.insertText", string_param("text", "agent C was here"));
    cursor = query(&c, "cursor.get");
    CHECK(number(cursor, "col") == 16 && number(cursor, "buffer_id") == readme);
    check_status(&c, str_cstr(&id), "writing");
    call(&c, "session.setStatus", string_param("status", "thinking"));
    check_status(&c, str_cstr(&id), "thinking");
    call(&c, "session.setStatus", string_param("status", "awaiting_input"));
    call(&c, "session.setStatus", string_param("status", "done"));
    check_status(&c, str_cstr(&id), "done");
    request(&c, "session.setStatus", string_param("status", "not-a-real-status"), -32602, 0);
    str_free(&id);
    disconnect(&c);
}

// A client that never reads must not block sends to healthy clients.
static void check_stalled(Instance *app, const char *dir) {
    Client *c = &app->client, stalled = connect_client(app);
    Str tall = {0};
    for (int i = 0; i < 200; i++)
        str_appendf(&tall, "line %d\n", i);
    Str path = path_join(sv_from_cstr(dir), SV_LIT("tall.txt"));
    CHECK(fs_write_file(str_cstr(&path), str_view(&tall)));
    str_free(&tall);
    call(c, "file.open", string_param("path", str_cstr(&path)));
    const int moves = 1200;
    double worst = 0, total = 0;
    for (int i = 0; i < moves; i++) {
        double begin = agent_test_now();
        command(c, i % 2 ? "normal 150G" : "normal 10G");
        double ms = (agent_test_now() - begin) * 1000;
        if (ms > worst) worst = ms;
        total += ms;
        CHECK_CTX(ms < 100, "cursor move %d took %.2f ms with a stalled reader", i, ms);
    }
    fprintf(stderr, "stalled-client section: %d cursor moves, worst %.1fms, mean %.2fms\n", moves, worst,
            total / moves);
    request(c, "command.run", string_param("cmd", "normal 100G"), 0, 200);
    event(c, "event.cursorMoved");
    disconnect(&stalled);
    query(c, "session.info");
    CHECK(!unlink(str_cstr(&path)));
    str_free(&path);
}
static int pane_buffer(Client *c) {
    return number(query(c, "pane.get"), "buffer_id");
}
static const JsonValue *open_and_read(Client *c, const char *path) {
    call(c, "file.open", string_param("path", path));
    int id = pane_buffer(c);
    return tjson_get(call(c, "buffer.getLines", number_param("buffer_id", id)), "lines");
}
static size_t name_count(const JsonValue *list, const char *file) {
    size_t count = 0;
    for (size_t i = 0; i < tjson_len(list); i++)
        if (!strcmp(text(tjson_at(list, i), "filename"), file)) count++;
    return count;
}
static void lua_fs(Client *c, const char *op, const char *from, const char *to) {
    // All path components come from the private mkdtemp fixture below.
    Str cmd = {0};
    str_appendf(&cmd, "lua mep.%s('%s'", op, from);
    if (to) str_appendf(&cmd, ", '%s'", to);
    str_push(&cmd, ')');
    command(c, str_cstr(&cmd));
    str_free(&cmd);
}
static bool line_is(const JsonValue *lines, size_t i, const char *want) {
    const char *line = tjson_str(tjson_at(lines, i), NULL);
    return line && !strcmp(line, want);
}
static void check_files(Client *c, const char *dir) {
    Str base = path_join(sv_from_cstr(dir), SV_LIT("files"));
    CHECK(fs_mkdir(str_cstr(&base)));
    Str doomed = path_join(str_view(&base), SV_LIT("doomed.txt"));
    Str renamed = path_join(str_view(&base), SV_LIT("renamed.txt"));
    Str fresh = path_join(str_view(&base), SV_LIT("fresh.txt"));
    CHECK(agent_test_write_file(doomed.ptr, "old content\n"));
    CHECK(line_is(open_and_read(c, doomed.ptr), 0, "old content"));
    lua_fs(c, "fs_delete", doomed.ptr, NULL);
    CHECK(!fs_exists(doomed.ptr));
    lua_fs(c, "fs_create_file", doomed.ptr, NULL);
    const JsonValue *lines = open_and_read(c, doomed.ptr);
    CHECK(tjson_len(lines) == 1 && line_is(lines, 0, ""));
    CHECK(agent_test_write_file(doomed.ptr, "before rename\n"));
    command(c, "lua mep.buffer_delete(mep.current_buffer(), true)");
    CHECK(line_is(open_and_read(c, doomed.ptr), 0, "before rename"));
    int open_id = pane_buffer(c);
    command(c, "normal Ounsaved");
    lua_fs(c, "fs_rename", doomed.ptr, renamed.ptr);
    const JsonValue *names = query(c, "buffer.list");
    CHECK(name_count(names, renamed.ptr) && !name_count(names, doomed.ptr));
    CHECK(pane_buffer(c) == open_id);
    lines = open_and_read(c, renamed.ptr);
    CHECK(tjson_len(lines) == 2 && line_is(lines, 0, "unsaved") && line_is(lines, 1, "before rename"));
    CHECK(pane_buffer(c) == open_id);
    lua_fs(c, "fs_create_file", doomed.ptr, NULL);
    lines = open_and_read(c, doomed.ptr);
    CHECK(tjson_len(lines) == 1 && line_is(lines, 0, ""));
    // A stale buffer at the destination cannot hide the renamed buffer.
    open_and_read(c, fresh.ptr);
    lua_fs(c, "fs_rename", renamed.ptr, fresh.ptr);
    lines = open_and_read(c, fresh.ptr);
    CHECK(tjson_len(lines) == 2 && line_is(lines, 0, "unsaved"));
    CHECK(pane_buffer(c) == open_id);
    CHECK(name_count(query(c, "buffer.list"), fresh.ptr) == 1);
    Str rel = path_join(str_view(&base), SV_LIT("rel.txt")), sub = path_join(str_view(&base), SV_LIT("sub"));
    Str dest = path_join(str_view(&sub), SV_LIT("rel2.txt"));
    CHECK(agent_test_write_file(rel.ptr, "relative\n"));
    lua_fs(c, "chdir", base.ptr, NULL);
    open_and_read(c, "rel.txt");
    lua_fs(c, "fs_rename", rel.ptr, dest.ptr);
    CHECK(!fs_exists(dest.ptr));
    CHECK(fs_mkdir(sub.ptr));
    lua_fs(c, "fs_rename", rel.ptr, dest.ptr);
    names = query(c, "buffer.list");
    CHECK(name_count(names, "sub/rel2.txt") && !name_count(names, "rel.txt"));
    lua_fs(c, "chdir", dir, NULL);
    str_free(&rel);
    str_free(&sub);
    str_free(&dest);
    str_free(&doomed);
    str_free(&renamed);
    str_free(&fresh);
    str_free(&base);
}
static void git_check(const char *repo, const char *script) {
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        if (chdir(repo)) _exit(126);
        execl("/bin/sh", "sh", "-c", script, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
static void check_workspace(const char *exe, const char *dir) {
    Str repo = path_join(sv_from_cstr(dir), SV_LIT("repo"));
    CHECK(fs_mkdir(repo.ptr));
    git_check(repo.ptr, "git init -q && git config user.email t@t && git config user.name t && "
                        "echo hello > README.md && git add README.md && git commit -q -m init");
    Instance app = start(exe, repo.ptr);
    Client *c = &app.client;
    const JsonValue *info = query(c, "session.info");
    CHECK(!strcmp(text(info, "workspace"), "main"));
    CHECK(!strcmp(text(info, "workspace_root"), repo.ptr));
    bool git = false;
    for (int i = 0; i < 100 && !git; i++) {
        git = tjson_get_bool(tjson_at(query(c, "project.list"), 0), "is_git", false);
        if (!git) agent_test_sleep_ms(100);
    }
    CHECK_CTX(git, "project never detected as a git repo");
    CHECK(tjson_get_bool(call(c, "workspace.create", string_param("name", "feat-x")), "creating", false));
    bool ready = false;
    for (int i = 0; i < 200 && !ready; i++) {
        const JsonValue *list = query(c, "workspace.list");
        for (size_t j = 0; j < tjson_len(list); j++) {
            const JsonValue *w = tjson_at(list, j);
            if (!strcmp(text(w, "name"), "feat-x") && !tjson_get_bool(w, "creating", true) &&
                tjson_get_bool(w, "active", false))
                ready = true;
        }
        if (!ready) agent_test_sleep_ms(100);
    }
    CHECK_CTX(ready, "git worktree add never completed");
    Str worktree = path_join(sv_from_cstr(dir), SV_LIT("repo.worktrees/feat-x"));
    CHECK(fs_is_dir(worktree.ptr));
    git_check(repo.ptr, "git worktree list | grep -q feat-x");
    info = query(c, "session.info");
    CHECK(!strcmp(text(info, "workspace"), "feat-x"));
    CHECK(!strcmp(text(info, "branch"), "feat-x"));
    CHECK(!strcmp(text(info, "cwd"), worktree.ptr));
    call(c, "file.open", string_param("path", "README.md"));
    const JsonValue *scoped = query(c, "buffer.list");
    CHECK(name_count(scoped, "README.md") == 1);
    size_t count = tjson_len(scoped);
    CHECK(tjson_len(call(c, "buffer.list", string_param("workspace", "all"))) >= count);
    const JsonValue *projects = tjson_get(query(c, "state.dump"), "projects");
    CHECK(tjson_len(projects) == 1);
    const JsonValue *ws = tjson_get(tjson_at(projects, 0), "workspaces");
    CHECK(tjson_len(ws) == 2);
    CHECK(!strcmp(text(tjson_at(ws, 0), "name"), "main"));
    CHECK(!strcmp(text(tjson_at(ws, 1), "name"), "feat-x"));
    CHECK(tjson_len(tjson_get(tjson_at(ws, 1), "tabs")) >= 1);
    call(c, "workspace.switch", string_param("name", "main"));
    CHECK_CTX(!name_count(query(c, "buffer.list"), "README.md"), "feat-x README leaked into main");
    call(c, "workspace.delete", string_param("name", "feat-x"));
    bool removed = false;
    for (int i = 0; i < 200 && !removed; i++) {
        removed = tjson_len(query(c, "workspace.list")) == 1;
        if (!removed) agent_test_sleep_ms(100);
    }
    CHECK(removed && !fs_exists(worktree.ptr));
    git_check(repo.ptr, "git branch --list feat-x | grep -q feat-x");
    stop(&app);
    str_free(&worktree);
    str_free(&repo);
}
int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: mep-agent-rpc-test /path/to/mep\n");
        return 2;
    }
    Str exe = {0}, dir = {0};
    CHECK(fs_realpath(argv[1], &exe));
    char name[] = "/tmp/mep-agent-rpc-XXXXXX";
    CHECK(mkdtemp(name));
    CHECK(fs_realpath(name, &dir));
    Str readme = path_join(str_view(&dir), SV_LIT("README.md"));
    CHECK(agent_test_write_file(readme.ptr, "test\n"));
    str_free(&readme);
    Instance app = start(exe.ptr, dir.ptr);
    check_basics(&app.client);
    check_dump(&app.client);
    check_events(&app);
    check_clients(&app);
    check_stalled(&app, dir.ptr);
    check_files(&app.client, dir.ptr);
    stop(&app);
    check_workspace(exe.ptr, dir.ptr);
    CHECK(fs_remove_all(dir.ptr));
    str_free(&dir);
    str_free(&exe);
    puts("agent_rpc_test passed");
    return 0;
}
