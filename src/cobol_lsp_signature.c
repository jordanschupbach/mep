#include "cobol_lsp_signature.h"

#include <ctype.h>

#include "cobol_lsp_nav.h"

static bool word_is(const CobolLspUnitToken *token, const char *word) {
    return token->lex.kind == COBOL_LSP_WORD && sv_eq_cstr(str_view(&token->lex.value), word);
}

static bool passing_mode(StrView word) {
    return sv_eq_cstr(word, "BY") || sv_eq_cstr(word, "REFERENCE") ||
           sv_eq_cstr(word, "CONTENT") || sv_eq_cstr(word, "VALUE");
}

static bool equal_lower(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++) {
        if (tolower((unsigned char)a.ptr[i]) != tolower((unsigned char)b.ptr[i])) return false;
    }
    return true;
}

static void using_params(CobolLspSignature *signature) {
    const StrView label = str_view(&signature->label);
    const StrView using_word = SV_LIT(" USING ");
    Str uppercase = cobol_upper(label);
    size_t i = sv_find(str_view(&uppercase), using_word, 0);
    if (i != SV_NPOS) {
        i += using_word.len;
        while (i < label.len) {
            while (i < label.len && isspace((unsigned char)label.ptr[i])) i++;
            const size_t start = i;
            while (i < label.len && !isspace((unsigned char)label.ptr[i])) i++;
            if (i > start && !passing_mode(sv_sub(str_view(&uppercase), start, i - start))) {
                strlist_push(&signature->params, sv_sub(label, start, i - start));
            }
        }
    }
    str_free(&uppercase);
}

static CobolLspSignature make_signature(const CobolLspUnitItem *item, StrView call) {
    CobolLspSignature signature = {.found = true};
    CobolLspDocText docs = cobol_lsp_item_doc(item);

    str_append_cstr(&signature.label, "CALL \"");
    str_append(&signature.label, call);
    str_append_cstr(&signature.label, "\" USING ");
    str_append(&signature.label, item->name);
    for (size_t i = 0; i < docs.calls.len; i++) {
        const CobolLspDocCallText *entry = &docs.calls.items[i];
        if (!equal_lower(str_view(&entry->name), call)) continue;
        const StrView label = str_view(&entry->line);
        const size_t note = sv_find(label, SV_LIT(" ("), 0);
        str_set(&signature.label, sv_sub(label, 0, note));
        break;
    }
    using_params(&signature);
    signature.documentation = strlist_join(&docs.body, SV_LIT("\n"));
    cobol_lsp_doc_free(&docs);
    return signature;
}

CobolLspSignature cobol_lsp_signature_at(const CobolLspSourceDocument *doc, int line, int col) {
    const CobolLspParsedUnit *unit = &doc->own.parsed;
    const CobolLspUnitToken *tokens = unit->tokens.items;
    size_t first = 0, end = unit->tokens.len;
    while (first < end) {
        const size_t i = first + (end - first) / 2;
        if (tokens[i].line < line || (tokens[i].line == line && tokens[i].lex.col < col)) first = i + 1;
        else end = i;
    }
    if (!first) return (CobolLspSignature){0};
    const size_t last = first - 1;
    int operands = 0;
    bool using_seen = false;
    for (size_t i = last, steps = 0; i > 0 && steps < 200; i--, steps++) {
        const CobolLspUnitToken *token = &tokens[i];
        if (token->lex.kind == COBOL_LSP_PERIOD) break;
        if (word_is(token, "USING")) using_seen = true;
        const StrView value = str_view(&token->lex.value);
        if (!using_seen && (token->lex.kind == COBOL_LSP_WORD || token->lex.kind == COBOL_LSP_STRING) &&
            !passing_mode(value)) operands++;
        if (token->lex.kind != COBOL_LSP_STRING || !word_is(token - 1, "CALL")) continue;
        CobolLspDefinitionRef ref;
        if (!using_seen || !cobol_lsp_call_target(doc, value, &ref)) break;

        const CobolLspUnitItem *item = &doc->units.items[ref.unit]->parsed.items.items[ref.item];
        CobolLspSignature signature = make_signature(item, value);
        const CobolLspUnitToken *tail = &tokens[last];
        const bool inside = tail->line == line && tail->lex.end_col == col && tail->lex.kind == COBOL_LSP_WORD &&
                            !word_is(tail, "USING");
        signature.active_param = operands > inside ? operands - inside : 0;
        if (signature.params.len && (size_t)signature.active_param >= signature.params.len) {
            signature.active_param = (int)signature.params.len - 1;
        }
        return signature;
    }
    return (CobolLspSignature){0};
}

void cobol_lsp_signature_free(CobolLspSignature *signature) {
    str_free(&signature->label);
    strlist_free(&signature->params);
    str_free(&signature->documentation);
}
