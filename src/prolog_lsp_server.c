// Prolog stdio language server. All request positions are UTF-8 byte columns.
#include "prolog_lsp_cli.h"
#include "prolog_lsp_document.h"
#include "prolog_lsp_navigation.h"
#include "prolog_lsp_signature.h"
#include "prolog_lsp_completion.h"
#include "prolog_lsp_outline.h"
#include "prolog_lsp_swipl.h"

#include <limits.h>
#include <string.h>

#include "base/mem.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct {
    PrologLspDocument *analysis;
    PrologDiagnostics lint;
    bool lint_ran;
} OpenDocument;

typedef struct Server {
    StrMap documents;
    bool running, shutting_down;
    int exit_code;
} Server;

static const JsonValue *member(const JsonValue *value, const char *key) {
    return value ? json_object_get(value, sv_from_cstr(key)) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    return value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1 ? (int)value->number : INT_MIN;
}

static void text(JsonValue *value, const char *key, StrView content) {
    json_set_string(json_object_set(value, sv_from_cstr(key)), content);
}

static void number(JsonValue *value, const char *key, int n) {
    json_set_number(json_object_set(value, sv_from_cstr(key)), n);
}

static void put(JsonValue *value, const char *key, JsonValue content) {
    *json_object_set(value, sv_from_cstr(key)) = content;
}

static JsonValue array(void) {
    JsonValue value = {0};
    json_set_array(&value);
    return value;
}

static JsonValue position(int line, int col) {
    JsonValue value = {0};
    number(&value, "line", line);
    number(&value, "character", col);
    return value;
}

static JsonValue range(PrologRange selection) {
    JsonValue value = {0};
    put(&value, "start", position(selection.line, selection.col));
    put(&value, "end", position(selection.end_line, selection.end_col));
    return value;
}

static JsonValue markdown(StrView contents) {
    JsonValue value = {0};
    text(&value, "kind", SV_LIT("markdown"));
    text(&value, "value", contents);
    return value;
}

static JsonValue edit(PrologRange selection, StrView replacement) {
    JsonValue value = {0};
    put(&value, "range", range(selection));
    text(&value, "newText", replacement);
    return value;
}

static JsonValue edits_json(const PrologTextEdits *edits) {
    JsonValue out = array();
    for (size_t i = 0; i < edits->len; ++i) {
        *json_array_push(&out) = edit(edits->items[i].range, str_view(&edits->items[i].text));
    }
    return out;
}

static Str uri_path(StrView uri) {
    return sv_starts_with(uri, SV_LIT("file://")) ? lsp_uri_to_path(uri) : (Str)STR_INIT;
}

static void close_document(OpenDocument *doc) {
    prolog_lsp_document_free(doc->analysis);
    prolog_lsp_tree_diagnostics_free(&doc->lint);
}

static OpenDocument *set_document(Server *server, StrView uri, StrView source) {
    Str path = uri_path(uri);
    PrologLspDocument *doc = prolog_lsp_document_from_text(source, str_view(&path));
    str_free(&path);
    OpenDocument *slot = strmap_put(&server->documents, uri, NULL);
    close_document(slot);
    *slot = (OpenDocument){.analysis = doc};
    return slot;
}

static OpenDocument *document(Server *server, StrView uri) {
    OpenDocument *slot = strmap_get(&server->documents, uri);
    return slot ? slot : set_document(server, uri, SV_LIT(""));
}

static void check_document(OpenDocument *doc) {
    prolog_lsp_tree_diagnostics_free(&doc->lint);
    ARRAY(StrView) lines = ARRAY_INIT;
    for (size_t i = 0; i < doc->analysis->source.line_count; ++i)
        array_push(&lines, prolog_lsp_source_line(&doc->analysis->source, i));
    doc->lint = prolog_lsp_swipl_lint(lines.items, lines.len, &doc->lint_ran);
    array_free(&lines);
}

static void append_diagnostic(JsonValue *items, const PrologDiagnostic *diag) {
    JsonValue *item = json_array_push(items);
    put(item, "range", range((PrologRange){diag->line, diag->col, diag->end_line, diag->end_col}));
    number(item, "severity", diag->warning ? 2 : 1);
    text(item, "code", sv_from_cstr(diag->code));
    text(item, "source", SV_LIT("prolog"));
    text(item, "message", str_view(&diag->message));
}

static void publish(StrView uri, const OpenDocument *doc) {
    JsonValue items = array();
    if (doc) {
        PrologDiagnostics syntax = prolog_lsp_tree_diagnostics(&doc->analysis->source, &doc->analysis->decls->native);
        for (size_t i = 0; i < syntax.len; ++i) {
            const PrologDiagnostic *diag = &syntax.items[i];
            if (!doc->lint_ran || diag->warning) append_diagnostic(&items, diag);
        }
        if (doc->lint_ran) {
            for (size_t i = 0; i < doc->lint.len; ++i) append_diagnostic(&items, &doc->lint.items[i]);
        }
        prolog_lsp_tree_diagnostics_free(&syntax);
    }
    JsonValue note = {0};
    text(&note, "uri", uri);
    put(&note, "diagnostics", items);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static JsonValue initialize(const JsonValue *params) {
    typedef ARRAY(Str) Roots;
    Roots paths = {0};
    const JsonValue *folders = member(params, "workspaceFolders");
    if (folders && folders->type == JSON_ARRAY) {
        for (size_t i = 0; i < folders->len; ++i) {
            Str path = uri_path(string_value(member(&folders->items[i], "uri")));
            if (path.len) array_push(&paths, path);
            else str_free(&path);
        }
    }
    if (!paths.len) {
        Str path = uri_path(string_value(member(params, "rootUri")));
        if (!path.len) str_set(&path, string_value(member(params, "rootPath")));
        if (path.len) array_push(&paths, path);
        else str_free(&path);
    }
    StrView *roots = xcalloc(paths.len, sizeof(*roots));
    for (size_t i = 0; i < paths.len; ++i) roots[i] = str_view(&paths.items[i]);
    prolog_lsp_set_workspace(roots, paths.len);
    free(roots);
    for (size_t i = 0; i < paths.len; ++i) str_free(&paths.items[i]);
    array_free(&paths);
    static const char capabilities[] =
        "{\"capabilities\":{\"positionEncoding\":\"utf-8\","
        "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":true},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\":\",\"(\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true}},"
        "\"serverInfo\":{\"name\":\"mep-prolog-lsp\",\"version\":\"1\"}}";
    JsonValue result = {0};
    json_parse(sv_from_cstr(capabilities), &result);
    return result;
}

static JsonValue completions(const PrologLspDocument *doc, int line, int col) {
    PrologCompletions items = prolog_lsp_complete(doc, line, col, prolog_lsp_swipl_module, prolog_lsp_swipl_library_names);
    JsonValue list = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PrologCompletion *item = &items.items[i];
        JsonValue *value = json_array_push(&list);
        text(value, "label", str_view(&item->label));
        number(value, "kind", (int)item->kind);
        text(value, "insertText", str_view(&item->insert_text));
        number(value, "insertTextFormat", 1);
        if (item->detail.len) text(value, "detail", str_view(&item->detail));
        if (item->documentation.len) put(value, "documentation", markdown(str_view(&item->documentation)));
        Str sort = str_printf("%04zu", i);
        text(value, "sortText", str_view(&sort));
        str_free(&sort);
        put(value, "textEdit", edit((PrologRange){line, item->replace_start, line, item->replace_end}, str_view(&item->insert_text)));
    }
    prolog_lsp_completions_free(&items);
    JsonValue out = {0};
    json_set_bool(json_object_set(&out, SV_LIT("isIncomplete")), false);
    put(&out, "items", list);
    return out;
}

static JsonValue hover(const PrologLspDocument *doc, int line, int col) {
    PrologRange selection;
    Str contents = prolog_lsp_hover(doc, line, col, prolog_lsp_swipl_library, prolog_lsp_swipl_module, &selection);
    JsonValue out = {0};
    if (contents.len) {
        put(&out, "contents", markdown(str_view(&contents)));
        put(&out, "range", range(selection));
    }
    str_free(&contents);
    return out;
}

typedef struct {
    JsonValue value;
    int parent;
} SymbolNode;

static JsonValue symbols(const PrologLspDocument *doc) {
    PrologSymbols items = prolog_lsp_symbols(&doc->decls->native, &doc->source);
    const size_t count = items.len;
    SymbolNode *nodes = xcalloc(count, sizeof(*nodes));
    for (size_t i = count; i-- > 0;) {
        const PrologSymbol symbol = items.items[i];
        nodes[i].parent = symbol.parent;
        JsonValue node = {0};
        text(&node, "name", str_view(&symbol.name));
        if (symbol.detail.len) text(&node, "detail", str_view(&symbol.detail));
        number(&node, "kind", symbol.kind);
        put(&node, "range", range(symbol.range));
        put(&node, "selectionRange", range(symbol.selection));
        if (nodes[i].value.type != JSON_NULL) {
            put(&node, "children", nodes[i].value);
            nodes[i].value = (JsonValue){0};
        }
        if (symbol.parent >= 0 && (size_t)symbol.parent < count) {
            *json_array_push(&nodes[symbol.parent].value) = node;
        } else {
            nodes[i].value = node;
        }
    }
    JsonValue out = array();
    for (size_t i = 0; i < count; ++i) {
        if (nodes[i].parent < 0 && nodes[i].value.type == JSON_OBJECT) {
            *json_array_push(&out) = nodes[i].value;
        } else {
            json_free(&nodes[i].value);
        }
    }
    free(nodes);
    prolog_lsp_symbols_free(&items);
    return out;
}

static JsonValue folds(const PrologLspDocument *doc) {
    PrologFolds items = prolog_lsp_document_folds(doc);
    JsonValue out = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PrologFold *fold = &items.items[i];
        JsonValue *value = json_array_push(&out);
        number(value, "startLine", fold->start_line);
        number(value, "endLine", fold->end_line);
        if (*fold->kind) text(value, "kind", sv_from_cstr(fold->kind));
    }
    prolog_lsp_folds_free(&items);
    return out;
}

static JsonValue definition(const PrologLspDocument *doc, StrView uri, int line, int col) {
    PrologLocations locations = prolog_lsp_definitions(doc, line, col, prolog_lsp_swipl_library,
                                                        prolog_lsp_swipl_module);
    JsonValue out = {0};
    for (size_t i = 0; i < locations.len; ++i) {
        const PrologLocation *location = &locations.items[i];
        const StrView path = str_view(&location->path);
        Str other = path.len ? lsp_path_to_uri(path) : (Str){0};
        JsonValue *value = json_array_push(&out);
        text(value, "uri", path.len ? str_view(&other) : uri);
        put(value, "range", range(location->range));
        str_free(&other);
    }
    prolog_lsp_locations_free(&locations);
    return out;
}

static JsonValue references(const PrologLspDocument *doc, StrView uri, int line, int col,
                             bool include_decl, bool highlights) {
    PrologReferences items = prolog_lsp_source_references(&doc->source, prolog_lsp_document_node(doc, line, col),
                                                           str_view(&doc->decls->native.module));
    JsonValue out = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PrologReference *ref = &items.items[i];
        if (!highlights && ref->definition && !include_decl) continue;
        JsonValue *value = json_array_push(&out);
        if (!highlights) text(value, "uri", uri);
        put(value, "range", range(prolog_lsp_node_range(ref->node)));
        if (highlights) number(value, "kind", ref->definition ? 3 : 2);
    }
    prolog_lsp_references_free(&items);
    return out;
}

static JsonValue prepare_rename(const PrologLspDocument *doc, int line, int col) {
    PrologRenameTarget target;
    prolog_lsp_prepare_rename(doc, line, col, &target);
    JsonValue out = {0};
    if (target.found) {
        put(&out, "range", range(target.range));
        text(&out, "placeholder", str_view(&target.placeholder));
    }
    str_free(&target.placeholder);
    return out;
}

static JsonValue signature(const PrologLspDocument *doc, int line, int col) {
    PrologSignatures help = prolog_lsp_signature_at(doc, line, col, prolog_lsp_swipl_module);
    JsonValue out = {0};
    if (help.signatures.len) {
        JsonValue signatures = array();
        for (size_t i = 0; i < help.signatures.len; ++i) {
            const PrologSignature *entry = &help.signatures.items[i];
            JsonValue parameters = array();
            for (size_t j = 0; j < entry->params.len; ++j) {
                const PrologParameter *param = &entry->params.items[j];
                JsonValue *parameter = json_array_push(&parameters);
                JsonValue label = array();
                json_set_number(json_array_push(&label), param->start);
                json_set_number(json_array_push(&label), param->end);
                put(parameter, "label", label);
                if (param->documentation.len) put(parameter, "documentation", markdown(str_view(&param->documentation)));
            }
            JsonValue *sig = json_array_push(&signatures);
            text(sig, "label", str_view(&entry->label));
            if (entry->documentation.len) put(sig, "documentation", markdown(str_view(&entry->documentation)));
            put(sig, "parameters", parameters);
        }
        put(&out, "signatures", signatures);
        number(&out, "activeSignature", help.active_signature);
        number(&out, "activeParameter", help.active_parameter);
    }
    prolog_lsp_signatures_free(&help);
    return out;
}

typedef enum Request {
    REQUEST_UNKNOWN, REQUEST_COMPLETION, REQUEST_HOVER, REQUEST_SYMBOLS, REQUEST_FOLDS, REQUEST_DEFINITION,
    REQUEST_REFERENCES, REQUEST_HIGHLIGHTS, REQUEST_SIGNATURE, REQUEST_PREPARE, REQUEST_RENAME,
} Request;

static Request request_kind(StrView method) {
    static const char *const names[] = {
        "", "textDocument/completion", "textDocument/hover", "textDocument/documentSymbol", "textDocument/foldingRange",
        "textDocument/definition", "textDocument/references", "textDocument/documentHighlight",
        "textDocument/signatureHelp", "textDocument/prepareRename", "textDocument/rename",
    };
    for (size_t i = 1; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (sv_eq_cstr(method, names[i])) return (Request)i;
    }
    return REQUEST_UNKNOWN;
}

static JsonValue query(Server *server, Request kind, const JsonValue *params, StrView uri, Str *error) {
    const PrologLspDocument *doc = document(server, uri)->analysis;
    const JsonValue *cursor = member(params, "position");
    const int line = int_value(member(cursor, "line")), col = int_value(member(cursor, "character"));
    switch (kind) {
    case REQUEST_COMPLETION: return completions(doc, line, col);
    case REQUEST_HOVER: return hover(doc, line, col);
    case REQUEST_SYMBOLS: return symbols(doc);
    case REQUEST_FOLDS: return folds(doc);
    case REQUEST_DEFINITION: return definition(doc, uri, line, col);
    case REQUEST_REFERENCES: {
        const JsonValue *context = member(params, "context");
        const JsonValue *include = member(context, "includeDeclaration");
        return references(doc, uri, line, col, !context || (include && include->type == JSON_BOOL && include->boolean), false);
    }
    case REQUEST_HIGHLIGHTS: return references(doc, uri, line, col, true, true);
    case REQUEST_SIGNATURE: return signature(doc, line, col);
    case REQUEST_PREPARE: return prepare_rename(doc, line, col);
    case REQUEST_RENAME: {
        PrologTextEdits edits = prolog_lsp_rename(doc, line, col,
                                                    string_value(member(params, "newName")), error);
        JsonValue changes = {0}, result = {0};
        if (!error->len) {
            *json_object_set(&changes, uri) = edits_json(&edits);
            put(&result, "changes", changes);
        }
        prolog_lsp_text_edits_free(&edits);
        return result;
    }
    default: return (JsonValue){0};
    }
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    const JsonValue *td = member(params, "textDocument");
    const StrView uri = string_value(member(td, "uri"));
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, initialize(params));
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "textDocument/didSave")) {
        Str path = uri_path(uri);
        if (path.len) prolog_lsp_index_file(str_view(&path));
        OpenDocument *doc = strmap_get(&server->documents, uri);
        if (doc) {
            check_document(doc);
            publish(uri, doc);
        }
        str_free(&path);
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        OpenDocument *doc = set_document(server, uri, string_value(member(td, "text")));
        check_document(doc);
        publish(uri, doc);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, "contentChanges");
        OpenDocument *doc;
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            doc = set_document(server, uri, string_value(member(&changes->items[changes->len - 1], "text")));
        } else {
            doc = document(server, uri);
            prolog_lsp_tree_diagnostics_free(&doc->lint);
            doc->lint_ran = false;
        }
        publish(uri, doc);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        OpenDocument closed;
        if (strmap_remove(&server->documents, uri, &closed)) close_document(&closed);
        publish(uri, NULL);
    } else if (id && !sv_eq_cstr(method, "initialized") &&
               !sv_eq_cstr(method, "workspace/didChangeConfiguration") && !sv_eq_cstr(method, "$/setTrace")) {
        if (sv_eq_cstr(method, "completionItem/resolve")) {
            JsonValue result = {0};
            if (params) json_copy(&result, params);
            rpc_json_reply(id, result);
            return;
        }
        const Request kind = request_kind(method);
        Str error = STR_INIT;
        if (kind == REQUEST_UNKNOWN) {
            str_append_cstr(&error, "Unsupported method: ");
            str_append(&error, method);
            rpc_json_reply_error(id, -32601, str_view(&error));
        } else {
            JsonValue result = query(server, kind, params, uri, &error);
            if (error.len) {
                rpc_json_reply_error(id, -32803, str_view(&error));
                json_free(&result);
            } else {
                rpc_json_reply(id, result);
            }
        }
        str_free(&error);
    }
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, handle);
}

static bool running(void *context) { return ((Server *)context)->running; }

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    const int status = prolog_lsp_cli(argc, argv);
    if (status >= 0) return status;
    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.documents, sizeof(OpenDocument));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.documents); ++i) {
        close_document(strmap_value_at(&server.documents, i));
    }
    strmap_free(&server.documents);
    return server.exit_code;
}
