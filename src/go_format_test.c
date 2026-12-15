// mep's Go formatter, driven directly.
//
// `mep-go-format-test` runs the checks below (expected outputs are gofmt
// 1.26.5's); `mep-go-format-test --format [-w N] [--indent N] FILE...`
// prints each file formatted ('-' reads stdin, which, as with gofmt, also
// accepts a fragment), for tools/format_compare.py.
#include "go_format.h"

#include "base/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    int status = 0;
    for (int k = 2; k < argc; ++k) {
        const char *arg = argv[k];
        if (k + 1 < argc && (!strcmp(arg, "-w") || !strcmp(arg, "--width") || !strcmp(arg, "--indent"))) {
            ++k;  // The CLI accepts these options; Go formatting ignores them.
            continue;
        }
        Str source = STR_INIT;
        if (!strcmp(arg, "-")) {
            char buffer[4096];
            size_t count;
            while ((count = fread(buffer, 1, sizeof buffer, stdin)) != 0) str_append_n(&source, buffer, count);
        } else {
            fs_read_file(arg, &source);
        }
        GoFormatResult result = {0};
        go_format(str_view(&source), &result);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        go_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

// Formats input, checks the expected output, and checks idempotence.
static bool same(StrView input, StrView want) {
    GoFormatResult result = {0};
    go_format(input, &result);
    bool ok = result.ok && sv_eq(str_view(&result.text), want);
    if (!ok) {
        fprintf(stderr, "--- input\n%.*s--- got (%s)\n%s--- want\n%.*s",
                (int)input.len, input.ptr, str_cstr(&result.error),
                str_cstr(&result.text), (int)want.len, want.ptr);
    } else {
        go_format(want, &result);
        ok = result.ok && sv_eq(str_view(&result.text), want);
    }
    go_format_result_free(&result);
    return ok;
}
#define SAME(input, want) same(SV_LIT(input), SV_LIT(want))

static void test_basics(void) {
    CHECK(SAME("package  p\nfunc f( a,b int )int{return a+b*2}\n",
               "package p\n\nfunc f(a, b int) int { return a + b*2 }\n"));
    // Binary expression spacing follows precedence (Normal vs Compact mode).
    CHECK(SAME("package p\n\nvar x = a*b + c\nvar y = f(a + b, c * d)\n",
               "package p\n\nvar x = a*b + c\nvar y = f(a+b, c*d)\n"));
    // Number normalization.
    CHECK(SAME("package p\n\nconst x = 0X1F + 1E3 + 0O7 + 0B1 + 0012i\n",
               "package p\n\nconst x = 0x1F + 1e3 + 0o7 + 0b1 + 12i\n"));
    // Redundant parens around if/for headers go.
    CHECK(SAME("package p\n\nfunc f() {\n\tif (x) {\n\t}\n}\n", "package p\n\nfunc f() {\n\tif x {\n\t}\n}\n"));
}

static void test_alignment(void) {
    CHECK(SAME("package p\n\ntype T struct {\n\tA int // a\n\tBcd string `json:\"b\"`\n\tc, d float64\n}\n",
               "package p\n\ntype T struct {\n\tA    int    // a\n\tBcd  string `json:\"b\"`\n"
               "\tc, d float64\n}\n"));
    CHECK(SAME("package p\n\nconst (\n\tX = 1\n\tYzz int = 2 // why\n)\n",
               "package p\n\nconst (\n\tX       = 1\n\tYzz int = 2 // why\n)\n"));
    CHECK(SAME("package p\n\nvar m = map[string]int{\n\t\"a\": 1,\n\t\"bbbb\": 2,\n}\n",
               "package p\n\nvar m = map[string]int{\n\t\"a\":    1,\n\t\"bbbb\": 2,\n}\n"));
}

static void test_comments(void) {
    // Doc comments are reformatted (go/doc/comment): code blocks get a tab,
    // lists a canonical marker, and a heading keeps its blank lines.
    CHECK(SAME("package p\n\n// F does things.\n//   code()\n// - one\n// - two\nfunc F() {}\n",
               "package p\n\n// F does things.\n//\n//\tcode()\n//\n// - one\n// - two\nfunc F() {}\n"));
    // Trailing comments line up; a /* */ comment inside an expression stays.
    CHECK(SAME("package p\n\nvar (\n\ta = 1 // one\n\tbbb = 22 // two\n)\n\nvar c = f(/* x */ 1)\n",
               "package p\n\nvar (\n\ta   = 1  // one\n\tbbb = 22 // two\n)\n\nvar c = f( /* x */ 1)\n"));
    // //go:build moves above the package doc and // +build is kept in sync.
    CHECK(SAME("// +build linux darwin\n\npackage p\n",
               "//go:build linux || darwin\n// +build linux darwin\n\npackage p\n"));
}

static void test_imports(void) {
    CHECK(SAME("package p\n\nimport (\n\t\"os\"\n\t\"fmt\"\n\t\"fmt\"\n\n\tb \"bytes\"\n\t\"a/z\"\n)\n",
               "package p\n\nimport (\n\t\"fmt\"\n\t\"os\"\n\n\t\"a/z\"\n\tb \"bytes\"\n)\n"));
}

static void test_fragments(void) {
    // Like gofmt on stdin: declarations or statements without a package clause.
    CHECK(SAME("func f(){g( 1)}\n", "func f() { g(1) }\n"));
    CHECK(SAME("x:=1\nif x>0{y( )}\n", "x := 1\nif x > 0 {\n\ty()\n}\n"));
    CHECK(SAME("\t\tx:=1\n", "\t\tx := 1\n"));
}

static void test_errors(void) {
    const StrView invalid = SV_LIT("package p\n\nfunc f() {\n\tx :=\n}\n");
    GoFormatResult result = {0};
    go_format(invalid, &result);
    CHECK(!result.ok);
    CHECK(result.error_line == 5);
    CHECK(sv_find(str_view(&result.error), SV_LIT("expected operand"), 0) != SV_NPOS);
    CHECK(sv_eq(str_view(&result.text), invalid));

    // The parser's nesting cap refuses deeply nested parentheses.
    Str deep = str_from_cstr("package p\n\nvar x = ");
    for (int i = 0; i < 20000; ++i) str_push(&deep, '(');
    str_push(&deep, '1');
    for (int i = 0; i < 20000; ++i) str_push(&deep, ')');
    str_push(&deep, '\n');
    go_format(str_view(&deep), &result);
    CHECK(!result.ok);
    str_free(&deep);

    // The printer's recursion cap refuses a long left-deep sum.
    Str sum = str_from_cstr("package p\n\nvar x = a");
    for (int i = 0; i < 20000; ++i) str_append_cstr(&sum, "+a");
    str_push(&sum, '\n');
    go_format(str_view(&sum), &result);
    CHECK(!result.ok);
    str_free(&sum);
    go_format_result_free(&result);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    test_basics();
    test_alignment();
    test_comments();
    test_imports();
    test_fragments();
    test_errors();
    printf("go_format_test: %d checks passed\n", g_checks);
    return 0;
}
