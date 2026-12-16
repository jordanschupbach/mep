#include "sql_lsp.h"
#include "sql_lsp_vocab.h"
#include <ctype.h>
enum {
    FUNCTION = 3,
    FIELD = 5,
    VARIABLE = 6,
    CLASS = 7,
    INTERFACE = 8,
    PROPERTY = 10,
    KEYWORD = 14,
    REFERENCE = 18,
    STRUCT = 22
};
static const char *const kStatementStarts[] = {
    "SELECT",
    "INSERT INTO",
    "UPDATE",
    "DELETE FROM",
    "WITH",
    "CREATE TABLE",
    "CREATE VIEW",
    "CREATE INDEX",
    "CREATE UNIQUE INDEX",
    "CREATE TRIGGER",
    "CREATE VIRTUAL TABLE",
    "DROP TABLE",
    "DROP VIEW",
    "DROP INDEX",
    "DROP TRIGGER",
    "ALTER TABLE",
    "PRAGMA",
    "BEGIN",
    "COMMIT",
    "ROLLBACK",
    "SAVEPOINT",
    "RELEASE",
    "ATTACH",
    "DETACH",
    "VACUUM",
    "REINDEX",
    "ANALYZE",
    "EXPLAIN",
    "EXPLAIN QUERY PLAN",
    "REPLACE INTO",
    "VALUES",
};

static const char *const kClauseKeywords[] = {
    "FROM",
    "WHERE",
    "GROUP BY",
    "HAVING",
    "ORDER BY",
    "LIMIT",
    "OFFSET",
    "JOIN",
    "LEFT JOIN",
    "INNER JOIN",
    "CROSS JOIN",
    "NATURAL JOIN",
    "ON",
    "USING",
    "AS",
    "AND",
    "OR",
    "NOT",
    "IN",
    "IS",
    "IS NOT",
    "NULL",
    "LIKE",
    "GLOB",
    "BETWEEN",
    "EXISTS",
    "CASE",
    "WHEN",
    "THEN",
    "ELSE",
    "END",
    "DISTINCT",
    "UNION",
    "UNION ALL",
    "INTERSECT",
    "EXCEPT",
    "ASC",
    "DESC",
    "NULLS FIRST",
    "NULLS LAST",
    "CAST",
    "COLLATE",
    "ESCAPE",
    "OVER",
    "PARTITION BY",
    "FILTER",
    "WINDOW",
    "RETURNING",
    "SET",
    "VALUES",
    "DEFAULT VALUES",
    "ON CONFLICT",
    "DO NOTHING",
    "DO UPDATE SET",
    "TRUE",
    "FALSE",
    "CURRENT_DATE",
    "CURRENT_TIME",
    "CURRENT_TIMESTAMP",
};

static const char *const kDdlKeywords[] = {
    "INTEGER",
    "TEXT",
    "REAL",
    "BLOB",
    "NUMERIC",
    "ANY",
    "PRIMARY KEY",
    "AUTOINCREMENT",
    "NOT NULL",
    "UNIQUE",
    "CHECK",
    "DEFAULT",
    "COLLATE",
    "REFERENCES",
    "FOREIGN KEY",
    "ON DELETE",
    "ON UPDATE",
    "CASCADE",
    "SET NULL",
    "RESTRICT",
    "NO ACTION",
    "CONSTRAINT",
    "GENERATED ALWAYS AS",
    "STORED",
    "VIRTUAL",
    "WITHOUT ROWID",
    "STRICT",
    "IF NOT EXISTS",
};

typedef struct {
    Arena *a;
    const SqlParse *p;
    SqlByteRange replacement;
    StrView prefix;
    StrMap seen;
    SqlCompletions out;
    SqlLspObjects objects;
    SqlCompletionScope scope;
    int first, end;
    ARRAY(int) before;
} Completion;
static StrView name_at(Completion *c, int tok) {
    return sql_dequoted(c->a, sql_token_text(c->p, tok));
}
static SqlTokenKind previous(Completion *c, size_t back) {
    return back < c->before.len ? c->p->tokens.items[c->before.items[c->before.len - 1 - back]].type : SQL_TOK_EOF;
}
static void offer(Completion *c, StrView label, int kind, StrView detail, StrView doc, StrView insert) {
    if (c->prefix.len && !sv_eq_ignore_ascii_case(sv_sub(label, 0, c->prefix.len), c->prefix)) return;
    unsigned *mask = strmap_put(&c->seen, label, NULL);
    unsigned bit = 1u << (unsigned)kind;
    if (*mask & bit) return;
    *mask |= bit;
    SqlServerCompletion item = {label, insert.len ? insert : label, detail, doc, kind, c->replacement};
    arena_push(c->a, &c->out, item);
}
static void tables(Completion *c) {
    for (size_t i = 0; i < c->scope.ctes.len; i++)
        offer(c, name_at(c, c->scope.ctes.items[i].name), STRUCT, SV_LIT("CTE"), SV_LIT(""), SV_LIT(""));
    for (size_t i = 0; i < c->objects.len; i++) {
        const SqlLspObject *o = &c->objects.items[i];
        SqlSchemaObjectKind k = o->fields.kind;
        if (k == SQL_SCHEMA_INDEX || k == SQL_SCHEMA_TRIGGER) continue;
        offer(c, o->name, k == SQL_SCHEMA_VIEW ? INTERFACE : CLASS, sv_from_cstr(sql_kind_name(k)),
              sql_columns_block(c->a, o), sql_quote(c->a, o->name));
    }
}
static void field(Completion *c, StrView name, StrView type, StrView table) {
    StrView detail = !table.len ? type : !type.len ? table : indexed_concat(c->a, type, SV_LIT(" — "), table);
    offer(c, name, FIELD, detail, SV_LIT(""), sql_quote(c->a, name));
}
static void columns(Completion *c, StrView name, bool insert) {
    StrView table = insert ? SV_LIT("") : name;
    for (size_t i = 0; i < c->scope.ctes.len; i++) {
        SqlCompletionCte entry = c->scope.ctes.items[i];
        if (!entry.column_count || !sv_eq_ignore_ascii_case(name_at(c, entry.name), name)) continue;
        for (size_t j = 0; j < entry.column_count; j++)
            field(c, name_at(c, c->scope.columns.items[entry.first_column + j]), SV_LIT(""), table);
        return;
    }
    for (size_t i = 0; i < c->objects.len; i++) {
        const SqlLspObject *o = &c->objects.items[i];
        if (!sv_eq_ignore_ascii_case(o->name, name)) continue;
        for (size_t j = 0; j < o->columns.len; j++)
            field(c, o->columns.items[j].name, o->columns.items[j].type, table);
        return;
    }
    size_t n = 0;
    const char *const *cols = sql_index_table_function(indexed_lower(c->a, name), &n);
    if (cols)
        for (size_t i = 0; i < n; i++)
            field(c, sv_from_cstr(cols[i]), SV_LIT(""), table);
}
static bool table_position(Completion *c) {
    SqlTokenKind prev = previous(c, 0), one = previous(c, 1), two = previous(c, 2);
    switch (prev) {
        case SQL_TOK_FROM:
        case SQL_TOK_JOIN:
        case SQL_TOK_INTO:
        case SQL_TOK_UPDATE:
        case SQL_TOK_REFERENCES: return true;
        case SQL_TOK_TABLE: return one != SQL_TOK_CREATE && one != SQL_TOK_TEMP && one != SQL_TOK_VIRTUAL;
        case SQL_TOK_VIEW: return one == SQL_TOK_DROP;
        case SQL_TOK_ON:
            return two == SQL_TOK_INDEX || previous(c, 3) == SQL_TOK_INDEX || one == SQL_TOK_INSERT ||
                   one == SQL_TOK_UPDATE || one == SQL_TOK_DELETE || one == SQL_TOK_OF;
        case SQL_TOK_COMMA:
            for (size_t i = 0; i < c->before.len; i++)
                switch (previous(c, i)) {
                    case SQL_TOK_FROM: return true;
                    case SQL_TOK_SELECT:
                    case SQL_TOK_WHERE:
                    case SQL_TOK_LP:
                    case SQL_TOK_RP:
                    case SQL_TOK_SET:
                    case SQL_TOK_ON:
                    case SQL_TOK_GROUP:
                    case SQL_TOK_ORDER: return false;
                    default: break;
                }
            return false;
        case SQL_TOK_EXISTS: return one == SQL_TOK_IF && (two == SQL_TOK_TABLE || two == SQL_TOK_VIEW);
        default: return false;
    }
}
static void complete(Completion *c) {
    const SqlLexTokens *t = &c->p->tokens;
    SqlTokenKind prev = previous(c, 0);
    if (prev == SQL_TOK_DOT && c->before.len >= 2 && sql_index_name_token(t, c->before.items[c->before.len - 2])) {
        StrView q = indexed_lower(c->a, name_at(c, c->before.items[c->before.len - 2])), table = q;
        for (size_t i = 0; i < c->scope.sources.len; i++) {
            SqlCompletionSource s = c->scope.sources.items[i];
            if (sv_eq_ignore_ascii_case(name_at(c, s.alias), q)) table = name_at(c, s.name);
        }
        if (sv_eq_cstr(q, "new") || sv_eq_cstr(q, "old") || sv_eq_cstr(q, "excluded"))
            for (int i = c->first; i + 1 < c->end; i++) {
                SqlTokenKind k = t->items[i].type;
                if ((k == SQL_TOK_ON || k == SQL_TOK_INTO) && sql_index_name_token(t, i + 1)) {
                    table = name_at(c, i + 1);
                    break;
                }
            }
        columns(c, table, false);
        return;
    }
    if (table_position(c)) {
        tables(c);
        if (prev == SQL_TOK_FROM || prev == SQL_TOK_JOIN || prev == SQL_TOK_COMMA) {
            static const char *const functions[] = {"json_each", "json_tree", "generate_series", "pragma_table_info"};
            for (size_t i = 0; i < 4; i++) {
                StrView name = sv_from_cstr(functions[i]);
                offer(c, name, FUNCTION, SV_LIT("table-valued function"), SV_LIT(""),
                      indexed_concat(c->a, name, SV_LIT("(")));
            }
        }
        return;
    }
    if ((prev == SQL_TOK_INDEX || prev == SQL_TOK_TRIGGER) && previous(c, 1) == SQL_TOK_DROP) {
        for (size_t i = 0; i < c->objects.len; i++) {
            const SqlLspObject *o = &c->objects.items[i];
            SqlSchemaObjectKind k = o->fields.kind;
            if (k == (prev == SQL_TOK_INDEX ? SQL_SCHEMA_INDEX : SQL_SCHEMA_TRIGGER))
                offer(c, o->name, REFERENCE, sv_from_cstr(sql_kind_name(k)), SV_LIT(""), sql_quote(c->a, o->name));
        }
        return;
    }
    if (prev == SQL_TOK_PRAGMA || (prev == SQL_TOK_DOT && previous(c, 2) == SQL_TOK_PRAGMA)) {
        size_t n;
        const SqlLspPragma *ps = SqlLspPragmaTable(&n);
        for (size_t i = 0; i < n; i++)
            offer(c, sv_from_cstr(ps[i].name), PROPERTY, SV_LIT("PRAGMA"), sv_from_cstr(ps[i].doc), SV_LIT(""));
        return;
    }
    if (!c->before.len || prev == SQL_TOK_SEMI || prev == SQL_TOK_BEGIN || prev == SQL_TOK_EXPLAIN ||
        prev == SQL_TOK_PLAN) {
        for (size_t i = 0; i < sizeof(kStatementStarts) / sizeof(*kStatementStarts); i++) {
            StrView k = sv_from_cstr(kStatementStarts[i]);
            const SqlLspKeywordDoc *d = sql_vocab_find_keyword(k);
            offer(c, k, KEYWORD, SV_LIT("statement"), sv_from_cstr(d ? d->doc : ""), SV_LIT(""));
        }
        return;
    }
    int depth = 0;
    bool ddl = false;
    for (size_t b = 0; b < c->before.len; b++) {
        SqlTokenKind k = previous(c, b);
        if (k == SQL_TOK_RP) depth++;
        if (k == SQL_TOK_LP) {
            if (!depth && b + 2 < c->before.len && previous(c, b + 2) == SQL_TOK_INTO) {
                int tok = c->before.items[c->before.len - 2 - b];
                if (sql_index_name_token(t, tok)) {
                    columns(c, name_at(c, tok), true);
                    return;
                }
            }
            if (depth > 0) depth--;
        }
        if (k == SQL_TOK_CREATE)
            ddl = (b && previous(c, b - 1) == SQL_TOK_TABLE) || (b >= 2 && previous(c, b - 2) == SQL_TOK_TABLE);
    }
    for (size_t i = 0; i < c->scope.sources.len; i++) {
        SqlCompletionSource s = c->scope.sources.items[i];
        StrView table = name_at(c, s.name), alias = indexed_lower(c->a, name_at(c, s.alias));
        columns(c, table, false);
        if (!sv_eq_ignore_ascii_case(alias, table))
            offer(c, alias, VARIABLE, indexed_concat(c->a, SV_LIT("alias of "), table), SV_LIT(""), SV_LIT(""));
    }
    if (ddl)
        for (size_t i = 0; i < sizeof(kDdlKeywords) / sizeof(*kDdlKeywords); i++)
            offer(c, sv_from_cstr(kDdlKeywords[i]), KEYWORD, SV_LIT(""), SV_LIT(""), SV_LIT(""));
    size_t n;
    const SqlLspFunction *fs = SqlLspFunctionTable(&n);
    for (size_t i = 0; i < n; i++) {
        StrView name = sv_from_cstr(fs[i].name), sig = sv_from_cstr(fs[i].signatures);
        offer(c, name, FUNCTION, sv_sub(sig, 0, sv_find_char(sig, '\n', 0)), sv_from_cstr(fs[i].doc),
              indexed_concat(c->a, name, SV_LIT("(")));
    }
    for (size_t i = 0; i < sizeof(kClauseKeywords) / sizeof(*kClauseKeywords); i++)
        offer(c, sv_from_cstr(kClauseKeywords[i]), KEYWORD, SV_LIT(""), SV_LIT(""), SV_LIT(""));
    if (!c->scope.sources.len) tables(c);
}
SqlCompletions sql_completions(SqlQuery q) {
    if (q.line < 0 || q.col < 0 || (size_t)q.line >= q.doc->lines.len) return (SqlCompletions){0};
    StrView l = q.doc->lines.items[q.line];
    if ((size_t)q.col > l.len) q.col = (int)l.len;
    int start = q.col;
    while (start > 0) {
        unsigned char ch = (unsigned char)l.ptr[start - 1];
        if (ch < 128 && ch != '_' && ch != '$' && !isalnum(ch)) break;
        start--;
    }
    SqlIndex *x = sql_request_index(q.doc);
    const SqlParse *p = &x->parse;
    int offset = sql_offset(x, q.line, start);
    for (size_t i = 0; i < p->tokens.len; i++) {
        SqlLexToken t = p->tokens.items[i];
        if (t.start < offset && offset < t.start + t.len && (t.type == SQL_TOK_COMMENT || t.type == SQL_TOK_STRING))
            return (SqlCompletions){0};
    }
    int chunk = sql_index_chunk_at(&p->chunks, offset);
    Completion c = {.a = &q.doc->arena,
                    .p = p,
                    .prefix = sv_sub(l, (size_t)start, (size_t)(q.col - start)),
                    .replacement = {q.line, start, q.line, q.col},
                    .objects = sql_all_objects(q.doc),
                    .end = (int)p->tokens.len - 1};
    if (chunk >= 0) {
        c.first = p->chunks.items[chunk].first_tok;
        c.end = p->chunks.items[chunk].end_tok;
    }
    for (int i = c.first; i < c.end; i++) {
        SqlLexToken t = p->tokens.items[i];
        if (t.start >= offset) break;
        if (t.type != SQL_TOK_COMMENT && t.type != SQL_TOK_EOF) arena_push(c.a, &c.before, i);
    }
    sql_index_completion_scan(&p->tokens, c.first, c.end, &c.scope);
    strmap_init(&c.seen, sizeof(unsigned));
    complete(&c);
    strmap_free(&c.seen);
    sql_index_completion_free(&c.scope);
    return c.out;
}
