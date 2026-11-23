// Windowless test for php_lsp.cpp -- the analysis half of mep's own PHP
// language server (`mep-php-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/php: a datamunge-shaped
// binding (lib/binding.php: braced, unindented namespaces, PHPDoc with
// Markdown) and a script using it (example.php).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "php_lsp.h"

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

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/php";
const std::string kExample = kFixtures + "/example.php";
const std::string kBinding = kFixtures + "/lib/binding.php";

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

bool HasLabel(const std::vector<PhpLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

void TestDiagnostics() {
    const auto clean = PhpLspAnalyze(L(ReadFile(kBinding)), kBinding);
    CHECK(PhpLspDiagnostics(*clean).empty());
    const auto ex = PhpLspAnalyze(L(ReadFile(kExample)), kExample);
    CHECK(PhpLspDiagnostics(*ex).empty());
    const auto broken = PhpLspAnalyze(L("<?php\nfunction f() {\n    $x = (1 + ;\n}\n"));
    const auto diags = PhpLspDiagnostics(*broken);
    CHECK(!diags.empty());
    CHECK(diags[0].severity == PhpLspSeverity::Error);
    CHECK(PhpLspDiagnosticFails(diags[0]));
    CHECK(Has(PhpLspFormatDiagnostic("m.php", diags[0]), "m.php:"));
    const auto missing = PhpLspAnalyze(L("<?php\nclass A {\n    public function f() {\n"));
    CHECK(!PhpLspDiagnostics(*missing).empty());
}

void TestSymbolsAndFolds() {
    const auto doc = PhpLspAnalyze(L(ReadFile(kBinding)), kBinding);
    const auto rows = PhpLspOutline(*doc);
    auto find = [&](const std::string &kind, const std::string &name) -> const PhpLspOutlineRow * {
        for (const auto &r : rows) {
            if (r.kind == kind && r.name == name) return &r;
        }
        return nullptr;
    };
    CHECK(find("namespace", "Datamunge"));
    CHECK(find("namespace", "Data") && find("namespace", "Data")->qualified == "Datamunge\\Data");
    const PhpLspOutlineRow *df = find("class", "DataFrame");
    CHECK(df && df->qualified == "Datamunge\\DataFrame");
    CHECK(df && Has(df->signature, "final class DataFrame extends NativeObject implements \\Stringable, Describable"));
    CHECK(df && df->summary == "A table of named, typed columns.");
    const PhpLspOutlineRow *sel = find("method", "select");
    CHECK(sel && sel->qualified == "Datamunge\\DataFrame::select");
    CHECK(sel && sel->signature == "public function select(array $selectedColumns): ?DataFrame");
    CHECK(sel && sel->depth == 1);
    CHECK(find("property", "$names"));
    CHECK(find("property", "$label"));  // promoted
    CHECK(find("const", "MAX_COLUMNS"));
    CHECK(find("case", "Float64"));
    CHECK(find("enum", "ColumnType"));
    CHECK(find("interface", "Describable"));
    CHECK(find("trait", "Counts"));
    CHECK(find("function", "read_csv") && find("function", "read_csv")->qualified == "Datamunge\\read_csv");
    CHECK(find("const", "VERSION"));
    CHECK(find("class", "Samples") && find("class", "Samples")->qualified == "Datamunge\\Data\\Samples");

    const auto syms = PhpLspSymbols(*doc);
    bool select_under_df = false;
    for (const auto &s : syms) {
        if (s.name == "select" && s.parent >= 0 && syms[static_cast<size_t>(s.parent)].name == "DataFrame") {
            select_under_df = true;
            CHECK(s.kind == PhpLspSymbolKind::Method);
        }
    }
    CHECK(select_under_df);

    const auto folds = PhpLspFolds(*doc);
    bool class_fold = false, comment_fold = false;
    const auto lines = L(ReadFile(kBinding));
    const int class_line = Find(lines, "final class DataFrame").first;
    for (const auto &f : folds) {
        if (f.start_line == class_line + 1) class_fold = true;  // the `{` line
        if (f.kind == "comment") comment_fold = true;
    }
    CHECK(class_fold);
    CHECK(comment_fold);
}

void TestDocs() {
    PhpLspSetWorkspace({kFixtures});
    CHECK(PhpLspIndexSize() > 20);
    std::string doc = PhpLspDocFor("DataFrame::select", nullptr);
    CHECK(Has(doc, "public function select(array $selectedColumns): ?DataFrame"));
    CHECK(Has(doc, "Keeps only the named columns."));
    CHECK(Has(doc, "`$selectedColumns` `list<string>`"));
    CHECK(Has(doc, "**Returns** `DataFrame|null`"));
    CHECK(PhpLspDocFor("DataFrame->select", nullptr) == doc);
    CHECK(PhpLspDocFor("\\Datamunge\\DataFrame::select()", nullptr) == doc);
    // Inherited through a trait.
    CHECK(Has(PhpLspDocFor("DataFrame::rowCount", nullptr), "The number of rows."));
    const std::string cls = PhpLspDocFor("Datamunge\\DataFrame", nullptr);
    CHECK(Has(cls, "```php\n$df = new DataFrame();"));  // a Markdown fence kept
    CHECK(Has(cls, "**Members**"));
    CHECK(Has(cls, "sortBy"));
    CHECK(!Has(cls, "secret"));
    CHECK(Has(PhpLspDocFor("read_csv", nullptr), "Reads a CSV file"));
    CHECK(PhpLspDocFor("NoSuchThing", nullptr).empty());
}

void TestHoverAndTypes() {
    PhpLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = PhpLspAnalyze(lines, kExample);
    // ->select( on a `new DataFrame()` variable.
    auto p = Find(lines, "->select", 0, 3);
    PhpLspHoverInfo h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found);
    CHECK(Has(h.text, "public function select(array $selectedColumns): ?DataFrame"));
    CHECK(Has(h.text, "Keeps only the named columns."));
    // A chained call through ?DataFrame.
    p = Find(lines, "->sortBy", 0, 3);
    h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Sorts the rows by a column."));
    // The class name in a use statement and after new.
    p = Find(lines, "new DataFrame", 0, 6);
    h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "A table of named, typed columns."));
    // A variable's type.
    p = Find(lines, "$top", 0, 1);
    h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Datamunge\\DataFrame"));
    // foreach over list<Column>.
    p = Find(lines, "->mean", 0, 3);
    h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "arithmetic mean"));
    // A static call through a use import, a function through `use function`.
    p = Find(lines, "Samples::iris", 0, 10);
    h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "The iris data set."));
    p = Find(lines, "read_csv('", 0, 2);
    h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "Reads a CSV file"));
    // A typed parameter.
    p = Find(lines, "$df->describe", 0, 6);
    h = PhpLspHover(*doc, p.first, p.second);
    CHECK(h.found && Has(h.text, "public function describe(): string"));
    // Nothing on a string.
    p = Find(lines, "'region'", 0, 2);
    CHECK(!PhpLspHover(*doc, p.first, p.second).found);
}

void TestCompletion() {
    PhpLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kExample));
    lines.push_back("$sales->");
    lines.push_back("$sales->so");
    lines.push_back("$iris->select(['a'])->");
    lines.push_back("DataFrame::");
    lines.push_back("$sa");
    lines.push_back("$other->");
    lines.push_back("$x = new Data");
    lines.push_back("ColumnType::");
    const int n = static_cast<int>(lines.size());
    const auto doc = PhpLspAnalyze(lines, kExample);
    auto items = PhpLspCompletions(*doc, n - 8, 8);
    CHECK(HasLabel(items, "select"));
    CHECK(HasLabel(items, "sortBy"));
    CHECK(HasLabel(items, "rowCount"));  // from the trait
    CHECK(HasLabel(items, "isValid"));   // from the parent
    CHECK(HasLabel(items, "names"));
    CHECK(!HasLabel(items, "secret"));
    CHECK(!HasLabel(items, "__construct"));
    CHECK(!HasLabel(items, "MAX_COLUMNS"));
    for (const auto &it : items) {
        if (it.label == "select") {
            CHECK(Has(it.documentation, "Keeps only the named columns."));
            CHECK(it.kind == PhpLspKind::Method);
            CHECK(it.replace_start == 8 && it.replace_end == 8);
        }
    }
    items = PhpLspCompletions(*doc, n - 7, 10);
    CHECK(HasLabel(items, "sortBy") && !HasLabel(items, "select"));
    CHECK(items.size() == 1 && items[0].replace_start == 8);
    items = PhpLspCompletions(*doc, n - 6, 22);
    CHECK(HasLabel(items, "sortBy"));
    items = PhpLspCompletions(*doc, n - 5, 11);
    CHECK(HasLabel(items, "fromCsv") && HasLabel(items, "MAX_COLUMNS") && HasLabel(items, "class"));
    CHECK(!HasLabel(items, "select"));
    items = PhpLspCompletions(*doc, n - 4, 3);
    CHECK(HasLabel(items, "$sales"));
    items = PhpLspCompletions(*doc, n - 3, 8);
    CHECK(HasLabel(items, "select"));  // through /** @var DataFrame $other */
    items = PhpLspCompletions(*doc, n - 2, 13);
    CHECK(HasLabel(items, "DataFrame"));
    items = PhpLspCompletions(*doc, n - 1, 12);
    CHECK(HasLabel(items, "Float64"));
    // Inside a method: $this-> sees private members.
    const auto inner = PhpLspAnalyze(L("<?php\nclass A {\n    private int $n = 0;\n    private function p(): void {}\n"
                                       "    public function f(): void {\n        $this->\n    }\n}\n"));
    items = PhpLspCompletions(*inner, 5, 15);
    CHECK(HasLabel(items, "n") && HasLabel(items, "p") && HasLabel(items, "f"));
}

void TestSignatureHelp() {
    PhpLspSetWorkspace({kFixtures});
    std::vector<std::string> lines = L(ReadFile(kExample));
    lines.push_back("$sales->sortBy('a', ");
    lines.push_back("$f = new DataFrame(");
    const int n = static_cast<int>(lines.size());
    const auto doc = PhpLspAnalyze(lines, kExample);
    PhpLspSignatureHelp sh = PhpLspSignatureAt(*doc, n - 2, 20);
    CHECK(sh.found);
    CHECK(sh.label == "sortBy(string $column, bool $ascending = true): DataFrame");
    CHECK(sh.params.size() == 2 && sh.active_param == 1);
    CHECK(Has(sh.documentation, "Ascending (the default)"));
    sh = PhpLspSignatureAt(*doc, n - 1, 19);
    CHECK(sh.found && Has(sh.label, "__construct(string $label = '')"));
}

void TestDefinitionReferencesRename() {
    PhpLspSetWorkspace({kFixtures});
    const auto lines = L(ReadFile(kExample));
    const auto doc = PhpLspAnalyze(lines, kExample);
    const auto blines = L(ReadFile(kBinding));
    auto p = Find(lines, "->select", 0, 3);
    auto defs = PhpLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty());
    CHECK(defs[0].path == std::filesystem::path(kBinding).lexically_normal().string());
    CHECK(defs[0].range.line == Find(blines, "function select").first);
    p = Find(lines, "use Datamunge\\DataFrame", 0, 15);
    defs = PhpLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].range.line == Find(blines, "final class DataFrame").first);
    // A local function and a variable.
    p = Find(lines, "summarize($top", 0, 2);
    defs = PhpLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].path.empty() && defs[0].range.line == Find(lines, "function summarize").first);
    p = Find(lines, "summarize($top", 0, 12);
    defs = PhpLspDefinition(*doc, p.first, p.second);
    CHECK(!defs.empty() && defs[0].range.line == Find(lines, "$top =").first);

    p = Find(lines, "$sales", 0, 1);
    const auto refs = PhpLspReferences(*doc, p.first, p.second);
    CHECK(refs.size() == 4);
    CHECK(refs[0].is_definition);
    std::string error;
    const auto edits = PhpLspRename(*doc, p.first, p.second, "revenue", &error);
    CHECK(error.empty() && edits.size() == 4 && edits[0].new_text == "$revenue");
    PhpLspRename(*doc, p.first, p.second, "9x", &error);
    CHECK(!error.empty());
    // $df is scoped to summarize().
    p = Find(lines, "$df->describe", 0, 1);
    CHECK(PhpLspReferences(*doc, p.first, p.second).size() == 2);
}

void TestFormatting() {
    std::string error;
    const auto edits = PhpLspFormat(L("<?php\nif ($a){\necho  1;\n}\n"), 4, &error);
    CHECK(error.empty());
    CHECK(edits.size() == 2);
    CHECK(edits[0].range.line == 1 && edits[0].new_text == "if ($a) {");
    CHECK(edits[1].new_text == "    echo 1;");
    const auto ranged = PhpLspFormat(L("<?php\nif ($a){\necho  1;\n}\n"), 4, &error, 2, 2);
    CHECK(ranged.size() == 1 && ranged[0].range.line == 2);
    CHECK(PhpLspFormat(L(ReadFile(kBinding)), 4, &error).empty() && error.empty());
    CHECK(PhpLspFormat(L(ReadFile(kExample)), 4, &error).empty() && error.empty());
    PhpLspFormat(L("<?php if ($a): ?>\n<b>x</b>\n<?php endif; ?>\n"), 4, &error);
    CHECK(!error.empty());
}

void TestLargeFile() {
    // A generated binding's shape, about 50k lines.
    std::string text = "<?php\n\nnamespace Big {\n\n";
    for (int c = 0; c < 400; c++) {
        text += "/**\n * Class " + std::to_string(c) + ".\n */\nclass C" + std::to_string(c) + "\n{\n";
        for (int m = 0; m < 12; m++) {
            text += "    /**\n     * Method " + std::to_string(m) + ".\n     *\n     * @param int $x The x.\n"
                    "     * @return C" + std::to_string(c) + "|null\n     */\n"
                    "    public function m" + std::to_string(m) + "(int $x): ?C" + std::to_string(c) + "\n    {\n"
                    "        return $this;\n    }\n\n";
        }
        text += "}\n\n";
    }
    text += "}\n";
    const auto lines = L(text);
    CHECK(lines.size() > 40000);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = PhpLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("php_lsp_test: analysed %zu lines in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(PhpLspOutline(*doc).size() == 1 + 400 * 13);
    CHECK(ms < 3000);
}

void TestRobustness() {
    // Nothing may crash on fragments, at every position.
    const std::vector<std::string> samples = {
        "", "<?php", "<?php\n$", "<?php\n$a->", "<?php\nclass", "<?php\nclass A extends", "<?php\nfunction (",
        "<?php\nuse A\\{B, C as D", "<?php\n$x = new", "<?php\n/** @param", "<?php\nnamespace A;\nclass B { use",
        "<html><?= $x ?></html>", "<?php\nenum E: string { case A = 'a'; }", "<?php\n$a?->b?->c(",
        "<?php\n#[Attr(1)]\nfinal readonly class X { public function __construct(public int $a, protected ?X $b) {} }",
    };
    for (const std::string &s : samples) {
        const auto lines = L(s);
        const auto doc = PhpLspAnalyze(lines);
        PhpLspDiagnostics(*doc);
        PhpLspSymbols(*doc);
        PhpLspFolds(*doc);
        PhpLspOutline(*doc);
        for (int l = 0; l < static_cast<int>(lines.size()); l++) {
            for (int c = 0; c <= static_cast<int>(lines[static_cast<size_t>(l)].size()) + 1; c++) {
                PhpLspCompletions(*doc, l, c);
                PhpLspHover(*doc, l, c);
                PhpLspSignatureAt(*doc, l, c);
                PhpLspDefinition(*doc, l, c);
                PhpLspReferences(*doc, l, c);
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
    TestHoverAndTypes();
    TestCompletion();
    TestSignatureHelp();
    TestDefinitionReferencesRename();
    TestFormatting();
    TestLargeFile();
    TestRobustness();
    std::printf("php_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
