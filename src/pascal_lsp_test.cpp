// Windowless test for pascal_lsp.cpp -- the analysis half of mep's own Pascal
// language server (`mep-pascal-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/pascal: a datamunge-shaped
// binding (binding/datamunge.pas: classes over TNativeObject, `///` XML doc
// comments) and a program using it (example.pas).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "pascal_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/pascal";
const std::string kExample = kFixtures + "/example.pas";
const std::string kBinding = kFixtures + "/binding/datamunge.pas";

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

bool HasLabel(const std::vector<PascalLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

std::string Labels(const std::vector<PascalLspCompletionItem> &items) {
    std::string s;
    for (const auto &it : items) s += it.label + " ";
    return s;
}

std::vector<PascalLspCompletionItem> CompleteAfter(const std::vector<std::string> &lines, const std::string &needle,
                                                   int nth = 0) {
    const auto doc = PascalLspAnalyze(lines, kExample);
    const auto pos = Find(lines, needle, nth, static_cast<int>(needle.size()));
    return PascalLspCompletions(*doc, pos.first, pos.second);
}

void TestDiagnostics() {
    const auto ok = PascalLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(PascalLspDiagnostics(*ok).empty());
    const auto bad = PascalLspAnalyze(L("program p;\nbegin\n  if then x := ;\nend.\n"));
    const auto diags = PascalLspDiagnostics(*bad);
    CHECK(!diags.empty());
    CHECK(diags[0].range.line == 2);
    CHECK(PascalLspDiagnosticFails(diags[0]));
    CHECK(Has(PascalLspFormatDiagnostic("p.pas", diags[0]), "p.pas:3:"));
    // Case does not matter to the grammar.
    CHECK(PascalLspDiagnostics(*PascalLspAnalyze(L("PROGRAM p;\nVAR x: INTEGER;\nBEGIN\n  X := 1;\nEND.\n"))).empty());
}

void TestSymbolsAndFolds() {
    const auto doc = PascalLspAnalyze(L(ReadFile(kBinding)), kBinding);
    const auto syms = PascalLspSymbols(*doc);
    int frame = -1, select = -1, body = -1;
    for (size_t i = 0; i < syms.size(); i++) {
        if (syms[i].name == "TDataFrame" && syms[i].kind == PascalLspSymbolKind::Class) frame = static_cast<int>(i);
        if (syms[i].name == "Select" && syms[i].kind == PascalLspSymbolKind::Method) select = static_cast<int>(i);
        if (syms[i].name == "TDataFrame.Select") body = static_cast<int>(i);
    }
    CHECK(frame >= 0 && select >= 0 && body >= 0);
    CHECK(syms[static_cast<size_t>(select)].parent == frame);
    CHECK(syms[static_cast<size_t>(frame)].range.end_line > syms[static_cast<size_t>(frame)].range.line);
    const auto outline = PascalLspOutline(*doc);
    bool saw_value = false, saw_prop = false;
    for (const auto &r : outline) {
        if (r.kind == "value" && r.name == "oDescending") saw_value = true;
        if (r.kind == "property" && r.name == "Columns") saw_prop = r.depth == 1;
    }
    CHECK(saw_value);
    CHECK(saw_prop);
    const auto folds = PascalLspFolds(*doc);
    const auto cls = Find(doc ? L(ReadFile(kBinding)) : std::vector<std::string>(), "TDataFrame = class(");
    bool class_fold = false, comment_fold = false;
    for (const auto &f : folds) {
        if (f.start_line == cls.first && f.end_line > f.start_line) class_fold = true;
        if (f.kind == "comment") comment_fold = true;
    }
    CHECK(class_fold);
    CHECK(comment_fold);
}

void TestDocs() {
    PascalLspSetWorkspace({kFixtures});
    CHECK(PascalLspIndexSize() > 20);
    const std::string sel = PascalLspDocFor("TDataFrame.Select", nullptr);
    CHECK(Has(sel, "function Select(const ASelectedColumns: TArrayOfString): TDataFrame"));
    CHECK(Has(sel, "`datamunge::DataFrame::select`"));
    CHECK(Has(sel, "`ASelectedColumns`"));
    // Any case; the C++ spelling of the class.
    CHECK(PascalLspDocFor("tdataframe.select", nullptr) == sel);
    CHECK(PascalLspDocFor("DataFrame.select", nullptr) == sel);
    const std::string cls = PascalLspDocFor("TDataFrame", nullptr);
    CHECK(Has(cls, "SWIG-friendly facade"));
    CHECK(Has(cls, "**Members**"));
    CHECK(Has(cls, "function SortBy("));
    CHECK(Has(PascalLspDocFor("SortBy", nullptr), "**Returns**") || Has(PascalLspDocFor("SortBy", nullptr), "Returns"));
    CHECK(Has(PascalLspDocFor("datamunge.Iris", nullptr), "The iris data set."));
    // System.
    CHECK(Has(PascalLspDocFor("writeln", nullptr), "line end"));
    CHECK(PascalLspDocFor("NoSuchThing", nullptr).empty());
    // A variable's member through its declared type.
    const auto doc = PascalLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(PascalLspDocFor("Sales.Select", doc.get()) == sel);
}

void TestCompletion() {
    PascalLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    // After a TDataFrame variable's `.`: its members, its ancestors', TObject's; no constructors.
    {
        auto lines2 = lines;
        const auto pos = Find(lines2, "Sales.Select");
        lines2[static_cast<size_t>(pos.first)] = "    Picked := Sales.";
        const auto doc = PascalLspAnalyze(lines2, kExample);
        const auto items = PascalLspCompletions(*doc, pos.first, static_cast<int>(lines2[static_cast<size_t>(pos.first)].size()));
        if (!HasLabel(items, "Select")) std::fprintf(stderr, "got: %s\n", Labels(items).c_str());
        CHECK(HasLabel(items, "Select"));
        CHECK(HasLabel(items, "SortBy"));
        CHECK(HasLabel(items, "IsValid"));    // TNativeObject
        CHECK(HasLabel(items, "Free"));       // TObject
        CHECK(HasLabel(items, "Columns"));
        CHECK(!HasLabel(items, "Create"));
        CHECK(!HasLabel(items, "WriteLn"));
        for (const auto &it : items) {
            if (it.label == "Select") {
                CHECK(Has(it.documentation, "datamunge::DataFrame::select"));
                CHECK(Has(it.detail, "TArrayOfString"));
            }
        }
    }
    // A prefix, in another case.
    {
        auto lines2 = lines;
        const auto pos = Find(lines2, "Sales.Select");
        lines2[static_cast<size_t>(pos.first)] = "    Picked := sales.so";
        const auto doc = PascalLspAnalyze(lines2, kExample);
        const auto items = PascalLspCompletions(*doc, pos.first, static_cast<int>(lines2[static_cast<size_t>(pos.first)].size()));
        CHECK(HasLabel(items, "SortBy"));
        CHECK(!HasLabel(items, "Select"));
        CHECK(items.size() == 1);
        CHECK(items[0].replace_start == static_cast<int>(lines2[static_cast<size_t>(pos.first)].size()) - 2);
    }
    // The class itself: constructors.
    {
        auto items = CompleteAfter(lines, "TDataFrame.");
        CHECK(HasLabel(items, "Create"));
        CHECK(!HasLabel(items, "SortBy"));
    }
    // Chains: a call's result, a default array property, an array element, a routine's result.
    {
        const auto items = CompleteAfter(lines, "Sales.Column('sales').");
        CHECK(HasLabel(items, "Count"));
        CHECK(HasLabel(items, "Values"));
        CHECK(!HasLabel(items, "SortBy"));
        CHECK(HasLabel(CompleteAfter(lines, "Sales['sales']."), "Count"));
        CHECK(HasLabel(CompleteAfter(lines, "Frames[0]."), "RowCount"));
    }
    {
        auto lines2 = lines;
        const auto pos = Find(lines2, "Frames := nil;");
        lines2[static_cast<size_t>(pos.first)] = "    Iris.Select(['a']).";
        const auto doc = PascalLspAnalyze(lines2, kExample);
        const auto items = PascalLspCompletions(*doc, pos.first, static_cast<int>(lines2[static_cast<size_t>(pos.first)].size()));
        CHECK(HasLabel(items, "SortBy"));
        lines2[static_cast<size_t>(pos.first)] = "    datamunge.";
        const auto doc2 = PascalLspAnalyze(lines2, kExample);
        const auto units = PascalLspCompletions(*doc2, pos.first, static_cast<int>(lines2[static_cast<size_t>(pos.first)].size()));
        CHECK(HasLabel(units, "TDataFrame"));
        CHECK(HasLabel(units, "Iris"));
    }
    // A parameter inside a routine; a local.
    {
        const auto items = CompleteAfter(lines, "N := AFrame.");
        CHECK(HasLabel(items, "RowCount"));
    }
    // No dot: locals of the routine, declarations, System, keywords; not another routine's locals.
    {
        auto lines2 = lines;
        const auto pos = Find(lines2, "WriteLn(ATitle");
        lines2.insert(lines2.begin() + pos.first, "  a");
        const auto doc = PascalLspAnalyze(lines2, kExample);
        const auto items = PascalLspCompletions(*doc, pos.first, 3);
        CHECK(HasLabel(items, "AFrame"));
        CHECK(HasLabel(items, "ATitle"));
        CHECK(HasLabel(items, "Assigned"));
        CHECK(HasLabel(items, "and"));
        const auto main_pos = Find(lines2, "    Frames := nil;");
        lines2[static_cast<size_t>(main_pos.first)] = "    n";
        const auto doc2 = PascalLspAnalyze(lines2, kExample);
        const auto items2 = PascalLspCompletions(*doc2, main_pos.first, 5);
        CHECK(!HasLabel(items2, "N"));
        CHECK(HasLabel(items2, "nil"));
    }
    // Index declarations are offered once something is typed.
    {
        auto lines2 = lines;
        const auto pos = Find(lines2, "    Frames := nil;");
        lines2[static_cast<size_t>(pos.first)] = "    TData";
        const auto doc = PascalLspAnalyze(lines2, kExample);
        const auto items = PascalLspCompletions(*doc, pos.first, 9);
        CHECK(HasLabel(items, "TDataFrame"));
    }
    // Inside a string or comment: nothing.
    {
        const auto doc = PascalLspAnalyze(lines, kExample);
        const auto s = Find(lines, "'sales.csv'", 0, 3);
        CHECK(PascalLspCompletions(*doc, s.first, s.second).empty());
        const auto c = Find(lines, "// CMD", 0, 5);
        CHECK(PascalLspCompletions(*doc, c.first, c.second).empty());
    }
}

void TestHover() {
    PascalLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = PascalLspAnalyze(lines, kExample);
    const auto sel = Find(lines, "Sales.Select", 0, 7);
    const auto h = PascalLspHover(*doc, sel.first, sel.second);
    CHECK(h.found);
    CHECK(Has(h.text, "function Select(const ASelectedColumns: TArrayOfString): TDataFrame"));
    CHECK(Has(h.text, "`datamunge::DataFrame::select`"));
    CHECK(h.range.col == sel.second - 1);
    // Overloaded constructor: the one taking a string first.
    const auto cr = Find(lines, "TDataFrame.Create(", 0, 12);
    const auto hc = PascalLspHover(*doc, cr.first, cr.second);
    CHECK(Has(hc.text, "constructor Create(const APath: String)"));
    CHECK(Has(hc.text, "more overload"));
    // Variables, parameters, types, a lower-case use.
    const auto v = Find(lines, "sales.Free", 0, 1);
    CHECK(Has(PascalLspHover(*doc, v.first, v.second).text, "Sales: TDataFrame"));
    const auto p = Find(lines, "N := AFrame", 0, 6);
    CHECK(Has(PascalLspHover(*doc, p.first, p.second).text, "(parameter) AFrame: TDataFrame"));
    const auto t = Find(lines, "Picked: TDataFrame", 0, 9);
    CHECK(Has(PascalLspHover(*doc, t.first, t.second).text, "SWIG-friendly facade"));
    const auto r = Find(lines, "Show(Picked", 0, 1);
    CHECK(Has(PascalLspHover(*doc, r.first, r.second).text, "Prints the frame's size."));
    const auto w = Find(lines, "WriteLn(ATitle", 0, 2);
    CHECK(Has(PascalLspHover(*doc, w.first, w.second).text, "procedure WriteLn"));
    const auto f = Find(lines, "Frames[0].RowCount", 0, 12);
    CHECK(Has(PascalLspHover(*doc, f.first, f.second).text, "function RowCount: Integer"));
    // Hovering a method body's header in the binding shows the declaration's doc.
    const auto blines = L(ReadFile(kBinding));
    const auto bdoc = PascalLspAnalyze(blines, kBinding);
    const auto body = Find(blines, "function TDataFrame.Select", 0, 21);
    CHECK(Has(PascalLspHover(*bdoc, body.first, body.second).text, "datamunge::DataFrame::select"));
    const auto self = Find(blines, "Result := Self", 0, 11);
    CHECK(Has(PascalLspHover(*bdoc, self.first, self.second).text, "Self: TDataFrame"));
    // Nothing on a keyword or a number.
    const auto kw = Find(lines, "begin", 0, 1);
    CHECK(!PascalLspHover(*doc, kw.first, kw.second).found);
}

void TestSignatureHelp() {
    PascalLspSetWorkspace({kFixtures});
    auto lines = L(ReadFile(kExample));
    const auto pos = Find(lines, "    Frames := nil;");
    lines[static_cast<size_t>(pos.first)] = "    Sales.SortBy('x', ";
    const auto doc = PascalLspAnalyze(lines, kExample);
    const auto sh = PascalLspSignatureAt(*doc, pos.first, static_cast<int>(lines[static_cast<size_t>(pos.first)].size()));
    CHECK(sh.found);
    CHECK(sh.label == "SortBy(const AColumn: String; AAscending: Boolean = True): TDataFrame");
    CHECK(sh.active_param == 1);
    CHECK(sh.params.size() == 2);
    CHECK(Has(sh.documentation, "Rows sorted by a column."));
    lines[static_cast<size_t>(pos.first)] = "    Show(";
    const auto doc2 = PascalLspAnalyze(lines, kExample);
    const auto sh2 = PascalLspSignatureAt(*doc2, pos.first, 9);
    CHECK(sh2.found && sh2.active_param == 0 && Has(sh2.label, "AFrame: TDataFrame"));
    lines[static_cast<size_t>(pos.first)] = "    x := 1;";
    CHECK(!PascalLspSignatureAt(*PascalLspAnalyze(lines, kExample), pos.first, 10).found);
}

void TestDefinitionReferencesRename() {
    PascalLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = PascalLspAnalyze(lines, kExample);
    const auto blines = L(ReadFile(kBinding));
    // Into the binding: the declaration in the class.
    const auto sel = Find(lines, "Sales.Select", 0, 7);
    const auto defs = PascalLspDefinition(*doc, sel.first, sel.second);
    CHECK(!defs.empty());
    CHECK(std::filesystem::path(defs[0].path).filename() == "datamunge.pas");
    CHECK(defs[0].range.line == Find(blines, "function Select(").first);
    // A type.
    const auto t = Find(lines, "Picked: TDataFrame", 0, 9);
    const auto tdefs = PascalLspDefinition(*doc, t.first, t.second);
    CHECK(!tdefs.empty() && tdefs[0].range.line == Find(blines, "TDataFrame = class(").first);
    // A local: within the document.
    const auto v = Find(lines, "sales.Free", 0, 1);
    const auto vdefs = PascalLspDefinition(*doc, v.first, v.second);
    CHECK(vdefs.size() == 1 && vdefs[0].path.empty() && vdefs[0].range.line == Find(lines, "Sales, Picked").first);
    // In the binding: declaration <-> body.
    const auto bdoc = PascalLspAnalyze(blines, kBinding);
    const auto decl = Find(blines, "function Select(", 0, 10);
    const auto to_body = PascalLspDefinition(*bdoc, decl.first, decl.second);
    CHECK(to_body.size() == 1 && to_body[0].range.line == Find(blines, "function TDataFrame.Select").first);
    const auto body = Find(blines, "function TDataFrame.Select", 0, 21);
    const auto to_decl = PascalLspDefinition(*bdoc, body.first, body.second);
    CHECK(to_decl.size() == 1 && to_decl[0].range.line == decl.first);
    // References and rename: case-insensitive, locals stay in their routine.
    const auto refs = PascalLspReferences(*doc, v.first, v.second);
    CHECK(refs.size() == 6);  // the declaration, `:= TDataFrame.Create`, .Select, .Column, [...], `sales.Free`
    CHECK(refs[0].is_definition && !refs[1].is_definition);
    std::string error;
    const auto edits = PascalLspRename(*doc, v.first, v.second, "Revenue", &error);
    CHECK(error.empty() && edits.size() == refs.size());
    PascalLspRename(*doc, v.first, v.second, "begin", &error);
    CHECK(!error.empty());
    CHECK(!PascalLspPrepareRename(*doc, sel.first, sel.second).found);  // declared in the binding
}

void TestFormatting() {
    std::string error;
    const auto edits = PascalLspFormat(L("program p;\nbegin\nif x then\ny:=1;\nend.\n"), 2, &error);
    CHECK(error.empty());
    CHECK(edits.size() == 2);
    CHECK(edits[0].new_text == "  if x then");
    CHECK(edits[1].new_text == "    y := 1;");
    CHECK(PascalLspFormat(L("program p;\nbegin\n  if x then\n    y := 1;\nend.\n"), 2, &error).empty());
    const auto ranged = PascalLspFormat(L("program p;\nbegin\nif x then\ny:=1;\nend.\n"), 2, &error, 3, 3);
    CHECK(ranged.size() == 1 && ranged[0].range.line == 3);
    PascalLspFormat(L("program p;\nbegin\n  x := 'oops;\nend.\n"), 2, &error);
    CHECK(!error.empty());
    // The fixtures are already formatted.
    CHECK(PascalLspFormat(L(ReadFile(kExample)), 2, &error).empty() && error.empty());
    CHECK(PascalLspFormat(L(ReadFile(kBinding)), 2, &error).empty() && error.empty());
}

void TestWorkspaceScan() {
    // build/, hidden and symlinked directories are not indexed.
    const std::filesystem::path root = std::filesystem::temp_directory_path() / ("mep-pascal-lsp-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "src");
    std::filesystem::create_directories(root / "build");
    std::filesystem::create_directories(root / ".hidden");
    auto write = [](const std::filesystem::path &p, const std::string &name) {
        std::ofstream(p) << "unit " << name << ";\ninterface\nprocedure " << name << "Proc;\nimplementation\nprocedure "
                         << name << "Proc; begin end;\nend.\n";
    };
    write(root / "src" / "kept.pas", "Kept");
    write(root / "build" / "skipped.pas", "Built");
    write(root / ".hidden" / "skipped.pp", "Hidden");
    std::error_code ec;
    std::filesystem::create_directory_symlink(root / "src", root / "link", ec);
    PascalLspSetWorkspace({root.string()});
    CHECK(!PascalLspDocFor("KeptProc", nullptr).empty());
    CHECK(PascalLspDocFor("BuiltProc", nullptr).empty());
    CHECK(PascalLspDocFor("HiddenProc", nullptr).empty());
    CHECK(Has(PascalLspDocFor("keptproc", nullptr), "procedure KeptProc"));
    // MEP_PASCAL_PATH entries (a file here) are indexed too, before the roots.
    ::setenv("MEP_PASCAL_PATH", kBinding.c_str(), 1);
    PascalLspSetWorkspace({root.string()});
    CHECK(!PascalLspDocFor("TDataFrame.Select", nullptr).empty());
    CHECK(!PascalLspDocFor("KeptProc", nullptr).empty());
    ::unsetenv("MEP_PASCAL_PATH");
    // A saved file is picked up.
    write(root / "src" / "later.pas", "Later");
    CHECK(PascalLspDocFor("LaterProc", nullptr).empty());
    PascalLspIndexFile((root / "src" / "later.pas").string());
    CHECK(!PascalLspDocFor("LaterProc", nullptr).empty());
    std::filesystem::remove_all(root);
}

std::string BigUnit(int classes) {
    std::string s = "unit big;\n\n{$mode objfpc}{$H+}\n\ninterface\n\ntype\n";
    for (int c = 0; c < classes; c++) {
        const std::string n = "TBig" + std::to_string(c);
        s += "  /// <summary>Class " + std::to_string(c) + ".</summary>\n  " + n + " = class(TObject)\n  public\n";
        for (int m = 0; m < 20; m++) {
            s += "    /// <summary>Calls the C++ method <c>big::m" + std::to_string(m) + "</c>.</summary>\n";
            s += "    /// <param name=\"AValue\">A <c>Double</c>.</param>\n";
            s += "    function M" + std::to_string(m) + "(const AValue: Double): " + n + "; overload;\n";
        }
        s += "  end;\n\n";
    }
    s += "implementation\n\n";
    for (int c = 0; c < classes; c++) {
        const std::string n = "TBig" + std::to_string(c);
        for (int m = 0; m < 20; m++) {
            s += "function " + n + ".M" + std::to_string(m) + "(const AValue: Double): " + n +
                 ";\nbegin\n  Result := Self;\nend;\n\n";
        }
    }
    return s + "end.\n";
}

void TestLargeFile() {
    // A generated binding the size of datamunge.pas (~95k lines): indexing and analysis stay fast.
    const std::string text = BigUnit(600);
    const auto lines = L(text);
    CHECK(lines.size() > 90000);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = PascalLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("pascal_lsp_test: analysed %zu lines in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(ms < 3000);
    CHECK(PascalLspDiagnostics(*doc).empty());
    CHECK(Has(PascalLspDocFor("TBig599.M19", doc.get()), "big::m19"));
    const auto pos = Find(lines, "Result := Self;", 11999, 15);
    const auto t1 = std::chrono::steady_clock::now();
    PascalLspHover(*doc, pos.first, pos.second - 1);
    PascalLspCompletions(*doc, pos.first, pos.second);
    const auto ms2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    CHECK(ms2 < 500);
}

void TestRobustness() {
    const std::vector<std::string> samples = {
        "", "unit", "program", "begin", "end.", "type T = class", "procedure P(", "function F: ", "x := a.",
        "var a: array of", "type TP = procedure(x: Integer) of object;", "{ unterminated", "'unterminated",
        "(* x", "uses ;", "type T = record case Integer of 1: (a: Integer); end;", "a[1].b(2)^.c.", "Self.",
        "inherited Create(", "x := (y as TFoo).", "TFoo(x).", "with a do b.", "asm mov eax, 1 end;",
        "type TH = class helper for TObject procedure X; end;", "property P[i: Integer]: Integer read F;",
        "{$IFDEF X} begin {$ELSE} begin {$ENDIF} end.", "label 1; begin goto 1; 1: end.", "&begin := 1;",
        "generic TList<T> = class end; specialize TList<Integer>.",
    };
    PascalLspSetWorkspace({kFixtures});
    for (const std::string &s : samples) {
        const auto lines = L(s);
        const auto doc = PascalLspAnalyze(lines);
        PascalLspDiagnostics(*doc);
        PascalLspSymbols(*doc);
        PascalLspFolds(*doc);
        PascalLspOutline(*doc);
        for (size_t l = 0; l < lines.size(); l++) {
            for (int c = 0; c <= static_cast<int>(lines[l].size()); c++) {
                PascalLspCompletions(*doc, static_cast<int>(l), c);
                PascalLspHover(*doc, static_cast<int>(l), c);
                PascalLspSignatureAt(*doc, static_cast<int>(l), c);
                PascalLspDefinition(*doc, static_cast<int>(l), c);
                PascalLspReferences(*doc, static_cast<int>(l), c);
            }
        }
    }
    CHECK(true);
}

void TestRunCommand() {
    ::setenv("MEP_FPC", "/opt/fpc/bin/fpc", 1);
    ::setenv("XDG_CACHE_HOME", "/tmp/cache", 1);
    const std::string cmd = PascalLspRunCommand("/work/ex/hello.pas");
    CHECK(Has(cmd, "mkdir -p '/tmp/cache/mep/pascal/hello-"));
    CHECK(Has(cmd, "'/opt/fpc/bin/fpc' "));
    CHECK(Has(cmd, "-Fu'/work/ex'"));
    CHECK(Has(cmd, "'/work/ex/hello.pas' && '/tmp/cache/mep/pascal/hello-"));
    ::unsetenv("MEP_FPC");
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
    TestWorkspaceScan();
    TestLargeFile();
    TestRobustness();
    TestRunCommand();
    std::printf("pascal_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
