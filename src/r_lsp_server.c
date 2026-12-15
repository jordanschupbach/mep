// Standalone R language server with full document sync and byte positions.
#include "r_lsp.h"
#include "r_lsp_help.h"

#include "lsp_documents.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <limits.h>

typedef struct {
    LspDocuments documents;
    StrMap help_cache;
    int exit_code;
    bool running, shutting_down;
} RServer;

typedef ARRAY(StrView) LineViews;

typedef struct {
    StrView uri, directory;
    int line, col;
    Str path;
    LineViews lines;
} Request;

static const JsonValue *field(const JsonValue *value, StrView key) {
    return value ? json_object_get(value, key) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    return value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1
               ? (int)value->number : INT_MIN;
}

static Request request_for(const RServer *server, StrView uri, const JsonValue *params) {
    const JsonValue *position = field(params, SV_LIT("position"));
    Request request = {
        .uri = uri,
        .line = int_value(field(position, SV_LIT("line"))),
        .col = int_value(field(position, SV_LIT("character"))),
        .path = lsp_uri_to_path(uri),
    };
    StrView filename;
    lsp_document_path_parts(str_view(&request.path), &request.directory, &filename);
    const StrList *lines = lsp_documents_get(&server->documents, uri);
    if (!lines) {
        array_push(&request.lines, SV_LIT(""));
    } else {
        array_reserve(&request.lines, lines->len);
        for (size_t i = 0; i < lines->len; ++i) array_push(&request.lines, str_view(&lines->items[i]));
    }
    return request;
}

static void request_free(Request *request) {
    array_free(&request->lines);
    str_free(&request->path);
}

static JsonValue position(int line, int col) {
    JsonValue value = {0};
    json_set_number(json_object_set(&value, SV_LIT("line")), line);
    json_set_number(json_object_set(&value, SV_LIT("character")), col);
    return value;
}

static JsonValue range(RLexRange range) {
    JsonValue value = {0};
    *json_object_set(&value, SV_LIT("start")) = position(range.line, range.col);
    *json_object_set(&value, SV_LIT("end")) = position(range.end_line, range.end_col);
    return value;
}

static void triggers(JsonValue *provider, StrView characters) {
    JsonValue *values = json_object_set(provider, SV_LIT("triggerCharacters"));
    for (size_t i = 0; i < characters.len; ++i) json_set_string(json_array_push(values), sv_sub(characters, i, 1));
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
    triggers(completion, SV_LIT("$@:(,%"));
    triggers(json_object_set(caps, SV_LIT("signatureHelpProvider")), SV_LIT("(,"));
    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); ++i) {
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    }
    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-r-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}

static void publish(StrView uri, const RDiagnostics *diagnostics) {
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    JsonValue *items = json_object_set(&note, SV_LIT("diagnostics"));
    json_set_array(items);
    for (size_t i = 0; i < diagnostics->len; ++i) {
        const RDiagnostic *diag = &diagnostics->items[i];
        JsonValue *item = json_array_push(items);
        *json_object_set(item, SV_LIT("range")) = range(diag->range);
        json_set_number(json_object_set(item, SV_LIT("severity")), diag->severity);
        json_set_string(json_object_set(item, SV_LIT("code")), sv_from_cstr(diag->code));
        json_set_string(json_object_set(item, SV_LIT("source")), SV_LIT("R"));
        json_set_string(json_object_set(item, SV_LIT("message")), str_view(&diag->message));
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static void publish_document(const RServer *server, StrView uri) {
    Request request = request_for(server, uri, NULL);
    RLspDocument document;
    r_lsp_document_init(&document, request.lines.items, request.lines.len, request.directory, request.directory.len != 0);
    RDiagnostics diagnostics = r_lsp_document_diagnostics(&document);
    publish(uri, &diagnostics);
    r_lsp_diagnostics_free(&diagnostics);
    r_lsp_document_free(&document);
    request_free(&request);
}

static JsonValue completion(const Request *request) {
    RCompletions items = r_lsp_completions(request->lines.items, request->lines.len, request->line, request->col,
                                          request->directory, request->directory.len != 0);
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    JsonValue *array = json_object_set(&result, SV_LIT("items"));
    json_set_array(array);
    for (size_t i = 0; i < items.len; ++i) {
        const RCompletion *value = &items.items[i];
        JsonValue *item = json_array_push(array);
        StrView text = str_view(&value->insert_text);
        json_set_string(json_object_set(item, SV_LIT("label")), str_view(&value->label));
        json_set_number(json_object_set(item, SV_LIT("kind")), value->kind);
        json_set_string(json_object_set(item, SV_LIT("insertText")), text);
        json_set_number(json_object_set(item, SV_LIT("insertTextFormat")), 1);
        if (value->detail.len) json_set_string(json_object_set(item, SV_LIT("detail")), str_view(&value->detail));
        if (value->documentation.len) {
            json_set_string(json_object_set(item, SV_LIT("documentation")), str_view(&value->documentation));
        }
        Str order = str_printf("%04zu", i);
        json_set_string(json_object_set(item, SV_LIT("sortText")), str_view(&order));
        str_free(&order);
        JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
        *json_object_set(edit, SV_LIT("range")) =
            range((RLexRange){request->line, value->replace_start, request->line, value->replace_end});
        json_set_string(json_object_set(edit, SV_LIT("newText")), text);
    }
    r_lsp_completions_free(&items);
    return result;
}

static void cache_key_part(Str *key, StrView field_text) {
    str_appendf(key, "%zu:", field_text.len);
    str_append(key, field_text);
}

static void clear_help(StrMap *cache) {
    for (size_t i = 0; i < strmap_len(cache); ++i) str_free(strmap_value_at(cache, i));
    strmap_clear(cache);
}

static StrView installed_help(RServer *server, const RHover *hover, StrView directory) {
    LineViews packages = {0};
    Str key = {0};
    StrView topic = str_view(&hover->help_topic), package = str_view(&hover->help_package);
    StrView fallback = str_view(&hover->help_fallback_topic);
    cache_key_part(&key, directory);
    cache_key_part(&key, topic);
    cache_key_part(&key, package);
    cache_key_part(&key, hover->help_member ? SV_LIT("member") : SV_LIT(""));
    cache_key_part(&key, fallback);
    for (size_t i = 0; i < hover->help_packages.len; ++i) {
        StrView item = str_view(&hover->help_packages.items[i]);
        array_push(&packages, item);
        cache_key_part(&key, item);
    }
    Str *answer = strmap_get(&server->help_cache, str_view(&key));
    if (!answer) {
        if (strmap_len(&server->help_cache) >= 256) clear_help(&server->help_cache);
        answer = strmap_put(&server->help_cache, str_view(&key), NULL);
        const RLspHelpQuery query = {topic, package, fallback, packages.items, packages.len, hover->help_member};
        *answer = r_lsp_installed_help(&query, directory);
    }
    str_free(&key);
    array_free(&packages);
    return str_view(answer);
}

static JsonValue hover_at(RServer *server, const Request *request) {
    RHover hover = r_lsp_hover(request->lines.items, request->lines.len, request->line, request->col);
    StrView text = str_view(&hover.text);
    bool found = hover.found;
    if (!found && hover.help_topic.len) {
        text = installed_help(server, &hover, request->directory);
        found = text.len != 0;
    }
    JsonValue result = {0};
    if (found) {
        JsonValue *contents = json_object_set(&result, SV_LIT("contents"));
        json_set_string(json_object_set(contents, SV_LIT("kind")), SV_LIT("plaintext"));
        json_set_string(json_object_set(contents, SV_LIT("value")), text);
        *json_object_set(&result, SV_LIT("range")) = range(hover.range);
    }
    r_lsp_hover_free(&hover);
    return result;
}

static JsonValue symbols_response(const Request *request, const RAst *ast) {
    ROutlineSymbols symbols = r_lsp_symbols(ast, request->lines.items, request->lines.len);
    ARRAY(JsonValue) nodes = {0};
    array_resize(&nodes, symbols.len);
    // The original wire order visits siblings from last to first while building parents.
    for (size_t i = symbols.len; i-- > 0;) {
        const ROutlineSymbol *symbol = &symbols.items[i];
        JsonValue item = {0};
        json_set_string(json_object_set(&item, SV_LIT("name")), str_view(&symbol->name));
        if (symbol->detail.len) json_set_string(json_object_set(&item, SV_LIT("detail")), str_view(&symbol->detail));
        json_set_number(json_object_set(&item, SV_LIT("kind")), symbol->kind);
        size_t last = (size_t)symbol->range.end_line;
        if (last >= request->lines.len) last = request->lines.len - 1;
        *json_object_set(&item, SV_LIT("range")) =
            range((RLexRange){symbol->range.line, 0, (int)last, (int)request->lines.items[last].len});
        *json_object_set(&item, SV_LIT("selectionRange")) = range(symbol->selection);
        if (nodes.items[i].type != JSON_NULL) {
            *json_object_set(&item, SV_LIT("children")) = nodes.items[i];
            nodes.items[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < nodes.len) {
            *json_array_push(&nodes.items[symbol->parent]) = item;
        } else {
            nodes.items[i] = item;
        }
    }
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < symbols.len; ++i) {
        if (symbols.items[i].parent < 0 && nodes.items[i].type == JSON_OBJECT) {
            *json_array_push(&result) = nodes.items[i];
        } else {
            json_free(&nodes.items[i]);
        }
    }
    array_free(&nodes);
    r_lsp_symbols_free(&symbols);
    return result;
}

static JsonValue folds_response(const Request *request, const RAst *ast) {
    ROutlineFolds folds = r_lsp_folds(ast, request->lines.items, request->lines.len);
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < folds.len; ++i) {
        const ROutlineFold *fold = &folds.items[i];
        JsonValue *item = json_array_push(&result);
        json_set_number(json_object_set(item, SV_LIT("startLine")), fold->start_line);
        json_set_number(json_object_set(item, SV_LIT("endLine")), fold->end_line);
        if (*fold->kind) json_set_string(json_object_set(item, SV_LIT("kind")), sv_from_cstr(fold->kind));
    }
    r_lsp_folds_free(&folds);
    return result;
}

static JsonValue definition(const Request *request, const RLspDocument *document) {
    RDefinition location = r_lsp_definition(&document->ast, &document->scopes, request->line, request->col,
                                             request->directory);
    JsonValue result = {0};
    if (location.found) {
        Str file_uri = location.path.len ? lsp_path_to_uri(str_view(&location.path)) : (Str){0};
        json_set_string(json_object_set(&result, SV_LIT("uri")), file_uri.len ? str_view(&file_uri) : request->uri);
        *json_object_set(&result, SV_LIT("range")) = range(location.range);
        str_free(&file_uri);
    }
    str_free(&location.path);
    return result;
}

static JsonValue references(const Request *request, const RLspDocument *document, bool highlight,
                            const JsonValue *params) {
    const JsonValue *context = field(params, SV_LIT("context"));
    const JsonValue *include = field(context, SV_LIT("includeDeclaration"));
    bool include_decl = !context || (include && include->type == JSON_BOOL && include->boolean);
    RReferences refs = r_lsp_references(&document->scopes, request->line, request->col);
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < refs.len; ++i) {
        const RReference *ref = &refs.items[i];
        if (!highlight && !include_decl && ref->definition) continue;
        JsonValue *item = json_array_push(&result);
        if (!highlight) json_set_string(json_object_set(item, SV_LIT("uri")), request->uri);
        *json_object_set(item, SV_LIT("range")) = range(ref->range);
        if (highlight) json_set_number(json_object_set(item, SV_LIT("kind")), ref->write ? 3 : 2);
    }
    r_lsp_references_free(&refs);
    return result;
}

static JsonValue signature_help(const Request *request) {
    RSignature value = r_lsp_signature(request->lines.items, request->lines.len, request->line, request->col);
    JsonValue result = {0};
    if (value.label.len) {
        JsonValue *signature = json_array_push(json_object_set(&result, SV_LIT("signatures")));
        json_set_string(json_object_set(signature, SV_LIT("label")), str_view(&value.label));
        if (value.documentation.len) {
            json_set_string(json_object_set(signature, SV_LIT("documentation")), str_view(&value.documentation));
        }
        JsonValue *parameters = json_object_set(signature, SV_LIT("parameters"));
        json_set_array(parameters);
        for (size_t i = 0; i < value.params.len; ++i) {
            JsonValue *item = json_array_push(parameters);
            json_set_string(json_object_set(item, SV_LIT("label")), str_view(&value.params.items[i]));
        }
        if (value.active_param >= 0) {
            json_set_number(json_object_set(signature, SV_LIT("activeParameter")), value.active_param);
        }
        json_set_number(json_object_set(&result, SV_LIT("activeSignature")), 0);
        if (value.active_param >= 0) {
            json_set_number(json_object_set(&result, SV_LIT("activeParameter")), value.active_param);
        }
    }
    r_lsp_signature_free(&value);
    return result;
}

typedef enum {
    COMPLETION, HOVER, SYMBOLS, FOLDS, DEFINITION, REFERENCES, HIGHLIGHTS, SIGNATURE, RESOLVE, UNKNOWN,
} Method;

static Method request_method(StrView name) {
    static const struct { const char *name; Method method; } methods[] = {
        {"textDocument/completion", COMPLETION}, {"textDocument/hover", HOVER},
        {"textDocument/documentSymbol", SYMBOLS}, {"textDocument/foldingRange", FOLDS},
        {"textDocument/definition", DEFINITION}, {"textDocument/references", REFERENCES},
        {"textDocument/documentHighlight", HIGHLIGHTS}, {"textDocument/signatureHelp", SIGNATURE},
        {"completionItem/resolve", RESOLVE},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        if (sv_eq_cstr(name, methods[i].name)) return methods[i].method;
    }
    return UNKNOWN;
}

static JsonValue response(RServer *server, const Request *request, Method method, const JsonValue *params) {
    switch (method) {
    case COMPLETION: return completion(request);
    case HOVER: return hover_at(server, request);
    case SIGNATURE: return signature_help(request);
    case SYMBOLS:
    case FOLDS: {
        RAst ast = r_lsp_parse(request->lines.items, request->lines.len);
        JsonValue result = method == SYMBOLS ? symbols_response(request, &ast) : folds_response(request, &ast);
        r_lsp_parse_free(&ast);
        return result;
    }
    case DEFINITION:
    case REFERENCES:
    case HIGHLIGHTS: {
        RLspDocument document;
        bool check = method == DEFINITION && request->directory.len != 0;
        r_lsp_document_init(&document, request->lines.items, request->lines.len, request->directory, check);
        JsonValue result = method == DEFINITION ? definition(request, &document)
                                                : references(request, &document, method == HIGHLIGHTS, params);
        r_lsp_document_free(&document);
        return result;
    }
    default: return (JsonValue){0};
    }
}

static void dispatch(RServer *server, StrView uri, StrView name, const JsonValue *id, const JsonValue *params) {
    Method method = request_method(name);
    if (method == UNKNOWN) {
        Str message = str_from(SV_LIT("Unsupported method: "));
        str_append(&message, name);
        rpc_json_reply_error(id, -32601, str_view(&message));
        str_free(&message);
    } else if (method == RESOLVE) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        Request request = request_for(server, uri, params);
        rpc_json_reply(id, response(server, &request, method, params));
        request_free(&request);
    }
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    RServer *server = context;
    const JsonValue *document = field(params, SV_LIT("textDocument"));
    StrView uri = string_value(field(document, SV_LIT("uri")));
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        lsp_documents_set(&server->documents, uri, string_value(field(document, SV_LIT("text"))));
        publish_document(server, uri);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = field(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            lsp_documents_set(&server->documents, uri, string_value(field(last, SV_LIT("text"))));
        }
        publish_document(server, uri);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        lsp_documents_remove(&server->documents, uri);
        publish(uri, &(RDiagnostics){0});
    } else if (id && !sv_eq_cstr(method, "initialized") && !sv_eq_cstr(method, "workspace/didChangeConfiguration") &&
               !sv_eq_cstr(method, "textDocument/didSave") && !sv_eq_cstr(method, "$/setTrace")) {
        dispatch(server, uri, method, id, params);
    }
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, handle);
}

static bool running(void *context) {
    const RServer *server = context;
    return server->running;
}

int main(void) {
    RServer server = {.exit_code = 1, .running = true};
    lsp_documents_init(&server.documents);
    strmap_init(&server.help_cache, sizeof(Str));
    rpc_stdio_set_binary();
    rpc_stdio_run(&server, running, receive);
    clear_help(&server.help_cache);
    strmap_free(&server.help_cache);
    lsp_documents_free(&server.documents);
    return server.exit_code;
}
