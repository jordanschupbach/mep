#include "sql_lsp.h"
#include "lsp_uri.h"

static SqlSchemaObjects database_schema(StrView output, StrView path) {
    Str script = {0};
    sql_server_schema_script(output, &script);
    SqlSchemaObjects out = sql_script_objects(str_view(&script), path, SV_LIT(""), true);
    str_free(&script);
    return out;
}
static void load(SqlRequest *d, SqlServerDatabaseCache *cache, StrView raw, StrView document) {
    Str path = {0};
    sql_server_database_path(raw, document, sv_from_cstr(getenv("HOME")), &path);
    d->ctx.database_path = indexed_take(&d->arena, &path);
    if (sv_eq_cstr(d->ctx.database_path, ":memory:")) return;
    SqlServerDatabaseResult e = sql_server_database_load(cache, d->ctx.database_path, database_schema);
    if (e.problem.len) {
        d->ctx.database_problem = e.problem;
        return;
    }
    if (e.objects) sql_append_objects(&d->arena, &d->ctx.database, e.objects, NULL);
    d->ctx.database_loaded = true;
}
static void add_database(SqlRequest *d, SqlServerDatabaseCache *cache, StrView document) {
    SqlDatabaseHeaderView h = sql_index_database_header(d->lines.items, d->lines.len);
    if (h.found) load(d, cache, h.path, document);
}
static void index_document(SqlServerContext *c, StrView uri, StrView text) {
    sql_server_workspace_put(&c->workspace, uri, sql_script_objects(text, uri, uri, false));
}
static void visit(void *context, StrView origin, const SqlSchemaObjects *objects) {
    SqlRequest *d = context;
    sql_append_objects(&d->arena, &d->ctx.workspace, objects, &origin);
}
static void request(SqlRequest *d, SqlServerContext *c, StrView uri, bool schema) {
    const StrList *lines = lsp_documents_get(&c->documents, uri);
    Str text = lines ? strlist_join(lines, SV_LIT("\n")) : (Str){0};
    *d = (SqlRequest){0};
    // Source views must survive the entire request.
    d->text = indexed_take(&d->arena, &text);
    d->lines = indexed_lines(&d->arena, d->text);
    if (schema) {
        sql_server_workspace_visit(&c->workspace, uri, visit, d);
        Str path = lsp_uri_to_path(uri);
        add_database(d, &c->cache, str_view(&path));
        str_free(&path);
    }
}
static JsonValue diagnostics(SqlServerContext *c, StrView uri) {
    SqlRequest doc;
    request(&doc, c, uri, true);
    JsonValue result = sql_server_json_diagnostics(uri);
    JsonValue *items = json_object_set(&result, SV_LIT("diagnostics"));
    SqlLspDiagnostics ds = sql_diagnostics(&doc);
    for (size_t i = 0; i < ds.len; i++) {
        SqlLspDiagnostic d = ds.items[i];
        sql_server_json_diagnostic(items, d.range, d.severity, d.code, d.message);
    }
    sql_request_free(&doc);
    return result;
}
static JsonValue respond(SqlRequest *d, SqlServerMethod action, const SqlServerRequest *p, Str *error) {
    SqlQuery q = {d, p->line, p->column};
    JsonValue result = {0};
    switch (action) {
        case SQL_SERVER_COMPLETION: {
            SqlCompletions list = sql_completions(q);
            result = sql_server_json_completion_list();
            JsonValue *items = json_object_set(&result, SV_LIT("items"));
            for (size_t i = 0; i < list.len; i++)
                sql_server_json_completion(items, &list.items[i], i);
            break;
        }
        case SQL_SERVER_HOVER: {
            SqlHover h = sql_hover(q);
            if (h.found) result = sql_server_json_hover(h.text, h.range);
            break;
        }
        case SQL_SERVER_SYMBOLS: {
            SqlSymbols syms = sql_symbols(d);
            result = sql_server_json_symbols(syms.items, syms.len);
            break;
        }
        case SQL_SERVER_FOLDS: {
            SqlFoldRanges folds = sql_folds(d);
            json_set_array(&result);
            for (size_t i = 0; i < folds.len; i++) {
                SqlFoldRange f = folds.items[i];
                sql_server_json_fold(json_array_push(&result), f.start_line, f.end_line,
                                     f.comment ? SV_LIT("comment") : SV_LIT(""));
            }
            array_free(&folds);
            break;
        }
        case SQL_SERVER_DEFINITION: {
            SqlLocations locs = sql_definition(q);
            for (size_t i = 0; i < locs.len; i++) {
                SqlLocation l = locs.items[i];
                sql_server_json_location(json_array_push(&result), l.uri.len ? l.uri : p->uri, l.range);
            }
            break;
        }
        case SQL_SERVER_HIGHLIGHTS:
        case SQL_SERVER_REFERENCES: {
            SqlReferences refs = sql_references(q);
            json_set_array(&result);
            for (size_t i = 0; i < refs.len; i++) {
                SqlReference ref = refs.items[i];
                if (action == SQL_SERVER_HIGHLIGHTS)
                    sql_server_json_highlight(json_array_push(&result), ref.range, ref.is_write);
                else if (!ref.is_definition || p->include_declaration)
                    sql_server_json_location(json_array_push(&result), p->uri, ref.range);
            }
            break;
        }
        case SQL_SERVER_SIGNATURE: {
            SqlSignatures sh = sql_signature(q);
            if (!sh.found) break;
            result = sql_server_json_signatures(sh.active_signature, sh.active_param);
            JsonValue *items = json_object_set(&result, SV_LIT("signatures"));
            for (size_t i = 0; i < sh.signatures.len; i++) {
                SqlSignature s = sh.signatures.items[i];
                JsonValue *params = sql_server_json_signature(items, s.label, sh.documentation);
                for (size_t j = 0; j < s.params.len; j++)
                    sql_server_json_parameter(params, s.params.items[j]);
            }
            break;
        }
        case SQL_SERVER_PREPARE_RENAME: {
            SqlRenameTarget t = sql_prepare_rename(q);
            if (t.found) result = sql_server_json_rename_target(t.range, t.placeholder);
            break;
        }
        case SQL_SERVER_RENAME:
        case SQL_SERVER_FORMAT: {
            bool rename = action == SQL_SERVER_RENAME;
            SqlEdits edits =
                rename ? sql_rename(q, p->new_name, error) : sql_format_edits(d, p->indent, p->use_tabs, error);
            if (rename && error->len) break;
            JsonValue *arr = rename ? json_object_set(json_object_set(&result, SV_LIT("changes")), p->uri) : &result;
            json_set_array(arr);
            for (size_t i = 0; i < edits.len; i++)
                sql_server_json_edit(json_array_push(arr), edits.items[i].range, edits.items[i].new_text);
            break;
        }
        default: break;
    }
    return result;
}
static JsonValue feature(SqlServerContext *c, SqlServerMethod action, const SqlServerRequest *p, Str *error) {
    SqlRequest d;
    request(&d, c, p->uri,
            action != SQL_SERVER_FORMAT && action != SQL_SERVER_SYMBOLS && action != SQL_SERVER_FOLDS &&
                action != SQL_SERVER_SIGNATURE);
    JsonValue result = respond(&d, action, p, error);
    sql_request_free(&d);
    return result;
}
const SqlServerAnalysis sql_server_analysis = {index_document, diagnostics, feature};
bool sql_server_lint_file(SqlServerDatabaseCache *cache, StrView input, const char *path) {
    SqlDocumentLines lines = {0};
    sql_index_split_lines(input, true, &lines);
    Str text = {0};
    for (size_t i = 0; i < lines.len; i++) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines.items[i]);
    }
    array_free(&lines);
    SqlRequest doc;
    sql_request_init(&doc, str_view(&text));
    StrView file = sv_from_cstr(path);
    add_database(&doc, cache, sv_eq_cstr(file, "-") ? SV_LIT("") : file);
    SqlLspDiagnostics ds = sql_diagnostics(&doc);
    bool failed = false;
    for (size_t i = 0; i < ds.len; i++) {
        SqlLspDiagnostic d = ds.items[i];
        failed |= sql_server_write_diagnostic(file, d.range, d.severity, d.code, d.message);
    }
    sql_request_free(&doc);
    str_free(&text);
    return failed;
}
void sql_server_print_chunks(StrView input) {
    SqlParse p = sql_parse_script(input);
    SqlServerChunkError *errors = arena_calloc(&p.arena, p.errors.len, sizeof(*errors));
    for (size_t i = 0; i < p.errors.len; i++) {
        SqlSyntaxError e = p.errors.items[i];
        errors[i] = (SqlServerChunkError){{e.tok, e.offset, e.syntax, e.chunk}, e.message};
    }
    sql_server_write_chunks(&p.chunks, errors, p.errors.len);
    sql_parse_free(&p);
}
void sql_server_describe(const char *name, const char *database, Str *output) {
    SqlServerDatabaseCache cache;
    sql_server_database_cache_init(&cache);
    SqlRequest doc = {0};
    if (*database) load(&doc, &cache, sv_from_cstr(database), SV_LIT(""));
    sql_describe(output, sv_from_cstr(name), doc.ctx.database);
    sql_request_free(&doc);
    sql_server_database_cache_free(&cache);
}
