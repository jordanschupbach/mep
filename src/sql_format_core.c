#include "sql_format_core.h"
#include <stdlib.h>
#include "sql_parse_core.h"


static StrView trim_line_comment(StrView text) {
    while (text.len) {
        const char c = text.ptr[text.len - 1];
        if (c != ' ' && c != '\t' && c != '\r') break;
        --text.len;
    }
    return text;
}

int sql_format_mismatch(StrView original, StrView formatted) {
    SqlLexer before = {.text = original};
    SqlLexer after = {.text = formatted};
    SqlLexToken a, b;
    while (sql_lex_next(&before, &a)) {
        if (!sql_lex_next(&after, &b) || a.type != b.type) return a.start;
        StrView x = sv_sub(original, (size_t)a.start, (size_t)a.len);
        StrView y = sv_sub(formatted, (size_t)b.start, (size_t)b.len);
        if (a.type == SQL_TOK_COMMENT && sv_starts_with(x, SV_LIT("--"))) {
            x = trim_line_comment(x);
            y = trim_line_comment(y);
        }
        if (a.type >= SQL_TOK_ABORT) {
            if (!sv_eq_ignore_ascii_case(x, y)) return a.start;
        } else if (!sv_eq(x, y)) {
            return a.start;
        }
    }
    return -1;
}

bool sql_format_operand(SqlTokenKind type) {
    switch (type) {
        case SQL_TOK_ID: case SQL_TOK_STRING: case SQL_TOK_INTEGER: case SQL_TOK_FLOAT:
        case SQL_TOK_QNUMBER: case SQL_TOK_BLOB: case SQL_TOK_VARIABLE: case SQL_TOK_RP:
        case SQL_TOK_NULL: case SQL_TOK_END: case SQL_TOK_CTIME_KW:
            return true;
        default: return false;
    }
}

bool sql_format_call_paren(SqlTokenKind name, bool name_like, SqlTokenKind before) {
    if (name == SQL_TOK_CAST || name == SQL_TOK_RAISE) return true;
    if (!name_like) return false;
    switch (before) {
        case SQL_TOK_INTO: case SQL_TOK_TABLE: case SQL_TOK_REFERENCES: case SQL_TOK_ON:
        case SQL_TOK_VIEW: case SQL_TOK_EXISTS: case SQL_TOK_INDEX: case SQL_TOK_REPLACE:
            return false;
        default: return true;
    }
}

bool sql_format_space(SqlTokenKind previous, SqlTokenKind current, bool unary, bool call_paren) {
    if (current == SQL_TOK_COMMENT || previous == SQL_TOK_COMMENT) return true;
    if (current == SQL_TOK_COMMA || current == SQL_TOK_SEMI || current == SQL_TOK_RP || current == SQL_TOK_DOT)
        return false;
    if (previous == SQL_TOK_LP || previous == SQL_TOK_DOT) return false;
    if (unary) return current == SQL_TOK_MINUS || current == SQL_TOK_PLUS || current >= SQL_TOK_ABORT;
    return current != SQL_TOK_LP || !call_paren;
}

void sql_format_writer_free(SqlFormatWriter *writer) {
    str_free(&writer->line);
    str_free(&writer->output);
}

static void emit_line(SqlFormatWriter *writer, StrView line) {
    if (writer->has_line) {
        str_push(&writer->output, '\n');
        if (writer->blank) str_push(&writer->output, '\n');
    }
    str_append(&writer->output, line);
    writer->has_line = true;
    writer->blank = false;
    str_clear(&writer->line);
}

void sql_format_flush(SqlFormatWriter *writer) {
    if (!writer->has_text) return;
    size_t len = writer->line.len;
    while (len && (writer->line.ptr[len - 1] == ' ' || writer->line.ptr[len - 1] == '\t')) --len;
    emit_line(writer, sv_sub(str_view(&writer->line), 0, len));
    writer->has_text = false;
}

static void repeat(Str *out, char c, size_t count) {
    str_reserve(out, out->len + count);
    for (size_t i = 0; i < count; ++i) str_push(out, c);
}

void sql_format_break(SqlFormatWriter *writer, int indent) {
    sql_format_flush(writer);
    str_clear(&writer->line);
    const size_t count = writer->use_tabs ? (size_t)indent : (size_t)indent * (size_t)writer->indent_width;
    repeat(&writer->line, writer->use_tabs ? '\t' : ' ', count);
    writer->indent = indent;
    writer->pending_break = false;
}

void sql_format_pad(SqlFormatWriter *writer, size_t count) {
    repeat(&writer->line, ' ', count);
}

void sql_format_write(SqlFormatWriter *writer, StrView text, bool space) {
    if (space) str_push(&writer->line, ' ');
    str_append(&writer->line, text);
    writer->has_text = true;
}

void sql_format_verbatim(SqlFormatWriter *writer, StrView text) {
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        str_append(&writer->line, line);
        if (!text.ptr) break;
        // The line belongs to a virtual table module. Preserve its trailing blanks.
        emit_line(writer, str_view(&writer->line));
    }
    writer->has_text = true;
    writer->pending_break = false;
}

int sql_format_column(const SqlFormatWriter *writer) {
    int col = 0;
    for (size_t i = 0; i < writer->line.len; ++i)
        col += writer->line.ptr[i] == '\t' ? writer->indent_width : 1;
    return col;
}

int sql_format_sig(const SqlFormatToken *tokens, int first, int end) {
    while (first < end && tokens[first].type == SQL_TOK_COMMENT) ++first;
    return first;
}

int sql_format_match(const SqlFormatToken *tokens, int first, int end, SqlTokenKind opener, SqlTokenKind closer) {
    int depth = 0;
    for (int i = first; i < end; ++i) {
        if (tokens[i].type == opener) ++depth;
        if (tokens[i].type == closer && --depth == 0) return i;
    }
    return end;
}

int sql_format_split(const SqlFormatToken *tokens, SqlFormatSplit *scan, int end, SqlFormatSplitKind kind) {
    while (scan->next < end) {
        const int i = scan->next++;
        const SqlTokenKind type = tokens[i].type;
        if (type == SQL_TOK_LP) ++scan->depth;
        if (type == SQL_TOK_RP) --scan->depth;
        if (kind != SQL_SPLIT_COMMA && scan->depth) continue;
        if (type == SQL_TOK_CASE) ++scan->cases;
        if (type == SQL_TOK_END && scan->cases > 0) --scan->cases;
        if (scan->cases || scan->depth) continue;
        if (kind == SQL_SPLIT_CASE_ARM) {
            if (type == SQL_TOK_WHEN || type == SQL_TOK_ELSE) return i;
        } else if (kind == SQL_SPLIT_COMMA) {
            if (type == SQL_TOK_COMMA) return i;
        } else if (type == SQL_TOK_BETWEEN) {
            ++scan->between;
        } else if (type == SQL_TOK_AND && scan->between > 0) {
            --scan->between;
        } else if (type == SQL_TOK_AND || type == SQL_TOK_OR) {
            return i;
        }
    }
    return end;
}

bool sql_format_forced(const SqlFormatToken *tokens, int first, int end) {
    for (int i = first; i < end; ++i) {
        const SqlFormatToken token = tokens[i];
        if (token.type != SQL_TOK_COMMENT) continue;
        if (token.line_comment || token.end_line > token.line) return true;
        if (i > 0 && token.line > tokens[i - 1].end_line) return true;
        if (i + 1 < end && tokens[i + 1].line > token.end_line) return true;
    }
    return false;
}

bool sql_format_space_at(const SqlFormatToken *tokens, int prev, int current, bool unary) {
    const SqlTokenKind type = tokens[current].type;
    bool call = false;
    if (type == SQL_TOK_LP && !unary) {
        int i = prev - 1;
        while (i >= 0 && tokens[i].type == SQL_TOK_COMMENT) --i;
        if (i >= 1 && tokens[i].type == SQL_TOK_DOT) {
            i -= 2;
            while (i >= 0 && tokens[i].type == SQL_TOK_COMMENT) --i;
        }
        call = sql_format_call_paren(tokens[prev].type, tokens[prev].name_like, i < 0 ? SQL_TOK_EOF : tokens[i].type);
    }
    return sql_format_space(tokens[prev].type, type, unary, call);
}

int sql_format_flat_len(const SqlFormatToken *tokens, int first, int end, int prev, bool unary, bool started) {
    int width = 0;
    for (int i = first; i < end && tokens[i].type != SQL_TOK_EOF; ++i) {
        if (started && prev >= 0 && sql_format_space_at(tokens, prev, i, unary)) ++width;
        width += tokens[i].width;
        const SqlTokenKind type = tokens[i].type;
        unary = (type == SQL_TOK_MINUS || type == SQL_TOK_PLUS || type == SQL_TOK_BIT_NOT) &&
                !(prev >= 0 && (sql_format_operand(tokens[prev].type) || tokens[prev].name_like));
        prev = i;
        started = true;
    }
    return width;
}

static bool take_clause(const SqlFormatToken *tokens, int *head_end, int end, SqlTokenKind want) {
    const int next = sql_format_sig(tokens, *head_end, end);
    if (next == end || tokens[next].type != want) return false;
    *head_end = next + 1;
    return true;
}

bool sql_format_next_clause(const SqlFormatToken *tokens, SqlFormatClauseScan *scan, int end,
                            SqlFormatClause *clause) {
    while (scan->next < end) {
        const int k = scan->next++;
        const SqlTokenKind t = tokens[k].type;
        if (t == SQL_TOK_COMMENT) continue;
        if (t == SQL_TOK_LP) ++scan->depth;
        if (t == SQL_TOK_RP) --scan->depth;
        if (t == SQL_TOK_CASE && !scan->depth) ++scan->cases;
        if (t == SQL_TOK_END && !scan->depth && scan->cases > 0) --scan->cases;
        const SqlTokenKind pt = scan->previous;
        scan->previous = t;
        if (scan->depth || scan->cases || tokens[k].name_like) continue;
        SqlFormatClause c = {.head = k};
        int h = k + 1;
        switch (t) {
            case SQL_TOK_WITH:
                take_clause(tokens, &h, end, SQL_TOK_RECURSIVE);
                c.kind = SQL_CLAUSE_WITH;
                break;
            case SQL_TOK_SELECT:
                if (!take_clause(tokens, &h, end, SQL_TOK_DISTINCT)) take_clause(tokens, &h, end, SQL_TOK_ALL);
                c.kind = SQL_CLAUSE_LIST;
                break;
            case SQL_TOK_FROM:
                if (pt == SQL_TOK_DISTINCT || pt == SQL_TOK_DELETE) continue;
                c.kind = SQL_CLAUSE_LIST;
                break;
            case SQL_TOK_WHERE:
            case SQL_TOK_HAVING:
                c.kind = SQL_CLAUSE_COND;
                break;
            case SQL_TOK_GROUP:
            case SQL_TOK_ORDER:
                take_clause(tokens, &h, end, SQL_TOK_BY);
                c.kind = SQL_CLAUSE_LIST;
                break;
            case SQL_TOK_WINDOW:
            case SQL_TOK_RETURNING:
            case SQL_TOK_SET:
                if (t == SQL_TOK_SET && pt != SQL_TOK_ID && !(pt >= SQL_TOK_ABORT) && pt != SQL_TOK_STRING) continue;
                c.kind = SQL_CLAUSE_LIST;
                break;
            case SQL_TOK_LIMIT:
                break;
            case SQL_TOK_JOIN_KW:
            case SQL_TOK_JOIN:
                if (t == SQL_TOK_JOIN_KW && (pt >= SQL_TOK_ABORT) && pt == SQL_TOK_JOIN_KW) continue;
                while (true) {
                    const int n = sql_format_sig(tokens, h, end);
                    if (n < end && (tokens[n].type == SQL_TOK_JOIN_KW || (t == SQL_TOK_JOIN_KW && tokens[n].type == SQL_TOK_JOIN))) {
                        h = n + 1;
                        if (tokens[n].type == SQL_TOK_JOIN) break;
                        continue;
                    }
                    break;
                }
                if (t == SQL_TOK_JOIN_KW && tokens[h - 1].type != SQL_TOK_JOIN) continue;  // `NATURAL` alone?
                c.kind = SQL_CLAUSE_JOIN;
                break;
            case SQL_TOK_UNION:
                take_clause(tokens, &h, end, SQL_TOK_ALL);
                c.kind = SQL_CLAUSE_COMPOUND;
                break;
            case SQL_TOK_INTERSECT:
            case SQL_TOK_EXCEPT:
                c.kind = SQL_CLAUSE_COMPOUND;
                break;
            case SQL_TOK_VALUES:
                if (pt == SQL_TOK_DEFAULT) continue;
                c.kind = SQL_CLAUSE_VALUES;
                break;
            case SQL_TOK_DEFAULT:
                if (!take_clause(tokens, &h, end, SQL_TOK_VALUES)) continue;
                break;
            case SQL_TOK_INSERT:
            case SQL_TOK_REPLACE:
                if (t == SQL_TOK_REPLACE && pt == SQL_TOK_OR) continue;
                if (take_clause(tokens, &h, end, SQL_TOK_OR)) {
                    const int n = sql_format_sig(tokens, h, end);
                    if (n < end) h = n + 1;
                }
                take_clause(tokens, &h, end, SQL_TOK_INTO);
                break;
            case SQL_TOK_UPDATE:
                if (take_clause(tokens, &h, end, SQL_TOK_OR)) {
                    const int n = sql_format_sig(tokens, h, end);
                    if (n < end) h = n + 1;
                }
                if (pt == SQL_TOK_DO || pt == SQL_TOK_ON) continue;
                break;
            case SQL_TOK_DELETE:
                if (pt == SQL_TOK_ON) continue;
                take_clause(tokens, &h, end, SQL_TOK_FROM);
                break;
            case SQL_TOK_ON:
                if (!take_clause(tokens, &h, end, SQL_TOK_CONFLICT)) continue;
                break;
            default:
                continue;
        }
        c.body = h;
        *clause = c;
        // The head's other words are not clauses of their own.
        if (h > k + 1) scan->previous = tokens[h - 1].type;
        scan->next = h;
        return true;
    }
    return false;
}

static void layout_case(const SqlFormatLayout *l, int first, int end, int indent) {
    SqlFormatSplit scan = {.next = first + 1};
    int arm = sql_format_split(l->tokens, &scan, end, SQL_SPLIT_CASE_ARM);
    l->through(l->context, first);
    sql_format_expr(l, first + 1, arm, indent + 1);
    while (arm < end) {
        const int next = sql_format_split(l->tokens, &scan, end, SQL_SPLIT_CASE_ARM);
        l->line_break(l->context, indent + 1);
        sql_format_expr(l, arm, next, indent + 1);
        arm = next;
    }
    l->line_break(l->context, indent);
    l->through(l->context, end);
}

static bool is_query(const SqlFormatToken *tokens, int first, int end) {
    const int start = sql_format_sig(tokens, first, end);
    if (start >= end) return false;
    const SqlTokenKind type = tokens[start].type;
    return type == SQL_TOK_SELECT || type == SQL_TOK_WITH || type == SQL_TOK_VALUES;
}

static void layout_walk(const SqlFormatLayout *l, int first, int end, int indent) {
    for (int i = first; i < end; ++i) {
        const SqlTokenKind type = l->tokens[i].type;
        if (type == SQL_TOK_LP) {
            const int close = sql_format_match(l->tokens, i, end, SQL_TOK_LP, SQL_TOK_RP);
            if (close < end) {
                const bool query = is_query(l->tokens, i + 1, close);
                if (!l->fits(l->context, i, close + 1) || (query && l->flat_len(l->context, i, close + 1) > 50)) {
                    l->through(l->context, i);
                    if (query) {
                        l->line_break(l->context, indent + 1);
                        sql_format_query(l, i + 1, close, indent + 1);
                    } else {
                        sql_format_list(l, i + 1, close, indent + 1, true);
                    }
                    l->line_break(l->context, indent);
                }
                i = close;
            }
        } else if (type == SQL_TOK_CASE) {
            const int close = sql_format_match(l->tokens, i, end, SQL_TOK_CASE, SQL_TOK_END);
            if (close < end) {
                if (!l->fits(l->context, i, close + 1)) {
                    layout_case(l, i, close, indent);
                    i = close;
                    continue;
                }
                i = close;
            }
        }
        l->through(l->context, i);
    }
}

void sql_format_expr(const SqlFormatLayout *l, int first, int end, int indent) {
    if (first >= end) return;
    if (l->fits(l->context, first, end)) {
        l->through(l->context, end - 1);
        return;
    }
    SqlFormatSplit scan = {.next = first};
    int split = sql_format_split(l->tokens, &scan, end, SQL_SPLIT_LOGICAL);
    if (split == first) split = sql_format_split(l->tokens, &scan, end, SQL_SPLIT_LOGICAL);
    layout_walk(l, first, split, indent);
    while (split < end) {
        const int next = sql_format_split(l->tokens, &scan, end, SQL_SPLIT_LOGICAL);
        l->line_break(l->context, indent + 1);
        l->through(l->context, split);
        layout_walk(l, split + 1, next, indent + 1);
        split = next;
    }
}

void sql_format_list(const SqlFormatLayout *l, int first, int end, int indent, bool break_first) {
    SqlFormatSplit scan = {.next = first};
    int start = first;
    for (;;) {
        const int comma = sql_format_split(l->tokens, &scan, end, SQL_SPLIT_COMMA);
        if (break_first) l->line_break(l->context, indent);
        sql_format_expr(l, start, comma, indent);
        if (comma >= end) return;
        l->through(l->context, comma);
        start = comma + 1;
        while (start < end && l->tokens[start].type == SQL_TOK_COMMENT &&
               l->tokens[start].line == l->tokens[comma].end_line) {
            l->through(l->context, start++);
        }
        break_first = true;
    }
}

static void layout_with(const SqlFormatLayout *l, int start, int end, int indent) {
    const SqlFormatToken *tokens = l->tokens;
    while (start < end) {
        // Find AS outside the optional column list, then the body opener.
        int open = start;
        while (open < end && tokens[open].type != SQL_TOK_AS) {
            if (tokens[open].type == SQL_TOK_LP)
                open = sql_format_match(tokens, open, end, SQL_TOK_LP, SQL_TOK_RP);
            ++open;
        }
        while (open < end && tokens[open].type != SQL_TOK_LP) ++open;
        if (open >= end) {
            sql_format_expr(l, start, end, indent);
            return;
        }
        const int close = sql_format_match(tokens, open, end, SQL_TOK_LP, SQL_TOK_RP);
        l->through(l->context, open);
        l->line_break(l->context, indent + 1);
        sql_format_query(l, open + 1, close, indent + 1);
        l->line_break(l->context, indent);
        l->through(l->context, close);

        const int comma = sql_format_sig(tokens, close + 1, end);
        if (comma >= end || tokens[comma].type != SQL_TOK_COMMA) return;
        l->through(l->context, comma);
        start = comma + 1;
        while (start < end && tokens[start].type == SQL_TOK_COMMENT && tokens[start].line == tokens[comma].end_line)
            l->through(l->context, start++);
        l->line_break(l->context, indent);
    }
}

static void layout_clause(const SqlFormatLayout *l, SqlFormatClause c, int end, int indent) {
    l->through(l->context, c.head);
    if (c.kind == SQL_CLAUSE_WITH) {
        layout_with(l, c.head + 1, end, indent);
        return;
    }
    l->through(l->context, c.body - 1);
    if (c.kind == SQL_CLAUSE_COMPOUND) return;
    if (c.kind == SQL_CLAUSE_LIST || c.kind == SQL_CLAUSE_VALUES || c.kind == SQL_CLAUSE_JOIN) {
        if (l->fits(l->context, c.body, end)) {
            l->through(l->context, end - 1);
            return;
        }
    }
    if (c.kind == SQL_CLAUSE_LIST || c.kind == SQL_CLAUSE_VALUES) {
        SqlFormatSplit scan = {.next = c.body};
        if (c.kind == SQL_CLAUSE_VALUES || sql_format_split(l->tokens, &scan, end, SQL_SPLIT_COMMA) < end) {
            sql_format_list(l, c.body, end, indent + 1, true);
            return;
        }
    }
    if (c.kind == SQL_CLAUSE_JOIN) {
        int depth = 0;
        for (int i = c.body; i < end; ++i) {
            const SqlFormatToken t = l->tokens[i];
            if (t.type == SQL_TOK_LP) ++depth;
            if (t.type == SQL_TOK_RP) --depth;
            if (!depth && !t.name_like && (t.type == SQL_TOK_ON || t.type == SQL_TOK_USING)) {
                sql_format_expr(l, c.body, i, indent);
                l->line_break(l->context, indent + 1);
                sql_format_expr(l, i, end, indent + 1);
                return;
            }
        }
    }
    sql_format_expr(l, c.body, end, indent);
}

void sql_format_query(const SqlFormatLayout *l, int first, int end, int indent) {
    SqlFormatClauseScan scan = {.next = first, .previous = SQL_TOK_EOF};
    SqlFormatClause clause;
    if (!sql_format_next_clause(l->tokens, &scan, end, &clause)) {
        sql_format_expr(l, first, end, indent);
        return;
    }
    if (clause.head != sql_format_sig(l->tokens, first, end))
        sql_format_expr(l, first, clause.head, indent);
    for (;;) {
        SqlFormatClause next;
        const bool more = sql_format_next_clause(l->tokens, &scan, end, &next);
        layout_clause(l, clause, more ? next.head : end, indent);
        if (!more) return;
        l->line_break(l->context, indent);
        clause = next;
    }
}

static int compare_table_items(const void *left, const void *right) {
    const SqlFormatTableItem *a = left, *b = right;
    return (a->first > b->first) - (a->first < b->first);
}

static void layout_table_items(const SqlFormatLayout *l, const SqlFormatTableItem *items,
                               size_t count, int close, int indent) {
    const SqlFormatToken *tokens = l->tokens;
    int width = 0;
    for (size_t i = 0; i < count; ++i) {
        const SqlFormatTableItem it = items[i];
        if (it.name >= 0 && it.type_last >= 0 && tokens[it.name].width > width) width = tokens[it.name].width;
    }
    for (size_t i = 0; i < count; ++i) {
        const SqlFormatTableItem it = items[i];
        l->line_break(l->context, indent);
        l->through(l->context, it.first - 1);
        if (l->after_comment(l->context)) l->line_break(l->context, indent);
        int start = it.first;
        if (it.name >= 0) {
            l->through(l->context, it.name);
            if (it.type_last >= 0 && !sql_format_forced(tokens, it.name, it.name + 2))
                l->pad(l->context, (size_t)(width - tokens[it.name].width));
            start = it.name + 1;
        }
        sql_format_expr(l, start, it.last + 1, indent);
        int next = it.last + 1;
        const int comma = sql_format_sig(tokens, next, close);
        if (next < close && tokens[comma].type == SQL_TOK_COMMA) {
            l->through(l->context, comma);
            next = comma + 1;
        }
        while (next < close && tokens[next].type == SQL_TOK_COMMENT && tokens[next].line == tokens[next - 1].end_line)
            l->through(l->context, next++);
    }
}

void sql_format_create_table(const SqlFormatLayout *l, int name, int end, int indent,
                             SqlFormatTableItem *items, size_t count) {
    const SqlFormatToken *tokens = l->tokens;
    int open = name + 1;
    while (open < end && tokens[open].type != SQL_TOK_LP && tokens[open].type != SQL_TOK_AS) ++open;
    if (open >= end || tokens[open].type == SQL_TOK_AS) {
        l->through(l->context, open < end ? open : end - 1);
        if (open < end) {
            l->line_break(l->context, indent);
            sql_format_query(l, open + 1, end, indent);
        }
        return;
    }
    l->through(l->context, open);
    const int close = sql_format_match(tokens, open, end, SQL_TOK_LP, SQL_TOK_RP);
    bool valid = count != 0;
    for (size_t i = 0; i < count; ++i)
        valid = valid && items[i].first > open && items[i].last < close && items[i].first >= 0;
    if (valid) {
        qsort(items, count, sizeof(*items), compare_table_items);
        layout_table_items(l, items, count, close, indent + 1);
    } else {
        sql_format_list(l, open + 1, close, indent + 1, true);
    }
    l->line_break(l->context, indent);
    l->through(l->context, close);
}

void sql_format_create_view(const SqlFormatLayout *l, int first, int name, int end, int indent) {
    int as = name + 1;
    while (as < end && !(l->tokens[as].type == SQL_TOK_AS && !l->tokens[as].name_like)) {
        if (l->tokens[as].type == SQL_TOK_LP)
            as = sql_format_match(l->tokens, as, end, SQL_TOK_LP, SQL_TOK_RP);
        ++as;
    }
    sql_format_expr(l, first, as < end ? as + 1 : end, indent);
    if (as < end) {
        l->line_break(l->context, indent);
        sql_format_query(l, as + 1, end, indent);
    }
}

static void layout_trigger(const SqlFormatLayout *l, const SqlFormatStatement *st, int first, int stop, int indent) {
    if (st->begin < 0) {
        sql_format_expr(l, first, stop, indent);
        return;
    }
    sql_format_expr(l, first, st->begin, indent);
    l->through(l->context, st->begin);
    for (size_t i = 0; i < st->body_count; ++i) {
        const SqlFormatStatement *body = &st->body[i];
        l->line_break(l->context, indent + 1);
        l->through(l->context, body->first - 1);
        const int last = l->last_on_line(l->context);
        if (last >= 0 && l->tokens[last].type == SQL_TOK_COMMENT &&
            l->tokens[body->first].line > l->tokens[last].end_line)
            l->line_break(l->context, indent + 1);
        sql_format_statement(l, body, indent + 1, stop);
        l->through(l->context, body->last);
    }
    const int finish = sql_format_sig(l->tokens, l->next_token(l->context), stop);
    l->line_break(l->context, indent);
    l->through(l->context, finish < stop ? finish : stop - 1);
}

static void layout_virtual_table(const SqlFormatLayout *l, int module, int stop) {
    const int open = sql_format_sig(l->tokens, module >= 0 ? module + 1 : stop, stop);
    if (open < stop && l->tokens[open].type == SQL_TOK_LP) {
        const int close = sql_format_match(l->tokens, open, stop, SQL_TOK_LP, SQL_TOK_RP);
        l->through(l->context, open - 1);
        l->verbatim(l->context, open, close < stop ? close : stop - 1);
    }
    l->through(l->context, stop - 1);
}

void sql_format_statement(const SqlFormatLayout *l, const SqlFormatStatement *st, int indent, int end) {
    const int last = st->last >= 0 ? st->last : end - 1;
    const int stop = last >= 0 && l->tokens[last].type == SQL_TOK_SEMI ? last : last + 1;
    int first = st->first;
    if (st->explain) {
        const int words = st->explain == 2 ? 3 : 1;
        for (int i = 0; i < words; ++i) {
            const int token = sql_format_sig(l->tokens, first, stop);
            l->through(l->context, token);
            first = token + 1;
        }
    }
    switch (st->kind) {
        case SQL_STMT_SELECT: case SQL_STMT_INSERT: case SQL_STMT_UPDATE: case SQL_STMT_DELETE:
            sql_format_query(l, first, stop, indent);
            break;
        case SQL_STMT_CREATE_TABLE:
            if (st->name >= 0) {
                sql_format_create_table(l, st->name, stop, indent, st->items, st->item_count);
                sql_format_expr(l, l->next_token(l->context), stop, indent);
            } else {
                sql_format_expr(l, first, stop, indent);
            }
            break;
        case SQL_STMT_CREATE_VIEW:
            sql_format_create_view(l, first, st->name, stop, indent);
            break;
        case SQL_STMT_CREATE_VIRTUAL_TABLE:
            layout_virtual_table(l, st->module, stop);
            break;
        case SQL_STMT_CREATE_TRIGGER:
            layout_trigger(l, st, first, stop, indent);
            break;
        default:
            sql_format_expr(l, first, stop, indent);
            break;
    }
    l->through(l->context, st->last >= 0 ? st->last : stop - 1);
}

typedef struct ScriptLine {
    StrView text;
    bool dot;
} ScriptLine;
typedef ARRAY(ScriptLine) ScriptLines;

static void script_lines(ScriptLines *lines, Str *blanked, StrView text, const SqlFormatScriptOps *ops) {
    size_t pending = 0, start = 0;
    for (;;) {
        size_t end = sv_find_char(text, '\n', start);
        if (end == SV_NPOS) end = text.len;
        const StrView line = sv_sub(text, start, end - start);
        const bool dot = sql_is_dot_command_line(line) && ops->settled(sv_sub(text, pending, start - pending));
        const ScriptLine item = {line, dot};
        array_push(lines, item);
        if (dot) pending = end < text.len ? end + 1 : end;
        else str_append(blanked, line);
        str_push(blanked, '\n');
        if (end == text.len) break;
        start = end + 1;
    }
}

static bool blank_line(StrView line) {
    for (size_t i = 0; i < line.len; ++i) {
        const char c = line.ptr[i];
        if (c != ' ' && c != '\t' && c != '\r') return false;
    }
    return true;
}

static StrView script_range(const ScriptLines *lines, size_t first, size_t end) {
    const StrView a = lines->items[first].text, b = lines->items[end - 1].text;
    return sv_make(a.ptr, (size_t)(b.ptr - a.ptr) + b.len);
}

static bool render_sql(Str *rendered, Str *error, int *error_line, StrView sql, int base,
                       int indent_width, int width, const SqlFormatScriptOps *ops) {
    str_clear(rendered);
    ops->render(ops->context, sql, indent_width, width, rendered);
    const int mismatch = sql_format_mismatch(sql, str_view(rendered));
    if (mismatch < 0 && ops->validate(str_view(rendered), NULL, NULL)) return true;

    str_append_cstr(error, "the formatter could not lay this out without changing it (a bug: please report it)");
    *error_line = base;
    for (int i = 0; i < mismatch; ++i) {
        if (sql.ptr[i] == '\n') ++*error_line;
    }
    return false;
}

bool sql_format_script(StrView text, int indent_width, int width, const SqlFormatScriptOps *ops,
                       Str *out, Str *error, int *error_line) {
    if (indent_width <= 0) indent_width = 4;
    if (width < 20) width = 20;
    ScriptLines lines = ARRAY_INIT;
    Str blanked = STR_INIT, rendered = STR_INIT;
    script_lines(&lines, &blanked, text, ops);
    bool ok = ops->validate(str_view(&blanked), error, error_line);
    str_free(&blanked);
    bool previous_blank = false, has_line = false;
    for (size_t start = 0; ok && start < lines.len;) {
        const bool dot = lines.items[start].dot;
        size_t end = start + 1;
        while (end < lines.len && lines.items[end].dot == dot) ++end;
        size_t first = start, stop = end;
        while (first < stop && blank_line(lines.items[first].text)) ++first;
        while (stop > first && blank_line(lines.items[stop - 1].text)) --stop;
        const bool leading_blank = first > start;
        start = end;
        if (first == stop) {
            previous_blank = previous_blank || leading_blank;
            continue;
        }
        const bool separate = has_line && (leading_blank || previous_blank);
        previous_blank = stop < end;
        StrView part = script_range(&lines, first, stop);
        if (!dot) {
            ok = render_sql(&rendered, error, error_line, part, (int)first, indent_width, width, ops);
            if (!ok) break;
            part = str_view(&rendered);
        }
        if (has_line) str_push(out, '\n');
        if (separate) str_push(out, '\n');
        str_append(out, part);
        has_line = true;
    }
    if (!ok) str_clear(out);
    else if (text.len && text.ptr[text.len - 1] == '\n' && out->len) str_push(out, '\n');
    str_free(&rendered);
    array_free(&lines);
    return ok;
}

typedef struct RenderState {
    SqlFormatWriter writer;
    StrView source;
    const SqlFormatToken *tokens;
    int next, last, width;
    bool unary, upper_keywords;
} RenderState;

static void render_token(RenderState *state, int i) {
    state->next = i + 1;
    const SqlFormatToken t = state->tokens[i];
    if (t.type == SQL_TOK_EOF) return;
    SqlFormatWriter *w = &state->writer;
    const bool has_previous = state->last >= 0;
    const SqlFormatToken previous = has_previous ? state->tokens[state->last] : (SqlFormatToken){0};
    const bool near_comment = t.type == SQL_TOK_COMMENT || previous.type == SQL_TOK_COMMENT;
    const int gap = has_previous ? t.line - previous.end_line : 0;
    if (w->pending_break || (near_comment && w->has_text && gap > 0)) {
        sql_format_break(w, w->indent);
        if (near_comment && gap >= 2) w->blank = true;
    }
    const bool space = w->has_text && sql_format_space_at(state->tokens, state->last, i, state->unary);
    const bool operand = has_previous && w->has_text && sql_format_operand(previous.type);
    const StrView text = sv_sub(state->source, (size_t)t.start, (size_t)t.width);
    if (state->upper_keywords && t.type >= SQL_TOK_ABORT && !t.name_like) {
        if (space) str_push(&w->line, ' ');
        sql_upper(&w->line, text);
        w->has_text = true;
    } else {
        sql_format_write(w, text, space);
    }
    state->unary = (t.type == SQL_TOK_MINUS || t.type == SQL_TOK_PLUS || t.type == SQL_TOK_BIT_NOT) &&
                   !operand && !previous.name_like;
    w->pending_break = t.type == SQL_TOK_COMMENT && (t.line_comment || t.end_line > t.line);
    state->last = i;
}

static void render_through(void *context, int i) {
    RenderState *state = context;
    while (state->next <= i) render_token(state, state->next);
}

static void render_break(void *context, int indent) {
    RenderState *state = context;
    sql_format_break(&state->writer, indent);
}

static int render_flat_len(void *context, int first, int end) {
    const RenderState *state = context;
    const int previous = first == state->next ? state->last : first - 1;
    return sql_format_flat_len(state->tokens, first, end, previous, state->unary, state->writer.has_text);
}

static bool render_fits(void *context, int first, int end) {
    const RenderState *state = context;
    return !sql_format_forced(state->tokens, first, end) &&
           sql_format_column(&state->writer) + render_flat_len(context, first, end) <= state->width;
}

static bool render_after_comment(void *context) {
    const RenderState *state = context;
    return state->writer.pending_break ||
           (state->last >= 0 && state->writer.has_text && state->tokens[state->last].type == SQL_TOK_COMMENT);
}

static void render_pad(void *context, size_t width) {
    RenderState *state = context;
    sql_format_pad(&state->writer, width);
}

static int render_next(void *context) {
    const RenderState *state = context;
    return state->next;
}

static int render_last_on_line(void *context) {
    const RenderState *state = context;
    return state->writer.has_text ? state->last : -1;
}

static void render_verbatim(void *context, int first, int last) {
    RenderState *state = context;
    render_through(state, first - 1);
    if (last < first) return;
    render_token(state, first);
    const SqlFormatToken a = state->tokens[first], b = state->tokens[last];
    const int start = a.start + a.width;
    sql_format_verbatim(&state->writer, sv_sub(state->source, (size_t)start, (size_t)(b.start + b.width - start)));
    state->last = last;
    state->next = last + 1;
    state->unary = false;
}

void sql_format_render(Str *out, StrView source, const SqlFormatToken *tokens, size_t token_count,
                       const SqlChunk *chunks, size_t chunk_count,
                       const SqlFormatStatement *statements, size_t statement_count,
                       int indent_width, int width, bool use_tabs, bool upper_keywords) {
    RenderState state = {.writer = {.indent_width = indent_width, .use_tabs = use_tabs},
                         .source = source, .tokens = tokens, .last = -1, .width = width,
                         .upper_keywords = upper_keywords};
    const SqlFormatLayout layout = {tokens, &state, render_through, render_break, render_fits, render_flat_len,
                                    render_after_comment, render_pad, render_next, render_last_on_line, render_verbatim};
    size_t si = 0;
    for (size_t ci = 0; ci < chunk_count; ++ci) {
        const SqlChunk chunk = chunks[ci];
        while (state.next < chunk.end_tok && tokens[state.next].type == SQL_TOK_COMMENT && state.last >= 0 &&
               tokens[state.next].line == tokens[state.last].end_line)
            render_token(&state, state.next);
        if (state.next >= chunk.end_tok) continue;
        if (state.writer.has_line || state.writer.has_text) {
            const int gap = tokens[state.next].line - tokens[state.last].end_line;
            render_break(&state, 0);
            if (gap >= 2) state.writer.blank = true;
        }
        while (si < statement_count && statements[si].first < chunk.first_tok) ++si;
        if (si < statement_count && statements[si].first < chunk.end_tok) {
            const SqlFormatStatement *st = &statements[si++];
            if (st->kind != SQL_STMT_EMPTY && st->first >= 0) {
                render_through(&state, st->first - 1);
                if (state.next == st->first && state.last >= 0 && tokens[state.last].type == SQL_TOK_COMMENT) {
                    const int gap = tokens[state.next].line - tokens[state.last].end_line;
                    if (gap > 0) render_break(&state, 0);
                    if (gap >= 2) state.writer.blank = true;
                }
                sql_format_statement(&layout, st, 0, chunk.end_tok);
            }
        }
        render_through(&state, chunk.end_tok - 1);
    }
    render_through(&state, (int)token_count - 2);
    sql_format_flush(&state.writer);
    str_append(out, str_view(&state.writer.output));
    sql_format_writer_free(&state.writer);
}
