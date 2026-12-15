#include "lsp_documents.h"

#include <stdlib.h>

void lsp_documents_init(LspDocuments *documents) {
    strmap_init(&documents->entries, sizeof(StrList));
}

void lsp_documents_free(LspDocuments *documents) {
    for (size_t i = 0; i < strmap_len(&documents->entries); i++) {
        strlist_free(strmap_value_at(&documents->entries, i));
    }
    strmap_free(&documents->entries);
}

StrList lsp_document_lines(StrView text) {
    StrList lines = {0};
    size_t start = 0;
    for (;;) {
        const size_t newline = sv_find_char(text, '\n', start);
        size_t end = newline == SV_NPOS ? text.len : newline;
        if (end > start && text.ptr[end - 1] == '\r') end--;
        strlist_push(&lines, sv_sub(text, start, end - start));
        if (newline == SV_NPOS) break;
        start = newline + 1;
    }
    return lines;
}

void lsp_documents_set(LspDocuments *documents, StrView uri, StrView text) {
    StrList lines = lsp_document_lines(text);
    StrList *slot = strmap_put(&documents->entries, uri, NULL);
    strlist_free(slot);
    *slot = lines;
}

void lsp_documents_remove(LspDocuments *documents, StrView uri) {
    StrList old;
    if (strmap_remove(&documents->entries, uri, &old)) strlist_free(&old);
}

const StrList *lsp_documents_get(const LspDocuments *documents, StrView uri) {
    return strmap_get(&documents->entries, uri);
}

void lsp_documents_visit(const LspDocuments *documents, void *context, LspVisitDocument visit) {
    const size_t count = strmap_len(&documents->entries);
    if (!count) return;
    size_t *order = strmap_sorted_order(&documents->entries);
    for (size_t i = 0; i < count; i++) visit(context, strmap_key_at(&documents->entries, order[i]));
    free(order);
}
