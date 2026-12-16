// mep's Tcl formatter, driven directly.
//
// `mep-tcl-format-test` runs the checks below;
// `mep-tcl-format-test --format [-w N] [--indent N] FILE...` prints each file
// formatted ('-' reads stdin), for tools/format_compare.py.
#include "tcl_format.h"
#include "base/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    TclFormatOptions opts = TCL_FORMAT_OPTIONS_INIT;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if ((!strcmp(arg, "-w") || !strcmp(arg, "--width")) && k + 1 < argc) {
            opts.width = atoi(argv[++k]);
            continue;
        }
        if (!strcmp(arg, "--indent") && k + 1 < argc) {
            const char *value = argv[++k];
            if (!strcmp(value, "tab"))
                opts.tabs = true;
            else
                opts.indent = atoi(value);
            continue;
        }

        Str src = {0};
        if (!strcmp(arg, "-")) {
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, stdin)))
                str_append_n(&src, buf, n);
        } else
            fs_read_file(arg, &src);
        TclFormatResult r;
        r = tcl_format_source(str_view(&src), &opts);
        if (!r.ok) {
            fprintf(stderr, "%s:%d: %s\n", arg, r.error_line, str_cstr(&r.error));
            status = 1;
        } else
            fwrite(str_cstr(&r.text), 1, r.text.len, stdout);
        tcl_format_result_free(&r);
        str_free(&src);
    }
    return status;
}

static void expect_with(const char *input, const char *expected, const TclFormatOptions *opts) {
    TclFormatResult r = tcl_format_source(sv_from_cstr(input), opts);
    if (!r.ok || !sv_eq_cstr(str_view(&r.text), expected))
        fprintf(stderr, "input:\n%s\nwant:\n%s\ngot (ok=%d %s):\n%s\n", input, expected, r.ok, str_cstr(&r.error),
                str_cstr(&r.text));
    CHECK(r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), expected));
    TclFormatResult again = tcl_format_source(str_view(&r.text), opts);
    CHECK(again.ok);
    CHECK(sv_eq(str_view(&again.text), str_view(&r.text)));
    tcl_format_result_free(&r);
    tcl_format_result_free(&again);
}
static void expect(const char *input, const char *expected) {
    expect_with(input, expected, NULL);
}
static void expect_refused(const char *input) {
    TclFormatResult r = tcl_format_source(sv_from_cstr(input), NULL);
    CHECK(!r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), input));
    CHECK(r.error.len);
    tcl_format_result_free(&r);
}
static void nested(const char *prefix, const char *open, const char *body, const char *close, int count,
                   const char *suffix) {
    Str src = str_from_cstr(prefix);
    for (int i = 0; i < count; i++)
        str_append_cstr(&src, open);
    str_append_cstr(&src, body);
    for (int i = 0; i < count; i++)
        str_append_cstr(&src, close);
    str_append_cstr(&src, suffix);
    expect_refused(str_cstr(&src));
    str_free(&src);
}
static void rules(void) {
    // Script arguments of builtins are reindented; words are single-spaced.
    expect("proc  foo {a  b} {\nset x 1\n      puts   $x\n}\n", "proc foo {a b} {\n    set x 1\n    puts $x\n}\n");
    // One-line bodies stay on one line; empty ones become {}.
    expect("if {$a} {  puts hi  } else {   }\n", "if {$a} {puts hi} else {}\n");
    // Expressions get one space around binary operators.
    expect("expr {$a+1*(2-$b)}\n", "expr {$a + 1 * (2 - $b)}\n");
    expect("set x [expr {max($a,$b) ? -$a : !$b}]\n", "set x [expr {max($a, $b) ? -$a : !$b}]\n");
    expect("expr 1+2\n", "expr 1 + 2\n");
    // Multi-line expressions open on their own line.
    expect("if {$a &&\n  $b} {\nfoo\n}\n", "if {\n    $a &&\n    $b\n} {\n    foo\n}\n");
    // A body given as a bare or quoted word is braced.
    expect("if 1 foo\n", "if 1 {foo}\n");
    expect("eval foo bar\n", "eval {foo bar}\n");
    expect("after 100 set x 1\n", "after 100 {set x 1}\n");
    // proc's argument list is braced and its defaults are lists.
    expect("proc f a {}\n", "proc f {a} {}\n");
    expect("proc f {a   {b  1}} {}\n", "proc f {a {b 1}} {}\n");
    // switch arms are scripts, `-` fall-throughs stay.
    expect("switch $x {\na -\nb {foo}\n  default {bar;baz}\n}\n",
           "switch $x {\n    a -\n    b {foo}\n    default {bar; baz}\n}\n");
    // Blank lines: at most two; none at the start or end.
    expect("\n\nfoo\n\n\n\n\nbar\n\n\n", "foo\n\n\nbar\n");
    // Commands on one line keep their `;`, comments their ` ;#`.
    expect("a;b  ;  c\nd   ;# note   \n", "a; b; c\nd ;# note\n");
    // A comment on the opening brace's line stays there.
    expect("proc f {} { # note\nfoo\n}\n", "proc f {} { # note\n    foo\n}\n");
    // Continuation lines: `\` plus one indent.
    expect("cmd a \\\n        b \\\n  c\n", "cmd a \\\n    b \\\n    c\n");
    // Command substitutions with several commands on several lines.
    expect("puts [\nfoo\nbar]\n", "puts [\n    foo\n    bar\n]\n");
    expect("puts [foo;bar]\n", "puts [foo; bar]\n");
    // Data in braces and quotes is copied verbatim.
    expect("set l {a\n   b  c}\nset s \"x   y\"\n", "set l {a\n   b  c}\nset s \"x   y\"\n");
    // namespace eval bodies are scripts too.
    expect("namespace eval ns {\nvariable x\n}\n", "namespace eval ns {\n    variable x\n}\n");
    // tclfmt-disable ... tclfmt-enable is copied as it stands.
    expect("# tclfmt-disable\nset   a  1\n  # tclfmt-enable\nset   b 2\n",
           "# tclfmt-disable\nset   a  1\n  # tclfmt-enable\nset b 2\n");
    // CRLF reads as LF.
    expect("set a 1\r\nset b 2\r\n", "set a 1\nset b 2\n");
    // Deliberate departures from tclfmt, which would change meaning:
    // `$a()` keeps its empty index ...
    expect("puts $a()\n", "puts $a()\n");
    // ... and a comment continued by a backslash onto a blank line keeps it.
    expect("# a \\\n\nputs b\n", "# a \\\n\nputs b\n");
}

static void options(void) {
    TclFormatOptions two = TCL_FORMAT_OPTIONS_INIT;
    two.indent = 2;
    expect_with("proc f {} {\nfoo\n}\n", "proc f {} {\n  foo\n}\n", &two);
    TclFormatOptions tabs = TCL_FORMAT_OPTIONS_INIT;
    tabs.tabs = true;
    expect_with("proc f {} {\nfoo\n}\n", "proc f {} {\n\tfoo\n}\n", &tabs);
    TclFormatOptions braces = TCL_FORMAT_OPTIONS_INIT;
    braces.spaces_in_braces = true;
    expect_with("if {$a} {foo}\n", "if { $a } { foo }\n", &braces);
    TclFormatOptions flat = TCL_FORMAT_OPTIONS_INIT;
    flat.indent_namespace_eval = false;
    expect_with("namespace eval ns {\n  variable x\n}\n", "namespace eval ns {\nvariable x\n}\n", &flat);
    TclFormatOptions blank = TCL_FORMAT_OPTIONS_INIT;
    blank.max_blank_lines = 0;
    expect_with("a\n\n\nb\n", "a\nb\n", &blank);
}

static void refusals(void) {
    expect_refused("proc f {} {\n  puts x\n"); // unclosed brace
    expect_refused("puts \"abc\n");            // unclosed quote
    expect_refused("puts [foo\n");             // unclosed bracket
    expect_refused("set a {b}c\n");            // junk after a braced word
    expect_refused("if {1 +* 2} {}\n");        // not an expression
    expect_refused("puts \xff\n");             // not UTF-8

    TclFormatResult r = tcl_format_source(SV_LIT("puts a\nproc f {} {\n"), NULL);
    CHECK(!r.ok);
    CHECK(r.error_line == 2);
    tcl_format_result_free(&r);
    nested("puts ", "[", "", "]", 5000, "\n");
    nested("", "if 1 {", "x", "}", 300, "\n");
    nested("expr {", "(", "1", ")", 2000, "}\n");
    expect("if $cond $body\n", "if $cond $body\n");
    expect("expr {$}\n", "expr {$}\n");
}
int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--format")) return format_files(argc, argv);
    rules();
    options();
    refusals();
    TclFormatResult once = tcl_format_source(SV_LIT("x\n"), NULL);
    TclFormatResult again = tcl_format_source(str_view(&once.text), NULL);
    CHECK(sv_eq(str_view(&once.text), str_view(&again.text)));
    tcl_format_result_free(&again);
    tcl_format_result_free(&once);
    printf("tcl_format_test: %d checks passed\n", g_checks);
    return 0;
}
