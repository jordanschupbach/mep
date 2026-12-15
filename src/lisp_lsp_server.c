// Common Lisp language server and linter. Analysis reads source without evaluating it.
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"
#include "base/mem.h"
#include "lisp_lsp.h"
#include "lsp_documents.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct LispServer {
    LspDocuments docs;
    bool running, shutting_down;
    int exit_code;
} LispServer;

typedef struct Request {
    StrView uri;
    StrView *lines;
    size_t count;
    int line, col;
} Request;

static const JsonValue *get(const JsonValue *value, const char *key) {
    return value ? json_object_get(value, sv_from_cstr(key)) : NULL;
}

static StrView as_string(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int as_int(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    double n = value->number;
    if (!(n > (double)INT_MIN - 1.0 && n < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)n;
}

static void set_string(JsonValue *obj, const char *key, StrView value) {
    json_set_string(json_object_set(obj, sv_from_cstr(key)), value);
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

static void set_position(JsonValue *obj, int line, int col) {
    set_int(obj, "line", line);
    set_int(obj, "character", col);
}

static void set_range(JsonValue *obj, LispReaderRange range) {
    set_position(json_object_set(obj, SV_LIT("start")), range.line, range.col);
    set_position(json_object_set(obj, SV_LIT("end")), range.end_line, range.end_col);
}

static StrView *view_lines(const StrList *lines) {
    StrView *views = xcalloc(lines->len, sizeof(*views));
    for (size_t i = 0; i < lines->len; ++i) views[i] = str_view(&lines->items[i]);
    return views;
}

static Request request(const LspDocuments *docs, StrView uri, const JsonValue *params) {
    const StrList *lines = lsp_documents_get(docs, uri);
    const JsonValue *position = get(params, "position");
    Request r = {.uri = uri, .line = as_int(get(position, "line")), .col = as_int(get(position, "character"))};
    if (lines) {
        r.lines = view_lines(lines);
        r.count = lines->len;
    } else {
        r.lines = xcalloc(1, sizeof(*r.lines));
        r.count = 1;
    }
    return r;
}

static Str document_path(StrView uri) {
    return sv_starts_with(uri, SV_LIT("file://")) ? lsp_uri_to_path(uri) : (Str){0};
}

static JsonValue capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    set_string(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    set_bool(sync, "openClose", true);
    set_int(sync, "change", 1);
    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    set_bool(completion, "resolveProvider", false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT(":"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT("&"));
    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(" "));
    set_bool(caps, "hoverProvider", true);
    set_bool(caps, "documentSymbolProvider", true);
    set_bool(caps, "foldingRangeProvider", true);
    set_bool(caps, "definitionProvider", true);
    set_bool(caps, "referencesProvider", true);
    set_bool(caps, "documentHighlightProvider", true);
    set_bool(json_object_set(caps, SV_LIT("renameProvider")), "prepareProvider", true);
    set_bool(caps, "documentFormattingProvider", true);
    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    set_string(info, "name", SV_LIT("mep-lisp-lsp"));
    set_string(info, "version", SV_LIT("1"));
    return result;
}

static void publish(StrView uri, const StrList *lines) {
    JsonValue note = {0};
    set_string(&note, "uri", uri);
    JsonValue *items = json_object_set(&note, SV_LIT("diagnostics"));
    json_set_array(items);
    if (lines) {
        StrView *views = view_lines(lines);
        LispDocumentDiagnostics diagnostics = lisp_lsp_diagnostics(views, lines->len);
        for (size_t i = 0; i < diagnostics.len; ++i) {
            const LispDocumentDiagnostic *d = &diagnostics.items[i];
            JsonValue *item = json_array_push(items);
            set_range(json_object_set(item, SV_LIT("range")), d->range);
            set_int(item, "severity", (int)d->severity);
            set_string(item, "code", str_view(&d->code));
            set_string(item, "source", SV_LIT("lisp"));
            set_string(item, "message", str_view(&d->message));
        }
        lisp_lsp_diagnostics_free(&diagnostics);
        free(views);
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static void append_edit(JsonValue *items, LispReaderRange range, StrView text) {
    JsonValue *edit = json_array_push(items);
    set_range(json_object_set(edit, SV_LIT("range")), range);
    set_string(edit, "newText", text);
}

static JsonValue completion(const Request *r) {
    Str path = document_path(r->uri);
    LispDocumentCompletions items = lisp_lsp_completions(r->lines, r->count, r->line, r->col, str_view(&path));
    str_free(&path);
    JsonValue list = {0};
    set_bool(&list, "isIncomplete", false);
    JsonValue *array = json_object_set(&list, SV_LIT("items"));
    json_set_array(array);
    for (size_t i = 0; i < items.len; ++i) {
        const LispDocumentCompletion *item = &items.items[i];
        JsonValue *j = json_array_push(array);
        set_string(j, "label", str_view(&item->label));
        set_int(j, "kind", (int)item->kind);
        set_string(j, "insertText", str_view(&item->insert_text));
        set_int(j, "insertTextFormat", 1);
        if (item->detail.len) set_string(j, "detail", str_view(&item->detail));
        if (item->documentation.len) set_string(j, "documentation", str_view(&item->documentation));
        Str sort_text = str_printf("%04zu", i);
        set_string(j, "sortText", str_view(&sort_text));
        str_free(&sort_text);
        JsonValue *edit = json_object_set(j, SV_LIT("textEdit"));
        LispReaderRange range = {r->line, item->replace_start, r->line, item->replace_end};
        set_range(json_object_set(edit, SV_LIT("range")), range);
        set_string(edit, "newText", str_view(&item->insert_text));
    }
    lisp_lsp_completions_free(&items);
    return list;
}

static JsonValue hover(const Request *r) {
    Str path = document_path(r->uri);
    LispDocumentHover info = lisp_lsp_hover(r->lines, r->count, r->line, r->col, str_view(&path));
    str_free(&path);
    JsonValue out = {0};
    if (info.found) {
        JsonValue *contents = json_object_set(&out, SV_LIT("contents"));
        set_string(contents, "kind", info.markdown ? SV_LIT("markdown") : SV_LIT("plaintext"));
        set_string(contents, "value", str_view(&info.text));
        set_range(json_object_set(&out, SV_LIT("range")), info.range);
    }
    str_free(&info.text);
    return out;
}

static JsonValue symbols(const Request *r) {
    LispDocumentSymbols symbols = lisp_lsp_document_symbols(r->lines, r->count);
    JsonValue *nodes = xcalloc(symbols.len, sizeof(*nodes));
    // Construct children before their parent, preserving the outline's order.
    for (size_t i = symbols.len; i-- > 0;) {
        const LispDocumentSymbol *s = &symbols.items[i];
        JsonValue node = {0};
        set_string(&node, "name", str_view(&s->name));
        if (s->detail.len) set_string(&node, "detail", str_view(&s->detail));
        set_int(&node, "kind", (int)s->kind);
        size_t end = (size_t)s->range.end_line < r->count ? (size_t)s->range.end_line : r->count - 1;
        LispReaderRange range = {s->range.line, 0, (int)end, (int)r->lines[end].len};
        set_range(json_object_set(&node, SV_LIT("range")), range);
        set_range(json_object_set(&node, SV_LIT("selectionRange")), s->selection);
        if (nodes[i].type != JSON_NULL) {
            *json_object_set(&node, SV_LIT("children")) = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        if (s->parent >= 0 && (size_t)s->parent < symbols.len) {
            *json_array_push(&nodes[s->parent]) = node;
        } else {
            nodes[i] = node;
        }
    }
    JsonValue out = empty_array();
    for (size_t i = 0; i < symbols.len; ++i) {
        if (symbols.items[i].parent < 0 && nodes[i].type == JSON_OBJECT)
            *json_array_push(&out) = nodes[i];
        else
            json_free(&nodes[i]);
    }
    free(nodes);
    lisp_lsp_document_symbols_free(&symbols);
    return out;
}

static JsonValue folds(const Request *r) {
    LispDocumentFolds folds = lisp_lsp_document_folds(r->lines, r->count);
    JsonValue out = empty_array();
    for (size_t i = 0; i < folds.len; ++i) {
        const LispDocumentFold *fold = &folds.items[i];
        JsonValue *item = json_array_push(&out);
        set_int(item, "startLine", fold->start_line);
        set_int(item, "endLine", fold->end_line);
        if (fold->comment) set_string(item, "kind", SV_LIT("comment"));
    }
    array_free(&folds);
    return out;
}

static JsonValue definition(const Request *r) {
    Str path = document_path(r->uri);
    LispDocumentDefinition loc = lisp_lsp_definition(r->lines, r->count, r->line, r->col, str_view(&path));
    str_free(&path);
    JsonValue out = {0};
    if (loc.found) {
        Str uri = loc.path.len ? lsp_path_to_uri(str_view(&loc.path)) : (Str){0};
        set_string(&out, "uri", uri.len ? str_view(&uri) : r->uri);
        set_range(json_object_set(&out, SV_LIT("range")), loc.range);
        str_free(&uri);
    }
    str_free(&loc.path);
    return out;
}

static JsonValue references(const Request *r, bool highlights, bool include_declaration) {
    LispScopeReferences refs = lisp_lsp_references(r->lines, r->count, r->line, r->col);
    JsonValue out = empty_array();
    for (size_t i = 0; i < refs.len; ++i) {
        const LispScopeReference *ref = &refs.items[i];
        if (ref->definition && !include_declaration) continue;
        JsonValue *item = json_array_push(&out);
        if (highlights) set_int(item, "kind", ref->write ? 3 : 2);
        else set_string(item, "uri", r->uri);
        set_range(json_object_set(item, SV_LIT("range")), ref->range);
    }
    array_free(&refs);
    return out;
}

static JsonValue prepare_rename(const Request *r) {
    LispRenameTarget target = lisp_lsp_prepare_rename(r->lines, r->count, r->line, r->col);
    JsonValue out = {0};
    if (target.found) {
        set_range(json_object_set(&out, SV_LIT("range")), target.range);
        set_string(&out, "placeholder", str_view(&target.placeholder));
    }
    str_free(&target.placeholder);
    return out;
}

static void rename_reply(const Request *r, const JsonValue *id, StrView name) {
    LispRenameResult rename = lisp_lsp_rename(r->lines, r->count, r->line, r->col, name);
    if (rename.error.len) {
        rpc_json_reply_error(id, -32803, str_view(&rename.error));
    } else {
        JsonValue out = {0};
        JsonValue *changes = json_object_set(&out, SV_LIT("changes"));
        JsonValue *items = json_object_set(changes, r->uri);
        json_set_array(items);
        for (size_t i = 0; i < rename.references.len; ++i)
            append_edit(items, rename.references.items[i].range, name);
        rpc_json_reply(id, out);
    }
    lisp_lsp_rename_result_free(&rename);
}

static JsonValue formatting(const Request *r) {
    LispDocumentEdit edit = lisp_lsp_document_format(r->lines, r->count);
    JsonValue out = empty_array();
    if (edit.changed) append_edit(&out, edit.range, str_view(&edit.text));
    str_free(&edit.text);
    return out;
}

static JsonValue signature_help(const Request *r) {
    Str path = document_path(r->uri);
    LispDocumentSignature sig = lisp_lsp_signature(r->lines, r->count, r->line, r->col, str_view(&path));
    str_free(&path);
    JsonValue out = {0};
    if (sig.found) {
        JsonValue *signature = json_array_push(json_object_set(&out, SV_LIT("signatures")));
        set_string(signature, "label", str_view(&sig.label));
        if (sig.documentation.len) set_string(signature, "documentation", str_view(&sig.documentation));
        JsonValue *params = json_object_set(signature, SV_LIT("parameters"));
        json_set_array(params);
        for (size_t i = 0; i < sig.parameters.params.len; ++i)
            set_string(json_array_push(params), "label", str_view(&sig.parameters.params.items[i]));
        if (sig.parameters.active >= 0) {
            set_int(signature, "activeParameter", sig.parameters.active);
            set_int(&out, "activeParameter", sig.parameters.active);
        }
        set_int(&out, "activeSignature", 0);
    }
    lisp_lsp_signature_free(&sig);
    return out;
}

typedef JsonValue (*RequestHandler)(const Request *);
typedef struct Method {
    const char *name;
    RequestHandler handler;
} Method;

static void dispatch_request(const LispServer *server, StrView method, StrView uri,
                             const JsonValue *id, const JsonValue *params) {
    static const Method methods[] = {
        {"textDocument/completion", completion},
        {"textDocument/hover", hover},
        {"textDocument/documentSymbol", symbols},
        {"textDocument/foldingRange", folds},
        {"textDocument/definition", definition},
        {"textDocument/signatureHelp", signature_help},
        {"textDocument/prepareRename", prepare_rename},
        {"textDocument/formatting", formatting},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        if (!sv_eq_cstr(method, methods[i].name)) continue;
        Request r = request(&server->docs, uri, params);
        rpc_json_reply(id, methods[i].handler(&r));
        free(r.lines);
        return;
    }
    if (sv_eq_cstr(method, "textDocument/references") || sv_eq_cstr(method, "textDocument/documentHighlight")) {
        Request r = request(&server->docs, uri, params);
        bool highlights = sv_eq_cstr(method, "textDocument/documentHighlight");
        const JsonValue *context = get(params, "context");
        const JsonValue *include = get(context, "includeDeclaration");
        bool include_declaration = highlights || !context || (include && include->type == JSON_BOOL && include->boolean);
        rpc_json_reply(id, references(&r, highlights, include_declaration));
        free(r.lines);
    } else if (sv_eq_cstr(method, "textDocument/rename")) {
        Request r = request(&server->docs, uri, params);
        rename_reply(&r, id, as_string(get(params, "newName")));
        free(r.lines);
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        Str message = str_from_cstr("Unsupported method: ");
        str_append(&message, method);
        rpc_json_reply_error(id, -32601, str_view(&message));
        str_free(&message);
    }
}

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    LispServer *server = context;
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->running = false;
        server->exit_code = server->shutting_down ? 0 : 1;
    } else if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
               sv_eq_cstr(method, "textDocument/didSave") || sv_eq_cstr(method, "$/setTrace")) {
        return;
    } else {
        const JsonValue *doc = get(params, "textDocument");
        StrView uri = as_string(get(doc, "uri"));
        if (sv_eq_cstr(method, "textDocument/didOpen")) {
            lsp_documents_set(&server->docs, uri, as_string(get(doc, "text")));
            publish(uri, lsp_documents_get(&server->docs, uri));
        } else if (sv_eq_cstr(method, "textDocument/didChange")) {
            const JsonValue *changes = get(params, "contentChanges");
            if (changes && changes->type == JSON_ARRAY && changes->len)
                lsp_documents_set(&server->docs, uri, as_string(get(&changes->items[changes->len - 1], "text")));
            publish(uri, lsp_documents_get(&server->docs, uri));
        } else if (sv_eq_cstr(method, "textDocument/didClose")) {
            lsp_documents_remove(&server->docs, uri);
            publish(uri, NULL);
        } else if (id) {
            dispatch_request(server, method, uri, id, params);
        }
    }
}

static void receive_frame(void *context, StrView body) {
    rpc_json_receive(body, context, dispatch);
}

static bool running(void *context) {
    return ((LispServer *)context)->running;
}

static bool lint_read(const char *path, Str *text) {
    if (sv_eq_cstr(SV_LIT("-"), path)) {
        char chunk[4096];
        size_t got;
        while ((got = fread(chunk, 1, sizeof(chunk), stdin)) != 0) str_append_n(text, chunk, got);
        return true;
    }
    if (fs_read_file(path, text)) return true;
#ifndef _WIN32
    // The previous ifstream opened directories and supplied empty text.
    if (errno == EISDIR) return true;
#endif
    return false;
}

static int lint(int argc, char *const *argv) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < (argc ? argc : 1); ++i) {
        const char *path = argc ? argv[i] : "-";
        Str text = {0};
        if (!lint_read(path, &text)) {
            fprintf(stderr, "mep-lisp-lsp: cannot read %s\n", path);
            unreadable = true;
            str_free(&text);
            continue;
        }
        StrList lines = lsp_document_lines(str_view(&text));
        StrView *views = view_lines(&lines);
        LispDocumentDiagnostics diagnostics = lisp_lsp_diagnostics(views, lines.len);
        for (size_t j = 0; j < diagnostics.len; ++j) {
            const LispDocumentDiagnostic *d = &diagnostics.items[j];
            Str line = lisp_lsp_format_diagnostic(sv_from_cstr(path), d->range, d->severity,
                                                   str_view(&d->code), str_view(&d->message));
            puts(str_cstr(&line));
            str_free(&line);
            if (lisp_lsp_diagnostic_fails(d->severity)) failed = true;
        }
        lisp_lsp_diagnostics_free(&diagnostics);
        free(views);
        strlist_free(&lines);
        str_free(&text);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        StrView first = sv_from_cstr(argv[1]);
        if (sv_eq_cstr(first, "--lint")) return lint(argc - 2, argv + 2);
        if (sv_eq_cstr(first, "--help") || sv_eq_cstr(first, "-h")) {
            puts("usage: mep-lisp-lsp                 run the language server on stdio\n"
                 "       mep-lisp-lsp --lint FILE...  print diagnostics (FILE '-' reads stdin)");
            return 0;
        }
        if (!sv_eq_cstr(first, "--stdio")) {
            fprintf(stderr, "mep-lisp-lsp: unknown argument %s (try --help)\n", argv[1]);
            return 2;
        }
    }
    LispServer server = {.running = true, .exit_code = 1};
    lsp_documents_init(&server.docs);
    rpc_stdio_run(&server, running, receive_frame);
    lsp_documents_free(&server.docs);
    return server.exit_code;
}
