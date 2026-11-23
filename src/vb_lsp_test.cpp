// Windowless test for vb_lsp.cpp -- the analysis half of mep's own
// Visual Basic language server (`mep-vb-lsp`). Drives the pure functions
// directly: no process, no JSON-RPC client. CHECK(), never assert(): the
// Release build strips assert(). The workspace is test/fixtures/vb: a
// datamunge-shaped library (datamunge/Datamunge.vb) and a program using it
// (app/Program.vb, app/App.vbproj).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "vb_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/vb";
const std::string kProgram = kFixtures + "/app/Program.vb";
const std::string kLibrary = kFixtures + "/datamunge/Datamunge.vb";

// The (line, col) of the `nth` occurrence of `needle` on lines containing `on` (0-based), plus `delta`.
std::pair<int, int> Find(const std::vector<std::string> &lines, const std::string &needle, int nth = 0, int delta = 0) {
    for (size_t l = 0; l < lines.size(); l++) {
        for (size_t at = lines[l].find(needle); at != std::string::npos; at = lines[l].find(needle, at + 1)) {
            if (nth-- == 0) return {static_cast<int>(l), static_cast<int>(at) + delta};
        }
    }
    std::fprintf(stderr, "fixture has no %s\n", needle.c_str());
    std::abort();
}

void TestDiagnostics() {
    const auto clean = VbLspAnalyze(L(ReadFile(kLibrary)), kLibrary);
    CHECK(VbLspDiagnostics(*clean).empty());
    const auto broken = VbLspAnalyze(L("Module M\n    Sub S()\n        Dim x = (1 +\n    End Sub\nEnd Module\n"));
    const auto diags = VbLspDiagnostics(*broken);
    CHECK(!diags.empty());
    CHECK(diags[0].severity == VbLspSeverity::Error);
    CHECK(VbLspDiagnosticFails(diags[0]));
    CHECK(Has(VbLspFormatDiagnostic("m.vb", diags[0]), "m.vb:"));
    // Shapes from Rosetta's datamunge binding: a query keyword as a plain name, an array of tuples.
    const auto real = VbLspAnalyze(L("Module M\n    Function F(from As Integer, [to] As Integer) As Integer\n"
                                     "        Return G(from, [to])\n    End Function\n    Sub S()\n"
                                     "        Dim a = {New(X As Double, Y As Double)() {(1, 2)}}\n"
                                     "        Dim q = From v In a Where v IsNot Nothing Select v\n    End Sub\nEnd Module\n"));
    CHECK(VbLspDiagnostics(*real).empty());
}

// An escaped name (`Function [Select]`) is indexed, documented and completed as `Select`.
void TestEscapedNames() {
    const auto doc = VbLspAnalyze(L("Class Frame\n    ''' <summary>Picks columns.</summary>\n"
                                    "    Public Function [Select](names As String()) As Frame\n        Return Me\n"
                                    "    End Function\nEnd Class\nModule M\n    Sub S(f As Frame)\n        f.Se\n"
                                    "        f.Select({\"a\"}).Select({\"b\"})\n    End Sub\nEnd Module\n"));
    CHECK(Has(VbLspDocFor("Frame.Select", doc.get()), "Picks columns."));
    bool found = false;
    for (const auto &c : VbLspCompletions(*doc, 8, 12)) found = found || c.label == "Select";
    CHECK(found);
    CHECK(Has(VbLspHover(*doc, 9, 28).text, "Picks columns."));
}

void TestSymbolsAndFolds() {
    const auto doc = VbLspAnalyze(L(ReadFile(kLibrary)), kLibrary);
    const auto syms = VbLspSymbols(*doc);
    bool frame = false, sort = false, iris = false;
    for (const VbLspSymbol &s : syms) {
        if (s.name == "DataFrame" && s.kind == VbLspSymbolKind::Class) frame = true;
        if (s.name == "SortBy" && s.kind == VbLspSymbolKind::Method && s.parent >= 0 &&
            syms[static_cast<size_t>(s.parent)].name == "DataFrame") {
            sort = true;
        }
        if (s.name == "Iris" && s.parent >= 0 && syms[static_cast<size_t>(s.parent)].name == "Data") iris = true;
    }
    CHECK(frame && sort && iris);
    const auto folds = VbLspFolds(*doc);
    CHECK(folds.size() > 10);
    bool comment = false;
    for (const VbLspFold &f : folds) comment = comment || f.kind == "comment";
    CHECK(comment);
    const auto outline = VbLspOutline(*doc);
    CHECK(!outline.empty() && outline[0].kind == "namespace" && outline[0].name == "Datamunge");
    bool summary = false;
    for (const VbLspOutlineRow &r : outline) summary = summary || (r.name == "SortBy" && r.summary == "Sorts the rows by one column.");
    CHECK(summary);
}

void TestDocs() {
    VbLspSetWorkspace({kFixtures});
    CHECK(VbLspIndexSize() > 10);
    const std::string sort = VbLspDocFor("DataFrame.SortBy", nullptr);
    CHECK(Has(sort, "Public Function SortBy(column As String, Optional descending As Boolean = False) As DataFrame"));
    CHECK(Has(sort, "Sorts the rows by one column."));
    CHECK(Has(sort, "**Parameters**\n\n- `column`: The column's name.\n- `descending`: Largest first."));
    CHECK(Has(sort, "**Returns:** A new, sorted frame."));
    CHECK(Has(sort, "**Exceptions**\n\n- `System.ArgumentException`: When there is no such column."));
    CHECK(Has(sort, "```vb\nDim sorted = df.SortBy(\"sepal_length\", descending:=True)\n```"));
    const std::string frame = VbLspDocFor("Datamunge.DataFrame", nullptr);
    CHECK(Has(frame, "A table of named columns of numbers."));
    CHECK(Has(frame, "Rows are numbered from 0. `DataFrame.SortBy` returns a new frame."));  // <remarks>, <see cref>
    CHECK(Has(frame, "**Members**"));
    CHECK(Has(frame, "Makes a frame of `rows` rows and no columns."));  // <paramref>
    CHECK(Has(VbLspDocFor("Iris", nullptr), "`sepal_length`"));         // <c>
    CHECK(VbLspDocFor("NoSuchThing", nullptr).empty());
    CHECK(VbLspDocFor("datamunge.dataframe.sortby", nullptr) == sort);  // case-insensitive, as VB is
    // MEP_VB_PATH adds directories or files beyond the workspace.
    const std::filesystem::path extra = std::filesystem::temp_directory_path() / "mep-vb-lsp-test-path";
    std::filesystem::create_directories(extra);
    {
        std::ofstream o(extra / "Extra.vb");
        o << "''' <summary>From the path.</summary>\nPublic Module Extra\n"
             "    ''' <summary>Adds one.</summary>\n    Public Function Inc(x As Integer) As Integer\n        Return x + 1\n"
             "    End Function\nEnd Module\n";
    }
    setenv("MEP_VB_PATH", (std::string("/nonexistent:") + extra.string()).c_str(), 1);
    VbLspSetWorkspace({kFixtures});
    CHECK(Has(VbLspDocFor("Extra.Inc", nullptr), "Adds one."));
    unsetenv("MEP_VB_PATH");
    std::filesystem::remove_all(extra);
    VbLspSetWorkspace({kFixtures});
    CHECK(VbLspDocFor("Extra.Inc", nullptr).empty());
}

void TestHoverTypesReceivers() {
    VbLspSetWorkspace({kFixtures});
    const std::vector<std::string> lines = L(ReadFile(kProgram));
    const auto doc = VbLspAnalyze(lines, kProgram);
    // `Dim df = Data.Iris()`: typed through Iris's declared return type.
    auto at = Find(lines, "Dim df", 0, 4);
    VbLspHoverInfo h = VbLspHover(*doc, at.first, at.second);
    CHECK(h.found && Has(h.text, "Dim df As DataFrame"));
    CHECK(Has(h.text, "A table of named columns of numbers."));
    // `df.SortBy`: the member of the receiver's type, with its doc.
    at = Find(lines, "df.SortBy", 0, 3);
    h = VbLspHover(*doc, at.first, at.second);
    CHECK(h.found && Has(h.text, "Public Function SortBy(") && Has(h.text, "**Returns:** A new, sorted frame."));
    // `sorted` from `df.SortBy(...)`, a chain of two declarations.
    at = Find(lines, "sorted.Head", 0, 7);
    h = VbLspHover(*doc, at.first, at.second);
    CHECK(h.found && Has(h.text, "Public Function Head(column As String, n As Integer) As Double()"));
    // `New DataFrame(3)`, `As DataFrame = ...`, `As New DataFrame(2)`.
    at = Find(lines, "fresh.RowCount", 0, 0);
    CHECK(Has(VbLspHover(*doc, at.first, at.second).text, "Dim fresh As DataFrame"));
    at = Find(lines, "typed.RowCount", 0, 6);
    CHECK(Has(VbLspHover(*doc, at.first, at.second).text, "Public ReadOnly Property RowCount As Integer"));
    at = Find(lines, "made.RowCount", 0, 1);
    CHECK(Has(VbLspHover(*doc, at.first, at.second).text, "Dim made As DataFrame"));
    // The constructor of `New DataFrame(3)`, the module of `Data.Iris`, a parameter.
    at = Find(lines, "New DataFrame(3)", 0, 5);
    CHECK(Has(VbLspHover(*doc, at.first, at.second).text, "Public Sub New(rows As Integer)"));
    at = Find(lines, "Data.Iris", 0, 1);
    CHECK(Has(VbLspHover(*doc, at.first, at.second).text, "Public Module Data"));
    at = Find(lines, "Sub Main(args", 0, 10);
    h = VbLspHover(*doc, at.first, at.second);
    CHECK(h.found && Has(h.text, "(parameter) args As String()") && Has(h.text, "Ignored."));
    // `New Namespace.Type(...)`: the dotted name is the type.
    {
        std::vector<std::string> more = lines;
        const auto end_sub = Find(more, "End Sub");
        more.insert(more.begin() + end_sub.first, "        Dim q = New Global.Datamunge.DataFrame(1)");
        const auto d2 = VbLspAnalyze(more, kProgram);
        const int col = static_cast<int>(more[static_cast<size_t>(end_sub.first)].find("DataFrame(")) + 2;
        CHECK(Has(VbLspHover(*d2, end_sub.first, col).text, "Public Sub New(rows As Integer)"));
        CHECK(Has(VbLspHover(*d2, end_sub.first, 13).text, "Dim q As DataFrame"));
    }
    // Nothing on a keyword or a string.
    at = Find(lines, "Dim df", 0, 1);
    CHECK(!VbLspHover(*doc, at.first, at.second).found);
}

void TestCompletion() {
    VbLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kProgram));
    // Type `df.` on a new line before End Sub.
    const auto end_sub = Find(lines, "End Sub");
    lines.insert(lines.begin() + end_sub.first, "        df.So");
    auto doc = VbLspAnalyze(lines, kProgram);
    auto items = VbLspCompletions(*doc, end_sub.first, 13);
    CHECK(items.size() == 1 && items[0].label == "SortBy");
    CHECK(items[0].replace_start == 11 && items[0].replace_end == 13);
    CHECK(Has(items[0].documentation, "Sorts the rows"));
    lines[static_cast<size_t>(end_sub.first)] = "        df.";
    doc = VbLspAnalyze(lines, kProgram);
    items = VbLspCompletions(*doc, end_sub.first, 11);
    bool sort = false, head = false, ctor = false;
    for (const auto &i : items) {
        sort = sort || i.label == "SortBy";
        head = head || i.label == "Head";
        ctor = ctor || i.label == "New";
    }
    CHECK(sort && head && !ctor);
    // A chain: the result of SortBy.
    lines[static_cast<size_t>(end_sub.first)] = "        df.SortBy(\"a\").He";
    doc = VbLspAnalyze(lines, kProgram);
    items = VbLspCompletions(*doc, end_sub.first, static_cast<int>(lines[static_cast<size_t>(end_sub.first)].size()));
    CHECK(items.size() == 1 && items[0].label == "Head");
    // A module's members; a namespace's types.
    lines[static_cast<size_t>(end_sub.first)] = "        Data.";
    doc = VbLspAnalyze(lines, kProgram);
    items = VbLspCompletions(*doc, end_sub.first, 13);
    CHECK(items.size() == 1 && items[0].label == "Iris");
    lines[static_cast<size_t>(end_sub.first)] = "        Datamunge.Da";
    doc = VbLspAnalyze(lines, kProgram);
    items = VbLspCompletions(*doc, end_sub.first, 20);
    CHECK(items.size() == 2);  // DataFrame, Data
    // Scope: locals, parameters, types, keywords.
    lines[static_cast<size_t>(end_sub.first)] = "        so";
    doc = VbLspAnalyze(lines, kProgram);
    items = VbLspCompletions(*doc, end_sub.first, 10);
    CHECK(!items.empty() && items[0].label == "sorted");
    lines[static_cast<size_t>(end_sub.first)] = "        Dat";
    doc = VbLspAnalyze(lines, kProgram);
    items = VbLspCompletions(*doc, end_sub.first, 11);
    bool frame = false, kw = false;
    for (const auto &i : items) {
        frame = frame || (i.label == "DataFrame" && i.kind == VbLspKind::Class);
        kw = kw || i.label == "Date";
    }
    CHECK(frame && kw);
    // Not inside a comment or a string.
    lines[static_cast<size_t>(end_sub.first)] = "        ' df.";
    doc = VbLspAnalyze(lines, kProgram);
    CHECK(VbLspCompletions(*doc, end_sub.first, 13).empty());
}

void TestSignatureHelp() {
    VbLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kProgram));
    const auto end_sub = Find(lines, "End Sub");
    lines.insert(lines.begin() + end_sub.first, "        df.SortBy(\"x\", ");
    auto doc = VbLspAnalyze(lines, kProgram);
    auto sh = VbLspSignatureAt(*doc, end_sub.first, static_cast<int>(lines[static_cast<size_t>(end_sub.first)].size()));
    CHECK(sh.found);
    CHECK(sh.label == "SortBy(column As String, Optional descending As Boolean = False) As DataFrame");
    CHECK(sh.params.size() == 2 && sh.active_param == 1);
    CHECK(Has(sh.documentation, "`descending`: Largest first."));
    lines[static_cast<size_t>(end_sub.first)] = "        Dim q = New DataFrame(";
    doc = VbLspAnalyze(lines, kProgram);
    sh = VbLspSignatureAt(*doc, end_sub.first, static_cast<int>(lines[static_cast<size_t>(end_sub.first)].size()));
    CHECK(sh.found && sh.label == "New DataFrame(rows As Integer)" && sh.active_param == 0);
    lines[static_cast<size_t>(end_sub.first)] = "        Dim q = (1 + 2)";
    doc = VbLspAnalyze(lines, kProgram);
    CHECK(!VbLspSignatureAt(*doc, end_sub.first, 20).found);
}

void TestDefinitionReferencesRename() {
    VbLspSetWorkspace({kFixtures});
    const std::vector<std::string> lines = L(ReadFile(kProgram));
    const auto doc = VbLspAnalyze(lines, kProgram);
    auto at = Find(lines, "df.SortBy", 0, 4);
    auto defs = VbLspDefinition(*doc, at.first, at.second);
    CHECK(defs.size() == 1);
    CHECK(Has(defs[0].path, "Datamunge.vb"));
    const std::vector<std::string> lib = L(ReadFile(kLibrary));
    CHECK(defs[0].range.line == Find(lib, "Public Function SortBy").first);
    // A local: its Dim.
    at = Find(lines, "sorted.Head", 0, 1);
    defs = VbLspDefinition(*doc, at.first, at.second);
    CHECK(defs.size() == 1 && defs[0].path.empty() && defs[0].range.line == Find(lines, "Dim sorted").first);
    // References of a local, within its Sub; rename keeps them in step.
    const auto refs = VbLspReferences(*doc, at.first, at.second);
    CHECK(refs.size() == 4);  // Dim sorted, typed = sorted, sorted.RowCount, sorted.Head
    int defs_seen = 0;
    for (const auto &r : refs) defs_seen += r.is_definition ? 1 : 0;
    CHECK(defs_seen == 1);
    std::string error;
    const auto edits = VbLspRename(*doc, at.first, at.second, "ordered", &error);
    CHECK(error.empty() && edits.size() == 4 && edits[0].new_text == "ordered");
    VbLspRename(*doc, at.first, at.second, "End", &error);
    CHECK(!error.empty());
    CHECK(VbLspPrepareRename(*doc, at.first, at.second).placeholder == "sorted");
}

void TestFormatting() {
    std::string error;
    const auto lines = L("Module M\nsub s()\ndim x=1\nend sub\nEnd Module\n");
    auto edits = VbLspFormat(lines, 4, &error);
    CHECK(error.empty());
    CHECK(edits.size() == 3);
    CHECK(edits[0].range.line == 1 && edits[0].new_text == "    Sub s()");
    CHECK(edits[1].new_text == "        Dim x = 1");
    edits = VbLspFormat(lines, 4, &error, 2, 2);  // rangeFormatting: one line
    CHECK(edits.size() == 1 && edits[0].range.line == 2);
    CHECK(VbLspFormat(L(ReadFile(kLibrary)), 4, &error).empty());
    VbLspFormat(L("Dim d = <a>x</a>\n"), 4, &error);
    CHECK(!error.empty());
}

void TestRunProject() {
    std::string error;
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "mep-vb-lsp-test-run";
    std::filesystem::remove_all(cache);
    const std::string proj = VbLspRunProject(kProgram, cache.string(), &error);
    CHECK(Has(proj, "App.vbproj"));
    // Kitchen.vb has no project above it: one is generated, compiling just that file.
    const std::string gen = VbLspRunProject(kFixtures + "/Kitchen.vb", cache.string(), &error);
    if (!Has(gen, cache.string())) {
        std::fprintf(stderr, "note: a .vbproj above test/fixtures/vb was used: %s\n", gen.c_str());
    } else {
        const std::string xml = ReadFile(gen);
        CHECK(Has(xml, "<OutputType>Exe</OutputType>"));
        CHECK(Has(xml, "Kitchen.vb\" />"));
        CHECK(VbLspRunProject(kFixtures + "/Kitchen.vb", cache.string(), &error) == gen);  // stable
    }
    CHECK(VbLspRunProject("/no/such/file.vb", cache.string(), &error).empty() && !error.empty());
    std::filesystem::remove_all(cache);
}

// A ~100k-line file: analysed once in well under the time a keystroke can wait, queries instant.
void TestLargeFile() {
    std::string big = "Namespace Big\n";
    int n = 0;
    for (; n < 6000; n++) {
        const std::string i = std::to_string(n);
        big += "    ''' <summary>Class " + i + ".</summary>\n    Public Class C" + i + "\n"
               "        ''' <summary>Doubles.</summary>\n        Public Function F(x As Integer) As C" + i + "\n"
               "            Dim y = New C" + i + "()\n            If x > 0 Then\n                Return y\n"
               "            End If\n            Return y.F(x - 1)\n        End Function\n    End Class\n";
    }
    big += "End Namespace\n";
    const auto lines = L(big);
    CHECK(lines.size() > 60000);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = VbLspAnalyze(lines);
    const auto t1 = std::chrono::steady_clock::now();
    const int line = static_cast<int>(lines.size()) - 5;  // `Return y.F(x - 1)` of the last class
    const auto h = VbLspHover(*doc, line, static_cast<int>(lines[static_cast<size_t>(line)].find(".F")) + 1);
    VbLspCompletions(*doc, line, 20);
    VbLspSignatureAt(*doc, line, static_cast<int>(lines[static_cast<size_t>(line)].find("(x")) + 1);
    VbLspDefinition(*doc, line, static_cast<int>(lines[static_cast<size_t>(line)].find(".F")) + 1);
    const auto t2 = std::chrono::steady_clock::now();
    CHECK(h.found && Has(h.text, "Doubles."));
    const double analyse = std::chrono::duration<double>(t1 - t0).count();
    const double queries = std::chrono::duration<double>(t2 - t1).count();
    std::printf("vb_lsp_test: %zu lines analysed in %.2fs, 4 queries in %.3fs\n", lines.size(), analyse, queries);
    CHECK(analyse < 5.0);
    CHECK(queries < 1.0);
    CHECK(VbLspDiagnostics(*doc).empty());
}

void TestRobustness() {
    // Every query on every prefix of a file must not crash.
    VbLspSetWorkspace({kFixtures});
    const std::string src = ReadFile(kProgram);
    for (size_t n = 0; n <= src.size(); n += 3) {
        const auto lines = L(src.substr(0, n));
        const auto doc = VbLspAnalyze(lines, kProgram);
        const int last = static_cast<int>(lines.size()) - 1;
        const int col = static_cast<int>(lines.back().size());
        VbLspDiagnostics(*doc);
        VbLspCompletions(*doc, last, col);
        VbLspHover(*doc, last, col);
        VbLspSignatureAt(*doc, last, col);
        VbLspDefinition(*doc, last, col);
        VbLspReferences(*doc, last, col);
        VbLspSymbols(*doc);
        VbLspFolds(*doc);
        VbLspHover(*doc, last + 5, col + 5);
    }
}

}  // namespace

int main() {
    TestDiagnostics();
    TestSymbolsAndFolds();
    TestEscapedNames();
    TestDocs();
    TestHoverTypesReceivers();
    TestCompletion();
    TestSignatureHelp();
    TestDefinitionReferencesRename();
    TestFormatting();
    TestRunProject();
    TestLargeFile();
    TestRobustness();
    std::printf("vb_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
