#include "cobol_lsp_complete.h"

#include <ctype.h>

#include "cobol_lsp_copy.h"
#include "cobol_lsp_hover.h"

typedef struct CompletionQuery {
    const CobolLspSourceDocument *doc;
    StrView prefix;
    int start, end;
} CompletionQuery;

static bool starts_with_ci(StrView text, StrView prefix) {
    if (prefix.len > text.len) return false;
    for (size_t i = 0; i < prefix.len; i++) {
        if (toupper((unsigned char)text.ptr[i]) != toupper((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

static bool word_is(const CobolLspUnitToken *token, const char *word) {
    return token && token->lex.kind == COBOL_LSP_WORD && sv_eq_cstr(str_view(&token->lex.value), word);
}

static CobolLspCompletion make_item(const CompletionQuery *query, StrView label, CobolLspCompletionKind kind) {
    return (CobolLspCompletion){
        .label = str_from(label), .insert_text = str_from(label), .kind = kind,
        .replace_start = query->start, .replace_end = query->end,
    };
}

typedef struct CallCandidate {
    StrView name;
    const CobolLspUnitItem *item;
} CallCandidate;

static CobolLspCompletionList call_items(const CompletionQuery *query, bool quoted) {
    CobolLspCompletionList out = {0};
    StrMap matches;
    strmap_init(&matches, sizeof(CallCandidate));
    for (size_t i = 0; i < query->doc->units.len; i++) {
        const CobolLspParsedUnit *unit = &query->doc->units.items[i]->parsed;
        const StrMap *calls = &unit->index.calls;
        for (size_t j = 0; j < strmap_len(calls); j++) {
            const CobolLspIndexedCall *call = strmap_value_at(calls, j);
            const StrView name = str_view(&call->name);
            if (!starts_with_ci(name, query->prefix)) continue;
            bool added;
            CallCandidate *match = strmap_put(&matches, strmap_key_at(calls, j), &added);
            if (added) *match = (CallCandidate){name, &unit->items.items[call->item]};
        }
    }
    const size_t count = strmap_len(&matches);
    size_t *order = strmap_sorted_order(&matches);
    for (size_t i = 0; i < count && i < 2000; i++) {
        const CallCandidate *match = strmap_value_at(&matches, order[i]);
        CobolLspCompletion item = make_item(query, match->name, COBOL_LSP_COMPLETE_FUNCTION);
        if (quoted) {
            str_insert(&item.insert_text, 0, SV_LIT("\""));
            str_push(&item.insert_text, '"');
        }
        CobolLspDocText docs = cobol_lsp_item_doc(match->item);
        for (size_t j = 0; j < docs.calls.len; j++) {
            const CobolLspDocCallText *call = &docs.calls.items[j];
            if (!sv_eq(str_view(&call->name), match->name)) continue;
            const StrView line = str_view(&call->line);
            Str upper = cobol_upper(line);
            const size_t using_at = sv_find(str_view(&upper), SV_LIT(" USING "), 0);
            str_free(&upper);
            str_set(&item.detail, using_at == SV_NPOS ? line : sv_tail(line, using_at + 1));
        }
        cobol_lsp_doc_free(&docs);
        if (!item.detail.len) {
            str_append_cstr(&item.detail, "USING ");
            str_append(&item.detail, match->item->name);
        }
        if (count <= 300) item.documentation = cobol_lsp_short_doc(match->item);
        array_push(&out, item);
    }
    free(order);
    strmap_free(&matches);
    return out;
}

static CobolLspCompletionList copy_items(const CompletionQuery *query) {
    CobolLspCompletionList out = {0};
    ARRAY(StrView) dirs = {0};
    for (size_t i = 0; i < query->doc->dirs.len; i++) array_push(&dirs, str_view(&query->doc->dirs.items[i]));
    StrList names = cobol_lsp_copy_names(dirs.items, dirs.len, query->prefix);
    array_free(&dirs);
    for (size_t i = 0; i < names.len; i++) {
        array_push(&out, make_item(query, str_view(&names.items[i]), COBOL_LSP_COMPLETE_FILE));
    }
    strlist_free(&names);
    return out;
}

static CobolLspCompletionKind item_kind(const CobolLspUnitItem *item) {
    switch (item->level) {
        case 1: return item->children.len ? COBOL_LSP_COMPLETE_STRUCT : COBOL_LSP_COMPLETE_VARIABLE;
        case 78:
        case 88: return COBOL_LSP_COMPLETE_CONSTANT;
        case 0:
        case -1: return COBOL_LSP_COMPLETE_FUNCTION;
        case -2: return COBOL_LSP_COMPLETE_FILE;
        case 77: return COBOL_LSP_COMPLETE_VARIABLE;
        default: return COBOL_LSP_COMPLETE_FIELD;
    }
}

typedef struct NameCandidate {
    size_t unit;
    const CobolLspUnitItem *item;
    StrView keyword;
} NameCandidate;
typedef ARRAY(NameCandidate) NameCandidates;

static void add_name(const CompletionQuery *query, NameCandidates *out, StrMap *taken, size_t unit,
                     const CobolLspUnitItem *item) {
    if (!item->key.len || out->len >= 2000 || !starts_with_ci(item->name, query->prefix)) return;
    bool added;
    strmap_put(taken, item->key, &added);
    if (added) array_push(out, ((NameCandidate){.unit = unit, .item = item}));
}

static CobolLspCompletionList name_items(const CompletionQuery *query, int line) {
    NameCandidates candidates = {0};
    StrMap taken;
    strmap_init(&taken, sizeof(bool));
    const CobolLspSourceDocument *doc = query->doc;
    for (size_t i = 0; i < doc->own.parsed.items.len; i++) {
        const CobolLspUnitItem *item = &doc->own.parsed.items.items[i];
        if (item->line == line && item->col == query->start) continue;
        add_name(query, &candidates, &taken, 0, item);
    }
    for (size_t i = 1; i < doc->units.len; i++) {
        const CobolLspParsedUnit *unit = &doc->units.items[i]->parsed;
        for (size_t j = 0; j < unit->items.len; j++) {
            const CobolLspUnitItem *item = &unit->items.items[j];
            if (item->level == 1 || item->level == 77 || item->level == 78) {
                add_name(query, &candidates, &taken, i, item);
            }
        }
    }
    if (query->prefix.len) {
        for (size_t i = 1; i < doc->units.len; i++) {
            const CobolLspParsedUnit *unit = &doc->units.items[i]->parsed;
            for (size_t j = 0; j < unit->items.len; j++) {
                add_name(query, &candidates, &taken, i, &unit->items.items[j]);
            }
        }
        size_t keyword_count;
        const char *const *keywords = cobol_keywords(&keyword_count);
        for (size_t i = 0; i < keyword_count; i++) {
            const StrView keyword = sv_from_cstr(keywords[i]);
            if (starts_with_ci(keyword, query->prefix) && !strmap_has(&taken, keyword)) {
                array_push(&candidates, ((NameCandidate){.keyword = keyword}));
            }
        }
    }
    strmap_free(&taken);

    CobolLspCompletionList out = {0};
    for (size_t i = 0; i < candidates.len; i++) {
        const NameCandidate candidate = candidates.items[i];
        const CobolLspUnitItem *item = candidate.item;
        if (!item) {
            array_push(&out, make_item(query, candidate.keyword, COBOL_LSP_COMPLETE_KEYWORD));
            continue;
        }
        CobolLspCompletion completion = make_item(query, item->name, item_kind(item));
        completion.detail = str_from(str_view(&item->clauses));
        if (candidate.unit) {
            const StrView path = str_view(&doc->units.items[candidate.unit]->path);
            if (completion.detail.len) str_append_cstr(&completion.detail, "  ");
            str_push(&completion.detail, '(');
            str_append(&completion.detail, cobol_lsp_display_basename(path));
            str_push(&completion.detail, ')');
        }
        if (candidates.len <= 300) {
            completion.documentation = item->level == 1 ? cobol_lsp_short_doc(item)
                                                          : cobol_lsp_item_hover(doc, candidate.unit, item);
        }
        array_push(&out, completion);
    }
    array_free(&candidates);
    return out;
}

CobolLspCompletionList cobol_lsp_completions(const CobolLspSourceDocument *doc, int line, int col) {
    if (line < 0 || (size_t)line >= doc->own.lines.len) return (CobolLspCompletionList){0};
    const StrView text = str_view(&doc->own.lines.items[line]);
    if (col < 0) col = 0;
    if ((size_t)col > text.len) col = (int)text.len;
    const CobolLspParsedUnit *unit = &doc->own.parsed;
    const CobolLspUnitToken *tokens = unit->tokens.items;
    int current = -1, before = -1;
    for (size_t i = 0; i < unit->tokens.len; i++) {
        const CobolLspUnitToken *token = &tokens[i];
        if (token->line > line || (token->line == line && token->lex.col >= col)) break;
        if (token->line == line && col > token->lex.col && col <= token->lex.end_col) current = (int)i;
        else before = (int)i;
    }
    CompletionQuery query = {.doc = doc, .start = col, .end = col};
    const int prev = current >= 0 ? current - 1 : before;
    const CobolLspUnitToken *previous = prev >= 0 ? &tokens[prev] : NULL;
    if (current >= 0 && tokens[current].lex.kind == COBOL_LSP_STRING && word_is(previous, "CALL")) {
        const CobolLspToken *token = &tokens[current].lex;
        const char opening = token->text.ptr[0];
        const int after_quote = token->col + (opening == '"' || opening == '\'' ? 1 : 2);
        if (after_quote < col) query.start = after_quote;
        query.prefix = sv_sub(text, (size_t)query.start, (size_t)(col - query.start));
        return call_items(&query, false);
    }
    while (query.start > 0 && cobol_word_char(text.ptr[query.start - 1])) query.start--;
    query.prefix = sv_sub(text, (size_t)query.start, (size_t)(col - query.start));
    if (word_is(previous, "CALL")) return call_items(&query, true);
    if (word_is(previous, "COPY")) return copy_items(&query);
    return name_items(&query, line);
}

void cobol_lsp_completions_free(CobolLspCompletionList *items) {
    for (size_t i = 0; i < items->len; i++) {
        CobolLspCompletion *item = &items->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(items);
}
