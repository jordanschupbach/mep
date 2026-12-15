// GAP formatter tests and the --format/--check drivers.
#include "base/fs.h"
#include "gap_cursor.h"
#include "gap_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static Str slurp(const char *path) {
    Str text = {0};
    if (strcmp(path, "-") == 0) {
        char buffer[8192];
        size_t count;
        while ((count = fread(buffer, 1, sizeof buffer, stdin)) > 0) str_append_n(&text, buffer, count);
    } else {
        fs_read_file(path, &text);
    }
    return text;
}

static int format_files(int argc, char **argv) {
    int indent = 4;
    int status = 0;
    for (int i = 2; i < argc; i++) {
        const char *path = argv[i];
        if ((strcmp(path, "-w") == 0 || strcmp(path, "--width") == 0) && i + 1 < argc) {
            i++;
            continue;
        }
        if (strcmp(path, "--indent") == 0 && i + 1 < argc) {
            indent = atoi(argv[++i]);
            continue;
        }
        Str text = slurp(path);
        GapFormatResult result = gap_format(str_view(&text), indent);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        gap_format_result_free(&result);
        str_free(&text);
    }
    return status;
}

// Every token's spelling and every comment's text, with CRLF normalized.
static Str stream(StrView source) {
    Str text = {0};
    for (size_t i = 0; i < source.len; i++) {
        if (source.ptr[i] != '\r' || i + 1 == source.len || source.ptr[i + 1] != '\n') str_push(&text, source.ptr[i]);
    }
    GapCursor cursor;
    gap_cursor_init(&cursor, str_view(&text));
    do {
        gap_cursor_advance(&cursor);
    } while (gap_cursor_token(&cursor)->kind != GAP_TOKEN_Eof);
    Str out = {0};
    for (size_t i = 0; i < cursor.tokens.len; i++) {
        const GapScanToken *token = &cursor.tokens.items[i];
        str_append(&out, sv_sub(str_view(&text), token->begin, token->end - token->begin));
        str_push(&out, '\x01');
    }
    for (size_t i = 0; i < cursor.comments.len; i++) {
        const GapScanComment *comment = &cursor.comments.items[i];
        StrView body = sv_sub(str_view(&text), comment->begin, comment->end - comment->begin);
        while (body.len) {
            char c = body.ptr[body.len - 1];
            if (c != ' ' && c != '\t' && c != '\r') break;
            body.len--;
        }
        str_append(&out, body);
        str_push(&out, '\x02');
    }
    gap_cursor_free(&cursor);
    str_free(&text);
    return out;
}

static int check_files(int argc, char **argv) {
    int refused = 0, changed = 0, bad = 0;
    for (int i = 2; i < argc; i++) {
        Str text = slurp(argv[i]);
        GapFormatResult result = gap_format(str_view(&text), 4);
        if (result.ok) {
            if (!sv_eq(str_view(&result.text), str_view(&text))) changed++;
            Str before = stream(str_view(&text));
            Str after = stream(str_view(&result.text));
            bool same = sv_eq(str_view(&before), str_view(&after));
            str_free(&before);
            str_free(&after);
            GapFormatResult again = gap_format(str_view(&result.text), 4);
            if (!same || !again.ok || !sv_eq(str_view(&again.text), str_view(&result.text))) {
                bad++;
                printf("%s: %s\n", argv[i], !same ? "tokens changed" : "not idempotent");
            }
            gap_format_result_free(&again);
        } else {
            refused++;
        }
        gap_format_result_free(&result);
        str_free(&text);
    }
    printf("files %d, refused (syntax errors) %d, reformatted %d, bad %d\n", argc - 2, refused, changed, bad);
    return bad ? 1 : 0;
}

static bool formats_as(const char *source, const char *expected, int indent) {
    GapFormatResult result = gap_format(sv_from_cstr(source), indent);
    bool ok = result.ok && sv_eq_cstr(str_view(&result.text), expected);
    gap_format_result_free(&result);
    return ok;
}

static void test_indent(void) {
    CHECK(formats_as("f:=function(x)\nlocal a;\nif x then\na:=1;\nelif a then\na:=2;\nelse\na:=3;\nfi;\nreturn a;\nend;\n", "f:=function(x)\n    local a;\n    if x then\n        a:=1;\n    elif a then\n        a:=2;\n    else\n"
          "        a:=3;\n    fi;\n    return a;\nend;\n", 4));
    // Loops, repeat, a function inside a call, continuation lines.
    CHECK(formats_as("for i in [1..3] do\n  Print(i);\n    od;\nrepeat\nx:=x+1;\nuntil x>3;\n", "for i in [1..3] do\n    Print(i);\nod;\nrepeat\n    x:=x+1;\nuntil x>3;\n", 4));
    CHECK(formats_as("InstallMethod(Foo,\n\"for x\",\n[IsInt],\nfunction(x)\nreturn 1;\nend);\n", "InstallMethod(Foo,\n    \"for x\",\n    [IsInt],\n    function(x)\n        return 1;\n    end);\n", 4));
    CHECK(formats_as("InstallMethod(Foo, \"x\", [IsInt], function(x)\nreturn 1;\nend);\n", "InstallMethod(Foo, \"x\", [IsInt], function(x)\n    return 1;\nend);\n", 4));
    CHECK(formats_as("x := a +\nb;\ny := 1;\n", "x := a +\n    b;\ny := 1;\n", 4));
    // Comments follow the code; trailing blanks and trailing blank lines go; a multi-line string stays.
    CHECK(formats_as("if x then\n# note   \nfi;   \n\n\n", "if x then\n    # note\nfi;\n", 4));
    CHECK(formats_as("f := function()\nreturn \"\"\"a  \n  b\"\"\";\nend;\n", "f := function()\n    return \"\"\"a  \n  b\"\"\";\nend;\n", 4));
    CHECK(formats_as("if a then\nx:=1;\n# else: b\nelse\nx:=2;\nfi;\n", "if a then\n    x:=1;\n# else: b\nelse\n    x:=2;\nfi;\n", 4));
    CHECK(formats_as("atomic readwrite x do\ny := 1;\nod;\n", "atomic readwrite x do\n    y := 1;\nod;\n", 4));
    GapFormatResult bad = gap_format(SV_LIT("x := 1;\ny := ;\n"), 4);
    CHECK(!bad.ok && bad.error_line == 2 && sv_eq(str_view(&bad.text), SV_LIT("x := 1;\ny := ;\n")));
    gap_format_result_free(&bad);
    CHECK(formats_as("f:=function()\nreturn 1;\nend;\n", "f:=function()\n  return 1;\nend;\n", 2));
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    if (argc >= 2 && strcmp(argv[1], "--check") == 0) return check_files(argc, argv);
    test_indent();
    GapFormatResult once = gap_format(SV_LIT("f:=function(x)\nif x then\nreturn [1,\n2];\nfi;\nend;\n"), 4);
    GapFormatResult again = gap_format(str_view(&once.text), 4);
    CHECK(sv_eq(str_view(&once.text), str_view(&again.text)));
    gap_format_result_free(&once);
    gap_format_result_free(&again);
    printf("gap_format_test: %d checks passed\n", checks);
    return 0;
}
