#include "julia_lsp_responses.h"

#include "base/array.h"

#define NUMBER(obj, key, value) json_set_number(json_object_set((obj), SV_LIT(key)), (value))
#define STRING(obj, key, value) json_set_string(json_object_set((obj), SV_LIT(key)), (value))
#define CHILD(obj, key) (*json_object_set((obj), SV_LIT(key)))

static JsonValue array(void) {
    JsonValue out = {0};
    json_set_array(&out);
    return out;
}

static JsonValue position(int line, int column) {
    JsonValue out = {0};
    NUMBER(&out, "line", line);
    NUMBER(&out, "character", column);
    return out;
}

static JsonValue range_json(JuliaWireRange range) {
    JsonValue out = {0};
    CHILD(&out, "start") = position(range.line, range.column);
    CHILD(&out, "end") = position(range.end_line, range.end_column);
    return out;
}

static JsonValue markdown(StrView text) {
    JsonValue out = {0};
    STRING(&out, "kind", SV_LIT("markdown"));
    STRING(&out, "value", text);
    return out;
}

JsonValue julia_lsp_diagnostics_json(const JuliaWireResult *result) {
    JsonValue out = array();
    for (size_t i = 0; i < result->count; ++i) {
        const JuliaWireDiagnostic *diag = &result->data.diagnostics[i];
        JsonValue *value = json_array_push(&out);
        CHILD(value, "range") = range_json(diag->range);
        NUMBER(value, "severity", diag->severity);
        STRING(value, "code", diag->code);
        STRING(value, "source", SV_LIT("julia"));
        STRING(value, "message", diag->message);
        if (diag->unnecessary || diag->deprecated) {
            JsonValue tags = array();
            if (diag->unnecessary) json_set_number(json_array_push(&tags), 1);
            if (diag->deprecated) json_set_number(json_array_push(&tags), 2);
            CHILD(value, "tags") = tags;
        }
    }
    return out;
}

static JsonValue completion_json(const JuliaWireQuery *query, const JuliaWireResult *result) {
    JsonValue items = array();
    for (size_t i = 0; i < result->count; ++i) {
        const JuliaWireCompletion *item = &result->data.completions[i];
        JsonValue *value = json_array_push(&items);
        STRING(value, "label", item->label);
        NUMBER(value, "kind", item->kind);
        STRING(value, "insertText", item->insert_text);
        NUMBER(value, "insertTextFormat", 1);
        if (item->detail.len) STRING(value, "detail", item->detail);
        if (item->documentation.len) CHILD(value, "documentation") = markdown(item->documentation);
        Str order = str_printf("%04zu", i);
        STRING(value, "sortText", str_view(&order));
        str_free(&order);
        JsonValue edit = {0};
        CHILD(&edit, "range") = range_json((JuliaWireRange){query->line, item->start, query->line, item->end});
        STRING(&edit, "newText", item->insert_text);
        CHILD(value, "textEdit") = edit;
    }
    JsonValue out = {0};
    json_set_bool(json_object_set(&out, SV_LIT("isIncomplete")), false);
    CHILD(&out, "items") = items;
    return out;
}

static JsonValue symbols_json(const JuliaWireResult *result) {
    JsonValue *nodes = xcalloc(result->count, sizeof(*nodes));
    for (size_t i = result->count; i > 0;) {
        const JuliaWireSymbol *symbol = &result->data.symbols[--i];
        JsonValue entry = {0};
        STRING(&entry, "name", symbol->name);
        if (symbol->detail.len) STRING(&entry, "detail", symbol->detail);
        NUMBER(&entry, "kind", symbol->kind);
        CHILD(&entry, "range") = range_json(symbol->range);
        CHILD(&entry, "selectionRange") = range_json(symbol->selection);
        if (nodes[i].type != JSON_NULL) {
            CHILD(&entry, "children") = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < result->count)
            *json_array_push(&nodes[symbol->parent]) = entry;
        else
            nodes[i] = entry;
    }
    JsonValue out = array();
    for (size_t i = 0; i < result->count; ++i) {
        if (result->data.symbols[i].parent < 0 && nodes[i].type == JSON_OBJECT)
            *json_array_push(&out) = nodes[i];
        else
            json_free(&nodes[i]);
    }
    free(nodes);
    return out;
}

static JsonValue folds_json(const JuliaWireResult *result) {
    JsonValue out = array();
    for (size_t i = 0; i < result->count; ++i) {
        const JuliaWireFold *fold = &result->data.folds[i];
        JsonValue *value = json_array_push(&out);
        NUMBER(value, "startLine", fold->start);
        NUMBER(value, "endLine", fold->end);
        if (fold->kind.len) STRING(value, "kind", fold->kind);
    }
    return out;
}

static JsonValue locations_json(const JuliaWireQuery *query, const JuliaWireResult *result) {
    if (!result->count) return (JsonValue){0};
    JsonValue out = array();
    for (size_t i = 0; i < result->count; ++i) {
        const JuliaWireLocation *location = &result->data.locations[i];
        JsonValue *value = json_array_push(&out);
        if (!location->path.len) {
            STRING(value, "uri", query->uri);
        } else {
            Str uri = str_from_cstr("file://");
            str_append(&uri, location->path);
            STRING(value, "uri", str_view(&uri));
            str_free(&uri);
        }
        CHILD(value, "range") = range_json(location->range);
    }
    return out;
}

static JsonValue references_json(const JuliaWireQuery *query, const JuliaWireResult *result, bool highlights) {
    JsonValue out = array();
    for (size_t i = 0; i < result->count; ++i) {
        const JuliaWireReference *ref = &result->data.references[i];
        if (!highlights && ref->is_definition && !query->include_declaration) continue;
        JsonValue *value = json_array_push(&out);
        if (highlights) NUMBER(value, "kind", ref->is_definition ? 3 : 2);
        else STRING(value, "uri", query->uri);
        CHILD(value, "range") = range_json(ref->range);
    }
    return out;
}

static JsonValue signature_json(const JuliaWireSignature *help) {
    if (!help->found) return (JsonValue){0};
    JsonValue parameters = array();
    for (size_t i = 0; i < help->param_count; ++i) STRING(json_array_push(&parameters), "label", help->params[i]);
    JsonValue signature = {0};
    STRING(&signature, "label", help->label);
    if (help->documentation.len) CHILD(&signature, "documentation") = markdown(help->documentation);
    CHILD(&signature, "parameters") = parameters;
    JsonValue signatures = array();
    *json_array_push(&signatures) = signature;
    JsonValue out = {0};
    CHILD(&out, "signatures") = signatures;
    NUMBER(&out, "activeSignature", 0);
    NUMBER(&out, "activeParameter", help->active);
    return out;
}

static JsonValue edits_json(const JuliaWireResult *result) {
    JsonValue out = array();
    for (size_t i = 0; i < result->count; ++i) {
        const JuliaWireEdit *edit = &result->data.edits[i];
        JsonValue *value = json_array_push(&out);
        CHILD(value, "range") = range_json(edit->range);
        STRING(value, "newText", edit->text);
    }
    return out;
}

JsonValue julia_lsp_result_json(const JuliaWireQuery *query, const JuliaWireResult *result) {
    JsonValue out = {0};
    switch (query->method) {
    case JULIA_WIRE_COMPLETION: return completion_json(query, result);
    case JULIA_WIRE_SYMBOLS: return symbols_json(result);
    case JULIA_WIRE_FOLDS: return folds_json(result);
    case JULIA_WIRE_DEFINITION: return locations_json(query, result);
    case JULIA_WIRE_REFERENCES: return references_json(query, result, false);
    case JULIA_WIRE_HIGHLIGHTS: return references_json(query, result, true);
    case JULIA_WIRE_SIGNATURE: return signature_json(&result->data.signature);
    case JULIA_WIRE_HOVER:
        if (result->data.target.found) {
            CHILD(&out, "contents") = markdown(result->data.target.text);
            CHILD(&out, "range") = range_json(result->data.target.range);
        }
        return out;
    case JULIA_WIRE_PREPARE_RENAME:
        if (result->data.target.found) {
            CHILD(&out, "range") = range_json(result->data.target.range);
            STRING(&out, "placeholder", result->data.target.text);
        }
        return out;
    case JULIA_WIRE_RENAME: {
        JsonValue changes = {0};
        *json_object_set(&changes, query->uri) = edits_json(result);
        CHILD(&out, "changes") = changes;
        return out;
    }
    case JULIA_WIRE_FORMAT: return edits_json(result);
    }
    return out;
}
