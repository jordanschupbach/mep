#include "cobol_lsp_nav.h"

#include <ctype.h>

#include "cobol_format.h"

static bool word_is(const CobolLspUnitToken *token, const char *word) {
    return token->lex.kind == COBOL_LSP_WORD && sv_eq_cstr(str_view(&token->lex.value), word);
}

static CobolLspSpan token_span(const CobolLspUnitToken *token) {
    return (CobolLspSpan){token->line, token->lex.col, token->line, token->lex.end_col};
}

static const CobolLspIndices *lookup(const CobolLspParsedUnit *unit, StrView key) {
    return strmap_get(&unit->index.names, key);
}

bool cobol_lsp_call_target(const CobolLspSourceDocument *doc, StrView name, CobolLspDefinitionRef *out) {
    Str key = str_from(name);
    for (size_t i = 0; i < key.len; i++) key.ptr[i] = (char)tolower((unsigned char)key.ptr[i]);
    for (size_t i = 0; i < doc->units.len; i++) {
        const CobolLspIndexedCall *call = strmap_get(&doc->units.items[i]->parsed.index.calls, str_view(&key));
        if (call) {
            *out = (CobolLspDefinitionRef){i, call->item};
            str_free(&key);
            return true;
        }
    }
    str_free(&key);

    // Rosetta names the record after its CALL, using underscores in the program name.
    key = cobol_upper(name);
    for (size_t i = 0; i < key.len; i++) {
        if (key.ptr[i] == '_') key.ptr[i] = '-';
    }
    for (size_t i = 0; i < doc->units.len; i++) {
        const CobolLspParsedUnit *unit = &doc->units.items[i]->parsed;
        const CobolLspIndices *matches = lookup(unit, str_view(&key));
        if (!matches) continue;
        for (size_t j = 0; j < matches->len; j++) {
            const int item = matches->items[j];
            if (unit->items.items[item].level == 1) {
                *out = (CobolLspDefinitionRef){i, item};
                str_free(&key);
                return true;
            }
        }
    }
    str_free(&key);
    return false;
}

static bool qualified(const CobolLspParsedUnit *unit, int item, StrView qualifier) {
    for (int parent = unit->items.items[item].parent; parent >= 0; parent = unit->items.items[parent].parent) {
        if (sv_eq(unit->items.items[parent].key, qualifier)) return true;
    }
    return false;
}

bool cobol_lsp_resolve_word(const CobolLspSourceDocument *doc, const CobolLspParsedUnit *source,
                           int token, CobolLspDefinitionRef *out) {
    if (token < 0 || (size_t)token >= source->tokens.len) return false;
    const CobolLspUnitToken *tokens = source->tokens.items;
    const CobolLspUnitToken *t = &tokens[token];
    const StrView key = str_view(&t->lex.value);
    StrView qualifier = {0};
    if (source->tokens.len - (size_t)token > 2 &&
        (word_is(t + 1, "OF") || word_is(t + 1, "IN")) && t[2].lex.kind == COBOL_LSP_WORD) {
        qualifier = str_view(&t[2].lex.value);
    }

    CobolLspDefinitionRef first = {.item = -1}, best = {.item = -1};
    size_t count = 0;
    for (size_t i = 0; i < doc->units.len; i++) {
        const CobolLspParsedUnit *unit = &doc->units.items[i]->parsed;
        const CobolLspIndices *matches = lookup(unit, key);
        if (!matches) continue;
        count += matches->len;
        for (size_t j = 0; j < matches->len; j++) {
            const int item = matches->items[j];
            const CobolLspUnitItem *decl = &unit->items.items[item];
            const CobolLspDefinitionRef ref = {i, item};
            if (unit == source && decl->line == t->line && decl->col == t->lex.col) {
                *out = ref;
                return true;
            }
            if (first.item < 0) first = ref;
            if (best.item < 0 && qualifier.len && qualified(unit, item, qualifier)) best = ref;
        }
    }
    if (first.item < 0) return false;
    *out = count > 1 && best.item >= 0 ? best : first;
    return true;
}

CobolLspDefinitionResult cobol_lsp_definition(const CobolLspSourceDocument *doc, int line, int col) {
    CobolLspDefinitionResult result = {0};
    const CobolLspParsedUnit *own = &doc->own.parsed;
    const int copy = cobol_lsp_unit_copy_at(own, line, col);
    if (copy >= 0) {
        result.path = str_view(&doc->resolved.items[copy]);
        result.found = result.path.len != 0;
        return result;
    }
    const int index = cobol_lsp_unit_token_at(own, line, col);
    if (index < 0) return result;
    const CobolLspUnitToken *token = &own->tokens.items[index];
    CobolLspDefinitionRef ref;
    if (token->lex.kind == COBOL_LSP_STRING && index > 0 && word_is(token - 1, "CALL")) {
        result.found = cobol_lsp_call_target(doc, str_view(&token->lex.value), &ref);
    } else if (token->lex.kind == COBOL_LSP_WORD) {
        result.found = cobol_lsp_resolve_word(doc, own, index, &ref);
    }
    if (result.found) {
        const CobolLspSourceUnit *unit = doc->units.items[ref.unit];
        const CobolLspUnitItem *item = &unit->parsed.items.items[ref.item];
        if (ref.unit) result.path = str_view(&unit->path);
        result.range = (CobolLspSpan){item->line, item->col, item->line, item->end_col};
    }
    return result;
}

CobolLspUses cobol_lsp_references(const CobolLspSourceDocument *doc, int line, int col) {
    CobolLspUses uses = {0};
    const CobolLspParsedUnit *unit = &doc->own.parsed;
    const int index = cobol_lsp_unit_token_at(unit, line, col);
    if (index < 0 || unit->tokens.items[index].lex.kind != COBOL_LSP_WORD) return uses;
    const StrView key = str_view(&unit->tokens.items[index].lex.value);
    if (cobol_is_keyword(key)) return uses;
    const CobolLspIndices *matches = lookup(unit, key);
    for (size_t i = 0; i < unit->tokens.len; i++) {
        const CobolLspUnitToken *token = &unit->tokens.items[i];
        if (token->lex.kind != COBOL_LSP_WORD || !sv_eq(str_view(&token->lex.value), key)) continue;
        CobolLspUse use = {.range = token_span(token)};
        for (size_t j = 0; matches && j < matches->len; j++) {
            const CobolLspUnitItem *item = &unit->items.items[matches->items[j]];
            if (item->line == token->line && item->col == token->lex.col) {
                use.definition = true;
                break;
            }
        }
        array_push(&uses, use);
    }
    return uses;
}

CobolLspRenameResult cobol_lsp_prepare_rename(const CobolLspSourceDocument *doc, int line, int col) {
    const CobolLspParsedUnit *unit = &doc->own.parsed;
    const int index = cobol_lsp_unit_token_at(unit, line, col);
    if (index < 0) return (CobolLspRenameResult){0};
    const CobolLspUnitToken *token = &unit->tokens.items[index];
    if (token->lex.kind != COBOL_LSP_WORD || !lookup(unit, str_view(&token->lex.value))) {
        return (CobolLspRenameResult){0};
    }
    return (CobolLspRenameResult){true, token->lex.text, token_span(token)};
}

static bool valid_rename(StrView name) {
    if (!name.len || name.ptr[0] == '-' || name.ptr[name.len - 1] == '-') return false;
    for (size_t i = 0; i < name.len; i++) {
        if (!cobol_word_char(name.ptr[i])) return false;
    }
    return !cobol_is_keyword(name);
}

CobolLspEdits cobol_lsp_rename(const CobolLspSourceDocument *doc, int line, int col, StrView name, Str *error) {
    CobolLspEdits edits = {0};
    if (!cobol_lsp_prepare_rename(doc, line, col).found) {
        str_set(error, SV_LIT("only names this file defines can be renamed (a copybook's are shared)"));
        return edits;
    }
    if (!valid_rename(name)) {
        str_set(error, SV_LIT("'"));
        str_append(error, name);
        str_append_cstr(error, "' is not a COBOL user-defined word");
        return edits;
    }
    CobolLspUses uses = cobol_lsp_references(doc, line, col);
    for (size_t i = 0; i < uses.len; i++) {
        array_push(&edits, ((CobolLspEdit){uses.items[i].range, str_from(name)}));
    }
    array_free(&uses);
    return edits;
}

CobolLspEdits cobol_lsp_format(const StrView *lines, size_t count, int first, int last, Str *error) {
    CobolLspEdits edits = {0};
    Str input = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&input, '\n');
        str_append(&input, lines[i]);
    }
    const CobolFormatOptions options = COBOL_FORMAT_OPTIONS_DEFAULT;
    CobolFormatResult result = cobol_format(str_view(&input), options);
    str_free(&input);
    if (!result.ok) {
        str_clear(error);
        if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
        str_append_cstr(error, result.error);
        str_free(&result.text);
        return edits;
    }

    StrView rest = sv_make(str_cstr(&result.text), result.text.len), line;
    size_t index = 0;
    while (sv_split_next(&rest, '\n', &line)) {
        if (index == count) {
            index++;
            break;
        }
        const int row = (int)index;
        if (row >= first && (last < 0 || row <= last) && !sv_eq(line, lines[index])) {
            CobolLspEdit edit = {{row, 0, row, (int)lines[index].len}, str_from(line)};
            array_push(&edits, edit);
        }
        index++;
    }
    if (index != count) {
        cobol_lsp_edits_free(&edits);
        str_set(error, SV_LIT("formatting changed the number of lines"));
    }
    str_free(&result.text);
    return edits;
}

void cobol_lsp_edits_free(CobolLspEdits *edits) {
    for (size_t i = 0; i < edits->len; i++) str_free(&edits->items[i].replacement);
    array_free(edits);
}
