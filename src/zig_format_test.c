// mep's Zig formatter, driven directly.
//
// `mep-zig-format-test` runs the checks below;
// `mep-zig-format-test --format [-w N] [--indent N] [--zon|--auto] FILE...`
// prints each file formatted ('-' reads stdin; Zig mode by default, as
// `zig fmt --stdin` reads), for tools/format_compare.py. The expected
// outputs below are `zig fmt` 0.16's.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zig_format_driver.h"

static int checks;

static void check(bool ok, const char *expression, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}

#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    ZigFormatMode mode = ZIG_FORMAT_ZIG;
    int status = 0;
    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        if (i + 1 < argc && (!strcmp(arg, "-w") || !strcmp(arg, "--width") || !strcmp(arg, "--indent"))) {
            i++;
            continue;
        }
        if (!strcmp(arg, "--zon") || !strcmp(arg, "--auto") || !strcmp(arg, "--zig")) {
            mode = !strcmp(arg, "--zon") ? ZIG_FORMAT_ZON : !strcmp(arg, "--auto") ? ZIG_FORMAT_AUTO : ZIG_FORMAT_ZIG;
            continue;
        }
        FILE *input = !strcmp(arg, "-") ? stdin : fopen(arg, "rb");
        Str source = {0};
        if (input) {
            char buffer[4096];
            size_t count;
            while ((count = fread(buffer, 1, sizeof(buffer), input)) != 0) str_append_n(&source, buffer, count);
            if (input != stdin) fclose(input);
        }
        ZigFormatResult result = zig_format_source(str_view(&source), mode);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        zig_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

static bool same_mode(const char *source, const char *expected, ZigFormatMode mode) {
    ZigFormatResult actual = zig_format_source(sv_from_cstr(source), mode);
    bool equal = actual.ok && sv_eq(str_view(&actual.text), sv_from_cstr(expected));
    if (equal) {
        ZigFormatResult again = zig_format_source(str_view(&actual.text), mode);
        equal = again.ok && sv_eq(str_view(&again.text), str_view(&actual.text));
        zig_format_result_free(&again);
    } else {
        fprintf(stderr, "--- input\n%s--- want\n%s--- got\n%s---\n", source, expected,
                str_cstr(actual.ok ? &actual.text : &actual.error));
    }
    zig_format_result_free(&actual);
    return equal;
}

static bool same(const char *source, const char *expected) {
    return same_mode(source, expected, ZIG_FORMAT_ZIG);
}

static void run_checks(void) {
    // Spacing, indentation, a trailing comma keeps an init one per line.
    CHECK(same("const   std=@import(\"std\");\npub fn main( ) void{\n_=std;\n}\n",
               "const std = @import(\"std\");\npub fn main() void {\n    _ = std;\n}\n"));
    CHECK(same("const x = .{.a=1,.b=2};\n", "const x = .{ .a = 1, .b = 2 };\n"));
    CHECK(same("const x = .{.a=1,.b=2,};\n", "const x = .{\n    .a = 1,\n    .b = 2,\n};\n"));
    // Array init columns line up.
    CHECK(same("const a = .{1,2,3,\n44,5,6,\n};\n", "const a = .{\n    1,  2, 3,\n    44, 5, 6,\n};\n"));
    // Comments survive, trailing whitespace goes.
    CHECK(same("const x = 1; // hi   \n\n\n\n// two\nconst y = 2;\n",
               "const x = 1; // hi\n\n// two\nconst y = 2;\n"));
    // zig fmt: off/on leaves the region alone.
    CHECK(same("// zig fmt: off\nconst   x  =  1;\n// zig fmt: on\nconst   y  =  2;\n",
               "// zig fmt: off\nconst   x  =  1;\n// zig fmt: on\nconst y = 2;\n"));
    // Quoted identifiers: unquoted when they can be, primitives and _ kept where they shadow.
    CHECK(same("const @\"foo\" = @\"u8\";\nconst x = @\"_\";\n", "const foo = @\"u8\";\nconst x = @\"_\";\n"));
    CHECK(same("const e = enum { @\"a\", @\"_\" };\nconst s = struct { @\"_\": u8 };\n",
               "const e = enum { a, @\"_\" };\nconst s = struct { _: u8 };\n"));
    CHECK(same("const @\"a\\x62\" = 1;\n", "const ab = 1;\n"));
    // Nested cast builtins are put in canonical order.
    CHECK(same("const p = @alignCast(@ptrCast(x));\n", "const p = @ptrCast(@alignCast(x));\n"));
    // callconv(.@"inline") on a declaration becomes `inline`.
    CHECK(same("fn f() callconv(.@\"inline\") void {}\n", "inline fn f() void {}\n"));
    // A UTF-8 BOM and CRs are dropped.
    CHECK(same("\xef\xbb\xbf" "const x = 1;\r\n", "const x = 1;\n"));
    // ZON, explicitly and as the fallback of auto mode.
    CHECK(same_mode(".{.a=1,.b=.{2,3}}\n", ".{ .a = 1, .b = .{ 2, 3 } }\n", ZIG_FORMAT_ZON));
    CHECK(same_mode(".{.a=1,.b=.{2,3}}\n", ".{ .a = 1, .b = .{ 2, 3 } }\n", ZIG_FORMAT_AUTO));
    CHECK(same(".{.a=1}\n", ".{ .a = 1 }\n"));  // zig fmt --stdin reads it as Zig, too
    // Empty input stays empty.
    CHECK(same("", ""));

    {
        StrView bad = SV_LIT("const x = 1;\nfn f( {\n");
        ZigFormatResult result = zig_format_source(bad, ZIG_FORMAT_ZIG);
        CHECK(!result.ok);
        CHECK(sv_eq(str_view(&result.text), bad));
        CHECK(result.error_line == 2);
        CHECK(result.error.len != 0);
        zig_format_result_free(&result);
    }
    {
        // Promoting the calling convention would produce conflicting modifiers.
        StrView source = SV_LIT("noinline fn foo() callconv(.@\"inline\") void {}\n");
        ZigFormatResult result = zig_format_source(source, ZIG_FORMAT_AUTO);
        CHECK(!result.ok);
        CHECK(sv_eq(str_view(&result.text), source));
        CHECK(strstr(str_cstr(&result.error), "self-check") != NULL);
        zig_format_result_free(&result);
    }
    {
        ZigFormatResult result = zig_format_source(SV_LIT("\xff\xfe" "c\0"), ZIG_FORMAT_AUTO);
        CHECK(!result.ok);
        zig_format_result_free(&result);
    }
    {
        Str deep = str_from_cstr("const x = ");
        for (int i = 0; i < 20000; i++) str_push(&deep, '(');
        str_push(&deep, '1');
        for (int i = 0; i < 20000; i++) str_push(&deep, ')');
        str_append_cstr(&deep, ";\n");
        ZigFormatResult result = zig_format_source(str_view(&deep), ZIG_FORMAT_AUTO);
        CHECK(!result.ok);
        zig_format_result_free(&result);
        str_free(&deep);

        Str deep_ok = str_from_cstr("const x = ");
        for (int i = 0; i < 200; i++) str_push(&deep_ok, '(');
        str_push(&deep_ok, '1');
        for (int i = 0; i < 200; i++) str_push(&deep_ok, ')');
        str_append_cstr(&deep_ok, ";\n");
        CHECK(same(str_cstr(&deep_ok), str_cstr(&deep_ok)));
        str_free(&deep_ok);
    }
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--format")) return format_files(argc, argv);
    run_checks();
    printf("zig_format_test: %d checks passed\n", checks);
    return 0;
}
