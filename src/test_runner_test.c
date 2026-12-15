// Coverage for test_runner.h/.c: the ctest parsing behind the Tests
// sidebar. Every fixture below is verbatim ctest 4.x output (paths
// shortened) from a scratch project with one passing, one failing, one
// aborting and one never-built test, so a change in what ctest prints shows
// up here rather than as a silently empty sidebar.

#include "test_runner.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                             \
        }                                                                             \
    } while (0)

static void expect_eq_sv(StrView got, const char *want, const char *what) {
    if (!sv_eq_cstr(got, want)) {
        fprintf(stderr, "%s: got \"%.*s\", want \"%s\"\n", what, (int)got.len, got.ptr ? got.ptr : "", want);
        g_failures++;
    }
}
static void expect_eq(const Str *got, const char *want, const char *what) {
    expect_eq_sv(str_view(got), want, what);
}

#define VIEWS(arr) arr, sizeof(arr) / sizeof(arr[0])

// The lines as views, for the parsers that take a line array.
static StrView *views_of(const char *const *lines, size_t n) {
    StrView *v = malloc((n ? n : 1) * sizeof *v);
    if (!v) abort();
    for (size_t i = 0; i < n; ++i) v[i] = sv_from_cstr(lines[i]);
    return v;
}

static const char *kListJson =
    "{\n"
    "  \"backtraceGraph\" : { \"commands\" : [ \"add_test\" ], \"files\" : [ \"/p/CMakeLists.txt\" ], \"nodes\" : [ { "
    "\"file\" : 0 } ] },\n"
    "  \"kind\" : \"ctestInfo\",\n"
    "  \"tests\" :\n"
    "  [\n"
    "    {\n"
    "      \"backtrace\" : 1,\n"
    "      \"command\" : [ \"/p/b/ok\" ],\n"
    "      \"name\" : \"ok\",\n"
    "      \"properties\" :\n"
    "      [\n"
    "        { \"name\" : \"LABELS\", \"value\" : [ \"fast\", \"unit\" ] },\n"
    "        { \"name\" : \"WORKING_DIRECTORY\", \"value\" : \"/p/b\" }\n"
    "      ]\n"
    "    },\n"
    "    {\n"
    "      \"backtrace\" : 3,\n"
    "      \"command\" : [ \"/p/b/bad\", \"--flag\", \"x y\" ],\n"
    "      \"name\" : \"bad\",\n"
    "      \"properties\" : [ { \"name\" : \"WORKING_DIRECTORY\", \"value\" : \"/p/b\" } ]\n"
    "    },\n"
    "    {\n"
    "      \"backtrace\" : 7,\n"
    "      \"name\" : \"unbuilt\",\n"
    "      \"properties\" : [ { \"name\" : \"WORKING_DIRECTORY\", \"value\" : \"/p/b\" } ]\n"
    "    },\n"
    "    {\n"
    "      \"backtrace\" : 9,\n"
    "      \"command\" : [ \"/p/b/ok\" ],\n"
    "      \"name\" : \"with space\",\n"
    "      \"properties\" : [ { \"name\" : \"WORKING_DIRECTORY\", \"value\" : \"/p/b\" } ]\n"
    "    }\n"
    "  ],\n"
    "  \"version\" : { \"major\" : 1, \"minor\" : 0 }\n"
    "}";

// ctest_parse_list into a list that is emptied first (what the old
// ParseCtestList wrapper did with its vector).
static bool parse_list(StrView json, CtestEntries *tests) {
    ctest_entries_free(tests);
    return ctest_parse_list(json, tests);
}

static void test_parse_list(void) {
    CtestEntries tests = {NULL, 0, 0};
    CHECK(parse_list(sv_from_cstr(kListJson), &tests));
    CHECK(tests.len == 4);
    if (tests.len != 4) {
        ctest_entries_free(&tests);
        return;
    }
    expect_eq(&tests.items[0].name, "ok", "tests[0].name");
    CHECK(tests.items[0].command.len == 1);
    expect_eq(&tests.items[0].working_dir, "/p/b", "tests[0].working_dir");
    CHECK(tests.items[0].labels.len == 2);
    CHECK(tests.items[1].command.len == 3);
    if (tests.items[1].command.len == 3) expect_eq(&tests.items[1].command.items[2], "x y", "tests[1].command[2]");
    // An unbuilt EXCLUDE_FROM_ALL target: ctest omits "command" altogether.
    expect_eq(&tests.items[2].name, "unbuilt", "tests[2].name");
    CHECK(tests.items[2].command.len == 0);
    expect_eq(&tests.items[3].name, "with space", "tests[3].name");
    ctest_entries_free(&tests);
}

static void test_parse_list_rejects_non_ctest(void) {
    CtestEntries tests = {NULL, 0, 0};
    CHECK(!parse_list(SV_LIT(""), &tests));
    // What ctest prints for a directory that isn't a build tree.
    CHECK(!parse_list(SV_LIT("Test project /tmp\nNo tests were found!!!\n"), &tests));
    CHECK(!parse_list(SV_LIT("{\"kind\":\"somethingElse\",\"tests\":[{\"name\":\"x\"}]}"), &tests));
    CHECK(tests.len == 0);
    // A configured tree with no tests is valid, just empty.
    CHECK(parse_list(SV_LIT("{\"kind\":\"ctestInfo\",\"tests\":[]}"), &tests));
    CHECK(tests.len == 0);
    ctest_entries_free(&tests);
}

static void outcome_init(CtestOutcome *o) {
    const CtestOutcome zero = {STR_INIT, STR_INIT, STR_INIT, 0.0, STRLIST_INIT};
    *o = zero;
}

static void expect_result(const char *line, const char *name, const char *status, const char *detail,
                          double seconds) {
    CtestOutcome l;
    outcome_init(&l);
    const CtestLineKind kind = ctest_parse_line(sv_from_cstr(line), &l);
    if (kind != CTEST_LINE_RESULT) {
        fprintf(stderr, "ParseCtestLine(\"%s\") is not a Result\n", line);
        g_failures++;
        ctest_outcome_free(&l);
        return;
    }
    Str what = STR_INIT;
    str_appendf(&what, "name of: %s", line);
    expect_eq(&l.name, name, str_cstr(&what));
    str_clear(&what);
    str_appendf(&what, "status of: %s", line);
    expect_eq(&l.status, status, str_cstr(&what));
    str_clear(&what);
    str_appendf(&what, "detail of: %s", line);
    expect_eq(&l.detail, detail, str_cstr(&what));
    str_free(&what);
    CHECK(fabs(l.seconds - seconds) < 1e-9);
    ctest_outcome_free(&l);
}

static void test_parse_line(void) {
    expect_result("1/5 Test #1: ok ...............................   Passed    0.35 sec", "ok", "passed", "Passed",
                  0.35);
    expect_result("2/5 Test #2: bad ..............................***Failed    0.20 sec", "bad", "failed", "Failed",
                  0.20);
    expect_result("3/5 Test #3: seg ..............................Subprocess aborted***Exception:   0.20 sec", "seg",
                  "failed", "Subprocess aborted***Exception:", 0.20);
    expect_result("4/5 Test #4: unbuilt ..........................***Not Run   0.00 sec", "unbuilt", "notrun",
                  "Not Run", 0.0);
    expect_result("5/5 Test #5: with space .......................   Passed    0.00 sec", "with space", "passed",
                  "Passed", 0.0);
    expect_result(" 10/120 Test  #10: mep-pdf-xref-test ........***Timeout  1500.03 sec", "mep-pdf-xref-test",
                  "timeout", "Timeout", 1500.03);
    expect_result("7/9 Test #7: maybe ............................***Skipped   0.01 sec", "maybe", "skipped",
                  "Skipped", 0.01);
    // A name long enough that ctest has room for a single leader dot.
    expect_result("1/1 Test #1: a-very-long-test-name-that-fills-the-column .   Passed    0.01 sec",
                  "a-very-long-test-name-that-fills-the-column", "passed", "Passed", 0.01);

    CtestOutcome start;
    outcome_init(&start);
    CtestLineKind kind = ctest_parse_line(SV_LIT("    Start 3: seg"), &start);
    CHECK(kind == CTEST_LINE_START);
    expect_eq(&start.name, "seg", "start name");
    ctest_outcome_free(&start);
    outcome_init(&start);
    kind = ctest_parse_line(SV_LIT("      Start  12: with space"), &start);
    CHECK(kind == CTEST_LINE_START);
    expect_eq(&start.name, "with space", "start name with space");
    ctest_outcome_free(&start);

    static const char *const others[] = {"",
                                         "Test project /p/b",
                                         "boom fail",
                                         "40% tests passed, 3 tests failed out of 5",
                                         "\t  2 - bad (Failed)",
                                         "Total Test time (real) =   0.76 sec"};
    for (size_t i = 0; i < sizeof others / sizeof others[0]; ++i) {
        const char *other = others[i];
        CtestOutcome o;
        outcome_init(&o);
        if (ctest_parse_line(sv_from_cstr(other), &o) != CTEST_LINE_OTHER) {
            fprintf(stderr, "ParseCtestLine(\"%s\") should be Other\n", other);
            g_failures++;
        }
        ctest_outcome_free(&o);
    }
}

static void test_parse_output(void) {
    static const char *const lines[] = {
        "Test project /p/b",
        "    Start 1: ok",
        "1/4 Test #1: ok ...............................   Passed    0.35 sec",
        "    Start 2: bad",
        "2/4 Test #2: bad ..............................***Failed    0.20 sec",
        "boom fail",
        "second line",
        "",
        "    Start 3: unbuilt",
        "Could not find executable /p/b/unbuilt",
        "Looked in the following places:",
        "/p/b/unbuilt",
        "Unable to find executable: /p/b/unbuilt",
        "3/4 Test #3: unbuilt ..........................***Not Run   0.00 sec",
        "    Start 4: seg",
        "4/4 Test #4: seg ..............................Subprocess aborted***Exception:   0.20 sec",
        "",
        "25% tests passed, 3 tests failed out of 4",
        "",
        "The following tests FAILED:",
        "\t  2 - bad (Failed)",
        "Errors while running CTest",
    };
    StrView *v = views_of(VIEWS(lines));
    CtestOutcomes r = {NULL, 0, 0};
    ctest_parse_output(v, sizeof lines / sizeof lines[0], &r);
    free(v);
    CHECK(r.len == 4);
    if (r.len != 4) {
        ctest_outcomes_free(&r);
        return;
    }
    expect_eq(&r.items[0].status, "passed", "r[0].status");
    CHECK(r.items[0].output.len == 0);
    expect_eq(&r.items[1].status, "failed", "r[1].status");
    CHECK(r.items[1].output.len == 2);
    if (r.items[1].output.len == 2) {
        expect_eq(&r.items[1].output.items[0], "boom fail", "r[1].output[0]");
        expect_eq(&r.items[1].output.items[1], "second line", "r[1].output[1]");
    }
    expect_eq(&r.items[2].status, "notrun", "r[2].status");
    CHECK(r.items[2].output.len == 4);
    if (r.items[2].output.len != 0)
        expect_eq(&r.items[2].output.items[0], "Could not find executable /p/b/unbuilt", "r[2].output[0]");
    expect_eq(&r.items[3].name, "seg", "r[3].name");
    // Nothing from the closing summary leaks into the last test's output.
    CHECK(r.items[3].output.len == 0);
    ctest_outcomes_free(&r);
}

static void expect_exact_name_regex(const char *name, const char *want, const char *what) {
    Str s = STR_INIT;
    ctest_exact_name_regex(sv_from_cstr(name), &s);
    expect_eq(&s, want, what);
    str_free(&s);
}

static void test_exact_name_regex(void) {
    expect_exact_name_regex("mep-job-test", "^mep-job-test$", "plain");
    expect_exact_name_regex("a.b+c(d)", "^a\\.b\\+c\\(d\\)$", "metachars");
    expect_exact_name_regex("with space", "^with space$", "space");
}

static void expect_build_target(const CtestEntry *t, const char *want, const char *what) {
    Str s = STR_INIT;
    ctest_build_target(t, &s);
    expect_eq(&s, want, what);
    str_free(&s);
}

static void test_build_target(void) {
    CtestEntry t = {STR_INIT, STRLIST_INIT, STR_INIT, STRLIST_INIT};
    str_set(&t.name, SV_LIT("mep-job-test"));
    expect_build_target(&t, "mep-job-test", "no command -> name");
    strlist_push_cstr(&t.command, "/p/build/native/mep-job-test");
    expect_build_target(&t, "mep-job-test", "basename");
    str_set(&t.name, SV_LIT("alias"));
    strlist_free(&t.command);
    strlist_push_cstr(&t.command, "C:\\p\\build\\tool.exe");
    strlist_push_cstr(&t.command, "--x");
    expect_build_target(&t, "tool", "windows exe");
    str_free(&t.name);
    strlist_free(&t.command);
}

// One parsed driver-protocol line: the kind, the result fields and the runner.
typedef struct ProtocolLine {
    TestProtoKind kind;
    CtestOutcome result;
    Str runner;
} ProtocolLine;

static void protocol_line_free(ProtocolLine *p) {
    ctest_outcome_free(&p->result);
    str_free(&p->runner);
}

// Parses `line` into `p`, releasing whatever `p` held before.
static void parse_protocol_line(ProtocolLine *p, const char *line) {
    protocol_line_free(p);
    outcome_init(&p->result);
    str_init(&p->runner);
    p->kind = test_protocol_parse_line(sv_from_cstr(line), &p->result, &p->runner);
}

static TestProtoKind protocol_kind(const char *line) {
    ProtocolLine p = {TEST_PROTO_OTHER, {STR_INIT, STR_INIT, STR_INIT, 0.0, STRLIST_INIT}, STR_INIT};
    parse_protocol_line(&p, line);
    const TestProtoKind kind = p.kind;
    protocol_line_free(&p);
    return kind;
}

// The driver protocol (assets/test_drivers). Fixtures are what the drivers
// printed against scratch projects: pytest 9 (with a module that fails to
// import), Jest 30 running two files at once, testthat 3.
static void test_protocol_line(void) {
    ProtocolLine p = {TEST_PROTO_OTHER, {STR_INIT, STR_INIT, STR_INIT, 0.0, STRLIST_INIT}, STR_INIT};
    parse_protocol_line(&p, "@@mep-test runner pytest");
    CHECK(p.kind == TEST_PROTO_RUNNER);
    expect_eq(&p.runner, "pytest", "runner");

    parse_protocol_line(&p, "@@mep-test case tests/test_math.py::TestThing::test_param[1]");
    CHECK(p.kind == TEST_PROTO_CASE);
    expect_eq(&p.result.name, "tests/test_math.py::TestThing::test_param[1]", "case name");

    parse_protocol_line(&p, "@@mep-test start test-add.R");
    CHECK(p.kind == TEST_PROTO_START);
    expect_eq(&p.result.name, "test-add.R", "start name");

    parse_protocol_line(&p, "@@mep-test result failed 0.109 __tests__/bad.js");
    CHECK(p.kind == TEST_PROTO_RESULT);
    expect_eq(&p.result.name, "__tests__/bad.js", "result name");
    expect_eq(&p.result.status, "failed", "result status");
    expect_eq(&p.result.detail, "Failed", "result detail");
    CHECK(fabs(p.result.seconds - 0.109) < 1e-9);

    // A name with spaces runs to the end of the line; a CR is dropped.
    parse_protocol_line(&p, "@@mep-test result skipped 0 my dir/test one.R\r");
    CHECK(p.kind == TEST_PROTO_RESULT);
    expect_eq(&p.result.name, "my dir/test one.R", "name with spaces");
    expect_eq(&p.result.status, "skipped", "skipped");

    // An unknown status is a failure rather than a silent pass.
    parse_protocol_line(&p, "@@mep-test result error 1.5 x");
    expect_eq(&p.result.status, "failed", "unknown status");

    // After a runner's unterminated progress characters.
    parse_protocol_line(&p, "..F@@mep-test result passed 0.001 a");
    CHECK(p.kind == TEST_PROTO_RESULT);
    expect_eq(&p.result.name, "a", "after progress dots");
    protocol_line_free(&p);

    CHECK(protocol_kind("@@mep-test result passed x name") == TEST_PROTO_OTHER);
    CHECK(protocol_kind("@@mep-test result passed 0.1") == TEST_PROTO_OTHER);
    CHECK(protocol_kind("@@mep-test start") == TEST_PROTO_OTHER);
    CHECK(protocol_kind("@@mep-test bogus x") == TEST_PROTO_OTHER);
    CHECK(protocol_kind("plain output") == TEST_PROTO_OTHER);
}

static void test_protocol_cases_parse(void) {
    static const char *const lines[] = {
        "",
        "@@mep-test runner pytest",
        "@@mep-test case tests/test_broken.py",
        "@@mep-test case tests/test_math.py::test_add",
        "tests/test_math.py::test_add",
        "@@mep-test case tests/test_math.py::test_add",
        "@@mep-test case tests/test_math.py::test_fail",
    };
    StrView *v = views_of(VIEWS(lines));
    StrList cases = STRLIST_INIT;
    test_protocol_cases(v, sizeof lines / sizeof lines[0], &cases);
    free(v);
    CHECK(cases.len == 3);
    if (cases.len == 3) {
        expect_eq(&cases.items[0], "tests/test_broken.py", "case 0");
        expect_eq(&cases.items[1], "tests/test_math.py::test_add", "case 1 (once)");
        expect_eq(&cases.items[2], "tests/test_math.py::test_fail", "case 2");
    }
    strlist_free(&cases);
}

static void protocol_output(const char *const *lines, size_t n, CtestOutcomes *r) {
    StrView *v = views_of(lines, n);
    ctest_outcomes_free(r);
    test_protocol_output(v, n, r);
    free(v);
}

static void test_protocol_output_parse(void) {
    // Jest: both files start before either ends; bad.js's message comes
    // after sum.test.js's result and so is bad.js's alone.
    static const char *const jest[] = {
        "",
        "@@mep-test start __tests__/bad.js",
        "",
        "@@mep-test start sum.test.js",
        "",
        "@@mep-test result passed 0.102 sum.test.js",
        "  \xe2\x97\x8f fails",
        "",
        "    expect(received).toBe(expected) // Object.is equality",
        "",
        "@@mep-test result failed 0.109 __tests__/bad.js",
    };
    CtestOutcomes r = {NULL, 0, 0};
    protocol_output(VIEWS(jest), &r);
    CHECK(r.len == 2);
    if (r.len == 2) {
        expect_eq(&r.items[0].name, "sum.test.js", "jest first");
        CHECK(r.items[0].output.len == 0);
        expect_eq(&r.items[1].name, "__tests__/bad.js", "jest second");
        expect_eq(&r.items[1].status, "failed", "jest second status");
        CHECK(r.items[1].output.len == 3);
        if (r.items[1].output.len == 3) {
            expect_eq(&r.items[1].output.items[0], "  \xe2\x97\x8f fails", "output first line kept");
            expect_eq(&r.items[1].output.items[2], "    expect(received).toBe(expected) // Object.is equality",
                      "output last line");
        }
    }

    // testthat: one file at a time, its summary between start and result.
    static const char *const r_out[] = {
        "@@mep-test start test-err.R",
        "err: 1",
        "\xe2\x95\x90\xe2\x95\x90 Failed \xe2\x95\x90\xe2\x95\x90",
        "Error in `eval(code, test_env)`: boom",
        "@@mep-test result failed 0.012 test-err.R",
        "@@mep-test start test-ok.R",
        "ok: .",
        "@@mep-test result passed 0.006 test-ok.R",
        "trailing noise",
    };
    protocol_output(VIEWS(r_out), &r);
    CHECK(r.len == 2);
    if (r.len == 2) {
        CHECK(r.items[0].output.len == 3);
        expect_eq(&r.items[1].name, "test-ok.R", "testthat second");
        CHECK(r.items[1].output.len == 1);
    }
    ctest_outcomes_free(&r);
}

int main(void) {
    test_parse_list();
    test_parse_list_rejects_non_ctest();
    test_parse_line();
    test_parse_output();
    test_exact_name_regex();
    test_build_target();
    test_protocol_line();
    test_protocol_cases_parse();
    test_protocol_output_parse();
    if (g_failures) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    printf("mep-test-runner-test: all passed\n");
    return 0;
}
