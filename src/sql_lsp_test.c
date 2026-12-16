#include "sql_lsp.h"
#include "sql_lsp_vocab.h"
static int checks;
#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #expr, __FILE__, __LINE__);                                 \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)

static Arena arena;
static ARRAY(SqlRequest *) requests;
static ARRAY(SqlParse) parses;
static ARRAY(SqlSchemaObjects) schemas;
static void reset(void) {
    for (size_t i = 0; i < requests.len; i++)
        sql_request_free(requests.items[i]);
    for (size_t i = 0; i < parses.len; i++)
        sql_parse_free(&parses.items[i]);
    for (size_t i = 0; i < schemas.len; i++)
        sql_schema_objects_free(&schemas.items[i]);
    array_free(&requests);
    array_free(&parses);
    array_free(&schemas);
    arena_free(&arena);
}
static SqlRequest *request(const char *text, const SqlLspContext *ctx) {
    SqlRequest *d = arena_alloc(&arena, sizeof(*d));
    sql_request_init(d, sv_from_cstr(text));
    if (ctx) d->ctx = *ctx;
    array_push(&requests, d);
    return d;
}
static SqlParse parse(const char *text) {
    SqlParse p = sql_parse_script(sv_from_cstr(text));
    array_push(&parses, p);
    return p;
}
static SqlLspObjects schema(const char *text, const char *origin, bool database) {
    SqlSchemaObjects owned = sql_script_objects(sv_from_cstr(text), sv_from_cstr(origin),
                                                database ? SV_LIT("") : sv_from_cstr(origin), database);
    array_push(&schemas, owned);
    SqlLspObjects objects = {0};
    sql_append_objects(&arena, &objects, &owned, NULL);
    return objects;
}
static StrView keep(Str s) {
    return indexed_take(&arena, &s);
}
static int count(SqlLspDiagnostics ds, const char *code) {
    int n = 0;
    for (size_t i = 0; i < ds.len; i++)
        n += sv_eq_cstr(ds.items[i].code, code) ? 1 : 0;
    return n;
}
static bool has(const char *text, const char *code) {
    return count(sql_diagnostics(request(text, NULL)), code) > 0;
}
static bool quiet(const char *text, const SqlLspContext *ctx) {
    SqlLspDiagnostics ds = sql_diagnostics(request(text, ctx));
    if (ds.len) fprintf(stderr, "expected no diagnostics for:\n%s\n", text);
    for (size_t i = 0; i < ds.len; i++) {
        SqlLspDiagnostic d = ds.items[i];
        fprintf(stderr, "  %d:%d %s %s\n", d.range.line, d.range.col, d.code.ptr, d.message.ptr);
    }
    return !ds.len;
}
static bool has_label(SqlCompletions items, const char *label) {
    for (size_t i = 0; i < items.len; i++)
        if (sv_eq_cstr(items.items[i].label, label)) return true;
    return false;
}
static StrView hover_on(const char *text, const char *needle, size_t from) {
    size_t at = sv_find(sv_from_cstr(text), sv_from_cstr(needle), from);
    CHECK(at != SV_NPOS);
    return sql_hover((SqlQuery){request(text, NULL), 0, (int)at}).text;
}
static bool mentions(StrView s, const char *needle) {
    return sv_find(s, sv_from_cstr(needle), 0) != SV_NPOS;
}
static SqlDatabaseHeaderView header(const char *text) {
    SqlRequest *d = request(text, NULL);
    return sql_index_database_header(d->lines.items, d->lines.len);
}
static StrView describe(const char *name, SqlLspObjects objects) {
    Str out = {0};
    sql_describe(&out, sv_from_cstr(name), objects);
    return keep(out);
}
static StrView wrap(const char *text, size_t width) {
    Str out = {0};
    sql_vocab_wrap(&out, sv_from_cstr(text), width);
    return keep(out);
}
static StrView diagnostic(const char *file, SqlLspDiagnostic d) {
    Str out = {0};
    sql_index_format_diagnostic(&out, sv_from_cstr(file), d.range, d.severity, d.code, d.message);
    return keep(out);
}
#define SCHEMA                                                                                                         \
    "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL, email TEXT);\n"                                   \
    "CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER REFERENCES users(id), total REAL);\n"
static void test_parser(void) {
    // The three syntax errors, worded and placed as SQLite does.
    {
        SqlParse p = parse("SELECT * FROM;");
        CHECK(p.errors.len == 1);
        CHECK(sv_eq_cstr(p.errors.items[0].message, "near \";\": syntax error"));
        CHECK(p.errors.items[0].offset == 13);
    }
    {
        SqlParse p = parse("SELECT (1");
        CHECK(p.errors.len == 1);
        CHECK(sv_eq_cstr(p.errors.items[0].message, "incomplete input"));
        CHECK(p.errors.items[0].offset == -1);
    }
    {
        SqlParse p = parse("SELECT 1 ^ 2;");
        CHECK(p.errors.len == 1);
        CHECK(sv_eq_cstr(p.errors.items[0].message, "unrecognized token: \"^\""));
    }
    // One error per statement; the next statement starts fresh.
    {
        SqlParse p = parse("SELECT FROM;\nSELECT 1;\nSELECT 2 2;\n");
        CHECK(p.chunks.len == 3);
        CHECK(p.errors.len == 2);
        CHECK(p.errors.items[1].chunk == 2);
    }
    // Fallback keywords are identifiers where an identifier fits.
    CHECK((!parse("CREATE TABLE key (replace TEXT, action INT); SELECT replace FROM key;").errors.len));
    // ... and not where the keyword itself has a meaning.
    CHECK(!(!parse("SELECT raise FROM t;").errors.len));
    // A trigger's `;` does not end the statement.
    {
        SqlParse p = parse("CREATE TRIGGER t AFTER INSERT ON a BEGIN SELECT 1; SELECT 2; END; SELECT 3;");
        CHECK((!p.errors.len));
        CHECK(p.chunks.len == 2);
        CHECK(p.stmts.items[0].kind == SQL_STMT_CREATE_TRIGGER);
        CHECK(p.stmts.items[0].body.len == 2);
    }
    // WINDOW / OVER / FILTER are keywords only in their places.
    CHECK((!parse("SELECT window, over, filter FROM t;").errors.len));
    CHECK((!parse("SELECT sum(x) FILTER (WHERE x > 0) OVER w FROM t WINDOW w AS (ORDER BY y);").errors.len));
    // The shape of what it read.
    {
        SqlParse p = parse("WITH c(x) AS (SELECT 1) SELECT a.x AS y FROM c AS a JOIN t USING (x) WHERE y > 0;");
        CHECK((!p.errors.len));
        const SqlStmt st = p.stmts.items[0];
        CHECK(st.kind == SQL_STMT_SELECT);
        CHECK(st.select->with->ctes.len == 1);
        CHECK(st.select->with->ctes.items[0].columns.len == 1);
        const SqlCore core = st.select->cores.items[0];
        CHECK(core.from.len == 2);
        CHECK(sv_eq_cstr(core.from.items[0].alias.text, "a"));
        CHECK(core.from.items[1].using_cols.len == 1);
        CHECK(sv_eq_cstr(core.cols.items[0].alias.text, "y"));
        CHECK(core.cols.items[0].expr->kind == SQL_EXPR_COLUMN);
        CHECK(sv_eq_cstr(core.cols.items[0].expr->table.text, "a"));
    }
    // Dot-commands are blanked where no statement is pending, kept inside one.
    {
        StrView s = keep(sql_blank_commands(SV_LIT(".headers on\nSELECT 1;\n.mode column\n")));
        CHECK(sv_eq_cstr(s, "           \nSELECT 1;\n            \n"));
        StrView inside = keep(sql_blank_commands(SV_LIT("SELECT 1\n.5;\n")));
        CHECK(sv_eq_cstr(inside, "SELECT 1\n.5;\n"));
    }
}

static void test_diagnostics(void) {
    // Syntax errors carry SQLite's message.
    {
        SqlLspDiagnostics ds = sql_diagnostics(request("SELECT * FROM;\n", NULL));
        CHECK(ds.len == 1);
        CHECK(sv_eq_cstr(ds.items[0].code, "syntax-error"));
        CHECK(sv_eq_cstr(ds.items[0].message, "near \";\": syntax error"));
        CHECK(ds.items[0].range.col == 13);
    }
    CHECK(has("SELECT 1 ^ 2;", "syntax-error"));
    // Idiomatic SQL is quiet.
    CHECK(quiet(SCHEMA
                "SELECT u.name, count(*) AS n FROM users u JOIN orders o ON o.user_id = u.id GROUP BY u.name "
                "HAVING n > 1 ORDER BY n DESC;\n"
                "INSERT INTO users (name, email) VALUES ('a', 'b');\n"
                "INSERT INTO users VALUES (1, 'a', 'b');\n"
                "UPDATE orders SET total = total * 2 WHERE user_id IN (SELECT id FROM users WHERE name LIKE 'a%');\n"
                "DELETE FROM orders WHERE rowid = 3;\n"
                "WITH big AS (SELECT * FROM orders WHERE total > 10) SELECT big.id FROM big;\n"
                "SELECT x.value FROM json_each('[1,2]') AS x;\n"
                "SELECT name FROM sqlite_schema WHERE type = 'table';\n"
                "SELECT id FROM users WHERE email IS NULL;\n"
                "WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt WHERE x < 10) SELECT x FROM cnt;\n"
                "SELECT * FROM users NATURAL JOIN orders;\n"
                "SELECT id FROM users JOIN orders USING (id);\n"
                "INSERT INTO users (id, name) VALUES (1, 'x') ON CONFLICT (id) DO UPDATE SET name = excluded.name;\n"
                "CREATE TRIGGER trg AFTER UPDATE OF name ON users BEGIN UPDATE orders SET total = 0 "
                "WHERE user_id = new.id; END;\n"
                "SELECT sum(total) OVER w FROM orders WINDOW w AS (PARTITION BY user_id);\n"
                "PRAGMA foreign_keys = ON;\n"
                "SELECT TRUE, FALSE, CURRENT_TIMESTAMP;\n",
                NULL));
    // Unknown names, once the document declares tables of its own.
    CHECK(has(SCHEMA "SELECT * FROM userz;", "unknown-table"));
    CHECK(has(SCHEMA "SELECT nme FROM users;", "unknown-column"));
    CHECK(has(SCHEMA "SELECT u.nme FROM users u;", "unknown-column"));
    CHECK(has(SCHEMA "INSERT INTO users (nme) VALUES (1);", "unknown-column"));
    CHECK(has(SCHEMA "UPDATE users SET nme = 1;", "unknown-column"));
    // ... but not without any schema to go on (a file of queries against a database it does not name).
    CHECK(quiet("SELECT a, b FROM somewhere WHERE c = 1;", NULL));
    // ... nor through a table whose columns are unknown.
    CHECK(quiet(SCHEMA "CREATE VIRTUAL TABLE v USING mymodule(x);\nSELECT anything FROM v;", NULL));
    CHECK(has(SCHEMA "SELECT id FROM users, orders;", "ambiguous-column"));
    CHECK(!has(SCHEMA "SELECT id FROM users JOIN orders USING (id);", "ambiguous-column"));
    CHECK(has("SELECT nosuchfn(1);", "unknown-function"));
    CHECK(has("SELECT substr();", "wrong-arity"));
    CHECK(has("SELECT abs(1, 2);", "wrong-arity"));
    CHECK(!has("SELECT substr('abc', 2), substr('abc', 1, 2), count(*), max(1, 2, 3), printf('%d', 1, 2);",
               "wrong-arity"));
    CHECK(has("SELECT 1 WHERE 1 = NULL;", "compare-null"));
    CHECK(has("SELECT 1 WHERE NULL <> 1;", "compare-null"));
    CHECK(!has("SELECT 1 WHERE 1 IS NULL;", "compare-null"));
    CHECK(has("WITH a AS (SELECT 1) SELECT 2;", "unused-cte"));
    CHECK(has("WITH a AS (SELECT 1), a AS (SELECT 2) SELECT * FROM a;", "duplicate-cte"));
    CHECK(has(SCHEMA "SELECT 1 FROM users u JOIN orders u;", "duplicate-alias"));
    CHECK(has(SCHEMA "INSERT INTO users VALUES (1, 'a');", "insert-count"));
    CHECK(has(SCHEMA "INSERT INTO users (id, name) VALUES (1);", "insert-count"));
    CHECK(!has(SCHEMA "INSERT INTO users (id, name) SELECT id, name FROM users;", "insert-count"));
    CHECK(has("VALUES (1, 2), (3);", "values-count"));
    CHECK(has("SELECT 1, 2 UNION SELECT 3;", "compound-column-count"));
    CHECK(has("WITH c(a, b) AS (SELECT 1) SELECT * FROM c;", "cte-column-count"));
    CHECK(has("CREATE TABLE t (a, b, a);", "duplicate-column"));
    CHECK(has(SCHEMA "SELECT id FROM orders WHERE count(*) > 1;", "misused-aggregate"));
    CHECK(!has(SCHEMA "SELECT id FROM orders WHERE total > (SELECT max(total) FROM orders);", "misused-aggregate"));
    CHECK(!has(SCHEMA "SELECT id FROM orders WHERE max(total, 1) > 2;", "misused-aggregate"));
    CHECK(has(SCHEMA "SELECT id FROM users WHERE name = \"bob\";", "double-quoted-string"));
    CHECK(has("PRAGMA no_such_pragma;", "unknown-pragma"));
    CHECK(!has("PRAGMA journal_mode = WAL; PRAGMA main.table_info(t);", "unknown-pragma"));
    CHECK(has("SELECT sum(x) OVER nowin FROM (SELECT 1 AS x);", "unknown-window"));
    // Calibrated against SQLite on its own test suite (help/sql-lsp.org): each of these prepares fine there.
    CHECK(quiet("CREATE TABLE t2 (a INTEGER);\nINSERT INTO t2 VALUES (1);\nALTER TABLE t2 ADD COLUMN b;\n"
                "INSERT INTO t2 VALUES (1, 2);",
                NULL));
    CHECK(quiet("CREATE TABLE t (a);\nINSERT INTO t VALUES (1);\nDROP TABLE t;\nCREATE TABLE t (a, b);\n"
                "INSERT INTO t VALUES (1, 2);",
                NULL));
    CHECK(quiet("SELECT sqlite_version(*);", NULL));
    CHECK(quiet("CREATE TABLE t1 (a, b);\nINSERT INTO t1 VALUES (1, 2);\nINSERT INTO t1 SELECT * FROM t1;\n"
                "ALTER TABLE t1 ADD COLUMN c;\nINSERT INTO t1 VALUES (1, 2, 3);",
                NULL));
    CHECK(quiet("CREATE TABLE t1 (a, b);\nINSERT INTO t1 VALUES (1, 2);\nALTER TABLE t1 RENAME COLUMN a TO c;\n"
                "INSERT INTO t1 VALUES (1, 2);\nALTER TABLE t1 DROP COLUMN b;\nINSERT INTO t1 VALUES (1);",
                NULL));
    CHECK(quiet("CREATE TABLE t1 (x AS (typeof(y)), y);\nINSERT INTO t1 VALUES (1);", NULL));
    CHECK(quiet("CREATE VIRTUAL TABLE fts USING fts3(tags TEXT);\nINSERT INTO fts (docid, tags) VALUES (1, 'x');\n"
                "SELECT count(*) FROM fts_segdir;\nSELECT fts FROM fts WHERE fts MATCH 'x';\n"
                "CREATE VIRTUAL TABLE t0 USING fts4(order=desc);\nINSERT INTO t0(rowid, content) VALUES (1, 'abc');\n"
                "CREATE VIRTUAL TABLE r USING rtree(id, x0, x1, +label);\nSELECT label FROM r;",
                NULL));
    CHECK(has("CREATE VIRTUAL TABLE fts USING fts5(a, b);\nSELECT c FROM fts;", "unknown-column"));
    CHECK(
        quiet("CREATE VIRTUAL TABLE t2 USING fts3(xyz=abc);\nSELECT xyz FROM t2;\n"
              "CREATE VIRTUAL TABLE t4 USING fts4(a, languageid=l);\nSELECT l FROM t4;\nINSERT INTO t4 VALUES ('x');\n"
              "CREATE TABLE e (a, b);\nCREATE VIRTUAL TABLE t5 USING fts4(content=e);\nSELECT a FROM t5;"
              "CREATE VIRTUAL TABLE t7 USING fts4(languageid=lid);\nINSERT INTO t7(content, lid) VALUES ('a', 1);",
              NULL));
    CHECK(has("CREATE VIRTUAL TABLE t6 USING fts3(tokenize=simple);\nSELECT tokenize FROM t6;", "unknown-column"));
    CHECK(!has("WITH x(a) AS (SELECT 1, 2) SELECT 10;", "cte-column-count"));
    CHECK(quiet("CREATE TABLE t1 (a, b, c);\nSELECT a, b, a AS name FROM t1 INTERSECT SELECT a, b, c FROM t1 "
                "ORDER BY name;",
                NULL));
    CHECK(quiet("CREATE TABLE t1 (id1, value1);\nCREATE TABLE t2 (value2);\n"
                "SELECT max(value1), (SELECT count(*) FROM t2 WHERE value2 = max(value1)) FROM t1 GROUP BY id1;",
                NULL));
    // A table created further down is still a table (scripts are not executed top to bottom here)...
    CHECK(quiet("SELECT a FROM later;\nCREATE TABLE later (a);", NULL));
    // ... and a CREATE cut short by a syntax error still declares its name.
    CHECK(!has("CREATE TABLE t (a INTEGER,);\nCREATE TABLE u (b);\nSELECT * FROM t;", "unknown-table"));
    // Dot-commands of the sqlite3 shell are not SQL.
    CHECK(quiet(".headers on\n.mode column\nSELECT 1;\n", NULL));
}

static void test_database_context(void) {
    // A database's schema (what the server reads with sqlite3) makes unknown names errors.
    const char *rows[][4] = {
        {"table", "items", "items", "CREATE TABLE items (id INTEGER PRIMARY KEY, label TEXT, price REAL)"},
        {"index", "items_label", "items", "CREATE INDEX items_label ON items(label)"},
        {"index", "sqlite_autoindex_x_1", "x", ""},
        {"view", "cheap", "cheap", "CREATE VIEW cheap AS SELECT id, label FROM items WHERE price < 1"},
    };
    SqlLspContext ctx = {0};
    Str script = {0};
    for (size_t i = 0; i < 4; i++)
        sql_index_append_schema_sql(&script, sv_from_cstr(rows[i][3]));
    ctx.database = schema(str_cstr(&script), "shop.db", true);
    str_free(&script);
    ctx.database_loaded = true;
    CHECK(ctx.database.len == 3);
    CHECK(quiet("-- database: shop.db\nSELECT label, price FROM items;\nSELECT label FROM cheap;\n", &ctx));
    {
        SqlLspDiagnostics ds = sql_diagnostics(request("SELECT colour FROM items;\nSELECT * FROM nowhere;\n", &ctx));
        CHECK(count(ds, "unknown-column") == 1);
        CHECK(count(ds, "unknown-table") == 1);
        for (size_t i = 0; i < ds.len; i++) {
            SqlLspDiagnostic d = ds.items[i];
            CHECK(d.severity == 1);
        }
    }
    // Without the database, the same mistakes are warnings (the document's own DDL might be incomplete).
    {
        SqlLspDiagnostics ds =
            sql_diagnostics(request("CREATE TABLE items (id, label);\nSELECT colour FROM items;\n", NULL));
        CHECK(count(ds, "unknown-column") == 1);
        CHECK(ds.items[0].severity == 2);
    }
    // A header naming an unreadable database: an Information on the header, nothing else.
    {
        SqlLspContext bad = {0};
        bad.database_problem = SV_LIT("database x.db does not exist");
        SqlLspDiagnostics ds = sql_diagnostics(request("-- database: x.db\nSELECT a FROM b;\n", &bad));
        CHECK(ds.len == 1);
        CHECK(sv_eq_cstr(ds.items[0].code, "database-unavailable"));
        CHECK(ds.items[0].severity == 3);
        CHECK(ds.items[0].range.line == 0);
    }
    {
        const SqlDatabaseHeaderView h = header("-- A script\n\n--  database:  ../data/app.db \nSELECT 1;");
        CHECK(h.found);
        CHECK(sv_eq_cstr(h.path, "../data/app.db"));
        CHECK(h.line == 2);
        CHECK(!header("SELECT 1;\n-- database: late.db").found);
    }
    // Workspace files' objects resolve too.
    {
        SqlLspContext ws = {0};
        ws.workspace = schema("CREATE TABLE remote (a, b);", "file:///w/schema.sql", false);
        CHECK(quiet("SELECT a, b FROM remote;", &ws));
        SqlLocations defs = sql_definition((SqlQuery){request("SELECT a FROM remote;", &ws), 0, 15});
        CHECK(defs.len == 1);
        CHECK(sv_eq_cstr(defs.items[0].uri, "file:///w/schema.sql"));
        CHECK(defs.items[0].range.col == 13);
    }
}

static void test_completion(void) {
    const char *doc = SCHEMA "SELECT u. FROM users u;\nSELECT  FROM orders;\nSELECT * FROM ";
    const char *lines = doc;
    {
        SqlCompletions items = sql_completions((SqlQuery){request(lines, NULL), 2, 9});
        CHECK(has_label(items, "name"));
        CHECK(has_label(items, "email"));
        CHECK(!has_label(items, "total"));
        CHECK(!has_label(items, "SELECT"));
    }
    {
        SqlCompletions items = sql_completions((SqlQuery){request(lines, NULL), 3, 7});
        CHECK(has_label(items, "total"));
        CHECK(has_label(items, "user_id"));
        CHECK(has_label(items, "count"));
        CHECK(has_label(items, "FROM"));
    }
    {
        SqlCompletions items = sql_completions((SqlQuery){request(lines, NULL), 4, 14});
        CHECK(has_label(items, "users"));
        CHECK(has_label(items, "orders"));
        CHECK(!has_label(items, "count"));
    }
    {
        SqlCompletions items = sql_completions((SqlQuery){request("sel", NULL), 0, 3});
        CHECK(has_label(items, "SELECT"));
        CHECK(items.items[0].replacement.col == 0);
    }
    {
        SqlCompletions items = sql_completions((SqlQuery){request("PRAGMA fore", NULL), 0, 11});
        CHECK(has_label(items, "foreign_keys"));
        CHECK(!has_label(items, "journal_mode"));
    }
    {
        SqlCompletions items = sql_completions((SqlQuery){request(SCHEMA "INSERT INTO orders (", NULL), 2, 20});
        CHECK(has_label(items, "total"));
    }
    // Nothing inside a comment or string.
    CHECK((!sql_completions((SqlQuery){request("-- sel", NULL), 0, 6}).len));
}

static void test_hover_and_signature(void) {
    const char *lines = SCHEMA "SELECT substr(name, 1) FROM users;";
    {
        SqlHover h = sql_hover((SqlQuery){request(lines, NULL), 2, 8});
        CHECK(h.found);
        CHECK(sv_find(h.text, SV_LIT("substr(X,Y,Z)"), 0) != SV_NPOS);
    }
    {
        SqlHover h = sql_hover((SqlQuery){request(lines, NULL), 2, 15});
        CHECK(h.found);
        CHECK(sv_find(h.text, SV_LIT("users.name"), 0) != SV_NPOS);
        CHECK(sv_find(h.text, SV_LIT("TEXT"), 0) != SV_NPOS);
    }
    {
        SqlHover h = sql_hover((SqlQuery){request(lines, NULL), 2, 30});
        CHECK(h.found);
        CHECK(sv_find(h.text, SV_LIT("CREATE TABLE users"), 0) != SV_NPOS);
    }
    {
        SqlHover h = sql_hover((SqlQuery){request(lines, NULL), 2, 1});
        CHECK(h.found);
        CHECK(sv_find(h.text, SV_LIT("SELECT"), 0) != SV_NPOS);
    }
    {
        SqlHover h = sql_hover((SqlQuery){request("PRAGMA journal_mode;", NULL), 0, 9});
        CHECK(h.found);
        CHECK(sv_find(h.text, SV_LIT("journal_mode"), 0) != SV_NPOS);
    }
    {
        SqlSignatures s = sql_signature((SqlQuery){request("SELECT substr('abc', ", NULL), 0, 21});
        CHECK(s.found);
        CHECK(s.active_param == 1);
        CHECK(!(!s.signatures.len));
        CHECK(s.signatures.items[(size_t)(s.active_signature)].params.len >= 2);
    }
    {
        SqlSignatures s = sql_signature((SqlQuery){request("SELECT round(abs(x), ", NULL), 0, 21});
        CHECK(s.found);
        CHECK(sv_starts_with(s.signatures.items[0].label, SV_LIT("round")));
        CHECK(s.active_param == 1);
    }
    CHECK(!sql_signature((SqlQuery){request("SELECT (1, ", NULL), 0, 11}).found);
}

static void test_keyword_and_type_hover(void) {
    const char *t =
        "CREATE TABLE IF NOT EXISTS t (id INTEGER PRIMARY KEY AUTOINCREMENT, name VARCHAR(40) NOT NULL UNIQUE, "
        "score DOUBLE PRECISION DEFAULT NULL, w BLOB, n DECIMAL(10, 2) CHECK (n > 0), "
        "p INT REFERENCES t (id) ON DELETE CASCADE) STRICT;";
    // Types: the affinity rules, multi-word names and sizes, the rowid alias.
    CHECK(mentions(hover_on(t, "INTEGER", 0), "INTEGER affinity"));
    CHECK(mentions(hover_on(t, "INTEGER", 0), "alias for the rowid"));
    CHECK(mentions(hover_on(t, "VARCHAR", 0), "VARCHAR(40)"));
    CHECK(mentions(hover_on(t, "VARCHAR", 0), "TEXT affinity"));
    CHECK(mentions(hover_on(t, "PRECISION", 0), "DOUBLE PRECISION"));
    CHECK(mentions(hover_on(t, "PRECISION", 0), "REAL affinity"));
    CHECK(mentions(hover_on(t, "BLOB", 0), "BLOB affinity"));
    CHECK(mentions(hover_on(t, "DECIMAL", 0), "NUMERIC affinity"));
    CHECK(mentions(hover_on(t, "INT ", 0), "INTEGER affinity"));
    CHECK(!mentions(hover_on(t, "INT ", 0), "alias for the rowid"));
    CHECK(mentions(hover_on("SELECT CAST(x AS TEXT) FROM t;", "TEXT", 0), "TEXT affinity"));
    // Keywords, alone and in phrases, from either word of the phrase.
    CHECK(mentions(hover_on(t, "IF", 0), "IF NOT EXISTS"));
    CHECK(mentions(hover_on(t, "NOT", 0), "IF NOT EXISTS"));
    CHECK(mentions(hover_on(t, "EXISTS", 0), "IF NOT EXISTS"));
    CHECK(mentions(hover_on(t, "TABLE", 0), "Creates a table"));
    CHECK(mentions(hover_on(t, "PRIMARY", 0), "identify a row"));
    CHECK(mentions(hover_on(t, "KEY", 0), "identify a row"));
    CHECK(mentions(hover_on(t, "AUTOINCREMENT", 0), "sqlite_sequence"));
    const size_t nn = sv_find(sv_from_cstr(t), SV_LIT("NOT NULL"), 0);
    CHECK(mentions(hover_on(t, "NOT", nn), "may never hold NULL"));
    CHECK(mentions(hover_on(t, "NULL", nn), "may never hold NULL"));
    CHECK(mentions(hover_on(t, "UNIQUE", 0), "same value"));
    CHECK(mentions(hover_on(t, "DEFAULT", 0), "INSERT does not give one"));
    CHECK(mentions(hover_on(t, "NULL,", 0), "missing value"));
    CHECK(mentions(hover_on(t, "CHECK", 0), "CHECK constraint"));
    CHECK(mentions(hover_on(t, "REFERENCES", 0), "foreign key"));
    CHECK(mentions(hover_on(t, "CASCADE", 0), "foreign key"));
    CHECK(mentions(hover_on(t, "STRICT", 0), "enforce its column types"));
    const char *wr = "CREATE TABLE k (a TEXT PRIMARY KEY) WITHOUT ROWID;";
    CHECK(mentions(hover_on(wr, "WITHOUT", 0), "B-tree keyed"));
    CHECK(mentions(hover_on(wr, "ROWID", 0), "B-tree keyed"));
    CHECK(mentions(hover_on("SELECT CURRENT_TIMESTAMP;", "CURRENT_TIMESTAMP", 0), "current UTC time"));
    const char *g = "CREATE TABLE b (c INT, p REAL GENERATED ALWAYS AS (c / 100.0) VIRTUAL);";
    CHECK(mentions(hover_on(g, "VIRTUAL", 0), "generated column"));
    CHECK(mentions(hover_on("CREATE VIRTUAL TABLE f USING fts5(x);", "VIRTUAL", 0), "implemented by a module"));
    CHECK(mentions(hover_on("INSERT INTO t VALUES (1) ON CONFLICT (a) DO UPDATE SET a = 2;", "SET", 0), "upsert"));
    CHECK(mentions(hover_on("UPDATE t SET a = 1;", "SET", 0), "Changes the columns"));
    const char *q = "SELECT a FROM t WHERE a IS NOT NULL AND b NOT IN (1) OR c LIKE 'x%' "
                    "AND d BETWEEN 1 AND 2 AND NOT e;";
    CHECK(mentions(hover_on(q, "IS", 0), "Tests whether a value is NULL"));
    CHECK(mentions(hover_on(q, "NOT", 0), "Tests whether a value is NULL"));
    CHECK(mentions(hover_on(q, "NOT", sv_find(sv_from_cstr(q), SV_LIT("b NOT"), 0)), "equals one of"));
    CHECK(mentions(hover_on(q, "IN ", 0), "equals one of"));
    CHECK(mentions(hover_on(q, "AND", 0), "Logical operators"));
    CHECK(mentions(hover_on(q, "OR", 0), "Logical operators"));
    CHECK(mentions(hover_on(q, "LIKE", 0), "Pattern matching"));
    CHECK(mentions(hover_on(q, "BETWEEN", 0), "both ends"));
    CHECK(mentions(hover_on(q, "NOT e", 0), "Logical negation"));
    CHECK(mentions(hover_on(q, "FROM", 0), "reads rows from"));
    CHECK(mentions(hover_on("SELECT * FROM a LEFT JOIN b USING (id);", "LEFT", 0), "Combines the rows"));
    CHECK(mentions(hover_on("SELECT * FROM a WHERE NOT EXISTS (SELECT 1);", "EXISTS", 0), "at least one row"));
    // END closes a CASE here, and BEGIN/END a trigger body, not a transaction.
    CHECK(mentions(hover_on("SELECT CASE WHEN a THEN 1 END FROM t;", "END", 0), "conditional expression"));
    CHECK(mentions(hover_on("CREATE TRIGGER g AFTER INSERT ON t BEGIN SELECT 1; END;", "END", 0), "Creates a trigger"));
    CHECK(mentions(hover_on("END;", "END", 0), "Ends the current transaction"));
    CHECK(mentions(hover_on("INSERT OR REPLACE INTO t VALUES (1);", "REPLACE", 0), "conflict resolution"));
    // The doc table is binary-searched, so it has to stay sorted.
    size_t n = 0;
    const SqlLspKeywordDoc *docs = SqlLspKeywordDocTable(&n);
    for (size_t i = 1; i < n; i++)
        CHECK(strcmp(docs[i - 1].name, docs[i].name) < 0);
}

static void test_navigation(void) {
    const char *doc =
        SCHEMA "SELECT u.name, o.total FROM users u JOIN orders o ON o.user_id = u.id WHERE u.name = 'x';\n"
               "WITH big AS (SELECT * FROM orders) SELECT big.total FROM big;";
    const char *lines = doc;
    // Definition of a column, a table, an alias, a CTE.
    {
        SqlLocations d = sql_definition((SqlQuery){request(lines, NULL), 2, 9}); // u.name -> users.name
        CHECK(d.len == 1);
        CHECK(d.items[0].range.line == 0);
        CHECK(d.items[0].range.col == 44);
    }
    {
        SqlLocations d = sql_definition((SqlQuery){request(lines, NULL), 2, 30}); // users
        CHECK(d.len == 1);
        CHECK(d.items[0].range.line == 0);
        CHECK(d.items[0].range.col == 13);
    }
    {
        SqlLocations d = sql_definition((SqlQuery){request(lines, NULL), 2, 7}); // u -> the alias
        CHECK(d.len == 1);
        CHECK(d.items[0].range.line == 2);
        CHECK(d.items[0].range.col == 34);
    }
    {
        SqlLocations d = sql_definition((SqlQuery){request(lines, NULL), 3, 57}); // big -> the CTE
        CHECK(d.len == 1);
        CHECK(d.items[0].range.line == 3);
        CHECK(d.items[0].range.col == 5);
    }
    // References: the alias u, everywhere in its statement.
    {
        SqlReferences refs = sql_references((SqlQuery){request(lines, NULL), 2, 34});
        CHECK(refs.len == 4);
    }
    // Rename a column: its declaration and every use, nothing else.
    {
        Str err = {0};
        SqlEdits edits = sql_rename((SqlQuery){request(lines, NULL), 2, 9}, SV_LIT("full_name"), &err);
        CHECK((!err.len));
        CHECK(edits.len == 3); // the declaration, u.name, u.name in WHERE
        for (size_t i = 0; i < edits.len; i++) {
            SqlEdit e = edits.items[i];
            CHECK(sv_eq_cstr(e.new_text, "full_name"));
        }
    }
    // Rename to a keyword quotes it.
    {
        Str err = {0};
        SqlEdits edits = sql_rename((SqlQuery){request(lines, NULL), 2, 7}, SV_LIT("order"), &err);
        CHECK((!err.len));
        CHECK(!(!edits.len));
        CHECK(sv_eq_cstr(edits.items[0].new_text, "\"order\""));
    }
    // A table declared elsewhere cannot be renamed from here.
    {
        SqlLspContext ws = {0};
        ws.workspace = schema("CREATE TABLE remote (a);", "file:///w/s.sql", false);
        Str err = {0};
        CHECK(!sql_prepare_rename((SqlQuery){request("SELECT a FROM remote;", &ws), 0, 15}).found);
        CHECK((!sql_rename((SqlQuery){request("SELECT a FROM remote;", &ws), 0, 15}, SV_LIT("x"), &err).len));
        CHECK(!(!err.len));
        str_free(&err);
    }
    CHECK(sql_prepare_rename((SqlQuery){request(lines, NULL), 2, 30}).found);
}

static void test_symbols_and_folds(void) {
    const char *lines = SCHEMA "-- one\n-- two\nCREATE VIEW v AS\n  SELECT id\n  FROM users;\n"
                               "CREATE INDEX i ON users (name);\nSELECT 1;\n";
    SqlSymbols syms = sql_symbols(request(lines, NULL));
    int tables = 0, columns = 0;
    bool view = false, index = false;
    for (size_t i = 0; i < syms.len; i++) {
        SqlServerSymbol s = syms.items[i];
        if (s.kind == 23) tables++;
        if (s.kind == 8) columns++;
        if (sv_eq_cstr(s.name, "v")) view = true;
        if (sv_eq_cstr(s.name, "i")) index = true;
    }
    CHECK(tables == 2);
    CHECK(columns == 6);
    CHECK(view);
    CHECK(index);
    SqlFoldRanges folds = sql_folds(request(lines, NULL));
    bool comment = false, stmt = false;
    for (size_t i = 0; i < folds.len; i++) {
        SqlFoldRange f = folds.items[i];
        if (f.comment && f.start_line == 2 && f.end_line == 3) comment = true;
        if (!f.comment && f.start_line == 4 && f.end_line == 6) stmt = true;
    }
    CHECK(comment);
    CHECK(stmt);
    array_free(&folds);
}

static void test_describe(void) {
    {
        StrView d = describe("substr", (SqlLspObjects){0});
        CHECK(sv_starts_with(d, SV_LIT("substr(X,Y,Z)")));
        CHECK(sv_find(d, SV_LIT("\n\n"), 0) != SV_NPOS);
        size_t s = 0;
        while (s < d.len) {
            size_t e = sv_find_char(d, '\n', s);
            if (e == SV_NPOS) e = d.len;
            CHECK(e - s <= 78);
            s = e + 1;
        }
    }
    CHECK(!(!describe("journal_mode", (SqlLspObjects){0}).len));
    CHECK(sv_eq(describe("PRAGMA journal_mode", (SqlLspObjects){0}), describe("journal_mode", (SqlLspObjects){0})));
    CHECK(sv_find(describe("SELECT", (SqlLspObjects){0}), SV_LIT("[WITH"), 0) != SV_NPOS);
    CHECK(sv_starts_with(describe("create table", (SqlLspObjects){0}), SV_LIT("CREATE")));
    CHECK((!describe("no_such_thing_at_all", (SqlLspObjects){0}).len));
    {
        SqlLspObjects objs = schema("CREATE TABLE items (id INTEGER PRIMARY KEY, label TEXT);", "shop.db", true);
        CHECK(sv_starts_with(describe("items", objs), SV_LIT("table items")));
        CHECK(sv_find(describe("items.label", objs), SV_LIT("TEXT"), 0) != SV_NPOS);
        CHECK(sv_find(describe("label", objs), SV_LIT("items.label"), 0) != SV_NPOS);
    }
    CHECK(sv_eq_cstr(wrap("aaa bbb ccc", 7), "aaa bbb\nccc"));
}

static void test_format_adapter(void) {
    Str err = {0};
    SqlEdits edits = sql_format_edits(request("select a from t;", NULL), 4, false, &err);
    CHECK((!err.len));
    CHECK(edits.len == 1);
    CHECK(sv_eq_cstr(edits.items[0].new_text, "SELECT a\nFROM t;"));
    CHECK((!sql_format_edits(request("SELECT a\nFROM t;", NULL), 4, false, &err).len));
    CHECK((!sql_format_edits(request("select from;", NULL), 4, false, &err).len));
    CHECK(mentions(str_view(&err), "syntax error"));
    str_free(&err);
}

static void test_lint_format(void) {
    SqlLspDiagnostic d = {0};
    d.range.line = 2;
    d.range.col = 4;
    d.severity = 2;
    d.code = SV_LIT("unknown-table");
    d.message = SV_LIT("no such table: t");
    CHECK(sv_eq_cstr(diagnostic("a.sql", d), "a.sql:3:5: warning: no such table: t [unknown-table]"));
    CHECK(sql_index_diagnostic_fails(d.severity));
    d.severity = 3;
    CHECK(!sql_index_diagnostic_fails(d.severity));
}

int main(void) {
    test_parser();
    reset();
    test_diagnostics();
    reset();
    test_database_context();
    reset();
    test_completion();
    reset();
    test_hover_and_signature();
    reset();
    test_keyword_and_type_hover();
    reset();
    test_navigation();
    reset();
    test_symbols_and_folds();
    reset();
    test_describe();
    reset();
    test_format_adapter();
    reset();
    test_lint_format();
    reset();
    printf("sql lsp tests passed (%d checks)\n", checks);
    return 0;
}
