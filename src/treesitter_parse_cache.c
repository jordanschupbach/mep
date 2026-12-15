#include "treesitter_parse_cache.h"

#include <stdlib.h>

#include "base/mem.h"
#include "base/thread.h"
#include "treesitter_edit.h"
#include "treesitter_row_cache.h"

struct MepTsParseCache {
    Str text;
    TSTree *tree;
    const TSLanguage *language;
    double last_parse_ms;
};

static void cache_free(MepTsParseCache *cache) {
    if (cache->tree) ts_tree_delete(cache->tree);
    str_free(&cache->text);
    free(cache);
}

void mep_ts_parse_caches_init(StrMap *caches) {
    strmap_init(caches, sizeof(MepTsParseCache *));
}

void mep_ts_parse_caches_free(StrMap *caches) {
    for (size_t i = 0; i < strmap_len(caches); i++) {
        MepTsParseCache **slot = strmap_value_at(caches, i);
        cache_free(*slot);
    }
    strmap_free(caches);
}

MepTsParseCache *mep_ts_parse_cache_get(StrMap *caches, StrView key) {
    bool added;
    MepTsParseCache **slot = strmap_put(caches, key, &added);
    if (added) *slot = xcalloc(1, sizeof(**slot));
    return *slot;
}

void mep_ts_parse_cache_remove(StrMap *caches, StrView key) {
    MepTsParseCache *cache;
    if (strmap_remove(caches, key, &cache)) cache_free(cache);
}

static const char *read_text(void *payload, uint32_t byte, TSPoint point, uint32_t *bytes_read) {
    (void)point;
    const StrView *text = payload;
    if (byte >= text->len) {
        *bytes_read = 0;
        return "";
    }
    *bytes_read = (uint32_t)(text->len - byte);
    return text->ptr + byte;
}

typedef struct ParseBudget {
    StrView text;
    int64_t deadline;
} ParseBudget;

static bool over_budget(TSParseState *state) {
    const ParseBudget *budget = state->payload;
    return time_monotonic_ns() > budget->deadline;
}

TSTree *mep_ts_parse_cached(MepTsParseCache *cache, const TSLanguage *language, StrView text) {
    if (cache->tree && cache->language == language && sv_eq(str_view(&cache->text), text)) return cache->tree;

    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, language);
    TSTree *old_tree = cache->tree;
    if (old_tree && cache->language == language) {
        TSInputEdit edit = mep_ts_compute_edit(str_view(&cache->text), text);
        ts_tree_edit(old_tree, &edit);
    } else if (old_tree) {
        ts_tree_delete(old_tree);
        old_tree = NULL;
    }

    // Preserve the edited tree if a reparse exceeds its budget.
    double budget_ms = cache->last_parse_ms * 3.0;
    if (budget_ms < 100.0) budget_ms = 100.0;
    ParseBudget budget = {text, time_monotonic_ns() + (int64_t)(budget_ms * 1000.0) * 1000};
    TSInput input = {.payload = &budget.text, .read = read_text, .encoding = TSInputEncodingUTF8};
    TSParseOptions options = {.payload = &budget, .progress_callback = over_budget};
    int64_t start = time_monotonic_ns();
    TSTree *tree = old_tree ? ts_parser_parse_with_options(parser, old_tree, input, options) :
        ts_parser_parse_string(parser, NULL, text.ptr ? text.ptr : "", (uint32_t)text.len);
    if (tree || !old_tree) {
        cache->last_parse_ms = (double)(time_monotonic_ns() - start) / 1000000.0;
        if (old_tree) ts_tree_delete(old_tree);
        cache->language = language;
    } else {
        tree = old_tree;
    }
    cache->tree = tree;
    str_set(&cache->text, text);
    ts_parser_delete(parser);
    return tree;
}

static StrMap shared_caches;
static Once shared_once = ONCE_INIT;

static void free_shared_caches(void) {
    mep_ts_parse_caches_free(&shared_caches);
}

static void init_shared_caches(void) {
    mep_ts_parse_caches_init(&shared_caches);
    atexit(free_shared_caches);
}

void mep_ts_shared_parse_cache_init(void) {
    once_run(&shared_once, init_shared_caches);
}

TSTree *mep_ts_shared_parse(StrView key, const TSLanguage *language, StrView text) {
    mep_ts_shared_parse_cache_init();
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    MepTsParseCache *cache = mep_ts_parse_cache_get(&shared_caches, key);
    mutex_unlock(mutex);
    return mep_ts_parse_cached(cache, language, text);
}

void mep_ts_shared_parse_forget(StrView key) {
    mep_ts_shared_parse_cache_init();
    mep_ts_parse_cache_remove(&shared_caches, key);
}
