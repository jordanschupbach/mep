// Maxima language server transport over Content-Length framed JSON-RPC.
// The standalone process answers requests through the C analysis APIs.
//
// Standalone on purpose, rather than a set of Lua callbacks inside mep,
// for the reasons org_lsp_server.c gives: it is the shape every other
// entry in mep.lsp_servers already has, a pathological document costs a
// subprocess rather than the editor, and a `.mac` file edited in any
// other LSP client gets the same diagnostics.
//
// Two things make this server unusual among Maxima tooling, and both are
// deliberate:
//   - It never starts Maxima. No image to load, no package to install,
//     nothing to keep alive -- which means it answers on a machine with
//     no Maxima at all, and answers immediately rather than after a Lisp
//     image boots.
//   - It never evaluates the document. Every answer is a property of the
//     source text, so opening a `.mac` file cannot run it -- which for a
//     language whose files routinely end in `kill(all)` and a batch of
//     numerical work is not a small thing. The source analysis is described in
//     maxima_lsp_diagnostics.h.
//
// Deliberately single-threaded and synchronous: every request is a parse
// plus a walk over one in-memory document, microseconds for anything a
// person edits by hand. Transport is Content-Length framing via
// rpc_framing.h, full text sync, and `positionEncoding: "utf-8"` -- byte
// columns, which is what mep's own client reads and what the analysis
// half produces.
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
#include "maxima_lsp_diagnostics.h"
#include "maxima_lsp_folds.h"
#include "maxima_lsp_navigation.h"
#include "maxima_lsp_presentation.h"
#include "maxima_lsp_signature.h"
#include "maxima_lsp_vocab.h"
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

static Str DocumentDirectory(StrView uri) {
    Str path = STR_INIT;
    UriToPath(uri, &path);
    Str dir = STR_INIT;
    if (path.len && path.ptr[0] == '/') str_set(&dir, ParentPath(V(&path)));
    str_free(&path);
    return dir;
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

static void RangeOf(JsonValue *out, MxLexRange range) {
    json_set_object(out);
    Position(json_object_set(out, SV_LIT("start")), range.line, range.col);
    Position(json_object_set(out, SV_LIT("end")), range.end_line, range.end_col);
}

// --- Server -----------------------------------------------------------

typedef struct MaximaLanguageServer {
    StrMap docs;  // uri -> StrList of lines
    bool running;
    bool shutting_down;
    int exit_code;
} MaximaLanguageServer;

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
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_array(triggers);
    static const char *const completion_triggers[] = {"%", "?", "(", ",", "["};
    for (size_t i = 0; i < sizeof(completion_triggers) / sizeof(completion_triggers[0]); ++i)
        json_set_string(json_array_push(triggers), sv_from_cstr(completion_triggers[i]));

    JsonValue *signature = SetObj(caps, "signatureHelpProvider");
    JsonValue *signature_triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_array(signature_triggers);
    json_set_string(json_array_push(signature_triggers), SV_LIT("("));
    json_set_string(json_array_push(signature_triggers), SV_LIT(","));

    SetBool(caps, "hoverProvider", true);
    SetBool(caps, "documentSymbolProvider", true);
    SetBool(caps, "foldingRangeProvider", true);
    SetBool(caps, "definitionProvider", true);
    SetBool(caps, "referencesProvider", true);
    SetBool(caps, "documentHighlightProvider", true);

    JsonValue *info = SetObj(result, "serverInfo");
    SetStr(info, "name", SV_LIT("mep-maxima-lsp"));
    SetStr(info, "version", SV_LIT("1"));
}

/** @brief A tracked document's lines as views (free() them), or one empty line when the URI is unknown. */
static StrView *Doc(const MaximaLanguageServer *s, StrView uri, size_t *n) {
    const StrList *lines = strmap_get(&s->docs, uri);
    if (!lines) {
        StrView *one = xmalloc(sizeof *one);
        one[0] = sv_make("", 0);
        *n = 1;
        return one;
    }
    *n = lines->len;
    StrView *v = xcalloc(lines->len, sizeof *v);
    for (size_t i = 0; i < lines->len; i++) v[i] = V(&lines->items[i]);
    return v;
}

/** @brief Replaces the stored text of `uri`. */
static void StoreDoc(MaximaLanguageServer *s, StrView uri, StrView text) {
    bool added = false;
    StrList *lines = strmap_put(&s->docs, uri, &added);
    if (!added) strlist_free(lines);
    memset(lines, 0, sizeof *lines);
    SplitLines(text, lines);
}

static StrView UriOf(const JsonValue *params) { return AsString(Get(Get(params, "textDocument"), "uri")); }


static int LineOf(const JsonValue *params) { return AsInt(Get(Get(params, "position"), "line")); }
static int ColOf(const JsonValue *params) { return AsInt(Get(Get(params, "position"), "character")); }

static void Publish(const MaximaLanguageServer *s, StrView uri) {
    size_t n;
    StrView *lines = Doc(s, uri, &n);
    Str dir = DocumentDirectory(uri);
    MxDocument doc = {0};
    MxLspIndex index;
    mx_parse_document(lines, n, &doc);
    mx_lsp_index_init(&index);
    mx_lsp_diagnose(&doc, V(&dir), &index);

    JsonValue note;
    json_init(&note);
    json_set_object(&note);
    SetStr(&note, "uri", uri);
    JsonValue *diagnostics = json_object_set(&note, SV_LIT("diagnostics"));
    json_set_array(diagnostics);
    for (size_t i = 0; i < index.diagnostics.len; ++i) {
        const MxLspIndexDiagnostic *d = &index.diagnostics.items[i];
        JsonValue *entry = json_array_push(diagnostics);
        json_set_object(entry);
        RangeOf(json_object_set(entry, SV_LIT("range")), d->range);
        SetInt(entry, "severity", (int)d->severity);
        SetStr(entry, "code", d->code);
        SetStr(entry, "source", SV_LIT("maxima"));
        SetStr(entry, "message", d->message);
    }
    Notify("textDocument/publishDiagnostics", &note);
    mx_lsp_index_free(&index);
    mx_document_free(&doc);
    str_free(&dir);
    free(lines);
}

static void Completion(const MaximaLanguageServer *s, const JsonValue *params, JsonValue *out) {
    size_t n;
    StrView *lines = Doc(s, UriOf(params), &n);
    const int line = LineOf(params);
    MxLspCompletions result = mx_lsp_completions(lines, n, line, ColOf(params));
    free(lines);
    json_set_object(out);
    SetBool(out, "isIncomplete", false);
    JsonValue *items = json_object_set(out, SV_LIT("items"));
    json_set_array(items);
    for (size_t i = 0; i < result.items.len; ++i) {
        const MxLspCompletion *item = &result.items.items[i];
        JsonValue *entry = json_array_push(items);
        json_set_object(entry);
        SetStr(entry, "label", item->label);
        SetInt(entry, "kind", (int)item->kind);
        SetStr(entry, "insertText", item->label);
        SetInt(entry, "insertTextFormat", 1);
        if (item->detail.len) SetStr(entry, "detail", item->detail);
        if (item->documentation.len) SetStr(entry, "documentation", item->documentation);
        char order[32];
        snprintf(order, sizeof(order), "%04zu", i);
        SetStr(entry, "sortText", sv_from_cstr(order));
        JsonValue *edit = SetObj(entry, "textEdit");
        RangeOnLine(json_object_set(edit, SV_LIT("range")), line, result.replace_start, result.replace_end);
        SetStr(edit, "newText", item->label);
    }
    mx_lsp_completions_free(&result);
}

static void HoverAt(const MaximaLanguageServer *s, const JsonValue *params, JsonValue *out) {
    size_t n;
    StrView *lines = Doc(s, UriOf(params), &n);
    MxLspHover hover = mx_lsp_hover(lines, n, LineOf(params), ColOf(params));
    free(lines);
    if (hover.found) {
        json_set_object(out);
        JsonValue *contents = SetObj(out, "contents");
        SetStr(contents, "kind", SV_LIT("plaintext"));
        SetStr(contents, "value", V(&hover.text));
        RangeOf(json_object_set(out, SV_LIT("range")), hover.range);
    }
    str_free(&hover.text);
}

static void Symbols(const MaximaLanguageServer *s, const JsonValue *params, JsonValue *out) {
    size_t n;
    StrView *lines = Doc(s, UriOf(params), &n);
    MxLspSymbols symbols = mx_lsp_symbols(lines, n);
    JsonValue *nodes = xcalloc(symbols.items.len, sizeof(*nodes));
    // Build leaves before their parents, keeping the existing child order.
    for (size_t i = symbols.items.len; i > 0; --i) {
        const size_t index = i - 1;
        const MxLspSymbol *symbol = &symbols.items.items[index];
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        SetStr(&entry, "name", symbol->name);
        if (symbol->detail.len) SetStr(&entry, "detail", symbol->detail);
        SetInt(&entry, "kind", (int)symbol->kind);
        const size_t end_line = (size_t)symbol->range.end_line < n ? (size_t)symbol->range.end_line : n - 1;
        RangeOf(json_object_set(&entry, SV_LIT("range")),
                (MxLexRange){symbol->range.line, 0, (int)end_line, (int)lines[end_line].len});
        RangeOf(json_object_set(&entry, SV_LIT("selectionRange")), symbol->selection);
        if (nodes[index].type != JSON_NULL) SetMove(&entry, "children", &nodes[index]);
        if (symbol->parent >= 0 && (size_t)symbol->parent < symbols.items.len) {
            JsonValue *children = &nodes[symbol->parent];
            if (children->type == JSON_NULL) json_set_array(children);
            *json_array_push(children) = entry;
        } else {
            nodes[index] = entry;
        }
    }

    json_set_array(out);
    for (size_t i = 0; i < symbols.items.len; ++i) {
        if (symbols.items.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(out) = nodes[i];
            json_init(&nodes[i]);
        }
        json_free(&nodes[i]);
    }
    free(nodes);
    mx_lsp_symbols_free(&symbols);
    free(lines);
}

static void Folds(const MaximaLanguageServer *s, const JsonValue *params, JsonValue *out) {
    size_t n;
    StrView *lines = Doc(s, UriOf(params), &n);
    MxDocument doc = {0};
    mx_parse_document(lines, n, &doc);
    MxLspFolds folds = mx_lsp_folds(&doc);
    json_set_array(out);
    for (size_t i = 0; i < folds.len; ++i) {
        const MxLspFold *fold = &folds.items[i];
        JsonValue *entry = json_array_push(out);
        json_set_object(entry);
        SetInt(entry, "startLine", fold->start_line);
        SetInt(entry, "endLine", fold->end_line);
        if (fold->comment) SetStr(entry, "kind", SV_LIT("comment"));
    }
    mx_lsp_folds_free(&folds);
    mx_document_free(&doc);
    free(lines);
}

static void Definition(const MaximaLanguageServer *s, const JsonValue *params, JsonValue *out) {
    const StrView uri = UriOf(params);
    size_t n;
    StrView *lines = Doc(s, uri, &n);
    Str dir = DocumentDirectory(uri);
    MxLspLocation location = mx_lsp_definition(lines, n, LineOf(params), ColOf(params), V(&dir));
    if (location.found) {
        json_set_object(out);
        Str target = STR_INIT;
        if (location.path.len) {
            str_append_cstr(&target, "file://");
            PercentEncodePath(V(&location.path), &target);
        }
        SetStr(out, "uri", target.len ? V(&target) : uri);
        RangeOf(json_object_set(out, SV_LIT("range")), location.range);
        str_free(&target);
    }
    str_free(&location.path);
    str_free(&dir);
    free(lines);
}

static void Occurrences(const MaximaLanguageServer *s, const JsonValue *params, JsonValue *out, bool highlight) {
    const StrView uri = UriOf(params);
    size_t n;
    StrView *lines = Doc(s, uri, &n);
    MxLspReferences refs = mx_lsp_references(lines, n, LineOf(params), ColOf(params));
    free(lines);
    const JsonValue *context = json_object_get(params, SV_LIT("context"));
    const JsonValue *include = Get(context, "includeDeclaration");
    const bool include_declaration = !context || (include->type == JSON_BOOL && include->boolean);
    json_set_array(out);
    for (size_t i = 0; i < refs.len; ++i) {
        const MxLspReference *ref = &refs.items[i];
        if (!highlight && ref->is_definition && !include_declaration) continue;
        JsonValue *entry = json_array_push(out);
        json_set_object(entry);
        RangeOf(json_object_set(entry, SV_LIT("range")), ref->range);
        if (highlight) SetInt(entry, "kind", ref->is_write ? 3 : 2);
        else SetStr(entry, "uri", uri);
    }
    mx_lsp_references_free(&refs);
}

static void AddParameter(JsonValue *params, StrView label) {
    JsonValue *parameter = json_array_push(params);
    json_set_object(parameter);
    SetStr(parameter, "label", label);
}

static JsonValue *AddSignature(JsonValue *signatures, StrView label) {
    JsonValue *entry = json_array_push(signatures);
    json_set_object(entry);
    SetStr(entry, "label", label);
    json_set_array(json_object_set(entry, SV_LIT("parameters")));
    return entry;
}

static void SignatureHelp(const MaximaLanguageServer *s, const JsonValue *params, JsonValue *out) {
    size_t n;
    StrView *lines = Doc(s, UriOf(params), &n);
    MxLspSignature sig = mx_lsp_signature_help(lines, n, LineOf(params), ColOf(params));
    free(lines);
    if (sig.found) {
        json_set_object(out);
        SetInt(out, "activeSignature", 0);
        if (sig.active_param >= 0) SetInt(out, "activeParameter", sig.active_param);
        JsonValue *signatures = json_object_set(out, SV_LIT("signatures"));
        json_set_array(signatures);
        JsonValue *entry = AddSignature(signatures, V(&sig.label));
        if (sig.documentation.len) SetStr(entry, "documentation", V(&sig.documentation));
        if (sig.active_param >= 0) SetInt(entry, "activeParameter", sig.active_param);
        JsonValue *parameters = json_object_set(entry, SV_LIT("parameters"));
        for (size_t i = 0; i < sig.params.len; ++i) AddParameter(parameters, sig.params.items[i]);
        for (size_t i = 0; i < sig.alternatives.len; ++i) {
            const StrView label = sig.alternatives.items[i];
            entry = AddSignature(signatures, label);
            parameters = json_object_set(entry, SV_LIT("parameters"));
            StrView rest = maxima_lsp_signature_body(label), param;
            while (maxima_lsp_next_parameter(&rest, &param)) AddParameter(parameters, param);
        }
    }
    mx_lsp_signature_free(&sig);
}


static bool Is(StrView method, const char *name) { return sv_eq(method, sv_from_cstr(name)); }

/** @brief Feeds one complete JSON-RPC message body to the server. */
static void HandleMessage(void *ctx, StrView body) {
    MaximaLanguageServer *s = ctx;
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
    } else if (Is(method, "textDocument/references")) {
        Occurrences(s, params, &result, false);
        Reply(id, &result);
    } else if (Is(method, "textDocument/documentHighlight")) {
        Occurrences(s, params, &result, true);
        Reply(id, &result);
    } else if (Is(method, "textDocument/signatureHelp")) {
        SignatureHelp(s, params, &result);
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
 * @brief Runs the Maxima language server's stdio read loop until the client sends `exit` (or closes the stream).
 * @return the exit status LSP asks for: 0 after a `shutdown`/`exit` handshake, 1 otherwise
 */
int main(void) {
#if defined(_WIN32)
    // Without this the CRT translates '\n' to "\r\n" on the way out,
    // which corrupts every Content-Length byte count.
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    MaximaLanguageServer server;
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
    for (size_t i = 0; i < strmap_len(&server.docs); i++) strlist_free(strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    str_free(&buffer);
    return server.exit_code;
}
