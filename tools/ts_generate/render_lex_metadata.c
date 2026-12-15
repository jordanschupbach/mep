#include "render_lex_metadata.h"

void ts_render_reserved_init(TsRenderReserved *layout, const TsTokenSet *const *states, size_t count) {
    static const TsTokenSet empty = {0};
    *layout = (TsRenderReserved){0};
    array_push(&layout->sets, &empty);
    for (size_t i = 0; i < count; ++i) {
        size_t id = 0;
        while (id < layout->sets.len && ts_tokens_compare(layout->sets.items[id], states[i])) ++id;
        if (id == layout->sets.len) {
            array_push(&layout->sets, states[i]);
            const size_t size = ts_tokens_count(states[i]);
            if (layout->max_size < size) layout->max_size = size;
        }
        array_push(&layout->ids, id);
    }
}

void ts_render_reserved_free(TsRenderReserved *layout) {
    array_free(&layout->sets);
    array_free(&layout->ids);
}

void ts_render_lex_modes(const TsRenderLexMode *modes, size_t count, const TsRenderReserved *reserved,
                         bool with_reserved, Str *out) {
    str_appendf(out, "static const %s ts_lex_modes[STATE_COUNT] = {\n", with_reserved ? "TSLexerMode" : "TSLexMode");
    for (size_t i = 0; i < count; ++i) {
        const TsRenderLexMode mode = modes[i];
        str_appendf(out, "  [%zu] = {", i);
        if (mode.end_of_extra) {
            str_append(out, SV_LIT("(TSStateId)(-1),"));
        } else {
            str_appendf(out, ".lex_state = %zu", mode.lex_state);
            if (mode.external_state) str_appendf(out, ", .external_lex_state = %zu", mode.external_state);
            if (with_reserved && reserved->ids.items[i])
                str_appendf(out, ", .reserved_word_set_id = %zu", reserved->ids.items[i]);
        }
        str_append(out, SV_LIT("},\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
}

static void add_reserved_symbol(Str *out, TsRuleSymbol token, const void *context, TsRenderSymbolName name) {
    str_append(out, SV_LIT("    "));
    str_append(out, name(context, token));
    str_append(out, SV_LIT(",\n"));
}

void ts_render_reserved_words(const TsRenderReserved *reserved, const void *context, TsRenderSymbolName name, Str *out) {
    str_appendf(out, "static const TSSymbol ts_reserved_words[%zu][MAX_RESERVED_WORD_SET_SIZE] = {\n", reserved->sets.len);
    for (size_t i = 1; i < reserved->sets.len; ++i) {
        const TsTokenSet *tokens = reserved->sets.items[i];
        str_appendf(out, "  [%zu] = {\n", i);
        for (size_t t = ts_token_next_bit(&tokens->terminals, 0); t != SIZE_MAX; t = ts_token_next_bit(&tokens->terminals, t + 1))
            add_reserved_symbol(out, (TsRuleSymbol){TS_RULE_TERMINAL, t}, context, name);
        for (size_t t = ts_token_next_bit(&tokens->externals, 0); t != SIZE_MAX; t = ts_token_next_bit(&tokens->externals, t + 1))
            add_reserved_symbol(out, (TsRuleSymbol){TS_RULE_EXTERNAL, t}, context, name);
        if (tokens->eof) add_reserved_symbol(out, (TsRuleSymbol){TS_RULE_END, 0}, context, name);
        if (tokens->end_of_extra) add_reserved_symbol(out, (TsRuleSymbol){TS_RULE_END_OF_EXTRA, 0}, context, name);
        str_append(out, SV_LIT("  },\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
}

void ts_render_external_scanner(const TsRenderExternal *tokens, size_t token_count,
                                const TsTokenSet *const *states, size_t state_count,
                                const void *context, TsRenderSymbolName name, Str *out) {
    str_append(out, SV_LIT("enum ts_external_scanner_symbol_identifiers {\n"));
    for (size_t i = 0; i < token_count; ++i) {
        str_append(out, SV_LIT("  "));
        str_append(out, tokens[i].identifier);
        str_appendf(out, " = %zu,\n", i);
    }
    str_append(out, SV_LIT("};\n\nstatic const TSSymbol ts_external_scanner_symbol_map[EXTERNAL_TOKEN_COUNT] = {\n"));
    for (size_t i = 0; i < token_count; ++i) {
        str_append(out, SV_LIT("  ["));
        str_append(out, tokens[i].identifier);
        str_append(out, SV_LIT("] = "));
        str_append(out, name(context, tokens[i].symbol));
        str_append(out, SV_LIT(",\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
    str_appendf(out, "static const bool ts_external_scanner_states[%zu][EXTERNAL_TOKEN_COUNT] = {\n", state_count);
    for (size_t i = 0; i < state_count; ++i) {
        const TsTokenBits *externals = &states[i]->externals;
        size_t t = ts_token_next_bit(externals, 0);
        if (t == SIZE_MAX) continue;
        str_appendf(out, "  [%zu] = {\n", i);
        for (; t != SIZE_MAX; t = ts_token_next_bit(externals, t + 1)) {
            str_append(out, SV_LIT("    ["));
            str_append(out, tokens[t].identifier);
            str_append(out, SV_LIT("] = true,\n"));
        }
        str_append(out, SV_LIT("  },\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
}
