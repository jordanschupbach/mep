// mep.git: the in-house git (src/git/) -- run (a background command, in
// house when supported, else the git CLI), supported, use_cli, toplevel,
// status and log.

#include "lua_bind_git_repo.h"

#include "base/str.h"
#include "editor_bridge.h"
#include "editor_notify.h"
#include "git/git.h"
#include "git/git_job.h"
#include "job.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The argv array at `idx`, "git" prepended unless it starts with it. Every
// element is checked (luaL_checkstring at -1) before anything is copied.
static void git_argv_from_table(lua_State *L, int idx, StrList *argv) {
    const lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        luaL_checkstring(L, -1);
        lua_pop(L, 1);
    }
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        strlist_push_cstr(argv, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    if (argv->len == 0 || strcmp(str_cstr(&argv->items[0]), "git") != 0) {
        strlist_push(argv, SV_LIT(""));
        for (size_t i = argv->len - 1; i > 0; i--) {
            Str t = argv->items[i];
            argv->items[i] = argv->items[i - 1];
            argv->items[i - 1] = t;
        }
        str_set(&argv->items[0], SV_LIT("git"));
    }
}

static StrView *git_argv_views(const StrList *argv) {
    StrView *v = (StrView *)malloc((argv->len ? argv->len : 1) * sizeof(StrView));
    for (size_t i = 0; i < argv->len; i++) v[i] = str_view(&argv->items[i]);
    return v;
}

static void push_string_list(lua_State *L, const StrList *v) {
    lua_createtable(L, (int)v->len, 0);
    for (size_t i = 0; i < v->len; i++) {
        lua_pushlstring(L, str_cstr(&v->items[i]), v->items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
}

// The directory argument at `idx`, else the active workspace root.
static void git_dir_arg(lua_State *L, int idx, Str *out) {
    if (lua_isstring(L, idx)) str_set(out, sv_from_cstr(lua_tostring(L, idx)));
    else editor_active_root(lua_env_editor(L), out);
}

typedef struct GitRunCtx {
    LuaEnvState *env;
    EditorState *editor;
    int cb_ref;
    StrList out, err;
} GitRunCtx;

static void git_run_on_stdout(void *ctx, StrView line) { strlist_push(&((GitRunCtx *)ctx)->out, line); }
static void git_run_on_stderr(void *ctx, StrView line) { strlist_push(&((GitRunCtx *)ctx)->err, line); }

static void git_run_on_exit(void *ctx, int code) {
    GitRunCtx *r = (GitRunCtx *)ctx;
    if (r->cb_ref == LUA_NOREF) return;
    lua_State *S = r->env->L;
    lua_rawgeti(S, LUA_REGISTRYINDEX, r->cb_ref);
    lua_pushinteger(S, code);
    push_string_list(S, &r->out);
    push_string_list(S, &r->err);
    if (lua_pcall(S, 3, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(S, -1);
        if (r->editor) {
            Str status = str_from(SV_LIT("Lua error: "));
            str_append(&status, sv_from_cstr(msg ? msg : "?"));
            editor_status_set(r->editor, str_view(&status));
            str_free(&status);
        }
        lua_pop(S, 1);
    }
    luaL_unref(S, LUA_REGISTRYINDEX, r->cb_ref);
}

static void git_run_ctx_free(void *ctx) {
    GitRunCtx *r = (GitRunCtx *)ctx;
    strlist_free(&r->out);
    strlist_free(&r->err);
    free(r);
}

/**
 * @brief Implements mep.git.run(argv, opts, cb): runs a git command (argv with or without the leading 'git') on a
 * worker thread -- in-house when supported, else the git CLI -- and calls cb(code, out_lines, err_lines).
 * opts.cwd defaults to the active workspace root.
 * @param L Lua state.
 * @return Number of values pushed (1: the job id).
 */
int l_git_run(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    StrList argv = STRLIST_INIT;
    git_argv_from_table(L, 1, &argv);
    Str cwd = STR_INIT;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) str_set(&cwd, sv_from_cstr(lua_tostring(L, -1)));
        lua_pop(L, 1);
    }
    if (cwd.len == 0) editor_active_root(lua_env_editor(L), &cwd);
    GitRunCtx *r = (GitRunCtx *)calloc(1, sizeof *r);
    r->env = lua_env_from_state(L);
    r->editor = lua_env_editor(L);
    r->cb_ref = LUA_NOREF;
    if (lua_isfunction(L, 3)) {
        lua_pushvalue(L, 3);
        r->cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_stdout = git_run_on_stdout;
    cb.on_stderr = git_run_on_stderr;
    cb.on_exit = git_run_on_exit;
    cb.ctx = r;
    cb.ctx_free = git_run_ctx_free;
    StrView *v = git_argv_views(&argv);
    const int id = git_spawn(v, argv.len, str_cstr(&cwd), &cb);
    free(v);
    strlist_free(&argv);
    str_free(&cwd);
    lua_pushinteger(L, id);
    return 1;
}

/**
 * @brief Implements mep.git.supported(argv): whether the in-house git handles this command (no CLI needed).
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_git_supported(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    // (The argv is only read, and checked, when the in-house git is on.)
    bool ok = git_in_house_enabled();
    if (ok) {
        StrList argv = STRLIST_INIT;
        git_argv_from_table(L, 1, &argv);
        StrView *v = git_argv_views(&argv);
        ok = git_is_supported(v, argv.len);
        free(v);
        strlist_free(&argv);
    }
    lua_pushboolean(L, ok);
    return 1;
}

/**
 * @brief Implements mep.git.use_cli([bool]): with an argument, routes every git command to the CLI (true) or back to
 * the in-house implementation (false); returns whether the CLI is in use.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_git_use_cli(lua_State *L) {
    if (lua_isboolean(L, 1)) git_set_use_cli(lua_toboolean(L, 1) != 0);
    lua_pushboolean(L, !git_in_house_enabled());
    return 1;
}

/**
 * @brief Implements mep.git.toplevel([dir]): the worktree root containing dir, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_git_toplevel(lua_State *L) {
    Str dir = STR_INIT;
    git_dir_arg(L, 1, &dir);
    GitRepo *repo = git_repo_discover(str_view(&dir), NULL);
    str_free(&dir);
    if (!repo || git_repo_is_bare(repo)) {
        if (repo) git_repo_free(repo);
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, str_cstr(&repo->work_tree));
    git_repo_free(repo);
    return 1;
}

/**
 * @brief Implements mep.git.status([dir], [opts]): a structured `git status` (synchronous -- use mep.git.run for
 * big trees): {branch=, detached=, unborn=, head=, upstream=, ahead=, behind=, gone=, changes={{x=,y=,path=,orig=}},
 * untracked={...}, ignored={...}}; nil, err when dir is not in a repository. opts.ignored / opts.untracked ('no',
 * 'normal', 'all').
 * @param L Lua state.
 * @return Number of values pushed (1 or 2).
 */
int l_git_status(lua_State *L) {
    Str dir = STR_INIT, err = STR_INIT;
    git_dir_arg(L, 1, &dir);
    GitRepo *repo = git_repo_discover(str_view(&dir), &err);
    str_free(&dir);
    if (!repo) {
        lua_pushnil(L);
        lua_pushstring(L, str_cstr(&err));
        str_free(&err);
        return 2;
    }
    GitStatusOptions so;
    git_status_options_init(&so);
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "ignored");
        so.ignored = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 2, "untracked");
        if (lua_isstring(L, -1)) {
            const char *u = lua_tostring(L, -1);
            so.untracked_set = true;
            so.untracked = strcmp(u, "no") == 0    ? GIT_UNTRACKED_NO
                           : strcmp(u, "all") == 0 ? GIT_UNTRACKED_ALL
                                                   : GIT_UNTRACKED_NORMAL;
        }
        lua_pop(L, 1);
    }
    GitStatusResult st;
    git_status_result_init(&st);
    const GitCancel cancel = {NULL, NULL};
    const bool ok = git_status(repo, &so, &st, &err, &cancel);
    git_status_options_free(&so);
    if (!ok) {
        git_status_result_free(&st);
        git_repo_free(repo);
        lua_pushnil(L);
        lua_pushstring(L, str_cstr(&err));
        str_free(&err);
        return 2;
    }
    str_free(&err);
    lua_newtable(L);
    lua_pushstring(L, str_cstr(&st.branch.branch));
    lua_setfield(L, -2, "branch");
    lua_pushboolean(L, st.branch.detached);
    lua_setfield(L, -2, "detached");
    lua_pushboolean(L, st.branch.unborn);
    lua_setfield(L, -2, "unborn");
    char hex[41] = "";
    if (!git_oid_is_null(&st.branch.head)) git_oid_hex(&st.branch.head, hex);
    lua_pushstring(L, hex);
    lua_setfield(L, -2, "head");
    if (st.branch.has_upstream) {
        lua_pushstring(L, str_cstr(&st.branch.upstream));
        lua_setfield(L, -2, "upstream");
        lua_pushinteger(L, st.branch.ahead);
        lua_setfield(L, -2, "ahead");
        lua_pushinteger(L, st.branch.behind);
        lua_setfield(L, -2, "behind");
        lua_pushboolean(L, st.branch.gone);
        lua_setfield(L, -2, "gone");
    }
    lua_pushstring(L, str_cstr(&repo->work_tree));
    lua_setfield(L, -2, "root");
    lua_createtable(L, (int)st.changes.len, 0);
    for (size_t i = 0; i < st.changes.len; i++) {
        const GitStatusEntry *e = &st.changes.items[i];
        lua_newtable(L);
        lua_pushlstring(L, &e->x, 1);
        lua_setfield(L, -2, "x");
        lua_pushlstring(L, &e->y, 1);
        lua_setfield(L, -2, "y");
        lua_pushstring(L, str_cstr(&e->path));
        lua_setfield(L, -2, "path");
        if (e->orig_path.len > 0) {
            lua_pushstring(L, str_cstr(&e->orig_path));
            lua_setfield(L, -2, "orig");
        }
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "changes");
    push_string_list(L, &st.untracked);
    lua_setfield(L, -2, "untracked");
    push_string_list(L, &st.ignored);
    lua_setfield(L, -2, "ignored");
    git_status_result_free(&st);
    git_repo_free(repo);
    return 1;
}

// The `sep`-separated fields of `s` (an empty `s` is one empty field).
static void split_fields(StrView s, char sep, StrList *out) {
    size_t start = 0;
    for (;;) {
        const char *hit = start < s.len ? (const char *)memchr(s.ptr + start, sep, s.len - start) : NULL;
        const size_t end = hit ? (size_t)(hit - s.ptr) : s.len;
        strlist_push(out, sv_make(s.ptr + start, end - start));
        if (!hit) break;
        start = end + 1;
    }
}

/**
 * @brief Implements mep.git.log([dir], [opts]): recent commits, synchronously -- {{hash=, short=, author=, email=,
 * time=, subject=, parents={...}}}; opts.n (default 100), opts.rev (default HEAD).
 * @param L Lua state.
 * @return Number of values pushed (1 or 2).
 */
int l_git_log(lua_State *L) {
    Str dir = STR_INIT, err = STR_INIT;
    git_dir_arg(L, 1, &dir);
    GitRepo *repo = git_repo_discover(str_view(&dir), &err);
    str_free(&dir);
    if (!repo) {
        lua_pushnil(L);
        lua_pushstring(L, str_cstr(&err));
        str_free(&err);
        return 2;
    }
    long n = 100;
    Str rev = str_from(SV_LIT("HEAD"));
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "n");
        if (lua_isnumber(L, -1)) n = (long)lua_tointeger(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "rev");
        if (lua_isstring(L, -1)) str_set(&rev, sv_from_cstr(lua_tostring(L, -1)));
        lua_pop(L, 1);
    }
    char count[32];
    snprintf(count, sizeof count, "%ld", n);
    const StrView argv[] = {SV_LIT("git"), SV_LIT("log"), SV_LIT("--format=%H%x1f%h%x1f%an%x1f%ae%x1f%ct%x1f%P%x1f%s"),
                            SV_LIT("-n"), sv_from_cstr(count), str_view(&rev)};
    Str out = STR_INIT;
    const GitCancel cancel = {NULL, NULL};
    const char *cwd = repo->work_tree.len == 0 ? str_cstr(&repo->git_dir) : str_cstr(&repo->work_tree);
    const int code = git_run_command(argv, sizeof argv / sizeof argv[0], cwd, &out, &err, &cancel);
    str_free(&rev);
    git_repo_free(repo);
    if (code != 0) {
        str_free(&out);
        lua_pushnil(L);
        lua_pushstring(L, str_cstr(&err));
        str_free(&err);
        return 2;
    }
    str_free(&err);
    lua_newtable(L);
    static const char *const kKeys[] = {"hash", "short", "author", "email", "time", "parents", "subject"};
    StrList f = STRLIST_INIT, ps = STRLIST_INIT;
    size_t pos = 0;
    lua_Integer k = 0;
    while (pos < out.len) {
        const char *nl = (const char *)memchr(out.ptr + pos, '\n', out.len - pos);
        const size_t end = nl ? (size_t)(nl - out.ptr) : out.len;
        const StrView line = sv_make(out.ptr + pos, end - pos);
        pos = end + 1;
        strlist_free(&f);
        split_fields(line, '\x1f', &f);
        if (f.len < 7) continue;
        lua_newtable(L);
        for (size_t i = 0; i < 7; i++) {
            if (i == 4) {
                lua_pushinteger(L, (lua_Integer)strtoll(str_cstr(&f.items[i]), NULL, 10));
            } else if (i == 5) {
                strlist_free(&ps);
                const StrView p = str_view(&f.items[i]);
                size_t q = 0;
                while (q < p.len) {
                    const char *sp = (const char *)memchr(p.ptr + q, ' ', p.len - q);
                    const size_t e = sp ? (size_t)(sp - p.ptr) : p.len;
                    strlist_push(&ps, sv_make(p.ptr + q, e - q));
                    q = e + 1;
                }
                push_string_list(L, &ps);
            } else {
                lua_pushstring(L, str_cstr(&f.items[i]));
            }
            lua_setfield(L, -2, kKeys[i]);
        }
        lua_rawseti(L, -2, ++k);
    }
    strlist_free(&f);
    strlist_free(&ps);
    str_free(&out);
    return 1;
}
