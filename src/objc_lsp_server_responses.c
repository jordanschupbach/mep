#include "objc_lsp_server_responses.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/mem.h"
#include "objc_lsp_server_documents.h"
#include "objc_lsp_server_analysis.h"

static void position(JsonValue *value, int line, int column) {
    json_set_number(json_object_set(value, SV_LIT("line")), line);
    json_set_number(json_object_set(value, SV_LIT("character")), column);
}

void objc_server_write_range(JsonValue *value, ObjcNavRange range) {
    position(json_object_set(value, SV_LIT("start")), range.line, range.col);
    position(json_object_set(value, SV_LIT("end")), range.end_line, range.end_col);
}

static void markdown(JsonValue *value, StrView text) {
    json_set_string(json_object_set(value, SV_LIT("kind")), SV_LIT("markdown"));
    json_set_string(json_object_set(value, SV_LIT("value")), text);
}

static JsonValue *objc_server_completion_list(JsonValue *result) {
    json_set_bool(json_object_set(result, SV_LIT("isIncomplete")), false);
    JsonValue *items = json_object_set(result, SV_LIT("items"));
    json_set_array(items);
    return items;
}

static void text_edit(JsonValue *edit, ObjcNavRange range, StrView text) {
    objc_server_write_range(json_object_set(edit, SV_LIT("range")), range);
    json_set_string(json_object_set(edit, SV_LIT("newText")), text);
}

static void objc_server_completion_item(JsonValue *items, size_t index, StrView label, int kind,
                                 StrView insertion, StrView detail, StrView documentation,
                                 ObjcNavRange range) {
    JsonValue *item = json_array_push(items);
    json_set_string(json_object_set(item, SV_LIT("label")), label);
    json_set_number(json_object_set(item, SV_LIT("kind")), kind);
    json_set_string(json_object_set(item, SV_LIT("insertText")), insertion);
    json_set_number(json_object_set(item, SV_LIT("insertTextFormat")), 1);
    if (detail.len) json_set_string(json_object_set(item, SV_LIT("detail")), detail);
    if (documentation.len) markdown(json_object_set(item, SV_LIT("documentation")), documentation);
    char order[sizeof(size_t) * 3 + 5];
    snprintf(order, sizeof order, "%04zu", index);
    json_set_string(json_object_set(item, SV_LIT("sortText")), sv_from_cstr(order));
    text_edit(json_object_set(item, SV_LIT("textEdit")), range, insertion);
}

static void objc_server_hover(JsonValue *result, StrView text, ObjcNavRange range) {
    markdown(json_object_set(result, SV_LIT("contents")), text);
    objc_server_write_range(json_object_set(result, SV_LIT("range")), range);
}

static void objc_server_symbols(JsonValue *result, const ObjcSymbols *symbols) {
    size_t count = symbols->items.len;
    JsonValue *nodes = xcalloc(count, sizeof *nodes);
    for (size_t i = count; i-- > 0;) {
        const ObjcSymbol *symbol = &symbols->items.items[i];
        JsonValue node = {0};
        json_set_string(json_object_set(&node, SV_LIT("name")), str_view(&symbol->name));
        if (symbol->detail.len) json_set_string(json_object_set(&node, SV_LIT("detail")), str_view(&symbol->detail));
        json_set_number(json_object_set(&node, SV_LIT("kind")), symbol->kind);
        objc_server_write_range(json_object_set(&node, SV_LIT("range")), symbol->range);
        objc_server_write_range(json_object_set(&node, SV_LIT("selectionRange")), symbol->selection);
        if (nodes[i].type != JSON_NULL) json_object_append(&node, SV_LIT("children"), &nodes[i]);
        if (symbol->parent >= 0 && (size_t)symbol->parent < count) {
            *json_array_push(&nodes[symbol->parent]) = node;
        } else {
            nodes[i] = node;
        }
    }
    json_set_array(result);
    for (size_t i = 0; i < count; ++i) {
        if (symbols->items.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(result) = nodes[i];
        } else {
            json_free(&nodes[i]);
        }
    }
    free(nodes);
}

static void objc_server_fold(JsonValue *result, int start, int end, StrView kind) {
    JsonValue *fold = json_array_push(result);
    json_set_number(json_object_set(fold, SV_LIT("startLine")), start);
    json_set_number(json_object_set(fold, SV_LIT("endLine")), end);
    if (kind.len) json_set_string(json_object_set(fold, SV_LIT("kind")), kind);
}

static void objc_server_location(JsonValue *result, StrView uri, StrView path, ObjcNavRange range) {
    Str encoded = path.len ? objc_server_path_to_uri(path) : (Str){0};
    JsonValue *location = json_array_push(result);
    json_set_string(json_object_set(location, SV_LIT("uri")), path.len ? str_view(&encoded) : uri);
    str_free(&encoded);
    objc_server_write_range(json_object_set(location, SV_LIT("range")), range);
}

static void objc_server_highlight(JsonValue *result, ObjcNavRange range, bool definition) {
    JsonValue *highlight = json_array_push(result);
    objc_server_write_range(json_object_set(highlight, SV_LIT("range")), range);
    json_set_number(json_object_set(highlight, SV_LIT("kind")), definition ? 3 : 2);
}

static void objc_server_rename_target(JsonValue *result, ObjcNavRange range, StrView placeholder) {
    objc_server_write_range(json_object_set(result, SV_LIT("range")), range);
    json_set_string(json_object_set(result, SV_LIT("placeholder")), placeholder);
}

static JsonValue *objc_server_rename_edits(JsonValue *result, StrView uri) {
    JsonValue *edits = json_object_set(json_object_set(result, SV_LIT("changes")), uri);
    json_set_array(edits);
    return edits;
}

void objc_server_edit(JsonValue *edits, ObjcNavRange range, StrView text) {
    text_edit(json_array_push(edits), range, text);
}

static void objc_server_signature(JsonValue *result, StrView label, StrView documentation,
                           const StrList *parameters, int active) {
    JsonValue *signature = json_array_push(json_object_set(result, SV_LIT("signatures")));
    json_set_string(json_object_set(signature, SV_LIT("label")), label);
    if (documentation.len) markdown(json_object_set(signature, SV_LIT("documentation")), documentation);
    JsonValue *params = json_object_set(signature, SV_LIT("parameters"));
    json_set_array(params);
    for (size_t i = 0; i < parameters->len; ++i) {
        json_set_string(json_object_set(json_array_push(params), SV_LIT("label")), str_view(&parameters->items[i]));
    }
    json_set_number(json_object_set(result, SV_LIT("activeSignature")), 0);
    json_set_number(json_object_set(result, SV_LIT("activeParameter")), active);
}

typedef struct CompletionOutput {
    JsonValue *items;
    size_t index;
    int line;
} CompletionOutput;

static void emit_completion(ObjcCompletionItem item, void *context) {
    CompletionOutput *output = context;
    ObjcNavRange range = {output->line, item.replace_start, output->line, item.replace_end};
    objc_server_completion_item(output->items, output->index++, item.label, item.kind, item.insert,
                                item.detail, item.doc, range);
}

static void write_references(const ObjcQuery *query, ObjcServerMethod method,
                             const ObjcServerRequest *request, int token, JsonValue *result) {
    ObjcNavReferences refs = objc_nav_references(objc_query_expression(query), objc_query_navigation(query), token);
    json_set_array(result);
    for (size_t i = 0; i < refs.len; ++i) {
        const ObjcNavReference *ref = &refs.items[i];
        if (method == OBJC_SERVER_HIGHLIGHTS) {
            objc_server_highlight(result, ref->range, ref->declaration);
        } else if (!ref->declaration || request->include_declaration) {
            objc_server_location(result, request->uri, (StrView){0}, ref->range);
        }
    }
    objc_nav_references_free(&refs);
}

void objc_server_query(const ObjcLspDocument *analysis, ObjcServerMethod method,
                       const ObjcServerRequest *request, JsonValue *result, Str *error) {
    const ObjcQuery query = objc_document_query(analysis);
    const int line = request->line, col = request->column;
    switch (method) {
    case OBJC_SERVER_COMPLETION: {
        CompletionOutput output = {.items = objc_server_completion_list(result), .line = line};
        objc_query_complete(&query, line, col, emit_completion, &output);
        return;
    }
    case OBJC_SERVER_HOVER: {
        ObjcNavRange range = {0};
        Str text = objc_query_hover(&query, line, col, &range);
        if (text.len) objc_server_hover(result, str_view(&text), range);
        str_free(&text);
        return;
    }
    case OBJC_SERVER_SYMBOLS: {
        ObjcSymbols symbols = objc_query_symbols(&query);
        objc_server_symbols(result, &symbols);
        objc_symbols_free(&symbols);
        return;
    }
    case OBJC_SERVER_FOLDS: {
        ObjcFoldRanges folds = objc_query_folds(&query);
        json_set_array(result);
        for (size_t i = 0; i < folds.len; ++i) {
            const ObjcFoldRange *fold = &folds.items[i];
            objc_server_fold(result, fold->start_line, fold->end_line, sv_from_cstr(fold->kind));
        }
        objc_folds_free(&folds);
        return;
    }
    case OBJC_SERVER_DEFINITION: {
        ObjcNavLocations locations = objc_nav_definitions(objc_query_expression(&query),
                                                          objc_query_navigation(&query),
                                                          objc_query_token_at(&query, line, col));
        for (size_t i = 0; i < locations.len; ++i) {
            const ObjcNavLocation *location = &locations.items[i];
            objc_server_location(result, request->uri, str_view(&location->path), location->range);
        }
        objc_nav_locations_free(&locations);
        return;
    }
    case OBJC_SERVER_REFERENCES:
    case OBJC_SERVER_HIGHLIGHTS:
        write_references(&query, method, request, objc_query_token_at(&query, line, col), result);
        return;
    case OBJC_SERVER_SIGNATURE: {
        ObjcSignature signature = objc_query_signature(&query, line, col);
        if (signature.found) {
            objc_server_signature(result, str_view(&signature.label), str_view(&signature.documentation),
                                  &signature.params, signature.active_param);
        }
        objc_signature_free(&signature);
        return;
    }
    case OBJC_SERVER_PREPARE_RENAME: {
        ObjcNavRename target = objc_nav_prepare_rename(objc_query_expression(&query), objc_query_navigation(&query),
                                                       objc_query_token_at(&query, line, col));
        if (target.found) objc_server_rename_target(result, target.range, target.placeholder);
        return;
    }
    case OBJC_SERVER_RENAME: {
        ObjcNavReferences edits = objc_nav_rename(objc_query_expression(&query), objc_query_navigation(&query),
                                                  objc_query_token_at(&query, line, col), request->new_name, error);
        if (!error->len) {
            JsonValue *items = objc_server_rename_edits(result, request->uri);
            for (size_t i = 0; i < edits.len; ++i) objc_server_edit(items, edits.items[i].range, request->new_name);
        }
        objc_nav_references_free(&edits);
        return;
    }
    default:
        return;
    }
}
