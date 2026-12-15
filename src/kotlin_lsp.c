// Analysis for mep-kotlin-lsp. Completion offers words from the document.
#include "kotlin_lsp.h"

#include <ctype.h>

#include "base/map.h"
#include "base/mem.h"
#include "kotlin_format.h"

struct KtLspDocument {
    StrList lines;
};

KtLspDocument *kt_lsp_analyze(const StrView *lines, size_t count) {
    KtLspDocument *doc = xcalloc(1, sizeof(*doc));
    for (size_t i = 0; i < count; ++i) strlist_push(&doc->lines, lines[i]);
    return doc;
}

void kt_lsp_document_free(KtLspDocument *doc) {
    if (!doc) return;
    strlist_free(&doc->lines);
    free(doc);
}

KtLspDiagnosticList kt_lsp_diagnostics(const KtLspDocument *doc) {
    (void)doc;
    return (KtLspDiagnosticList){0};
}

Str kt_lsp_format_diagnostic(StrView path, const KtLspDiagnostic *diagnostic) {
    const char *severity = "hint";
    switch (diagnostic->severity) {
    case KT_LSP_SEVERITY_ERROR: severity = "error"; break;
    case KT_LSP_SEVERITY_WARNING: severity = "warning"; break;
    case KT_LSP_SEVERITY_INFORMATION: severity = "info"; break;
    default: break;
    }
    Str text = str_from(path);
    str_appendf(&text, ":%lld:%lld: %s: ", (long long)diagnostic->range.line + 1,
                (long long)diagnostic->range.col + 1, severity);
    str_append(&text, str_view(&diagnostic->message));
    str_append_cstr(&text, " [");
    str_append(&text, str_view(&diagnostic->code));
    str_push(&text, ']');
    return text;
}

bool kt_lsp_diagnostic_fails(const KtLspDiagnostic *diagnostic) {
    return diagnostic->severity == KT_LSP_SEVERITY_ERROR ||
           diagnostic->severity == KT_LSP_SEVERITY_WARNING;
}

static bool is_word_char(char ch) {
    return isalnum((unsigned char)ch) || ch == '_';
}

KtLspCompletionItemList kt_lsp_completions(const KtLspDocument *doc, int line, int col) {
    KtLspCompletionItemList out = {0};
    if (line < 0 || (size_t)line >= doc->lines.len) return out;
    StrView current = str_view(&doc->lines.items[line]);
    if (col < 0) col = 0;
    if ((size_t)col > current.len) col = (int)current.len;
    int start = col;
    while (start > 0 && is_word_char(current.ptr[start - 1])) --start;
    StrView prefix = sv_sub(current, (size_t)start, (size_t)(col - start));

    StrMap words;
    strmap_init(&words, sizeof(char));
    for (size_t li = 0; li < doc->lines.len; ++li) {
        StrView text = str_view(&doc->lines.items[li]);
        for (size_t i = 0; i < text.len;) {
            if (!is_word_char(text.ptr[i]) || isdigit((unsigned char)text.ptr[i])) {
                ++i;
                continue;
            }
            size_t end = i + 1;
            while (end < text.len && is_word_char(text.ptr[end])) ++end;
            StrView word = sv_sub(text, i, end - i);
            bool at_cursor = li == (size_t)line && i == (size_t)start;
            if (!at_cursor && sv_starts_with(word, prefix)) strmap_put(&words, word, NULL);
            i = end;
        }
    }

    size_t *order = strmap_sorted_order(&words);
    array_reserve(&out, strmap_len(&words));
    for (size_t i = 0; i < strmap_len(&words); ++i) {
        StrView word = strmap_key_at(&words, order[i]);
        KtLspCompletionItem item = {
            .label = str_from(word),
            .insert_text = str_from(word),
            .kind = KT_LSP_KIND_TEXT,
            .replace_start = start,
            .replace_end = col,
        };
        array_push(&out, item);
    }
    free(order);
    strmap_free(&words);
    return out;
}

KtLspHoverInfo kt_lsp_hover(const KtLspDocument *doc, int line, int col) {
    (void)doc;
    (void)line;
    (void)col;
    return (KtLspHoverInfo){0};
}

KtLspSignatureHelp kt_lsp_signature_at(const KtLspDocument *doc, int line, int col) {
    (void)doc;
    (void)line;
    (void)col;
    return (KtLspSignatureHelp){0};
}

KtLspLocationList kt_lsp_definition(const KtLspDocument *doc, int line, int col) {
    (void)doc;
    (void)line;
    (void)col;
    return (KtLspLocationList){0};
}

KtLspReferenceList kt_lsp_references(const KtLspDocument *doc, int line, int col) {
    (void)doc;
    (void)line;
    (void)col;
    return (KtLspReferenceList){0};
}

KtLspRenameTarget kt_lsp_prepare_rename(const KtLspDocument *doc, int line, int col) {
    (void)doc;
    (void)line;
    (void)col;
    return (KtLspRenameTarget){0};
}

KtLspTextEditList kt_lsp_rename(const KtLspDocument *doc, int line, int col, StrView new_name, Str *error) {
    (void)doc;
    (void)line;
    (void)col;
    (void)new_name;
    if (error) str_set(error, SV_LIT("rename is not supported yet"));
    return (KtLspTextEditList){0};
}

KtLspSymbolList kt_lsp_symbols(const KtLspDocument *doc) {
    (void)doc;
    return (KtLspSymbolList){0};
}

KtLspFoldList kt_lsp_folds(const KtLspDocument *doc) {
    (void)doc;
    return (KtLspFoldList){0};
}

KtLspTextEditList kt_lsp_format(const StrView *lines, size_t count, int width, Str *error) {
    KtLspTextEditList edits = {0};
    Str text = {0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }

    const KotlinFormatOptions options = {width > 0 ? width : 100, 4};
    KotlinFormatResult result = kotlin_format(str_view(&text), &options);
    if (!result.ok) {
        if (error) {
            str_clear(error);
            if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
            str_append(error, str_view(&result.error));
        }
    } else if (!sv_eq(str_view(&text), str_view(&result.text))) {
        // If the formatter changes anything, replace the whole document.
        KtLspTextEdit edit = {0};
        if (count) {
            edit.range.end_line = (int)(count - 1);
            edit.range.end_col = (int)lines[count - 1].len;
        }
        edit.new_text = result.text;
        result.text = (Str){0};
        array_push(&edits, edit);
    }
    kotlin_format_free(&result);
    str_free(&text);
    return edits;
}

void kt_lsp_diagnostics_free(KtLspDiagnosticList *list) {
    for (size_t i = 0; i < list->len; ++i) {
        str_free(&list->items[i].code);
        str_free(&list->items[i].message);
    }
    array_free(list);
}

void kt_lsp_completions_free(KtLspCompletionItemList *list) {
    for (size_t i = 0; i < list->len; ++i) {
        KtLspCompletionItem *item = &list->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(list);
}

void kt_lsp_definition_free(KtLspLocationList *list) {
    array_free(list);
}

void kt_lsp_references_free(KtLspReferenceList *list) {
    array_free(list);
}

void kt_lsp_edits_free(KtLspTextEditList *list) {
    for (size_t i = 0; i < list->len; ++i) str_free(&list->items[i].new_text);
    array_free(list);
}

void kt_lsp_symbols_free(KtLspSymbolList *list) {
    for (size_t i = 0; i < list->len; ++i) {
        str_free(&list->items[i].name);
        str_free(&list->items[i].detail);
    }
    array_free(list);
}

void kt_lsp_folds_free(KtLspFoldList *list) {
    for (size_t i = 0; i < list->len; ++i) str_free(&list->items[i].kind);
    array_free(list);
}

void kt_lsp_hover_free(KtLspHoverInfo *value) {
    str_free(&value->text);
    *value = (KtLspHoverInfo){0};
}

void kt_lsp_signature_free(KtLspSignatureHelp *value) {
    str_free(&value->label);
    strlist_free(&value->params);
    str_free(&value->documentation);
    *value = (KtLspSignatureHelp){0};
}

void kt_lsp_rename_target_free(KtLspRenameTarget *value) {
    str_free(&value->placeholder);
    *value = (KtLspRenameTarget){0};
}
