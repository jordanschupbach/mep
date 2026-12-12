// `mep-mepml-lsp`: the wire half of mep's own mepml language server.
// Speaks LSP over stdio; every answer comes from mepml_lsp.h's pure
// analysis functions, which read the document with mepml_doc.h's parser.
//
// The same shape as mep-org-lsp (org_lsp_server.c), whose transport
// notes apply unchanged: single-threaded and synchronous, full text sync,
// Content-Length framing via rpc_framing.h, and positionEncoding "utf-8"
// (byte columns) because mep's own client reads `character` that way.
// Beyond org's feature set it answers references, document highlights,
// rename (citation keys and headings with the links to them), code
// actions and formatting (tables).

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
#include "base/sort.h"
#include "json.h"
#include "mepml_lsp.h"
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

// A mepml style sheet, by its name.
static bool IsSheet(StrView uri) { return uri.len > 6 && memcmp(uri.ptr + uri.len - 6, ".mepss", 6) == 0; }

/** @brief Builds the analysis options for a document URI (its directory anchors relative path checks); `path` holds doc_path. */
static MepmlLspOpts OptionsFor(StrView uri, Str *path) {
    MepmlLspOpts opts;
    UriToPath(uri, path);
    if (!(path->len && path->ptr[0] == '/')) str_clear(path);
    opts.doc_path = V(path);
    // An unsaved/untitled document has no directory to resolve against,
    // and guessing the server's own cwd would report missing files that
    // are perfectly fine relative to wherever the document will be saved.
    opts.check_files = path->len != 0;
    return opts;
}

// --- JSON shorthands --------------------------------------------------

static const JsonValue *Get(const JsonValue *v, const char *key) {
    static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};
    const JsonValue *got = v ? json_object_get(v, sv_from_cstr(key)) : NULL;
    return got ? got : &kNull;
}

static StrView AsString(const JsonValue *v) { return v->type == JSON_STRING ? V(&v->string) : sv_make("", 0); }
static bool AsBool(const JsonValue *v) { return v->type == JSON_BOOL ? v->boolean : false; }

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

/** @brief Builds an LSP Range spanning two positions in `r`. */
static void Range(JsonValue *r, int sl, int sc, int el, int ec) {
    json_set_object(r);
    Position(json_object_set(r, SV_LIT("start")), sl, sc);
    Position(json_object_set(r, SV_LIT("end")), el, ec);
}

/** @brief A TextEdit as LSP JSON, in `j`. */
static void EditJson(JsonValue *j, const MepmlLspEdit *e) {
    json_set_object(j);
    Range(json_object_set(j, SV_LIT("range")), e->start_line, e->start_col, e->end_line, e->end_col);
    SetStr(j, "newText", V(&e->new_text));
}

typedef struct MepmlLanguageServer {
    StrMap docs;  // uri -> StrList of lines
    bool running;
    bool shutting_down;
    int exit_code;
} MepmlLanguageServer;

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

/** @brief Builds this server's `initialize` result in `result`. */
static void Capabilities(JsonValue *result) {
    json_set_object(result);
    JsonValue *caps = SetObj(result, "capabilities");
    SetStr(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = SetObj(caps, "textDocumentSync");
    SetBool(sync, "openClose", true);
    SetInt(sync, "change", 1);  // TextDocumentSyncKind.Full
    SetBool(sync, "save", true);

    JsonValue *completion = SetObj(caps, "completionProvider");
    SetBool(completion, "resolveProvider", false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_array(triggers);
    static const char *const kTriggers[] = {"@", "\\", "{", "|", "#", "/", "`", ","};
    for (size_t k = 0; k < sizeof kTriggers / sizeof kTriggers[0]; k++)
        json_set_string(json_array_push(triggers), sv_from_cstr(kTriggers[k]));

    SetBool(caps, "hoverProvider", true);
    SetBool(caps, "documentSymbolProvider", true);
    SetBool(caps, "foldingRangeProvider", true);
    SetBool(caps, "definitionProvider", true);
    SetBool(caps, "referencesProvider", true);
    SetBool(caps, "documentHighlightProvider", true);
    JsonValue *rename = SetObj(caps, "renameProvider");
    SetBool(rename, "prepareProvider", true);
    JsonValue *actions = SetObj(caps, "codeActionProvider");
    JsonValue *action_kinds = json_object_set(actions, SV_LIT("codeActionKinds"));
    json_set_array(action_kinds);
    json_set_string(json_array_push(action_kinds), SV_LIT("quickfix"));
    json_set_string(json_array_push(action_kinds), SV_LIT("source"));
    SetBool(caps, "documentFormattingProvider", true);

    JsonValue *info = SetObj(result, "serverInfo");
    SetStr(info, "name", SV_LIT("mep-mepml-lsp"));
    SetStr(info, "version", SV_LIT("1"));
}

/** @brief A tracked document's lines as views (free() them), or one empty line when the URI is unknown. */
static StrView *Doc(const MepmlLanguageServer *s, StrView uri, size_t *n) {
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
static void StoreDoc(MepmlLanguageServer *s, StrView uri, StrView text) {
    bool added = false;
    StrList *lines = (StrList *)strmap_put(&s->docs, uri, &added);
    if (!added) strlist_free(lines);
    memset(lines, 0, sizeof *lines);
    SplitLines(text, lines);
}

static StrView UriOf(const JsonValue *params) { return AsString(Get(Get(params, "textDocument"), "uri")); }

typedef struct Request {
    StrView uri;
    int line;
    int col;
} Request;
static Request ReadRequest(const JsonValue *params) {
    Request r;
    r.uri = UriOf(params);
    r.line = AsInt(Get(Get(params, "position"), "line"));
    r.col = AsInt(Get(Get(params, "position"), "character"));
    return r;
}

/** @brief Lints a document and pushes the result to the client. */
static void Publish(const MepmlLanguageServer *s, StrView uri) {
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    MepmlLspDiags diags = {NULL, 0, 0};
    if (IsSheet(uri)) {
        mepss_lsp_diagnostics(lines, n, &diags);
    } else {
        Str path = STR_INIT;
        const MepmlLspOpts opts = OptionsFor(uri, &path);
        mepml_lsp_diagnostics(lines, n, &opts, &diags);
        str_free(&path);
    }
    JsonValue note;
    json_init(&note);
    json_set_object(&note);
    SetStr(&note, "uri", uri);
    JsonValue *arr = json_object_set(&note, SV_LIT("diagnostics"));
    json_set_array(arr);
    for (size_t i = 0; i < diags.len; i++) {
        const MepmlLspDiag *d = &diags.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        RangeOnLine(json_object_set(j, SV_LIT("range")), d->line, d->col_start, d->col_end);
        SetInt(j, "severity", (int)d->severity);
        SetStr(j, "code", V(&d->code));
        SetStr(j, "source", SV_LIT("mepml"));
        SetStr(j, "message", V(&d->message));
        if (sv_eq(V(&d->code), SV_LIT("unused-citation"))) {
            JsonValue *tags = json_object_set(j, SV_LIT("tags"));
            json_set_array(tags);
            json_set_number(json_array_push(tags), 1);  // DiagnosticTag.Unnecessary
        } else if (sv_eq(V(&d->code), SV_LIT("deprecated-directive"))) {
            JsonValue *tags = json_object_set(j, SV_LIT("tags"));
            json_set_array(tags);
            json_set_number(json_array_push(tags), 2);  // DiagnosticTag.Deprecated
        }
    }
    Notify("textDocument/publishDiagnostics", &note);
    mepml_lsp_diags_free(&diags);
    free(lines);
}

/** @brief Answers `textDocument/completion` into `list`. */
static void Completion(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *list) {
    const Request req = ReadRequest(params);
    size_t n = 0;
    StrView *lines = Doc(s, req.uri, &n);
    MepmlLspItems items = {NULL, 0, 0};
    if (IsSheet(req.uri)) {
        mepss_lsp_completions(lines, n, req.line, req.col, &items);
    } else {
        Str path = STR_INIT;
        const MepmlLspOpts opts = OptionsFor(req.uri, &path);
        mepml_lsp_completions(lines, n, req.line, req.col, &opts, &items);
        str_free(&path);
    }
    json_set_object(list);
    SetBool(list, "isIncomplete", false);
    JsonValue *arr = json_object_set(list, SV_LIT("items"));
    json_set_array(arr);
    for (size_t i = 0; i < items.len; i++) {
        const MepmlLspItem *it = &items.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        SetStr(j, "label", V(&it->label));
        SetInt(j, "kind", (int)it->kind);
        SetStr(j, "insertText", V(&it->insert_text));
        SetInt(j, "insertTextFormat", 1);
        if (it->detail.len) SetStr(j, "detail", V(&it->detail));
        if (it->documentation.len) SetStr(j, "documentation", V(&it->documentation));
        char sort_text[32];
        snprintf(sort_text, sizeof sort_text, "%04zu", i);
        SetStr(j, "sortText", sv_from_cstr(sort_text));
        JsonValue *edit = SetObj(j, "textEdit");
        RangeOnLine(json_object_set(edit, SV_LIT("range")), req.line, it->replace_start, it->replace_end);
        SetStr(edit, "newText", V(&it->insert_text));
    }
    mepml_lsp_items_free(&items);
    free(lines);
}

/** @brief Answers `textDocument/hover` into `out` (null when there is nothing to say). */
static void HoverAt(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *out) {
    const Request req = ReadRequest(params);
    size_t n = 0;
    StrView *lines = Doc(s, req.uri, &n);
    MepmlLspHoverResult info;
    mepml_lsp_hover_init(&info);
    if (IsSheet(req.uri)) {
        mepss_lsp_hover(lines, n, req.line, req.col, &info);
    } else {
        Str path = STR_INIT;
        const MepmlLspOpts opts = OptionsFor(req.uri, &path);
        mepml_lsp_hover(lines, n, req.line, req.col, &opts, &info);
        str_free(&path);
    }
    if (info.found) {
        json_set_object(out);
        JsonValue *contents = SetObj(out, "contents");
        SetStr(contents, "kind", SV_LIT("plaintext"));
        SetStr(contents, "value", V(&info.text));
        RangeOnLine(json_object_set(out, SV_LIT("range")), info.line, info.col_start, info.col_end);
    }
    mepml_lsp_hover_free(&info);
    free(lines);
}

/** @brief Answers `textDocument/documentSymbol` with a nested DocumentSymbol tree, into `arr`. */
static void Symbols(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const StrView uri = UriOf(params);
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    MepmlLspSyms syms = {NULL, 0, 0};
    mepml_lsp_symbols(lines, n, &syms);
    JsonValue *nodes = (JsonValue *)calloc(syms.len ? syms.len : 1, sizeof *nodes);
    for (size_t i = syms.len; i-- > 0;) {
        const MepmlLspSym *sym = &syms.items[i];
        JsonValue j;
        json_init(&j);
        json_set_object(&j);
        SetStr(&j, "name", V(&sym->name));
        if (sym->detail.len) SetStr(&j, "detail", V(&sym->detail));
        SetInt(&j, "kind", (int)sym->kind);
        const int end_col = (int)lines[sym->line_end].len;
        RangeLines(json_object_set(&j, SV_LIT("range")), sym->line_start, sym->line_end, end_col);
        RangeOnLine(json_object_set(&j, SV_LIT("selectionRange")), sym->sel_line, sym->sel_col_start, sym->sel_col_end);
        if (nodes[i].type != JSON_NULL) json_copy(json_object_set(&j, SV_LIT("children")), &nodes[i]);
        if (sym->parent >= 0 && (size_t)sym->parent < syms.len) {
            JsonValue *slot = json_array_push(&nodes[sym->parent]);
            *slot = j;
        } else {
            json_free(&nodes[i]);
            nodes[i] = j;
        }
    }
    json_set_array(arr);
    for (size_t i = 0; i < syms.len; i++) {
        if (syms.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            JsonValue *slot = json_array_push(arr);
            json_copy(slot, &nodes[i]);
        }
    }
    for (size_t i = 0; i < syms.len; i++) json_free(&nodes[i]);
    free(nodes);
    mepml_lsp_syms_free(&syms);
    free(lines);
}

/** @brief Answers `textDocument/foldingRange` into `arr`. */
static void Folds(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const StrView uri = UriOf(params);
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    MepmlLspFoldList folds = {NULL, 0, 0};
    mepml_lsp_folds(lines, n, &folds);
    json_set_array(arr);
    for (size_t i = 0; i < folds.len; i++) {
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        SetInt(j, "startLine", folds.items[i].start_line);
        SetInt(j, "endLine", folds.items[i].end_line);
        if (folds.items[i].kind[0] != '\0') SetStr(j, "kind", sv_from_cstr(folds.items[i].kind));
    }
    free(folds.items);
    free(lines);
}

/** @brief Answers `textDocument/definition` into `out` (null when nothing is found). */
static void Definition(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *out) {
    const Request req = ReadRequest(params);
    size_t n = 0;
    StrView *lines = Doc(s, req.uri, &n);
    Str path = STR_INIT;
    const MepmlLspOpts opts = OptionsFor(req.uri, &path);
    MepmlLspLoc loc;
    mepml_lsp_loc_init(&loc);
    mepml_lsp_definition(lines, n, req.line, req.col, &opts, &loc);
    if (loc.found) {
        json_set_object(out);
        if (loc.path.len == 0) {
            SetStr(out, "uri", req.uri);
        } else {
            Str target = str_from(SV_LIT("file://"));
            PercentEncodePath(V(&loc.path), &target);
            SetStr(out, "uri", V(&target));
            str_free(&target);
        }
        RangeOnLine(json_object_set(out, SV_LIT("range")), loc.line, loc.col_start, loc.col_end);
    }
    mepml_lsp_loc_free(&loc);
    str_free(&path);
    free(lines);
}

/** @brief The references under the request's position. */
static void RefsAt(const MepmlLanguageServer *s, const Request *req, MepmlLspRefSet *refs) {
    size_t n = 0;
    StrView *lines = Doc(s, req->uri, &n);
    Str path = STR_INIT;
    const MepmlLspOpts opts = OptionsFor(req->uri, &path);
    mepml_lsp_references(lines, n, req->line, req->col, &opts, refs);
    str_free(&path);
    free(lines);
}

/** @brief Answers `textDocument/references` into `arr`. */
static void References(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const Request req = ReadRequest(params);
    MepmlLspRefSet refs;
    mepml_lsp_ref_set_init(&refs);
    RefsAt(s, &req, &refs);
    const JsonValue *context = Get(params, "context");
    const bool include_decl = context->type != JSON_OBJECT || AsBool(Get(context, "includeDeclaration"));
    json_set_array(arr);
    for (size_t i = 0; i < refs.refs.len; i++) {
        const MepmlLspRef *r = &refs.refs.items[i];
        if (r->is_definition && !include_decl) continue;
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        SetStr(j, "uri", req.uri);
        RangeOnLine(json_object_set(j, SV_LIT("range")), r->line, r->col_start, r->col_end);
    }
    mepml_lsp_ref_set_free(&refs);
}

/** @brief Answers `textDocument/documentHighlight` into `arr`. */
static void Highlights(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const Request req = ReadRequest(params);
    MepmlLspRefSet refs;
    mepml_lsp_ref_set_init(&refs);
    RefsAt(s, &req, &refs);
    json_set_array(arr);
    for (size_t i = 0; i < refs.refs.len; i++) {
        const MepmlLspRef *r = &refs.refs.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        RangeOnLine(json_object_set(j, SV_LIT("range")), r->line, r->col_start, r->col_end);
        SetInt(j, "kind", r->is_definition ? 3 : 2);  // Write (the definition) / Read
    }
    mepml_lsp_ref_set_free(&refs);
}

/** @brief Answers `textDocument/prepareRename` into `out`: the range under the cursor, or null where nothing can be renamed. */
static void PrepareRename(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *out) {
    const Request req = ReadRequest(params);
    MepmlLspRefSet refs;
    mepml_lsp_ref_set_init(&refs);
    RefsAt(s, &req, &refs);
    if (refs.found && refs.rename_blocked_reason.len == 0 && refs.refs.len > 0) {
        const MepmlLspRef *pick = &refs.refs.items[0];
        for (size_t i = 0; i < refs.refs.len; i++) {
            const MepmlLspRef *r = &refs.refs.items[i];
            if (r->line == req.line && r->col_start <= req.col && req.col <= r->col_end) {
                pick = r;
                break;
            }
        }
        RangeOnLine(out, pick->line, pick->col_start, pick->col_end);
    }
    mepml_lsp_ref_set_free(&refs);
}

/** @brief Answers `textDocument/rename` with a single-file WorkspaceEdit. */
static void Rename(const MepmlLanguageServer *s, const JsonValue *id, const JsonValue *params) {
    const Request req = ReadRequest(params);
    size_t n = 0;
    StrView *lines = Doc(s, req.uri, &n);
    Str path = STR_INIT;
    const MepmlLspOpts opts = OptionsFor(req.uri, &path);
    Str error = STR_INIT;
    MepmlLspEdits edits = {NULL, 0, 0};
    mepml_lsp_rename(lines, n, req.line, req.col, AsString(Get(params, "newName")), &opts, &error, &edits);
    if (edits.len == 0) {
        ReplyError(id, -32803, error.len == 0 ? SV_LIT("Nothing to rename here") : V(&error));
    } else {
        JsonValue edit;
        json_init(&edit);
        json_set_object(&edit);
        JsonValue *changes = SetObj(&edit, "changes");
        JsonValue *arr = json_object_set(changes, req.uri);
        json_set_array(arr);
        for (size_t i = 0; i < edits.len; i++) EditJson(json_array_push(arr), &edits.items[i]);
        Reply(id, &edit);
        json_free(&edit);
    }
    mepml_lsp_edits_free(&edits);
    str_free(&error);
    str_free(&path);
    free(lines);
}

/** @brief Answers `textDocument/codeAction` for the request range's first line, into `arr`. */
static void CodeActions(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const StrView uri = UriOf(params);
    const int line = AsInt(Get(Get(Get(params, "range"), "start"), "line"));
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    Str path = STR_INIT;
    const MepmlLspOpts opts = OptionsFor(uri, &path);
    MepmlLspActions acts = {NULL, 0, 0};
    mepml_lsp_code_actions(lines, n, line, &opts, &acts);
    json_set_array(arr);
    for (size_t i = 0; i < acts.len; i++) {
        const MepmlLspAction *a = &acts.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        SetStr(j, "title", V(&a->title));
        SetStr(j, "kind", sv_from_cstr(a->kind));
        JsonValue *wedit = SetObj(j, "edit");
        JsonValue *changes = SetObj(wedit, "changes");
        JsonValue *edits = json_object_set(changes, uri);
        json_set_array(edits);
        for (size_t k = 0; k < a->edits.len; k++) EditJson(json_array_push(edits), &a->edits.items[k]);
    }
    mepml_lsp_actions_free(&acts);
    str_free(&path);
    free(lines);
}

/** @brief Answers `textDocument/formatting` (and rangeFormatting, which formats the whole document: tables only), into `arr`. */
static void Format(const MepmlLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const StrView uri = UriOf(params);
    size_t n = 0;
    StrView *lines = Doc(s, uri, &n);
    MepmlLspEdits edits = {NULL, 0, 0};
    mepml_lsp_format(lines, n, &edits);
    json_set_array(arr);
    for (size_t i = 0; i < edits.len; i++) EditJson(json_array_push(arr), &edits.items[i]);
    mepml_lsp_edits_free(&edits);
    free(lines);
}

static bool Is(StrView method, const char *name) { return sv_eq(method, sv_from_cstr(name)); }

static int CmpKeys(const void *a, const void *b, void *ctx) {
    const StrMap *m = (const StrMap *)ctx;
    return sv_cmp(strmap_key_at(m, *(const size_t *)a), strmap_key_at(m, *(const size_t *)b));
}

/** @brief Feeds one complete JSON-RPC message body to the server. */
static void HandleMessage(void *ctx, StrView body) {
    MepmlLanguageServer *s = (MepmlLanguageServer *)ctx;
    JsonValue msg;
    json_init(&msg);
    if (!json_parse(body, &msg)) return;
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
    } else if (Is(method, "initialized") || Is(method, "workspace/didChangeConfiguration") || Is(method, "$/setTrace")) {
        // Nothing to do.
    } else if (Is(method, "textDocument/didSave")) {
        // A saved file may be one another document @imports, and the
        // saved document's own files may have appeared: re-lint all, in
        // the order of their URIs.
        const size_t count = strmap_len(&s->docs);
        size_t *order = (size_t *)malloc((count ? count : 1) * sizeof *order);
        for (size_t i = 0; i < count; i++) order[i] = i;
        sort_stable(order, count, sizeof *order, CmpKeys, &s->docs);
        StrList uris = STRLIST_INIT;
        for (size_t i = 0; i < count; i++) strlist_push(&uris, strmap_key_at(&s->docs, order[i]));
        free(order);
        for (size_t i = 0; i < uris.len; i++) Publish(s, V(&uris.items[i]));
        strlist_free(&uris);
    } else if (Is(method, "textDocument/didOpen")) {
        const StrView uri = UriOf(params);
        StoreDoc(s, uri, AsString(Get(Get(params, "textDocument"), "text")));
        Publish(s, uri);
    } else if (Is(method, "textDocument/didChange")) {
        const StrView uri = UriOf(params);
        const JsonValue *changes = Get(params, "contentChanges");
        if (changes->type == JSON_ARRAY && changes->len > 0) StoreDoc(s, uri, AsString(Get(&changes->items[changes->len - 1], "text")));
        Publish(s, uri);
    } else if (Is(method, "textDocument/didClose")) {
        const StrView uri = UriOf(params);
        JsonValue note;
        json_init(&note);
        json_set_object(&note);
        SetStr(&note, "uri", uri);
        json_set_array(json_object_set(&note, SV_LIT("diagnostics")));
        StrList old_lines;
        if (strmap_remove(&s->docs, uri, &old_lines)) strlist_free(&old_lines);
        Notify("textDocument/publishDiagnostics", &note);
    } else if (!is_request) {
        // An unknown notification is not an error.
    } else if (IsSheet(UriOf(params)) && !Is(method, "textDocument/completion") && !Is(method, "textDocument/hover") &&
               !Is(method, "completionItem/resolve")) {
        // A style sheet (.mepss): completion and hover of its own, and
        // nothing a mepml document's structure is needed for.
        Reply(id, &result);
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
    } else if (Is(method, "textDocument/references")) {
        References(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/documentHighlight")) {
        Highlights(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/prepareRename")) {
        PrepareRename(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/rename")) {
        Rename(s, id, params);
    } else if (Is(method, "textDocument/codeAction")) {
        CodeActions(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "textDocument/formatting") || Is(method, "textDocument/rangeFormatting")) {
        Format(s, params, &result);
        Reply(id, &result);
    } else if (Is(method, "completionItem/resolve")) {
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
 * @brief Runs the mepml language server's stdio read loop until the client sends `exit` (or closes the stream).
 * @return the exit status LSP asks for: 0 after a `shutdown`/`exit` handshake, 1 otherwise
 */
int main(void) {
#if defined(_WIN32)
    // Without this the CRT translates '\n' to "\r\n" on the way out,
    // which corrupts every Content-Length byte count.
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    MepmlLanguageServer server;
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
