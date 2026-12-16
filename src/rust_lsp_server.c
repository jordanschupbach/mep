// `mep-rust-lsp`: the wire half of mep's own Rust language server, and a
// command-line linter. Speaks LSP over stdio; every answer comes from
// rust_lsp.h's pure analysis functions.
//
//   mep-rust-lsp                    the language server on stdio
//   mep-rust-lsp --lint FILE...     diagnostics as path:line:col: severity: message [code];
//                                     exit 1 on any error or warning ('-' reads stdin)
//   mep-rust-lsp --doc NAME [--dir DIR] [--file FILE [--line N]]
//                                   Markdown docs of NAME (DataFrame, DataFrame::select,
//                                     Vec::push, println) from FILE, the Cargo workspace
//                                     at DIR and std; with --line (1-based) NAME's
//                                     occurrence on that line of FILE is resolved first
//   mep-rust-lsp --outline FILE     FILE's items: depth, kind, name, line, signature, summary
//   mep-rust-lsp --cargo-command [--verb run|build|test] FILE
//                                   the cargo command line for FILE (cd PKG && cargo run
//                                     --example NAME); exit 1 without a Cargo.toml
//   mep-rust-lsp --format FILE...   the files formatted (rust_format.h, the crate's edition
//                                     and rustfmt.toml)
//
// The workspace (initialize's workspaceFolders / rootUri: its Cargo workspace members and
// path dependencies) and MEP_RUST_PATH are indexed at initialize; a file opened from another
// Cargo workspace indexes that one; a saved file is indexed again.
//
// Single-threaded and synchronous; Content-Length framing via
// rpc_stdio.h / rpc_json.h, full text sync, `positionEncoding: "utf-8"`.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/mem.h"
#include "json.h"
#include "lsp_documents.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"
#include "rust_lsp.h"

// --- Reading -----------------------------------------------------------------------------------

// The file's bytes ("-": standard input); false when it cannot be opened.
static bool read_all(const char *path, Str *text) {
    const bool standard_input = strcmp(path, "-") == 0;
    FILE *input = standard_input ? stdin : fopen(path, "rb");
    if (!input) return false;
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), input)) != 0) str_append_n(text, chunk, count);
    if (!standard_input) fclose(input);
    return true;
}

// A file:// URI's path, "" for any other.
static Str uri_to_path(StrView uri) {
    if (!sv_starts_with(uri, SV_LIT("file://"))) return (Str)STR_INIT;
    return lsp_uri_to_path(uri);
}

// --- JSON ---------------------------------------------------------------------------------------

static const JsonValue *jget(const JsonValue *v, const char *key) {
    return v ? json_object_get(v, sv_from_cstr(key)) : NULL;
}

static StrView jstring(const JsonValue *v) {
    return v && v->type == JSON_STRING ? str_view(&v->string) : SV_LIT("");
}

static int jint(const JsonValue *v) { return v && v->type == JSON_NUMBER ? (int)v->number : 0; }

static bool jbool(const JsonValue *v) { return v && v->type == JSON_BOOL ? v->boolean : false; }

static JsonValue *jset(JsonValue *object, const char *key) { return json_object_set(object, sv_from_cstr(key)); }

static void set_number(JsonValue *object, const char *key, int value) { json_set_number(jset(object, key), value); }

static void set_string(JsonValue *object, const char *key, StrView value) { json_set_string(jset(object, key), value); }

static void set_bool(JsonValue *object, const char *key, bool value) { json_set_bool(jset(object, key), value); }

static void set_value(JsonValue *object, const char *key, JsonValue value) { *jset(object, key) = value; }

static JsonValue position(int line, int character) {
    JsonValue p = {0};
    json_set_object(&p);
    set_number(&p, "line", line);
    set_number(&p, "character", character);
    return p;
}

static JsonValue range_of(RustLspRange range) {
    JsonValue r = {0};
    json_set_object(&r);
    set_value(&r, "start", position(range.line, range.col));
    set_value(&r, "end", position(range.end_line, range.end_col));
    return r;
}

static JsonValue edits_json(const RustLspTextEdits *edits) {
    JsonValue arr = {0};
    json_set_array(&arr);
    for (size_t i = 0; i < edits->len; i++) {
        JsonValue j = {0};
        json_set_object(&j);
        set_value(&j, "range", range_of(edits->items[i].range));
        set_string(&j, "newText", edits->items[i].new_text);
        *json_array_push(&arr) = j;
    }
    return arr;
}

static JsonValue markdown(StrView text) {
    JsonValue doc = {0};
    json_set_object(&doc);
    set_string(&doc, "kind", SV_LIT("markdown"));
    set_string(&doc, "value", text);
    return doc;
}

// --- The server ---------------------------------------------------------------------------------

typedef struct {
    StrList lines;
    RustLspDocument *analysis;
} OpenDoc;

typedef struct {
    StrMap docs;  // uri -> OpenDoc
    bool running;
    bool shutting_down;
    int exit_code;
} Server;

static void open_doc_free(OpenDoc *d) {
    strlist_free(&d->lines);
    rust_lsp_document_free(d->analysis);
    d->analysis = NULL;
}

static void server_set(Server *s, StrView uri, StrView text) {
    OpenDoc *d = strmap_put(&s->docs, uri, NULL);
    open_doc_free(d);
    d->lines = lsp_document_lines(text);
    Str path = uri_to_path(uri);
    d->analysis = rust_lsp_analyze(&d->lines, str_view(&path));
    str_free(&path);
}

static OpenDoc *server_doc(Server *s, StrView uri) {
    OpenDoc *d = strmap_get(&s->docs, uri);
    if (d) return d;
    server_set(s, uri, SV_LIT(""));
    return strmap_get(&s->docs, uri);
}

static StrView uri_of(const JsonValue *params) { return jstring(jget(jget(params, "textDocument"), "uri")); }
static int line_of(const JsonValue *params) { return jint(jget(jget(params, "position"), "line")); }
static int col_of(const JsonValue *params) { return jint(jget(jget(params, "position"), "character")); }
static const RustLspDocument *analysis(Server *s, const JsonValue *params) {
    return server_doc(s, uri_of(params))->analysis;
}

static JsonValue capabilities(void) {
    JsonValue sync = {0};
    json_set_object(&sync);
    set_bool(&sync, "openClose", true);
    set_number(&sync, "change", 1);
    set_bool(&sync, "save", false);

    JsonValue completion = {0};
    json_set_object(&completion);
    set_bool(&completion, "resolveProvider", false);
    JsonValue completion_triggers = {0};
    json_set_array(&completion_triggers);
    json_set_string(json_array_push(&completion_triggers), SV_LIT("."));
    set_value(&completion, "triggerCharacters", completion_triggers);

    JsonValue signature = {0};
    json_set_object(&signature);
    JsonValue signature_triggers = {0};
    json_set_array(&signature_triggers);
    json_set_string(json_array_push(&signature_triggers), SV_LIT("("));
    json_set_string(json_array_push(&signature_triggers), SV_LIT(","));
    set_value(&signature, "triggerCharacters", signature_triggers);

    JsonValue rename = {0};
    json_set_object(&rename);
    set_bool(&rename, "prepareProvider", true);

    JsonValue caps = {0};
    json_set_object(&caps);
    set_string(&caps, "positionEncoding", SV_LIT("utf-8"));
    set_value(&caps, "textDocumentSync", sync);
    set_value(&caps, "completionProvider", completion);
    set_value(&caps, "signatureHelpProvider", signature);
    set_bool(&caps, "hoverProvider", true);
    set_bool(&caps, "documentSymbolProvider", true);
    set_bool(&caps, "foldingRangeProvider", true);
    set_bool(&caps, "definitionProvider", true);
    set_bool(&caps, "referencesProvider", true);
    set_bool(&caps, "documentHighlightProvider", true);
    set_value(&caps, "renameProvider", rename);
    set_bool(&caps, "documentFormattingProvider", true);
    set_bool(&caps, "documentRangeFormattingProvider", true);

    JsonValue info = {0};
    json_set_object(&info);
    set_string(&info, "name", SV_LIT("mep-rust-lsp"));
    set_string(&info, "version", SV_LIT("1"));

    JsonValue result = {0};
    json_set_object(&result);
    set_value(&result, "capabilities", caps);
    set_value(&result, "serverInfo", info);
    return result;
}

static void publish(Server *s, StrView uri) {
    JsonValue arr = {0};
    json_set_array(&arr);
    size_t count = 0;
    const RustLspDiagnostic *diags = rust_lsp_diagnostics(server_doc(s, uri)->analysis, &count);
    for (size_t i = 0; i < count; i++) {
        const RustLspDiagnostic *d = &diags[i];
        JsonValue j = {0};
        json_set_object(&j);
        set_value(&j, "range", range_of(d->range));
        set_number(&j, "severity", (int)d->severity);
        set_string(&j, "code", d->code);
        set_string(&j, "source", SV_LIT("rust"));
        set_string(&j, "message", d->message);
        if (d->unnecessary || d->deprecated) {
            JsonValue tags = {0};
            json_set_array(&tags);
            if (d->unnecessary) json_set_number(json_array_push(&tags), 1);
            if (d->deprecated) json_set_number(json_array_push(&tags), 2);
            set_value(&j, "tags", tags);
        }
        *json_array_push(&arr) = j;
    }
    JsonValue note = {0};
    json_set_object(&note);
    set_string(&note, "uri", uri);
    set_value(&note, "diagnostics", arr);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static JsonValue completion_json(Server *s, const JsonValue *params, Arena *a) {
    const int line = line_of(params);
    const RustLspCompletionItems items = rust_lsp_completions(a, analysis(s, params), line, col_of(params));
    JsonValue arr = {0};
    json_set_array(&arr);
    for (size_t i = 0; i < items.len; i++) {
        const RustLspCompletionItem *it = &items.items[i];
        JsonValue j = {0};
        json_set_object(&j);
        set_string(&j, "label", it->label);
        set_number(&j, "kind", (int)it->kind);
        set_string(&j, "insertText", it->insert_text);
        set_number(&j, "insertTextFormat", 1);
        if (it->detail.len) set_string(&j, "detail", it->detail);
        if (it->documentation.len) set_value(&j, "documentation", markdown(it->documentation));
        char sort_text[32];
        snprintf(sort_text, sizeof sort_text, "%04zu", i);
        set_string(&j, "sortText", sv_from_cstr(sort_text));
        JsonValue range = {0};
        json_set_object(&range);
        set_value(&range, "start", position(line, it->replace_start));
        set_value(&range, "end", position(line, it->replace_end));
        JsonValue edit = {0};
        json_set_object(&edit);
        set_value(&edit, "range", range);
        set_string(&edit, "newText", it->insert_text);
        set_value(&j, "textEdit", edit);
        *json_array_push(&arr) = j;
    }
    JsonValue list = {0};
    json_set_object(&list);
    set_bool(&list, "isIncomplete", false);
    set_value(&list, "items", arr);
    return list;
}

static JsonValue hover_json(Server *s, const JsonValue *params, Arena *a) {
    const RustLspHoverInfo info = rust_lsp_hover(a, analysis(s, params), line_of(params), col_of(params));
    JsonValue out = {0};
    if (!info.found) return out;
    json_set_object(&out);
    set_value(&out, "contents", markdown(info.text));
    set_value(&out, "range", range_of(info.range));
    return out;
}

static JsonValue symbols_json(Server *s, const JsonValue *params, Arena *a) {
    const RustLspSymbols syms = rust_lsp_symbols(a, analysis(s, params));
    JsonValue *nodes = calloc(syms.len ? syms.len : 1, sizeof *nodes);
    if (!nodes) abort();
    for (size_t i = syms.len; i-- > 0;) {
        const RustLspSymbol *sym = &syms.items[i];
        JsonValue j = {0};
        json_set_object(&j);
        set_string(&j, "name", sym->name);
        if (sym->detail.len) set_string(&j, "detail", sym->detail);
        set_number(&j, "kind", (int)sym->kind);
        set_value(&j, "range", range_of(sym->range));
        set_value(&j, "selectionRange", range_of(sym->sel_range));
        if (nodes[i].type != JSON_NULL) {  // its children, collected (last first) below
            set_value(&j, "children", nodes[i]);
            json_init(&nodes[i]);
        }
        if (sym->parent >= 0 && (size_t)sym->parent < syms.len) {
            *json_array_push(&nodes[(size_t)sym->parent]) = j;
        } else {
            json_free(&nodes[i]);
            nodes[i] = j;
        }
    }
    JsonValue arr = {0};
    json_set_array(&arr);
    for (size_t i = 0; i < syms.len; i++) {
        if (syms.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&arr) = nodes[i];
            json_init(&nodes[i]);
        }
    }
    for (size_t i = 0; i < syms.len; i++) json_free(&nodes[i]);
    free(nodes);
    return arr;
}

static JsonValue folds_json(Server *s, const JsonValue *params, Arena *a) {
    JsonValue arr = {0};
    json_set_array(&arr);
    const RustLspFolds folds = rust_lsp_folds(a, analysis(s, params));
    for (size_t i = 0; i < folds.len; i++) {
        const RustLspFold *f = &folds.items[i];
        JsonValue j = {0};
        json_set_object(&j);
        set_number(&j, "startLine", f->start_line);
        set_number(&j, "endLine", f->end_line);
        if (f->kind[0]) set_string(&j, "kind", sv_from_cstr(f->kind));
        *json_array_push(&arr) = j;
    }
    return arr;
}

static JsonValue definition_json(Server *s, const JsonValue *params, Arena *a) {
    const StrView uri = uri_of(params);
    JsonValue arr = {0};
    json_set_array(&arr);
    const RustLspLocations locs = rust_lsp_definition(a, analysis(s, params), line_of(params), col_of(params));
    for (size_t i = 0; i < locs.len; i++) {
        const RustLspLocation *loc = &locs.items[i];
        JsonValue j = {0};
        json_set_object(&j);
        if (loc->path.len == 0) {
            set_string(&j, "uri", uri);
        } else {
            Str file_uri = lsp_path_to_uri(loc->path);
            set_string(&j, "uri", str_view(&file_uri));
            str_free(&file_uri);
        }
        set_value(&j, "range", range_of(loc->range));
        *json_array_push(&arr) = j;
    }
    if (json_size(&arr) == 0) json_set_null(&arr);
    return arr;
}

static JsonValue references_json(Server *s, const JsonValue *params, Arena *a) {
    const StrView uri = uri_of(params);
    const bool include_declaration = !jget(params, "context") || jbool(jget(jget(params, "context"), "includeDeclaration"));
    JsonValue arr = {0};
    json_set_array(&arr);
    const RustLspReferences refs = rust_lsp_references(a, analysis(s, params), line_of(params), col_of(params));
    for (size_t i = 0; i < refs.len; i++) {
        if (refs.items[i].is_definition && !include_declaration) continue;
        JsonValue j = {0};
        json_set_object(&j);
        set_string(&j, "uri", uri);
        set_value(&j, "range", range_of(refs.items[i].range));
        *json_array_push(&arr) = j;
    }
    return arr;
}

static JsonValue highlights_json(Server *s, const JsonValue *params, Arena *a) {
    JsonValue arr = {0};
    json_set_array(&arr);
    const RustLspReferences refs = rust_lsp_references(a, analysis(s, params), line_of(params), col_of(params));
    for (size_t i = 0; i < refs.len; i++) {
        JsonValue j = {0};
        json_set_object(&j);
        set_value(&j, "range", range_of(refs.items[i].range));
        set_number(&j, "kind", refs.items[i].is_definition ? 3 : 2);
        *json_array_push(&arr) = j;
    }
    return arr;
}

static JsonValue prepare_rename_json(Server *s, const JsonValue *params, Arena *a) {
    const RustLspRenameTarget t = rust_lsp_prepare_rename(a, analysis(s, params), line_of(params), col_of(params));
    JsonValue out = {0};
    if (!t.found) return out;
    json_set_object(&out);
    set_value(&out, "range", range_of(t.range));
    set_string(&out, "placeholder", t.placeholder);
    return out;
}

static JsonValue rename_json(Server *s, const JsonValue *params, Arena *a, Str *error) {
    const StrView uri = uri_of(params);
    const RustLspTextEdits edits = rust_lsp_rename(a, analysis(s, params), line_of(params), col_of(params),
                                                   jstring(jget(params, "newName")), error);
    JsonValue out = {0};
    if (error->len) return out;
    JsonValue changes = {0};
    json_set_object(&changes);
    *json_object_set(&changes, uri) = edits_json(&edits);
    json_set_object(&out);
    set_value(&out, "changes", changes);
    return out;
}

static JsonValue signature_help_json(Server *s, const JsonValue *params, Arena *a) {
    const RustLspSignatureHelp sh = rust_lsp_signature_at(a, analysis(s, params), line_of(params), col_of(params));
    JsonValue out = {0};
    if (!sh.found) return out;
    JsonValue parameters = {0};
    json_set_array(&parameters);
    for (size_t i = 0; i < sh.params.len; i++) {
        JsonValue p = {0};
        json_set_object(&p);
        set_string(&p, "label", sh.params.items[i]);
        *json_array_push(&parameters) = p;
    }
    JsonValue signature = {0};
    json_set_object(&signature);
    set_string(&signature, "label", sh.label);
    if (sh.documentation.len) set_value(&signature, "documentation", markdown(sh.documentation));
    set_value(&signature, "parameters", parameters);
    JsonValue signatures = {0};
    json_set_array(&signatures);
    *json_array_push(&signatures) = signature;
    json_set_object(&out);
    set_value(&out, "signatures", signatures);
    set_number(&out, "activeSignature", 0);
    set_number(&out, "activeParameter", sh.active_param);
    return out;
}

static void handle_initialize(const JsonValue *params) {
    StrList roots = STRLIST_INIT;
    const JsonValue *folders = jget(params, "workspaceFolders");
    if (folders && folders->type == JSON_ARRAY) {
        for (size_t i = 0; i < folders->len; i++) {
            Str p = uri_to_path(jstring(jget(&folders->items[i], "uri")));
            if (p.len) strlist_push(&roots, str_view(&p));
            str_free(&p);
        }
    }
    if (roots.len == 0) {
        Str p = uri_to_path(jstring(jget(params, "rootUri")));
        if (p.len == 0) str_append(&p, jstring(jget(params, "rootPath")));
        if (p.len) strlist_push(&roots, str_view(&p));
        str_free(&p);
    }
    StrView *views = malloc((roots.len ? roots.len : 1) * sizeof *views);
    if (!views) abort();
    for (size_t i = 0; i < roots.len; i++) views[i] = str_view(&roots.items[i]);
    rust_lsp_set_workspace(views, roots.len);
    free(views);
    strlist_free(&roots);
}

static void handle_message(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *s = context;
    const bool is_request = id != NULL;

    if (sv_eq_cstr(method, "initialize")) {
        handle_initialize(params);
        rpc_json_reply(id, capabilities());
        return;
    }
    if (sv_eq_cstr(method, "shutdown")) {
        s->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
        return;
    }
    if (sv_eq_cstr(method, "exit")) {
        s->exit_code = s->shutting_down ? 0 : 1;
        s->running = false;
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didSave")) {
        Str path = uri_to_path(uri_of(params));
        if (path.len) rust_lsp_index_file(str_view(&path));
        str_free(&path);
        return;
    }
    if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
        sv_eq_cstr(method, "$/setTrace")) {
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didOpen")) {
        const StrView uri = uri_of(params);
        Str path = uri_to_path(uri);
        if (path.len) rust_lsp_ensure_indexed(str_view(&path));
        str_free(&path);
        server_set(s, uri, jstring(jget(jget(params, "textDocument"), "text")));
        publish(s, uri);
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didChange")) {
        const StrView uri = uri_of(params);
        const JsonValue *changes = jget(params, "contentChanges");
        if (changes && changes->type == JSON_ARRAY && changes->len > 0)
            server_set(s, uri, jstring(jget(&changes->items[changes->len - 1], "text")));
        publish(s, uri);
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didClose")) {
        const StrView uri = uri_of(params);
        OpenDoc old;
        if (strmap_remove(&s->docs, uri, &old)) open_doc_free(&old);
        JsonValue note = {0};
        json_set_object(&note);
        set_string(&note, "uri", uri);
        JsonValue empty = {0};
        json_set_array(&empty);
        set_value(&note, "diagnostics", empty);
        rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
        return;
    }
    if (!is_request) return;

    Arena arena;
    arena_init(&arena);
    if (sv_eq_cstr(method, "textDocument/completion")) {
        rpc_json_reply(id, completion_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/hover")) {
        rpc_json_reply(id, hover_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/documentSymbol")) {
        rpc_json_reply(id, symbols_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/foldingRange")) {
        rpc_json_reply(id, folds_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/definition")) {
        rpc_json_reply(id, definition_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/references")) {
        rpc_json_reply(id, references_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/documentHighlight")) {
        rpc_json_reply(id, highlights_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/signatureHelp")) {
        rpc_json_reply(id, signature_help_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/prepareRename")) {
        rpc_json_reply(id, prepare_rename_json(s, params, &arena));
    } else if (sv_eq_cstr(method, "textDocument/rename")) {
        Str error = STR_INIT;
        JsonValue result = rename_json(s, params, &arena, &error);
        if (error.len) {
            json_free(&result);
            rpc_json_reply_error(id, -32803, str_view(&error));
        } else {
            rpc_json_reply(id, result);
        }
        str_free(&error);
    } else if (sv_eq_cstr(method, "textDocument/formatting") || sv_eq_cstr(method, "textDocument/rangeFormatting")) {
        Str error = STR_INIT;
        Str path = uri_to_path(uri_of(params));
        const RustLspTextEdits edits =
            rust_lsp_format(&arena, &server_doc(s, uri_of(params))->lines, 100, &error, str_view(&path));
        if (error.len) {
            rpc_json_reply_error(id, -32803, str_view(&error));
        } else {
            rpc_json_reply(id, edits_json(&edits));
        }
        str_free(&path);
        str_free(&error);
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue copy = {0};
        if (params) json_copy(&copy, params);
        rpc_json_reply(id, copy);
    } else {
        Str message = str_from(SV_LIT("Unsupported method: "));
        str_append(&message, method);
        rpc_json_reply_error(id, -32601, str_view(&message));
        str_free(&message);
    }
    arena_free(&arena);
}

static void on_frame(void *context, StrView body) { rpc_json_receive(body, context, handle_message); }

static bool server_running(void *context) { return ((Server *)context)->running; }

// --- Command-line modes --------------------------------------------------------------------------

static int doc_command(int argc, char **argv) {
    const char *name = NULL, *dir = NULL, *file = NULL;
    int line = -1;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            dir = argv[++i];
        } else if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) {
            file = argv[++i];
        } else if (strcmp(argv[i], "--line") == 0 && i + 1 < argc) {
            line = atoi(argv[++i]) - 1;
        } else if (!name || !name[0]) {
            name = argv[i];
        }
    }
    if (!name || !name[0]) {
        fprintf(stderr, "usage: mep-rust-lsp --doc NAME [--dir DIR] [--file FILE [--line N]]\n");
        return 2;
    }
    if (dir && !dir[0]) dir = NULL;
    if (file && !file[0]) file = NULL;
    if (dir) {
        const StrView root = sv_from_cstr(dir);
        rust_lsp_set_workspace(&root, 1);
    }
    Arena arena;
    arena_init(&arena);
    StrView out = SV_LIT("");
    if (file) {
        FILE *probe = fopen(file, "rb");
        if (probe) {
            fclose(probe);
            Str text = STR_INIT;
            read_all(file, &text);
            if (!dir) rust_lsp_ensure_indexed(sv_from_cstr(file));
            StrList lines = lsp_document_lines(str_view(&text));
            RustLspDocument *doc = rust_lsp_analyze(&lines, sv_from_cstr(file));
            out = rust_lsp_doc_for(&arena, sv_from_cstr(name), doc, line);
            rust_lsp_document_free(doc);
            strlist_free(&lines);
            str_free(&text);
        }
    }
    if (out.len == 0) out = rust_lsp_doc_for(&arena, sv_from_cstr(name), NULL, -1);
    if (out.len == 0) {
        fprintf(stderr, "mep-rust-lsp: no documentation for %s\n", name);
        arena_free(&arena);
        return 1;
    }
    printf("%.*s\n", (int)out.len, out.ptr);
    arena_free(&arena);
    return 0;
}

static int outline_command(int argc, char **argv) {
    if (argc == 0) {
        fprintf(stderr, "usage: mep-rust-lsp --outline FILE\n");
        return 2;
    }
    Str text = STR_INIT;
    if (!read_all(argv[0], &text)) {
        fprintf(stderr, "mep-rust-lsp: cannot read %s\n", argv[0]);
        return 2;
    }
    StrList lines = lsp_document_lines(str_view(&text));
    RustLspDocument *doc = rust_lsp_analyze(&lines, strcmp(argv[0], "-") == 0 ? SV_LIT("") : sv_from_cstr(argv[0]));
    Arena arena;
    arena_init(&arena);
    const RustLspOutlineRows rows = rust_lsp_outline(&arena, doc);
    for (size_t i = 0; i < rows.len; i++) {
        const RustLspOutlineRow *r = &rows.items[i];
        printf("%d\t%.*s\t%.*s\t%d\t%.*s\t%.*s\n", r->depth, (int)r->kind.len, r->kind.ptr, (int)r->name.len,
               r->name.ptr, r->line + 1, (int)r->signature.len, r->signature.ptr, (int)r->summary.len,
               r->summary.ptr);
    }
    arena_free(&arena);
    rust_lsp_document_free(doc);
    strlist_free(&lines);
    str_free(&text);
    return 0;
}

static int cargo_command(int argc, char **argv) {
    const char *verb = "run", *file = NULL;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--verb") == 0 && i + 1 < argc) {
            verb = argv[++i];
        } else if (!file || !file[0]) {
            file = argv[i];
        }
    }
    if (!file || !file[0]) {
        fprintf(stderr, "usage: mep-rust-lsp --cargo-command [--verb run|build|test] FILE\n");
        return 2;
    }
    Str cmd = rust_lsp_cargo_command(sv_from_cstr(file), sv_from_cstr(verb));
    if (cmd.len == 0) {
        fprintf(stderr, "mep-rust-lsp: no Cargo.toml above %s\n", file);
        str_free(&cmd);
        return 1;
    }
    printf("%s\n", str_cstr(&cmd));
    str_free(&cmd);
    return 0;
}

static int format_files(int argc, char **argv) {
    int status = 0;
    Str text = STR_INIT;
    for (int i = 0; i < argc || i == 0; i++) {
        const char *f = argc ? argv[i] : "-";
        str_clear(&text);
        if (!read_all(f, &text)) {
            fprintf(stderr, "mep-rust-lsp: cannot read %s\n", f);
            status = 2;
            continue;
        }
        StrList lines = lsp_document_lines(str_view(&text));
        Str error = STR_INIT;
        Arena arena;
        arena_init(&arena);
        const RustLspTextEdits edits =
            rust_lsp_format(&arena, &lines, 100, &error, strcmp(f, "-") == 0 ? SV_LIT("") : sv_from_cstr(f));
        if (error.len) {
            fprintf(stderr, "%s: %s\n", f, str_cstr(&error));
            status = 1;
        } else if (edits.len == 0) {
            fwrite(text.ptr, 1, text.len, stdout);
        } else {
            // Apply the one edit.
            const RustLspTextEdit *e = &edits.items[0];
            Str result = STR_INIT;
            for (int k = 0; k < e->range.line; k++) {
                str_append(&result, str_view(&lines.items[(size_t)k]));
                str_push(&result, '\n');
            }
            str_append(&result, sv_sub(str_view(&lines.items[(size_t)e->range.line]), 0, (size_t)e->range.col));
            str_append(&result, e->new_text);
            str_append(&result, sv_tail(str_view(&lines.items[(size_t)e->range.end_line]), (size_t)e->range.end_col));
            for (size_t k = (size_t)e->range.end_line + 1; k < lines.len; k++) {
                str_push(&result, '\n');
                str_append(&result, str_view(&lines.items[k]));
            }
            fwrite(result.ptr, 1, result.len, stdout);
            str_free(&result);
        }
        arena_free(&arena);
        str_free(&error);
        strlist_free(&lines);
    }
    str_free(&text);
    return status;
}

static int lint(int argc, char **argv) {
    bool failed = false;
    bool unreadable = false;
    Str text = STR_INIT;
    Str line = STR_INIT;
    for (int i = 0; i < argc || i == 0; i++) {
        const char *path = argc ? argv[i] : "-";
        str_clear(&text);
        if (!read_all(path, &text)) {
            fprintf(stderr, "mep-rust-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }
        StrList lines = lsp_document_lines(str_view(&text));
        RustLspDocument *doc = rust_lsp_analyze(&lines, strcmp(path, "-") == 0 ? SV_LIT("") : sv_from_cstr(path));
        size_t count = 0;
        const RustLspDiagnostic *diags = rust_lsp_diagnostics(doc, &count);
        for (size_t k = 0; k < count; k++) {
            str_clear(&line);
            rust_lsp_format_diagnostic(&line, sv_from_cstr(path), &diags[k]);
            printf("%s\n", str_cstr(&line));
            if (rust_lsp_diagnostic_fails(&diags[k])) failed = true;
        }
        rust_lsp_document_free(doc);
        strlist_free(&lines);
    }
    str_free(&line);
    str_free(&text);
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *first = argv[1];
        if (strcmp(first, "--lint") == 0) return lint(argc - 2, argv + 2);
        if (strcmp(first, "--doc") == 0) return doc_command(argc - 2, argv + 2);
        if (strcmp(first, "--outline") == 0) return outline_command(argc - 2, argv + 2);
        if (strcmp(first, "--cargo-command") == 0) return cargo_command(argc - 2, argv + 2);
        if (strcmp(first, "--format") == 0) return format_files(argc - 2, argv + 2);
        if (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0) {
            printf("usage: mep-rust-lsp                  run the language server on stdio\n"
                   "       mep-rust-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                   "       mep-rust-lsp --doc NAME [--dir DIR] [--file FILE [--line N]]\n"
                   "                                     Markdown docs of NAME\n"
                   "       mep-rust-lsp --outline FILE   FILE's items, one per line\n"
                   "       mep-rust-lsp --cargo-command [--verb run|build|test] FILE\n"
                   "                                     the cargo command line for FILE\n"
                   "       mep-rust-lsp --format FILE... the files formatted\n");
            return 0;
        }
        if (strcmp(first, "--stdio") != 0) {
            fprintf(stderr, "mep-rust-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    Server server = {.running = true, .shutting_down = false, .exit_code = 1};
    strmap_init(&server.docs, sizeof(OpenDoc));
    rpc_stdio_run(&server, server_running, on_frame);
    const int code = server.exit_code;
    for (size_t i = 0; i < strmap_len(&server.docs); i++) open_doc_free(strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    return code;
}
