// mep's PHP formatter, driven directly.
//
// `mep-php-format-test` runs the checks below;
// `mep-php-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin); `--check FILE...` reports, per file, whether it
// formats, whether the result is a fixed point and how many lines change.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "php_format.h"

namespace {
int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

std::string ReadPath(const std::string &arg) {
    std::stringstream ss;
    if (arg == "-") {
        ss << std::cin.rdbuf();
    } else {
        std::ifstream in(arg, std::ios::binary);
        ss << in.rdbuf();
    }
    return ss.str();
}

int FormatFiles(int argc, char **argv) {
    phpfmt::Options opts;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string arg = argv[k];
        if (arg == "--indent" && k + 1 < argc) {
            opts.indent = std::atoi(argv[++k]);
            continue;
        }
        const phpfmt::Result r = phpfmt::Format(ReadPath(arg), opts);
        if (!r.ok) {
            std::fprintf(stderr, "%s:%d: %s\n", arg.c_str(), r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        std::fwrite(r.text.data(), 1, r.text.size(), stdout);
    }
    return status;
}

int CheckFiles(int argc, char **argv) {
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string src = ReadPath(argv[k]);
        const auto t0 = std::chrono::steady_clock::now();
        const phpfmt::Result r = phpfmt::Format(src);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!r.ok) {
            std::printf("%s: refused (line %d: %s)\n", argv[k], r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        const phpfmt::Result again = phpfmt::Format(r.text);
        std::istringstream a(src), b(r.text);
        std::string la, lb;
        int changed = 0, first = 0;
        for (int n = 1; std::getline(a, la) && std::getline(b, lb); n++) {
            if (la != lb) {
                if (!first) first = n;
                changed++;
            }
        }
        const bool fixed = again.ok && again.text == r.text;
        if (!fixed) status = 1;
        std::printf("%s: %d lines changed%s%s, %.1f ms\n", argv[k], changed,
                    first ? (" (first at " + std::to_string(first) + ")").c_str() : "",
                    fixed ? "" : ", NOT A FIXED POINT", ms);
    }
    return status;
}

struct Case {
    const char *name;
    const char *in;
    const char *out;
};

// Input -> expected output. Every expected output must also be a fixed point.
const Case kCases[] = {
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

void ShowDiff(const std::string &want, const std::string &got) {
    std::fprintf(stderr, "--- want ---\n%s--- got ---\n%s------\n", want.c_str(), got.c_str());
}

void TestCases() {
    for (const Case &c : kCases) {
        const phpfmt::Result r = phpfmt::Format(c.in);
        if (!r.ok) std::fprintf(stderr, "case '%s' refused: %s (line %d)\n", c.name, r.error.c_str(), r.error_line);
        CHECK(r.ok);
        if (r.text != c.out) {
            std::fprintf(stderr, "case '%s':\n", c.name);
            ShowDiff(c.out, r.text);
        }
        CHECK(r.text == c.out);
        const phpfmt::Result again = phpfmt::Format(r.text);
        CHECK(again.ok);
        if (again.text != r.text) {
            std::fprintf(stderr, "case '%s' is not a fixed point:\n", c.name);
            ShowDiff(r.text, again.text);
        }
        CHECK(again.text == r.text);
    }
}

void TestOptions() {
    phpfmt::Options o;
    o.indent = 2;
    const phpfmt::Result r = phpfmt::Format("<?php\nif ($a) {\nfoo();\n}\n", o);
    CHECK(r.ok);
    CHECK(r.text == "<?php\nif ($a) {\n  foo();\n}\n");
    // CRLF line endings are kept.
    const phpfmt::Result crlf = phpfmt::Format("<?php\r\nif ($a) {\r\nfoo();\r\n}\r\n");
    CHECK(crlf.ok);
    CHECK(crlf.text == "<?php\r\nif ($a) {\r\n    foo();\r\n}\r\n");
}

void TestRefusals() {
    // A template: HTML between PHP blocks.
    const phpfmt::Result t = phpfmt::Format("<?php if ($a): ?>\n<p>x</p>\n<?php endif; ?>\n");
    CHECK(!t.ok);
    CHECK(t.text == "<?php if ($a): ?>\n<p>x</p>\n<?php endif; ?>\n");
    // Plain HTML with no PHP, and a trailing ?> followed by text, are fine.
    CHECK(phpfmt::Format("<p>hello</p>\n").ok);
    const phpfmt::Result tail = phpfmt::Format("<?php\necho 1;\n?>\n<p>end</p>\n");
    CHECK(tail.ok);
    CHECK(tail.text == "<?php\necho 1;\n?>\n<p>end</p>\n");
    // Unbalanced brackets still format without losing anything.
    const phpfmt::Result broken = phpfmt::Format("<?php\nfunction f( {\nif ($a\n}\n");
    CHECK(broken.ok);
}

void TestLexer() {
    const auto toks = phpfmt::Lex("<?php\n$a = \"x{$b[\"k\"]}\" . 'y' . <<<EOT\nz\nEOT;\n# c\n#[A]\n?>tail");
    int strings = 0, heredocs = 0, comments = 0, attrs = 0;
    bool html = false;
    for (const auto &t : toks) {
        if (t.kind == phpfmt::TokKind::String) strings++;
        if (t.kind == phpfmt::TokKind::Heredoc) heredocs++;
        if (t.kind == phpfmt::TokKind::Comment) comments++;
        if (t.kind == phpfmt::TokKind::Operator && t.text == "#[") attrs++;
        if (t.kind == phpfmt::TokKind::InlineHtml && t.text == "tail") html = true;
    }
    CHECK(strings == 2);
    CHECK(heredocs == 1);
    CHECK(comments == 1);
    CHECK(attrs == 1);
    CHECK(html);
    // Keywords after -> and function are names.
    const auto k = phpfmt::LexCode("$x->list(); function print() {}");
    CHECK(k[2].kind == phpfmt::TokKind::Name);
    CHECK(k[7].kind == phpfmt::TokKind::Name);
}

// A large generated-looking file formats quickly and stays a fixed point.
void TestLarge() {
    std::string big = "<?php\nnamespace N {\n";
    for (int i = 0; i < 6000; i++) {
        big += "/**\n * Class " + std::to_string(i) + ".\n */\nclass C" + std::to_string(i) +
               "\n{\n    /** @return int */\n    public function f(int $x): int\n    {\n        if ($x > 0) {\n"
               "            return $x * 2;\n        }\n        return -$x;\n    }\n}\n";
    }
    big += "}\n";
    const auto t0 = std::chrono::steady_clock::now();
    const phpfmt::Result r = phpfmt::Format(big);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(r.ok);
    CHECK(r.text == big);
    std::printf("php_format_test: %zu lines in %.0f ms\n", static_cast<size_t>(6000 * 15), ms);
    CHECK(ms < 3000);
}

// The datamunge-shaped fixture (test/fixtures/php) is a fixed point.
void TestFixtures() {
#ifdef MEP_SOURCE_DIR
    for (const char *name : {"/test/fixtures/php/example.php", "/test/fixtures/php/lib/binding.php"}) {
        const std::string path = std::string(MEP_SOURCE_DIR) + name;
        const std::string src = ReadPath(path);
        if (src.empty()) continue;
        const phpfmt::Result r = phpfmt::Format(src);
        if (!r.ok) std::fprintf(stderr, "%s: %s (line %d)\n", path.c_str(), r.error.c_str(), r.error_line);
        CHECK(r.ok);
        if (r.text != src) {
            std::istringstream a(src), b(r.text);
            std::string la, lb;
            for (int n = 1; std::getline(a, la) && std::getline(b, lb); n++) {
                if (la != lb) {
                    std::fprintf(stderr, "%s differs at line %d:\n  want %s\n  got  %s\n", name, n, la.c_str(), lb.c_str());
                    break;
                }
            }
        }
        CHECK(r.text == src);
    }
#endif
}

}  // namespace

int main(int argc, char **argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--format") == 0) return FormatFiles(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "--check") == 0) return CheckFiles(argc, argv);
    TestCases();
    TestOptions();
    TestRefusals();
    TestLexer();
    TestLarge();
    TestFixtures();
    std::printf("php_format_test: %d checks passed\n", g_checks);
    return 0;
}
