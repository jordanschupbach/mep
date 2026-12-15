#include "fortran_lsp_wire_results.h"
#include "fortran_lsp_query.h"

#include "base/mem.h"

#include <stdlib.h>

static void string_field(JsonValue *object, StrView name, StrView value) {
    json_set_string(json_object_set(object, name), value);
}

static void number_field(JsonValue *object, StrView name, int value) {
    json_set_number(json_object_set(object, name), value);
}

static JsonValue position(int line, int column) {
    JsonValue result = {0};
    number_field(&result, SV_LIT("line"), line);
    number_field(&result, SV_LIT("character"), column);
    return result;
}

static JsonValue range_value(FortranWireRange range) {
    JsonValue result = {0};
    *json_object_set(&result, SV_LIT("start")) = position(range.line, range.col);
    *json_object_set(&result, SV_LIT("end")) = position(range.end_line, range.end_col);
    return result;
}

static JsonValue markdown(StrView text) {
    JsonValue result = {0};
    string_field(&result, SV_LIT("kind"), SV_LIT("markdown"));
    string_field(&result, SV_LIT("value"), text);
    return result;
}

void fortran_wire_diagnostic(JsonValue *array, FortranWireRange range, int severity,
                            StrView code, StrView message, bool unnecessary, bool deprecated) {
    JsonValue *item = json_array_push(array);
    *json_object_set(item, SV_LIT("range")) = range_value(range);
    number_field(item, SV_LIT("severity"), severity);
    string_field(item, SV_LIT("code"), code);
    string_field(item, SV_LIT("source"), SV_LIT("fortran"));
    string_field(item, SV_LIT("message"), message);
    if (unnecessary || deprecated) {
        JsonValue *tags = json_object_set(item, SV_LIT("tags"));
        if (unnecessary) json_set_number(json_array_push(tags), 1);
        if (deprecated) json_set_number(json_array_push(tags), 2);
    }
}

static JsonValue edit_value(FortranWireRange range, StrView text) {
    JsonValue edit = {0};
    *json_object_set(&edit, SV_LIT("range")) = range_value(range);
    string_field(&edit, SV_LIT("newText"), text);
    return edit;
}

void fortran_wire_edit(JsonValue *array, FortranWireRange range, StrView text) {
    *json_array_push(array) = edit_value(range, text);
}

JsonValue fortran_wire_rename(StrView uri, JsonValue edits) {
    JsonValue result = {0};
    JsonValue *changes = json_object_set(&result, SV_LIT("changes"));
    *json_object_set(changes, uri) = edits;
    return result;
}

typedef struct CompletionResult {
    JsonValue *items;
    int line;
    size_t index;
} CompletionResult;

static void append_completion(void *data, FortranNativeCompletion item) {
    CompletionResult *out = data;
    JsonValue *value = json_array_push(out->items);
    string_field(value, SV_LIT("label"), item.label);
    number_field(value, SV_LIT("kind"), item.kind);
    string_field(value, SV_LIT("insertText"), item.label);
    number_field(value, SV_LIT("insertTextFormat"), 1);
    if (item.detail.len) string_field(value, SV_LIT("detail"), item.detail);
    if (item.documentation.len) *json_object_set(value, SV_LIT("documentation")) = markdown(item.documentation);
    Str sort_text = STR_INIT;
    str_appendf(&sort_text, "%04zu", out->index++);
    string_field(value, SV_LIT("sortText"), str_view(&sort_text));
    str_free(&sort_text);
    *json_object_set(value, SV_LIT("textEdit")) = edit_value((FortranWireRange){out->line, item.start, out->line, item.end}, item.label);
}

JsonValue fortran_wire_document_completion(const FortranLspDocument *doc, int line, int col) {
    JsonValue items = {0};
    json_set_array(&items);
    CompletionResult out = {&items, line, 0};
    fortran_document_complete(doc, line, col, append_completion, &out);
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    *json_object_set(&result, SV_LIT("items")) = items;
    return result;
}

static JsonValue wire_hover(FortranWireRange range, StrView text) {
    JsonValue result = {0};
    *json_object_set(&result, SV_LIT("contents")) = markdown(text);
    *json_object_set(&result, SV_LIT("range")) = range_value(range);
    return result;
}

JsonValue fortran_wire_prepare_rename(FortranWireRange range, StrView placeholder) {
    JsonValue result = {0};
    *json_object_set(&result, SV_LIT("range")) = range_value(range);
    string_field(&result, SV_LIT("placeholder"), placeholder);
    return result;
}

void fortran_wire_fold(JsonValue *array, int first, int last, StrView kind) {
    JsonValue *fold = json_array_push(array);
    number_field(fold, SV_LIT("startLine"), first);
    number_field(fold, SV_LIT("endLine"), last);
    if (kind.len) string_field(fold, SV_LIT("kind"), kind);
}

void fortran_wire_location(JsonValue *array, StrView uri, FortranWireRange range) {
    JsonValue *location = json_array_push(array);
    string_field(location, SV_LIT("uri"), uri);
    *json_object_set(location, SV_LIT("range")) = range_value(range);
}

void fortran_wire_highlight(JsonValue *array, FortranWireRange range, bool definition) {
    JsonValue *highlight = json_array_push(array);
    *json_object_set(highlight, SV_LIT("range")) = range_value(range);
    number_field(highlight, SV_LIT("kind"), definition ? 3 : 2);
}

static JsonValue wire_symbols(const FortranOutlineSymbol *symbols, size_t count) {
    JsonValue *nodes = xcalloc(count, sizeof(*nodes));
    for (size_t i = count; i-- > 0;) {
        const FortranOutlineSymbol symbol = symbols[i];
        JsonValue value = {0};
        string_field(&value, SV_LIT("name"), symbol.name);
        if (symbol.detail.len) string_field(&value, SV_LIT("detail"), symbol.detail);
        number_field(&value, SV_LIT("kind"), (int)symbol.kind);
        *json_object_set(&value, SV_LIT("range")) = range_value((FortranWireRange){symbol.pos.line, symbol.pos.col, symbol.end.line, symbol.end.col});
        *json_object_set(&value, SV_LIT("selectionRange")) = range_value((FortranWireRange){symbol.sel_pos.line, symbol.sel_pos.col,
                                                                        symbol.sel_end.line, symbol.sel_end.col});
        if (nodes[i].type != JSON_NULL) {
            *json_object_set(&value, SV_LIT("children")) = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        if (symbol.parent >= 0 && (size_t)symbol.parent < count) {
            *json_array_push(&nodes[symbol.parent]) = value;
        } else {
            nodes[i] = value;
        }
    }
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < count; ++i) {
        if (symbols[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&result) = nodes[i];
        } else {
            json_free(&nodes[i]);
        }
    }
    free(nodes);
    return result;
}

typedef ARRAY(FortranOutlineSymbol) WireOutline;

static void append_outline(void *data, const FortranOutlineSymbol *symbol) {
    WireOutline *outline = data;
    array_push(outline, *symbol);
}

JsonValue fortran_wire_document_symbols(const FortranLspDocument *doc) {
    WireOutline outline = ARRAY_INIT;
    fortran_document_outline(doc, append_outline, &outline);
    JsonValue result = wire_symbols(outline.items, outline.len);
    array_free(&outline);
    return result;
}

static void append_fold(void *data, int start, int end, bool comment) {
    fortran_wire_fold(data, start, end, comment ? SV_LIT("comment") : SV_LIT(""));
}

JsonValue fortran_wire_document_folds(const FortranLspDocument *doc) {
    JsonValue result = {0};
    json_set_array(&result);
    fortran_document_folds(doc, append_fold, &result);
    return result;
}

static void fortran_wire_parameter(JsonValue *array, StrView label, StrView documentation) {
    JsonValue *parameter = json_array_push(array);
    string_field(parameter, SV_LIT("label"), label);
    if (documentation.len) *json_object_set(parameter, SV_LIT("documentation")) = markdown(documentation);
}

static void fortran_wire_signature(JsonValue *array, StrView label, StrView documentation, JsonValue parameters) {
    JsonValue *signature = json_array_push(array);
    string_field(signature, SV_LIT("label"), label);
    if (documentation.len) *json_object_set(signature, SV_LIT("documentation")) = markdown(documentation);
    *json_object_set(signature, SV_LIT("parameters")) = parameters;
}

static JsonValue fortran_wire_signature_help(JsonValue signatures, int active_signature, int active_parameter) {
    JsonValue result = {0};
    *json_object_set(&result, SV_LIT("signatures")) = signatures;
    number_field(&result, SV_LIT("activeSignature"), active_signature);
    number_field(&result, SV_LIT("activeParameter"), active_parameter);
    return result;
}

static FortranWireRange reference_range(FortranRefSpan span) {
    return (FortranWireRange){span.line, span.start, span.line, span.end};
}

JsonValue fortran_wire_document_hover(const FortranLspDocument *doc, int line, int col) {
    FortranNativeHover hover = fortran_document_hover(doc, line, col);
    if (!hover.text.ptr) return (JsonValue){0};
    JsonValue result = wire_hover(reference_range(hover.span), str_view(&hover.text));
    str_free(&hover.text);
    return result;
}

typedef struct NavigationResult {
    JsonValue *items;
    const FortranLspRequestParams *params;
    FortranLspRequest kind;
} NavigationResult;

static void append_navigation(void *data, FortranRefSpan span, bool definition) {
    NavigationResult *result = data;
    FortranWireRange range = reference_range(span);
    switch (result->kind) {
    case FORTRAN_LSP_REFERENCES:
        if (!definition || result->params->include_declaration)
            fortran_wire_location(result->items, result->params->uri, range);
        break;
    case FORTRAN_LSP_HIGHLIGHTS:
        fortran_wire_highlight(result->items, range, definition);
        break;
    case FORTRAN_LSP_RENAME:
        fortran_wire_edit(result->items, range, result->params->new_name);
        break;
    default:
        break;
    }
}

JsonValue fortran_wire_navigation(FortranLspRequest kind, const FortranLspRequestParams *params,
                                  const FortranLspDocument *doc, Str *error) {
    JsonValue result = {0};
    int line = params->line;
    int column = params->column;
    NavigationResult output = {&result, params, kind};
    switch (kind) {
    case FORTRAN_LSP_DEFINITION: {
        FortranNativeLocation location = fortran_document_definition(doc, line, column);
        if (!location.found) return result;
        Str uri = {0};
        if (location.path.len) uri = fortran_lsp_uri_of_path(location.path);
        fortran_wire_location(&result, location.path.len ? str_view(&uri) : params->uri,
                              reference_range(location.span));
        str_free(&uri);
        return result;
    }
    case FORTRAN_LSP_PREPARE_RENAME: {
        FortranNativeRenameTarget target = fortran_document_prepare_rename(doc, line, column);
        if (target.found) return fortran_wire_prepare_rename(reference_range(target.span), target.placeholder);
        return result;
    }
    case FORTRAN_LSP_REFERENCES:
    case FORTRAN_LSP_HIGHLIGHTS:
        json_set_array(&result);
        fortran_document_references(doc, line, column, append_navigation, &output);
        return result;
    case FORTRAN_LSP_RENAME:
        json_set_array(&result);
        if (fortran_document_rename(doc, line, column, params->new_name, append_navigation, &output, error))
            return fortran_wire_rename(params->uri, result);
        json_free(&result);
        return (JsonValue){0};
    default:
        return result;
    }
}

JsonValue fortran_wire_document_signature(const FortranLspDocument *doc, int line, int col) {
    FortranNativeSignatureHelp help = fortran_document_signature(doc, line, col);
    if (!help.signatures.len) return (JsonValue){0};
    JsonValue signatures = {0};
    json_set_array(&signatures);
    for (size_t i = 0; i < help.signatures.len; i++) {
        const FortranNativeSignature *signature = &help.signatures.items[i];
        JsonValue parameters = {0};
        json_set_array(&parameters);
        for (size_t j = 0; j < signature->params.len; j++) {
            StrView docs = j < signature->param_docs.len ? str_view(&signature->param_docs.items[j]) : SV_LIT("");
            fortran_wire_parameter(&parameters, str_view(&signature->params.items[j]), docs);
        }
        fortran_wire_signature(&signatures, str_view(&signature->label), str_view(&signature->documentation), parameters);
    }
    JsonValue result = fortran_wire_signature_help(signatures, help.active_signature, help.active_param);
    fortran_document_signature_free(&help);
    return result;
}
