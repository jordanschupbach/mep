// OCaml language server on stdio. Positions are UTF-8 byte offsets.
#include "ocaml_lsp_analysis.h"
#include "ocaml_lsp_cache.h"
#include "ocaml_lsp_cli.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "base/map.h"
#include "base/mem.h"
#include "json.h"
#include "rpc_framing.h"

typedef struct Server {
    StrMap documents;
    bool running, shutting_down;
    int exit_code;
} Server;

static JsonValue object(void) {
    return (JsonValue){.type = JSON_OBJECT};
}

static JsonValue array(void) {
    return (JsonValue){.type = JSON_ARRAY};
}

static const JsonValue *get(const JsonValue *parent, const char *key) {
    static const JsonValue null_value;
    const JsonValue *value = json_object_get(parent, sv_from_cstr(key));
    return value ? value : &null_value;
}

static StrView text(const JsonValue *value) {
    return value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int integer(const JsonValue *value) {
    if (value->type != JSON_NUMBER) return 0;
    const double number = value->number;
    if (!(number > (double)INT_MIN - 1.0 && number < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)number;
}

static JsonValue *member(JsonValue *parent, const char *key) {
    return json_object_set(parent, sv_from_cstr(key));
}

static void set_text(JsonValue *parent, const char *key, StrView value) {
    json_set_string(member(parent, key), value);
}

static void set_string(JsonValue *parent, const char *key, const char *value) {
    set_text(parent, key, sv_from_cstr(value));
}

static void set_int(JsonValue *parent, const char *key, int value) {
    json_set_number(member(parent, key), value);
}

static void set_bool(JsonValue *parent, const char *key, bool value) {
    json_set_bool(member(parent, key), value);
}

// The supplied value is moved into a new member or array element.
static void put(JsonValue *parent, const char *key, JsonValue value) {
    json_object_append(parent, sv_from_cstr(key), &value);
}

static void push(JsonValue *parent, JsonValue value) {
    *json_array_push(parent) = value;
}

static JsonValue position(int line, int column) {
    JsonValue result = object();
    set_int(&result, "line", line);
    set_int(&result, "character", column);
    return result;
}

static JsonValue range_json(OcamlNavigationRange range) {
    JsonValue result = object();
    put(&result, "start", position(range.line, range.column));
    put(&result, "end", position(range.end_line, range.end_column));
    return result;
}

static JsonValue markdown(StrView value) {
    JsonValue result = object();
    set_string(&result, "kind", "markdown");
    set_text(&result, "value", value);
    return result;
}

static JsonValue edits_json(const OcamlEdits *edits) {
    JsonValue result = array();
    for (size_t i = 0; i < edits->edits.len; ++i) {
        const OcamlEdit *edit = &edits->edits.items[i];
        JsonValue item = object();
        put(&item, "range", range_json((OcamlNavigationRange){edit->line, edit->col, edit->end_line, edit->end_col}));
        set_text(&item, "newText", str_view(&edit->text));
        push(&result, item);
    }
    return result;
}

static void send(JsonValue message) {
    Str json = STR_INIT, frame = STR_INIT;
    json_dump(&json, &message);
    rpc_frame_message(&frame, str_view(&json));
    fwrite(str_cstr(&frame), 1, frame.len, stdout);
    fflush(stdout);
    str_free(&frame);
    str_free(&json);
    json_free(&message);
}

static void respond(const JsonValue *id, const char *key, JsonValue result) {
    JsonValue message = object();
    set_string(&message, "jsonrpc", "2.0");
    json_copy(member(&message, "id"), id);
    put(&message, key, result);
    send(message);
}

static void reply(const JsonValue *id, JsonValue result) {
    respond(id, "result", result);
}

static void reply_error(const JsonValue *id, int code, StrView text_value) {
    JsonValue error = object();
    set_int(&error, "code", code);
    set_text(&error, "message", text_value);
    respond(id, "error", error);
}

static void publish_diagnostics(StrView uri, JsonValue diagnostics) {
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

    JsonValue completion = object(), completion_triggers = array();
    set_bool(&completion, "resolveProvider", false);
    json_set_string(json_array_push(&completion_triggers), SV_LIT("."));
    put(&completion, "triggerCharacters", completion_triggers);

    JsonValue signature = object(), signature_triggers = array();
    json_set_string(json_array_push(&signature_triggers), SV_LIT("("));
    json_set_string(json_array_push(&signature_triggers), SV_LIT(","));
    put(&signature, "triggerCharacters", signature_triggers);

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
    set_bool(&caps, "declarationProvider", true);
    set_bool(&caps, "referencesProvider", true);
    set_bool(&caps, "documentHighlightProvider", true);
    put(&caps, "renameProvider", rename);
    set_bool(&caps, "documentFormattingProvider", true);
    set_bool(&caps, "documentRangeFormattingProvider", true);

    JsonValue info = object(), result = object();
    set_string(&info, "name", "mep-ocaml-lsp");
    set_string(&info, "version", "1");
    put(&result, "capabilities", caps);
    put(&result, "serverInfo", info);
    return result;
}

static unsigned hex_value(unsigned char c) {
    return isdigit(c) ? (unsigned)(c - '0') : (unsigned)(tolower(c) - 'a' + 10);
}

static Str path_of(StrView uri) {
    Str path = STR_INIT;
    if (!sv_starts_with(uri, SV_LIT("file://"))) return path;
    for (size_t i = 7; i < uri.len; ++i) {
        char c = uri.ptr[i];
        if (c == '%' && uri.len - i > 2) {
            const unsigned char high = (unsigned char)uri.ptr[i + 1], low = (unsigned char)uri.ptr[i + 2];
            if (isxdigit(high) && isxdigit(low)) {
                c = (char)(hex_value(high) * 16 + hex_value(low));
                i += 2;
            }
        }
        str_push(&path, c);
    }
    return path;
}

static Str uri_for(StrView path) {
    Str uri = str_from_cstr("file://");
    for (size_t i = 0; i < path.len; ++i) {
        const unsigned char c = (unsigned char)path.ptr[i];
        if (isalnum(c) || strchr("/-_.~", c)) str_push(&uri, (char)c);
        else str_appendf(&uri, "%%%02X", (unsigned)c);
    }
    return uri;
}

static StrView document_uri(const JsonValue *params) {
    return text(get(get(params, "textDocument"), "uri"));
}

static int request_line(const JsonValue *params) {
    return integer(get(get(params, "position"), "line"));
}

static int request_column(const JsonValue *params) {
    return integer(get(get(params, "position"), "character"));
}

static OcamlDocument *set_document(Server *server, StrView uri, StrView source) {
    Str path = path_of(uri);
    OcamlDocument *document = ocaml_analysis_open_text(source, str_view(&path));
    str_free(&path);
    OcamlDocument **slot = strmap_put(&server->documents, uri, NULL);
    ocaml_analysis_close(*slot);
    *slot = document;
    return document;
}

static const OcamlDocument *document_at(Server *server, StrView uri) {
    OcamlDocument **slot = strmap_get(&server->documents, uri);
    return slot ? *slot : set_document(server, uri, SV_LIT(""));
}

static JsonValue diagnostics_json(const OcamlDocument *doc) {
    OcamlDiagnostics diagnostics = ocaml_analysis_diagnostics(doc);
    JsonValue result = array();
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const OcamlDiagnostic *d = &diagnostics.items[i];
        JsonValue item = object();
        put(&item, "range", range_json((OcamlNavigationRange){(int)d->start.row, (int)d->start.column,
                                                              (int)d->end.row, (int)d->end.column}));
        set_int(&item, "severity", (int)d->severity);
        set_string(&item, "code", d->code);
        set_string(&item, "source", "ocaml");
        set_text(&item, "message", str_view(&d->message));
        if (d->unnecessary || d->deprecated) {
            JsonValue tags = array();
            if (d->unnecessary) json_set_number(json_array_push(&tags), 1);
            if (d->deprecated) json_set_number(json_array_push(&tags), 2);
            put(&item, "tags", tags);
        }
        push(&result, item);
    }
    ocaml_lsp_diagnostics_free(&diagnostics);
    return result;
}

static JsonValue completion_json(const OcamlDocument *doc, int line, int column) {
    OcamlCompletions completions = ocaml_analysis_completions(doc, line, column);
    JsonValue items = array();
    for (size_t i = 0; i < completions.items.len; ++i) {
        const OcamlCompletion *entry = &completions.items.items[i];
        const StrView label = str_view(&entry->label);
        JsonValue item = object();
        set_text(&item, "label", label);
        set_int(&item, "kind", entry->kind);
        set_text(&item, "insertText", label);
        set_int(&item, "insertTextFormat", 1);
        if (entry->detail.len) set_text(&item, "detail", str_view(&entry->detail));
        if (entry->documentation.len) put(&item, "documentation", markdown(str_view(&entry->documentation)));
        char order[32];
        snprintf(order, sizeof order, "%04zu", i);
        set_string(&item, "sortText", order);
        JsonValue edit = object();
        put(&edit, "range", range_json((OcamlNavigationRange){line, completions.start, line, completions.end}));
        set_text(&edit, "newText", label);
        put(&item, "textEdit", edit);
        push(&items, item);
    }
    ocaml_lsp_completions_free(&completions);
    JsonValue result = object();
    set_bool(&result, "isIncomplete", false);
    put(&result, "items", items);
    return result;
}

static JsonValue hover_json(const OcamlDocument *doc, int line, int column) {
    OcamlHover hover = ocaml_analysis_hover(doc, line, column);
    JsonValue result = {0};
    if (hover.text.len) {
        put(&result, "contents", markdown(str_view(&hover.text)));
        put(&result, "range", range_json(hover.range));
    }
    str_free(&hover.text);
    return result;
}

static JsonValue symbols_json(const OcamlDocument *doc) {
    OcamlSymbols symbols = ocaml_analysis_symbols(doc);
    JsonValue *nodes = xcalloc(symbols.len, sizeof *nodes);
    for (size_t i = symbols.len; i-- > 0;) {
        const OcamlSymbol *symbol = &symbols.items[i];
        JsonValue node = object();
        set_text(&node, "name", symbol->name);
        if (symbol->detail.len) set_text(&node, "detail", symbol->detail);
        set_int(&node, "kind", symbol->kind);
        put(&node, "range", range_json(symbol->range));
        put(&node, "selectionRange", range_json(symbol->selection));
        if (nodes[i].type != JSON_NULL) {
            put(&node, "children", nodes[i]);
            nodes[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < symbols.len) {
            push(&nodes[symbol->parent], node);
        } else {
            nodes[i] = node;
        }
    }

    JsonValue result = array();
    for (size_t i = 0; i < symbols.len; ++i) {
        if (symbols.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) push(&result, nodes[i]);
        else json_free(&nodes[i]);
    }
    free(nodes);
    array_free(&symbols);
    return result;
}

static JsonValue folds_json(const OcamlDocument *doc) {
    OcamlSyntaxFolds folds = ocaml_analysis_folds(doc);
    JsonValue result = array();
    for (size_t i = 0; i < folds.len; ++i) {
        const OcamlSyntaxFold *fold = &folds.items[i];
        JsonValue item = object();
        set_int(&item, "startLine", fold->start_line);
        set_int(&item, "endLine", fold->end_line);
        if (fold->comment) set_string(&item, "kind", "comment");
        push(&result, item);
    }
    array_free(&folds);
    return result;
}

static JsonValue definition_json(const OcamlDocument *doc, int line, int column, StrView uri, bool declaration) {
    OcamlLocation location = ocaml_analysis_locate(doc, line, column, declaration);
    JsonValue result = {0};
    if (location.found) {
        Str file_uri = location.path.len ? uri_for(str_view(&location.path)) : (Str){0};
        JsonValue item = object();
        set_text(&item, "uri", location.path.len ? str_view(&file_uri) : uri);
        put(&item, "range", range_json(location.range));
        push(&result, item);
        str_free(&file_uri);
    }
    str_free(&location.path);
    return result;
}

static JsonValue references_json(const OcamlDocument *doc, int line, int column, StrView uri,
                                  bool include_declaration, bool highlight) {
    OcamlReferences references = ocaml_analysis_references(doc, line, column);
    JsonValue result = array();
    for (size_t i = 0; i < references.len; ++i) {
        const OcamlReference *reference = &references.items[i];
        if (reference->definition && !include_declaration) continue;
        JsonValue item = object();
        if (!highlight) set_text(&item, "uri", uri);
        put(&item, "range", range_json(reference->range));
        if (highlight) set_int(&item, "kind", reference->definition ? 3 : 2);
        push(&result, item);
    }
    array_free(&references);
    return result;
}

static JsonValue prepare_rename_json(const OcamlDocument *doc, int line, int column) {
    const OcamlRenameTarget target = ocaml_analysis_prepare_rename(doc, line, column);
    JsonValue result = {0};
    if (target.found) {
        put(&result, "range", range_json(target.range));
        set_text(&result, "placeholder", target.placeholder);
    }
    return result;
}

static void rename_reply(const OcamlDocument *doc, int line, int column, StrView uri,
                         StrView name, const JsonValue *id) {
    OcamlEdits edits = ocaml_analysis_rename(doc, line, column, name);
    if (edits.error.len) {
        reply_error(id, -32803, str_view(&edits.error));
    } else {
        JsonValue changes = object(), result = object(), items = edits_json(&edits);
        json_object_append(&changes, uri, &items);
        put(&result, "changes", changes);
        reply(id, result);
    }
    ocaml_lsp_edits_free(&edits);
}

static JsonValue signature_json(const OcamlDocument *doc, int line, int column) {
    OcamlSignatureHelp help = ocaml_analysis_signature(doc, line, column);
    const OcamlValueSignature *signature = &help.signature;
    JsonValue result = {0};
    if (signature->found && signature->parameters.len) {
        JsonValue parameters = array();
        for (size_t i = 0; i < signature->parameters.len; ++i) {
            JsonValue parameter = object();
            set_text(&parameter, "label", str_view(&signature->parameters.items[i]));
            if (i < signature->parameter_docs.len && signature->parameter_docs.items[i].len)
                put(&parameter, "documentation", markdown(str_view(&signature->parameter_docs.items[i])));
            push(&parameters, parameter);
        }
        JsonValue item = object(), signatures = array();
        set_text(&item, "label", str_view(&signature->label));
        if (signature->documentation.len)
            put(&item, "documentation", markdown(str_view(&signature->documentation)));
        put(&item, "parameters", parameters);
        push(&signatures, item);
        put(&result, "signatures", signatures);
        set_int(&result, "activeSignature", 0);
        set_int(&result, "activeParameter", help.active_parameter);
    }
    ocaml_lsp_value_signature_free(&help.signature);
    return result;
}

static void format_reply(const OcamlDocument *doc, const JsonValue *id, const JsonValue *range) {
    OcamlEdits edits;
    if (range) {
        const JsonValue *end = get(range, "end");
        const int first = integer(get(get(range, "start"), "line"));
        int last = integer(get(end, "line"));
        if (integer(get(end, "character")) == 0 && last > first) --last;
        edits = ocaml_lsp_format_range_edits(doc->lines.items, doc->lines.len, first, last, 80);
    } else {
        edits = ocaml_lsp_format_edits(doc->lines.items, doc->lines.len, 80);
    }
    if (edits.error.len) reply_error(id, -32803, str_view(&edits.error));
    else reply(id, edits_json(&edits));
    ocaml_lsp_edits_free(&edits);
}

typedef enum Method {
    UNKNOWN, INITIALIZE, SHUTDOWN, EXIT, IGNORE, OPEN, CHANGE, CLOSE, COMPLETE, HOVER, SYMBOLS,
    FOLDS, DEFINITION, DECLARATION, REFERENCES, HIGHLIGHT, SIGNATURE, PREPARE_RENAME, RENAME,
    FORMAT, RANGE_FORMAT, RESOLVE,
} Method;

static Method method_code(StrView method) {
    static const struct { const char *name; Method code; } methods[] = {
        {"initialize", INITIALIZE}, {"shutdown", SHUTDOWN}, {"exit", EXIT},
        {"initialized", IGNORE}, {"workspace/didChangeConfiguration", IGNORE},
        {"$/setTrace", IGNORE}, {"textDocument/didSave", IGNORE},
        {"textDocument/didOpen", OPEN}, {"textDocument/didChange", CHANGE}, {"textDocument/didClose", CLOSE},
        {"textDocument/completion", COMPLETE}, {"textDocument/hover", HOVER},
        {"textDocument/documentSymbol", SYMBOLS}, {"textDocument/foldingRange", FOLDS},
        {"textDocument/definition", DEFINITION}, {"textDocument/declaration", DECLARATION},
        {"textDocument/references", REFERENCES}, {"textDocument/documentHighlight", HIGHLIGHT},
        {"textDocument/signatureHelp", SIGNATURE}, {"textDocument/prepareRename", PREPARE_RENAME},
        {"textDocument/rename", RENAME}, {"textDocument/formatting", FORMAT},
        {"textDocument/rangeFormatting", RANGE_FORMAT}, {"completionItem/resolve", RESOLVE},
    };
    for (size_t i = 0; i < sizeof methods / sizeof *methods; ++i)
        if (sv_eq_cstr(method, methods[i].name)) return methods[i].code;
    return UNKNOWN;
}

static void handle_request(Server *server, Method method, StrView name,
                           const JsonValue *id, const JsonValue *params) {
    const StrView uri = document_uri(params);
    const int line = request_line(params), column = request_column(params);
    // Unknown methods and resolve do not create documents.
    if (method == RESOLVE) {
        JsonValue result = {0};
        json_copy(&result, params);
        reply(id, result);
        return;
    }
    if (method == UNKNOWN) {
        Str error = str_from_cstr("Unsupported method: ");
        str_append(&error, name);
        reply_error(id, -32601, str_view(&error));
        str_free(&error);
        return;
    }
    const OcamlDocument *doc = document_at(server, uri);
    switch (method) {
    case COMPLETE: reply(id, completion_json(doc, line, column)); break;
    case HOVER: reply(id, hover_json(doc, line, column)); break;
    case SYMBOLS: reply(id, symbols_json(doc)); break;
    case FOLDS: reply(id, folds_json(doc)); break;
    case DEFINITION:
    case DECLARATION: reply(id, definition_json(doc, line, column, uri, method == DECLARATION)); break;
    case REFERENCES: {
        const JsonValue *context = json_object_get(params, SV_LIT("context"));
        const JsonValue *include = context ? get(context, "includeDeclaration") : NULL;
        const bool declaration = !include || (include->type == JSON_BOOL && include->boolean);
        reply(id, references_json(doc, line, column, uri, declaration, false));
        break;
    }
    case HIGHLIGHT: reply(id, references_json(doc, line, column, uri, true, true)); break;
    case SIGNATURE: reply(id, signature_json(doc, line, column)); break;
    case PREPARE_RENAME: reply(id, prepare_rename_json(doc, line, column)); break;
    case RENAME: rename_reply(doc, line, column, uri, text(get(params, "newName")), id); break;
    case FORMAT:
    case RANGE_FORMAT: format_reply(doc, id, method == RANGE_FORMAT ? get(params, "range") : NULL); break;
    default: break; // Lifecycle methods were handled before request dispatch.
    }
}

static void dispatch(Server *server, const JsonValue *message) {
    const StrView name = text(get(message, "method"));
    const Method method = method_code(name);
    const JsonValue *params = get(message, "params"), *id = get(message, "id");
    const StrView uri = document_uri(params);
    switch (method) {
    case INITIALIZE: {
        Str root = path_of(text(get(params, "rootUri")));
        const StrView path = root.len ? str_view(&root) : text(get(params, "rootPath"));
        if (path.len) ocaml_loadpath_set_workspace(path);
        str_free(&root);
        reply(id, capabilities());
        break;
    }
    case SHUTDOWN:
        server->shutting_down = true;
        reply(id, (JsonValue){0});
        break;
    case EXIT:
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
        break;
    case IGNORE: break;
    case OPEN: {
        const OcamlDocument *doc = set_document(server, uri, text(get(get(params, "textDocument"), "text")));
        publish_diagnostics(uri, diagnostics_json(doc));
        break;
    }
    case CHANGE: {
        const JsonValue *changes = get(params, "contentChanges");
        if (changes->type == JSON_ARRAY && changes->len)
            set_document(server, uri, text(get(&changes->items[changes->len - 1], "text")));
        publish_diagnostics(uri, diagnostics_json(document_at(server, uri)));
        break;
    }
    case CLOSE: {
        OcamlDocument *doc = NULL;
        if (strmap_remove(&server->documents, uri, &doc)) ocaml_analysis_close(doc);
        publish_diagnostics(uri, array());
        break;
    }
    default:
        if (json_object_get(message, SV_LIT("id"))) handle_request(server, method, name, id, params);
        break;
    }
}

static void handle_message(void *context, StrView body) {
    JsonValue message = {0};
    if (json_parse(body, &message)) dispatch(context, &message);
    json_free(&message);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    const int cli_status = ocaml_lsp_run_cli(argc, argv);
    if (cli_status >= 0) return cli_status;

    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.documents, sizeof(OcamlDocument *));
    Str buffer = STR_INIT;
    char chunk[4096];
    while (server.running) {
#ifdef _WIN32
        const int count = _read(_fileno(stdin), chunk, (unsigned)sizeof chunk);
#else
        const ssize_t count = read(STDIN_FILENO, chunk, sizeof chunk);
        if (count < 0 && errno == EINTR) continue;
#endif
        if (count <= 0) break;
        str_append_n(&buffer, chunk, (size_t)count);
        if (!rpc_pump_frames(&buffer, handle_message, &server)) break;
    }
    str_free(&buffer);
    for (size_t i = 0; i < strmap_len(&server.documents); ++i)
        ocaml_analysis_close(*(OcamlDocument **)strmap_value_at(&server.documents, i));
    strmap_free(&server.documents);
    return server.exit_code;
}
