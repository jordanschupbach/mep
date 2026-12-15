#include "cpp_lsp_responses.h"

#include "base/mem.h"
#include "cpp_lsp_fold.h"
#include "cpp_lsp_symbols.h"
#include "lsp_uri.h"
#include "rpc_json.h"

static void position(JsonValue *out, int line, int column) {
    json_set_number(json_object_set(out, SV_LIT("line")), line);
    json_set_number(json_object_set(out, SV_LIT("character")), column);
}

static void range(JsonValue *out, CppPos start, CppPos end) {
    position(json_object_set(out, SV_LIT("start")), start.line, start.col);
    position(json_object_set(out, SV_LIT("end")), end.line, end.col);
}

void cpp_lsp_publish_diagnostics(StrView uri, const CppDiagnosticRecords *diagnostics) {
    JsonValue params = {0};
    json_set_string(json_object_set(&params, SV_LIT("uri")), uri);
    JsonValue *items = json_object_set(&params, SV_LIT("diagnostics"));
    json_set_array(items);
    for (size_t i = 0; diagnostics && i < diagnostics->len; i++) {
        const CppDiagnosticRecord *record = &diagnostics->items[i];
        JsonValue *item = json_array_push(items);
        range(json_object_set(item, SV_LIT("range")), record->pos, (CppPos){record->pos.line, record->col_end});
        json_set_number(json_object_set(item, SV_LIT("severity")), record->severity);
        json_set_string(json_object_set(item, SV_LIT("code")), str_view(&record->code));
        json_set_string(json_object_set(item, SV_LIT("source")), SV_LIT("cpp"));
        json_set_string(json_object_set(item, SV_LIT("message")), str_view(&record->message));
    }
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

static StrView *line_views(const StrList *lines) {
    StrView *views = xmalloc(xmul(lines->len, sizeof *views));
    for (size_t i = 0; i < lines->len; i++) views[i] = str_view(&lines->items[i]);
    return views;
}

static void append_symbols(JsonValue *out, const CppOutlineSymbols *outline, const StrList *lines,
                           int parent, size_t *cursor) {
    while (*cursor < outline->len && outline->items[*cursor].parent == parent) {
        const size_t index = (*cursor)++;
        const CppOutlineSymbol *symbol = &outline->items[index];
        JsonValue *item = json_array_push(out);
        json_set_string(json_object_set(item, SV_LIT("name")), str_view(&symbol->name));
        if (symbol->detail.len) json_set_string(json_object_set(item, SV_LIT("detail")), str_view(&symbol->detail));
        json_set_number(json_object_set(item, SV_LIT("kind")), symbol->kind);
        const size_t end_line = (size_t)symbol->line_end < lines->len ? (size_t)symbol->line_end : lines->len - 1;
        range(json_object_set(item, SV_LIT("range")), (CppPos){symbol->line_start, 0},
              (CppPos){(int)end_line, (int)lines->items[end_line].len});
        range(json_object_set(item, SV_LIT("selectionRange")), (CppPos){symbol->sel_line, symbol->sel_col_start},
              (CppPos){symbol->sel_line, symbol->sel_col_end});
        if (*cursor < outline->len && outline->items[*cursor].parent == (int)index) {
            JsonValue *children = json_object_set(item, SV_LIT("children"));
            json_set_array(children);
            append_symbols(children, outline, lines, (int)index, cursor);
        }
    }
}

JsonValue cpp_lsp_symbols_response(const StrList *lines) {
    JsonValue result = {0};
    json_set_array(&result);
    if (!lines || !lines->len) return result;
    StrView *views = line_views(lines);
    CppOutlineSymbols outline = {0};
    cpp_lsp_collect_symbols(views, lines->len, &outline);
    free(views);
    size_t cursor = 0;
    append_symbols(&result, &outline, lines, -1, &cursor);
    cpp_lsp_outline_free(&outline);
    return result;
}

JsonValue cpp_lsp_folds_response(const StrList *lines) {
    JsonValue result = {0};
    json_set_array(&result);
    if (!lines) return result;
    StrView *views = line_views(lines);
    CppFoldRanges folds = {0};
    cpp_lsp_folds(views, lines->len, &folds);
    free(views);
    for (size_t i = 0; i < folds.len; i++) {
        const CppFoldRange *fold = &folds.items[i];
        JsonValue *item = json_array_push(&result);
        json_set_number(json_object_set(item, SV_LIT("startLine")), fold->start_line);
        json_set_number(json_object_set(item, SV_LIT("endLine")), fold->end_line);
        if (fold->kind && fold->kind[0]) json_set_string(json_object_set(item, SV_LIT("kind")), sv_from_cstr(fold->kind));
    }
    cpp_lsp_folds_free(&folds);
    return result;
}

static void ref_range(JsonValue *out, const CppLspRefRange *ref) {
    range(out, (CppPos){ref->line, ref->col_start}, (CppPos){ref->line, ref->col_end});
}

void cpp_lsp_reply_references(const JsonValue *id, CppLspMethod method,
                              CppLspRequest request, const CppLspRefResult *refs) {
    JsonValue result = {0};
    if (method == CPP_LSP_PREPARE_RENAME) {
        if (refs->ranges.len && !refs->blocked_reason.len) ref_range(&result, &refs->ranges.items[0]);
    } else if (method == CPP_LSP_RENAME) {
        if (!refs->ranges.len) {
            rpc_json_reply_error(id, -32803, SV_LIT("Nothing to rename here"));
            return;
        }
        if (refs->blocked_reason.len) {
            Str reason = str_from(SV_LIT("Cannot rename: "));
            str_append(&reason, str_view(&refs->blocked_reason));
            rpc_json_reply_error(id, -32803, str_view(&reason));
            str_free(&reason);
            return;
        }
        JsonValue *changes = json_object_set(&result, SV_LIT("changes"));
        JsonValue *edits = json_object_set(changes, request.uri);
        json_set_array(edits);
        for (size_t i = 0; i < refs->ranges.len; i++) {
            JsonValue *edit = json_array_push(edits);
            ref_range(json_object_set(edit, SV_LIT("range")), &refs->ranges.items[i]);
            json_set_string(json_object_set(edit, SV_LIT("newText")), request.new_name);
        }
    } else {
        json_set_array(&result);
        for (size_t i = 0; i < refs->ranges.len; i++) {
            const CppLspRefRange *ref = &refs->ranges.items[i];
            if (method == CPP_LSP_REFERENCES && ref->is_write && !request.include_declaration) continue;
            JsonValue *item = json_array_push(&result);
            if (method == CPP_LSP_REFERENCES) json_set_string(json_object_set(item, SV_LIT("uri")), request.uri);
            ref_range(json_object_set(item, SV_LIT("range")), ref);
            if (method == CPP_LSP_HIGHLIGHTS) json_set_number(json_object_set(item, SV_LIT("kind")), ref->is_write ? 3 : 2);
        }
    }
    rpc_json_reply(id, result);
}

static void text_field(JsonValue *object, StrView key, StrView text) {
    json_set_string(json_object_set(object, key), text);
}

JsonValue cpp_lsp_completion_response(const void *items, size_t count, int line, CppCompletionResponseRead read) {
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    JsonValue *list = json_object_set(&result, SV_LIT("items"));
    json_set_array(list);
    Str sort_text = {0};
    for (size_t i = 0; i < count; i++) {
        const CppCompletionResponseItem source = read(items, i);
        JsonValue *item = json_array_push(list);
        text_field(item, SV_LIT("label"), source.label);
        json_set_number(json_object_set(item, SV_LIT("kind")), source.kind);
        text_field(item, SV_LIT("insertText"), source.insert_text);
        json_set_number(json_object_set(item, SV_LIT("insertTextFormat")), 1);
        if (source.detail.len) text_field(item, SV_LIT("detail"), source.detail);
        if (source.documentation.len) text_field(item, SV_LIT("documentation"), source.documentation);
        str_clear(&sort_text);
        str_appendf(&sort_text, "%04zu", i);
        text_field(item, SV_LIT("sortText"), str_view(&sort_text));
        JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
        range(json_object_set(edit, SV_LIT("range")), (CppPos){line, source.replace_start},
              (CppPos){line, source.replace_end});
        text_field(edit, SV_LIT("newText"), source.insert_text);
    }
    str_free(&sort_text);
    return result;
}

JsonValue cpp_lsp_hover_response(StrView text, int line, int start, int end) {
    JsonValue result = {0};
    JsonValue *contents = json_object_set(&result, SV_LIT("contents"));
    text_field(contents, SV_LIT("kind"), SV_LIT("plaintext"));
    text_field(contents, SV_LIT("value"), text);
    range(json_object_set(&result, SV_LIT("range")), (CppPos){line, start}, (CppPos){line, end});
    return result;
}

JsonValue cpp_lsp_definition_response(StrView uri, StrView path, CppPos pos) {
    JsonValue result = {0};
    Str external_uri = {0};
    if (path.len) external_uri = lsp_path_to_uri(path);
    text_field(&result, SV_LIT("uri"), path.len ? str_view(&external_uri) : uri);
    str_free(&external_uri);
    range(json_object_set(&result, SV_LIT("range")), pos, pos);
    return result;
}

JsonValue cpp_lsp_signature_response(StrView label, StrView doc, const StrView *params, size_t count,
                                     const StrView *param_docs, size_t doc_count, int active) {
    JsonValue result = {0};
    JsonValue *signatures = json_object_set(&result, SV_LIT("signatures"));
    JsonValue *signature = json_array_push(signatures);
    text_field(signature, SV_LIT("label"), label);
    if (doc.len) text_field(signature, SV_LIT("documentation"), doc);
    JsonValue *parameters = json_object_set(signature, SV_LIT("parameters"));
    json_set_array(parameters);
    for (size_t i = 0; i < count; i++) {
        JsonValue *param = json_array_push(parameters);
        text_field(param, SV_LIT("label"), params[i]);
        if (i < doc_count && param_docs[i].len) text_field(param, SV_LIT("documentation"), param_docs[i]);
    }
    json_set_number(json_object_set(&result, SV_LIT("activeSignature")), 0);
    json_set_number(json_object_set(&result, SV_LIT("activeParameter")), active);
    return result;
}
