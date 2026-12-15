// mep's Fish formatter, driven directly.
//
// `mep-fish-format-test` runs the checks below;
// `mep-fish-format-test --format [-w N] [--indent N] FILE...` prints each file
// formatted ('-' reads stdin), for tools/format_compare.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fish_format.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static Str read_input(const char *path) {
    FILE *in = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
    Str text = STR_INIT;
    if (!in) return text;
    char buffer[4096];
    size_t len;
    while ((len = fread(buffer, 1, sizeof buffer, in)) != 0) str_append_n(&text, buffer, len);
    if (in != stdin) fclose(in);
    return text;
}

static int format_files(int argc, char **argv) {
    int indent = 4, status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if ((strcmp(arg, "-w") == 0 || strcmp(arg, "--width") == 0) && k + 1 < argc) {
            k++;
            continue;
        }
        if (strcmp(arg, "--indent") == 0 && k + 1 < argc) {
            indent = atoi(argv[++k]);
            continue;
        }
        Str text = read_input(arg);
        FishFormatResult result = fish_format(str_view(&text), indent);
        if (result.ok) fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        fish_format_result_free(&result);
        str_free(&text);
    }
    return status;
}

// Input and fish_indent's output for it (fish 4.8), byte for byte.
typedef struct FormatCase {
    const char *in, *want;
} FormatCase;
static const FormatCase cases[] = {
        {"if true\necho  hi\nend",
         "if true\n    echo hi\nend\n"},
        {"function f -a x\nset -l y $x;   echo $y\nend\n",
         "function f -a x\n    set -l y $x\n    echo $y\nend\n"},
        {"if test -n x; and test -z y\necho a\nelse if false\necho b\nelse\necho c\nend",
         "if test -n x; and test -z y\n    echo a\nelse if false\n    echo b\nelse\n    echo c\nend\n"},
        {"while read -l line; or true\necho $line\nend",
         "while read -l line; or true\n    echo $line\nend\n"},
        {"switch $x\ncase 'a*' b\necho one\ncase '*'\necho two\nend",
         "switch $x\n    case 'a*' b\n        echo one\n    case '*'\n        echo two\nend\n"},
        {"for i in (seq 3); echo $i; end",
         "for i in (seq 3)\necho $i\nend\n"},
        {"begin; echo a; end",
         "begin\necho a\nend\n"},
        {"{ echo a; echo b; }",
         "{ echo a; echo b; }\n"},
        {"{\necho a\n}",
         "{\n    echo a\n}\n"},
        {"echo 'hi'  \"there\"  'a b'",
         "echo hi there 'a b'\n"},
        {"echo a >  out 2> /dev/null",
         "echo a >out 2>/dev/null\n"},
        {"echo a | \\\n  cat",
         "echo a | cat\n"},
        {"echo a \\\n  b \\\n  c",
         "echo a \\\n    b \\\n    c\n"},
        {"set x (\necho a\necho b\n)",
         "set x (\necho a\necho b\n)\n"},
        {"echo \"$(\necho a\n)\"",
         "echo \"$(\necho a\n)\"\n"},
        {"\n\n# a comment\necho a   # trailing\n\n\n\necho b\n\n\n",
         "# a comment\necho a # trailing\n\necho b\n"},
        {"echo a; and echo b",
         "echo a; and echo b\n"},
        {"not true; or false",
         "not true; or false\n"},
        {"echo a &&\necho b ||\necho c",
         "echo a &&\n    echo b ||\n    echo c\n"},
        {"echo a |\n# note\ncat",
         "echo a |\n    # note\n    cat\n"},
        {"echo 'multi\nline string'\n",
         "echo 'multi\nline string'\n"},
        {"a=1 b=2 \\\n  echo $a",
         "a=1 b=2 \\\n    echo $a\n"},
        {"time sleep 1",
         "time sleep 1\n"},
        {"echo ;;; echo b",
         "echo\necho b\n"},
        {"",
         "\n"},
};

static void test_cases(void) {
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const FormatCase *c = &cases[i];
        FishFormatResult result = fish_format(sv_from_cstr(c->in), 4);
        bool matches = sv_eq_cstr(str_view(&result.text), c->want);
        if (!result.ok || !matches)
            fprintf(stderr, "input:\n%s\ngot:\n%s\nwant:\n%s\n", c->in, str_cstr(&result.text), c->want);
        CHECK(result.ok && matches);
        // One-line blocks get indentation on a second pass, as in fish_indent.
        if (strchr(c->in, '\n') || !strstr(c->in, "end")) {
            FishFormatResult twice = fish_format(str_view(&result.text), 4);
            CHECK(sv_eq(str_view(&twice.text), str_view(&result.text)));
            fish_format_result_free(&twice);
        }
        fish_format_result_free(&result);
    }
}

static void test_refusals(void) {
    FishFormatResult result = fish_format(sv_from_cstr("echo 'abc"), 4);
    CHECK(!result.ok && sv_eq_cstr(str_view(&result.text), "echo 'abc") && result.error_line == 1);
    fish_format_result_free(&result);

    Str deep = STR_INIT;
    for (int i = 0; i < 3000; i++) str_append_cstr(&deep, "begin\n");
    result = fish_format(str_view(&deep), 4);
    CHECK(!result.ok && sv_eq(str_view(&result.text), str_view(&deep)));
    fish_format_result_free(&result);
    str_free(&deep);

    result = fish_format(sv_from_cstr("if true\necho a\n"), 4);
    CHECK(result.ok && sv_eq_cstr(str_view(&result.text), "if true\n    echo a\n"));
    fish_format_result_free(&result);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    test_cases();
    test_refusals();
    printf("fish_format_test: %d checks passed\n", checks);
    return 0;
}
