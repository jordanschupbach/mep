// Tests for the PHP language server's C analysis API.
#include "php_lsp_document.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/thread.h"

static int g_checks;

static void check(bool ok, const char *expr, int line) {
    ++g_checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static const char kFixtures[] = MEP_SOURCE_DIR "/test/fixtures/php";
static const char kExample[] = MEP_SOURCE_DIR "/test/fixtures/php/example.php";
static const char kBinding[] = MEP_SOURCE_DIR "/test/fixtures/php/lib/binding.php";

static Str read_file(const char *path) {
    Str text = {0};
    if (!php_lsp_read_source(path, &text)) {
        fprintf(stderr, "cannot read fixture %s\n", path);
        abort();
    }
    return text;
}

static PhpLspDocument *fixture(const char *path) {
    Str text = read_file(path);
    PhpLspDocument *doc = php_lsp_document_from_text(str_view(&text), sv_from_cstr(path));
    str_free(&text);
    return doc;
}

static PhpLspDocument *source(const char *text) {
    return php_lsp_document_from_text(sv_from_cstr(text), SV_LIT(""));
}

static bool has(Str text, const char *needle) {
    return sv_find(str_view(&text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool has_and_free(Str text, const char *needle) {
    const bool found = has(text, needle);
    str_free(&text);
    return found;
}

static bool same_and_free(Str text, StrView expected) {
    const bool same = sv_eq(str_view(&text), expected);
    str_free(&text);
    return same;
}

static bool has_label(PhpCompletions items, const char *label) {
    for (size_t i = 0; i < items.len; ++i) {
        if (sv_eq_cstr(str_view(&items.items[i].label), label)) return true;
    }
    return false;
}

static const PhpOutline *find_row(const PhpOutline *rows, size_t count, const char *kind, const char *name) {
    for (size_t i = 0; i < count; ++i) {
        if (!strcmp(rows[i].kind, kind) && sv_eq_cstr(str_view(&rows[i].name), name)) return &rows[i];
    }
    return NULL;
}

typedef struct { int line, col; } Cursor;

static Cursor find_cursor(const PhpLspDocument *doc, const char *needle, int nth, int delta) {
    const StrView word = sv_from_cstr(needle);
    for (size_t i = 0; i < doc->line_count; ++i) {
        const StrView line = doc->lines[i];
        for (size_t at = sv_find(line, word, 0); at != SV_NPOS; at = sv_find(line, word, at + 1)) {
            if (nth-- == 0) return (Cursor){(int)i, (int)at + delta};
        }
    }
    fprintf(stderr, "fixture has no %s\n", needle);
    abort();
}

static Str hover(const PhpLspDocument *doc, Cursor point) {
    PhpLspRange range;
    return php_lsp_document_hover(doc, point.line, point.col, &range);
}

static void workspace(void) {
    const StrView root = sv_from_cstr(kFixtures);
    php_lsp_index_set(&root, 1);
}

static Str documentation(const char *name) {
    return php_lsp_document_doc(NULL, sv_from_cstr(name));
}

static size_t diagnostic_count(const PhpLspDocument *doc) {
    PhpSyntaxDiagnostics diagnostics = php_lsp_document_diagnostics(doc);
    const size_t count = diagnostics.len;
    php_lsp_syntax_diagnostics_free(&diagnostics);
    return count;
}

static void test_diagnostics(void) {
    PhpLspDocument *clean = fixture(kBinding);
    CHECK(diagnostic_count(clean) == 0);
    php_lsp_document_free(clean);
    PhpLspDocument *ex = fixture(kExample);
    CHECK(diagnostic_count(ex) == 0);
    php_lsp_document_free(ex);
    PhpLspDocument *broken = source("<?php\nfunction f() {\n    $x = (1 + ;\n}\n");
    PhpSyntaxDiagnostics diags = php_lsp_document_diagnostics(broken);
    CHECK(diags.len != 0);
    CHECK(strcmp(diags.items[0].code, "php-lint") != 0);
    CHECK(php_lsp_diagnostic_fails(1));
    Str formatted = php_lsp_format_diagnostic(SV_LIT("m.php"), &diags.items[0].range, 1,
                                              sv_from_cstr(diags.items[0].code), str_view(&diags.items[0].message));
    CHECK(has(formatted, "m.php:"));
    str_free(&formatted);
    php_lsp_syntax_diagnostics_free(&diags);
    php_lsp_document_free(broken);
    PhpLspDocument *missing = source("<?php\nclass A {\n    public function f() {\n");
    CHECK(diagnostic_count(missing) != 0);
    php_lsp_document_free(missing);
}

static void test_symbols_and_folds(void) {
    PhpLspDocument *doc = fixture(kBinding);
    const size_t count = php_lsp_document_symbol_count(doc);
    PhpOutline *rows = xcalloc(count, sizeof *rows);
    for (size_t i = 0; i < count; ++i) php_lsp_document_outline_at(doc, i, &rows[i]);
    CHECK(find_row(rows, count, "namespace", "Datamunge"));
    CHECK(find_row(rows, count, "namespace", "Data") && sv_eq_cstr(find_row(rows, count, "namespace", "Data")->qualified, "Datamunge\\Data"));
    const PhpOutline *df = find_row(rows, count, "class", "DataFrame");
    CHECK(df && sv_eq_cstr(df->qualified, "Datamunge\\DataFrame"));
    CHECK(df && sv_find(df->signature, SV_LIT("final class DataFrame extends NativeObject implements \\Stringable, Describable"), 0) != SV_NPOS);
    CHECK(df && sv_eq_cstr(str_view(&df->summary), "A table of named, typed columns."));
    const PhpOutline *sel = find_row(rows, count, "method", "select");
    CHECK(sel && sv_eq_cstr(sel->qualified, "Datamunge\\DataFrame::select"));
    CHECK(sel && sv_eq_cstr(sel->signature, "public function select(array $selectedColumns): ?DataFrame"));
    CHECK(sel && sel->depth == 1);
    CHECK(find_row(rows, count, "property", "$names"));
    CHECK(find_row(rows, count, "property", "$label"));  // promoted
    CHECK(find_row(rows, count, "const", "MAX_COLUMNS"));
    CHECK(find_row(rows, count, "case", "Float64"));
    CHECK(find_row(rows, count, "enum", "ColumnType"));
    CHECK(find_row(rows, count, "interface", "Describable"));
    CHECK(find_row(rows, count, "trait", "Counts"));
    CHECK(find_row(rows, count, "function", "read_csv") && sv_eq_cstr(find_row(rows, count, "function", "read_csv")->qualified, "Datamunge\\read_csv"));
    CHECK(find_row(rows, count, "const", "VERSION"));
    CHECK(find_row(rows, count, "class", "Samples") && sv_eq_cstr(find_row(rows, count, "class", "Samples")->qualified, "Datamunge\\Data\\Samples"));

    bool select_under_df = false;
    for (size_t i = 0; i < count; ++i) {
        PhpSymbol symbol;
        php_lsp_document_symbol_at(doc, i, &symbol);
        if (sv_eq_cstr(str_view(&symbol.name), "select") && symbol.parent >= 0 &&
            (size_t)symbol.parent < count && sv_eq_cstr(str_view(&rows[symbol.parent].name), "DataFrame")) {
            select_under_df = true;
            CHECK(symbol.kind == 6);
        }
        str_free(&symbol.name);
        str_free(&symbol.detail);
    }
    CHECK(select_under_df);
    for (size_t i = 0; i < count; ++i) {
        str_free(&rows[i].name);
        str_free(&rows[i].summary);
    }
    free(rows);

    PhpSyntaxFolds folds = php_lsp_document_folds(doc);
    bool class_fold = false, comment_fold = false;
    const int class_line = find_cursor(doc, "final class DataFrame", 0, 0).line;
    for (size_t i = 0; i < folds.len; ++i) {
        const PhpSyntaxFold *fold = &folds.items[i];
        if (fold->start_line == class_line + 1) class_fold = true;
        if (strcmp(fold->kind, "comment") == 0) comment_fold = true;
    }
    CHECK(class_fold);
    CHECK(comment_fold);
    php_lsp_folds_free(&folds);
    php_lsp_document_free(doc);
}

static void test_docs(void) {
    workspace();
    CHECK(php_lsp_index_declaration_count() > 20);
    Str doc = documentation("DataFrame::select");
    CHECK(has(doc, "public function select(array $selectedColumns): ?DataFrame"));
    CHECK(has(doc, "Keeps only the named columns."));
    CHECK(has(doc, "`$selectedColumns` `list<string>`"));
    CHECK(has(doc, "**Returns** `DataFrame|null`"));
    CHECK(same_and_free(documentation("DataFrame->select"), str_view(&doc)));
    CHECK(same_and_free(documentation("\\Datamunge\\DataFrame::select()"), str_view(&doc)));
    // Inherited through a trait.
    CHECK(has_and_free(documentation("DataFrame::rowCount"), "The number of rows."));
    Str cls = documentation("Datamunge\\DataFrame");
    CHECK(has(cls, "```php\n$df = new DataFrame();"));  // a Markdown fence kept
    CHECK(has(cls, "**Members**"));
    CHECK(has(cls, "sortBy"));
    CHECK(!has(cls, "secret"));
    CHECK(has_and_free(documentation("read_csv"), "Reads a CSV file"));
    CHECK(same_and_free(documentation("NoSuchThing"), SV_LIT("")));
    str_free(&doc);
    str_free(&cls);
}

static void test_hover_and_types(void) {
    workspace();
    PhpLspDocument *doc = fixture(kExample);
    // ->select( on a `new DataFrame()` variable.
    Cursor p = find_cursor(doc, "->select", 0, 3);
    Str h = hover(doc, p);
    CHECK(h.len);
    CHECK(has(h, "public function select(array $selectedColumns): ?DataFrame"));
    CHECK(has(h, "Keeps only the named columns."));
    // A chained call through ?DataFrame.
    p = find_cursor(doc, "->sortBy", 0, 3);
    str_free(&h);
    h = hover(doc, p);
    CHECK(h.len && has(h, "Sorts the rows by a column."));
    // The class name in a use statement and after new.
    p = find_cursor(doc, "new DataFrame", 0, 6);
    str_free(&h);
    h = hover(doc, p);
    CHECK(h.len && has(h, "A table of named, typed columns."));
    // A variable's type.
    p = find_cursor(doc, "$top", 0, 1);
    str_free(&h);
    h = hover(doc, p);
    CHECK(h.len && has(h, "Datamunge\\DataFrame"));
    // foreach over list<Column>.
    p = find_cursor(doc, "->mean", 0, 3);
    str_free(&h);
    h = hover(doc, p);
    CHECK(h.len && has(h, "arithmetic mean"));
    // A static call through a use import, a function through `use function`.
    p = find_cursor(doc, "Samples::iris", 0, 10);
    str_free(&h);
    h = hover(doc, p);
    CHECK(h.len && has(h, "The iris data set."));
    p = find_cursor(doc, "read_csv('", 0, 2);
    str_free(&h);
    h = hover(doc, p);
    CHECK(h.len && has(h, "Reads a CSV file"));
    // A typed parameter.
    p = find_cursor(doc, "$df->describe", 0, 6);
    str_free(&h);
    h = hover(doc, p);
    CHECK(h.len && has(h, "public function describe(): string"));
    // Nothing on a string.
    p = find_cursor(doc, "'region'", 0, 2);
    CHECK(same_and_free(hover(doc, p), SV_LIT("")));
    str_free(&h);
    php_lsp_document_free(doc);
}

static void test_completion(void) {
    workspace();
    Str text = read_file(kExample);
    str_push(&text, '\n');
    str_append_cstr(&text, "$sales->\n");
    str_append_cstr(&text, "$sales->so\n");
    str_append_cstr(&text, "$iris->select(['a'])->\n");
    str_append_cstr(&text, "DataFrame::\n");
    str_append_cstr(&text, "$sa\n");
    str_append_cstr(&text, "$other->\n");
    str_append_cstr(&text, "$x = new Data\n");
    str_append_cstr(&text, "ColumnType::\n");
    PhpLspDocument *doc = php_lsp_document_from_text(str_view(&text), sv_from_cstr(kExample));
    const int n = (int)doc->line_count - 1;
    str_free(&text);
    PhpCompletions items = php_lsp_document_completions(doc, n - 8, 8);
    CHECK(has_label(items, "select"));
    CHECK(has_label(items, "sortBy"));
    CHECK(has_label(items, "rowCount"));  // from the trait
    CHECK(has_label(items, "isValid"));   // from the parent
    CHECK(has_label(items, "names"));
    CHECK(!has_label(items, "secret"));
    CHECK(!has_label(items, "__construct"));
    CHECK(!has_label(items, "MAX_COLUMNS"));
    for (size_t i = 0; i < items.len; ++i) {
        const PhpCompletion it = items.items[i];
        if (sv_eq_cstr(str_view(&it.label), "select")) {
            CHECK(has(it.documentation, "Keeps only the named columns."));
            CHECK(it.kind == 2);
            CHECK(it.replace_start == 8 && it.replace_end == 8);
        }
    }
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(doc, n - 7, 10);
    CHECK(has_label(items, "sortBy") && !has_label(items, "select"));
    CHECK(items.len == 1 && items.items[0].replace_start == 8);
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(doc, n - 6, 22);
    CHECK(has_label(items, "sortBy"));
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(doc, n - 5, 11);
    CHECK(has_label(items, "fromCsv") && has_label(items, "MAX_COLUMNS") && has_label(items, "class"));
    CHECK(!has_label(items, "select"));
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(doc, n - 4, 3);
    CHECK(has_label(items, "$sales"));
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(doc, n - 3, 8);
    CHECK(has_label(items, "select"));  // through /** @var DataFrame $other */
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(doc, n - 2, 13);
    CHECK(has_label(items, "DataFrame"));
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(doc, n - 1, 12);
    CHECK(has_label(items, "Float64"));
    // Inside a method: $this-> sees private members.
    PhpLspDocument *inner = source("<?php\nclass A {\n    private int $n = 0;\n    private function p(): void {}\n"
                                       "    public function f(): void {\n        $this->\n    }\n}\n");
    php_lsp_completions_free(&items);
    items = php_lsp_document_completions(inner, 5, 15);
    CHECK(has_label(items, "n") && has_label(items, "p") && has_label(items, "f"));
    php_lsp_completions_free(&items);
    php_lsp_document_free(inner);
    php_lsp_document_free(doc);
}

static void test_signature_help(void) {
    workspace();
    Str text = read_file(kExample);
    str_push(&text, '\n');
    str_append_cstr(&text, "$sales->sortBy('a', \n");
    str_append_cstr(&text, "$f = new DataFrame(\n");
    PhpLspDocument *doc = php_lsp_document_from_text(str_view(&text), sv_from_cstr(kExample));
    const int n = (int)doc->line_count - 1;
    str_free(&text);
    PhpSignature sh = php_lsp_document_signature(doc, n - 2, 20);
    CHECK(sh.label.len);
    CHECK(sv_eq_cstr(str_view(&sh.label), "sortBy(string $column, bool $ascending = true): DataFrame"));
    CHECK(sh.params.len == 2 && sh.active_param == 1);
    CHECK(has(sh.documentation, "Ascending (the default)"));
    php_lsp_signature_free(&sh);
    sh = php_lsp_document_signature(doc, n - 1, 19);
    CHECK(sh.label.len && has(sh.label, "__construct(string $label = '')"));
    php_lsp_signature_free(&sh);
    php_lsp_document_free(doc);
}

static void test_definition_references_rename(void) {
    workspace();
    PhpLspDocument *doc = fixture(kExample);
    PhpLspDocument *binding = fixture(kBinding);
    Cursor p = find_cursor(doc, "->select", 0, 3);
    PhpDefinition defs[8];
    size_t count = php_lsp_document_definitions(doc, p.line, p.col, defs, 8);
    CHECK(count != 0);
    CHECK(sv_eq(defs[0].path, str_view(&binding->file.path)));
    CHECK(defs[0].range.line == find_cursor(binding, "function select", 0, 0).line);
    p = find_cursor(doc, "use Datamunge\\DataFrame", 0, 15);
    count = php_lsp_document_definitions(doc, p.line, p.col, defs, 8);
    CHECK(count != 0 && defs[0].range.line == find_cursor(binding, "final class DataFrame", 0, 0).line);
    // A local function and a variable.
    p = find_cursor(doc, "summarize($top", 0, 2);
    count = php_lsp_document_definitions(doc, p.line, p.col, defs, 8);
    CHECK(count != 0 && !defs[0].path.len && defs[0].range.line == find_cursor(doc, "function summarize", 0, 0).line);
    p = find_cursor(doc, "summarize($top", 0, 12);
    count = php_lsp_document_definitions(doc, p.line, p.col, defs, 8);
    CHECK(count != 0 && defs[0].range.line == find_cursor(doc, "$top =", 0, 0).line);

    p = find_cursor(doc, "$sales", 0, 1);
    PhpReferences refs = php_lsp_document_references(doc, p.line, p.col);
    CHECK(refs.len == 4);
    CHECK(refs.items[0].is_definition);
    Str error = {0};
    PhpTextEdits edits = php_lsp_document_rename(doc, p.line, p.col, SV_LIT("revenue"), &error);
    CHECK(!error.len && edits.len == 4 && sv_eq_cstr(str_view(&edits.items[0].text), "$revenue"));
    php_lsp_text_edits_free(&edits);
    edits = php_lsp_document_rename(doc, p.line, p.col, SV_LIT("9x"), &error);
    CHECK(error.len);
    php_lsp_text_edits_free(&edits);
    str_free(&error);
    php_lsp_references_free(&refs);
    // $df is scoped to summarize().
    p = find_cursor(doc, "$df->describe", 0, 1);
    refs = php_lsp_document_references(doc, p.line, p.col);
    CHECK(refs.len == 2);
    php_lsp_references_free(&refs);
    php_lsp_document_free(binding);
    php_lsp_document_free(doc);
}

static void test_formatting(void) {
    Str error = {0};
    PhpLspDocument *doc = source("<?php\nif ($a){\necho  1;\n}\n");
    PhpTextEdits edits = php_lsp_format_edits(doc->lines, doc->line_count, 4, -1, -1, &error);
    CHECK(!error.len);
    CHECK(edits.len == 2);
    CHECK(edits.items[0].range.line == 1 && sv_eq_cstr(str_view(&edits.items[0].text), "if ($a) {"));
    CHECK(sv_eq_cstr(str_view(&edits.items[1].text), "    echo 1;"));
    php_lsp_text_edits_free(&edits);
    edits = php_lsp_format_edits(doc->lines, doc->line_count, 4, 2, 2, &error);
    CHECK(edits.len == 1 && edits.items[0].range.line == 2);
    php_lsp_text_edits_free(&edits);
    php_lsp_document_free(doc);
    const char *const paths[] = {kBinding, kExample};
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        doc = fixture(paths[i]);
        edits = php_lsp_format_edits(doc->lines, doc->line_count, 4, -1, -1, &error);
        CHECK(!edits.len && !error.len);
        php_lsp_text_edits_free(&edits);
        php_lsp_document_free(doc);
    }
    doc = source("<?php if ($a): ?>\n<b>x</b>\n<?php endif; ?>\n");
    edits = php_lsp_format_edits(doc->lines, doc->line_count, 4, -1, -1, &error);
    CHECK(error.len);
    php_lsp_text_edits_free(&edits);
    str_free(&error);
    php_lsp_document_free(doc);
}

static void test_large_file(void) {
    Str text = str_from_cstr("<?php\n\nnamespace Big {\n\n");
    for (int c = 0; c < 400; ++c) {
        str_appendf(&text, "/**\n * Class %d.\n */\nclass C%d\n{\n", c, c);
        for (int m = 0; m < 12; ++m) {
            str_appendf(&text, "    /**\n     * Method %d.\n     *\n     * @param int $x The x.\n"
                        "     * @return C%d|null\n     */\n"
                        "    public function m%d(int $x): ?C%d\n    {\n"
                        "        return $this;\n    }\n\n", m, c, m, c);
        }
        str_append_cstr(&text, "}\n\n");
    }
    str_append_cstr(&text, "}\n");
    const int64_t start = time_monotonic_ns();
    PhpLspDocument *doc = php_lsp_document_from_text(str_view(&text), SV_LIT(""));
    const int64_t ms = (time_monotonic_ns() - start) / 1000000;
    CHECK(doc->line_count > 40000);
    printf("php_lsp_test: analysed %zu lines in %" PRId64 " ms\n", doc->line_count, ms);
    CHECK(php_lsp_document_symbol_count(doc) == 1 + 400 * 13);
    CHECK(ms < 3000);
    php_lsp_document_free(doc);
    str_free(&text);
}

static void test_robustness(void) {
    // Nothing may crash on fragments, at every position.
    const char *const samples[] = {
        "", "<?php", "<?php\n$", "<?php\n$a->", "<?php\nclass", "<?php\nclass A extends", "<?php\nfunction (",
        "<?php\nuse A\\{B, C as D", "<?php\n$x = new", "<?php\n/** @param", "<?php\nnamespace A;\nclass B { use",
        "<html><?= $x ?></html>", "<?php\nenum E: string { case A = 'a'; }", "<?php\n$a?->b?->c(",
        "<?php\n#[Attr(1)]\nfinal readonly class X { public function __construct(public int $a, protected ?X $b) {} }",
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        PhpLspDocument *doc = source(samples[i]);
        diagnostic_count(doc);
        PhpSyntaxFolds folds = php_lsp_document_folds(doc);
        php_lsp_folds_free(&folds);
        const size_t count = php_lsp_document_symbol_count(doc);
        for (size_t j = 0; j < count; ++j) {
            PhpSymbol symbol;
            PhpOutline row;
            php_lsp_document_symbol_at(doc, j, &symbol);
            php_lsp_document_outline_at(doc, j, &row);
            str_free(&symbol.name);
            str_free(&symbol.detail);
            str_free(&row.name);
            str_free(&row.summary);
        }
        for (size_t line = 0; line < doc->line_count; ++line) {
            for (int col = 0; col <= (int)doc->lines[line].len + 1; ++col) {
                PhpCompletions items = php_lsp_document_completions(doc, (int)line, col);
                php_lsp_completions_free(&items);
                Str text = hover(doc, (Cursor){(int)line, col});
                str_free(&text);
                PhpSignature sig = php_lsp_document_signature(doc, (int)line, col);
                php_lsp_signature_free(&sig);
                PhpDefinition definitions[8];
                php_lsp_document_definitions(doc, (int)line, col, definitions, 8);
                PhpReferences refs = php_lsp_document_references(doc, (int)line, col);
                php_lsp_references_free(&refs);
            }
        }
        php_lsp_document_free(doc);
    }
    CHECK(true);
}

int main(void) {
    test_diagnostics();
    test_symbols_and_folds();
    test_docs();
    test_hover_and_types();
    test_completion();
    test_signature_help();
    test_definition_references_rename();
    test_formatting();
    test_large_file();
    test_robustness();
    printf("php_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
