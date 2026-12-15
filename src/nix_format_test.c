// Coverage for mep's Nix formatter. Each example checks nixfmt's output and
// reparses the result to check that formatting is idempotent.
//
// --format prints formatted files, and --depth reports the parsed tree depth.
#include "nix_format.h"

#include <stdio.h>

#include "base/fs.h"
#include "nix_format_parse.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}

#define CHECK(condition) check((condition), #condition, __LINE__)

static int checks;

static NixFmtOptions width_80(void) {
    NixFmtOptions options = nixfmt_default_options();
    options.width = 80;
    return options;
}

static void same_with_options(const char *src, const char *want, NixFmtOptions options) {
    ++checks;
    NixFmtResult result = nixfmt_format(sv_from_cstr(src), options);
    if (!result.ok) {
        fprintf(stderr, "FORMAT FAILED (line %d): %s\nsource:\n%s\n",
                result.error_line, str_cstr(&result.error), src);
        abort();
    }
    if (!sv_eq_cstr(str_view(&result.text), want)) {
        fprintf(stderr, "MISMATCH\n--- input ---\n%s--- want ---\n%s--- got ---\n%s",
                src, want, str_cstr(&result.text));
        abort();
    }
    NixFmtResult again = nixfmt_format(str_view(&result.text), options);
    if (!again.ok || !sv_eq(str_view(&again.text), str_view(&result.text))) {
        fprintf(stderr, "NOT IDEMPOTENT\n--- first ---\n%s--- second ---\n%s",
                str_cstr(&result.text), str_cstr(&again.text));
        abort();
    }
    nixfmt_result_free(&again);
    nixfmt_result_free(&result);
}

static void same(const char *src, const char *want) {
    same_with_options(src, want, width_80());
}

static void unchanged(const char *src) {
    same(src, src);
}

static Str read_input(const char *path) {
    Str input = STR_INIT;
    if (strcmp(path, "-") != 0) {
        fs_read_file(path, &input);
        return input;
    }
    char buffer[8192];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), stdin)) != 0)
        str_append(&input, sv_make(buffer, count));
    return input;
}

static int format_files(int argc, char **argv) {
    NixFmtOptions options = nixfmt_default_options();
    int status = 0;
    for (int k = 2; k < argc; ++k) {
        const char *arg = argv[k];
        if ((strcmp(arg, "-w") == 0 || strcmp(arg, "--width") == 0) && k + 1 < argc) {
            options.width = atoi(argv[++k]);
            continue;
        }
        if (strcmp(arg, "--indent") == 0 && k + 1 < argc) {
            options.indent = atoi(argv[++k]);
            continue;
        }
        if (strcmp(arg, "--ir") == 0) {
            options.dump_ir = true;
            continue;
        }
        if (strcmp(arg, "--no-check") == 0) {
            options.check = false;
            continue;
        }
        if (strcmp(arg, "--strict") == 0) {
            options.strict = true;
            continue;
        }
        Str input = read_input(arg);
        NixFmtResult result = nixfmt_format(str_view(&input), options);
        str_free(&input);
        if (!result.ok) {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        } else {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        }
        nixfmt_result_free(&result);
    }
    return status;
}

static int depths(int argc, char **argv) {
    for (int k = 2; k < argc; ++k) {
        Str input = STR_INIT;
        fs_read_file(argv[k], &input);
        Arena arena;
        arena_init(&arena);
        const NixFmtParseResult result = nixfmt_read_file(&arena, str_view(&input), false);
        printf("%d %s\n", result.error.len ? -1 : nixfmt_syntax_max_depth(&result.file), argv[k]);
        arena_free(&arena);
        str_free(&input);
    }
    return 0;
}

static void refused(StrView source, int expected_line) {
    NixFmtResult result = nixfmt_format(source, nixfmt_default_options());
    CHECK(!result.ok);
    CHECK(sv_eq(str_view(&result.text), source));
    CHECK(result.error.len != 0);
    if (expected_line >= 0) CHECK(result.error_line == expected_line);
    nixfmt_result_free(&result);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    if (argc >= 2 && strcmp(argv[1], "--depth") == 0) return depths(argc, argv);

    same("{pkgs,lib,...}:\n{ a=1; b = [1 2 3]; c = \"x\"; }",
         "{ pkgs, lib, ... }:\n{\n  a = 1;\n  b = [\n    1\n    2\n    3\n  ];\n  c = \"x\";\n}\n");
    same("{ stdenv, fetchurl }:\nstdenv.mkDerivation { pname = \"hello\"; version = \"2.12\"; src = fetchurl { url = \"mirror://gnu/hello/hello-2.12.tar.gz\"; sha256 = \"abc\"; }; }",
         "{ stdenv, fetchurl }:\nstdenv.mkDerivation {\n  pname = \"hello\";\n  version = \"2.12\";\n  src = fetchurl {\n    url = \"mirror://gnu/hello/hello-2.12.tar.gz\";\n    sha256 = \"abc\";\n  };\n}\n");
    same("let a = 1; b = 2; in a + b",
         "let\n  a = 1;\n  b = 2;\nin\na + b\n");
    same("if x then y else if z then w else v",
         "if x then\n  y\nelse if z then\n  w\nelse\n  v\n");
    same("{ buildInputs = [ a b ] ++ lib.optionals stdenv.isLinux [ c d ] ++ [ e ]; }",
         "{\n  buildInputs = [\n    a\n    b\n  ]\n  ++ lib.optionals stdenv.isLinux [\n    c\n    d\n  ]\n  ++ [ e ];\n}\n");
    same("f: x: y: f x y",
         "f: x: y:\nf x y\n");
    same("{ a ? 1, b, ... }@args: a",
         "{\n  a ? 1,\n  b,\n  ...\n}@args:\na\n");
    same("with pkgs; [ hello git ]",
         "with pkgs;\n[\n  hello\n  git\n]\n");
    same("assert x != null; x",
         "assert x != null;\nx\n");
    same("{ x = ''\n    line one\n      line two\n  ''; }",
         "{\n  x = ''\n    line one\n      line two\n  '';\n}\n");
    same("{ s = \"a ${b} c\"; t = ''x''; }",
         "{\n  s = \"a ${b} c\";\n  t = \"x\";\n}\n");
    same("{\n  # comment\n  a = 1; # trailing\n\n\n  b = 2;\n}",
         "{\n  # comment\n  a = 1; # trailing\n\n  b = 2;\n}\n");
    same("{ inherit a b; inherit (lib) mkIf mkOption types optional; }",
         "{\n  inherit a b;\n  inherit (lib)\n    mkIf\n    mkOption\n    types\n    optional\n    ;\n}\n");
    same("x: { a = x.y or 3; b = x ? y; c = !x; d = -1; }",
         "x: {\n  a = x.y or 3;\n  b = x ? y;\n  c = !x;\n  d = -1;\n}\n");
    same("[ (f x) (g y) ]",
         "[\n  (f x)\n  (g y)\n]\n");
    same("{ a.b.c = 1; \"d e\" = 2; ${x} = 3; }",
         "{\n  a.b.c = 1;\n  \"d e\" = 2;\n  ${x} = 3;\n}\n");
    same("rec { a = 1; b = a; }",
         "rec {\n  a = 1;\n  b = a;\n}\n");
    same("{ veryLongAttributeNameNumberOne = someFunction argumentNumberOne argumentNumberTwo argumentNumberThree; }",
         "{\n  veryLongAttributeNameNumberOne =\n    someFunction argumentNumberOne argumentNumberTwo\n      argumentNumberThree;\n}\n");
    same("/* block\n   comment */\n{ }",
         "/*\n  block\n  comment\n*/\n{ }\n");
    same("{ x = a // { b = 1; }; }",
         "{\n  x = a // {\n    b = 1;\n  };\n}\n");

    // Already formatted input comes back as it is.
    unchanged("{ pkgs, ... }:\n{\n  environment.systemPackages = with pkgs; [ git ];\n}\n");

    // --strict: the layout stops depending on where the input broke lines.
    same("x: [\n  1\n]", "x: [\n  1\n]\n");
    {
        NixFmtOptions strict = width_80();
        strict.strict = true;
        same_with_options("x: [\n  1\n]", "x: [ 1 ]\n", strict);
        same_with_options("f {\n  a = 1;\n}", "f { a = 1; }\n", strict);
    }
    {
        NixFmtOptions four = width_80();
        four.indent = 4;
        same_with_options("{ a = { b = 1; }; }", "{\n    a = {\n        b = 1;\n    };\n}\n", four);
    }

    // An invalid file is left alone, with the source line when available.
    ++checks;
    refused(SV_LIT("{\n  a = 1;\n  b = ;\n}\n"), 3);
    ++checks;
    refused(SV_LIT("{ a = \"unterminated; }"), -1);

    // Whitespace lookahead only consumes complete Unicode separators.
    ++checks;
    refused(SV_LIT("\xe2\x80"), -1);
    refused(SV_LIT("\xe2\x80\x01" "true"), -1);

    // A tree too deep for the recursive printer is refused.
    ++checks;
    {
        Str neg = STR_INIT, app = STR_INIT;
        str_push(&app, 'f');
        for (int i = 0; i < 5000; ++i) {
            str_push(&neg, '!');
            str_append(&app, SV_LIT(" x"));
        }
        str_push(&neg, 'x');
        refused(str_view(&neg), 0);
        refused(str_view(&app), 0);

        str_clear(&neg);
        for (int i = 0; i < 500; ++i) str_push(&neg, '!');
        str_push(&neg, 'x');
        NixFmtResult result = nixfmt_format(str_view(&neg), nixfmt_default_options());
        CHECK(result.ok);
        nixfmt_result_free(&result);
        str_free(&neg);
        str_free(&app);
    }
    printf("mep-nix-format-test: %d checks passed\n", checks);
    return 0;
}
