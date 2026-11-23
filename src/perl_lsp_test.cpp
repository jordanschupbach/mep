// Windowless test for perl_lsp.cpp -- the analysis half of mep's own Perl
// language server (`mep-perl-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/perl: a datamunge-shaped
// binding (lib/Binding.pm: a package per class, the POD right before each
// sub, "Returns P" types, @ISA) and a script using it (example.pl).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "perl_lsp.h"
#include "pl_dialect.h"

namespace {
int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

bool Has(const std::string &hay, const std::string &needle) { return hay.find(needle) != std::string::npos; }

std::vector<std::string> L(const std::string &text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

std::string ReadFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/perl";
const std::string kExample = kFixtures + "/example.pl";
const std::string kBinding = kFixtures + "/lib/Binding.pm";

// The (line, col) of the `nth` occurrence of `needle`, plus `delta`.
std::pair<int, int> Find(const std::vector<std::string> &lines, const std::string &needle, int nth = 0, int delta = 0) {
    for (size_t l = 0; l < lines.size(); l++) {
        for (size_t at = lines[l].find(needle); at != std::string::npos; at = lines[l].find(needle, at + 1)) {
            if (nth-- == 0) return {static_cast<int>(l), static_cast<int>(at) + delta};
        }
    }
    std::fprintf(stderr, "fixture has no %s\n", needle.c_str());
    std::abort();
}

bool HasLabel(const std::vector<PerlLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

void TestDialect() {
    CHECK(std::string(PlDialect("use strict;\nmy $x = 1;\n")) == "perl");
    CHECK(std::string(PlDialect("")) == "perl");
    CHECK(std::string(PlDialect("#!/usr/bin/env perl\n:- foo.\n")) == "perl");
    CHECK(std::string(PlDialect("#!/usr/bin/env swipl\n")) == "prolog");
    CHECK(std::string(PlDialect("% CMD: just run-prolog\n:- use_module(library(lists)).\n\nmain :- writeln(hi).\n")) ==
          "prolog");
    CHECK(std::string(PlDialect("parent(tom, bob).\nancestor(X, Y) :- parent(X, Y).\n")) == "prolog");
    CHECK(std::string(PlDialect("%h = (a => 1);\nprint %h;\n")) == "perl");
    const auto pro = PerlLspAnalyze(L(":- use_module(library(lists)).\nmain :- X = [1,2], writeln(X).\n"), "/tmp/x.pl");
    CHECK(PerlLspIsProlog(*pro));
    CHECK(PerlLspDiagnostics(*pro).empty());
    CHECK(PerlLspCompletions(*pro, 1, 3).empty());
    std::string error;
    PerlLspFormat(L(":- use_module(library(lists)).\nmain :- writeln(x).\n"), 0, &error);
    CHECK(Has(error, "Prolog"));
    // A .pm is always Perl.
    CHECK(!PerlLspIsProlog(*PerlLspAnalyze(L("% x\n:- a.\n"), "/tmp/X.pm")));
}

void TestDiagnostics() {
    const auto clean = PerlLspAnalyze(L(ReadFile(kBinding)), kBinding);
    CHECK(PerlLspDiagnostics(*clean).empty());
    const auto ex = PerlLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(PerlLspDiagnostics(*ex).empty());
    const auto broken = PerlLspAnalyze(L("use strict;\nsub f {\n    my $x = (1 + ;\n}\n"));
    const auto diags = PerlLspDiagnostics(*broken);
    CHECK(!diags.empty());
    CHECK(diags[0].range.line == 2);
    CHECK(PerlLspDiagnosticFails(diags[0]));
    CHECK(Has(PerlLspFormatDiagnostic("m.pl", diags[0]), "m.pl:3:"));
    CHECK(!PerlLspDiagnostics(*PerlLspAnalyze(L("sub f {\n    if ($x) {\n"))).empty());
    // perl -c is opt-in.
    CHECK(PerlLspPerlCheck(kExample, L(ReadFile(kExample))).empty() || std::getenv("MEP_PERL_CHECK"));
}

void TestSymbolsAndFolds() {
    const auto doc = PerlLspAnalyze(L(ReadFile(kBinding)), kBinding);
    const auto rows = PerlLspOutline(*doc);
    auto find = [&](const std::string &kind, const std::string &name) -> const PerlLspOutlineRow * {
        for (const auto &r : rows) {
            if (r.kind == kind && r.name == name) return &r;
        }
        return nullptr;
    };
    CHECK(find("package", "Binding"));
    const PerlLspOutlineRow *df = find("package", "Binding::DataFrame");
    CHECK(df && df->summary == "A table of named, typed columns.");
    CHECK(df && df->depth == 0);
    const PerlLspOutlineRow *sel = find("sub", "select");
    CHECK(sel && sel->qualified == "Binding::DataFrame::select");
    CHECK(sel && sel->signature == "sub select($selected_columns)");
    CHECK(sel && sel->summary == "Keeps the named columns, in the order given.");
    CHECK(sel && sel->depth == 1);
    const PerlLspOutlineRow *nw = find("method", "new");
    CHECK(nw && nw->qualified == "Binding::DataFrame::new");
    CHECK(find("sub", "read_csv") && find("sub", "read_csv")->qualified == "Binding::read_csv");
    CHECK(find("sub", "mean") && find("sub", "mean")->qualified == "Binding::Column::mean");

    const auto syms = PerlLspSymbols(*doc);
    bool select_under_df = false;
    for (const auto &s : syms) {
        if (s.name == "select" && s.parent >= 0 && syms[static_cast<size_t>(s.parent)].name == "Binding::DataFrame") {
            select_under_df = true;
            CHECK(s.kind == PerlLspSymbolKind::Function);
        }
        if (s.name == "Binding::Column") CHECK(s.kind == PerlLspSymbolKind::Package);
    }
    CHECK(select_under_df);

    const auto folds = PerlLspFolds(*doc);
    bool sub_fold = false, pod_fold = false;
    const auto lines = L(ReadFile(kBinding));
    const int new_line = Find(lines, "sub new").first;
    for (const auto &f : folds) {
        if (f.start_line == new_line) sub_fold = true;
        if (f.kind == "comment") pod_fold = true;
    }
    CHECK(sub_fold);
    CHECK(pod_fold);

    // Statement and block packages, constants, use parent, CPAN-style POD after __END__.
    const auto cpan = PerlLspAnalyze(L("package Shape {\n    sub area { 0 }\n}\n"
                                       "package Square;\nuse parent -norequire, 'Shape';\n"
                                       "use constant SIDES => 4;\nuse constant { PI => 3.14, E => 2.71 };\n"
                                       "sub new {\n    my ($class, %args) = @_;\n    return bless {%args}, $class;\n}\n"
                                       "sub side { my $self = shift; return $self->{side} }\n"
                                       "package main;\nmy $s = Square->new(side => 2);\nprint $s->area;\n"
                                       "__END__\n\n=head1 METHODS\n\n=head2 side\n\nThe length of a side.\n\n=cut\n"),
                                     "/tmp/shapes.pl");
    const auto crows = PerlLspOutline(*cpan);
    auto cfind = [&](const std::string &kind, const std::string &name) -> const PerlLspOutlineRow * {
        for (const auto &r : crows) {
            if (r.kind == kind && r.name == name) return &r;
        }
        return nullptr;
    };
    CHECK(cfind("package", "Shape") && cfind("sub", "area") && cfind("sub", "area")->qualified == "Shape::area");
    CHECK(cfind("constant", "SIDES") && cfind("constant", "PI") && cfind("constant", "E"));
    CHECK(cfind("constant", "PI")->qualified == "Square::PI");
    CHECK(cfind("method", "new") && cfind("method", "new")->signature == "sub new(%args)");
    CHECK(cfind("method", "side") && cfind("method", "side")->summary == "The length of a side.");
    // Inheritance through `use parent`.
    const auto h = PerlLspHover(*cpan, 14, 11);
    CHECK(h.found && Has(h.text, "sub area()") && Has(h.text, "*Shape*"));
}

void TestPod() {
    const std::string md = PerlLspPodToMarkdown(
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

void TestDocs() {
    PerlLspSetWorkspace({kFixtures});
    CHECK(PerlLspIndexSize() > 10);
    const std::string doc = PerlLspDocFor("DataFrame::select", nullptr);
    CHECK(Has(doc, "sub select($selected_columns)"));
    CHECK(Has(doc, "Keeps the named columns, in the order given."));
    CHECK(Has(doc, "- `$selected_columns` (array reference of string)"));
    CHECK(Has(doc, "Returns Binding::DataFrame or undef."));
    CHECK(PerlLspDocFor("DataFrame->select", nullptr) == doc);
    CHECK(PerlLspDocFor("Binding::DataFrame::select()", nullptr) == doc);
    CHECK(Has(PerlLspDocFor("select", nullptr), "Keeps the named columns"));
    // Inherited.
    CHECK(Has(PerlLspDocFor("DataFrame->close", nullptr), "Binding::NativeObject"));
    const std::string cls = PerlLspDocFor("Binding::DataFrame", nullptr);
    CHECK(Has(cls, "package Binding::DataFrame"));
    CHECK(Has(cls, "Inherits from `Binding::NativeObject`."));
    CHECK(Has(cls, "**Subs**"));
    CHECK(Has(cls, "`sub sort_by($column, $descending)`: Sorts the rows by one column."));
    CHECK(Has(cls, "`sub close()`"));  // inherited
    CHECK(!Has(cls, "=head1"));
    CHECK(Has(PerlLspDocFor("read_csv", nullptr), "Reads a CSV file"));
    CHECK(PerlLspDocFor("NoSuchThing", nullptr).empty());
    // A variable typed by the document.
    const auto ex = PerlLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(Has(PerlLspDocFor("$sales->sort_by", ex.get()), "Sorts the rows"));
}

void TestHoverAndTypes() {
    PerlLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = PerlLspAnalyze(lines, kExample);
    // ->select on a `P->new` variable.
    auto p = Find(lines, "->select", 0, 3);
    PerlLspHoverInfo h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found);
    CHECK(Has(h.text, "sub select($selected_columns)"));
    CHECK(Has(h.text, "*Binding::DataFrame*"));
    CHECK(Has(h.text, "Keeps the named columns, in the order given."));
    CHECK(!Has(h.text, "### select"));  // the heading is the signature
    // A chained call through "Returns Binding::DataFrame".
    p = Find(lines, "->sort_by", 0, 3);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Sorts the rows by one column."));
    // Through "Returns Binding::Column".
    p = Find(lines, "->mean", 0, 3);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "The mean of the non-null values."));
    // The class name.
    p = Find(lines, "Binding::DataFrame->new", 0, 10);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "A table of named, typed columns."));
    // new.
    p = Find(lines, "->new", 0, 3);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Copy a numeric vector"));
    // A variable's type.
    p = Find(lines, "$top", 0, 1);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "$top: Binding::DataFrame"));
    p = Find(lines, "$csv", 0, 1);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "$csv: Binding::DataFrame"));
    // A qualified function, a local sub with comments, a builtin.
    p = Find(lines, "read_csv('", 0, 2);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Reads a CSV file"));
    p = Find(lines, "summarize($top", 0, 2);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "sub summarize($df, $n)"));
    p = Find(lines, "print \"rows", 0, 2);
    h = PerlLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "perldoc -f print"));
    // Nothing on a string.
    p = Find(lines, "'region'", 0, 2);
    CHECK(!PerlLspHover(*doc, p.first, p.second).found);
    // A package in a bare block subclassing a binding class (datamunge's optim examples), SUPER::.
    const auto sub = L("use Binding;\n{\n    package Mine;\n    use parent -norequire, 'Binding::DataFrame';\n"
                       "    sub new { my ($class) = @_; my $self = $class->SUPER::new(); return $self; }\n}\n"
                       "{\n    my $m = Mine->new();\n    print $m->nrows();\n}\n");
    const auto sdoc = PerlLspAnalyze(sub, kExample);
    bool mine = false;
    for (const auto &r : PerlLspOutline(*sdoc)) mine = mine || (r.name == "new" && r.qualified == "Mine::new");
    CHECK(mine);
    p = Find(sub, "SUPER::new", 0, 8);
    h = PerlLspHover(*sdoc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Copy a numeric vector"));
    p = Find(sub, "->nrows", 0, 3);
    h = PerlLspHover(*sdoc, p.first, p.second);
    CHECK(h.found && Has(h.text, "The number of rows."));
}

void TestCompletion() {
    PerlLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kExample));
    lines.push_back("$sales->");
    lines.push_back("$sales->so");
    lines.push_back("$sales->select(['a'])->column('x')->");
    lines.push_back("Binding::DataFrame::");
    lines.push_back("$sa");
    lines.push_back("$unknown->");
    lines.push_back("Binding::Data");
    lines.push_back("read_");
    lines.push_back("$sales");
    lines.push_back("  ->");
    const int n = static_cast<int>(lines.size());
    const auto doc = PerlLspAnalyze(lines, kExample);
    auto items = PerlLspCompletions(*doc, n - 10, 8);
    CHECK(HasLabel(items, "select"));
    CHECK(HasLabel(items, "sort_by"));
    CHECK(HasLabel(items, "nrows"));
    CHECK(HasLabel(items, "close"));  // inherited through @ISA
    CHECK(HasLabel(items, "new"));
    CHECK(!HasLabel(items, "mean"));
    for (const auto &it : items) {
        if (it.label == "select") {
            CHECK(Has(it.documentation, "Keeps the named columns"));
            CHECK(it.detail == "sub select($selected_columns)");
            CHECK(it.replace_start == 8 && it.replace_end == 8);
        }
    }
    items = PerlLspCompletions(*doc, n - 9, 10);
    CHECK(items.size() == 1 && items[0].label == "sort_by" && items[0].replace_start == 8);
    items = PerlLspCompletions(*doc, n - 8, static_cast<int>(lines[static_cast<size_t>(n - 8)].size()));
    CHECK(HasLabel(items, "mean") && !HasLabel(items, "select"));
    items = PerlLspCompletions(*doc, n - 7, 20);
    CHECK(HasLabel(items, "Binding::DataFrame::select"));
    items = PerlLspCompletions(*doc, n - 6, 3);
    CHECK(HasLabel(items, "$sales"));
    CHECK(items.empty() || items[0].replace_start == 0);
    CHECK(PerlLspCompletions(*doc, n - 5, 10).empty());
    items = PerlLspCompletions(*doc, n - 4, 13);
    CHECK(HasLabel(items, "Binding::DataFrame"));
    items = PerlLspCompletions(*doc, n - 3, 5);
    CHECK(HasLabel(items, "read_csv"));
    // `->` on a continuation line.
    items = PerlLspCompletions(*doc, n - 1, 4);
    CHECK(HasLabel(items, "select"));
    // In a method: $self-> and the package's subs.
    const auto inner = PerlLspAnalyze(L("package A;\nsub new { my $class = shift; return bless {}, $class }\n"
                                        "sub p { 1 }\nsub f {\n    my ($self) = @_;\n    $self->\n}\n"));
    items = PerlLspCompletions(*inner, 5, 11);
    CHECK(HasLabel(items, "p") && HasLabel(items, "f") && HasLabel(items, "new"));
}

void TestSignatureHelp() {
    PerlLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kExample));
    lines.push_back("$sales->sort_by('a', ");
    lines.push_back("my $f = Binding::read_csv(");
    lines.push_back("summarize($sales, ");
    lines.push_back("join(', ', ");
    const int n = static_cast<int>(lines.size());
    const auto doc = PerlLspAnalyze(lines, kExample);
    PerlLspSignatureHelp sh = PerlLspSignatureAt(*doc, n - 4, 21);
    CHECK(sh.found);
    CHECK(sh.label == "sort_by($column, $descending)");
    CHECK(sh.params.size() == 2 && sh.active_param == 1);
    CHECK(Has(sh.documentation, "Sorts the rows by one column."));
    sh = PerlLspSignatureAt(*doc, n - 3, 26);
    CHECK(sh.found && sh.label == "read_csv($path)");
    sh = PerlLspSignatureAt(*doc, n - 2, 18);
    CHECK(sh.found && sh.label == "summarize($df, $n)" && sh.active_param == 1);
    sh = PerlLspSignatureAt(*doc, n - 1, 11);
    CHECK(sh.found && sh.label == "join EXPR, LIST" && sh.active_param == 1);
}

void TestDefinitionReferencesRename() {
    PerlLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = PerlLspAnalyze(lines, kExample);
    const auto blines = L(ReadFile(kBinding));
    auto p = Find(lines, "->select", 0, 3);
    auto defs = PerlLspDefinition(*doc, p.first, p.second);
    CHECK(defs.size() == 1);
    CHECK(defs[0].path == std::filesystem::path(kBinding).lexically_normal().string());
    CHECK(defs[0].range.line == Find(blines, "sub select").first);
    p = Find(lines, "Binding::DataFrame->new", 0, 3);
    defs = PerlLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].range.line == Find(blines, "package Binding::DataFrame").first);
    p = Find(lines, "->mean", 0, 3);
    defs = PerlLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].range.line == Find(blines, "sub mean").first);
    p = Find(lines, "read_csv('", 0, 2);
    defs = PerlLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].range.line == Find(blines, "sub read_csv").first);
    // A local sub and a variable.
    p = Find(lines, "summarize($top", 0, 2);
    defs = PerlLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].path.empty() && defs[0].range.line == Find(lines, "sub summarize").first);
    p = Find(lines, "summarize($top", 0, 12);
    defs = PerlLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].range.line == Find(lines, "my $top").first);

    p = Find(lines, "$sales", 0, 1);
    const auto refs = PerlLspReferences(*doc, p.first, p.second);
    CHECK(refs.size() == 3);
    CHECK(refs[0].is_definition);
    std::string error;
    const auto edits = PerlLspRename(*doc, p.first, p.second, "$revenue", &error);
    CHECK(error.empty() && edits.size() == 3 && edits[0].new_text == "revenue");
    PerlLspRename(*doc, p.first, p.second, "9x", &error);
    CHECK(!error.empty());
    // $df is scoped to summarize().
    p = Find(lines, "$df->select", 0, 1);
    CHECK(PerlLspReferences(*doc, p.first, p.second).size() == 2);
    // A sub: its declaration and calls.
    p = Find(lines, "sub summarize", 0, 5);
    CHECK(PerlLspReferences(*doc, p.first, p.second).size() == 2);
}

void TestFormatting() {
    std::string error;
    const auto edits = PerlLspFormat(L("if ($a) {\nprint 1;   \n}\n"), 0, &error);
    CHECK(error.empty());
    CHECK(edits.size() == 1);
    CHECK(edits[0].range.line == 1 && edits[0].new_text == "    print 1;");
    const auto two = PerlLspFormat(L("if ($a) {\n  if ($b) {\nprint 1;\n  }\n}\n"), 0, &error);
    CHECK(two.size() == 1 && two[0].new_text == "    print 1;");
    const auto ranged = PerlLspFormat(L("if ($a) {\nprint 1;\nprint 2;\n}\n"), 4, &error, 2, 2);
    CHECK(ranged.size() == 1 && ranged[0].range.line == 2);
    CHECK(PerlLspFormat(L(ReadFile(kBinding)), 0, &error).empty() && error.empty());
    CHECK(PerlLspFormat(L(ReadFile(kExample)), 0, &error).empty() && error.empty());
    PerlLspFormat(L("sub f {\n  my $x = (1 + ;\n}\n"), 0, &error);
    CHECK(Has(error, "line 2"));
}

void TestLargeFile() {
    // A generated binding's shape: ~80k lines, a package per class, POD before every sub.
    std::string text = "package Big;\nuse strict;\n\n";
    for (int c = 0; c < 500; c++) {
        const std::string cls = "Big::C" + std::to_string(c);
        text += "package " + cls + ";\n\n=head1 " + cls + "\n\nClass " + std::to_string(c) + ".\n\n=cut\n\n";
        text += "our @ISA = ('Big::NativeObject');\n\n";
        for (int m = 0; m < 12; m++) {
            text += "=head2 m" + std::to_string(m) + "\n\n    my $result = $obj->m" + std::to_string(m) +
                    "($x);\n\nMethod " + std::to_string(m) + ".\n\nReturns " + cls + " or undef.\n\n=cut\n\n" +
                    "sub m" + std::to_string(m) + " {\n    return Big::Rosetta::call(" + std::to_string(c * 12 + m) +
                    ", [@_]);\n}\n\n";
        }
    }
    text += "1;\n";
    const auto lines = L(text);
    CHECK(lines.size() > 80000);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = PerlLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("perl_lsp_test: analysed %zu lines in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(PerlLspOutline(*doc).size() == 1 + 500 * 13);
    CHECK(ms < 3000);
    const auto t1 = std::chrono::steady_clock::now();
    PerlLspHover(*doc, static_cast<int>(lines.size()) - 4, 20);
    PerlLspCompletions(*doc, static_cast<int>(lines.size()) - 2, 0);
    const auto ms2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    CHECK(ms2 < 1000);
}

void TestRobustness() {
    // Nothing may crash on fragments, at every position.
    const std::vector<std::string> samples = {
        "", "$", "$a->", "sub", "sub {", "package", "package A::", "my ($a, $b) = @_;\n$a->b->c->(",
        "use parent", "use constant {", "print <<EOF;\nx\nEOF\n", "=head1 X\n\nC<", "my %h = (a => 1);\n$h{",
        "class Foo :isa(Bar) { method m($x) { } }", "s/(a)/$1/eg; tr/a-z//;", "__END__\n$x->",
        "@{$x}->[0]->", "$x->$y->", "Foo::->new->", "sub f :lvalue { }", "local $_ = shift;",
    };
    for (const std::string &s : samples) {
        const auto lines = L(s);
        const auto doc = PerlLspAnalyze(lines);
        PerlLspDiagnostics(*doc);
        PerlLspSymbols(*doc);
        PerlLspFolds(*doc);
        PerlLspOutline(*doc);
        for (int l = 0; l < static_cast<int>(lines.size()); l++) {
            for (int c = 0; c <= static_cast<int>(lines[static_cast<size_t>(l)].size()) + 1; c++) {
                PerlLspCompletions(*doc, l, c);
                PerlLspHover(*doc, l, c);
                PerlLspSignatureAt(*doc, l, c);
                PerlLspDefinition(*doc, l, c);
                PerlLspReferences(*doc, l, c);
                PerlLspPrepareRename(*doc, l, c);
            }
        }
        PerlLspDocFor(s, doc.get());
    }
    CHECK(true);
}

// MEP_PERL_PATH entries are indexed; build/ and hidden directories and Prolog .pl files are not.
void TestWorkspaceScan() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("mep_perl_lsp_test_" + std::to_string(::getpid()));
    fs::remove_all(root);
    fs::create_directories(root / "lib" / "My");
    fs::create_directories(root / "build" / "lib");
    fs::create_directories(root / ".hidden");
    fs::create_directories(root / "extra");
    std::ofstream(root / "lib" / "My" / "Mod.pm") << "package My::Mod;\nsub visible { 1 }\n1;\n";
    std::ofstream(root / "build" / "lib" / "Gen.pm") << "package Gen;\nsub built { 1 }\n1;\n";
    std::ofstream(root / ".hidden" / "H.pm") << "package H;\nsub hidden { 1 }\n1;\n";
    std::ofstream(root / "extra" / "Path.pm") << "package Path;\nsub from_path { 1 }\n1;\n";
    std::ofstream(root / "lib" / "rules.pl") << ":- use_module(library(lists)).\nrule(X) :- member(X, [1]).\n";
    setenv("MEP_PERL_PATH", (root / "extra").c_str(), 1);
    PerlLspSetWorkspace({(root / "lib").string(), root.string()});
    unsetenv("MEP_PERL_PATH");
    CHECK(!PerlLspDocFor("visible", nullptr).empty());
    CHECK(!PerlLspDocFor("from_path", nullptr).empty());
    CHECK(PerlLspDocFor("built", nullptr).empty());
    CHECK(PerlLspDocFor("hidden", nullptr).empty());
    CHECK(PerlLspDocFor("rule", nullptr).empty());
    // Re-indexing a saved file.
    std::ofstream(root / "lib" / "My" / "Mod.pm") << "package My::Mod;\nsub renamed { 1 }\n1;\n";
    PerlLspIndexFile((root / "lib" / "My" / "Mod.pm").string());
    CHECK(PerlLspDocFor("visible", nullptr).empty());
    CHECK(!PerlLspDocFor("renamed", nullptr).empty());
    fs::remove_all(root);
}

}  // namespace

int main() {
    TestDialect();
    TestDiagnostics();
    TestSymbolsAndFolds();
    TestPod();
    TestDocs();
    TestHoverAndTypes();
    TestCompletion();
    TestSignatureHelp();
    TestDefinitionReferencesRename();
    TestFormatting();
    TestLargeFile();
    TestRobustness();
    TestWorkspaceScan();
    std::printf("perl_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
