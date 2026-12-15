// The Tests panel's parsers (test_runner.h): ctest's JSON listing and
// output, the test-driver line protocol, and mep.test_driver_path, which
// writes an embedded driver out where a runner can be pointed at it.

#include "lua_bind_test.h"

#include "base/fs.h"
#include "base/str.h"
#include "persist.h"
#include "test_drivers.h"
#include "test_runner.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#include <string.h>

// One CtestOutcome as {name, status, detail, seconds, output}.
static void push_ctest_result(lua_State *L, const CtestOutcome *r) {
    lua_createtable(L, 0, 5);
    lua_pushlstring(L, r->name.ptr ? r->name.ptr : "", r->name.len);
    lua_setfield(L, -2, "name");
    lua_pushlstring(L, r->status.ptr ? r->status.ptr : "", r->status.len);
    lua_setfield(L, -2, "status");
    lua_pushlstring(L, r->detail.ptr ? r->detail.ptr : "", r->detail.len);
    lua_setfield(L, -2, "detail");
    lua_pushnumber(L, r->seconds);
    lua_setfield(L, -2, "seconds");
    lua_createtable(L, (int)r->output.len, 0);
    for (size_t i = 0; i < r->output.len; i++) {
        lua_pushlstring(L, str_cstr(&r->output.items[i]), r->output.items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "output");
}

static void push_strings(lua_State *L, const StrList *items) {
    lua_createtable(L, (int)items->len, 0);
    for (size_t i = 0; i < items->len; i++) {
        lua_pushlstring(L, str_cstr(&items->items[i]), items->items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
}

static void push_outcomes(lua_State *L, const CtestOutcomes *results) {
    lua_createtable(L, (int)results->len, 0);
    for (size_t i = 0; i < results->len; i++) {
        push_ctest_result(L, &results->items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
}

// The array of strings at stack index `idx` (anything else in it is ""),
// each up to its first NUL; `*views` borrows from `*lines`.
static void check_lua_lines(lua_State *L, int idx, StrList *lines, StrView **views) {
    const lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        strlist_push_cstr(lines, lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
        lua_pop(L, 1);
    }
    *views = (StrView *)malloc((lines->len ? lines->len : 1) * sizeof(StrView));
    for (size_t i = 0; i < lines->len; i++) (*views)[i] = str_view(&lines->items[i]);
}

// mep.ctest_parse_list(json) -> array of {name, command, working_dir,
// labels, target}, or nil when `json` isn't `ctest --show-only=json-v1`
// output: see meptest::ParseCtestList. `target` is meptest::CtestBuildTarget.
/**
 * @brief Implements mep.ctest_parse_list(json): parses ctest's JSON test listing.
 * @param L Lua state; arg 1 is the text `ctest --show-only=json-v1` printed.
 * @return Number of values pushed (1: array of test tables, or nil if not a ctest listing).
 */
int l_ctest_parse_list(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    CtestEntries tests = {NULL, 0, 0};
    if (!ctest_parse_list(sv_make(s, len), &tests)) {
        ctest_entries_free(&tests);
        lua_pushnil(L);
        return 1;
    }
    Str target = STR_INIT;
    lua_createtable(L, (int)tests.len, 0);
    for (size_t i = 0; i < tests.len; i++) {
        const CtestEntry *t = &tests.items[i];
        lua_createtable(L, 0, 5);
        lua_pushlstring(L, str_cstr(&t->name), t->name.len);
        lua_setfield(L, -2, "name");
        push_strings(L, &t->command);
        lua_setfield(L, -2, "command");
        lua_pushlstring(L, str_cstr(&t->working_dir), t->working_dir.len);
        lua_setfield(L, -2, "working_dir");
        push_strings(L, &t->labels);
        lua_setfield(L, -2, "labels");
        str_clear(&target);
        ctest_build_target(t, &target);
        lua_pushlstring(L, str_cstr(&target), target.len);
        lua_setfield(L, -2, "target");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    str_free(&target);
    ctest_entries_free(&tests);
    return 1;
}

// mep.ctest_parse_line(line) -> {kind = 'start', name} | {kind = 'result',
// name, status, detail, seconds} | nil: see meptest::ParseCtestLine.
/**
 * @brief Implements mep.ctest_parse_line(line): classifies one line of a live ctest run.
 * @param L Lua state; arg 1 is one output line.
 * @return Number of values pushed (1: a start/result table, or nil for any other line).
 */
int l_ctest_parse_line(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    CtestOutcome o = {STR_INIT, STR_INIT, STR_INIT, 0.0, STRLIST_INIT};
    const CtestLineKind kind = ctest_parse_line(sv_make(s, len), &o);
    if (kind == CTEST_LINE_OTHER) {
        ctest_outcome_free(&o);
        lua_pushnil(L);
        return 1;
    }
    push_ctest_result(L, &o);
    ctest_outcome_free(&o);
    lua_pushstring(L, kind == CTEST_LINE_START ? "start" : "result");
    lua_setfield(L, -2, "kind");
    return 1;
}

// mep.ctest_parse_output(lines) -> array of {name, status, detail, seconds,
// output}: see meptest::ParseCtestOutput.
/**
 * @brief Implements mep.ctest_parse_output(lines): every test result in a ctest run, with its output.
 * @param L Lua state; arg 1 is an array of the run's output lines.
 * @return Number of values pushed (1: array of result tables, in run order).
 */
int l_ctest_parse_output(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    StrList lines = STRLIST_INIT;
    StrView *views = NULL;
    check_lua_lines(L, 1, &lines, &views);
    CtestOutcomes results = {NULL, 0, 0};
    ctest_parse_output(views, lines.len, &results);
    free(views);
    strlist_free(&lines);
    push_outcomes(L, &results);
    ctest_outcomes_free(&results);
    return 1;
}

// mep.ctest_name_regex(name) -> '^name$' with regex metacharacters escaped:
// see meptest::CtestExactNameRegex.
/**
 * @brief Implements mep.ctest_name_regex(name): an anchored ctest -R pattern matching exactly one test.
 * @param L Lua state; arg 1 is the test name.
 * @return Number of values pushed (1: the regex string).
 */
int l_ctest_name_regex(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    Str re = STR_INIT;
    ctest_exact_name_regex(sv_make(s, len), &re);
    lua_pushlstring(L, str_cstr(&re), re.len);
    str_free(&re);
    return 1;
}

// mep.test_protocol_parse_line(line) -> {kind = 'runner', runner} |
// {kind = 'case' | 'start', name} | {kind = 'result', name, status, detail,
// seconds} | nil: one line of a test driver's output, see
// meptest::ParseProtocolLine.
/**
 * @brief Implements mep.test_protocol_parse_line(line): classifies one line of a test driver's output.
 * @param L Lua state; arg 1 is one output line.
 * @return Number of values pushed (1: a runner/case/start/result table, or nil for any other line).
 */
int l_test_protocol_parse_line(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    CtestOutcome o = {STR_INIT, STR_INIT, STR_INIT, 0.0, STRLIST_INIT};
    Str runner = STR_INIT;
    const TestProtoKind kind = test_protocol_parse_line(sv_make(s, len), &o, &runner);
    if (kind == TEST_PROTO_OTHER) {
        lua_pushnil(L);
    } else {
        if (kind == TEST_PROTO_RUNNER) {
            lua_createtable(L, 0, 2);
            lua_pushlstring(L, str_cstr(&runner), runner.len);
            lua_setfield(L, -2, "runner");
        } else {
            push_ctest_result(L, &o);
        }
        lua_pushstring(L, kind == TEST_PROTO_RUNNER ? "runner"
                          : kind == TEST_PROTO_CASE ? "case"
                          : kind == TEST_PROTO_START ? "start"
                                                     : "result");
        lua_setfield(L, -2, "kind");
    }
    ctest_outcome_free(&o);
    str_free(&runner);
    return 1;
}

// mep.test_protocol_cases(lines) -> array of test names: what a driver's
// listing run reported, see meptest::ParseProtocolCases.
/**
 * @brief Implements mep.test_protocol_cases(lines): the test names a driver's listing reported.
 * @param L Lua state; arg 1 is an array of the listing's output lines.
 * @return Number of values pushed (1: array of names, in order, each once).
 */
int l_test_protocol_cases(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    StrList lines = STRLIST_INIT, cases = STRLIST_INIT;
    StrView *views = NULL;
    check_lua_lines(L, 1, &lines, &views);
    test_protocol_cases(views, lines.len, &cases);
    free(views);
    strlist_free(&lines);
    push_strings(L, &cases);
    strlist_free(&cases);
    return 1;
}

// mep.test_protocol_parse_output(lines) -> array of {name, status, detail,
// seconds, output}: every result in a driver's run, see
// meptest::ParseProtocolOutput.
/**
 * @brief Implements mep.test_protocol_parse_output(lines): every test result in a driver's run, with its output.
 * @param L Lua state; arg 1 is an array of the run's output lines.
 * @return Number of values pushed (1: array of result tables, in run order).
 */
int l_test_protocol_parse_output(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    StrList lines = STRLIST_INIT;
    StrView *views = NULL;
    check_lua_lines(L, 1, &lines, &views);
    CtestOutcomes results = {NULL, 0, 0};
    test_protocol_output(views, lines.len, &results);
    free(views);
    strlist_free(&lines);
    push_outcomes(L, &results);
    ctest_outcomes_free(&results);
    return 1;
}

// mep.test_driver_path(name) -> path | nil, err: one of the Tests panel's
// drivers (assets/test_drivers, embedded at build time by CMakeLists.txt),
// written under MepDataDir()/test-drivers so a runner can be pointed at a
// file. Rewritten whenever its text differs, so a new mep never runs an
// old driver.
/**
 * @brief Implements mep.test_driver_path(name): the on-disk path of an embedded test driver, writing it out if needed.
 * @param L Lua state; arg 1 is the driver's file name (e.g. "python_driver.py").
 * @return Number of values pushed (1: the path, or 2: nil and an error message).
 */
int l_test_driver_path(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    const char *text = NULL;
    for (size_t i = 0; i < sizeof kMepTestDrivers / sizeof kMepTestDrivers[0]; i++)
        if (strcmp(name, kMepTestDrivers[i].name) == 0) text = kMepTestDrivers[i].text;
    if (!text) {
        lua_pushnil(L);
        lua_pushfstring(L, "no test driver named %s", name);
        return 2;
    }
    Str dir = persist_data_dir();
    if (dir.len == 0) {
        str_free(&dir);
        lua_pushnil(L);
        lua_pushstring(L, "no data directory to write the test driver to");
        return 2;
    }
    if (dir.ptr[dir.len - 1] != '/') str_push(&dir, '/');
    str_append(&dir, SV_LIT("test-drivers"));
    Str path = str_from(str_view(&dir));
    str_push(&path, '/');
    str_append(&path, sv_from_cstr(name));
    Str current = STR_INIT;
    const StrView want = sv_from_cstr(text);
    bool ok = true;
    if (!fs_read_file(str_cstr(&path), &current) || !sv_eq(str_view(&current), want)) {
        fs_mkdir_p(str_cstr(&dir));
        ok = fs_write_file(str_cstr(&path), want);
    }
    str_free(&current);
    str_free(&dir);
    if (!ok) {
        lua_pushnil(L);
        lua_pushfstring(L, "could not write %s", str_cstr(&path));
        str_free(&path);
        return 2;
    }
    lua_pushlstring(L, str_cstr(&path), path.len);
    str_free(&path);
    return 1;
}
