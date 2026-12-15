#include "sql_parse_core.h"

enum ChunkToken { CHUNK_SEMI, CHUNK_WS, CHUNK_OTHER, CHUNK_EXPLAIN, CHUNK_CREATE, CHUNK_TEMP, CHUNK_TRIGGER, CHUNK_END };

bool sql_chunk_next(SqlChunkScan *scan, SqlLexToken token, int index, SqlChunk *bounds) {
    // sqlite3_complete() state transitions, indexed by state and token class.
    static const unsigned char transitions[8][8] = {
        {1, 0, 2, 3, 4, 2, 2, 2}, {1, 1, 2, 3, 4, 2, 2, 2},
        {1, 2, 2, 2, 2, 2, 2, 2}, {1, 3, 3, 2, 4, 2, 2, 2},
        {1, 4, 2, 2, 2, 4, 5, 2}, {6, 5, 5, 5, 5, 5, 5, 5},
        {6, 6, 5, 5, 5, 5, 5, 7}, {1, 7, 5, 5, 5, 5, 5, 5},
    };
    enum ChunkToken kind = CHUNK_OTHER;
    switch (token.type) {
        case SQL_TOK_SEMI: kind = CHUNK_SEMI; break;
        case SQL_TOK_COMMENT: kind = CHUNK_WS; break;
        case SQL_TOK_EXPLAIN: kind = CHUNK_EXPLAIN; break;
        case SQL_TOK_CREATE: kind = CHUNK_CREATE; break;
        case SQL_TOK_TEMP: kind = CHUNK_TEMP; break;
        case SQL_TOK_TRIGGER: kind = CHUNK_TRIGGER; break;
        case SQL_TOK_END: kind = CHUNK_END; break;
        case SQL_TOK_EOF: break;
        default: break;
    }
    if (token.type == SQL_TOK_EOF) {
        if (scan->first && scan->first == index) return false;
    } else {
        scan->state = transitions[scan->state][kind];
        if (scan->state != 1 || kind != CHUNK_SEMI) return false;
    }
    const int stop = token.start + token.len;
    *bounds = (SqlChunk){scan->first, index + 1, scan->start, stop};
    scan->first = index + 1;
    scan->start = stop;
    return true;
}

static bool id_or_fallback(SqlTokenKind type) {
    return type == SQL_TOK_ID || sql_is_fallback(type);
}

bool sql_parse_id(SqlTokenKind type) {
    return type == SQL_TOK_INDEXED || id_or_fallback(type);
}

bool sql_parse_ids(SqlTokenKind type) {
    return type == SQL_TOK_STRING || id_or_fallback(type);
}

bool sql_parse_idj(SqlTokenKind type) {
    return type == SQL_TOK_JOIN_KW || sql_parse_id(type);
}

bool sql_parse_nm(SqlTokenKind type) {
    return type == SQL_TOK_STRING || sql_parse_idj(type);
}

bool sql_parse_term(SqlTokenKind type) {
    switch (type) {
        case SQL_TOK_NULL: case SQL_TOK_FLOAT: case SQL_TOK_BLOB: case SQL_TOK_STRING:
        case SQL_TOK_INTEGER: case SQL_TOK_CTIME_KW: case SQL_TOK_QNUMBER:
            return true;
        default: return false;
    }
}

int sql_parse_infix(SqlTokenKind type, int min_prec, bool no_top_and) {
    int prec;
    switch (type) {
        case SQL_TOK_OR: prec = kOr; break;
        case SQL_TOK_AND:
            if (no_top_and) return 0;
            prec = kAnd;
            break;
        case SQL_TOK_EQ: case SQL_TOK_NE: case SQL_TOK_IS: case SQL_TOK_LIKE_KW:
        case SQL_TOK_MATCH: case SQL_TOK_NOT: case SQL_TOK_BETWEEN: case SQL_TOK_IN:
        case SQL_TOK_IS_NULL: case SQL_TOK_NOT_NULL: prec = kEq; break;
        case SQL_TOK_LT: case SQL_TOK_LE: case SQL_TOK_GT: case SQL_TOK_GE: prec = kCmp; break;
        case SQL_TOK_BIT_AND: case SQL_TOK_BIT_OR: case SQL_TOK_LSHIFT: case SQL_TOK_RSHIFT:
            prec = kBit;
            break;
        case SQL_TOK_PLUS: case SQL_TOK_MINUS: prec = kAdd; break;
        case SQL_TOK_STAR: case SQL_TOK_SLASH: case SQL_TOK_REM: prec = kMul; break;
        case SQL_TOK_CONCAT: case SQL_TOK_PTR: prec = kConcat; break;
        case SQL_TOK_COLLATE: prec = kCollate; break;
        default: return 0;
    }
    return prec >= min_prec ? prec : 0;
}

static bool digit(char c, bool hex) {
    return (c >= '0' && c <= '9') ||
           (hex && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')));
}

void sql_parse_qnumber_error(Str *error, StrView token) {
    // SQLite reports the partially rewritten buffer at the last invalid separator.
    Str buffer = STR_INIT;
    str_append(&buffer, token);
    const bool hex = token.len >= 2 && buffer.ptr[0] == '0' && (buffer.ptr[1] == 'x' || buffer.ptr[1] == 'X');
    size_t out = 0;
    for (size_t in = 0; in < token.len; ++in) {
        if (buffer.ptr[in] != '_') {
            buffer.ptr[out++] = buffer.ptr[in];
        } else if (in == 0 || !digit(buffer.ptr[in - 1], hex) || !digit(buffer.ptr[in + 1], hex)) {
            str_clear(error);
            str_appendf(error, "unrecognized token: \"%s\"", buffer.ptr);
        }
    }
    str_free(&buffer);
}

bool sql_is_dot_command_line(StrView line) {
    return line.len && line.ptr[0] == '.';
}

void sql_cursor_add(SqlParseCursor *cursor, int index, SqlTokenKind type) {
    if (type == SQL_TOK_COMMENT || type == SQL_TOK_EOF) return;
    const SqlParseTokenRef ref = {index, type};
    array_push(&cursor->significant, ref);
}

void sql_cursor_free(SqlParseCursor *cursor) {
    array_free(&cursor->significant);
    cursor->pos = 0;
}

SqlParseTokenRef sql_cursor_peek(const SqlParseCursor *cursor, size_t ahead) {
    if (cursor->pos >= cursor->significant.len || ahead >= cursor->significant.len - cursor->pos) {
        return (SqlParseTokenRef){cursor->eof_index, SQL_TOK_EOF};
    }
    return cursor->significant.items[cursor->pos + ahead];
}

int sql_cursor_last(const SqlParseCursor *cursor) {
    if (!cursor->significant.len) return cursor->eof_index;
    const size_t pos = cursor->pos ? cursor->pos - 1 : 0;
    return cursor->significant.items[pos].index;
}

int sql_cursor_advance(SqlParseCursor *cursor) {
    const SqlParseTokenRef token = sql_cursor_peek(cursor, 0);
    if (token.type != SQL_TOK_EOF) ++cursor->pos;
    return token.index;
}

bool sql_cursor_accept(SqlParseCursor *cursor, SqlTokenKind type) {
    if (sql_cursor_peek(cursor, 0).type != type) return false;
    sql_cursor_advance(cursor);
    return true;
}

void sql_parse_syntax_message(Str *out, SqlTokenKind type, StrView text) {
    if (type == SQL_TOK_EOF) {
        str_append_cstr(out, "incomplete input");
        return;
    }
    str_append_cstr(out, type == SQL_TOK_ILLEGAL ? "unrecognized token: \"" : "near \"");
    str_append(out, text);
    str_append_cstr(out, type == SQL_TOK_ILLEGAL ? "\"" : "\": syntax error");
}

bool sql_parse_action_is_syntax(StrView message) {
    // sqlite3DequoteNumber raises a syntax diagnostic from a parser action.
    return sv_starts_with(message, SV_LIT("unrecognized token"));
}

bool sql_shell_settled(StrView text, bool (*has_incomplete_parse)(StrView)) {
    SqlLexer lexer = {.text = text};
    SqlLexToken token;
    SqlTokenKind last = SQL_TOK_EOF;
    while (sql_lex_next(&lexer, &token)) {
        if (token.type != SQL_TOK_COMMENT && token.type != SQL_TOK_EOF) last = token.type;
    }
    return last == SQL_TOK_EOF || (last == SQL_TOK_SEMI && !has_incomplete_parse(text));
}

void sql_blank_dot_commands(Str *out, StrView text, bool (*has_incomplete_parse)(StrView)) {
    const size_t base = out->len;
    str_append(out, text);
    size_t pending = 0;
    for (size_t start = 0; start < text.len;) {
        size_t end = sv_find_char(text, '\n', start);
        if (end == SV_NPOS) end = text.len;
        if (sql_is_dot_command_line(sv_sub(text, start, end - start)) &&
            sql_shell_settled(sv_sub(text, pending, start - pending), has_incomplete_parse)) {
            memset(out->ptr + base + start, ' ', end - start);
            pending = end;
        }
        if (end == text.len) break;
        start = end + 1;
    }
}

bool sql_parse_explain(SqlParseCursor *cursor, int *mode) {
    *mode = 0;
    if (!sql_cursor_accept(cursor, SQL_TOK_EXPLAIN)) return true;
    *mode = 1;
    if (!sql_cursor_accept(cursor, SQL_TOK_QUERY)) return true;
    if (!sql_cursor_accept(cursor, SQL_TOK_PLAN)) return false;
    *mode = 2;
    return true;
}

static bool is_suffix(SqlParseCursor *cursor, bool *negated) {
    *negated = sql_cursor_accept(cursor, SQL_TOK_NOT);
    if (!sql_cursor_accept(cursor, SQL_TOK_DISTINCT)) return true;
    if (!sql_cursor_accept(cursor, SQL_TOK_FROM)) return false;
    *negated = !*negated;
    return true;
}



bool sql_parse_statement_end(SqlParseCursor *cursor, int *last) {
    *last = sql_cursor_last(cursor);
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    if (type == SQL_TOK_SEMI) {
        *last = sql_cursor_advance(cursor);
        return true;
    }
    return type == SQL_TOK_EOF;
}

static void transaction_options(SqlParseCursor *cursor, bool begin) {
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    if (begin && (type == SQL_TOK_DEFERRED || type == SQL_TOK_IMMEDIATE || type == SQL_TOK_EXCLUSIVE))
        sql_cursor_advance(cursor);
    if (sql_cursor_accept(cursor, SQL_TOK_TRANSACTION) && sql_parse_nm(sql_cursor_peek(cursor, 0).type))
        sql_cursor_advance(cursor);
}

bool sql_parse_exists_clause(SqlParseCursor *cursor, bool negated, bool *present) {
    if (!sql_cursor_accept(cursor, SQL_TOK_IF)) return true;
    if (negated && !sql_cursor_accept(cursor, SQL_TOK_NOT)) return false;
    if (!sql_cursor_accept(cursor, SQL_TOK_EXISTS)) return false;
    *present = true;
    return true;
}

static bool pragma_value(SqlParseCursor *cursor, int *first, int *last) {
    *first = sql_cursor_peek(cursor, 0).index;
    const bool signed_value = sql_cursor_accept(cursor, SQL_TOK_MINUS) || sql_cursor_accept(cursor, SQL_TOK_PLUS);
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    const bool number = type == SQL_TOK_INTEGER || type == SQL_TOK_FLOAT;
    if (!number && (signed_value || !(type == SQL_TOK_ON || type == SQL_TOK_DELETE ||
                                     type == SQL_TOK_DEFAULT || sql_parse_nm(type)))) return false;
    *last = sql_cursor_advance(cursor);
    return true;
}

static bool module_argument(SqlParseCursor *cursor, int *first, int *last, bool *done) {
    *first = -1;
    *last = -1;
    int depth = 0;
    for (;;) {
        const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
        if (type == SQL_TOK_EOF || type == SQL_TOK_ILLEGAL) return false;
        if (depth == 0 && (type == SQL_TOK_RP || type == SQL_TOK_COMMA)) {
            sql_cursor_advance(cursor);
            *done = type == SQL_TOK_RP;
            return true;
        }
        if (type == SQL_TOK_LP) ++depth;
        if (type == SQL_TOK_RP) --depth;
        *last = sql_cursor_advance(cursor);
        if (*first < 0) *first = *last;
    }
}

SqlTableItemNext sql_parse_table_item_next(SqlParseCursor *cursor) {
    if (!sql_cursor_accept(cursor, SQL_TOK_COMMA)) return SQL_TABLE_ITEMS_END;
    switch (sql_cursor_peek(cursor, 0).type) {
        case SQL_TOK_CONSTRAINT: case SQL_TOK_PRIMARY: case SQL_TOK_UNIQUE:
        case SQL_TOK_CHECK: case SQL_TOK_FOREIGN:
            return SQL_TABLE_CONSTRAINT_NEXT;
        default:
            return SQL_TABLE_COLUMN_NEXT;
    }
}

static bool signed_number(SqlParseCursor *cursor) {
    if (!sql_cursor_accept(cursor, SQL_TOK_PLUS)) sql_cursor_accept(cursor, SQL_TOK_MINUS);
    return sql_cursor_accept(cursor, SQL_TOK_INTEGER) || sql_cursor_accept(cursor, SQL_TOK_FLOAT);
}

static size_t column_type_size(StrView text) {
    const StrView suffix = SV_LIT("generated always");
    if (text.len < suffix.len || !sv_eq_ignore_ascii_case(sv_tail(text, text.len - suffix.len), suffix))
        return text.len;
    size_t size = text.len - suffix.len;
    while (size && text.ptr[size - 1] == ' ') --size;
    return size;
}

bool sql_parse_type(SqlParseCursor *cursor, bool column, void *context, StrView (*text)(void *, int),
                    Str *type, int *first, int *last) {
    SqlParseTokenRef token = sql_cursor_peek(cursor, 0);
    if (!sql_parse_ids(token.type)) return true;
    *first = token.index;
    do {
        if (type->len) str_push(type, ' ');
        str_append(type, text(context, token.index));
        sql_cursor_advance(cursor);
        token = sql_cursor_peek(cursor, 0);
    } while (sql_parse_ids(token.type));
    if (sql_cursor_accept(cursor, SQL_TOK_LP)) {
        if (!signed_number(cursor)) return false;
        if (sql_cursor_accept(cursor, SQL_TOK_COMMA) && !signed_number(cursor)) return false;
        if (!sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
    }
    // SQLite treats GENERATED ALWAYS at the end of a column type as a clause.
    if (column) str_truncate(type, column_type_size(str_view(type)));
    *last = sql_cursor_last(cursor);
    return true;
}

bool sql_parse_resolve_type(SqlParseCursor *cursor) {
    switch (sql_cursor_peek(cursor, 0).type) {
        case SQL_TOK_ROLLBACK: case SQL_TOK_ABORT: case SQL_TOK_FAIL: case SQL_TOK_IGNORE: case SQL_TOK_REPLACE:
            sql_cursor_advance(cursor);
            return true;
        default:
            return false;
    }
}

bool sql_parse_on_conflict(SqlParseCursor *cursor) {
    return !sql_cursor_accept(cursor, SQL_TOK_ON) ||
           (sql_cursor_accept(cursor, SQL_TOK_CONFLICT) && sql_parse_resolve_type(cursor));
}

void sql_parse_sort_order(SqlParseCursor *cursor) {
    if (!sql_cursor_accept(cursor, SQL_TOK_ASC)) sql_cursor_accept(cursor, SQL_TOK_DESC);
}

bool sql_parse_initially(SqlParseCursor *cursor) {
    return !sql_cursor_accept(cursor, SQL_TOK_INITIALLY) ||
           sql_cursor_accept(cursor, SQL_TOK_DEFERRED) || sql_cursor_accept(cursor, SQL_TOK_IMMEDIATE);
}

static bool reference_action(SqlParseCursor *cursor) {
    if (sql_cursor_accept(cursor, SQL_TOK_SET))
        return sql_cursor_accept(cursor, SQL_TOK_NULL) || sql_cursor_accept(cursor, SQL_TOK_DEFAULT);
    if (sql_cursor_accept(cursor, SQL_TOK_CASCADE) || sql_cursor_accept(cursor, SQL_TOK_RESTRICT)) return true;
    return sql_cursor_accept(cursor, SQL_TOK_NO) && sql_cursor_accept(cursor, SQL_TOK_ACTION);
}

bool sql_parse_reference_args(SqlParseCursor *cursor) {
    for (;;) {
        if (sql_cursor_accept(cursor, SQL_TOK_MATCH)) {
            if (!sql_parse_nm(sql_cursor_peek(cursor, 0).type)) return false;
            sql_cursor_advance(cursor);
        } else if (sql_cursor_accept(cursor, SQL_TOK_ON)) {
            if (!sql_cursor_accept(cursor, SQL_TOK_INSERT) && !sql_cursor_accept(cursor, SQL_TOK_DELETE) &&
                !sql_cursor_accept(cursor, SQL_TOK_UPDATE)) return false;
            if (!reference_action(cursor)) return false;
        } else {
            return true;
        }
    }
}

bool sql_parse_table_options(SqlParseCursor *cursor, void *context, StrView (*text)(void *, int),
                             bool *without_rowid, bool *strict, int *action_token, int *bad_name) {
    const SqlTokenKind first = sql_cursor_peek(cursor, 0).type;
    if (first != SQL_TOK_WITHOUT && !sql_parse_nm(first)) return true;
    Str name = STR_INIT;
    bool ok = true;
    do {
        const int option = sql_cursor_peek(cursor, 0).index;
        const bool without = sql_cursor_accept(cursor, SQL_TOK_WITHOUT);
        if (!sql_parse_nm(sql_cursor_peek(cursor, 0).type)) {
            ok = false;
            break;
        }
        const int name_index = sql_cursor_advance(cursor);
        str_clear(&name);
        sql_dequote(&name, text(context, name_index));
        if (sv_eq_ignore_ascii_case(str_view(&name), without ? SV_LIT("rowid") : SV_LIT("strict"))) {
            if (without) *without_rowid = true;
            else *strict = true;
        } else {
            // Lemon reports an invalid following token before the pending table-option action.
            const SqlTokenKind next = sql_cursor_peek(cursor, 0).type;
            if (next == SQL_TOK_COMMA || next == SQL_TOK_SEMI || next == SQL_TOK_EOF) {
                *action_token = option;
                *bad_name = name_index;
            }
            ok = false;
            break;
        }
    } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
    str_free(&name);
    return ok;
}

static bool accept_name(SqlParseCursor *cursor) {
    if (!sql_parse_nm(sql_cursor_peek(cursor, 0).type)) return false;
    sql_cursor_advance(cursor);
    return true;
}

bool sql_parse_trigger_event(SqlParseCursor *cursor, int *time, int *event, bool *column_list) {
    const SqlTokenKind when = sql_cursor_peek(cursor, 0).type;
    if (when == SQL_TOK_BEFORE || when == SQL_TOK_AFTER || when == SQL_TOK_INSTEAD) {
        *time = sql_cursor_advance(cursor);
        if (when == SQL_TOK_INSTEAD && !sql_cursor_accept(cursor, SQL_TOK_OF)) return false;
    }
    const SqlTokenKind action = sql_cursor_peek(cursor, 0).type;
    if (action != SQL_TOK_INSERT && action != SQL_TOK_DELETE && action != SQL_TOK_UPDATE) return false;
    *event = sql_cursor_advance(cursor);
    *column_list = action == SQL_TOK_UPDATE && sql_cursor_accept(cursor, SQL_TOK_OF);
    return true;
}

static bool trigger_for_each(SqlParseCursor *cursor) {
    return !sql_cursor_accept(cursor, SQL_TOK_FOR) ||
           (sql_cursor_accept(cursor, SQL_TOK_EACH) && sql_cursor_accept(cursor, SQL_TOK_ROW));
}

bool sql_parse_indexed_opt(SqlParseCursor *cursor) {
    if (sql_cursor_accept(cursor, SQL_TOK_INDEXED))
        return sql_cursor_accept(cursor, SQL_TOK_BY) && accept_name(cursor);
    return !sql_cursor_accept(cursor, SQL_TOK_NOT) || sql_cursor_accept(cursor, SQL_TOK_INDEXED);
}

enum JoinFlag {
    JOIN_INNER = 1, JOIN_NATURAL = 2, JOIN_LEFT = 4, JOIN_RIGHT = 8, JOIN_OUTER = 16, JOIN_ERROR = 32
};

static unsigned join_word(StrView word) {
    if (sv_eq_ignore_ascii_case(word, SV_LIT("NATURAL"))) return JOIN_NATURAL;
    if (sv_eq_ignore_ascii_case(word, SV_LIT("LEFT"))) return JOIN_LEFT | JOIN_OUTER;
    if (sv_eq_ignore_ascii_case(word, SV_LIT("RIGHT"))) return JOIN_RIGHT | JOIN_OUTER;
    if (sv_eq_ignore_ascii_case(word, SV_LIT("FULL"))) return JOIN_LEFT | JOIN_RIGHT | JOIN_OUTER;
    if (sv_eq_ignore_ascii_case(word, SV_LIT("OUTER"))) return JOIN_OUTER;
    if (sv_eq_ignore_ascii_case(word, SV_LIT("INNER")) || sv_eq_ignore_ascii_case(word, SV_LIT("CROSS")))
        return JOIN_INNER;
    return JOIN_ERROR;
}

bool sql_parse_join(SqlParseCursor *cursor, SqlParseJoin *join, void *context,
                    StrView (*text)(void *, int), Str *action_error) {
    *join = (SqlParseJoin){.first = -1, .last = -1};
    const SqlParseTokenRef first = sql_cursor_peek(cursor, 0);
    if (first.type == SQL_TOK_COMMA || first.type == SQL_TOK_JOIN) {
        join->first = join->last = sql_cursor_advance(cursor);
        join->comma = first.type == SQL_TOK_COMMA;
        return true;
    }
    if (first.type != SQL_TOK_JOIN_KW) return true;
    join->first = first.index;
    int words[3] = {sql_cursor_advance(cursor)};
    size_t count = 1;
    while (count < 3 && sql_cursor_peek(cursor, 0).type != SQL_TOK_JOIN) {
        if (!sql_parse_nm(sql_cursor_peek(cursor, 0).type)) return false;
        words[count++] = sql_cursor_advance(cursor);
    }
    if (sql_cursor_peek(cursor, 0).type != SQL_TOK_JOIN) return false;
    join->last = sql_cursor_advance(cursor);

    unsigned flags = 0;
    for (size_t i = 0; i < count; ++i) flags |= join_word(text(context, words[i]));
    join->natural = (flags & JOIN_NATURAL) != 0;
    join->outer_side = (flags & (JOIN_LEFT | JOIN_RIGHT)) != 0;
    if (!(flags & JOIN_ERROR) && !((flags & JOIN_OUTER) && ((flags & JOIN_INNER) || !join->outer_side)))
        return true;
    const SqlTokenKind next = sql_cursor_peek(cursor, 0).type;
    if (next == SQL_TOK_LP || sql_parse_nm(next)) {
        str_append_cstr(action_error, "unknown join type:");
        for (size_t i = 0; i < count; ++i) {
            str_push(action_error, ' ');
            str_append(action_error, text(context, words[i]));
        }
    }
    return false;
}

static bool nulls_order(SqlParseCursor *cursor) {
    return !sql_cursor_accept(cursor, SQL_TOK_NULLS) ||
           sql_cursor_accept(cursor, SQL_TOK_FIRST) || sql_cursor_accept(cursor, SQL_TOK_LAST);
}

static bool window_base(SqlTokenKind type) {
    return type != SQL_TOK_PARTITION && type != SQL_TOK_ORDER && type != SQL_TOK_RANGE &&
           type != SQL_TOK_ROWS && type != SQL_TOK_GROUPS && sql_parse_nm(type);
}

static bool window_frame(SqlParseCursor *cursor) {
    return sql_cursor_accept(cursor, SQL_TOK_RANGE) || sql_cursor_accept(cursor, SQL_TOK_ROWS) ||
           sql_cursor_accept(cursor, SQL_TOK_GROUPS);
}

static bool window_exclude(SqlParseCursor *cursor) {
    if (!sql_cursor_accept(cursor, SQL_TOK_EXCLUDE)) return true;
    if (sql_cursor_accept(cursor, SQL_TOK_NO)) return sql_cursor_accept(cursor, SQL_TOK_OTHERS);
    if (sql_cursor_accept(cursor, SQL_TOK_CURRENT)) return sql_cursor_accept(cursor, SQL_TOK_ROW);
    return sql_cursor_accept(cursor, SQL_TOK_GROUP) || sql_cursor_accept(cursor, SQL_TOK_TIES);
}

static bool frame_bound(SqlParseCursor *cursor, bool start, bool *expression) {
    *expression = false;
    if (sql_cursor_accept(cursor, SQL_TOK_UNBOUNDED))
        return sql_cursor_accept(cursor, start ? SQL_TOK_PRECEDING : SQL_TOK_FOLLOWING);
    if (sql_cursor_accept(cursor, SQL_TOK_CURRENT)) return sql_cursor_accept(cursor, SQL_TOK_ROW);
    *expression = true;
    return true;
}

static bool frame_direction(SqlParseCursor *cursor) {
    return sql_cursor_accept(cursor, SQL_TOK_PRECEDING) || sql_cursor_accept(cursor, SQL_TOK_FOLLOWING);
}

bool sql_parse_infix_loop(SqlParseCursor *cursor, int min_prec, bool no_top_and, void *context,
                          bool (*apply)(void *, SqlInfixAction, int, int)) {
    for (;;) {
        const int prec = sql_parse_infix(sql_cursor_peek(cursor, 0).type, min_prec, no_top_and);
        if (!prec) return true;
        if (prec == kEq) {
            if (!apply(context, SQL_INFIX_EQUALITY, -1, 0)) return false;
        } else {
            const int op = sql_cursor_advance(cursor);
            const SqlInfixAction action = prec == kCollate ? SQL_INFIX_COLLATION : SQL_INFIX_BINARY;
            if (!apply(context, action, op, prec + 1)) return false;
        }
    }
}

bool sql_parse_predicate(SqlParseCursor *cursor, SqlPredicate *predicate) {
    SqlParseTokenRef token = sql_cursor_peek(cursor, 0);
    *predicate = (SqlPredicate){.op = token.index, .last = token.index};
    if (token.type == SQL_TOK_NOT) {
        sql_cursor_advance(cursor);
        token = sql_cursor_peek(cursor, 0);
        if (token.type == SQL_TOK_NULL) {
            predicate->kind = SQL_PREDICATE_POSTFIX;
            predicate->last = sql_cursor_advance(cursor);
            return true;
        }
        if (token.type != SQL_TOK_LIKE_KW && token.type != SQL_TOK_MATCH &&
            token.type != SQL_TOK_BETWEEN && token.type != SQL_TOK_IN) return false;
        predicate->negated = true;
        predicate->op = token.index;
    }
    switch (token.type) {
        case SQL_TOK_EQ: case SQL_TOK_NE: predicate->kind = SQL_PREDICATE_BINARY; break;
        case SQL_TOK_IS_NULL: case SQL_TOK_NOT_NULL: predicate->kind = SQL_PREDICATE_POSTFIX; break;
        case SQL_TOK_IS:
            predicate->kind = SQL_PREDICATE_IS;
            sql_cursor_advance(cursor);
            return is_suffix(cursor, &predicate->negated);
        case SQL_TOK_LIKE_KW: case SQL_TOK_MATCH: predicate->kind = SQL_PREDICATE_LIKE; break;
        case SQL_TOK_BETWEEN: predicate->kind = SQL_PREDICATE_BETWEEN; break;
        case SQL_TOK_IN: predicate->kind = SQL_PREDICATE_IN; break;
        default: return false;
    }
    sql_cursor_advance(cursor);
    return true;
}

static int unary_precedence(SqlTokenKind type) {
    if (type == SQL_TOK_NOT) return kNot + 1;
    if (type == SQL_TOK_BIT_NOT || type == SQL_TOK_PLUS || type == SQL_TOK_MINUS) return kUnary + 1;
    return 0;
}

bool sql_parse_register(StrView text) {
    return text.len > 1 && text.ptr[0] == '#' && text.ptr[1] >= '0' && text.ptr[1] <= '9';
}

bool sql_parse_register_offset(SqlTokenKind statement_head) {
    return statement_head == SQL_TOK_CREATE || statement_head == SQL_TOK_ALTER;
}

static bool name_token(SqlParseCursor *cursor, int *token) {
    if (!sql_parse_nm(sql_cursor_peek(cursor, 0).type)) return false;
    *token = sql_cursor_advance(cursor);
    return true;
}

bool sql_parse_full_name(SqlParseCursor *cursor, int *db, int *name) {
    int first;
    if (!name_token(cursor, &first)) return false;
    if (sql_cursor_accept(cursor, SQL_TOK_DOT)) {
        *db = first;
        return name_token(cursor, name);
    }
    *name = first;
    return true;
}

bool sql_parse_column_ref(SqlParseCursor *cursor, int *db, int *table, int *column) {
    int first, second;
    if (!name_token(cursor, &first) || !sql_cursor_accept(cursor, SQL_TOK_DOT) ||
        !name_token(cursor, &second)) return false;
    if (sql_cursor_accept(cursor, SQL_TOK_DOT)) {
        *db = first;
        *table = second;
        return name_token(cursor, column);
    }
    *table = first;
    *column = second;
    return true;
}

static bool name_decoration(SqlParseCursor *cursor) {
    if (sql_cursor_accept(cursor, SQL_TOK_COLLATE)) {
        if (!sql_parse_ids(sql_cursor_peek(cursor, 0).type)) return false;
        sql_cursor_advance(cursor);
    }
    sql_parse_sort_order(cursor);
    return true;
}

static bool function_order(SqlParseCursor *cursor, bool *present) {
    *present = sql_cursor_accept(cursor, SQL_TOK_ORDER);
    return !*present || sql_cursor_accept(cursor, SQL_TOK_BY);
}

static bool function_filter(SqlParseCursor *cursor, bool *present) {
    *present = sql_cursor_accept(cursor, SQL_TOK_FILTER);
    return !*present || (sql_cursor_accept(cursor, SQL_TOK_LP) && sql_cursor_accept(cursor, SQL_TOK_WHERE));
}

bool sql_parse_select_clauses(SqlParseCursor *cursor, bool *distinct, bool *is_values, void *context,
                              bool (*apply)(void *, SqlSelectClause)) {
    if (sql_cursor_accept(cursor, SQL_TOK_VALUES)) {
        *is_values = true;
        do {
            if (!sql_cursor_accept(cursor, SQL_TOK_LP) || !apply(context, SQL_SELECT_VALUES_ROW) ||
                !sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
        } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
        return true;
    }
    if (!sql_cursor_accept(cursor, SQL_TOK_SELECT)) return false;
    *distinct = sql_cursor_accept(cursor, SQL_TOK_DISTINCT);
    if (!*distinct) sql_cursor_accept(cursor, SQL_TOK_ALL);
    if (!apply(context, SQL_SELECT_COLUMNS)) return false;

    static const struct {
        SqlTokenKind keyword;
        SqlSelectClause clause;
        bool by;
    } clauses[] = {
        {SQL_TOK_FROM, SQL_SELECT_FROM, false}, {SQL_TOK_WHERE, SQL_SELECT_WHERE, false},
        {SQL_TOK_GROUP, SQL_SELECT_GROUP, true}, {SQL_TOK_HAVING, SQL_SELECT_HAVING, false},
        {SQL_TOK_WINDOW, SQL_SELECT_WINDOW, false}, {SQL_TOK_ORDER, SQL_SELECT_ORDER, true},
        {SQL_TOK_LIMIT, SQL_SELECT_LIMIT, false},
    };
    for (size_t i = 0; i < sizeof(clauses) / sizeof(clauses[0]); ++i) {
        if (!sql_cursor_accept(cursor, clauses[i].keyword)) continue;
        if (clauses[i].by && !sql_cursor_accept(cursor, SQL_TOK_BY)) return false;
        if (!apply(context, clauses[i].clause)) return false;
        if (clauses[i].clause == SQL_SELECT_LIMIT &&
            (sql_cursor_accept(cursor, SQL_TOK_OFFSET) || sql_cursor_accept(cursor, SQL_TOK_COMMA)))
            return apply(context, SQL_SELECT_OFFSET);
    }
    return true;
}

bool sql_parse_alias(SqlParseCursor *cursor, int *token) {
    *token = -1;
    if (sql_cursor_accept(cursor, SQL_TOK_AS)) return name_token(cursor, token);
    if (sql_parse_ids(sql_cursor_peek(cursor, 0).type)) *token = sql_cursor_advance(cursor);
    return true;
}

bool sql_parse_result_star(SqlParseCursor *cursor, int *table) {
    *table = -1;
    if (sql_cursor_accept(cursor, SQL_TOK_STAR)) return true;
    if (!sql_parse_nm(sql_cursor_peek(cursor, 0).type) || sql_cursor_peek(cursor, 1).type != SQL_TOK_DOT ||
        sql_cursor_peek(cursor, 2).type != SQL_TOK_STAR) return false;
    *table = sql_cursor_advance(cursor);
    sql_cursor_advance(cursor);
    sql_cursor_advance(cursor);
    return true;
}

static bool cte_body(SqlParseCursor *cursor) {
    if (!sql_cursor_accept(cursor, SQL_TOK_AS)) return false;
    if (sql_cursor_accept(cursor, SQL_TOK_NOT)) {
        if (!sql_cursor_accept(cursor, SQL_TOK_MATERIALIZED)) return false;
    } else {
        sql_cursor_accept(cursor, SQL_TOK_MATERIALIZED);
    }
    return sql_cursor_accept(cursor, SQL_TOK_LP);
}

static int compound_operator(SqlParseCursor *cursor, bool order, bool limit, Str *pending) {
    const SqlParseTokenRef token = sql_cursor_peek(cursor, 0);
    const char *name;
    switch (token.type) {
        case SQL_TOK_UNION: name = "UNION"; break;
        case SQL_TOK_EXCEPT: name = "EXCEPT"; break;
        case SQL_TOK_INTERSECT: name = "INTERSECT"; break;
        default: return -1;
    }
    sql_cursor_advance(cursor);
    if (token.type == SQL_TOK_UNION && sql_cursor_accept(cursor, SQL_TOK_ALL)) name = "UNION ALL";
    if (order || limit)
        str_appendf(pending, "%s clause should come after %s not before", order ? "ORDER BY" : "LIMIT", name);
    return token.index;
}

static bool dml_tail(SqlParseCursor *cursor, bool in_trigger, void *context,
                        bool (*apply)(void *, SqlDmlClause)) {
    if (sql_cursor_accept(cursor, SQL_TOK_WHERE) && !apply(context, SQL_DML_WHERE)) return false;
    if (in_trigger) return true;
    if (sql_cursor_accept(cursor, SQL_TOK_RETURNING) && !apply(context, SQL_DML_RETURNING)) return false;
    if (sql_cursor_accept(cursor, SQL_TOK_ORDER)) {
        if (!sql_cursor_accept(cursor, SQL_TOK_BY) || !apply(context, SQL_DML_ORDER)) return false;
    }
    if (!sql_cursor_accept(cursor, SQL_TOK_LIMIT)) return true;
    if (!apply(context, SQL_DML_LIMIT)) return false;
    if (sql_cursor_accept(cursor, SQL_TOK_OFFSET) || sql_cursor_accept(cursor, SQL_TOK_COMMA))
        return apply(context, SQL_DML_OFFSET);
    return true;
}

bool sql_parse_dml_conflict(SqlParseCursor *cursor, int *token) {
    if (!sql_cursor_accept(cursor, SQL_TOK_OR)) return true;
    *token = sql_cursor_peek(cursor, 0).index;
    return sql_parse_resolve_type(cursor);
}

static bool upsert_action(SqlParseCursor *cursor, bool *update) {
    *update = false;
    if (!sql_cursor_accept(cursor, SQL_TOK_DO)) return false;
    if (sql_cursor_accept(cursor, SQL_TOK_NOTHING)) return true;
    if (!sql_cursor_accept(cursor, SQL_TOK_UPDATE) || !sql_cursor_accept(cursor, SQL_TOK_SET)) return false;
    *update = true;
    return true;
}

bool sql_parse_upsert(SqlParseCursor *cursor, void *context,
                      bool (*apply)(void *, SqlUpsertPart, SqlUpsertSpan)) {
    SqlUpsertSpan span = {.first = -1, .last = -1};
    while (sql_cursor_peek(cursor, 0).type == SQL_TOK_ON) {
        span = (SqlUpsertSpan){.first = sql_cursor_advance(cursor), .last = -1};
        if (!sql_cursor_accept(cursor, SQL_TOK_CONFLICT)) return false;
        const bool targeted = sql_cursor_accept(cursor, SQL_TOK_LP);
        if (targeted) {
            if (!apply(context, SQL_UPSERT_TARGET, span) || !sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
            if (sql_cursor_accept(cursor, SQL_TOK_WHERE) && !apply(context, SQL_UPSERT_TARGET_WHERE, span))
                return false;
        }
        if (!upsert_action(cursor, &span.update)) return false;
        if (span.update) {
            if (!apply(context, SQL_UPSERT_SET, span)) return false;
            if (sql_cursor_accept(cursor, SQL_TOK_WHERE) && !apply(context, SQL_UPSERT_WHERE, span)) return false;
        }
        span.last = sql_cursor_last(cursor);
        if (!apply(context, SQL_UPSERT_COMPLETE, span)) return false;
        // Only RETURNING can follow an untargeted clause.
        if (!targeted) break;
    }
    return !sql_cursor_accept(cursor, SQL_TOK_RETURNING) || apply(context, SQL_UPSERT_RETURNING, span);
}

bool sql_parse_alter_clause(SqlParseCursor *cursor, SqlAlterClause *clause) {
    *clause = (SqlAlterClause){.column = -1, .new_name = -1};
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    switch (type) {
        case SQL_TOK_RENAME:
            sql_cursor_advance(cursor);
            if (sql_cursor_accept(cursor, SQL_TOK_TO)) {
                clause->action = SQL_ALTER_RENAME_TABLE;
            } else {
                sql_cursor_accept(cursor, SQL_TOK_COLUMN_KW);
                clause->action = SQL_ALTER_RENAME_COLUMN;
                if (!name_token(cursor, &clause->column) || !sql_cursor_accept(cursor, SQL_TOK_TO)) return false;
            }
            return name_token(cursor, &clause->new_name);
        case SQL_TOK_ADD:
            sql_cursor_advance(cursor);
            if (sql_cursor_accept(cursor, SQL_TOK_CONSTRAINT)) {
                if (!accept_name(cursor) || !sql_cursor_accept(cursor, SQL_TOK_CHECK)) return false;
            } else if (!sql_cursor_accept(cursor, SQL_TOK_CHECK)) {
                sql_cursor_accept(cursor, SQL_TOK_COLUMN_KW);
                clause->action = SQL_ALTER_ADD_COLUMN;
                return true;
            }
            clause->action = SQL_ALTER_CHECK;
            return sql_cursor_accept(cursor, SQL_TOK_LP);
        case SQL_TOK_DROP:
            sql_cursor_advance(cursor);
            if (sql_cursor_accept(cursor, SQL_TOK_CONSTRAINT)) {
                clause->action = SQL_ALTER_OTHER;
                return accept_name(cursor);
            }
            sql_cursor_accept(cursor, SQL_TOK_COLUMN_KW);
            clause->action = SQL_ALTER_DROP_COLUMN;
            return name_token(cursor, &clause->column);
        case SQL_TOK_ALTER: {
            sql_cursor_advance(cursor);
            sql_cursor_accept(cursor, SQL_TOK_COLUMN_KW);
            clause->action = SQL_ALTER_OTHER;
            if (!name_token(cursor, &clause->column)) return false;
            const bool drop = sql_cursor_accept(cursor, SQL_TOK_DROP);
            if (!drop && !sql_cursor_accept(cursor, SQL_TOK_SET)) return false;
            if (!sql_cursor_accept(cursor, SQL_TOK_NOT) || !sql_cursor_accept(cursor, SQL_TOK_NULL)) return false;
            return drop || sql_parse_on_conflict(cursor);
        }
        default: return false;
    }
}

bool sql_parse_constraint_next(SqlParseCursor *cursor) {
    if (sql_cursor_accept(cursor, SQL_TOK_COMMA)) return true;
    switch (sql_cursor_peek(cursor, 0).type) {
        case SQL_TOK_CONSTRAINT: case SQL_TOK_PRIMARY: case SQL_TOK_UNIQUE:
        case SQL_TOK_CHECK: case SQL_TOK_FOREIGN: return true;
        default: return false;
    }
}

bool sql_parse_insert(SqlParseCursor *cursor, bool in_trigger, bool *replace, int *conflict,
                      bool *default_values, void *context, bool (*apply)(void *, SqlInsertPart)) {
    if (sql_cursor_accept(cursor, SQL_TOK_REPLACE)) {
        *replace = true;
    } else if (!sql_cursor_accept(cursor, SQL_TOK_INSERT) || !sql_parse_dml_conflict(cursor, conflict)) {
        return false;
    }
    if (!sql_cursor_accept(cursor, SQL_TOK_INTO) || !apply(context, SQL_INSERT_TARGET)) return false;
    if (sql_cursor_accept(cursor, SQL_TOK_LP)) {
        if (!apply(context, SQL_INSERT_COLUMNS) || !sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
    }
    if (!in_trigger && sql_cursor_accept(cursor, SQL_TOK_DEFAULT)) {
        if (!sql_cursor_accept(cursor, SQL_TOK_VALUES)) return false;
        *default_values = true;
        return !sql_cursor_accept(cursor, SQL_TOK_RETURNING) || apply(context, SQL_INSERT_RETURNING);
    }
    const SqlTokenKind source = sql_cursor_peek(cursor, 0).type;
    if (source != SQL_TOK_SELECT && source != SQL_TOK_VALUES && source != SQL_TOK_WITH) return false;
    return apply(context, SQL_INSERT_SELECT) && apply(context, SQL_INSERT_UPSERT);
}

bool sql_parse_update_delete(SqlParseCursor *cursor, bool update, bool in_trigger, int *conflict,
                             void *context, bool (*apply)(void *, SqlDmlClause)) {
    if (update) {
        if (!sql_cursor_accept(cursor, SQL_TOK_UPDATE) || !sql_parse_dml_conflict(cursor, conflict)) return false;
    } else if (!sql_cursor_accept(cursor, SQL_TOK_DELETE) || !sql_cursor_accept(cursor, SQL_TOK_FROM)) {
        return false;
    }
    if (!apply(context, SQL_DML_TARGET) || !sql_parse_indexed_opt(cursor)) return false;
    if (update) {
        if (!sql_cursor_accept(cursor, SQL_TOK_SET) || !apply(context, SQL_DML_SET)) return false;
        if (sql_cursor_accept(cursor, SQL_TOK_FROM) && !apply(context, SQL_DML_FROM)) return false;
    }
    return dml_tail(cursor, in_trigger, context, apply);
}

bool sql_parse_trigger_body(SqlParseCursor *cursor, int *begin, void *context,
                            bool (*apply)(void *, SqlTriggerPart, int)) {
    if (sql_cursor_accept(cursor, SQL_TOK_WHEN) && !apply(context, SQL_TRIGGER_WHEN, -1)) return false;
    const SqlParseTokenRef opener = sql_cursor_peek(cursor, 0);
    if (!sql_cursor_accept(cursor, SQL_TOK_BEGIN)) return false;
    *begin = opener.index;
    do {
        const SqlParseTokenRef start = sql_cursor_peek(cursor, 0);
        SqlTriggerPart part;
        switch (start.type) {
            case SQL_TOK_SELECT: case SQL_TOK_VALUES: case SQL_TOK_WITH:
                part = SQL_TRIGGER_QUERY;
                break;
            case SQL_TOK_UPDATE: case SQL_TOK_DELETE: case SQL_TOK_INSERT: case SQL_TOK_REPLACE:
                part = SQL_TRIGGER_DML;
                break;
            default: return false;
        }
        if (!apply(context, part, start.index)) return false;
        const SqlParseTokenRef delimiter = sql_cursor_peek(cursor, 0);
        if (!sql_cursor_accept(cursor, SQL_TOK_SEMI) || !apply(context, SQL_TRIGGER_COMPLETE, delimiter.index))
            return false;
    } while (!sql_cursor_accept(cursor, SQL_TOK_END));
    return true;
}

bool sql_parse_create_header(SqlParseCursor *cursor, SqlCreateHeader *header) {
    *header = (SqlCreateHeader){.db = -1, .name = -1};
    header->temp = sql_cursor_accept(cursor, SQL_TOK_TEMP);
    if (!header->temp) {
        header->unique = sql_cursor_accept(cursor, SQL_TOK_UNIQUE);
        if (!header->unique) header->virtual_table = sql_cursor_accept(cursor, SQL_TOK_VIRTUAL);
    }
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    if (header->unique) {
        if (type != SQL_TOK_INDEX) return false;
    } else if (header->virtual_table) {
        if (type != SQL_TOK_TABLE) return false;
    } else if (type != SQL_TOK_TABLE && type != SQL_TOK_VIEW && type != SQL_TOK_TRIGGER &&
               (header->temp || type != SQL_TOK_INDEX)) {
        return false;
    }
    header->kind = type;
    sql_cursor_advance(cursor);
    return sql_parse_exists_clause(cursor, true, &header->if_not_exists) &&
           sql_parse_full_name(cursor, &header->db, &header->name);
}

bool sql_parse_drop_header(SqlParseCursor *cursor, SqlTokenKind *kind, int *db, int *name, bool *if_exists) {
    *kind = SQL_TOK_EOF;
    *db = *name = -1;
    if (!sql_cursor_accept(cursor, SQL_TOK_DROP)) return false;
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    if (type != SQL_TOK_TABLE && type != SQL_TOK_VIEW && type != SQL_TOK_INDEX && type != SQL_TOK_TRIGGER)
        return false;
    *kind = type;
    sql_cursor_advance(cursor);
    return sql_parse_exists_clause(cursor, false, if_exists) && sql_parse_full_name(cursor, db, name);
}

static bool pragma_assignment(SqlParseCursor *cursor, int *first, int *last) {
    if (sql_cursor_accept(cursor, SQL_TOK_EQ)) return pragma_value(cursor, first, last);
    if (sql_cursor_accept(cursor, SQL_TOK_LP))
        return pragma_value(cursor, first, last) && sql_cursor_accept(cursor, SQL_TOK_RP);
    return true;
}

bool sql_parse_transaction_statement(SqlParseCursor *cursor, int *name) {
    *name = -1;
    const SqlTokenKind kind = sql_cursor_peek(cursor, 0).type;
    sql_cursor_advance(cursor);
    switch (kind) {
        case SQL_TOK_BEGIN: case SQL_TOK_COMMIT: case SQL_TOK_END: case SQL_TOK_ROLLBACK:
            transaction_options(cursor, kind == SQL_TOK_BEGIN);
            if (kind != SQL_TOK_ROLLBACK || !sql_cursor_accept(cursor, SQL_TOK_TO)) return true;
            sql_cursor_accept(cursor, SQL_TOK_SAVEPOINT);
            return name_token(cursor, name);
        case SQL_TOK_RELEASE:
            sql_cursor_accept(cursor, SQL_TOK_SAVEPOINT);
            return name_token(cursor, name);
        case SQL_TOK_SAVEPOINT:
            return name_token(cursor, name);
        default: return false;
    }
}

bool sql_parse_database_command(SqlParseCursor *cursor, int *db, int *name,
                                void *context, bool (*expression)(void *)) {
    *db = *name = -1;
    const SqlTokenKind kind = sql_cursor_peek(cursor, 0).type;
    sql_cursor_advance(cursor);
    switch (kind) {
        case SQL_TOK_VACUUM: {
            const SqlTokenKind next = sql_cursor_peek(cursor, 0).type;
            if (next != SQL_TOK_INTO && sql_parse_nm(next)) *name = sql_cursor_advance(cursor);
            return !sql_cursor_accept(cursor, SQL_TOK_INTO) || expression(context);
        }
        case SQL_TOK_REINDEX: case SQL_TOK_ANALYZE:
            return !sql_parse_nm(sql_cursor_peek(cursor, 0).type) || sql_parse_full_name(cursor, db, name);
        case SQL_TOK_ATTACH:
            sql_cursor_accept(cursor, SQL_TOK_DATABASE);
            if (!expression(context) || !sql_cursor_accept(cursor, SQL_TOK_AS) || !expression(context))
                return false;
            return !sql_cursor_accept(cursor, SQL_TOK_KEY) || expression(context);
        case SQL_TOK_DETACH:
            sql_cursor_accept(cursor, SQL_TOK_DATABASE);
            return expression(context);
        default:
            return false;
    }
}

static bool parse_bound(SqlParseCursor *cursor, bool start, void *context,
                        bool (*apply)(void *, SqlWindowPart)) {
    bool expression;
    return frame_bound(cursor, start, &expression) &&
           (!expression || (apply(context, SQL_WINDOW_BOUND) && frame_direction(cursor)));
}

bool sql_parse_window(SqlParseCursor *cursor, int *base, void *context,
                      bool (*apply)(void *, SqlWindowPart)) {
    *base = -1;
    if (window_base(sql_cursor_peek(cursor, 0).type)) *base = sql_cursor_advance(cursor);
    if (sql_cursor_accept(cursor, SQL_TOK_PARTITION)) {
        if (!sql_cursor_accept(cursor, SQL_TOK_BY) || !apply(context, SQL_WINDOW_PARTITION)) return false;
    }
    if (sql_cursor_accept(cursor, SQL_TOK_ORDER)) {
        if (!sql_cursor_accept(cursor, SQL_TOK_BY) || !apply(context, SQL_WINDOW_ORDER)) return false;
    }
    if (!window_frame(cursor)) return true;
    const bool between = sql_cursor_accept(cursor, SQL_TOK_BETWEEN);
    if (!parse_bound(cursor, true, context, apply)) return false;
    if (between && (!sql_cursor_accept(cursor, SQL_TOK_AND) || !parse_bound(cursor, false, context, apply)))
        return false;
    return window_exclude(cursor);
}

bool sql_parse_function(SqlParseCursor *cursor, SqlFunctionSyntax *syntax, void *context,
                        bool (*apply)(void *, SqlFunctionPart)) {
    *syntax = (SqlFunctionSyntax){.function = sql_cursor_advance(cursor), .last = -1, .window_name = -1};
    if (!sql_cursor_accept(cursor, SQL_TOK_LP)) return false;
    syntax->star = sql_cursor_accept(cursor, SQL_TOK_STAR);
    if (!syntax->star) {
        syntax->distinct = sql_cursor_accept(cursor, SQL_TOK_DISTINCT);
        if (!syntax->distinct) sql_cursor_accept(cursor, SQL_TOK_ALL);
        const SqlTokenKind start = sql_cursor_peek(cursor, 0).type;
        if (start != SQL_TOK_RP && start != SQL_TOK_ORDER && !apply(context, SQL_FUNCTION_ARGS)) return false;
        bool order;
        if (!function_order(cursor, &order) || (order && !apply(context, SQL_FUNCTION_ORDER))) return false;
    }
    if (!sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
    bool filter;
    if (!function_filter(cursor, &filter)) return false;
    if (filter && (!apply(context, SQL_FUNCTION_FILTER) || !sql_cursor_accept(cursor, SQL_TOK_RP)))
        return false;
    if (sql_cursor_accept(cursor, SQL_TOK_OVER)) {
        if (sql_cursor_accept(cursor, SQL_TOK_LP)) {
            if (!apply(context, SQL_FUNCTION_WINDOW) || !sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
        } else if (!name_token(cursor, &syntax->window_name)) {
            return false;
        }
    }
    syntax->last = sql_cursor_last(cursor);
    return true;
}

static bool case_body(SqlParseCursor *cursor, SqlPrefixSyntax *syntax, void *context,
                      bool (*apply)(void *, SqlPrefixPart)) {
    if (sql_cursor_peek(cursor, 0).type != SQL_TOK_WHEN) {
        syntax->operand = true;
        if (!apply(context, SQL_PREFIX_EXPR)) return false;
    }
    if (!sql_cursor_accept(cursor, SQL_TOK_WHEN)) return false;
    do {
        if (!apply(context, SQL_PREFIX_EXPR) || !sql_cursor_accept(cursor, SQL_TOK_THEN) ||
            !apply(context, SQL_PREFIX_EXPR)) return false;
    } while (sql_cursor_accept(cursor, SQL_TOK_WHEN));
    syntax->else_branch = sql_cursor_accept(cursor, SQL_TOK_ELSE);
    return (!syntax->else_branch || apply(context, SQL_PREFIX_EXPR)) && sql_cursor_accept(cursor, SQL_TOK_END);
}

bool sql_parse_structured_prefix(SqlParseCursor *cursor, SqlPrefixSyntax *syntax, void *context,
                                 bool (*apply)(void *, SqlPrefixPart)) {
    const SqlParseTokenRef head = sql_cursor_peek(cursor, 0);
    *syntax = (SqlPrefixSyntax){.type = head.type, .op = sql_cursor_advance(cursor), .last = -1};
    if (head.type == SQL_TOK_CASE) {
        if (!case_body(cursor, syntax, context, apply)) return false;
    } else {
        if (head.type != SQL_TOK_LP && !sql_cursor_accept(cursor, SQL_TOK_LP)) return false;
        switch (head.type) {
            case SQL_TOK_LP: {
                const SqlTokenKind start = sql_cursor_peek(cursor, 0).type;
                const bool select = start == SQL_TOK_SELECT || start == SQL_TOK_VALUES || start == SQL_TOK_WITH;
                if (!apply(context, select ? SQL_PREFIX_SELECT : SQL_PREFIX_LIST)) return false;
                break;
            }
            case SQL_TOK_CAST:
                if (!apply(context, SQL_PREFIX_EXPR) || !sql_cursor_accept(cursor, SQL_TOK_AS) ||
                    !apply(context, SQL_PREFIX_TYPE)) return false;
                break;
            case SQL_TOK_EXISTS:
                if (!apply(context, SQL_PREFIX_SELECT)) return false;
                break;
            case SQL_TOK_RAISE:
                if (!sql_cursor_accept(cursor, SQL_TOK_IGNORE)) {
                    if (!sql_cursor_accept(cursor, SQL_TOK_ROLLBACK) && !sql_cursor_accept(cursor, SQL_TOK_ABORT) &&
                        !sql_cursor_accept(cursor, SQL_TOK_FAIL)) return false;
                    if (!sql_cursor_accept(cursor, SQL_TOK_COMMA) || !apply(context, SQL_PREFIX_EXPR))
                        return false;
                }
                break;
            default: return false;
        }
        if (!sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
    }
    syntax->last = sql_cursor_last(cursor);
    return true;
}

bool sql_parse_predicate_operands(SqlParseCursor *cursor, SqlPredicateKind kind, SqlPredicateOperand *operand,
                                  void *context, bool (*apply)(void *, SqlPredicatePart)) {
    *operand = (SqlPredicateOperand){.db = -1, .table = -1, .last = -1};
    if (kind != SQL_PREDICATE_IN) {
        if (kind == SQL_PREDICATE_BETWEEN &&
            (!apply(context, SQL_PREDICATE_MIDDLE) || !sql_cursor_accept(cursor, SQL_TOK_AND))) return false;
        if (!apply(context, SQL_PREDICATE_RHS)) return false;
        return kind != SQL_PREDICATE_LIKE || !sql_cursor_accept(cursor, SQL_TOK_ESCAPE) ||
               apply(context, SQL_PREDICATE_RHS);
    }
    const bool parenthesized = sql_cursor_accept(cursor, SQL_TOK_LP);
    if (!parenthesized && !sql_parse_full_name(cursor, &operand->db, &operand->table)) return false;
    if (parenthesized || sql_cursor_accept(cursor, SQL_TOK_LP)) {
        const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
        const bool query = parenthesized &&
                           (type == SQL_TOK_SELECT || type == SQL_TOK_VALUES || type == SQL_TOK_WITH);
        if (type != SQL_TOK_RP && !apply(context, query ? SQL_PREDICATE_QUERY : SQL_PREDICATE_LIST)) return false;
        if (!sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
    }
    operand->last = sql_cursor_last(cursor);
    return true;
}

bool sql_parse_from_item(SqlParseCursor *cursor, SqlFromSyntax *syntax, void *context,
                         bool (*apply)(void *, SqlFromPart)) {
    *syntax = (SqlFromSyntax){.db = -1, .name = -1, .alias = -1, .indexed = -1, .last = -1};
    bool allow_index = false;
    if (sql_cursor_accept(cursor, SQL_TOK_LP)) {
        const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
        const bool query = type == SQL_TOK_SELECT || type == SQL_TOK_VALUES || type == SQL_TOK_WITH;
        if (!apply(context, query ? SQL_FROM_SUBQUERY : SQL_FROM_GROUP) || !sql_cursor_accept(cursor, SQL_TOK_RP))
            return false;
    } else {
        if (!sql_parse_full_name(cursor, &syntax->db, &syntax->name)) return false;
        syntax->table_function = sql_cursor_accept(cursor, SQL_TOK_LP);
        allow_index = !syntax->table_function;
        if (syntax->table_function) {
            if (sql_cursor_peek(cursor, 0).type != SQL_TOK_RP && !apply(context, SQL_FROM_ARGUMENTS)) return false;
            if (!sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
        }
    }
    if (!sql_parse_alias(cursor, &syntax->alias)) return false;
    if (allow_index) {
        if (sql_cursor_accept(cursor, SQL_TOK_INDEXED)) {
            if (!sql_cursor_accept(cursor, SQL_TOK_BY) || !name_token(cursor, &syntax->indexed)) return false;
        } else if (sql_cursor_accept(cursor, SQL_TOK_NOT) && !sql_cursor_accept(cursor, SQL_TOK_INDEXED)) {
            return false;
        }
    }
    if (sql_cursor_accept(cursor, SQL_TOK_ON)) {
        if (!apply(context, SQL_FROM_ON)) return false;
    } else if (sql_cursor_accept(cursor, SQL_TOK_USING)) {
        if (!sql_cursor_accept(cursor, SQL_TOK_LP) || !apply(context, SQL_FROM_USING) ||
            !sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
    }
    syntax->last = sql_cursor_last(cursor);
    return true;
}

bool sql_parse_column_constraints(SqlParseCursor *cursor, SqlColumnFlags *flags, void *context,
                                  bool (*apply)(void *, SqlColumnPart, int)) {
    for (;;) {
        const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
        switch (type) {
            case SQL_TOK_CONSTRAINT:
                sql_cursor_advance(cursor);
                if (!accept_name(cursor)) return false;
                break;
            case SQL_TOK_DEFAULT: {
                sql_cursor_advance(cursor);
                if (sql_cursor_accept(cursor, SQL_TOK_LP)) {
                    if (!apply(context, SQL_COLUMN_EXPRESSION, -1) || !sql_cursor_accept(cursor, SQL_TOK_RP))
                        return false;
                    break;
                }
                const bool sign = sql_cursor_accept(cursor, SQL_TOK_PLUS) || sql_cursor_accept(cursor, SQL_TOK_MINUS);
                const SqlTokenKind value = sql_cursor_peek(cursor, 0).type;
                if (sign || sql_parse_term(value)) {
                    if (!apply(context, SQL_COLUMN_TERM, -1)) return false;
                } else if (sql_parse_id(value)) {
                    sql_cursor_advance(cursor);
                } else {
                    return false;
                }
                break;
            }
            case SQL_TOK_NULL:
                sql_cursor_advance(cursor);
                if (!sql_parse_on_conflict(cursor)) return false;
                break;
            case SQL_TOK_NOT:
                sql_cursor_advance(cursor);
                if (sql_cursor_accept(cursor, SQL_TOK_NULL)) {
                    flags->not_null = true;
                    if (!sql_parse_on_conflict(cursor)) return false;
                } else if (sql_cursor_accept(cursor, SQL_TOK_DEFERRABLE)) {
                    if (!sql_parse_initially(cursor)) return false;
                } else {
                    return false;
                }
                break;
            case SQL_TOK_PRIMARY:
                sql_cursor_advance(cursor);
                if (!sql_cursor_accept(cursor, SQL_TOK_KEY)) return false;
                flags->primary_key = true;
                sql_parse_sort_order(cursor);
                if (!sql_parse_on_conflict(cursor)) return false;
                if (sql_cursor_accept(cursor, SQL_TOK_AUTOINCR)) flags->autoincrement = true;
                break;
            case SQL_TOK_UNIQUE:
                sql_cursor_advance(cursor);
                flags->unique = true;
                if (!sql_parse_on_conflict(cursor)) return false;
                break;
            case SQL_TOK_CHECK:
                sql_cursor_advance(cursor);
                if (!sql_cursor_accept(cursor, SQL_TOK_LP) || !apply(context, SQL_COLUMN_EXPRESSION, -1) ||
                    !sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
                break;
            case SQL_TOK_REFERENCES: {
                sql_cursor_advance(cursor);
                int table;
                if (!name_token(cursor, &table) || !apply(context, SQL_COLUMN_REFERENCE_TABLE, table)) return false;
                if (sql_cursor_peek(cursor, 0).type == SQL_TOK_LP &&
                    !apply(context, SQL_COLUMN_REFERENCE_COLUMNS, -1)) return false;
                if (!sql_parse_reference_args(cursor)) return false;
                break;
            }
            case SQL_TOK_DEFERRABLE:
                sql_cursor_advance(cursor);
                if (!sql_parse_initially(cursor)) return false;
                break;
            case SQL_TOK_COLLATE:
                sql_cursor_advance(cursor);
                if (!sql_parse_ids(sql_cursor_peek(cursor, 0).type) ||
                    !apply(context, SQL_COLUMN_COLLATION, sql_cursor_advance(cursor))) return false;
                break;
            case SQL_TOK_GENERATED:
            case SQL_TOK_AS:
                sql_cursor_advance(cursor);
                if (type == SQL_TOK_GENERATED &&
                    (!sql_cursor_accept(cursor, SQL_TOK_ALWAYS) || !sql_cursor_accept(cursor, SQL_TOK_AS)))
                    return false;
                if (!sql_cursor_accept(cursor, SQL_TOK_LP) || !apply(context, SQL_COLUMN_EXPRESSION, -1) ||
                    !sql_cursor_accept(cursor, SQL_TOK_RP)) return false;
                flags->generated = true;
                if (id_or_fallback(sql_cursor_peek(cursor, 0).type)) sql_cursor_advance(cursor);
                break;
            default: return true;
        }
    }
}

bool sql_parse_table_constraint(SqlParseCursor *cursor, SqlTableConstraintSyntax *syntax,
                                void *context, bool (*apply)(void *, SqlTableConstraintPart)) {
    const SqlParseTokenRef token = sql_cursor_peek(cursor, 0);
    *syntax = (SqlTableConstraintSyntax){.kind = token.type, .first = token.index, .last = -1,
                                        .name = -1, .ref_table = -1};
    switch (token.type) {
        case SQL_TOK_CONSTRAINT:
            sql_cursor_advance(cursor);
            if (!name_token(cursor, &syntax->name)) return false;
            break;
        case SQL_TOK_PRIMARY:
        case SQL_TOK_UNIQUE:
        case SQL_TOK_CHECK: {
            sql_cursor_advance(cursor);
            if (token.type == SQL_TOK_PRIMARY && !sql_cursor_accept(cursor, SQL_TOK_KEY)) return false;
            const SqlTableConstraintPart part = token.type == SQL_TOK_CHECK ?
                                               SQL_TABLE_CONSTRAINT_CHECK : SQL_TABLE_CONSTRAINT_TERMS;
            if (!sql_cursor_accept(cursor, SQL_TOK_LP) || !apply(context, part)) return false;
            if (token.type == SQL_TOK_PRIMARY) sql_cursor_accept(cursor, SQL_TOK_AUTOINCR);
            if (!sql_cursor_accept(cursor, SQL_TOK_RP) || !sql_parse_on_conflict(cursor)) return false;
            break;
        }
        case SQL_TOK_FOREIGN:
            sql_cursor_advance(cursor);
            if (!sql_cursor_accept(cursor, SQL_TOK_KEY) || sql_cursor_peek(cursor, 0).type != SQL_TOK_LP ||
                !apply(context, SQL_TABLE_CONSTRAINT_COLUMNS) || !sql_cursor_accept(cursor, SQL_TOK_REFERENCES) ||
                !name_token(cursor, &syntax->ref_table)) return false;
            if (sql_cursor_peek(cursor, 0).type == SQL_TOK_LP &&
                !apply(context, SQL_TABLE_CONSTRAINT_REFERENCE_COLUMNS)) return false;
            if (!sql_parse_reference_args(cursor)) return false;
            if (sql_cursor_accept(cursor, SQL_TOK_NOT)) {
                if (!sql_cursor_accept(cursor, SQL_TOK_DEFERRABLE) || !sql_parse_initially(cursor)) return false;
            } else if (sql_cursor_accept(cursor, SQL_TOK_DEFERRABLE) && !sql_parse_initially(cursor)) {
                return false;
            }
            break;
        default: return false;
    }
    syntax->last = sql_cursor_last(cursor);
    return true;
}

bool sql_parse_create_body(SqlParseCursor *cursor, SqlTokenKind kind, void *context,
                           bool (*apply)(void *, SqlCreatePart, int)) {
    switch (kind) {
        case SQL_TOK_TABLE:
            if (sql_cursor_accept(cursor, SQL_TOK_AS)) return apply(context, SQL_CREATE_QUERY, -1);
            if (!sql_cursor_accept(cursor, SQL_TOK_LP)) return false;
            for (;;) {
                if (!apply(context, SQL_CREATE_COLUMN, -1)) return false;
                const SqlTableItemNext next = sql_parse_table_item_next(cursor);
                if (next == SQL_TABLE_ITEMS_END) break;
                if (next == SQL_TABLE_CONSTRAINT_NEXT) {
                    if (!apply(context, SQL_CREATE_CONSTRAINTS, -1)) return false;
                    break;
                }
            }
            return sql_cursor_accept(cursor, SQL_TOK_RP);
        case SQL_TOK_VIEW:
            if (sql_cursor_peek(cursor, 0).type == SQL_TOK_LP &&
                !apply(context, SQL_CREATE_VIEW_COLUMNS, -1)) return false;
            return sql_cursor_accept(cursor, SQL_TOK_AS) && apply(context, SQL_CREATE_QUERY, -1);
        case SQL_TOK_INDEX: {
            int table;
            if (!sql_cursor_accept(cursor, SQL_TOK_ON) || !name_token(cursor, &table) ||
                !apply(context, SQL_CREATE_INDEX_TARGET, table) || !sql_cursor_accept(cursor, SQL_TOK_LP) ||
                !apply(context, SQL_CREATE_INDEX_TERMS, -1) || !sql_cursor_accept(cursor, SQL_TOK_RP))
                return false;
            return !sql_cursor_accept(cursor, SQL_TOK_WHERE) || apply(context, SQL_CREATE_INDEX_WHERE, -1);
        }
        default: return false;
    }
}

SqlCommand sql_parse_command(SqlParseCursor *cursor) {
    switch (sql_cursor_peek(cursor, 0).type) {
        case SQL_TOK_BEGIN: case SQL_TOK_COMMIT: case SQL_TOK_END: case SQL_TOK_ROLLBACK:
        case SQL_TOK_SAVEPOINT: case SQL_TOK_RELEASE: return SQL_COMMAND_TRANSACTION;
        case SQL_TOK_CREATE:
            sql_cursor_advance(cursor);
            return SQL_COMMAND_CREATE;
        case SQL_TOK_DROP: return SQL_COMMAND_DROP;
        case SQL_TOK_SELECT: case SQL_TOK_VALUES: return SQL_COMMAND_QUERY;
        case SQL_TOK_WITH: return SQL_COMMAND_WITH;
        case SQL_TOK_DELETE: case SQL_TOK_UPDATE: case SQL_TOK_INSERT: case SQL_TOK_REPLACE: return SQL_COMMAND_DML;
        case SQL_TOK_VACUUM: case SQL_TOK_REINDEX: case SQL_TOK_ANALYZE:
        case SQL_TOK_ATTACH: case SQL_TOK_DETACH: return SQL_COMMAND_DATABASE;
        case SQL_TOK_PRAGMA: return SQL_COMMAND_PRAGMA;
        case SQL_TOK_ALTER:
            sql_cursor_advance(cursor);
            return SQL_COMMAND_ALTER;
        default: return SQL_COMMAND_INVALID;
    }
}

bool sql_parse_pragma(SqlParseCursor *cursor, int *db, int *name, int *first, int *last) {
    *db = *name = -1;
    return sql_cursor_accept(cursor, SQL_TOK_PRAGMA) && sql_parse_full_name(cursor, db, name) &&
           pragma_assignment(cursor, first, last);
}

static bool with_header(SqlParseCursor *cursor, int *first, bool *recursive) {
    const SqlParseTokenRef token = sql_cursor_peek(cursor, 0);
    if (!sql_cursor_accept(cursor, SQL_TOK_WITH)) return false;
    *first = token.index;
    *recursive = sql_cursor_accept(cursor, SQL_TOK_RECURSIVE);
    return true;
}

bool sql_parse_with(SqlParseCursor *cursor, int *first, int *last, bool *recursive, void *context,
                    bool (*apply)(void *, SqlCtePart, SqlCteSpan)) {
    if (!with_header(cursor, first, recursive)) return false;
    do {
        SqlCteSpan span = {.name = -1, .last = -1};
        if (!name_token(cursor, &span.name)) return false;
        if (sql_cursor_peek(cursor, 0).type == SQL_TOK_LP && !apply(context, SQL_CTE_COLUMNS, span))
            return false;
        if (!cte_body(cursor) || !apply(context, SQL_CTE_QUERY, span) || !sql_cursor_accept(cursor, SQL_TOK_RP))
            return false;
        span.last = sql_cursor_last(cursor);
        if (!apply(context, SQL_CTE_COMPLETE, span)) return false;
    } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
    *last = sql_cursor_last(cursor);
    return true;
}

bool sql_parse_compound_query(SqlParseCursor *cursor, int *last, int *error_token, Str *error,
                              void *context, bool (*parse_core)(void *, int, bool *, bool *),
                              bool (*commit_core)(void *)) {
    int op = -1;
    *error_token = -1;
    do {
        bool order = false, limit = false;
        if (!parse_core(context, op, &order, &limit)) return false;
        // A syntax error in the next core takes precedence over a pending action error.
        if (error->len) {
            *error_token = op;
            return false;
        }
        if (!commit_core(context)) return false;
        op = compound_operator(cursor, order, limit, error);
    } while (op >= 0);
    *last = sql_cursor_last(cursor);
    return true;
}

bool sql_parse_chunk(SqlParseCursor *cursor, void *context,
                     SqlStatementStatus (*statement)(void *), bool (*recover)(void *, int)) {
    while (sql_cursor_peek(cursor, 0).type != SQL_TOK_EOF) {
        if (sql_cursor_accept(cursor, SQL_TOK_SEMI)) continue;
        const SqlStatementStatus status = statement(context);
        if (status == SQL_STATEMENT_SYNTAX) return recover(context, sql_cursor_last(cursor));
        if (status == SQL_STATEMENT_FATAL) return false;
    }
    return true;
}

void sql_scan_script(StrView text, SqlLexTokens *tokens, SqlChunks *chunks) {
    SqlLexer lexer = {.text = text};
    SqlChunkScan scan = {0};
    SqlLexToken token;
    while (sql_lex_next(&lexer, &token)) {
        const int index = (int)tokens->len;
        array_push(tokens, token);
        SqlChunk chunk;
        if (sql_chunk_next(&scan, token, index, &chunk)) array_push(chunks, chunk);
    }
}

void sql_parse_type_span(SqlTypeSpans *spans, int first, int last) {
    const SqlTypeSpan span = {first, last};
    array_push(spans, span);
}

bool sql_parse_name_list(SqlParseCursor *cursor, bool decorated, void *context,
                         bool (*name)(void *, int)) {
    if (decorated && !sql_cursor_accept(cursor, SQL_TOK_LP)) return false;
    do {
        int token;
        if (!name_token(cursor, &token) || !name(context, token)) return false;
        if (decorated && !name_decoration(cursor)) return false;
    } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
    return !decorated || sql_cursor_accept(cursor, SQL_TOK_RP);
}

bool sql_parse_set_list(SqlParseCursor *cursor, void *context,
                        bool (*column)(void *, int), bool (*value)(void *)) {
    do {
        if (sql_cursor_accept(cursor, SQL_TOK_LP)) {
            if (!sql_parse_name_list(cursor, false, context, column) || !sql_cursor_accept(cursor, SQL_TOK_RP))
                return false;
        } else {
            int token;
            if (!name_token(cursor, &token) || !column(context, token)) return false;
        }
        if (!sql_cursor_accept(cursor, SQL_TOK_EQ) || !value(context)) return false;
    } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
    return true;
}

bool sql_parse_expression_list(SqlParseCursor *cursor, bool sort, void *context,
                               bool (*parse)(void *), bool (*commit)(void *)) {
    do {
        if (!parse(context)) return false;
        if (sort) {
            sql_parse_sort_order(cursor);
            if (!nulls_order(cursor)) return false;
        }
        if (!commit(context)) return false;
    } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
    return true;
}

bool sql_parse_result_list(SqlParseCursor *cursor, void *context, bool (*expression)(void *),
                           bool (*commit)(void *, SqlResultSyntax)) {
    do {
        SqlResultSyntax column = {.first = sql_cursor_peek(cursor, 0).index, .alias = -1};
        column.star = sql_parse_result_star(cursor, &column.table);
        if (!column.star && (!expression(context) || !sql_parse_alias(cursor, &column.alias))) return false;
        column.last = sql_cursor_last(cursor);
        if (!commit(context, column)) return false;
    } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
    return true;
}

bool sql_parse_from_list(SqlParseCursor *cursor, void *context, bool (*item)(void *, SqlParseJoin),
                         StrView (*text)(void *, int), Str *error, int *error_token) {
    SqlParseJoin join = {.first = -1, .last = -1};
    *error_token = -1;
    do {
        if (!item(context, join)) return false;
        if (!sql_parse_join(cursor, &join, context, text, error)) {
            *error_token = join.first;
            return false;
        }
    } while (join.first >= 0);
    return true;
}

bool sql_parse_virtual_body(SqlParseCursor *cursor, int *module, void *context,
                            bool (*argument)(void *, int, int)) {
    *module = -1;
    if (!sql_cursor_accept(cursor, SQL_TOK_USING) || !name_token(cursor, module)) return false;
    if (!sql_cursor_accept(cursor, SQL_TOK_LP)) return true;
    bool done = false;
    while (!done) {
        int first, last;
        if (!module_argument(cursor, &first, &last, &done) || !argument(context, first, last)) return false;
    }
    return true;
}

bool sql_parse_trigger_target(SqlParseCursor *cursor, int *db, int *table) {
    *db = *table = -1;
    return sql_cursor_accept(cursor, SQL_TOK_ON) && sql_parse_full_name(cursor, db, table) &&
           trigger_for_each(cursor);
}

SqlPrimaryKind sql_parse_primary(const SqlParseCursor *cursor, int *precedence) {
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    *precedence = unary_precedence(type);
    if (*precedence) return SQL_PRIMARY_UNARY;
    switch (type) {
        case SQL_TOK_STRING:
            return sql_cursor_peek(cursor, 1).type == SQL_TOK_DOT ? SQL_PRIMARY_QUALIFIED : SQL_PRIMARY_LITERAL;
        case SQL_TOK_VARIABLE:
            return SQL_PRIMARY_VARIABLE;
        case SQL_TOK_LP: case SQL_TOK_CAST: case SQL_TOK_CASE: case SQL_TOK_EXISTS: case SQL_TOK_RAISE:
            return SQL_PRIMARY_STRUCTURED;
        default:
            break;
    }
    if (sql_parse_term(type)) return SQL_PRIMARY_LITERAL;
    if (!sql_parse_idj(type)) return SQL_PRIMARY_INVALID;
    const SqlTokenKind next = sql_cursor_peek(cursor, 1).type;
    if (next == SQL_TOK_LP) return SQL_PRIMARY_FUNCTION;
    if (next == SQL_TOK_DOT) return SQL_PRIMARY_QUALIFIED;
    return SQL_PRIMARY_COLUMN;
}

bool sql_parse_name(SqlParseCursor *cursor, bool ids, int *token) {
    if (!ids) return name_token(cursor, token);
    if (!sql_parse_ids(sql_cursor_peek(cursor, 0).type)) return false;
    *token = sql_cursor_advance(cursor);
    return true;
}

bool sql_parse_assignment_target(SqlParseCursor *cursor, int *db, int *name, int *alias) {
    *db = *name = *alias = -1;
    return sql_parse_full_name(cursor, db, name) &&
           (!sql_cursor_accept(cursor, SQL_TOK_AS) || name_token(cursor, alias));
}

bool sql_parse_window_list(SqlParseCursor *cursor, void *context,
                           bool (*specification)(void *), bool (*commit)(void *, int)) {
    do {
        int name;
        if (!name_token(cursor, &name) || !sql_cursor_accept(cursor, SQL_TOK_AS) ||
            !sql_cursor_accept(cursor, SQL_TOK_LP) || !specification(context) ||
            !sql_cursor_accept(cursor, SQL_TOK_RP) || !commit(context, name)) return false;
    } while (sql_cursor_accept(cursor, SQL_TOK_COMMA));
    return true;
}

bool sql_parse_alter_header(SqlParseCursor *cursor, bool *table, int *db, int *name) {
    *db = *name = -1;
    *table = sql_cursor_accept(cursor, SQL_TOK_TABLE);
    return *table && sql_parse_full_name(cursor, db, name);
}

bool sql_parse_alter_check_end(SqlParseCursor *cursor) {
    return sql_cursor_accept(cursor, SQL_TOK_RP) && sql_parse_on_conflict(cursor);
}

bool sql_parse_query_core_ahead(const SqlParseCursor *cursor) {
    const SqlTokenKind type = sql_cursor_peek(cursor, 0).type;
    return type == SQL_TOK_SELECT || type == SQL_TOK_VALUES;
}
