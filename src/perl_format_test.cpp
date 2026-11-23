// mep's Perl formatter, driven directly.
//
// `mep-perl-format-test` runs the checks below;
// `mep-perl-format-test --format [--indent N] FILE...` prints each file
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

#include "perl_format.h"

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
    perlfmt::Options opts;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string arg = argv[k];
        if (arg == "--indent" && k + 1 < argc) {
            opts.indent = std::atoi(argv[++k]);
            continue;
        }
        const perlfmt::Result r = perlfmt::Format(ReadPath(arg), opts);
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
        const perlfmt::Result r = perlfmt::Format(src);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!r.ok) {
            std::printf("%s: refused (line %d: %s)\n", argv[k], r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        const perlfmt::Result again = perlfmt::Format(r.text);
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
        std::printf("%s: %d lines changed%s%s, indent %d, %.1f ms\n", argv[k], changed,
                    first ? (" (first at " + std::to_string(first) + ")").c_str() : "",
                    fixed ? "" : ", NOT A FIXED POINT", perlfmt::DetectIndent(src), ms);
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
     "sub f {\nmy ($x) = @_;\nif ($x) {\nreturn 1;\n} elsif ($x < 0) {\nreturn -1;\n}\nelse {\nreturn 2;\n}\n}\n",
     "sub f {\n    my ($x) = @_;\n    if ($x) {\n        return 1;\n    } elsif ($x < 0) {\n        return -1;\n    }\n"
     "    else {\n        return 2;\n    }\n}\n"},
    {"over-indented",
     "      package Foo;\n   sub new {\n            my $class = shift;\n  return bless {}, $class;\n        }\n",
     "package Foo;\nsub new {\n    my $class = shift;\n    return bless {}, $class;\n}\n"},
    {"brackets at line end",
     "my %h = (\na => 1,\nb => [\n1, 2,\n],\nc => {\nx => 'y',\n},\n);\n",
     "my %h = (\n    a => 1,\n    b => [\n        1, 2,\n    ],\n    c => {\n        x => 'y',\n    },\n);\n"},
    {"continuation keeps its alignment",
     "if (1) {\n  print \"a\" .\n        \"b\";\n}\n",
     "if (1) {\n    print \"a\" .\n          \"b\";\n}\n"},
    {"aligned arguments move with their call",
     "  foo($a,\n      $b);\n",
     "foo($a,\n    $b);\n"},
    {"a list without parentheses continues across lines in a block",
     "for my $i (1) {\n    print \"a\", f(\n        1),\n        \"b\";\n}\n",
     "for my $i (1) {\n    print \"a\", f(\n        1),\n        \"b\";\n}\n"},
    {"a value after => continues its item",
     "my %h = (\n    'IO::Handle' =>\n        [qw(a b)],\n);\n",
     "my %h = (\n    'IO::Handle' =>\n        [qw(a b)],\n);\n"},
    {"a subscript's closing brace does not end the statement",
     "if (1) {\n    my $c = *{\"x\"}{CODE}\n        or die;\n}\n",
     "if (1) {\n    my $c = *{\"x\"}{CODE}\n        or die;\n}\n"},
    {"an anonymous sub on a continuation line hangs from that line",
     "overload::constant\n    integer => sub {\n        my $str = shift;\n    },\n    float => 1;\n",
     "overload::constant\n    integer => sub {\n        my $str = shift;\n    },\n    float => 1;\n"},
    {"map block then the list on the next line",
     "my @x = map { $_ * 2 }\n    @list;\n",
     "my @x = map { $_ * 2 }\n    @list;\n"},
    {"Allman and GNU braces",
     "if ($x)\n{\nfoo();\n}\nelse\n  {\n  bar();\n  }\n",
     "if ($x)\n{\n    foo();\n}\nelse\n  {\n      bar();\n  }\n"},
    {"method chain",
     "my $r = $df\n    ->select(['a'])\n    ->sort_by('a', 0);\n",
     "my $r = $df\n    ->select(['a'])\n    ->sort_by('a', 0);\n"},
    {"block after a multi-line condition hangs from the statement",
     "if ($a\n    && $b) {\nfoo();\n}\n",
     "if ($a\n    && $b) {\n    foo();\n}\n"},
    {"anonymous sub argument",
     "run(sub {\nmy $x = shift;\nreturn $x;\n});\n",
     "run(sub {\n    my $x = shift;\n    return $x;\n});\n"},
    {"trailing whitespace and blank lines at the end",
     "my $x = 1;   \n\nprint $x;\t\n\n\n",
     "my $x = 1;\n\nprint $x;\n"},
    {"final newline added",
     "print 1;",
     "print 1;\n"},
    {"POD is kept",
     "package A;\n\n=head1 NAME\n\n  A - a   \n\n=cut\n\n  sub f { 1 }\n",
     "package A;\n\n=head1 NAME\n\n  A - a   \n\n=cut\n\nsub f { 1 }\n"},
    {"heredoc body and terminator are kept",
     "  if (1) {\n print <<\"EOT\";\n  body   \nEOT\n  print <<~EOT;\n      x\n    EOT\n}\n",
     "if (1) {\n    print <<\"EOT\";\n  body   \nEOT\n    print <<~EOT;\n      x\n    EOT\n}\n"},
    {"multi-line strings and qw lists are kept",
     "my $s = 'a   \n   b';\nmy @w = qw(\n  x\n     y\n);\n",
     "my $s = 'a   \n   b';\nmy @w = qw(\n  x\n     y\n);\n"},
    {"regex with braces is not a block",
     "if ($x =~ m{\\{}) {\nprint 1;\n}\n",
     "if ($x =~ m{\\{}) {\n    print 1;\n}\n"},
    {"__END__ data is kept",
     "print 1;\n__END__\n   data   \n\n\n",
     "print 1;\n__END__\n   data   \n\n\n"},
    {"comments are indented with the code",
     "sub f {\n# a comment\n      # another   \nreturn;\n}\n",
     "sub f {\n    # a comment\n    # another\n    return;\n}\n"},
    {"for loop with semicolons in parentheses",
     "for (my $i = 0; $i < 3; $i++) {\n$s += $i;\n}\n",
     "for (my $i = 0; $i < 3; $i++) {\n    $s += $i;\n}\n"},
    {"package block",
     "package Foo {\nsub bar {\nreturn 1;\n}\n}\n",
     "package Foo {\n    sub bar {\n        return 1;\n    }\n}\n"},
    {"tab indentation becomes spaces",
     "sub f {\n\treturn 1;\n}\n",
     "sub f {\n    return 1;\n}\n"},
    {"empty file", "", ""},
};

void TestCases() {
    perlfmt::Options opts;
    opts.indent = 4;  // the cases' inputs are too short to read a step off
    for (const Case &c : kCases) {
        const perlfmt::Result r = perlfmt::Format(c.in, opts);
        if (!r.ok || r.text != c.out) {
            std::fprintf(stderr, "case '%s':\n--- got (%s)\n%s--- want\n%s---\n", c.name, r.ok ? "ok" : r.error.c_str(),
                         r.text.c_str(), c.out);
        }
        CHECK(r.ok);
        CHECK(r.text == c.out);
        const perlfmt::Result again = perlfmt::Format(c.out, opts);
        if (!again.ok || again.text != c.out) std::fprintf(stderr, "case '%s' is not a fixed point\n", c.name);
        CHECK(again.ok && again.text == c.out);
    }
}

void TestIndentDetection() {
    // Two-column files stay two-column (datamunge's examples).
    const std::string two = "sub f {\n  my $x = 1;\n  if ($x) {\n    print $x;\n  }\n}\n";
    CHECK(perlfmt::DetectIndent(two) == 2);
    perlfmt::Result r = perlfmt::Format(two);
    CHECK(r.ok && r.text == two);
    r = perlfmt::Format("sub f {\n  my $x = 1;\n  if ($x) {\n print $x;\n  }\n}\n");
    CHECK(r.ok && r.text == two);
    // Forced.
    perlfmt::Options opts;
    opts.indent = 4;
    r = perlfmt::Format(two, opts);
    CHECK(r.ok && r.text == "sub f {\n    my $x = 1;\n    if ($x) {\n        print $x;\n    }\n}\n");
    CHECK(perlfmt::DetectIndent("print 1;\n") == 0);
}

void TestCrlf() {
    const perlfmt::Result r = perlfmt::Format("sub f {\r\nreturn 1;  \r\n}\r\n");
    CHECK(r.ok);
    CHECK(r.text == "sub f {\r\n    return 1;\r\n}\r\n");
}

void TestRefusals() {
    perlfmt::Result r = perlfmt::Format("sub f {\n  my $x = ;\n");
    CHECK(!r.ok);
    CHECK(r.error_line >= 1);
    CHECK(r.text == "sub f {\n  my $x = ;\n");
    r = perlfmt::Format("my $x = (1, 2;\nprint 1;\n");
    CHECK(!r.ok);
}

void TestLarge() {
    std::string big = "package Big;\nuse strict;\n\n";
    for (int i = 0; i < 5000; i++) {
        big += "=head2 f" + std::to_string(i) + "\n\nDoes f" + std::to_string(i) + ".\n\n=cut\n\n";
        big += "sub f" + std::to_string(i) + " {\n    my ($self, @args) = @_;\n    if (@args) {\n"
               "        return Big::call(" + std::to_string(i) + ", [@_]);\n    }\n    return;\n}\n\n";
    }
    big += "1;\n";
    const auto t0 = std::chrono::steady_clock::now();
    const perlfmt::Result r = perlfmt::Format(big);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(r.ok);
    CHECK(r.text == big);
    std::printf("perl_format_test: %d lines in %.0f ms\n", 5000 * 14 + 4, ms);
    CHECK(ms < 3000);
}

// The datamunge-shaped fixture (test/fixtures/perl) is a fixed point.
void TestFixtures() {
#ifdef MEP_SOURCE_DIR
    for (const char *name : {"/test/fixtures/perl/example.pl", "/test/fixtures/perl/lib/Binding.pm"}) {
        const std::string path = std::string(MEP_SOURCE_DIR) + name;
        const std::string src = ReadPath(path);
        if (src.empty()) continue;
        const perlfmt::Result r = perlfmt::Format(src);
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
    TestIndentDetection();
    TestCrlf();
    TestRefusals();
    TestLarge();
    TestFixtures();
    std::printf("perl_format_test: %d checks passed\n", g_checks);
    return 0;
}
