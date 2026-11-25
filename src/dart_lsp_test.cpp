// Windowless test for dart_lsp.cpp -- the analysis half of mep's own Dart
// language server (`mep-dart-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/dart: a datamunge-shaped
// package `mini` (pubspec.yaml, lib/mini.dart with a `part`) and a script
// using it through `package:mini/mini.dart` (example.dart). The checks that
// need the Dart SDK (dart:core members, dart analyze, dart format) run only
// when a dart executable is on PATH; the real datamunge binding is indexed
// when it is found (MEP_DART_DATAMUNGE names its package directory).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "dart_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/dart";
const std::string kExample = kFixtures + "/example.dart";
const std::string kLibrary = kFixtures + "/lib/mini.dart";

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

bool HasLabel(const std::vector<DartLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

std::string Labels(const std::vector<DartLspCompletionItem> &items) {
    std::string s;
    for (const auto &it : items) s += it.label + " ";
    return s;
}

// Completion at the end of `text` appended to the example's main().
std::vector<DartLspCompletionItem> CompleteAfter(const std::string &text) {
    std::string src = ReadFile(kExample);
    const size_t end = src.rfind('}');
    src.insert(end, "  " + text + "\n");
    const auto lines = L(src);
    const auto doc = DartLspAnalyze(lines, kExample);
    const int line = static_cast<int>(lines.size()) - 3;  // the inserted line, before `}` and the final newline
    return DartLspCompletions(*doc, line, static_cast<int>(lines[static_cast<size_t>(line)].size()));
}

bool HaveDart() { return DartLspCanFormat(); }

void TestDiagnostics() {
    for (const std::string &f : {kExample, kLibrary, kFixtures + "/lib/src/native.dart"}) {
        const auto doc = DartLspAnalyze(L(ReadFile(f)), f);
        const auto diags = DartLspDiagnostics(*doc);
        for (const auto &d : diags) std::fprintf(stderr, "%s\n", DartLspFormatDiagnostic(f, d).c_str());
        CHECK(diags.empty());
    }
    const auto bad = DartLspAnalyze(L("void main() {\n  final x = ;\n  print(x\n}\n"), "");
    const auto diags = DartLspDiagnostics(*bad);
    CHECK(!diags.empty());
    CHECK(diags[0].severity == DartLspSeverity::Error);
    CHECK(diags[0].range.line >= 1);
    CHECK(Has(DartLspFormatDiagnostic("x.dart", diags[0]), "x.dart:"));
    CHECK(DartLspDiagnosticFails(diags[0]));
    // Constructs the vendored grammar was patched for.
    CHECK(DartLspDiagnostics(*DartLspAnalyze(L("library;\nvoid f() {\n  outer:\n  for (;;) { break outer; }\n}\n"))).empty());
    CHECK(DartLspDiagnostics(*DartLspAnalyze(L("bool f(Object o) => switch (o) { Function() => true, _ => false };\n")))
              .empty());
    // Strings with interpolation and nested quotes, raw and triple-quoted strings.
    CHECK(DartLspDiagnostics(*DartLspAnalyze(L("final a = 'x${\"y\"}z $a';\nfinal b = r'\\d';\nfinal c = '''\n'\n''';\n")))
              .empty());
}

void TestAnalyzer() {
    if (!HaveDart()) {
        std::printf("dart_lsp_test: no dart on PATH, dart analyze checks skipped\n");
        return;
    }
    char tmpl[] = "/tmp/mep-dart-lsp-test-XXXXXX";
    if (!mkdtemp(tmpl)) return;
    const std::string dir = tmpl;
    const std::string bad = dir + "/bad.dart";
    {
        std::ofstream o(bad);
        o << "void main() {\n  undefinedFn();\n  var unused = 1;\n}\n";
    }
    bool ran = false;
    const auto t0 = std::chrono::steady_clock::now();
    const auto diags = DartLspAnalyzerLint(bad, &ran);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("dart_lsp_test: dart analyze on one file in %lld ms\n", static_cast<long long>(ms));
    CHECK(ran);
    bool undefined = false, unused = false;
    for (const auto &d : diags) {
        if (d.code == "undefined_function" && d.severity == DartLspSeverity::Error && d.range.line == 1 &&
            d.range.col == 2 && d.range.end_col == 13) {
            undefined = true;
        }
        if (d.code == "unused_local_variable" && d.unnecessary && d.range.line == 2) unused = true;
    }
    CHECK(undefined && unused);
    ::setenv("MEP_DART_LINT", "0", 1);
    bool ran_off = true;
    CHECK(DartLspAnalyzerLint(bad, &ran_off).empty() && !ran_off);
    ::unsetenv("MEP_DART_LINT");
    std::filesystem::remove_all(dir);
}

void TestSymbolsAndFolds() {
    const auto lines = L(ReadFile(kLibrary));
    const auto doc = DartLspAnalyze(lines, kLibrary);
    const auto syms = DartLspSymbols(*doc);
    auto find = [&](const std::string &name) -> const DartLspSymbol * {
        for (const auto &s : syms) {
            if (s.name == name) return &s;
        }
        return nullptr;
    };
    const DartLspSymbol *df = find("DataFrame");
    CHECK(df && df->kind == DartLspSymbolKind::Class && df->parent < 0);
    const DartLspSymbol *sel = find("select");
    CHECK(sel && sel->kind == DartLspSymbolKind::Method && sel->parent >= 0 && syms[static_cast<size_t>(sel->parent)].name == "DataFrame");
    CHECK(find("DataFrame._wrap") && find("DataFrame._wrap")->kind == DartLspSymbolKind::Constructor);
    CHECK(find("readCsv") && find("names") && find("names")->kind == DartLspSymbolKind::Property);
    CHECK(find("Summary") && find("Summary")->kind == DartLspSymbolKind::Interface);
    CHECK(find("Color") && find("red") && find("red")->kind == DartLspSymbolKind::EnumMember);
    CHECK(find("Order") && find("Order")->kind == DartLspSymbolKind::Struct && find("lex"));
    CHECK(find("add") && find("add")->kind == DartLspSymbolKind::Function);
    CHECK(find("version") && find("Callback") && find("DataFrameExtras") && find("describe"));
    // The outline (`--outline`).
    bool select_row = false;
    for (const auto &r : DartLspOutline(*doc)) {
        if (r.qualified == "DataFrame.select") {
            select_row = r.kind == "method" && r.depth == 1 && r.summary == "Keeps only the named columns." &&
                         r.signature == "DataFrame? select(List<String> selectedColumns)";
        }
    }
    CHECK(select_row);
    // Folds: class bodies, the doc comment runs.
    const auto folds = DartLspFolds(*doc);
    const int class_line = Find(lines, "class DataFrame extends").first;
    bool class_fold = false, comment_fold = false;
    for (const auto &f : folds) {
        if (f.start_line == class_line && f.end_line > class_line + 10) class_fold = true;
        if (f.kind == "comment" && f.end_line > f.start_line) comment_fold = true;
    }
    CHECK(class_fold && comment_fold);
}

void TestDocs() {
    DartLspSetWorkspace({kFixtures});
    CHECK(DartLspIndexSize() > 20);
    const std::string sel = DartLspDocFor("DataFrame.select", nullptr);
    CHECK(Has(sel, "```dart\nDataFrame? select(List<String> selectedColumns)\n```"));
    CHECK(Has(sel, "*method of `DataFrame`*"));
    CHECK(Has(sel, "Calls the C++ method `mini::DataFrame::select`."));
    const std::string cls = DartLspDocFor("DataFrame", nullptr);
    CHECK(Has(cls, "class DataFrame extends NativeObject"));
    CHECK(Has(cls, "see `DataFrame.select`"));  // [DataFrame.select] reads as code
    CHECK(Has(cls, "**Members**") && Has(cls, "- `int nrows()` — The number of rows."));
    const std::string add = DartLspDocFor("add", nullptr);
    CHECK(Has(add, "int add(int a, int b)") && Has(add, "```dart\nadd(1, 2); // 3\n```"));
    CHECK(Has(DartLspDocFor("Order.lex", nullptr), "The lexicographic order."));
    CHECK(Has(DartLspDocFor("Color.red", nullptr), "Red."));
    CHECK(Has(DartLspDocFor("close", nullptr), "Releases the native object."));  // from the part file
    CHECK(DartLspDocFor("NoSuchThing", nullptr).empty());
    // `df.select` through the document's local `df`.
    const auto doc = DartLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(Has(DartLspDocFor("df.select", doc.get()), "Keeps only the named columns."));
    CHECK(Has(DartLspDocFor("select(", doc.get()), "Keeps only the named columns."));
}

void TestCompletion() {
    DartLspSetWorkspace({kFixtures});
    auto items = CompleteAfter("df.");
    CHECK(HasLabel(items, "select") && HasLabel(items, "nrows") && HasLabel(items, "names"));
    CHECK(HasLabel(items, "close"));     // the superclass's (from the part file)
    CHECK(HasLabel(items, "describe"));  // the extension's
    CHECK(HasLabel(items, "toString"));
    CHECK(!HasLabel(items, "readCsv"));  // static
    CHECK(!HasLabel(items, "add"));
    items = CompleteAfter("df.se");
    CHECK(HasLabel(items, "select") && !HasLabel(items, "nrows"));
    for (const auto &it : items) {
        if (it.label == "select") CHECK(it.kind == DartLspKind::Method && Has(it.documentation, "Keeps only"));
    }
    items = CompleteAfter("DataFrame.");
    CHECK(HasLabel(items, "readCsv") && !HasLabel(items, "nrows") && !HasLabel(items, "select"));
    items = CompleteAfter("picked.");  // through `!`
    CHECK(HasLabel(items, "select"));
    items = CompleteAfter("df.select(['x'])!.sel");  // a call's declared type
    CHECK(HasLabel(items, "select"));
    items = CompleteAfter("csv?.");  // a static method's return type, `?.`
    CHECK(HasLabel(items, "nrows"));
    items = CompleteAfter("Color.");
    CHECK(HasLabel(items, "red") && HasLabel(items, "blue") && !HasLabel(items, "hex"));
    items = CompleteAfter("Color.red.");
    CHECK(HasLabel(items, "hex"));
    items = CompleteAfter("Order.");
    CHECK(HasLabel(items, "lex") && HasLabel(items, "grlex"));
    items = CompleteAfter("final col = Column._wrap(null as dynamic); col.");
    CHECK(HasLabel(items, "mean") && HasLabel(items, "length"));  // the mixin's, its own
    items = CompleteAfter("df..");  // a cascade
    CHECK(HasLabel(items, "addNumericColumn"));
    // Bare names: locals, top-level declarations of imported libraries, keywords.
    items = CompleteAfter("to");
    CHECK(HasLabel(items, "total") && !HasLabel(items, "df"));
    items = CompleteAfter("ad");
    CHECK(HasLabel(items, "add"));
    items = CompleteAfter("tw");
    CHECK(HasLabel(items, "twice"));
    items = CompleteAfter("ver");
    CHECK(HasLabel(items, "version"));
    items = CompleteAfter("ret");
    CHECK(HasLabel(items, "return"));
    items = CompleteAfter("Str");
    CHECK(HasLabel(items, "String"));
    // A loop variable is in scope only inside the loop; inside it, `name` is a String.
    if (HaveDart()) {
        std::string src = ReadFile(kExample);
        const auto lines = L(src);
        const auto doc = DartLspAnalyze(lines, kExample);
        const auto pos = Find(lines, "name.length", 0, 5);
        items = DartLspCompletions(*doc, pos.first, pos.second);
        CHECK(HasLabel(items, "length") && HasLabel(items, "substring") && HasLabel(items, "toUpperCase"));
        items = CompleteAfter("'abc'.");
        CHECK(HasLabel(items, "padLeft"));
        items = CompleteAfter("[1, 2].");
        CHECK(HasLabel(items, "add") && HasLabel(items, "where"));
    }
    // Nothing inside strings and comments.
    items = CompleteAfter("// df.");
    CHECK(items.empty());
    items = CompleteAfter("print('df.");
    CHECK(items.empty());
    // A replace range covering the typed prefix.
    items = CompleteAfter("df.no");
    CHECK(!items.empty() && items[0].replace_end - items[0].replace_start == 2);
    (void)Labels;
}

void TestHover() {
    DartLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = DartLspAnalyze(lines, kExample);
    auto pos = Find(lines, "df.select", 0, 4);
    auto h = DartLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "DataFrame? select(List<String> selectedColumns)") && Has(h.text, "Keeps only the named columns."));
    CHECK(h.range.line == pos.first && h.range.end_col - h.range.col == 6);
    pos = Find(lines, "DataFrame([", 0, 2);
    h = DartLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "class DataFrame extends NativeObject") && Has(h.text, "Copy a numeric vector"));
    pos = Find(lines, "picked.nrows", 0, 1);
    h = DartLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "(local) DataFrame picked"));
    pos = Find(lines, "add(1", 0, 1);
    h = DartLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "Adds two numbers."));
    pos = Find(lines, "Color.red", 0, 7);
    h = DartLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "*value of `Color`*"));
    pos = Find(lines, "readCsv", 0, 2);
    h = DartLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "static DataFrame? readCsv(String path, {String sep = ',', bool header = true})"));
    pos = Find(lines, "twice('a')", 0, 1);
    h = DartLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "String twice(String s)"));
    // A parameter inside its function.
    const auto lib = L(ReadFile(kLibrary));
    const auto ldoc = DartLspAnalyze(lib, kLibrary);
    pos = Find(lib, "math.sqrt(x)", 0, 10);
    h = DartLspHover(*ldoc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "(parameter) double x"));
    // Nothing on a keyword or punctuation.
    pos = Find(lines, "void main", 0, 1);
    CHECK(!DartLspHover(*doc, pos.first, pos.second).found);
}

void TestSignatureHelp() {
    DartLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = DartLspAnalyze(lines, kExample);
    auto pos = Find(lines, "add(1, 2)", 0, 7);
    auto sh = DartLspSignatureAt(*doc, pos.first, pos.second);
    CHECK(sh.found && sh.label == "add(int a, int b) → int" && sh.active_param == 1);
    CHECK(sh.params.size() == 2 && sh.params[0] == "int a" && Has(sh.documentation, "Adds two numbers."));
    pos = Find(lines, "sep: ';'", 0, 5);
    sh = DartLspSignatureAt(*doc, pos.first, pos.second);
    CHECK(sh.found && Has(sh.label, "readCsv(String path, {String sep = ',', bool header = true})"));
    CHECK(sh.active_param == 1);  // the named `sep`
    pos = Find(lines, "df.select(['x'])", 0, 10);
    sh = DartLspSignatureAt(*doc, pos.first, pos.second);
    CHECK(sh.found && sh.active_param == 0 && Has(sh.label, "select(List<String> selectedColumns)"));
    pos = Find(lines, "DataFrame([1.0", 0, 10);
    sh = DartLspSignatureAt(*doc, pos.first, pos.second);
    CHECK(sh.found && Has(sh.label, "DataFrame([List<double>? values, List<String>? names])"));
}

void TestDefinitionReferencesRename() {
    DartLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = DartLspAnalyze(lines, kExample);
    // Across files: the package's library.
    auto pos = Find(lines, "df.select", 0, 4);
    auto defs = DartLspDefinition(*doc, pos.first, pos.second);
    CHECK(!defs.empty() && Has(defs[0].path, "lib/mini.dart"));
    const auto lib = L(ReadFile(kLibrary));
    CHECK(defs[0].range.line == Find(lib, "DataFrame? select(").first);
    pos = Find(lines, "df.describe", 0, 4);
    defs = DartLspDefinition(*doc, pos.first, pos.second);
    CHECK(!defs.empty() && defs[0].range.line == Find(lib, "String describe()").first);
    // The part file.
    const auto ldoc = DartLspAnalyze(lib, kLibrary);
    pos = Find(lib, "extends NativeObject", 0, 9);
    defs = DartLspDefinition(*ldoc, pos.first, pos.second);
    CHECK(!defs.empty() && Has(defs[0].path, "lib/src/native.dart"));
    // A local.
    pos = Find(lines, "total += ", 0, 1);
    defs = DartLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && defs[0].path.empty() && defs[0].range.line == Find(lines, "var total").first);
    // A function in the document.
    pos = Find(lines, "twice('a')", 0, 1);
    defs = DartLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && defs[0].path.empty() && defs[0].range.line == Find(lines, "String twice").first);
    // References and rename of a local.
    pos = Find(lines, "var total", 0, 5);
    const auto refs = DartLspReferences(*doc, pos.first, pos.second);
    CHECK(refs.size() == 3);
    int defs_n = 0;
    for (const auto &r : refs) defs_n += r.is_definition ? 1 : 0;
    CHECK(defs_n == 1);
    std::string error;
    auto edits = DartLspRename(*doc, pos.first, pos.second, "sum", &error);
    CHECK(error.empty() && edits.size() == 3 && edits[0].new_text == "sum");
    edits = DartLspRename(*doc, pos.first, pos.second, "class", &error);
    CHECK(!error.empty() && edits.empty());
    error.clear();
    const auto prep = DartLspPrepareRename(*doc, pos.first, pos.second);
    CHECK(prep.found && prep.placeholder == "total");
    // A parameter with the same name as an outer local stays apart.
    const auto shadow = L("void f(int x) {\n  print(x);\n}\nvoid g() {\n  final x = 1;\n  print(x);\n}\n");
    const auto sdoc = DartLspAnalyze(shadow);
    const auto srefs = DartLspReferences(*sdoc, 4, 8);
    CHECK(srefs.size() == 2 && srefs[0].range.line == 4 && srefs[1].range.line == 5);
    // Interpolated names are references.
    pos = Find(lines, "String twice(String s)", 0, 20);
    const auto irefs = DartLspReferences(*doc, pos.first, pos.second);
    CHECK(irefs.size() == 3);
}

void TestFormatting() {
    if (!HaveDart()) {
        std::printf("dart_lsp_test: no dart on PATH, dart format checks skipped\n");
        return;
    }
    std::string error;
    auto edits = DartLspFormat(L("void main(){\nprint( 1 );\n}\n"), &error);
    CHECK(error.empty());
    CHECK(edits.size() == 2);
    CHECK(edits[0].new_text == "void main() {" && edits[1].new_text == "  print(1);");
    edits = DartLspFormat(L(ReadFile(kExample)), &error, kExample);
    CHECK(error.empty());
    edits = DartLspFormat(L("void main() {\n  print(1);\n}\n"), &error);
    CHECK(error.empty() && edits.empty());
    edits = DartLspFormat(L("void main( {\n"), &error);
    CHECK(!error.empty() && Has(error, "dart format: line ") && edits.empty());
    error.clear();
    CHECK(DartLspFormatText("int x=1;\n", &error) == "int x = 1;\n" && error.empty());
}

void TestLargeFile() {
    std::string src = "/// Generated.\nlibrary;\n\n";
    for (int i = 0; i < 2000; i++) {
        const std::string n = std::to_string(i);
        src += "/// Class " + n + ".\nclass C" + n + " {\n  /// Method.\n  int m" + n + "(int a, [String? b]) => a;\n"
               "  /// Getter.\n  String get g" + n + " => '';\n}\n\n";
    }
    const auto lines = L(src);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = DartLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("dart_lsp_test: analysed a %zu-line file in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(DartLspSymbols(*doc).size() == 6000);
    CHECK(ms < 3000);
}

void TestRealDatamunge() {
    const char *env = std::getenv("MEP_DART_DATAMUNGE");
    const char *home = std::getenv("HOME");
    const std::string dir = env ? env : std::string(home ? home : "") + "/projects/datamunge/src/datamungedart/datamunge";
    const std::string binding = dir + "/lib/datamunge.dart";
    if (!std::filesystem::exists(binding)) {
        std::printf("dart_lsp_test: no datamunge binding at %s, skipped\n", binding.c_str());
        return;
    }
    ::setenv("MEP_DART_PATH", (dir + "/lib").c_str(), 1);
    auto t0 = std::chrono::steady_clock::now();
    DartLspSetWorkspace({});
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("dart_lsp_test: indexed datamunge's binding (%zu declarations) in %lld ms\n", DartLspIndexSize(),
                static_cast<long long>(ms));
    CHECK(DartLspIndexSize() > 4000);
    CHECK(ms < 3000);
    const std::string sel = DartLspDocFor("DataFrame.select", nullptr);
    std::printf("--- datamunge --doc DataFrame.select ---\n%s\n", sel.c_str());
    CHECK(Has(sel, "DataFrame? select(List<String> selectedColumns)"));
    CHECK(Has(sel, "Calls the C++ method `datamunge::DataFrame::select`."));
    CHECK(Has(DartLspDocFor("MonomialOrder", nullptr), "grevlex"));
    CHECK(Has(DartLspDocFor("DataFrame", nullptr), "SWIG-friendly facade for the C++ dataframe API"));
    // The binding itself as an open document.
    const auto blines = L(ReadFile(binding));
    t0 = std::chrono::steady_clock::now();
    const auto bdoc = DartLspAnalyze(blines, binding);
    ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("dart_lsp_test: analysed datamunge's datamunge.dart (%zu lines) in %lld ms\n", blines.size(),
                static_cast<long long>(ms));
    CHECK(DartLspDiagnostics(*bdoc).empty());
    const auto rosetta = dir + "/lib/src/rosetta.dart";
    CHECK(DartLspDiagnostics(*DartLspAnalyze(L(ReadFile(rosetta)), rosetta)).empty());
    // The examples: clean, and hover on a datamunge call shows its documentation. They import
    // package:datamunge, resolved through their .dart_tool/package_config.json.
    ::unsetenv("MEP_DART_PATH");
    DartLspSetWorkspace({});
    const std::filesystem::path examples =
        std::filesystem::path(dir).parent_path().parent_path().parent_path() / "examples" / "dart";
    int files = 0;
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator(examples, ec)) {
        if (e.path().extension() != ".dart") continue;
        const auto lines = L(ReadFile(e.path().string()));
        const auto doc = DartLspAnalyze(lines, e.path().string());
        const auto diags = DartLspDiagnostics(*doc);
        for (const auto &d : diags) std::fprintf(stderr, "%s\n", DartLspFormatDiagnostic(e.path().string(), d).c_str());
        CHECK(diags.empty());
        files++;
        if (e.path().filename() == "dataframe_ex.dart") {
            t0 = std::chrono::steady_clock::now();
            const auto pos = Find(lines, "cleaned.select(", 0, 9);
            const auto h = DartLspHover(*doc, pos.first, pos.second);
            ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            std::printf("dart_lsp_test: hover on cleaned.select in dataframe_ex.dart in %lld ms\n", static_cast<long long>(ms));
            CHECK(h.found && Has(h.text, "DataFrame? select(List<String> selectedColumns)"));
            const auto sh = DartLspSignatureAt(*doc, pos.first, pos.second + 6);
            CHECK(sh.found && Has(sh.label, "select(List<String> selectedColumns)"));
            const auto items = DartLspCompletions(*doc, pos.first, pos.second + 1);  // after `cleaned.se`
            CHECK(HasLabel(items, "select") && HasLabel(items, "selectEncoded") && !HasLabel(items, "sortBy"));
            const auto defs = DartLspDefinition(*doc, pos.first, pos.second);
            CHECK(!defs.empty() && Has(defs[0].path, "datamunge.dart"));
            CHECK(Has(DartLspDocFor("cleaned.select", doc.get()), "datamunge::DataFrame::select"));
        }
    }
    std::printf("dart_lsp_test: %d datamunge examples parse clean\n", files);
    CHECK(files > 20);
}

void TestRobustness() {
    const std::vector<std::string> samples = {
        "", "class", "class A", "class A {", "class A extends", "enum", "enum E {", "enum E { a, b; void f() {} }",
        "extension", "extension on", "extension type", "extension type X(", "typedef", "typedef F = ", "mixin M on",
        "import", "import 'a.dart' as", "part of", "void f(", "void f({required int", "void f([int a = 1",
        "int get", "set x(", "operator", "operator ==(", "factory", "x.", "x?.", "x..", "x!.", "'abc", "'${",
        "'${x.", "\"\"\"", "r'", "/*", "/* /* */", "///", "@", "@Deprecated(", "final (a, b) = r;", "for (final x in",
        "switch (x) { case A(:final b) => b }", "a ? b : c", "<int>[1].", "f<T>(", "() =>", "(x) {", "await x.",
        "late final int x;", "static const a = A(0);", "Function()", "x = y ?? z;", "#!/usr/bin/env dart\nmain() {}",
        "class A { A.named(this.x) : y = 1, super(); }", "var s = '$a ${b.c} ${{1: 2}[1]}';",
    };
    DartLspSetWorkspace({kFixtures});
    for (const std::string &s : samples) {
        const auto lines = L(s);
        const auto doc = DartLspAnalyze(lines);
        DartLspDiagnostics(*doc);
        DartLspSymbols(*doc);
        DartLspFolds(*doc);
        DartLspOutline(*doc);
        for (size_t l = 0; l < lines.size(); l++) {
            for (int c = 0; c <= static_cast<int>(lines[l].size()) + 1; c++) {
                DartLspCompletions(*doc, static_cast<int>(l), c);
                DartLspHover(*doc, static_cast<int>(l), c);
                DartLspSignatureAt(*doc, static_cast<int>(l), c);
                DartLspDefinition(*doc, static_cast<int>(l), c);
                DartLspReferences(*doc, static_cast<int>(l), c);
            }
        }
    }
    CHECK(true);
}

}  // namespace

int main() {
    TestDiagnostics();
    TestAnalyzer();
    TestSymbolsAndFolds();
    TestDocs();
    TestCompletion();
    TestHover();
    TestSignatureHelp();
    TestDefinitionReferencesRename();
    TestFormatting();
    TestLargeFile();
    TestRealDatamunge();
    TestRobustness();
    std::printf("dart_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
