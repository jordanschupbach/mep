// `mep-org-lsp`: the wire half of mep's own org-mode language server.
// Speaks LSP over stdio; every answer comes from org_lsp.h's pure
// analysis functions, which is where the actual org knowledge lives.
//
// Standalone on purpose, rather than a set of Lua callbacks inside mep:
//   - it is the shape every other server in mep.lsp_servers already has,
//     so kBuiltinLsp attaches to it through the same code path as clangd
//     or pyright with no special case anywhere;
//   - a crash or a pathological document costs a subprocess, not the
//     editor;
//   - it works in any LSP client, so an org file edited outside mep gets
//     the same diagnostics.
//
// Deliberately single-threaded and synchronous: every request this server
// answers is a scan over one already-in-memory document, measured in
// microseconds for documents of any size a person edits by hand. There is
// no work-queue, no cancellation handling and no background indexing to
// get wrong.
//
// Transport notes:
//   - Content-Length framing via rpc_framing.h (rpc_pump_frames /
//     rpc_frame_message), the same helper agent_rpc uses.
//   - Text synchronization is full (TextDocumentSyncKind.Full = 1).
//     Incremental sync would be the wrong trade here: re-linting is a
//     single linear pass, so the only thing incremental updates would buy
//     is a harder-to-get-right document store.
//   - positionEncoding is "utf-8", i.e. positions are byte offsets. Org
//     files routinely contain non-ASCII prose, and mep's own client reads
//     `character` as a byte column, so declaring UTF-16 and then not
//     honoring it would put every diagnostic underline in the wrong place
//     on exactly those lines.

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "base/map.h"
#include "json.h"
#include "org_lsp.h"
#include "rpc_framing.h"

static StrView V(const Str *s) { return str_view(s); }

// --- URI <-> path -----------------------------------------------------

/** @brief Percent-decodes a URI into `out`, leaving any malformed escape sequence as written. */
static void PercentDecode(StrView s, Str *out) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '%' && i + 2 < s.len && isxdigit((unsigned char)s.ptr[i + 1]) != 0 &&
            isxdigit((unsigned char)s.ptr[i + 2]) != 0) {
            const char hex[3] = {s.ptr[i + 1], s.ptr[i + 2], '\0'};
            str_push(out, (char)strtol(hex, NULL, 16));
            i += 2;
        } else {
            str_push(out, s.ptr[i]);
        }
    }
}

/** @brief Appends `path` percent-encoded for the characters a `file:` URI may not carry literally. */
static void PercentEncodePath(StrView path, Str *out) {
    static const char kHex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < path.len; i++) {
        const char c = path.ptr[i];
        const unsigned char u = (unsigned char)c;
        const bool safe = isalnum(u) != 0 || c == '/' || c == '-' || c == '_' || c == '.' || c == '~';
        if (safe) {
            str_push(out, c);
        } else {
            str_push(out, '%');
            str_push(out, kHex[u >> 4]);
            str_push(out, kHex[u & 0x0F]);
        }
    }
}

/** @brief Converts a `file://` URI to a filesystem path (any other scheme is returned unchanged). */
static void UriToPath(StrView uri, Str *out) {
    str_clear(out);
    if (!sv_starts_with(uri, SV_LIT("file://"))) {
        str_append(out, uri);
        return;
    }
    PercentDecode(sv_tail(uri, 7), out);
}

/**
 * @brief The parent of an absolute POSIX path, as std::filesystem::path::parent_path computes it.
 *
 * The path's elements are its root `/` and then each run of non-`/` bytes,
 * a trailing `/` adding one last, empty, element; the parent is the path up
 * to the end of the element before the last one. A path with nothing past
 * its root (`/`, `///`) is its own parent.
 */
static StrView ParentPath(StrView path) {
    size_t i = 0;
    while (i < path.len && path.ptr[i] == '/') i++;
    if (i == path.len) return path;  // no relative part
    // End offsets of each element: the root ends at 1.
    size_t prev_end = 1, last_end = 1;
    while (i < path.len) {
        size_t j = i;
        while (j < path.len && path.ptr[j] != '/') j++;
        prev_end = last_end;
        last_end = j;
        i = j;
        while (i < path.len && path.ptr[i] == '/') i++;
        if (i == path.len && j < path.len) {
            // A trailing separator: one more, empty, element.
            prev_end = last_end;
            last_end = path.len;
        }
    }
    return sv_sub(path, 0, prev_end);
}

/** @brief Builds the analysis options for a document URI (its directory anchors relative path checks); `dir` holds doc_dir. */
static OrgLspOpts OptionsFor(StrView uri, Str *dir) {
    Str path = STR_INIT;
    UriToPath(uri, &path);
    str_clear(dir);
    if (path.len && path.ptr[0] == '/') str_set(dir, ParentPath(V(&path)));
    str_free(&path);
    OrgLspOpts opts;
    opts.doc_dir = V(dir);
    // An unsaved/untitled document has no directory to resolve against,
    // and guessing the server's own cwd would report missing files that
    // are perfectly fine relative to wherever the document will be saved.
    opts.check_files = dir->len != 0;
    return opts;
}

// --- Document store ---------------------------------------------------

/** @brief Splits a document's full text into lines, dropping a trailing CR from CRLF input. */
static void SplitLines(StrView text, StrList *lines) {
    size_t start = 0;
    for (size_t i = 0; i <= text.len; i++) {
        if (i < text.len && text.ptr[i] != '\n') continue;
        StrView cur = sv_sub(text, start, i - start);
        if (cur.len && cur.ptr[cur.len - 1] == '\r') cur.len--;
        strlist_push(lines, cur);
        start = i + 1;
    }
}

// --- JSON shorthands --------------------------------------------------

static const JsonValue *Get(const JsonValue *v, const char *key) {
    static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};
    const JsonValue *got = v ? json_object_get(v, sv_from_cstr(key)) : NULL;
    return got ? got : &kNull;
}

static StrView AsString(const JsonValue *v) { return v->type == JSON_STRING ? V(&v->string) : sv_make("", 0); }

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

/** @brief Builds an LSP Range object from a single line's column span in `r`. */
static void RangeOnLine(JsonValue *r, int line, int col_start, int col_end) {
    json_set_object(r);
    Position(json_object_set(r, SV_LIT("start")), line, col_start);
    Position(json_object_set(r, SV_LIT("end")), line, col_end);
}

/** @brief Builds an LSP Range object spanning whole lines in `r`. */
static void RangeLines(JsonValue *r, int start_line, int end_line, int end_col) {
    json_set_object(r);
    Position(json_object_set(r, SV_LIT("start")), start_line, 0);
    Position(json_object_set(r, SV_LIT("end")), end_line, end_col);
}

// --- Server -----------------------------------------------------------

typedef struct OrgLanguageServer {
    StrMap docs;  // uri -> StrList of lines
    bool running;
    bool shutting_down;
    int exit_code;
} OrgLanguageServer;

/** @brief Writes one framed JSON-RPC message to stdout and flushes it. */
static void Send(const JsonValue *msg) {
    Str body = STR_INIT, framed = STR_INIT;
    json_dump(&body, msg);
    rpc_frame_message(&framed, V(&body));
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

/** @brief Builds this server's `initialize` result (capabilities plus server name/version). */
static void Capabilities(JsonValue *result) {
    json_set_object(result);
    JsonValue *caps = SetObj(result, "capabilities");
    SetStr(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = SetObj(caps, "textDocumentSync");
    SetBool(sync, "openClose", true);
    SetInt(sync, "change", 1);  // TextDocumentSyncKind.Full

    JsonValue *completion = SetObj(caps, "completionProvider");
    SetBool(completion, "resolveProvider", false);
    // The characters that open an org construct with nothing
    // word-shaped typed yet. A client that only fires completion on
    // word characters still works -- every candidate this server
    // returns also matches a plain typed prefix.
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_array(triggers);
    static const char *const kTriggers[] = {"+", ":", "[", "*", "\\", "#", "_"};
    for (size_t k = 0; k < sizeof kTriggers / sizeof kTriggers[0]; k++)
        json_set_string(json_array_push(triggers), sv_from_cstr(kTriggers[k]));

    SetBool(caps, "hoverProvider", true);
    SetBool(caps, "documentSymbolProvider", true);
    SetBool(caps, "foldingRangeProvider", true);
    SetBool(caps, "definitionProvider", true);

    JsonValue *info = SetObj(result, "serverInfo");
    SetStr(info, "name", SV_LIT("mep-org-lsp"));
    SetStr(info, "version", SV_LIT("1"));
}

/** @brief A tracked document's lines as views (free() them), or one empty line when the URI is unknown. */
static StrView *Doc(const OrgLanguageServer *s, StrView uri, size_t *n) {
    const StrList *lines = (const StrList *)strmap_get(&s->docs, uri);
    if (!lines) {
        StrView *one = (StrView *)malloc(sizeof *one);
        one[0] = sv_make("", 0);
        *n = 1;
        return one;
    }
    *n = lines->len;
    StrView *v = (StrView *)malloc((lines->len ? lines->len : 1) * sizeof *v);
    for (size_t i = 0; i < lines->len; i++) v[i] = V(&lines->items[i]);
    return v;
}

/** @brief Replaces the stored text of `uri`. */
static void StoreDoc(OrgLanguageServer *s, StrView uri, StrView text) {
    bool added = false;
    StrList *lines = (StrList *)strmap_put(&s->docs, uri, &added);
    if (!added) strlist_free(lines);
    memset(lines, 0, sizeof *lines);
    SplitLines(text, lines);
}

static StrView UriOf(const JsonValue *params) { return AsString(Get(Get(params, "textDocument"), "uri")); }

/** @brief Lints a document and pushes the result to the client. */
static void Publish(const OrgLanguageServer *s, StrView uri) {
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    Str dir = STR_INIT;
    const OrgLspOpts opts = OptionsFor(uri, &dir);
    OrgLspDiagArray diags = ARRAY_INIT;
    org_lsp_diagnostics(lines, n, &opts, &diags);
    JsonValue note;
    json_init(&note);
    json_set_object(&note);
    SetStr(&note, "uri", uri);
    JsonValue *arr = json_object_set(&note, SV_LIT("diagnostics"));
    json_set_array(arr);
    for (size_t i = 0; i < diags.len; i++) {
        const OrgLspDiag *d = &diags.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        RangeOnLine(json_object_set(j, SV_LIT("range")), d->line, d->col_start, d->col_end);
        SetInt(j, "severity", (int)d->severity);
        SetStr(j, "code", sv_from_cstr(d->code));
        SetStr(j, "source", SV_LIT("org"));
        SetStr(j, "message", V(&d->message));
    }
    Notify("textDocument/publishDiagnostics", &note);
    org_lsp_diags_free(&diags);
    str_free(&dir);
    free(lines);
}

/** @brief Answers `textDocument/completion` into `list`. */
static void Completion(const OrgLanguageServer *s, const JsonValue *params, JsonValue *list) {
    const StrView uri = UriOf(params);
    const int line = AsInt(Get(Get(params, "position"), "line"));
    const int col = AsInt(Get(Get(params, "position"), "character"));
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    Str dir = STR_INIT;
    const OrgLspOpts opts = OptionsFor(uri, &dir);
    OrgLspItemArray items = ARRAY_INIT;
    org_lsp_completions(lines, n, line, col, &opts, &items);
    json_set_object(list);
    SetBool(list, "isIncomplete", false);
    JsonValue *arr = json_object_set(list, SV_LIT("items"));
    json_set_array(arr);
    for (size_t i = 0; i < items.len; i++) {
        const OrgLspItem *it = &items.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        SetStr(j, "label", V(&it->label));
        SetInt(j, "kind", (int)it->kind);
        SetStr(j, "insertText", V(&it->insert_text));
        SetInt(j, "insertTextFormat", 1);  // PlainText: never a snippet, see org_lsp.h
        if (it->detail.len) SetStr(j, "detail", V(&it->detail));
        if (it->documentation.len) SetStr(j, "documentation", V(&it->documentation));
        // The order this server produced is the useful one (the
        // `#+end_` that closes the open block first, then keywords,
        // then blocks); a zero-padded sortText preserves it against a
        // client that would otherwise sort alphabetically.
        char sort_text[32];
        snprintf(sort_text, sizeof sort_text, "%04zu", i);
        SetStr(j, "sortText", sv_from_cstr(sort_text));
        JsonValue *edit = SetObj(j, "textEdit");
        RangeOnLine(json_object_set(edit, SV_LIT("range")), line, it->replace_start, it->replace_end);
        SetStr(edit, "newText", V(&it->insert_text));
    }
    org_lsp_items_free(&items);
    str_free(&dir);
    free(lines);
}

/** @brief Answers `textDocument/hover` into `out` (null when there is nothing to say). */
static void HoverAt(const OrgLanguageServer *s, const JsonValue *params, JsonValue *out) {
    const StrView uri = UriOf(params);
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    OrgLspHoverResult info;
    org_lsp_hover_init(&info);
    org_lsp_hover(lines, n, AsInt(Get(Get(params, "position"), "line")), AsInt(Get(Get(params, "position"), "character")),
                  &info);
    if (info.found) {
        json_set_object(out);
        JsonValue *contents = SetObj(out, "contents");
        SetStr(contents, "kind", SV_LIT("plaintext"));
        SetStr(contents, "value", V(&info.text));
        RangeOnLine(json_object_set(out, SV_LIT("range")), info.line, info.col_start, info.col_end);
    }
    org_lsp_hover_free(&info);
    free(lines);
}

/** @brief Answers `textDocument/documentSymbol` with a nested DocumentSymbol tree, into `arr`. */
static void Symbols(const OrgLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const StrView uri = UriOf(params);
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    OrgLspSymArray syms = ARRAY_INIT;
    org_lsp_symbols(lines, n, &syms);
    // Built leaf-last so a parent's `children` array is complete by
    // the time the parent itself is serialized.
    JsonValue *nodes = (JsonValue *)calloc(syms.len ? syms.len : 1, sizeof *nodes);
    for (size_t i = syms.len; i-- > 0;) {
        const OrgLspSym *sym = &syms.items[i];
        JsonValue j;
        json_init(&j);
        json_set_object(&j);
        SetStr(&j, "name", V(&sym->name));
        if (sym->detail.len) SetStr(&j, "detail", V(&sym->detail));
        SetInt(&j, "kind", 23);  // SymbolKind.Struct -- the closest thing LSP has to "outline node"
        const int end_col = (int)lines[sym->line_end].len;
        RangeLines(json_object_set(&j, SV_LIT("range")), sym->line_start, sym->line_end, end_col);
        RangeOnLine(json_object_set(&j, SV_LIT("selectionRange")), sym->line_start, sym->sel_col_start, sym->sel_col_end);
        if (nodes[i].type != JSON_NULL) json_copy(json_object_set(&j, SV_LIT("children")), &nodes[i]);
        if (sym->parent >= 0 && (size_t)sym->parent < syms.len) {
            JsonValue *slot = json_array_push(&nodes[sym->parent]);
            *slot = j;
        } else {
            json_free(&nodes[i]);
            nodes[i] = j;  // a root: hold it here until the final pass
        }
    }
    json_set_array(arr);
    for (size_t i = 0; i < syms.len; i++) {
        if (syms.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            JsonValue *slot = json_array_push(arr);
            *slot = nodes[i];
            json_init(&nodes[i]);
        }
    }
    for (size_t i = 0; i < syms.len; i++) json_free(&nodes[i]);
    free(nodes);
    org_lsp_symbols_free(&syms);
    free(lines);
}

/** @brief Answers `textDocument/foldingRange` into `arr`. */
static void Folds(const OrgLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const StrView uri = UriOf(params);
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    OrgLspFoldRangeArray folds = ARRAY_INIT;
    org_lsp_folds(lines, n, &folds);
    json_set_array(arr);
    for (size_t i = 0; i < folds.len; i++) {
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        SetInt(j, "startLine", folds.items[i].start_line);
        SetInt(j, "endLine", folds.items[i].end_line);
        if (folds.items[i].kind[0] != '\0') SetStr(j, "kind", sv_from_cstr(folds.items[i].kind));
    }
    array_free(&folds);
    free(lines);
}

/** @brief Answers `textDocument/definition` into `out` (null when the link resolves nowhere). */
static void Definition(const OrgLanguageServer *s, const JsonValue *params, JsonValue *out) {
    const StrView uri = UriOf(params);
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    Str dir = STR_INIT;
    const OrgLspOpts opts = OptionsFor(uri, &dir);
    OrgLspLoc loc;
    org_lsp_location_init(&loc);
    org_lsp_definition(lines, n, AsInt(Get(Get(params, "position"), "line")),
                       AsInt(Get(Get(params, "position"), "character")), &opts, &loc);
    if (loc.found) {
        json_set_object(out);
        if (loc.path.len == 0) {
            SetStr(out, "uri", uri);
        } else {
            Str target = str_from(SV_LIT("file://"));
            PercentEncodePath(V(&loc.path), &target);
            SetStr(out, "uri", V(&target));
            str_free(&target);
        }
        RangeOnLine(json_object_set(out, SV_LIT("range")), loc.line, loc.col, loc.col);
    }
    org_lsp_location_free(&loc);
    str_free(&dir);
    free(lines);
}

static bool Is(StrView method, const char *name) { return sv_eq(method, sv_from_cstr(name)); }

/** @brief Feeds one complete JSON-RPC message body to the server. */
static void HandleMessage(void *ctx, StrView body) {
    OrgLanguageServer *s = (OrgLanguageServer *)ctx;
    JsonValue msg;
    json_init(&msg);
    if (!json_parse(body, &msg)) return;  // a peer that cannot frame JSON is not one we can answer
    const StrView method = AsString(Get(&msg, "method"));
    const JsonValue *params = Get(&msg, "params");
    const JsonValue *id = Get(&msg, "id");
    const bool is_request = json_object_get(&msg, SV_LIT("id")) != NULL;
    JsonValue result;
    json_init(&result);

    if (Is(method, "initialize")) {
        Capabilities(&result);
        Reply(id, &result);
    } else if (Is(method, "shutdown")) {
        s->shutting_down = true;
        Reply(id, &result);
    } else if (Is(method, "exit")) {
        s->exit_code = s->shutting_down ? 0 : 1;
        s->running = false;
    } else if (Is(method, "initialized") || Is(method, "workspace/didChangeConfiguration") ||
               Is(method, "textDocument/didSave") || Is(method, "$/setTrace")) {
        // Nothing to do.
    } else if (Is(method, "textDocument/didOpen")) {
        const StrView uri = UriOf(params);
        StoreDoc(s, uri, AsString(Get(Get(params, "textDocument"), "text")));
        Publish(s, uri);
    } else if (Is(method, "textDocument/didChange")) {
        const StrView uri = UriOf(params);
        // Full sync: the last content change carries the whole
        // document (see this file's transport note).
        const JsonValue *changes = Get(params, "contentChanges");
        if (changes->type == JSON_ARRAY && changes->len > 0) {
            StoreDoc(s, uri, AsString(Get(&changes->items[changes->len - 1], "text")));
        }
        Publish(s, uri);
    } else if (Is(method, "textDocument/didClose")) {
        const StrView uri = UriOf(params);
        StrList old_lines;
        if (strmap_remove(&s->docs, uri, &old_lines)) strlist_free(&old_lines);
        // Clear the client's diagnostics for a document we no longer
        // track, so stale underlines do not outlive the buffer.
        JsonValue note;
        json_init(&note);
        json_set_object(&note);
        SetStr(&note, "uri", uri);
        json_set_array(json_object_set(&note, SV_LIT("diagnostics")));
        Notify("textDocument/publishDiagnostics", &note);
    } else if (!is_request) {
        // An unknown notification is not an error.
    } else if (Is(method, "textDocument/completion")) {
        Completion(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/hover")) {
        HoverAt(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/documentSymbol")) {
        Symbols(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/foldingRange")) {
        Folds(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/definition")) {
        Definition(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "completionItem/resolve")) {
        // Every item is already complete when it is offered; resolving
        // one is the identity.
        json_copy(&result, params);
        Reply(id, &result);
    } else {
        Str message = str_from(SV_LIT("Unsupported method: "));
        str_append(&message, method);
        ReplyError(id, -32601, V(&message));
        str_free(&message);
    }
    json_free(&result);
    json_free(&msg);
}

/**
 * @brief Runs the org language server's stdio read loop until the client sends `exit` (or closes the stream).
 * @return the exit status LSP asks for: 0 after a `shutdown`/`exit` handshake, 1 otherwise
 */
int main(void) {
#if defined(_WIN32)
    // Without this the CRT translates '\n' to "\r\n" on the way out,
    // which corrupts every Content-Length byte count.
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    OrgLanguageServer server;
    strmap_init(&server.docs, sizeof(StrList));
    server.running = true;
    server.shutting_down = false;
    server.exit_code = 1;
    Str buffer = STR_INIT;
    char chunk[4096];
    while (server.running) {
        // A raw read, not fread: fread(buf, 1, N, stdin) blocks until it
        // has all N bytes (or EOF), so with a 4 KiB buffer it would sit
        // on a client's first short `initialize` message forever and the
        // handshake would never complete. A byte-count-framed protocol
        // needs "give me whatever has arrived", which is what a single
        // read() call is.
#if defined(_WIN32)
        const int got = _read(_fileno(stdin), chunk, (unsigned int)sizeof(chunk));
#else
        const ssize_t got = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;  // a signal, not end of input
#endif
        if (got <= 0) break;  // the client went away
        str_append_n(&buffer, chunk, (size_t)got);
        if (!rpc_pump_frames(&buffer, HandleMessage, &server)) break;
    }
    for (size_t i = 0; i < strmap_len(&server.docs); i++) strlist_free((StrList *)strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    str_free(&buffer);
    return server.exit_code;
}
