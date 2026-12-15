// Standalone Python language server with full document sync and byte positions.
#include "python_lsp_external.h"
#include "python_lsp_responses.h"
#include "lsp_documents.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <limits.h>

typedef struct {
    LspDocuments documents;
    PythonExternalCache *external;
    Str python_path;
    int max_line_length, exit_code;
    bool running, shutting_down;
} PythonServer;

typedef struct {
    StrView uri, directory, file_name;
    PythonPosition pos;
    Str path;
} Request;

static const JsonValue *field(const JsonValue *object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    return value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1
               ? (int)value->number : INT_MIN;
}

static void put_strings(JsonValue *array, const char *const *strings, size_t count) {
    for (size_t i = 0; i < count; ++i) json_set_string(json_array_push(array), sv_from_cstr(strings[i]));
}

static JsonValue capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("."));

    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); ++i) {
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    }

    JsonValue *rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    JsonValue *semantic = json_object_set(caps, SV_LIT("semanticTokensProvider"));
    JsonValue *legend = json_object_set(semantic, SV_LIT("legend"));
    static const char *const types[] = {"namespace", "type", "class", "parameter", "variable", "function", "method"};
    static const char *const modifiers[] = {"declaration", "implicit"};
    put_strings(json_object_set(legend, SV_LIT("tokenTypes")), types, sizeof(types) / sizeof(types[0]));
    put_strings(json_object_set(legend, SV_LIT("tokenModifiers")), modifiers,
                sizeof(modifiers) / sizeof(modifiers[0]));
    json_set_bool(json_object_set(semantic, SV_LIT("full")), true);
    json_set_bool(json_object_set(semantic, SV_LIT("range")), false);

    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-python-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}

typedef ARRAY(StrView) LineViews;

static LineViews document_views(const PythonServer *server, StrView uri) {
    LineViews views = {0};
    const StrList *lines = lsp_documents_get(&server->documents, uri);
    if (lines) {
        array_reserve(&views, lines->len);
        for (size_t i = 0; i < lines->len; ++i) array_push(&views, str_view(&lines->items[i]));
    } else {
        array_push(&views, SV_LIT(""));
    }
    return views;
}

static Request request_at(StrView uri, const JsonValue *params) {
    const JsonValue *position = field(params, SV_LIT("position"));
    Request request = {
        .uri = uri,
        .pos = {int_value(field(position, SV_LIT("line"))),
                int_value(field(position, SV_LIT("character")))},
        .path = lsp_uri_to_path(uri),
    };
    lsp_document_path_parts(str_view(&request.path), &request.directory, &request.file_name);
    return request;
}

static void publish(void *context, StrView uri) {
    PythonServer *server = context;
    Request request = request_at(uri, NULL);
    LineViews lines = document_views(server, uri);
    PythonLspDocument doc;
    python_lsp_document_init(&doc, (PythonLspSource){lines.items, lines.len});
    PythonTreeDiagnostics diagnostics = python_lsp_diagnostics(doc.source, &doc.parse, &doc.analysis,
                                                               request.file_name, server->max_line_length);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), python_wire_diagnostics(uri, &diagnostics));
    python_lsp_tree_diagnostics_free(&diagnostics);
    python_lsp_document_free(&doc);
    array_free(&lines);
    str_free(&request.path);
}

static JsonValue completion(const PythonLspDocument *doc, const Request *request, const PythonExternalLookup *lookup) {
    const PythonCompletionOptions options = {
        request->directory, request->file_name, request->directory.len != 0,
        python_external_members, python_external_modules, python_external_return_type, lookup,
    };
    PythonCompletions items = python_lsp_completions(doc->source, &doc->parse, &doc->analysis, request->pos, &options);
    JsonValue result = python_wire_completion(request->pos.line, &items);
    python_lsp_completions_free(&items);
    return result;
}

static JsonValue hover(const PythonLspDocument *doc, PythonPosition pos, const PythonExternalLookup *lookup) {
    PythonHover hover_info = python_lsp_hover(doc->source, &doc->parse, &doc->analysis, pos);
    Str qualified = python_lsp_qualified_name_at(&doc->analysis, &doc->parse, pos, python_external_return_type, lookup);
    StrView name = str_view(&qualified);
    StrView root = sv_sub(name, 0, sv_find_char(name, '.', 0));
    if (name.len && !python_lsp_module_members(root).len) {
        Str text = python_external_hover(lookup, name);
        if (text.len) {
            str_free(&hover_info.text);
            hover_info.text = text;
        } else {
            str_free(&text);
        }
    }
    JsonValue result = python_wire_hover(&hover_info);
    str_free(&hover_info.text);
    str_free(&qualified);
    return result;
}

static JsonValue definition(const PythonLspDocument *doc, const Request *request, const PythonExternalLookup *lookup) {
    PythonPosition pos = request->pos;
    PythonDefinition location = python_lsp_definition(&doc->analysis, &doc->parse, pos, request->directory,
                                                       request->directory.len != 0);
    Str name = python_lsp_import_target(doc->parse.module, doc->source.lines, doc->source.count,
                                        (PyPos){pos.line, pos.col});
    if (!name.len && !location.found) {
        str_free(&name);
        name = python_lsp_qualified_name_at(&doc->analysis, &doc->parse, pos, python_external_return_type, lookup);
    }
    if (name.len && !location.path.len) {
        PythonDefinition outside = python_external_definition(lookup, str_view(&name));
        if (outside.found) {
            str_free(&location.path);
            location = outside;
        } else {
            str_free(&outside.path);
        }
    }
    str_free(&name);
    JsonValue result = {0};
    if (location.found) {
        Str uri = location.path.len ? lsp_path_to_uri(str_view(&location.path)) : str_from(request->uri);
        json_set_string(json_object_set(&result, SV_LIT("uri")), str_view(&uri));
        *json_object_set(&result, SV_LIT("range")) =
            python_wire_range(location.pos.line, location.pos.col, location.pos.col);
        str_free(&uri);
    }
    str_free(&location.path);
    return result;
}

static void rename_references(const JsonValue *id, StrView uri, StrView name, const PythonReferences *refs) {
    if (!refs->name.len || !refs->refs.len) {
        rpc_json_reply_error(id, -32803, SV_LIT("Nothing to rename here"));
        return;
    }
    if (refs->rename_blocked_reason.len) {
        Str message = str_from(SV_LIT("Cannot rename: "));
        str_append(&message, str_view(&refs->rename_blocked_reason));
        rpc_json_reply_error(id, -32803, str_view(&message));
        str_free(&message);
        return;
    }
    JsonValue edit = {0};
    JsonValue *edits = json_object_set(json_object_set(&edit, SV_LIT("changes")), uri);
    for (size_t i = 0; i < refs->refs.len; ++i) {
        const PythonReference *ref = &refs->refs.items[i];
        JsonValue *item = json_array_push(edits);
        *json_object_set(item, SV_LIT("range")) = python_wire_range(ref->line, ref->col_start, ref->col_end);
        json_set_string(json_object_set(item, SV_LIT("newText")), name);
    }
    rpc_json_reply(id, edit);
}

typedef enum {
    COMPLETION, HOVER, SYMBOLS, FOLDS, DEFINITION, REFERENCES, HIGHLIGHTS, PREPARE_RENAME,
    RENAME, SIGNATURE, SEMANTIC, RESOLVE, UNKNOWN,
} Method;

static Method request_method(StrView method) {
    static const struct { const char *name; Method method; } methods[] = {
        {"textDocument/completion", COMPLETION}, {"textDocument/hover", HOVER},
        {"textDocument/documentSymbol", SYMBOLS}, {"textDocument/foldingRange", FOLDS},
        {"textDocument/definition", DEFINITION}, {"textDocument/declaration", DEFINITION},
        {"textDocument/typeDefinition", DEFINITION}, {"textDocument/implementation", DEFINITION},
        {"textDocument/references", REFERENCES}, {"textDocument/documentHighlight", HIGHLIGHTS},
        {"textDocument/prepareRename", PREPARE_RENAME}, {"textDocument/rename", RENAME},
        {"textDocument/signatureHelp", SIGNATURE}, {"textDocument/semanticTokens/full", SEMANTIC},
        {"completionItem/resolve", RESOLVE},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        if (sv_eq_cstr(method, methods[i].name)) return methods[i].method;
    }
    return UNKNOWN;
}

static void references_request(const JsonValue *id, Method method, const Request *request, const JsonValue *params,
                               const PythonLspDocument *doc) {
    PythonReferences refs = python_lsp_references(&doc->analysis, &doc->parse, request->pos);
    if (method == REFERENCES) {
        const JsonValue *context = field(params, SV_LIT("context"));
        const JsonValue *include = field(context, SV_LIT("includeDeclaration"));
        bool include_decl = !context || context->type != JSON_OBJECT ||
                            (include && include->type == JSON_BOOL && include->boolean);
        rpc_json_reply(id, python_wire_references(request->uri, &refs, include_decl));
    } else if (method == HIGHLIGHTS) {
        rpc_json_reply(id, python_wire_highlights(&refs));
    } else if (method == PREPARE_RENAME) {
        JsonValue result = {0};
        if (refs.name.len && !refs.rename_blocked_reason.len && refs.refs.len) {
            const PythonReference *first = &refs.refs.items[0];
            result = python_wire_range(first->line, first->col_start, first->col_end);
        }
        rpc_json_reply(id, result);
    } else {
        rename_references(id, request->uri, string_value(field(params, SV_LIT("newName"))), &refs);
    }
    python_lsp_references_free(&refs);
}

static JsonValue parse_response(Method method, PythonLspSource source) {
    if (method == SEMANTIC) {
        PythonSemanticTokens tokens = python_semantic_tokens(source.lines, source.count);
        PythonSemanticData data = python_semantic_encode(&tokens);
        JsonValue result = python_wire_semantic(&data);
        python_semantic_data_free(&data);
        python_semantic_tokens_free(&tokens);
        return result;
    }
    PythonParseResult parse = python_parse(source.lines, source.count);
    JsonValue result;
    if (method == SYMBOLS) {
        PythonSymbols symbols = python_lsp_symbols(source, parse.module);
        result = python_wire_symbols(source, &symbols);
        python_lsp_symbols_free(&symbols);
    } else {
        PythonFolds folds = python_lsp_folds(&parse);
        result = python_wire_folds(&folds);
        python_lsp_folds_free(&folds);
    }
    python_parse_result_free(&parse);
    return result;
}

static void analysis_request(PythonServer *server, const JsonValue *id, Method method, const Request *request,
                             const JsonValue *params, PythonLspSource source) {
    PythonLspDocument doc;
    python_lsp_document_init(&doc, source);
    const PythonExternalLookup lookup = {server->external, str_view(&server->python_path), request->directory};
    switch (method) {
    case COMPLETION: rpc_json_reply(id, completion(&doc, request, &lookup)); break;
    case HOVER: rpc_json_reply(id, hover(&doc, request->pos, &lookup)); break;
    case DEFINITION: rpc_json_reply(id, definition(&doc, request, &lookup)); break;
    case SIGNATURE: {
        PythonSignature signature = python_lsp_signature(&doc.analysis, &doc.parse.lex.tokens, request->pos);
        rpc_json_reply(id, python_wire_signature(&signature));
        python_lsp_signature_free(&signature);
        break;
    }
    default: references_request(id, method, request, params, &doc); break;
    }
    python_lsp_document_free(&doc);
}

static void dispatch_request(PythonServer *server, StrView name, const JsonValue *id, const JsonValue *params,
                             StrView uri) {
    Method method = request_method(name);
    if (method == UNKNOWN) {
        Str error = str_from(SV_LIT("Unsupported method: "));
        str_append(&error, name);
        rpc_json_reply_error(id, -32601, str_view(&error));
        str_free(&error);
    } else if (method == RESOLVE) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        LineViews lines = document_views(server, uri);
        PythonLspSource source = {lines.items, lines.len};
        if (method == SYMBOLS || method == FOLDS || method == SEMANTIC) {
            rpc_json_reply(id, parse_response(method, source));
        } else {
            Request request = request_at(uri, params);
            analysis_request(server, id, method, &request, params, source);
            str_free(&request.path);
        }
        array_free(&lines);
    }
}

static void settings(PythonServer *server, const JsonValue *options, bool changed) {
    const JsonValue *max_length = field(options, SV_LIT("maxLineLength"));
    const JsonValue *python = field(options, SV_LIT("pythonPath"));
    if (max_length) {
        server->max_line_length = int_value(max_length);
        if (changed) lsp_documents_visit(&server->documents, server, publish);
    }
    if (python) {
        str_set(&server->python_path, string_value(python));
        if (changed) python_external_cache_clear(server->external);
    }
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    PythonServer *server = context;
    const JsonValue *document = field(params, SV_LIT("textDocument"));
    StrView uri = string_value(field(document, SV_LIT("uri")));
    if (sv_eq_cstr(method, "initialize")) {
        settings(server, field(params, SV_LIT("initializationOptions")), false);
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "workspace/didChangeConfiguration")) {
        settings(server, field(field(params, SV_LIT("settings")), SV_LIT("python")), true);
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        lsp_documents_set(&server->documents, uri, string_value(field(document, SV_LIT("text"))));
        publish(server, uri);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = field(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            lsp_documents_set(&server->documents, uri, string_value(field(last, SV_LIT("text"))));
        }
        publish(server, uri);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        lsp_documents_remove(&server->documents, uri);
        rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), python_wire_diagnostics(uri, &(PythonTreeDiagnostics){0}));
    } else if (id && !sv_eq_cstr(method, "initialized") && !sv_eq_cstr(method, "textDocument/didSave") &&
               !sv_eq_cstr(method, "$/setTrace")) {
        dispatch_request(server, method, id, params, uri);
    }
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, handle);
}

static bool running(void *context) {
    const PythonServer *server = context;
    return server->running;
}

int main(void) {
    PythonServer server = {.external = python_external_cache_new(), .running = true, .exit_code = 1};
    lsp_documents_init(&server.documents);
    rpc_stdio_set_binary();
    rpc_stdio_run(&server, running, receive);
    lsp_documents_free(&server.documents);
    python_external_cache_free(server.external);
    str_free(&server.python_path);
    return server.exit_code;
}
