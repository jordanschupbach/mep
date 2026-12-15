#include "crystal_lsp_server_entry.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "rpc_stdio.h"
#include "rpc_json.h"
#include "lsp_documents.h"
#include "crystal_lsp_format.h"
#include "crystal_lsp_folds.h"
#include "crystal_lsp_outline.h"
#include "crystal_lsp_references.h"
#include "crystal_lsp_bindings.h"
#include "crystal_lsp_type_text.h"
#include "crystal_lsp_completion.h"
#include "base/array.h"
#include "lsp_uri.h"

static bool read_source(const char* path, Str* text) {
    bool standard_input = strcmp(path, "-") == 0;
    FILE* input = standard_input ? stdin : fopen(path, "rb");
    if (!input) return false;
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), input)) != 0) str_append_n(text, chunk, count);
    if (!standard_input) fclose(input);
    return true;
}

typedef struct {
    StrView path;
    Str message;
    bool failed;
} CrystalLint;

static void lint_diagnostic(void* data, CrystalDiagnostic diagnostic) {
    CrystalLint* lint = data;
    str_clear(&lint->message);
    crystal_lsp_format_diagnostic(&lint->message, lint->path, diagnostic);
    puts(str_cstr(&lint->message));
    if (crystal_lsp_diagnostic_fails(diagnostic.severity)) lint->failed = true;
}

static bool lint_source(StrView source, const char* path) {
    StrList lines = lsp_document_lines(source);
    CrystalLint result = {.path = sv_from_cstr(path)};
    const StrView document_path = strcmp(path, "-") == 0 ? SV_LIT("") : result.path;
    crystal_lsp_document_diagnostics(&lines, document_path, lint_diagnostic, &result);
    str_free(&result.message);
    strlist_free(&lines);
    return result.failed;
}

static int lint(int argc, char** argv) {
    bool failed = false;
    bool unreadable = false;
    Str text = {0};
    for (int i = 0; i < argc || i == 0; ++i) {
        const char* path = argc ? argv[i] : "-";
        str_clear(&text);
        if (!read_source(path, &text)) {
            fprintf(stderr, "mep-crystal-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }
        if (lint_source(str_view(&text), path)) failed = true;
    }
    str_free(&text);
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

static bool skip_workspace_name(StrView name) {
    return !name.len || name.ptr[0] == '.' || sv_eq(name, SV_LIT("node_modules")) ||
           sv_eq(name, SV_LIT("bin")) || sv_eq(name, SV_LIT("docs"));
}

void crystal_lsp_index_workspace(StrView root, CrystalLspIndexFile index_file, void* context) {
    size_t budget = 20000;
    StrList pending = {0};
    Str path = {0};
    Str text = {0};
    strlist_push(&pending, root);
    while (pending.len && budget) {
        Str directory = pending.items[--pending.len];
        StrList entries = {0};
        fs_list_dir_native_order(str_cstr(&directory), &entries, SIZE_MAX);
        for (size_t i = 0; i < entries.len; ++i) {
            StrView name = str_view(&entries.items[i]);
            if (skip_workspace_name(name)) continue;
            str_clear(&path);
            str_append(&path, str_view(&directory));
            str_push(&path, '/');
            str_append(&path, name);
            if (fs_is_dir(path.ptr)) {
                strlist_push(&pending, str_view(&path));
                continue;
            }
            uint64_t size;
            if (!budget || !sv_ends_with(name, SV_LIT(".cr")) ||
                !fs_file_size(path.ptr, &size) || size > 4 * 1024 * 1024) continue;
            --budget;
            str_clear(&text);
            fs_read_file(path.ptr, &text);
            index_file(context, str_view(&path), str_view(&text));
        }
        strlist_free(&entries);
        str_free(&directory);
    }
    str_free(&text);
    str_free(&path);
    strlist_free(&pending);
}

CrystalLspMethod crystal_lsp_route(CrystalLspSession* session, StrView method, bool is_request) {
    static const struct {
        const char* name;
        CrystalLspMethod route;
    } routes[] = {
        { "initialize", CRYSTAL_METHOD_INITIALIZE },
        { "shutdown", CRYSTAL_METHOD_SHUTDOWN },
        { "exit", CRYSTAL_METHOD_EXIT },
        { "initialized", CRYSTAL_METHOD_IGNORE },
        { "workspace/didChangeConfiguration", CRYSTAL_METHOD_IGNORE },
        { "$/setTrace", CRYSTAL_METHOD_IGNORE },
        { "textDocument/didSave", CRYSTAL_METHOD_SAVE },
        { "textDocument/didOpen", CRYSTAL_METHOD_OPEN },
        { "textDocument/didChange", CRYSTAL_METHOD_CHANGE },
        { "textDocument/didClose", CRYSTAL_METHOD_CLOSE },
        { "textDocument/completion", CRYSTAL_METHOD_COMPLETION },
        { "textDocument/hover", CRYSTAL_METHOD_HOVER },
        { "textDocument/documentSymbol", CRYSTAL_METHOD_SYMBOLS },
        { "textDocument/foldingRange", CRYSTAL_METHOD_FOLDS },
        { "textDocument/definition", CRYSTAL_METHOD_DEFINITION },
        { "textDocument/references", CRYSTAL_METHOD_REFERENCES },
        { "textDocument/documentHighlight", CRYSTAL_METHOD_HIGHLIGHTS },
        { "textDocument/signatureHelp", CRYSTAL_METHOD_SIGNATURE },
        { "textDocument/prepareRename", CRYSTAL_METHOD_PREPARE_RENAME },
        { "textDocument/rename", CRYSTAL_METHOD_RENAME },
        { "textDocument/formatting", CRYSTAL_METHOD_FORMATTING },
        { "completionItem/resolve", CRYSTAL_METHOD_RESOLVE },
    };
    CrystalLspMethod route = CRYSTAL_METHOD_UNKNOWN;
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        if (!sv_eq_cstr(method, routes[i].name)) continue;
        route = routes[i].route;
        break;
    }
    switch (route) {
    case CRYSTAL_METHOD_SHUTDOWN:
        session->shutting_down = true;
        return route;
    case CRYSTAL_METHOD_EXIT:
        session->exit_code = session->shutting_down ? 0 : 1;
        session->running = false;
        return route;
    case CRYSTAL_METHOD_INITIALIZE:
    case CRYSTAL_METHOD_IGNORE:
    case CRYSTAL_METHOD_SAVE:
    case CRYSTAL_METHOD_OPEN:
    case CRYSTAL_METHOD_CHANGE:
    case CRYSTAL_METHOD_CLOSE:
        return route;
    default:
        return is_request ? route : CRYSTAL_METHOD_IGNORE;
    }
}

static void append_trigger(JsonValue* object, const char* trigger) {
    json_set_string(json_array_push(object), sv_from_cstr(trigger));
}

JsonValue crystal_lsp_capabilities(void) {
    JsonValue result = {0};
    JsonValue* caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));
    JsonValue* sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);

    JsonValue* completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    JsonValue* triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_array(triggers);
    append_trigger(triggers, ".");
    append_trigger(triggers, ":");
    append_trigger(triggers, "@");

    JsonValue* signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_array(triggers);
    append_trigger(triggers, "(");
    append_trigger(triggers, ",");

    const char* providers[] = {"hoverProvider", "documentSymbolProvider", "foldingRangeProvider",
                               "definitionProvider", "referencesProvider", "documentHighlightProvider"};
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); ++i)
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    JsonValue* rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentFormattingProvider")), true);

    JsonValue* info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-crystal-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}

static JsonValue position(int line, int character) {
    JsonValue out = {0};
    json_set_number(json_object_set(&out, SV_LIT("line")), line);
    json_set_number(json_object_set(&out, SV_LIT("character")), character);
    return out;
}

JsonValue crystal_lsp_range(CrystalDiagRange range) {
    JsonValue out = {0};
    *json_object_set(&out, SV_LIT("start")) = position(range.start_line, range.start_col);
    *json_object_set(&out, SV_LIT("end")) = position(range.end_line, range.end_col);
    return out;
}

JsonValue crystal_lsp_location(StrView uri, StrView path, CrystalDiagRange range) {
    JsonValue out = {0};
    Str formatted = {0};
    if (path.len) {
        str_append(&formatted, SV_LIT("file://"));
        str_append(&formatted, path);
        uri = str_view(&formatted);
    }
    json_set_string(json_object_set(&out, SV_LIT("uri")), uri);
    *json_object_set(&out, SV_LIT("range")) = crystal_lsp_range(range);
    str_free(&formatted);
    return out;
}

void crystal_lsp_reference(JsonValue* out, StrView uri, CrystalDiagRange range, bool definition, bool include_definition) {
    if (!definition || include_definition)
        *json_array_push(out) = crystal_lsp_location(uri, (StrView){0}, range);
}

void crystal_lsp_highlight(JsonValue* out, CrystalDiagRange range, bool write) {
    JsonValue* item = json_array_push(out);
    *json_object_set(item, SV_LIT("range")) = crystal_lsp_range(range);
    json_set_number(json_object_set(item, SV_LIT("kind")), write ? 3 : 2);
}

void crystal_lsp_text_edit(JsonValue* out, CrystalDiagRange range, StrView replacement) {
    JsonValue* edit = json_array_push(out);
    *json_object_set(edit, SV_LIT("range")) = crystal_lsp_range(range);
    json_set_string(json_object_set(edit, SV_LIT("newText")), replacement);
}

JsonValue crystal_lsp_workspace_edit(StrView uri, JsonValue edits) {
    JsonValue out = {0};
    JsonValue* changes = json_object_set(&out, SV_LIT("changes"));
    *json_object_set(changes, uri) = edits;
    return out;
}

void crystal_lsp_diagnostic_json(JsonValue* out, CrystalDiagnostic diagnostic) {
    JsonValue* item = json_array_push(out);
    *json_object_set(item, SV_LIT("range")) = crystal_lsp_range(diagnostic.range);
    json_set_number(json_object_set(item, SV_LIT("severity")), diagnostic.severity);
    json_set_string(json_object_set(item, SV_LIT("code")), diagnostic.code);
    json_set_string(json_object_set(item, SV_LIT("source")), SV_LIT("crystal"));
    json_set_string(json_object_set(item, SV_LIT("message")), diagnostic.message);
    if (diagnostic.unnecessary) {
        JsonValue* tags = json_object_set(item, SV_LIT("tags"));
        json_set_array(tags);
        json_set_number(json_array_push(tags), 1);
    }
}

void crystal_lsp_publish(StrView uri, JsonValue diagnostics) {
    JsonValue out = {0};
    json_set_string(json_object_set(&out, SV_LIT("uri")), uri);
    *json_object_set(&out, SV_LIT("diagnostics")) = diagnostics;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), out);
}

static void optional_text(JsonValue* object, StrView key, StrView value) {
    if (value.len) json_set_string(json_object_set(object, key), value);
}

void crystal_lsp_completion(JsonValue* out, CrystalWireCompletion item, int line) {
    JsonValue* value = json_array_push(out);
    json_set_string(json_object_set(value, SV_LIT("label")), item.label);
    json_set_number(json_object_set(value, SV_LIT("kind")), item.kind);
    json_set_string(json_object_set(value, SV_LIT("insertText")), item.insertion);
    json_set_number(json_object_set(value, SV_LIT("insertTextFormat")), 1);
    optional_text(value, SV_LIT("detail"), item.detail);
    optional_text(value, SV_LIT("documentation"), item.documentation);
    json_set_string(json_object_set(value, SV_LIT("sortText")), item.sort_text);
    JsonValue* edit = json_object_set(value, SV_LIT("textEdit"));
    *json_object_set(edit, SV_LIT("range")) = crystal_lsp_range((CrystalDiagRange){line, item.start, line, item.end});
    json_set_string(json_object_set(edit, SV_LIT("newText")), item.insertion);
}

JsonValue crystal_lsp_completion_list(JsonValue items) {
    JsonValue out = {0};
    json_set_bool(json_object_set(&out, SV_LIT("isIncomplete")), false);
    *json_object_set(&out, SV_LIT("items")) = items;
    return out;
}

JsonValue crystal_lsp_hover(StrView markdown, CrystalDiagRange range) {
    JsonValue out = {0};
    JsonValue* contents = json_object_set(&out, SV_LIT("contents"));
    json_set_string(json_object_set(contents, SV_LIT("kind")), SV_LIT("markdown"));
    json_set_string(json_object_set(contents, SV_LIT("value")), markdown);
    *json_object_set(&out, SV_LIT("range")) = crystal_lsp_range(range);
    return out;
}

JsonValue crystal_lsp_symbols(const CrystalWireSymbol* symbols, size_t count, size_t line_count,
                               CrystalLspLineWidth line_width, const void* context) {
    JsonValue out = {0};
    json_set_array(&out);
    if (!count || !line_count) return out;
    JsonValue* nodes = xcalloc(count, sizeof(*nodes));
    for (size_t i = count; i-- > 0;) {
        CrystalWireSymbol sym = symbols[i];
        JsonValue node = {0};
        json_set_string(json_object_set(&node, SV_LIT("name")), sym.name);
        optional_text(&node, SV_LIT("detail"), sym.detail);
        json_set_number(json_object_set(&node, SV_LIT("kind")), sym.kind);
        size_t end = (size_t)sym.range.end_line;
        if (end >= line_count) end = line_count - 1;
        CrystalDiagRange range = {sym.range.start_line, 0, (int)end, (int)line_width(context, end)};
        *json_object_set(&node, SV_LIT("range")) = crystal_lsp_range(range);
        *json_object_set(&node, SV_LIT("selectionRange")) = crystal_lsp_range(sym.selection);
        if (nodes[i].type != JSON_NULL) {
            *json_object_set(&node, SV_LIT("children")) = nodes[i];
            json_init(&nodes[i]);
        }
        if (sym.parent >= 0 && (size_t)sym.parent < count)
            *json_array_push(&nodes[sym.parent]) = node;
        else
            nodes[i] = node;
    }
    for (size_t i = 0; i < count; ++i) {
        if (symbols[i].parent < 0 && nodes[i].type == JSON_OBJECT)
            *json_array_push(&out) = nodes[i];
        else
            json_free(&nodes[i]);
    }
    free(nodes);
    return out;
}

void crystal_lsp_fold(JsonValue* out, int start, int end, StrView kind) {
    JsonValue* fold = json_array_push(out);
    json_set_number(json_object_set(fold, SV_LIT("startLine")), start);
    json_set_number(json_object_set(fold, SV_LIT("endLine")), end);
    optional_text(fold, SV_LIT("kind"), kind);
}

JsonValue crystal_lsp_rename_target(CrystalDiagRange range, StrView placeholder) {
    JsonValue target = {0};
    *json_object_set(&target, SV_LIT("range")) = crystal_lsp_range(range);
    json_set_string(json_object_set(&target, SV_LIT("placeholder")), placeholder);
    return target;
}

void crystal_lsp_parameter(JsonValue* out, StrView label) {
    json_set_string(json_object_set(json_array_push(out), SV_LIT("label")), label);
}

typedef struct {
    JsonValue signatures;
    JsonValue* parameters;
} CrystalSignatureReply;

static void append_signature(void* data, StrView label, StrView documentation) {
    CrystalSignatureReply* reply = data;
    JsonValue* signature = json_array_push(&reply->signatures);
    json_set_string(json_object_set(signature, SV_LIT("label")), label);
    optional_text(signature, SV_LIT("documentation"), documentation);
    reply->parameters = json_object_set(signature, SV_LIT("parameters"));
    json_set_array(reply->parameters);
}

static void append_signature_parameter(void* data, StrView parameter) {
    CrystalSignatureReply* reply = data;
    crystal_lsp_parameter(reply->parameters, parameter);
}

JsonValue crystal_lsp_signature_help(JsonValue signatures, int active, int parameter) {
    JsonValue out = {0};
    *json_object_set(&out, SV_LIT("signatures")) = signatures;
    json_set_number(json_object_set(&out, SV_LIT("activeSignature")), active);
    if (parameter >= 0) json_set_number(json_object_set(&out, SV_LIT("activeParameter")), parameter);
    return out;
}

typedef struct {
    CrystalLspSession session;
    LspDocuments documents;
    CrystalProjectDefinitions project;
} CrystalLspServer;

static StrView json_string(const JsonValue* value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int json_integer(const JsonValue* value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    double n = value->number;
    if (n <= (double)INT_MIN - 1 || n >= (double)INT_MAX + 1) return INT_MIN;
    return (int)n;
}

static const JsonValue* request_field(const JsonValue* value, StrView key) {
    return value ? json_object_get(value, key) : NULL;
}

static StrView string_field(const JsonValue* value, StrView key) {
    return json_string(request_field(value, key));
}

static void index_workspace_file(void* data, StrView path, StrView text) {
    CrystalLspServer* server = data;
    StrList lines = lsp_document_lines(text);
    crystal_lsp_project_document(&server->project, path, &lines);
    strlist_free(&lines);
}

static void update_project(CrystalLspServer* server, StrView uri) {
    Str path = lsp_uri_to_path(uri);
    crystal_lsp_project_document(&server->project, str_view(&path), lsp_documents_get(&server->documents, uri));
    str_free(&path);
}

static void append_diagnostic(void* data, CrystalDiagnostic diagnostic) {
    crystal_lsp_diagnostic_json(data, diagnostic);
}

static void publish_document(CrystalLspServer* server, StrView uri) {
    Str path = lsp_uri_to_path(uri);
    JsonValue diagnostics = {0};
    json_set_array(&diagnostics);
    crystal_lsp_document_diagnostics(lsp_documents_get(&server->documents, uri), str_view(&path),
                                    append_diagnostic, &diagnostics);
    str_free(&path);
    crystal_lsp_publish(uri, diagnostics);
}

static StrView formatting_line(const void* context, size_t index) {
    const StrList* lines = context;
    return str_view(&lines->items[index]);
}

static JsonValue format_document(const StrList* lines) {
    JsonValue result = {0};
    json_set_array(&result);
    CrLspFormatEdit edit;
    if (crystal_lsp_format(lines ? lines->len : 0, formatting_line, lines, &edit)) {
        const CrystalDiagRange range = {(int)edit.start_line, 0, (int)edit.end_line, 0};
        crystal_lsp_text_edit(&result, range, str_view(&edit.replacement));
        str_free(&edit.replacement);
    }
    return result;
}

typedef ARRAY(CrystalWireSymbol) CrystalWireSymbols;

static void append_symbol(void* data, CrystalOutlineSymbol symbol) {
    CrystalWireSymbols* rows = data;
    const Str name = str_from(symbol.name);
    const Str detail = str_from(symbol.detail);
    array_push(rows, ((CrystalWireSymbol){sv_make(name.ptr, name.len), sv_make(detail.ptr, detail.len),
                                         symbol.kind, symbol.parent, symbol.range, symbol.selection}));
}

static size_t document_line_width(const void* data, size_t index) {
    const StrList* lines = data;
    return lines ? lines->items[index].len : 0;
}

static JsonValue document_symbols(const StrList* lines) {
    CrystalWireSymbols rows = ARRAY_INIT;
    crystal_lsp_document_outline(lines, append_symbol, &rows);
    JsonValue result = crystal_lsp_symbols(rows.items, rows.len, lines ? lines->len : 1, document_line_width, lines);
    for (size_t i = 0; i < rows.len; ++i) {
        free((void*)rows.items[i].name.ptr);
        free((void*)rows.items[i].detail.ptr);
    }
    array_free(&rows);
    return result;
}

static void append_fold(void* data, int start, int end, bool comment) {
    crystal_lsp_fold(data, start, end, comment ? SV_LIT("comment") : SV_LIT(""));
}

typedef struct {
    JsonValue* result;
    StrView uri;
    bool include_definition, highlight;
} CrystalReferenceReply;

static void append_reference(void* data, CrystalReference reference) {
    CrystalReferenceReply* reply = data;
    if (reply->highlight) {
        crystal_lsp_highlight(reply->result, reference.range, reference.definition || reference.write);
    } else {
        crystal_lsp_reference(reply->result, reply->uri, reference.range, reference.definition, reply->include_definition);
    }
}

static void set_rename_target(void* data, CrystalDiagRange range, StrView placeholder) {
    *(JsonValue*)data = crystal_lsp_rename_target(range, placeholder);
}

static void append_rename_edit(void* data, CrystalDiagRange range, StrView replacement) {
    crystal_lsp_text_edit(data, range, replacement);
}

static void set_hover(void* data, CrystalDiagRange range, StrView text) {
    *(JsonValue*)data = crystal_lsp_hover(text, range);
}

typedef struct { JsonValue result; StrView uri; } CrystalDefinitionReply;

static void set_definition(void* data, CrystalDiagRange range, StrView path) {
    CrystalDefinitionReply* reply = data;
    reply->result = crystal_lsp_location(reply->uri, path, range);
}

typedef struct { JsonValue items; int line; } CrystalCompletionReply;

static void append_completion(void* data, CrystalCompletionCandidate candidate, StrView sort, int start, int end) {
    CrystalCompletionReply* reply = data;
    crystal_lsp_completion(&reply->items, (CrystalWireCompletion){
        candidate.label, candidate.label, candidate.detail, candidate.documentation, sort,
        candidate.kind, start, end,
    }, reply->line);
}

static void handle_message(void* data, StrView method, const JsonValue* id, const JsonValue* params) {
    CrystalLspServer* server = data;
    CrystalLspMethod route = crystal_lsp_route(&server->session, method, id != NULL);
    const JsonValue* document = request_field(params, SV_LIT("textDocument"));
    StrView uri = string_field(document, SV_LIT("uri"));

    switch (route) {
    case CRYSTAL_METHOD_INITIALIZE: {
        rpc_json_reply(id, crystal_lsp_capabilities());
        StrView root = string_field(params, SV_LIT("rootUri"));
        if (!root.len) root = string_field(params, SV_LIT("rootPath"));
        if (root.len) {
            Str path = lsp_uri_to_path(root);
            crystal_lsp_index_workspace(str_view(&path), index_workspace_file, server);
            str_free(&path);
        }
        return;
    }
    case CRYSTAL_METHOD_SHUTDOWN: rpc_json_reply(id, (JsonValue){0}); return;
    case CRYSTAL_METHOD_EXIT:
    case CRYSTAL_METHOD_IGNORE: return;
    case CRYSTAL_METHOD_SAVE: update_project(server, uri); return;
    case CRYSTAL_METHOD_OPEN:
        lsp_documents_set(&server->documents, uri, string_field(document, SV_LIT("text")));
        update_project(server, uri);
        publish_document(server, uri);
        return;
    case CRYSTAL_METHOD_CHANGE: {
        const JsonValue* changes = request_field(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len > 0) {
            const JsonValue* last = &changes->items[changes->len - 1];
            lsp_documents_set(&server->documents, uri, string_field(last, SV_LIT("text")));
            update_project(server, uri);
        }
        publish_document(server, uri);
        return;
    }
    case CRYSTAL_METHOD_CLOSE: {
        lsp_documents_remove(&server->documents, uri);
        JsonValue empty = {0};
        json_set_array(&empty);
        crystal_lsp_publish(uri, empty);
        return;
    }
    case CRYSTAL_METHOD_RESOLVE: {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
        return;
    }
    case CRYSTAL_METHOD_UNKNOWN: {
        Str message = str_from(SV_LIT("Unsupported method: "));
        str_append(&message, method);
        rpc_json_reply_error(id, -32601, str_view(&message));
        str_free(&message);
        return;
    }
    default: break;
    }

    if (route == CRYSTAL_METHOD_FORMATTING) {
        rpc_json_reply(id, format_document(lsp_documents_get(&server->documents, uri)));
        return;
    }

    if (route == CRYSTAL_METHOD_SYMBOLS) {
        rpc_json_reply(id, document_symbols(lsp_documents_get(&server->documents, uri)));
        return;
    }

    if (route == CRYSTAL_METHOD_FOLDS) {
        JsonValue result = {0};
        json_set_array(&result);
        crystal_lsp_document_folds(lsp_documents_get(&server->documents, uri), append_fold, &result);
        rpc_json_reply(id, result);
        return;
    }

    const JsonValue* position = request_field(params, SV_LIT("position"));
    const JsonValue* context = request_field(params, SV_LIT("context"));
    const JsonValue* include = request_field(context, SV_LIT("includeDeclaration"));
    CrystalLspRequest request = {
        uri, string_field(params, SV_LIT("newName")),
        json_integer(request_field(position, SV_LIT("line"))),
        json_integer(request_field(position, SV_LIT("character"))),
        !context || (include && include->type == JSON_BOOL && include->boolean),
    };
    if (route == CRYSTAL_METHOD_REFERENCES || route == CRYSTAL_METHOD_HIGHLIGHTS) {
        JsonValue result = {0};
        json_set_array(&result);
        CrystalReferenceReply reply = {&result, uri, request.include_declaration, route == CRYSTAL_METHOD_HIGHLIGHTS};
        crystal_lsp_document_references(lsp_documents_get(&server->documents, uri), request.line, request.column,
                                        append_reference, &reply);
        rpc_json_reply(id, result);
        return;
    }
    const StrList* lines = lsp_documents_get(&server->documents, uri);
    if (route == CRYSTAL_METHOD_HOVER) {
        JsonValue result = {0};
        crystal_lsp_document_hover(lines, request.line, request.column, &server->project, set_hover, &result);
        rpc_json_reply(id, result);
        return;
    }
    if (route == CRYSTAL_METHOD_DEFINITION) {
        CrystalDefinitionReply reply = {.uri = uri};
        crystal_lsp_document_definition(lines, request.line, request.column, &server->project, set_definition, &reply);
        rpc_json_reply(id, reply.result);
        return;
    }
    if (route == CRYSTAL_METHOD_SIGNATURE) {
        CrystalSignatureReply reply = {0};
        int active, parameter;
        if (crystal_lsp_document_signatures(lines, request.line, request.column, &server->project,
                append_signature, append_signature_parameter, &reply, &active, &parameter)) {
            rpc_json_reply(id, crystal_lsp_signature_help(reply.signatures, active, parameter));
        } else {
            rpc_json_reply(id, (JsonValue){0});
        }
        return;
    }
    if (route == CRYSTAL_METHOD_PREPARE_RENAME) {
        JsonValue result = {0};
        crystal_lsp_document_prepare_rename(lines, request.line, request.column, set_rename_target, &result);
        rpc_json_reply(id, result);
        return;
    }
    if (route == CRYSTAL_METHOD_RENAME) {
        JsonValue edits = {0};
        json_set_array(&edits);
        const CrystalRenameStatus status = crystal_lsp_document_rename(lines, request.line, request.column,
            request.new_name, append_rename_edit, &edits);
        if (status == CRYSTAL_RENAME_OK) {
            rpc_json_reply(id, crystal_lsp_workspace_edit(uri, edits));
        } else {
            Str error = {0};
            crystal_lsp_rename_error(&error, status, request.new_name);
            rpc_json_reply_error(id, -32803, str_view(&error));
            str_free(&error);
            json_free(&edits);
        }
        return;
    }
    if (route == CRYSTAL_METHOD_COMPLETION) {
        CrystalCompletionReply reply = {.line = request.line};
        json_set_array(&reply.items);
        crystal_lsp_document_completion(lines, request.line, request.column, &server->project,
                                        append_completion, &reply);
        rpc_json_reply(id, crystal_lsp_completion_list(reply.items));
        return;
    }
    rpc_json_reply(id, (JsonValue){0});
}

static bool server_running(void* data) {
    return ((CrystalLspServer*)data)->session.running;
}

static void receive_message(void* data, StrView body) {
    rpc_json_receive(body, data, handle_message);
}

static int serve(void) {
    CrystalLspServer server = {.session = {true, false, 1}};
    lsp_documents_init(&server.documents);
    rpc_stdio_run(&server, server_running, receive_message);
    lsp_documents_free(&server.documents);
    crystal_lsp_project_free(&server.project);
    return server.session.exit_code;
}

int main(int argc, char** argv) {
    rpc_stdio_set_binary();
    if (argc <= 1 || strcmp(argv[1], "--stdio") == 0) return serve();
    if (strcmp(argv[1], "--lint") == 0) return lint(argc - 2, argv + 2);
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        printf("usage: mep-crystal-lsp                 run the language server on stdio\n"
               "       mep-crystal-lsp --lint FILE...  print diagnostics (FILE '-' reads stdin)\n");
        return 0;
    }
    fprintf(stderr, "mep-crystal-lsp: unknown argument %s (try --help)\n", argv[1]);
    return 2;
}
