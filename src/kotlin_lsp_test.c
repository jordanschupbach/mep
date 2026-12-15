// Windowless tests for the analysis half of mep-kotlin-lsp.
#include "kotlin_lsp.h"

#include <stdio.h>
#include <stdlib.h>

static int checks;

static void check(bool ok, const char *expression, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}

#define CHECK(condition) check((condition), #condition, __LINE__)

static void test_completion(void) {
    const StrView lines[] = {SV_LIT("alpha beta"), SV_LIT("al")};
    KtLspDocument *doc = kt_lsp_analyze(lines, 2);
    KtLspCompletionItemList items = kt_lsp_completions(doc, 1, 2);
    CHECK(items.len == 1 && sv_eq_cstr(str_view(&items.items[0].label), "alpha"));
    CHECK(items.items[0].replace_start == 0 && items.items[0].replace_end == 2);
    kt_lsp_completions_free(&items);
    kt_lsp_document_free(doc);
}

static void test_robustness(void) {
    StrView source = SV_LIT("replace with a realistic Kotlin file\n");
    for (size_t n = 0; n <= source.len; ++n) {
        StrView rest = sv_sub(source, 0, n);
        ARRAY(StrView) lines = {0};
        StrView field;
        while (sv_split_next(&rest, '\n', &field)) array_push(&lines, field);

        KtLspDocument *doc = kt_lsp_analyze(lines.items, lines.len);
        int last = (int)lines.len - 1;
        int col = (int)array_last(&lines).len;
        KtLspDiagnosticList diagnostics = kt_lsp_diagnostics(doc);
        KtLspCompletionItemList completions = kt_lsp_completions(doc, last, col);
        KtLspHoverInfo hover = kt_lsp_hover(doc, last, col);
        KtLspSignatureHelp signature = kt_lsp_signature_at(doc, last, col);
        KtLspSymbolList symbols = kt_lsp_symbols(doc);
        KtLspFoldList folds = kt_lsp_folds(doc);

        kt_lsp_diagnostics_free(&diagnostics);
        kt_lsp_completions_free(&completions);
        kt_lsp_hover_free(&hover);
        kt_lsp_signature_free(&signature);
        kt_lsp_symbols_free(&symbols);
        kt_lsp_folds_free(&folds);
        kt_lsp_document_free(doc);
        array_free(&lines);
    }
}

int main(void) {
    test_completion();
    test_robustness();
    printf("kotlin_lsp_test: %d checks passed\n", checks);
    return 0;
}
