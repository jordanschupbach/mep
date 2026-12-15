// `mep-haskell-lsp`: the wire half of mep's own Haskell language server and a
// command-line linter. Speaks LSP over stdio; every answer comes from
// haskell_lsp.h's pure analysis functions.
//
//   mep-haskell-lsp                    the language server on stdio
//   mep-haskell-lsp --lint FILE...     diagnostics as path:line:col: severity: message [code];
//                                          exit 1 on any error or warning ('-' reads stdin)
//   mep-haskell-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...
//                                      NAME's Haddock comment as Markdown (dataFrameSelect,
//                                          Datamunge.newDataFrame, DataFrame, Data.Map.Strict.insertWith,
//                                          foldr), from the files, the Haskell files under DIR
//                                          (default: .), MEP_HASKELL_PATH and the library; exit 1 if none
//   mep-haskell-lsp --outline FILE     the file's declarations, one per line:
//                                          depth TAB kind TAB name TAB line TAB signature TAB summary
//
// No formatter and no --run: a Haskell file runs with `runghc` or compiles with
// `ghc` directly (the Run button and the org/mepml blocks do that).
//
// The workspace (initialize's workspaceFolders / rootUri) and MEP_HASKELL_PATH
// are indexed at initialize; a saved file is indexed again.
//
// Single-threaded and synchronous; Content-Length framing via
// rpc_framing.h, full text sync, `positionEncoding: "utf-8"`.
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "haskell_lsp.h"
#include "lsp_documents.h"
#include "rpc_json.h"
#include "rpc_stdio.h"
#include "base/mem.h"

typedef struct Server {
    HaskellLspCore *core;
    StrMap docs;
    bool running, shutting_down;
    int exit_code;
} Server;

typedef struct Query {
    HaskellLspCore *core;
    const HaskellCoreDocument *doc;
    StrView uri;
    int line, col;
} Query;

#define STRING(obj, key, value) json_set_string(json_object_set((obj), SV_LIT(key)), (value))
#define NUMBER(obj, key, value) json_set_number(json_object_set((obj), SV_LIT(key)), (value))
#define BOOL(obj, key, value) json_set_bool(json_object_set((obj), SV_LIT(key)), (value))

static const JsonValue *member(const JsonValue *obj, StrView key) {
    return obj ? json_object_get(obj, key) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    return value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1 ? (int)value->number : INT_MIN;
}

static StrView uri_of(const JsonValue *params) {
    return string_value(member(member(params, SV_LIT("textDocument")), SV_LIT("uri")));
}

static JsonValue position(int line, int col) {
    JsonValue out = {0};
    NUMBER(&out, "line", line);
    NUMBER(&out, "character", col);
    return out;
}

static JsonValue range_json(int line, int col, int end_line, int end_col) {
    JsonValue out = {0};
    *json_object_set(&out, SV_LIT("start")) = position(line, col);
    *json_object_set(&out, SV_LIT("end")) = position(end_line, end_col);
    return out;
}

static JsonValue name_range(HaskellNameRange range) {
    return range_json(range.line, range.col, range.line, range.end_col);
}

static JsonValue symbol_range(HaskellSymbolRange range) {
    return range_json(range.line, range.col, range.end_line, range.end_col);
}

static void markdown(JsonValue *object, StrView text) {
    STRING(object, "kind", SV_LIT("markdown"));
    STRING(object, "value", text);
}

static int hex_digit(unsigned char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static Str uri_to_path(StrView uri) {
    Str out = {0};
    if (!sv_starts_with(uri, SV_LIT("file://"))) return out;
    for (size_t i = 7; i < uri.len; i++) {
        char ch = uri.ptr[i];
        if (ch == '%' && i + 2 < uri.len) {
            int high = hex_digit((unsigned char)uri.ptr[i + 1]);
            int low = hex_digit((unsigned char)uri.ptr[i + 2]);
            if (high >= 0 && low >= 0) {
                ch = (char)(high * 16 + low);
                i += 2;
            }
        }
        str_push(&out, ch);
    }
    return out;
}

static Str path_to_uri(StrView path) {
    static const char hex[] = "0123456789ABCDEF";
    Str out = str_from_cstr("file://");
    for (size_t i = 0; i < path.len; i++) {
        unsigned char ch = (unsigned char)path.ptr[i];
        if (isalnum(ch) || ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            str_push(&out, (char)ch);
        } else {
            str_push(&out, '%');
            str_push(&out, hex[ch >> 4]);
            str_push(&out, hex[ch & 15]);
        }
    }
    return out;
}

static HaskellCoreDocument *analyze(StrView text, StrView path) {
    StrList lines = lsp_document_lines(text);
    StrView *views = xmalloc(xmul(lines.len, sizeof(*views)));
    for (size_t i = 0; i < lines.len; i++) views[i] = str_view(&lines.items[i]);
    HaskellCoreDocument *doc = haskell_core_analyze(views, lines.len, path);
    free(views);
    strlist_free(&lines);
    return doc;
}

static void set_document(Server *server, StrView uri, StrView text) {
    Str path = uri_to_path(uri);
    HaskellCoreDocument *doc = analyze(text, str_view(&path));
    str_free(&path);
    HaskellCoreDocument **slot = strmap_put(&server->docs, uri, NULL);
    haskell_core_document_free(*slot);
    *slot = doc;
}

static HaskellCoreDocument *get_document(Server *server, StrView uri) {
    HaskellCoreDocument **slot = strmap_get(&server->docs, uri);
    if (!slot) {
        set_document(server, uri, (StrView){0});
        slot = strmap_get(&server->docs, uri);
    }
    return *slot;
}

static Query read_query(Server *server, const JsonValue *params) {
    StrView uri = uri_of(params);
    const JsonValue *pos = member(params, SV_LIT("position"));
    return (Query){server->core, get_document(server, uri), uri,
                   int_value(member(pos, SV_LIT("line"))), int_value(member(pos, SV_LIT("character")))};
}

static JsonValue capabilities(void) {
    JsonValue out = {0};
    JsonValue *caps = json_object_set(&out, SV_LIT("capabilities"));
    STRING(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    BOOL(sync, "openClose", true);
    NUMBER(sync, "change", 1);
    BOOL(sync, "save", true);
    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    BOOL(completion, "resolveProvider", false);
    json_set_string(json_array_push(json_object_set(completion, SV_LIT("triggerCharacters"))), SV_LIT("."));
    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    JsonValue *triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT(" "));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); i++) {
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    }
    BOOL(json_object_set(caps, SV_LIT("renameProvider")), "prepareProvider", true);
    JsonValue *info = json_object_set(&out, SV_LIT("serverInfo"));
    STRING(info, "name", SV_LIT("mep-haskell-lsp"));
    STRING(info, "version", SV_LIT("1"));
    return out;
}

static void set_workspace(HaskellLspCore *core, const StrList *roots) {
    StrView *views = xmalloc(xmul(roots->len, sizeof(*views)));
    for (size_t i = 0; i < roots->len; i++) views[i] = str_view(&roots->items[i]);
    haskell_core_set_workspace(core, sv_from_cstr(getenv("MEP_HASKELL_PATH")), views, roots->len);
    free(views);
}

static void initialize(Server *server, const JsonValue *params) {
    StrList roots = {0};
    const JsonValue *folders = member(params, SV_LIT("workspaceFolders"));
    if (folders && folders->type == JSON_ARRAY) {
        for (size_t i = 0; i < folders->len; i++) {
            Str path = uri_to_path(string_value(member(&folders->items[i], SV_LIT("uri"))));
            if (path.len) strlist_push(&roots, str_view(&path));
            str_free(&path);
        }
    }
    if (!roots.len) {
        Str path = uri_to_path(string_value(member(params, SV_LIT("rootUri"))));
        StrView root = path.len ? str_view(&path) : string_value(member(params, SV_LIT("rootPath")));
        if (root.len) strlist_push(&roots, root);
        str_free(&path);
    }
    set_workspace(server->core, &roots);
    strlist_free(&roots);
}

static void publish(StrView uri, const HaskellCoreDocument *doc) {
    JsonValue params = {0};
    STRING(&params, "uri", uri);
    JsonValue *items = json_object_set(&params, SV_LIT("diagnostics"));
    json_set_array(items);
    if (doc) {
        HaskellSyntaxDiags diagnostics = haskell_core_diagnostics(doc);
        for (size_t i = 0; i < diagnostics.len; i++) {
            const HaskellSyntaxDiag *d = &diagnostics.items[i];
            JsonValue *item = json_array_push(items);
            *json_object_set(item, SV_LIT("range")) = range_json(d->line, d->col, d->end_line, d->end_col);
            NUMBER(item, "severity", 1);
            STRING(item, "code", sv_from_cstr(d->code));
            STRING(item, "source", SV_LIT("haskell"));
            STRING(item, "message", str_view(&d->message));
        }
        haskell_syntax_diagnostics_free(&diagnostics);
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

static JsonValue completion(Query q) {
    HaskellCompletions completions = haskell_core_complete(q.core, q.doc, q.line, q.col);
    JsonValue out = {0};
    BOOL(&out, "isIncomplete", false);
    JsonValue *items = json_object_set(&out, SV_LIT("items"));
    json_set_array(items);
    for (size_t i = 0; i < completions.len; i++) {
        const HaskellCompletion *c = &completions.items[i];
        JsonValue *item = json_array_push(items);
        StrView label = str_view(&c->label);
        STRING(item, "label", label);
        NUMBER(item, "kind", c->kind);
        STRING(item, "insertText", label);
        NUMBER(item, "insertTextFormat", 1);
        if (c->detail.len) STRING(item, "detail", str_view(&c->detail));
        if (c->documentation.len) markdown(json_object_set(item, SV_LIT("documentation")), str_view(&c->documentation));
        Str sort = str_printf("%04zu", i);
        STRING(item, "sortText", str_view(&sort));
        str_free(&sort);
        JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
        *json_object_set(edit, SV_LIT("range")) = range_json(q.line, c->start, q.line, c->end);
        STRING(edit, "newText", label);
    }
    haskell_completions_free(&completions);
    return out;
}

static JsonValue hover(Query q) {
    HaskellCoreHover result = haskell_core_hover(q.core, q.doc, q.line, q.col);
    JsonValue out = {0};
    if (result.text.len) {
        markdown(json_object_set(&out, SV_LIT("contents")), str_view(&result.text));
        *json_object_set(&out, SV_LIT("range")) = symbol_range(result.range);
    }
    str_free(&result.text);
    return out;
}

static JsonValue symbols(Query q) {
    HaskellSymbols result = haskell_core_symbols(q.doc);
    JsonValue *nodes = xcalloc(result.len, sizeof(*nodes));
    for (size_t i = result.len; i-- > 0;) {
        const HaskellSymbolEntry *s = &result.items[i];
        JsonValue item = {0};
        STRING(&item, "name", str_view(&s->decl->name));
        if (s->decl->signature.len) STRING(&item, "detail", str_view(&s->decl->signature));
        NUMBER(&item, "kind", s->kind);
        *json_object_set(&item, SV_LIT("range")) = symbol_range(s->range);
        *json_object_set(&item, SV_LIT("selectionRange")) = symbol_range(s->selection);
        if (nodes[i].type != JSON_NULL) {
            *json_object_set(&item, SV_LIT("children")) = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        if (s->parent >= 0 && (size_t)s->parent < result.len) {
            *json_array_push(&nodes[s->parent]) = item;
        } else {
            nodes[i] = item;
        }
    }
    JsonValue out = {0};
    json_set_array(&out);
    for (size_t i = 0; i < result.len; i++) {
        if (result.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&out) = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        json_free(&nodes[i]);
    }
    free(nodes);
    haskell_symbols_free(&result);
    return out;
}

static JsonValue folds(Query q) {
    HaskellSyntaxFolds result = haskell_core_folds(q.doc);
    JsonValue out = {0};
    json_set_array(&out);
    for (size_t i = 0; i < result.len; i++) {
        const HaskellSyntaxFold *fold = &result.items[i];
        JsonValue *item = json_array_push(&out);
        NUMBER(item, "startLine", fold->start_line);
        NUMBER(item, "endLine", fold->end_line);
        if (fold->kind[0]) STRING(item, "kind", sv_from_cstr(fold->kind));
    }
    haskell_syntax_folds_free(&result);
    return out;
}

static JsonValue definitions(Query q) {
    HaskellDefinitions result = haskell_core_definitions(q.core, q.doc, q.line, q.col);
    JsonValue out = {0};
    for (size_t i = 0; i < result.len; i++) {
        const HaskellDefinition *def = &result.items[i];
        JsonValue *item = json_array_push(&out);
        Str uri = def->path.len ? path_to_uri(def->path) : (Str){0};
        STRING(item, "uri", def->path.len ? str_view(&uri) : q.uri);
        str_free(&uri);
        *json_object_set(item, SV_LIT("range")) = name_range(def->range);
    }
    haskell_definitions_free(&result);
    return out;
}

static JsonValue references(Query q, bool include_declaration, bool highlights) {
    HaskellReferences result = haskell_core_references(q.core, q.doc, q.line, q.col);
    JsonValue out = {0};
    json_set_array(&out);
    for (size_t i = 0; i < result.len; i++) {
        const HaskellReference *ref = &result.items[i];
        if (ref->is_definition && !include_declaration) continue;
        JsonValue *item = json_array_push(&out);
        if (!highlights) STRING(item, "uri", q.uri);
        *json_object_set(item, SV_LIT("range")) = name_range(ref->range);
        if (highlights) NUMBER(item, "kind", ref->is_definition ? 3 : 2);
    }
    haskell_references_free(&result);
    return out;
}

static JsonValue prepare_rename(Query q) {
    HaskellRenameSite site = haskell_core_rename_site(q.core, q.doc, q.line, q.col);
    JsonValue out = {0};
    if (site.name.len) {
        *json_object_set(&out, SV_LIT("range")) = name_range(site.range);
        STRING(&out, "placeholder", site.name);
    }
    return out;
}

static JsonValue rename_symbol(Query q, StrView name, Str *error) {
    HaskellReferences refs = haskell_core_rename(q.core, q.doc, q.line, q.col, name, error);
    JsonValue out = {0};
    if (!error->len) {
        JsonValue *edits = json_object_set(json_object_set(&out, SV_LIT("changes")), q.uri);
        json_set_array(edits);
        for (size_t i = 0; i < refs.len; i++) {
            JsonValue *edit = json_array_push(edits);
            *json_object_set(edit, SV_LIT("range")) = name_range(refs.items[i].range);
            STRING(edit, "newText", name);
        }
    }
    haskell_references_free(&refs);
    return out;
}

static JsonValue signature_help(Query q) {
    HaskellSignatureHelp result = haskell_core_signature(q.core, q.doc, q.line, q.col);
    JsonValue out = {0};
    if (result.params.len) {
        JsonValue *signature = json_array_push(json_object_set(&out, SV_LIT("signatures")));
        STRING(signature, "label", str_view(&result.label));
        if (result.documentation.len) markdown(json_object_set(signature, SV_LIT("documentation")), str_view(&result.documentation));
        JsonValue *params = json_object_set(signature, SV_LIT("parameters"));
        for (size_t i = 0; i < result.params.len; i++) {
            const HaskellSignatureParam *param = &result.params.items[i];
            JsonValue *p = json_array_push(params);
            JsonValue *label = json_object_set(p, SV_LIT("label"));
            json_set_number(json_array_push(label), param->start);
            json_set_number(json_array_push(label), param->end);
            if (param->doc.len) markdown(json_object_set(p, SV_LIT("documentation")), str_view(&param->doc));
        }
        NUMBER(&out, "activeSignature", 0);
        NUMBER(&out, "activeParameter", result.active_param);
    }
    haskell_signature_help_free(&result);
    return out;
}

static bool sync_document(Server *server, StrView method, const JsonValue *params) {
    StrView uri = uri_of(params);
    if (sv_eq_cstr(method, "textDocument/didSave")) {
        Str path = uri_to_path(uri);
        if (path.len) haskell_core_index_file(server->core, str_view(&path));
        str_free(&path);
        HaskellCoreDocument **slot = strmap_get(&server->docs, uri);
        if (slot) publish(uri, *slot);
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        StrView text = string_value(member(member(params, SV_LIT("textDocument")), SV_LIT("text")));
        set_document(server, uri, text);
        publish(uri, get_document(server, uri));
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            set_document(server, uri, string_value(member(&changes->items[changes->len - 1], SV_LIT("text"))));
        }
        publish(uri, get_document(server, uri));
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        HaskellCoreDocument *doc = NULL;
        if (strmap_remove(&server->docs, uri, &doc)) haskell_core_document_free(doc);
        publish(uri, NULL);
    } else {
        return false;
    }
    return true;
}

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    if (sv_eq_cstr(method, "initialize")) {
        initialize(server, params);
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
               sv_eq_cstr(method, "$/setTrace") || sync_document(server, method, params) || !id) {
        return;
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        static const struct { const char *name; JsonValue (*handler)(Query); } queries[] = {
            {"textDocument/completion", completion}, {"textDocument/hover", hover},
            {"textDocument/documentSymbol", symbols}, {"textDocument/foldingRange", folds},
            {"textDocument/definition", definitions}, {"textDocument/signatureHelp", signature_help},
            {"textDocument/prepareRename", prepare_rename},
        };
        for (size_t i = 0; i < sizeof(queries) / sizeof(queries[0]); i++) {
            if (!sv_eq_cstr(method, queries[i].name)) continue;
            rpc_json_reply(id, queries[i].handler(read_query(server, params)));
            return;
        }
        if (sv_eq_cstr(method, "textDocument/references")) {
            const JsonValue *options = member(params, SV_LIT("context"));
            const JsonValue *include = member(options, SV_LIT("includeDeclaration"));
            bool declaration = !options || (include && include->type == JSON_BOOL && include->boolean);
            rpc_json_reply(id, references(read_query(server, params), declaration, false));
        } else if (sv_eq_cstr(method, "textDocument/documentHighlight")) {
            rpc_json_reply(id, references(read_query(server, params), true, true));
        } else if (sv_eq_cstr(method, "textDocument/rename")) {
            Str error = {0};
            JsonValue result = rename_symbol(read_query(server, params), string_value(member(params, SV_LIT("newName"))), &error);
            if (error.len) {
                rpc_json_reply_error(id, -32803, str_view(&error));
                json_free(&result);
            } else {
                rpc_json_reply(id, result);
            }
            str_free(&error);
        } else {
            Str error = str_from_cstr("Unsupported method: ");
            str_append(&error, method);
            rpc_json_reply_error(id, -32601, str_view(&error));
            str_free(&error);
        }
    }
}

static bool running(void *context) { return ((const Server *)context)->running; }

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, dispatch);
}

static void read_stream(FILE *stream, Str *text) {
    char buffer[4096];
    size_t got;
    while ((got = fread(buffer, 1, sizeof(buffer), stream))) str_append_n(text, buffer, got);
}

static bool read_file(const char *path, Str *text) {
    FILE *stream = fopen(path, "rb");
    if (!stream) return false;
    read_stream(stream, text);
    fclose(stream);
    return true;
}

static bool read_input(const char *path, Str *text) {
    if (strcmp(path, "-") != 0) return read_file(path, text);
    read_stream(stdin, text);
    return true;
}

static HaskellCoreDocument *analyze_input(const char *path, const Str *text) {
    return analyze(str_view(text), strcmp(path, "-") == 0 ? (StrView){0} : sv_from_cstr(path));
}

static int doc_command(int count, char **args) {
    const char *name = "", *dir = ".";
    ARRAY(const char *) files = {0};
    for (int i = 0; i < count; i++) {
        if (strcmp(args[i], "--dir") == 0 && i + 1 < count) {
            dir = args[++i];
        } else if (strcmp(args[i], "--file") == 0 && i + 1 < count) {
            i++;
            array_push(&files, args[i]);
        } else if (!name[0]) {
            name = args[i];
        } else {
            array_push(&files, args[i]);
        }
    }
    if (!name[0]) {
        fputs("usage: mep-haskell-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...\n", stderr);
        array_free(&files);
        return 2;
    }
    HaskellLspCore *core = haskell_core_new();
    StrView root = sv_from_cstr(dir);
    haskell_core_set_workspace(core, sv_from_cstr(getenv("MEP_HASKELL_PATH")), &root, 1);
    Str out = {0};
    for (size_t i = 0; i < files.len; i++) {
        Str text = {0};
        if (read_file(files.items[i], &text)) {
            HaskellCoreDocument *doc = analyze(str_view(&text), sv_from_cstr(files.items[i]));
            str_free(&out);
            out = haskell_core_doc_for(core, doc, sv_from_cstr(name));
            haskell_core_document_free(doc);
        }
        str_free(&text);
        if (out.len) break;
    }
    if (!out.len) {
        str_free(&out);
        out = haskell_core_doc_for(core, NULL, sv_from_cstr(name));
    }
    int status = out.len ? 0 : 1;
    if (out.len) puts(str_cstr(&out));
    else fprintf(stderr, "mep-haskell-lsp: no documentation for %s\n", name);
    str_free(&out);
    array_free(&files);
    haskell_core_free(core);
    return status;
}

static int outline_command(int count, char **args) {
    if (!count) {
        fputs("usage: mep-haskell-lsp --outline FILE\n", stderr);
        return 2;
    }
    Str text = {0};
    if (!read_input(args[0], &text)) {
        fprintf(stderr, "mep-haskell-lsp: cannot read %s\n", args[0]);
        str_free(&text);
        return 2;
    }
    HaskellCoreDocument *doc = analyze_input(args[0], &text);
    HaskellOutline result = haskell_core_outline(doc);
    for (size_t i = 0; i < result.len; i++) {
        const HaskellOutlineEntry *row = &result.items[i];
        printf("%d\t%s\t%s\t%d\t%s\t%s\n", row->depth, row->kind, str_cstr(&row->decl->name), row->decl->line + 1,
               str_cstr(&row->decl->signature), str_cstr(&row->summary));
    }
    haskell_outline_free(&result);
    haskell_core_document_free(doc);
    str_free(&text);
    return 0;
}

static int lint_command(int count, char **args) {
    bool failed = false, unreadable = false;
    int files = count ? count : 1;
    for (int i = 0; i < files; i++) {
        const char *path = count ? args[i] : "-";
        Str text = {0};
        if (!read_input(path, &text)) {
            fprintf(stderr, "mep-haskell-lsp: cannot read %s\n", path);
            str_free(&text);
            unreadable = true;
            continue;
        }
        HaskellCoreDocument *doc = analyze_input(path, &text);
        HaskellSyntaxDiags all = haskell_core_diagnostics(doc);
        for (size_t j = 0; j < all.len; j++) {
            const HaskellSyntaxDiag *d = &all.items[j];
            Str output = haskell_core_format_diagnostic(sv_from_cstr(path), d->line, d->col, 1,
                                                       sv_from_cstr(d->code), str_view(&d->message));
            puts(str_cstr(&output));
            str_free(&output);
            failed = true;
        }
        haskell_syntax_diagnostics_free(&all);
        haskell_core_document_free(doc);
        str_free(&text);
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *first = argv[1];
        if (strcmp(first, "--lint") == 0) return lint_command(argc - 2, argv + 2);
        if (strcmp(first, "--doc") == 0) return doc_command(argc - 2, argv + 2);
        if (strcmp(first, "--outline") == 0) return outline_command(argc - 2, argv + 2);
        if (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0) {
            fputs("usage: mep-haskell-lsp                  run the language server on stdio\n"
                  "       mep-haskell-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                  "       mep-haskell-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...  NAME's doc comment as Markdown\n"
                  "       mep-haskell-lsp --outline FILE   the file's declarations (depth kind name line signature summary)\n", stdout);
            return 0;
        }
        if (strcmp(first, "--stdio") != 0) {
            fprintf(stderr, "mep-haskell-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    Server server = {.core = haskell_core_new(), .running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(HaskellCoreDocument *));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.docs); i++) {
        HaskellCoreDocument **doc = strmap_value_at(&server.docs, i);
        haskell_core_document_free(*doc);
    }
    strmap_free(&server.docs);
    haskell_core_free(server.core);
    return server.exit_code;
}
