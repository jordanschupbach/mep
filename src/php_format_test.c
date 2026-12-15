// Direct checks of the native PHP formatter and its CLI test modes.
#include <stdio.h>
#include <string.h>

#include "base/thread.h"
#include "php_format.h"
#include "php_lex.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static Str read_path(const char *path) {
    Str text = STR_INIT;
    FILE *stream = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!stream) return text;
    char buffer[4096];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), stream)) != 0) str_append_n(&text, buffer, count);
    if (stream != stdin) fclose(stream);
    return text;
}

static int format_files(int argc, char **argv) {
    PhpFormatOptions options = {.width = 120, .indent = 4};
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const char *path = argv[i];
        if (!strcmp(path, "--indent") && i + 1 < argc) {
            options.indent = atoi(argv[++i]);
            continue;
        }
        Str source = read_path(path);
        PhpFormatResult result;
        php_format(str_view(&source), &options, &result);
        if (!result.ok) {
            fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
            status = 1;
        } else {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        }
        php_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

static bool next_line(StrView *text, StrView *line) {
    return text->len && sv_split_next(text, '\n', line);
}

static int check_files(int argc, char **argv) {
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        Str source = read_path(argv[i]);
        const int64_t start = time_monotonic_ns();
        PhpFormatResult result;
        php_format(str_view(&source), NULL, &result);
        const double ms = (double)(time_monotonic_ns() - start) / 1000000.0;
        if (!result.ok) {
            printf("%s: refused (line %d: %s)\n", argv[i], result.error_line, str_cstr(&result.error));
            status = 1;
        } else {
            PhpFormatResult again;
            php_format(str_view(&result.text), NULL, &again);
            StrView a = str_view(&source), b = str_view(&result.text), la, lb;
            int changed = 0, first = 0;
            for (int n = 1; next_line(&a, &la) && next_line(&b, &lb); ++n) {
                if (!sv_eq(la, lb)) {
                    if (!first) first = n;
                    ++changed;
                }
            }
            const bool fixed = again.ok && sv_eq(str_view(&result.text), str_view(&again.text));
            if (!fixed) status = 1;
            printf("%s: %d lines changed", argv[i], changed);
            if (first) printf(" (first at %d)", first);
            printf("%s, %.1f ms\n", fixed ? "" : ", NOT A FIXED POINT", ms);
            php_format_result_free(&again);
        }
        php_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

typedef struct {
    const char *name, *in, *out;
} Case;

// Input -> expected output. Every expected output must also be a fixed point.
static const Case cases[] = {
    {"indent blocks",
     "<?php\nfunction f($x)\n{\nif ($x) {\nreturn 1;\n} else {\nreturn 2;\n}\n}\n",
     "<?php\nfunction f($x)\n{\n    if ($x) {\n        return 1;\n    } else {\n        return 2;\n    }\n}\n"},
    {"class members",
     "<?php\nfinal class A extends B implements C\n{\nprivate ?int $x = null;\npublic function __construct(private int $y) {}\n"
     "public static function make(): static\n{\nreturn new static(1);\n}\n}\n",
     "<?php\nfinal class A extends B implements C\n{\n    private ?int $x = null;\n    public function __construct(private int $y) {}\n"
     "    public static function make(): static\n    {\n        return new static(1);\n    }\n}\n"},
    {"operators",
     "<?php\n$a=$b+$c*2;\n$s=$a.'x'.$b;\n$t=$a??$b;\n$u=$a?$b:$c;\n$v=$a?:$b;\n$w=!$a&&-$b>=3;\n$x=[1,2,3];\n",
     "<?php\n$a = $b + $c * 2;\n$s = $a . 'x' . $b;\n$t = $a ?? $b;\n$u = $a ? $b : $c;\n$v = $a ?: $b;\n"
     "$w = !$a && -$b >= 3;\n$x = [1, 2, 3];\n"},
    {"calls and members",
     "<?php\n$df -> select ( ['a' , 'b'] ) -> sortBy( 'a', false );\nFoo :: bar();\n$x?->y;\nfoo( ...$args );\n",
     "<?php\n$df->select(['a', 'b'])->sortBy('a', false);\nFoo::bar();\n$x?->y;\nfoo(...$args);\n"},
    {"control keywords",
     "<?php\nif($a){\nforeach($xs as $k=>$v){\nwhile(true){break;}\n}\n}elseif($b){\n}\n",
     "<?php\nif ($a) {\n    foreach ($xs as $k => $v) {\n        while (true) { break; }\n    }\n} elseif ($b) {\n}\n"},
    {"declare and casts",
     "<?php\ndeclare( strict_types = 1 );\n$x = (int)$y;\n$z = (float)   $w;\n",
     "<?php\ndeclare(strict_types=1);\n$x = (int) $y;\n$z = (float) $w;\n"},
    {"return types and named arguments",
     "<?php\nfunction f(int $a , ?string $b = null) : ?array\n{\nreturn g(name : $a);\n}\n",
     "<?php\nfunction f(int $a, ?string $b = null): ?array\n{\n    return g(name: $a);\n}\n"},
    {"switch",
     "<?php\nswitch ($x) {\ncase 1:\nfoo();\nbreak;\ndefault:\nbar();\n}\n",
     "<?php\nswitch ($x) {\n    case 1:\n        foo();\n        break;\n    default:\n        bar();\n}\n"},
    {"match",
     "<?php\n$r = match ($x) {\n1, 2 => 'a',\ndefault => 'b',\n};\n",
     "<?php\n$r = match ($x) {\n    1, 2 => 'a',\n    default => 'b',\n};\n"},
    {"continuation lines",
     "<?php\n$body = $a . $b\n. $c;\n$df = $df\n->select(['a'])\n->sortBy('a');\nfoo();\n",
     "<?php\n$body = $a . $b\n    . $c;\n$df = $df\n    ->select(['a'])\n    ->sortBy('a');\nfoo();\n"},
    {"multi-line arguments",
     "<?php\n$x = foo(\n$a,\n[\n'k' => 1,\n],\n);\n",
     "<?php\n$x = foo(\n    $a,\n    [\n        'k' => 1,\n    ],\n);\n"},
    {"closures",
     "<?php\n$f = array_map(function ($v) use ($k) {\nreturn $v * $k;\n}, $xs);\n$g = fn($x) => $x+1;\n",
     "<?php\n$f = array_map(function ($v) use ($k) {\n    return $v * $k;\n}, $xs);\n$g = fn($x) => $x + 1;\n"},
    {"doc comment moves with its line",
     "<?php\nclass A\n{\n/**\n * Doc.\n *\n * @return int\n */\npublic function f(): int { return 1; }\n}\n",
     "<?php\nclass A\n{\n    /**\n     * Doc.\n     *\n     * @return int\n     */\n    public function f(): int { return 1; }\n}\n"},
    {"comments kept",
     "<?php\n$a = 1;   // one\n# two\n/* three */ $b = 2;\n",
     "<?php\n$a = 1;   // one\n# two\n/* three */ $b = 2;\n"},
    {"strings and heredocs untouched",
     "<?php\n$a = \"x  {$b['k']}  y\";\n  $h = <<<EOT\n  keep   this\n    EOT;\n$n = <<<'N'\n{$not}\nN;\n",
     "<?php\n$a = \"x  {$b['k']}  y\";\n$h = <<<EOT\n  keep   this\n    EOT;\n$n = <<<'N'\n{$not}\nN;\n"},
    {"alternative syntax",
     "<?php\nif ($a):\nfoo();\nelseif ($b):\nbar();\nelse:\nbaz();\nendif;\nforeach ($xs as $x):\necho $x;\nendforeach;\n",
     "<?php\nif ($a):\n    foo();\nelseif ($b):\n    bar();\nelse:\n    baz();\nendif;\nforeach ($xs as $x):\n    echo $x;\nendforeach;\n"},
    {"braced namespace, body not indented (as written)",
     "<?php\nnamespace A {\n\nclass B\n{\n}\n\n} // namespace A\n",
     "<?php\nnamespace A {\n\nclass B\n{\n}\n\n} // namespace A\n"},
    {"braced namespace, body indented (as written)",
     "<?php\nnamespace A {\n  class B\n  {\n  }\n}\n",
     "<?php\nnamespace A {\n    class B\n    {\n    }\n}\n"},
    {"attributes",
     "<?php\n#[ Attr( 1 ) ]\npublic function f() {}\n",
     "<?php\n#[Attr(1)]\npublic function f() {}\n"},
    {"enum",
     "<?php\nenum Suit : string\n{\ncase Hearts = 'H';\ncase Spades = 'S';\n}\n",
     "<?php\nenum Suit: string\n{\n    case Hearts = 'H';\n    case Spades = 'S';\n}\n"},
    {"increment and unary",
     "<?php\nfor ($i = 0 ; $i < 3 ; $i ++) { $j = - $i; $k = - -$i; ++ $n; }\n",
     "<?php\nfor ($i = 0; $i < 3; $i++) { $j = -$i; $k = - -$i; ++$n; }\n"},
    {"trailing whitespace and final newline",
     "<?php   \n$a = 1;   \n\n\n",
     "<?php\n$a = 1;\n"},
    {"group use and qualified names",
     "<?php\nuse Datamunge\\{Dual , Tape};\n$x = \\FFI::cdef();\n$y = namespace\\foo();\n",
     "<?php\nuse Datamunge\\{Dual, Tape};\n$x = \\FFI::cdef();\n$y = namespace\\foo();\n"},
    {"leading html and shebang",
     "#!/usr/bin/env php\n<?php\necho 1;\n",
     "#!/usr/bin/env php\n<?php\necho 1;\n"},
    {"by-reference kept",
     "<?php\nfunction f(array &$a, Foo & $b) { $c = &$a; }\n",
     "<?php\nfunction f(array &$a, Foo & $b) { $c = &$a; }\n"},
    {"if without braces",
     "<?php\nif ($a)\nfoo();\nbar();\n",
     "<?php\nif ($a)\n    foo();\nbar();\n"},
    {"multi-line implements",
     "<?php\nclass A extends B implements\nC,\nD\n{\n}\n",
     "<?php\nclass A extends B implements\n    C,\n    D\n{\n}\n"},
    {"multi-line condition (PSR-12)",
     "<?php\nif (\n$a\n&& $b\n) {\nfoo();\n}\n",
     "<?php\nif (\n    $a\n    && $b\n) {\n    foo();\n}\n"},
    {"continuation aligned with the bracket's first argument stays aligned",
     "<?php\n$x->f( 'a', ['b',\n             'c']);\nif ($a) {\n$y = g($p,\n       $q);\n}\n",
     "<?php\n$x->f('a', ['b',\n            'c']);\nif ($a) {\n    $y = g($p,\n           $q);\n}\n"},
    {"nullable static property and trailing comma",
     "<?php\nclass A\n{\nprivate static ?\\FFI $ffi = null;\n}\n$m = [0 => 'a', 1 => 'b', ];\n",
     "<?php\nclass A\n{\n    private static ?\\FFI $ffi = null;\n}\n$m = [0 => 'a', 1 => 'b', ];\n"},
    {"aligned columns kept",
     "<?php\ndefine('A',    1);\n$long   = 1;\n$x      = 2;\n$m = ['a'   => 1, 'bbb' => 2];\n$y =  3;\n",
     "<?php\ndefine('A',    1);\n$long   = 1;\n$x      = 2;\n$m = ['a'   => 1, 'bbb' => 2];\n$y = 3;\n"},
    {"block after a multi-line condition",
     "<?php\nif ($a) {\n} else if ($b &&\nisset($c)) {\nfoo();\n} else {\nbar();\n}\n",
     "<?php\nif ($a) {\n} else if ($b &&\n    isset($c)) {\n    foo();\n} else {\n    bar();\n}\n"},
    {"keyword method names",
     "<?php\n$x->list();\nFoo::print();\nclass A { public function list() {} const DEFAULT = 1; }\n",
     "<?php\n$x->list();\nFoo::print();\nclass A { public function list() {} const DEFAULT = 1; }\n"},
};

static void show_diff(StrView want, StrView got) {
    fprintf(stderr, "--- want ---\n%.*s--- got ---\n%.*s------\n", (int)want.len, want.ptr, (int)got.len, got.ptr);
}

static void test_cases(void) {
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const Case *test = &cases[i];
        PhpFormatResult result;
        php_format(sv_from_cstr(test->in), NULL, &result);
        if (!result.ok) {
            fprintf(stderr, "case '%s' refused: %s (line %d)\n", test->name, str_cstr(&result.error), result.error_line);
        }
        CHECK(result.ok);
        const StrView actual = str_view(&result.text), expected = sv_from_cstr(test->out);
        if (!sv_eq(actual, expected)) {
            fprintf(stderr, "case '%s':\n", test->name);
            show_diff(expected, actual);
        }
        CHECK(sv_eq(actual, expected));
        PhpFormatResult again;
        php_format(actual, NULL, &again);
        CHECK(again.ok);
        if (!sv_eq(actual, str_view(&again.text))) {
            fprintf(stderr, "case '%s' is not a fixed point:\n", test->name);
            show_diff(actual, str_view(&again.text));
        }
        CHECK(sv_eq(actual, str_view(&again.text)));
        php_format_result_free(&again);
        php_format_result_free(&result);
    }
}

static void test_options(void) {
    const PhpFormatOptions options = {.width = 120, .indent = 2};
    PhpFormatResult result;
    php_format(SV_LIT("<?php\nif ($a) {\nfoo();\n}\n"), &options, &result);
    CHECK(result.ok);
    CHECK(sv_eq_cstr(str_view(&result.text), "<?php\nif ($a) {\n  foo();\n}\n"));
    php_format_result_free(&result);
    php_format(SV_LIT("<?php\r\nif ($a) {\r\nfoo();\r\n}\r\n"), NULL, &result);
    CHECK(result.ok);
    CHECK(sv_eq_cstr(str_view(&result.text), "<?php\r\nif ($a) {\r\n    foo();\r\n}\r\n"));
    php_format_result_free(&result);
}

static void test_refusals(void) {
    const StrView template = SV_LIT("<?php if ($a): ?>\n<p>x</p>\n<?php endif; ?>\n");
    PhpFormatResult result;
    php_format(template, NULL, &result);
    CHECK(!result.ok);
    CHECK(sv_eq(str_view(&result.text), template));
    php_format_result_free(&result);
    php_format(SV_LIT("<p>hello</p>\n"), NULL, &result);
    CHECK(result.ok);
    php_format_result_free(&result);
    const StrView trailing = SV_LIT("<?php\necho 1;\n?>\n<p>end</p>\n");
    php_format(trailing, NULL, &result);
    CHECK(result.ok);
    CHECK(sv_eq(str_view(&result.text), trailing));
    php_format_result_free(&result);
    php_format(SV_LIT("<?php\nfunction f( {\nif ($a\n}\n"), NULL, &result);
    CHECK(result.ok);
    php_format_result_free(&result);
}

static void test_lexer(void) {
    PhpTokens tokens = php_lex(SV_LIT("<?php\n$a = \"x{$b[\"k\"]}\" . 'y' . <<<EOT\nz\nEOT;\n# c\n#[A]\n?>tail"), false);
    int strings = 0, heredocs = 0, comments = 0, attrs = 0;
    bool html = false;
    for (size_t i = 0; i < tokens.len; ++i) {
        const PhpToken token = tokens.items[i];
        if (token.kind == PHP_TOK_STRING) ++strings;
        if (token.kind == PHP_TOK_HEREDOC) ++heredocs;
        if (token.kind == PHP_TOK_COMMENT) ++comments;
        if (token.kind == PHP_TOK_OPERATOR && sv_eq_cstr(token.text, "#[")) ++attrs;
        if (token.kind == PHP_TOK_INLINE_HTML && sv_eq_cstr(token.text, "tail")) html = true;
    }
    CHECK(strings == 2);
    CHECK(heredocs == 1);
    CHECK(comments == 1);
    CHECK(attrs == 1);
    CHECK(html);
    php_tokens_free(&tokens);
    tokens = php_lex(SV_LIT("$x->list(); function print() {}"), true);
    CHECK(tokens.len > 2 && tokens.items[2].kind == PHP_TOK_NAME);
    CHECK(tokens.len > 7 && tokens.items[7].kind == PHP_TOK_NAME);
    php_tokens_free(&tokens);
}

static void test_large(void) {
    Str source = str_from_cstr("<?php\nnamespace N {\n");
    for (int i = 0; i < 6000; ++i) {
        str_appendf(&source, "/**\n * Class %d.\n */\nclass C%d\n"
                    "{\n    /** @return int */\n    public function f(int $x): int\n    {\n        if ($x > 0) {\n"
                    "            return $x * 2;\n        }\n        return -$x;\n    }\n}\n", i, i);
    }
    str_append_cstr(&source, "}\n");
    const int64_t start = time_monotonic_ns();
    PhpFormatResult result;
    php_format(str_view(&source), NULL, &result);
    const double ms = (double)(time_monotonic_ns() - start) / 1000000.0;
    CHECK(result.ok);
    CHECK(sv_eq(str_view(&result.text), str_view(&source)));
    printf("php_format_test: %zu lines in %.0f ms\n", (size_t)(6000 * 15), ms);
    CHECK(ms < 3000);
    php_format_result_free(&result);
    str_free(&source);
}

static void test_fixtures(void) {
#ifdef MEP_SOURCE_DIR
    static const char *const names[] = {"/test/fixtures/php/example.php", "/test/fixtures/php/lib/binding.php"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        Str path = str_from_cstr(MEP_SOURCE_DIR);
        str_append_cstr(&path, names[i]);
        Str source = read_path(str_cstr(&path));
        if (source.len) {
            PhpFormatResult result;
            php_format(str_view(&source), NULL, &result);
            if (!result.ok) {
                fprintf(stderr, "%s: %s (line %d)\n", str_cstr(&path), str_cstr(&result.error), result.error_line);
            }
            CHECK(result.ok);
            StrView a = str_view(&source), b = str_view(&result.text), la, lb;
            if (!sv_eq(a, b)) {
                for (int n = 1; next_line(&a, &la) && next_line(&b, &lb); ++n) {
                    if (sv_eq(la, lb)) continue;
                    fprintf(stderr, "%s differs at line %d:\n  want %.*s\n  got  %.*s\n", names[i], n,
                            (int)la.len, la.ptr, (int)lb.len, lb.ptr);
                    break;
                }
            }
            CHECK(sv_eq(str_view(&result.text), str_view(&source)));
            php_format_result_free(&result);
        }
        str_free(&source);
        str_free(&path);
    }
#endif
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--format")) return format_files(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "--check")) return check_files(argc, argv);
    test_cases();
    test_options();
    test_refusals();
    test_lexer();
    test_large();
    test_fixtures();
    printf("php_format_test: %d checks passed\n", checks);
    return 0;
}
