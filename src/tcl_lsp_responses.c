#include "tcl_lsp_wire.h"
#include "base/array.h"

#include <stdio.h>

static void number(JsonValue *object, const char *key, int value) {
    json_set_number(json_object_set(object, sv_from_cstr(key)), value);
}

static void string(JsonValue *object, const char *key, StrView value) {
    json_set_string(json_object_set(object, sv_from_cstr(key)), value);
}

static JsonValue position(int line, int col) {
    JsonValue out = {0};
    number(&out, "line", line);
    number(&out, "character", col);
    return out;
}

static JsonValue range(TclWireRange span) {
    JsonValue out = {0};
    *json_object_set(&out, SV_LIT("start")) = position(span.line, span.col);
    *json_object_set(&out, SV_LIT("end")) = position(span.end_line, span.end_col);
    return out;
}

static JsonValue markdown(StrView value) {
    JsonValue out = {0};
    string(&out, "kind", SV_LIT("markdown"));
    string(&out, "value", value);
    return out;
}

void tcl_wire_diagnostic(JsonValue *array, TclWireRange span, int severity, StrView code,
                         StrView message, bool unnecessary, bool deprecated) {
    JsonValue *out = json_array_push(array);
    *json_object_set(out, SV_LIT("range")) = range(span);
    number(out, "severity", severity);
    string(out, "code", code);
    string(out, "source", SV_LIT("tcl"));
    string(out, "message", message);
    if (unnecessary || deprecated) {
        JsonValue *tags = json_object_set(out, SV_LIT("tags"));
        if (unnecessary) json_set_number(json_array_push(tags), 1);
        if (deprecated) json_set_number(json_array_push(tags), 2);
    }
}

void tcl_wire_completion(JsonValue *array, int line, int start, int end, StrView label,
                         int kind, StrView insert, StrView detail, StrView documentation) {
    const size_t index = array->len;
    JsonValue *out = json_array_push(array);
    string(out, "label", label);
    number(out, "kind", kind);
    string(out, "insertText", insert);
    number(out, "insertTextFormat", 1);
    if (detail.len) string(out, "detail", detail);
    if (documentation.len) *json_object_set(out, SV_LIT("documentation")) = markdown(documentation);
    char sort_text[32];
    snprintf(sort_text, sizeof(sort_text), "%04zu", index);
    string(out, "sortText", sv_from_cstr(sort_text));
    JsonValue *edit = json_object_set(out, SV_LIT("textEdit"));
    *json_object_set(edit, SV_LIT("range")) = range((TclWireRange){line, start, line, end});
    string(edit, "newText", insert);
}

JsonValue tcl_wire_completion_list(JsonValue items) {
    JsonValue out = {0};
    json_set_bool(json_object_set(&out, SV_LIT("isIncomplete")), false);
    *json_object_set(&out, SV_LIT("items")) = items;
    return out;
}

JsonValue tcl_wire_hover(TclWireRange span, StrView text) {
    JsonValue out = {0};
    *json_object_set(&out, SV_LIT("contents")) = markdown(text);
    *json_object_set(&out, SV_LIT("range")) = range(span);
    return out;
}

JsonValue tcl_wire_symbols(const TclWireSymbol *symbols, size_t count) {
    JsonValue out = {0};
    json_set_array(&out);
    typedef ARRAY(JsonValue) SymbolNodes;
    SymbolNodes nodes = ARRAY_INIT;
    array_resize(&nodes, count);
    for (size_t i = count; i-- > 0;) {
        const TclWireSymbol *symbol = &symbols[i];
        JsonValue node = {0};
        string(&node, "name", symbol->name);
        if (symbol->detail.len) string(&node, "detail", symbol->detail);
        number(&node, "kind", symbol->kind);
        *json_object_set(&node, SV_LIT("range")) = range(symbol->range);
        *json_object_set(&node, SV_LIT("selectionRange")) = range(symbol->selection);
        if (nodes.items[i].type != JSON_NULL) {
            *json_object_set(&node, SV_LIT("children")) = nodes.items[i];
            nodes.items[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < count)
            *json_array_push(&nodes.items[symbol->parent]) = node;
        else
            nodes.items[i] = node;
    }
    for (size_t i = 0; i < count; ++i) {
        if (symbols[i].parent < 0 && nodes.items[i].type == JSON_OBJECT)
            *json_array_push(&out) = nodes.items[i];
        else
            json_free(&nodes.items[i]);
    }
    array_free(&nodes);
    return out;
}

void tcl_wire_fold(JsonValue *array, int start, int end, StrView kind) {
    JsonValue *out = json_array_push(array);
    number(out, "startLine", start);
    number(out, "endLine", end);
    if (kind.len) string(out, "kind", kind);
}

void tcl_wire_location(JsonValue *array, StrView uri, TclWireRange span) {
    JsonValue *out = json_array_push(array);
    string(out, "uri", uri);
    *json_object_set(out, SV_LIT("range")) = range(span);
}

void tcl_wire_highlight(JsonValue *array, TclWireRange span, bool definition) {
    JsonValue *out = json_array_push(array);
    *json_object_set(out, SV_LIT("range")) = range(span);
    number(out, "kind", definition ? 3 : 2);
}

JsonValue tcl_wire_rename_target(TclWireRange span, StrView placeholder) {
    JsonValue out = {0};
    *json_object_set(&out, SV_LIT("range")) = range(span);
    string(&out, "placeholder", placeholder);
    return out;
}

void tcl_wire_edit(JsonValue *array, TclWireRange span, StrView text) {
    JsonValue *out = json_array_push(array);
    *json_object_set(out, SV_LIT("range")) = range(span);
    string(out, "newText", text);
}

JsonValue tcl_wire_rename(StrView uri, JsonValue edits) {
    JsonValue out = {0};
    *json_object_set(json_object_set(&out, SV_LIT("changes")), uri) = edits;
    return out;
}

JsonValue tcl_wire_signature(StrView label, StrView documentation, const StrView *params,
                             size_t count, int active) {
    JsonValue out = {0};
    JsonValue *signature = json_array_push(json_object_set(&out, SV_LIT("signatures")));
    string(signature, "label", label);
    if (documentation.len)
        *json_object_set(signature, SV_LIT("documentation")) = markdown(documentation);
    JsonValue *parameters = json_object_set(signature, SV_LIT("parameters"));
    json_set_array(parameters);
    for (size_t i = 0; i < count; ++i) string(json_array_push(parameters), "label", params[i]);
    number(&out, "activeSignature", 0);
    number(&out, "activeParameter", active);
    return out;
}
