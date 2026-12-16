#include "sql_lsp_index.h"

SqlByteRange sql_range_of(const SqlIndex *x, int token) {
    SqlByteRange r = {0};
    if (token >= 0 && (size_t)token < x->parse.tokens.len) {
        SqlLexToken t = x->parse.tokens.items[token];
        sql_byte_range(&x->lines, t.start, t.start + t.len, &r);
    }
    return r;
}
SqlSchemaResultName sql_result_name(const SqlParse *p, const SqlResultCol *c) {
    SqlSchemaResultName alias = {c->alias.text, c->alias.tok}, column = {.token = -1};
    if (c->expr && c->expr->kind == SQL_EXPR_COLUMN)
        column = (SqlSchemaResultName){c->expr->column.text, c->expr->column.tok};
    return sql_schema_result_name(&p->tokens, p->text, c->first, c->last, alias, column);
}
typedef struct {
    SqlIndex *x;
    Arena *a;
    StrView origin, uri;
    SqlSchemaNames lookup;
    SqlLspObjects objects;
} Schema;
static SqlLspObject *find(Schema *s, StrView name) {
    size_t i = sql_schema_names_find(&s->lookup, name);
    return i == SV_NPOS ? NULL : &s->objects.items[i];
}
static void append(Schema *s, SqlLspObject o) {
    sql_schema_names_add(&s->lookup, o.name, s->objects.len);
    arena_push(s->a, &s->objects, o);
}
static void add(Schema *s, SqlLspObject o) {
    SqlLspObject *prev = find(s, o.name);
    if (!prev) {
        append(s, o);
        return;
    }
    // Keep the first declaration and the union of columns across redeclarations.
    SqlSchemaNames known;
    sql_schema_names_init(&known);
    for (size_t i = 0; i < prev->columns.len; i++)
        sql_schema_names_add(&known, prev->columns.items[i].name, 0);
    for (size_t i = 0; i < o.columns.len; i++) {
        SqlLspColumn c = o.columns.items[i];
        if (sql_schema_names_add(&known, c.name, 0)) arena_push(s->a, &prev->columns, c);
    }
    sql_schema_names_free(&known);
    prev->fields.columns_known &= o.fields.columns_known;
    prev->fields.redeclared = true;
}
static SqlLspColumn named_column(Schema *s, StrView name, int token) {
    SqlLspColumn c = {.fields = SQL_SCHEMA_COLUMN_FIELDS_INIT, .name = name, .uri = s->uri};
    if (token >= 0) {
        c.fields.decl_tok = s->origin.len ? -1 : token;
        c.fields.range = sql_range_of(s->x, token);
        c.fields.has_range = true;
    }
    return c;
}
static SqlLspColumn column(Schema *s, const SqlColumnDef *d) {
    SqlLspColumn c = named_column(s, d->name.text, d->name.tok);
    c.type = d->type;
    c.fields.primary_key = d->primary_key;
    c.fields.not_null = d->not_null;
    c.fields.generated = d->generated;
    return c;
}
static void virtual_columns(Schema *s, SqlLspObject *o, const SqlStmt *st) {
    const SqlParse *p = &s->x->parse;
    SqlVirtualColumns rows = {0};
    o->fields.columns_known = sql_index_virtual_columns(&p->tokens, p->text, st->module.text, st->name.text,
                                                        st->module_args.items, st->module_args.len, &rows);
    for (size_t i = 0; i < rows.len; i++) {
        SqlVirtualColumn *r = &rows.items[i];
        SqlLspColumn c = named_column(s, indexed_keep(s->a, str_view(&r->name)), r->token);
        c.fields.hidden = r->hidden;
        arena_push(s->a, &o->columns, c);
    }
    sql_index_virtual_columns_free(&rows);
}
static void select_columns(Schema *s, SqlLspObject *o, const SqlCore *core, bool view) {
    if (core->is_values) o->fields.columns_known = false;
    SqlSchemaViewSource *sources = arena_calloc(s->a, core->from.len, sizeof(*sources));
    for (size_t i = 0; view && i < core->from.len; i++) {
        const SqlFromItem *f = &core->from.items[i];
        const SqlLspObject *source = f->kind == SQL_FROM_KIND_TABLE ? find(s, f->name.text) : NULL;
        sources[i] = (SqlSchemaViewSource){f->alias.tok >= 0 ? f->alias.text : f->name.text, source,
                                           source && source->fields.columns_known};
    }
    for (size_t i = 0; i < core->cols.len; i++) {
        const SqlResultCol *rc = &core->cols.items[i];
        if (!rc->star) {
            SqlSchemaResultName n = sql_result_name(&s->x->parse, rc);
            SqlLspColumn c = named_column(s, n.name, view ? n.token : -1);
            if (!view) c.uri = SV_LIT("");
            arena_push(s->a, &o->columns, c);
            continue;
        }
        SqlSchemaViewObjects expanded = {0};
        if (!view || !sql_schema_view_sources(sources, core->from.len, rc->star_table.text, &expanded))
            o->fields.columns_known = false;
        for (size_t j = 0; j < expanded.len; j++) {
            const SqlLspObject *src = expanded.items[j];
            for (size_t k = 0; k < src->columns.len; k++) {
                SqlLspColumn c = src->columns.items[k];
                c.fields.decl_tok = -1;
                arena_push(s->a, &o->columns, c);
            }
        }
        array_free(&expanded);
    }
}
static void alter_table(Schema *s, const SqlStmt *st) {
    SqlLspObject *t = find(s, st->name.text);
    if (!t) return;
    if (st->alter == SQL_ALTER_KIND_RENAME_TABLE && st->new_name.tok >= 0) {
        if (find(s, st->new_name.text)) return;
        // Keep the old definition available to statements before the rename.
        SqlLspObject renamed = *t;
        renamed.name = st->new_name.text;
        renamed.fields.decl_tok = s->origin.len ? -1 : st->new_name.tok;
        renamed.fields.range = sql_range_of(s->x, st->new_name.tok);
        renamed.columns = (SqlLspColumns){0};
        for (size_t i = 0; i < t->columns.len; i++)
            arena_push(s->a, &renamed.columns, t->columns.items[i]);
        append(s, renamed);
        return;
    }
    StrView old = {0}, next = {0};
    if (st->alter == SQL_ALTER_KIND_ADD_COLUMN && st->add_column)
        next = st->add_column->name.text;
    else if (st->alter == SQL_ALTER_KIND_DROP_COLUMN && st->column.tok >= 0)
        old = st->column.text;
    else if (st->alter == SQL_ALTER_KIND_RENAME_COLUMN && st->new_name.tok >= 0) {
        old = st->column.text;
        next = st->new_name.text;
    } else
        return;
    SqlAlterColumn *columns = xcalloc(t->columns.len, sizeof(*columns));
    for (size_t i = 0; i < t->columns.len; i++)
        columns[i] = (SqlAlterColumn){t->columns.items[i].name, t->columns.items[i].fields.dropped_at};
    SqlAlterColumnsResult action = sql_index_alter_columns(columns, t->columns.len, st->alter, old, next, st->first);
    for (size_t i = 0; i < t->columns.len; i++)
        t->columns.items[i].fields.dropped_at = columns[i].dropped_at;
    free(columns);
    if (!action.append) return;
    SqlLspColumn c = st->add_column ? column(s, st->add_column) : named_column(s, next, st->new_name.tok);
    if (!st->add_column && action.inherited_from >= 0) {
        const SqlLspColumn *prev = &t->columns.items[action.inherited_from];
        c.type = prev->type;
        c.fields.primary_key = prev->fields.primary_key;
        c.fields.not_null = prev->fields.not_null;
    }
    c.fields.added_at = st->first;
    arena_push(s->a, &t->columns, c);
}
SqlLspObjects sql_objects_of(SqlIndex *x, StrView origin, StrView uri) {
    SqlParse *p = &x->parse;
    Schema s = {.x = x, .a = &p->arena, .origin = origin, .uri = uri};
    sql_schema_names_init(&s.lookup);
    for (size_t i = 0; i < p->stmts.len; i++) {
        const SqlStmt *st = &p->stmts.items[i];
        if (!st->broken && st->kind == SQL_STMT_ALTER_TABLE) {
            alter_table(&s, st);
            continue;
        }
        SqlSchemaObjectKind kind = sql_schema_declared_kind(st->kind, st->broken);
        if (kind == SQL_SCHEMA_NO_OBJECT) continue;
        SqlLspObject o = {.fields = SQL_SCHEMA_OBJECT_FIELDS_INIT, .origin = origin, .uri = uri, .name = st->name.text};
        o.fields.kind = kind;
        if (st->name.tok >= 0) {
            o.fields.decl_tok = origin.len ? -1 : st->name.tok;
            o.fields.has_range = true;
            o.fields.range = sql_range_of(x, st->name.tok);
        }
        if (st->broken) {
            if (st->name.tok < 0 || find(&s, o.name)) continue;
            o.fields.columns_known = false;
            for (size_t j = 0; j < st->coldefs.len; j++) {
                const SqlColumnDef *c = &st->coldefs.items[j];
                if (c->name.tok >= 0) arena_push(s.a, &o.columns, column(&s, c));
            }
            append(&s, o);
            continue;
        }
        o.sql = sql_index_statement_sql(&p->tokens, p->text, st->first, st->last);
        switch (kind) {
            case SQL_SCHEMA_TABLE:
                o.fields.without_rowid = st->without_rowid;
                if (st->select)
                    select_columns(&s, &o, &st->select->cores.items[0], false);
                else
                    for (size_t j = 0; j < st->coldefs.len; j++)
                        arena_push(s.a, &o.columns, column(&s, &st->coldefs.items[j]));
                break;
            case SQL_SCHEMA_VIRTUAL_TABLE:
                o.module = st->module.text;
                virtual_columns(&s, &o, st);
                break;
            case SQL_SCHEMA_VIEW:
                if (st->columns.len)
                    for (size_t j = 0; j < st->columns.len; j++) {
                        SqlName n = st->columns.items[j];
                        arena_push(s.a, &o.columns, named_column(&s, n.text, n.tok));
                    }
                else if (st->select)
                    select_columns(&s, &o, &st->select->cores.items[0], true);
                break;
            case SQL_SCHEMA_TRIGGER:
            case SQL_SCHEMA_INDEX: o.table = st->on_table.text; break;
            default: continue;
        }
        add(&s, o);
    }
    sql_schema_names_free(&s.lookup);
    return s.objects;
}
SqlSchemaObjects sql_script_objects(StrView text, StrView origin, StrView uri, bool database) {
    SqlIndex idx = {0};
    Str script = database ? str_from(text) : sql_blank_commands(text);
    idx.parse = sql_parse_script(str_view(&script));
    str_free(&script);
    sql_build_line_index(idx.parse.text, &idx.lines);
    if (!origin.len) origin = database ? SV_LIT("database") : SV_LIT("workspace");
    SqlLspObjects objects = sql_objects_of(&idx, origin, uri);
    SqlSchemaObjects out = {0};
    for (size_t i = 0; i < objects.len; i++) {
        SqlLspObject *o = &objects.items[i];
        if (database) o->fields.has_range = false;
        SqlSchemaObject *stored =
            sql_schema_object_append(&out, o->fields, o->name, o->table, o->module, o->sql, o->origin, o->uri);
        for (size_t j = 0; j < o->columns.len; j++) {
            SqlLspColumn *c = &o->columns.items[j];
            if (database) c->fields.has_range = false;
            sql_schema_column_append(&stored->columns, c->fields, c->name, c->type, c->uri);
        }
    }
    sql_parse_free(&idx.parse);
    array_free(&idx.lines);
    return out;
}
void sql_append_objects(Arena *a, SqlLspObjects *out, const SqlSchemaObjects *objects, const StrView *origin) {
    for (size_t i = 0; i < objects->len; i++) {
        const SqlSchemaObject *s = &objects->items[i];
        SqlLspObject o = {s->fields,           str_view(&s->name),
                          str_view(&s->table), str_view(&s->module),
                          str_view(&s->sql),   origin ? *origin : str_view(&s->origin),
                          str_view(&s->uri),   {0}};
        for (size_t j = 0; j < s->columns.len; j++) {
            const SqlSchemaColumn *c = &s->columns.items[j];
            arena_push(a, &o.columns,
                       ((SqlLspColumn){c->fields, str_view(&c->name), str_view(&c->type), str_view(&c->uri)}));
        }
        arena_push(a, out, o);
    }
}
