// Nix language server transport over Content-Length framed JSON-RPC.
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "json.h"
#include "nix_lsp_cli.h"
#include "nix_lsp_diagnostics.h"
#include "nix_lsp_docs.h"
#include "nix_lsp_document.h"
#include "nix_lsp_format.h"
#include "nix_lsp_inspect.h"
#include "nix_lsp_outline.h"
#include "rpc_framing.h"

typedef struct OpenDoc {
    Str source;
    NixLspLines lines;
    NixLspAnalyzed *analysis;
} OpenDoc;

typedef struct NixServer {
    StrMap docs;
    bool running, shutting_down;
    int exit_code;
} NixServer;

static const JsonValue *Get(const JsonValue *v, const char *key) {
    static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};
    const JsonValue *got = v ? json_object_get(v, sv_from_cstr(key)) : NULL;
    return got ? got : &kNull;
}

static StrView AsString(const JsonValue *v) { return v->type == JSON_STRING ? str_view(&v->string) : sv_make("", 0); }

/**
 * @brief A JSON number truncated to an int, 0 when it is not a number.
 *
 * Json::as_int's static_cast<int>, which is undefined behaviour for a
 * number outside int's range; such a number is INT_MIN here, what x86's
 * conversion produced -- an invalid position either way.
 */
static int AsInt(const JsonValue *v) {
    if (v->type != JSON_NUMBER) return 0;
    const double d = v->number;
    if (!(d > (double)INT_MIN - 1.0 && d < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)d;
}

static void SetInt(JsonValue *obj, const char *key, int v) { json_set_number(json_object_set(obj, sv_from_cstr(key)), v); }
static void SetStr(JsonValue *obj, const char *key, StrView v) { json_set_string(json_object_set(obj, sv_from_cstr(key)), v); }
static void SetBool(JsonValue *obj, const char *key, bool v) { json_set_bool(json_object_set(obj, sv_from_cstr(key)), v); }
static JsonValue *SetObj(JsonValue *obj, const char *key) {
    JsonValue *v = json_object_set(obj, sv_from_cstr(key));
    json_set_object(v);
    return v;
}
/** @brief Moves `*value` into member `key` of `obj` (leaving `*value` null). */
static void SetMove(JsonValue *obj, const char *key, JsonValue *value) {
    JsonValue *slot = json_object_set(obj, sv_from_cstr(key));
    json_free(slot);
    *slot = *value;
    json_init(value);
}

/** @brief Builds an LSP Position object in `p`. */
static void Position(JsonValue *p, int line, int character) {
    json_set_object(p);
    SetInt(p, "line", line);
    SetInt(p, "character", character);
}

static void Send(const JsonValue *msg) {
    Str body = STR_INIT, framed = STR_INIT;
    json_dump(&body, msg);
    rpc_frame_message(&framed, str_view(&body));
    fwrite(framed.ptr ? framed.ptr : "", 1, framed.len, stdout);
    fflush(stdout);
    str_free(&body);
    str_free(&framed);
}

/** @brief Sends a successful JSON-RPC response, consuming `result`. */
static void Reply(const JsonValue *id, JsonValue *result) {
    JsonValue msg;
    json_init(&msg);
    json_set_object(&msg);
    SetStr(&msg, "jsonrpc", SV_LIT("2.0"));
    json_copy(json_object_set(&msg, SV_LIT("id")), id);
    SetMove(&msg, "result", result);
    Send(&msg);
    json_free(&msg);
}

/** @brief Sends a JSON-RPC error response. */
static void ReplyError(const JsonValue *id, int code, StrView message) {
    JsonValue msg;
    json_init(&msg);
    json_set_object(&msg);
    SetStr(&msg, "jsonrpc", SV_LIT("2.0"));
    json_copy(json_object_set(&msg, SV_LIT("id")), id);
    JsonValue *err = SetObj(&msg, "error");
    SetInt(err, "code", code);
    SetStr(err, "message", message);
    Send(&msg);
    json_free(&msg);
}

/** @brief Sends a JSON-RPC notification, consuming `params`. */
static void Notify(const char *method, JsonValue *params) {
    JsonValue msg;
    json_init(&msg);
    json_set_object(&msg);
    SetStr(&msg, "jsonrpc", SV_LIT("2.0"));
    SetStr(&msg, "method", sv_from_cstr(method));
    SetMove(&msg, "params", params);
    Send(&msg);
    json_free(&msg);
}

static JsonValue *SetArray(JsonValue *object, const char *key) {
    JsonValue *array = json_object_set(object, sv_from_cstr(key));
    json_set_array(array);
    return array;
}

static void Range(JsonValue *out, NixLspTextRange range) {
    json_set_object(out);
    Position(json_object_set(out, SV_LIT("start")), range.line, range.col);
    Position(json_object_set(out, SV_LIT("end")), range.end_line, range.end_col);
}

static void SetRange(JsonValue *out, const char *key, NixLspTextRange range) {
    Range(json_object_set(out, sv_from_cstr(key)), range);
}

static void Markdown(JsonValue *out, StrView text) {
    SetStr(out, "kind", SV_LIT("markdown"));
    SetStr(out, "value", text);
}

static void Capabilities(JsonValue *result) {
    JsonValue *caps = SetObj(result, "capabilities");
    SetStr(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = SetObj(caps, "textDocumentSync");
    SetBool(sync, "openClose", true);
    SetInt(sync, "change", 1);
    SetBool(sync, "save", false);

    JsonValue *completion = SetObj(caps, "completionProvider");
    SetBool(completion, "resolveProvider", false);
    json_set_string(json_array_push(SetArray(completion, "triggerCharacters")), SV_LIT("."));
    JsonValue *signature = SetObj(caps, "signatureHelpProvider");
    json_set_string(json_array_push(SetArray(signature, "triggerCharacters")), SV_LIT(" "));
    SetBool(caps, "hoverProvider", true);
    SetBool(caps, "documentSymbolProvider", true);
    SetBool(caps, "foldingRangeProvider", true);
    SetBool(caps, "definitionProvider", true);
    SetBool(caps, "referencesProvider", true);
    SetBool(caps, "documentHighlightProvider", true);
    SetBool(SetObj(caps, "renameProvider"), "prepareProvider", true);
    SetBool(caps, "documentFormattingProvider", true);
    SetBool(caps, "documentRangeFormattingProvider", true);

    JsonValue *info = SetObj(result, "serverInfo");
    SetStr(info, "name", SV_LIT("mep-nix-lsp"));
    SetStr(info, "version", SV_LIT("1"));
}

static int HexDigit(char byte) {
    if (byte >= '0' && byte <= '9') return byte - '0';
    if (byte >= 'a' && byte <= 'f') return byte - 'a' + 10;
    if (byte >= 'A' && byte <= 'F') return byte - 'A' + 10;
    return -1;
}

static Str PathOf(StrView uri) {
    if (!sv_starts_with(uri, SV_LIT("file://"))) return str_from(uri);
    Str path = STR_INIT;
    for (size_t i = 7; i < uri.len; ++i) {
        if (uri.ptr[i] == '%' && uri.len - i >= 3) {
            const int hi = HexDigit(uri.ptr[i + 1]), lo = HexDigit(uri.ptr[i + 2]);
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

static void FreeDoc(OpenDoc *doc) {
    nix_lsp_document_free(doc->analysis);
    array_free(&doc->lines);
    str_free(&doc->source);
}

static OpenDoc *StoreDoc(NixServer *server, StrView uri, StrView source) {
    OpenDoc *doc = strmap_put(&server->docs, uri, NULL);
    FreeDoc(doc);
    doc->source = str_from(source);
    doc->lines = nix_lsp_split_lines(str_view(&doc->source));
    Str path = PathOf(uri);
    doc->analysis = nix_lsp_analyze(doc->lines.items, doc->lines.len, (NixParseOptions){str_view(&path), false});
    str_free(&path);
    return doc;
}

static OpenDoc *Doc(NixServer *server, StrView uri) {
    OpenDoc *doc = strmap_get(&server->docs, uri);
    return doc ? doc : StoreDoc(server, uri, SV_LIT(""));
}

static StrView UriOf(const JsonValue *params) { return AsString(Get(Get(params, "textDocument"), "uri")); }

static void Publish(StrView uri, const NixLspAnalyzed *doc) {
    JsonValue note = {0};
    SetStr(&note, "uri", uri);
    JsonValue *array = SetArray(&note, "diagnostics");
    if (doc) {
        NixDiagnostics diagnostics = nix_lsp_diagnostics(nix_lsp_document_text(doc), doc->parse, doc->index);
        for (size_t i = 0; i < diagnostics.items.len; ++i) {
            const NixDiagnostic *diag = &diagnostics.items.items[i];
            JsonValue *item = json_array_push(array);
            SetRange(item, "range", diag->range);
            SetInt(item, "severity", (int)diag->severity);
            SetStr(item, "code", diag->code);
            SetStr(item, "source", SV_LIT("nix"));
            SetStr(item, "message", diag->message);
            if (diag->unnecessary || diag->deprecated) {
                JsonValue *tags = SetArray(item, "tags");
                if (diag->unnecessary) json_set_number(json_array_push(tags), 1);
                if (diag->deprecated) json_set_number(json_array_push(tags), 2);
            }
        }
        nix_lsp_diagnostics_free(&diagnostics);
    }
    Notify("textDocument/publishDiagnostics", &note);
}

typedef struct Query {
    const NixLspAnalyzed *doc;
    NixLspText text;
    const JsonValue *params;
    StrView uri;
    int line, col, offset;
} Query;

typedef struct CompletionList {
    JsonValue *items;
    int line;
} CompletionList;

static void AddCompletion(NixCompletion item, void *context) {
    CompletionList *list = context;
    const size_t index = list->items->len;
    JsonValue *out = json_array_push(list->items);
    SetStr(out, "label", item.label);
    SetInt(out, "kind", (int)item.kind);
    SetStr(out, "insertText", item.label);
    SetInt(out, "insertTextFormat", 1);
    if (item.detail.len) SetStr(out, "detail", item.detail);
    if (item.builtin) {
        const StrView docs = nix_lsp_docs_get(sv_from_cstr(item.builtin->name));
        if (docs.len) Markdown(SetObj(out, "documentation"), docs);
    }
    Str order = str_printf("%04zu", index);
    SetStr(out, "sortText", str_view(&order));
    str_free(&order);
    JsonValue *edit = SetObj(out, "textEdit");
    SetRange(edit, "range", (NixLspTextRange){list->line, item.replace_start, list->line, item.replace_end});
    SetStr(edit, "newText", item.label);
}

static void Completion(JsonValue *out, const Query *q) {
    nix_lsp_docs_load();
    SetBool(out, "isIncomplete", false);
    CompletionList list = {SetArray(out, "items"), q->line};
    nix_lsp_completions(q->text, q->doc->parse, q->doc->index, q->line, q->col, AddCompletion, &list);
}

static void Hover(JsonValue *out, const Query *q) {
    nix_lsp_docs_load();
    NixHover hover = nix_lsp_hover(q->text, q->doc->parse, q->doc->index, q->offset);
    if (hover.found) {
        if (hover.builtin) {
            const StrView docs = nix_lsp_docs_get(sv_from_cstr(hover.builtin->name));
            if (docs.len) {
                str_push(&hover.markdown, '\n');
                str_append(&hover.markdown, docs);
                str_push(&hover.markdown, '\n');
            }
        }
        Markdown(SetObj(out, "contents"), str_view(&hover.markdown));
        SetRange(out, "range", hover.range);
    }
    str_free(&hover.markdown);
}

static void Symbols(JsonValue *out, const Query *q) {
    NixOutline outline = nix_lsp_outline(q->text, q->doc->parse->root);
    const size_t count = outline.symbols.len;
    JsonValue *nodes = xcalloc(count ? count : 1, sizeof(*nodes));
    for (size_t i = count; i-- > 0;) {
        const NixOutlineSymbol *symbol = &outline.symbols.items[i];
        JsonValue node = {0};
        SetStr(&node, "name", symbol->name);
        if (symbol->detail.len) SetStr(&node, "detail", symbol->detail);
        SetInt(&node, "kind", symbol->kind);
        SetRange(&node, "range", nix_lsp_range(q->text, symbol->start, symbol->end));
        SetRange(&node, "selectionRange", nix_lsp_range(q->text, symbol->selection_start, symbol->selection_end));
        if (nodes[i].type != JSON_NULL) SetMove(&node, "children", &nodes[i]);
        if (symbol->parent >= 0 && (size_t)symbol->parent < count)
            *json_array_push(&nodes[symbol->parent]) = node;
        else
            nodes[i] = node;
    }
    json_set_array(out);
    for (size_t i = 0; i < count; ++i) {
        if (outline.symbols.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(out) = nodes[i];
            json_init(&nodes[i]);
        }
        json_free(&nodes[i]);
    }
    free(nodes);
    nix_lsp_outline_free(&outline);
}

static void Folds(JsonValue *out, const Query *q) {
    NixFoldRanges folds = nix_lsp_folds(q->text, q->doc->parse);
    json_set_array(out);
    for (size_t i = 0; i < folds.len; ++i) {
        const NixFoldRange *fold = &folds.items[i];
        JsonValue *item = json_array_push(out);
        SetInt(item, "startLine", fold->start_line);
        SetInt(item, "endLine", fold->end_line);
        if (fold->comment) SetStr(item, "kind", SV_LIT("comment"));
    }
    nix_lsp_folds_free(&folds);
}

static void Definition(JsonValue *out, const Query *q) {
    NixOccurrences occurrences = nix_lsp_definition(q->doc->index, q->doc->parse->root, q->offset);
    for (size_t i = 0; i < occurrences.len; ++i) {
        const NixOccurrence *location = &occurrences.items[i];
        JsonValue *item = json_array_push(out);
        SetStr(item, "uri", q->uri);
        SetRange(item, "range", nix_lsp_range(q->text, location->start, location->end));
    }
    nix_lsp_occurrences_free(&occurrences);
}

static void References(JsonValue *out, const Query *q, bool highlights) {
    const JsonValue *context = json_object_get(q->params, SV_LIT("context"));
    const JsonValue *include = Get(context, "includeDeclaration");
    const bool include_declaration = highlights || !context || (include->type == JSON_BOOL && include->boolean);
    NixOccurrences occurrences = nix_lsp_references(q->doc->index, q->doc->parse->root, q->offset);
    json_set_array(out);
    for (size_t i = 0; i < occurrences.len; ++i) {
        const NixOccurrence *reference = &occurrences.items[i];
        if (reference->declaration && !include_declaration) continue;
        JsonValue *item = json_array_push(out);
        if (!highlights) SetStr(item, "uri", q->uri);
        SetRange(item, "range", nix_lsp_range(q->text, reference->start, reference->end));
        if (highlights) SetInt(item, "kind", reference->declaration ? 3 : 2);
    }
    nix_lsp_occurrences_free(&occurrences);
}

static void PrepareRename(JsonValue *out, const Query *q) {
    NixRenameTarget target = nix_lsp_prepare_rename(q->doc->index, q->doc->parse->root, q->offset);
    if (target.found) {
        SetRange(out, "range", nix_lsp_range(q->text, target.start, target.end));
        SetStr(out, "placeholder", target.name);
    }
}

static void AddEdit(JsonValue *out, NixLspTextRange range, StrView text) {
    JsonValue *edit = json_array_push(out);
    SetRange(edit, "range", range);
    SetStr(edit, "newText", text);
}

static void Rename(JsonValue *out, const Query *q, Str *error) {
    const StrView name = AsString(Get(q->params, "newName"));
    NixOccurrences occurrences = nix_lsp_rename(q->doc->index, q->doc->parse->root, q->offset, name,
                                                q->text.line_starts, q->text.line_count, error);
    if (!error->len) {
        JsonValue *edits = json_object_set(SetObj(out, "changes"), q->uri);
        json_set_array(edits);
        for (size_t i = 0; i < occurrences.len; ++i) {
            const NixOccurrence *edit = &occurrences.items[i];
            AddEdit(edits, nix_lsp_range(q->text, edit->start, edit->end), name);
        }
    }
    nix_lsp_occurrences_free(&occurrences);
}

static void Format(JsonValue *out, const OpenDoc *doc, Str *error) {
    NixFormatEdit edit = nix_lsp_format_edit(doc->lines.items, doc->lines.len, 100);
    str_set(error, str_view(&edit.error));
    json_set_array(out);
    if (edit.changed) AddEdit(out, edit.range, str_view(&edit.new_text));
    nix_lsp_format_edit_free(&edit);
}

static void SignatureHelp(JsonValue *out, const Query *q) {
    nix_lsp_docs_load();
    NixSignature signature = nix_lsp_signature_at(q->text, q->doc->parse, q->doc->index, q->offset);
    if (signature.found) {
        JsonValue *item = json_array_push(SetArray(out, "signatures"));
        SetStr(item, "label", str_view(&signature.label));
        const StrView docs = signature.builtin ? nix_lsp_docs_get(sv_from_cstr(signature.builtin->name)) :
                                                str_view(&signature.documentation);
        if (docs.len) Markdown(SetObj(item, "documentation"), docs);
        JsonValue *parameters = SetArray(item, "parameters");
        for (size_t i = 0; i < signature.params.len; ++i)
            SetStr(json_array_push(parameters), "label", str_view(&signature.params.items[i]));
        SetInt(out, "activeSignature", 0);
        SetInt(out, "activeParameter", signature.active_param);
    }
    nix_lsp_signature_free(&signature);
}

static void ReferenceLocations(JsonValue *out, const Query *q) { References(out, q, false); }
static void Highlights(JsonValue *out, const Query *q) { References(out, q, true); }

static void Request(NixServer *server, StrView method, const JsonValue *id, const JsonValue *params) {
    static const struct {
        const char *method;
        void (*run)(JsonValue *out, const Query *q);
    } handlers[] = {
        {"textDocument/completion", Completion},
        {"textDocument/hover", Hover},
        {"textDocument/documentSymbol", Symbols},
        {"textDocument/foldingRange", Folds},
        {"textDocument/definition", Definition},
        {"textDocument/references", ReferenceLocations},
        {"textDocument/documentHighlight", Highlights},
        {"textDocument/signatureHelp", SignatureHelp},
        {"textDocument/prepareRename", PrepareRename},
    };
    if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue copy = {0};
        json_copy(&copy, params);
        Reply(id, &copy);
        return;
    }

    void (*run)(JsonValue *, const Query *) = NULL;
    for (size_t i = 0; i < sizeof(handlers) / sizeof(*handlers); ++i) {
        if (sv_eq_cstr(method, handlers[i].method)) {
            run = handlers[i].run;
            break;
        }
    }
    const bool rename = sv_eq_cstr(method, "textDocument/rename");
    const bool format = sv_eq_cstr(method, "textDocument/formatting") ||
                        sv_eq_cstr(method, "textDocument/rangeFormatting");
    if (!run && !rename && !format) {
        Str error = str_from_cstr("Unsupported method: ");
        str_append(&error, method);
        ReplyError(id, -32601, str_view(&error));
        str_free(&error);
        return;
    }

    Query query = {.params = params, .uri = UriOf(params)};
    const OpenDoc *doc = Doc(server, query.uri);
    query.doc = doc->analysis;
    query.text = nix_lsp_document_text(query.doc);
    const JsonValue *position = Get(params, "position");
    query.line = AsInt(Get(position, "line"));
    query.col = AsInt(Get(position, "character"));
    query.offset = nix_lsp_offset(query.text, query.line, query.col);

    JsonValue result = {0};
    Str error = STR_INIT;
    if (run) run(&result, &query);
    else if (rename) Rename(&result, &query, &error);
    else Format(&result, doc, &error);
    if (error.len) ReplyError(id, -32803, str_view(&error));
    else Reply(id, &result);
    json_free(&result);
    str_free(&error);
}

static void HandleMessage(void *context, StrView body) {
    NixServer *server = context;
    JsonValue message = {0};
    if (!json_parse(body, &message)) return;
    const StrView method = AsString(Get(&message, "method"));
    const JsonValue *params = Get(&message, "params");
    const JsonValue *id = Get(&message, "id");
    if (sv_eq_cstr(method, "initialize")) {
        JsonValue result = {0};
        Capabilities(&result);
        Reply(id, &result);
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        JsonValue result = {0};
        Reply(id, &result);
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        const StrView uri = UriOf(params);
        const StrView source = AsString(Get(Get(params, "textDocument"), "text"));
        Publish(uri, StoreDoc(server, uri, source)->analysis);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const StrView uri = UriOf(params);
        const JsonValue *changes = Get(params, "contentChanges");
        if (changes->type == JSON_ARRAY && changes->len > 0) {
            const StrView source = AsString(Get(&changes->items[changes->len - 1], "text"));
            StoreDoc(server, uri, source);
        }
        Publish(uri, Doc(server, uri)->analysis);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        const StrView uri = UriOf(params);
        OpenDoc doc;
        if (strmap_remove(&server->docs, uri, &doc)) FreeDoc(&doc);
        Publish(uri, NULL);
    } else if (json_object_get(&message, SV_LIT("id")) &&
               !sv_eq_cstr(method, "initialized") && !sv_eq_cstr(method, "workspace/didChangeConfiguration") &&
               !sv_eq_cstr(method, "$/setTrace") && !sv_eq_cstr(method, "textDocument/didSave")) {
        Request(server, method, id, params);
    }
    json_free(&message);
}

int main(int argc, char **argv) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    int status = 0;
    if (nix_lsp_cli(argc, argv, &status)) return status;

    NixServer server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(OpenDoc));
    Str buffer = STR_INIT;
    char chunk[4096];
    while (server.running) {
#if defined(_WIN32)
        const int count = _read(_fileno(stdin), chunk, (unsigned int)sizeof(chunk));
#else
        const ssize_t count = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (count < 0 && errno == EINTR) continue;
#endif
        if (count <= 0) break;
        str_append_n(&buffer, chunk, (size_t)count);
        if (!rpc_pump_frames(&buffer, HandleMessage, &server)) break;
    }
    str_free(&buffer);
    for (size_t i = 0; i < strmap_len(&server.docs); ++i) FreeDoc(strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    nix_lsp_docs_free();
    return server.exit_code;
}
