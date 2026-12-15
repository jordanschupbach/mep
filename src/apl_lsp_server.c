// JSON-RPC dispatch for mep-apl-lsp. Positions are UTF-8 byte offsets.
#include "apl_lsp_server.h"

#include <ctype.h>
#include <limits.h>

#include "apl_lsp.h"
#include "apl_lsp_index.h"
#include "base/map.h"
#include "base/mem.h"
#include "json.h"

struct AplServer {
    StrMap documents;  // URI -> owned analysis
    AplWorkspaceIndexC *index;
    bool running, shutting_down;
    int exit_code;
};

static JsonValue object(void) { return (JsonValue){.type = JSON_OBJECT}; }
static JsonValue array(void) { return (JsonValue){.type = JSON_ARRAY}; }

static const JsonValue *get(const JsonValue *parent, const char *key) {
    static const JsonValue null;
    const JsonValue *value = json_object_get(parent, sv_from_cstr(key));
    return value ? value : &null;
}

static StrView text(const JsonValue *value) {
    return value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int integer(const JsonValue *value) {
    if (value->type != JSON_NUMBER) return 0;
    if (!(value->number > (double)INT_MIN - 1.0 && value->number < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)value->number;
}

static JsonValue *member(JsonValue *parent, const char *key) {
    return json_object_set(parent, sv_from_cstr(key));
}

static void set_text(JsonValue *parent, const char *key, StrView value) { json_set_string(member(parent, key), value); }
static void set_string(JsonValue *parent, const char *key, const char *value) { set_text(parent, key, sv_from_cstr(value)); }
static void set_int(JsonValue *parent, const char *key, int value) { json_set_number(member(parent, key), value); }
static void set_bool(JsonValue *parent, const char *key, bool value) { json_set_bool(member(parent, key), value); }

/* These helpers take ownership of the supplied value. */
static void put(JsonValue *parent, const char *key, JsonValue value) {
    json_object_append(parent, sv_from_cstr(key), &value);
}

static void push(JsonValue *parent, JsonValue value) { *json_array_push(parent) = value; }

static JsonValue position(int line, int col) {
    JsonValue result = object();
    set_int(&result, "line", line);
    set_int(&result, "character", col);
    return result;
}

static JsonValue range_json(AplAnalysisRange span) {
    JsonValue result = object();
    put(&result, "start", position(span.line, span.col));
    put(&result, "end", position(span.end_line, span.end_col));
    return result;
}

static JsonValue markdown(StrView value) {
    JsonValue result = object();
    set_string(&result, "kind", "markdown");
    set_text(&result, "value", value);
    return result;
}

static JsonValue edit_json(AplAnalysisRange range, StrView replacement) {
    JsonValue edit = object();
    put(&edit, "range", range_json(range));
    set_text(&edit, "newText", replacement);
    return edit;
}

static void send(JsonValue message) {
    Str body = STR_INIT;
    json_dump(&body, &message);
    apl_server_send(str_view(&body));
    str_free(&body);
    json_free(&message);
}

static void respond(const JsonValue *id, const char *key, JsonValue result) {
    JsonValue message = object();
    set_string(&message, "jsonrpc", "2.0");
    json_copy(member(&message, "id"), id);
    put(&message, key, result);
    send(message);
}

static void reply(const JsonValue *id, JsonValue result) { respond(id, "result", result); }

static void reply_error(const JsonValue *id, int code, StrView message) {
    JsonValue error = object();
    set_int(&error, "code", code);
    set_text(&error, "message", message);
    respond(id, "error", error);
}

static void publish(StrView uri, const AplAnalysis *doc) {
    JsonValue diagnostics = array();
    if (doc) {
        for (size_t i = 0; i < doc->diagnostics.len; i++) {
            const AplAnalysisDiagnostic *d = &doc->diagnostics.items[i];
            JsonValue entry = object();
            put(&entry, "range", range_json(d->range));
            set_int(&entry, "severity", (int)d->severity);
            set_string(&entry, "code", d->code);
            set_string(&entry, "source", "apl");
            set_text(&entry, "message", str_view(&d->message));
            push(&diagnostics, entry);
        }
    }
    JsonValue params = object();
    set_text(&params, "uri", uri);
    put(&params, "diagnostics", diagnostics);
    JsonValue message = object();
    set_string(&message, "jsonrpc", "2.0");
    set_string(&message, "method", "textDocument/publishDiagnostics");
    put(&message, "params", params);
    send(message);
}

static JsonValue capabilities(void) {
    JsonValue sync = object();
    set_bool(&sync, "openClose", true);
    set_int(&sync, "change", 1);
    set_bool(&sync, "save", false);

    JsonValue completion = object();
    set_bool(&completion, "resolveProvider", false);
    JsonValue triggers = array();
    const char *const completion_keys[] = {".", "`", "⎕", ")", ":"};
    for (size_t i = 0; i < sizeof(completion_keys) / sizeof(*completion_keys); i++)
        json_set_string(json_array_push(&triggers), sv_from_cstr(completion_keys[i]));
    put(&completion, "triggerCharacters", triggers);

    JsonValue signature = object();
    triggers = array();
    json_set_string(json_array_push(&triggers), SV_LIT(" "));
    json_set_string(json_array_push(&triggers), SV_LIT("("));
    put(&signature, "triggerCharacters", triggers);

    JsonValue rename = object();
    set_bool(&rename, "prepareProvider", true);
    JsonValue caps = object();
    set_string(&caps, "positionEncoding", "utf-8");
    put(&caps, "textDocumentSync", sync);
    put(&caps, "completionProvider", completion);
    put(&caps, "signatureHelpProvider", signature);
    set_bool(&caps, "hoverProvider", true);
    set_bool(&caps, "documentSymbolProvider", true);
    set_bool(&caps, "foldingRangeProvider", true);
    set_bool(&caps, "definitionProvider", true);
    set_bool(&caps, "referencesProvider", true);
    set_bool(&caps, "documentHighlightProvider", true);
    put(&caps, "renameProvider", rename);
    set_bool(&caps, "documentFormattingProvider", true);
    set_bool(&caps, "documentRangeFormattingProvider", true);

    JsonValue info = object();
    set_string(&info, "name", "mep-apl-lsp");
    set_string(&info, "version", "1");
    JsonValue result = object();
    put(&result, "capabilities", caps);
    put(&result, "serverInfo", info);
    return result;
}

static int hex_digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static Str path_of_uri(StrView uri) {
    if (sv_starts_with(uri, SV_LIT("file://"))) uri = sv_tail(uri, 7);
    Str path = STR_INIT;
    for (size_t i = 0; i < uri.len; i++) {
        if (uri.ptr[i] == '%' && uri.len - i >= 3) {
            const int hi = hex_digit((unsigned char)uri.ptr[i + 1]);
            const int lo = hex_digit((unsigned char)uri.ptr[i + 2]);
            if (hi >= 0 && lo >= 0) {
                str_push(&path, (char)(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        str_push(&path, uri.ptr[i]);
    }
    return path;
}

static Str uri_of_path(StrView path) {
    Str uri = str_from(SV_LIT("file://"));
    const char *hex = "0123456789ABCDEF";
    for (size_t i = 0; i < path.len; i++) {
        const unsigned char c = (unsigned char)path.ptr[i];
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c >= 0x80) {
            str_push(&uri, path.ptr[i]);
        } else {
            str_push(&uri, '%');
            str_push(&uri, hex[c >> 4]);
            str_push(&uri, hex[c & 15]);
        }
    }
    return uri;
}

static AplAnalysis *set_document(AplServer *server, StrView uri, StrView source) {
    Str path = path_of_uri(uri);
    AplAnalysis *doc = apl_lsp_analyze_text(source, str_view(&path));
    AplAnalysis **slot = strmap_put(&server->documents, uri, NULL);
    apl_lsp_analysis_free(*slot);
    *slot = doc;
    apl_workspace_index_set_open(server->index, str_view(&path), apl_lsp_analysis_retain(doc));
    str_free(&path);
    return doc;
}

static const AplAnalysis *document(AplServer *server, StrView uri) {
    AplAnalysis **slot = strmap_get(&server->documents, uri);
    return slot ? *slot : set_document(server, uri, SV_LIT(""));
}

static AplIndexedViews workspace(AplServer *server, StrView uri) {
    Str path = path_of_uri(uri);
    AplIndexedViews views = apl_lsp_index_views(server->index, str_view(&path));
    str_free(&path);
    return views;
}

static JsonValue completion_json(AplServer *server, StrView uri, int line, int col) {
    const AplAnalysis *doc = document(server, uri);
    AplIndexedViews views = workspace(server, uri);
    AplQueryCompletions completions = apl_lsp_completions_at(doc, views.items, views.len, line, col);
    array_free(&views);

    JsonValue items = array();
    for (size_t i = 0; i < completions.items.len; i++) {
        const AplBuiltinCompletion *item = &completions.items.items[i];
        const StrView replacement = str_view(&item->insert_text);
        JsonValue entry = object();
        set_text(&entry, "label", str_view(&item->label));
        set_int(&entry, "kind", (int)item->kind);
        set_text(&entry, "insertText", replacement);
        set_int(&entry, "insertTextFormat", 1);
        if (item->filter_text.len) set_text(&entry, "filterText", str_view(&item->filter_text));
        if (item->detail.len) set_text(&entry, "detail", str_view(&item->detail));
        if (item->documentation.len) put(&entry, "documentation", markdown(str_view(&item->documentation)));
        Str sort_text = str_printf("%04zu", i);
        set_text(&entry, "sortText", str_view(&sort_text));
        str_free(&sort_text);
        put(&entry, "textEdit", edit_json((AplAnalysisRange){line, completions.start, line, completions.end}, replacement));
        push(&items, entry);
    }
    apl_lsp_builtin_completions_free(&completions.items);
    JsonValue result = object();
    set_bool(&result, "isIncomplete", false);
    put(&result, "items", items);
    return result;
}

static JsonValue hover_json(AplServer *server, StrView uri, int line, int col) {
    const AplAnalysis *doc = document(server, uri);
    AplIndexedViews views = workspace(server, uri);
    AplAnalysisHover hover = apl_lsp_hover(doc, views.items, views.len, line, col);
    array_free(&views);
    JsonValue result = {0};
    if (hover.found) {
        result = object();
        put(&result, "contents", markdown(str_view(&hover.text)));
        put(&result, "range", range_json(hover.range));
    }
    str_free(&hover.text);
    return result;
}

static JsonValue symbols_json(const AplAnalysis *doc) {
    AplOutline outline = apl_lsp_outline(&doc->resolve_view);
    JsonValue *nodes = xcalloc(outline.len, sizeof(*nodes));
    for (size_t i = outline.len; i > 0; i--) {
        const size_t index = i - 1;
        const AplOutlineEntry *symbol = &outline.items[index];
        const AplAnalysisDefinition *def = &doc->definitions.items[symbol->definition];
        JsonValue entry = object();
        set_text(&entry, "name", symbol->name);
        if (symbol->detail.len) set_text(&entry, "detail", symbol->detail);
        set_int(&entry, "kind", (int)symbol->kind);
        put(&entry, "range", range_json(def->range));
        put(&entry, "selectionRange", range_json(def->selection));
        if (nodes[index].type != JSON_NULL) put(&entry, "children", nodes[index]);
        nodes[index] = (JsonValue){0};
        if (symbol->parent >= 0) push(&nodes[symbol->parent], entry);
        else nodes[index] = entry;
    }
    JsonValue result = array();
    for (size_t i = 0; i < outline.len; i++) {
        if (nodes[i].type == JSON_OBJECT) push(&result, nodes[i]);
    }
    free(nodes);
    apl_lsp_outline_free(&outline);
    return result;
}

static JsonValue folds_json(const AplAnalysis *doc) {
    JsonValue result = array();
    for (size_t i = 0; i < doc->folds.len; i++) {
        const AplAnalysisFold *fold = &doc->folds.items[i];
        JsonValue entry = object();
        set_int(&entry, "startLine", fold->first);
        set_int(&entry, "endLine", fold->last);
        if (fold->comment) set_string(&entry, "kind", "comment");
        push(&result, entry);
    }
    return result;
}

static JsonValue definitions_json(AplServer *server, StrView uri, int line, int col) {
    const AplAnalysis *doc = document(server, uri);
    AplIndexedViews views = workspace(server, uri);
    AplQueryLocations locations = apl_lsp_definition_at(doc, views.items, views.len, line, col);
    array_free(&views);
    JsonValue result = locations.len ? array() : (JsonValue){0};
    for (size_t i = 0; i < locations.len; i++) {
        const AplQueryLocation *location = &locations.items[i];
        Str encoded = location->path.len ? uri_of_path(location->path) : (Str){0};
        JsonValue entry = object();
        set_text(&entry, "uri", location->path.len ? str_view(&encoded) : uri);
        put(&entry, "range", range_json(location->range));
        push(&result, entry);
        str_free(&encoded);
    }
    array_free(&locations);
    return result;
}

static JsonValue references_json(const AplAnalysis *doc, StrView uri, int line, int col, bool declarations,
                                 bool highlights) {
    AplQueryReferences references = apl_lsp_references_at(doc, line, col);
    JsonValue result = array();
    for (size_t i = 0; i < references.len; i++) {
        const AplQueryReference *ref = &references.items[i];
        if (ref->is_definition && !declarations) continue;
        JsonValue entry = object();
        if (!highlights) set_text(&entry, "uri", uri);
        put(&entry, "range", range_json(ref->range));
        if (highlights) set_int(&entry, "kind", ref->is_definition ? 3 : 2);
        push(&result, entry);
    }
    array_free(&references);
    return result;
}

static JsonValue prepare_rename_json(const AplAnalysis *doc, int line, int col) {
    const AplQueryRenameTarget target = apl_lsp_prepare_rename(doc, line, col);
    if (!target.found) return (JsonValue){0};
    JsonValue result = object();
    put(&result, "range", range_json(target.range));
    set_text(&result, "placeholder", target.placeholder);
    return result;
}

static void rename_reply(const JsonValue *id, const AplAnalysis *doc, StrView uri, int line, int col, StrView name) {
    AplQueryRename rename = apl_lsp_rename_at(doc, line, col, name);
    if (rename.error.len) {
        reply_error(id, -32803, str_view(&rename.error));
    } else {
        JsonValue edits = array();
        for (size_t i = 0; i < rename.ranges.len; i++) push(&edits, edit_json(rename.ranges.items[i], name));
        JsonValue changes = object();
        json_object_append(&changes, uri, &edits);
        JsonValue result = object();
        put(&result, "changes", changes);
        reply(id, result);
    }
    array_free(&rename.ranges);
    str_free(&rename.error);
}

static void formatting_reply(const JsonValue *id, const AplAnalysis *doc) {
    ARRAY(StrView) lines = {0};
    array_reserve(&lines, doc->lines.len);
    for (size_t i = 0; i < doc->lines.len; i++) array_push(&lines, str_view(&doc->lines.items[i]));
    AplLspFormatEdit edit = apl_lsp_format_edit(lines.items, lines.len, 100);
    array_free(&lines);
    if (edit.error.len) {
        reply_error(id, -32803, str_view(&edit.error));
    } else {
        JsonValue edits = array();
        if (edit.has_edit)
            push(&edits, edit_json((AplAnalysisRange){edit.line, edit.col, edit.end_line, edit.end_col}, str_view(&edit.new_text)));
        reply(id, edits);
    }
    apl_lsp_format_edit_free(&edit);
}

static JsonValue signature_json(AplServer *server, StrView uri, int line, int col) {
    const AplAnalysis *doc = document(server, uri);
    AplIndexedViews views = workspace(server, uri);
    AplQuerySignature query = apl_lsp_signature_at(doc, views.items, views.len, line, col);
    array_free(&views);
    if (!query.found) return (JsonValue){0};
    JsonValue parameters = array();
    for (size_t i = 0; i < query.signature.param_count; i++) {
        JsonValue parameter = object();
        set_text(&parameter, "label", query.signature.params[i]);
        push(&parameters, parameter);
    }
    JsonValue signature = object();
    set_text(&signature, "label", str_view(&query.signature.label));
    if (query.documentation.len) put(&signature, "documentation", markdown(query.documentation));
    put(&signature, "parameters", parameters);
    JsonValue signatures = array();
    push(&signatures, signature);
    JsonValue result = object();
    put(&result, "signatures", signatures);
    set_int(&result, "activeSignature", 0);
    set_int(&result, "activeParameter", query.signature.active_param);
    str_free(&query.signature.label);
    return result;
}

static void dispatch(AplServer *server, const JsonValue *message) {
    const StrView method = text(get(message, "method"));
    const JsonValue *params = get(message, "params");
    const JsonValue *id = get(message, "id");
    const JsonValue *doc = get(params, "textDocument");
    const StrView uri = text(get(doc, "uri"));
    if (sv_eq(method, SV_LIT("initialize"))) {
        StrView root_uri = text(get(params, "rootUri"));
        if (!root_uri.len) root_uri = text(get(params, "rootPath"));
        Str root = path_of_uri(root_uri);
        apl_workspace_index_set_root(server->index, str_view(&root));
        str_free(&root);
        reply(id, capabilities());
    } else if (sv_eq(method, SV_LIT("shutdown"))) {
        server->shutting_down = true;
        reply(id, (JsonValue){0});
    } else if (sv_eq(method, SV_LIT("exit"))) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq(method, SV_LIT("initialized")) || sv_eq(method, SV_LIT("workspace/didChangeConfiguration")) ||
               sv_eq(method, SV_LIT("$/setTrace"))) {
        return;
    } else if (sv_eq(method, SV_LIT("textDocument/didSave"))) {
        Str path = path_of_uri(uri);
        apl_workspace_index_refresh(server->index, str_view(&path));
        str_free(&path);
    } else if (sv_eq(method, SV_LIT("textDocument/didOpen"))) {
        publish(uri, set_document(server, uri, text(get(doc, "text"))));
    } else if (sv_eq(method, SV_LIT("textDocument/didChange"))) {
        const JsonValue *changes = get(params, "contentChanges");
        if (changes->type == JSON_ARRAY && changes->len)
            set_document(server, uri, text(get(&changes->items[changes->len - 1], "text")));
        publish(uri, document(server, uri));
    } else if (sv_eq(method, SV_LIT("textDocument/didClose"))) {
        AplAnalysis *old;
        if (strmap_remove(&server->documents, uri, &old)) apl_lsp_analysis_free(old);
        Str path = path_of_uri(uri);
        apl_workspace_index_close(server->index, str_view(&path));
        str_free(&path);
        publish(uri, NULL);
    } else if (json_object_get(message, SV_LIT("id"))) {
        const JsonValue *pos = get(params, "position");
        const int line = integer(get(pos, "line"));
        const int col = integer(get(pos, "character"));
        if (sv_eq(method, SV_LIT("textDocument/completion"))) {
            reply(id, completion_json(server, uri, line, col));
        } else if (sv_eq(method, SV_LIT("textDocument/hover"))) {
            reply(id, hover_json(server, uri, line, col));
        } else if (sv_eq(method, SV_LIT("textDocument/documentSymbol"))) {
            reply(id, symbols_json(document(server, uri)));
        } else if (sv_eq(method, SV_LIT("textDocument/foldingRange"))) {
            reply(id, folds_json(document(server, uri)));
        } else if (sv_eq(method, SV_LIT("textDocument/definition"))) {
            reply(id, definitions_json(server, uri, line, col));
        } else if (sv_eq(method, SV_LIT("textDocument/references"))) {
            const JsonValue *include = get(get(params, "context"), "includeDeclaration");
            const bool declarations = !json_object_get(params, SV_LIT("context")) || (include->type == JSON_BOOL && include->boolean);
            reply(id, references_json(document(server, uri), uri, line, col, declarations, false));
        } else if (sv_eq(method, SV_LIT("textDocument/documentHighlight"))) {
            reply(id, references_json(document(server, uri), uri, line, col, true, true));
        } else if (sv_eq(method, SV_LIT("textDocument/signatureHelp"))) {
            reply(id, signature_json(server, uri, line, col));
        } else if (sv_eq(method, SV_LIT("textDocument/prepareRename"))) {
            reply(id, prepare_rename_json(document(server, uri), line, col));
        } else if (sv_eq(method, SV_LIT("textDocument/rename"))) {
            rename_reply(id, document(server, uri), uri, line, col, text(get(params, "newName")));
        } else if (sv_eq(method, SV_LIT("textDocument/formatting")) || sv_eq(method, SV_LIT("textDocument/rangeFormatting"))) {
            formatting_reply(id, document(server, uri));
        } else if (sv_eq(method, SV_LIT("completionItem/resolve"))) {
            JsonValue copy = {0};
            json_copy(&copy, params);
            reply(id, copy);
        } else {
            Str error = str_from(SV_LIT("Unsupported method: "));
            str_append(&error, method);
            reply_error(id, -32601, str_view(&error));
            str_free(&error);
        }
    }
}

AplServer *apl_server_create(void) {
    AplServer *server = xcalloc(1, sizeof(*server));
    strmap_init(&server->documents, sizeof(AplAnalysis *));
    server->index = apl_lsp_analysis_index_create();
    server->running = true;
    server->exit_code = 1;
    return server;
}

void apl_server_free(AplServer *server) {
    for (size_t i = 0; i < strmap_len(&server->documents); i++) {
        AplAnalysis **slot = strmap_value_at(&server->documents, i);
        apl_lsp_analysis_free(*slot);
    }
    strmap_free(&server->documents);
    apl_workspace_index_free(server->index);
    free(server);
}

bool apl_server_running(const AplServer *server) { return server->running; }
int apl_server_exit_code(const AplServer *server) { return server->exit_code; }

void apl_server_handle(void *server, StrView body) {
    JsonValue message = {0};
    if (json_parse(body, &message)) dispatch(server, &message);
    json_free(&message);
}
