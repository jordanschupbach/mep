#include "go_lsp_vocab.h"

static const GoVocabEntry *lower_bound(StrView pkg, StrView name) {
    size_t lo = 0;
    size_t hi = go_vocab_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const GoVocabEntry *entry = &go_vocab_entries[mid];
        int order = sv_cmp(sv_from_cstr(entry->pkg), pkg);
        if (order == 0) order = sv_cmp(sv_from_cstr(entry->name), name);
        if (order < 0) lo = mid + 1;
        else hi = mid;
    }
    return go_vocab_entries + lo;
}

const GoVocabEntry *go_vocab_find(StrView pkg, StrView name) {
    const GoVocabEntry *entry = lower_bound(pkg, name);
    if (entry != go_vocab_entries + go_vocab_count &&
        sv_eq_cstr(pkg, entry->pkg) && sv_eq_cstr(name, entry->name)) return entry;
    return NULL;
}

void go_vocab_members(StrView pkg, GoVocabVisit visit, void *ctx) {
    const GoVocabEntry *end = go_vocab_entries + go_vocab_count;
    for (const GoVocabEntry *entry = lower_bound(pkg, SV_LIT(""));
         entry != end && sv_eq_cstr(pkg, entry->pkg); ++entry) {
        const StrView name = sv_from_cstr(entry->name);
        if (name.len && sv_find_char(name, '.', 0) == SV_NPOS) visit(entry, ctx);
    }
}

void go_vocab_type_members(StrView pkg, StrView type, GoVocabVisit visit, void *ctx) {
    Str prefix = str_from(type);
    str_push(&prefix, '.');
    const GoVocabEntry *entry = lower_bound(pkg, str_view(&prefix));
    str_free(&prefix);

    const GoVocabEntry *end = go_vocab_entries + go_vocab_count;
    for (; entry != end && sv_eq_cstr(pkg, entry->pkg); ++entry) {
        const StrView name = sv_from_cstr(entry->name);
        if (name.len <= type.len || name.ptr[type.len] != '.' || !sv_starts_with(name, type)) break;
        if (sv_find_char(name, '.', type.len + 1) == SV_NPOS) visit(entry, ctx);
    }
}

void go_vocab_packages(GoVocabVisit visit, void *ctx) {
    for (size_t i = 0; i < go_vocab_count; ++i) {
        const GoVocabEntry *entry = &go_vocab_entries[i];
        if (entry->kind == 'p') visit(entry, ctx);
    }
}
