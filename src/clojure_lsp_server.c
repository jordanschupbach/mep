// `mep-clojure-lsp`: the wire half of mep's own Clojure language server,
// and a command-line linter. Speaks LSP over stdio; every answer comes from
// clojure_lsp.h's pure analysis functions over clojure_reader.h's reader.
//
// Standalone, like every entry in mep.lsp_servers. It never starts a JVM
// and evaluates nothing: the reader errors it reports are the JVM reader's
// (checked against it), and the rest is read off the forms.
//
// On `initialize` it indexes the workspace's .clj/.cljc/.cljs/.bb files --
// each one's namespace and vars, arglists and docstrings -- so definition,
// hover, completion after `alias/` and argument counts reach across files;
// an open document is re-indexed as it changes.
//
// `mep-clojure-lsp --lint FILE...` prints every diagnostic as
// `path:line:col: severity: message [code]` (1-based) and exits 1 when any
// of them is an error or a warning, 0 otherwise; `--lint -` reads standard
// input. With no arguments it is the language server.
//
// Single-threaded and synchronous; Content-Length framing via
// rpc_framing.h, full text sync, `positionEncoding: "utf-8"`.
#include "clojure_lsp.h"
#include "clojure_format.h"
#include "base/fs.h"
#include "base/mem.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef ARRAY(StrView) Lines;
typedef struct {
    StrMap documents;
    CljProject project;
    bool running, shutting_down;
    int exit_code;
} Server;

static Lines split_lines(StrView src) {
    Lines lines = {0};
    StrView line;
    if (!src.ptr) src = SV_LIT("");
    while (sv_split_next(&src, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        array_push(&lines, line);
    }
    return lines;
}
static JsonValue *field(JsonValue *object, const char *key) {
    return json_object_set(object, sv_from_cstr(key));
}
static const JsonValue *get(const JsonValue *object, const char *key) {
    return object ? json_object_get(object, sv_from_cstr(key)) : NULL;
}
static StrView text(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}
static int number(const JsonValue *value) {
    return value && value->type == JSON_NUMBER && value->number >= INT_MIN && value->number <= INT_MAX
               ? (int)value->number
               : 0;
}

static JsonValue position(int line, int col) {
    JsonValue value = {0};
    json_set_number(field(&value, "line"), line);
    json_set_number(field(&value, "character"), col);
    return value;
}

static JsonValue range_json(CljRange range) {
    JsonValue value = {0};
    *field(&value, "start") = position(range.line, range.col);
    *field(&value, "end") = position(range.end_line, range.end_col);
    return value;
}

static void append_edit(JsonValue *array, CljRange range, StrView replacement) {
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
    JsonValue *completion = field(caps, "completionProvider");
    json_set_bool(field(completion, "resolveProvider"), false);
    json_set_string(json_array_push(field(completion, "triggerCharacters")), SV_LIT("/"));
    json_set_string(json_array_push(field(completion, "triggerCharacters")), SV_LIT(":"));
    JsonValue *signature = field(caps, "signatureHelpProvider");
    JsonValue *triggers = field(signature, "triggerCharacters");
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(" "));
    static const char *const providers[] = {
        "hoverProvider",      "documentSymbolProvider", "foldingRangeProvider",
        "definitionProvider", "referencesProvider",     "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof providers / sizeof *providers; i++)
        json_set_bool(field(caps, providers[i]), true);
    json_set_bool(field(field(caps, "renameProvider"), "prepareProvider"), true);
    json_set_bool(field(caps, "documentFormattingProvider"), true);
    JsonValue *info = field(&result, "serverInfo");
    json_set_string(field(info, "name"), SV_LIT("mep-clojure-lsp"));
    json_set_string(field(info, "version"), SV_LIT("1"));
    return result;
}

static void index_workspace(CljProject *p, StrView root) {
    size_t budget = 20000;
    StrList dirs = {0};
    strlist_push(&dirs, root);
    StrMap visited;
    strmap_init(&visited, 1);
    while (dirs.len && budget) {
        Str dir = array_pop(&dirs), canonical = {0};
        StrList names = {0};
        if (fs_realpath(str_cstr(&dir), &canonical) && !strmap_has(&visited, str_view(&canonical))) {
            strmap_put(&visited, str_view(&canonical), NULL);
            fs_list_dir_native_order(str_cstr(&dir), &names, SIZE_MAX);
        }
        str_free(&canonical);
        for (size_t i = 0; i < names.len && budget; i++) {
            StrView name = str_view(&names.items[i]);
            if (!name.len || name.ptr[0] == '.' || sv_eq_cstr(name, "node_modules") || sv_eq_cstr(name, "target") ||
                sv_eq_cstr(name, "out"))
                continue;
            Str path = path_join(str_view(&dir), name);
            FsKind kind = fs_kind(str_cstr(&path), true);
            if (kind == FS_DIR) {
                array_push(&dirs, path);
                continue;
            }
            StrView ext = path_extension(name);
            if (kind == FS_FILE && (sv_eq_cstr(ext, "clj") || sv_eq_cstr(ext, "cljc") || sv_eq_cstr(ext, "cljs") ||
                                    sv_eq_cstr(ext, "bb"))) {
                Str src = {0};
                if (fs_read_file_limit(str_cstr(&path), &src, 4 * 1024 * 1024)) {
                    Lines lines = split_lines(str_view(&src));
                    clj_project_add_file(p, str_view(&path), lines.items, lines.len);
                    array_free(&lines);
                    budget--;
                }
                str_free(&src);
            }
            str_free(&path);
        }
        strlist_free(&names);
        str_free(&dir);
    }
    strlist_free(&dirs);
    strmap_free(&visited);
}

static void publish(StrView uri, Lines lines, StrView path, const CljProject *project) {
    JsonValue note = {0};
    json_set_string(field(&note, "uri"), uri);
    JsonValue *arr = field(&note, "diagnostics");
    json_set_array(arr);
    if (lines.len) {
        CljLspDiagnostics ds = clj_lsp_diagnostics(lines.items, lines.len, path, project);
        for (size_t i = 0; i < ds.len; i++) {
            const CljLspDiagnostic *d = &ds.items[i];
            JsonValue *j = json_array_push(arr);
            *field(j, "range") = range_json(d->range);
            json_set_number(field(j, "severity"), d->severity);
            json_set_string(field(j, "code"), sv_from_cstr(d->code));
            json_set_string(field(j, "source"), SV_LIT("clojure"));
            json_set_string(field(j, "message"), str_view(&d->message));
        }
        clj_lsp_diagnostics_free(&ds);
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}
static JsonValue completion(Lines lines, int line, int col, StrView path, const CljProject *p) {
    CljLspCompletions items = clj_lsp_completions(lines.items, lines.len, line, col, path, p);
    JsonValue list = {0};
    json_set_bool(field(&list, "isIncomplete"), false);
    JsonValue *arr = field(&list, "items");
    json_set_array(arr);
    for (size_t i = 0; i < items.len; i++) {
        const CljLspCompletionItem *it = &items.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_string(field(j, "label"), str_view(&it->label));
        json_set_number(field(j, "kind"), it->kind);
        json_set_string(field(j, "insertText"), str_view(&it->insert_text));
        json_set_number(field(j, "insertTextFormat"), 1);
        if (it->detail.len) json_set_string(field(j, "detail"), str_view(&it->detail));
        if (it->documentation.len) json_set_string(field(j, "documentation"), str_view(&it->documentation));
        json_set_string(field(j, "sortText"), str_view(&it->sort_text));
        JsonValue *edit = field(j, "textEdit");
        *field(edit, "range") = range_json((CljRange){line, it->replace_start, line, it->replace_end});
        json_set_string(field(edit, "newText"), str_view(&it->insert_text));
    }
    clj_lsp_completions_free(&items);
    return list;
}
static JsonValue symbols(Lines lines) {
    CljLspSymbols syms = clj_lsp_symbols(lines.items, lines.len);
    JsonValue *nodes = xcalloc(syms.len, sizeof *nodes);
    // Move each completed subtree into its parent, working backwards.
    for (size_t i = syms.len; i-- > 0;) {
        const CljLspSymbol *s = &syms.items[i];
        JsonValue j = {0};
        json_set_string(field(&j, "name"), str_view(&s->name));
        if (s->detail.len) json_set_string(field(&j, "detail"), str_view(&s->detail));
        json_set_number(field(&j, "kind"), s->kind);
        size_t end = (size_t)s->range.end_line < lines.len ? (size_t)s->range.end_line : lines.len - 1;
        *field(&j, "range") = range_json((CljRange){s->range.line, 0, (int)end, (int)lines.items[end].len});
        *field(&j, "selectionRange") = range_json(s->sel_range);
        if (nodes[i].type == JSON_ARRAY) *field(&j, "children") = nodes[i];
        if (s->parent >= 0 && (size_t)s->parent < i)
            *json_array_push(&nodes[s->parent]) = j;
        else
            nodes[i] = j;
    }
    JsonValue arr = {0};
    json_set_array(&arr);
    for (size_t i = 0; i < syms.len; i++)
        if (syms.items[i].parent < 0) *json_array_push(&arr) = nodes[i];
    free(nodes);
    clj_lsp_symbols_free(&syms);
    return arr;
}

static JsonValue formatting(Lines lines) {
    JsonValue arr = {0};
    json_set_array(&arr);
    Str src = {0};
    for (size_t i = 0; i < lines.len; i++) {
        if (i) str_push(&src, '\n');
        str_append(&src, lines.items[i]);
    }
    CljFormatResult r = clj_format(str_view(&src));
    if (r.ok && !sv_eq(str_view(&r.text), str_view(&src))) {
        Lines got = split_lines(str_view(&r.text));
        size_t head = 0, tail = 0;
        while (head < lines.len && head < got.len && sv_eq(lines.items[head], got.items[head]))
            head++;
        while (tail < lines.len - head && tail < got.len - head &&
               sv_eq(lines.items[lines.len - 1 - tail], got.items[got.len - 1 - tail]))
            tail++;
        Str repl = {0};
        for (size_t i = head; i < got.len - tail; i++) {
            str_append(&repl, got.items[i]);
            str_push(&repl, '\n');
        }
        append_edit(&arr, (CljRange){(int)head, 0, (int)(lines.len - tail), 0}, str_view(&repl));
        str_free(&repl);
        array_free(&got);
    }
    clj_format_result_free(&r);
    str_free(&src);
    return arr;
}
static JsonValue signature_help(Lines lines, int line, int col, StrView path, const CljProject *project) {
    CljLspSignatureHelp help = clj_lsp_signatures(lines.items, lines.len, line, col, path, project);
    JsonValue out = {0};
    if (help.found) {
        JsonValue *sigs = field(&out, "signatures");
        json_set_array(sigs);
        for (size_t i = 0; i < help.signatures.len; i++) {
            const CljLspSignature *s = &help.signatures.items[i];
            JsonValue *j = json_array_push(sigs);
            json_set_string(field(j, "label"), str_view(&s->label));
            if (help.documentation.len) json_set_string(field(j, "documentation"), str_view(&help.documentation));
            JsonValue *params = field(j, "parameters");
            json_set_array(params);
            for (size_t k = 0; k < s->params.len; k++)
                json_set_string(field(json_array_push(params), "label"), str_view(&s->params.items[k]));
        }
        json_set_number(field(&out, "activeSignature"), help.active_signature);
        if (help.active_param >= 0) json_set_number(field(&out, "activeParameter"), help.active_param);
    }
    clj_lsp_signature_help_free(&help);
    return out;
}
static void request(const JsonValue *id, StrView method, const JsonValue *params, StrView uri, Lines lines,
                    StrView path, const CljProject *project) {
    const JsonValue *pos = get(params, "position");
    int line = number(get(pos, "line")), col = number(get(pos, "character"));
    JsonValue result = {0};
    if (sv_eq_cstr(method, "textDocument/completion"))
        result = completion(lines, line, col, path, project);
    else if (sv_eq_cstr(method, "textDocument/documentSymbol"))
        result = symbols(lines);
    else if (sv_eq_cstr(method, "textDocument/formatting"))
        result = formatting(lines);
    else if (sv_eq_cstr(method, "textDocument/signatureHelp"))
        result = signature_help(lines, line, col, path, project);
    else if (sv_eq_cstr(method, "textDocument/hover")) {
        CljLspHoverInfo h = clj_lsp_hover(lines.items, lines.len, line, col, path, project);
        if (h.found) {
            *field(&result, "contents") = markdown(str_view(&h.text));
            *field(&result, "range") = range_json(h.range);
        }
        str_free(&h.text);
    } else if (sv_eq_cstr(method, "textDocument/foldingRange")) {
        CljLspFolds folds = clj_lsp_folds(lines.items, lines.len);
        json_set_array(&result);
        for (size_t i = 0; i < folds.len; i++) {
            const CljLspFold *f = &folds.items[i];
            JsonValue *j = json_array_push(&result);
            json_set_number(field(j, "startLine"), f->start_line);
            json_set_number(field(j, "endLine"), f->end_line);
            if (f->kind && *f->kind) json_set_string(field(j, "kind"), sv_from_cstr(f->kind));
        }
        array_free(&folds);
    } else if (sv_eq_cstr(method, "textDocument/definition")) {
        CljLspLocation loc = clj_lsp_definition(lines.items, lines.len, line, col, path, project);
        if (loc.found) {
            Str other = {0};
            if (loc.path.len) other = str_printf("file://%s", str_cstr(&loc.path));
            json_set_string(field(&result, "uri"), other.len ? str_view(&other) : uri);
            *field(&result, "range") = range_json(loc.range);
            str_free(&other);
        }
        str_free(&loc.path);
    } else if (sv_eq_cstr(method, "textDocument/references") || sv_eq_cstr(method, "textDocument/documentHighlight")) {
        bool highlight = sv_eq_cstr(method, "textDocument/documentHighlight");
        const JsonValue *context = get(params, "context"), *include = get(context, "includeDeclaration");
        bool declarations = highlight || !context || (include && include->type == JSON_BOOL && include->boolean);
        CljLspReferences refs = clj_lsp_references(lines.items, lines.len, line, col, path);
        json_set_array(&result);
        for (size_t i = 0; i < refs.len; i++) {
            const CljLspReference *ref = &refs.items[i];
            if (ref->is_definition && !declarations) continue;
            JsonValue *j = json_array_push(&result);
            *field(j, "range") = range_json(ref->range);
            if (highlight)
                json_set_number(field(j, "kind"), ref->is_definition ? 3 : 2);
            else
                json_set_string(field(j, "uri"), uri);
        }
        array_free(&refs);
    } else if (sv_eq_cstr(method, "textDocument/prepareRename")) {
        CljLspRenameTarget t = clj_lsp_prepare_rename(lines.items, lines.len, line, col, path);
        if (t.found) {
            *field(&result, "range") = range_json(t.range);
            json_set_string(field(&result, "placeholder"), str_view(&t.placeholder));
        }
        str_free(&t.placeholder);
    } else if (sv_eq_cstr(method, "textDocument/rename")) {
        Str error = {0};
        CljLspTextEdits edits =
            clj_lsp_rename(lines.items, lines.len, line, col, text(get(params, "newName")), &error, path);
        if (error.len) {
            rpc_json_reply_error(id, -32803, str_view(&error));
            str_free(&error);
            clj_lsp_text_edits_free(&edits);
            return;
        }
        JsonValue *arr = json_object_set(field(&result, "changes"), uri);
        json_set_array(arr);
        for (size_t i = 0; i < edits.len; i++)
            append_edit(arr, edits.items[i].range, str_view(&edits.items[i].new_text));
        str_free(&error);
        clj_lsp_text_edits_free(&edits);
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        if (params) json_copy(&result, params);
    } else {
        Str message = str_from_cstr("Unsupported method: ");
        str_append(&message, method);
        rpc_json_reply_error(id, -32601, str_view(&message));
        str_free(&message);
        return;
    }
    rpc_json_reply(id, result);
}

static void handle(void *ctx, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *s = ctx;
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, capabilities());
        StrView root = text(get(params, "rootUri"));
        if (!root.len) root = text(get(params, "rootPath"));
        if (root.len) {
            Str path = lsp_uri_to_path(root);
            index_workspace(&s->project, str_view(&path));
            str_free(&path);
        }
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
    if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
        sv_eq_cstr(method, "$/setTrace"))
        return;
    const JsonValue *doc = get(params, "textDocument");
    StrView uri = text(get(doc, "uri"));
    if (sv_eq_cstr(method, "textDocument/didClose")) {
        Str removed = {0};
        strmap_remove(&s->documents, uri, &removed);
        str_free(&removed);
        publish(uri, (Lines){0}, SV_LIT(""), NULL);
        return;
    }
    bool open = sv_eq_cstr(method, "textDocument/didOpen"), change = sv_eq_cstr(method, "textDocument/didChange"),
         save = sv_eq_cstr(method, "textDocument/didSave");
    if (!open && !change && !save && !id) return;
    const JsonValue *changes = get(params, "contentChanges");
    bool update = open || (change && changes && changes->type == JSON_ARRAY && changes->len);
    if (update) {
        const JsonValue *source = open ? doc : &changes->items[changes->len - 1];
        Str *slot = strmap_put(&s->documents, uri, NULL);
        str_free(slot);
        *slot = str_from(text(get(source, "text")));
    }
    const Str *src = strmap_get(&s->documents, uri);
    Lines lines = split_lines(src ? str_view(src) : SV_LIT(""));
    Str path = lsp_uri_to_path(uri);
    if (update || save) clj_project_add_file(&s->project, str_view(&path), lines.items, lines.len);
    if (open || change)
        publish(uri, lines, str_view(&path), &s->project);
    else if (!save)
        request(id, method, params, uri, lines, str_view(&path), &s->project);
    array_free(&lines);
    str_free(&path);
}
static void on_body(void *ctx, StrView body) {
    rpc_json_receive(body, ctx, handle);
}
static bool running(void *ctx) {
    return ((Server *)ctx)->running;
}
static Str read_stdin(void) {
    Str text = STR_INIT;
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof chunk, stdin)) != 0)
        str_append_n(&text, chunk, count);
    return text;
}

static int lint_files(int count, char **paths) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < count || (i == 0 && count == 0); i++) {
        const char *path = count ? paths[i] : "-";
        Str text = STR_INIT;
        if (strcmp(path, "-") == 0)
            text = read_stdin();
        else if (!fs_read_file(path, &text)) {
            fprintf(stderr, "mep-clojure-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }

        Lines lines = split_lines(str_view(&text));
        StrView name = sv_from_cstr(path);
        CljLspDiagnostics ds =
            clj_lsp_diagnostics(lines.items, lines.len, sv_eq_cstr(name, "-") ? SV_LIT("") : name, NULL);
        for (size_t j = 0; j < ds.len; j++) {
            Str message = clj_lsp_format_diagnostic(name, &ds.items[j]);
            puts(str_cstr(&message));
            str_free(&message);
            if (clj_lsp_diagnostic_fails(&ds.items[j])) failed = true;
        }
        clj_lsp_diagnostics_free(&ds);
        array_free(&lines);
        str_free(&text);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}
int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        if (!strcmp(argv[1], "--lint")) return lint_files(argc - 2, argv + 2);
        if (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) {
            printf("usage: mep-clojure-lsp                 run the language server on stdio\n"
                   "       mep-clojure-lsp --lint FILE...  print diagnostics (FILE '-' reads stdin)\n");
            return 0;
        }
        if (strcmp(argv[1], "--stdio")) {
            fprintf(stderr, "mep-clojure-lsp: unknown argument %s (try --help)\n", argv[1]);
            return 2;
        }
    }
    Server s = {.running = true, .exit_code = 1};
    strmap_init(&s.documents, sizeof(Str));
    clj_project_init(&s.project);
    rpc_stdio_run(&s, running, on_body);
    for (size_t i = 0; i < strmap_len(&s.documents); i++)
        str_free(strmap_value_at(&s.documents, i));
    strmap_free(&s.documents);
    clj_project_free(&s.project);
    return s.exit_code;
}
