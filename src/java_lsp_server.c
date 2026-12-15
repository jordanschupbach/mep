// `mep-java-lsp`: the wire half of mep's own Java language server, and a
// command-line linter. Speaks LSP over stdio; every answer comes from
// java_lsp.h's pure analysis functions.
//
//   mep-java-lsp                    the language server on stdio
//   mep-java-lsp --lint FILE...     diagnostics as path:line:col: severity: message [code];
//                                     exit 1 on any error or warning ('-' reads stdin)
//   mep-java-lsp --doc NAME [--sourcepath PATHS]... [--file FILE]...
//                                   NAME's Javadoc as Markdown (java_lsp_javadoc.h): from the
//                                     files, their package roots, the source path and
//                                     $MEP_JAVA_SOURCEPATH; exit 1 when nothing matches
//
// Hover reads the Javadoc of declarations in the document, then in the
// document's package root, its directory and $MEP_JAVA_SOURCEPATH.
//
// Single-threaded and synchronous; Content-Length framing via
// rpc_framing.h, full text sync, `positionEncoding: "utf-8"`.
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "java_lsp.h"
#include "java_lsp_javadoc.h"
#include "lsp_documents.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct Server {
    StrMap docs;
    bool running, shutting_down;
    int exit_code;
} Server;

typedef struct Query {
    const JavaCoreDocument *doc;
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

static JsonValue core_range(JavaCoreRange range) {
    return range_json(range.line, range.col, range.end_line, range.end_col);
}

static Str uri_to_path(StrView uri) {
    if (!sv_starts_with(uri, SV_LIT("file://"))) return (Str){0};
    Str out = lsp_uri_to_path(uri);
#ifdef _WIN32
    if (out.len > 2 && out.ptr[0] == '/' && out.ptr[2] == ':') {
        memmove(out.ptr, out.ptr + 1, out.len);
        out.len--;
    }
#endif
    return out;
}

static StrView *views(const StrList *strings) {
    StrView *out = xmalloc(xmul(strings->len, sizeof(*out)));
    for (size_t i = 0; i < strings->len; i++) out[i] = str_view(&strings->items[i]);
    return out;
}

static JavaCoreDocument *analyze(StrView text) {
    StrList lines = lsp_document_lines(text);
    StrView *line_views = views(&lines);
    JavaCoreDocument *doc = java_lsp_analyze(line_views, lines.len);
    free(line_views);
    strlist_free(&lines);
    return doc;
}

static void set_document(Server *server, StrView uri, StrView text) {
    JavaCoreDocument *doc = analyze(text);
    JavaCoreDocument **slot = strmap_put(&server->docs, uri, NULL);
    java_lsp_document_free(*slot);
    *slot = doc;
}

static JavaCoreDocument *get_document(Server *server, StrView uri) {
    JavaCoreDocument **slot = strmap_get(&server->docs, uri);
    if (!slot) {
        set_document(server, uri, (StrView){0});
        slot = strmap_get(&server->docs, uri);
    }
    return *slot;
}

static Query read_query(Server *server, const JsonValue *params) {
    StrView uri = uri_of(params);
    const JsonValue *pos = member(params, SV_LIT("position"));
    return (Query){get_document(server, uri), uri,
                   int_value(member(pos, SV_LIT("line"))), int_value(member(pos, SV_LIT("character")))};
}

static JsonValue capabilities(void) {
    JsonValue out = {0};
    JsonValue *caps = json_object_set(&out, SV_LIT("capabilities"));
    STRING(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    BOOL(sync, "openClose", true);
    NUMBER(sync, "change", 1);
    BOOL(sync, "save", false);
    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    BOOL(completion, "resolveProvider", false);
    json_set_string(json_array_push(json_object_set(completion, SV_LIT("triggerCharacters"))), SV_LIT("."));
    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    JsonValue *triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));
    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); i++) {
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    }
    BOOL(json_object_set(caps, SV_LIT("renameProvider")), "prepareProvider", true);
    BOOL(caps, "documentFormattingProvider", true);
    BOOL(caps, "documentRangeFormattingProvider", true);
    JsonValue *info = json_object_set(&out, SV_LIT("serverInfo"));
    STRING(info, "name", SV_LIT("mep-java-lsp"));
    STRING(info, "version", SV_LIT("1"));
    return out;
}

static void publish(StrView uri) {
    JsonValue params = {0};
    STRING(&params, "uri", uri);
    json_set_array(json_object_set(&params, SV_LIT("diagnostics")));
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

static JsonValue completion(Query q) {
    JavaCoreCompletions completions = java_lsp_complete(q.doc, q.line, q.col);
    JsonValue out = {0};
    BOOL(&out, "isIncomplete", false);
    JsonValue *items = json_object_set(&out, SV_LIT("items"));
    json_set_array(items);
    for (size_t i = 0; i < completions.words.len; i++) {
        JsonValue *item = json_array_push(items);
        StrView word = str_view(&completions.words.items[i]);
        STRING(item, "label", word);
        NUMBER(item, "kind", 1);
        STRING(item, "insertText", word);
        NUMBER(item, "insertTextFormat", 1);
        Str sort = str_printf("%04zu", i);
        STRING(item, "sortText", str_view(&sort));
        str_free(&sort);
        JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
        *json_object_set(edit, SV_LIT("range")) = range_json(q.line, completions.start, q.line, completions.end);
        STRING(edit, "newText", word);
    }
    strlist_free(&completions.words);
    return out;
}

static void append_paths(StrList *paths, StrView list) {
    StrList entries = java_javadoc_split_path(list);
    for (size_t i = 0; i < entries.len; i++) strlist_push(paths, str_view(&entries.items[i]));
    strlist_free(&entries);
}

static StrList source_roots(StrView file, StrView text) {
    StrList roots = java_javadoc_split_path(sv_from_cstr(getenv("MEP_JAVA_SOURCEPATH")));
    if (file.len) {
        Str root = java_javadoc_package_root(file, text);
        if (root.len) strlist_push(&roots, str_view(&root));
        str_free(&root);
        size_t slash = sv_rfind_char(file, '/');
        strlist_push(&roots, slash == SV_NPOS ? SV_LIT(".") : sv_sub(file, 0, slash));
    }
    return roots;
}

static Str add_suffix(StrView base, const char *separator, StrView tail) {
    Str out = str_from(base);
    str_append_cstr(&out, separator);
    str_append(&out, tail);
    return out;
}

static void add_candidate(StrList *out, StrView package, StrView filename) {
    Str candidate = str_from(package);
    for (size_t i = 0; i < candidate.len; i++) if (candidate.ptr[i] == '.') candidate.ptr[i] = '/';
    str_push(&candidate, '/');
    str_append(&candidate, filename);
    bool found = false;
    for (size_t i = 0; i < out->len; i++) {
        if (sv_eq(str_view(&out->items[i]), str_view(&candidate))) {
            found = true;
            break;
        }
    }
    if (!found) strlist_push(out, str_view(&candidate));
    str_free(&candidate);
}

static StrList type_candidates(StrView text, StrView name) {
    StrList out = {0};
    Str filename = str_from(name);
    str_append_cstr(&filename, ".java");
    strlist_push(&out, str_view(&filename));
    StrView line;
    StrView remaining = text;
    while (sv_split_next(&remaining, '\n', &line)) {
        size_t start = 0;
        while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) start++;
        if (!sv_starts_with(sv_tail(line, start), SV_LIT("import "))) continue;
        size_t end = sv_find_char(line, ';', start);
        if (end == SV_NPOS) continue;
        Str imported = {0};
        for (size_t i = start + 7; i < end; i++) {
            char c = line.ptr[i];
            if (c != ' ' && c != '\t') str_push(&imported, c);
        }
        StrView value = str_view(&imported);
        size_t dot = sv_rfind_char(value, '.');
        if (dot != SV_NPOS && !sv_starts_with(value, SV_LIT("static"))) {
            StrView last = sv_tail(value, dot + 1);
            if (sv_eq_cstr(last, "*") || sv_eq(last, name)) add_candidate(&out, sv_sub(value, 0, dot), str_view(&filename));
        }
        str_free(&imported);
    }
    Str package = java_javadoc_package(text);
    if (package.len) add_candidate(&out, str_view(&package), str_view(&filename));
    str_free(&package);
    str_free(&filename);
    return out;
}

static JavaDocDecls find_member(StrView initial_type, StrView member_name, JavaDocSearchPath where, size_t max) {
    Str type = str_from(initial_type);
    for (int level = 0; level < 8 && type.len; level++) {
        Str qualified = add_suffix(str_view(&type), ".", member_name);
        JavaDocDecls decls = java_javadoc_find(str_view(&qualified), where, max);
        str_free(&qualified);
        if (decls.len) {
            str_free(&type);
            return decls;
        }
        java_javadoc_decls_free(&decls);
        JavaDocDecls classes = java_javadoc_find(str_view(&type), where, 4);
        str_free(&type);
        for (size_t i = 0; i < classes.len; i++) {
            const JavaDocDecl *d = &classes.items[i];
            if (strcmp(d->kind, "class") != 0) continue;
            type = java_lsp_superclass(str_view(&d->signature));
            if (type.len && d->package.len && sv_find_char(str_view(&type), '.', 0) == SV_NPOS) {
                Str candidate = add_suffix(str_view(&d->package), ".", str_view(&type));
                JavaDocDecls named = java_javadoc_find(str_view(&candidate), where, 1);
                if (named.len) {
                    str_free(&type);
                    type = candidate;
                } else {
                    str_free(&candidate);
                }
                java_javadoc_decls_free(&named);
            }
            break;
        }
        java_javadoc_decls_free(&classes);
    }
    str_free(&type);
    return (JavaDocDecls){0};
}

static Str method_type(StrView type, StrView method, void *context) {
    const JavaDocSearchPath *where = context;
    JavaDocDecls decls = find_member(type, method, *where, 8);
    Str result = {0};
    for (size_t i = 0; i < decls.len; i++) {
        const JavaDocDecl *d = &decls.items[i];
        if (strcmp(d->kind, "method") != 0) continue;
        str_free(&result);
        result = java_lsp_return_type(str_view(&d->signature), str_view(&d->name));
        if (result.len) break;
    }
    java_javadoc_decls_free(&decls);
    return result;
}

static Str render_all(const JavaDocDecls *decls, bool with_location) {
    Str out = {0};
    for (size_t i = 0; i < decls->len; i++) {
        const JavaDocDecl *d = &decls->items[i];
        if (i) str_append_cstr(&out, "\n\n---\n\n");
        Str page = java_javadoc_render_decl(str_view(&d->signature), sv_from_cstr(d->kind), str_view(&d->package),
                                           str_view(&d->owner), str_view(&d->doc),
                                           with_location ? str_view(&d->file) : (StrView){0}, d->line);
        str_append(&out, str_view(&page));
        str_free(&page);
    }
    return out;
}

static JavaDocDecls find_type_file(StrView text, StrView name, const StrList *roots) {
    StrList candidates = type_candidates(text, name);
    JavaDocDecls out = {0};
    for (size_t i = 0; i < candidates.len && !out.len; i++) {
        for (size_t j = 0; j < roots->len && !out.len; j++) {
            Str path = add_suffix(str_view(&roots->items[j]), "/", str_view(&candidates.items[i]));
            StrView file = str_view(&path);
            FILE *probe = fopen(str_cstr(&path), "rb");
            if (probe) {
                fclose(probe);
                java_javadoc_decls_free(&out);
                out = java_javadoc_find(name, (JavaDocSearchPath){.files = &file, .file_count = 1}, 1);
            }
            str_free(&path);
        }
    }
    strlist_free(&candidates);
    return out;
}

static JavaCoreHover workspace_hover(Query q) {
    JavaCoreHover out = {0};
    Str path = uri_to_path(q.uri);
    StrView text = java_lsp_text(q.doc);
    StrList roots = source_roots(str_view(&path), text);
    StrView *root_views = views(&roots);
    JavaDocSearchPath where = {.sourcepath = root_views, .sourcepath_count = roots.len};
    JavaCoreQuery query = java_lsp_query(q.doc, q.line, q.col, method_type, &where);
    StrView name = str_view(&query.name);
    JavaDocDecls decls = {0};
    size_t dot = sv_rfind_char(name, '.');
    if (dot != SV_NPOS) {
        decls = find_member(sv_sub(name, 0, dot), sv_tail(name, dot + 1), where, 4);
    } else if (name.len && isupper((unsigned char)name.ptr[0])) {
        decls = find_type_file(text, name, &roots);
    }
    if (decls.len) {
        out.text = render_all(&decls, false);
        out.range = query.range;
    }
    java_javadoc_decls_free(&decls);
    str_free(&query.name);
    free(root_views);
    strlist_free(&roots);
    str_free(&path);
    return out;
}

static JsonValue hover(Query q) {
    JavaCoreHover info = java_lsp_hover(q.doc, q.line, q.col);
    if (!info.text.len) {
        str_free(&info.text);
        info = workspace_hover(q);
    }
    JsonValue out = {0};
    if (info.text.len) {
        JsonValue *contents = json_object_set(&out, SV_LIT("contents"));
        STRING(contents, "kind", SV_LIT("markdown"));
        STRING(contents, "value", str_view(&info.text));
        *json_object_set(&out, SV_LIT("range")) = core_range(info.range);
    }
    str_free(&info.text);
    return out;
}

static JsonValue formatting(Query q, Str *error) {
    JavaCoreEdit edit = java_lsp_format_document(q.doc, 100, error);
    JsonValue out = {0};
    json_set_array(&out);
    if (edit.changed) {
        JsonValue *item = json_array_push(&out);
        *json_object_set(item, SV_LIT("range")) = core_range(edit.range);
        STRING(item, "newText", str_view(&edit.text));
    }
    str_free(&edit.text);
    return out;
}

static bool sync_document(Server *server, StrView method, const JsonValue *params) {
    StrView uri = uri_of(params);
    if (sv_eq_cstr(method, "textDocument/didOpen")) {
        StrView text = string_value(member(member(params, SV_LIT("textDocument")), SV_LIT("text")));
        set_document(server, uri, text);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            set_document(server, uri, string_value(member(&changes->items[changes->len - 1], SV_LIT("text"))));
        }
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        JavaCoreDocument *doc = NULL;
        if (strmap_remove(&server->docs, uri, &doc)) java_lsp_document_free(doc);
    } else {
        return false;
    }
    publish(uri);
    return true;
}

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
               sv_eq_cstr(method, "$/setTrace") || sv_eq_cstr(method, "textDocument/didSave") ||
               sync_document(server, method, params) || !id) {
        return;
    } else if (sv_eq_cstr(method, "textDocument/completion")) {
        rpc_json_reply(id, completion(read_query(server, params)));
    } else if (sv_eq_cstr(method, "textDocument/hover")) {
        rpc_json_reply(id, hover(read_query(server, params)));
    } else if (sv_eq_cstr(method, "textDocument/documentSymbol") || sv_eq_cstr(method, "textDocument/foldingRange") ||
               sv_eq_cstr(method, "textDocument/references") || sv_eq_cstr(method, "textDocument/documentHighlight")) {
        JsonValue result = {0};
        json_set_array(&result);
        rpc_json_reply(id, result);
    } else if (sv_eq_cstr(method, "textDocument/definition") || sv_eq_cstr(method, "textDocument/signatureHelp") ||
               sv_eq_cstr(method, "textDocument/prepareRename")) {
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "textDocument/rename")) {
        rpc_json_reply_error(id, -32803, SV_LIT("rename is not supported yet"));
    } else if (sv_eq_cstr(method, "textDocument/formatting") || sv_eq_cstr(method, "textDocument/rangeFormatting")) {
        Str error = {0};
        JsonValue result = formatting(read_query(server, params), &error);
        if (error.len) {
            rpc_json_reply_error(id, -32803, str_view(&error));
            json_free(&result);
        } else {
            rpc_json_reply(id, result);
        }
        str_free(&error);
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        Str error = str_from_cstr("Unsupported method: ");
        str_append(&error, method);
        rpc_json_reply_error(id, -32601, str_view(&error));
        str_free(&error);
    }
}

static bool running(void *context) { return ((const Server *)context)->running; }
static void receive(void *context, StrView body) { rpc_json_receive(body, context, dispatch); }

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

static int lint(int count, char **args) {
    bool unreadable = false;
    int paths = count ? count : 1;
    for (int i = 0; i < paths; i++) {
        const char *path = count ? args[i] : "-";
        Str text = {0};
        if (strcmp(path, "-") == 0) {
            read_stream(stdin, &text);
        } else if (!read_file(path, &text)) {
            fprintf(stderr, "mep-java-lsp: cannot read %s\n", path);
            unreadable = true;
        }
        str_free(&text);
    }
    return unreadable ? 2 : 0;
}

static int doc_command(int count, char **args) {
    StrList files = {0}, roots = {0};
    StrView name = {0};
    int status = 2;
    for (int i = 0; i < count; i++) {
        const char *a = args[i];
        if ((!strcmp(a, "--sourcepath") || !strcmp(a, "-sourcepath") || !strcmp(a, "--source-path") ||
             !strcmp(a, "-I")) && i + 1 < count) {
            append_paths(&roots, sv_from_cstr(args[++i]));
        } else if (!strcmp(a, "--file") && i + 1 < count) {
            strlist_push_cstr(&files, args[++i]);
        } else if (!name.len) {
            name = sv_from_cstr(a);
        } else {
            fprintf(stderr, "mep-java-lsp --doc: unexpected argument %s\n", a);
            goto done;
        }
    }
    if (!name.len) {
        fputs("usage: mep-java-lsp --doc NAME [--sourcepath PATHS]... [--file FILE]...\n", stderr);
        goto done;
    }
    append_paths(&roots, sv_from_cstr(getenv("MEP_JAVA_SOURCEPATH")));
    for (size_t i = 0; i < files.len; i++) {
        const Str *file = &files.items[i];
        Str text = {0};
        if (read_file(str_cstr(file), &text)) {
            Str root = java_javadoc_package_root(str_view(file), str_view(&text));
            if (root.len) strlist_push(&roots, str_view(&root));
            str_free(&root);
        }
        str_free(&text);
    }
    StrView *file_views = views(&files);
    StrView *root_views = views(&roots);
    JavaDocSearchPath where = {file_views, files.len, root_views, roots.len};
    JavaDocDecls decls = java_javadoc_find(name, where, 12);
    status = decls.len ? 0 : 1;
    if (decls.len) {
        Str rendered = render_all(&decls, true);
        puts(str_cstr(&rendered));
        str_free(&rendered);
    }
    java_javadoc_decls_free(&decls);
    free(root_views);
    free(file_views);

done:
    strlist_free(&roots);
    strlist_free(&files);
    return status;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *first = argv[1];
        if (!strcmp(first, "--lint")) return lint(argc - 2, argv + 2);
        if (!strcmp(first, "--doc")) return doc_command(argc - 2, argv + 2);
        if (!strcmp(first, "--help") || !strcmp(first, "-h")) {
            fputs("usage: mep-java-lsp                  run the language server on stdio\n"
                  "       mep-java-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                  "       mep-java-lsp --doc NAME [--sourcepath PATHS]... [--file FILE]...\n"
                  "                                     NAME's Javadoc (Foo, Foo.bar, pkg.Foo#bar(int), bar)\n", stdout);
            return 0;
        }
        if (strcmp(first, "--stdio")) {
            fprintf(stderr, "mep-java-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(JavaCoreDocument *));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.docs); i++) {
        JavaCoreDocument **doc = strmap_value_at(&server.docs, i);
        java_lsp_document_free(*doc);
    }
    strmap_free(&server.docs);
    return server.exit_code;
}
