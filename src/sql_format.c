// mep's SQL formatter: see sql_format.h.
//
// A writer over the token stream of sql_parse.h's parse. Every token goes out
// through one cursor (next_) in order, so nothing can be dropped or
// reordered; the layout only decides where the line breaks and the spaces
// go. The parse supplies the structure the token stream alone does not
// show: where each statement, CREATE TABLE column definition and trigger
// body statement begins and ends, and which keyword tokens are really
// names (a column called `key`, the replace() function) and so keep the
// case they were written in.
#include "sql_format.h"
#include "sql_format_core.h"
#include "sql_parse.h"
static void name(SqlName n, bool *out) {
    if (n.tok >= 0) out[n.tok] = true;
}

static void select_names(const SqlSelect *s, bool *out);

static void expr_names(const SqlExpr *e, bool *out) {
    if (!e) return;
    name(e->db, out);
    name(e->table, out);
    name(e->column, out);
    name(e->func, out);
    name(e->in_db, out);
    name(e->in_table, out);
    name(e->over_name, out);
    name(e->collation, out);
    for (size_t i_a = 0; i_a < e->args.len; i_a++) {
        const SqlExpr *a = e->args.items[i_a];
        expr_names(a, out);
    }
    for (size_t i_o = 0; i_o < e->order.len; i_o++) {
        SqlOrderTerm o = e->order.items[i_o];
        expr_names(o.expr, out);
    }
    expr_names(e->filter, out);
    if (e->over) {
        name(e->over->base, out);
        for (size_t i_a = 0; i_a < e->over->partition.len; i_a++) {
            const SqlExpr *a = e->over->partition.items[i_a];
            expr_names(a, out);
        }
        for (size_t i_o = 0; i_o < e->over->order.len; i_o++) {
            SqlOrderTerm o = e->over->order.items[i_o];
            expr_names(o.expr, out);
        }
        for (size_t i_a = 0; i_a < e->over->frame.len; i_a++) {
            const SqlExpr *a = e->over->frame.items[i_a];
            expr_names(a, out);
        }
    }
    if (e->select) select_names(e->select, out);
}

static void from_names(SqlFromItemList items, bool *out) {
    for (size_t i_f = 0; i_f < items.len; i_f++) {
        SqlFromItem f = items.items[i_f];
        name(f.db, out);
        name(f.name, out);
        name(f.alias, out);
        name(f.indexed, out);
        for (size_t i_u = 0; i_u < f.using_cols.len; i_u++) {
            SqlName u = f.using_cols.items[i_u];
            name(u, out);
        }
        for (size_t i_a = 0; i_a < f.args.len; i_a++) {
            const SqlExpr *a = f.args.items[i_a];
            expr_names(a, out);
        }
        if (f.select) select_names(f.select, out);
        from_names(f.group, out);
        expr_names(f.on, out);
    }
}

static void with_names(const SqlWith *w, bool *out) {
    if (!w) return;
    for (size_t i_c = 0; i_c < w->ctes.len; i_c++) {
        SqlCte c = w->ctes.items[i_c];
        name(c.name, out);
        for (size_t i_n = 0; i_n < c.columns.len; i_n++) {
            SqlName n = c.columns.items[i_n];
            name(n, out);
        }
        if (c.select) select_names(c.select, out);
    }
}

static void select_names(const SqlSelect *s, bool *out) {
    with_names(s->with, out);
    for (size_t i_c = 0; i_c < s->cores.len; i_c++) {
        SqlCore c = s->cores.items[i_c];
        for (size_t i_row = 0; i_row < c.rows.len; i_row++) {
            SqlExprList row = c.rows.items[i_row];
            for (size_t i_e = 0; i_e < row.len; i_e++) {
                const SqlExpr *e = row.items[i_e];
                expr_names(e, out);
            }
        }
        for (size_t i_r = 0; i_r < c.cols.len; i_r++) {
            SqlResultCol r = c.cols.items[i_r];
            expr_names(r.expr, out);
            name(r.alias, out);
            name(r.star_table, out);
        }
        from_names(c.from, out);
        expr_names(c.where, out);
        for (size_t i_e = 0; i_e < c.group.len; i_e++) {
            const SqlExpr *e = c.group.items[i_e];
            expr_names(e, out);
        }
        expr_names(c.having, out);
        for (size_t i_w = 0; i_w < c.windows.len; i_w++) {
            SqlWindowDef w = c.windows.items[i_w];
            name(w.name, out);
            name(w.spec.base, out);
            for (size_t i_a = 0; i_a < w.spec.partition.len; i_a++) {
                const SqlExpr *a = w.spec.partition.items[i_a];
                expr_names(a, out);
            }
            for (size_t i_o = 0; i_o < w.spec.order.len; i_o++) {
                SqlOrderTerm o = w.spec.order.items[i_o];
                expr_names(o.expr, out);
            }
            for (size_t i_a = 0; i_a < w.spec.frame.len; i_a++) {
                const SqlExpr *a = w.spec.frame.items[i_a];
                expr_names(a, out);
            }
        }
        for (size_t i_o = 0; i_o < c.order.len; i_o++) {
            SqlOrderTerm o = c.order.items[i_o];
            expr_names(o.expr, out);
        }
        expr_names(c.limit, out);
        expr_names(c.offset, out);
    }
}

static void stmt_names(const SqlStmt *st, bool *out) {
    with_names(st->with, out);
    if (st->select) select_names(st->select, out);
    name(st->db, out);
    name(st->name, out);
    name(st->alias, out);
    for (size_t i_n = 0; i_n < st->columns.len; i_n++) {
        SqlName n = st->columns.items[i_n];
        name(n, out);
    }
    for (size_t i_cd = 0; i_cd < st->coldefs.len; i_cd++) {
        SqlColumnDef cd = st->coldefs.items[i_cd];
        name(cd.name, out);
        for (size_t i_e = 0; i_e < cd.exprs.len; i_e++) {
            const SqlExpr *e = cd.exprs.items[i_e];
            expr_names(e, out);
        }
        name(cd.ref_table, out);
        for (size_t i_n = 0; i_n < cd.ref_cols.len; i_n++) {
            SqlName n = cd.ref_cols.items[i_n];
            name(n, out);
        }
        name(cd.collation, out);
    }
    for (size_t i_tc = 0; i_tc < st->constraints.len; i_tc++) {
        SqlTableConstraint tc = st->constraints.items[i_tc];
        name(tc.name, out);
        for (size_t i_o = 0; i_o < tc.terms.len; i_o++) {
            SqlOrderTerm o = tc.terms.items[i_o];
            expr_names(o.expr, out);
        }
        expr_names(tc.check, out);
        for (size_t i_n = 0; i_n < tc.cols.len; i_n++) {
            SqlName n = tc.cols.items[i_n];
            name(n, out);
        }
        name(tc.ref_table, out);
        for (size_t i_n = 0; i_n < tc.ref_cols.len; i_n++) {
            SqlName n = tc.ref_cols.items[i_n];
            name(n, out);
        }
    }
    for (size_t i_si = 0; i_si < st->set.len; i_si++) {
        SqlSetItem si = st->set.items[i_si];
        for (size_t i_n = 0; i_n < si.cols.len; i_n++) {
            SqlName n = si.cols.items[i_n];
            name(n, out);
        }
        expr_names(si.value, out);
    }
    from_names(st->from, out);
    expr_names(st->where, out);
    for (size_t i_r = 0; i_r < st->returning.len; i_r++) {
        SqlResultCol r = st->returning.items[i_r];
        expr_names(r.expr, out);
        name(r.alias, out);
    }
    for (size_t i_u = 0; i_u < st->upserts.len; i_u++) {
        SqlUpsert u = st->upserts.items[i_u];
        for (size_t i_o = 0; i_o < u.target.len; i_o++) {
            SqlOrderTerm o = u.target.items[i_o];
            expr_names(o.expr, out);
        }
        expr_names(u.target_where, out);
        for (size_t i_si = 0; i_si < u.set.len; i_si++) {
            SqlSetItem si = u.set.items[i_si];
            for (size_t i_n = 0; i_n < si.cols.len; i_n++) {
                SqlName n = si.cols.items[i_n];
                name(n, out);
            }
            expr_names(si.value, out);
        }
        expr_names(u.where, out);
    }
    for (size_t i_o = 0; i_o < st->order.len; i_o++) {
        SqlOrderTerm o = st->order.items[i_o];
        expr_names(o.expr, out);
    }
    expr_names(st->limit, out);
    expr_names(st->offset, out);
    name(st->on_db, out);
    name(st->on_table, out);
    for (size_t i_o = 0; i_o < st->index_terms.len; i_o++) {
        SqlOrderTerm o = st->index_terms.items[i_o];
        expr_names(o.expr, out);
    }
    for (size_t i_b = 0; i_b < st->body.len; i_b++) {
        SqlStmt b = st->body.items[i_b];
        stmt_names(&b, out);
    }
    expr_names(st->when, out);
    name(st->module, out);
    name(st->column, out);
    name(st->new_name, out);
    if (st->add_column) {
        name(st->add_column->name, out);
        for (size_t i_e = 0; i_e < st->add_column->exprs.len; i_e++) {
            const SqlExpr *e = st->add_column->exprs.items[i_e];
            expr_names(e, out);
        }
        name(st->add_column->ref_table, out);
    }
    for (size_t i_e = 0; i_e < st->exprs.len; i_e++) {
        const SqlExpr *e = st->exprs.items[i_e];
        expr_names(e, out);
    }
}

static SqlFormatStatement project(const SqlStmt *st) {
    SqlFormatStatement result = {0};
    result.kind = st->kind;
    result.first = st->first;
    result.last = st->last;
    result.name = st->name.tok;
    result.module = st->module.tok;
    result.begin = st->begin_tok;
    result.explain = st->explain;
    return result;
}

static bool validate(StrView text, Str *error, int *line) {
    SqlParse p = sql_parse_script(text);
    bool ok = !p.errors.len;
    if (!ok && error) {
        SqlSyntaxError e = p.errors.items[0];
        int t = e.tok;
        if (t >= 0 && p.tokens.items[t].type == SQL_TOK_EOF)
            while (t > 0 && (p.tokens.items[t].type == SQL_TOK_EOF || p.tokens.items[t].type == SQL_TOK_COMMENT))
                t--;
        str_append(error, e.message);
        SqlLineStarts lines = {0};
        sql_build_line_index(text, &lines);
        *line = t < 0 ? -1 : sql_line_for_offset(lines.items, lines.len, p.tokens.items[t].start);
        array_free(&lines);
    }
    sql_parse_free(&p);
    return ok;
}
static void render(void *context, StrView text, int indent, int width, Str *out) {
    const SqlFormatOptions *options = context;
    SqlParse p = sql_parse_script(text);
    SqlLineStarts lines = {0};
    sql_build_line_index(text, &lines);
    bool *names = arena_calloc(&p.arena, p.tokens.len, sizeof(bool));
    for (size_t i = 0; i < p.stmts.len; i++)
        stmt_names(&p.stmts.items[i], names);
    SqlFormatToken *tokens = arena_calloc(&p.arena, p.tokens.len, sizeof(*tokens));
    for (size_t i = 0; i < p.tokens.len; i++) {
        SqlLexToken t = p.tokens.items[i];
        tokens[i] =
            (SqlFormatToken){t.type,
                             sql_line_for_offset(lines.items, lines.len, t.start),
                             sql_line_for_offset(lines.items, lines.len, t.start + (t.len > 0 ? t.len - 1 : 0)),
                             t.len,
                             t.start,
                             t.type == SQL_TOK_COMMENT && sv_starts_with(sql_token_text(&p, (int)i), SV_LIT("--")),
                             t.type == SQL_TOK_ID || (t.type >= SQL_TOK_ABORT && names[i])};
    }
    SqlFormatStatement *stmts = arena_calloc(&p.arena, p.stmts.len, sizeof(*stmts));
    for (size_t i = 0; i < p.stmts.len; i++) {
        const SqlStmt *s = &p.stmts.items[i];
        SqlFormatStatement st = project(s);
        st.items = arena_calloc(&p.arena, s->coldefs.len + s->constraints.len, sizeof(*st.items));
        for (size_t j = 0; j < s->coldefs.len; j++) {
            const SqlColumnDef *c = &s->coldefs.items[j];
            st.items[st.item_count++] =
                (SqlFormatTableItem){c->first >= 0 ? c->first : c->name.tok, c->last >= 0 ? c->last : c->name.tok,
                                     c->name.tok, c->type_last};
        }
        for (size_t j = 0; j < s->constraints.len; j++) {
            const SqlTableConstraint *c = &s->constraints.items[j];
            st.items[st.item_count++] = (SqlFormatTableItem){c->first, c->last, -1, -1};
        }
        SqlFormatStatement *body = arena_calloc(&p.arena, s->body.len, sizeof(*body));
        for (size_t j = 0; j < s->body.len; j++)
            body[j] = project(&s->body.items[j]);
        st.body = body;
        st.body_count = s->body.len;
        stmts[i] = st;
    }
    sql_format_render(out, p.text, tokens, p.tokens.len, p.chunks.items, p.chunks.len, stmts, p.stmts.len, indent,
                      width, options->use_tabs, options->upper_keywords);
    array_free(&lines);
    sql_parse_free(&p);
}
SqlFormatResult sql_format(StrView text, SqlFormatOptions options) {
    SqlFormatScriptOps ops = {&options, sql_settled, validate, render};
    SqlFormatResult r = {.error_line = -1};
    r.ok = sql_format_script(text, options.indent_width, options.width, &ops, &r.text, &r.error, &r.error_line);
    return r;
}
void sql_format_result_free(SqlFormatResult *r) {
    str_free(&r->text);
    str_free(&r->error);
    *r = (SqlFormatResult){0};
}
