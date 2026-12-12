// `mep-js-lsp`: the wire half of mep's own JavaScript language server, and
// a command-line linter. Speaks LSP over stdio; every answer comes from
// js_lsp.h's pure analysis functions.
//
//   mep-js-lsp                    the language server on stdio
//   mep-js-lsp --lint FILE...     diagnostics as path:line:col: severity: message [code];
//                                    exit 1 on any error or warning ('-' reads stdin)
//   mep-js-lsp --dts-doc FILE.d.ts [NAME]
//                                 the hover FILE gives NAME (Class.member, ns.fn), as markdown
//
// Single-threaded and synchronous; Content-Length framing via
// rpc_framing.h, full text sync. Positions are UTF-8 byte columns
// (`positionEncoding: "utf-8"`, what mep's client speaks) unless the client
// lists `general.positionEncodings` without "utf-8" -- then UTF-16, LSP's
// default, converted line by line here. The dialect (module/script, JSX,
// TypeScript) comes from the document's file extension.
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
#include "base/mem.h"
#include "js_format.h"
#include "js_lsp.h"
#include "js_lsp_dts.h"
#include "json.h"
#include "rpc_framing.h"

static StrView V(const Str *s) { return str_view(s); }

/** @brief The filesystem path of a `file://` URI (percent-decoded), "" for any other scheme. */
static void uri_to_path(StrView uri, Str *out) {
    str_clear(out);
    if (!sv_starts_with(uri, SV_LIT("file://"))) return;
    for (size_t i = 7; i < uri.len; i++) {
        if (uri.ptr[i] == '%' && i + 2 < uri.len && isxdigit((unsigned char)uri.ptr[i + 1]) &&
            isxdigit((unsigned char)uri.ptr[i + 2])) {
            const char hex[3] = {uri.ptr[i + 1], uri.ptr[i + 2], '\0'};
            str_push(out, (char)strtol(hex, NULL, 16));
            i += 2;
        } else {
            str_push(out, uri.ptr[i]);
        }
    }
#if defined(_WIN32)
    if (out->len > 2 && out->ptr[0] == '/' && out->ptr[2] == ':') str_erase(out, 0, 1);  // file:///C:/x
#endif
}

static void split_lines(StrView text, StrList *lines) {
    size_t start = 0;
    for (size_t i = 0; i <= text.len; i++) {
        if (i < text.len && text.ptr[i] != '\n') continue;
        StrView cur = sv_sub(text, start, i - start);
        if (cur.len && cur.ptr[cur.len - 1] == '\r') cur.len--;
        strlist_push(lines, cur);
        start = i + 1;
    }
}

/** @brief The file's bytes; false when it cannot be opened (an unreadable directory opens, and reads as ""). */
static bool read_file(const char *path, Str *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[65536];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(out, buf, got);
    fclose(f);
    return true;
}

// The lines as views (valid while `lines` is), for js_lsp_analyze; free() them.
static StrView *line_views(const StrList *lines) {
    StrView *v = xmalloc((lines->len ? lines->len : 1) * sizeof *v);
    for (size_t i = 0; i < lines->len; i++) v[i] = V(&lines->items[i]);
    return v;
}

// UTF-16 <-> UTF-8 columns on one line.
static size_t utf8_len(unsigned char c) {
    return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
}

static int byte_column(StrView line, int u16) {
    int units = 0;
    size_t i = 0;
    while (i < line.len && units < u16) {
        const size_t len = utf8_len((unsigned char)line.ptr[i]);
        units += len == 4 ? 2 : 1;
        i += len;
    }
    return (int)(i < line.len ? i : line.len);
}

static int u16_column(StrView line, int bytes) {
    int units = 0;
    size_t i = 0;
    const size_t want = (size_t)(bytes > 0 ? bytes : 0);
    const size_t end = line.len < want ? line.len : want;
    while (i < end) {
        const size_t len = utf8_len((unsigned char)line.ptr[i]);
        units += len == 4 ? 2 : 1;
        i += len;
    }
    return units;
}

// The conversion state for the message being answered: the document's lines, and whether the
// client counts in UTF-16.
static bool g_utf16 = false;
static const StrList *g_lines = NULL;

static int out_column(int line, int col) {
    if (!g_utf16 || !g_lines || line < 0 || (size_t)line >= g_lines->len) return col;
    return u16_column(V(&g_lines->items[line]), col);
}

static int in_column(int line, int col) {
    if (!g_utf16 || !g_lines || line < 0 || (size_t)line >= g_lines->len) return col;
    return byte_column(V(&g_lines->items[line]), col);
}

// --- JSON shorthands --------------------------------------------------

static const JsonValue *get(const JsonValue *v, const char *key) {
    static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};
    const JsonValue *got = v ? json_object_get(v, sv_from_cstr(key)) : NULL;
    return got ? got : &kNull;
}

static StrView as_string(const JsonValue *v) { return v->type == JSON_STRING ? V(&v->string) : sv_make("", 0); }

/**
 * @brief A JSON number truncated to an int, 0 when it is not a number.
 *
 * Json::as_int's static_cast<int>, which is undefined behaviour for a
 * number outside int's range; such a number is INT_MIN here, what x86's
 * conversion produced -- an invalid position either way.
 */
static int as_int(const JsonValue *v) {
    if (v->type != JSON_NUMBER) return 0;
    const double d = v->number;
    if (!(d > (double)INT_MIN - 1.0 && d < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)d;
}

static bool as_bool(const JsonValue *v) { return v->type == JSON_BOOL ? v->boolean : false; }

static void set_int(JsonValue *obj, const char *key, int v) { json_set_number(json_object_set(obj, sv_from_cstr(key)), v); }
static void set_str(JsonValue *obj, const char *key, StrView v) { json_set_string(json_object_set(obj, sv_from_cstr(key)), v); }
static void set_bool(JsonValue *obj, const char *key, bool v) { json_set_bool(json_object_set(obj, sv_from_cstr(key)), v); }
static JsonValue *set_obj(JsonValue *obj, const char *key) {
    JsonValue *v = json_object_set(obj, sv_from_cstr(key));
    json_set_object(v);
    return v;
}
static JsonValue *set_arr(JsonValue *obj, const char *key) {
    JsonValue *v = json_object_set(obj, sv_from_cstr(key));
    json_set_array(v);
    return v;
}
/** @brief Moves `*value` into member `key` of `obj` (leaving `*value` null). */
static void set_move(JsonValue *obj, const char *key, JsonValue *value) {
    JsonValue *slot = json_object_set(obj, sv_from_cstr(key));
    json_free(slot);
    *slot = *value;
    json_init(value);
}
/** @brief Moves `*value` onto the end of array `arr` (leaving `*value` null). */
static void push_move(JsonValue *arr, JsonValue *value) {
    JsonValue *slot = json_array_push(arr);
    json_free(slot);
    *slot = *value;
    json_init(value);
}

static void position(JsonValue *p, int line, int character) {
    json_set_object(p);
    set_int(p, "line", line);
    set_int(p, "character", out_column(line, character));
}

static void range_of(JsonValue *r, const JsLspRange *range) {
    json_set_object(r);
    position(json_object_set(r, SV_LIT("start")), range->line, range->col);
    position(json_object_set(r, SV_LIT("end")), range->end_line, range->end_col);
}

static void edits_json(JsonValue *arr, const JsLspEditArray *edits) {
    json_set_array(arr);
    for (size_t i = 0; i < edits->len; i++) {
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        range_of(json_object_set(j, SV_LIT("range")), &edits->items[i].range);
        set_str(j, "newText", V(&edits->items[i].new_text));
    }
}

// Formatting: mep's JavaScript formatter (js_format.h, a port of Prettier),
// as one edit over the lines that change.
//
// The dialect comes from the document's URI (.ts/.mts/.cts TypeScript, .d.ts a declaration file,
// .tsx TypeScript + JSX, anything else JavaScript + JSX). Of the request's FormattingOptions only
// insertSpaces: false (tabs) is taken. tabSize is not: mep (like most clients) sends one fixed
// value for every language, and Prettier's width is 2 unless a project says otherwise.
// Appends the edits; `*error` set (non-empty) when the text does not format.
static void format_document(const StrList *lines, StrView uri, const JsonValue *options, JsLspEditArray *edits,
                            Str *error) {
    Str text = STR_INIT;
    for (size_t i = 0; i < lines->len; i++) {
        if (i) str_push(&text, '\n');
        str_append(&text, V(&lines->items[i]));
    }
    JsFormatOptions o;
    js_format_options_init(&o);
    js_format_set_dialect_for_path(&o, uri);
    const JsonValue *insert_spaces = get(options, "insertSpaces");
    if (insert_spaces->type == JSON_BOOL) o.use_tabs = !insert_spaces->boolean;
    JsFormatResult r;
    js_format(&r, V(&text), &o);
    if (!r.ok) {
        str_clear(error);
        if (r.error_line > 0) str_appendf(error, "line %d: ", r.error_line);
        str_append(error, V(&r.error));
        js_format_result_free(&r);
        str_free(&text);
        return;
    }
    // The formatter ends the file with a newline; the lines carry one only
    // as an empty last line.
    Str out = str_from(V(&r.text));
    js_format_result_free(&r);
    if (out.len && out.ptr[out.len - 1] == '\n' && (text.len == 0 || text.ptr[text.len - 1] != '\n'))
        str_truncate(&out, out.len - 1);
    if (sv_eq(V(&out), V(&text))) {
        str_free(&out);
        str_free(&text);
        return;
    }
    StrList b = STRLIST_INIT;
    split_lines(V(&out), &b);  // '\n'-separated (a '\r' before one is kept, as std::string::find left it)
    str_free(&out);
    str_free(&text);
    size_t pre = 0;
    while (pre < lines->len && pre < b.len && sv_eq(V(&lines->items[pre]), V(&b.items[pre]))) pre++;
    size_t suf = 0;
    while (suf < lines->len - pre && suf < b.len - pre &&
           sv_eq(V(&lines->items[lines->len - 1 - suf]), V(&b.items[b.len - 1 - suf])))
        suf++;
    JsLspEdit e;
    memset(&e, 0, sizeof e);
    e.range.line = (int)pre;
    const size_t a_end = lines->len - suf;
    const size_t b_end = b.len - suf;
    if (a_end < lines->len) {
        e.range.end_line = (int)a_end;
        for (size_t k = pre; k < b_end; k++) {
            str_append(&e.new_text, V(&b.items[k]));
            str_push(&e.new_text, '\n');
        }
    } else {
        // The change reaches the last line: replace up to its end.
        e.range.end_line = (int)lines->len - 1;
        e.range.end_col = (int)lines->items[lines->len - 1].len;
        for (size_t k = pre; k < b_end; k++) {
            if (k > pre) str_push(&e.new_text, '\n');
            str_append(&e.new_text, V(&b.items[k]));
        }
        if (pre > 0 && pre == lines->len && b_end > pre) {
            e.range.line = (int)pre - 1;
            e.range.col = (int)lines->items[pre - 1].len;
            str_insert(&e.new_text, 0, SV_LIT("\n"));
        }
    }
    array_push(edits, e);
    strlist_free(&b);
}

// --- Server -----------------------------------------------------------

typedef struct OpenDoc {
    StrList lines;
    JsLspDoc *analysis;
} OpenDoc;

typedef struct JsLanguageServer {
    StrMap docs;  // uri -> OpenDoc
    bool running;
    bool utf16;
    bool shutting_down;
    int exit_code;
} JsLanguageServer;

static void send(const JsonValue *msg) {
    Str body = STR_INIT, framed = STR_INIT;
    json_dump(&body, msg);
    rpc_frame_message(&framed, V(&body));
    fwrite(framed.ptr ? framed.ptr : "", 1, framed.len, stdout);
    fflush(stdout);
    str_free(&body);
    str_free(&framed);
}

/** @brief Sends a successful response, consuming `result`. */
static void reply(const JsonValue *id, JsonValue *result) {
    JsonValue msg;
    json_init(&msg);
    json_set_object(&msg);
    set_str(&msg, "jsonrpc", SV_LIT("2.0"));
    json_copy(json_object_set(&msg, SV_LIT("id")), id);
    set_move(&msg, "result", result);
    send(&msg);
    json_free(&msg);
}

static void reply_error(const JsonValue *id, int code, StrView message) {
    JsonValue msg;
    json_init(&msg);
    json_set_object(&msg);
    set_str(&msg, "jsonrpc", SV_LIT("2.0"));
    json_copy(json_object_set(&msg, SV_LIT("id")), id);
    JsonValue *err = set_obj(&msg, "error");
    set_int(err, "code", code);
    set_str(err, "message", message);
    send(&msg);
    json_free(&msg);
}

/** @brief Sends a notification, consuming `params`. */
static void notify(const char *method, JsonValue *params) {
    JsonValue msg;
    json_init(&msg);
    json_set_object(&msg);
    set_str(&msg, "jsonrpc", SV_LIT("2.0"));
    set_str(&msg, "method", sv_from_cstr(method));
    set_move(&msg, "params", params);
    send(&msg);
    json_free(&msg);
}

static void capabilities(JsonValue *result, bool utf16) {
    JsonValue sync, completion, signature, rename;
    json_init(&sync);
    json_set_object(&sync);
    set_bool(&sync, "openClose", true);
    set_int(&sync, "change", 1);
    set_bool(&sync, "save", false);

    json_init(&completion);
    json_set_object(&completion);
    set_bool(&completion, "resolveProvider", false);
    json_set_string(json_array_push(set_arr(&completion, "triggerCharacters")), SV_LIT("."));

    json_init(&signature);
    json_set_object(&signature);
    JsonValue *signature_triggers = set_arr(&signature, "triggerCharacters");
    json_set_string(json_array_push(signature_triggers), SV_LIT("("));
    json_set_string(json_array_push(signature_triggers), SV_LIT(","));

    json_init(&rename);
    json_set_object(&rename);
    set_bool(&rename, "prepareProvider", true);

    json_set_object(result);
    JsonValue *caps = set_obj(result, "capabilities");
    set_str(caps, "positionEncoding", utf16 ? SV_LIT("utf-16") : SV_LIT("utf-8"));
    set_move(caps, "textDocumentSync", &sync);
    set_move(caps, "completionProvider", &completion);
    set_move(caps, "signatureHelpProvider", &signature);
    set_bool(caps, "hoverProvider", true);
    set_bool(caps, "documentSymbolProvider", true);
    set_bool(caps, "foldingRangeProvider", true);
    set_bool(caps, "definitionProvider", true);
    set_bool(caps, "referencesProvider", true);
    set_bool(caps, "documentHighlightProvider", true);
    set_move(caps, "renameProvider", &rename);
    set_bool(caps, "documentFormattingProvider", true);

    JsonValue *info = set_obj(result, "serverInfo");
    set_str(info, "name", SV_LIT("mep-js-lsp"));
    set_str(info, "version", SV_LIT("1"));
}

static void doc_set(JsLanguageServer *s, StrView uri, StrView text) {
    bool added = false;
    OpenDoc *d = strmap_put(&s->docs, uri, &added);
    if (!added) {
        strlist_free(&d->lines);
        js_lsp_doc_free(d->analysis);
    }
    memset(d, 0, sizeof *d);
    split_lines(text, &d->lines);
    Str path = STR_INIT;
    uri_to_path(uri, &path);
    StrView *v = line_views(&d->lines);
    d->analysis = js_lsp_analyze(v, d->lines.len, js_lsp_dialect_for_path(uri), V(&path));
    free(v);
    str_free(&path);
}

static const OpenDoc *doc_get(JsLanguageServer *s, StrView uri) {
    const OpenDoc *d = strmap_get(&s->docs, uri);
    if (d) return d;
    doc_set(s, uri, sv_make("", 0));
    return strmap_get(&s->docs, uri);
}

static StrView uri_of(const JsonValue *params) { return as_string(get(get(params, "textDocument"), "uri")); }
static int line_of(const JsonValue *params) { return as_int(get(get(params, "position"), "line")); }
static int col_of(const JsonValue *params) {
    return in_column(line_of(params), as_int(get(get(params, "position"), "character")));
}

static const JsLspDoc *analysis(JsLanguageServer *s, const JsonValue *params) { return doc_get(s, uri_of(params))->analysis; }

static void publish(JsLanguageServer *s, StrView uri) {
    g_utf16 = s->utf16;
    g_lines = &doc_get(s, uri)->lines;
    JsonValue note;
    json_init(&note);
    json_set_object(&note);
    set_str(&note, "uri", uri);
    JsonValue *arr = set_arr(&note, "diagnostics");
    JsLspDiagArray diags = ARRAY_INIT;
    js_lsp_diagnostics(doc_get(s, uri)->analysis, &diags);
    for (size_t i = 0; i < diags.len; i++) {
        const JsLspDiag *d = &diags.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        range_of(json_object_set(j, SV_LIT("range")), &d->range);
        set_int(j, "severity", (int)d->severity);
        set_str(j, "code", V(&d->code));
        set_str(j, "source", SV_LIT("javascript"));
        set_str(j, "message", V(&d->message));
        if (d->unnecessary || d->deprecated) {
            JsonValue *tags = set_arr(j, "tags");
            if (d->unnecessary) json_set_number(json_array_push(tags), 1);
            if (d->deprecated) json_set_number(json_array_push(tags), 2);
        }
    }
    js_lsp_diags_free(&diags);
    notify("textDocument/publishDiagnostics", &note);
    json_free(&note);
}

static void completion(JsLanguageServer *s, const JsonValue *params, JsonValue *list) {
    const int line = line_of(params);
    JsLspItemArray items = ARRAY_INIT;
    js_lsp_completions(analysis(s, params), line, col_of(params), &items);
    json_set_object(list);
    set_bool(list, "isIncomplete", false);
    JsonValue *arr = set_arr(list, "items");
    for (size_t i = 0; i < items.len; i++) {
        const JsLspItem *it = &items.items[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        set_str(j, "label", V(&it->label));
        set_int(j, "kind", (int)it->kind);
        set_str(j, "insertText", V(&it->insert_text));
        set_int(j, "insertTextFormat", 1);
        if (it->detail.len) set_str(j, "detail", V(&it->detail));
        if (it->documentation.len) {
            JsonValue *doc = set_obj(j, "documentation");
            set_str(doc, "kind", SV_LIT("markdown"));
            set_str(doc, "value", V(&it->documentation));
        }
        char sort_text[32];
        snprintf(sort_text, sizeof sort_text, "%04zu", i);
        set_str(j, "sortText", sv_from_cstr(sort_text));
        JsonValue *edit = set_obj(j, "textEdit");
        JsonValue *range = set_obj(edit, "range");
        position(json_object_set(range, SV_LIT("start")), line, it->replace_start);
        position(json_object_set(range, SV_LIT("end")), line, it->replace_end);
        set_str(edit, "newText", V(&it->insert_text));
    }
    js_lsp_items_free(&items);
}

static void hover_at(JsLanguageServer *s, const JsonValue *params, JsonValue *out) {
    JsLspHoverResult info;
    js_lsp_hover_init(&info);
    js_lsp_hover(analysis(s, params), line_of(params), col_of(params), &info);
    if (info.found) {
        json_set_object(out);
        JsonValue *contents = set_obj(out, "contents");
        set_str(contents, "kind", SV_LIT("markdown"));
        set_str(contents, "value", V(&info.text));
        range_of(json_object_set(out, SV_LIT("range")), &info.range);
    }
    js_lsp_hover_free(&info);
}

static void symbols(JsLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    JsLspSymArray syms = ARRAY_INIT;
    js_lsp_symbols(analysis(s, params), &syms);
    JsonValue *nodes = xcalloc(syms.len ? syms.len : 1, sizeof *nodes);  // all null
    for (size_t i = syms.len; i-- > 0;) {
        const JsLspSym *sy = &syms.items[i];
        JsonValue j;
        json_init(&j);
        json_set_object(&j);
        set_str(&j, "name", V(&sy->name));
        if (sy->detail.len) set_str(&j, "detail", V(&sy->detail));
        set_int(&j, "kind", (int)sy->kind);
        range_of(json_object_set(&j, SV_LIT("range")), &sy->range);
        range_of(json_object_set(&j, SV_LIT("selectionRange")), &sy->sel_range);
        if (nodes[i].type != JSON_NULL) json_copy(json_object_set(&j, SV_LIT("children")), &nodes[i]);
        if (sy->parent >= 0 && (size_t)sy->parent < syms.len) {
            JsonValue *p = &nodes[sy->parent];
            if (p->type != JSON_ARRAY) {
                json_free(p);
                json_set_array(p);
            }
            push_move(p, &j);
        } else {
            json_free(&nodes[i]);
            nodes[i] = j;
            json_init(&j);
        }
        json_free(&j);
    }
    json_set_array(arr);
    for (size_t i = 0; i < syms.len; i++) {
        if (syms.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) json_copy(json_array_push(arr), &nodes[i]);
    }
    for (size_t i = 0; i < syms.len; i++) json_free(&nodes[i]);
    free(nodes);
    js_lsp_syms_free(&syms);
}

static void folds(JsLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    JsLspFoldRangeArray fs = ARRAY_INIT;
    js_lsp_folds(analysis(s, params), &fs);
    json_set_array(arr);
    for (size_t i = 0; i < fs.len; i++) {
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        set_int(j, "startLine", fs.items[i].start_line);
        set_int(j, "endLine", fs.items[i].end_line);
        if (fs.items[i].kind[0]) set_str(j, "kind", sv_from_cstr(fs.items[i].kind));
    }
    array_free(&fs);
}

static void definition(JsLanguageServer *s, const JsonValue *params, JsonValue *out) {
    const StrView uri = uri_of(params);
    JsLspRangeArray defs = ARRAY_INIT;
    js_lsp_definition(analysis(s, params), line_of(params), col_of(params), &defs);
    if (defs.len) {
        json_set_array(out);
        for (size_t i = 0; i < defs.len; i++) {
            JsonValue *j = json_array_push(out);
            json_set_object(j);
            set_str(j, "uri", uri);
            range_of(json_object_set(j, SV_LIT("range")), &defs.items[i]);
        }
    }
    array_free(&defs);
}

static void references(JsLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    const StrView uri = uri_of(params);
    const bool include_declaration =
        !json_object_get(params, SV_LIT("context")) || as_bool(get(get(params, "context"), "includeDeclaration"));
    JsLspRefArray refs = ARRAY_INIT;
    js_lsp_references(analysis(s, params), line_of(params), col_of(params), &refs);
    json_set_array(arr);
    for (size_t i = 0; i < refs.len; i++) {
        if (refs.items[i].is_definition && !include_declaration) continue;
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        set_str(j, "uri", uri);
        range_of(json_object_set(j, SV_LIT("range")), &refs.items[i].range);
    }
    array_free(&refs);
}

static void highlights(JsLanguageServer *s, const JsonValue *params, JsonValue *arr) {
    JsLspRefArray refs = ARRAY_INIT;
    js_lsp_references(analysis(s, params), line_of(params), col_of(params), &refs);
    json_set_array(arr);
    for (size_t i = 0; i < refs.len; i++) {
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        range_of(json_object_set(j, SV_LIT("range")), &refs.items[i].range);
        set_int(j, "kind", refs.items[i].is_definition ? 3 : 2);
    }
    array_free(&refs);
}

static void prepare_rename(JsLanguageServer *s, const JsonValue *params, JsonValue *out) {
    JsLspRenameResult t;
    js_lsp_rename_result_init(&t);
    js_lsp_prepare_rename(analysis(s, params), line_of(params), col_of(params), &t);
    if (t.found) {
        json_set_object(out);
        range_of(json_object_set(out, SV_LIT("range")), &t.range);
        set_str(out, "placeholder", V(&t.placeholder));
    }
    js_lsp_rename_result_free(&t);
}

// Fills `out` with the WorkspaceEdit; `*error` set (non-empty) when the rename cannot be done.
static void rename_edits(JsLanguageServer *s, const JsonValue *params, JsonValue *out, Str *error) {
    const StrView uri = uri_of(params);
    JsLspEditArray edits = ARRAY_INIT;
    js_lsp_rename(analysis(s, params), line_of(params), col_of(params), as_string(get(params, "newName")), &edits,
                  error);
    if (error->len == 0) {
        json_set_object(out);
        JsonValue *changes = set_obj(out, "changes");
        edits_json(json_object_set(changes, uri), &edits);
    }
    js_lsp_edits_free(&edits);
}

static void signature_json(JsonValue *signature, StrView label, const StrList *param_labels, StrView documentation) {
    json_set_object(signature);
    set_str(signature, "label", label);
    if (documentation.len) {
        JsonValue *doc = set_obj(signature, "documentation");
        set_str(doc, "kind", SV_LIT("markdown"));
        set_str(doc, "value", documentation);
    }
    JsonValue *parameters = set_arr(signature, "parameters");
    for (size_t i = 0; i < param_labels->len; i++) {
        JsonValue *p = json_array_push(parameters);
        json_set_object(p);
        set_str(p, "label", V(&param_labels->items[i]));
    }
}

static void signature_help(JsLanguageServer *s, const JsonValue *params, JsonValue *out) {
    JsLspSigHelp sh;
    js_lsp_sig_init(&sh);
    js_lsp_signature_at(analysis(s, params), line_of(params), col_of(params), &sh);
    if (sh.found) {
        json_set_object(out);
        JsonValue *signatures = set_arr(out, "signatures");
        if (sh.overloads.len == 0) {
            signature_json(json_array_push(signatures), V(&sh.label), &sh.params, V(&sh.documentation));
        } else {
            // Every overload a declaration file gives, the one that fits the arguments so far active.
            for (size_t i = 0; i < sh.overloads.len; i++) {
                const JsLspOverload *o = &sh.overloads.items[i];
                signature_json(json_array_push(signatures), V(&o->label), &o->params, V(&o->documentation));
            }
        }
        set_int(out, "activeSignature", sh.overloads.len == 0 ? 0 : sh.active_signature);
        set_int(out, "activeParameter", sh.active_param);
    }
    js_lsp_sig_free(&sh);
}

static void handle_message(void *ctx, StrView body) {
    JsLanguageServer *s = ctx;
    JsonValue msg;
    json_init(&msg);
    if (!json_parse(body, &msg)) {
        json_free(&msg);
        return;
    }
    Str method_s = str_from(as_string(get(&msg, "method")));
    const StrView method = V(&method_s);
    const JsonValue *params = get(&msg, "params");
    const JsonValue *id = get(&msg, "id");
    const bool is_request = msg.type == JSON_OBJECT && json_object_get(&msg, SV_LIT("id")) != NULL;
    JsonValue result;
    json_init(&result);
    if (sv_eq_cstr(method, "initialize")) {
        const JsonValue *encs = get(get(get(params, "capabilities"), "general"), "positionEncodings");
        if (encs->type == JSON_ARRAY && encs->len > 0) {
            s->utf16 = true;
            for (size_t i = 0; i < encs->len; i++) {
                if (sv_eq_cstr(as_string(&encs->items[i]), "utf-8")) s->utf16 = false;
            }
        }
        capabilities(&result, s->utf16);
        reply(id, &result);
    } else if (sv_eq_cstr(method, "shutdown")) {
        s->shutting_down = true;
        reply(id, &result);
    } else if (sv_eq_cstr(method, "exit")) {
        s->exit_code = s->shutting_down ? 0 : 1;
        s->running = false;
    } else if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
               sv_eq_cstr(method, "$/setTrace") || sv_eq_cstr(method, "textDocument/didSave")) {
        // nothing to do
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        Str uri = str_from(uri_of(params));
        doc_set(s, V(&uri), as_string(get(get(params, "textDocument"), "text")));
        publish(s, V(&uri));
        str_free(&uri);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        Str uri = str_from(uri_of(params));
        const JsonValue *changes = get(params, "contentChanges");
        if (changes->type == JSON_ARRAY && changes->len > 0)
            doc_set(s, V(&uri), as_string(get(&changes->items[changes->len - 1], "text")));
        publish(s, V(&uri));
        str_free(&uri);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        Str uri = str_from(uri_of(params));
        OpenDoc removed;
        if (strmap_remove(&s->docs, V(&uri), &removed)) {
            strlist_free(&removed.lines);
            js_lsp_doc_free(removed.analysis);
        }
        JsonValue note;
        json_init(&note);
        json_set_object(&note);
        set_str(&note, "uri", V(&uri));
        set_arr(&note, "diagnostics");
        notify("textDocument/publishDiagnostics", &note);
        json_free(&note);
        str_free(&uri);
    } else if (!is_request) {
        // a notification this server does not handle
    } else {
        g_utf16 = s->utf16;
        g_lines = json_object_get(params, SV_LIT("textDocument")) ? &doc_get(s, uri_of(params))->lines : NULL;
        if (sv_eq_cstr(method, "textDocument/completion")) {
            completion(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/hover")) {
            hover_at(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/documentSymbol")) {
            symbols(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/foldingRange")) {
            folds(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/definition")) {
            definition(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/references")) {
            references(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/documentHighlight")) {
            highlights(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/signatureHelp")) {
            signature_help(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/prepareRename")) {
            prepare_rename(s, params, &result);
            reply(id, &result);
        } else if (sv_eq_cstr(method, "textDocument/rename")) {
            Str error = STR_INIT;
            rename_edits(s, params, &result, &error);
            if (error.len) {
                reply_error(id, -32803, V(&error));
            } else {
                reply(id, &result);
            }
            str_free(&error);
        } else if (sv_eq_cstr(method, "textDocument/formatting") ||
                   sv_eq_cstr(method, "textDocument/rangeFormatting")) {
            const OpenDoc *d = doc_get(s, uri_of(params));
            JsLspEditArray edits = ARRAY_INIT;
            Str error = STR_INIT;
            format_document(&d->lines, uri_of(params), get(params, "options"), &edits, &error);
            if (error.len) {
                reply_error(id, -32803, V(&error));
            } else {
                edits_json(&result, &edits);
                reply(id, &result);
            }
            str_free(&error);
            js_lsp_edits_free(&edits);
        } else if (sv_eq_cstr(method, "completionItem/resolve")) {
            json_copy(&result, params);
            reply(id, &result);
        } else {
            Str m = STR_INIT;
            str_append_cstr(&m, "Unsupported method: ");
            str_append(&m, method);
            reply_error(id, -32601, V(&m));
            str_free(&m);
        }
    }
    json_free(&result);
    str_free(&method_s);
    json_free(&msg);
}

static int lint(int n, char **paths) {
    bool failed = false;
    bool unreadable = false;
    for (int k = 0; k < n; k++) {
        const char *path = paths[k];
        const bool from_stdin = strcmp(path, "-") == 0;
        Str text = STR_INIT;
        if (from_stdin) {
            char buf[65536];
            size_t got;
            while ((got = fread(buf, 1, sizeof buf, stdin)) > 0) str_append_n(&text, buf, got);
        } else if (!read_file(path, &text)) {
            fprintf(stderr, "mep-js-lsp: cannot read %s\n", path);
            unreadable = true;
            str_free(&text);
            continue;
        }
        StrList lines = STRLIST_INIT;
        split_lines(V(&text), &lines);
        StrView *v = line_views(&lines);
        JsLspDoc *doc = js_lsp_analyze(v, lines.len, js_lsp_dialect_for_path(sv_from_cstr(path)),
                                       from_stdin ? sv_make("", 0) : sv_from_cstr(path));
        JsLspDiagArray diags = ARRAY_INIT;
        js_lsp_diagnostics(doc, &diags);
        for (size_t i = 0; i < diags.len; i++) {
            Str line = STR_INIT;
            js_lsp_format_diagnostic(&line, sv_from_cstr(path), &diags.items[i]);
            printf("%s\n", str_cstr(&line));
            str_free(&line);
            if (js_lsp_diagnostic_fails(&diags.items[i])) failed = true;
        }
        js_lsp_diags_free(&diags);
        js_lsp_doc_free(doc);
        free(v);
        strlist_free(&lines);
        str_free(&text);
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

static int print_and_free(Str *s) {
    printf("%s\n", str_cstr(s));
    str_free(s);
    return 0;
}

// `mep-js-lsp --dts-doc FILE.d.ts [NAME]`: the hover a declaration file gives NAME
// (`fn`, `Class`, `Class.method`, `ns.Class.member`; an `export =` module's members
// directly), as markdown on stdout; with no NAME, the file's exports. Exit 1 when the
// file declares no such name. The JavaScript language UI console (src/language_ui_javascript.h)
// calls it for `gh` / `:help` on a name from a package with TypeScript declarations.
static int dts_doc_run(const JsDtsModule *m, int n, char **args) {
    const JsDtsScope *scope = &m->root;
    Str out = STR_INIT;
    if (n < 2 || args[1][0] == 0) {
        js_dts_module_note(&out, m, scope);
        return print_and_free(&out);
    }
    StrList parts = STRLIST_INIT;
    {
        StrView rest = sv_from_cstr(args[1]), part;
        while (sv_split_next(&rest, '.', &part)) {
            if (part.len) strlist_push(&parts, part);
        }
    }
    int rc = 1;
    if (parts.len == 0) goto done;
    const JsDtsDecl *decl = js_dts_scope_export(scope, V(&parts.items[0]));
    if (!decl) {
        // `export = X`: X's own members and namespace are the module's.
        const JsDtsDecl *eq = js_dts_scope_export_equals(scope);
        if (eq) {
            if (eq->ns) decl = js_dts_scope_export(eq->ns, V(&parts.items[0]));
            if (!decl) {
                const JsDtsDecl *owner = NULL;
                const JsDtsMember *mm = js_dts_member(m, eq, V(&parts.items[0]), true, &owner);
                if (!mm) mm = js_dts_member(m, eq, V(&parts.items[0]), false, &owner);
                if (mm && parts.len == 1) {
                    js_dts_member_hover(&out, m, owner ? owner : eq, mm);
                    rc = print_and_free(&out);
                    goto done;
                }
            }
        }
    }
    if (!decl) decl = js_dts_scope_find(scope, V(&parts.items[0]));
    for (size_t i = 1; decl && i < parts.len; i++) {
        const StrView name = V(&parts.items[i]);
        const JsDtsDecl *next = decl->ns ? js_dts_scope_export(decl->ns, name) : NULL;
        if (next) {
            decl = next;
            continue;
        }
        if (i + 1 != parts.len) goto done;
        const JsDtsDecl *owner = NULL;
        const JsDtsMember *mm = NULL;
        if (decl->kind == JS_DTS_ENUM) {
            for (size_t k = 0; k < decl->members.len; k++) {
                if (sv_eq(V(&decl->members.items[k].name), name)) mm = &decl->members.items[k];
            }
        } else {
            mm = js_dts_member(m, decl, name, true, &owner);
            if (!mm) mm = js_dts_member(m, decl, name, false, &owner);
        }
        if (!mm) goto done;
        js_dts_member_hover(&out, m, owner ? owner : decl, mm);
        rc = print_and_free(&out);
        goto done;
    }
    if (!decl) goto done;
    js_dts_decl_hover(&out, m, decl);
    rc = print_and_free(&out);
done:
    strlist_free(&parts);
    return rc;
}

static int dts_doc(int n, char **args) {
    if (n < 1) {
        fprintf(stderr, "mep-js-lsp: --dts-doc needs a declaration file\n");
        return 2;
    }
    const JsDtsModule *m = js_dts_load(sv_from_cstr(args[0]));
    if (!m) {
        fprintf(stderr, "mep-js-lsp: cannot read %s\n", args[0]);
        return 2;
    }
    const int rc = dts_doc_run(m, n, args);
    js_dts_module_release(m);
    return rc;
}

int main(int argc, char **argv) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    if (argc > 1) {
        const char *first = argv[1];
        if (strcmp(first, "--lint") == 0) {
            static char dash[] = "-";
            static char *stdin_only[] = {dash};
            if (argc == 2) return lint(1, stdin_only);
            return lint(argc - 2, argv + 2);
        }
        if (strcmp(first, "--dts-doc") == 0) return dts_doc(argc - 2, argv + 2);
        if (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0) {
            printf("usage: mep-js-lsp                  run the language server on stdio\n"
                   "       mep-js-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                   "       mep-js-lsp --dts-doc FILE.d.ts [NAME]   documentation NAME has in a declaration file\n");
            return 0;
        }
        if (strcmp(first, "--stdio") != 0) {
            fprintf(stderr, "mep-js-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    JsLanguageServer server;
    strmap_init(&server.docs, sizeof(OpenDoc));
    server.running = true;
    server.utf16 = false;
    server.shutting_down = false;
    server.exit_code = 1;
    Str buffer = STR_INIT;
    char chunk[4096];
    while (server.running) {
#if defined(_WIN32)
        const int got = _read(_fileno(stdin), chunk, (unsigned int)sizeof(chunk));
#else
        const ssize_t got = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;
#endif
        if (got <= 0) break;
        str_append_n(&buffer, chunk, (size_t)got);
        if (!rpc_pump_frames(&buffer, handle_message, &server)) break;
    }
    str_free(&buffer);
    for (size_t i = 0; i < strmap_len(&server.docs); i++) {
        OpenDoc *d = strmap_value_at(&server.docs, i);
        strlist_free(&d->lines);
        js_lsp_doc_free(d->analysis);
    }
    strmap_free(&server.docs);
    return server.exit_code;
}
