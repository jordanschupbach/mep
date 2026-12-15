// The Go language server and command-line linter.
#include <ctype.h>
#include <limits.h>
#include <stdio.h>

#include "base/mem.h"
#include "go_lsp.h"
#include "go_lsp_pkgdoc_wire.h"
#include "lsp_documents.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct OpenDoc {
    StrList lines;
    GoLspAnalysis analysis;
} OpenDoc;

typedef struct Server {
    StrMap docs;
    bool running, shutting_down;
    int exit_code;
} Server;

typedef struct Query {
    const OpenDoc *doc;
    StrView uri;
    int line, col;
} Query;

static void free_document(OpenDoc *doc) {
    strlist_free(&doc->lines);
    go_lsp_analysis_free(&doc->analysis);
}

static void analyze_text(OpenDoc *doc, StrView uri, StrView text) {
    doc->lines = lsp_document_lines(text);
    StrView *lines = xmalloc(xmul(doc->lines.len, sizeof(*lines)));
    for (size_t i = 0; i < doc->lines.len; i++) lines[i] = str_view(&doc->lines.items[i]);
    go_lsp_analysis_init(&doc->analysis, lines, doc->lines.len, uri);
    free(lines);
}

static OpenDoc *get_document(Server *server, StrView uri) {
    OpenDoc *doc = strmap_get(&server->docs, uri);
    if (doc) return doc;
    doc = strmap_put(&server->docs, uri, NULL);
    analyze_text(doc, uri, (StrView){0});
    return doc;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    const double number = value->number;
    return number > (double)INT_MIN - 1 && number < (double)INT_MAX + 1 ? (int)number : INT_MIN;
}

static const JsonValue *member(const JsonValue *obj, StrView key) {
    return obj ? json_object_get(obj, key) : NULL;
}

static StrView uri_of(const JsonValue *params) {
    return string_value(member(member(params, SV_LIT("textDocument")), SV_LIT("uri")));
}

#define STRING(obj, key, value) json_set_string(json_object_set((obj), SV_LIT(key)), (value))
#define NUMBER(obj, key, value) json_set_number(json_object_set((obj), SV_LIT(key)), (value))
#define BOOLEAN(obj, key, value) json_set_bool(json_object_set((obj), SV_LIT(key)), (value))

static JsonValue position(int line, int col) {
    JsonValue out = {0};
    NUMBER(&out, "line", line);
    NUMBER(&out, "character", col);
    return out;
}

static JsonValue range_json(GoLspSourceRange range) {
    JsonValue out = {0};
    *json_object_set(&out, SV_LIT("start")) = position(range.line, range.col);
    *json_object_set(&out, SV_LIT("end")) = position(range.end_line, range.end_col);
    return out;
}

static void add_edit(JsonValue *out, GoLspSourceRange range, StrView text) {
    JsonValue *entry = json_array_push(out);
    *json_object_set(entry, SV_LIT("range")) = range_json(range);
    STRING(entry, "newText", text);
}

static void markdown(JsonValue *out, StrView text) {
    STRING(out, "kind", SV_LIT("markdown"));
    STRING(out, "value", text);
}

static JsonValue capabilities(void) {
    JsonValue out = {0};
    JsonValue *caps = json_object_set(&out, SV_LIT("capabilities"));
    STRING(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    BOOLEAN(sync, "openClose", true);
    NUMBER(sync, "change", 1);
    BOOLEAN(sync, "save", false);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    BOOLEAN(completion, "resolveProvider", false);
    json_set_string(json_array_push(json_object_set(completion, SV_LIT("triggerCharacters"))), SV_LIT("."));

    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    JsonValue *triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(*providers); i++) {
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    }
    BOOLEAN(json_object_set(caps, SV_LIT("renameProvider")), "prepareProvider", true);
    BOOLEAN(caps, "documentFormattingProvider", true);
    BOOLEAN(caps, "documentRangeFormattingProvider", true);
    JsonValue *info = json_object_set(&out, SV_LIT("serverInfo"));
    STRING(info, "name", SV_LIT("mep-go-lsp"));
    STRING(info, "version", SV_LIT("1"));
    return out;
}

static void publish(StrView uri, const GoLspDiagArray *diagnostics) {
    JsonValue params = {0};
    STRING(&params, "uri", uri);
    JsonValue *out = json_object_set(&params, SV_LIT("diagnostics"));
    json_set_array(out);
    for (size_t i = 0; diagnostics && i < diagnostics->len; i++) {
        const GoLspDiag *diag = &diagnostics->items[i];
        JsonValue *entry = json_array_push(out);
        *json_object_set(entry, SV_LIT("range")) = range_json(diag->range);
        NUMBER(entry, "severity", diag->severity);
        STRING(entry, "code", str_view(&diag->code));
        STRING(entry, "source", SV_LIT("go"));
        STRING(entry, "message", str_view(&diag->message));
        if (diag->unnecessary || diag->deprecated) {
            JsonValue *tags = json_object_set(entry, SV_LIT("tags"));
            if (diag->unnecessary) json_set_number(json_array_push(tags), 1);
            if (diag->deprecated) json_set_number(json_array_push(tags), 2);
        }
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

static JsonValue completion(Query q) {
    GoLspCompletionArray items = {0};
    go_lsp_complete(&q.doc->analysis, q.line, q.col, &items);
    JsonValue array = {0};
    json_set_array(&array);
    for (size_t i = 0; i < items.len; i++) {
        const GoLspCompletion *item = &items.items[i];
        JsonValue *entry = json_array_push(&array);
        StrView label = str_view(&item->label);
        STRING(entry, "label", label);
        NUMBER(entry, "kind", item->kind);
        STRING(entry, "insertText", label);
        NUMBER(entry, "insertTextFormat", 1);
        if (item->detail.len) STRING(entry, "detail", str_view(&item->detail));
        if (item->documentation.len) markdown(json_object_set(entry, SV_LIT("documentation")), str_view(&item->documentation));
        char sort[32];
        snprintf(sort, sizeof(sort), "%04zu", i);
        STRING(entry, "sortText", sv_from_cstr(sort));
        JsonValue *edit = json_object_set(entry, SV_LIT("textEdit"));
        *json_object_set(edit, SV_LIT("range")) = range_json((GoLspSourceRange){q.line, item->replace_start, q.line, item->replace_end});
        STRING(edit, "newText", label);
    }
    go_lsp_completions_free(&items);
    JsonValue out = {0};
    BOOLEAN(&out, "isIncomplete", false);
    *json_object_set(&out, SV_LIT("items")) = array;
    return out;
}

static bool word_char(char ch) {
    return isalnum((unsigned char)ch) || ch == '_';
}

static unsigned char hex_value(unsigned char ch) {
    if (ch <= '9') return (unsigned char)(ch - '0');
    return (unsigned char)(tolower(ch) - 'a' + 10);
}

static Str path_of_uri(StrView uri) {
    Str path = STR_INIT;
    if (!sv_starts_with(uri, SV_LIT("file://"))) return path;
    for (size_t i = 7; i < uri.len; i++) {
        unsigned char first = i + 1 < uri.len ? (unsigned char)uri.ptr[i + 1] : 0;
        unsigned char second = i + 2 < uri.len ? (unsigned char)uri.ptr[i + 2] : 0;
        if (uri.ptr[i] == '%' && isxdigit(first) && isxdigit(second)) {
            str_push(&path, (char)(hex_value(first) * 16 + hex_value(second)));
            i += 2;
        } else {
            str_push(&path, uri.ptr[i]);
        }
    }
    return path;
}

static StrView directory_of(StrView path) {
    size_t slash = sv_rfind_char(path, '/');
    if (slash == SV_NPOS) return SV_LIT(".");
    return sv_sub(path, 0, slash ? slash : 1);
}

static StrView receiver_before(StrView line, int dot) {
    int i = dot, depth = 0;
    char quote = 0;
    while (i > 0) {
        char ch = line.ptr[i - 1];
        if (quote) {
            if (ch == quote && (quote == '`' || i < 2 || line.ptr[i - 2] != '\\')) quote = 0;
        } else if (depth) {
            if (ch == '"' || ch == '`' || ch == '\'') quote = ch;
            else if (ch == ')' || ch == ']' || ch == '}') depth++;
            else if (ch == '(' || ch == '[' || ch == '{') depth--;
        } else if (ch == ')' || ch == ']') {
            depth++;
        } else if (!word_char(ch) && ch != '.') {
            break;
        }
        i--;
    }
    if (depth) return (StrView){0};
    StrView receiver = sv_sub(line, (size_t)i, (size_t)(dot - i));
    while (receiver.len && receiver.ptr[0] == '.') receiver = sv_tail(receiver, 1);
    return receiver;
}

static void package_hover(Query q, GoLspHoverResult *out) {
    const GoLspSource *source = &q.doc->analysis.source;
    if (q.line < 0 || (size_t)q.line >= source->count) return;
    StrView line = go_lsp_source_line(source, (size_t)q.line);
    int start = q.col < 0 ? 0 : (size_t)q.col > line.len ? (int)line.len : q.col;
    int end = start;
    while (start > 0 && word_char(line.ptr[start - 1])) start--;
    while ((size_t)end < line.len && word_char(line.ptr[end])) end++;
    if (start == end || !start || line.ptr[start - 1] != '.') return;
    int qualifier = start;
    while (qualifier > 1 && line.ptr[qualifier - 1] == '.' && word_char(line.ptr[qualifier - 2])) {
        qualifier--;
        while (qualifier > 0 && word_char(line.ptr[qualifier - 1])) qualifier--;
    }
    Str path = path_of_uri(q.uri);
    if (path.len) {
        GoLspDocSource context = {str_view(&path), str_view(&source->text)};
        StrView dir = directory_of(context.path);
        if (qualifier != start) {
            go_lsp_package_doc(&out->text, sv_sub(line, (size_t)qualifier, (size_t)(end - qualifier)), dir, &context, 1);
        }
        if (!out->text.len) {
            const int dot = start - 1;
            StrView receiver = receiver_before(line, dot);
            if (receiver.len) {
                size_t prefix_len = source->lines[q.line].offset + (size_t)dot - receiver.len;
                go_lsp_package_member_doc(&out->text, receiver, sv_sub(line, (size_t)start, (size_t)(end - start)),
                                          dir, context, sv_sub(context.text, 0, prefix_len));
            }
        }
        if (out->text.len) {
            out->found = true;
            out->range = (GoLspSourceRange){q.line, start, q.line, end};
        }
    }
    str_free(&path);
}

static JsonValue hover(Query q) {
    GoLspHoverResult result = {0};
    go_lsp_hover(&q.doc->analysis, q.line, q.col, &result);
    if (!result.found) package_hover(q, &result);
    JsonValue out = {0};
    if (result.found) {
        markdown(json_object_set(&out, SV_LIT("contents")), str_view(&result.text));
        *json_object_set(&out, SV_LIT("range")) = range_json(result.range);
    }
    go_lsp_hover_free(&result);
    return out;
}

static JsonValue symbols(Query q) {
    GoLspOutline outline = {0};
    go_lsp_outline(&q.doc->analysis, &outline);
    JsonValue out = {0};
    json_set_array(&out);
    JsonValue *nodes = xcalloc(outline.len, sizeof(*nodes));
    for (size_t i = outline.len; i-- > 0;) {
        const GoLspOutlineEntry *symbol = &outline.items[i];
        JsonValue entry = {0};
        STRING(&entry, "name", str_view(&symbol->name));
        if (symbol->detail.len) STRING(&entry, "detail", str_view(&symbol->detail));
        NUMBER(&entry, "kind", symbol->kind);
        *json_object_set(&entry, SV_LIT("range")) = range_json(symbol->range);
        *json_object_set(&entry, SV_LIT("selectionRange")) = range_json(symbol->selection);
        if (nodes[i].type != JSON_NULL) {
            *json_object_set(&entry, SV_LIT("children")) = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < outline.len) {
            *json_array_push(&nodes[symbol->parent]) = entry;
        } else {
            nodes[i] = entry;
        }
    }
    for (size_t i = 0; i < outline.len; i++) {
        if (outline.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&out) = nodes[i];
        } else {
            json_free(&nodes[i]);
        }
    }
    free(nodes);
    go_lsp_outline_free(&outline);
    return out;
}

static JsonValue folds(Query q) {
    GoLspFoldRanges ranges = {0};
    go_lsp_folds(&q.doc->analysis, &ranges);
    JsonValue out = {0};
    json_set_array(&out);
    for (size_t i = 0; i < ranges.len; i++) {
        const GoLspFoldRange *fold = &ranges.items[i];
        JsonValue *entry = json_array_push(&out);
        NUMBER(entry, "startLine", fold->start_line);
        NUMBER(entry, "endLine", fold->end_line);
        if (*fold->kind) STRING(entry, "kind", sv_from_cstr(fold->kind));
    }
    go_lsp_fold_ranges_free(&ranges);
    return out;
}

static JsonValue definition(Query q) {
    JsonValue out = {0};
    GoLspSourceRange range;
    if (go_lsp_definition(&q.doc->analysis, q.line, q.col, &range)) {
        JsonValue *entry = json_array_push(&out);
        STRING(entry, "uri", q.uri);
        *json_object_set(entry, SV_LIT("range")) = range_json(range);
    }
    return out;
}

static JsonValue references(Query q, bool include_declaration, bool highlights) {
    GoLspReferenceRanges refs = {0};
    go_lsp_references(&q.doc->analysis, q.line, q.col, &refs);
    JsonValue out = {0};
    json_set_array(&out);
    for (size_t i = 0; i < refs.len; i++) {
        const GoLspReferenceRange *ref = &refs.items[i];
        if (ref->definition && !include_declaration) continue;
        JsonValue *entry = json_array_push(&out);
        if (!highlights) STRING(entry, "uri", q.uri);
        *json_object_set(entry, SV_LIT("range")) = range_json(ref->range);
        if (highlights) NUMBER(entry, "kind", ref->definition ? 3 : 2);
    }
    go_lsp_reference_ranges_free(&refs);
    return out;
}

static JsonValue prepare_rename(Query q) {
    JsonValue out = {0};
    const GoLspRef *ref = go_lsp_prepare_rename(&q.doc->analysis, q.line, q.col);
    if (ref) {
        *json_object_set(&out, SV_LIT("range")) = range_json(go_lsp_source_range(&q.doc->analysis.source, ref->pos, ref->pos + ref->len));
        STRING(&out, "placeholder", str_view(&ref->ident->Name.value_));
    }
    return out;
}

static JsonValue rename_symbol(Query q, StrView name, Str *error) {
    GoLspRenameRanges ranges = {0};
    JsonValue out = {0};
    if (go_lsp_rename(&q.doc->analysis, q.line, q.col, name, &ranges, error)) {
        JsonValue *changes = json_object_set(&out, SV_LIT("changes"));
        JsonValue *edits = json_object_set(changes, q.uri);
        json_set_array(edits);
        for (size_t i = 0; i < ranges.len; i++) add_edit(edits, ranges.items[i], name);
    }
    go_lsp_rename_ranges_free(&ranges);
    return out;
}

static JsonValue formatting(Query q, Str *error) {
    const GoLspSource *source = &q.doc->analysis.source;
    StrView *lines = xmalloc(xmul(source->count, sizeof(*lines)));
    for (size_t i = 0; i < source->count; i++) lines[i] = go_lsp_source_line(source, i);
    JsonValue out = {0};
    json_set_array(&out);
    GoLspFormatRange range;
    Str replacement = STR_INIT;
    if (go_lsp_format_lines(lines, source->count, &range, &replacement, error)) {
        add_edit(&out, (GoLspSourceRange){range.line, range.col, range.end_line, range.end_col}, str_view(&replacement));
    }
    str_free(&replacement);
    free(lines);
    return out;
}

static JsonValue signature_help(Query q) {
    GoLspSignature signature = {0};
    go_lsp_signature(&q.doc->analysis, q.line, q.col, &signature);
    JsonValue out = {0};
    if (signature.found) {
        JsonValue *entry = json_array_push(json_object_set(&out, SV_LIT("signatures")));
        STRING(entry, "label", str_view(&signature.label));
        if (signature.documentation.len) markdown(json_object_set(entry, SV_LIT("documentation")), str_view(&signature.documentation));
        JsonValue *params = json_object_set(entry, SV_LIT("parameters"));
        json_set_array(params);
        for (size_t i = 0; i < signature.params.len; i++) {
            STRING(json_array_push(params), "label", str_view(&signature.params.items[i]));
        }
        NUMBER(&out, "activeSignature", 0);
        NUMBER(&out, "activeParameter", signature.active_param);
    }
    go_lsp_signature_free(&signature);
    return out;
}

static bool sync_document(Server *server, StrView method, const JsonValue *params) {
    StrView uri = uri_of(params), text;
    if (sv_eq_cstr(method, "textDocument/didClose")) {
        OpenDoc doc;
        if (strmap_remove(&server->docs, uri, &doc)) free_document(&doc);
        publish(uri, NULL);
        return true;
    }
    if (sv_eq_cstr(method, "textDocument/didOpen")) {
        text = string_value(member(member(params, SV_LIT("textDocument")), SV_LIT("text")));
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, SV_LIT("contentChanges"));
        if (!changes || changes->type != JSON_ARRAY || !changes->len) {
            publish(uri, &get_document(server, uri)->analysis.diagnostics);
            return true;
        }
        text = string_value(member(&changes->items[changes->len - 1], SV_LIT("text")));
    } else {
        return false;
    }
    OpenDoc *doc = strmap_put(&server->docs, uri, NULL);
    free_document(doc);
    analyze_text(doc, uri, text);
    publish(uri, &doc->analysis.diagnostics);
    return true;
}

static Query read_query(Server *server, const JsonValue *params) {
    StrView uri = uri_of(params);
    const JsonValue *pos = member(params, SV_LIT("position"));
    return (Query){get_document(server, uri), uri, int_value(member(pos, SV_LIT("line"))),
                   int_value(member(pos, SV_LIT("character")))};
}

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->running = false;
        server->exit_code = server->shutting_down ? 0 : 1;
    } else if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
               sv_eq_cstr(method, "$/setTrace") || sv_eq_cstr(method, "textDocument/didSave") ||
               sync_document(server, method, params) || !id) {
        return;
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        static const struct { const char *name; JsonValue (*run)(Query); } queries[] = {
            {"textDocument/completion", completion}, {"textDocument/hover", hover},
            {"textDocument/documentSymbol", symbols}, {"textDocument/foldingRange", folds},
            {"textDocument/definition", definition}, {"textDocument/signatureHelp", signature_help},
            {"textDocument/prepareRename", prepare_rename},
        };
        for (size_t i = 0; i < sizeof(queries) / sizeof(*queries); i++) {
            if (!sv_eq_cstr(method, queries[i].name)) continue;
            rpc_json_reply(id, queries[i].run(read_query(server, params)));
            return;
        }
        if (sv_eq_cstr(method, "textDocument/references")) {
            const JsonValue *options = member(params, SV_LIT("context"));
            const JsonValue *include = member(options, SV_LIT("includeDeclaration"));
            bool declaration = !options || (include && include->type == JSON_BOOL && include->boolean);
            rpc_json_reply(id, references(read_query(server, params), declaration, false));
        } else if (sv_eq_cstr(method, "textDocument/documentHighlight")) {
            rpc_json_reply(id, references(read_query(server, params), true, true));
        } else if (sv_eq_cstr(method, "textDocument/rename") || sv_eq_cstr(method, "textDocument/formatting") ||
                   sv_eq_cstr(method, "textDocument/rangeFormatting")) {
            Str error = STR_INIT;
            Query q = read_query(server, params);
            JsonValue result = sv_eq_cstr(method, "textDocument/rename") ?
                rename_symbol(q, string_value(member(params, SV_LIT("newName"))), &error) : formatting(q, &error);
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

static bool running(void *context) {
    return ((const Server *)context)->running;
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, dispatch);
}

static void read_stream(FILE *stream, Str *out) {
    char buffer[4096];
    size_t got;
    while ((got = fread(buffer, 1, sizeof(buffer), stream))) str_append_n(out, buffer, got);
}

// The original CLI treats an opened stream as available, even if a later read yields no bytes.
static bool read_text(const char *path, Str *out) {
    FILE *stream = fopen(path, "rb");
    if (!stream) return false;
    read_stream(stream, out);
    fclose(stream);
    return true;
}

static int lint(int count, char **paths) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < count || !i; i++) {
        const char *path = count ? paths[i] : "-";
        Str text = STR_INIT;
        if (sv_eq_cstr(sv_from_cstr(path), "-")) {
            read_stream(stdin, &text);
        } else if (!read_text(path, &text)) {
            fprintf(stderr, "mep-go-lsp: cannot read %s\n", path);
            unreadable = true;
            str_free(&text);
            continue;
        }
        OpenDoc doc = {0};
        analyze_text(&doc, sv_from_cstr(path), str_view(&text));
        Str line = STR_INIT;
        const GoLspDiagArray *diagnostics = &doc.analysis.diagnostics;
        for (size_t j = 0; j < diagnostics->len; j++) {
            const GoLspDiag *d = &diagnostics->items[j];
            go_lsp_diag_format(&line, sv_from_cstr(path), d->range, (int)d->severity, str_view(&d->code), str_view(&d->message));
            puts(str_cstr(&line));
            if (go_lsp_diag_fails((int)d->severity)) failed = true;
        }
        str_free(&line);
        free_document(&doc);
        str_free(&text);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

static int parse_check(int count, char **paths) {
    for (int i = 0; i < count; i++) {
        Str source = STR_INIT, line = STR_INIT;
        read_text(paths[i], &source);
        GoParseResult parsed = {0};
        const GoParseOptions options = {.all_errors = true, .parse_comments = true, .max_nest = GO_PARSE_DEFAULT_MAX_NEST};
        go_parse_file(str_view(&source), options, &parsed);
        if (!parsed.errors.len) {
            puts("ok");
        } else {
            for (size_t j = 0; j < parsed.errors.len; j++) {
                const GoParseError *error = &parsed.errors.items[j];
                if (j) str_append_cstr(&line, " | ");
                str_appendf(&line, "%d:%d: ", error->line, error->column);
                StrView message = str_view(&error->message);
                for (size_t k = 0; k < message.len; k++) {
                    if (message.ptr[k] == '\n') str_append_cstr(&line, "\\n");
                    else str_push(&line, message.ptr[k]);
                }
            }
            puts(str_cstr(&line));
        }
        go_parse_result_free(&parsed);
        str_free(&line);
        str_free(&source);
    }
    return 0;
}

typedef struct DocFile {
    StrView path;
    Str text;
} DocFile;

static int document_command(int count, char **args) {
    StrView name = {0}, dir = SV_LIT(".");
    typedef ARRAY(DocFile) DocFiles;
    DocFiles files = {0};
    int code = 0;
    for (int i = 0; i < count; i++) {
        StrView arg = sv_from_cstr(args[i]);
        if (sv_eq_cstr(arg, "--dir") && i + 1 < count) {
            dir = sv_from_cstr(args[++i]);
        } else if (sv_eq_cstr(arg, "--file") && i + 1 < count) {
            DocFile file = {.path = sv_from_cstr(args[++i])};
            if (read_text(args[i], &file.text)) array_push(&files, file);
            else str_free(&file.text);
        } else if (!name.len) {
            name = arg;
        } else {
            fprintf(stderr, "mep-go-lsp --doc: unexpected argument %s\n", args[i]);
            code = 2;
            break;
        }
    }
    if (!code && !name.len) {
        fprintf(stderr, "usage: mep-go-lsp --doc NAME [--dir DIR] [--file FILE]...\n");
        code = 2;
    }
    if (!code) {
        GoLspDocSource *context = xmalloc(xmul(files.len, sizeof(*context)));
        for (size_t i = 0; i < files.len; i++) context[i] = (GoLspDocSource){files.items[i].path, str_view(&files.items[i].text)};
        Str result = STR_INIT;
        go_lsp_package_doc(&result, name, dir, context, files.len);
        if (result.len) puts(str_cstr(&result));
        else code = 1;
        str_free(&result);
        free(context);
    }
    for (size_t i = 0; i < files.len; i++) str_free(&files.items[i].text);
    array_free(&files);
    return code;
}

static int exports(int count, char **args) {
    StrView pkg = {0}, dir = SV_LIT(".");
    bool all = false;
    for (int i = 0; i < count; i++) {
        StrView arg = sv_from_cstr(args[i]);
        if (sv_eq_cstr(arg, "--dir") && i + 1 < count) dir = sv_from_cstr(args[++i]);
        else if (sv_eq_cstr(arg, "--all")) all = true;
        else pkg = arg;
    }
    Str result = STR_INIT;
    bool ok = go_lsp_package_exports(&result, pkg, dir, all);
    if (ok) fputs(str_cstr(&result), stdout);
    str_free(&result);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        StrView first = sv_from_cstr(argv[1]);
        if (sv_eq_cstr(first, "--lint")) return lint(argc - 2, argv + 2);
        if (sv_eq_cstr(first, "--parse-check")) return parse_check(argc - 2, argv + 2);
        if (sv_eq_cstr(first, "--doc")) return document_command(argc - 2, argv + 2);
        if (sv_eq_cstr(first, "--exports")) return exports(argc - 2, argv + 2);
        if (sv_eq_cstr(first, "--help") || sv_eq_cstr(first, "-h")) {
            puts("usage: mep-go-lsp                  run the language server on stdio\n"
                 "       mep-go-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                 "       mep-go-lsp --doc NAME [--dir DIR] [--file FILE]...  NAME's doc comment (go doc's forms)\n"
                 "       mep-go-lsp --exports [PKG] [--dir DIR] [--all]  the package's exported names\n"
                 "       mep-go-lsp --parse-check FILE...  go/parser's errors, one line per file");
            return 0;
        }
        if (!sv_eq_cstr(first, "--stdio")) {
            fprintf(stderr, "mep-go-lsp: unknown argument %s (try --help)\n", argv[1]);
            return 2;
        }
    }

    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(OpenDoc));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.docs); i++) free_document(strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    return server.exit_code;
}
