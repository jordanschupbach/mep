// mep's APL formatter, driven directly.
//
// `mep-apl-format-test` runs the checks below;
// `mep-apl-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin), for tools/format_compare.py and by hand.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apl_format.h"
#include "base/fs.h"

static int g_checks;

static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    AplFormatOptions options = {100, 4};
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if ((!strcmp(arg, "-w") || !strcmp(arg, "--width")) && k + 1 < argc) {
            options.width = atoi(argv[++k]);
            continue;
        }
        if (!strcmp(arg, "--indent") && k + 1 < argc) {
            options.indent = atoi(argv[++k]);
            continue;
        }
        Str source = STR_INIT;
        if (!strcmp(arg, "-")) {
            char buffer[4096];
            size_t count;
            while ((count = fread(buffer, 1, sizeof buffer, stdin)) != 0)
                str_append_n(&source, buffer, count);
        } else {
            fs_read_file(arg, &source);
        }
        AplFormatResult result = apl_format(str_view(&source), &options);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        apl_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

static void expect(const char *in, const char *want, int line, int indent) {
    const AplFormatOptions options = {100, indent};
    AplFormatResult result = apl_format(sv_from_cstr(in), &options);
    const bool matches = result.ok && sv_eq_cstr(str_view(&result.text), want);
    if (!matches) {
        fprintf(stderr, "--- input ---\n%s\n--- want ---\n%s\n--- got (%s) ---\n%s\n",
                in, want, result.ok ? "ok" : str_cstr(&result.error), str_cstr(&result.text));
    }
    check(matches, "formatted as expected", line);
    AplFormatResult again = apl_format(str_view(&result.text), &options);
    check(again.ok && sv_eq(str_view(&again.text), str_view(&result.text)), "idempotent", line);
    apl_format_result_free(&again);
    apl_format_result_free(&result);
}
#define EXPECT(in, want) expect((in), (want), __LINE__, 4)

static void expect_refused(const char *in, const char *reason, int line) {
    AplFormatResult result = apl_format(sv_from_cstr(in), NULL);
    const bool matches = !result.ok && sv_find(str_view(&result.error), sv_from_cstr(reason), 0) != SV_NPOS;
    if (!matches) {
        fprintf(stderr, "--- input ---\n%s\n--- error: %s (want %s)\n", in, str_cstr(&result.error), reason);
    }
    check(matches && sv_eq_cstr(str_view(&result.text), in), "refused", line);
    apl_format_result_free(&result);
}
#define REFUSED(in, reason) expect_refused((in), (reason), __LINE__)

static void test_spacing(void) {
    // No spaces around ←, one around ⋄, one before a trailing comment, one after ⍝.
    EXPECT("x ← 1", "x←1");
    EXPECT("x+←  1 ⋄y←2⋄  z←3", "x+←1 ⋄ y←2 ⋄ z←3");
    // Only the gaps next to ← change: `x f←1` must never become `xf←1`.
    EXPECT("x f ← 1", "x f←1");
    EXPECT("x←1⍝note", "x←1 ⍝ note");
    EXPECT("⍝comment", "⍝ comment");
    EXPECT("⍝   indented doc code", "⍝   indented doc code");
    EXPECT("⍝⍝ banner ⍝⍝", "⍝⍝ banner ⍝⍝");
    EXPECT("⍝", "⍝");
    EXPECT("⍝∇ example", "⍝∇ example");
    // Strings are never touched, nor are their spaces.
    EXPECT("s ← 'a ← b ⋄ c⍝d'", "s←'a ← b ⋄ c⍝d'");
    EXPECT("s←\"gnu ← \\\" x\"", "s←\"gnu ← \\\" x\"");
    // Trailing whitespace goes; blank lines stay blank.
    EXPECT("x←1   \n   \ny←2\t", "x←1\n\ny←2");
    // Spacing elsewhere is kept: 1 2 3, f g, (a b).
    EXPECT("r ←  1  2   3 +  f  g (a  b)", "r←1  2   3 +  f  g (a  b)");
    // A diamond in brackets: still one space.
    EXPECT("x←(1⋄2)", "x←(1 ⋄ 2)");
}

static void test_control_structures(void) {
    EXPECT(":If x>0\ny←1\n:ElseIf x<0\ny←¯1\n:Else\ny←0\n:EndIf",
           ":If x>0\n    y←1\n:ElseIf x<0\n    y←¯1\n:Else\n    y←0\n:EndIf");
    EXPECT(":For i :In ⍳3\n:If i=2\n:Continue\n:EndIf\ns+←i\n:EndFor",
           ":For i :In ⍳3\n    :If i=2\n        :Continue\n    :EndIf\n    s+←i\n:EndFor");
    EXPECT(":Repeat\nx+←1\n:Until x>5", ":Repeat\n    x+←1\n:Until x>5");
    EXPECT(":Select c\n:Case 1\na\n:CaseList 2 3\nb\n:Else\nd\n:EndSelect",
           ":Select c\n:Case 1\n    a\n:CaseList 2 3\n    b\n:Else\n    d\n:EndSelect");
    EXPECT(":while x\nx-←1\n:end", ":while x\n    x-←1\n:end");
    EXPECT(":Trap 0\nf x\n:Else\n⎕←'failed'\n:EndTrap", ":Trap 0\n    f x\n:Else\n    ⎕←'failed'\n:EndTrap");
    // One-line structures stay one line.
    EXPECT(":If x ⋄ y ⋄ :EndIf\nz", ":If x ⋄ y ⋄ :EndIf\nz");
    // The opener's own indentation is kept at top level; the body follows it.
    EXPECT("  :If x\ny\n  :EndIf", "  :If x\n      y\n  :EndIf");
    // A comment line in a body is indented with it.
    EXPECT(":If x\n⍝ why\ny\n:EndIf", ":If x\n    ⍝ why\n    y\n:EndIf");
    // Indent width.
    expect(":If x\ny\n:EndIf", ":If x\n  y\n:EndIf", __LINE__, 2);
}

static void test_tradfns_and_dfns(void) {
    EXPECT("∇Z←A PLUS B;T\n⍝ Adds.\nT←A\n:If T>0\nZ←T+B\n:EndIf\n∇",
           "∇Z←A PLUS B;T\n  ⍝ Adds.\n  T←A\n  :If T>0\n      Z←T+B\n  :EndIf\n∇");
    // Labels keep their line.
    EXPECT("∇ R←Loop N\nR←0\nL1:R←R+1\n→(R<N)/L1\n∇", "∇ R←Loop N\n  R←0\n  L1:R←R+1\n  →(R<N)/L1\n∇");
    // Multi-line dfns: body one level in, the closing brace with its line.
    EXPECT("mean←{\n⍝ the mean\n(+/⍵)÷≢⍵\n}", "mean←{\n    ⍝ the mean\n    (+/⍵)÷≢⍵\n}");
    EXPECT("f←{\n⍵≤1:1\ng←{\n⍵+1\n}\ng ⍵\n}", "f←{\n    ⍵≤1:1\n    g←{\n        ⍵+1\n    }\n    g ⍵\n}");
    // One-line dfns are left alone.
    EXPECT("fact←{⍵≤1:1 ⋄ ⍵×∇ ⍵-1}", "fact←{⍵≤1:1 ⋄ ⍵×∇ ⍵-1}");
    // A namespace script with a tradfn and a dfn.
    EXPECT(":Namespace dm\n⍝ docs\n∇ R←Add Y\nR←Y+1\n∇\nMean←{\n(+/⍵)÷≢⍵\n}\n:EndNamespace",
           ":Namespace dm\n    ⍝ docs\n    ∇ R←Add Y\n      R←Y+1\n    ∇\n    Mean←{\n        (+/⍵)÷≢⍵\n    }\n"
           ":EndNamespace");
    // ∇⍫ closes too.
    EXPECT("∇ X\n1\n∇⍫", "∇ X\n  1\n∇⍫");
}

static void test_kept_as_is(void) {
    // )commands, ]user commands, a #! line.
    EXPECT("#!/usr/bin/apl --script\n  )LOAD  ws  \n]box on", "#!/usr/bin/apl --script\n  )LOAD  ws\n]box on");
    // Lines continuing a multi-line ( ) keep their indentation.
    EXPECT(":If x\nv←(1 2\n        3 4)\n:EndIf", ":If x\n    v←(1 2\n        3 4)\n:EndIf");
    // A Dyalog .aplf body (no ∇) at top level keeps its indentation.
    EXPECT(" r←Foo y\n r←2×y", " r←Foo y\n r←2×y");
}

static void test_refusals(void) {
    REFUSED("x←'open", "unterminated string");
    REFUSED(":If x\ny", "unclosed control structure");
    REFUSED("y\n:EndIf", "without a matching opening word");
    REFUSED(":If x\n:EndFor", "does not match");
    REFUSED("f←{\n⍵", "unclosed '{'");
    REFUSED("x)", "unbalanced");
    REFUSED("∇ F\n:If 1\n∇", "not closed before the ∇");
    REFUSED("∇ F\n1", "unclosed function");
}

static void test_tokens_preserved(void) {
    // A larger script, formatted, must lex to the same tokens: the formatter
    // checks it itself and would refuse otherwise.
    const char *src =
        "⍝ A GNU APL script\n"
        "⎕IO ← 0\n"
        "∇Z←A PLUS B\n"
        "Z←A+B\n"
        "∇\n"
        "+/ ⍳ 10 ⋄ 1 2 PLUS 3 4\n"
        "M ← 3 3 ⍴ ⍳ 9 ⋄ M[1;] ← 0 ⋄ ∘.×⍨ ⍳5\n"
        "x ← ¯1.5E¯3J2 ⍝comment\n"
        "]box on\n";
    AplFormatResult result = apl_format(sv_from_cstr(src), NULL);
    CHECK(result.ok);
    const StrView text = str_view(&result.text);
    CHECK(sv_find(text, SV_LIT("⎕IO←0\n"), 0) != SV_NPOS);
    CHECK(sv_find(text, SV_LIT("  Z←A+B\n"), 0) != SV_NPOS);
    CHECK(sv_find(text, SV_LIT("M←3 3 ⍴ ⍳ 9 ⋄ M[1;]←0 ⋄ ∘.×⍨ ⍳5"), 0) != SV_NPOS);
    AplFormatResult again = apl_format(text, NULL);
    CHECK(again.ok && sv_eq(str_view(&again.text), text));
    apl_format_result_free(&again);
    apl_format_result_free(&result);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    test_spacing();
    test_control_structures();
    test_tradfns_and_dfns();
    test_kept_as_is();
    test_refusals();
    test_tokens_preserved();
    printf("apl_format_test: %d checks passed\n", g_checks);
    return 0;
}
