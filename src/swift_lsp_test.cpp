// Windowless test for swift_lsp.cpp -- the analysis half of mep's own Swift
// language server (`mep-swift-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/swift: a datamunge-shaped
// binding (Sources/Datamunge/Datamunge.swift: classes over NativeObject, DocC
// comments) and a script using it (example.swift).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "swift_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/swift";
const std::string kExample = kFixtures + "/example.swift";
const std::string kBinding = kFixtures + "/Sources/Datamunge/Datamunge.swift";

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

bool HasLabel(const std::vector<SwiftLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

std::string Labels(const std::vector<SwiftLspCompletionItem> &items) {
    std::string s;
    for (const auto &it : items) s += it.label + " ";
    return s;
}

// Inserts `text` as a line inside the example's do block (before its last statement); returns
// the position at the end of it.
std::pair<int, int> Probe(std::vector<std::string> *lines, const std::string &text) {
    const auto at = Find(*lines, "print(top as Any");
    lines->insert(lines->begin() + at.first, "    " + text);
    return {at.first, static_cast<int>(text.size()) + 4};
}

void TestDiagnostics() {
    const auto clean = SwiftLspAnalyze(L(ReadFile(kBinding)), kBinding);
    for (const auto &d : SwiftLspDiagnostics(*clean)) std::fprintf(stderr, "%s\n", SwiftLspFormatDiagnostic(kBinding, d).c_str());
    CHECK(SwiftLspDiagnostics(*clean).empty());
    const auto ex = SwiftLspAnalyze(L(ReadFile(kExample)), kExample);
    for (const auto &d : SwiftLspDiagnostics(*ex)) std::fprintf(stderr, "%s\n", SwiftLspFormatDiagnostic(kExample, d).c_str());
    CHECK(SwiftLspDiagnostics(*ex).empty());
    // tree-sitter-swift's recovery on a closure returning `()` (datamunge's Rosetta.swift) is not an error.
    CHECK(SwiftLspDiagnostics(*SwiftLspAnalyze(L("let v = Codec<Void>(to: { _ in .null }, from: { _ in () })\n"))).empty());
    const auto broken = SwiftLspAnalyze(L("func f() {\n    let x = (1 + \n}\n"));
    const auto ds = SwiftLspDiagnostics(*broken);
    CHECK(!ds.empty());
    CHECK(SwiftLspDiagnosticFails(ds.front()));
    CHECK(Has(SwiftLspFormatDiagnostic("a.swift", ds.front()), "a.swift:"));
}

void TestSymbolsAndFolds() {
    const auto doc = SwiftLspAnalyze(L(ReadFile(kBinding)), kBinding);
    const auto syms = SwiftLspSymbols(*doc);
    int df = -1, select = -1, data = -1, iris = -1, read_csv = -1, lex = -1;
    for (size_t i = 0; i < syms.size(); i++) {
        if (syms[i].name == "DataFrame") df = static_cast<int>(i);
        if (syms[i].name == "select") select = static_cast<int>(i);
        if (syms[i].name == "Data") data = static_cast<int>(i);
        if (syms[i].name == "iris") iris = static_cast<int>(i);
        if (syms[i].name == "readCsv") read_csv = static_cast<int>(i);
        if (syms[i].name == "lex") lex = static_cast<int>(i);
    }
    CHECK(df >= 0 && select >= 0 && data >= 0 && iris >= 0 && read_csv >= 0 && lex >= 0);
    CHECK(syms[static_cast<size_t>(select)].parent == df);
    CHECK(syms[static_cast<size_t>(iris)].parent == data);
    CHECK(syms[static_cast<size_t>(read_csv)].parent == -1);
    CHECK(syms[static_cast<size_t>(df)].kind == SwiftLspSymbolKind::Class);
    CHECK(syms[static_cast<size_t>(select)].kind == SwiftLspSymbolKind::Method);
    CHECK(syms[static_cast<size_t>(lex)].kind == SwiftLspSymbolKind::Property);
    CHECK(syms[static_cast<size_t>(df)].range.end_line > syms[static_cast<size_t>(df)].range.line + 10);

    const auto outline = SwiftLspOutline(*doc);
    bool saw = false;
    for (const auto &r : outline) {
        if (r.name == "select") {
            saw = true;
            CHECK(r.kind == "func");
            CHECK(r.depth == 1);
            CHECK(r.qualified == "DataFrame.select");
            CHECK(r.signature == "public func select(_ selectedColumns: [String]) throws -> DataFrame?");
            CHECK(r.summary == "Keeps only the named columns, in the order given.");
        }
    }
    CHECK(saw);

    const auto folds = SwiftLspFolds(*doc);
    const auto at = Find(L(ReadFile(kBinding)), "open class DataFrame");
    bool class_fold = false;
    for (const auto &f : folds) class_fold = class_fold || (f.start_line == at.first && f.end_line > at.first + 10);
    CHECK(class_fold);
}

void TestDocs() {
    SwiftLspSetWorkspace({kFixtures});
    CHECK(SwiftLspIndexSize() > 20);
    const std::string sel = SwiftLspDocFor("DataFrame.select", nullptr);
    CHECK(Has(sel, "public func select(_ selectedColumns: [String]) throws -> DataFrame?"));
    CHECK(Has(sel, "Keeps only the named columns"));
    CHECK(Has(sel, "- Parameters:"));
    CHECK(Has(sel, "(in `DataFrame`)"));
    const std::string df = SwiftLspDocFor("DataFrame", nullptr);
    CHECK(Has(df, "open class DataFrame: NativeObject"));
    CHECK(Has(df, "**Members**"));
    CHECK(Has(df, "`public func sortBy(_ column: String, _ ascending: Bool = true) throws -> DataFrame?`"));
    CHECK(Has(SwiftLspDocFor("Data.iris", nullptr), "Edgar Anderson"));
    CHECK(Has(SwiftLspDocFor("Datamunge.DataFrame", nullptr), "SWIG-friendly facade"));
    CHECK(Has(SwiftLspDocFor("readCsv(_:)", nullptr), "Reads a CSV file"));
    // ``Symbol`` links read as code.
    CHECK(Has(SwiftLspDocFor("Column", nullptr), "A numeric column of a `DataFrame`."));
    CHECK(SwiftLspDocFor("noSuchThing", nullptr).empty());
    // A variable's member, through its declared type.
    const auto ex = SwiftLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(Has(SwiftLspDocFor("df.nrows", ex.get()), "public func nrows() throws -> Int"));
    CHECK(Has(SwiftLspDocFor("sales.select", ex.get()), "Keeps only the named columns"));
}

void TestCompletion() {
    SwiftLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kExample));
    // After a DataFrame variable's `.`.
    const auto top = Find(lines, "let top = try sales.select", 0, static_cast<int>(std::string("let top = try sales.").size()));
    auto doc = SwiftLspAnalyze(lines, kExample);
    auto items = SwiftLspCompletions(*doc, top.first, top.second);
    if (!HasLabel(items, "select(_:)")) std::fprintf(stderr, "got: %s\n", Labels(items).c_str());
    CHECK(HasLabel(items, "select(_:)"));
    CHECK(HasLabel(items, "sortBy(_:_:)"));
    CHECK(HasLabel(items, "nrows()"));
    CHECK(HasLabel(items, "description"));  // inherited from NativeObject
    CHECK(!HasLabel(items, "empty()"));     // static: not on an instance
    CHECK(!HasLabel(items, "init"));
    for (const auto &it : items) {
        if (it.label == "select(_:)") {
            CHECK(it.insert_text == "select");
            CHECK(Has(it.documentation, "Keeps only the named columns"));
            CHECK(it.kind == SwiftLspKind::Method);
        }
    }
    // A prefix filters, and replaces the typed word.
    {
        std::vector<std::string> l = lines;
        const auto pos = Probe(&l, "let n = try sales.nr");
        doc = SwiftLspAnalyze(l, kExample);
        items = SwiftLspCompletions(*doc, pos.first, pos.second);
        CHECK(items.size() == 1 && items[0].label == "nrows()");
        CHECK(items[0].replace_start == pos.second - 2);
    }
    // A chain: select(...)! is a DataFrame.
    {
        std::vector<std::string> l = lines;
        const auto pos = Probe(&l, "let s2 = try sales.select([\"a\"])!.");
        doc = SwiftLspAnalyze(l, kExample);
        items = SwiftLspCompletions(*doc, pos.first, pos.second);
        CHECK(HasLabel(items, "sortBy(_:_:)"));
    }
    // Static members of a type; enum-namespace functions.
    lines.push_back("let e = try DataFrame.");
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(HasLabel(items, "empty()"));
    CHECK(!HasLabel(items, "select(_:)"));
    lines.back() = "let i = try Data.";
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(HasLabel(items, "iris()"));
    lines.back() = "let o = MonomialOrder.";
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(HasLabel(items, "lex"));
    CHECK(HasLabel(items, "init(rawValue:)"));
    lines.pop_back();
    // Loop variables over [Column], if-let bindings, a parameter.
    const auto col_line = Find(lines, "print(try col.mean())", 0, static_cast<int>(std::string("print(try col.").size()));
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, col_line.first, col_line.second);
    CHECK(HasLabel(items, "mean()"));
    CHECK(HasLabel(items, "name()"));
    const auto csv = Find(lines, "summarize(csv", 0, static_cast<int>(std::string("summarize(").size()));
    std::vector<std::string> l2 = lines;
    l2[static_cast<size_t>(csv.first)].insert(static_cast<size_t>(csv.second), "csv.");
    doc = SwiftLspAnalyze(l2, kExample);
    items = SwiftLspCompletions(*doc, csv.first, csv.second + 4);
    CHECK(HasLabel(items, "select(_:)"));
    const auto df_param = Find(lines, "try df.nrows()", 0, static_cast<int>(std::string("try df.").size()));
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, df_param.first, df_param.second);
    CHECK(HasLabel(items, "nrows()"));
    // The model from an initializer.
    const auto m = Find(lines, "try model.printSummary", 0, static_cast<int>(std::string("try model.").size()));
    items = SwiftLspCompletions(*doc, m.first, m.second);
    CHECK(HasLabel(items, "anova()"));
    // Plain words: locals, declarations of the document and the index, keywords.
    {
        std::vector<std::string> l = lines;
        const auto pos = Probe(&l, "let q = sa");
        doc = SwiftLspAnalyze(l, kExample);
        items = SwiftLspCompletions(*doc, pos.first, pos.second);
        CHECK(HasLabel(items, "sales"));
        // Outside the do block, sales is out of scope.
        l = lines;
        l.push_back("let q = sa");
        doc = SwiftLspAnalyze(l, kExample);
        items = SwiftLspCompletions(*doc, static_cast<int>(l.size()) - 1, static_cast<int>(l.back().size()));
        CHECK(!HasLabel(items, "sales"));
    }
    lines.push_back("let r = rea");
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(HasLabel(items, "readCsv(_:)"));
    lines.back() = "let r = summ";
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(HasLabel(items, "summarize(_:rows:)"));
    lines.back() = "gua";
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(HasLabel(items, "guard"));
    lines.pop_back();
    // Inside a string: nothing.
    const auto str = Find(lines, "\"region\", [", 0, 3);
    doc = SwiftLspAnalyze(lines, kExample);
    CHECK(SwiftLspCompletions(*doc, str.first, str.second).empty());
    // Built-in members of library types.
    lines.push_back("let w = \"abc\".");
    doc = SwiftLspAnalyze(lines, kExample);
    items = SwiftLspCompletions(*doc, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(HasLabel(items, "hasPrefix"));
}

void TestHover() {
    SwiftLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = SwiftLspAnalyze(lines, kExample);
    // select on a DataFrame: its signature and DocC comment.
    const auto sel = Find(lines, "select([\"region\"])", 0, 2);
    const SwiftLspHoverInfo h = SwiftLspHover(*doc, sel.first, sel.second);
    CHECK(h.found);
    CHECK(Has(h.text, "```swift\npublic func select(_ selectedColumns: [String]) throws -> DataFrame?\n```"));
    CHECK(Has(h.text, "Keeps only the named columns"));
    CHECK(Has(h.text, "- Returns: A new frame owned by the caller."));
    CHECK(h.range.col == sel.second - 2);
    // sortBy after select(...)!
    const auto sort = Find(lines, "sortBy(\"region\")", 0, 1);
    CHECK(Has(SwiftLspHover(*doc, sort.first, sort.second).text, "Sorts the rows by one column."));
    // A type, an initializer call, a local, a function of the document, a static function.
    const auto ty = Find(lines, "try DataFrame()", 0, 6);
    const auto th = SwiftLspHover(*doc, ty.first, ty.second);
    CHECK(Has(th.text, "public init() throws"));
    CHECK(Has(th.text, "SWIG-friendly facade") || Has(th.text, "Calls the C++ constructor"));
    const auto loc = Find(lines, "sales.addStringColumn", 0, 1);
    const auto lh = SwiftLspHover(*doc, loc.first, loc.second);
    CHECK(Has(lh.text, "let sales: DataFrame"));
    const auto fn = Find(lines, "try summarize(", 0, 5);
    CHECK(Has(SwiftLspHover(*doc, fn.first, fn.second).text, "Describes a frame in one line."));
    const auto iris = Find(lines, "Data.iris()", 0, 6);
    CHECK(Has(SwiftLspHover(*doc, iris.first, iris.second).text, "Edgar Anderson"));
    const auto ie = Find(lines, "let iris", 0, 5);
    CHECK(Has(SwiftLspHover(*doc, ie.first, ie.second).text, "let iris: DataFrame"));
    const auto col = Find(lines, "col.mean", 0, 0);
    CHECK(Has(SwiftLspHover(*doc, col.first, col.second).text, "let col: Column"));
    // A parameter.
    const auto p = Find(lines, "df.nrows", 0, 0);
    CHECK(Has(SwiftLspHover(*doc, p.first, p.second).text, "(parameter) df: DataFrame"));
    // Nothing on a keyword or in a comment.
    const auto kw = Find(lines, "for col", 0, 1);
    CHECK(!SwiftLspHover(*doc, kw.first, kw.second).found);
}

void TestSignatureHelp() {
    SwiftLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kExample));
    std::vector<std::string> l = lines;
    const auto pos = Probe(&l, "let s3 = try sales.sortBy(\"a\", ");
    const auto doc = SwiftLspAnalyze(l, kExample);
    const SwiftLspSignatureHelp sh = SwiftLspSignatureAt(*doc, pos.first, pos.second);
    CHECK(sh.found);
    CHECK(sh.label == "sortBy(_ column: String, _ ascending: Bool = ...) -> DataFrame?");
    CHECK(sh.params.size() == 2);
    CHECK(sh.active_param == 1);
    CHECK(Has(sh.documentation, "Sorts the rows"));
    // An initializer through the type name picks the overload by argument count.
    lines.back() = "let d2 = try DataFrame([1.0], ";
    const auto d2 = SwiftLspAnalyze(lines, kExample);
    const SwiftLspSignatureHelp ih =
        SwiftLspSignatureAt(*d2, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(ih.found);
    CHECK(ih.label == "DataFrame(_ values: [Double], _ names: [String])");
    CHECK(ih.active_param == 1);
    // A function of the document with a labelled parameter.
    lines.back() = "let s = try summarize(sales, ";
    const auto d3 = SwiftLspAnalyze(lines, kExample);
    const SwiftLspSignatureHelp fh =
        SwiftLspSignatureAt(*d3, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size()));
    CHECK(fh.found);
    CHECK(fh.label == "summarize(_ df: DataFrame, rows n: Int = ...) -> String");
}

void TestDefinitionReferencesRename() {
    SwiftLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = SwiftLspAnalyze(lines, kExample);
    // Into the binding file.
    const auto sel = Find(lines, "select([\"region\"])", 0, 1);
    const auto defs = SwiftLspDefinition(*doc, sel.first, sel.second);
    CHECK(!defs.empty());
    CHECK(std::filesystem::equivalent(defs[0].path, kBinding));
    const auto bl = L(ReadFile(kBinding));
    CHECK(defs[0].range.line == Find(bl, "public func select(").first);
    const auto ty = Find(lines, "try Lm(", 0, 4);
    const auto tdefs = SwiftLspDefinition(*doc, ty.first, ty.second);
    CHECK(!tdefs.empty() && std::filesystem::equivalent(tdefs[0].path, kBinding));
    // A local: its binding in this document.
    const auto use = Find(lines, "summarize(csv", 0, 11);
    const auto ldefs = SwiftLspDefinition(*doc, use.first, use.second);
    CHECK(ldefs.size() == 1 && ldefs[0].path.empty());
    CHECK(ldefs[0].range.line == Find(lines, "if let csv").first);
    // References to `sales` within its scope, and a rename of them.
    const auto s = Find(lines, "let sales", 0, 4);
    const auto refs = SwiftLspReferences(*doc, s.first, s.second);
    CHECK(refs.size() == 4);
    int defs_n = 0;
    for (const auto &r : refs) defs_n += r.is_definition ? 1 : 0;
    CHECK(defs_n == 1);
    std::string error;
    const auto edits = SwiftLspRename(*doc, s.first, s.second, "frame", &error);
    CHECK(error.empty());
    CHECK(edits.size() == 4);
    SwiftLspRename(*doc, s.first, s.second, "9x", &error);
    CHECK(!error.empty());
    error.clear();
    const auto kw = SwiftLspRename(*doc, s.first, s.second, "default", &error);
    CHECK(error.empty() && !kw.empty() && kw[0].new_text == "`default`");
}

void TestFormatting() {
    std::string error;
    const auto edits = SwiftLspFormat(L("if a{\nprint(1)\n}\n"), 4, &error);
    CHECK(error.empty());
    CHECK(edits.size() == 2);
    CHECK(edits[0].new_text == "if a {");
    CHECK(edits[1].new_text == "    print(1)");
    const auto range = SwiftLspFormat(L("if a{\nprint(1)\n}\n"), 4, &error, 1, 1);
    CHECK(range.size() == 1 && range[0].range.line == 1);
    SwiftLspFormat(L("let s = \"open\n"), 4, &error);
    CHECK(!error.empty());
}

void TestLargeFile() {
    // A generated binding's shape, about 60k lines.
    std::string text = "// generated\n\n";
    for (int c = 0; c < 600; c++) {
        text += "/// Class " + std::to_string(c) + ".\nopen class C" + std::to_string(c) + ": NativeObject {\n";
        for (int m = 0; m < 12; m++) {
            text += "    /// Method " + std::to_string(m) + ".\n    ///\n    /// - Parameters:\n    ///   - x: `Double`\n";
            text += "    public func m" + std::to_string(m) + "(_ x: Double) throws -> C" + std::to_string(c) + "? {\n";
            text += "        var rc = Rosetta.Call(" + std::to_string(c * 12 + m) + ")\n        rc.object(self)\n";
            text += "        return try rc.run().value(Rosetta.optional(Rosetta.object(C" + std::to_string(c) + ".self)))\n    }\n\n";
        }
        text += "}\n\n";
    }
    const auto dir = std::filesystem::temp_directory_path() / "mep-swift-lsp-large";
    std::filesystem::create_directories(dir);
    {
        std::ofstream o(dir / "Big.swift", std::ios::binary);
        o << text;
    }
    const auto t0 = std::chrono::steady_clock::now();
    SwiftLspSetWorkspace({dir.string()});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("swift_lsp_test: indexed %zu declarations in %.0f ms\n", SwiftLspIndexSize(), ms);
    CHECK(SwiftLspIndexSize() > 7000);
    CHECK(ms < 2000);
    CHECK(Has(SwiftLspDocFor("C599.m11", nullptr), "Method 11."));
    const auto t1 = std::chrono::steady_clock::now();
    const auto doc = SwiftLspAnalyze(L(text), (dir / "Big.swift").string());
    const double ams = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    std::printf("swift_lsp_test: analysed the file in %.0f ms\n", ams);
    CHECK(SwiftLspDiagnostics(*doc).empty());
    CHECK(SwiftLspSymbols(*doc).size() > 7000);
    std::filesystem::remove_all(dir);
}

void TestRobustness() {
    // Nothing may crash on fragments, at every position.
    const std::vector<std::string> samples = {
        "", "func", "func f(", "class A: ", "let x = ", "x.", ".", "let s = \"\\(", "/* open", "#if X\n",
        "extension A.B where T: C {", "for (a, b) in zip(x, y) {", "if let x { x. }", "guard let y = z else {",
        "{ [weak self] (a: Int, b) in a. }", "let d: [String: [Int]] = [:]\nd[\"a\"]!.", "case .a(let x):",
        "@objc(foo:) public init?(x: Int) {}", "subscript(i: Int) -> Double { get { 0 } }", "var x: Int { didSet { } }",
        "let r = #/a+/#", "let s = \"\"\"\n  a\n  \"\"\"", "self.", "super.init(", "Data.iris()!.", "try? x?.y!.z(",
    };
    SwiftLspSetWorkspace({kFixtures});
    for (const std::string &s : samples) {
        const auto lines = L(s);
        const auto doc = SwiftLspAnalyze(lines);
        SwiftLspDiagnostics(*doc);
        SwiftLspSymbols(*doc);
        SwiftLspFolds(*doc);
        SwiftLspOutline(*doc);
        for (size_t l = 0; l < lines.size(); l++) {
            for (int c = 0; c <= static_cast<int>(lines[l].size()); c++) {
                SwiftLspCompletions(*doc, static_cast<int>(l), c);
                SwiftLspHover(*doc, static_cast<int>(l), c);
                SwiftLspSignatureAt(*doc, static_cast<int>(l), c);
                SwiftLspDefinition(*doc, static_cast<int>(l), c);
                SwiftLspReferences(*doc, static_cast<int>(l), c);
            }
        }
    }
    CHECK(true);
}

}  // namespace

int main() {
    TestDiagnostics();
    TestSymbolsAndFolds();
    TestDocs();
    TestCompletion();
    TestHover();
    TestSignatureHelp();
    TestDefinitionReferencesRename();
    TestFormatting();
    TestLargeFile();
    TestRobustness();
    std::printf("swift_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
