#include "cobol_lsp_document.h"

#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "cobol_lsp_copy.h"

struct CobolLspCachedCopy {
    AtomicInt refs;
    uint64_t size;
    int64_t mtime;
    CobolLspSourceUnit source;
};

static Once cache_once = ONCE_INIT;
static Mutex cache_lock;
static StrMap cache;

static CobolLspSourceUnit parse_source(StrList lines, StrView path) {
    ARRAY(StrView) views = {0};
    array_reserve(&views, lines.len);
    for (size_t i = 0; i < lines.len; i++) array_push(&views, str_view(&lines.items[i]));
    CobolLspSourceUnit unit = {
        .path = str_from(path),
        .parent = cobol_lsp_copy_parent(path),
        .lines = lines,
        .parsed = cobol_lsp_parse_unit(views.items, views.len),
    };
    array_free(&views);
    return unit;
}

static void free_source(CobolLspSourceUnit *unit) {
    cobol_lsp_unit_free(&unit->parsed);
    strlist_free(&unit->lines);
    str_free(&unit->path);
    str_free(&unit->parent);
}

static void release_book(CobolLspCachedCopy *book) {
    if (book && atomic_int_add(&book->refs, -1) == 1) {
        free_source(&book->source);
        free(book);
    }
}

static void free_cache(void) {
    mutex_lock(&cache_lock);
    for (size_t i = 0; i < strmap_len(&cache); i++) {
        CobolLspCachedCopy **slot = strmap_value_at(&cache, i);
        release_book(*slot);
    }
    strmap_free(&cache);
    mutex_unlock(&cache_lock);
}

static void init_cache(void) {
    mutex_init(&cache_lock);
    strmap_init(&cache, sizeof(CobolLspCachedCopy *));
    atexit(free_cache);
}

static CobolLspCachedCopy *load_book(const Str *path) {
    uint64_t size;
    int64_t mtime;
    const char *name = str_cstr(path);
    if (!fs_file_size(name, &size) || !fs_mtime_ns(name, &mtime)) return NULL;
    once_run(&cache_once, init_cache);
    mutex_lock(&cache_lock);
    CobolLspCachedCopy **slot = strmap_get(&cache, str_view(path));
    CobolLspCachedCopy *book = slot ? *slot : NULL;
    if (!book || book->size != size || book->mtime != mtime) {
        StrList lines = STRLIST_INIT;
        if (!cobol_lsp_read_copy(name, &lines)) {
            strlist_free(&lines);
            mutex_unlock(&cache_lock);
            return NULL;
        }
        CobolLspCachedCopy *replacement = xcalloc(1, sizeof(*replacement));
        atomic_int_store(&replacement->refs, 1);
        replacement->size = size;
        replacement->mtime = mtime;
        replacement->source = parse_source(lines, str_view(path));
        if (!slot) slot = strmap_put(&cache, str_view(path), NULL);
        *slot = replacement;
        release_book(book);
        book = replacement;
    }
    atomic_int_add(&book->refs, 1);
    mutex_unlock(&cache_lock);
    return book;
}

typedef struct PendingCopy {
    StrView name, parent;
} PendingCopy;

CobolLspSourceDocument *cobol_lsp_document_parse(const StrView *lines, size_t count, StrView path,
                                                const StrView *includes, size_t include_count) {
    CobolLspSourceDocument *doc = xcalloc(1, sizeof(*doc));
    StrList source = STRLIST_INIT;
    for (size_t i = 0; i < count; i++) strlist_push(&source, lines[i]);
    doc->own = parse_source(source, path);
    doc->dirs = cobol_lsp_copy_dirs(path, includes, include_count);
    array_push(&doc->units, &doc->own);

    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    if (path.len) {
        Str identity = cobol_lsp_copy_identity(path);
        strmap_put(&seen, str_view(&identity), NULL);
        str_free(&identity);
    }
    ARRAY(PendingCopy) queue = {0};
    const size_t own_count = doc->own.parsed.copies.len;
    for (size_t i = 0; i < own_count; i++) {
        array_push(&queue, ((PendingCopy){.name = doc->own.parsed.copies.items[i].name}));
        strlist_push(&doc->resolved, (StrView){0});
    }

    // Reserve one leading slot for a nested copybook's directory.
    ARRAY(StrView) dirs = {0};
    array_push(&dirs, ((StrView){0}));
    for (size_t i = 0; i < doc->dirs.len; i++) array_push(&dirs, str_view(&doc->dirs.items[i]));
    for (size_t i = 0; i < queue.len && doc->books.len < 64; i++) {
        const PendingCopy pending = queue.items[i];
        dirs.items[0] = pending.parent;
        const size_t skip = pending.parent.len ? 0 : 1;
        Str found = cobol_lsp_resolve_copy(pending.name, dirs.items + skip, dirs.len - skip);
        if (i < own_count) str_set(&doc->resolved.items[i], str_view(&found));
        CobolLspCachedCopy *book = NULL;
        if (found.len) {
            bool added;
            strmap_put(&seen, str_view(&found), &added);
            if (added) book = load_book(&found);
        }
        str_free(&found);
        if (!book) continue;
        array_push(&doc->books, book);
        array_push(&doc->units, &book->source);
        const CobolLspParsedUnit *parsed = &book->source.parsed;
        const StrView parent = str_view(&book->source.parent);
        for (size_t k = 0; k < parsed->copies.len; k++) {
            array_push(&queue, ((PendingCopy){parsed->copies.items[k].name, parent}));
        }
    }
    array_free(&dirs);
    array_free(&queue);
    strmap_free(&seen);
    return doc;
}

void cobol_lsp_document_free(CobolLspSourceDocument *doc) {
    if (!doc) return;
    free_source(&doc->own);
    strlist_free(&doc->dirs);
    strlist_free(&doc->resolved);
    for (size_t i = 0; i < doc->books.len; i++) release_book(doc->books.items[i]);
    array_free(&doc->books);
    array_free(&doc->units);
    free(doc);
}
