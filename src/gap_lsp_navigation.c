#include "gap_lsp_navigation.h"

#include "base/mem.h"
#include "gap_lsp_names.h"
#include "gap_lsp_source.h"

GapNativeRange gap_lsp_range(const GapCursor *cursor, uint32_t begin, uint32_t end) {
    GapNativeRange range;
    gap_lsp_position(&cursor->scanner, begin, &range.line, &range.col);
    gap_lsp_position(&cursor->scanner, end, &range.end_line, &range.end_col);
    return range;
}

static GapNativeRange token_range(const GapCursor *cursor, int token, bool inside_quotes) {
    const GapScanToken *item = &cursor->tokens.items[token];
    return inside_quotes ? gap_lsp_range(cursor, item->begin + 1, item->end - 1)
                         : gap_lsp_range(cursor, item->begin, item->end);
}

static GapNativeRange occurrence_range(const GapCursor *cursor, const GapOccurrence *item) {
    return token_range(cursor, item->tok, item->how == 's');
}

static const GapOccurrence *occurrence_at(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset) {
    return gap_binding_at(bindings, gap_lsp_token_at(&parse->cursor, offset));
}

void gap_lsp_definition(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset,
                        GapRangeEmit emit, void *ctx) {
    const GapOccurrence *occurrence = occurrence_at(parse, bindings, offset);
    if (!occurrence) return;
    const GapBinding *binding = &bindings->records.items[occurrence->binding];
    if (binding->kind != 'g') {
        emit(ctx, token_range(&parse->cursor, binding->decl_tok, false));
        return;
    }
    const GapTokenList *definitions = gap_binding_definitions(bindings, str_view(&binding->name));
    if (!definitions) return;
    for (size_t i = 0; i < definitions->len; i++) {
        int token = definitions->items[i];
        const GapOccurrence *definition = gap_binding_at(bindings, token);
        emit(ctx, token_range(&parse->cursor, token, definition && definition->how == 's'));
    }
}

void gap_lsp_references(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset,
                        GapReferenceEmit emit, void *ctx) {
    const GapOccurrence *occurrence = occurrence_at(parse, bindings, offset);
    if (!occurrence) return;
    const GapBinding *binding = &bindings->records.items[occurrence->binding];
    bool *declared = NULL;
    if (binding->kind == 'g') {
        const GapTokenList *definitions = gap_binding_definitions(bindings, str_view(&binding->name));
        if (definitions && definitions->len) {
            declared = xcalloc(parse->cursor.tokens.len, sizeof(*declared));
            for (size_t i = 0; i < definitions->len; i++) declared[definitions->items[i]] = true;
        }
    }
    for (size_t i = 0; i < bindings->occurrences.len; i++) {
        const GapOccurrence *item = &bindings->occurrences.items[i];
        if (item->binding != occurrence->binding) continue;
        emit(ctx, occurrence_range(&parse->cursor, item), item->how == 'd' || (declared && declared[item->tok]));
    }
    free(declared);
}

static bool can_rename(const GapBindings *bindings, const GapBinding *binding) {
    StrView name = str_view(&binding->name);
    return binding->kind != 'g' || (gap_binding_definitions(bindings, name) && !gap_lsp_known_global(name));
}

GapNativeRenameTarget gap_lsp_prepare_rename(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset) {
    const GapOccurrence *occurrence = occurrence_at(parse, bindings, offset);
    if (!occurrence) return (GapNativeRenameTarget){0};
    const GapBinding *binding = &bindings->records.items[occurrence->binding];
    if (!can_rename(bindings, binding)) return (GapNativeRenameTarget){0};
    return (GapNativeRenameTarget){true, occurrence_range(&parse->cursor, occurrence), str_view(&binding->name)};
}

static bool function_within(const GapTree *tree, int inner, int outer) {
    if (outer == 0) return true;
    if (inner <= 0 || outer < 0) return false;
    const GapNode *inside = &tree->nodes.items[inner];
    const GapNode *outside = &tree->nodes.items[outer];
    return inside->first >= outside->first && inside->last <= outside->last;
}

static bool rename_error(Str *error, StrView name, StrView reason) {
    if (error) {
        str_set(error, SV_LIT("'"));
        str_append(error, name);
        str_append(error, SV_LIT("' "));
        str_append(error, reason);
    }
    return false;
}

bool gap_lsp_rename(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset, StrView name,
                    GapRangeEmit emit, void *ctx, Str *error) {
    const GapOccurrence *occurrence = occurrence_at(parse, bindings, offset);
    if (!occurrence) {
        if (error) str_set(error, SV_LIT("no variable here"));
        return false;
    }
    const GapBinding *binding = &bindings->records.items[occurrence->binding];
    if (!can_rename(bindings, binding)) return rename_error(error, str_view(&binding->name), SV_LIT("is not defined in this file"));
    if (!gap_lsp_valid_identifier(name)) return rename_error(error, name, SV_LIT("is not a GAP identifier"));
    if (sv_eq(name, str_view(&binding->name))) return true;
    for (size_t i = 0; i < bindings->records.len; i++) {
        const GapBinding *other = &bindings->records.items[i];
        if (i == (size_t)occurrence->binding || !sv_eq(name, str_view(&other->name))) continue;
        if (binding->kind == 'g' || other->kind == 'g')
            return rename_error(error, name, SV_LIT("is already used in this file"));
        if (function_within(&parse->tree, other->func, binding->func) ||
            function_within(&parse->tree, binding->func, other->func))
            return rename_error(error, name, SV_LIT("is already a variable there"));
    }
    for (size_t i = 0; i < bindings->occurrences.len; i++) {
        const GapOccurrence *item = &bindings->occurrences.items[i];
        if (item->binding == occurrence->binding) emit(ctx, occurrence_range(&parse->cursor, item));
    }
    return true;
}
