// mep's Octave formatter, driven directly.
// --format [-w N] [--indent N] [--mh-style] FILE... formats files or stdin ('-').
#include "octave_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    OctaveFormatOptions options;
    octave_format_options_init(&options);
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const char *arg = argv[i];
        if ((!strcmp(arg, "-w") || !strcmp(arg, "--width")) && i + 1 < argc) {
            options.width = atoi(argv[++i]);
            continue;
        }
        if (!strcmp(arg, "--indent") && i + 1 < argc) {
            options.indent = atoi(argv[++i]);
            continue;
        }
        if (!strcmp(arg, "--mh-style")) {
            options.add_semicolons = true;
            options.converge = false;
            continue;
        }
        const bool read_stdin = !strcmp(arg, "-");
        FILE *input = read_stdin ? stdin : fopen(arg, "rb");
        Str source = {0};
        if (input) {
            char buffer[4096];
            size_t count;
            while ((count = fread(buffer, 1, sizeof(buffer), input)) != 0) str_append_n(&source, buffer, count);
            if (!read_stdin) fclose(input);
        }
        OctaveFormatResult result;
        octave_format(str_view(&source), &options, &result);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        octave_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

static Str format_text(StrView source, bool semicolons) {
    OctaveFormatOptions options;
    octave_format_options_init(&options);
    options.add_semicolons = semicolons;
    OctaveFormatResult result;
    octave_format(source, &options, &result);
    Str text = {0};
    if (result.ok) {
        text = result.text;
        result.text = (Str){0};
    } else {
        str_append(&text, SV_LIT("ERROR: "));
        str_append(&text, str_view(&result.error));
    }
    octave_format_result_free(&result);
    return text;
}

static void expect(StrView source, StrView expected, bool semicolons, int line) {
    Str text = format_text(source, semicolons);
    check(sv_eq(str_view(&text), expected), str_cstr(&text), line);
    str_free(&text);
}
#define EXPECT(src, expected, semicolons) expect(SV_LIT(src), SV_LIT(expected), (semicolons), __LINE__)

static void test_layout(void) {
    // Indentation: function bodies, blocks, switch cases twice.
    EXPECT("function r = f(x)\nif x\nr = 1;\nelse\nr = 2;\nend\nend\n",
           "function r = f(x)\n    if x\n        r = 1;\n    else\n        r = 2;\n    end\nend\n", false);
    EXPECT("switch x\ncase 1\ny = 2;\notherwise\ny = 3;\nend\n",
           "switch x\n    case 1\n        y = 2;\n    otherwise\n        y = 3;\nend\n", false);
    // Whitespace around operators, after commas, none inside brackets or around ':' and '^'.
    EXPECT("x=a+b*c.^ 2;\ny = f( a,b );\nz = v(1 : 3);\n", "x = a + b * c.^2;\ny = f(a, b);\nz = v(1:3);\n", false);
    // Unary operators and transposes.
    EXPECT("w = a+ -b' ;\n", "w = a + -b';\n", false);
    // Comments get a space; block comments are left alone.
    EXPECT("x = 1;%c\n#d\n%{\n  raw\n%}\n", "x = 1; % c\n# d\n%{\n  raw\n%}\n", false);
    // One statement per line; redundant brackets go.
    EXPECT("if (x>0), y = 1; end\n", "if x > 0\n    y = 1;\nend\n", false);
    EXPECT("for i=1:3 disp(i), end\n", "for i = 1:3\n    disp(i)\nend\n", false);
    EXPECT("z = f((a+b), c);\n", "z = f(a + b, c);\n", false);
    // Spurious row separators.
    EXPECT("y = {1, 2,};\nx = [1 2;\n3 4;];\n", "y = {1, 2};\nx = [1 2\n     3 4];\n", false);
    // Blank lines: at most one, none at the start, one around functions.
    EXPECT("\n\nx = 1;\n\n\n\ny = 2;\n", "x = 1;\n\ny = 2;\n", false);
    EXPECT("function a()\nend\nfunction b()\nend\n", "function a()\nend\n\nfunction b()\nend\n", false);
    // Continuation lines align with their bracket.
    EXPECT("a = f(1, ...\n2);\n", "a = f(1, ...\n      2);\n", false);
    // Tabs, trailing whitespace, CRLF, the final newline.
    EXPECT("if x\r\n\ty = 1;  \r\nend", "if x\n    y = 1;\nend\n", false);
    // Octave's own syntax.
    EXPECT("do\nx++;\nuntil x > 3\nunwind_protect\na = 1;\nunwind_protect_cleanup\nb = 2;\nend_unwind_protect\n",
           "do\n    x++;\nuntil x > 3\nunwind_protect\n    a = 1;\nunwind_protect_cleanup\n    b = "
           "2;\nend_unwind_protect\n",
           false);
    EXPECT("if x\ny = 1;\nendif\n", "if x\n    y = 1;\nendif\n", false);
    // Octave-only: a bracketed condition over lines keeps its brackets, postfix ++ hugs its
    // operand, and a comment line inside a `...` statement does not end it.
    EXPECT("if (a\n    || b)\nc = 1;\nend\n", "if (a\n    || b)\n    c = 1;\nend\n", false);
    EXPECT("if (r++ == n)\nx = r ++ + 1;\nend\n", "if r++ == n\n    x = r++ + 1;\nend\n", false);
    EXPECT("x = a | ...\n    ## c\n    b;\n", "x = a | ...\n    ## c\n    b;\n", false);
    EXPECT("f = [a; ...\n     # c\n     b];\n", "f = [a; ...\n     # c\n     b];\n", false);
}

static void test_semicolons(void) {
    // Off (the default): what Octave prints does not change.
    EXPECT("x = 1\ny = 2, z = 3\n", "x = 1\ny = 2\nz = 3\n", false);
    // mh_style's own rule.
    EXPECT("x = 1\ny = 2, z = 3\n", "x = 1;\ny = 2;\nz = 3;\n", true);
    // Extra terminators go either way; properties lose theirs.
    EXPECT("x = 1;;\n", "x = 1;\n", false);
    Str classdef = format_text(SV_LIT("classdef c\nproperties\na = 1;\nend\nend\n"), false);
    CHECK(sv_find(str_view(&classdef), SV_LIT("        a = 1\n"), 0) != SV_NPOS);
    str_free(&classdef);
}

static void test_refuses_and_keeps(void) {
    // A syntax error is refused, the input kept.
    const StrView bad_source = SV_LIT("x = (1;\n");
    OctaveFormatResult bad;
    octave_format(bad_source, NULL, &bad);
    CHECK(!bad.ok && sv_eq(str_view(&bad.text), bad_source) && bad.error.len);
    octave_format_result_free(&bad);
    // Whitespace-only input is returned as it is.
    EXPECT("  \n\n", "  \n\n", false);
    // Command syntax and strings are left alone.
    EXPECT("hold on\nformat long\ns = 'a  b';\n", "hold on\nformat long\ns = 'a  b';\n", false);
    // Matrix elements stay elements: no space appears inside [a -b].
    EXPECT("v = [a -b];\n", "v = [a -b];\n", false);
}

static void test_idempotent(void) {
    const char *srcs[] = {
        "function r = f(x)\nif x\nr = sprintf (\"%d\", ...\n             x);\nend\nend\n",
        "x = [1, 2, ...\n3];\n% c\ny = {'a', ...\n'b'};\n",
        "try, a = 1; catch err, disp(err); end\n",
    };
    for (size_t i = 0; i < sizeof(srcs) / sizeof(*srcs); ++i) {
        Str once = format_text(sv_from_cstr(srcs[i]), false);
        CHECK(!sv_starts_with(str_view(&once), SV_LIT("ERROR")));
        Str twice = format_text(str_view(&once), false);
        CHECK(sv_eq(str_view(&once), str_view(&twice)));
        str_free(&twice);
        str_free(&once);
    }
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--format")) return format_files(argc, argv);
    test_layout();
    test_semicolons();
    test_refuses_and_keeps();
    test_idempotent();
    printf("octave_format_test: %d checks passed\n", checks);
    return 0;
}
