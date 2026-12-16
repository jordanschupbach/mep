// Windowless workspace worktree, layout, and persistence tests.
#define _POSIX_C_SOURCE 200809L
#include "workspace_git.h"
#include "persist.h"
#include "base/fs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void check_failed(const char *expr, int line) {
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(cond) ((cond) ? (void)0 : check_failed(#cond, __LINE__))

static bool str_equals_and_free(Str value, const char *expected) {
    bool equal = sv_eq_cstr(str_view(&value), expected);
    str_free(&value);
    return equal;
}

static bool no_worktrees(StrView input) {
    WorkspaceWorktrees entries = {0};
    workspace_parse_worktree_list(input, &entries);
    bool empty = entries.len == 0;
    workspace_worktrees_free(&entries);
    return empty;
}

static void test_worktrees(void) {
    // --- ValidWorkspaceName ------------------------------------------------
    CHECK(workspace_valid_name(SV_LIT("main")));
    CHECK(workspace_valid_name(SV_LIT("feat-login_2.0")));
    CHECK(!workspace_valid_name(SV_LIT("")));
    CHECK(!workspace_valid_name(SV_LIT(".hidden")));
    CHECK(!workspace_valid_name(SV_LIT("-flag")));
    CHECK(!workspace_valid_name(SV_LIT("a..b")));
    CHECK(!workspace_valid_name(SV_LIT("x.lock")));
    CHECK(!workspace_valid_name(SV_LIT("has space")));
    CHECK(!workspace_valid_name(SV_LIT("slash/y")));
    CHECK(!workspace_valid_name(SV_LIT("caret^")));

    // --- DeriveWorktreeDir --------------------------------------------------
    CHECK(str_equals_and_free(workspace_derive_worktree_dir(SV_LIT("/home/u/src/mep"), SV_LIT("feat"), SV_LIT("")), "/home/u/src/mep.worktrees/feat"));
    CHECK(str_equals_and_free(workspace_derive_worktree_dir(SV_LIT("/home/u/src/mep"), SV_LIT("feat"), SV_LIT("")), "/home/u/src/mep.worktrees/feat"));
    // Absolute override.
    CHECK(str_equals_and_free(workspace_derive_worktree_dir(SV_LIT("/home/u/src/mep"), SV_LIT("feat"), SV_LIT("/tmp/wt")), "/tmp/wt/feat"));
    // Relative override is taken relative to the project root (and
    // normalised).
    CHECK(str_equals_and_free(workspace_derive_worktree_dir(SV_LIT("/home/u/src/mep"), SV_LIT("feat"), SV_LIT(".worktrees")), "/home/u/src/mep/.worktrees/feat"));
    CHECK(str_equals_and_free(workspace_derive_worktree_dir(SV_LIT("/home/u/src/mep"), SV_LIT("feat"), SV_LIT("../wt/./x")), "/home/u/src/wt/x/feat"));
    // Root "/" has no basename to derive from.
    CHECK(str_equals_and_free(workspace_derive_worktree_dir(SV_LIT("/"), SV_LIT("feat"), SV_LIT("")), "/repo.worktrees/feat"));

    // --- ParseWorktreeList --------------------------------------------------
    {
        const char *porcelain =
            "worktree /home/u/src/mep\n"
            "HEAD 0123456789abcdef0123456789abcdef01234567\n"
            "branch refs/heads/main\n"
            "\n"
            "worktree /home/u/src/mep.worktrees/feat\n"
            "HEAD 89abcdef0123456789abcdef0123456789abcdef\n"
            "branch refs/heads/feat\n"
            "locked\n"
            "\n"
            "worktree /home/u/src/detached\n"
            "HEAD fedcba9876543210fedcba9876543210fedcba98\n"
            "detached\n"
            "\n"
            "worktree /home/u/src/gone\n"
            "HEAD 1111111111111111111111111111111111111111\n"
            "branch refs/heads/gone\n"
            "prunable gitdir file points to non-existent location\n"
            "\n"
            "worktree /srv/bare.git\n"
            "bare\n"
            "\n";
        WorkspaceWorktrees entries = {0};
        workspace_parse_worktree_list(sv_from_cstr(porcelain), &entries);
        CHECK(entries.len == 5);
        CHECK(sv_eq_cstr(str_view(&entries.items[0].path), "/home/u/src/mep"));
        CHECK(sv_eq_cstr(str_view(&entries.items[0].branch), "main"));
        CHECK(sv_eq_cstr(str_view(&entries.items[0].head), "0123456789abcdef0123456789abcdef01234567"));
        CHECK(!entries.items[0].detached && !entries.items[0].bare && !entries.items[0].prunable && !entries.items[0].locked);
        CHECK(sv_eq_cstr(str_view(&entries.items[1].path), "/home/u/src/mep.worktrees/feat"));
        CHECK(sv_eq_cstr(str_view(&entries.items[1].branch), "feat"));
        CHECK(entries.items[1].locked);
        CHECK(entries.items[2].detached);
        CHECK(entries.items[2].branch.len == 0);
        CHECK(sv_eq_cstr(str_view(&entries.items[2].head), "fedcba9876543210fedcba9876543210fedcba98"));
        CHECK(entries.items[3].prunable);
        CHECK(sv_eq_cstr(str_view(&entries.items[3].branch), "gone"));
        CHECK(entries.items[4].bare);
        CHECK(entries.items[4].head.len == 0);
        workspace_worktrees_free(&entries);
    }
    // No trailing blank line, CRLF, and a missing separator between stanzas.
    {
        WorkspaceWorktrees entries = {0};
        workspace_parse_worktree_list(SV_LIT("worktree /a\r\nHEAD abc\r\nbranch refs/heads/x\r\nworktree /b\nbare"), &entries);
        CHECK(entries.len == 2);
        CHECK(sv_eq_cstr(str_view(&entries.items[0].path), "/a") && sv_eq_cstr(str_view(&entries.items[0].branch), "x") && sv_eq_cstr(str_view(&entries.items[0].head), "abc"));
        CHECK(sv_eq_cstr(str_view(&entries.items[1].path), "/b") && entries.items[1].bare);
        workspace_worktrees_free(&entries);
    }
    CHECK(no_worktrees(SV_LIT("")));
    CHECK(no_worktrees(SV_LIT("\n\n")));
    CHECK(no_worktrees(SV_LIT("HEAD abc\nbranch refs/heads/x\n")));  // stanza without `worktree`

    // --- ProjectSlug / ProjectHash / WorkspaceStatePath ----------------------
    CHECK(str_equals_and_free(workspace_project_slug(SV_LIT("/home/u/src/mep")), "mep"));
    CHECK(str_equals_and_free(workspace_project_slug(SV_LIT("/home/u/src/My Project!")), "my-project"));
    CHECK(str_equals_and_free(workspace_project_slug(SV_LIT("/")), "root"));
    CHECK(str_equals_and_free(workspace_project_slug(SV_LIT("/x/...")), "project"));
    Str hash = workspace_project_hash(SV_LIT("/home/u/src/mep"));
    Str same_hash = workspace_project_hash(SV_LIT("/home/u/src/mep"));
    Str other_hash = workspace_project_hash(SV_LIT("/home/u/work/mep"));
    CHECK(hash.len == 8);
    CHECK(sv_eq(str_view(&hash), str_view(&same_hash)));
    CHECK(!sv_eq(str_view(&hash), str_view(&other_hash)));
    str_free(&other_hash);
    str_free(&same_hash);
    str_free(&hash);

    Str path = workspace_state_path(SV_LIT("/data"), SV_LIT("/home/u/src/mep"));
    Str other = workspace_state_path(SV_LIT("/data"), SV_LIT("/home/u/work/mep"));
    const StrView prefix = SV_LIT("/data/workspaces/mep-");
    CHECK(!sv_eq(str_view(&path), str_view(&other)));
    CHECK(sv_starts_with(str_view(&path), prefix));
    CHECK(path.len == prefix.len + 8 + 5);
    str_free(&other);
    str_free(&path);
}

static const JsonValue *at(const JsonValue *array, size_t index) {
    CHECK(array && array->type == JSON_ARRAY && index < array->len);
    return &array->items[index];
}

static const JsonValue *member(const JsonValue *object, const char *key) {
    const JsonValue *value = json_object_get(object, sv_from_cstr(key));
    CHECK(value);
    return value;
}

static bool string_is(const JsonValue *value, const char *expected) {
    return value->type == JSON_STRING && sv_eq_cstr(str_view(&value->string), expected);
}

static double number(const JsonValue *value) {
    CHECK(value->type == JSON_NUMBER);
    return value->number;
}

static void test_session_round_trip(void) {
    // The V1 schema includes a missing pane file that restore must skip.
    StrView fixture = SV_LIT(
        "{\"version\":1,\"root\":\"/abs/project\",\"active_workspace\":\"feat-x\","
        "\"workspaces\":[{\"name\":\"feat-x\",\"root\":\"/abs/project.worktrees/feat-x\","
        "\"branch\":\"feat-x\",\"primary\":false,\"active_tab\":0,\"tabs\":[{"
        "\"active_pane\":3,\"root\":{\"dir\":\"horizontal\",\"children\":["
        "{\"dir\":\"leaf\",\"pane\":{\"id\":3,\"kind\":\"file\",\"buffer\":\"src/missing.cpp\","
        "\"cursor\":[12,4],\"scroll\":7,\"buffer_tabs\":[\"README.md\"]}},"
        "{\"dir\":\"leaf\",\"pane\":{\"id\":4,\"kind\":\"terminal\"}}],\"shares\":[0.7,0.3]}}]}]}");
    JsonValue doc = {0}, back = {0};
    CHECK(json_parse(fixture, &doc));
    char directory[] = "/tmp/mep-ws-json-XXXXXX";
    CHECK(mkdtemp(directory));
    Str path = path_join(sv_from_cstr(directory), SV_LIT("session.json"));
    CHECK(persist_write_json_file(str_cstr(&path), &doc));
    CHECK(persist_read_json_file(str_cstr(&path), &back));
    CHECK(number(member(&back, "version")) == 1);
    CHECK(string_is(member(&back, "active_workspace"), "feat-x"));

    const JsonValue *workspace = at(member(&back, "workspaces"), 0);
    CHECK(string_is(member(workspace, "name"), "feat-x"));
    const JsonValue *primary = member(workspace, "primary");
    CHECK(primary->type == JSON_BOOL && !primary->boolean);
    const JsonValue *tab = at(member(workspace, "tabs"), 0);
    const JsonValue *root = member(tab, "root");
    CHECK(string_is(member(root, "dir"), "horizontal"));
    const JsonValue *children = member(root, "children");
    CHECK(json_size(children) == 2);
    double share = number(at(member(root, "shares"), 0));
    CHECK(share > 0.69 && share < 0.71);
    const JsonValue *pane = member(at(children, 0), "pane");
    CHECK(string_is(member(pane, "kind"), "file"));
    CHECK(string_is(member(pane, "buffer"), "src/missing.cpp"));
    const JsonValue *cursor = member(pane, "cursor");
    CHECK(number(at(cursor, 0)) == 12 && number(at(cursor, 1)) == 4);
    CHECK(number(member(pane, "scroll")) == 7);
    CHECK(string_is(at(member(pane, "buffer_tabs"), 0), "README.md"));
    CHECK(string_is(member(member(at(children, 1), "pane"), "kind"), "terminal"));
    CHECK(number(member(tab, "active_pane")) == 3);
    CHECK(string_is(member(workspace, "root"), "/abs/project.worktrees/feat-x"));
    Str missing = path_join(str_view(&member(workspace, "root")->string), str_view(&member(pane, "buffer")->string));
    CHECK(!fs_exists(str_cstr(&missing)));

    CHECK(fs_write_file(str_cstr(&path), SV_LIT("{ this is not json")));
    JsonValue bad = {0};
    CHECK(!persist_read_json_file(str_cstr(&path), &bad));
    json_free(&bad);
    json_free(&back);
    json_free(&doc);
    str_free(&missing);
    str_free(&path);
    CHECK(fs_remove_all(directory));
}

#define PANE(kind) "{\"dir\":\"leaf\",\"pane\":{\"id\":1,\"kind\":\"" kind "\"}}"
#define FILE_PANE(path) "{\"dir\":\"leaf\",\"pane\":{\"id\":1,\"kind\":\"file\",\"buffer\":\"" path "\"}}"
#define SPLIT(dir, children, shares) "{\"dir\":\"" dir "\",\"children\":[" children "],\"shares\":" shares "}"
#define TAB(root) "{\"active_pane\":1,\"root\":" root "}"

typedef struct LayoutCase {
    const char *json;
    bool valid;
} LayoutCase;

static void check_layouts(const LayoutCase *cases, size_t count, bool (*validate)(const JsonValue *)) {
    for (size_t i = 0; i < count; i++) {
        JsonValue value = {0};
        CHECK(json_parse(sv_from_cstr(cases[i].json), &value));
        if (validate(&value) != cases[i].valid) {
            fprintf(stderr, "Unexpected layout validation result for %s\n", cases[i].json);
            abort();
        }
        json_free(&value);
    }
}

static void test_layout(void) {
    const LayoutCase trees[] = {
        {FILE_PANE("src/x.cpp"), true},
        {PANE("terminal"), true},
        {PANE("empty"), true},
        {PANE("file"), false},
        {PANE("sketch"), false},
        {"{\"dir\":\"diagonal\"}", false},
        {"{}", false},
        {"[]", false},
        {"{\"dir\":\"leaf\",\"pane\":\"nope\"}", false},
        {SPLIT("horizontal", FILE_PANE("a") "," PANE("terminal"), "[0.7,0.3]"), true},
        {SPLIT("vertical", FILE_PANE("a") "," SPLIT("horizontal", FILE_PANE("b") "," PANE("empty"), "[]"),
               "[0.45,0.55]"), true},
        // Stale-sized shares are dropped at restore time; they are valid.
        {SPLIT("horizontal", FILE_PANE("a") "," FILE_PANE("b"), "[1.0]"), true},
        {SPLIT("horizontal", FILE_PANE("a") "," FILE_PANE("b"), "[]"), true},
        {SPLIT("horizontal", "", "[]"), false},
        {SPLIT("vertical", FILE_PANE("a") "," PANE("file"), "[]"), false},
        {SPLIT("vertical", FILE_PANE("a") "," SPLIT("horizontal", PANE("bogus") "," FILE_PANE("b"), "[]"), "[]"), false},
        {SPLIT("horizontal", FILE_PANE("a"), "\"0.5\""), false},
        {"{\"dir\":\"horizontal\",\"children\":\"two\"}", false},
        {"{\"dir\":\"leaf\",\"pane\":{\"id\":1,\"kind\":\"file\",\"buffer\":\"a\",\"buffer_tabs\":\"README.md\"}}", false},
    };
    const LayoutCase tabs[] = {
        {"[" TAB(FILE_PANE("a")) "]", true},
        {"[" TAB(FILE_PANE("a")) "," TAB(SPLIT("horizontal", FILE_PANE("b") "," PANE("terminal"), "[]")) "]", true},
        {"[]", false},
        {"{}", false},
        {"[" TAB(PANE("file")) "]", false},
        {"[\"tab\"]", false},
        {"[{}]", false},
    };
    check_layouts(trees, sizeof trees / sizeof trees[0], workspace_valid_state_tree);
    check_layouts(tabs, sizeof tabs / sizeof tabs[0], workspace_valid_state_tabs);
}

static void test_window_state(void) {
    // --- Window geometry (persist.h) -----------------------------------------
    // The size mep reopens at. A bad value here is not cosmetic: restoring an
    // implausible one opens a window the user may not be able to resize out
    // of, which is what persist_valid_window_size exists to prevent on both the way out
    // and the way back in.
    {
        CHECK(persist_valid_window_size(1280, 720));
        CHECK(persist_valid_window_size(PERSIST_MIN_WINDOW_DIMENSION, PERSIST_MIN_WINDOW_DIMENSION));
        CHECK(persist_valid_window_size(PERSIST_MAX_WINDOW_DIMENSION, PERSIST_MAX_WINDOW_DIMENSION));
        // A window manager reports 0x0 for a window it has not mapped yet.
        CHECK(!persist_valid_window_size(0, 0));
        CHECK(!persist_valid_window_size(1280, 0));
        CHECK(!persist_valid_window_size(PERSIST_MIN_WINDOW_DIMENSION - 1, 720));
        CHECK(!persist_valid_window_size(1280, PERSIST_MIN_WINDOW_DIMENSION - 1));
        CHECK(!persist_valid_window_size(PERSIST_MAX_WINDOW_DIMENSION + 1, 720));
        CHECK(!persist_valid_window_size(-100, -100));

        // The zoom's own sanity range: a wide one, since ui_text.c's
        // ui_apply_font_size clamps to the real limits -- what this rejects is a
        // value that is not a font size at all.
        CHECK(persist_valid_font_size(33.75f));
        CHECK(persist_valid_font_size(0.5f));
        CHECK(persist_valid_font_size(PERSIST_MAX_FONT_SIZE));
        CHECK(!persist_valid_font_size(0.0f));
        CHECK(!persist_valid_font_size(-12.0f));
        CHECK(!persist_valid_font_size(PERSIST_MAX_FONT_SIZE + 1.0f));
        CHECK(!persist_valid_font_size(NAN));
        CHECK(!persist_valid_font_size(INFINITY));

        char tmpl[] = "/tmp/mep-window-XXXXXX";
        const char *dir = mkdtemp(tmpl);
        CHECK(dir != NULL);
        StrView data = sv_from_cstr(dir);
        Str path = persist_window_state_path(data);
        CHECK(str_equals_and_free(path_join(data, SV_LIT("window.json")), str_cstr(&path)));

        // Nothing saved yet -> "use the defaults", not an error.
        PersistWindowState loaded;
        CHECK(!persist_read_window_state(data, &loaded));

        // Round trip, both maximized states, zoom included.
        CHECK(persist_write_window_state(data, &(PersistWindowState){1280, 720, false, 33.75f}));
        CHECK(persist_read_window_state(data, &loaded));
        CHECK(loaded.width == 1280 && loaded.height == 720 && !loaded.maximized);
        CHECK(loaded.font_size > 33.7f && loaded.font_size < 33.8f);
        CHECK(persist_write_window_state(data, &(PersistWindowState){900, 500, true, 48.0f}));
        CHECK(persist_read_window_state(data, &loaded));
        // The size is the un-maximized one even when maximized is set: that
        // pair is the restore geometry, never the screen's own size.
        CHECK(loaded.width == 900 && loaded.height == 500 && loaded.maximized);
        CHECK(loaded.font_size > 47.9f && loaded.font_size < 48.1f);

        // An unusable zoom is omitted rather than blocking the size, and comes
        // back as 0 so the caller keeps its own default.
        CHECK(persist_write_window_state(data, &(PersistWindowState){1024, 768, false, 0.0f}));
        CHECK(persist_read_window_state(data, &loaded));
        CHECK(loaded.width == 1024 && loaded.height == 768);
        CHECK(loaded.font_size == 0.0f);
        // A file from a build that saved no zoom at all: same answer.
        CHECK(fs_write_file(str_cstr(&path), SV_LIT("{\"width\":1280,\"height\":800,\"maximized\":false}")));
        CHECK(persist_read_window_state(data, &loaded));
        CHECK(loaded.width == 1280 && loaded.height == 800 && loaded.font_size == 0.0f);
        // A corrupt zoom likewise does not cost the size.
        CHECK(fs_write_file(str_cstr(&path), SV_LIT("{\"width\":1280,\"height\":800,\"maximized\":false,\"font_size\":-4}")));
        CHECK(persist_read_window_state(data, &loaded));
        CHECK(loaded.width == 1280 && loaded.font_size == 0.0f);
        CHECK(persist_write_window_state(data, &(PersistWindowState){900, 500, true, 48.0f}));

        // An implausible size is refused on write rather than written and
        // then silently ignored on the way back in.
        CHECK(!persist_write_window_state(data, &(PersistWindowState){0, 0, false, 33.75f}));
        CHECK(!persist_write_window_state(data, &(PersistWindowState){10, 10, false, 33.75f}));
        // ...and the file the refused writes did not touch still reads back.
        CHECK(persist_read_window_state(data, &loaded));
        CHECK(loaded.width == 900 && loaded.height == 500);

        // A hand-edited or truncated file is "no saved geometry".
        CHECK(fs_write_file(str_cstr(&path), SV_LIT("{\"width\":12,\"height\":8,\"maximized\":false}")));
        CHECK(!persist_read_window_state(data, &loaded));
        CHECK(fs_write_file(str_cstr(&path), SV_LIT("{ not json")));
        CHECK(!persist_read_window_state(data, &loaded));
        CHECK(fs_write_file(str_cstr(&path), SV_LIT("[1,2,3]")));
        CHECK(!persist_read_window_state(data, &loaded));
        // A missing `maximized` defaults to "not maximized" rather than
        // failing the whole read -- the size is the part that matters.
        CHECK(fs_write_file(str_cstr(&path), SV_LIT("{\"width\":1024,\"height\":768}")));
        CHECK(persist_read_window_state(data, &loaded));
        CHECK(loaded.width == 1024 && loaded.height == 768 && !loaded.maximized);
        // `loaded` must be untouched by a failed read, so a caller that seeded
        // it with its defaults keeps them.
        CHECK(fs_write_file(str_cstr(&path), SV_LIT("{ not json")));
        CHECK(!persist_read_window_state(data, &loaded));
        CHECK(loaded.width == 1024 && loaded.height == 768);

        // No data directory (no $HOME/$XDG_DATA_HOME resolved) is not a path
        // to write to.
        CHECK(!persist_read_window_state(SV_LIT(""), &loaded));
        CHECK(!persist_write_window_state(SV_LIT(""), &(PersistWindowState){1280, 720, false, 33.75f}));
        CHECK(!persist_read_window_state(data, NULL));

        str_free(&path);
        CHECK(fs_remove_all(dir));
    }

}

int main(void) {
    test_worktrees();
    test_session_round_trip();
    test_layout();
    test_window_state();
    puts("workspace_test passed");
    return 0;
}
