#include "gap_lsp_completion.h"

#include "gap_lsp_names.h"
#include "gap_lsp_queries.h"
#include "gap_lsp_source.h"

#include <string.h>

GapVocabForms gap_lsp_vocab_forms(StrView name) {
    const GapVocabEntry *first = gap_lsp_vocab_lower_bound(name);
    const GapVocabEntry *last = first;
    while (last != kGapVocab + kGapVocabSize && sv_eq_cstr(name, last->name)) last++;
    GapVocabForms forms = ARRAY_INIT;
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (int pass = 0; pass < 2; pass++) {
        for (const GapVocabEntry *entry = first; entry != last; entry++) {
            bool library = strcmp(entry->book, "ref") == 0 || strcmp(entry->book, "tut") == 0;
            if ((pass == 0) != library) continue;
            Str key = str_from(sv_from_cstr(entry->kind));
            str_push(&key, '(');
            str_append_cstr(&key, entry->args);
            bool added;
            strmap_put(&seen, str_view(&key), &added);
            str_free(&key);
            if (added) array_push(&forms, entry);
        }
    }
    strmap_free(&seen);
    return forms;
}

static bool is_value_kind(const char *kind) {
    return strcmp(kind, "Var") == 0 || strcmp(kind, "InfoClass") == 0 || strcmp(kind, "Fam") == 0;
}

static Str signature_text(StrView name, StrView args, bool space_for_empty) {
    Str label = str_from(name);
    str_append(&label, SV_LIT("( "));
    str_append(&label, args);
    str_append(&label, args.len || space_for_empty ? SV_LIT(" )") : SV_LIT(")"));
    return label;
}

Str gap_lsp_vocab_hover(StrView name) {
    GapVocabForms forms = gap_lsp_vocab_forms(name);
    if (!forms.len) return (Str){0};
    Str signatures = {0};
    StrMap books;
    strmap_init(&books, sizeof(bool));
    size_t shown = 0;
    for (size_t i = 0; i < forms.len; i++) {
        const GapVocabEntry *entry = forms.items[i];
        strmap_put(&books, sv_from_cstr(entry->book), NULL);
        StrView rest = sv_from_cstr(entry->args), args;
        while (shown < 6 && sv_split_next(&rest, '|', &args)) {
            Str line = is_value_kind(entry->kind) ? str_from(name) : signature_text(name, args, false);
            str_push(&line, '\n');
            if (sv_find(str_view(&signatures), str_view(&line), 0) == SV_NPOS) {
                str_append(&signatures, str_view(&line));
                shown++;
            }
            str_free(&line);
        }
    }
    Str out = str_from(SV_LIT("```gap\n"));
    str_append(&out, str_view(&signatures));
    str_append(&out, SV_LIT("```\n\nGAP "));
    str_append_cstr(&out, gap_lsp_kind_word(forms.items[0]->kind));
    str_append(&out, SV_LIT(" -- documented in: "));
    size_t *order = strmap_sorted_order(&books);
    for (size_t i = 0; i < strmap_len(&books); i++) {
        if (i) str_append(&out, SV_LIT(", "));
        str_append(&out, strmap_key_at(&books, order[i]));
    }
    str_append(&out, SV_LIT(" (`?"));
    str_append(&out, name);
    str_append(&out, SV_LIT("`)"));
    free(order);
    strmap_free(&books);
    str_free(&signatures);
    array_free(&forms);
    return out;
}

enum { COMPLETION_FUNCTION = 3, COMPLETION_FIELD = 5, COMPLETION_VARIABLE = 6, COMPLETION_KEYWORD = 14 };

typedef struct CompletionOutput {
    StrMap seen;
    StrView prefix;
    void (*emit)(void *ctx, GapNativeCompletion item);
    void *ctx;
    int start, end;
} CompletionOutput;

static void add(CompletionOutput *out, StrView label, int kind, StrView detail, StrView docs) {
    if (kind != COMPLETION_KEYWORD && sv_eq(label, out->prefix)) return;
    bool added;
    strmap_put(&out->seen, label, &added);
    if (added) out->emit(out->ctx, (GapNativeCompletion){label, detail, docs, kind, out->start, out->end});
}

static void complete_list(CompletionOutput *out, const StrList *names, int kind, StrView detail) {
    for (size_t i = 0; i < names->len; i++) {
        StrView name = str_view(&names->items[i]);
        if (sv_starts_with(name, out->prefix)) add(out, name, kind, detail, SV_LIT(""));
    }
}

static bool in_comment_or_literal(const GapCursor *cursor, uint32_t offset) {
    for (size_t i = 0; i < cursor->comments.len; i++) {
        const GapScanComment *comment = &cursor->comments.items[i];
        if (comment->begin <= offset && offset < comment->end) return true;
    }
    int t = gap_lsp_token_at(cursor, offset);
    if (t < 0) return false;
    const GapScanToken *token = &cursor->tokens.items[t];
    return (token->kind == GAP_TOKEN_String || token->kind == GAP_TOKEN_Char) && token->begin < offset && offset < token->end;
}

static void complete_keywords(CompletionOutput *out) {
    static const char *const keywords[] = {
        "function", "local", "return", "if", "then", "elif", "else", "fi", "for", "in", "do", "od", "while",
        "repeat", "until", "end", "rec", "and", "or", "not", "mod", "true", "false", "break", "continue",
        "IsBound", "Unbind", "TryNextMethod", "Info", "Assert", "atomic", "readonly", "readwrite", "quit",
    };
    if (!out->prefix.len) return;
    for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
        StrView keyword = sv_from_cstr(keywords[i]);
        if (sv_starts_with(keyword, out->prefix)) add(out, keyword, COMPLETION_KEYWORD, SV_LIT("keyword"), SV_LIT(""));
    }
}

static void complete_definitions(CompletionOutput *out, const GapNativeParse *parse, const StrList *names,
                                  GapDefinedFunction defined, const void *document) {
    for (size_t i = 0; i < names->len; i++) {
        StrView name = str_view(&names->items[i]);
        if (!sv_starts_with(name, out->prefix)) continue;
        int fn = defined(document, name);
        if (fn >= 0) {
            Str params = gap_lsp_param_list(parse, fn);
            Str detail = signature_text(SV_LIT("function"), str_view(&params), true);
            add(out, name, COMPLETION_FUNCTION, str_view(&detail), SV_LIT(""));
            str_free(&detail);
            str_free(&params);
        } else {
            add(out, name, COMPLETION_VARIABLE, SV_LIT("defined in this file"), SV_LIT(""));
        }
    }
}

static void complete_vocabulary(CompletionOutput *out) {
    if (!out->prefix.len) return;
    size_t added = 0;
    const GapVocabEntry *entry = gap_lsp_vocab_lower_bound(out->prefix);
    for (; entry != kGapVocab + kGapVocabSize && added < 200; entry++) {
        StrView name = sv_from_cstr(entry->name);
        if (!sv_starts_with(name, out->prefix)) break;
        if (strmap_has(&out->seen, name)) continue;
        StrView args = sv_from_cstr(entry->args), first;
        sv_split_next(&args, '|', &first);
        Str detail = is_value_kind(entry->kind) ? str_from(sv_from_cstr(gap_lsp_kind_word(entry->kind)))
                                               : signature_text(name, first, true);
        Str docs = gap_lsp_vocab_hover(name);
        add(out, name, gap_lsp_completion_kind(entry->kind), str_view(&detail), str_view(&docs));
        str_free(&detail);
        str_free(&docs);
        added++;
    }
    const char *const *global = gap_lsp_global_lower_bound(out->prefix);
    for (; global != kGapGlobals + kGapGlobalsSize && added < 300; global++) {
        StrView name = sv_from_cstr(*global);
        if (!sv_starts_with(name, out->prefix)) break;
        if (strmap_has(&out->seen, name)) continue;
        add(out, name, COMPLETION_VARIABLE, SV_LIT("GAP global"), SV_LIT(""));
        added++;
    }
}

void gap_lsp_complete(const GapNativeParse *parse, const GapBindings *bindings, StrView line, int row, int column,
                      GapDefinedFunction defined, const void *document,
                      void (*emit)(void *ctx, GapNativeCompletion item), void *ctx) {
    if (row < 0 || (size_t)row >= parse->cursor.scanner.line_starts.len) return;
    int end = column < 0 ? 0 : column;
    if ((size_t)end > line.len) end = (int)line.len;
    int start = end;
    while (start > 0 && gap_lsp_ident_char((unsigned char)line.ptr[start - 1])) start--;
    uint32_t offset = gap_lsp_offset(&parse->cursor.scanner, row, start, line.len);
    if (in_comment_or_literal(&parse->cursor, offset)) return;
    CompletionOutput out = {
        .prefix = sv_sub(line, (size_t)start, (size_t)(end - start)), .emit = emit, .ctx = ctx, .start = start, .end = end,
    };
    strmap_init(&out.seen, sizeof(bool));
    if (start > 0 && line.ptr[start - 1] == '.' && !(start > 1 && line.ptr[start - 2] == '.')) {
        complete_list(&out, &bindings->field_names, COMPLETION_FIELD, SV_LIT("record component"));
    } else {
        StrList locals = gap_lsp_names_in_scope(&parse->cursor, offset);
        complete_list(&out, &locals, COMPLETION_VARIABLE, SV_LIT("local"));
        strlist_free(&locals);
        complete_keywords(&out);
        complete_definitions(&out, parse, &bindings->definition_names, defined, document);
        complete_vocabulary(&out);
    }
    strmap_free(&out.seen);
}
