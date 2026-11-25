// Windowless test for ada_lsp.cpp -- the analysis half of mep's own Ada
// language server (`mep-ada-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/ada: a datamunge-shaped
// package Mini (mini.ads, its body mini.adb) and a program using it
// (example.adb); all three compile with GNAT. The GNAT syntax check runs only
// when a GNAT toolchain is found; the real datamunge binding is indexed when it
// is found (MEP_ADA_DATAMUNGE names its directory).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ada_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/ada";
const std::string kExample = kFixtures + "/example.adb";
const std::string kSpec = kFixtures + "/mini.ads";
const std::string kBody = kFixtures + "/mini.adb";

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

bool HasLabel(const std::vector<AdaLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

std::string Labels(const std::vector<AdaLspCompletionItem> &items) {
    std::string s;
    for (const auto &it : items) s += it.label + " ";
    return s;
}

// Completion at the end of `text` inserted as a statement before the example's final `end`.
std::vector<AdaLspCompletionItem> CompleteAfter(const std::string &text) {
    std::string src = ReadFile(kExample);
    const size_t end = src.rfind("end Example;");
    src.insert(end, "   " + text + "\n");
    const auto lines = L(src);
    const auto doc = AdaLspAnalyze(lines, kExample);
    const int line = static_cast<int>(std::count(src.begin(), src.begin() + static_cast<long>(end), '\n'));
    return AdaLspCompletions(*doc, line, static_cast<int>(lines[static_cast<size_t>(line)].size()));
}

void TestDiagnostics() {
    ::setenv("MEP_ADA_LINT", "0", 1);
    for (const std::string &f : {kExample, kSpec, kBody}) {
        const auto doc = AdaLspAnalyze(L(ReadFile(f)), f);
        const auto diags = AdaLspDiagnostics(*doc);
        for (const auto &d : diags) std::fprintf(stderr, "%s\n", AdaLspFormatDiagnostic(f, d).c_str());
        CHECK(diags.empty());
    }
    const auto bad = AdaLspAnalyze(L("procedure Main is\n   X : Integer := ;\nbegin\n   null\nend Main;\n"), "");
    const auto diags = AdaLspDiagnostics(*bad);
    CHECK(!diags.empty());
    CHECK(diags[0].severity == AdaLspSeverity::Error);
    CHECK(diags[0].range.line == 1);
    CHECK(Has(AdaLspFormatDiagnostic("x.adb", diags[0]), "x.adb:2:"));
    CHECK(AdaLspDiagnosticFails(diags[0]));
    // Ada 2022 aggregates, attributes on names, character literals next to ticks.
    CHECK(AdaLspDiagnostics(*AdaLspAnalyze(L("procedure P is\n   A : constant array (1 .. 2) of Integer := [1, 2];\n"
                                             "   C : Character := 'x';\n   S : String := A (1)'Image & C'Image;\n"
                                             "begin\n   null;\nend P;\n")))
              .empty());
    // MEP_ADA_LINT=0: no GNAT.
    bool ran = true;
    CHECK(AdaLspGnatLint(L("procedure P is begin null end P;"), "p.adb", &ran).empty());
    CHECK(!ran);
    ::unsetenv("MEP_ADA_LINT");
    ran = false;
    const auto gnat = AdaLspGnatLint(L("procedure P is\nbegin\n   null\nend P;\n"), "p.adb", &ran);
    if (ran) {
        std::printf("ada_lsp_test: GNAT found, syntax check: %zu diagnostic(s)\n", gnat.size());
        CHECK(!gnat.empty() && gnat[0].code == "gnat" && gnat[0].range.line == 2);
        bool ok_ran = false;
        CHECK(AdaLspGnatLint(L(ReadFile(kSpec)), kSpec, &ok_ran).empty() && ok_ran);
        CHECK(AdaLspGnatLint(L(ReadFile(kExample)), kExample, &ok_ran).empty() && ok_ran);
    } else {
        std::printf("ada_lsp_test: no GNAT toolchain, syntax check skipped\n");
    }
}

void TestSymbolsAndFolds() {
    const auto doc = AdaLspAnalyze(L(ReadFile(kSpec)), kSpec);
    const auto syms = AdaLspSymbols(*doc);
    auto find = [&](const std::string &name) -> const AdaLspSymbol * {
        for (const auto &s : syms) {
            if (s.name == name) return &s;
        }
        return nullptr;
    };
    CHECK(find("Mini") && find("Mini")->kind == AdaLspSymbolKind::Package && find("Mini")->parent < 0);
    CHECK(find("Point") && find("Point")->kind == AdaLspSymbolKind::Struct);
    CHECK(find("X") && find("X")->kind == AdaLspSymbolKind::Field &&
          syms[static_cast<size_t>(find("X")->parent)].name == "Point");
    CHECK(find("Color") && find("Color")->kind == AdaLspSymbolKind::Enum);
    CHECK(find("Green") && find("Green")->kind == AdaLspSymbolKind::EnumMember &&
          syms[static_cast<size_t>(find("Green")->parent)].name == "Color");
    CHECK(find("Nrows") && find("Nrows")->kind == AdaLspSymbolKind::Function &&
          syms[static_cast<size_t>(find("Nrows")->parent)].name == "Mini");
    CHECK(find("Iris") && syms[static_cast<size_t>(find("Iris")->parent)].name == "Data");
    CHECK(find("Missing_Column") && find("Missing_Column")->kind == AdaLspSymbolKind::Event);
    CHECK(find("Max_Columns") && find("Max_Columns")->kind == AdaLspSymbolKind::Constant);
    CHECK(find("Long_Float_Vectors") && find("Long_Float_Vectors")->kind == AdaLspSymbolKind::Package);
    // The outline (the UI mode's Members panel).
    const auto rows = AdaLspOutline(*doc);
    bool saw_record = false, saw_nrows = false;
    for (const auto &r : rows) {
        if (r.name == "Point") saw_record = r.kind == "record" && r.summary == "A point in the plane.";
        if (r.name == "Nrows") saw_nrows = r.qualified == "Mini.Nrows" && r.depth == 1 && r.kind == "function";
    }
    CHECK(saw_record && saw_nrows);
    // Folds: the package, the record, the nested package, comment runs.
    const auto folds = AdaLspFolds(*doc);
    const auto lines = L(ReadFile(kSpec));
    bool pkg = false, rec = false, data = false;
    for (const auto &f : folds) {
        if (f.start_line == Find(lines, "package Mini is").first) pkg = true;
        if (f.start_line == Find(lines, "type Point is record").first) rec = true;
        if (f.start_line == Find(lines, "package Data is").first) data = true;
    }
    CHECK(pkg && rec && data);
    // The body: subprogram bodies fold, and their outline nests in the package body.
    const auto body = AdaLspAnalyze(L(ReadFile(kBody)), kBody);
    const auto bsyms = AdaLspSymbols(*body);
    bool nested = false;
    for (const auto &s : bsyms) {
        if (s.name == "Iris" && s.parent >= 0 && bsyms[static_cast<size_t>(s.parent)].name == "Data") nested = true;
    }
    CHECK(nested);
    CHECK(AdaLspFolds(*body).size() >= 6);
}

void TestDocs() {
    AdaLspSetWorkspace({kFixtures});
    CHECK(AdaLspIndexSize() > 20);
    const std::string nrows = AdaLspDocFor("Frame_Record.Nrows", nullptr);
    CHECK(Has(nrows, "function Nrows (Self : Frame_Record) return Natural"));
    CHECK(Has(nrows, "The number of rows."));
    // Case-insensitive, and a package's members through its nested package.
    CHECK(Has(AdaLspDocFor("mini.data.iris", nullptr), "Edgar Anderson"));
    CHECK(Has(AdaLspDocFor("FRAME_RECORD.nrows", nullptr), "The number of rows."));
    // GNATdoc tags and an indented code example.
    const std::string add = AdaLspDocFor("Add_Column", nullptr);
    CHECK(Has(add, "**Parameters**") && Has(add, "- `Name` — The column's name.") && Has(add, "**Raises**"));
    const std::string col = AdaLspDocFor("Column", nullptr);
    CHECK(Has(col, "```\nV : Long_Float_Vector := F.Column (\"x\");\n```"));
    CHECK(Has(AdaLspDocFor("New_Frame", nullptr), "**Returns** The frame (free it with Free)."));
    // A package's comment follows its `is`; its members are listed.
    const std::string mini = AdaLspDocFor("Mini", nullptr);
    CHECK(Has(mini, "Tiny data frames") && Has(mini, "**Members**") && Has(mini, "function New_Frame return Frame"));
    // A type lists its components and primitive operations.
    const std::string fr = AdaLspDocFor("Frame_Record", nullptr);
    CHECK(Has(fr, "A table of named numeric columns.") && Has(fr, "Add_Column"));
    // Predefined names.
    CHECK(Has(AdaLspDocFor("Ada.Text_IO.Put_Line", nullptr), "Writes Item and a line terminator"));
    CHECK(AdaLspDocFor("No_Such_Thing", nullptr).empty());
    // A record component.
    CHECK(Has(AdaLspDocFor("Point.Y", nullptr), "The vertical position."));
}

void TestCompletion() {
    AdaLspSetWorkspace({kFixtures});
    // Primitive operations of the tagged type, through the access type.
    auto items = CompleteAfter("F.");
    CHECK(HasLabel(items, "Add_Column") && HasLabel(items, "Nrows") && HasLabel(items, "Column"));
    CHECK(!HasLabel(items, "New_Frame") && !HasLabel(items, "Rows"));  // not a primitive; private component
    // A prefix filters case-insensitively.
    items = CompleteAfter("F.add");
    CHECK(HasLabel(items, "Add_Column") && !HasLabel(items, "Nrows"));
    // Record components.
    items = CompleteAfter("P.");
    CHECK(HasLabel(items, "X") && HasLabel(items, "Y") && items.size() == 2);
    // A package's declarations, and its nested package.
    items = CompleteAfter("Mini.");
    CHECK(HasLabel(items, "New_Frame") && HasLabel(items, "Data") && HasLabel(items, "Point") &&
          HasLabel(items, "Red"));
    items = CompleteAfter("Mini.Data.");
    CHECK(HasLabel(items, "Iris"));
    // A generic instance's operations (Ada.Containers.Vectors).
    items = CompleteAfter("F.Column (\"x\").");
    CHECK(HasLabel(items, "Length") && HasLabel(items, "Append"));
    items = CompleteAfter("Long_Float_Vectors.");
    CHECK(HasLabel(items, "Empty_Vector") && HasLabel(items, "Vector"));
    // Predefined packages.
    items = CompleteAfter("Ada.Text_IO.");
    CHECK(HasLabel(items, "Put_Line") && HasLabel(items, "New_Line"));
    // Attributes after a tick.
    items = CompleteAfter("X := Natural'");
    CHECK(HasLabel(items, "Image") && HasLabel(items, "Last"));
    // A bare prefix: locals, the binding, Standard, keywords.
    items = CompleteAfter("Tot");
    CHECK(HasLabel(items, "Total"));
    items = CompleteAfter("New_F");
    CHECK(HasLabel(items, "New_Frame"));
    items = CompleteAfter("Long_Long");
    CHECK(HasLabel(items, "Long_Long_Integer"));
    items = CompleteAfter("retu");
    CHECK(HasLabel(items, "return"));
    // Nothing inside a string or comment.
    CHECK(CompleteAfter("Put_Line (\"F.").empty());
    CHECK(CompleteAfter("--  F.").empty());
    std::printf("ada_lsp_test: completion F. -> %s\n", Labels(CompleteAfter("F.")).c_str());
}

void TestHover() {
    AdaLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = AdaLspAnalyze(lines, kExample);
    auto pos = Find(lines, "F.Add_Column", 0, 3);
    auto h = AdaLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "procedure Add_Column") && Has(h.text, "Adds a numeric column."));
    // Overloads (Column (Name) and Column (Index) take one argument each).
    pos = Find(lines, "F.Column", 0, 3);
    h = AdaLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "function Column") && Has(h.text, "more overload"));
    // A local, a parameter-less function, a record component.
    pos = Find(lines, "Total := Total", 0, 1);
    h = AdaLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "Total : Long_Float"));
    pos = Find(lines, "Data.Iris", 0, 6);
    h = AdaLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "Edgar Anderson"));
    pos = Find(lines, "P.X :=", 0, 2);
    h = AdaLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "The horizontal position."));
    // Case-insensitive.
    const auto lower = AdaLspAnalyze(L("with Mini; use Mini;\nprocedure Q is\n   f : frame := new_frame;\nbegin\n"
                                        "   f.add_column (\"x\", long_float_vectors.empty_vector);\nend Q;\n"),
                                      kFixtures + "/q.adb");
    h = AdaLspHover(*lower, 4, 6);
    CHECK(h.found && Has(h.text, "Adds a numeric column."));
    h = AdaLspHover(*lower, 2, 9);
    CHECK(h.found && Has(h.text, "A handle to a frame."));
    // Predefined.
    pos = Find(lines, "Put_Line (\"rows\"");
    h = AdaLspHover(*doc, pos.first, pos.second + 1);
    CHECK(h.found && Has(h.text, "Writes Item and a line terminator"));
    // An attribute.
    pos = Find(lines, "Natural'Image", 0, 9);
    h = AdaLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "as a String"));
    // A body's declaration shows its spec's doc.
    const auto blines = L(ReadFile(kBody));
    const auto body = AdaLspAnalyze(blines, kBody);
    pos = Find(blines, "function Nrows", 0, 9);
    h = AdaLspHover(*body, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "The number of rows."));
}

void TestSignatureHelp() {
    AdaLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = AdaLspAnalyze(lines, kExample);
    // `F.Add_Column (` drops Self.
    auto pos = Find(lines, "F.Add_Column (\"x\", ", 0, 19);
    auto sh = AdaLspSignatureAt(*doc, pos.first, pos.second);
    CHECK(sh.found && sh.label == "Add_Column (Name : String; Values : Long_Float_Vector)");
    CHECK(sh.active_param == 1 && sh.params.size() == 2);
    // A plain call keeps every parameter.
    const auto plain = AdaLspAnalyze(L("with Mini; use Mini;\nprocedure Q is\n   F : Frame;\nbegin\n   Free (\nend Q;\n"),
                                     kFixtures + "/q.adb");
    sh = AdaLspSignatureAt(*plain, 4, 9);
    CHECK(sh.found && Has(sh.label, "Free (Self : in out Frame)") && sh.active_param == 0);
    // Named association.
    const auto named = AdaLspAnalyze(
        L("with Mini; use Mini;\nprocedure Q is\n   F : Frame;\nbegin\n   F.Add_Column (Values => \nend Q;\n"),
        kFixtures + "/q.adb");
    sh = AdaLspSignatureAt(*named, 4, 28);
    CHECK(sh.found && sh.active_param == 1);
}

void TestDefinitionReferencesRename() {
    AdaLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = AdaLspAnalyze(lines, kExample);
    // A call goes to the spec.
    auto pos = Find(lines, "F.Add_Column", 0, 3);
    auto defs = AdaLspDefinition(*doc, pos.first, pos.second);
    CHECK(!defs.empty() && Has(defs[0].path, "mini.ads"));
    // A local.
    pos = Find(lines, "Total := Total", 0, 10);
    defs = AdaLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && defs[0].path.empty() && defs[0].range.line == Find(lines, "Total : Long_Float").first);
    // Spec <-> body.
    const auto slines = L(ReadFile(kSpec));
    const auto spec = AdaLspAnalyze(slines, kSpec);
    pos = Find(slines, "function Nrows", 0, 10);
    defs = AdaLspDefinition(*spec, pos.first, pos.second);
    CHECK(defs.size() == 1 && Has(defs[0].path, "mini.adb"));
    const auto blines = L(ReadFile(kBody));
    CHECK(defs[0].range.line == Find(blines, "function Nrows").first);
    const auto body = AdaLspAnalyze(blines, kBody);
    pos = Find(blines, "function Nrows", 0, 10);
    defs = AdaLspDefinition(*body, pos.first, pos.second);
    CHECK(defs.size() == 1 && Has(defs[0].path, "mini.ads") && defs[0].range.line == Find(slines, "function Nrows").first);
    // Overloaded spec <-> body pairs by parameter profile.
    pos = Find(slines, "function Column (Self : Frame_Record; Index", 0, 10);
    defs = AdaLspDefinition(*spec, pos.first, pos.second);
    CHECK(defs.size() == 1 && defs[0].range.line == Find(blines, "function Column (Self : Frame_Record; Index").first);
    // A package spec <-> body.
    pos = Find(slines, "package Mini", 0, 9);
    defs = AdaLspDefinition(*spec, pos.first, pos.second);
    CHECK(defs.size() == 1 && Has(defs[0].path, "mini.adb"));
    // References: the local Total (case-insensitive).
    const auto src = AdaLspAnalyze(L("procedure Q is\n   Total : Integer := 0;\nbegin\n   TOTAL := total + 1;\nend Q;\n"));
    auto refs = AdaLspReferences(*src, 1, 4);
    CHECK(refs.size() == 3 && refs[0].is_definition && !refs[1].is_definition);
    // Rename: the local everywhere, with the new spelling.
    std::string error;
    auto edits = AdaLspRename(*src, 3, 4, "Sum", &error);
    CHECK(error.empty() && edits.size() == 3 && edits[1].new_text == "Sum");
    edits = AdaLspRename(*src, 3, 4, "begin", &error);
    CHECK(!error.empty() && edits.empty());
    edits = AdaLspRename(*src, 3, 4, "Bad__Name", &error);
    CHECK(!error.empty());
    // A name declared in the binding is not renamed from a client.
    pos = Find(lines, "F.Add_Column", 0, 3);
    CHECK(!AdaLspPrepareRename(*doc, pos.first, pos.second).found);
    pos = Find(lines, "Total := Total", 0, 1);
    CHECK(AdaLspPrepareRename(*doc, pos.first, pos.second).found);
    // Same-named locals in different subprograms stay apart.
    const auto two = AdaLspAnalyze(L("package body P is\n   procedure A is\n      N : Integer := 1;\n   begin\n      N := N + 1;\n"
                                     "   end A;\n   procedure B is\n      N : Integer := 2;\n   begin\n      N := 0;\n   end B;\nend P;\n"));
    refs = AdaLspReferences(*two, 4, 6);
    CHECK(refs.size() == 3);
    for (const auto &r : refs) CHECK(r.range.line >= 2 && r.range.line <= 4);
}

void TestLargeFile() {
    std::string src = "package Big is\n";
    for (int i = 0; i < 3000; i++) {
        const std::string n = std::to_string(i);
        src += "   type T" + n + " is tagged record\n      F : Integer;\n   end record;\n   --  Type " + n +
               ".\n   function Op" + n + " (Self : T" + n + "; A : Integer) return Integer;\n   --  Op.\n";
    }
    src += "end Big;\n";
    const auto lines = L(src);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = AdaLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("ada_lsp_test: analysed a %zu-line file in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(AdaLspSymbols(*doc).size() == 9001);
    CHECK(ms < 3000);
}

void TestRealDatamunge() {
    const char *env = std::getenv("MEP_ADA_DATAMUNGE");
    const char *home = std::getenv("HOME");
    const std::string dir = env ? env : std::string(home ? home : "") + "/projects/datamunge/src/datamungeada/ada";
    const std::string spec = dir + "/datamunge.ads";
    if (!std::filesystem::exists(spec)) {
        std::printf("ada_lsp_test: no datamunge binding at %s, skipped\n", spec.c_str());
        return;
    }
    ::setenv("MEP_ADA_LINT", "0", 1);
    ::setenv("MEP_ADA_PATH", dir.c_str(), 1);
    auto t0 = std::chrono::steady_clock::now();
    AdaLspSetWorkspace({});
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("ada_lsp_test: indexed datamunge's binding (datamunge.ads + .adb, %zu declarations) in %lld ms\n",
                AdaLspIndexSize(), static_cast<long long>(ms));
    CHECK(AdaLspIndexSize() > 4000);
    CHECK(ms < 3000);
    const std::string nrows = AdaLspDocFor("Data_Frame_Record.Nrows", nullptr);
    std::printf("--- datamunge --doc Data_Frame_Record.Nrows ---\n%s\n", nrows.c_str());
    CHECK(Has(nrows, "function Nrows (Self : Data_Frame_Record) return Long_Long_Integer"));
    CHECK(Has(nrows, "datamunge::DataFrame::nrows"));
    const std::string iris = AdaLspDocFor("Datamunge.Data.Iris", nullptr);
    CHECK(Has(iris, "function Iris return Data_Frame") && Has(iris, "Edgar Anderson"));
    CHECK(Has(AdaLspDocFor("data_frame_record.add_string_column", nullptr), "Add_String_Column"));
    // The binding itself as an open document.
    for (const std::string &f : {spec, dir + "/datamunge.adb"}) {
        const auto blines = L(ReadFile(f));
        t0 = std::chrono::steady_clock::now();
        const auto bdoc = AdaLspAnalyze(blines, f);
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        std::printf("ada_lsp_test: analysed %s (%zu lines) in %lld ms\n",
                    std::filesystem::path(f).filename().string().c_str(), blines.size(), static_cast<long long>(ms));
        CHECK(AdaLspDiagnostics(*bdoc).empty());
    }
    // The examples: clean, and hover, completion and definition on datamunge calls.
    const std::filesystem::path examples =
        std::filesystem::path(dir).parent_path().parent_path().parent_path() / "examples" / "ada";
    AdaLspSetWorkspace({examples.string()});
    int files = 0;
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator(examples, ec)) {
        const std::string ext = e.path().extension().string();
        if (ext != ".adb" && ext != ".ads") continue;
        const auto lines = L(ReadFile(e.path().string()));
        const auto doc = AdaLspAnalyze(lines, e.path().string());
        const auto diags = AdaLspDiagnostics(*doc);
        for (const auto &d : diags) std::fprintf(stderr, "%s\n", AdaLspFormatDiagnostic(e.path().string(), d).c_str());
        CHECK(diags.empty());
        files++;
        if (e.path().filename() == "dataframe_ex.adb") {
            t0 = std::chrono::steady_clock::now();
            const auto pos = Find(lines, "Sales.Add_String_Column", 0, 6);
            const auto h = AdaLspHover(*doc, pos.first, pos.second);
            ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            std::printf("ada_lsp_test: hover on Sales.Add_String_Column in dataframe_ex.adb in %lld ms\n",
                        static_cast<long long>(ms));
            std::printf("--- hover ---\n%s\n", h.text.c_str());
            CHECK(h.found && Has(h.text, "procedure Add_String_Column"));
            const auto items = AdaLspCompletions(*doc, pos.first, pos.second + 4);  // after `Sales.Add_`
            CHECK(HasLabel(items, "Add_String_Column") && HasLabel(items, "Add_Numeric_Column") &&
                  !HasLabel(items, "Nrows"));
            const auto all = AdaLspCompletions(*doc, pos.first, pos.second);  // after `Sales.`
            CHECK(HasLabel(all, "Nrows") && HasLabel(all, "Select_Kw") && all.size() > 50);
            const auto sh = AdaLspSignatureAt(*doc, pos.first, pos.second + 19);
            CHECK(sh.found && Has(sh.label, "Add_String_Column (") && !Has(sh.label, "Self"));
            const auto defs = AdaLspDefinition(*doc, pos.first, pos.second);
            CHECK(!defs.empty() && Has(defs[0].path, "datamunge.ads"));
            const auto shape = Find(lines, "Cleaned.Shape", 0, 8);
            CHECK(Has(AdaLspHover(*doc, shape.first, shape.second).text, "Shape"));
        }
    }
    std::printf("ada_lsp_test: %d datamunge examples parse clean\n", files);
    CHECK(files > 20);
    ::unsetenv("MEP_ADA_PATH");
    ::unsetenv("MEP_ADA_LINT");
}

void TestRobustness() {
    const std::vector<std::string> samples = {
        "", "package", "package P", "package P is", "package body", "package P is new", "procedure", "procedure P (",
        "procedure P (X :", "function F return", "function F (X : Integer) return Integer is (X", "type", "type T is",
        "type T is (", "type T is record", "type T is new", "type T (D : Integer) is record case D is when 1 => X :",
        "subtype S is", "task type T is entry E (", "protected type P is", "generic", "generic type T is private;",
        "separate (P)", "with", "with Ada.", "X.", "X'", "X'(", "'a", "\"abc", "--", "for X in", "declare",
        "begin end;", "end", "end;", "is", "F (A => ", "A := [", "A := (others =>", "return R : T do",
        "exception when E : others =>", "for X use record", "pragma", "entry E when", "accept E do", "select",
        "x.y.z.", "type A is access", "type A is access procedure (", "overriding procedure P", "private",
        "package P is private type T is null record; end P;", "procedure P is begin null; end P; procedure Q",
    };
    AdaLspSetWorkspace({kFixtures});
    for (const std::string &s : samples) {
        const auto lines = L(s);
        const auto doc = AdaLspAnalyze(lines);
        AdaLspDiagnostics(*doc);
        AdaLspSymbols(*doc);
        AdaLspFolds(*doc);
        AdaLspOutline(*doc);
        for (size_t l = 0; l < lines.size(); l++) {
            for (int c = 0; c <= static_cast<int>(lines[l].size()) + 1; c++) {
                AdaLspCompletions(*doc, static_cast<int>(l), c);
                AdaLspHover(*doc, static_cast<int>(l), c);
                AdaLspSignatureAt(*doc, static_cast<int>(l), c);
                AdaLspDefinition(*doc, static_cast<int>(l), c);
                AdaLspReferences(*doc, static_cast<int>(l), c);
                AdaLspPrepareRename(*doc, static_cast<int>(l), c);
            }
        }
        AdaLspDocFor(s, doc.get());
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
    TestLargeFile();
    TestRealDatamunge();
    TestRobustness();
    std::printf("ada_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
