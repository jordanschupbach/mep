// Windowless integration checks for the native Perl language analysis.
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "base/fs.h"
#include "base/thread.h"
#include "perl_lsp_pod.h"
#include "perl_lsp.h"
#include "pl_dialect.h"

#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/perl"
#define EXAMPLE FIXTURES "/example.pl"
#define BINDING FIXTURES "/lib/Binding.pm"

typedef ARRAY(StrView) Lines;
typedef struct { int line, col; } Position;

static int checks;

static void check(bool ok, const char *expression, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

/* A test can retain results until its checks finish, including temporary
 * results in CHECK expressions and results overwritten during a test. */
#define RESULTS(X) \
    X(Str, strings, str_free) \
    X(Lines, line_lists, free_lines) \
    X(PerlLspDocument *, documents, free_document) \
    X(PerlOutlineRows, outlines, perl_lsp_outline_free) \
    X(PerlSyntaxDiagnostics, diagnostics, perl_lsp_syntax_diagnostics_free) \
    X(PerlSymbols, symbols, perl_lsp_symbols_free) \
    X(PerlSyntaxFolds, folds, perl_lsp_folds_free) \
    X(PerlCompletions, completions, perl_lsp_completions_free) \
    X(PerlLocations, locations, perl_lsp_locations_free) \
    X(PerlLspOccurrences, references, perl_lsp_occurrences_free) \
    X(PerlFormatEdits, edits, perl_lsp_format_edits_free)

static void free_lines(Lines *lines) { array_free(lines); }
static void free_document(PerlLspDocument **doc) { perl_lsp_document_free(*doc); }

#define STORAGE(type, name, release) \
    static ARRAY(type) held_##name; \
    static type hold_##name(type result) { array_push(&held_##name, result); return result; }
RESULTS(STORAGE)
#undef STORAGE

static void reset_results(void) {
#define RELEASE(type, name, release) \
    for (size_t i = 0; i < held_##name.len; ++i) release(&held_##name.items[i]); \
    array_free(&held_##name);
    RESULTS(RELEASE)
#undef RELEASE
}
#undef RESULTS

static bool Has(Str text, const char *needle) {
    return sv_find(str_view(&text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool Eq(Str text, const char *expected) { return sv_eq_cstr(str_view(&text), expected); }
static StrView str_view_value(Str text) { return str_view(&text); }

static Lines split(StrView text, size_t spare) {
    Lines lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) array_push(&lines, line);
    array_reserve(&lines, lines.len + spare);
    return hold_line_lists(lines);
}

static Lines L(const char *text) { return split(sv_from_cstr(text), 0); }

static Lines fixture_with_spare(const char *path, size_t spare) {
    Str data = STR_INIT;
    if (!fs_read_file(path, &data)) abort();
    return split(str_view_value(hold_strings(data)), spare);
}

static Lines Fixture(const char *path) { return fixture_with_spare(path, 0); }

static Position Find(Lines lines, const char *needle, int nth, int delta) {
    for (size_t i = 0; i < lines.len; ++i) {
        const StrView row = lines.items[i];
        for (size_t col = sv_find(row, sv_from_cstr(needle), 0); col != SV_NPOS;
             col = sv_find(row, sv_from_cstr(needle), col + 1)) {
            if (!nth--) return (Position){(int)i, (int)col + delta};
        }
    }
    fprintf(stderr, "fixture has no %s\n", needle);
    abort();
}

static const PerlOutlineRow *FindRow(PerlOutlineRows rows, const char *kind, const char *name) {
    for (size_t i = 0; i < rows.len; ++i) {
        const PerlOutlineRow *row = &rows.items[i];
        if (sv_eq_cstr(row->kind, kind) && sv_eq_cstr(row->name, name)) return row;
    }
    return NULL;
}

static bool HasLabel(PerlCompletions items, const char *label) {
    for (size_t i = 0; i < items.len; ++i) {
        if (Eq(items.items[i].label, label)) return true;
    }
    return false;
}

static PerlLspDocument *Analyze(Lines lines, const char *path) {
    return hold_documents(perl_lsp_analyze(lines.items, lines.len, sv_from_cstr(path)));
}

static void Workspace(void) {
    const StrView root = SV_LIT(FIXTURES);
    perl_lsp_workspace_set(&root, 1);
}

#define PerlLspOutline(doc) hold_outlines(perl_lsp_outline(doc))
#define PerlLspSymbols(doc) hold_symbols(perl_lsp_symbols(doc))
#define PerlLspFolds(doc) hold_folds(perl_lsp_folds(doc))
#define PerlLspDiagnostics(doc) hold_diagnostics(perl_lsp_diagnostics(doc))
#define PerlLspCompletions(doc, line, col) hold_completions(perl_lsp_complete_at(doc, line, col))
#define PerlLspDefinition(doc, line, col) hold_locations(perl_lsp_definition(doc, line, col))
#define PerlLspReferences(doc, line, col) hold_references(perl_lsp_references(doc, line, col))
#define PerlLspIsProlog(doc) perl_lsp_is_prolog(doc)
#define PerlLspIndexSize() perl_lsp_workspace_declaration_count()
#define PerlLspDocFor(name, doc) hold_strings(perl_lsp_documentation(doc, sv_from_cstr(name)))
#define PerlLspPodToMarkdown(text) hold_strings(perl_pod_markdown(SV_LIT(text)))
#define PerlLspRename(doc, line, col, name, error) hold_edits(perl_lsp_rename(doc, line, col, SV_LIT(name), error))

static PerlSyntaxDiagnostics PerlLspPerlCheck(const char *path, Lines lines) {
    return hold_diagnostics(perl_lsp_perl_check(sv_from_cstr(path), lines.items, lines.len));
}

static Str PerlLspFormatDiagnostic(const char *path, PerlSyntaxDiagnostic diag) {
    return hold_strings(perl_lsp_format_diagnostic(sv_from_cstr(path), &diag, "error"));
}

static PerlFormatEdits PerlLspFormat(Lines lines, int indent, Str *error, int first, int last) {
    return hold_edits(perl_lsp_format_edits(lines.items, lines.len, indent, first, last, error));
}

static PerlHover PerlLspHover(const PerlLspDocument *doc, int line, int col) {
    PerlHover result = perl_lsp_hover(doc, line, col);
    hold_strings(result.text);
    return result;
}

static PerlSignatureHelp PerlLspSignatureAt(const PerlLspDocument *doc, int line, int col) {
    PerlSignatureHelp result = perl_lsp_signature(doc, line, col);
    hold_strings(result.label);
    hold_strings(result.documentation);
    return result;
}

static void PerlLspPrepareRename(const PerlLspDocument *doc, int line, int col) {
    hold_strings(perl_lsp_prepare_rename(doc, line, col).placeholder);
}

static void TestDialect(void) {
    CHECK(strcmp(pl_dialect(SV_LIT("use strict;\nmy $x = 1;\n")), "perl") == 0);
    CHECK(strcmp(pl_dialect(SV_LIT("")), "perl") == 0);
    CHECK(strcmp(pl_dialect(SV_LIT("#!/usr/bin/env perl\n:- foo.\n")), "perl") == 0);
    CHECK(strcmp(pl_dialect(SV_LIT("#!/usr/bin/env swipl\n")), "prolog") == 0);
    CHECK(strcmp(pl_dialect(SV_LIT("% CMD: just run-prolog\n:- use_module(library(lists)).\n\nmain :- writeln(hi).\n")), "prolog") == 0);
    CHECK(strcmp(pl_dialect(SV_LIT("parent(tom, bob).\nancestor(X, Y) :- parent(X, Y).\n")), "prolog") == 0);
    CHECK(strcmp(pl_dialect(SV_LIT("%h = (a => 1);\nprint %h;\n")), "perl") == 0);
    PerlLspDocument *pro = Analyze(L(":- use_module(library(lists)).\nmain :- X = [1,2], writeln(X).\n"), "/tmp/x.pl");
    CHECK(PerlLspIsProlog(pro));
    CHECK(PerlLspDiagnostics(pro).len == 0);
    CHECK(PerlLspCompletions(pro, 1, 3).len == 0);
    Str error = STR_INIT;
    PerlLspFormat(L(":- use_module(library(lists)).\nmain :- writeln(x).\n"), 0, &error, -1, -1);
    CHECK(Has(error, "Prolog"));
    str_free(&error);
    // A .pm is always Perl.
    CHECK(!PerlLspIsProlog(Analyze(L("% x\n:- a.\n"), "/tmp/X.pm")));
}

static void TestDiagnostics(void) {
    PerlLspDocument *clean = Analyze(Fixture(BINDING), BINDING);
    CHECK(PerlLspDiagnostics(clean).len == 0);
    PerlLspDocument *ex = Analyze(Fixture(EXAMPLE), EXAMPLE);
    CHECK(PerlLspDiagnostics(ex).len == 0);
    PerlLspDocument *broken = Analyze(L("use strict;\nsub f {\n    my $x = (1 + ;\n}\n"), "");
    PerlSyntaxDiagnostics diags = PerlLspDiagnostics(broken);
    CHECK(diags.len != 0);
    CHECK(diags.items[0].range.line == 2);
    CHECK(Has(PerlLspFormatDiagnostic("m.pl", diags.items[0]), ": error:"));
    CHECK(Has(PerlLspFormatDiagnostic("m.pl", diags.items[0]), "m.pl:3:"));
    CHECK(PerlLspDiagnostics(Analyze(L("sub f {\n    if ($x) {\n"), "")).len != 0);
    // perl -c is opt-in.
    CHECK(PerlLspPerlCheck(EXAMPLE, Fixture(EXAMPLE)).len == 0 || getenv("MEP_PERL_CHECK"));
}

static void TestSymbolsAndFolds(void) {
    PerlLspDocument *doc = Analyze(Fixture(BINDING), BINDING);
    PerlOutlineRows rows = PerlLspOutline(doc);
    CHECK(FindRow(rows, "package", "Binding"));
    const PerlOutlineRow *df = FindRow(rows, "package", "Binding::DataFrame");
    CHECK(df && Eq(df->summary, "A table of named, typed columns."));
    CHECK(df && df->depth == 0);
    const PerlOutlineRow *sel = FindRow(rows, "sub", "select");
    CHECK(sel && sv_eq_cstr(sel->qualified, "Binding::DataFrame::select"));
    CHECK(sel && sv_eq_cstr(sel->signature, "sub select($selected_columns)"));
    CHECK(sel && Eq(sel->summary, "Keeps the named columns, in the order given."));
    CHECK(sel && sel->depth == 1);
    const PerlOutlineRow *nw = FindRow(rows, "method", "new");
    CHECK(nw && sv_eq_cstr(nw->qualified, "Binding::DataFrame::new"));
    CHECK(FindRow(rows, "sub", "read_csv") && sv_eq_cstr(FindRow(rows, "sub", "read_csv")->qualified, "Binding::read_csv"));
    CHECK(FindRow(rows, "sub", "mean") && sv_eq_cstr(FindRow(rows, "sub", "mean")->qualified, "Binding::Column::mean"));

    PerlSymbols syms = PerlLspSymbols(doc);
    bool select_under_df = false;
    for (size_t i = 0; i < syms.len; ++i) {
        PerlSymbol s = syms.items[i];
        if (sv_eq_cstr(s.name, "select") && s.parent >= 0 && sv_eq_cstr(syms.items[s.parent].name, "Binding::DataFrame")) {
            select_under_df = true;
            CHECK(s.kind == 12);
        }
        if (sv_eq_cstr(s.name, "Binding::Column")) CHECK(s.kind == 4);
    }
    CHECK(select_under_df);

    PerlSyntaxFolds folds = PerlLspFolds(doc);
    bool sub_fold = false, pod_fold = false;
    Lines lines = Fixture(BINDING);
    const int new_line = Find(lines, "sub new", 0, 0).line;
    for (size_t i = 0; i < folds.len; ++i) {
        PerlSyntaxFold f = folds.items[i];
        if (f.start_line == new_line) sub_fold = true;
        if (strcmp(f.kind, "comment") == 0) pod_fold = true;
    }
    CHECK(sub_fold);
    CHECK(pod_fold);

    // Statement and block packages, constants, use parent, CPAN-style POD after __END__.
    PerlLspDocument *cpan = Analyze(L("package Shape {\n    sub area { 0 }\n}\n"
                                       "package Square;\nuse parent -norequire, 'Shape';\n"
                                       "use constant SIDES => 4;\nuse constant { PI => 3.14, E => 2.71 };\n"
                                       "sub new {\n    my ($class, %args) = @_;\n    return bless {%args}, $class;\n}\n"
                                       "sub side { my $self = shift; return $self->{side} }\n"
                                       "package main;\nmy $s = Square->new(side => 2);\nprint $s->area;\n"
                                       "__END__\n\n=head1 METHODS\n\n=head2 side\n\nThe length of a side.\n\n=cut\n"),
                                     "/tmp/shapes.pl");
    PerlOutlineRows crows = PerlLspOutline(cpan);
    CHECK(FindRow(crows, "package", "Shape") && FindRow(crows, "sub", "area") && sv_eq_cstr(FindRow(crows, "sub", "area")->qualified, "Shape::area"));
    CHECK(FindRow(crows, "constant", "SIDES") && FindRow(crows, "constant", "PI") && FindRow(crows, "constant", "E"));
    CHECK(sv_eq_cstr(FindRow(crows, "constant", "PI")->qualified, "Square::PI"));
    CHECK(FindRow(crows, "method", "new") && sv_eq_cstr(FindRow(crows, "method", "new")->signature, "sub new(%args)"));
    CHECK(FindRow(crows, "method", "side") && Eq(FindRow(crows, "method", "side")->summary, "The length of a side."));
    // Inheritance through `use parent`.
    PerlHover h = PerlLspHover(cpan, 14, 11);
    CHECK(h.text.len && Has(h.text, "sub area()") && Has(h.text, "*Shape*"));
}

static void TestPod(void) {
    Str md = PerlLspPodToMarkdown(
        "=head2 select\n\n    my $r = $df->select($cols);\n\nKeeps B<only> the I<named> C<columns>, see L<Foo::Bar>\n"
        "and L<the docs|Foo/\"Usage\">. E<lt>tagE<gt>\n\n=over 4\n\n=item C<$cols> (array)\n\nThe names.\n\n=item *\n\n"
        "Bulleted.\n\n=back\n\n=begin html\n\n<p>x</p>\n\n=end html\n\nC<< $a->b >> done.\n\n=cut\n");
    CHECK(Has(md, "### select"));
    CHECK(Has(md, "```perl\nmy $r = $df->select($cols);\n```"));
    CHECK(Has(md, "Keeps **only** the *named* `columns`, see Foo::Bar and the docs. <tag>"));
    CHECK(Has(md, "- `$cols` (array)"));
    CHECK(Has(md, "  The names."));
    CHECK(Has(md, "- Bulleted."));
    CHECK(!Has(md, "<p>"));
    CHECK(Has(md, "`$a->b` done."));
    CHECK(!Has(md, "=cut"));
}

static void TestDocs(void) {
    Workspace();
    CHECK(PerlLspIndexSize() > 10);
    Str doc = PerlLspDocFor("DataFrame::select", NULL);
    CHECK(Has(doc, "sub select($selected_columns)"));
    CHECK(Has(doc, "Keeps the named columns, in the order given."));
    CHECK(Has(doc, "- `$selected_columns` (array reference of string)"));
    CHECK(Has(doc, "Returns Binding::DataFrame or undef."));
    CHECK(sv_eq(str_view(&doc), str_view_value(PerlLspDocFor("DataFrame->select", NULL))));
    CHECK(sv_eq(str_view(&doc), str_view_value(PerlLspDocFor("Binding::DataFrame::select()", NULL))));
    CHECK(Has(PerlLspDocFor("select", NULL), "Keeps the named columns"));
    // Inherited.
    CHECK(Has(PerlLspDocFor("DataFrame->close", NULL), "Binding::NativeObject"));
    Str cls = PerlLspDocFor("Binding::DataFrame", NULL);
    CHECK(Has(cls, "package Binding::DataFrame"));
    CHECK(Has(cls, "Inherits from `Binding::NativeObject`."));
    CHECK(Has(cls, "**Subs**"));
    CHECK(Has(cls, "`sub sort_by($column, $descending)`: Sorts the rows by one column."));
    CHECK(Has(cls, "`sub close()`"));  // inherited
    CHECK(!Has(cls, "=head1"));
    CHECK(Has(PerlLspDocFor("read_csv", NULL), "Reads a CSV file"));
    CHECK(PerlLspDocFor("NoSuchThing", NULL).len == 0);
    // A variable typed by the document.
    PerlLspDocument *ex = Analyze(Fixture(EXAMPLE), EXAMPLE);
    CHECK(Has(PerlLspDocFor("$sales->sort_by", ex), "Sorts the rows"));
}

static void TestHoverAndTypes(void) {
    Workspace();
    Lines lines = Fixture(EXAMPLE);
    PerlLspDocument *doc = Analyze(lines, EXAMPLE);
    // ->select on a `P->new` variable.
    Position p = Find(lines, "->select", 0, 3);
    PerlHover h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len);
    CHECK(Has(h.text, "sub select($selected_columns)"));
    CHECK(Has(h.text, "*Binding::DataFrame*"));
    CHECK(Has(h.text, "Keeps the named columns, in the order given."));
    CHECK(!Has(h.text, "### select"));  // the heading is the signature
    // A chained call through "Returns Binding::DataFrame".
    p = Find(lines, "->sort_by", 0, 3);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "Sorts the rows by one column."));
    // Through "Returns Binding::Column".
    p = Find(lines, "->mean", 0, 3);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "The mean of the non-null values."));
    // The class name.
    p = Find(lines, "Binding::DataFrame->new", 0, 10);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "A table of named, typed columns."));
    // new.
    p = Find(lines, "->new", 0, 3);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "Copy a numeric vector"));
    // A variable's type.
    p = Find(lines, "$top", 0, 1);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "$top: Binding::DataFrame"));
    p = Find(lines, "$csv", 0, 1);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "$csv: Binding::DataFrame"));
    // A qualified function, a local sub with comments, a builtin.
    p = Find(lines, "read_csv('", 0, 2);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "Reads a CSV file"));
    p = Find(lines, "summarize($top", 0, 2);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "sub summarize($df, $n)"));
    p = Find(lines, "print \"rows", 0, 2);
    h = PerlLspHover(doc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "perldoc -f print"));
    // Nothing on a string.
    p = Find(lines, "'region'", 0, 2);
    CHECK(!PerlLspHover(doc, p.line, p.col).text.len);
    // A package in a bare block subclassing a binding class (datamunge's optim examples), SUPER::.
    Lines sub = L("use Binding;\n{\n    package Mine;\n    use parent -norequire, 'Binding::DataFrame';\n"
                       "    sub new { my ($class) = @_; my $self = $class->SUPER::new(); return $self; }\n}\n"
                       "{\n    my $m = Mine->new();\n    print $m->nrows();\n}\n");
    PerlLspDocument *sdoc = Analyze(sub, EXAMPLE);
    bool mine = false;
    PerlOutlineRows outline = PerlLspOutline(sdoc);
    for (size_t i = 0; i < outline.len; ++i) {
        const PerlOutlineRow *r = &outline.items[i];
        mine = mine || (sv_eq_cstr(r->name, "new") && sv_eq_cstr(r->qualified, "Mine::new"));
    }
    CHECK(mine);
    p = Find(sub, "SUPER::new", 0, 8);
    h = PerlLspHover(sdoc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "Copy a numeric vector"));
    p = Find(sub, "->nrows", 0, 3);
    h = PerlLspHover(sdoc, p.line, p.col);
    CHECK(h.text.len && Has(h.text, "The number of rows."));
}

static void TestCompletion(void) {
    Workspace();
    Lines lines = fixture_with_spare(EXAMPLE, 10);
    array_push(&lines, SV_LIT("$sales->"));
    array_push(&lines, SV_LIT("$sales->so"));
    array_push(&lines, SV_LIT("$sales->select(['a'])->column('x')->"));
    array_push(&lines, SV_LIT("Binding::DataFrame::"));
    array_push(&lines, SV_LIT("$sa"));
    array_push(&lines, SV_LIT("$unknown->"));
    array_push(&lines, SV_LIT("Binding::Data"));
    array_push(&lines, SV_LIT("read_"));
    array_push(&lines, SV_LIT("$sales"));
    array_push(&lines, SV_LIT("  ->"));
    const int n = (int)lines.len;
    PerlLspDocument *doc = Analyze(lines, EXAMPLE);
    PerlCompletions items = PerlLspCompletions(doc, n - 10, 8);
    CHECK(HasLabel(items, "select"));
    CHECK(HasLabel(items, "sort_by"));
    CHECK(HasLabel(items, "nrows"));
    CHECK(HasLabel(items, "close"));  // inherited through @ISA
    CHECK(HasLabel(items, "new"));
    CHECK(!HasLabel(items, "mean"));
    for (size_t i = 0; i < items.len; ++i) {
        PerlCompletion it = items.items[i];
        if (Eq(it.label, "select")) {
            CHECK(Has(it.documentation, "Keeps the named columns"));
            CHECK(Eq(it.detail, "sub select($selected_columns)"));
            CHECK(it.replace_start == 8 && it.replace_end == 8);
        }
    }
    items = PerlLspCompletions(doc, n - 9, 10);
    CHECK(items.len == 1 && Eq(items.items[0].label, "sort_by") && items.items[0].replace_start == 8);
    items = PerlLspCompletions(doc, n - 8, (int)lines.items[n - 8].len);
    CHECK(HasLabel(items, "mean") && !HasLabel(items, "select"));
    items = PerlLspCompletions(doc, n - 7, 20);
    CHECK(HasLabel(items, "Binding::DataFrame::select"));
    items = PerlLspCompletions(doc, n - 6, 3);
    CHECK(HasLabel(items, "$sales"));
    CHECK(!items.len || items.items[0].replace_start == 0);
    CHECK(PerlLspCompletions(doc, n - 5, 10).len == 0);
    items = PerlLspCompletions(doc, n - 4, 13);
    CHECK(HasLabel(items, "Binding::DataFrame"));
    items = PerlLspCompletions(doc, n - 3, 5);
    CHECK(HasLabel(items, "read_csv"));
    // `->` on a continuation line.
    items = PerlLspCompletions(doc, n - 1, 4);
    CHECK(HasLabel(items, "select"));
    // In a method: $self-> and the package's subs.
    PerlLspDocument *inner = Analyze(L("package A;\nsub new { my $class = shift; return bless {}, $class }\n"
                                        "sub p { 1 }\nsub f {\n    my ($self) = @_;\n    $self->\n}\n"), "");
    items = PerlLspCompletions(inner, 5, 11);
    CHECK(HasLabel(items, "p") && HasLabel(items, "f") && HasLabel(items, "new"));
}

static void TestSignatureHelp(void) {
    Workspace();
    Lines lines = fixture_with_spare(EXAMPLE, 4);
    array_push(&lines, SV_LIT("$sales->sort_by('a', "));
    array_push(&lines, SV_LIT("my $f = Binding::read_csv("));
    array_push(&lines, SV_LIT("summarize($sales, "));
    array_push(&lines, SV_LIT("join(', ', "));
    const int n = (int)lines.len;
    PerlLspDocument *doc = Analyze(lines, EXAMPLE);
    PerlSignatureHelp sh = PerlLspSignatureAt(doc, n - 4, 21);
    CHECK(sh.label.len);
    CHECK(Eq(sh.label, "sort_by($column, $descending)"));
    CHECK(sh.params->len == 2 && sh.active_param == 1);
    CHECK(Has(sh.documentation, "Sorts the rows by one column."));
    sh = PerlLspSignatureAt(doc, n - 3, 26);
    CHECK(sh.label.len && Eq(sh.label, "read_csv($path)"));
    sh = PerlLspSignatureAt(doc, n - 2, 18);
    CHECK(sh.label.len && Eq(sh.label, "summarize($df, $n)") && sh.active_param == 1);
    sh = PerlLspSignatureAt(doc, n - 1, 11);
    CHECK(sh.label.len && Eq(sh.label, "join EXPR, LIST") && sh.active_param == 1);
}

static void TestDefinitionReferencesRename(void) {
    Workspace();
    Lines lines = Fixture(EXAMPLE);
    PerlLspDocument *doc = Analyze(lines, EXAMPLE);
    Lines blines = Fixture(BINDING);
    Position p = Find(lines, "->select", 0, 3);
    PerlLocations defs = PerlLspDefinition(doc, p.line, p.col);
    CHECK(defs.len == 1);
    CHECK(Eq(defs.items[0].path, BINDING));
    CHECK(defs.items[0].range.line == Find(blines, "sub select", 0, 0).line);
    p = Find(lines, "Binding::DataFrame->new", 0, 3);
    defs = PerlLspDefinition(doc, p.line, p.col);
    CHECK(defs.len != 0 && defs.items[0].range.line == Find(blines, "package Binding::DataFrame", 0, 0).line);
    p = Find(lines, "->mean", 0, 3);
    defs = PerlLspDefinition(doc, p.line, p.col);
    CHECK(defs.len != 0 && defs.items[0].range.line == Find(blines, "sub mean", 0, 0).line);
    p = Find(lines, "read_csv('", 0, 2);
    defs = PerlLspDefinition(doc, p.line, p.col);
    CHECK(defs.len != 0 && defs.items[0].range.line == Find(blines, "sub read_csv", 0, 0).line);
    // A local sub and a variable.
    p = Find(lines, "summarize($top", 0, 2);
    defs = PerlLspDefinition(doc, p.line, p.col);
    CHECK(defs.len != 0 && !defs.items[0].path.len && defs.items[0].range.line == Find(lines, "sub summarize", 0, 0).line);
    p = Find(lines, "summarize($top", 0, 12);
    defs = PerlLspDefinition(doc, p.line, p.col);
    CHECK(defs.len != 0 && defs.items[0].range.line == Find(lines, "my $top", 0, 0).line);

    p = Find(lines, "$sales", 0, 1);
    PerlLspOccurrences refs = PerlLspReferences(doc, p.line, p.col);
    CHECK(refs.len == 3);
    CHECK(refs.items[0].declaration);
    Str error = STR_INIT;
    PerlFormatEdits edits = PerlLspRename(doc, p.line, p.col, "$revenue", &error);
    CHECK(!error.len && edits.len == 3 && Eq(edits.items[0].text, "revenue"));
    PerlLspRename(doc, p.line, p.col, "9x", &error);
    CHECK(error.len != 0);
    str_free(&error);
    // $df is scoped to summarize().
    p = Find(lines, "$df->select", 0, 1);
    CHECK(PerlLspReferences(doc, p.line, p.col).len == 2);
    // A sub: its declaration and calls.
    p = Find(lines, "sub summarize", 0, 5);
    CHECK(PerlLspReferences(doc, p.line, p.col).len == 2);
}

static void TestFormatting(void) {
    Str error = STR_INIT;
    PerlFormatEdits edits = PerlLspFormat(L("if ($a) {\nprint 1;   \n}\n"), 0, &error, -1, -1);
    CHECK(!error.len);
    CHECK(edits.len == 1);
    CHECK(edits.items[0].range.line == 1 && Eq(edits.items[0].text, "    print 1;"));
    PerlFormatEdits two = PerlLspFormat(L("if ($a) {\n  if ($b) {\nprint 1;\n  }\n}\n"), 0, &error, -1, -1);
    CHECK(two.len == 1 && Eq(two.items[0].text, "    print 1;"));
    PerlFormatEdits ranged = PerlLspFormat(L("if ($a) {\nprint 1;\nprint 2;\n}\n"), 4, &error, 2, 2);
    CHECK(ranged.len == 1 && ranged.items[0].range.line == 2);
    CHECK(PerlLspFormat(Fixture(BINDING), 0, &error, -1, -1).len == 0 && !error.len);
    CHECK(PerlLspFormat(Fixture(EXAMPLE), 0, &error, -1, -1).len == 0 && !error.len);
    PerlLspFormat(L("sub f {\n  my $x = (1 + ;\n}\n"), 0, &error, -1, -1);
    CHECK(Has(error, "line 2"));
    str_free(&error);
}

static void TestRobustness(void) {
    // Nothing may crash on fragments, at every position.
    const char *const samples[] = {
        "", "$", "$a->", "sub", "sub {", "package", "package A::", "my ($a, $b) = @_;\n$a->b->c->(",
        "use parent", "use constant {", "print <<EOF;\nx\nEOF\n", "=head1 X\n\nC<", "my %h = (a => 1);\n$h{",
        "class Foo :isa(Bar) { method m($x) { } }", "s/(a)/$1/eg; tr/a-z//;", "__END__\n$x->",
        "@{$x}->[0]->", "$x->$y->", "Foo::->new->", "sub f :lvalue { }", "local $_ = shift;",
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        const char *s = samples[i];
        Lines lines = L(s);
        PerlLspDocument *doc = Analyze(lines, "");
        PerlLspDiagnostics(doc);
        PerlLspSymbols(doc);
        PerlLspFolds(doc);
        PerlLspOutline(doc);
        for (int l = 0; l < (int)lines.len; l++) {
            for (int c = 0; c <= (int)lines.items[l].len + 1; c++) {
                PerlLspCompletions(doc, l, c);
                PerlLspHover(doc, l, c);
                PerlLspSignatureAt(doc, l, c);
                PerlLspDefinition(doc, l, c);
                PerlLspReferences(doc, l, c);
                PerlLspPrepareRename(doc, l, c);
            }
        }
        PerlLspDocFor(s, doc);
        reset_results();
    }
    CHECK(true);
}


static void TestLargeFile(void) {
    Str text = str_from_cstr("package Big;\nuse strict;\n\n");
    for (int c = 0; c < 500; ++c) {
        str_appendf(&text, "package Big::C%d;\n\n=head1 Big::C%d\n\nClass %d.\n\n=cut\n\n"
                           "our @ISA = ('Big::NativeObject');\n\n", c, c, c);
        for (int m = 0; m < 12; ++m) {
            str_appendf(&text, "=head2 m%d\n\n    my $result = $obj->m%d($x);\n\n"
                               "Method %d.\n\nReturns Big::C%d or undef.\n\n=cut\n\n"
                               "sub m%d {\n    return Big::Rosetta::call(%d, [@_]);\n}\n\n",
                        m, m, m, c, m, c * 12 + m);
        }
    }
    str_append_cstr(&text, "1;\n");
    Lines lines = split(str_view_value(hold_strings(text)), 0);
    CHECK(lines.len > 80000);
    const int64_t start = time_monotonic_ns();
    PerlLspDocument *doc = Analyze(lines, "");
    const int64_t ms = (time_monotonic_ns() - start) / 1000000;
    printf("perl_lsp_test: analysed %zu lines in %" PRId64 " ms\n", lines.len, ms);
    CHECK(PerlLspOutline(doc).len == 1 + 500 * 13);
    CHECK(ms < 3000);
    const int64_t query = time_monotonic_ns();
    PerlLspHover(doc, (int)lines.len - 4, 20);
    PerlLspCompletions(doc, (int)lines.len - 2, 0);
    CHECK(time_monotonic_ns() - query < INT64_C(1000000000));
}

static void set_search_path(const char *value) {
#ifdef _WIN32
    if (_putenv_s("MEP_PERL_PATH", value ? value : "")) abort();
#else
    if (value ? setenv("MEP_PERL_PATH", value, 1) : unsetenv("MEP_PERL_PATH")) abort();
#endif
}

static StrView child_path(StrView root, const char *name) {
    return str_view_value(hold_strings(path_join(root, sv_from_cstr(name))));
}

static void write_file(StrView root, const char *name, StrView text) {
    if (!fs_write_file(child_path(root, name).ptr, text)) abort();
}

static void TestWorkspaceScan(void) {
    Str temp = STR_INIT;
    fs_temp_dir(&temp);
    const StrView base = str_view_value(hold_strings(temp));
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = (int)getpid();
#endif
    const StrView root = child_path(base, str_view_value(hold_strings(str_printf("mep-perl-lsp-test-%d", pid))).ptr);
    (void)fs_remove_all(root.ptr);
    const char *const directories[] = {"lib/My", "build/lib", ".hidden", "extra"};
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); ++i) {
        if (!fs_mkdir_p(child_path(root, directories[i]).ptr)) abort();
    }
    write_file(root, "lib/My/Mod.pm", SV_LIT("package My::Mod;\nsub visible { 1 }\n1;\n"));
    write_file(root, "build/lib/Gen.pm", SV_LIT("package Gen;\nsub built { 1 }\n1;\n"));
    write_file(root, ".hidden/H.pm", SV_LIT("package H;\nsub hidden { 1 }\n1;\n"));
    write_file(root, "extra/Path.pm", SV_LIT("package Path;\nsub from_path { 1 }\n1;\n"));
    write_file(root, "lib/rules.pl", SV_LIT(":- use_module(library(lists)).\nrule(X) :- member(X, [1]).\n"));

    const char *old = getenv("MEP_PERL_PATH");
    const char *saved = old ? str_view_value(hold_strings(str_from_cstr(old))).ptr : NULL;
    set_search_path(child_path(root, "extra").ptr);
    const StrView roots[] = {child_path(root, "lib"), root};
    perl_lsp_workspace_set(roots, 2);
    set_search_path(saved);
    CHECK(PerlLspDocFor("visible", NULL).len > 0);
    CHECK(PerlLspDocFor("from_path", NULL).len > 0);
    CHECK(!PerlLspDocFor("built", NULL).len);
    CHECK(!PerlLspDocFor("hidden", NULL).len);
    CHECK(!PerlLspDocFor("rule", NULL).len);
    write_file(root, "lib/My/Mod.pm", SV_LIT("package My::Mod;\nsub renamed { 1 }\n1;\n"));
    perl_lsp_workspace_index_file(child_path(root, "lib/My/Mod.pm"));
    CHECK(!PerlLspDocFor("visible", NULL).len);
    CHECK(PerlLspDocFor("renamed", NULL).len > 0);
    (void)fs_remove_all(root.ptr);
}

int main(void) {
    void (*const tests[])(void) = {
        TestDialect, TestDiagnostics, TestSymbolsAndFolds, TestPod, TestDocs, TestHoverAndTypes,
        TestCompletion, TestSignatureHelp, TestDefinitionReferencesRename, TestFormatting,
        TestLargeFile, TestRobustness, TestWorkspaceScan,
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
        tests[i]();
        reset_results();
    }
    perl_lsp_workspace_set(NULL, 0);
    printf("perl_lsp_test: %d checks passed\n", checks);
    return 0;
}
