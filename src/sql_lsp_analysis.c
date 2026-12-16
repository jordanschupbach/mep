#include "sql_lsp_index.h"
#include "sql_lsp_vocab.h"

typedef struct {
    StrView name, lname;
    int target;
    StrView type;
    bool star;
} Col;
typedef ARRAY(Col) Cols;
typedef struct {
    StrView name, display, table;
    int qual_target;
    Cols cols;
    bool known, rowid;
    SqlSchemaNames *merged;
} Source;
typedef ARRAY(Source) Sources;
typedef struct Scope {
    struct Scope *parent;
    Sources sources;
    SqlSchemaNames ctes, aliases, windows;
    SqlScopeCteIndices cte_order;
    bool ddl;
} Scope;
typedef struct {
    StrView name;
    int target, tok;
    Cols cols;
    bool known;
    SqlCteReferences refs;
    StrView count_problem;
} CteInfo;
typedef ARRAY(CteInfo) Ctes;
typedef ARRAY(int) Tokens;
typedef enum { NORMAL, WHERE, ORDER_BY } Ctx;
typedef struct {
    SqlIndex *x;
    Arena *a;
    SqlSchemaLookup schema;
    bool database_loaded, schema_known;
    Ctes ctes;
    StrMap keyed;
    int first;
    ARRAY(SqlSchemaNames *) merged;
} Resolver;
#define NO_NAME ((SqlName){.tok = -1})
#define SOURCE_INIT {.qual_target = -1, .known = true, .rowid = true}
static void select_query(Resolver *r, const SqlSelect *sel, Scope *outer, Cols *out, bool *known, Tokens *toks);
static void expr(Resolver *r, const SqlExpr *e, Scope *sc, Ctx ctx);
static void statement(Resolver *r, const SqlStmt *st, Scope *outer);
static void scope_init(Scope *s, Scope *parent) {
    *s = (Scope){.parent = parent};
    sql_schema_names_init(&s->ctes);
    sql_schema_names_init(&s->aliases);
    sql_schema_names_init(&s->windows);
}
static void scope_free(Scope *s) {
    sql_schema_names_free(&s->ctes);
    sql_schema_names_free(&s->aliases);
    sql_schema_names_free(&s->windows);
    array_free(&s->cte_order);
}
static int severity(Resolver *r) {
    return r->database_loaded ? 1 : 2;
}
static void diag(Resolver *r, int first, int last, int sev, const char *code, StrView msg) {
    if (first < 0) return;
    SqlByteRange a = sql_range_of(r->x, first), b = sql_range_of(r->x, last < first ? first : last);
    SqlLspDiagnostic d = {{a.line, a.col, b.end_line, b.end_col}, sev, sv_from_cstr(code), msg};
    arena_push(r->a, &r->x->diags, d);
}
static int target(Resolver *r, StrView key, SqlIdxTarget t) {
    int next = (int)r->x->targets.len;
    int id = sql_index_intern_target(&r->keyed, key, next);
    if (id == next) {
        t.key = key;
        arena_push(r->a, &r->x->targets, t);
    }
    return id;
}
static void occ(Resolver *r, int tok, int id, bool def, bool write) {
    sql_index_add_occurrence(&r->x->occs, tok, id, def, write);
}
static const SqlLspObject *find_object(Resolver *r, StrView name) {
    return sql_schema_lookup_find(&r->schema, name);
}
static int object_target(Resolver *r, const SqlLspObject *o) {
    SqlIdxTarget t = {.kind = SQL_IDX_OBJECT,
                      .column = -1,
                      .name = o->name,
                      .object = o,
                      .decl_tok = o->origin.len ? -1 : o->fields.decl_tok};
    t.local = t.decl_tok >= 0;
    for (size_t i = 0; i < o->columns.len; i++)
        arena_push(r->a, &t.columns, o->columns.items[i].name);
    return target(r, indexed_concat(r->a, SV_LIT("obj:"), indexed_lower(r->a, o->name)), t);
}
static int column_target(Resolver *r, const SqlLspObject *o, int ci) {
    const SqlLspColumn *c = &o->columns.items[ci];
    SqlIdxTarget t = {.kind = SQL_IDX_COLUMN,
                      .column = ci,
                      .name = c->name,
                      .type = c->type,
                      .table = o->name,
                      .object = o,
                      .decl_tok = o->origin.len ? -1 : c->fields.decl_tok};
    t.local = t.decl_tok >= 0;
    return target(
        r,
        indexed_concat(r->a, SV_LIT("col:"), indexed_lower(r->a, o->name), SV_LIT("."), indexed_lower(r->a, c->name)),
        t);
}
static bool visible(Resolver *r, const SqlLspObject *o, const SqlLspColumn *c) {
    return sql_schema_column_visible(!o->origin.len, r->first, c->fields.added_at, c->fields.dropped_at);
}
static int local_target(Resolver *r, SqlIdxTargetKind kind, const char *prefix, SqlName n, StrView table,
                        const Cols *cols) {
    SqlIdxTarget t = {.kind = kind, .name = n.text, .local = true, .decl_tok = n.tok, .column = -1, .table = table};
    if (cols)
        for (size_t i = 0; i < cols->len; i++)
            arena_push(r->a, &t.columns, cols->items[i].name);
    Str key = {0};
    str_appendf(&key, "%s:%d", prefix, n.tok);
    return target(r, indexed_take(r->a, &key), t);
}
static int alias_target(Resolver *r, SqlName n, StrView table, const Source *s) {
    int id = local_target(r, SQL_IDX_ALIAS, "alias", n, table, &s->cols);
    occ(r, n.tok, id, true, false);
    return id;
}
static Col col_new(Resolver *r, StrView name) {
    return (Col){.name = name, .lname = indexed_lower(r->a, name), .target = -1, .star = true};
}
static Source object_source(Resolver *r, const SqlLspObject *o, SqlName alias, int name_tok) {
    Source s = SOURCE_INIT;
    s.table = o->name;
    s.display = alias.tok >= 0 ? alias.text : o->name;
    s.name = indexed_lower(r->a, s.display);
    s.known = o->fields.columns_known && !o->fields.redeclared;
    s.rowid = !o->fields.without_rowid && o->fields.kind != SQL_SCHEMA_VIEW;
    for (size_t i = 0; i < o->columns.len; i++) {
        const SqlLspColumn *oc = &o->columns.items[i];
        Col c = col_new(r, oc->name);
        c.type = oc->type;
        c.star = !oc->fields.hidden && visible(r, o, oc);
        c.target = column_target(r, o, (int)i);
        arena_push(r->a, &s.cols, c);
    }
    s.qual_target = object_target(r, o);
    occ(r, name_tok, s.qual_target, false, false);
    if (alias.tok >= 0) s.qual_target = alias_target(r, alias, o->name, &s);
    return s;
}
static bool table_source(Resolver *r, Scope *sc, SqlName db, SqlName name, SqlName alias, Source *out, bool report) {
    StrView l = indexed_lower(r->a, name.text);
    if (db.tok < 0)
        for (Scope *s = sc; s; s = s->parent) {
            size_t i = sql_schema_names_find(&s->ctes, l);
            if (i == SV_NPOS) continue;
            CteInfo *c = &r->ctes.items[i];
            sql_index_cte_reference_add(&c->refs);
            occ(r, name.tok, c->target, false, false);
            out->table = c->name;
            out->display = alias.tok >= 0 ? alias.text : c->name;
            out->name = indexed_lower(r->a, out->display);
            out->cols = c->cols;
            out->known = c->known;
            out->rowid = false;
            out->qual_target = alias.tok >= 0 ? alias_target(r, alias, c->name, out) : c->target;
            return true;
        }
    StrView dbl = indexed_lower(r->a, db.text);
    bool other = db.tok >= 0 && !sv_eq_cstr(dbl, "main") && !sv_eq_cstr(dbl, "temp");
    const SqlLspObject *o = other ? NULL : find_object(r, name.text);
    if (o) {
        *out = object_source(r, o, alias, name.tok);
        return true;
    }
    out->table = name.text;
    out->display = alias.tok >= 0 ? alias.text : name.text;
    out->name = indexed_lower(r->a, out->display);
    out->known = false;
    if (alias.tok >= 0) out->qual_target = alias_target(r, alias, name.text, out);
    if (sql_schema_reports_unknown(&r->schema, l, report, other, r->schema_known))
        diag(r, name.tok, name.tok, severity(r), "unknown-table",
             indexed_concat(r->a, SV_LIT("no such table: "), name.text));
    if (sql_index_system_table(l) && (sv_eq_cstr(l, "sqlite_schema") || sv_eq_cstr(l, "sqlite_master") ||
                                      sv_eq_cstr(l, "sqlite_temp_schema") || sv_eq_cstr(l, "sqlite_temp_master"))) {
        static const char *const names[] = {"type", "name", "tbl_name", "rootpage", "sql"};
        out->known = true;
        for (size_t i = 0; i < 5; i++)
            arena_push(r->a, &out->cols, col_new(r, sv_from_cstr(names[i])));
    }
    return false;
}
static SqlResolveSource source_at(const void *context, size_t index) {
    const Source *s = &((const Scope *)context)->sources.items[index];
    return (SqlResolveSource){s->name,  s->qual_target, s->cols.len,
                              s->known, s->rowid,       s->merged ? &s->merged->indices : NULL};
}
static SqlResolveColumn column_at(const void *context, size_t i, size_t j) {
    const Col *c = &((const Scope *)context)->sources.items[i].cols.items[j];
    return (SqlResolveColumn){c->lname, c->target};
}
static bool all_known(Scope *sc) {
    for (Scope *s = sc; s; s = s->parent)
        for (size_t i = 0; i < s->sources.len; i++)
            if (!s->sources.items[i].known) return false;
    return true;
}
static void column_ref(Resolver *r, const SqlExpr *e, Scope *sc, Ctx ctx) {
    StrView name = indexed_lower(r->a, e->column.text);
    bool qualified = e->table.tok >= 0, any = false;
    StrView q = qualified ? indexed_lower(r->a, e->table.text) : (StrView){0};
    int tok = e->column.tok;
    size_t alias = qualified ? SV_NPOS : sql_schema_names_find(&sc->aliases, name);
    if (ctx == ORDER_BY && alias != SV_NPOS) {
        occ(r, tok, (int)alias, false, false);
        return;
    }
    for (Scope *s = sc; s; s = s->parent) {
        any |= s->sources.len != 0;
        SqlResolveMatch m = sql_index_resolve_scope(s, s->sources.len, q, name, source_at, column_at);
        if (qualified) {
            if (!m.matched_source) continue;
            occ(r, e->table.tok, m.qualifier_target, false, false);
            if (!m.hits && !m.rowid && m.known_source) goto unknown;
        } else if (m.hits > 1) {
            diag(r, tok, tok, 1, "ambiguous-column",
                 indexed_concat(r->a, SV_LIT("ambiguous column name: "), e->column.text));
            return;
        }
        if (m.hits) occ(r, tok, m.target, false, false);
        if (qualified || m.hits || m.rowid) return;
    }
    if (alias != SV_NPOS) {
        occ(r, tok, (int)alias, false, false);
        return;
    }
    if (!any || !all_known(sc)) return;
    if (qualified) {
        if (sc->ddl || e->db.tok >= 0) return;
    unknown:
        diag(r, e->table.tok, tok, severity(r), "unknown-column",
             indexed_concat(r->a, SV_LIT("no such column: "), e->table.text, SV_LIT("."), e->column.text));
        return;
    }
    if (sv_eq_cstr(name, "true") || sv_eq_cstr(name, "false")) return;
    if (sv_starts_with(sql_token_text(&r->x->parse, tok), SV_LIT("\""))) {
        diag(r, tok, tok, 2, "double-quoted-string",
             indexed_concat(r->a, SV_LIT("no such column: "), e->column.text,
                            SV_LIT(" (double quotes name an identifier; a string literal takes single quotes)")));
    } else
        diag(r, tok, tok, severity(r), "unknown-column",
             indexed_concat(r->a, SV_LIT("no such column: "), e->column.text));
}
static SqlAggregateNode aggregate_node(const void *data) {
    const SqlExpr *e = data;
    return (SqlAggregateNode){e->kind == SQL_EXPR_FUNC ? e->func.text : (StrView){0}, e->args.len, e->func.tok,
                              e->over || e->over_name.tok >= 0};
}
static const void *aggregate_child(const void *data, size_t i) {
    return ((const SqlExpr *)data)->args.items[i];
}
static void aggregate_problem(void *context, int tok, StrView msg) {
    Resolver *r = context;
    diag(r, tok, tok, 1, "misused-aggregate", indexed_keep(r->a, msg));
}
static void no_aggregates(Resolver *r, const SqlExpr *e, const char *clause, const Scope *sc) {
    if (!e) return;
    for (const Scope *s = sc ? sc->parent : NULL; s; s = s->parent)
        if (s->sources.len) return;
    const SqlAggregateWalk walk = {aggregate_node, aggregate_child, aggregate_problem};
    sql_index_check_aggregates(e, sv_from_cstr(clause), &walk, r);
}
static void window_ref(Resolver *r, SqlName n, Scope *sc) {
    for (Scope *s = sc; s; s = s->parent) {
        size_t id = sql_schema_names_find(&s->windows, n.text);
        if (id != SV_NPOS) {
            occ(r, n.tok, (int)id, false, false);
            return;
        }
    }
    diag(r, n.tok, n.tok, 1, "unknown-window", indexed_concat(r->a, SV_LIT("no such window: "), n.text));
}
static void exprs(Resolver *r, SqlExprList es, Scope *sc, Ctx ctx) {
    for (size_t i = 0; i < es.len; i++)
        expr(r, es.items[i], sc, ctx);
}
static void order_terms(Resolver *r, SqlOrderTermList terms, Scope *sc, Ctx ctx) {
    for (size_t i = 0; i < terms.len; i++)
        expr(r, terms.items[i].expr, sc, ctx);
}
static void window(Resolver *r, const SqlWindowSpec *w, Scope *sc) {
    if (w->base.tok >= 0) window_ref(r, w->base, sc);
    exprs(r, w->partition, sc, NORMAL);
    order_terms(r, w->order, sc, NORMAL);
    exprs(r, w->frame, sc, NORMAL);
}
static bool null_literal(Resolver *r, const SqlExpr *e) {
    return e->kind == SQL_EXPR_LITERAL && r->x->parse.tokens.items[e->op].type == SQL_TOK_NULL;
}
static void expr(Resolver *r, const SqlExpr *e, Scope *sc, Ctx ctx) {
    if (!e) return;
    switch (e->kind) {
        case SQL_EXPR_COLUMN: column_ref(r, e, sc, ctx); return;
        case SQL_EXPR_FUNC: {
            int argc = e->star ? 0 : (int)e->args.len;
            int tok = e->func.tok;
            sql_index_add_call(&r->x->calls, tok, e->func.text, argc);
            Str msg = {0};
            SqlFunctionProblem problem = sql_index_check_function(&msg, e->func.text, argc);
            if (problem == SQL_FUNCTION_UNKNOWN) diag(r, tok, tok, 2, "unknown-function", indexed_take(r->a, &msg));
            if (problem == SQL_FUNCTION_ARITY) diag(r, tok, e->last, 1, "wrong-arity", indexed_take(r->a, &msg));
            str_free(&msg);
            exprs(r, e->args, sc, NORMAL);
            order_terms(r, e->order, sc, NORMAL);
            expr(r, e->filter, sc, NORMAL);
            if (e->over) window(r, e->over, sc);
            if (e->over_name.tok >= 0) window_ref(r, e->over_name, sc);
            return;
        }
        case SQL_EXPR_BINARY: {
            SqlTokenKind op = r->x->parse.tokens.items[e->op].type;
            bool has_null = (op == SQL_TOK_EQ || op == SQL_TOK_NE) &&
                            (null_literal(r, e->args.items[0]) || null_literal(r, e->args.items[1]));
            const char *message = sql_index_null_comparison(op, has_null);
            if (message) diag(r, e->first, e->last, 2, "compare-null", sv_from_cstr(message));
            break;
        }
        case SQL_EXPR_IN:
            if (e->in_table.tok >= 0) {
                Source dummy = SOURCE_INIT;
                size_t count;
                if (!sql_index_table_function(indexed_lower(r->a, e->in_table.text), &count))
                    table_source(r, sc, e->in_db, e->in_table, NO_NAME, &dummy, true);
            }
            break;
        default: break;
    }
    exprs(r, e->args, sc, ctx == ORDER_BY ? NORMAL : ctx);
    if (e->select) select_query(r, e->select, sc, NULL, NULL, NULL);
}
static void with_clause(Resolver *r, const SqlWith *w, Scope *sc) {
    for (size_t i = 0; i < w->ctes.len; i++) {
        const SqlCte *cte = &w->ctes.items[i];
        size_t ci = r->ctes.len;
        SqlName n = cte->name;
        if (!sql_index_declare_cte(&sc->ctes, &sc->cte_order, n.text, ci))
            diag(r, n.tok, n.tok, 1, "duplicate-cte",
                 indexed_concat(r->a, SV_LIT("duplicate WITH table name: "), n.text));
        CteInfo info = {.name = n.text, .tok = n.tok, .known = cte->columns.len != 0};
        info.target = local_target(r, SQL_IDX_CTE, "cte", n, SV_LIT(""), NULL);
        occ(r, n.tok, info.target, true, false);
        for (size_t j = 0; j < cte->columns.len; j++) {
            SqlName cn = cte->columns.items[j];
            Col c = col_new(r, cn.text);
            c.target = local_target(r, SQL_IDX_CTE_COLUMN, "ctecol", cn, n.text, NULL);
            occ(r, cn.tok, c.target, true, false);
            arena_push(r->a, &info.cols, c);
        }
        arena_push(r->a, &r->ctes, info);
        size_t before = sql_index_cte_reference_snapshot(&r->ctes.items[ci].refs);
        Cols result = {0};
        bool known = true;
        Tokens tokens = {0};
        select_query(r, cte->select, sc, &result, &known, &tokens);
        CteInfo *now = &r->ctes.items[ci];
        sql_index_cte_reference_restore(&now->refs, before);
        if (!cte->columns.len) {
            for (size_t j = 0; j < result.len; j++) {
                Col c = result.items[j];
                int tok = j < tokens.len ? tokens.items[j] : -1;
                if (tok >= 0)
                    c.target = local_target(r, SQL_IDX_CTE_COLUMN, "ctecol", (SqlName){tok, c.name}, n.text, NULL);
                arena_push(r->a, &now->cols, c);
            }
            now->known = known;
        } else if (known && result.len != cte->columns.len) {
            Str msg = {0};
            sql_index_cte_width_message(&msg, n.text, result.len, cte->columns.len);
            now->count_problem = indexed_take(r->a, &msg);
        }
        IndexedStrings *cols = &r->x->targets.items[now->target].columns;
        for (size_t j = 0; j < now->cols.len; j++)
            arena_push(r->a, cols, now->cols.items[j].name);
    }
}
static void finish_with(Resolver *r, Scope *sc) {
    for (size_t i = 0; i < sc->cte_order.len; i++) {
        const CteInfo *info = &r->ctes.items[sc->cte_order.items[i]];
        if (sql_index_cte_unused(&info->refs))
            diag(r, info->tok, info->tok, 2, "unused-cte",
                 indexed_concat(r->a, SV_LIT("CTE "), info->name, SV_LIT(" is never used")));
        else if (info->count_problem.len)
            diag(r, info->tok, info->tok, 1, "cte-column-count", info->count_problem);
    }
}
static SqlResolveColumn *resolve_columns(Resolver *r, Cols cols) {
    SqlResolveColumn *out = arena_calloc(r->a, cols.len, sizeof(*out));
    for (size_t i = 0; i < cols.len; i++)
        out[i] = (SqlResolveColumn){cols.items[i].lname, cols.items[i].target};
    return out;
}
static void merge_join(Resolver *r, const SqlFromItem *f, Scope *sc, Source *src) {
    SqlSchemaNames left;
    sql_schema_names_init(&left);
    bool known = true;
    for (size_t i = 0; i < sc->sources.len; i++) {
        const Source *s = &sc->sources.items[i];
        known &= s->known;
        for (size_t j = 0; j < s->cols.len; j++)
            sql_schema_names_add(&left, s->cols.items[j].lname, 0);
    }
    src->merged = arena_alloc(r->a, sizeof(*src->merged));
    sql_schema_names_init(src->merged);
    arena_push(r->a, &r->merged, src->merged);
    SqlResolveColumn *right = resolve_columns(r, src->cols);
    if (f->natural) sql_index_join_natural(right, src->cols.len, &left, src->merged);
    SqlJoinTargets targets = {0};
    for (size_t i = 0; i < f->using_cols.len; i++) {
        SqlName n = f->using_cols.items[i];
        bool missing =
            sql_index_join_using(right, src->cols.len, &left, src->merged, n.text, known, src->known, &targets);
        for (size_t j = 0; j < targets.len; j++)
            occ(r, n.tok, targets.items[j], false, false);
        if (missing)
            diag(r, n.tok, n.tok, severity(r), "unknown-column",
                 indexed_concat(r->a, SV_LIT("cannot join using column "), n.text,
                                SV_LIT(" - column not present in both tables")));
    }
    array_free(&targets);
    sql_schema_names_free(&left);
}
static void from_items(Resolver *r, SqlFromItemList items, Scope *sc, Scope *outer) {
    for (size_t i = 0; i < items.len; i++) {
        const SqlFromItem *f = &items.items[i];
        Source src = SOURCE_INIT;
        SqlName name = f->alias.tok >= 0 ? f->alias : f->name;
        switch (f->kind) {
            case SQL_FROM_KIND_TABLE: table_source(r, sc, f->db, f->name, f->alias, &src, true); break;
            case SQL_FROM_KIND_TABLE_FUNC: {
                src.table = f->name.text;
                src.display = name.text;
                src.name = indexed_lower(r->a, name.text);
                src.rowid = false;
                size_t count;
                const char *const *cols = sql_index_table_function(f->name.text, &count);
                if (cols)
                    for (size_t j = 0; j < count; j++)
                        arena_push(r->a, &src.cols, col_new(r, sv_from_cstr(cols[j])));
                else {
                    src.known = false;
                    const SqlLspObject *o = find_object(r, f->name.text);
                    if (o) src = object_source(r, o, f->alias, f->name.tok);
                }
                if (f->alias.tok >= 0 && src.qual_target < 0)
                    src.qual_target = alias_target(r, f->alias, f->name.text, &src);
                exprs(r, f->args, outer ? outer : sc, NORMAL);
                break;
            }
            case SQL_FROM_KIND_SUBQUERY:
                select_query(r, f->select, sc->parent, &src.cols, &src.known, NULL);
                src.rowid = false;
                src.display = f->alias.text;
                src.name = indexed_lower(r->a, src.display);
                if (f->alias.tok >= 0) src.qual_target = alias_target(r, f->alias, SV_LIT("(subquery)"), &src);
                break;
            case SQL_FROM_KIND_GROUP: from_items(r, f->group, sc, outer); continue;
        }
        if (sc->sources.len && (f->natural || f->using_cols.len)) merge_join(r, f, sc, &src);
        for (size_t j = 0; j < sc->sources.len; j++) {
            if (src.name.len && sv_eq(sc->sources.items[j].name, src.name)) {
                diag(r, name.tok, name.tok, 2, "duplicate-alias",
                     indexed_concat(r->a, SV_LIT("the FROM clause names "), src.display,
                                    SV_LIT(" twice: qualified references are ambiguous")));
                break;
            }
        }
        arena_push(r->a, &sc->sources, src);
    }
    for (size_t i = 0; i < items.len; i++)
        expr(r, items.items[i].on, sc, NORMAL);
}
static void expand_star(Resolver *r, const SqlResultCol *rc, Scope *sc, Cols *out, bool *known, Tokens *toks) {
    bool matched = false;
    SqlName n = rc->star_table;
    for (size_t i = 0; i < sc->sources.len; i++) {
        const Source *s = &sc->sources.items[i];
        if (n.tok >= 0 && !sv_eq_ignore_ascii_case(n.text, s->name)) continue;
        if (n.tok >= 0) occ(r, n.tok, s->qual_target, false, false);
        matched = true;
        *known &= s->known;
        for (size_t j = 0; j < s->cols.len; j++) {
            Col c = s->cols.items[j];
            if (!c.star || (n.tok < 0 && s->merged && strmap_has(&s->merged->indices, c.lname))) continue;
            arena_push(r->a, out, c);
            arena_push(r->a, toks, -1);
        }
    }
    if (n.tok >= 0 && !matched && all_known(sc) && sc->sources.len)
        diag(r, n.tok, n.tok, severity(r), "unknown-table", indexed_concat(r->a, SV_LIT("no such table: "), n.text));
    if (n.tok < 0 && !sc->sources.len)
        diag(r, rc->first, rc->first, 1, "star-without-from", SV_LIT("no tables specified"));
}
static bool has_column(Cols cols, StrView name) {
    for (size_t i = 0; i < cols.len; i++)
        if (sv_eq_ignore_ascii_case(cols.items[i].name, name)) return true;
    return false;
}
static void core_query(Resolver *r, const SqlCore *core, Scope *outer, Cols *out, bool *known, Tokens *toks,
                       bool compound, Cols first_cols) {
    Scope sc;
    scope_init(&sc, outer);
    *known = true;
    if (core->is_values) {
        SqlResultWidth first = {0};
        for (size_t i = 0; i < core->rows.len; i++) {
            SqlExprList row = core->rows.items[i];
            exprs(r, row, &sc, NORMAL);
            if (sql_index_width_mismatch(&first, row.len, true))
                diag(r, row.items[0]->first, row.items[row.len - 1]->last, 1, "values-count",
                     SV_LIT("all VALUES must have the same number of terms"));
        }
        for (size_t i = 0; i < first.count; i++) {
            Str name = {0};
            str_appendf(&name, "column%zu", i + 1);
            arena_push(r->a, out, col_new(r, indexed_take(r->a, &name)));
            arena_push(r->a, toks, -1);
        }
        scope_free(&sc);
        return;
    }
    from_items(r, core->from, &sc, outer);
    for (size_t i = 0; i < core->windows.len; i++) {
        SqlName n = core->windows.items[i].name;
        int id = local_target(r, SQL_IDX_WINDOW, "win", n, SV_LIT(""), NULL);
        occ(r, n.tok, id, true, false);
        sql_schema_names_add(&sc.windows, n.text, (size_t)id);
    }
    for (size_t i = 0; i < core->windows.len; i++)
        window(r, &core->windows.items[i].spec, &sc);
    for (size_t i = 0; i < core->cols.len; i++) {
        const SqlResultCol *rc = &core->cols.items[i];
        if (rc->star) {
            expand_star(r, rc, &sc, out, known, toks);
            continue;
        }
        expr(r, rc->expr, &sc, NORMAL);
        Col c = col_new(r, sql_result_name(&r->x->parse, rc).name);
        int tok = -1;
        if (rc->expr && rc->expr->kind == SQL_EXPR_COLUMN) {
            tok = rc->expr->column.tok;
            for (size_t j = 0; j < r->x->occs.len; j++) {
                SqlIdxOcc o = r->x->occs.items[j];
                if (o.tok == tok) {
                    c.target = o.target;
                    c.type = r->x->targets.items[o.target].type;
                }
            }
        }
        if (rc->alias.tok >= 0) {
            tok = rc->alias.tok;
            c.target = local_target(r, SQL_IDX_RESULT_ALIAS, "ralias", rc->alias, SV_LIT(""), NULL);
            occ(r, tok, c.target, true, false);
            sql_schema_names_add(&sc.aliases, rc->alias.text, (size_t)c.target);
        }
        arena_push(r->a, out, c);
        arena_push(r->a, toks, tok);
    }
    expr(r, core->where, &sc, WHERE);
    no_aggregates(r, core->where, "WHERE", &sc);
    exprs(r, core->group, &sc, ORDER_BY);
    expr(r, core->having, &sc, ORDER_BY);
    for (size_t i = 0; i < core->order.len; i++) {
        const SqlExpr *e = core->order.items[i].expr;
        if (compound && e && e->kind == SQL_EXPR_COLUMN && e->table.tok < 0 &&
            (has_column(*out, e->column.text) || has_column(first_cols, e->column.text)))
            continue;
        expr(r, e, &sc, ORDER_BY);
    }
    expr(r, core->limit, &sc, NORMAL);
    expr(r, core->offset, &sc, NORMAL);
    scope_free(&sc);
}
static void select_query(Resolver *r, const SqlSelect *sel, Scope *outer, Cols *out, bool *known, Tokens *toks) {
    Scope ws;
    if (sel->with) {
        scope_init(&ws, outer);
        with_clause(r, sel->with, &ws);
        outer = &ws;
    }
    SqlResultWidth first = {0};
    Cols first_cols = {0};
    for (size_t i = 0; i < sel->cores.len; i++) {
        const SqlCore *core = &sel->cores.items[i];
        Cols cols = {0};
        bool k;
        Tokens tokens = {0};
        core_query(r, core, outer, &cols, &k, &tokens, sel->cores.len > 1, first_cols);
        bool mismatch = sql_index_width_mismatch(&first, cols.len, k);
        if (!i) {
            first_cols = cols;
            if (out) *out = cols;
            if (known) *known = k;
            if (toks) *toks = tokens;
        } else if (mismatch && core->compound_op >= 0) {
            int op = core->compound_op;
            Str upper = {0};
            sql_upper(&upper, sql_token_text(&r->x->parse, op));
            diag(r, op, op, 1, "compound-column-count",
                 indexed_concat(r->a, SV_LIT("SELECTs to the left and right of "), indexed_take(r->a, &upper),
                                SV_LIT(" do not have the same number of result columns")));
        }
    }
    if (sel->with) {
        finish_with(r, &ws);
        scope_free(&ws);
    }
}
static void write_targets(Resolver *r, SqlNames names, const Source *t, bool known, const StrView *table) {
    if (!names.len) return;
    SqlResolveColumn *cols = resolve_columns(r, t->cols);
    SqlJoinTargets matches = {0};
    for (size_t i = 0; i < names.len; i++) {
        SqlName n = names.items[i];
        bool missing = sql_index_write_targets(cols, t->cols.len, indexed_lower(r->a, n.text), known, &matches);
        for (size_t j = 0; j < matches.len; j++)
            occ(r, n.tok, matches.items[j], false, true);
        if (missing) {
            StrView msg = table
                              ? indexed_concat(r->a, SV_LIT("table "), *table, SV_LIT(" has no column named "), n.text)
                              : indexed_concat(r->a, SV_LIT("no such column: "), n.text);
            diag(r, n.tok, n.tok, severity(r), "unknown-column", msg);
        }
    }
    array_free(&matches);
}
static void references(Resolver *r, SqlName table, SqlNames names) {
    if (table.tok < 0) return;
    const SqlLspObject *o = find_object(r, table.text);
    if (!o) return;
    occ(r, table.tok, object_target(r, o), false, false);
    for (size_t i = 0; i < names.len; i++)
        for (size_t j = 0; j < o->columns.len; j++) {
            SqlName n = names.items[i];
            if (sv_eq_ignore_ascii_case(n.text, o->columns.items[j].name))
                occ(r, n.tok, column_target(r, o, (int)j), false, false);
        }
}
static void matching_columns(Resolver *r, Source *t, SqlName name, bool quote) {
    SqlJoinTargets matches = {0};
    sql_index_matching_columns(resolve_columns(r, t->cols), t->cols.len, name.text, &matches);
    for (size_t i = 0; i < matches.len; i++)
        occ(r, name.tok, matches.items[i], false, false);
    if (!matches.len && t->known && t->cols.len) {
        StrView q = quote ? SV_LIT("\"") : SV_LIT("");
        diag(r, name.tok, name.tok, severity(r), "unknown-column",
             indexed_concat(r->a, SV_LIT("no such column: "), q, name.text, q));
    }
    array_free(&matches);
}
static const SqlSchemaColumnFields *column_fields(const void *context, size_t i) {
    return &((const SqlLspObject *)context)->columns.items[i].fields;
}
static Source renamed(Source s, const char *name) {
    s.display = s.name = sv_from_cstr(name);
    s.merged = NULL;
    return s;
}
static void set_values(Resolver *r, Scope *sc, SqlSetItemList set, const Source *t) {
    for (size_t i = 0; i < set.len; i++) {
        const SqlSetItem *item = &set.items[i];
        write_targets(r, item->cols, t, t->known && t->table.len, NULL);
        expr(r, item->value, sc, NORMAL);
    }
}
static void insert(Resolver *r, const SqlStmt *st, Scope *sc, Source t, bool found) {
    const SqlLspObject *o = found ? find_object(r, st->name.text) : NULL;
    write_targets(r, st->columns, &t, t.known && found, &st->name.text);
    if (st->select) {
        Cols cols = {0};
        bool known = true;
        select_query(r, st->select, sc->parent, &cols, &known, NULL);
        const SqlCore *first = &st->select->cores.items[0];
        int want = -1;
        if (st->columns.len)
            want = (int)st->columns.len;
        else if (t.known && found)
            want = sql_index_insertable(o ? &o->fields : NULL, o && !o->origin.len, r->first,
                                        o ? o->columns.len : t.cols.len, o, column_fields);
        Str msg = {0};
        if (sql_index_insert_count(&msg, st->name.text, want, cols.len, known, st->select->cores.len,
                                   st->columns.len != 0)) {
            int at = first->first, to = at;
            if (first->is_values && first->rows.len) {
                SqlExprList row = first->rows.items[0];
                at = row.items[0]->first;
                to = row.items[row.len - 1]->last;
            }
            diag(r, at, to, 1, "insert-count", indexed_take(r->a, &msg));
        }
        str_free(&msg);
    }
    for (size_t i = 0; i < st->upserts.len; i++) {
        const SqlUpsert *up = &st->upserts.items[i];
        Scope us;
        scope_init(&us, sc->parent);
        arena_push(r->a, &us.sources, t);
        order_terms(r, up->target, &us, NORMAL);
        expr(r, up->target_where, &us, NORMAL);
        arena_push(r->a, &us.sources, renamed(t, "excluded"));
        set_values(r, &us, up->set, &t);
        expr(r, up->where, &us, NORMAL);
        scope_free(&us);
    }
}
static void modify(Resolver *r, const SqlStmt *st, Scope *sc) {
    Source t = SOURCE_INIT;
    bool found = table_source(r, sc, st->db, st->name, st->alias, &t, true);
    arena_push(r->a, &sc->sources, t);
    if (st->kind == SQL_STMT_INSERT)
        insert(r, st, sc, t, found);
    else {
        if (st->kind == SQL_STMT_UPDATE) {
            from_items(r, st->from, sc, sc->parent);
            set_values(r, sc, st->set, &t);
        }
        expr(r, st->where, sc, WHERE);
        no_aggregates(r, st->where, "WHERE", sc);
    }
    for (size_t i = 0; i < st->returning.len; i++)
        expr(r, st->returning.items[i].expr, sc, NORMAL);
    order_terms(r, st->order, sc, NORMAL);
    expr(r, st->limit, sc, NORMAL);
}
static void table_definition(Resolver *r, const SqlStmt *st, const SqlLspObject *o) {
    Source self = object_source(r, o, NO_NAME, -1);
    SqlSchemaNames seen;
    sql_schema_names_init(&seen);
    for (size_t i = 0; i < st->coldefs.len; i++) {
        SqlName n = st->coldefs.items[i].name;
        StrView l = indexed_lower(r->a, n.text);
        if (!sql_schema_names_add(&seen, l, 0))
            diag(r, n.tok, n.tok, 1, "duplicate-column",
                 indexed_concat(r->a, SV_LIT("duplicate column name: "), n.text));
        for (size_t j = 0; j < self.cols.len; j++) {
            Col c = self.cols.items[j];
            if (sv_eq(c.lname, l) && c.target >= 0 && r->x->targets.items[c.target].decl_tok == n.tok)
                occ(r, n.tok, c.target, true, false);
        }
    }
    sql_schema_names_free(&seen);
    Scope ts;
    scope_init(&ts, NULL);
    ts.ddl = true;
    arena_push(r->a, &ts.sources, self);
    for (size_t i = 0; i < st->coldefs.len; i++) {
        const SqlColumnDef *c = &st->coldefs.items[i];
        exprs(r, c->exprs, &ts, NORMAL);
        references(r, c->ref_table, c->ref_cols);
    }
    for (size_t i = 0; i < st->constraints.len; i++) {
        const SqlTableConstraint *c = &st->constraints.items[i];
        order_terms(r, c->terms, &ts, NORMAL);
        expr(r, c->check, &ts, NORMAL);
        for (size_t j = 0; j < c->cols.len; j++)
            for (size_t k = 0; k < self.cols.len; k++) {
                SqlName n = c->cols.items[j];
                Col col = self.cols.items[k];
                if (sv_eq_ignore_ascii_case(n.text, col.lname)) occ(r, n.tok, col.target, false, false);
            }
        references(r, c->ref_table, c->ref_cols);
    }
    scope_free(&ts);
}
static void create(Resolver *r, const SqlStmt *st, Scope *sc) {
    const SqlLspObject *o = find_object(r, st->name.text);
    if (o && !o->origin.len) {
        occ(r, st->name.tok, object_target(r, o), true, false);
        if (st->kind == SQL_STMT_CREATE_TABLE) table_definition(r, st, o);
        if (st->kind == SQL_STMT_CREATE_VIEW || st->kind == SQL_STMT_CREATE_VIRTUAL_TABLE) {
            for (size_t i = 0; i < o->columns.len; i++) {
                int tok = o->columns.items[i].fields.decl_tok;
                if (tok >= 0)
                    occ(r, tok, column_target(r, o, (int)i),
                        st->kind == SQL_STMT_CREATE_VIRTUAL_TABLE || st->columns.len, false);
            }
        }
    }
    if (st->kind == SQL_STMT_CREATE_VIEW) {
        Cols cols = {0};
        bool known = true;
        if (st->select) select_query(r, st->select, sc->parent, &cols, &known, NULL);
        Str msg = {0};
        if (sql_index_view_width(&msg, st->name.text, st->columns.len, cols.len, known))
            diag(r, st->name.tok, st->name.tok, 1, "view-column-count", indexed_take(r->a, &msg));
        str_free(&msg);
    } else if (st->kind == SQL_STMT_CREATE_INDEX || st->kind == SQL_STMT_CREATE_TRIGGER) {
        bool trigger = st->kind == SQL_STMT_CREATE_TRIGGER;
        Source t = SOURCE_INIT;
        table_source(r, sc, trigger ? st->on_db : NO_NAME, st->on_table, NO_NAME, &t, true);
        Scope ts;
        scope_init(&ts, trigger ? sc->parent : NULL);
        ts.ddl = true;
        if (trigger) {
            for (size_t i = 0; i < st->columns.len; i++)
                matching_columns(r, &t, st->columns.items[i], false);
            arena_push(r->a, &ts.sources, renamed(t, "new"));
            arena_push(r->a, &ts.sources, renamed(t, "old"));
            expr(r, st->when, &ts, NORMAL);
            for (size_t i = 0; i < st->body.len; i++)
                statement(r, &st->body.items[i], &ts);
        } else {
            arena_push(r->a, &ts.sources, t);
            order_terms(r, st->index_terms, &ts, NORMAL);
            expr(r, st->where, &ts, NORMAL);
        }
        scope_free(&ts);
    } else if (st->select)
        select_query(r, st->select, sc->parent, NULL, NULL, NULL);
}
static void statement(Resolver *r, const SqlStmt *st, Scope *outer) {
    Scope sc, ws;
    if (st->with) {
        scope_init(&ws, outer);
        with_clause(r, st->with, &ws);
        outer = &ws;
    }
    scope_init(&sc, outer);
    SqlName n = st->name;
    switch (st->kind) {
        case SQL_STMT_SELECT:
            if (st->select) select_query(r, st->select, outer, NULL, NULL, NULL);
            break;
        case SQL_STMT_INSERT:
        case SQL_STMT_UPDATE:
        case SQL_STMT_DELETE: modify(r, st, &sc); break;
        case SQL_STMT_CREATE_TABLE:
        case SQL_STMT_CREATE_VIEW:
        case SQL_STMT_CREATE_VIRTUAL_TABLE:
        case SQL_STMT_CREATE_INDEX:
        case SQL_STMT_CREATE_TRIGGER: create(r, st, &sc); break;
        case SQL_STMT_DROP_TABLE:
        case SQL_STMT_DROP_VIEW:
        case SQL_STMT_DROP_INDEX:
        case SQL_STMT_DROP_TRIGGER: {
            const SqlLspObject *o = find_object(r, n.text);
            if (o)
                occ(r, n.tok, object_target(r, o), false, false);
            else if (!st->if_exists && r->database_loaded && st->db.tok < 0) {
                StrView what = sv_from_cstr(sql_index_drop_object_label(st->kind));
                diag(r, n.tok, n.tok, 1, "unknown-table",
                     indexed_concat(r->a, SV_LIT("no such "), what, SV_LIT(": "), n.text));
            }
            break;
        }
        case SQL_STMT_ALTER_TABLE: {
            Source t = SOURCE_INIT;
            table_source(r, &sc, st->db, n, NO_NAME, &t, true);
            if (st->column.tok >= 0 && sql_index_alter_references_column(st->alter))
                matching_columns(r, &t, st->column, true);
            if (st->alter == SQL_ALTER_KIND_ADD_COLUMN && st->add_column) {
                const SqlLspObject *o = find_object(r, n.text);
                int tok = st->add_column->name.tok;
                if (o && !o->origin.len)
                    for (size_t i = 0; i < o->columns.len; i++)
                        if (o->columns.items[i].fields.decl_tok == tok)
                            occ(r, tok, column_target(r, o, (int)i), true, false);
            }
            break;
        }
        case SQL_STMT_PRAGMA:
            if (n.tok >= 0 && !sql_vocab_find_pragma(indexed_lower(r->a, n.text)))
                diag(r, n.tok, n.tok, 2, "unknown-pragma",
                     indexed_concat(r->a, SV_LIT("unknown pragma: "), n.text, SV_LIT(" (SQLite ignores it)")));
            if (st->value_first >= 0 && st->value_first == st->value_last && sql_index_pragma_table_argument(n.text)) {
                Str value = {0};
                sql_dequote(&value, sql_token_text(&r->x->parse, st->value_first));
                const SqlLspObject *o = find_object(r, str_view(&value));
                str_free(&value);
                if (o) occ(r, st->value_first, object_target(r, o), false, false);
            }
            break;
        default: break;
    }
    scope_free(&sc);
    if (st->with) {
        finish_with(r, &ws);
        scope_free(&ws);
    }
}
void sql_build_index(SqlIndex *x, StrView text, const SqlLspContext *ctx) {
    Str blank = sql_blank_commands(text);
    *x = (SqlIndex){.parse = sql_parse_script(str_view(&blank))};
    str_free(&blank);
    sql_build_line_index(x->parse.text, &x->lines);
    x->local = sql_objects_of(x, SV_LIT(""), SV_LIT(""));
    Resolver r = {
        .x = x, .a = &x->parse.arena, .database_loaded = ctx->database_loaded, .schema_known = ctx->database_loaded};
    sql_schema_lookup_init(&r.schema);
    strmap_init(&r.keyed, sizeof(int));
    const SqlLspObjects *lists[] = {&x->local, &ctx->database, &ctx->workspace};
    for (size_t i = 0; i < 3; i++)
        for (size_t j = 0; j < lists[i]->len; j++) {
            const SqlLspObject *o = &lists[i]->items[j];
            sql_schema_lookup_add(&r.schema, o->name, o, o->fields.kind == SQL_SCHEMA_VIRTUAL_TABLE);
            if (!i && sql_schema_kind_supplies_tables(o->fields.kind)) r.schema_known = true;
        }
    for (size_t i = 0; i < x->parse.stmts.len; i++) {
        const SqlStmt *st = &x->parse.stmts.items[i];
        if (st->broken) continue;
        r.first = st->first;
        statement(&r, st, NULL);
    }
    for (size_t i = 0; i < r.merged.len; i++)
        sql_schema_names_free(r.merged.items[i]);
    strmap_free(&r.keyed);
    sql_schema_lookup_free(&r.schema);
}
void sql_free_index(SqlIndex *x) {
    sql_index_calls_free(&x->calls);
    array_free(&x->occs);
    array_free(&x->lines);
    sql_parse_free(&x->parse);
    *x = (SqlIndex){0};
}
