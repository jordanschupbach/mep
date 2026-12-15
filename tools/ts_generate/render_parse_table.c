#include "render_parse_table.h"

#include "base/sort.h"

typedef ARRAY(TsRenderParseTerminal) Terminals;
typedef ARRAY(TsRenderParseGoto) Gotos;
typedef ARRAY(TsRenderCell) Cells;
typedef ARRAY(size_t) Offsets;

static int order_size(size_t a, size_t b) { return (a > b) - (a < b); }

static int order_terminal(const void *left, const void *right, void *context) {
    (void)context;
    return order_size(((const TsRenderParseTerminal *)left)->order, ((const TsRenderParseTerminal *)right)->order);
}

static int order_goto(const void *left, const void *right, void *context) {
    (void)context;
    const TsRuleSymbol a = ((const TsRenderParseGoto *)left)->symbol, b = ((const TsRenderParseGoto *)right)->symbol;
    return a.kind != b.kind ? order_size(a.kind, b.kind) : order_size(a.index, b.index);
}

static void sorted_terminals(const TsRenderParseInput *input, TsRenderParseRow row, Terminals *terminals) {
    array_resize(terminals, row.terminal_count);
    for (size_t i = 0; i < row.terminal_count; ++i)
        terminals->items[i] = input->terminal(input->context, row.terminals, i);
    sort_stable(terminals->items, terminals->len, sizeof(*terminals->items), order_terminal, NULL);
}

static void add_symbol(const TsRenderParseInput *input, Str *out, TsRuleSymbol symbol) {
    str_append(out, input->symbol_id(input->context, symbol));
}

static void render_dense(const TsRenderParseInput *input, TsRenderActions *actions, Terminals *terminals, Str *out) {
    str_append(out, SV_LIT("static const uint16_t ts_parse_table[LARGE_STATE_COUNT][SYMBOL_COUNT] = {\n"));
    Gotos gotos = ARRAY_INIT;
    for (size_t state = 0; state < input->dense_count; ++state) {
        const TsRenderParseRow row = input->row(input->context, state);
        str_appendf(out, "  [STATE(%zu)] = {\n", state);
        array_resize(&gotos, row.goto_count);
        for (size_t i = 0; i < row.goto_count; ++i) gotos.items[i] = input->go_to(row.gotos, i);
        sort_stable(gotos.items, gotos.len, sizeof(*gotos.items), order_goto, NULL);
        for (size_t i = 0; i < gotos.len; ++i) {
            const TsRenderParseGoto entry = gotos.items[i];
            str_append(out, SV_LIT("    ["));
            add_symbol(input, out, entry.symbol);
            str_appendf(out, "] = STATE(%zu),\n", entry.shift_extra ? state : entry.target);
        }
        sorted_terminals(input, row, terminals);
        for (size_t i = 0; i < terminals->len; ++i) {
            const TsRenderParseTerminal entry = terminals->items[i];
            const size_t id = ts_render_action_id(actions, entry.actions);
            str_append(out, SV_LIT("    ["));
            add_symbol(input, out, entry.symbol);
            str_appendf(out, "] = ACTIONS(%zu),\n", id);
        }
        str_append(out, SV_LIT("  },\n"));
    }
    array_free(&gotos);
    str_append(out, SV_LIT("};\n\n"));
}

static void render_small(const TsRenderParseInput *input, TsRenderActions *actions, Terminals *terminals, Str *out) {
    if (input->dense_count == input->count) return;
    str_append(out, SV_LIT("static const uint16_t ts_small_parse_table[] = {\n"));
    Offsets offsets = ARRAY_INIT;
    Cells cells = ARRAY_INIT;
    TsRenderBuckets buckets = ARRAY_INIT;
    size_t offset = 0;
    for (size_t state = input->dense_count; state < input->count; ++state) {
        const TsRenderParseRow row = input->row(input->context, state);
        sorted_terminals(input, row, terminals);
        array_clear(&cells);
        for (size_t i = 0; i < terminals->len; ++i) {
            const TsRenderParseTerminal entry = terminals->items[i];
            const size_t id = ts_render_action_id(actions, entry.actions);
            array_push(&cells, ((TsRenderCell){entry.symbol, id, false}));
        }
        for (size_t i = 0; i < row.goto_count; ++i) {
            const TsRenderParseGoto entry = input->go_to(row.gotos, i);
            array_push(&cells, ((TsRenderCell){entry.symbol, entry.shift_extra ? state : entry.target, true}));
        }
        const size_t width = ts_render_small_row(cells.items, cells.len, &buckets);
        array_push(&offsets, offset);
        str_appendf(out, "  [%zu] = %zu,\n", offset, buckets.len);
        offset += width;
        for (size_t i = 0; i < buckets.len; ++i) {
            const TsRenderBucket bucket = buckets.items[i];
            str_appendf(out, "    %s(%zu), %zu,\n", bucket.is_goto ? "STATE" : "ACTIONS", bucket.value, bucket.count);
            for (size_t j = 0; j < bucket.count; ++j) {
                str_append(out, SV_LIT("      "));
                add_symbol(input, out, cells.items[bucket.start + j].symbol);
                str_append(out, SV_LIT(",\n"));
            }
        }
    }
    str_append(out, SV_LIT("};\n\nstatic const uint32_t ts_small_parse_table_map[] = {\n"));
    for (size_t i = 0; i < offsets.len; ++i)
        str_appendf(out, "  [SMALL_STATE(%zu)] = %zu,\n", i + input->dense_count, offsets.items[i]);
    str_append(out, SV_LIT("};\n\n"));

    ts_render_buckets_free(&buckets);
    array_free(&cells);
    array_free(&offsets);
}

static void render_action(const TsRenderParseInput *input, Str *out, TsParseActionView action) {
    switch (action.kind) {
    case TS_PARSE_ACCEPT: str_append(out, SV_LIT(" ACCEPT_INPUT()")); break;
    case TS_PARSE_RECOVER: str_append(out, SV_LIT("RECOVER()")); break;
    case TS_PARSE_SHIFT_EXTRA: str_append(out, SV_LIT("SHIFT_EXTRA()")); break;
    case TS_PARSE_SHIFT:
        str_appendf(out, "%s(%zu)", action.is_repetition ? "SHIFT_REPEAT" : "SHIFT", action.state);
        break;
    case TS_PARSE_REDUCE:
        str_append(out, SV_LIT("REDUCE("));
        add_symbol(input, out, action.symbol);
        str_appendf(out, ", %zu, %d, %zu)", action.child_count, (int)action.dynamic_precedence, action.production_id);
        break;
    }
}

static void render_actions(const TsRenderParseInput *input, const TsRenderActions *actions, Str *out) {
    str_append(out, SV_LIT("static const TSParseActionEntry ts_parse_actions[] = {\n"));
    for (size_t i = 0; i < actions->entries.len; ++i) {
        const TsRenderActionEntry entry = actions->entries.items[i];
        str_appendf(out, "  [%zu] = {.entry = {.count = %zu, .reusable = %s}},", entry.offset,
                    entry.list.count, entry.list.reusable ? "true" : "false");
        for (size_t j = 0; j < entry.list.count; ++j) {
            str_append(out, SV_LIT(" "));
            render_action(input, out, input->action(entry.list.actions, j));
            str_append(out, SV_LIT(","));
        }
        str_append(out, SV_LIT("\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
}

void ts_render_parse_table(const TsRenderParseInput *input, Str *out) {
    TsRenderActions actions;
    ts_render_actions_init(&actions, input->action);
    Terminals terminals = ARRAY_INIT;
    render_dense(input, &actions, &terminals, out);
    render_small(input, &actions, &terminals, out);
    render_actions(input, &actions, out);
    array_free(&terminals);
    ts_render_actions_free(&actions);
}

typedef struct ParseRowsContext {
    const TsParseRows *rows;
    const void *symbols;
    size_t (*order)(const void *, TsRuleSymbol);
    StrView (*id)(const void *, TsRuleSymbol);
} ParseRowsContext;

static TsRenderParseRow read_parse_row(const void *context, size_t index) {
    const ParseRowsContext *input = context;
    const TsParseRow *row = &input->rows->items[index];
    return (TsRenderParseRow){row->terminals.items, row->gotos.items, row->terminals.len, row->gotos.len};
}

static TsRenderParseTerminal read_parse_terminal(const void *context, const void *entries, size_t index) {
    const ParseRowsContext *input = context;
    const TsParseTerminalRow *entry = &((const TsParseTerminalRow *)entries)[index];
    return (TsRenderParseTerminal){entry->symbol, input->order(input->symbols, entry->symbol),
                                   {entry->actions.items, entry->actions.len, entry->reusable}};
}

static TsRenderParseGoto read_parse_goto(const void *entries, size_t index) {
    const TsParseGotoView *entry = &((const TsParseGotoView *)entries)[index];
    return (TsRenderParseGoto){{TS_RULE_NONTERMINAL, entry->symbol}, entry->state, entry->shift_extra};
}

static TsParseActionView read_parse_action(const void *entries, size_t index) {
    return ((const TsParseActionView *)entries)[index];
}

static StrView read_parse_symbol_id(const void *context, TsRuleSymbol symbol) {
    const ParseRowsContext *input = context;
    return input->id(input->symbols, symbol);
}

void ts_render_parse_rows(const TsParseRows *rows, size_t dense_count, const void *context,
                          size_t (*symbol_order)(const void *, TsRuleSymbol),
                          StrView (*symbol_id)(const void *, TsRuleSymbol), Str *out) {
    const ParseRowsContext adapter = {rows, context, symbol_order, symbol_id};
    const TsRenderParseInput input = {&adapter, rows->len, dense_count, read_parse_row, read_parse_terminal,
                                      read_parse_goto, read_parse_action, read_parse_symbol_id};
    ts_render_parse_table(&input, out);
}
