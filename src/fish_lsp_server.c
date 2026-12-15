// Fish LSP wire protocol and full-text document synchronization.
#include "fish_lsp_server.h"

#include <limits.h>

#include "base/map.h"
#include "fish_lsp_completion.h"
#include "fish_lsp_document.h"
#include "fish_lsp_format.h"
#include "fish_lsp_help.h"
#include "fish_lsp_navigation.h"
#include "fish_lsp_outline.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct FishServer {
    StrMap documents;
    bool running, shutting_down;
    int exit_code;
} FishServer;

static JsonValue *field(JsonValue *object, const char *key) { return json_object_set(object, sv_from_cstr(key)); }
static const JsonValue *get(const JsonValue *object, const char *key) {
    return object ? json_object_get(object, sv_from_cstr(key)) : NULL;
}
static StrView text(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}
static int number(const JsonValue *value) {
    return value && value->type == JSON_NUMBER && value->number >= INT_MIN && value->number <= INT_MAX
               ? (int)value->number : 0;
}

static JsonValue position(int line, int col) {
    JsonValue value = {0};
    json_set_number(field(&value, "line"), line);
    json_set_number(field(&value, "character"), col);
    return value;
}

static JsonValue range_json(FishLspDocumentRange range) {
    JsonValue value = {0};
    *field(&value, "start") = position(range.line, range.col);
    *field(&value, "end") = position(range.end_line, range.end_col);
    return value;
}

static void append_edit(JsonValue *array, FishLspDocumentRange range, StrView replacement) {
    JsonValue *edit = json_array_push(array);
    *field(edit, "range") = range_json(range);
    json_set_string(field(edit, "newText"), replacement);
}

static JsonValue markdown(StrView value) {
    JsonValue doc = {0};
    json_set_string(field(&doc, "kind"), SV_LIT("markdown"));
    json_set_string(field(&doc, "value"), value);
    return doc;
}

static JsonValue capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = field(&result, "capabilities");
    json_set_string(field(caps, "positionEncoding"), SV_LIT("utf-8"));
    JsonValue *sync = field(caps, "textDocumentSync");
    json_set_bool(field(sync, "openClose"), true);
    json_set_number(field(sync, "change"), 1);
    json_set_bool(field(sync, "save"), false);
    JsonValue *completion = field(caps, "completionProvider");
    json_set_bool(field(completion, "resolveProvider"), false);
    json_set_string(json_array_push(field(completion, "triggerCharacters")), SV_LIT("."));
    JsonValue *signature = field(caps, "signatureHelpProvider");
    JsonValue *triggers = field(signature, "triggerCharacters");
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));
    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof providers / sizeof *providers; i++)
        json_set_bool(field(caps, providers[i]), true);
    json_set_bool(field(field(caps, "renameProvider"), "prepareProvider"), true);
    json_set_bool(field(caps, "documentFormattingProvider"), true);
    json_set_bool(field(caps, "documentRangeFormattingProvider"), true);
    JsonValue *info = field(&result, "serverInfo");
    json_set_string(field(info, "name"), SV_LIT("mep-fish-lsp"));
    json_set_string(field(info, "version"), SV_LIT("1"));
    return result;
}

static FishLspDocument *set_document(FishServer *server, StrView uri, StrView source) {
    FishServerLines lines = fish_server_split_lines(source);
    FishLspDocument *doc = fish_lsp_analyze(lines.items, lines.len);
    array_free(&lines);
    FishLspDocument **slot = strmap_put(&server->documents, uri, NULL);
    fish_lsp_document_free(*slot);
    *slot = doc;
    return doc;
}

static const FishLspDocument *document(FishServer *server, StrView uri) {
    FishLspDocument **slot = strmap_get(&server->documents, uri);
    return slot ? *slot : set_document(server, uri, SV_LIT(""));
}

static void publish(StrView uri, const FishLspDocument *doc) {
    JsonValue params = {0};
    json_set_string(field(&params, "uri"), uri);
    JsonValue *array = field(&params, "diagnostics");
    json_set_array(array);
    size_t count = 0;
    const FishLspNativeDiagnostic *diagnostics = doc ? fish_lsp_document_diagnostics(doc, &count) : NULL;
    for (size_t i = 0; i < count; i++) {
        const FishLspNativeDiagnostic *d = &diagnostics[i];
        JsonValue *item = json_array_push(array);
        *field(item, "range") = range_json(d->range);
        json_set_number(field(item, "severity"), d->severity);
        json_set_string(field(item, "code"), d->code);
        json_set_string(field(item, "source"), SV_LIT("fish"));
        json_set_string(field(item, "message"), str_view(&d->message));
        if (d->unnecessary) json_set_number(json_array_push(field(item, "tags")), 1);
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

typedef struct CompletionOutput {
    JsonValue *items;
    int line;
} CompletionOutput;

static void append_completion(void *ctx, FishLspNativeCompletion item) {
    CompletionOutput *out = ctx;
    Str sort = str_printf("%04zu", out->items->len);
    JsonValue *value = json_array_push(out->items);
    json_set_string(field(value, "label"), item.label);
    json_set_number(field(value, "kind"), item.kind);
    json_set_string(field(value, "insertText"), item.label);
    json_set_number(field(value, "insertTextFormat"), 1);
    if (item.detail.len) json_set_string(field(value, "detail"), item.detail);
    if (item.documentation.len) *field(value, "documentation") = markdown(item.documentation);
    json_set_string(field(value, "sortText"), str_view(&sort));
    str_free(&sort);
    JsonValue *edit = field(value, "textEdit");
    *field(edit, "range") = range_json((FishLspDocumentRange){out->line, (int)item.start, out->line, (int)item.end});
    json_set_string(field(edit, "newText"), item.label);
}

static JsonValue completion(const FishLspDocument *doc, int line, int col) {
    JsonValue result = {0};
    json_set_bool(field(&result, "isIncomplete"), false);
    CompletionOutput out = {field(&result, "items"), line};
    json_set_array(out.items);
    size_t count;
    const StrView *lines = fish_lsp_document_lines(doc, &count);
    if (line >= 0 && (size_t)line < count) {
        size_t column = col > 0 ? (size_t)col : 0;
        if (column > lines[line].len) column = lines[line].len;
        fish_lsp_complete(fish_lsp_document_index(doc), lines[line], column,
                          fish_lsp_document_offset(doc, line, (int)column), append_completion, &out);
    }
    return result;
}

static JsonValue hover(const FishLspDocument *doc, size_t offset) {
    size_t count;
    const StrView *lines = fish_lsp_document_lines(doc, &count);
    FishLspNativeHover info = fish_lsp_hover(fish_lsp_document_index(doc), fish_lsp_document_source(doc),
                                           lines, count, offset);
    JsonValue result = {0};
    if (info.found) {
        *field(&result, "contents") = markdown(str_view(&info.text));
        *field(&result, "range") = range_json(fish_lsp_document_range(doc, info.range));
    }
    str_free(&info.text);
    return result;
}

typedef ARRAY(FishLspNativeSymbol) Symbols;

static void collect_symbol(void *ctx, FishLspNativeSymbol symbol) {
    Symbols *items = ctx;
    array_push(items, symbol);
}

static JsonValue symbols(const FishLspDocument *doc) {
    Symbols symbols = ARRAY_INIT;
    fish_lsp_symbols(fish_lsp_document_index(doc), collect_symbol, &symbols);
    ARRAY(JsonValue) nodes = ARRAY_INIT;
    if (symbols.len) array_resize(&nodes, symbols.len);
    for (size_t i = symbols.len; i != 0;) {
        i--;
        const FishLspNativeSymbol *symbol = &symbols.items[i];
        JsonValue item = {0};
        json_set_string(field(&item, "name"), symbol->name);
        if (symbol->detail.len) json_set_string(field(&item, "detail"), symbol->detail);
        json_set_number(field(&item, "kind"), symbol->kind);
        *field(&item, "range") = range_json(fish_lsp_document_range(doc, symbol->range));
        *field(&item, "selectionRange") = range_json(fish_lsp_document_range(doc, symbol->selection));
        if (nodes.items[i].type != JSON_NULL) {
            *field(&item, "children") = nodes.items[i];
            nodes.items[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < nodes.len)
            *json_array_push(&nodes.items[symbol->parent]) = item;
        else nodes.items[i] = item;
    }
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < symbols.len; i++) {
        if (symbols.items[i].parent < 0 && nodes.items[i].type == JSON_OBJECT) {
            *json_array_push(&result) = nodes.items[i];
            nodes.items[i] = (JsonValue){0};
        }
        json_free(&nodes.items[i]);
    }
    array_free(&nodes);
    array_free(&symbols);
    return result;
}

static void append_fold(void *ctx, int start, int end, bool comment) {
    JsonValue *item = json_array_push(ctx);
    json_set_number(field(item, "startLine"), start);
    json_set_number(field(item, "endLine"), end);
    if (comment) json_set_string(field(item, "kind"), SV_LIT("comment"));
}

static JsonValue folds(const FishLspDocument *doc) {
    JsonValue result = {0};
    json_set_array(&result);
    fish_lsp_folds(fish_lsp_document_index(doc), fish_lsp_document_tree(doc), fish_lsp_document_source(doc),
                   append_fold, &result);
    return result;
}

typedef struct ReferenceOutput {
    const FishLspDocument *doc;
    JsonValue *array;
    StrView uri, replacement;
    bool include_declaration, highlight, rename;
} ReferenceOutput;

static void append_reference(void *ctx, FishCheckRange range, bool definition) {
    ReferenceOutput *out = ctx;
    if (definition && !out->include_declaration) return;
    FishLspDocumentRange lsp_range = fish_lsp_document_range(out->doc, range);
    if (out->rename) {
        append_edit(out->array, lsp_range, out->replacement);
        return;
    }
    JsonValue *item = json_array_push(out->array);
    if (!out->highlight) json_set_string(field(item, "uri"), out->uri);
    *field(item, "range") = range_json(lsp_range);
    if (out->highlight) json_set_number(field(item, "kind"), definition ? 3 : 2);
}

static JsonValue references(const FishLspDocument *doc, StrView uri, size_t offset, bool definitions_only,
                            bool include_declaration, bool highlight) {
    JsonValue result = {0};
    json_set_array(&result);
    ReferenceOutput out = {
        .doc = doc, .array = &result, .uri = uri,
        .include_declaration = include_declaration, .highlight = highlight,
    };
    fish_lsp_references(fish_lsp_document_index(doc), offset, definitions_only, append_reference, &out);
    if (definitions_only && !result.len) json_set_null(&result);
    return result;
}

static FishCheckText source_text(const FishLspDocument *doc) {
    FishLspSourceView source = fish_lsp_document_source(doc);
    return (FishCheckText){source.text, source.len};
}

static JsonValue prepare_rename(const FishLspDocument *doc, size_t offset) {
    FishLspNativeTarget target = fish_lsp_prepare_rename(fish_lsp_document_index(doc), source_text(doc), offset);
    JsonValue result = {0};
    if (target.found) {
        *field(&result, "range") = range_json(fish_lsp_document_range(doc, target.range));
        json_set_string(field(&result, "placeholder"), target.name);
    }
    return result;
}

static void rename_reply(const JsonValue *id, const FishLspDocument *doc, StrView uri,
                         size_t offset, StrView replacement) {
    JsonValue result = {0};
    JsonValue *edits = json_object_set(field(&result, "changes"), uri);
    json_set_array(edits);
    ReferenceOutput out = {
        .doc = doc, .array = edits, .replacement = replacement, .include_declaration = true, .rename = true,
    };
    Str error = fish_lsp_rename(fish_lsp_document_index(doc), source_text(doc), offset, replacement,
                              append_reference, &out);
    if (error.len) {
        json_free(&result);
        rpc_json_reply_error(id, -32803, str_view(&error));
    } else {
        rpc_json_reply(id, result);
    }
    str_free(&error);
}

static JsonValue signature_help(const FishLspDocument *doc, int line, int col) {
    JsonValue result = {0};
    size_t count;
    const StrView *lines = fish_lsp_document_lines(doc, &count);
    if (line < 0 || (size_t)line >= count) return result;
    FishLspNativeSignature signature = fish_lsp_signature(fish_lsp_document_index(doc), lines[line],
                                                        col > 0 ? (size_t)col : 0);
    if (signature.found) {
        JsonValue *item = json_array_push(field(&result, "signatures"));
        json_set_string(field(item, "label"), str_view(&signature.label));
        if (signature.documentation.len)
            *field(item, "documentation") = markdown(str_view(&signature.documentation));
        JsonValue *params = field(item, "parameters");
        json_set_array(params);
        for (size_t i = 0; i < signature.params.len; i++)
            json_set_string(field(json_array_push(params), "label"), str_view(&signature.params.items[i]));
        json_set_number(field(&result, "activeSignature"), 0);
        json_set_number(field(&result, "activeParameter"), signature.active_param);
    }
    fish_lsp_signature_free(&signature);
    return result;
}

static void format_reply(const JsonValue *id, const FishLspDocument *doc) {
    size_t count;
    const StrView *lines = fish_lsp_document_lines(doc, &count);
    FishLspFormatEdit edit = fish_lsp_format_lines(lines, count);
    if (edit.error.len) rpc_json_reply_error(id, -32803, str_view(&edit.error));
    else {
        JsonValue result = {0};
        json_set_array(&result);
        if (edit.found) {
            FishLspDocumentRange range = {edit.line, edit.col, edit.end_line, edit.end_col};
            append_edit(&result, range, str_view(&edit.replacement));
        }
        rpc_json_reply(id, result);
    }
    fish_lsp_format_edit_free(&edit);
}

static void handle(void *ctx, StrView method, const JsonValue *id, const JsonValue *params) {
    FishServer *server = ctx;
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, capabilities());
        return;
    }
    if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
        return;
    }
    if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
        return;
    }
    if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
        sv_eq_cstr(method, "$/setTrace") || sv_eq_cstr(method, "textDocument/didSave")) return;

    const JsonValue *description = get(params, "textDocument");
    StrView uri = text(get(description, "uri"));
    if (sv_eq_cstr(method, "textDocument/didOpen")) {
        publish(uri, set_document(server, uri, text(get(description, "text"))));
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = get(params, "contentChanges");
        if (changes && changes->type == JSON_ARRAY && changes->len)
            set_document(server, uri, text(get(&changes->items[changes->len - 1], "text")));
        publish(uri, document(server, uri));
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didClose")) {
        FishLspDocument *doc = NULL;
        if (strmap_remove(&server->documents, uri, &doc)) fish_lsp_document_free(doc);
        publish(uri, NULL);
        return;
    }
    if (!id) return;
    if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue value = {0};
        if (params) json_copy(&value, params);
        rpc_json_reply(id, value);
        return;
    }

    const FishLspDocument *doc = document(server, uri);
    const JsonValue *pos = get(params, "position");
    int line = number(get(pos, "line")), col = number(get(pos, "character"));
    size_t offset = fish_lsp_document_offset(doc, line, col);
    if (sv_eq_cstr(method, "textDocument/completion")) rpc_json_reply(id, completion(doc, line, col));
    else if (sv_eq_cstr(method, "textDocument/hover")) rpc_json_reply(id, hover(doc, offset));
    else if (sv_eq_cstr(method, "textDocument/documentSymbol")) rpc_json_reply(id, symbols(doc));
    else if (sv_eq_cstr(method, "textDocument/foldingRange")) rpc_json_reply(id, folds(doc));
    else if (sv_eq_cstr(method, "textDocument/definition")) rpc_json_reply(id, references(doc, uri, offset, true, true, false));
    else if (sv_eq_cstr(method, "textDocument/references")) {
        const JsonValue *option = get(get(params, "context"), "includeDeclaration");
        bool include = !get(params, "context") || (option && option->type == JSON_BOOL && option->boolean);
        rpc_json_reply(id, references(doc, uri, offset, false, include, false));
    } else if (sv_eq_cstr(method, "textDocument/documentHighlight")) {
        rpc_json_reply(id, references(doc, uri, offset, false, true, true));
    } else if (sv_eq_cstr(method, "textDocument/signatureHelp")) rpc_json_reply(id, signature_help(doc, line, col));
    else if (sv_eq_cstr(method, "textDocument/prepareRename")) rpc_json_reply(id, prepare_rename(doc, offset));
    else if (sv_eq_cstr(method, "textDocument/rename")) rename_reply(id, doc, uri, offset, text(get(params, "newName")));
    else if (sv_eq_cstr(method, "textDocument/formatting") || sv_eq_cstr(method, "textDocument/rangeFormatting"))
        format_reply(id, doc);
    else {
        Str error = str_from_cstr("Unsupported method: ");
        str_append(&error, method);
        rpc_json_reply_error(id, -32601, str_view(&error));
        str_free(&error);
    }
}

static void on_body(void *ctx, StrView body) { rpc_json_receive(body, ctx, handle); }
static bool running(void *ctx) { return ((FishServer *)ctx)->running; }

int fish_lsp_run_server(void) {
    FishServer server = {.running = true, .exit_code = 1};
    strmap_init(&server.documents, sizeof(FishLspDocument *));
    rpc_stdio_run(&server, running, on_body);
    for (size_t i = 0; i < strmap_len(&server.documents); i++) {
        FishLspDocument **slot = strmap_value_at(&server.documents, i);
        fish_lsp_document_free(*slot);
    }
    strmap_free(&server.documents);
    return server.exit_code;
}
