#ifndef MEP_INDEXED_LSP_TEST_H
#define MEP_INDEXED_LSP_TEST_H
#include "indexed_lsp_text.h"
#include "base/fs.h"
#include "base/thread.h"

static IndexedWorkspace *workspace;
static Arena arena;
static ARRAY(IndexedDocument *) documents;
static int checks;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(c)) {                                                                                                    \
            fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #c, __FILE__, __LINE__);                                    \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)
static void reset_documents(void) {
    for (size_t i = 0; i < documents.len; i++)
        indexed_document_free(documents.items[i]);
    array_free(&documents);
    arena_free(&arena);
}
static void set_workspace(const char *root) {
    StrList roots = {0};
    if (root) strlist_push_cstr(&roots, root);
    indexed_set_workspace(workspace, &roots);
    strlist_free(&roots);
}
static inline void test_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value)
        setenv(name, value, 1);
    else
        unsetenv(name);
#endif
}
static inline StrView read_fixture(const char *path) {
    Str text = {0};
    if (!fs_read_file(path, &text)) {
        fprintf(stderr, "cannot read %s\n", path);
        abort();
    }
    return indexed_take(&arena, &text);
}
static IndexedDocument *analyze(StrView text, const char *path) {
    IndexedDocument *d = indexed_analyze(workspace, text, sv_from_cstr(path));
    array_push(&documents, d);
    return d;
}
static IndexedQuery query(const IndexedDocument *d, int line, int col) {
    return (IndexedQuery){&arena, d, line, col};
}
static StrView keep(Str s) {
    return indexed_take(&arena, &s);
}
static inline StrView documentation(const char *name, const IndexedDocument *d) {
    return keep(indexed_doc_for(workspace, sv_from_cstr(name), d));
}
static bool has(StrView hay, const char *needle) {
    return sv_find(hay, sv_from_cstr(needle), 0) != SV_NPOS;
}
static bool has_label(IndexedCompletions items, const char *label) {
    for (size_t i = 0; i < items.len; i++)
        if (sv_eq_cstr(items.items[i].label, label)) return true;
    return false;
}
static inline const IndexedSymbol *find_symbol(IndexedSymbols symbols, const char *name) {
    for (size_t i = 0; i < symbols.len; i++)
        if (sv_eq_cstr(symbols.items[i].name, name)) return &symbols.items[i];
    return NULL;
}
typedef struct {
    int line, col;
} Position;
static inline Position find_position(StrView text, const char *needle, int nth, int delta) {
    StrView line, word = sv_from_cstr(needle);
    int row = 0;
    while (sv_split_next(&text, '\n', &line)) {
        for (size_t at = sv_find(line, word, 0); at != SV_NPOS; at = sv_find(line, word, at + 1)) {
            if (nth-- == 0) return (Position){row, (int)at + delta};
        }
        row++;
    }
    fprintf(stderr, "fixture has no %s\n", needle);
    abort();
}
#endif
