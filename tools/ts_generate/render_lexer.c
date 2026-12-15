#include "render_lexer.h"
#include "base/mem.h"

#include "base/map.h"

#include <inttypes.h>

enum { large_range_count = 8 };

static void character(Str *out, uint32_t c) {
    switch (c) {
    case '\'': str_append(out, SV_LIT("'\\''")); return;
    case '\\': str_append(out, SV_LIT("'\\\\'")); return;
    case '\f': str_append(out, SV_LIT("'\\f'")); return;
    case '\n': str_append(out, SV_LIT("'\\n'")); return;
    case '\t': str_append(out, SV_LIT("'\\t'")); return;
    case '\r': str_append(out, SV_LIT("'\\r'")); return;
    default: break;
    }
    if (!c) str_append(out, SV_LIT("0"));
    else if (c >= ' ' && c <= '~') str_appendf(out, "'%c'", (int)c);
    else str_appendf(out, "0x%02" PRIx32, c);
}

static void inclusive(Str *out, TsCharRange range) {
    const uint32_t start = range.start, end = range.end;
    if (!start) {
        str_append(out, end ? SV_LIT("(!eof && lookahead <= ") : SV_LIT("(!eof && lookahead == 0"));
        character(out, end);
        str_append(out, SV_LIT(")"));
    } else if (end <= start + 1) {
        str_append(out, SV_LIT("lookahead == "));
        character(out, start);
        if (end > start) {
            str_append(out, SV_LIT(" ||\n          lookahead == "));
            character(out, end);
        }
    } else {
        str_append(out, SV_LIT("("));
        character(out, start);
        str_append(out, SV_LIT(" <= lookahead && lookahead <= "));
        character(out, end);
        str_append(out, SV_LIT(")"));
    }
}

static void exclusive(Str *out, TsCharRange range) {
    const uint32_t start = range.start, end = range.end;
    if (end <= start + 1) {
        str_append(out, SV_LIT("lookahead != "));
        character(out, start);
        if (end > start) {
            str_append(out, SV_LIT(" &&\n          lookahead != "));
            character(out, end);
        }
    } else if (start) {
        str_append(out, SV_LIT("(lookahead < "));
        character(out, start);
        str_append(out, SV_LIT(" || "));
        character(out, end);
        str_append(out, SV_LIT(" < lookahead)"));
    } else {
        str_append(out, SV_LIT("lookahead > "));
        character(out, end);
    }
}

static void conditions(Str *out, const TsCharSet *characters, bool included) {
    TsCharSet ranges = ARRAY_INIT;
    ts_chars_scalar_ranges(characters, &ranges);
    for (size_t i = 0; i < ranges.len; ++i) {
        if (i) str_append(out, included ? SV_LIT(" ||\n          ") : SV_LIT(" &&\n          "));
        if (included) inclusive(out, ranges.items[i]);
        else exclusive(out, ranges.items[i]);
    }
    ts_chars_free(&ranges);
}

static bool simple_edge(const TsRenderLexEdge *edge, TsCharSet *ranges) {
    if (!edge->main_token) return false;
    ts_chars_scalar_ranges(edge->characters, ranges);
    for (size_t i = 0; i < ranges->len; ++i) {
        const TsCharRange range = ranges->items[i];
        if (range.end > range.start + 1 || range.end > 0xffff) return false;
    }
    return true;
}

static size_t advance_map(Str *out, const TsRenderLexState *state, TsCharSet *excluded) {
    TsCharSet ranges = ARRAY_INIT;
    size_t leading = 0, range_count = 0;
    while (leading < state->count && simple_edge(&state->edges[leading], &ranges))
        range_count += state->edges[leading++].characters->len;
    if (range_count < large_range_count) {
        ts_chars_free(&ranges);
        return 0;
    }
    str_append(out, SV_LIT("      ADVANCE_MAP(\n"));
    for (size_t i = 0; i < leading; ++i) {
        const TsRenderLexEdge edge = state->edges[i];
        ts_chars_scalar_ranges(edge.characters, &ranges);
        for (size_t j = 0; j < ranges.len; ++j) {
            const TsCharRange range = ranges.items[j];
            str_append(out, SV_LIT("        "));
            character(out, range.start);
            str_appendf(out, ", %zu,\n", edge.target);
            if (range.end > range.start) {
                str_append(out, SV_LIT("        "));
                character(out, range.end);
                str_appendf(out, ", %zu,\n", edge.target);
            }
        }
        ts_chars_add(excluded, edge.characters);
    }
    str_append(out, SV_LIT("      );\n"));
    ts_chars_free(&ranges);
    return leading;
}

static size_t choose_charset(TsCharSet *asserted, TsCharSet *negated, const TsCharSet *excluded,
                              const TsRenderLexCharset *sets, size_t count) {
    if (asserted->len < large_range_count) return SIZE_MAX;
    size_t best = SIZE_MAX, cost = asserted->len;
    TsCharSet chosen = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        TsCharSet a = ARRAY_INIT, b = ARRAY_INIT, overlap = ARRAY_INIT;
        ts_chars_copy(&a, asserted);
        ts_chars_copy(&b, sets[i].characters);
        ts_chars_remove_intersection(&a, &b, &overlap);
        if (overlap.len) {
            TsCharSet additions = ARRAY_INIT, removals = ARRAY_INIT;
            ts_chars_simplify(&a, excluded, &additions);
            ts_chars_simplify(&b, excluded, &removals);
            const size_t candidate = additions.len + removals.len;
            if (candidate < asserted->len && candidate <= cost) {
                ts_chars_free(&chosen);
                ts_chars_free(negated);
                chosen = additions;
                *negated = removals;
                additions = removals = (TsCharSet){0};
                best = i;
                cost = candidate;
            }
            ts_chars_free(&additions);
            ts_chars_free(&removals);
        }
        ts_chars_free(&a);
        ts_chars_free(&b);
        ts_chars_free(&overlap);
    }
    if (best != SIZE_MAX) {
        ts_chars_free(asserted);
        *asserted = chosen;
    }
    return best;
}

static void emit_edge(Str *out, TsRenderLexEdge edge, TsCharSet *excluded, TsRenderLexCharset *sets, size_t count) {
    TsCharSet asserted = ARRAY_INIT, negated = ARRAY_INIT;
    ts_chars_simplify(edge.characters, excluded, &asserted);
    size_t large = choose_charset(&asserted, &negated, excluded, sets, count);
    ts_chars_add(excluded, edge.characters);
    const bool positive = large != SIZE_MAX || asserted.len, negative = negated.len != 0;
    str_append(out, SV_LIT("      "));
    if (positive || negative) str_append(out, SV_LIT("if ("));
    if (positive && negative) str_append(out, SV_LIT("("));
    if (large != SIZE_MAX) {
        TsRenderLexCharset *set = &sets[large];
        set->used = true;
        const bool eof = ts_chars_contains(set->characters, 0, 1);
        if (eof) str_append(out, SV_LIT("(!eof && "));
        str_append(out, SV_LIT("set_contains("));
        str_append(out, set->name);
        str_appendf(out, ", %zu, lookahead)", set->characters->len);
        if (eof) str_append(out, SV_LIT(")"));
    }
    if (asserted.len) {
        if (large != SIZE_MAX) str_append(out, SV_LIT(" ||\n          "));
        const bool included = !ts_chars_contains(&asserted, 0x10ffff, 0x110000);
        if (!included) {
            ts_chars_negate(&asserted);
            ts_chars_add_range(&asserted, 0, 0, 1);
        }
        conditions(out, &asserted, included);
    }
    if (negative) {
        if (positive) str_append(out, SV_LIT(") &&\n          "));
        conditions(out, &negated, false);
    }
    if (positive || negative) str_append(out, SV_LIT(") "));
    str_appendf(out, "%s(%zu);\n", edge.main_token ? "ADVANCE" : "SKIP", edge.target);
    ts_chars_free(&asserted);
    ts_chars_free(&negated);
}

void ts_render_lex_function(StrView name, const TsRenderLexState *states, size_t count,
                            TsRenderLexCharset *sets, size_t set_count, Str *out) {
    str_append(out, SV_LIT("static bool "));
    str_append(out, name);
    str_append(out, SV_LIT("(TSLexer *lexer, TSStateId state) {\n"
                           "  START_LEXER();\n  eof = lexer->eof(lexer);\n  switch (state) {\n"));
    for (size_t i = 0; i < count; ++i) {
        const TsRenderLexState *state = &states[i];
        str_appendf(out, "    case %zu:\n", i);
        if (state->accept.ptr) {
            str_append(out, SV_LIT("      ACCEPT_TOKEN("));
            str_append(out, state->accept);
            str_append(out, SV_LIT(");\n"));
        }
        if (state->eof_target != SIZE_MAX) str_appendf(out, "      if (eof) ADVANCE(%zu);\n", state->eof_target);
        TsCharSet excluded = ARRAY_INIT;
        const size_t start = advance_map(out, state, &excluded);
        for (size_t j = start; j < state->count; ++j) emit_edge(out, state->edges[j], &excluded, sets, set_count);
        ts_chars_free(&excluded);
        str_append(out, SV_LIT("      END_STATE();\n"));
    }
    str_append(out, SV_LIT("    default:\n      return false;\n  }\n}\n\n"));
}

void ts_render_lex_charsets(const TsRenderLexCharset *sets, size_t count, Str *out) {
    TsCharSet ranges = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (!sets[i].used) continue;
        str_append(out, SV_LIT("static const TSCharacterRange "));
        str_append(out, sets[i].name);
        str_append(out, SV_LIT("[] = {\n"));
        ts_chars_scalar_ranges(sets[i].characters, &ranges);
        for (size_t j = 0; j < ranges.len; ++j) {
            if (!j) str_append(out, SV_LIT("  "));
            else str_append(out, j % 8 ? SV_LIT(" ") : SV_LIT("\n  "));
            str_append(out, SV_LIT("{"));
            character(out, ranges.items[j].start);
            str_append(out, SV_LIT(", "));
            character(out, ranges.items[j].end);
            str_append(out, SV_LIT("},"));
        }
        str_append(out, SV_LIT("\n};\n\n"));
    }
    ts_chars_free(&ranges);
}

void ts_render_charset_names(const TsRenderCharsetName *sets, size_t count, Str *names) {
    IntMap occurrences;
    intmap_init(&occurrences, sizeof(size_t));
    for (size_t i = 0; i < count; ++i) {
        const TsRenderCharsetName entry = sets[i];
        size_t *number = intmap_put(&occurrences, entry.terminal, NULL);
        if (entry.terminal == SIZE_MAX) str_append(&names[i], SV_LIT("extras"));
        else str_append(&names[i], entry.symbol_id);
        str_appendf(&names[i], "_character_set_%zu", ++*number);
    }
    intmap_free(&occurrences);
}

void ts_render_lex_dfa(StrView name, const TsLexDfaStates *dfa, TsRenderSymbolName symbol_name, const void *context,
                       TsRenderLexCharset *sets, size_t set_count, Str *out) {
    Arena scratch;
    arena_init(&scratch);
    TsRenderLexState *states = arena_calloc(&scratch, dfa->len, sizeof(*states));
    for (size_t i = 0; i < dfa->len; ++i) {
        const TsLexDfaState *source = &dfa->items[i];
        TsRenderLexEdge *edges = arena_calloc(&scratch, source->advance.len, sizeof(*edges));
        for (size_t j = 0; j < source->advance.len; ++j) {
            const TsLexDfaAdvance *advance = &source->advance.items[j];
            edges[j] = (TsRenderLexEdge){&advance->characters, advance->state, advance->in_main_token};
        }
        StrView accept = {0};
        if (source->accept == TS_LEX_DFA_TOKEN)
            accept = symbol_name(context, (TsRuleSymbol){TS_RULE_TERMINAL, source->terminal});
        else if (source->accept == TS_LEX_DFA_EOF)
            accept = symbol_name(context, (TsRuleSymbol){TS_RULE_END, 0});
        states[i] = (TsRenderLexState){accept, source->eof_state, edges, source->advance.len};
    }
    ts_render_lex_function(name, states, dfa->len, sets, set_count, out);
    arena_free(&scratch);
}
