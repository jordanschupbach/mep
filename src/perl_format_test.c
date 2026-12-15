// mep's Perl formatter, driven directly.
//
// `mep-pascal-format-test` runs the checks below;
// `mep-pascal-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin); `--check FILE...` reports, per file, whether it
// formats, whether the result is a fixed point and how many lines change.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "perl_format.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static void read_path(const char *path, Str *source) {
    if (strcmp(path, "-") != 0) {
        (void)fs_read_file(path, source);
        return;
    }
    char buffer[4096];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), stdin)) != 0) {
        str_append_n(source, buffer, count);
    }
}

static int format_files(int argc, char **argv) {
    PerlFormatOptions options = {.width = 100, .indent = 0};
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const char *path = argv[i];
        if (strcmp(path, "--indent") == 0 && i + 1 < argc) {
            options.indent = atoi(argv[++i]);
            continue;
        }
        Str source = STR_INIT;
        read_path(path, &source);
        PerlFormatResult result;
        perl_format(str_view(&source), &options, &result);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        perl_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

static StrView take_line(StrView *text) {
    const char *newline = memchr(text->ptr, '\n', text->len);
    if (!newline) {
        const StrView line = *text;
        text->len = 0;
        return line;
    }
    const size_t len = (size_t)(newline - text->ptr);
    const StrView line = {text->ptr, len};
    text->ptr = newline + 1;
    text->len -= len + 1;
    return line;
}

static int check_files(int argc, char **argv) {
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        Str source = STR_INIT;
        read_path(argv[i], &source);
        PerlFormatResult result;
        const int64_t start = time_monotonic_ns();
        perl_format(str_view(&source), NULL, &result);
        const double ms = (double)(time_monotonic_ns() - start) / 1e6;
        if (result.ok) {
            PerlFormatResult again;
            perl_format(str_view(&result.text), NULL, &again);
            const bool fixed = again.ok && sv_eq(str_view(&again.text), str_view(&result.text));
            if (!fixed) status = 1;
            StrView original = str_view(&source);
            StrView formatted = str_view(&result.text);
            size_t changed = 0, first = 0;
            for (size_t line = 1; original.len && formatted.len; ++line) {
                if (!sv_eq(take_line(&original), take_line(&formatted))) {
                    if (!first) first = line;
                    ++changed;
                }
            }
            printf("%s: %zu lines changed", argv[i], changed);
            if (first) printf(" (first at %zu)", first);
            printf("%s, indent %d, %.1f ms\n", fixed ? "" : ", NOT A FIXED POINT",
                   perl_detect_indent(str_view(&source)), ms);
            perl_format_result_free(&again);
        } else {
            printf("%s: refused (line %d: %s)\n", argv[i], result.error_line, str_cstr(&result.error));
            status = 1;
        }
        perl_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

struct Case {
    const char *name;
    const char *in;
    const char *out;
};

// Input -> expected output. Every expected output must also be a fixed point.
static const struct Case cases[] = {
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

static void test_cases(void) {
    const PerlFormatOptions options = {.width = 100, .indent = 4};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct Case *c = &cases[i];
        PerlFormatResult result, again;
        perl_format(sv_from_cstr(c->in), &options, &result);
        const bool expected = sv_eq_cstr(str_view(&result.text), c->out);
        if (!result.ok || !expected) {
            fprintf(stderr, "case '%s':\n--- got (%s)\n%s--- want\n%s---\n",
                    c->name, result.ok ? "ok" : str_cstr(&result.error), str_cstr(&result.text), c->out);
        }
        CHECK(result.ok);
        CHECK(expected);
        perl_format(sv_from_cstr(c->out), &options, &again);
        const bool fixed = again.ok && sv_eq_cstr(str_view(&again.text), c->out);
        if (!fixed) fprintf(stderr, "case '%s' is not a fixed point\n", c->name);
        CHECK(fixed);
        perl_format_result_free(&again);
        perl_format_result_free(&result);
    }
}

static void test_indent_detection(void) {
    const StrView two = SV_LIT("sub f {\n  my $x = 1;\n  if ($x) {\n    print $x;\n  }\n}\n");
    CHECK(perl_detect_indent(two) == 2);
    PerlFormatResult r;
    perl_format(two, NULL, &r);
    CHECK(r.ok && sv_eq(str_view(&r.text), two));
    perl_format_result_free(&r);
    perl_format(SV_LIT("sub f {\n  my $x = 1;\n  if ($x) {\n print $x;\n  }\n}\n"), NULL, &r);
    CHECK(r.ok && sv_eq(str_view(&r.text), two));
    perl_format_result_free(&r);
    const PerlFormatOptions options = {.width = 100, .indent = 4};
    perl_format(two, &options, &r);
    CHECK(r.ok && sv_eq_cstr(str_view(&r.text), "sub f {\n    my $x = 1;\n    if ($x) {\n        print $x;\n    }\n}\n"));
    perl_format_result_free(&r);
    CHECK(perl_detect_indent(SV_LIT("print 1;\n")) == 0);
}

static void test_crlf(void) {
    PerlFormatResult r;
    perl_format(SV_LIT("sub f {\r\nreturn 1;  \r\n}\r\n"), NULL, &r);
    CHECK(r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), "sub f {\r\n    return 1;\r\n}\r\n"));
    perl_format_result_free(&r);
}

static void test_refusals(void) {
    PerlFormatResult r;
    const StrView source = SV_LIT("sub f {\n  my $x = ;\n");
    perl_format(source, NULL, &r);
    CHECK(!r.ok);
    CHECK(r.error_line >= 1);
    CHECK(sv_eq(str_view(&r.text), source));
    perl_format_result_free(&r);
    perl_format(SV_LIT("my $x = (1, 2;\nprint 1;\n"), NULL, &r);
    CHECK(!r.ok);
    perl_format_result_free(&r);
}

static void test_large(void) {
    Str big = str_from_cstr("package Big;\nuse strict;\n\n");
    for (int i = 0; i < 5000; ++i) {
        str_appendf(&big, "=head2 f%d\n\nDoes f%d.\n\n=cut\n\n", i, i);
        str_appendf(&big, "sub f%d {\n    my ($self, @args) = @_;\n    if (@args) {\n"
                    "        return Big::call(%d, [@_]);\n    }\n    return;\n}\n\n", i, i);
    }
    str_append_cstr(&big, "1;\n");
    PerlFormatResult result;
    const int64_t start = time_monotonic_ns();
    perl_format(str_view(&big), NULL, &result);
    const double ms = (double)(time_monotonic_ns() - start) / 1e6;
    CHECK(result.ok);
    CHECK(sv_eq(str_view(&result.text), str_view(&big)));
    printf("perl_format_test: %d lines in %.0f ms\n", 5000 * 14 + 4, ms);
    CHECK(ms < 3000);
    perl_format_result_free(&result);
    str_free(&big);
}

static void test_fixtures(void) {
#ifdef MEP_SOURCE_DIR
    static const char *const paths[] = {
        MEP_SOURCE_DIR "/test/fixtures/perl/example.pl", MEP_SOURCE_DIR "/test/fixtures/perl/lib/Binding.pm",
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        Str source = STR_INIT;
        read_path(paths[i], &source);
        if (!source.len) {
            str_free(&source);
            continue;
        }
        PerlFormatResult r;
        perl_format(str_view(&source), NULL, &r);
        if (!r.ok) fprintf(stderr, "%s: %s (line %d)\n", paths[i], str_cstr(&r.error), r.error_line);
        CHECK(r.ok);
        const bool same = sv_eq(str_view(&r.text), str_view(&source));
        if (!same) {
            StrView want = str_view(&source), got = str_view(&r.text);
            for (size_t line = 1; want.len && got.len; ++line) {
                const StrView a = take_line(&want), b = take_line(&got);
                if (sv_eq(a, b)) continue;
                fprintf(stderr, "%s differs at line %zu:\n  want %.*s\n  got  %.*s\n",
                        paths[i], line, (int)a.len, a.ptr, (int)b.len, b.ptr);
                break;
            }
        }
        CHECK(same);
        perl_format_result_free(&r);
        str_free(&source);
    }
#endif
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    if (argc >= 2 && strcmp(argv[1], "--check") == 0) return check_files(argc, argv);
    test_cases();
    test_indent_detection();
    test_crlf();
    test_refusals();
    test_large();
    test_fixtures();
    printf("perl_format_test: %d checks passed\n", checks);
    return 0;
}
