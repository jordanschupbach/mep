#include "nim_ident.h"

typedef struct NimIdentEntry {
    StrView spelling;
    int id;
} NimIdentEntry;

static const char *const special_words[] = {
#include "nim_wordrecg.inc"
};

void nim_ident_normalize(Str *out, StrView source) {
    str_clear(out);
    for (size_t i = 0; i < source.len; ++i) {
        char c = source.ptr[i];
        if (i != 0) {
            if (c == '_') continue;
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        }
        str_push(out, c);
    }
}

bool nim_ident_equal(StrView a, StrView b) {
    Str left = STR_INIT, right = STR_INIT;
    nim_ident_normalize(&left, a);
    nim_ident_normalize(&right, b);
    const bool same = sv_eq(str_view(&left), str_view(&right));
    str_free(&right);
    str_free(&left);
    return same;
}

void nim_ident_init(NimIdentCache *cache) {
    *cache = (NimIdentCache){.counter = 1};
    strmap_init(&cache->entries, sizeof(NimIdentEntry));
    arena_init(&cache->spellings);
    for (size_t i = 0; i < sizeof(special_words) / sizeof(special_words[0]); ++i) {
        const StrView spelling = sv_from_cstr(special_words[i]);
        nim_ident_normalize(&cache->normalized, spelling);
        bool added;
        NimIdentEntry *entry = strmap_put(&cache->entries, str_view(&cache->normalized), &added);
        if (added) entry->spelling = spelling;
        entry->id = (int)i;
    }
}

void nim_ident_free(NimIdentCache *cache) {
    strmap_free(&cache->entries);
    arena_free(&cache->spellings);
    str_free(&cache->normalized);
    *cache = (NimIdentCache){0};
}

StrView nim_ident_get(NimIdentCache *cache, StrView source, int *id) {
    nim_ident_normalize(&cache->normalized, source);
    bool added;
    NimIdentEntry *entry = strmap_put(&cache->entries, str_view(&cache->normalized), &added);
    if (added) {
        entry->spelling = sv_make(arena_strndup(&cache->spellings, source.ptr, source.len), source.len);
        entry->id = -++cache->counter;
    }
    if (id) *id = entry->id;
    return entry->spelling;
}
