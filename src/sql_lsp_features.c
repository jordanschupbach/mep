#include "sql_lsp.h"
#include "sql_format.h"
#include "sql_lsp_vocab.h"

void sql_request_init(SqlRequest *d, StrView text) {
    *d = (SqlRequest){.text = text};
    d->lines = indexed_lines(&d->arena, text);
}
void sql_request_free(SqlRequest *d) {
    if (d->indexed) sql_free_index(&d->index);
    arena_free(&d->arena);
    *d = (SqlRequest){0};
}
SqlIndex *sql_request_index(SqlRequest *d) {
    if (!d->indexed) {
        sql_build_index(&d->index, d->text, &d->ctx);
        d->indexed = true;
    }
    return &d->index;
}
int sql_offset(const SqlIndex *x, int line, int col) {
    return sql_line_offset(x->lines.items, x->lines.len, (int)x->parse.text.len, line, col);
}
StrView sql_quote(Arena *a, StrView name) {
    Str text = {0};
    sql_index_quote_name(&text, name);
    return indexed_take(a, &text);
}
StrView sql_dequoted(Arena *a, StrView name) {
    Str text = {0};
    sql_dequote(&text, name);
    return indexed_take(a, &text);
}
SqlLspObjects sql_all_objects(SqlRequest *d) {
    SqlLspObjects out = {0};
    StrMap seen;
    strmap_init(&seen, 1);
    const SqlLspObjects *lists[] = {&sql_request_index(d)->local, &d->ctx.database, &d->ctx.workspace};
    for (size_t i = 0; i < 3; i++)
        for (size_t j = 0; j < lists[i]->len; j++) {
            SqlLspObject o = lists[i]->items[j];
            bool added;
            strmap_put(&seen, indexed_lower(&d->arena, o.name), &added);
            if (added || !i) arena_push(&d->arena, &out, o);
        }
    strmap_free(&seen);
    return out;
}
const char *sql_kind_name(SqlSchemaObjectKind kind) {
    switch (kind) {
        case SQL_SCHEMA_VIEW: return "view";
        case SQL_SCHEMA_INDEX: return "index";
        case SQL_SCHEMA_TRIGGER: return "trigger";
        case SQL_SCHEMA_VIRTUAL_TABLE: return "virtual table";
        default: return "table";
    }
}
static void column_type(Str *out, const SqlLspColumn *c) {
    if (c->type.len) {
        str_push(out, ' ');
        str_append(out, c->type);
    }
    if (c->fields.primary_key) str_append_cstr(out, " PRIMARY KEY");
    if (c->fields.not_null) str_append_cstr(out, " NOT NULL");
}
StrView sql_columns_block(Arena *a, const SqlLspObject *o) {
    Str text = {0};
    for (size_t i = 0; i < o->columns.len; i++) {
        const SqlLspColumn *c = &o->columns.items[i];
        str_append_cstr(&text, "    ");
        str_append(&text, c->name);
        column_type(&text, c);
        str_push(&text, '\n');
    }
    return indexed_take(a, &text);
}
SqlLspDiagnostics sql_diagnostics(SqlRequest *d) {
    SqlIndex *x = sql_request_index(d);
    Arena *a = &d->arena;
    SqlLspDiagnostics all = {0}, out = {0};
    for (size_t i = 0; i < x->parse.errors.len; i++) {
        SqlSyntaxError e = x->parse.errors.items[i];
        int tok = sql_index_diagnostic_token(&x->parse.tokens, e.tok);
        SqlByteRange range = sql_range_of(x, tok);
        if (range.line == range.end_line && range.col == range.end_col) range.end_col++;
        arena_push(
            a, &all,
            ((SqlLspDiagnostic){range, 1, e.syntax ? SV_LIT("syntax-error") : SV_LIT("invalid-clause"), e.message}));
    }
    for (size_t i = 0; i < x->diags.len; i++)
        arena_push(a, &all, x->diags.items[i]);
    if (d->ctx.database_problem.len) {
        SqlDatabaseHeaderView h = sql_index_database_header(d->lines.items, d->lines.len);
        if (h.found) {
            SqlLspDiagnostic problem = {
                {h.line, h.column, h.line, h.end_column},
                3,
                SV_LIT("database-unavailable"),
                indexed_concat(a, d->ctx.database_problem, SV_LIT(": schema checks use the document's own DDL only"))};
            arena_push(a, &all, problem);
        }
    }
    SqlDiagnosticOrder *order = arena_calloc(a, all.len, sizeof(*order));
    for (size_t i = 0; i < all.len; i++) {
        SqlLspDiagnostic item = all.items[i];
        order[i] = (SqlDiagnosticOrder){item.range.line, item.range.col, item.message, i};
    }
    size_t n = sql_index_order_diagnostics(order, all.len);
    for (size_t i = 0; i < n; i++)
        arena_push(a, &out, all.items[order[i].index]);
    return out;
}
static StrView object_hover(Arena *a, const SqlLspObject *o) {
    Str out = {0};
    str_appendf(&out, "**%s** `", sql_kind_name(o->fields.kind));
    str_append(&out, o->name);
    str_push(&out, '`');
    if (o->table.len) {
        str_append_cstr(&out, " on `");
        str_append(&out, o->table);
        str_push(&out, '`');
    }
    if (o->origin.len) {
        str_append_cstr(&out, " (from ");
        str_append(&out, o->origin);
        str_push(&out, ')');
    }
    str_append_cstr(&out, "\n\n");
    if (o->sql.len) {
        str_append_cstr(&out, "```sql\n");
        str_append(&out, o->sql);
        str_append_cstr(&out, "\n```\n");
    } else if (o->columns.len) {
        str_append_cstr(&out, "```\n");
        str_append(&out, sql_columns_block(a, o));
        str_append_cstr(&out, "```\n");
    }
    return indexed_take(a, &out);
}
static StrView target_hover(Arena *a, const SqlIdxTarget *t) {
    Str out = {0};
    switch (t->kind) {
        case SQL_IDX_OBJECT: return object_hover(a, t->object);
        case SQL_IDX_COLUMN: {
            const SqlLspColumn *c = &t->object->columns.items[t->column];
            str_append_cstr(&out, "**column** `");
            str_append(&out, t->table);
            str_push(&out, '.');
            str_append(&out, c->name);
            str_push(&out, '`');
            column_type(&out, c);
            if (t->object->origin.len) {
                str_append_cstr(&out, "\n\nfrom ");
                str_append(&out, t->object->origin);
            }
            break;
        }
        case SQL_IDX_CTE:
        case SQL_IDX_ALIAS:
            str_append_cstr(&out, t->kind == SQL_IDX_CTE ? "**CTE** `" : "**alias** `");
            str_append(&out, t->name);
            str_push(&out, '`');
            if (t->kind == SQL_IDX_ALIAS) {
                str_append_cstr(&out, " for `");
                str_append(&out, t->table);
                str_push(&out, '`');
            }
            for (size_t i = 0; i < t->columns.len; i++) {
                str_append_cstr(&out, i ? ", " : "\n\ncolumns: ");
                str_append(&out, t->columns.items[i]);
            }
            break;
        case SQL_IDX_CTE_COLUMN:
            return indexed_concat(a, SV_LIT("**column** `"), t->name, SV_LIT("` of CTE `"), t->table, SV_LIT("`"));
        case SQL_IDX_RESULT_ALIAS: return indexed_concat(a, SV_LIT("**result column** `"), t->name, SV_LIT("`"));
        case SQL_IDX_WINDOW: return indexed_concat(a, SV_LIT("**window** `"), t->name, SV_LIT("`"));
    }
    return indexed_take(a, &out);
}
static StrView type_hover(Arena *a, const SqlParse *p, SqlTypeSpan span) {
    size_t notes = 0;
    for (size_t i = 0; i < p->stmts.len; i++) {
        const SqlColumnDefList cols = p->stmts.items[i].coldefs;
        for (size_t j = 0; j < cols.len; j++) {
            const SqlColumnDef *c = &cols.items[j];
            if (c->type_first == span.first && c->primary_key && sql_index_type_is_integer(c->type)) notes++;
        }
    }
    Str out = {0};
    sql_index_type_hover(&out, &p->tokens, p->text, span, notes);
    return indexed_take(a, &out);
}
static int skip(const SqlParse *p, int i, int step) {
    while (i >= 0 && (size_t)i < p->tokens.len && p->tokens.items[i].type == SQL_TOK_COMMENT)
        i += step;
    return i;
}
static StrView synopsis(Arena *a, const char *code, const char *doc) {
    return indexed_concat(a, SV_LIT("```sql\n"), sv_from_cstr(code), SV_LIT("\n```\n\n"), sv_from_cstr(doc));
}
static const SqlLspKeywordDoc *keyword(Arena *a, const SqlParse *p, int tok, int prev, int next, StrView w) {
    if (sv_eq_cstr(w, "begin") || sv_eq_cstr(w, "end"))
        for (size_t i = 0; i < p->stmts.len; i++) {
            const SqlStmt *st = &p->stmts.items[i];
            if (tok < st->first || tok > st->last) continue;
            if (st->kind == SQL_STMT_CREATE_TRIGGER) return sql_vocab_find_keyword(SV_LIT("create trigger"));
            if (sv_eq_cstr(w, "end")) {
                int depth = 0;
                for (int j = tok - 1; j >= st->first; j--) {
                    SqlTokenKind type = p->tokens.items[j].type;
                    if (type == SQL_TOK_END)
                        depth++;
                    else if (type == SQL_TOK_CASE && !depth--)
                        return sql_vocab_find_keyword(SV_LIT("case"));
                }
            }
            break;
        }
    int indices[] = {skip(p, prev - 1, -1), prev, tok, next, skip(p, next + 1, 1)};
    StrView words[5] = {0};
    for (size_t i = 0; i < 5; i++) {
        int j = indices[i];
        if (j >= 0 && (size_t)j < p->tokens.len && p->tokens.items[j].type >= SQL_TOK_ABORT)
            words[i] = indexed_lower(a, sql_token_text(p, j));
    }
    // Longest documented phrase first, with the cursor on any of its words.
    for (int n = 3; n >= 1; n--)
        for (int start = 3 - n; start <= 2; start++) {
            StrView phrase = words[start];
            for (int j = 1; j < n && phrase.len; j++)
                phrase = words[start + j].len ? indexed_concat(a, phrase, SV_LIT(" "), words[start + j]) : SV_LIT("");
            if (phrase.len) {
                const SqlLspKeywordDoc *doc = sql_vocab_find_keyword(phrase);
                if (doc) return doc;
            }
        }
    return NULL;
}
SqlHover sql_hover(SqlQuery q) {
    SqlIndex *x = sql_request_index(q.doc);
    const SqlParse *p = &x->parse;
    Arena *a = &q.doc->arena;
    int tok = sql_index_token_at(&p->tokens, sql_offset(x, q.line, q.col));
    if (tok < 0) return (SqlHover){0};
    SqlTokenKind type = p->tokens.items[tok].type;
    if (type == SQL_TOK_COMMENT || type == SQL_TOK_EOF) return (SqlHover){0};
    SqlByteRange range = sql_range_of(x, tok);
    for (size_t i = 0; i < x->occs.len; i++) {
        SqlIdxOcc o = x->occs.items[i];
        if (o.tok != tok) continue;
        StrView text = target_hover(a, &x->targets.items[o.target]);
        return (SqlHover){text.len != 0, range, text};
    }
    StrView word = sql_token_text(p, tok), lower = indexed_lower(a, word);
    if (type == SQL_TOK_ID || type == SQL_TOK_STRING)
        for (size_t i = 0; i < p->type_spans.len; i++) {
            SqlTypeSpan span = p->type_spans.items[i];
            if (tok >= span.first && tok <= span.second) return (SqlHover){true, range, type_hover(a, p, span)};
        }
    if (type == SQL_TOK_ID)
        for (size_t i = 0; i < p->stmts.len; i++) {
            const SqlStmt *s = &p->stmts.items[i];
            if (s->kind != SQL_STMT_CREATE_TABLE || tok < s->first || tok > s->last) continue;
            int end = s->first;
            if (s->coldefs.len && s->coldefs.items[s->coldefs.len - 1].last > end)
                end = s->coldefs.items[s->coldefs.len - 1].last;
            if (s->constraints.len && s->constraints.items[s->constraints.len - 1].last > end)
                end = s->constraints.items[s->constraints.len - 1].last;
            const SqlLspKeywordDoc *d = NULL;
            if (tok > end && s->strict && sv_eq_cstr(lower, "strict")) d = sql_vocab_find_keyword(lower);
            if (tok > end && s->without_rowid && sv_eq_cstr(lower, "rowid"))
                d = sql_vocab_find_keyword(SV_LIT("without rowid"));
            if (d) return (SqlHover){true, range, synopsis(a, d->synopsis, d->doc)};
            break;
        }
    int next = skip(p, tok + 1, 1), prev = skip(p, tok - 1, -1);
    bool ident = type == SQL_TOK_ID || type >= SQL_TOK_ABORT;
    if (ident && (size_t)next < p->tokens.len && p->tokens.items[next].type == SQL_TOK_LP) {
        const SqlLspFunction *f = sql_vocab_find_function(word);
        if (f) {
            Str text = {0};
            sql_index_function_hover(&text, f);
            return (SqlHover){true, range, indexed_take(a, &text)};
        }
    }
    if (prev >= 0 && p->tokens.items[prev].type == SQL_TOK_PRAGMA && ident) {
        const SqlLspPragma *pr = sql_vocab_find_pragma(lower);
        if (pr) return (SqlHover){true, range, synopsis(a, pr->signatures, pr->doc)};
    }
    if (type >= SQL_TOK_ABORT) {
        const SqlLspKeywordDoc *d = keyword(a, p, tok, prev, next, lower);
        if (d) return (SqlHover){true, range, synopsis(a, d->synopsis, d->doc)};
    }
    if (ident) {
        StrView name = sql_dequoted(a, word);
        SqlLspObjects all = sql_all_objects(q.doc);
        for (size_t i = 0; i < all.len; i++)
            if (sv_eq_ignore_ascii_case(all.items[i].name, name))
                return (SqlHover){true, range, object_hover(a, &all.items[i])};
    }
    return (SqlHover){.range = range};
}
SqlSignatures sql_signature(SqlQuery q) {
    SqlSignatures out = {0};
    SqlSignatureScan scan = {0};
    Arena *a = &q.doc->arena;
    SqlLineStarts starts = {0};
    sql_build_line_index(q.doc->text, &starts);
    int offset = sql_line_offset(starts.items, starts.len, (int)q.doc->text.len, q.line, q.col);
    array_free(&starts);
    out.found = sql_index_signature(sv_sub(q.doc->text, 0, (size_t)offset), &scan);
    out.active_param = scan.active_param;
    out.active_signature = scan.active_signature;
    if (scan.documentation) out.documentation = sv_from_cstr(scan.documentation);
    for (size_t i = 0; i < scan.signatures.len; i++) {
        SqlSignatureLine line = scan.signatures.items[i];
        SqlSignature s = {.label = indexed_keep(a, line.label)};
        for (size_t j = 0; j < line.parameter_count; j++)
            arena_push(a, &s.params, indexed_keep(a, scan.parameters.items[line.first_parameter + j]));
        arena_push(a, &out.signatures, s);
    }
    sql_index_signature_free(&scan);
    return out;
}
static const SqlIdxOcc *occurrence(SqlIndex *x, SqlQuery q) {
    int i = sql_index_occurrence_at(&x->parse.tokens, &x->occs, sql_offset(x, q.line, q.col));
    return i < 0 ? NULL : &x->occs.items[i];
}
SqlLocations sql_definition(SqlQuery q) {
    SqlLocations out = {0};
    SqlIndex *x = sql_request_index(q.doc);
    Arena *a = &q.doc->arena;
    const SqlIdxOcc *o = occurrence(x, q);
    if (!o) return out;
    const SqlIdxTarget *t = &x->targets.items[o->target];
    if (t->decl_tok >= 0)
        arena_push(a, &out, ((SqlLocation){SV_LIT(""), sql_range_of(x, t->decl_tok)}));
    else if (t->object) {
        if (t->kind == SQL_IDX_COLUMN) {
            const SqlLspColumn *c = &t->object->columns.items[t->column];
            if (c->fields.has_range && c->uri.len) arena_push(a, &out, ((SqlLocation){c->uri, c->fields.range}));
        }
        if (!out.len && t->object->fields.has_range && t->object->uri.len)
            arena_push(a, &out, ((SqlLocation){t->object->uri, t->object->fields.range}));
    }
    return out;
}
SqlReferences sql_references(SqlQuery q) {
    SqlReferences out = {0};
    SqlIndex *x = sql_request_index(q.doc);
    const SqlIdxOcc *o = occurrence(x, q);
    if (!o) return out;
    SqlIdxOccurrences refs = {0};
    sql_index_references(&x->occs, o->target, x->targets.items[o->target].decl_tok, &refs);
    for (size_t i = 0; i < refs.len; i++) {
        SqlIdxOcc ref = refs.items[i];
        arena_push(&q.doc->arena, &out, ((SqlReference){sql_range_of(x, ref.tok), ref.is_def, ref.is_write}));
    }
    array_free(&refs);
    return out;
}
static StrView rename_problem(SqlRequest *d, const SqlIdxOcc *occ) {
    if (!occ) return SV_LIT("no table, column, CTE, alias or window here");
    SqlIndex *x = &d->index;
    const SqlIdxTarget *t = &x->targets.items[occ->target];
    if (t->decl_tok < 0) {
        if (t->object && t->object->origin.len)
            return indexed_concat(&d->arena, SV_LIT("`"), t->name, SV_LIT("` is declared in "), t->object->origin);
        return indexed_concat(&d->arena, SV_LIT("`"), t->name, SV_LIT("` is not declared in this document"));
    }
    if (t->kind == SQL_IDX_CTE_COLUMN)
        for (size_t i = 0; i < x->occs.len; i++) {
            SqlIdxOcc o = x->occs.items[i];
            const SqlIdxTarget *other = &x->targets.items[o.target];
            if (o.tok == t->decl_tok && other != t && other->kind != SQL_IDX_RESULT_ALIAS)
                return indexed_concat(&d->arena, SV_LIT("`"), t->name, SV_LIT("` is a column the CTE selects from `"),
                                      other->table, SV_LIT("`: give it an alias to rename it"));
        }
    return SV_LIT("");
}
SqlRenameTarget sql_prepare_rename(SqlQuery q) {
    SqlIndex *x = sql_request_index(q.doc);
    const SqlIdxOcc *o = occurrence(x, q);
    if (rename_problem(q.doc, o).len) return (SqlRenameTarget){0};
    return (SqlRenameTarget){true, sql_range_of(x, o->tok), x->targets.items[o->target].name};
}
SqlEdits sql_rename(SqlQuery q, StrView name, Str *error) {
    SqlEdits out = {0};
    SqlIndex *x = sql_request_index(q.doc);
    StrView reason = rename_problem(q.doc, occurrence(x, q));
    if (!reason.len && !name.len) reason = SV_LIT("the new name is empty");
    if (reason.len) {
        if (error) str_set(error, reason);
        return out;
    }
    StrView replacement = sql_quote(&q.doc->arena, name);
    SqlReferences refs = sql_references(q);
    for (size_t i = 0; i < refs.len; i++)
        arena_push(&q.doc->arena, &out, ((SqlEdit){refs.items[i].range, replacement}));
    return out;
}
static SqlByteRange span_range(const SqlIndex *x, int first, int last) {
    SqlByteRange range = sql_range_of(x, first), end = sql_range_of(x, last < first ? first : last);
    range.end_line = end.end_line;
    range.end_col = end.end_col;
    return range;
}
static SqlServerSymbol child_symbol(const SqlIndex *x, int parent, int kind, SqlName n, StrView detail, int first,
                                    int last) {
    return (SqlServerSymbol){n.text,
                             detail,
                             kind,
                             parent,
                             span_range(x, first >= 0 ? first : n.tok, last >= 0 ? last : n.tok),
                             sql_range_of(x, n.tok)};
}
SqlSymbols sql_symbols(SqlRequest *d) {
    SqlSymbols out = {0};
    SqlIndex *x = sql_request_index(d);
    SqlParse *p = &x->parse;
    for (size_t i = 0; i < p->stmts.len; i++) {
        const SqlStmt *s = &p->stmts.items[i];
        if (s->kind == SQL_STMT_EMPTY || s->first < 0) continue;
        bool source =
            s->kind == SQL_STMT_SELECT && s->select && s->select->cores.len && s->select->cores.items[0].from.len;
        StrView related = {0};
        if (source)
            related = s->select->cores.items[0].from.items[0].name.text;
        else if (s->kind == SQL_STMT_CREATE_VIRTUAL_TABLE)
            related = s->module.text;
        else if (s->kind == SQL_STMT_CREATE_INDEX || s->kind == SQL_STMT_CREATE_TRIGGER)
            related = s->on_table.text;
        Str label = {0}, detail = {0};
        int sel = s->first;
        int kind = (int)sql_index_outline_statement(&p->tokens, p->text, s, s->name.tok, s->name.text, related, source,
                                                    &label, &detail, &sel);
        if (!label.len) {
            str_free(&label);
            str_free(&detail);
            continue;
        }
        SqlServerSymbol sym = {indexed_take(&d->arena, &label),
                               indexed_take(&d->arena, &detail),
                               kind,
                               -1,
                               span_range(x, s->first, s->last),
                               sql_range_of(x, sel)};
        int parent = (int)out.len;
        arena_push(&d->arena, &out, sym);
        if (s->kind == SQL_STMT_CREATE_TABLE)
            for (size_t j = 0; j < s->coldefs.len; j++) {
                const SqlColumnDef *c = &s->coldefs.items[j];
                arena_push(&d->arena, &out, child_symbol(x, parent, 8, c->name, c->type, c->first, c->last));
            }
        const SqlWith *w = s->with ? s->with : (s->select ? s->select->with : NULL);
        if (w)
            for (size_t j = 0; j < w->ctes.len; j++) {
                const SqlCte *c = &w->ctes.items[j];
                arena_push(&d->arena, &out, child_symbol(x, parent, 13, c->name, SV_LIT("CTE"), c->first, c->last));
            }
    }
    return out;
}
SqlFoldRanges sql_folds(SqlRequest *d) {
    Str blank = sql_blank_commands(d->text);
    SqlFoldRanges folds = {0};
    sql_index_folds(str_view(&blank), &folds);
    str_free(&blank);
    return folds;
}
SqlEdits sql_format_edits(SqlRequest *d, int indent, bool tabs, Str *error) {
    SqlFormatOptions opts = SQL_FORMAT_DEFAULTS;
    opts.indent_width = indent > 0 ? indent : 4;
    opts.use_tabs = tabs;
    SqlFormatResult r = sql_format(d->text, opts);
    SqlEdits out = {0};
    if (!r.ok) {
        if (error) {
            if (r.error_line >= 0) str_appendf(error, "line %d: ", r.error_line + 1);
            str_append(error, str_view(&r.error));
        }
    } else {
        SqlEdit e = {0};
        Str replacement = {0};
        if (sql_index_format_edit(d->lines.items, d->lines.len, str_view(&r.text), &e.range, &replacement)) {
            e.new_text = indexed_take(&d->arena, &replacement);
            arena_push(&d->arena, &out, e);
        }
        str_free(&replacement);
    }
    sql_format_result_free(&r);
    return out;
}
void sql_describe(Str *out, StrView name, SqlLspObjects objects) {
    Arena a = {0};
    SqlVocabObject *views = arena_calloc(&a, objects.len, sizeof(*views));
    for (size_t i = 0; i < objects.len; i++) {
        const SqlLspObject *o = &objects.items[i];
        SqlVocabColumn *cols = arena_calloc(&a, o->columns.len, sizeof(*cols));
        for (size_t j = 0; j < o->columns.len; j++) {
            const SqlLspColumn *c = &o->columns.items[j];
            cols[j] = (SqlVocabColumn){c->name, c->type, c->fields.primary_key, c->fields.not_null};
        }
        views[i] = (SqlVocabObject){sql_kind_name(o->fields.kind), o->name, o->table, o->sql, cols, o->columns.len};
    }
    sql_vocab_describe(out, name, views, objects.len);
    arena_free(&a);
}
