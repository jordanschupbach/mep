#ifndef MEP_TS_GENERATE_PARSE_ROWS_H
#define MEP_TS_GENERATE_PARSE_ROWS_H

#include "base/map.h"
#include "parse_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsParseTerminalRow {
    TsRuleSymbol symbol;
    ARRAY(TsParseActionView) actions;
    bool reusable;
} TsParseTerminalRow;

typedef struct TsParseRow {
    size_t id, core_id;
    size_t lex_state_id, external_lex_state_id;
    bool end_of_extra;
    ARRAY(TsParseTerminalRow) terminals;
    ARRAY(TsParseGotoView) gotos;
    TsTokenSet reserved;
} TsParseRow;

typedef ARRAY(TsParseRow) TsParseRows;

typedef struct TsParseRowEditor {
    TsParseRows *rows;
    size_t index;
    IntMap terminals, gotos;
} TsParseRowEditor;

void ts_parse_rows_free(TsParseRows *rows);
void ts_parse_rows_append(TsParseRows *rows, size_t id, size_t core_id);
void ts_parse_row_free(TsParseRow *row);
bool ts_parse_row_has_terminal(const TsParseRow *row, TsRuleSymbol symbol);

// An editor may outlive appends to the containing row array.
void ts_parse_row_editor_init(TsParseRowEditor *editor, TsParseRows *rows, size_t index);
void ts_parse_row_editor_free(TsParseRowEditor *editor);
// Entry pointers remain valid until the row's terminal array grows.
TsParseTerminalRow *ts_parse_row_get(const TsParseRowEditor *editor, TsRuleSymbol symbol);
TsParseTerminalRow *ts_parse_row_ensure(TsParseRowEditor *editor, TsRuleSymbol symbol);
void ts_parse_row_set_goto(TsParseRowEditor *editor, TsParseGotoView go);
void ts_parse_terminal_push(TsParseTerminalRow *entry, TsParseActionView action);
void ts_parse_row_default_action(TsParseRowEditor *editor, TsRuleSymbol symbol, TsParseActionView action, bool reusable);

#ifdef __cplusplus
}
#endif

#endif
