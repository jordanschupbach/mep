#include "parse_rows.h"

void ts_parse_row_free(TsParseRow *row) {
    for (size_t i = 0; i < row->terminals.len; ++i) array_free(&row->terminals.items[i].actions);
    array_free(&row->terminals);
    array_free(&row->gotos);
    ts_tokens_free(&row->reserved);
}

void ts_parse_rows_free(TsParseRows *rows) {
    for (size_t i = 0; i < rows->len; ++i) ts_parse_row_free(&rows->items[i]);
    array_free(rows);
}

void ts_parse_rows_append(TsParseRows *rows, size_t id, size_t core_id) {
    array_push(rows, ((TsParseRow){.id = id, .core_id = core_id}));
}

static uint64_t symbol_key(TsRuleSymbol symbol) {
    return (uint64_t)symbol.index * 8 + symbol.kind;
}

bool ts_parse_row_has_terminal(const TsParseRow *row, TsRuleSymbol symbol) {
    for (size_t i = 0; i < row->terminals.len; ++i) {
        const TsRuleSymbol found = row->terminals.items[i].symbol;
        if (found.kind == symbol.kind && found.index == symbol.index) return true;
    }
    return false;
}

void ts_parse_row_editor_init(TsParseRowEditor *editor, TsParseRows *rows, size_t index) {
    *editor = (TsParseRowEditor){.rows = rows, .index = index};
    intmap_init(&editor->terminals, sizeof(size_t));
    intmap_init(&editor->gotos, sizeof(size_t));
    const TsParseRow *row = &rows->items[index];
    for (size_t i = 0; i < row->terminals.len; ++i)
        *(size_t *)intmap_put(&editor->terminals, symbol_key(row->terminals.items[i].symbol), NULL) = i;
    for (size_t i = 0; i < row->gotos.len; ++i)
        *(size_t *)intmap_put(&editor->gotos, row->gotos.items[i].symbol, NULL) = i;
}

void ts_parse_row_editor_free(TsParseRowEditor *editor) {
    intmap_free(&editor->gotos);
    intmap_free(&editor->terminals);
}

TsParseTerminalRow *ts_parse_row_get(const TsParseRowEditor *editor, TsRuleSymbol symbol) {
    const size_t *index = intmap_get(&editor->terminals, symbol_key(symbol));
    return index ? &editor->rows->items[editor->index].terminals.items[*index] : NULL;
}

static TsParseTerminalRow *ensure_terminal(TsParseRowEditor *editor, TsRuleSymbol symbol, bool *added) {
    TsParseRow *row = &editor->rows->items[editor->index];
    size_t *index = intmap_put(&editor->terminals, symbol_key(symbol), added);
    if (*added) {
        *index = row->terminals.len;
        array_push(&row->terminals, ((TsParseTerminalRow){.symbol = symbol, .reusable = true}));
    }
    return &row->terminals.items[*index];
}

TsParseTerminalRow *ts_parse_row_ensure(TsParseRowEditor *editor, TsRuleSymbol symbol) {
    bool added;
    return ensure_terminal(editor, symbol, &added);
}

void ts_parse_row_set_goto(TsParseRowEditor *editor, TsParseGotoView go) {
    TsParseRow *row = &editor->rows->items[editor->index];
    bool added;
    size_t *index = intmap_put(&editor->gotos, go.symbol, &added);
    if (added) {
        *index = row->gotos.len;
        array_push(&row->gotos, go);
    } else {
        row->gotos.items[*index] = go;
    }
}

void ts_parse_terminal_push(TsParseTerminalRow *entry, TsParseActionView action) {
    array_push(&entry->actions, action);
}

void ts_parse_row_default_action(TsParseRowEditor *editor, TsRuleSymbol symbol, TsParseActionView action, bool reusable) {
    bool added;
    TsParseTerminalRow *entry = ensure_terminal(editor, symbol, &added);
    if (added) {
        entry->reusable = reusable;
        ts_parse_terminal_push(entry, action);
    }
}
