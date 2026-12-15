// mep-session-restore-test: end-to-end cover for the session restore half
// of WORKSPACES_PLAN.md Phase 10 -- the thing no windowless test can reach,
// because a restored layout only exists in a *second* process that read the
// first one's session file. Builds a distinctive layout in one real mep
// (splits, a file per pane, a background buffer tab, a moved cursor, the
// file tree, a terminal), saves it, kills that mep, launches another on the
// same project with mep.opt.restore_layouts on, and asserts the split tree
// came back the same shape with the same files -- then that a default open
// (the option off) ignores the saved layout for tree/readme/terminal, and
// that a corrupted saved tree makes the next restoring launch fall back to
// the default layout instead of a half-built one.
//
// Same live-display requirement (and the same CHECK()-never-assert()
// reasoning) as mep-agent-rpc-test, whose harness this shares. Every mep it
// spawns is pointed at a throwaway $XDG_DATA_HOME, so the real per-user
// session files are never read or written -- what `--no-session` does for
// the other live tests, which this one cannot use since the session file is
// the whole subject.
//
// Usage: mep-session-restore-test /path/to/mep

#include "agent_rpc_test_harness.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/fs.h"
#include "persist.h"
#include "workspace_git.h"

// Every mep this test has spawned and not yet reaped. A failing CHECK ends
// the process through abort(), which runs no atexit handler, so without
// this a failure orphans a live mep window that also keeps the test's stdout
// pipe open -- making a perfectly clear abort message look like a hang to
// whoever is watching. The SIGABRT handler below closes that gap.
enum { kMaxSpawned = 16 };
static pid_t g_spawned[kMaxSpawned];
static size_t g_nspawned;

static void kill_spawned_on_abort(int sig) {
    for (size_t i = 0; i < g_nspawned; i++) {
        if (g_spawned[i] > 0) kill(g_spawned[i], SIGKILL);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

// Where a spawned mep will put its agent socket and session files, given the
// throwaway data dir handed to it. Not agent_test_socket_path(), which
// resolves *this* process's environment.
static Str socket_path_in(const char *data_dir, pid_t pid) {
    return str_printf("%s/mep/agent-sockets/%ld.sock", data_dir, (long)pid);
}

// Spawns `mep --project <project>` with `XDG_DATA_HOME=<data_dir>` and waits
// for its agent socket, returning the pid and a connected fd.
// `restore_layouts` picks the init.lua it runs (XDG_CONFIG_HOME under
// data_dir, so the user's own init.lua never leaks in): opening a project
// only rebuilds saved panes with mep.opt.restore_layouts set.
static pid_t spawn_mep(const char *mep_path, const char *data_dir, const char *project, bool restore_layouts,
                       int *fd_out) {
    Str config_home = str_printf("%s%s", data_dir, restore_layouts ? "/config-restore" : "/config-default");
    Str config_mep = str_printf("%s/mep", str_cstr(&config_home));
    fs_mkdir_p(str_cstr(&config_mep));
    Str init = str_printf("%s/init.lua", str_cstr(&config_mep));
    agent_test_write_file(str_cstr(&init), restore_layouts ? "mep.opt.restore_layouts = true\n" : "");
    str_free(&init);
    str_free(&config_mep);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        // In the child only: the parent's own environment has to keep
        // pointing at the real data dir, since nothing here reads it but
        // everything else on this machine does.
        setenv("XDG_DATA_HOME", data_dir, 1);
        setenv("XDG_CONFIG_HOME", str_cstr(&config_home), 1);
        execl(mep_path, mep_path, "--project", project, (char *)NULL);
        _exit(127);  // execl only returns on failure
    }
    str_free(&config_home);
    if (g_nspawned < kMaxSpawned) g_spawned[g_nspawned++] = pid;
    Str socket_path = socket_path_in(data_dir, pid);
    const int fd = agent_test_wait_connect(str_cstr(&socket_path), 200);
    // Recorded before the socket wait's own CHECK, so a mep that starts but
    // never binds is cleaned up too.
    *fd_out = fd;
    CHECK_CTX(fd >= 0, "mep never bound its agent socket at %s within 20s", str_cstr(&socket_path));
    str_free(&socket_path);
    return pid;
}

// SIGKILL, not the `qa!` mep-agent-rpc-test uses: the layout under test has
// already been written by an explicit `:wssave`, and a clean quit would
// write it again from whatever state these assertions left behind.
static void kill_mep(pid_t pid, int fd) {
    close(fd);
    kill(pid, SIGKILL);
    int status = 0;
    waitpid(pid, &status, 0);
    size_t kept = 0;
    for (size_t i = 0; i < g_nspawned; i++) {
        if (g_spawned[i] != pid) g_spawned[kept++] = g_spawned[i];
    }
    g_nspawned = kept;
}

static int g_fd = -1;
static Str g_buf;

// One request's `result` (null when it has none). Frees `params`.
static JsonValue call_result(int id, const char *method, JsonValue params) {
    JsonValue r;
    json_init(&r);
    agent_test_call(g_fd, id, method, &params, &g_buf, NULL, &r);
    JsonValue result = tjson_take(&r, "result");
    json_free(&r);
    json_free(&params);
    return result;
}

static void call_ignore(int id, const char *method, JsonValue params) {
    JsonValue r = call_result(id, method, params);
    json_free(&r);
}

static JsonValue cmd_params(const char *cmd) {
    JsonValue p = tjson_object();
    tjson_set_str(&p, "cmd", cmd);
    return p;
}

// The one workspace of the one project in a state.dump result (a copy).
static JsonValue only_workspace(const JsonValue *dump) {
    const JsonValue *projects = tjson_get(dump, "projects");
    CHECK_CTX(tjson_len(projects) >= 1, "state.dump=[%s]", tjson_dump(dump));
    const JsonValue *workspaces = tjson_get(tjson_at(projects, 0), "workspaces");
    CHECK_CTX(tjson_len(workspaces) >= 1, "state.dump=[%s]", tjson_dump(dump));
    JsonValue out;
    json_init(&out);
    json_copy(&out, tjson_at(workspaces, 0));
    return out;
}

// only_workspace() of a fresh state.dump.
static JsonValue dump_workspace(int id) {
    JsonValue dump = call_result(id, "state.dump", tjson_object());
    JsonValue ws = only_workspace(&dump);
    json_free(&dump);
    return ws;
}

// The root of a workspace's first tab.
static const JsonValue *first_root(const JsonValue *workspace) {
    return tjson_get(tjson_at(tjson_get(workspace, "tabs"), 0), "root");
}

// A split tree flattened to "<dir>(<child>,<child>)" / "leaf" so a whole
// layout's shape can be compared in one CHECK, with a readable failure.
static void tree_shape_into(const JsonValue *node, Str *out) {
    if (strcmp(tjson_get_str(node, "dir", ""), "leaf") == 0) {
        str_append_cstr(out, "leaf");
        return;
    }
    str_append_cstr(out, tjson_get_str(node, "dir", ""));
    str_push(out, '(');
    const JsonValue *children = tjson_get(node, "children");
    for (size_t i = 0; i < tjson_len(children); i++) {
        if (i) str_push(out, ',');
        tree_shape_into(tjson_at(children, i), out);
    }
    str_push(out, ')');
}

static Str tree_shape(const JsonValue *node) {
    Str out = STR_INIT;
    tree_shape_into(node, &out);
    return out;
}

// Every leaf's pane, left to right, appended to the array `out` (copies).
static void collect_leaves(const JsonValue *node, JsonValue *out) {
    if (strcmp(tjson_get_str(node, "dir", ""), "leaf") == 0) {
        JsonValue pane;
        json_init(&pane);
        json_copy(&pane, tjson_get(node, "pane"));
        tjson_push(out, pane);
        return;
    }
    const JsonValue *children = tjson_get(node, "children");
    for (size_t i = 0; i < tjson_len(children); i++) collect_leaves(tjson_at(children, i), out);
}

// Buffer id -> filename, as buffer.list (workspace "all") reports them: a
// later entry with the same id replaces an earlier one.
typedef struct BufferName {
    int id;
    Str name;
} BufferName;

typedef struct BufferNames {
    BufferName *items;
    size_t len;
} BufferNames;

// Maps the buffer ids of a state.dump to their filenames, so a restored
// pane can be identified by the file it shows (its *id* is deliberately
// fresh each run -- see Tab::id's comment).
static BufferNames buffer_names(int id) {
    JsonValue params = tjson_object();
    tjson_set_str(&params, "workspace", "all");
    JsonValue list = call_result(id, "buffer.list", params);
    BufferNames names = {NULL, 0};
    names.items = calloc(tjson_len(&list) + 1, sizeof *names.items);
    CHECK(names.items != NULL);
    for (size_t i = 0; i < tjson_len(&list); i++) {
        const JsonValue *buffer = tjson_at(&list, i);
        const int bid = tjson_get_int(buffer, "id", -1);
        const char *filename = tjson_get_str(buffer, "filename", "");
        size_t k = 0;
        while (k < names.len && names.items[k].id != bid) k++;
        if (k == names.len) {
            names.items[names.len].id = bid;
            names.len++;
        }
        str_set(&names.items[k].name, sv_from_cstr(filename));
    }
    json_free(&list);
    return names;
}

static void buffer_names_free(BufferNames *names) {
    for (size_t i = 0; i < names->len; i++) str_free(&names->items[i].name);
    free(names->items);
    names->items = NULL;
    names->len = 0;
}

static const Str *buffer_name(const BufferNames *names, int id) {
    for (size_t i = 0; i < names->len; i++) {
        if (names->items[i].id == id) return &names->items[i].name;
    }
    return NULL;
}

// The cursor row the session file records for the leaf whose saved `buffer`
// path ends in `suffix`, or -1. Read from the file rather than from a
// state.dump so the restore assertions compare against what was actually
// persisted: these tests run against a live display, where a stray keystroke
// or wheel event from whoever is at the machine can nudge a pane between the
// save and the next dump, and that must fail as "the save went wrong" rather
// than as "the restore came back wrong".
static int saved_cursor_row_walk(const JsonValue *node, const char *suffix) {
    if (strcmp(tjson_get_str(node, "dir", ""), "leaf") != 0) {
        const JsonValue *children = tjson_get(node, "children");
        for (size_t i = 0; i < tjson_len(children); i++) {
            const int found = saved_cursor_row_walk(tjson_at(children, i), suffix);
            if (found >= 0) return found;
        }
        return -1;
    }
    const JsonValue *pane = tjson_get(node, "pane");
    if (!sv_ends_with(sv_from_cstr(tjson_get_str(pane, "buffer", "")), sv_from_cstr(suffix))) return -1;
    const JsonValue *cursor = tjson_get(pane, "cursor");
    return tjson_len(cursor) == 2 ? tjson_int(tjson_at(cursor, 0), -1) : -1;
}

static int saved_cursor_row(const JsonValue *doc, const char *suffix) {
    const JsonValue *workspaces = tjson_get(doc, "workspaces");
    if (tjson_len(workspaces) == 0) return -1;
    const JsonValue *tabs = tjson_get(tjson_at(workspaces, 0), "tabs");
    if (tjson_len(tabs) == 0) return -1;
    return saved_cursor_row_walk(tjson_get(tjson_at(tabs, 0), "root"), suffix);
}

// The basename of the file a pane shows: "" for a terminal or an unnamed
// scratch buffer, which is what distinguishes a pane whose file went away.
static StrView pane_file(const JsonValue *pane, const BufferNames *names) {
    const Str *name = buffer_name(names, tjson_get_int(pane, "buffer_id", -1));
    if (!name) return sv_from_cstr("");
    return path_basename(str_view(name));
}

// Whether any of `leaves` shows a file called `basename`.
static bool shows_file(const JsonValue *leaves, const BufferNames *names, const char *basename) {
    bool found = false;
    for (size_t i = 0; i < tjson_len(leaves); i++) {
        if (sv_eq_cstr(pane_file(tjson_at(leaves, i), names), basename)) found = true;
    }
    return found;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: mep-session-restore-test /path/to/mep\n");
        return 2;
    }
    const char *mep_path = argv[1];
    signal(SIGABRT, kill_spawned_on_abort);

    // Short paths on purpose: a Unix-domain socket address is capped at ~108
    // bytes, and the agent socket lives at $XDG_DATA_HOME/mep/agent-sockets/
    // <pid>.sock -- a deep mkdtemp under a long TMPDIR overflows it, and mep
    // then starts fine but with no socket for this test to drive.
    char data_template[] = "/tmp/mep-sess-d-XXXXXX";
    char project_template[] = "/tmp/mep-sess-p-XXXXXX";
    const char *data_dir = mkdtemp(data_template);
    const char *project_dir = mkdtemp(project_template);
    CHECK(data_dir != NULL && project_dir != NULL);
    const char *data = data_dir;
    const char *project = project_dir;

    {
        Str readme = str_printf("%s/README.md", project);
        agent_test_write_file(str_cstr(&readme), "alpha\nbeta\ngamma\ndelta\nepsilon\nzeta\neta\ntheta\n");
        Str notes = str_printf("%s/notes.txt", project);
        agent_test_write_file(str_cstr(&notes), "one\ntwo\nthree\n");
        Str script = str_printf("%s/script.py", project);
        agent_test_write_file(str_cstr(&script), "x = 1\n");
        str_free(&readme);
        str_free(&notes);
        str_free(&script);
    }

    Str project_canon = STR_INIT;
    if (!fs_realpath(project, &project_canon)) str_clear(&project_canon);
    Str data_mep = str_printf("%s/mep", data);
    Str state_file = workspace_state_path(str_view(&data_mep), str_view(&project_canon));
    str_free(&data_mep);

    // --- First run: build a layout worth restoring, and save it -------------
    pid_t pid = spawn_mep(mep_path, data, project, /*restore_layouts=*/false, &g_fd);

    // Whatever mep.project_default_layout built (a file-tree pane, a pane on
    // the readme, a terminal) is the starting point; this splits the readme
    // pane so the saved tree is deeper than any default layout can be, which
    // is what makes "the default layout was applied instead" detectable.
    JsonValue first = dump_workspace(1);
    CHECK_CTX(tjson_len(tjson_get(&first, "tabs")) == 1, "expected one tab at startup, got [%s]", tjson_dump(&first));
    Str first_shape = tree_shape(first_root(&first));
    JsonValue start_leaves = tjson_array();
    collect_leaves(first_root(&first), &start_leaves);
    BufferNames start_names = buffer_names(2);
    int readme_pane = -1;
    for (size_t i = 0; i < tjson_len(&start_leaves); i++) {
        const JsonValue *pane = tjson_at(&start_leaves, i);
        if (sv_eq_cstr(pane_file(pane, &start_names), "README.md")) readme_pane = tjson_get_int(pane, "id", -1);
    }
    CHECK_CTX(readme_pane >= 0, "no pane showing README.md in the default layout");
    json_free(&start_leaves);
    buffer_names_free(&start_names);
    json_free(&first);

    JsonValue focus = tjson_object();
    tjson_set_int(&focus, "pane_id", readme_pane);
    call_ignore(3, "pane.focus", focus);
    JsonValue split = tjson_object();
    tjson_set_str(&split, "dir", "vertical");
    tjson_set_str(&split, "file", "notes.txt");
    call_ignore(4, "pane.split", split);
    // A second buffer tab in the new pane, so the restore has one to put
    // back: mep.pane_open adds a tab rather than replacing the pane's buffer
    // (which is what `:e` does), and leaves the newly added one showing.
    call_ignore(5, "command.run", cmd_params("lua mep.pane_open('script.py')"));
    // A real cursor move, last of all: `:6` is an ex line address, unlike
    // cursor.set, which moves this *connection's* agent cursor and not the
    // pane's (see EnsureConnCursorInitialized).
    focus = tjson_object();
    tjson_set_int(&focus, "pane_id", readme_pane);
    call_ignore(6, "pane.focus", focus);
    call_ignore(7, "command.run", cmd_params("6"));

    call_ignore(8, "command.run", cmd_params("wssave"));
    CHECK_CTX(fs_exists(str_cstr(&state_file)), ":wssave wrote no session file at %s", str_cstr(&state_file));

    JsonValue saved = dump_workspace(9);
    Str saved_shape = tree_shape(first_root(&saved));
    JsonValue saved_leaves = tjson_array();
    collect_leaves(first_root(&saved), &saved_leaves);
    BufferNames saved_names = buffer_names(10);
    StrList saved_files = {0};
    for (size_t i = 0; i < tjson_len(&saved_leaves); i++)
        strlist_push(&saved_files, pane_file(tjson_at(&saved_leaves, i), &saved_names));
    json_free(&saved_leaves);
    buffer_names_free(&saved_names);
    json_free(&saved);
    // The split really did deepen the tree past what the default layout
    // builds, or the comparison below proves nothing.
    CHECK_CTX(!sv_eq(str_view(&saved_shape), str_view(&first_shape)), "the split didn't change the tree shape: %s", str_cstr(&saved_shape));
    // What the file itself holds is the contract the restore has to honour.
    JsonValue saved_doc;
    json_init(&saved_doc);
    CHECK_CTX(persist_read_json_file(str_cstr(&state_file), &saved_doc), "could not read back %s",
              str_cstr(&state_file));
    const int saved_row = saved_cursor_row(&saved_doc, "README.md");
    json_free(&saved_doc);
    CHECK_CTX(saved_row == 5,
              "`:6` should have saved the readme cursor on row 5, got %d"
              " (a stray keystroke into the test's mep window would do this)",
              saved_row);
    kill_mep(pid, g_fd);

    // --- Second run: the same layout, rebuilt from that file ---------------
    pid = spawn_mep(mep_path, data, project, /*restore_layouts=*/true, &g_fd);
    JsonValue restored = dump_workspace(1);
    CHECK_CTX(tjson_len(tjson_get(&restored, "tabs")) == 1, "restored=[%s]", tjson_dump(&restored));
    {
        Str shape = tree_shape(first_root(&restored));
        CHECK_CTX(sv_eq(str_view(&shape), str_view(&saved_shape)), "restored tree shape [%s] != saved [%s]", str_cstr(&shape),
                  str_cstr(&saved_shape));
        str_free(&shape);
    }

    JsonValue restored_leaves = tjson_array();
    collect_leaves(first_root(&restored), &restored_leaves);
    BufferNames restored_names = buffer_names(2);
    bool same_files = tjson_len(&restored_leaves) == saved_files.len;
    for (size_t i = 0; same_files && i < saved_files.len; i++) {
        if (!sv_eq(pane_file(tjson_at(&restored_leaves, i), &restored_names), str_view(&saved_files.items[i])))
            same_files = false;
    }
    CHECK_CTX(same_files, "restored files differ from saved; restored one pane per saved pane but "
                          "showing different buffers");
    // The file tree pane came back once, not twice: its saved path is a
    // directory, and letting LoadFile hand that to the on_directory_open
    // hook mid-rebuild used to add a second tree pane beside the restored
    // one (hence Editor::DirectoryPaneBuffer).
    int tree_panes = 0;
    for (size_t i = 0; i < tjson_len(&restored_leaves); i++) {
        const Str *name = buffer_name(&restored_names, tjson_get_int(tjson_at(&restored_leaves, i), "buffer_id", -1));
        if (name && sv_eq(str_view(name), str_view(&project_canon))) tree_panes++;
    }
    CHECK_CTX(tree_panes == 1, "expected exactly one file-tree pane after restore, got %d", tree_panes);
    // The cursor, and the background buffer tab (as a buffer that is open
    // without any pane showing it).
    int restored_cursor_row = -1;
    for (size_t i = 0; i < tjson_len(&restored_leaves); i++) {
        const JsonValue *pane = tjson_at(&restored_leaves, i);
        if (sv_eq_cstr(pane_file(pane, &restored_names), "README.md"))
            restored_cursor_row = tjson_get_int(tjson_get(pane, "cursor"), "row", -1);
    }
    CHECK_CTX(restored_cursor_row == saved_row, "readme cursor came back on row %d, saved as row %d",
              restored_cursor_row, saved_row);
    bool notes_open = false;
    for (size_t i = 0; i < restored_names.len; i++) {
        if (sv_eq_cstr(path_basename(str_view(&restored_names.items[i].name)), "notes.txt")) notes_open = true;
    }
    CHECK_CTX(notes_open, "notes.txt was a background buffer tab and should be open after restore");
    // Nothing shows a leftover placeholder: every restored pane is either on
    // a real file, the tree, or a terminal, and the throwaway empty buffers
    // the rebuild used were retired (Editor::ApplyPaneRestore).
    int unnamed_buffers = 0;
    for (size_t i = 0; i < restored_names.len; i++) {
        if (restored_names.items[i].name.len == 0) unnamed_buffers++;
    }
    CHECK_CTX(unnamed_buffers <= 1, "restore left %d unnamed buffers behind (expected at most the one terminal)",
              unnamed_buffers);
    json_free(&restored_leaves);
    buffer_names_free(&restored_names);
    json_free(&restored);
    kill_mep(pid, g_fd);

    // --- Default open: the saved layout is ignored ---------------------------
    // Without mep.opt.restore_layouts, opening the project lays it out fresh
    // (tree, readme, terminal) even though a deeper layout is saved.
    pid = spawn_mep(mep_path, data, project, /*restore_layouts=*/false, &g_fd);
    JsonValue fresh = dump_workspace(1);
    Str fresh_shape = tree_shape(first_root(&fresh));
    CHECK_CTX(sv_eq(str_view(&fresh_shape), str_view(&first_shape)), "opening a project should apply the default layout, got [%s]",
              str_cstr(&fresh_shape));
    JsonValue fresh_leaves = tjson_array();
    collect_leaves(first_root(&fresh), &fresh_leaves);
    BufferNames fresh_names = buffer_names(2);
    CHECK_CTX(shows_file(&fresh_leaves, &fresh_names, "README.md"), "the default layout should have opened README.md");
    json_free(&fresh_leaves);
    buffer_names_free(&fresh_names);
    json_free(&fresh);
    str_free(&fresh_shape);
    kill_mep(pid, g_fd);

    // --- Third run: an invalid saved tree falls back to the default layout --
    // A split with no children: valid JSON, not a layout (see
    // ValidWorkspaceStateTree), which is exactly the case that must not be
    // rebuilt half-way.
    {
        JsonValue doc;
        json_init(&doc);
        CHECK(persist_read_json_file(str_cstr(&state_file), &doc));
        JsonValue *workspaces = json_object_set(&doc, SV_LIT("workspaces"));
        CHECK(workspaces->type == JSON_ARRAY && workspaces->len > 0);
        JsonValue *tabs = json_object_set(&workspaces->items[0], SV_LIT("tabs"));
        CHECK(tabs->type == JSON_ARRAY && tabs->len > 0);
        JsonValue *root = json_object_set(&tabs->items[0], SV_LIT("root"));
        // Whatever the root is, make it a childless split.
        json_free(root);
        *root = tjson_object();
        tjson_set_str(root, "dir", "horizontal");
        tjson_set(root, "children", tjson_array());
        CHECK(persist_write_json_file(str_cstr(&state_file), &doc));
        json_free(&doc);
    }
    pid = spawn_mep(mep_path, data, project, /*restore_layouts=*/true, &g_fd);
    JsonValue fallback = dump_workspace(1);
    Str fallback_shape = tree_shape(first_root(&fallback));
    CHECK_CTX(sv_eq(str_view(&fallback_shape), str_view(&first_shape)),
              "a malformed saved tree should fall back to the default layout, got [%s]", str_cstr(&fallback_shape));
    JsonValue fallback_leaves = tjson_array();
    collect_leaves(first_root(&fallback), &fallback_leaves);
    BufferNames fallback_names = buffer_names(2);
    CHECK_CTX(shows_file(&fallback_leaves, &fallback_names, "README.md"),
              "the default layout should have opened README.md");
    json_free(&fallback_leaves);
    buffer_names_free(&fallback_names);
    json_free(&fallback);
    str_free(&fallback_shape);
    kill_mep(pid, g_fd);

    fs_remove_all(data);
    fs_remove_all(project);
    printf("session_restore_test passed\n");
    strlist_free(&saved_files);
    str_free(&saved_shape);
    str_free(&first_shape);
    str_free(&state_file);
    str_free(&project_canon);
    str_free(&g_buf);
    return 0;
}
