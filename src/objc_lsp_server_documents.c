#include "objc_lsp_server_documents.h"

#include <ctype.h>
#include <stdlib.h>

#include "base/map.h"
#include "base/mem.h"
#include "objc_lsp_format_edits.h"
#include "objc_lsp_server_analysis.h"
#include "objc_lsp_server_responses.h"
#include "objc_lsp_tools.h"

typedef struct OpenDocument {
    Str path;
    StrList lines;
    ObjcLspDocument *analysis;
} OpenDocument;

struct ObjcServer {
    StrMap documents;
};

static void free_document(OpenDocument *document) {
    objc_document_free(document->analysis);
    strlist_free(&document->lines);
    str_free(&document->path);
}

ObjcServer *objc_server_create(void) {
    ObjcServer *server = xmalloc(sizeof *server);
    strmap_init(&server->documents, sizeof(OpenDocument));
    return server;
}

void objc_server_free(ObjcServer *server) {
    for (size_t i = 0; i < strmap_len(&server->documents); ++i) {
        free_document(strmap_value_at(&server->documents, i));
    }
    strmap_free(&server->documents);
    free(server);
}

static OpenDocument *set_document(ObjcServer *server, StrView uri, StrView text) {
    OpenDocument document = {
        .path = objc_server_uri_to_path(uri),
        .lines = objc_server_split_lines(text),
    };
    document.analysis = objc_document_analyze_lines(&document.lines, str_view(&document.path));
    bool added;
    OpenDocument *entry = strmap_put(&server->documents, uri, &added);
    if (!added) free_document(entry);
    *entry = document;
    return entry;
}

static OpenDocument *get_document(ObjcServer *server, StrView uri) {
    OpenDocument *document = strmap_get(&server->documents, uri);
    return document ? document : set_document(server, uri, SV_LIT(""));
}

static void publish_diagnostics(StrView uri, const ObjcSyntaxDiagnostics *syntax, const ObjcLintResult *lint);

static void check_diagnostics(const OpenDocument *document, StrView uri, bool check_clang) {
    const ObjcQuery query = objc_document_query(document->analysis);
    const ObjcParsedSource *source = query.source;
    ObjcLintResult lint = {0};
    if (check_clang) lint = objc_lint_lines(&document->lines, str_view(&document->path));
    ObjcSyntaxDiagnostics syntax = objc_syntax_diagnostics(source->tree, source->lines, source->line_count);
    publish_diagnostics(uri, &syntax, &lint);
    objc_syntax_diagnostics_free(&syntax);
    objc_lint_result_free(&lint);
}

static void format_document(const OpenDocument *document, JsonValue *result, Str *error) {
    size_t count = document->lines.len;
    StrView *lines = xcalloc(count, sizeof *lines);
    for (size_t i = 0; i < count; ++i) lines[i] = str_view(&document->lines.items[i]);
    ObjcFormatEdits edits = objc_format_document(lines, count, str_view(&document->path), error);
    free(lines);
    json_set_array(result);
    for (size_t i = 0; i < edits.len; ++i) {
        objc_server_edit(result, edits.items[i].range, str_view(&edits.items[i].text));
    }
    objc_format_edits_free(&edits);
}

void objc_server_handle(ObjcServer *server, ObjcServerMethod method, const ObjcServerRequest *request,
                        JsonValue *result, Str *error) {
    StrView uri = request->uri;
    switch (method) {
    case OBJC_SERVER_INITIALIZE:
        objc_document_set_workspace_paths(&request->workspace_roots);
        return;
    case OBJC_SERVER_OPEN:
        check_diagnostics(set_document(server, uri, request->text), uri, true);
        return;
    case OBJC_SERVER_SAVE: {
        OpenDocument *document = strmap_get(&server->documents, uri);
        Str path = document ? (Str){0} : objc_server_uri_to_path(uri);
        StrView filename = document ? str_view(&document->path) : str_view(&path);
        if (filename.len) objc_document_index_file(filename);
        str_free(&path);
        if (document) check_diagnostics(document, uri, true);
        return;
    }
    case OBJC_SERVER_CHANGE: {
        OpenDocument *document = request->has_change ? set_document(server, uri, request->text)
                                                     : get_document(server, uri);
        check_diagnostics(document, uri, false);
        return;
    }
    case OBJC_SERVER_CLOSE: {
        OpenDocument document;
        if (strmap_remove(&server->documents, uri, &document)) free_document(&document);
        publish_diagnostics(uri, NULL, NULL);
        return;
    }
    case OBJC_SERVER_FORMAT: {
        const OpenDocument *document = get_document(server, uri);
        format_document(document, result, error);
        return;
    }
    default:
        objc_server_query(get_document(server, uri)->analysis, method, request, result, error);
        return;
    }
}

static int hex_value(unsigned char byte) {
    if (byte >= '0' && byte <= '9') return byte - '0';
    if (byte >= 'a' && byte <= 'f') return byte - 'a' + 10;
    if (byte >= 'A' && byte <= 'F') return byte - 'A' + 10;
    return -1;
}

Str objc_server_uri_to_path(StrView uri) {
    Str path = STR_INIT;
    if (!sv_starts_with(uri, SV_LIT("file://"))) return path;
    for (size_t i = 7; i < uri.len; ++i) {
        const char byte = uri.ptr[i];
        if (byte == '%' && uri.len - i > 2) {
            const int high = hex_value((unsigned char)uri.ptr[i + 1]);
            const int low = hex_value((unsigned char)uri.ptr[i + 2]);
            if (high >= 0 && low >= 0) {
                str_push(&path, (char)(unsigned char)(16 * high + low));
                i += 2;
                continue;
            }
        }
        str_push(&path, byte);
    }
    return path;
}

Str objc_server_path_to_uri(StrView path) {
    static const char hex[] = "0123456789ABCDEF";
    Str uri = str_from_cstr("file://");
    for (size_t i = 0; i < path.len; ++i) {
        const unsigned char byte = (unsigned char)path.ptr[i];
        if (isalnum(byte) || byte == '/' || byte == '-' || byte == '_' || byte == '.' || byte == '~') {
            str_push(&uri, (char)byte);
        } else {
            str_push(&uri, '%');
            str_push(&uri, hex[byte >> 4]);
            str_push(&uri, hex[byte & 15]);
        }
    }
    return uri;
}

StrList objc_server_split_lines(StrView text) {
    StrList lines = STRLIST_INIT;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        strlist_push(&lines, line);
    }
    if (!lines.len) strlist_push(&lines, SV_LIT(""));
    return lines;
}

static void append_diagnostic(JsonValue *diagnostics, ObjcNavRange range, ObjcSeverity severity,
                              StrView code, StrView message, bool unnecessary, bool deprecated) {
    JsonValue *item = json_array_push(diagnostics);
    objc_server_write_range(json_object_set(item, SV_LIT("range")), range);
    json_set_number(json_object_set(item, SV_LIT("severity")), severity);
    json_set_string(json_object_set(item, SV_LIT("code")), code);
    json_set_string(json_object_set(item, SV_LIT("source")), SV_LIT("mep-objc-lsp"));
    json_set_string(json_object_set(item, SV_LIT("message")), message);
    if (unnecessary || deprecated) {
        JsonValue *tags = json_object_set(item, SV_LIT("tags"));
        if (unnecessary) json_set_number(json_array_push(tags), 1);
        if (deprecated) json_set_number(json_array_push(tags), 2);
    }
}

static void publish_diagnostics(StrView uri, const ObjcSyntaxDiagnostics *syntax, const ObjcLintResult *lint) {
    JsonValue params = {0};
    json_set_string(json_object_set(&params, SV_LIT("uri")), uri);
    JsonValue *diagnostics = json_object_set(&params, SV_LIT("diagnostics"));
    json_set_array(diagnostics);
    // Clang replaces parser errors for text it checked. Keep analysis warnings.
    bool lint_ran = lint && lint->ran;
    for (size_t i = 0; syntax && i < syntax->len; ++i) {
        const ObjcSyntaxDiagnostic *item = &syntax->items[i];
        StrView code = sv_from_cstr(item->code);
        if (lint_ran && (sv_eq(code, SV_LIT("syntax-error")) || sv_eq(code, SV_LIT("missing")))) continue;
        ObjcNavRange range = {item->line, item->col, item->end_line, item->end_col};
        append_diagnostic(diagnostics, range, OBJC_ERROR, code, str_view(&item->message), false, false);
    }
    if (lint_ran) {
        for (size_t i = 0; i < lint->diagnostics.len; ++i) {
            const ObjcClangDiagnostic *item = &lint->diagnostics.items[i];
            ObjcNavRange range = {item->line, item->col, item->line, item->end_col};
            append_diagnostic(diagnostics, range, item->severity, SV_LIT("clang"), item->message,
                              item->unnecessary, item->deprecated);
        }
    }
    objc_server_notify(SV_LIT("textDocument/publishDiagnostics"), &params);
}
