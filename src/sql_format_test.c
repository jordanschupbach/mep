// Coverage for sql_format.h/.c: mep's own SQL formatter. Each case is an
// input and the exact layout expected; every case is also checked to be
// idempotent (formatting the output again changes nothing).
//
// `mep-sql-format-test --format [--width N] [--tabs|--spaces N] [--keep-case] FILE...`
// prints each file formatted (or the refusal on stderr, exit 1), for running
// the formatter over a corpus.
#include <stdlib.h>
#include <string.h>
#include "sql_format.h"
#include "base/fs.h"
int checks = 0;

static void Check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

static void same_options(const char *name, const char *input, const char *want, SqlFormatOptions opts) {
    SqlFormatResult r = sql_format(sv_from_cstr(input), opts);
    if (!r.ok) fprintf(stderr, "%s: %s, line %d\n", name, str_cstr(&r.error), r.error_line);
    if (!r.ok || !sv_eq_cstr(str_view(&r.text), want)) {
        fprintf(stderr, "[%s] got:\n%s\n--- want:\n%s\n", name, str_cstr(&r.text), want);
        abort();
    }
    SqlFormatResult again = sql_format(str_view(&r.text), opts);
    CHECK(again.ok);
    if (!sv_eq(str_view(&again.text), str_view(&r.text))) {
        fprintf(stderr, "[%s] not idempotent\n", name);
        abort();
    }
    sql_format_result_free(&again);
    sql_format_result_free(&r);
}
static void same(const char *name, const char *input, const char *want) {
    same_options(name, input, want, (SqlFormatOptions)SQL_FORMAT_DEFAULTS);
}
static int format_files(int argc, char **argv) {
    SqlFormatOptions o = SQL_FORMAT_DEFAULTS;
    int status = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            o.width = atoi(argv[++i]);
            continue;
        }
        if (strcmp(argv[i], "--tabs") == 0) {
            o.use_tabs = true;
            continue;
        }
        if (strcmp(argv[i], "--spaces") == 0 && i + 1 < argc) {
            o.indent_width = atoi(argv[++i]);
            continue;
        }
        if (strcmp(argv[i], "--keep-case") == 0) {
            o.upper_keywords = false;
            continue;
        }
        Str input = {0};
        if (!fs_read_file(argv[i], &input)) {
            fprintf(stderr, "%s: cannot read file\n", argv[i]);
            status = 1;
            continue;
        }
        SqlFormatResult r = sql_format(str_view(&input), o);
        str_free(&input);
        if (!r.ok) {
            fprintf(stderr, "%s:%d: %s\n", argv[i], r.error_line + 1, str_cstr(&r.error));
            status = 1;
        } else
            fwrite(str_cstr(&r.text), 1, r.text.len, stdout);
        sql_format_result_free(&r);
    }
    return status;
}
int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);

    same("short select", "select a,b from t where x=1;\n", "SELECT a, b\nFROM t\nWHERE x = 1;\n");
    same("trailing comment on the last column", "create table t (\n    a int,\n    b text  -- a note\n);\n",
         "CREATE TABLE t (\n    a int,\n    b text -- a note\n);\n");
    same("blank line after a heading comment",
         "-- Schema\n\ncreate table t (a);\n\n-- Data\n\ninsert into t values (1);\n",
         "-- Schema\n\nCREATE TABLE t (\n    a\n);\n\n-- Data\n\nINSERT INTO t\nVALUES (1);\n");
    same("comment directly above a statement", "-- the rows\nselect a from t;\n", "-- the rows\nSELECT a\nFROM t;\n");
    same(
        "trailing comment on the last select item",
        "select customer_id, first_name, last_name, email_address, phone_number, created_at -- when\nfrom customers;\n",
        "SELECT\n    customer_id,\n    first_name,\n    last_name,\n    email_address,\n    phone_number,\n"
        "    created_at -- when\nFROM customers;\n");
    same_options("keywords keep case when asked", "select a from t;\n", "select a\nfrom t;\n",
                 (SqlFormatOptions){4, false, 80, false});
    same("long select list",
         "select customer_id, first_name, last_name, email_address, phone_number, created_at from customers;\n",
         "SELECT\n    customer_id,\n    first_name,\n    last_name,\n    email_address,\n    phone_number,\n"
         "    created_at\nFROM customers;\n");
    same("joins", "select o.id, c.name from orders o join customers c on c.id = o.customer_id left join x on x.a=o.a;",
         "SELECT o.id, c.name\nFROM orders o\nJOIN customers c ON c.id = o.customer_id\nLEFT JOIN x ON x.a = o.a;");
    same("long where",
         "select * from t where alpha_value = 1 and beta_value = 2 and gamma_value between 3 and 4 or delta_value is "
         "null;",
         "SELECT *\nFROM t\nWHERE alpha_value = 1\n    AND beta_value = 2\n    AND gamma_value BETWEEN 3 AND 4\n"
         "    OR delta_value IS NULL;");
    same("group order limit",
         "select a, count(*) from t group by a having count(*) > 1 order by 2 desc limit 10 offset 5;",
         "SELECT a, count(*)\nFROM t\nGROUP BY a\nHAVING count(*) > 1\nORDER BY 2 DESC\nLIMIT 10 OFFSET 5;");
    same("subquery",
         "select name from users where id in (select user_id from orders where total > 100 and status = 'paid' and "
         "created_at > date('now', '-30 days'));",
         "SELECT name\nFROM users\nWHERE id IN (\n    SELECT user_id\n    FROM orders\n    WHERE total > 100\n"
         "        AND status = 'paid'\n        AND created_at > date('now', '-30 days')\n);");
    same("cte",
         "with recent as (select * from orders where created_at > '2024-01-01'), big as (select * from recent where "
         "total > 10) select count(*) from big;",
         "WITH recent AS (\n    SELECT *\n    FROM orders\n    WHERE created_at > '2024-01-01'\n),\nbig AS (\n"
         "    SELECT *\n    FROM recent\n    WHERE total > 10\n)\nSELECT count(*)\nFROM big;");
    // Type names are identifiers to SQLite: they keep the case they were written in.
    same("create table aligned",
         "create table users (id integer primary key, name text not null, email_address text unique, created_at text "
         "default (datetime('now')), foreign key (id) references other(id));",
         "CREATE TABLE users (\n    id            integer PRIMARY KEY,\n    name          text NOT NULL,\n"
         "    email_address text UNIQUE,\n    created_at    text DEFAULT (datetime('now')),\n"
         "    FOREIGN KEY (id) REFERENCES other (id)\n);");
    same("insert values", "insert into t (a, b) values (1, 'x'), (2, 'y');",
         "INSERT INTO t (a, b)\nVALUES (1, 'x'), (2, 'y');");
    same("update", "update t set a = 1, b = b + 1 where id = 3;", "UPDATE t\nSET a = 1, b = b + 1\nWHERE id = 3;");
    same("delete", "delete from t where id = 3;", "DELETE FROM t\nWHERE id = 3;");
    same("comments kept", "-- header\nselect a, -- the a\n  b from t; -- trailing\n\n\n\nselect 1;\n",
         "-- header\nSELECT\n    a, -- the a\n    b\nFROM t; -- trailing\n\nSELECT 1;\n");
    same("trigger body",
         "create trigger trg after insert on t begin update u set n = n + 1 where id = new.id; delete from v; end;",
         "CREATE TRIGGER trg AFTER INSERT ON t BEGIN\n    UPDATE u\n    SET n = n + 1\n    WHERE id = new.id;\n"
         "    DELETE FROM v;\nEND;");
    same("dot commands pass through", ".headers on\n.mode column\nselect 1;\n",
         ".headers on\n.mode column\nSELECT 1;\n");
    same("database header untouched", "--   database:  ./x.db\nselect 1;\n", "--   database:  ./x.db\nSELECT 1;\n");
    same("names that are keywords keep their case", "select key, replace(a, 'x', 'y') from t;\n",
         "SELECT key, replace(a, 'x', 'y')\nFROM t;\n");
    same("unary minus", "select -1, - -2, a - 1 from t;", "SELECT -1, - -2, a - 1\nFROM t;");
    same("view", "create view v as select a from t;", "CREATE VIEW v AS\nSELECT a\nFROM t;");
    same("pragma", "pragma foreign_keys=on;", "PRAGMA foreign_keys = ON;");
    same("upsert", "insert into t(a,b) values(1,2) on conflict(a) do update set b=excluded.b;",
         "INSERT INTO t (a, b)\nVALUES (1, 2)\nON CONFLICT (a) DO UPDATE\nSET b = excluded.b;");
    same("compound", "select a from t union all select b from u order by 1;",
         "SELECT a\nFROM t\nUNION ALL\nSELECT b\nFROM u\nORDER BY 1;");
    same_options("tabs",
                 "select aaaaaaaaaaaaaaaaaaaa, bbbbbbbbbbbbbbbbbbbbbb, cccccccccccccccccccccccc, dddddddddd from t;",
                 "SELECT\n\taaaaaaaaaaaaaaaaaaaa,\n\tbbbbbbbbbbbbbbbbbbbbbb,\n\tcccccccccccccccccccccccc,"
                 "\n\tdddddddddd\nFROM t;",
                 (SqlFormatOptions){4, true, 80, true});

    // Refusals: a syntax error, with SQLite's message and its line.
    {
        SqlFormatResult r =
            sql_format(SV_LIT("select 1;\nselect from where;\n"), (SqlFormatOptions)SQL_FORMAT_DEFAULTS);
        CHECK(!r.ok);
        CHECK(sv_find(str_view(&r.error), SV_LIT("syntax error"), 0) != SV_NPOS);
        CHECK(r.error_line == 1);
        SqlFormatResult inc = sql_format(SV_LIT("select (1\n"), (SqlFormatOptions)SQL_FORMAT_DEFAULTS);
        CHECK(!inc.ok);
        sql_format_result_free(&r);
        CHECK(sv_eq_cstr(str_view(&inc.error), "incomplete input"));
        sql_format_result_free(&inc);
    }
    printf("mep-sql-format-test: %d checks passed\n", checks);
    return 0;
}
