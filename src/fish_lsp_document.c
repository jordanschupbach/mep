#include "fish_lsp_document.h"

#include "base/mem.h"
#include "fish_lsp_lint.h"
#include "fish_parse_lex.h"
#include "fish_unescape.h"

struct FishLspDocument {
    Str text;
    ARRAY(StrView) lines;
    FishUnescaped source;
    ARRAY(size_t) byte_offsets, line_starts;
    FishParseTree tree;
    FishLspIndex index;
    ARRAY(FishLspNativeDiagnostic) diagnostics;
};

const StrView *fish_lsp_document_lines(const FishLspDocument *doc, size_t *count) {
    *count = doc->lines.len;
    return doc->lines.items;
}

FishLspSourceView fish_lsp_document_source(const FishLspDocument *doc) {
    return (FishLspSourceView){
        doc->source.items, doc->source.len, doc->byte_offsets.items, doc->line_starts.items, doc->line_starts.len,
    };
}

const FishLspIndex *fish_lsp_document_index(const FishLspDocument *doc) { return &doc->index; }
const FishParseTree *fish_lsp_document_tree(const FishLspDocument *doc) { return &doc->tree; }

const FishLspNativeDiagnostic *fish_lsp_document_diagnostics(const FishLspDocument *doc, size_t *count) {
    *count = doc->diagnostics.len;
    return doc->diagnostics.items;
}

size_t fish_lsp_document_offset(const FishLspDocument *doc, int line, int col) {
    return fish_lsp_source_offset(fish_lsp_document_source(doc), line, col);
}

FishLspDocumentRange fish_lsp_document_range(const FishLspDocument *doc, FishCheckRange range) {
    FishLspSourceView source = fish_lsp_document_source(doc);
    FishLspDocumentRange result;
    fish_lsp_source_position(source, range.start, &result.line, &result.col);
    fish_lsp_source_position(source, range.start + range.len, &result.end_line, &result.end_col);
    return result;
}

static void append_codepoint(void *ctx, char32_t cp, size_t byte) {
    FishLspDocument *doc = ctx;
    array_push(&doc->source, cp);
    array_push(&doc->byte_offsets, byte);
    if (cp == U'\n') array_push(&doc->line_starts, doc->source.len);
}

static void collect_lint(void *ctx, FishCheckRange range, int severity, const char *code,
                         StrView message, bool unnecessary) {
    FishLspDocument *doc = ctx;
    if (!range.len) range.len = 1;
    FishLspNativeDiagnostic diagnostic = {
        fish_lsp_document_range(doc, range), sv_from_cstr(code), str_from(message), severity, unnecessary,
    };
    array_push(&doc->diagnostics, diagnostic);
}

static void collect_first_error(void *ctx, size_t start, size_t len, StrView message) {
    FishLspDocument *doc = ctx;
    if (doc->diagnostics.len) return;
    FishCheckRange range = fish_lsp_syntax_range(fish_lsp_document_source(doc), start, len);
    FishLspNativeDiagnostic diagnostic = {
        fish_lsp_document_range(doc, range), SV_LIT("syntax-error"), str_from(message), 1, false,
    };
    array_push(&doc->diagnostics, diagnostic);
}

static void collect_lints(FishLspDocument *doc) {
    for (size_t i = 0; i < doc->index.functions.len; i++) {
        const FishLspFunction *function = &doc->index.functions.items[i].declaration;
        fish_lsp_lint_function(str_view(&function->name), function->name_range, collect_lint, doc);
    }
    ARRAY(FishLintArgument) args = ARRAY_INIT;
    for (size_t i = 0; i < doc->index.statements.len; i++) {
        const FishLspStatement *stmt = &doc->index.statements.items[i].statement;
        array_clear(&args);
        for (size_t j = 0; j < stmt->arguments.len; j++) {
            const FishLspWord *word = &stmt->arguments.items[j];
            FishLintArgument arg = {str_view(&word->plain), {word->start, word->len}, word->is_plain};
            array_push(&args, arg);
        }
        fish_lsp_lint_statement(str_view(&stmt->command), stmt->command_range, args.items, args.len, collect_lint, doc);
    }
    array_free(&args);
    fish_lsp_lint_reachability(&doc->tree, (FishCheckText){doc->source.items, doc->source.len}, collect_lint, doc);
}

FishLspDocument *fish_lsp_analyze(const StrView *lines, size_t count) {
    FishLspDocument *doc = xcalloc(1, sizeof *doc);
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&doc->text, '\n');
        str_append(&doc->text, lines[i]);
    }
    StrView text = str_view(&doc->text);
    size_t start = 0;
    for (size_t i = 0; i < count; i++) {
        array_push(&doc->lines, sv_sub(text, start, lines[i].len));
        start += lines[i].len + 1;
    }
    array_push(&doc->line_starts, 0);
    fish_decode_utf8(text, append_codepoint, doc);
    array_push(&doc->byte_offsets, text.len);

    FishCheckText source = {doc->source.items, doc->source.len};
    fish_detect_errors(source.data, source.len, collect_first_error, doc);
    const FishParseFlags flags = {
        .continue_after_error = true, .include_comments = true, .leave_unterminated = true,
    };
    fish_parse(source.data, source.len, flags, &doc->tree);
    fish_lsp_index_tree(&doc->tree, source, &doc->index);
    collect_lints(doc);
    return doc;
}

void fish_lsp_document_free(FishLspDocument *doc) {
    if (!doc) return;
    for (size_t i = 0; i < doc->diagnostics.len; i++) str_free(&doc->diagnostics.items[i].message);
    array_free(&doc->diagnostics);
    fish_lsp_index_free(&doc->index);
    fish_parse_tree_free(&doc->tree);
    fish_unescaped_free(&doc->source);
    array_free(&doc->byte_offsets);
    array_free(&doc->line_starts);
    array_free(&doc->lines);
    str_free(&doc->text);
    free(doc);
}
