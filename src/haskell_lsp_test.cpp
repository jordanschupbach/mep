// Windowless test for haskell_lsp.cpp -- the analysis half of mep's own Haskell
// language server (`mep-haskell-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/haskell: a datamunge-shaped
// binding (binding/Datamunge.hs over binding/Datamunge/Rosetta.hs, Haddock
// comments) and a program using it (example.hs). When datamunge's real
// generated binding is there (MEP_HASKELL_DATAMUNGE, default
// ~/projects/datamunge/src/datamungehaskell/haskell), it is indexed and timed
// too, and every example program next to it must lint clean.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "haskell_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/haskell";
const std::string kExample = kFixtures + "/example.hs";
const std::string kBinding = kFixtures + "/binding/Datamunge.hs";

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

bool HasLabel(const std::vector<HaskellLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

const HaskellLspCompletionItem *Item(const std::vector<HaskellLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return &it;
    }
    return nullptr;
}

std::string Labels(const std::vector<HaskellLspCompletionItem> &items) {
    std::string s;
    for (const auto &it : items) s += it.label + " ";
    return s;
}

void TestDiagnostics() {
    const auto ex = HaskellLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(HaskellLspDiagnostics(*ex).empty());
    const auto bind = HaskellLspAnalyze(L(ReadFile(kBinding)), kBinding);
    CHECK(HaskellLspDiagnostics(*bind).empty());
    const auto bad = HaskellLspAnalyze(L("module M where\n\nf :: Int -> Int\nf x = (x + \n\ng = 1\n"), "");
    const auto diags = HaskellLspDiagnostics(*bad);
    CHECK(!diags.empty());
    CHECK(diags[0].code == "syntax-error" || diags[0].code == "missing");
    CHECK(Has(HaskellLspFormatDiagnostic("m.hs", diags[0]), "m.hs:"));
    CHECK(HaskellLspDiagnosticFails(diags[0]));
}

void TestSymbolsAndFolds() {
    const auto doc = HaskellLspAnalyze(L(ReadFile(kBinding)), kBinding);
    std::string outline;
    for (const HaskellLspOutlineRow &r : HaskellLspOutline(*doc)) {
        outline += std::to_string(r.depth) + ":" + r.kind + ":" + r.name + "@" + std::to_string(r.line) + "\n";
    }
    std::printf("--- outline ---\n%s", outline.c_str());
    CHECK(Has(outline, "0:module:Datamunge@5\n"));
    CHECK(Has(outline, "1:data:MonomialOrder@26\n2:constructor:MonomialOrderLex@27\n2:constructor:MonomialOrderGrlex@28\n"));
    CHECK(Has(outline, "1:newtype:DataFrame@32\n2:constructor:DataFrame'@32\n"));
    CHECK(Has(outline, "1:class:IsDataFrame@35\n2:method:toDataFrame@37\n1:instance:IsDataFrame DataFrame@39\n"));
    CHECK(Has(outline, "1:data:Point@43\n2:constructor:Point@43\n3:field:pointX@44\n3:field:pointY@45\n"));
    CHECK(Has(outline, "1:function:newDataFrame@51\n1:function:dataFrameSelect@57\n1:function:dataFrameShape@65\n"));
    const auto syms = HaskellLspSymbols(*doc);
    CHECK(!syms.empty() && syms[0].kind == HaskellLspSymbolKind::Module);
    int lex = -1, order = -1, field = -1, point_con = -1;
    for (size_t i = 0; i < syms.size(); i++) {
        if (syms[i].name == "MonomialOrderLex") lex = static_cast<int>(i);
        if (syms[i].name == "MonomialOrder") order = static_cast<int>(i);
        if (syms[i].name == "pointX") field = static_cast<int>(i);
        if (syms[i].name == "Point" && syms[i].kind == HaskellLspSymbolKind::EnumMember) point_con = static_cast<int>(i);
    }
    CHECK(lex >= 0 && syms[static_cast<size_t>(lex)].parent == order);
    CHECK(field >= 0 && syms[static_cast<size_t>(field)].parent == point_con);
    bool export_fold = false, sig_fold = false, comment_fold = false;
    for (const HaskellLspFold &f : HaskellLspFolds(*doc)) {
        export_fold = export_fold || (f.start_line == 6 && f.end_line == 18);
        sig_fold = sig_fold || (f.start_line == 57 && f.end_line == 61);
        comment_fold = comment_fold || (f.kind == "comment" && f.start_line == 54 && f.end_line == 56);
    }
    CHECK(export_fold);
    CHECK(sig_fold);
    CHECK(comment_fold);
}

void TestHaddock() {
    const std::string md = HaskellLspHaddockToMarkdown(
        "Keeps 'P.IO' actions, @x \\* y@ and /emphasis/ or __bold__; see \"Data.Map\".\n\n"
        ">>> f 1\n2\n\n> code line\n\n* item one\n* item two\n\nC++: @std::vector\\<std::string\\> & selected\\_columns@");
    std::printf("--- haddock ---\n%s\n", md.c_str());
    CHECK(Has(md, "Keeps `P.IO` actions, `x * y` and *emphasis* or **bold**; see `Data.Map`."));
    CHECK(Has(md, "```haskell\n>>> f 1\n2\n```"));
    CHECK(Has(md, "```haskell\ncode line\n```"));
    CHECK(Has(md, "- item one\n- item two"));
    CHECK(Has(md, "`std::vector<std::string> & selected_columns`"));
}

void TestDocs() {
    HaskellLspSetWorkspace({kFixtures});
    CHECK(HaskellLspIndexSize() > 20);
    const std::string sel = HaskellLspDocFor("dataFrameSelect", nullptr);
    std::printf("--- doc dataFrameSelect ---\n%s\n", sel.c_str());
    CHECK(Has(sel, "```haskell\ndataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame\n```"));
    CHECK(Has(sel, "Keeps the named columns."));
    CHECK(Has(sel, "`DataFrame * datamunge::DataFrame::select(const std::vector<std::string> & selected_columns) const`"));
    CHECK(Has(sel, "- `a` — the object\n- `[P.String]` — the columns to keep"));
    CHECK(Has(sel, "*Datamunge*"));
    CHECK(HaskellLspDocFor("Datamunge.dataFrameSelect", nullptr) == sel);
    const std::string order = HaskellLspDocFor("MonomialOrder", nullptr);
    CHECK(Has(order, "data MonomialOrder"));
    CHECK(Has(order, "- `MonomialOrderLex` — C++ `Lex` (0)."));
    CHECK(Has(HaskellLspDocFor("pointX", nullptr), "the x coordinate"));
    CHECK(Has(HaskellLspDocFor("Datamunge", nullptr), "Haskell bindings to the C++ library datamunge"));
    // Re-exported through Datamunge's export list from Datamunge.Rosetta.
    CHECK(Has(HaskellLspDocFor("Datamunge.closeObject", nullptr), "Releases the C++ object now"));
    // The library.
    CHECK(Has(HaskellLspDocFor("foldr", nullptr), "foldr :: "));
    CHECK(Has(HaskellLspDocFor("Data.Map.Strict.insertWith", nullptr), "Insert with a function"));
    CHECK(Has(HaskellLspDocFor("putStrLn", nullptr), "adds a newline character"));
    CHECK(HaskellLspDocFor("noSuchThing", nullptr).empty());
    // A {-| -} block, and `-- |` before a GADT-free record's field.
    const auto blk = HaskellLspAnalyze(L("module B where\n{-| Block doc.\n\n    Second paragraph.\n-}\nfoo :: Int\nfoo = 1\n"), "");
    const std::string foo = HaskellLspDocFor("foo", blk.get());
    CHECK(Has(foo, "Block doc.\n\nSecond paragraph."));
    // Sub-modules after a module prefix.
    const auto sub = HaskellLspAnalyze(L("import qualified Data.Map.Strict as M\nx = Data."), "");
    CHECK(HasLabel(HaskellLspCompletions(*sub, 1, 9), "Map"));
}

void TestCompletion() {
    HaskellLspSetWorkspace({kFixtures});
    auto lines = L(ReadFile(kExample));
    auto doc = HaskellLspAnalyze(lines, kExample);
    // `DM.`: the module's names, re-exports included.
    auto pos = Find(lines, "DM.dataFrameShape", 0, 3);
    auto items = HaskellLspCompletions(*doc, pos.first, pos.second);
    if (!HasLabel(items, "dataFrameShape")) std::fprintf(stderr, "got: %s\n", Labels(items).c_str());
    CHECK(HasLabel(items, "dataFrameShape") && HasLabel(items, "newDataFrame") && HasLabel(items, "MonomialOrderLex"));
    CHECK(HasLabel(items, "closeObject"));
    CHECK(!HasLabel(items, "main") && !HasLabel(items, "twice"));
    const HaskellLspCompletionItem *it = Item(items, "dataFrameSelect");
    CHECK(it && Has(it->detail, "dataFrameSelect :: IsDataFrame a") && Has(it->documentation, "Keeps the named columns."));
    CHECK(it && it->replace_start == pos.second && it->replace_end == pos.second);
    // With a prefix: `DM.data|`.
    items = HaskellLspCompletions(*doc, pos.first, pos.second + 4);
    CHECK(HasLabel(items, "dataFrameShape") && !HasLabel(items, "newDataFrame"));
    // `M.`: the library module.
    pos = Find(lines, "M.fromList", 0, 2);
    items = HaskellLspCompletions(*doc, pos.first, pos.second + 4);
    CHECK(HasLabel(items, "fromList") && HasLabel(items, "fromListWith") && !HasLabel(items, "foldr"));
    it = Item(items, "fromList");
    CHECK(it && Has(it->detail, "fromList :: Ord k => [(k, a)] -> Map k a"));
    // Unqualified: locals, the document, the unqualified import, the Prelude, keywords.
    pos = Find(lines, "print (twice", 0, 7);
    items = HaskellLspCompletions(*doc, pos.first, pos.second);
    CHECK(HasLabel(items, "frame") && HasLabel(items, "selected") && HasLabel(items, "total") && HasLabel(items, "counts"));
    CHECK(HasLabel(items, "twice") && HasLabel(items, "newDataFrame") && HasLabel(items, "putStrLn"));
    CHECK(HasLabel(items, "where") && HasLabel(items, "DM"));
    items = HaskellLspCompletions(*doc, pos.first, pos.second + 2);  // `tw`
    CHECK(HasLabel(items, "twice") && !HasLabel(items, "frame"));
    // A record field after `value.` (OverloadedRecordDot).
    auto doc2 = HaskellLspAnalyze(L("import Datamunge\nf p = p.po"), "");
    items = HaskellLspCompletions(*doc2, 1, 10);
    CHECK(HasLabel(items, "pointX") && HasLabel(items, "pointY"));
    // An import: module names.
    auto doc3 = HaskellLspAnalyze(L("import Data.Ma"), "");
    items = HaskellLspCompletions(*doc3, 0, 14);
    CHECK(HasLabel(items, "Data.Map.Strict") && !HasLabel(items, "Data.List"));
    auto doc4 = HaskellLspAnalyze(L("import qualified Datam"), "");
    items = HaskellLspCompletions(*doc4, 0, 22);
    CHECK(HasLabel(items, "Datamunge") && HasLabel(items, "Datamunge.Rosetta"));
    // In a string or comment: nothing.
    pos = Find(lines, "\"region\"", 0, 3);
    CHECK(HaskellLspCompletions(*doc, pos.first, pos.second).empty());
}

void TestHover() {
    HaskellLspSetWorkspace({kFixtures});
    auto lines = L(ReadFile(kExample));
    auto doc = HaskellLspAnalyze(lines, kExample);
    auto pos = Find(lines, "dataFrameSelect frame", 0, 3);
    auto h = HaskellLspHover(*doc, pos.first, pos.second);
    std::printf("--- hover dataFrameSelect ---\n%s\n", h.text.c_str());
    CHECK(h.found && h.range.col == pos.second - 3);
    CHECK(Has(h.text, "dataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame"));
    CHECK(Has(h.text, "Keeps the named columns.") && Has(h.text, "the object"));
    // Qualified through an alias.
    pos = Find(lines, "DM.dataFrameShape", 0, 5);
    h = HaskellLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "dataFrameShape :: IsDataFrame a => a -> P.IO [P.Int]") && Has(h.text, "rows and columns"));
    // On the qualifier: the module.
    pos = Find(lines, "DM.dataFrameShape", 0, 1);
    h = HaskellLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "module Datamunge") && h.range.end_col - h.range.col == 2);
    // The library.
    pos = Find(lines, "M.fromList", 0, 4);
    h = HaskellLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "fromList :: Ord k => [(k, a)] -> Map k a") && Has(h.text, "*Data.Map.Strict*"));
    pos = Find(lines, "putStrLn", 0, 2);
    h = HaskellLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "putStrLn :: String -> IO ()") && Has(h.text, "*Prelude*"));
    // A local and a local function.
    pos = Find(lines, "dataFrameSelect frame", 0, 17);
    h = HaskellLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "```haskell\nframe\n```") && Has(h.text, "Local binding (line 14)"));
    // The import's module.
    pos = Find(lines, "import Datamunge", 0, 8);
    h = HaskellLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "Every function is an `P.IO` action calling C++."));
    // A document declaration and its Haddock.
    pos = Find(lines, "twice total", 0, 1);
    h = HaskellLspHover(*doc, pos.first, pos.second);
    CHECK(h.found && Has(h.text, "twice :: Int -> Int") && Has(h.text, "Twice the input."));
    // Keywords and literals: nothing.
    pos = Find(lines, "case shape", 0, 1);
    CHECK(!HaskellLspHover(*doc, pos.first, pos.second).found);
}

void TestSignatureHelp() {
    HaskellLspSetWorkspace({kFixtures});
    auto lines = L("import Datamunge\nimport qualified Data.Map.Strict as M\nmain = do\n  f <- newDataFrame\n"
                   "  s <- dataFrameSelect f \n  print (M.insertWith (+) 1 \n  x <- dataFrameSelect");
    auto doc = HaskellLspAnalyze(lines, "");
    auto sh = HaskellLspSignatureAt(*doc, 4, static_cast<int>(lines[4].size()));
    CHECK(sh.found);
    CHECK(sh.label == "dataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame");
    CHECK(sh.params.size() == 2 && sh.active_param == 1);
    CHECK(sh.label.substr(static_cast<size_t>(sh.params[1].start), static_cast<size_t>(sh.params[1].end - sh.params[1].start)) == "[P.String]");
    CHECK(sh.params[0].doc == "the object" && sh.params[1].doc == "the columns to keep");
    CHECK(Has(sh.documentation, "Keeps the named columns."));
    // Touching the argument still being typed: that argument.
    sh = HaskellLspSignatureAt(*doc, 4, static_cast<int>(lines[4].size()) - 1);
    CHECK(sh.found && sh.active_param == 0);
    // A library function inside parentheses.
    sh = HaskellLspSignatureAt(*doc, 5, static_cast<int>(lines[5].size()));
    CHECK(sh.found && Has(sh.label, "insertWith :: Ord k => (a -> a -> a) -> k -> a -> Map k a -> Map k a"));
    CHECK(sh.active_param == 2 && sh.params.size() == 4);
    CHECK(sh.label.substr(static_cast<size_t>(sh.params[2].start), 1) == "a");
    // Still typing the name: none.
    CHECK(!HaskellLspSignatureAt(*doc, 6, static_cast<int>(lines[6].size())).found);
}

void TestDefinitionReferencesRename() {
    HaskellLspSetWorkspace({kFixtures});
    auto lines = L(ReadFile(kExample));
    auto doc = HaskellLspAnalyze(lines, kExample);
    auto pos = Find(lines, "dataFrameSelect frame", 0, 2);
    auto defs = HaskellLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && std::filesystem::path(defs[0].path).filename() == "Datamunge.hs");
    CHECK(defs[0].range.line == 57);
    // Into Datamunge.Rosetta through the alias in the binding... and the module of an import.
    pos = Find(lines, "import qualified Datamunge as DM", 0, 18);
    defs = HaskellLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && std::filesystem::path(defs[0].path).filename() == "Datamunge.hs" && defs[0].range.line == 5);
    // A local.
    pos = Find(lines, "sum shape", 0, 5);
    defs = HaskellLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && defs[0].path.empty() && defs[0].range.line == 15 && defs[0].range.col == 2);
    // The signature -> the equation; a use -> the signature.
    pos = Find(lines, "twice ::", 0, 1);
    defs = HaskellLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && defs[0].range.line == 9);
    pos = Find(lines, "twice total", 0, 1);
    defs = HaskellLspDefinition(*doc, pos.first, pos.second);
    CHECK(defs.size() == 1 && defs[0].range.line == 8);
    // References: the signature, the equation and the use.
    auto refs = HaskellLspReferences(*doc, pos.first, pos.second);
    CHECK(refs.size() == 3);
    int defs_n = 0;
    for (const auto &r : refs) defs_n += r.is_definition ? 1 : 0;
    CHECK(defs_n == 2);
    // A local's references stay in its declaration.
    pos = Find(lines, "shape <-", 0, 1);
    refs = HaskellLspReferences(*doc, pos.first, pos.second);
    CHECK(refs.size() == 4);
    // Rename.
    std::string error;
    auto edits = HaskellLspRename(*doc, pos.first, pos.second, "dims", &error);
    CHECK(error.empty() && edits.size() == 4);
    edits = HaskellLspRename(*doc, pos.first, pos.second, "Dims", &error);
    CHECK(!error.empty() && edits.empty());
    pos = Find(lines, "dataFrameSelect frame", 0, 2);
    CHECK(!HaskellLspPrepareRename(*doc, pos.first, pos.second).found);  // the binding's
    pos = Find(lines, "twice n", 0, 1);
    CHECK(HaskellLspPrepareRename(*doc, pos.first, pos.second).found);
    edits = HaskellLspRename(*doc, pos.first, pos.second, "double", &error);
    CHECK(error.empty() && edits.size() == 3);
}

void TestWorkspaceScan() {
    // MEP_HASKELL_PATH adds roots; build output and hidden directories are skipped.
    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / ("mep-haskell-lsp-test-" + std::to_string(getpid()));
    std::filesystem::create_directories(tmp / "src");
    std::filesystem::create_directories(tmp / "dist-newstyle");
    std::filesystem::create_directories(tmp / ".stack-work");
    std::ofstream(tmp / "src" / "Lib.hs") << "module Lib where\n-- | Adds one.\naddOne :: Int -> Int\naddOne = (+ 1)\n";
    std::ofstream(tmp / "dist-newstyle" / "Gen.hs") << "module Gen where\nhidden1 = 1\n";
    std::ofstream(tmp / ".stack-work" / "Gen2.hs") << "module Gen2 where\nhidden2 = 1\n";
    ::setenv("MEP_HASKELL_PATH", tmp.string().c_str(), 1);
    HaskellLspSetWorkspace({});
    CHECK(Has(HaskellLspDocFor("addOne", nullptr), "Adds one."));
    CHECK(HaskellLspDocFor("hidden1", nullptr).empty() && HaskellLspDocFor("hidden2", nullptr).empty());
    // Re-indexing a saved file.
    std::ofstream(tmp / "src" / "Lib.hs") << "module Lib where\n-- | Adds two.\naddTwo :: Int -> Int\naddTwo = (+ 2)\n";
    HaskellLspIndexFile((tmp / "src" / "Lib.hs").string());
    CHECK(Has(HaskellLspDocFor("addTwo", nullptr), "Adds two.") && HaskellLspDocFor("addOne", nullptr).empty());
    ::unsetenv("MEP_HASKELL_PATH");
    std::filesystem::remove_all(tmp);
}

std::string BigModule(int classes) {
    std::string s = "{-# LANGUAGE NoImplicitPrelude #-}\n-- | A big generated module.\nmodule Big where\n\nimport qualified Prelude as P\n\n";
    for (int c = 0; c < classes; c++) {
        const std::string n = "Big" + std::to_string(c);
        s += "-- | The class " + n + ".\nnewtype " + n + " = " + n + "' P.Int\n\n";
        for (int m = 0; m < 20; m++) {
            const std::string f = "big" + std::to_string(c) + "M" + std::to_string(m);
            s += "-- | Calls C++ @big::m" + std::to_string(m) + "@.\n--\n-- C++: @" + n + " big::m" + std::to_string(m) +
                 "(double)@\n" + f + "\n  :: " + n + "  -- ^ the object\n  -> P.Double\n  -> P.IO " + n + "\n" + f +
                 " _self _x1 = P.return _self\n\n";
        }
    }
    return s;
}

void TestLargeFile() {
    // A generated binding the size of datamunge's Datamunge.hs (~60k lines): analysis stays fast.
    const std::string text = BigModule(400);
    const auto lines = L(text);
    CHECK(lines.size() > 60000);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = HaskellLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("haskell_lsp_test: analysed %zu synthetic lines in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(ms < 4000);
    CHECK(HaskellLspDiagnostics(*doc).empty());
    CHECK(Has(HaskellLspDocFor("big399M19", doc.get()), "big::m19"));
    const auto pos = Find(lines, "P.return _self", 7999, 9);
    const auto t1 = std::chrono::steady_clock::now();
    HaskellLspHover(*doc, pos.first, pos.second);
    HaskellLspCompletions(*doc, pos.first, pos.second);
    HaskellLspSignatureAt(*doc, pos.first, pos.second);
    const auto ms2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    std::printf("haskell_lsp_test: hover+completion+signature help in it: %lld ms\n", static_cast<long long>(ms2));
    CHECK(ms2 < 800);
}

// datamunge's real generated binding and examples, when present.
void TestRealDatamunge() {
    const char *env = std::getenv("MEP_HASKELL_DATAMUNGE");
    const char *home = std::getenv("HOME");
    const std::string dir = env ? env : std::string(home ? home : "") + "/projects/datamunge/src/datamungehaskell/haskell";
    const std::string binding = dir + "/Datamunge.hs";
    if (!std::filesystem::exists(binding)) {
        std::printf("haskell_lsp_test: no datamunge binding at %s, skipped\n", binding.c_str());
        return;
    }
    ::setenv("MEP_HASKELL_PATH", dir.c_str(), 1);
    auto t0 = std::chrono::steady_clock::now();
    HaskellLspSetWorkspace({});
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("haskell_lsp_test: indexed datamunge's binding (%zu declarations) in %lld ms\n", HaskellLspIndexSize(),
                static_cast<long long>(ms));
    CHECK(HaskellLspIndexSize() > 5000);
    CHECK(ms < 3000);
    const std::string sel = HaskellLspDocFor("dataFrameSelect", nullptr);
    std::printf("--- datamunge --doc dataFrameSelect ---\n%s\n", sel.c_str());
    CHECK(Has(sel, "dataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame"));
    CHECK(Has(sel, "`DataFrame * datamunge::DataFrame::select(const std::vector<std::string> & selected_columns) const`"));
    CHECK(Has(HaskellLspDocFor("MonomialOrder", nullptr), "MonomialOrderGrevlex"));
    CHECK(Has(HaskellLspDocFor("Datamunge.closeObject", nullptr), "closeObject"));
    // The binding itself as an open document.
    const auto blines = L(ReadFile(binding));
    t0 = std::chrono::steady_clock::now();
    const auto bdoc = HaskellLspAnalyze(blines, binding);
    ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("haskell_lsp_test: analysed datamunge's Datamunge.hs (%zu lines) in %lld ms\n", blines.size(),
                static_cast<long long>(ms));
    CHECK(HaskellLspDiagnostics(*bdoc).empty());
    // The examples: clean, and hover on a datamunge call shows its documentation.
    const std::filesystem::path examples = std::filesystem::path(dir).parent_path().parent_path().parent_path() / "examples" / "haskell";
    int files = 0;
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator(examples, ec)) {
        if (e.path().extension() != ".hs") continue;
        const auto lines = L(ReadFile(e.path().string()));
        const auto doc = HaskellLspAnalyze(lines, e.path().string());
        const auto diags = HaskellLspDiagnostics(*doc);
        for (const auto &d : diags) std::fprintf(stderr, "%s\n", HaskellLspFormatDiagnostic(e.path().string(), d).c_str());
        CHECK(diags.empty());
        files++;
        if (e.path().filename() == "dataframe_ex.hs") {
            const auto pos = Find(lines, "dataFrameSelect cleaned", 0, 3);
            const auto h = HaskellLspHover(*doc, pos.first, pos.second);
            CHECK(h.found && Has(h.text, "Calls C++ `datamunge::DataFrame::select`"));
            const auto sh = HaskellLspSignatureAt(*doc, pos.first, pos.second + 21);
            CHECK(sh.found && sh.active_param == 1);
            auto items = HaskellLspCompletions(*doc, pos.first, pos.second + 3);
            CHECK(HasLabel(items, "dataFrameSelect") && HasLabel(items, "dataFrameSelectEncoded"));
        }
    }
    std::printf("haskell_lsp_test: %d datamunge examples lint clean\n", files);
    ::unsetenv("MEP_HASKELL_PATH");
}

void TestRobustness() {
    const std::vector<std::string> samples = {
        "", "module", "import", "import qualified", "data", "data T =", "data T = A |", "class", "instance X where",
        "f ::", "f x =", "f x | ", "where", "let", "\\x ->", "case x of", "M.", "x.", "{-", "{- {- -}", "\"abc",
        "'a", "(", ")", "[x | x <-", "f = do\n  x <-\n", "type family F a where", "data G where\n  C :: Int -> G",
        "pattern P :: Int", "foreign import ccall \"x\" x :: Int", "#if 1\nx = 1\n#endif", "f `op` g = 1",
        "(<+>) :: a", "x <+> y = x", "data R = R { a :: Int, b :: Int }", "newtype N = N { unN :: Int }",
        "{-# LANGUAGE GADTs #-}", "main = print $ map (\\x -> x) [1..]", "f = \\case\n  Just x -> x",
    };
    HaskellLspSetWorkspace({kFixtures});
    for (const std::string &s : samples) {
        const auto lines = L(s);
        const auto doc = HaskellLspAnalyze(lines, "");
        HaskellLspDiagnostics(*doc);
        HaskellLspSymbols(*doc);
        HaskellLspFolds(*doc);
        HaskellLspOutline(*doc);
        for (size_t l = 0; l < lines.size(); l++) {
            for (int c = 0; c <= static_cast<int>(lines[l].size()) + 1; c++) {
                HaskellLspCompletions(*doc, static_cast<int>(l), c);
                HaskellLspHover(*doc, static_cast<int>(l), c);
                HaskellLspSignatureAt(*doc, static_cast<int>(l), c);
                HaskellLspDefinition(*doc, static_cast<int>(l), c);
                HaskellLspReferences(*doc, static_cast<int>(l), c);
                HaskellLspPrepareRename(*doc, static_cast<int>(l), c);
            }
        }
    }
    CHECK(true);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestDiagnostics();
    TestSymbolsAndFolds();
    TestHaddock();
    TestDocs();
    TestCompletion();
    TestHover();
    TestSignatureHelp();
    TestDefinitionReferencesRename();
    TestWorkspaceScan();
    TestLargeFile();
    TestRealDatamunge();
    TestRobustness();
    std::printf("haskell_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
