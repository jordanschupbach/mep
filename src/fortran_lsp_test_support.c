// Native reader, lint, format, and module-scan assertions.
#include "fortran_lsp_test_support.h"

#include "fortran_lsp_query.h"
#include "fortran_lsp_format.h"
#include "fortran_lsp_module_files.h"
#include "fortran_lsp_text.h"
#include "fortran_parse_tokens.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int fortran_test_checks = 0;

void fortran_test_check(bool ok, const char *expr, const char *file, int line) {
    fortran_test_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, file, line);
    abort();
}

static FortranLspDocument *analyze_path(const char *text, const char *path) {
    StrList lines = fortran_source_lines(sv_from_cstr(text));
    FortranLspDocument *doc = fortran_lsp_analyze(&lines, sv_from_cstr(path), NULL);
    strlist_free(&lines);
    return doc;
}

static FortranLspDocument *analyze(const char *text) { return analyze_path(text, "x.f90"); }

static const FortranLintDiag *first_code(const FortranLspDocument *doc, const char *code) {
    for (size_t i = 0; i < doc->diags.len; i++) {
        const FortranLintDiag *diag = &doc->diags.items[i].diag;
        if (sv_eq(diag->code, sv_from_cstr(code))) return diag;
    }
    return NULL;
}

static bool has_code(const char *text, const char *code) {
    FortranLspDocument *doc = analyze(text);
    bool found = first_code(doc, code) != NULL;
    fortran_lsp_document_free(doc);
    return found;
}

static bool verdict_matches(const char *text, const char *path, const char *expected, bool substring) {
    Str result = fortran_diagnostic_check_source(sv_from_cstr(text), sv_from_cstr(path));
    bool matches = substring ? strstr(str_cstr(&result), expected) != NULL
                             : sv_eq(str_view(&result), sv_from_cstr(expected));
    str_free(&result);
    return matches;
}

const char *const fortran_test_sample =
    "module shapes\n"                                       // 0
    "  implicit none\n"                                     // 1
    "  integer, parameter :: dp = kind(1.0d0)\n"            // 2
    "  type :: circle\n"                                    // 3
    "    real(dp) :: radius = 1.0_dp\n"                     // 4
    "  end type circle\n"                                   // 5
    "contains\n"                                            // 6
    "  function area(c) result(a)\n"                        // 7
    "    type(circle), intent(in) :: c\n"                   // 8
    "    real(dp) :: a\n"                                   // 9
    "    a = 3.14159_dp * c%radius**2\n"                    // 10
    "  end function area\n"                                 // 11
    "  subroutine show(c, n)\n"                             // 12
    "    type(circle), intent(in) :: c\n"                   // 13
    "    integer, intent(in) :: n\n"                        // 14
    "    integer :: i\n"                                    // 15
    "    do i = 1, n\n"                                     // 16
    "      print *, area(c), sqrt(c%radius)\n"              // 17
    "    end do\n"                                          // 18
    "  end subroutine show\n"                               // 19
    "end module shapes\n";                                  // 20

static void test_reader(void) {
    // free form: units, constructs, labels
    CHECK(verdict_matches(fortran_test_sample, "t.f90", "", false));
    CHECK(verdict_matches("program p\n  x = 1\nend program p\n", "t.f90", "", false));
    CHECK(verdict_matches("end\n", "t.f90", "", false));  // an empty main program
    CHECK(verdict_matches("subroutine s(a, *)\n  call t(a, *10)\n10 continue\nend\n", "t.f90", "", false));
    // fixed form, with continuation, comments, blank-free keywords
    const char *fixed =
        "C     a comment\n"
        "      PROGRAM MAIN\n"
        "      DOUBLE PRECISION X\n"
        "      DO 10 I = 1,\n"
        "     &  10\n"
        "*        another comment\n"
        "        X = X + I\n"
        "   10 CONTINUE\n"
        "      GOTO20\n"
        "   20 CALLFOO(X)\n"
        "      END\n";
    CHECK(verdict_matches(fixed, "t.f", "", false));
    // the preprocessor model
    CHECK(verdict_matches("#define N 3\n#if N > 2\nprogram p\n#else\nprogram p(\n#endif\nend program\n", "t.F90", "", false));
    // gfortran's messages, where gfortran reports them
    CHECK(verdict_matches("program p\n  call foo(\nend program\n", "t.f90", "2: Syntax error in CALL statement at (1)", false));
    CHECK(verdict_matches("program p\n  x = 1\n  else\nend program\n", "t.f90", "3: Unexpected ELSE statement at (1)", false));
    CHECK(verdict_matches("program p\n  do i = 1, 2\n  end if\nend program\n", "t.f90", "3: Expecting END DO statement at (1)", false));
    CHECK(verdict_matches("subroutine s\nend subroutine t\n", "t.f90", "2: Expected label 's' for END SUBROUTINE statement at (1)", false));
    CHECK(verdict_matches("module m\n", "t.f90", "0: Unexpected end of file", false));
    CHECK(verdict_matches("program p\n  frobnicate\nend\n", "t.f90", "2: Unclassifiable statement at (1)", false));
    CHECK(verdict_matches("program p\n  if (x > 1 then\nend\n", "t.f90", "IF", true));
    CHECK(verdict_matches("module m\ncontains\n  integer :: x\nend module\n", "t.f90", "3: Unexpected data declaration statement in CONTAINS section at (1)", false));
    CHECK(verdict_matches("program p\n  x = 1\n  integer :: y\nend\n", "t.f90", "3: Unexpected data declaration statement at (1)", false));
    CHECK(verdict_matches("program p\n  select case (i)\n  x = 1\n  end select\nend\n", "t.f90", "CASE", true));
    // statement functions in the specification part are not executable statements
    CHECK(verdict_matches("program p\n  f(x) = x * 2\n  real :: y\n  y = f(1.0)\nend\n", "t.f90", "", false));
    // structure: units and their constructs
    StrList lines = fortran_source_lines(sv_from_cstr(fortran_test_sample));
    FortranParsedSource src = {0};
    fortran_source_read(&lines, (FortranReaderOptions){false, 72, 0}, &src);
    strlist_free(&lines);
    int units = 0;
    for (size_t i = 0; i < src.constructs.len; i++) {
        FortranStmtKind kind = src.constructs.items[i].kind;
        if (kind == FORTRAN_STMT_Function || kind == FORTRAN_STMT_Subroutine) units++;
    }
    fortran_source_free(&src);
    CHECK(units == 2);
    CHECK(fortran_path_fixed_form(SV_LIT("a.f")));
    CHECK(!fortran_path_fixed_form(SV_LIT("a.F90")));
    CHECK(fortran_path_preprocessed(SV_LIT("a.F90")));
    CHECK(!fortran_path_preprocessed(SV_LIT("a.f90")));
}

static void test_syntax_errors(void) {
    FortranLspDocument *doc = analyze("program p\n  call foo(\nend program\n");
    CHECK(doc->diags.len);
    const FortranLintDiag *diag = &doc->diags.items[0].diag;
    CHECK(sv_eq(diag->code, SV_LIT("syntax-error")));
    CHECK(diag->pos.line == 1);
    CHECK(sv_eq(diag->message, SV_LIT("Syntax error in CALL statement")));
    CHECK(fortran_diagnostic_fails(diag->severity));
    Str formatted = fortran_diagnostic_format(SV_LIT("x.f90"), diag);
    CHECK(sv_eq(str_view(&formatted), SV_LIT("x.f90:2:11: error: Syntax error in CALL statement [syntax-error]")));
    str_free(&formatted);
    fortran_lsp_document_free(doc);
    doc = analyze(fortran_test_sample);
    CHECK(!doc->diags.len);
    fortran_lsp_document_free(doc);
}

static void test_lints(void) {
    // undeclared names under IMPLICIT NONE
    FortranLspDocument *doc = analyze("subroutine s\n  implicit none\n  real :: a\n  a = b + 1\nend\n");
    const FortranLintDiag *d = first_code(doc, "undeclared");
    CHECK(d && d->pos.line == 3 && d->pos.col == 6);
    // ... but not without it, nor for intrinsics, nor when a module we cannot see is used
    CHECK(!has_code("subroutine s\n  real :: a\n  a = b + 1\nend\n", "undeclared"));
    CHECK(!has_code("subroutine s\n  implicit none\n  real :: a\n  a = sqrt(2.0)\nend\n",
                   "undeclared"));
    CHECK(!has_code("subroutine s\n  use other\n  implicit none\n  real :: a\n  a = b\nend\n",
                   "undeclared"));
    // host association and same-file modules
    CHECK(!has_code(
                       "module m\n  implicit none\n  real :: g\nend module\nprogram p\n  use m\n  implicit none\n  g = 1\n"
                       "contains\n  subroutine t\n    g = 2\n  end subroutine\nend program\n",
                   "undeclared"));
    // unused locals
    fortran_lsp_document_free(doc);
    doc = analyze("subroutine s(x)\n  real :: x, unused\n  x = 1\nend\n");
    d = first_code(doc, "unused-variable");
    CHECK(d && d->pos.line == 1 && d->unnecessary);
    CHECK(d && strstr(d->message.ptr, "unused"));
    CHECK(!has_code(fortran_test_sample, "unused-variable"));
    // labels referenced but never defined
    fortran_lsp_document_free(doc);
    doc = analyze("program p\n  goto 20\n10 continue\nend\n");
    d = first_code(doc, "undefined-label");
    CHECK(d && d->pos.line == 1);
    CHECK(!has_code("program p\n  goto 10\n10 continue\nend\n", "undefined-label"));
    // long free-form lines
    Str longline = str_from(SV_LIT("program p\n  x = 1"));
    for (int i = 0; i < 140; i++) str_append(&longline, SV_LIT(" "));
    str_append(&longline, SV_LIT("+ 2\nend\n"));
    CHECK(has_code(str_cstr(&longline), "line-too-long"));
    str_free(&longline);
    Str longcomment = str_from(SV_LIT("program p\n  x = 1 !"));
    for (int i = 0; i < 140; i++) str_append(&longcomment, SV_LIT("c"));
    str_append(&longcomment, SV_LIT("\nend\n"));
    CHECK(!has_code(str_cstr(&longcomment), "line-too-long"));
    str_free(&longcomment);
    fortran_lsp_document_free(doc);
}

static void test_format(void) {
    Str error = {0};
    FortranFormatEdit edit = {0};
    StrList unformatted = fortran_source_lines(SV_LIT("program p\nx=1\nend program p"));
    CHECK(fortran_lsp_format_edit(&unformatted, SV_LIT("a.f90"), &edit, &error));
    CHECK(!error.len);
    CHECK(strstr(str_cstr(&edit.text), "   x = 1"));
    str_free(&edit.text);
    StrList formatted = fortran_source_lines(SV_LIT("program p\n   x = 1\nend program p"));
    CHECK(!fortran_lsp_format_edit(&formatted, SV_LIT("a.f90"), &edit, &error));
    CHECK(!error.len);
    StrList fixed = fortran_source_lines(SV_LIT("      X=1\n      END"));
    CHECK(!fortran_lsp_format_edit(&fixed, SV_LIT("a.f"), &edit, &error));
    CHECK(error.len);
    str_free(&error);
    strlist_free(&unformatted);
    strlist_free(&formatted);
    strlist_free(&fixed);
}

static void test_module_scan(void) {
    StrList names = fortran_lsp_scan_modules(SV_LIT(
        "MODULE Alpha\n  module procedure foo\nend module alpha\n  module beta ! c\nsubmodule (alpha) gamma\n"
        "module function f()\nmodule\n"));
    CHECK(names.len == 2 && sv_eq(str_view(&names.items[0]), SV_LIT("alpha")) &&
          sv_eq(str_view(&names.items[1]), SV_LIT("beta")));
    CHECK(fortran_module_source_name(SV_LIT("a.F90")) && fortran_module_source_name(SV_LIT("b.f")) && fortran_module_source_name(SV_LIT("c.for")) &&
          !fortran_module_source_name(SV_LIT("d.c")) && !fortran_module_source_name(SV_LIT("mod")));
    strlist_free(&names);
}

void fortran_test_reader_and_lints(void) {
    test_reader();
    test_syntax_errors();
    test_lints();
}

void fortran_test_format_and_module_scan(void) {
    test_format();
    test_module_scan();
}

static FortranLspDocument *analyze_sample_with_line(StrView replacement) {
    StrList lines = fortran_source_lines(sv_from_cstr(fortran_test_sample));
    str_set(&lines.items[17], replacement);
    FortranLspDocument *doc = fortran_lsp_analyze(&lines, SV_LIT("x.f90"), NULL);
    strlist_free(&lines);
    return doc;
}

typedef struct CompletionCheck {
    StrView label;
    size_t count;
    bool found;
} CompletionCheck;

static void check_completion(void *data, FortranNativeCompletion item) {
    CompletionCheck *check = data;
    check->count++;
    check->found = check->found || sv_eq(item.label, check->label);
}

static void test_completion(void) {
    FortranLspDocument *doc = analyze(fortran_test_sample);
    CompletionCheck check = {0};
    fortran_document_complete(doc, 17, 15, check_completion, &check);
    fortran_lsp_document_free(doc);
    const struct {
        const char *line, *label;
        int col;
        bool only_match;
    } cases[] = {
        {"      print *, ar", "area", 17, false},
        {"      print *, c%ra", "radius", 19, true},
        {"      x = sqr", "sqrt", 13, false},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        doc = analyze_sample_with_line(sv_from_cstr(cases[i].line));
        check = (CompletionCheck){.label = sv_from_cstr(cases[i].label)};
        fortran_document_complete(doc, 17, cases[i].col, check_completion, &check);
        CHECK(check.found && (!cases[i].only_match || check.count == 1));
        fortran_lsp_document_free(doc);
    }
    doc = analyze("program p\n  use iso_\nend\n");
    check = (CompletionCheck){.label = SV_LIT("iso_c_binding")};
    fortran_document_complete(doc, 1, 9, check_completion, &check);
    CHECK(check.found);
    fortran_lsp_document_free(doc);
}

static bool hover_contains(const FortranLspDocument *doc, int line, int col, const char *text) {
    FortranNativeHover hover = fortran_document_hover(doc, line, col);
    bool matches = hover.text.ptr && strstr(hover.text.ptr, text);
    str_free(&hover.text);
    return matches;
}

static void test_hover_and_signature(void) {
    FortranLspDocument *doc = analyze(fortran_test_sample);
    CHECK(hover_contains(doc, 17, 15, "function area(c)"));
    CHECK(hover_contains(doc, 17, 25, "SQRT"));
    CHECK(hover_contains(doc, 15, 15, "integer :: i"));
    fortran_lsp_document_free(doc);
    doc = analyze_sample_with_line(SV_LIT("      call show(c, "));
    FortranNativeSignatureHelp help = fortran_document_signature(doc, 17, 19);
    CHECK(help.signatures.len && sv_eq(str_view(&help.signatures.items[help.active_signature].label),
                                       SV_LIT("show(c, n)")) && help.active_param == 1);
    fortran_document_signature_free(&help);
    fortran_lsp_document_free(doc);
    doc = analyze_sample_with_line(SV_LIT("      x = merge(a, "));
    help = fortran_document_signature(doc, 17, 19);
    CHECK(help.signatures.len && help.active_param == 1 && help.signatures.items[help.active_signature].params.len == 3);
    fortran_document_signature_free(&help);
    fortran_lsp_document_free(doc);
}

static void count_span(void *data, FortranRefSpan span, bool definition) {
    (void)span;
    (void)definition;
    size_t *count = data;
    ++*count;
}

static void test_navigation(void) {
    FortranLspDocument *doc = analyze(fortran_test_sample);
    FortranNativeLocation def = fortran_document_definition(doc, 17, 15);
    CHECK(def.found && def.span.line == 7);
    def = fortran_document_definition(doc, 17, 29);
    CHECK(def.found && def.span.line == 12);
    def = fortran_document_definition(doc, 10, 24);
    CHECK(def.found && def.span.line == 4);
    size_t count = 0;
    fortran_document_references(doc, 2, 25, count_span, &count);
    CHECK(count >= 4);
    Str error = {0};
    count = 0;
    CHECK(fortran_document_rename(doc, 15, 15, SV_LIT("k"), count_span, &count, &error));
    CHECK(!error.len && count == 2);
    count = 0;
    CHECK(!fortran_document_rename(doc, 15, 15, SV_LIT("n"), count_span, &count, &error));
    CHECK(count == 0 && error.len);
    str_clear(&error);
    CHECK(!fortran_document_rename(doc, 15, 15, SV_LIT("9x"), count_span, &count, &error));
    CHECK(count == 0 && error.len);
    FortranNativeRenameTarget target = fortran_document_prepare_rename(doc, 12, 13);
    CHECK(target.found && sv_eq(target.placeholder, SV_LIT("show")));
    str_clear(&error);
    CHECK(fortran_document_rename(doc, 12, 13, SV_LIT("display"), count_span, &count, &error));
    CHECK(count == 2);
    str_free(&error);
    fortran_lsp_document_free(doc);
}

typedef ARRAY(FortranOutlineSymbol) Outline;

static void collect_outline(void *data, const FortranOutlineSymbol *symbol) {
    Outline *outline = data;
    array_push(outline, *symbol);
}

typedef struct FoldCheck { bool module, loop; } FoldCheck;

static void check_fold(void *data, int start, int end, bool comment) {
    (void)comment;
    FoldCheck *check = data;
    check->module = check->module || (start == 0 && end == 20);
    check->loop = check->loop || (start == 16 && end == 18);
}

static void test_outline_and_folds(void) {
    FortranLspDocument *doc = analyze(fortran_test_sample);
    Outline outline = ARRAY_INIT;
    fortran_document_outline(doc, collect_outline, &outline);
    bool mod = false, area = false, circle = false, radius = false, dp = false;
    for (size_t i = 0; i < outline.len; i++) {
        FortranOutlineSymbol s = outline.items[i];
        mod = mod || (sv_eq(s.name, SV_LIT("shapes")) && s.kind == FORTRAN_OUTLINE_MODULE);
        area = area || (sv_eq(s.name, SV_LIT("area")) && s.kind == FORTRAN_OUTLINE_FUNCTION && s.parent >= 0);
        circle = circle || (sv_eq(s.name, SV_LIT("circle")) && s.kind == FORTRAN_OUTLINE_CLASS);
        radius = radius || (sv_eq(s.name, SV_LIT("radius")) && s.kind == FORTRAN_OUTLINE_FIELD);
        dp = dp || (sv_eq(s.name, SV_LIT("dp")) && s.kind == FORTRAN_OUTLINE_CONSTANT);
    }
    CHECK(mod && area && circle && radius && dp);
    FoldCheck folds = {0};
    fortran_document_folds(doc, check_fold, &folds);
    CHECK(folds.module && folds.loop);
    fortran_lsp_document_free(doc);

    doc = analyze_path("      SUBROUTINE FOO(X)\n      IF (X .GT. 0) THEN\n        X = 0\n      END IF\n      END\n", "a.f");
    array_clear(&outline);
    fortran_document_outline(doc, collect_outline, &outline);
    CHECK(outline.len == 1 && sv_eq(outline.items[0].name, SV_LIT("FOO")));
    CHECK(!doc->diags.len);
    array_free(&outline);
    fortran_lsp_document_free(doc);
}

static void test_robustness(void) {
    // nothing here may crash or hang
    const char *inputs[] = {"", "\n", "(", ")", "end", "end end", "&", "&&&", "'", "\"", "!", "#if", "#endif",
                            "program", "subroutine", "function f(", "do", "if (", "select case", "type", "type(",
                            "x(((((((", "a%b%c%", "call", "use", "use ,", "implicit", "module procedure",
                            "interface operator(", "10", "10 10", ";", ";;", "x = (/", "x = [", "print *,",
                            "      X\n     &Y", "C\n*\n", "#define f(x) x\nf(", "end do", "contains", "else"};
    const char *paths[] = {"a.f90", "a.f", "a.F90"};
    for (size_t i = 0; i < sizeof inputs / sizeof inputs[0]; i++) {
        for (size_t p = 0; p < sizeof paths / sizeof paths[0]; p++) {
            FortranLspDocument *doc = analyze_path(inputs[i], paths[p]);
            Outline outline = ARRAY_INIT;
            fortran_document_outline(doc, collect_outline, &outline);
            array_free(&outline);
            FoldCheck folds = {0};
            fortran_document_folds(doc, check_fold, &folds);
            CompletionCheck completion = {0};
            fortran_document_complete(doc, 0, 1, check_completion, &completion);
            FortranNativeHover hover = fortran_document_hover(doc, 0, 0);
            str_free(&hover.text);
            FortranNativeSignatureHelp help = fortran_document_signature(doc, 0, 3);
            fortran_document_signature_free(&help);
            size_t count = 0;
            fortran_document_references(doc, 0, 0, count_span, &count);
            fortran_document_complete(doc, 5, 5, check_completion, &completion);
            fortran_lsp_document_free(doc);
        }
    }
    Str text = str_from(SV_LIT("program p\nx = "));
    for (int i = 0; i < 2000; i++) str_append(&text, SV_LIT("("));
    str_append(&text, SV_LIT("\nend\n"));
    fortran_lsp_document_free(analyze(str_cstr(&text)));
    str_set(&text, SV_LIT("program p\n"));
    for (int i = 0; i < 3000; i++) str_append(&text, SV_LIT("do\n"));
    fortran_lsp_document_free(analyze(str_cstr(&text)));
    str_free(&text);
    CHECK(true);
}

void fortran_test_editor_queries(void) {
    test_completion();
    test_hover_and_signature();
    test_navigation();
    test_outline_and_folds();
    test_robustness();
}
