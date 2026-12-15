// Nim language server transport over Content-Length framed JSON-RPC.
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
#include "nim_lsp.h"
#include "rpc_framing.h"

typedef struct NimLanguageServer {
    StrMap docs;
    bool running, shutting_down;
    int exit_code;
} NimLanguageServer;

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

static const JsonValue *Get(const JsonValue *v, const char *key) {
    static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};
    const JsonValue *got = v ? json_object_get(v, sv_from_cstr(key)) : NULL;
    return got ? got : &kNull;
}

static StrView AsString(const JsonValue *v) { return v->type == JSON_STRING ? str_view(&v->string) : sv_make("", 0); }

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

static void Send(const JsonValue *msg) {
    Str body = STR_INIT, framed = STR_INIT;
    json_dump(&body, msg);
    rpc_frame_message(&framed, str_view(&body));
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

static void StoreDoc(NimLanguageServer *s, StrView uri, StrView text) {
    bool added = false;
    StrList *lines = strmap_put(&s->docs, uri, &added);
    if (!added) strlist_free(lines);
    memset(lines, 0, sizeof *lines);
    SplitLines(text, lines);
}

static StrView UriOf(const JsonValue *params) { return AsString(Get(Get(params, "textDocument"), "uri")); }


static const StrList *Doc(const NimLanguageServer *s, StrView uri) {
    static Str empty_line;
    static const StrList empty = {.items = &empty_line, .len = 1};
    const StrList *lines = strmap_get(&s->docs, uri);
    return lines ? lines : &empty;
}

static void Range(JsonValue *out, int start_line, int start_col, int end_line, int end_col) {
    json_set_object(out);
    Position(json_object_set(out, SV_LIT("start")), start_line, start_col);
    Position(json_object_set(out, SV_LIT("end")), end_line, end_col);
}

static void Capabilities(JsonValue *result) {
    json_set_object(result);
    JsonValue *caps = SetObj(result, "capabilities");
    SetStr(caps, "positionEncoding", SV_LIT("utf-8"));
    JsonValue *sync = SetObj(caps, "textDocumentSync");
    SetBool(sync, "openClose", true);
    SetInt(sync, "change", 1);
    SetBool(sync, "save", false);

    JsonValue *completion = SetObj(caps, "completionProvider");
    SetBool(completion, "resolveProvider", false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_array(triggers);
    json_set_string(json_array_push(triggers), SV_LIT("."));

    JsonValue *signature = SetObj(caps, "signatureHelpProvider");
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_array(triggers);
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    SetBool(SetObj(caps, "renameProvider"), "prepareProvider", true);
    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider", "documentFormattingProvider", "documentRangeFormattingProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); ++i) SetBool(caps, providers[i], true);

    JsonValue *info = SetObj(result, "serverInfo");
    SetStr(info, "name", SV_LIT("mep-nim-lsp"));
    SetStr(info, "version", SV_LIT("1"));
}

static void Publish(StrView uri) {
    JsonValue note;
    json_init(&note);
    json_set_object(&note);
    SetStr(&note, "uri", uri);
    json_set_array(json_object_set(&note, SV_LIT("diagnostics")));
    Notify("textDocument/publishDiagnostics", &note);
}

static void Completion(const StrList *lines, const JsonValue *params, JsonValue *out) {
    const JsonValue *position = Get(params, "position");
    const int line = AsInt(Get(position, "line"));
    NimLspCompletion result = nim_lsp_complete(lines, line, AsInt(Get(position, "character")));
    json_set_object(out);
    SetBool(out, "isIncomplete", false);
    JsonValue *items = json_object_set(out, SV_LIT("items"));
    json_set_array(items);
    for (size_t i = 0; i < result.labels.len; ++i) {
        const StrView label = str_view(&result.labels.items[i]);
        JsonValue *item = json_array_push(items);
        json_set_object(item);
        SetStr(item, "label", label);
        SetInt(item, "kind", 1);
        SetStr(item, "insertText", label);
        SetInt(item, "insertTextFormat", 1);
        char order[32];
        snprintf(order, sizeof(order), "%04zu", i);
        SetStr(item, "sortText", sv_from_cstr(order));
        JsonValue *edit = SetObj(item, "textEdit");
        Range(json_object_set(edit, SV_LIT("range")), line, result.replace_start, line, result.replace_end);
        SetStr(edit, "newText", label);
    }
    strlist_free(&result.labels);
}

static void Format(const StrList *lines, const JsonValue *id) {
    NimLspFormat formatted = nim_lsp_format(lines, 100);
    if (formatted.error.len) {
        ReplyError(id, -32803, str_view(&formatted.error));
    } else {
        JsonValue result;
        json_init(&result);
        json_set_array(&result);
        if (formatted.changed) {
            JsonValue *edit = json_array_push(&result);
            json_set_object(edit);
            Range(json_object_set(edit, SV_LIT("range")), 0, 0, formatted.end_line, formatted.end_col);
            SetStr(edit, "newText", str_view(&formatted.text));
        }
        Reply(id, &result);
    }
    str_free(&formatted.error);
    str_free(&formatted.text);
}

static bool Is(StrView method, const char *name) { return sv_eq_cstr(method, name); }

static bool RequestResult(const NimLanguageServer *s, StrView method, const JsonValue *params, JsonValue *out) {
    if (Is(method, "textDocument/completion")) {
        Completion(Doc(s, UriOf(params)), params, out);
    } else if (Is(method, "textDocument/documentSymbol") || Is(method, "textDocument/foldingRange") ||
               Is(method, "textDocument/references") || Is(method, "textDocument/documentHighlight")) {
        json_set_array(out);
    } else if (Is(method, "textDocument/hover") || Is(method, "textDocument/definition") ||
               Is(method, "textDocument/signatureHelp") || Is(method, "textDocument/prepareRename")) {
        // These requests currently return null.
    } else if (Is(method, "completionItem/resolve")) {
        json_copy(out, params);
    } else {
        return false;
    }
    return true;
}

/** @brief Feeds one complete JSON-RPC message body to the server. */
static void HandleMessage(void *ctx, StrView body) {
    NimLanguageServer *s = ctx;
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
        Publish(uri);
    } else if (Is(method, "textDocument/didChange")) {
        const StrView uri = UriOf(params);
        // Full sync: the last content change carries the whole
        // document (see this file's transport note).
        const JsonValue *changes = Get(params, "contentChanges");
        if (changes->type == JSON_ARRAY && changes->len > 0) {
            StoreDoc(s, uri, AsString(Get(&changes->items[changes->len - 1], "text")));
        }
        Publish(uri);
    } else if (Is(method, "textDocument/didClose")) {
        const StrView uri = UriOf(params);
        StrList old_lines;
        if (strmap_remove(&s->docs, uri, &old_lines)) strlist_free(&old_lines);
        Publish(uri);
    } else if (!is_request) {
        // An unknown notification is not an error.
    } else if (Is(method, "textDocument/rename")) {
        ReplyError(id, -32803, SV_LIT("rename is not supported yet"));
    } else if (Is(method, "textDocument/formatting") || Is(method, "textDocument/rangeFormatting")) {
        Format(Doc(s, UriOf(params)), id);
    } else if (RequestResult(s, method, params, &result)) {
        Reply(id, &result);
    } else {
        Str message = str_from(SV_LIT("Unsupported method: "));
        str_append(&message, method);
        ReplyError(id, -32601, str_view(&message));
        str_free(&message);
    }
    json_free(&result);
    json_free(&msg);
}

static int Lint(int count, char **paths) {
    bool unreadable = false;
    const int files = count == 0 ? 1 : count;
    for (int i = 0; i < files; ++i) {
        const char *path = count == 0 ? "-" : paths[i];
        FILE *input = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
        if (!input) {
            fprintf(stderr, "mep-nim-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }
        // The current analyzer emits no lint diagnostics.
        char chunk[4096];
        while (fread(chunk, 1, sizeof(chunk), input) != 0) {}
        if (input != stdin) fclose(input);
    }
    return unreadable ? 2 : 0;
}

int main(int argc, char **argv) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    if (argc > 1) {
        if (strcmp(argv[1], "--lint") == 0) return Lint(argc - 2, argv + 2);
        if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
            puts("usage: mep-nim-lsp                  run the language server on stdio\n"
                 "       mep-nim-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)");
            return 0;
        }
        if (strcmp(argv[1], "--stdio") != 0) {
            fprintf(stderr, "mep-nim-lsp: unknown argument %s (try --help)\n", argv[1]);
            return 2;
        }
    }

    NimLanguageServer server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(StrList));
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
        if (!rpc_pump_frames(&buffer, HandleMessage, &server)) break;
    }
    for (size_t i = 0; i < strmap_len(&server.docs); ++i) strlist_free(strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    str_free(&buffer);
    return server.exit_code;
}
