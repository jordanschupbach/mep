// Parser regressions can run independently of the formatter and server.
#include "crystal_format_check.h"
#include "crystal_lsp_test_driver.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);                                                 \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)

static void expect(const char *source, const char *message, int line, int column) {
    CrAst ast = {0};
    CrParseResult result = cr_parse(&ast, sv_from_cstr(source), SV_LIT(""));
    CHECK(result.ok == (message == NULL));
    CHECK((result.root != NULL) == result.ok);
    if (message)
        CHECK(sv_eq_cstr(result.error, message));
    if (line)
        CHECK(result.error_line == line && result.error_column == column);
    arena_free(&ast.arena);
}

static void proof(const char *source, const char *formatted, bool program, bool comments) {
    CrChecked a = cr_parse_for_check(sv_from_cstr(source), true);
    CrChecked b = cr_parse_for_check(sv_from_cstr(formatted), true);
    CHECK(a.root && b.root);
    CHECK(cr_same_program(&a, &b) == program);
    CHECK(cr_same_comments(a.comments, b.comments) == comments);
    arena_free(&a.ast.arena);
    arena_free(&b.ast.arena);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--parse") == 0)
        return crystal_parse_files(argc, argv);
    expect("def foo\n  1\n", "expecting identifier 'end', not 'EOF'", 0, 0);
    expect("x = [] \n", "for empty arrays use '[] of ElementType'", 1, 5);
    expect("foo(1, 2\n", "expecting token ')', not 'EOF'", 0, 0);
    expect("puts \"abc\n", "Unterminated string literal", 0, 0);
    expect("b? = 1\n", "unexpected token: \"=\"", 0, 0);
    expect("a = 1; a/b\n", NULL, 0, 0);
    expect("a/b\n", NULL, 0, 0);
    expect("case 1\nwhen 1\nwhen 1\nend\n", "duplicate when 1 in case", 0, 0);
    expect("x = 0x\n", "numeric literal without digits", 0, 0);
    // A failed member must terminate the declaration loop even before 'end'.
    expect("lib Foo\nbad\nend", "unexpected token: \"bad\"", 2, 1);
    expect("lib Foo\nfun bar : Int32\nend", NULL, 0, 0);
    CrAst ast = {0};
    CrParseResult result = cr_parse(&ast, SV_LIT("\xA7"), SV_LIT(""));
    CHECK(!result.ok && sv_find(result.error, SV_LIT("malformed UTF-8"), 0) != SV_NPOS);
    arena_free(&ast.arena);
    result = cr_parse(&ast, SV_LIT("x : Int32 = 1\nx\n"), SV_LIT(""));
    CHECK(result.ok);
    Str tree = cr_dump_ast(result.root);
    CHECK(sv_find(str_view(&tree), SV_LIT("Expressions 1:1-2:1 keyword=None\n"), 0) == 0);
    str_free(&tree);
    arena_free(&ast.arena);
    proof("x=1 #foo\n", "x = 1 # foo\n", true, true);
    proof("x=1 #foo\n", "x = 1\n", true, false);
    proof("x=1 #foo\n", "x = 2 # foo\n", false, true);
    proof("x = __LINE__", "\n\nx = __LINE__", true, true);
    proof("x = - 1", "x = -1", true, true);
    proof("{name: 1}", "{other: 1}", false, true);
    proof("foo(1, 2)", "foo(2, 1)", false, true);
    proof("macro foo\nx=1\nend", "macro foo\n  x = 1\nend", true, true);
    printf("mep-crystal-parse-test: %d checks passed\n", checks);
    return 0;
}
