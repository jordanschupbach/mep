// SQLite's grammar (src/parse.y) as a recursive-descent parser: see
// sql_parse.h. Each function names the parse.y nonterminal it reads.
//
// The one rule that makes a hand-written reading of a Lemon grammar agree
// with Lemon on the error token is %fallback: a keyword in parse.y's
// fallback list is read as ID exactly where the parser state could shift
// an ID and has no action for the keyword itself. So every decision below
// tests the keywords that are explicit at that point *first*, and only
// then accepts a fallback keyword as a name (AtNm, AtIds, ...). That is
// why `a INTEGER GENERATED ALWAYS AS (1)` reads GENERATED ALWAYS as more
// type words (SQLite's own sqlite3AddColumn strips them back off), and
// why `SELECT raise FROM t` is an error near "FROM" while `SELECT key
// FROM t` is fine.
#include "sql_parse.h"
#include "sql_parse_core.h"
#include "base/arena_array.h"

typedef struct {
    SqlParse *tree;
    SqlParseCursor cursor;
    SqlSyntaxError error;
    SqlStmt partial;
    int chunk;
    bool failed;
} Parser;

StrView sql_token_text(const SqlParse *p, int tok) {
    if (tok < 0 || (size_t)tok >= p->tokens.len) return SV_LIT("");
    SqlLexToken t = p->tokens.items[tok];
    return sv_sub(p->text, (size_t)t.start, (size_t)t.len);
}

static StrView token_text(void *context, int tok) {
    return sql_token_text(context, tok);
}

static StrView take(Parser *p, Str *s) {
    StrView result = s->len ? sv_make(arena_strndup(&p->tree->arena, s->ptr, s->len), s->len) : SV_LIT("");
    str_free(s);
    return result;
}

static SqlTokenKind cur(Parser *p) {
    return sql_cursor_peek(&p->cursor, 0).type;
}

static int tok(Parser *p) {
    return sql_cursor_peek(&p->cursor, 0).index;
}

static int last_tok(Parser *p) {
    return sql_cursor_last(&p->cursor);
}

static int advance(Parser *p) {
    return sql_cursor_advance(&p->cursor);
}

static void fail(Parser *p) {
    if (p->failed) return;
    p->failed = true;
    const SqlParseTokenRef token = sql_cursor_peek(&p->cursor, 0);
    Str msg = {0};
    sql_parse_syntax_message(&msg, token.type, sql_token_text(p->tree, token.index));
    p->error = (SqlSyntaxError){token.index, token.type == SQL_TOK_EOF ? -1 : p->tree->tokens.items[token.index].start,
                                true, p->chunk, take(p, &msg)};
}

static void fail_action(Parser *p, int index, Str *message) {
    if (p->failed) {
        str_free(message);
        return;
    }
    p->failed = true;
    bool syntax = sql_parse_action_is_syntax(str_view(message));
    p->error = (SqlSyntaxError){index, syntax || index < 0 ? -1 : p->tree->tokens.items[index].start, syntax, p->chunk,
                                take(p, message)};
}

static SqlName name_at(Parser *p, int index) {
    Str text = {0};
    sql_dequote(&text, sql_token_text(p->tree, index));
    return (SqlName){index, take(p, &text)};
}

static SqlName parse_name(Parser *p, bool ids) {
    int index;
    if (!sql_parse_name(&p->cursor, ids, &index)) {
        fail(p);
        return (SqlName){.tok = -1};
    }
    return name_at(p, index);
}

static inline SqlWindowSpec window_spec_init(void) {
    return (SqlWindowSpec){.first = -1, .last = -1, .base = {.tok = -1}};
}

static SqlWindowSpec *window_spec_new(Parser *p) {
    SqlWindowSpec *node = arena_alloc(&p->tree->arena, sizeof(*node));
    *node = window_spec_init();
    return node;
}

static inline SqlWindowDef window_def_init(void) {
    return (SqlWindowDef){.name = {.tok = -1}, .spec = {.first = -1, .last = -1, .base = {.tok = -1}}};
}

static inline SqlExpr expr_init(void) {
    return (SqlExpr){.first = -1,
                     .last = -1,
                     .op = -1,
                     .db = {.tok = -1},
                     .table = {.tok = -1},
                     .column = {.tok = -1},
                     .func = {.tok = -1},
                     .in_db = {.tok = -1},
                     .in_table = {.tok = -1},
                     .over_name = {.tok = -1},
                     .collation = {.tok = -1}};
}

static SqlExpr *expr_new(Parser *p) {
    SqlExpr *node = arena_alloc(&p->tree->arena, sizeof(*node));
    *node = expr_init();
    return node;
}

static inline SqlCte cte_init(void) {
    return (SqlCte){.first = -1, .last = -1, .name = {.tok = -1}};
}

static inline SqlWith with_init(void) {
    return (SqlWith){.first = -1, .last = -1};
}

static SqlWith *with_new(Parser *p) {
    SqlWith *node = arena_alloc(&p->tree->arena, sizeof(*node));
    *node = with_init();
    return node;
}

static inline SqlResultCol result_col_init(void) {
    return (SqlResultCol){.first = -1, .last = -1, .alias = {.tok = -1}, .star_table = {.tok = -1}};
}

static inline SqlFromItem from_item_init(void) {
    return (SqlFromItem){.first = -1,
                         .last = -1,
                         .join_first = -1,
                         .join_last = -1,
                         .db = {.tok = -1},
                         .name = {.tok = -1},
                         .alias = {.tok = -1},
                         .indexed = {.tok = -1}};
}

static inline SqlCore core_init(void) {
    return (SqlCore){.first = -1, .last = -1, .compound_op = -1};
}

static inline SqlSelect select_init(void) {
    return (SqlSelect){.first = -1, .last = -1};
}

static SqlSelect *select_new(Parser *p) {
    SqlSelect *node = arena_alloc(&p->tree->arena, sizeof(*node));
    *node = select_init();
    return node;
}

static inline SqlColumnDef column_def_init(void) {
    return (SqlColumnDef){.first = -1,
                          .last = -1,
                          .type_first = -1,
                          .type_last = -1,
                          .name = {.tok = -1},
                          .ref_table = {.tok = -1},
                          .collation = {.tok = -1}};
}

static SqlColumnDef *column_def_new(Parser *p) {
    SqlColumnDef *node = arena_alloc(&p->tree->arena, sizeof(*node));
    *node = column_def_init();
    return node;
}

static inline SqlTableConstraint table_constraint_init(void) {
    return (SqlTableConstraint){
        .kind = SQL_TABLE_KIND_CHECK, .first = -1, .last = -1, .name = {.tok = -1}, .ref_table = {.tok = -1}};
}

static inline SqlSetItem set_item_init(void) {
    return (SqlSetItem){0};
}

static inline SqlUpsert upsert_init(void) {
    return (SqlUpsert){.first = -1, .last = -1};
}

static inline SqlStmt stmt_init(void) {
    return (SqlStmt){.first = -1,
                     .last = -1,
                     .insert_or = -1,
                     .trigger_time = -1,
                     .trigger_event = -1,
                     .begin_tok = -1,
                     .value_first = -1,
                     .value_last = -1,
                     .db = {.tok = -1},
                     .name = {.tok = -1},
                     .alias = {.tok = -1},
                     .on_db = {.tok = -1},
                     .on_table = {.tok = -1},
                     .module = {.tok = -1},
                     .column = {.tok = -1},
                     .new_name = {.tok = -1}};
}

static void parse_ecmd(Parser *p, SqlStmt *st);
static void parse_cmd(Parser *p, SqlStmt *st);
static void parse_database_command(Parser *p, SqlStmt *st);
static void parse_transaction(Parser *p, SqlStmt *st);
static void parse_drop(Parser *p, SqlStmt *st);
static void parse_create(Parser *p, SqlStmt *st);
static void create_virtual_table(Parser *p, SqlStmt *st);
static void create_body(Parser *p, SqlStmt *st, SqlTokenKind kind);
static void table_options(Parser *p, SqlStmt *st);
static void column_name(Parser *p, SqlColumnDef *col);
static void type_token(Parser *p, StrView *type, int *first, int *last, bool column);
static void carg_list(Parser *p, SqlColumnDef *col);
static void cons_list(Parser *p, SqlStmt *st);
static void name_list(Parser *p, SqlNames *out, bool decorated);
static void eid_list(Parser *p, SqlNames *out);
static void id_list(Parser *p, SqlNames *out);
static void create_trigger(Parser *p, SqlStmt *st);
static void parse_alter(Parser *p, SqlStmt *st);
static void xfull_name(Parser *p, SqlStmt *st);
static void parse_dml(Parser *p, SqlStmt *st, bool in_trigger);
static void parse_insert(Parser *p, SqlStmt *st, bool in_trigger);
static void parse_update_delete(Parser *p, SqlStmt *st, bool update, bool in_trigger);
static void set_list(Parser *p, SqlSetItemList *out);
static void upsert(Parser *p, SqlStmt *st);
static SqlWith *parse_with(Parser *p);
static SqlSelect *parse_select(Parser *p);
static SqlSelect *parse_select_no_with(Parser *p);
static void one_select(Parser *p, SqlCore *core);
static void select_clause(Parser *p, SqlCore *core, SqlSelectClause clause);
static void window_list(Parser *p, SqlWindowDefList *out);
static void sel_col_list(Parser *p, SqlResultColList *out);
static void sel_tab_list(Parser *p, SqlFromItemList *out);
static void sel_tab_item(Parser *p, SqlFromItem *item);
static void expression_list(Parser *p, bool sort, SqlExprList *exprs, SqlOrderTermList *terms);
static void sort_list(Parser *p, SqlOrderTermList *out);
static void nexpr_list(Parser *p, SqlExprList *out);
static void window(Parser *p, SqlWindowSpec *w);
static void check_qnumber(Parser *p, int tok);
static SqlExpr *term(Parser *p);
static SqlExpr *make(Parser *p, SqlExprKind kind, int first);
static SqlExpr *binary(Parser *p, SqlExpr *lhs, int op, SqlExpr *rhs);
static SqlExpr *parse_expr(Parser *p, int min_prec, bool no_top_and);
static SqlExpr *parse_eq_level(Parser *p, SqlExpr *lhs);
static SqlExpr *parse_prefix(Parser *p);
static SqlExpr *structured_prefix(Parser *p, int first);
static SqlExpr *column_ref(Parser *p);
static SqlExpr *function_call(Parser *p);
static void parse_ecmd(Parser *p, SqlStmt *st) {
    st->first = tok(p);
    if (!sql_parse_explain(&p->cursor, &st->explain)) {
        fail(p);
        return;
    }
    parse_cmd(p, st);
    if (p->failed) return;
    if (!sql_parse_statement_end(&p->cursor, &st->last)) {
        fail(p);
        return;
    }
}

static void parse_cmd(Parser *p, SqlStmt *st) {
    switch (sql_parse_command(&p->cursor)) {
        case SQL_COMMAND_TRANSACTION: parse_transaction(p, st); return;
        case SQL_COMMAND_CREATE: parse_create(p, st); return;
        case SQL_COMMAND_DROP: parse_drop(p, st); return;
        case SQL_COMMAND_QUERY:
            st->kind = SQL_STMT_SELECT;
            st->select = parse_select(p);
            return;
        case SQL_COMMAND_WITH: {
            SqlWith *with = parse_with(p);
            if (p->failed) return;
            if (sql_parse_query_core_ahead(&p->cursor)) {
                st->kind = SQL_STMT_SELECT;
                st->select = parse_select_no_with(p);
                if (p->failed) return;
                st->select->with = with;
                st->select->first = st->select->with->first;
                return;
            }
            st->with = with;
            parse_dml(p, st, false);
            return;
        }
        case SQL_COMMAND_DML: parse_dml(p, st, false); return;
        case SQL_COMMAND_DATABASE: parse_database_command(p, st); return;
        case SQL_COMMAND_PRAGMA: {
            st->kind = SQL_STMT_PRAGMA;
            int db, name;
            const bool ok = sql_parse_pragma(&p->cursor, &db, &name, &st->value_first, &st->value_last);
            if (db >= 0) st->db = name_at(p, db);
            if (name >= 0) st->name = name_at(p, name);
            if (!ok) {
                fail(p);
                return;
            }
            return;
        }
        case SQL_COMMAND_ALTER: parse_alter(p, st); return;
        default: fail(p); return;
    }
}

typedef struct {
    Parser *parser;
    SqlStmt *statement;
} DatabaseAdapter;
static bool database_expression(void *context) {
    DatabaseAdapter *state = context;
    Parser *p = state->parser;
    {
        SqlExpr *expr = parse_expr(p, kOr, false);
        if (!p->failed) arena_push(&p->tree->arena, &state->statement->exprs, expr);
    }
    return !p->failed;
}

static void parse_database_command(Parser *p, SqlStmt *st) {
    switch (cur(p)) {
        case SQL_TOK_VACUUM: st->kind = SQL_STMT_VACUUM; break;
        case SQL_TOK_REINDEX: st->kind = SQL_STMT_REINDEX; break;
        case SQL_TOK_ANALYZE: st->kind = SQL_STMT_ANALYZE; break;
        case SQL_TOK_ATTACH: st->kind = SQL_STMT_ATTACH; break;
        case SQL_TOK_DETACH: st->kind = SQL_STMT_DETACH; break;
        default: {
            fail(p);
            return;
        }
    }
    DatabaseAdapter adapter = {.parser = p, .statement = st};
    int db, name;
    const bool ok = sql_parse_database_command(&p->cursor, &db, &name, &adapter, database_expression);
    if (db >= 0) st->db = name_at(p, db);
    if (name >= 0) st->name = name_at(p, name);
    if (!ok) {
        fail(p);
        return;
    }
}

static void parse_transaction(Parser *p, SqlStmt *st) {
    switch (cur(p)) {
        case SQL_TOK_BEGIN: st->kind = SQL_STMT_BEGIN; break;
        case SQL_TOK_COMMIT:
        case SQL_TOK_END: st->kind = SQL_STMT_COMMIT; break;
        case SQL_TOK_ROLLBACK: st->kind = SQL_STMT_ROLLBACK; break;
        case SQL_TOK_SAVEPOINT: st->kind = SQL_STMT_SAVEPOINT; break;
        case SQL_TOK_RELEASE: st->kind = SQL_STMT_RELEASE; break;
        default: {
            fail(p);
            return;
        }
    }
    int name;
    if (!sql_parse_transaction_statement(&p->cursor, &name)) {
        fail(p);
        return;
    }
    if (name >= 0) st->name = name_at(p, name);
}

static void parse_drop(Parser *p, SqlStmt *st) {
    SqlTokenKind kind;
    int db, name;
    const bool ok = sql_parse_drop_header(&p->cursor, &kind, &db, &name, &st->if_exists);
    switch (kind) {
        case SQL_TOK_TABLE: st->kind = SQL_STMT_DROP_TABLE; break;
        case SQL_TOK_VIEW: st->kind = SQL_STMT_DROP_VIEW; break;
        case SQL_TOK_INDEX: st->kind = SQL_STMT_DROP_INDEX; break;
        case SQL_TOK_TRIGGER: st->kind = SQL_STMT_DROP_TRIGGER; break;
        default: break;
    }
    if (db >= 0) st->db = name_at(p, db);
    if (!ok) {
        fail(p);
        return;
    }
    st->name = name_at(p, name);
}

static void parse_create(Parser *p, SqlStmt *st) {
    SqlCreateHeader header;
    const bool ok = sql_parse_create_header(&p->cursor, &header);
    st->temp = header.temp;
    st->unique = header.unique;
    st->if_not_exists = header.if_not_exists;
    if (header.db >= 0) st->db = name_at(p, header.db);
    if (header.name >= 0) st->name = name_at(p, header.name);
    switch (header.kind) {
        case SQL_TOK_TABLE:
            st->kind = header.virtual_table ? SQL_STMT_CREATE_VIRTUAL_TABLE : SQL_STMT_CREATE_TABLE;
            break;
        case SQL_TOK_VIEW: st->kind = SQL_STMT_CREATE_VIEW; break;
        case SQL_TOK_INDEX: st->kind = SQL_STMT_CREATE_INDEX; break;
        case SQL_TOK_TRIGGER: st->kind = SQL_STMT_CREATE_TRIGGER; break;
        default: break;
    }
    if (!ok) {
        fail(p);
        return;
    }
    switch (st->kind) {
        case SQL_STMT_CREATE_TABLE:
        case SQL_STMT_CREATE_VIEW:
        case SQL_STMT_CREATE_INDEX: create_body(p, st, header.kind); return;
        case SQL_STMT_CREATE_TRIGGER:
            create_trigger(p, st);
            return;
            if (p->failed) return;
        case SQL_STMT_CREATE_VIRTUAL_TABLE:
            create_virtual_table(p, st);
            return;
            if (p->failed) return;
        default: {
            fail(p);
            return;
        }
    }
}

typedef struct {
    Parser *parser;
    SqlStmt *statement;
} ModuleAdapter;
static bool module_argument(void *context, int first, int last) {
    ModuleAdapter *state = context;
    Parser *p = state->parser;
    arena_push(&p->tree->arena, &state->statement->module_args, ((SqlTokenPair){first, last}));
    return !p->failed;
}

static void create_virtual_table(Parser *p, SqlStmt *st) {
    ModuleAdapter adapter = {.parser = p, .statement = st};
    int module;
    const bool ok = sql_parse_virtual_body(&p->cursor, &module, &adapter, module_argument);
    if (module >= 0) st->module = name_at(p, module);
    if (!ok) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlStmt *statement;
    bool as_query;
} CreateAdapter;
static bool create_apply(void *context, SqlCreatePart part, int token) {
    CreateAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_CREATE_QUERY:
            state->as_query = true;
            state->statement->select = parse_select(p);
            if (p->failed) return false;
            break;
        case SQL_CREATE_COLUMN: {
            SqlColumnDef col = column_def_init();
            column_name(p, &col);
            if (p->failed) return false;
            carg_list(p, &col);
            if (p->failed) return false;
            col.last = last_tok(p);
            arena_push(&p->tree->arena, &state->statement->coldefs, col);
            break;
        }
        case SQL_CREATE_CONSTRAINTS: cons_list(p, state->statement); break;
        case SQL_CREATE_VIEW_COLUMNS: eid_list(p, &state->statement->columns); break;
        case SQL_CREATE_INDEX_TARGET: state->statement->on_table = name_at(p, token); break;
        case SQL_CREATE_INDEX_TERMS: sort_list(p, &state->statement->index_terms); break;
        case SQL_CREATE_INDEX_WHERE: state->statement->where = parse_expr(p, kOr, false); break;
    }
    return !p->failed;
}

static void create_body(Parser *p, SqlStmt *st, SqlTokenKind kind) {
    CreateAdapter adapter = {.parser = p, .statement = st, .as_query = false};
    if (!sql_parse_create_body(&p->cursor, kind, &adapter, create_apply)) {
        fail(p);
        return;
    }
    if (kind == SQL_TOK_TABLE && !adapter.as_query) table_options(p, st);
}

static void table_options(Parser *p, SqlStmt *st) {
    int action_token = -1, bad_name = -1;
    if (!sql_parse_table_options(&p->cursor, p->tree, token_text, &st->without_rowid, &st->strict, &action_token,
                                 &bad_name)) {
        if (action_token >= 0) {
            Str message = str_from_cstr("unknown table option: ");
            str_append(&message, sql_token_text(p->tree, bad_name));
            fail_action(p, action_token, &message);
            return;
        }
        fail(p);
        return;
    }
}

static void column_name(Parser *p, SqlColumnDef *col) {
    col->first = tok(p);
    col->name = parse_name(p, false);
    if (p->failed) return;
    type_token(p, &col->type, &col->type_first, &col->type_last, true);
}

static void type_token(Parser *p, StrView *type, int *first, int *last, bool column) {
    Str value = {0};
    bool ok = sql_parse_type(&p->cursor, column, p->tree, token_text, &value, first, last);
    *type = take(p, &value);
    if (!ok) {
        fail(p);
        return;
    }
    if (*first < 0) return;
    sql_parse_type_span(&p->tree->type_spans, *first, *last);
}

typedef struct {
    Parser *parser;
    SqlColumnDef *column;
} ColumnAdapter;
static bool column_apply(void *context, SqlColumnPart part, int token) {
    ColumnAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_COLUMN_EXPRESSION: {
            SqlExpr *expr = parse_expr(p, kOr, false);
            if (!p->failed) arena_push(&p->tree->arena, &state->column->exprs, expr);
        } break;
        case SQL_COLUMN_TERM: term(p); break;
        case SQL_COLUMN_REFERENCE_COLUMNS: eid_list(p, &state->column->ref_cols); break;
        case SQL_COLUMN_REFERENCE_TABLE: state->column->ref_table = name_at(p, token); break;
        case SQL_COLUMN_COLLATION: state->column->collation = name_at(p, token); break;
    }
    return !p->failed;
}

static void carg_list(Parser *p, SqlColumnDef *col) {
    ColumnAdapter adapter = {.parser = p, .column = col};
    SqlColumnFlags flags = {0};
    const bool ok = sql_parse_column_constraints(&p->cursor, &flags, &adapter, column_apply);
    col->not_null = flags.not_null;
    col->primary_key = flags.primary_key;
    col->autoincrement = flags.autoincrement;
    col->unique = flags.unique;
    col->generated = flags.generated;
    if (!ok) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlTableConstraint *constraint;
} ConstraintAdapter;
static bool constraint_apply(void *context, SqlTableConstraintPart part) {
    ConstraintAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_TABLE_CONSTRAINT_TERMS: sort_list(p, &state->constraint->terms); break;
        case SQL_TABLE_CONSTRAINT_CHECK: state->constraint->check = parse_expr(p, kOr, false); break;
        case SQL_TABLE_CONSTRAINT_COLUMNS: eid_list(p, &state->constraint->cols); break;
        case SQL_TABLE_CONSTRAINT_REFERENCE_COLUMNS: eid_list(p, &state->constraint->ref_cols); break;
    }
    return !p->failed;
}

static void cons_list(Parser *p, SqlStmt *st) {
    do {
        SqlTableConstraint tc = table_constraint_init();
        ConstraintAdapter adapter = {p, &tc};
        SqlTableConstraintSyntax syntax;
        if (!sql_parse_table_constraint(&p->cursor, &syntax, &adapter, constraint_apply)) {
            fail(p);
            return;
        }
        switch (syntax.kind) {
            case SQL_TOK_CONSTRAINT: tc.kind = SQL_TABLE_KIND_NAME; break;
            case SQL_TOK_PRIMARY: tc.kind = SQL_TABLE_KIND_PRIMARY_KEY; break;
            case SQL_TOK_UNIQUE: tc.kind = SQL_TABLE_KIND_UNIQUE; break;
            case SQL_TOK_CHECK: tc.kind = SQL_TABLE_KIND_CHECK; break;
            case SQL_TOK_FOREIGN: tc.kind = SQL_TABLE_KIND_FOREIGN_KEY; break;
            default: break;
        }
        if (syntax.name >= 0) tc.name = name_at(p, syntax.name);
        if (syntax.ref_table >= 0) tc.ref_table = name_at(p, syntax.ref_table);
        tc.first = syntax.first;
        tc.last = syntax.last;
        arena_push(&p->tree->arena, &st->constraints, tc);
    } while (sql_parse_constraint_next(&p->cursor));
}

typedef struct {
    Parser *parser;
    SqlNames *names;
} NameListAdapter;
static bool name_list_name(void *context, int token) {
    NameListAdapter *state = context;
    Parser *p = state->parser;
    arena_push(&p->tree->arena, state->names, name_at(p, token));
    return !p->failed;
}

static void name_list(Parser *p, SqlNames *out, bool decorated) {
    NameListAdapter adapter = {.parser = p, .names = out};
    if (!sql_parse_name_list(&p->cursor, decorated, &adapter, name_list_name)) {
        fail(p);
        return;
    }
}

static void eid_list(Parser *p, SqlNames *out) {
    name_list(p, out, true);
}

static void id_list(Parser *p, SqlNames *out) {
    name_list(p, out, false);
}

typedef struct {
    Parser *parser;
    SqlStmt *trigger;
    SqlStmt command;
} TriggerAdapter;
static bool trigger_apply(void *context, SqlTriggerPart part, int token) {
    TriggerAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_TRIGGER_WHEN:
            state->trigger->when = parse_expr(p, kOr, false);
            if (p->failed) return false;
            break;
        case SQL_TRIGGER_QUERY:
            state->command.first = token;
            state->command.kind = SQL_STMT_SELECT;
            state->command.select = parse_select(p);
            if (p->failed) return false;
            break;
        case SQL_TRIGGER_DML:
            state->command.first = token;
            parse_dml(p, &state->command, true);
            if (p->failed) return false;
            break;
        case SQL_TRIGGER_COMPLETE:
            state->command.last = token;
            arena_push(&p->tree->arena, &state->trigger->body, state->command);
            state->command = stmt_init();
            break;
    }
    return !p->failed;
}

static void create_trigger(Parser *p, SqlStmt *st) {
    bool column_list;
    if (!sql_parse_trigger_event(&p->cursor, &st->trigger_time, &st->trigger_event, &column_list)) {
        fail(p);
        return;
    }
    if (column_list) id_list(p, &st->columns);
    if (p->failed) return;
    int db, table;
    const bool target = sql_parse_trigger_target(&p->cursor, &db, &table);
    if (db >= 0) st->on_db = name_at(p, db);
    if (table >= 0) st->on_table = name_at(p, table);
    if (!target) {
        fail(p);
        return;
    }
    TriggerAdapter adapter = {.parser = p, .trigger = st, .command = stmt_init()};
    if (!sql_parse_trigger_body(&p->cursor, &st->begin_tok, &adapter, trigger_apply)) {
        fail(p);
        return;
    }
}

static void parse_alter(Parser *p, SqlStmt *st) {
    bool table;
    int db, name;
    const bool header = sql_parse_alter_header(&p->cursor, &table, &db, &name);
    if (table) st->kind = SQL_STMT_ALTER_TABLE;
    if (db >= 0) st->db = name_at(p, db);
    if (!header) {
        fail(p);
        return;
    }
    st->name = name_at(p, name);
    SqlAlterClause clause;
    const bool ok = sql_parse_alter_clause(&p->cursor, &clause);
    switch (clause.action) {
        case SQL_ALTER_RENAME_TABLE: st->alter = SQL_ALTER_KIND_RENAME_TABLE; break;
        case SQL_ALTER_RENAME_COLUMN: st->alter = SQL_ALTER_KIND_RENAME_COLUMN; break;
        case SQL_ALTER_ADD_COLUMN: st->alter = SQL_ALTER_KIND_ADD_COLUMN; break;
        case SQL_ALTER_DROP_COLUMN: st->alter = SQL_ALTER_KIND_DROP_COLUMN; break;
        case SQL_ALTER_OTHER:
        case SQL_ALTER_CHECK: st->alter = SQL_ALTER_KIND_OTHER_ALTER; break;
        case SQL_ALTER_NONE: break;
    }
    if (clause.column >= 0) st->column = name_at(p, clause.column);
    if (!ok) {
        fail(p);
        return;
    }
    if (clause.new_name >= 0) st->new_name = name_at(p, clause.new_name);
    if (clause.action == SQL_ALTER_ADD_COLUMN) {
        st->add_column = column_def_new(p);
        column_name(p, st->add_column);
        if (p->failed) return;
        carg_list(p, st->add_column);
        if (p->failed) return;
        st->add_column->last = last_tok(p);
        st->column = st->add_column->name;
    } else if (clause.action == SQL_ALTER_CHECK) {
        {
            SqlExpr *expr = parse_expr(p, kOr, false);
            if (!p->failed) arena_push(&p->tree->arena, &st->exprs, expr);
        }
        if (p->failed) return;
        if (!sql_parse_alter_check_end(&p->cursor)) {
            fail(p);
            return;
        }
    }
}

static void xfull_name(Parser *p, SqlStmt *st) {
    int db, name, alias;
    const bool ok = sql_parse_assignment_target(&p->cursor, &db, &name, &alias);
    if (db >= 0) st->db = name_at(p, db);
    if (name >= 0) st->name = name_at(p, name);
    if (alias >= 0) st->alias = name_at(p, alias);
    if (!ok) {
        fail(p);
        return;
    }
}

static void parse_dml(Parser *p, SqlStmt *st, bool in_trigger) {
    // Mark the statement as partial so a later error still leaves its name for the outline.
    switch (cur(p)) {
        case SQL_TOK_DELETE:
        case SQL_TOK_UPDATE: parse_update_delete(p, st, cur(p) == SQL_TOK_UPDATE, in_trigger); return;
        case SQL_TOK_INSERT:
        case SQL_TOK_REPLACE: parse_insert(p, st, in_trigger); return;
        default: fail(p); return;
    }
}

typedef struct {
    Parser *parser;
    SqlStmt *statement;
} InsertAdapter;
static bool insert_apply(void *context, SqlInsertPart part) {
    InsertAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_INSERT_TARGET: xfull_name(p, state->statement); break;
        case SQL_INSERT_COLUMNS: id_list(p, &state->statement->columns); break;
        case SQL_INSERT_SELECT: state->statement->select = parse_select(p); break;
        case SQL_INSERT_UPSERT: upsert(p, state->statement); break;
        case SQL_INSERT_RETURNING: sel_col_list(p, &state->statement->returning); break;
    }
    return !p->failed;
}

static void parse_insert(Parser *p, SqlStmt *st, bool in_trigger) {
    st->kind = SQL_STMT_INSERT;
    InsertAdapter adapter = {.parser = p, .statement = st};
    if (!sql_parse_insert(&p->cursor, in_trigger, &st->replace, &st->insert_or, &st->default_values, &adapter,
                          insert_apply)) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlStmt *statement;
} DmlAdapter;
static bool dml_apply(void *context, SqlDmlClause clause) {
    DmlAdapter *state = context;
    Parser *p = state->parser;
    switch (clause) {
        case SQL_DML_TARGET: xfull_name(p, state->statement); break;
        case SQL_DML_SET: set_list(p, &state->statement->set); break;
        case SQL_DML_FROM: sel_tab_list(p, &state->statement->from); break;
        case SQL_DML_WHERE: state->statement->where = parse_expr(p, kOr, false); break;
        case SQL_DML_RETURNING: sel_col_list(p, &state->statement->returning); break;
        case SQL_DML_ORDER: sort_list(p, &state->statement->order); break;
        case SQL_DML_LIMIT: state->statement->limit = parse_expr(p, kOr, false); break;
        case SQL_DML_OFFSET: state->statement->offset = parse_expr(p, kOr, false); break;
    }
    return !p->failed;
}

static void parse_update_delete(Parser *p, SqlStmt *st, bool update, bool in_trigger) {
    st->kind = update ? SQL_STMT_UPDATE : SQL_STMT_DELETE;
    DmlAdapter adapter = {.parser = p, .statement = st};
    if (!sql_parse_update_delete(&p->cursor, update, in_trigger, &st->insert_or, &adapter, dml_apply)) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlSetItemList *items;
    SqlSetItem current;
} SetAdapter;
static bool set_column(void *context, int token) {
    SetAdapter *state = context;
    Parser *p = state->parser;
    arena_push(&p->tree->arena, &state->current.cols, name_at(p, token));
    return !p->failed;
}

static bool set_value(void *context) {
    SetAdapter *state = context;
    Parser *p = state->parser;
    state->current.value = parse_expr(p, kOr, false);
    if (p->failed) return false;
    arena_push(&p->tree->arena, state->items, state->current);
    state->current = set_item_init();
    return !p->failed;
}

static void set_list(Parser *p, SqlSetItemList *out) {
    SetAdapter adapter = {.parser = p, .items = out, .current = set_item_init()};
    if (!sql_parse_set_list(&p->cursor, &adapter, set_column, set_value)) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlStmt *statement;
    SqlUpsert current;
} UpsertAdapter;
static bool upsert_apply(void *context, SqlUpsertPart part, SqlUpsertSpan span) {
    UpsertAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_UPSERT_TARGET: sort_list(p, &state->current.target); break;
        case SQL_UPSERT_TARGET_WHERE: state->current.target_where = parse_expr(p, kOr, false); break;
        case SQL_UPSERT_SET: set_list(p, &state->current.set); break;
        case SQL_UPSERT_WHERE: state->current.where = parse_expr(p, kOr, false); break;
        case SQL_UPSERT_COMPLETE:
            state->current.first = span.first;
            state->current.last = span.last;
            state->current.do_update = span.update;
            arena_push(&p->tree->arena, &state->statement->upserts, state->current);
            state->current = upsert_init();
            break;
        case SQL_UPSERT_RETURNING: sel_col_list(p, &state->statement->returning); break;
    }
    return !p->failed;
}

static void upsert(Parser *p, SqlStmt *st) {
    UpsertAdapter adapter = {.parser = p, .statement = st, .current = upsert_init()};
    if (!sql_parse_upsert(&p->cursor, &adapter, upsert_apply)) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlWith *with;
    SqlCte current;
} CteAdapter;
static bool cte_apply(void *context, SqlCtePart part, SqlCteSpan span) {
    CteAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_CTE_COLUMNS: eid_list(p, &state->current.columns); break;
        case SQL_CTE_QUERY: state->current.select = parse_select(p); break;
        case SQL_CTE_COMPLETE:
            state->current.first = span.name;
            state->current.name = name_at(p, span.name);
            state->current.last = span.last;
            arena_push(&p->tree->arena, &state->with->ctes, state->current);
            state->current = cte_init();
            break;
    }
    return !p->failed;
}

static SqlWith *parse_with(Parser *p) {
    SqlWith *with = with_new(p);
    CteAdapter adapter = {.parser = p, .with = with, .current = cte_init()};
    if (!sql_parse_with(&p->cursor, &with->first, &with->last, &with->recursive, &adapter, cte_apply)) {
        fail(p);
        return NULL;
    }
    return with;
}

static SqlSelect *parse_select(Parser *p) {
    if (cur(p) == SQL_TOK_WITH) {
        const int first = tok(p);
        SqlWith *with = parse_with(p);
        if (p->failed) return NULL;
        SqlSelect *sel = parse_select_no_with(p);
        if (p->failed) return NULL;
        sel->with = with;
        sel->first = first;
        return sel;
    }
    return parse_select_no_with(p);
}

typedef struct {
    Parser *parser;
    SqlSelect *select;
    SqlCore core;
} CompoundAdapter;
static bool compound_parse_core(void *context, int op, bool *order, bool *limit) {
    CompoundAdapter *state = context;
    Parser *p = state->parser;
    state->core.compound_op = op;
    one_select(p, &state->core);
    if (p->failed) return false;
    *order = state->core.order.len != 0;
    *limit = state->core.limit != NULL;
    return !p->failed;
}

static bool compound_commit_core(void *context) {
    CompoundAdapter *state = context;
    Parser *p = state->parser;
    arena_push(&p->tree->arena, &state->select->cores, state->core);
    state->core = core_init();
    return !p->failed;
}

static SqlSelect *parse_select_no_with(Parser *p) {
    SqlSelect *sel = select_new(p);
    sel->first = tok(p);
    CompoundAdapter adapter = {.parser = p, .select = sel, .core = core_init()};
    int error_token;
    Str error = {0};
    if (!sql_parse_compound_query(&p->cursor, &sel->last, &error_token, &error, &adapter, compound_parse_core,
                                  compound_commit_core)) {
        if (error_token >= 0) fail_action(p, error_token, &error);
        str_free(&error);
        fail(p);
        return NULL;
    }
    return sel;
}

typedef struct {
    Parser *parser;
    SqlCore *core;
    SqlExprList values_row;
} SelectAdapter;
static bool select_apply(void *context, SqlSelectClause clause) {
    SelectAdapter *state = context;
    Parser *p = state->parser;
    if (clause == SQL_SELECT_VALUES_ROW) {
        if (state->values_row.len) {
            arena_push(&p->tree->arena, &state->core->rows, state->values_row);
            state->values_row = (SqlExprList){0};
        }
        nexpr_list(p, &state->values_row);
        if (p->failed) return false;
    } else {
        select_clause(p, state->core, clause);
        if (p->failed) return false;
    }
    return !p->failed;
}

static void one_select(Parser *p, SqlCore *core) {
    core->first = tok(p);
    SelectAdapter adapter = {.parser = p, .core = core};
    if (!sql_parse_select_clauses(&p->cursor, &core->distinct, &core->is_values, &adapter, select_apply)) {
        fail(p);
        return;
    }
    if (adapter.values_row.len) arena_push(&p->tree->arena, &core->rows, adapter.values_row);
    core->last = last_tok(p);
}

static void select_clause(Parser *p, SqlCore *core, SqlSelectClause clause) {
    switch (clause) {
        case SQL_SELECT_COLUMNS: sel_col_list(p, &core->cols); break;
        case SQL_SELECT_FROM:
            core->has_from = true;
            sel_tab_list(p, &core->from);
            if (p->failed) return;
            break;
        case SQL_SELECT_WHERE: core->where = parse_expr(p, kOr, false); break;
        case SQL_SELECT_GROUP: nexpr_list(p, &core->group); break;
        case SQL_SELECT_HAVING: core->having = parse_expr(p, kOr, false); break;
        case SQL_SELECT_WINDOW: window_list(p, &core->windows); break;
        case SQL_SELECT_ORDER: sort_list(p, &core->order); break;
        case SQL_SELECT_LIMIT: core->limit = parse_expr(p, kOr, false); break;
        case SQL_SELECT_OFFSET: core->offset = parse_expr(p, kOr, false); break;
        case SQL_SELECT_VALUES_ROW: break;
    }
}

typedef struct {
    Parser *parser;
    SqlWindowDefList *windows;
    SqlWindowDef current;
} WindowListAdapter;
static bool window_list_specification(void *context) {
    WindowListAdapter *state = context;
    Parser *p = state->parser;
    window(p, &state->current.spec);
    return !p->failed;
}

static bool window_list_commit(void *context, int name) {
    WindowListAdapter *state = context;
    Parser *p = state->parser;
    state->current.name = name_at(p, name);
    arena_push(&p->tree->arena, state->windows, state->current);
    state->current = window_def_init();
    return !p->failed;
}

static void window_list(Parser *p, SqlWindowDefList *out) {
    WindowListAdapter adapter = {.parser = p, .windows = out, .current = window_def_init()};
    if (!sql_parse_window_list(&p->cursor, &adapter, window_list_specification, window_list_commit)) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlResultColList *columns;
    SqlExpr *expression;
} ResultAdapter;
static bool result_expression(void *context) {
    ResultAdapter *state = context;
    Parser *p = state->parser;
    state->expression = parse_expr(p, kOr, false);
    return !p->failed;
}

static bool result_commit(void *context, SqlResultSyntax syntax) {
    ResultAdapter *state = context;
    Parser *p = state->parser;
    SqlResultCol col = result_col_init();
    col.first = syntax.first;
    col.last = syntax.last;
    col.star = syntax.star;
    col.expr = state->expression;
    state->expression = NULL;
    if (syntax.table >= 0) col.star_table = name_at(p, syntax.table);
    if (syntax.alias >= 0) col.alias = name_at(p, syntax.alias);
    arena_push(&p->tree->arena, state->columns, col);
    return !p->failed;
}

static void sel_col_list(Parser *p, SqlResultColList *out) {
    ResultAdapter adapter = {.parser = p, .columns = out};
    if (!sql_parse_result_list(&p->cursor, &adapter, result_expression, result_commit)) {
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlFromItemList *items;
} FromListAdapter;
static bool from_list_item(void *context, SqlParseJoin join) {
    FromListAdapter *state = context;
    Parser *p = state->parser;
    SqlFromItem item = from_item_init();
    item.join_first = join.first;
    item.join_last = join.last;
    item.comma_join = join.comma;
    item.natural = join.natural;
    item.left_or_right = join.outer_side;
    sel_tab_item(p, &item);
    if (p->failed) return false;
    arena_push(&p->tree->arena, state->items, item);
    return !p->failed;
}

static StrView from_list_text(void *context, int token) {
    return sql_token_text(((FromListAdapter *)context)->parser->tree, token);
}

static void sel_tab_list(Parser *p, SqlFromItemList *out) {
    FromListAdapter adapter = {.parser = p, .items = out};
    Str error = {0};
    int error_token;
    if (!sql_parse_from_list(&p->cursor, &adapter, from_list_item, from_list_text, &error, &error_token)) {
        if (error.len) fail_action(p, error_token, &error);
        str_free(&error);
        fail(p);
        return;
    }
}

typedef struct {
    Parser *parser;
    SqlFromItem *item;
} FromAdapter;
static bool from_apply(void *context, SqlFromPart part) {
    FromAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_FROM_SUBQUERY:
            state->item->kind = SQL_FROM_KIND_SUBQUERY;
            state->item->select = parse_select(p);
            if (p->failed) return false;
            break;
        case SQL_FROM_GROUP:
            state->item->kind = SQL_FROM_KIND_GROUP;
            sel_tab_list(p, &state->item->group);
            if (p->failed) return false;
            break;
        case SQL_FROM_ARGUMENTS: nexpr_list(p, &state->item->args); break;
        case SQL_FROM_ON: state->item->on = parse_expr(p, kOr, false); break;
        case SQL_FROM_USING: id_list(p, &state->item->using_cols); break;
    }
    return !p->failed;
}

static void sel_tab_item(Parser *p, SqlFromItem *item) {
    item->first = tok(p);
    FromAdapter adapter = {.parser = p, .item = item};
    SqlFromSyntax syntax;
    if (!sql_parse_from_item(&p->cursor, &syntax, &adapter, from_apply)) {
        fail(p);
        return;
    }
    if (syntax.table_function) item->kind = SQL_FROM_KIND_TABLE_FUNC;
    if (syntax.db >= 0) item->db = name_at(p, syntax.db);
    if (syntax.name >= 0) item->name = name_at(p, syntax.name);
    if (syntax.alias >= 0) item->alias = name_at(p, syntax.alias);
    if (syntax.indexed >= 0) item->indexed = name_at(p, syntax.indexed);
    item->last = syntax.last;
}

typedef struct {
    Parser *parser;
    SqlExprList *exprs;
    SqlOrderTermList *terms;
    SqlExpr *expression;
} ListAdapter;
static bool list_parse(void *context) {
    ListAdapter *state = context;
    Parser *p = state->parser;
    state->expression = parse_expr(p, kOr, false);
    return !p->failed;
}

static bool list_commit(void *context) {
    ListAdapter *state = context;
    Parser *p = state->parser;
    if (state->exprs)
        arena_push(&p->tree->arena, state->exprs, state->expression);
    else
        arena_push(&p->tree->arena, state->terms, ((SqlOrderTerm){state->expression}));
    return !p->failed;
}

static void expression_list(Parser *p, bool sort, SqlExprList *exprs, SqlOrderTermList *terms) {
    ListAdapter adapter = {.parser = p, .exprs = exprs, .terms = terms};
    if (!sql_parse_expression_list(&p->cursor, sort, &adapter, list_parse, list_commit)) {
        fail(p);
        return;
    }
}

static void sort_list(Parser *p, SqlOrderTermList *out) {
    expression_list(p, true, NULL, out);
}

static void nexpr_list(Parser *p, SqlExprList *out) {
    expression_list(p, false, out, NULL);
}

typedef struct {
    Parser *parser;
    SqlWindowSpec *window;
} WindowAdapter;
static bool window_apply(void *context, SqlWindowPart part) {
    WindowAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_WINDOW_PARTITION: nexpr_list(p, &state->window->partition); break;
        case SQL_WINDOW_ORDER: sort_list(p, &state->window->order); break;
        case SQL_WINDOW_BOUND: {
            SqlExpr *expr = parse_expr(p, kOr, false);
            if (!p->failed) arena_push(&p->tree->arena, &state->window->frame, expr);
        } break;
    }
    return !p->failed;
}

static void window(Parser *p, SqlWindowSpec *w) {
    w->first = tok(p);
    WindowAdapter adapter = {.parser = p, .window = w};
    int base;
    if (!sql_parse_window(&p->cursor, &base, &adapter, window_apply)) {
        fail(p);
        return;
    }
    if (base >= 0) w->base = name_at(p, base);
    w->last = last_tok(p);
}

static void check_qnumber(Parser *p, int tok) {
    Str error = {0};
    sql_parse_qnumber_error(&error, sql_token_text(p->tree, tok));
    if (error.len) fail_action(p, tok, &error);
    str_free(&error);
}

static SqlExpr *term(Parser *p) {
    SqlExpr *e = expr_new(p);
    e->kind = SQL_EXPR_LITERAL;
    if (cur(p) == SQL_TOK_QNUMBER) {
        check_qnumber(p, tok(p));
        if (p->failed) return NULL;
    }
    e->op = e->first = e->last = advance(p);
    return e;
}

static SqlExpr *make(Parser *p, SqlExprKind kind, int first) {
    SqlExpr *e = expr_new(p);
    e->kind = kind;
    e->first = first;
    return e;
}

static SqlExpr *binary(Parser *p, SqlExpr *lhs, int op, SqlExpr *rhs) {
    SqlExpr *e = make(p, SQL_EXPR_BINARY, lhs->first);
    e->op = op;
    e->last = rhs->last;
    arena_push(&p->tree->arena, &e->args, lhs);
    arena_push(&p->tree->arena, &e->args, rhs);
    return e;
}

typedef struct {
    Parser *parser;
    SqlExpr *lhs;
} InfixAdapter;
static bool infix_apply(void *context, SqlInfixAction action, int op, int rhs_prec) {
    InfixAdapter *state = context;
    Parser *p = state->parser;
    switch (action) {
        case SQL_INFIX_EQUALITY:
            state->lhs = parse_eq_level(p, state->lhs);
            if (p->failed) return false;
            break;
        case SQL_INFIX_COLLATION: {
            SqlExpr *e = make(p, SQL_EXPR_COLLATE, state->lhs->first);
            e->op = op;
            e->collation = parse_name(p, true);
            if (p->failed) return false;
            e->last = last_tok(p);
            arena_push(&p->tree->arena, &e->args, state->lhs);
            state->lhs = e;
            break;
        }
        case SQL_INFIX_BINARY: {
            SqlExpr *rhs = parse_expr(p, rhs_prec, false);
            if (p->failed) return false;
            state->lhs = binary(p, state->lhs, op, rhs);
            break;
        }
    }
    return !p->failed;
}

static SqlExpr *parse_expr(Parser *p, int min_prec, bool no_top_and) {
    InfixAdapter adapter = {.parser = p, .lhs = parse_prefix(p)};
    if (p->failed) return NULL;
    if (!sql_parse_infix_loop(&p->cursor, min_prec, no_top_and, &adapter, infix_apply)) {
        fail(p);
        return NULL;
    }
    return adapter.lhs;
}

typedef struct {
    Parser *parser;
    SqlExpr *node;
} OperandAdapter;
static bool operand_apply(void *context, SqlPredicatePart part) {
    OperandAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_PREDICATE_RHS: {
            SqlExpr *expr = parse_expr(p, kEq + 1, false);
            if (!p->failed) arena_push(&p->tree->arena, &state->node->args, expr);
        } break;
        case SQL_PREDICATE_MIDDLE: {
            SqlExpr *expr = parse_expr(p, kOr, true);
            if (!p->failed) arena_push(&p->tree->arena, &state->node->args, expr);
        } break;
        case SQL_PREDICATE_LIST: nexpr_list(p, &state->node->args); break;
        case SQL_PREDICATE_QUERY: state->node->select = parse_select(p); break;
    }
    return !p->failed;
}

static SqlExpr *parse_eq_level(Parser *p, SqlExpr *lhs) {
    SqlPredicate pred;
    if (!sql_parse_predicate(&p->cursor, &pred)) {
        fail(p);
        return NULL;
    }
    if (pred.kind == SQL_PREDICATE_BINARY) {
        SqlExpr *rhs = parse_expr(p, kEq + 1, false);
        return rhs ? binary(p, lhs, pred.op, rhs) : NULL;
    }
    SqlExprKind kind = SQL_EXPR_IN;
    switch (pred.kind) {
        case SQL_PREDICATE_POSTFIX: kind = SQL_EXPR_POSTFIX; break;
        case SQL_PREDICATE_IS: kind = SQL_EXPR_IS; break;
        case SQL_PREDICATE_LIKE: kind = SQL_EXPR_LIKE; break;
        case SQL_PREDICATE_BETWEEN: kind = SQL_EXPR_BETWEEN; break;
        default: break;
    }
    SqlExpr *e = make(p, kind, lhs->first);
    e->op = pred.op;
    e->negated = pred.negated;
    arena_push(&p->tree->arena, &e->args, lhs);
    if (kind == SQL_EXPR_POSTFIX) {
        e->last = pred.last;
        return e;
    }
    OperandAdapter adapter = {.parser = p, .node = e};
    SqlPredicateOperand operand;
    if (!sql_parse_predicate_operands(&p->cursor, pred.kind, &operand, &adapter, operand_apply)) {
        fail(p);
        return NULL;
    }
    if (operand.db >= 0) e->in_db = name_at(p, operand.db);
    if (operand.table >= 0) e->in_table = name_at(p, operand.table);
    e->last = kind == SQL_EXPR_IN ? operand.last : e->args.items[e->args.len - 1]->last;
    return e;
}

static SqlExpr *parse_prefix(Parser *p) {
    const int first = tok(p);
    int unary;
    switch (sql_parse_primary(&p->cursor, &unary)) {
        case SQL_PRIMARY_UNARY: {
            SqlExpr *e = make(p, SQL_EXPR_UNARY, first);
            e->op = advance(p);
            {
                SqlExpr *expr = parse_expr(p, unary, false);
                if (!p->failed) arena_push(&p->tree->arena, &e->args, expr);
            }
            if (p->failed) return NULL;
            e->last = e->args.items[e->args.len - 1]->last;
            return e;
        }
        case SQL_PRIMARY_LITERAL: return term(p);
        case SQL_PRIMARY_VARIABLE: {
            // parse.y: `#N` names a register, legal only in SQLite's own nested parses.
            const StrView v = sql_token_text(p->tree, tok(p));
            if (sql_parse_register(v)) {
                int index = tok(p);
                SqlTokenKind head = p->tree->tokens.items[p->partial.first].type;
                Str message = {0};
                sql_parse_syntax_message(&message, SQL_TOK_VARIABLE, v);
                p->error =
                    (SqlSyntaxError){index, sql_parse_register_offset(head) ? p->tree->tokens.items[index].start : -1,
                                     true, p->chunk, take(p, &message)};
                p->failed = true;
                return NULL;
            }
            SqlExpr *e = make(p, SQL_EXPR_VARIABLE, first);
            e->op = e->last = advance(p);
            return e;
        }
        case SQL_PRIMARY_STRUCTURED: return structured_prefix(p, first);
        case SQL_PRIMARY_FUNCTION: return function_call(p);
        case SQL_PRIMARY_QUALIFIED: return column_ref(p);
        case SQL_PRIMARY_COLUMN: {
            SqlExpr *e = make(p, SQL_EXPR_COLUMN, first);
            e->column = name_at(p, advance(p));
            e->last = e->first;
            return e;
        }
        default: {
            fail(p);
            return NULL;
        }
    }
}

typedef struct {
    Parser *parser;
    SqlExpr *node;
} PrefixAdapter;
static bool prefix_apply(void *context, SqlPrefixPart part) {
    PrefixAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_PREFIX_EXPR: {
            SqlExpr *expr = parse_expr(p, kOr, false);
            if (!p->failed) arena_push(&p->tree->arena, &state->node->args, expr);
        } break;
        case SQL_PREFIX_LIST: nexpr_list(p, &state->node->args); break;
        case SQL_PREFIX_SELECT: state->node->select = parse_select(p); break;
        case SQL_PREFIX_TYPE: {
            int first = -1, last = -1;
            type_token(p, &state->node->type, &first, &last, false);
            if (p->failed) return false;
            break;
        }
    }
    return !p->failed;
}

static SqlExpr *structured_prefix(Parser *p, int first) {
    SqlExpr *e = make(p, SQL_EXPR_PAREN, first);
    PrefixAdapter adapter = {.parser = p, .node = e};
    SqlPrefixSyntax syntax;
    if (!sql_parse_structured_prefix(&p->cursor, &syntax, &adapter, prefix_apply)) {
        fail(p);
        return NULL;
    }
    switch (syntax.type) {
        case SQL_TOK_LP:
            if (e->select)
                e->kind = SQL_EXPR_SUBQUERY;
            else if (e->args.len > 1)
                e->kind = SQL_EXPR_ROW;
            break;
        case SQL_TOK_CAST: e->kind = SQL_EXPR_CAST; break;
        case SQL_TOK_CASE: e->kind = SQL_EXPR_CASE; break;
        case SQL_TOK_EXISTS: e->kind = SQL_EXPR_EXISTS; break;
        case SQL_TOK_RAISE: e->kind = SQL_EXPR_RAISE; break;
        default: break;
    }
    if (syntax.type != SQL_TOK_LP) e->op = syntax.op;
    e->has_operand = syntax.operand;
    e->has_else = syntax.else_branch;
    e->last = syntax.last;
    return e;
}

static SqlExpr *column_ref(Parser *p) {
    SqlExpr *e = make(p, SQL_EXPR_COLUMN, tok(p));
    int db = -1, table, column;
    if (!sql_parse_column_ref(&p->cursor, &db, &table, &column)) {
        fail(p);
        return NULL;
    }
    if (db >= 0) e->db = name_at(p, db);
    e->table = name_at(p, table);
    e->column = name_at(p, column);
    e->last = last_tok(p);
    return e;
}

typedef struct {
    Parser *parser;
    SqlExpr *node;
} FunctionAdapter;
static bool function_apply(void *context, SqlFunctionPart part) {
    FunctionAdapter *state = context;
    Parser *p = state->parser;
    switch (part) {
        case SQL_FUNCTION_ARGS: nexpr_list(p, &state->node->args); break;
        case SQL_FUNCTION_ORDER: sort_list(p, &state->node->order); break;
        case SQL_FUNCTION_FILTER: state->node->filter = parse_expr(p, kOr, false); break;
        case SQL_FUNCTION_WINDOW:
            state->node->over = window_spec_new(p);
            window(p, state->node->over);
            if (p->failed) return false;
            break;
    }
    return !p->failed;
}

static SqlExpr *function_call(Parser *p) {
    SqlExpr *e = make(p, SQL_EXPR_FUNC, tok(p));
    FunctionAdapter adapter = {.parser = p, .node = e};
    SqlFunctionSyntax syntax;
    if (!sql_parse_function(&p->cursor, &syntax, &adapter, function_apply)) {
        fail(p);
        return NULL;
    }
    e->func = name_at(p, syntax.function);
    e->star = syntax.star;
    e->distinct = syntax.distinct;
    e->last = syntax.last;
    if (syntax.window_name >= 0) e->over_name = name_at(p, syntax.window_name);
    return e;
}

static SqlStatementStatus statement(void *context) {
    Parser *p = context;
    p->partial = stmt_init();
    parse_ecmd(p, &p->partial);
    if (p->failed) return SQL_STATEMENT_SYNTAX;
    arena_push(&p->tree->arena, &p->tree->stmts, p->partial);
    return SQL_STATEMENT_OK;
}

static bool recover(void *context, int last) {
    Parser *p = context;
    arena_push(&p->tree->arena, &p->tree->errors, p->error);
    p->partial.last = last;
    p->partial.broken = true;
    arena_push(&p->tree->arena, &p->tree->stmts, p->partial);
    return true;
}

SqlParse sql_parse_script(StrView text) {
    SqlParse tree = {0};
    tree.text = sv_make(arena_strndup(&tree.arena, text.len ? text.ptr : "", text.len), text.len);
    sql_scan_script(tree.text, &tree.tokens, &tree.chunks);
    for (size_t i = 0; i < tree.chunks.len; i++) {
        SqlChunk chunk = tree.chunks.items[i];
        Parser p = {.tree = &tree, .chunk = (int)i};
        for (int j = chunk.first_tok; j < chunk.end_tok; j++)
            sql_cursor_add(&p.cursor, j, tree.tokens.items[j].type);
        p.cursor.eof_index = chunk.end_tok < (int)tree.tokens.len ? chunk.end_tok : chunk.end_tok - 1;
        sql_parse_chunk(&p.cursor, &p, statement, recover);
        sql_cursor_free(&p.cursor);
    }
    return tree;
}

void sql_parse_free(SqlParse *p) {
    array_free(&p->tokens);
    array_free(&p->chunks);
    array_free(&p->type_spans);
    arena_free(&p->arena);
    *p = (SqlParse){0};
}

static bool incomplete(StrView text) {
    SqlParse tree = sql_parse_script(text);
    bool found = false;
    for (size_t i = 0; i < tree.errors.len; i++)
        if (sv_eq_cstr(tree.errors.items[i].message, "incomplete input")) found = true;
    sql_parse_free(&tree);
    return found;
}

bool sql_settled(StrView text) {
    return sql_shell_settled(text, incomplete);
}

Str sql_blank_commands(StrView text) {
    Str out = {0};
    sql_blank_dot_commands(&out, text, incomplete);
    return out;
}
