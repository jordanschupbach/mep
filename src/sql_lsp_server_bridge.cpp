// Analysis adapters for the C SQL LSP server and CLI.
#include <cstdlib>
#include <string>
#include <vector>

#include "json.h"
#include "lsp_documents.h"
#include "lsp_uri.h"
#include "sql_lsp.h"
#include "sql_lsp_index.h"
#include "sql_lsp_server_core.h"
#include "base/cxx_shim.h"

namespace {

std::vector<std::string> SplitLines(const std::string &text) {
    SqlParseArray<SqlDocumentLines> views;
    sql_index_split_lines(mepc::sv(text), true, &views);
    std::vector<std::string> lines;
    lines.reserve(views.size());
    for (StrView line : views) lines.emplace_back(line.ptr, line.len);
    return lines;
}

SqlSchemaObjects StoreSchemaObjects(const std::vector<SqlLspObject> &objects) {
    SqlSchemaObjects stored{};
    for (const auto &object : objects) {
        SqlSchemaObject *item = sql_schema_object_append(
            &stored, object, mepc::sv(object.name), mepc::sv(object.table), mepc::sv(object.module),
            mepc::sv(object.sql), mepc::sv(object.origin), mepc::sv(object.uri));
        for (const auto &column : object.columns) {
            sql_schema_column_append(&item->columns, column, mepc::sv(column.name), mepc::sv(column.type),
                                     mepc::sv(column.uri));
        }
    }
    return stored;
}

void AppendSchemaObjects(std::vector<SqlLspObject> &out, const SqlSchemaObjects &objects, const StrView *origin) {
    out.reserve(out.size() + objects.len);
    for (size_t i = 0; i < objects.len; ++i) {
        const auto &stored = objects.items[i];
        auto &object = out.emplace_back();
        static_cast<SqlSchemaObjectFields &>(object) = stored.fields;
        object.name = mepc::to_std(stored.name);
        object.table = mepc::to_std(stored.table);
        object.module = mepc::to_std(stored.module);
        object.sql = mepc::to_std(stored.sql);
        object.origin = mepc::to_std(origin ? *origin : str_view(&stored.origin));
        object.uri = mepc::to_std(stored.uri);
        object.columns.reserve(stored.columns.len);
        for (size_t j = 0; j < stored.columns.len; ++j) {
            const auto &entry = stored.columns.items[j];
            auto &column = object.columns.emplace_back();
            static_cast<SqlSchemaColumnFields &>(column) = entry.fields;
            column.name = mepc::to_std(entry.name);
            column.type = mepc::to_std(entry.type);
            column.uri = mepc::to_std(entry.uri);
        }
    }
}

SqlSchemaObjects ParseDatabaseSchema(StrView output, StrView path) {
    mepc::OwnedStr script;
    sql_server_schema_script(output, script.get());
    const StrView text = str_view(script.get());
    return StoreSchemaObjects(SqlLspSchemaScriptObjects(std::string_view(text.ptr, text.len), mepc::to_std(path)));
}

SqlServerDatabaseResult LoadDatabase(const std::string &path) {
    struct Cache {
        SqlServerDatabaseCache value{};
        Cache() { sql_server_database_cache_init(&value); }
        ~Cache() { sql_server_database_cache_free(&value); }
    };
    static Cache cache;
    return sql_server_database_load(&cache.value, mepc::sv(path), ParseDatabaseSchema);
}

std::string DatabasePath(const std::string &raw, const std::string &document) {
    mepc::OwnedStr path;
    sql_server_database_path(mepc::sv(raw), mepc::sv(document), sv_from_cstr(std::getenv("HOME")), path.get());
    return path.str();
}

/** @brief Fills the database half of a context from the document's `-- database:` header. */
void AddDatabase(const std::vector<std::string> &lines, const std::string &doc_path, SqlLspContext *ctx) {
    const SqlLspDatabaseHeader h = SqlLspFindDatabaseHeader(lines);
    if (!h.found) return;
    const std::string path = DatabasePath(h.path, doc_path);
    ctx->database_path = path;
    if (path == ":memory:") return;
    const SqlServerDatabaseResult e = LoadDatabase(path);
    if (e.problem.len) {
        ctx->database_problem = mepc::to_std(e.problem);
        return;
    }
    if (e.objects) AppendSchemaObjects(ctx->database, *e.objects, nullptr);
    ctx->database_loaded = true;
}

class SqlAnalysisAdapter {
public:
    explicit SqlAnalysisAdapter(SqlServerContext &context) : context_(context) {}

    JsonValue Feature(SqlServerMethod action, const SqlServerRequest &params, Str *error) const {
        switch (action) {
        case SQL_SERVER_COMPLETION: return Completion(params);
        case SQL_SERVER_HOVER: return HoverAt(params);
        case SQL_SERVER_SYMBOLS: return Symbols(params);
        case SQL_SERVER_FOLDS: return Folds(params);
        case SQL_SERVER_DEFINITION: return Definition(params);
        case SQL_SERVER_REFERENCES: return References(params);
        case SQL_SERVER_HIGHLIGHTS: return Highlights(params);
        case SQL_SERVER_SIGNATURE: return SignatureHelp(params);
        case SQL_SERVER_PREPARE_RENAME: return PrepareRename(params);
        case SQL_SERVER_RENAME:
        case SQL_SERVER_FORMAT: {
            std::string message;
            // rangeFormatting uses the same whole-document formatter.
            JsonValue result = action == SQL_SERVER_RENAME ? Rename(params, &message) : Formatting(params, &message);
            str_append(error, mepc::sv(message));
            return result;
        }
        default: return {};
        }
    }

private:
    SqlServerContext &context_;

    static std::string PathOf(const std::string &uri) {
        mepc::OwnedStr path;
        *path.get() = lsp_uri_to_path(mepc::sv(uri));
        return path.str();
    }

public:
    void IndexText(const std::string &uri, const std::string &text) {
        sql_server_workspace_put(&context_.workspace, mepc::sv(uri), StoreSchemaObjects(SqlLspScriptObjects(text, uri)));
    }

private:
    std::vector<std::string> Doc(const std::string &uri) const {
        const StrList *lines = lsp_documents_get(&context_.documents, mepc::sv(uri));
        if (!lines) return {std::string()};
        std::vector<std::string> result;
        result.reserve(lines->len);
        for (size_t i = 0; i < lines->len; ++i)
            result.push_back(mepc::to_std(lines->items[i]));
        return result;
    }

    /** @brief The schema context of a document: the other workspace files and its `-- database:` file. */
    SqlLspContext ContextFor(const std::string &uri, const std::vector<std::string> &lines) const {
        SqlLspContext ctx;
        sql_server_workspace_visit(&context_.workspace, mepc::sv(uri),
            [](void *context, StrView origin, const SqlSchemaObjects *objects) {
                auto &workspace = *static_cast<std::vector<SqlLspObject> *>(context);
                AppendSchemaObjects(workspace, *objects, &origin);
            }, &ctx.workspace);
        AddDatabase(lines, PathOf(uri), &ctx);
        return ctx;
    }

public:
    JsonValue Diagnostics(const std::string &uri) const {
        JsonValue result = sql_server_json_diagnostics(mepc::sv(uri));
        JsonValue *items = json_object_set(&result, SV_LIT("diagnostics"));
        const auto lines = Doc(uri);
        for (const SqlLspDiagnostic &d : SqlLspDiagnostics(lines, ContextFor(uri, lines))) {
            sql_server_json_diagnostic(items, d.range, static_cast<int>(d.severity),
                                       mepc::sv(d.code), mepc::sv(d.message));
        }
        return result;
    }

private:
    JsonValue Completion(const SqlServerRequest &params) const {
        const int line = params.line;
        const std::string uri = mepc::to_std(params.uri);
        const auto lines = Doc(uri);
        const auto items = SqlLspCompletions(lines, line, params.column, ContextFor(uri, lines));
        JsonValue result = sql_server_json_completion_list();
        JsonValue *output = json_object_set(&result, SV_LIT("items"));
        for (size_t i = 0; i < items.size(); ++i) {
            const auto &item = items[i];
            const SqlServerCompletion fields{
                mepc::sv(item.label), mepc::sv(item.insert_text), mepc::sv(item.detail),
                mepc::sv(item.documentation), static_cast<int>(item.kind),
                {line, item.replace_start, line, item.replace_end},
            };
            sql_server_json_completion(output, &fields, i);
        }
        return result;
    }

    JsonValue HoverAt(const SqlServerRequest &params) const {
        const std::string uri = mepc::to_std(params.uri);
        const auto lines = Doc(uri);
        const SqlLspHoverInfo info = SqlLspHover(lines, params.line, params.column, ContextFor(uri, lines));
        return info.found ? sql_server_json_hover(mepc::sv(info.text), info.range) : JsonValue{};
    }

    JsonValue Symbols(const SqlServerRequest &params) const {
        const auto symbols = SqlLspSymbols(Doc(mepc::to_std(params.uri)));
        std::vector<SqlServerSymbol> fields;
        fields.reserve(symbols.size());
        for (const auto &symbol : symbols) {
            fields.push_back({mepc::sv(symbol.name), mepc::sv(symbol.detail), static_cast<int>(symbol.kind),
                              symbol.parent, symbol.range, symbol.sel_range});
        }
        return sql_server_json_symbols(fields.data(), fields.size());
    }

    JsonValue Folds(const SqlServerRequest &params) const {
        JsonValue arr{};
        json_set_array(&arr);
        for (const SqlLspFold &f : SqlLspFolds(Doc(mepc::to_std(params.uri)))) {
            sql_server_json_fold(json_array_push(&arr), f.start_line, f.end_line, mepc::sv(f.kind));
        }
        return arr;
    }

    JsonValue Definition(const SqlServerRequest &params) const {
        const std::string uri = mepc::to_std(params.uri);
        JsonValue arr{};
        const auto lines = Doc(uri);
        for (const SqlLspLocation &loc : SqlLspDefinition(lines, params.line, params.column, ContextFor(uri, lines))) {
            sql_server_json_location(json_array_push(&arr), mepc::sv(loc.uri.empty() ? uri : loc.uri), loc.range);
        }
        return arr;
    }

    JsonValue References(const SqlServerRequest &params) const {
        const std::string uri = mepc::to_std(params.uri);
        JsonValue arr{};
        json_set_array(&arr);
        const auto lines = Doc(uri);
        for (const SqlLspReference &ref : SqlLspReferences(lines, params.line, params.column, ContextFor(uri, lines))) {
            if (ref.is_definition && !params.include_declaration) continue;
            sql_server_json_location(json_array_push(&arr), mepc::sv(uri), ref.range);
        }
        return arr;
    }

    JsonValue Highlights(const SqlServerRequest &params) const {
        const std::string uri = mepc::to_std(params.uri);
        JsonValue arr{};
        json_set_array(&arr);
        const auto lines = Doc(uri);
        for (const SqlLspReference &ref : SqlLspReferences(lines, params.line, params.column, ContextFor(uri, lines))) {
            sql_server_json_highlight(json_array_push(&arr), ref.range, ref.is_write);
        }
        return arr;
    }

    JsonValue PrepareRename(const SqlServerRequest &params) const {
        const std::string uri = mepc::to_std(params.uri);
        const auto lines = Doc(uri);
        const SqlLspRenameTarget t = SqlLspPrepareRename(lines, params.line, params.column, ContextFor(uri, lines));
        return t.found ? sql_server_json_rename_target(t.range, mepc::sv(t.placeholder)) : JsonValue{};
    }

    JsonValue Rename(const SqlServerRequest &params, std::string *error) const {
        const std::string uri = mepc::to_std(params.uri);
        const auto lines = Doc(uri);
        const std::vector<SqlLspTextEdit> edits = SqlLspRename(lines, params.line, params.column,
                                                               mepc::to_std(params.new_name), error,
                                                               ContextFor(uri, lines));
        if (!error->empty()) return {};
        JsonValue result{};
        JsonValue *changes = json_object_set(&result, SV_LIT("changes"));
        JsonValue *arr = json_object_set(changes, mepc::sv(uri));
        json_set_array(arr);
        for (const SqlLspTextEdit &e : edits)
            sql_server_json_edit(json_array_push(arr), e.range, mepc::sv(e.new_text));
        return result;
    }

    JsonValue Formatting(const SqlServerRequest &params, std::string *error) const {
        const auto edits = SqlLspFormat(Doc(mepc::to_std(params.uri)), params.indent, params.use_tabs, error);
        JsonValue arr{};
        json_set_array(&arr);
        for (const SqlLspTextEdit &e : edits)
            sql_server_json_edit(json_array_push(&arr), e.range, mepc::sv(e.new_text));
        return arr;
    }

    JsonValue SignatureHelp(const SqlServerRequest &params) const {
        const SqlLspSignatureHelp sh = SqlLspSignatureAt(Doc(mepc::to_std(params.uri)), params.line, params.column);
        if (!sh.found) return {};
        JsonValue result = sql_server_json_signatures(sh.active_signature, sh.active_param);
        JsonValue *items = json_object_set(&result, SV_LIT("signatures"));
        for (const SqlLspSignature &s : sh.signatures) {
            JsonValue *parameters = sql_server_json_signature(items, mepc::sv(s.label), mepc::sv(sh.documentation));
            for (const std::string &param : s.params)
                sql_server_json_parameter(parameters, mepc::sv(param));
        }
        return result;
    }
};

}  // namespace

bool sql_server_lint_file(StrView input, const char *path) {
    const auto lines = SplitLines(mepc::to_std(input));
    SqlLspContext ctx;
    AddDatabase(lines, path[0] == '-' && !path[1] ? std::string() : path, &ctx);
    bool failed = false;
    for (const SqlLspDiagnostic &d : SqlLspDiagnostics(lines, ctx)) {
        if (sql_server_write_diagnostic(sv_from_cstr(path), d.range, static_cast<int>(d.severity),
                                        mepc::sv(d.code), mepc::sv(d.message))) failed = true;
    }
    return failed;
}

void sql_server_print_chunks(StrView input) {
    const std::string text = mepc::to_std(input);
    const SqlParse p = SqlParseScript(text);
    std::vector<SqlServerChunkError> errors;
    errors.reserve(p.errors.size());
    for (const SqlSyntaxError &error : p.errors)
        errors.push_back({error, mepc::sv(error.message.view())});
    sql_server_write_chunks(&p.chunks, errors.data(), errors.size());
}

void sql_server_describe(const char *name, const char *database, Str *output) {
    std::vector<SqlLspObject> objects;
    if (*database) {
        const SqlServerDatabaseResult e = LoadDatabase(DatabasePath(database, {}));
        if (e.objects) AppendSchemaObjects(objects, *e.objects, nullptr);
    }
    str_append(output, mepc::sv(SqlLspDescribe(name, objects)));
}

const SqlServerAnalysis sql_server_analysis{
    [](SqlServerContext *context, StrView uri, StrView text) {
        SqlAnalysisAdapter(*context).IndexText(mepc::to_std(uri), mepc::to_std(text));
    },
    [](SqlServerContext *context, StrView uri) {
        return SqlAnalysisAdapter(*context).Diagnostics(mepc::to_std(uri));
    },
    [](SqlServerContext *context, SqlServerMethod action, const SqlServerRequest *request, Str *error) {
        return SqlAnalysisAdapter(*context).Feature(action, *request, error);
    },
};
