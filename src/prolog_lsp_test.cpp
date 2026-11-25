// Windowless test for prolog_lsp.cpp -- the analysis half of mep's own Prolog
// language server (`mep-prolog-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/prolog: a datamunge-shaped
// binding (binding/datamunge.pl: a module with PlDoc `%!` comments), a local
// library (lib/util.pl) and a program using both (example.pl). When
// datamunge's real generated binding is there (MEP_PROLOG_DATAMUNGE, default
// ~/projects/datamunge/src/datamungeprolog/prolog), it is indexed and timed
// too, and every example program of datamunge's examples/prolog must lint
// clean. SWI-Prolog's own syntax check is tested when swipl is on PATH.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "pl_dialect.h"
#include "prolog_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/prolog";
const std::string kExample = kFixtures + "/example.pl";
const std::string kBinding = kFixtures + "/binding/datamunge.pl";
const std::string kUtil = kFixtures + "/lib/util.pl";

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

const PrologLspCompletionItem *Item(const std::vector<PrologLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return &it;
    }
    return nullptr;
}

bool HasCode(const std::vector<PrologLspDiagnostic> &ds, const std::string &code) {
    for (const auto &d : ds) {
        if (d.code == code) return true;
    }
    return false;
}

void TestDialect() {
    CHECK(std::string(PlDialect(ReadFile(kExample))) == "prolog");
    CHECK(std::string(PlDialect(ReadFile(kBinding))) == "prolog");
    CHECK(std::string(PlDialect(ReadFile(kUtil))) == "prolog");
    CHECK(std::string(PlDialect("use strict;\nmy $x = 1;\nprint \"$x\\n\";\n")) == "perl");
}

void TestBinding() {
    const auto doc = PrologLspAnalyze(L(ReadFile(kBinding)), kBinding);
    const auto outline = PrologLspOutline(*doc);
    bool module = false, lm3 = false, lm4 = false, member = false;
    for (const auto &r : outline) {
        if (r.kind == "module" && r.name == "datamunge") module = true;
        if (r.name == "lm_new/3") {
            lm3 = true;
            CHECK(r.signature == "lm_new(+Data:data_frame, +Formula:string, -Result:lm) is det");
            CHECK(r.summary == "Fits a linear model.");
        }
        if (r.name == "lm_new/4") lm4 = true;
        if (r.name == "'$rosetta_member'/2") member = true;
    }
    CHECK(module && lm3 && lm4 && member);
    CHECK(PrologLspDiagnostics(*doc).empty());

    // --doc forms.
    const std::string add = PrologLspDocFor("data_frame_add_numeric_column", doc.get());
    CHECK(Has(add, "data_frame_add_numeric_column(+DataFrame, +Name:string, +Values:list(float)) is det"));
    CHECK(Has(add, "Adds a numeric column."));
    CHECK(Has(add, "**Arguments**"));
    CHECK(Has(add, "- `Name` — The column's name."));
    CHECK(Has(add, "**Throws**"));
    CHECK(Has(add, "*datamunge:data_frame_add_numeric_column/3*"));
    const std::string lm4doc = PrologLspDocFor("datamunge:lm_new/4", doc.get());
    CHECK(Has(lm4doc, "lm_new(+Data:data_frame, +Formula:string, +Weights:list(float), -Result:lm) is det"));
    CHECK(!Has(lm4doc, "---"));  // just the one arity
    // ks_test/4: its doc block is two clauses up, past a meta_predicate directive.
    const std::string ks = PrologLspDocFor("ks_test/4", doc.get());
    CHECK(Has(ks, "The Kolmogorov-Smirnov test."));
    CHECK(Has(PrologLspDocFor("datamunge", doc.get()), "Prolog interface to the C++ library datamunge"));
    // The built-ins.
    const std::string app = PrologLspDocFor("append/3", nullptr);
    CHECK(Has(app, "append(?List1, ?List2, ?List1AndList2)"));
    CHECK(Has(app, "library(lists)"));
    CHECK(Has(PrologLspDocFor("format", nullptr), "format(+Format, :Arguments)"));
    CHECK(Has(PrologLspDocFor("is/2", nullptr), "SWI-Prolog built-in"));
    CHECK(PrologLspDocFor("no_such_predicate_anywhere", nullptr).empty());
}

void TestExample() {
    PrologLspSetWorkspace({kFixtures});
    CHECK(PrologLspIndexSize() > 10);
    const std::vector<std::string> lines = L(ReadFile(kExample));
    const auto doc = PrologLspAnalyze(lines, kExample);
    for (const auto &d : PrologLspDiagnostics(*doc)) std::printf("%s\n", PrologLspFormatDiagnostic(kExample, d).c_str());
    CHECK(PrologLspDiagnostics(*doc).empty());

    // Hover: a binding predicate, a local one, a built-in, a library one, a variable, a module.
    auto p = Find(lines, "data_frame_new(Cars)", 0, 3);
    PrologLspHoverInfo h = PrologLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "data_frame_new(-Result:data_frame) is det"));
    CHECK(Has(h.text, "Calls the C++ constructor `datamunge::DataFrame::DataFrame`."));
    CHECK(h.range.col == Find(lines, "data_frame_new(Cars)").second);
    p = Find(lines, "report(rows", 0, 2);
    h = PrologLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "report(+Label, +Value) is det") && Has(h.text, "Prints Label and Value."));
    p = Find(lines, "format(\"~w");
    h = PrologLspHover(*doc, p.first, p.second + 2);
    CHECK(h.found && Has(h.text, "format(+Format, :Arguments)"));
    p = Find(lines, "sum_list(");
    h = PrologLspHover(*doc, p.first, p.second + 2);
    CHECK(h.found && Has(h.text, "sum_list(") && Has(h.text, "library(lists)"));
    p = Find(lines, "square(3");
    h = PrologLspHover(*doc, p.first, p.second + 1);
    CHECK(h.found && Has(h.text, "Y is X squared.") && Has(h.text, "util:square/2"));
    p = Find(lines, "T0 + X");
    h = PrologLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "2 occurrences"));
    // In a grammar body digit(D) is digit//1, the predicate digit/3.
    p = Find(lines, "digit(D), digits(T)", 0, 1);
    h = PrologLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "digit//1"));
    // maplist(double, ...) is a closure of double/2.
    p = Find(lines, "maplist(double", 0, 9);
    h = PrologLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "double(X, Y)"));
    p = Find(lines, "library(datamunge)", 0, 10);
    h = PrologLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Prolog interface to the C++ library datamunge"));

    // Completion.
    auto items = PrologLspCompletions(*doc, Find(lines, "    data_frame_nrows").first, 11);  // "    data_fr|"
    const PrologLspCompletionItem *it = Item(items, "data_frame_new/1");
    CHECK(it && it->insert_text == "data_frame_new" && it->detail == "data_frame_new(-Result:data_frame) is det");
    CHECK(Has(it->documentation, "Creates an empty data frame."));
    CHECK(it->replace_start == 4 && it->replace_end == 11);
    CHECK(Item(items, "data_frame_add_numeric_column/3") != nullptr);
    {
        const auto d2 = PrologLspAnalyze(L("t :- datamunge:lm\n"), kFixtures + "/scratch.pl");
        items = PrologLspCompletions(*d2, 0, 17);
        CHECK(Item(items, "lm_new/3") && Item(items, "lm_new/4") && Item(items, "lm_print_summary/1"));
        CHECK(!Item(items, "data_frame_new/1"));
        const auto d3 = PrologLspAnalyze(L("t(Alpha, Beta) :- foo(Al"), "");
        items = PrologLspCompletions(*d3, 0, 24);
        CHECK(Item(items, "Alpha") && !Item(items, "Beta"));
        const auto d4 = PrologLspAnalyze(L(":- use_module(library(li"), "");
        items = PrologLspCompletions(*d4, 0, 24);
        CHECK(Item(items, "lists") != nullptr);
        const auto d5 = PrologLspAnalyze(L("t :- writel"), "");
        items = PrologLspCompletions(*d5, 0, 11);
        CHECK(Item(items, "writeln/1") && Item(items, "writeln/2"));
        const auto d6 = PrologLspAnalyze(L("t :- lists:sum_l"), "");
        items = PrologLspCompletions(*d6, 0, 16);
        CHECK(Item(items, "sum_list/2") != nullptr);
    }

    // Signature help.
    p = Find(lines, "lm_new(Cars, ", 0, 13);
    PrologLspSignatureHelp sh = PrologLspSignatureAt(*doc, p.first, p.second);
    CHECK(sh.found && sh.signatures.size() == 2 && sh.active_param == 1 && sh.active_signature == 0);
    CHECK(sh.signatures[0].label == "lm_new(+Data:data_frame, +Formula:string, -Result:lm) is det");
    CHECK(sh.signatures[0].params.size() == 3);
    const auto &param = sh.signatures[0].params[1];
    CHECK(sh.signatures[0].label.substr(static_cast<size_t>(param.start), static_cast<size_t>(param.end - param.start)) ==
          "+Formula:string");
    CHECK(param.doc == "An R-style formula such as \"y ~ x\".");
    {
        const auto d2 = PrologLspAnalyze(L("t :- lm_new(A, B, C, "), kFixtures + "/scratch.pl");
        sh = PrologLspSignatureAt(*d2, 0, 21);
        CHECK(sh.found && sh.active_param == 3 && sh.active_signature == 1);
        const auto d3 = PrologLspAnalyze(L("t :- atom_length(\"a,b\", "), "");
        sh = PrologLspSignatureAt(*d3, 0, 25);
        CHECK(sh.found && sh.active_param == 1 && Has(sh.signatures[static_cast<size_t>(sh.active_signature)].label, "atom_length("));
    }

    // Definition: across files, through library(...) and a relative path; locals.
    p = Find(lines, "lm_print_summary(Model)", 0, 2);
    auto defs = PrologLspDefinition(*doc, p.first, p.second);
    CHECK(defs.size() == 1 && defs[0].path == kBinding);
    const auto blines = L(ReadFile(kBinding));
    CHECK(defs[0].range.line == Find(blines, "lm_print_summary(Lm) :-").first);
    p = Find(lines, "square(3", 0, 2);
    defs = PrologLspDefinition(*doc, p.first, p.second);
    CHECK(defs.size() == 1 && defs[0].path == kUtil);
    p = Find(lines, "total(Doubled", 0, 1);
    defs = PrologLspDefinition(*doc, p.first, p.second);
    CHECK(defs.size() == 1 && defs[0].path.empty() && defs[0].range.line == Find(lines, "total([], 0).").first);
    p = Find(lines, "lib/util", 0, 2);
    defs = PrologLspDefinition(*doc, p.first, p.second);
    CHECK(defs.size() == 1 && defs[0].path == kUtil);
    p = Find(lines, "Doubled, Sum");
    defs = PrologLspDefinition(*doc, p.first, p.second);
    CHECK(defs.size() == 1 && defs[0].range.line == Find(lines, "Doubled),").first);

    // References / highlight: every clause head and call; a closure; a name/arity indicator.
    p = Find(lines, "total(Doubled", 0, 1);
    auto refs = PrologLspReferences(*doc, p.first, p.second);
    CHECK(refs.size() == 4);  // two heads, the recursive call, main's call
    int heads = 0;
    for (const auto &r : refs) heads += r.is_definition ? 1 : 0;
    CHECK(heads == 2);
    p = Find(lines, "double(X, Y) :-", 0, 1);
    refs = PrologLspReferences(*doc, p.first, p.second);
    CHECK(refs.size() == 2);  // the head and maplist(double, ...)
    p = Find(lines, "seen/1", 0, 1);
    refs = PrologLspReferences(*doc, p.first, p.second);
    CHECK(refs.size() == 2);  // the dynamic declaration and assertz(seen(X))... as a goal argument
    p = Find(lines, "digits(T)", 0, 1);
    refs = PrologLspReferences(*doc, p.first, p.second);
    CHECK(refs.size() == 4);  // two heads, the recursive call, phrase(digits(Ds), ...)

    // Rename: a variable within its clause; a predicate document-wide.
    p = Find(lines, "T0 + X");
    std::string err;
    auto edits = PrologLspRename(*doc, p.first, p.second, "Partial", &err);
    CHECK(err.empty() && edits.size() == 2);
    for (const auto &e : edits) CHECK(e.new_text == "Partial" && e.range.line >= Find(lines, "total([X|Xs]").first);
    edits = PrologLspRename(*doc, p.first, p.second, "lower", &err);
    CHECK(!err.empty() && edits.empty());
    err.clear();
    p = Find(lines, "report(sum,", 0, 1);
    edits = PrologLspRename(*doc, p.first, p.second, "show", &err);
    CHECK(err.empty() && edits.size() == 6);  // the head and five calls
    edits = PrologLspRename(*doc, p.first, p.second, "Show it", &err);
    CHECK(err.empty() && edits.size() == 6 && edits[0].new_text == "'Show it'");
    p = Find(lines, "format(\"~w");
    CHECK(!PrologLspPrepareRename(*doc, p.first, p.second + 1).found);  // a built-in

    // Outline and folds.
    const auto syms = PrologLspSymbols(*doc);
    bool total = false, imports = false, total_clause = false;
    for (const auto &s : syms) {
        if (s.name == "total/2") {
            total = true;
            CHECK(s.range.line == Find(lines, "total([], 0).").first && s.range.end_line == Find(lines, "T is T0 + X.").first);
        }
        if (s.name == "clause 2" && s.parent >= 0 && syms[static_cast<size_t>(s.parent)].name == "total/2") total_clause = true;
        if (s.name == "use_module(library(datamunge))") imports = true;
        if (s.name == "digits//1") CHECK(s.kind == PrologLspSymbolKind::Method);
    }
    CHECK(total && imports && total_clause);
    const auto folds = PrologLspFolds(*doc);
    bool import_fold = false, main_fold = false;
    for (const auto &f : folds) {
        if (f.kind == "imports" && f.start_line == Find(lines, ":- use_module(library(datamunge))").first) import_fold = true;
        if (f.start_line == Find(lines, "main :-").first) main_fold = true;
    }
    CHECK(import_fold && main_fold);
}

void TestDiagnostics() {
    const auto doc = PrologLspAnalyze(L("foo(X, Y) :- bar(X).\n"
                                        "bar(_A) :- baz(_A, _A).\n"
                                        "baz(_, _).\n"
                                        "qux(1).\n"
                                        "bar(2).\n"
                                        "broken :- a b.\n"
                                        "fine(X) :- X = 0'a.\n"),
                                      "");
    const auto ds = PrologLspDiagnostics(*doc);
    CHECK(HasCode(ds, "singleton") && HasCode(ds, "multiton") && HasCode(ds, "discontiguous") &&
          HasCode(ds, "syntax-error"));
    for (const auto &d : ds) {
        if (d.code == "singleton") CHECK(d.range.line == 0 && d.range.col == 7 && Has(d.message, "`Y`"));
        if (d.code == "discontiguous") CHECK(d.range.line == 4 && Has(d.message, "bar/1"));
        if (d.code == "syntax-error") CHECK(d.range.line == 5);
    }
    // discontiguous/1 silences it.
    const auto ok = PrologLspAnalyze(L(":- discontiguous a/1.\na(1).\nb(1).\na(2).\n"), "");
    CHECK(PrologLspDiagnostics(*ok).empty());
}

void TestSwipl() {
    const char *path = std::getenv("PATH");
    bool have = false;
    if (path) {
        std::stringstream ss(path);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (!dir.empty() && access((dir + "/swipl").c_str(), X_OK) == 0) have = true;
        }
    }
    if (!have) {
        std::printf("prolog_lsp_test: no swipl on PATH, its syntax check is not tested\n");
        return;
    }
    // A user operator, clpfd's (a library of SWI-Prolog's own), a real error after them; and a
    // directive that would end swipl if the checker ran it.
    const std::vector<std::string> lines = L(":- halt(7).\n"
                                             ":- op(700, xfx, ===>).\n"
                                             "rule :- a ===> b.\n"
                                             ":- use_module(library(clpfd)).\n"
                                             "c(X) :- X #= 1 + 2.\n"
                                             "broken :- foo bar.\n"
                                             "name('caf\xc3\xa9', X) :- X = \"\xe2\x88\x9e\" y.\n");
    bool ran = false;
    const auto ds = PrologLspSwiplLint(lines, "", &ran);
    CHECK(ran);
    CHECK(ds.size() == 2);
    CHECK(ds[0].range.line == 5 && ds[0].range.col == 14 && ds[0].code == "swipl" && Has(ds[0].message, "perator"));
    CHECK(ds[1].range.line == 6 && ds[1].range.col == static_cast<int>(lines[6].find(" y.")) + 1);
    // The document's diagnostics: swipl's replace tree-sitter's (which flags `===>`).
    const auto doc = PrologLspAnalyze(lines, "");
    CHECK(HasCode(PrologLspDiagnostics(*doc), "syntax-error"));
    const auto all = PrologLspAllDiagnostics(*doc);
    CHECK(!HasCode(all, "syntax-error") && HasCode(all, "swipl"));
    setenv("MEP_PROLOG_LINT", "0", 1);
    PrologLspSwiplLint(lines, "", &ran);
    CHECK(!ran);
    unsetenv("MEP_PROLOG_LINT");
}

// A generated binding the size of datamunge's (~45k lines): analysis stays fast.
void TestLarge() {
    std::string text = ":- module(big, [";
    for (int i = 0; i < 4000; i++) text += (i ? ", " : "") + std::string("p") + std::to_string(i) + "/2";
    text += "]).\n\n";
    for (int i = 0; i < 4000; i++) {
        const std::string n = "p" + std::to_string(i);
        text += "%!  " + n + "(+In:list(float), -Out:float) is det.\n%\n%   Predicate number " + std::to_string(i) +
                ".\n%\n%   Calls the C++ function `big::" + n + "`.\n" + n + "(In, Out) :-\n    '$call'(" +
                std::to_string(i) + ", [In], Out).\n\n";
    }
    const auto lines = L(text);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = PrologLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("prolog_lsp_test: analysed a generated %zu-line module in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(ms < 3000);
    CHECK(PrologLspOutline(*doc).size() == 4001);
    CHECK(Has(PrologLspDocFor("p3999/2", doc.get()), "Predicate number 3999."));
}

// datamunge's real generated binding and examples, when present.
void TestDatamunge() {
    const char *env = std::getenv("MEP_PROLOG_DATAMUNGE");
    const char *home = std::getenv("HOME");
    const std::string dir = env ? env : std::string(home ? home : "") + "/projects/datamunge/src/datamungeprolog/prolog";
    const std::string binding = dir + "/datamunge.pl";
    if (!std::filesystem::exists(binding)) {
        std::printf("prolog_lsp_test: no datamunge binding at %s, skipped\n", binding.c_str());
        return;
    }
    auto t0 = std::chrono::steady_clock::now();
    PrologLspSetWorkspace({dir});
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("prolog_lsp_test: indexed datamunge's binding (%zu predicates) in %lld ms\n", PrologLspIndexSize(),
                static_cast<long long>(ms));
    CHECK(PrologLspIndexSize() > 4000);
    const std::string eval = PrologLspDocFor("polynomial_evaluate", nullptr);
    std::printf("--- datamunge --doc polynomial_evaluate ---\n%s\n", eval.c_str());
    CHECK(Has(eval, "polynomial_evaluate(+Polynomial, +X:float, -Result:float) is det"));
    CHECK(Has(eval, "Evaluates the polynomial at x via Horner's method."));
    CHECK(Has(eval, "Calls the C++ method `datamunge::algebra::Polynomial::evaluate`."));
    const auto blines = L(ReadFile(binding));
    t0 = std::chrono::steady_clock::now();
    const auto bdoc = PrologLspAnalyze(blines, binding);
    ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("prolog_lsp_test: analysed datamunge.pl (%zu lines) in %lld ms\n", blines.size(), static_cast<long long>(ms));
    const auto bd = PrologLspDiagnostics(*bdoc);
    for (const auto &d : bd) std::printf("%s\n", PrologLspFormatDiagnostic(binding, d).c_str());
    CHECK(bd.empty());

    // The examples: clean, and hover on a datamunge call shows its documentation.
    const std::string examples = dir + "/../../../examples/prolog";
    int files = 0;
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator(examples, ec)) {
        if (e.path().extension() != ".pl") continue;
        const auto lines = L(ReadFile(e.path().string()));
        const auto doc = PrologLspAnalyze(lines, e.path().string());
        const auto ds = PrologLspDiagnostics(*doc);
        for (const auto &d : ds) std::printf("%s\n", PrologLspFormatDiagnostic(e.path().string(), d).c_str());
        CHECK(ds.empty());
        files++;
        for (size_t l = 0; l < lines.size(); l++) {
            const size_t at = lines[l].find("data_frame_new(");
            if (at == std::string::npos) continue;
            const PrologLspHoverInfo h = PrologLspHover(*doc, static_cast<int>(l), static_cast<int>(at) + 3);
            CHECK(h.found && Has(h.text, "data_frame_new("));
            break;
        }
    }
    std::printf("prolog_lsp_test: %d datamunge examples lint clean\n", files);
    CHECK(files > 20);
}

}  // namespace

int main() {
    TestDialect();
    TestBinding();
    TestExample();
    TestDiagnostics();
    TestSwipl();
    TestLarge();
    TestDatamunge();
    std::printf("prolog_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
