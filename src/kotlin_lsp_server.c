// mep-kotlin-lsp serves Kotlin buffers over stdio and supports --lint.
#include <errno.h>
#include <limits.h>
#include <stdio.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "kotlin_lsp.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef ARRAY(StrView) Lines;

typedef struct OpenDoc {
    Str text;
    Lines lines;
    KtLspDocument *analysis;
} OpenDoc;

typedef struct KotlinServer {
    StrMap docs;
    bool running, shutting_down;
    int exit_code;
} KotlinServer;

static Lines split_lines(StrView text) {
    Lines lines = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    return lines;
}

static void doc_free(OpenDoc *doc) {
    kt_lsp_document_free(doc->analysis);
    array_free(&doc->lines);
    str_free(&doc->text);
}

static OpenDoc *store_doc(KotlinServer *server, StrView uri, StrView text) {
    OpenDoc doc = {0};
    doc.text = str_from(text);
    doc.lines = split_lines(str_view(&doc.text));
    doc.analysis = kt_lsp_analyze(doc.lines.items, doc.lines.len);
    OpenDoc *slot = strmap_put(&server->docs, uri, NULL);
    doc_free(slot);
    *slot = doc;
    return slot;
}

static const OpenDoc *get_doc(KotlinServer *server, StrView uri) {
    const OpenDoc *doc = strmap_get(&server->docs, uri);
    return doc ? doc : store_doc(server, uri, SV_LIT(""));
}

static StrView as_string(const JsonValue *v) {
    return v && v->type == JSON_STRING ? str_view(&v->string) : SV_LIT("");
}

static int as_int(const JsonValue *v) {
    if (!v || v->type != JSON_NUMBER) return 0;
    double n = v->number;
    if (!(n > (double)INT_MIN - 1.0 && n < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)n;
}

static void set_str(JsonValue *obj, const char *key, StrView s) {
    json_set_string(json_object_set(obj, sv_from_cstr(key)), s);
}

static void set_int(JsonValue *obj, const char *key, int value) {
    json_set_number(json_object_set(obj, sv_from_cstr(key)), value);
}

static void set_bool(JsonValue *obj, const char *key, bool value) {
    json_set_bool(json_object_set(obj, sv_from_cstr(key)), value);
}

static JsonValue empty_array(void) {
    JsonValue value = {0};
    json_set_array(&value);
    return value;
}

static void set_position(JsonValue *value, int line, int col) {
    set_int(value, "line", line);
    set_int(value, "character", col);
}

static void set_range(JsonValue *value, KtLspRange range) {
    set_position(json_object_set(value, SV_LIT("start")), range.line, range.col);
    set_position(json_object_set(value, SV_LIT("end")), range.end_line, range.end_col);
}

static void add_markup(JsonValue *parent, const char *key, StrView text) {
    JsonValue *doc = json_object_set(parent, sv_from_cstr(key));
    set_str(doc, "kind", SV_LIT("markdown"));
    set_str(doc, "value", text);
}

static JsonValue capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    set_str(caps, "positionEncoding", SV_LIT("utf-8"));

    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    set_bool(sync, "openClose", true);
    set_int(sync, "change", 1);
    set_bool(sync, "save", false);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    set_bool(completion, "resolveProvider", false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("."));

    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    set_bool(caps, "hoverProvider", true);
    set_bool(caps, "documentSymbolProvider", true);
    set_bool(caps, "foldingRangeProvider", true);
    set_bool(caps, "definitionProvider", true);
    set_bool(caps, "referencesProvider", true);
    set_bool(caps, "documentHighlightProvider", true);
    JsonValue *rename = json_object_set(caps, SV_LIT("renameProvider"));
    set_bool(rename, "prepareProvider", true);
    set_bool(caps, "documentFormattingProvider", true);
    set_bool(caps, "documentRangeFormattingProvider", true);

    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    set_str(info, "name", SV_LIT("mep-kotlin-lsp"));
    set_str(info, "version", SV_LIT("1"));
    return result;
}

static void publish(StrView uri, const KtLspDocument *doc) {
    JsonValue note = {0};
    set_str(&note, "uri", uri);
    JsonValue *items = json_object_set(&note, SV_LIT("diagnostics"));
    json_set_array(items);
    if (doc) {
        KtLspDiagnosticList diagnostics = kt_lsp_diagnostics(doc);
        for (size_t i = 0; i < diagnostics.len; ++i) {
            const KtLspDiagnostic *d = &diagnostics.items[i];
            JsonValue *item = json_array_push(items);
            set_range(json_object_set(item, SV_LIT("range")), d->range);
            set_int(item, "severity", (int)d->severity);
            set_str(item, "code", str_view(&d->code));
            set_str(item, "source", SV_LIT("kotlin"));
            set_str(item, "message", str_view(&d->message));
            if (d->unnecessary || d->deprecated) {
                JsonValue *tags = json_object_set(item, SV_LIT("tags"));
                if (d->unnecessary) json_set_number(json_array_push(tags), 1);
                if (d->deprecated) json_set_number(json_array_push(tags), 2);
            }
        }
        kt_lsp_diagnostics_free(&diagnostics);
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static JsonValue completion(const KtLspDocument *doc, int line, int col) {
    JsonValue result = {0};
    set_bool(&result, "isIncomplete", false);
    JsonValue *items = json_object_set(&result, SV_LIT("items"));
    json_set_array(items);
    KtLspCompletionItemList completions = kt_lsp_completions(doc, line, col);
    for (size_t i = 0; i < completions.len; ++i) {
        const KtLspCompletionItem *entry = &completions.items[i];
        JsonValue *item = json_array_push(items);
        set_str(item, "label", str_view(&entry->label));
        set_int(item, "kind", (int)entry->kind);
        set_str(item, "insertText", str_view(&entry->insert_text));
        set_int(item, "insertTextFormat", 1);
        if (entry->detail.len) set_str(item, "detail", str_view(&entry->detail));
        if (entry->documentation.len) add_markup(item, "documentation", str_view(&entry->documentation));
        char sort_text[32];
        snprintf(sort_text, sizeof sort_text, "%04zu", i);
        set_str(item, "sortText", sv_from_cstr(sort_text));
        JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
        KtLspRange range = {line, entry->replace_start, line, entry->replace_end};
        set_range(json_object_set(edit, SV_LIT("range")), range);
        set_str(edit, "newText", str_view(&entry->insert_text));
    }
    kt_lsp_completions_free(&completions);
    return result;
}

static JsonValue hover(const KtLspDocument *doc, int line, int col) {
    JsonValue result = {0};
    KtLspHoverInfo info = kt_lsp_hover(doc, line, col);
    if (info.found) {
        add_markup(&result, "contents", str_view(&info.text));
        set_range(json_object_set(&result, SV_LIT("range")), info.range);
    }
    kt_lsp_hover_free(&info);
    return result;
}

static JsonValue symbols(const KtLspDocument *doc) {
    KtLspSymbolList list = kt_lsp_symbols(doc);
    JsonValue *nodes = xcalloc(list.len, sizeof(*nodes));
    for (size_t i = list.len; i-- > 0;) {
        const KtLspSymbol *symbol = &list.items[i];
        JsonValue item = {0};
        set_str(&item, "name", str_view(&symbol->name));
        if (symbol->detail.len) set_str(&item, "detail", str_view(&symbol->detail));
        set_int(&item, "kind", (int)symbol->kind);
        set_range(json_object_set(&item, SV_LIT("range")), symbol->range);
        set_range(json_object_set(&item, SV_LIT("selectionRange")), symbol->sel_range);
        if (nodes[i].type != JSON_NULL) {
            *json_object_set(&item, SV_LIT("children")) = nodes[i];
            json_init(&nodes[i]);
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < list.len) {
            *json_array_push(&nodes[symbol->parent]) = item;
        } else {
            nodes[i] = item;
        }
    }
    JsonValue result = empty_array();
    for (size_t i = 0; i < list.len; ++i) {
        if (list.items[i].parent < 0 && nodes[i].type == JSON_OBJECT)
            *json_array_push(&result) = nodes[i];
        else
            json_free(&nodes[i]);
    }
    free(nodes);
    kt_lsp_symbols_free(&list);
    return result;
}

static JsonValue folds(const KtLspDocument *doc) {
    JsonValue result = empty_array();
    KtLspFoldList list = kt_lsp_folds(doc);
    for (size_t i = 0; i < list.len; ++i) {
        const KtLspFold *fold = &list.items[i];
        JsonValue *item = json_array_push(&result);
        set_int(item, "startLine", fold->start_line);
        set_int(item, "endLine", fold->end_line);
        if (fold->kind.len) set_str(item, "kind", str_view(&fold->kind));
    }
    kt_lsp_folds_free(&list);
    return result;
}

static JsonValue definition(const KtLspDocument *doc, StrView uri, int line, int col) {
    JsonValue result = {0};
    KtLspLocationList list = kt_lsp_definition(doc, line, col);
    for (size_t i = 0; i < list.len; ++i) {
        JsonValue *item = json_array_push(&result);
        set_str(item, "uri", uri);
        set_range(json_object_set(item, SV_LIT("range")), list.items[i].range);
    }
    kt_lsp_definition_free(&list);
    return result;
}

static JsonValue references(const KtLspDocument *doc, StrView uri, int line, int col,
                            bool include_declaration, bool highlights) {
    JsonValue result = empty_array();
    KtLspReferenceList list = kt_lsp_references(doc, line, col);
    for (size_t i = 0; i < list.len; ++i) {
        const KtLspReference *ref = &list.items[i];
        if (ref->is_definition && !include_declaration) continue;
        JsonValue *item = json_array_push(&result);
        if (!highlights) set_str(item, "uri", uri);
        set_range(json_object_set(item, SV_LIT("range")), ref->range);
        if (highlights) set_int(item, "kind", ref->is_definition ? 3 : 2);
    }
    kt_lsp_references_free(&list);
    return result;
}

static JsonValue prepare_rename(const KtLspDocument *doc, int line, int col) {
    JsonValue result = {0};
    KtLspRenameTarget target = kt_lsp_prepare_rename(doc, line, col);
    if (target.found) {
        set_range(json_object_set(&result, SV_LIT("range")), target.range);
        set_str(&result, "placeholder", str_view(&target.placeholder));
    }
    kt_lsp_rename_target_free(&target);
    return result;
}

static JsonValue edits_json(const KtLspTextEditList *edits) {
    JsonValue result = empty_array();
    for (size_t i = 0; i < edits->len; ++i) {
        const KtLspTextEdit *edit = &edits->items[i];
        JsonValue *item = json_array_push(&result);
        set_range(json_object_set(item, SV_LIT("range")), edit->range);
        set_str(item, "newText", str_view(&edit->new_text));
    }
    return result;
}

static JsonValue signature_help(const KtLspDocument *doc, int line, int col) {
    JsonValue result = {0};
    KtLspSignatureHelp help = kt_lsp_signature_at(doc, line, col);
    if (help.found) {
        JsonValue *signatures = json_object_set(&result, SV_LIT("signatures"));
        JsonValue *signature = json_array_push(signatures);
        set_str(signature, "label", str_view(&help.label));
        if (help.documentation.len) add_markup(signature, "documentation", str_view(&help.documentation));
        JsonValue *parameters = json_object_set(signature, SV_LIT("parameters"));
        json_set_array(parameters);
        for (size_t i = 0; i < help.params.len; ++i)
            set_str(json_array_push(parameters), "label", str_view(&help.params.items[i]));
        set_int(&result, "activeSignature", 0);
        set_int(&result, "activeParameter", help.active_param);
    }
    kt_lsp_signature_free(&help);
    return result;
}

static void reply_edits(const JsonValue *id, KtLspTextEditList edits, Str error, const StrView *rename_uri) {
    if (error.len) {
        rpc_json_reply_error(id, -32803, str_view(&error));
    } else {
        JsonValue result = edits_json(&edits);
        if (rename_uri) {
            JsonValue rename = {0};
            JsonValue *changes = json_object_set(&rename, SV_LIT("changes"));
            *json_object_set(changes, *rename_uri) = result;
            result = rename;
        }
        rpc_json_reply(id, result);
    }
    kt_lsp_edits_free(&edits);
    str_free(&error);
}

static const JsonValue *get(const JsonValue *value, const char *key) {
    return value ? json_object_get(value, sv_from_cstr(key)) : NULL;
}

typedef enum Request {
    REQUEST_UNKNOWN,
    REQUEST_COMPLETION,
    REQUEST_HOVER,
    REQUEST_SYMBOLS,
    REQUEST_FOLDS,
    REQUEST_DEFINITION,
    REQUEST_REFERENCES,
    REQUEST_HIGHLIGHTS,
    REQUEST_SIGNATURE,
    REQUEST_PREPARE_RENAME,
    REQUEST_RENAME,
    REQUEST_FORMAT,
} Request;

static Request document_request(StrView method) {
    static const struct { const char *name; Request request; } methods[] = {
        {"textDocument/completion", REQUEST_COMPLETION},
        {"textDocument/hover", REQUEST_HOVER},
        {"textDocument/documentSymbol", REQUEST_SYMBOLS},
        {"textDocument/foldingRange", REQUEST_FOLDS},
        {"textDocument/definition", REQUEST_DEFINITION},
        {"textDocument/references", REQUEST_REFERENCES},
        {"textDocument/documentHighlight", REQUEST_HIGHLIGHTS},
        {"textDocument/signatureHelp", REQUEST_SIGNATURE},
        {"textDocument/prepareRename", REQUEST_PREPARE_RENAME},
        {"textDocument/rename", REQUEST_RENAME},
        {"textDocument/formatting", REQUEST_FORMAT},
        {"textDocument/rangeFormatting", REQUEST_FORMAT},
    };
    for (size_t i = 0; i < sizeof methods / sizeof methods[0]; ++i)
        if (sv_eq_cstr(method, methods[i].name)) return methods[i].request;
    return REQUEST_UNKNOWN;
}

static void handle_request(KotlinServer *server, StrView method, StrView uri,
                           const JsonValue *id, const JsonValue *params) {
    Request request = document_request(method);
    if (request == REQUEST_UNKNOWN) {
        Str reason = str_from_cstr("Unsupported method: ");
        str_append(&reason, method);
        rpc_json_reply_error(id, -32601, str_view(&reason));
        str_free(&reason);
        return;
    }

    const OpenDoc *doc = get_doc(server, uri);
    const JsonValue *position = get(params, "position");
    int line = as_int(get(position, "line"));
    int col = as_int(get(position, "character"));
    JsonValue result = {0};
    switch (request) {
    case REQUEST_COMPLETION: result = completion(doc->analysis, line, col); break;
    case REQUEST_HOVER: result = hover(doc->analysis, line, col); break;
    case REQUEST_SYMBOLS: result = symbols(doc->analysis); break;
    case REQUEST_FOLDS: result = folds(doc->analysis); break;
    case REQUEST_DEFINITION: result = definition(doc->analysis, uri, line, col); break;
    case REQUEST_REFERENCES: {
        const JsonValue *context = get(params, "context");
        const JsonValue *flag = get(context, "includeDeclaration");
        bool include = !context || (flag && flag->type == JSON_BOOL && flag->boolean);
        result = references(doc->analysis, uri, line, col, include, false);
        break;
    }
    case REQUEST_HIGHLIGHTS: result = references(doc->analysis, uri, line, col, true, true); break;
    case REQUEST_SIGNATURE: result = signature_help(doc->analysis, line, col); break;
    case REQUEST_PREPARE_RENAME: result = prepare_rename(doc->analysis, line, col); break;
    case REQUEST_RENAME: {
        Str reason = {0};
        StrView name = as_string(get(params, "newName"));
        KtLspTextEditList edits = kt_lsp_rename(doc->analysis, line, col, name, &reason);
        reply_edits(id, edits, reason, &uri);
        return;
    }
    case REQUEST_FORMAT: {
        Str reason = {0};
        KtLspTextEditList edits = kt_lsp_format(doc->lines.items, doc->lines.len, 100, &reason);
        reply_edits(id, edits, reason, NULL);
        return;
    }
    case REQUEST_UNKNOWN: return;
    }
    rpc_json_reply(id, result);
}

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    KotlinServer *server = context;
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
        sv_eq_cstr(method, "$/setTrace") || sv_eq_cstr(method, "textDocument/didSave")) {
        return;
    }

    const JsonValue *text_doc = get(params, "textDocument");
    StrView uri = as_string(get(text_doc, "uri"));
    if (sv_eq_cstr(method, "textDocument/didOpen")) {
        const OpenDoc *doc = store_doc(server, uri, as_string(get(text_doc, "text")));
        publish(uri, doc->analysis);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = get(params, "contentChanges");
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            store_doc(server, uri, as_string(get(last, "text")));
        }
        publish(uri, get_doc(server, uri)->analysis);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        OpenDoc removed;
        if (strmap_remove(&server->docs, uri, &removed)) doc_free(&removed);
        publish(uri, NULL);
    } else if (id && sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else if (id) {
        handle_request(server, method, uri, id, params);
    }
}

static void receive_frame(void *context, StrView body) {
    rpc_json_receive(body, context, dispatch);
}

static bool running(void *context) {
    return ((KotlinServer *)context)->running;
}

static bool lint_read(const char *path, Str *text) {
    if (sv_eq_cstr(SV_LIT("-"), path)) {
        char chunk[4096];
        size_t got;
        while ((got = fread(chunk, 1, sizeof chunk, stdin)) != 0) str_append_n(text, chunk, got);
        return true;
    }
    if (fs_read_file(path, text)) return true;
#ifndef _WIN32
    // The previous ifstream opened directories and supplied empty text.
    if (errno == EISDIR) return true;
#endif
    return false;
}

static int lint(int count, char *const *paths) {
    bool failed = false;
    bool unreadable = false;
    const int files = count ? count : 1;
    for (int i = 0; i < files; ++i) {
        const char *path = count ? paths[i] : "-";
        Str text = {0};
        if (!lint_read(path, &text)) {
            fprintf(stderr, "mep-kotlin-lsp: cannot read %s\n", path);
            unreadable = true;
            str_free(&text);
            continue;
        }

        Lines lines = split_lines(str_view(&text));
        KtLspDocument *doc = kt_lsp_analyze(lines.items, lines.len);
        KtLspDiagnosticList diagnostics = kt_lsp_diagnostics(doc);
        for (size_t j = 0; j < diagnostics.len; ++j) {
            const KtLspDiagnostic *diag = &diagnostics.items[j];
            Str formatted = kt_lsp_format_diagnostic(sv_from_cstr(path), diag);
            puts(str_cstr(&formatted));
            str_free(&formatted);
            if (kt_lsp_diagnostic_fails(diag)) failed = true;
        }
        kt_lsp_diagnostics_free(&diagnostics);
        kt_lsp_document_free(doc);
        array_free(&lines);
        str_free(&text);
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        StrView first = sv_from_cstr(argv[1]);
        if (sv_eq_cstr(first, "--lint")) return lint(argc - 2, argv + 2);
        if (sv_eq_cstr(first, "--help") || sv_eq_cstr(first, "-h")) {
            printf("usage: mep-kotlin-lsp                  run the language server on stdio\n"
                   "       mep-kotlin-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n");
            return 0;
        }
        if (!sv_eq_cstr(first, "--stdio")) {
            fprintf(stderr, "mep-kotlin-lsp: unknown argument %s (try --help)\n", argv[1]);
            return 2;
        }
    }

    KotlinServer server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(OpenDoc));
    rpc_stdio_run(&server, running, receive_frame);
    for (size_t i = 0; i < strmap_len(&server.docs); ++i) doc_free(strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    return server.exit_code;
}
