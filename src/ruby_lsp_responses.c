#include "ruby_lsp_responses.h"

#include "base/mem.h"

#include <limits.h>
#include <stdlib.h>

static void text(JsonValue *value, const char *key, StrView content) {
    json_set_string(json_object_set(value, sv_from_cstr(key)), content);
}

static void number(JsonValue *value, const char *key, int n) {
    json_set_number(json_object_set(value, sv_from_cstr(key)), n);
}

static void put(JsonValue *value, const char *key, JsonValue content) {
    *json_object_set(value, sv_from_cstr(key)) = content;
}

static JsonValue array(void) {
    JsonValue result = {0};
    json_set_array(&result);
    return result;
}

static JsonValue position(int line, int col) {
    JsonValue result = {0};
    number(&result, "line", line);
    number(&result, "character", col);
    return result;
}

static JsonValue range(RubyWireRange selection) {
    JsonValue result = {0};
    put(&result, "start", position(selection.line, selection.col));
    put(&result, "end", position(selection.end_line, selection.end_col));
    return result;
}

static JsonValue markdown(StrView contents) {
    JsonValue result = {0};
    text(&result, "kind", SV_LIT("markdown"));
    text(&result, "value", contents);
    return result;
}

static JsonValue edit(RubyWireRange selection, StrView replacement) {
    JsonValue result = {0};
    put(&result, "range", range(selection));
    text(&result, "newText", replacement);
    return result;
}

JsonValue ruby_wire_diagnostics_json(const RubyWireDiagnostic *items, size_t count) {
    JsonValue result = array();
    for (size_t i = 0; i < count; ++i) {
        const RubyWireDiagnostic *item = &items[i];
        JsonValue *out = json_array_push(&result);
        put(out, "range", range(item->range));
        number(out, "severity", item->severity);
        text(out, "code", item->code);
        text(out, "source", SV_LIT("ruby"));
        text(out, "message", item->message);
        if (item->unnecessary || item->deprecated) {
            JsonValue tags = array();
            if (item->unnecessary) json_set_number(json_array_push(&tags), 1);
            if (item->deprecated) json_set_number(json_array_push(&tags), 2);
            put(out, "tags", tags);
        }
    }
    return result;
}

JsonValue ruby_wire_completion_json(const RubyWireCompletion *items, size_t count, int line) {
    JsonValue values = array();
    for (size_t i = 0; i < count; ++i) {
        const RubyWireCompletion *item = &items[i];
        JsonValue *out = json_array_push(&values);
        text(out, "label", item->label);
        number(out, "kind", item->kind);
        text(out, "insertText", item->insert_text);
        number(out, "insertTextFormat", 1);
        if (item->detail.len) text(out, "detail", item->detail);
        if (item->documentation.len) put(out, "documentation", markdown(item->documentation));
        Str sort = {0};
        str_appendf(&sort, "%04zu", i);
        text(out, "sortText", str_view(&sort));
        str_free(&sort);
        RubyWireRange selection = {line, item->start, line, item->end};
        put(out, "textEdit", edit(selection, item->insert_text));
    }
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    put(&result, "items", values);
    return result;
}

JsonValue ruby_wire_hover_json(RubyWireRange selection, StrView contents) {
    JsonValue result = {0};
    put(&result, "contents", markdown(contents));
    put(&result, "range", range(selection));
    return result;
}

JsonValue ruby_wire_symbols_json(const RubyWireSymbol *items, size_t count) {
    JsonValue *nodes = xcalloc(count, sizeof(*nodes));
    for (size_t i = count; i-- > 0;) {
        const RubyWireSymbol *item = &items[i];
        JsonValue node = {0};
        text(&node, "name", item->name);
        if (item->detail.len) text(&node, "detail", item->detail);
        number(&node, "kind", item->kind);
        put(&node, "range", range(item->range));
        put(&node, "selectionRange", range(item->selection));
        if (nodes[i].type != JSON_NULL) {
            put(&node, "children", nodes[i]);
            nodes[i] = (JsonValue){0};
        }
        if (item->parent >= 0 && (size_t)item->parent < i) {
            *json_array_push(&nodes[item->parent]) = node;
        } else {
            nodes[i] = node;
        }
    }
    JsonValue result = array();
    for (size_t i = 0; i < count; ++i) {
        if (items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&result) = nodes[i];
        } else {
            json_free(&nodes[i]);
        }
    }
    free(nodes);
    return result;
}

JsonValue ruby_wire_folds_json(const RubyWireFold *items, size_t count) {
    JsonValue result = array();
    for (size_t i = 0; i < count; ++i) {
        JsonValue *out = json_array_push(&result);
        number(out, "startLine", items[i].start);
        number(out, "endLine", items[i].end);
        if (items[i].kind.len) text(out, "kind", items[i].kind);
    }
    return result;
}

JsonValue ruby_wire_locations_json(const RubyWireLocation *items, size_t count, StrView uri) {
    if (!count) return (JsonValue){0};
    JsonValue result = array();
    for (size_t i = 0; i < count; ++i) {
        JsonValue *out = json_array_push(&result);
        if (items[i].path.len) {
            Str path = str_from(SV_LIT("file://"));
            str_append(&path, items[i].path);
            text(out, "uri", str_view(&path));
            str_free(&path);
        } else {
            text(out, "uri", uri);
        }
        put(out, "range", range(items[i].range));
    }
    return result;
}

JsonValue ruby_wire_references_json(const RubyWireReference *items, size_t count,
                                   const RubyWireQuery *query, bool highlights) {
    JsonValue result = array();
    for (size_t i = 0; i < count; ++i) {
        if (!highlights && items[i].definition && !query->include_declaration) continue;
        JsonValue *out = json_array_push(&result);
        if (!highlights) text(out, "uri", query->uri);
        put(out, "range", range(items[i].range));
        if (highlights) number(out, "kind", items[i].definition ? 3 : 2);
    }
    return result;
}

JsonValue ruby_wire_prepare_rename_json(RubyWireRange selection, StrView placeholder) {
    JsonValue result = {0};
    put(&result, "range", range(selection));
    text(&result, "placeholder", placeholder);
    return result;
}

JsonValue ruby_wire_edits_json(const RubyWireEdit *items, size_t count, const StrView *rename_uri) {
    JsonValue values = array();
    for (size_t i = 0; i < count; ++i) {
        *json_array_push(&values) = edit(items[i].range, items[i].text);
    }
    if (!rename_uri) return values;
    JsonValue result = {0};
    JsonValue *changes = json_object_set(&result, SV_LIT("changes"));
    *json_object_set(changes, *rename_uri) = values;
    return result;
}

JsonValue ruby_wire_signatures_json(const RubyWireSignature *items, size_t count,
                                   int active_signature, int active_param) {
    JsonValue signatures = array();
    for (size_t i = 0; i < count; ++i) {
        JsonValue *out = json_array_push(&signatures);
        const RubyWireSignature *sig = &items[i];
        text(out, "label", sig->label);
        if (sig->documentation.len) put(out, "documentation", markdown(sig->documentation));
        JsonValue params = array();
        for (size_t j = 0; j < sig->count; ++j) {
            const RubyWireParameter *param = &sig->parameters[j];
            JsonValue *entry = json_array_push(&params);
            text(entry, "label", param->label);
            if (param->documentation.len) put(entry, "documentation", markdown(param->documentation));
        }
        put(out, "parameters", params);
    }
    JsonValue result = {0};
    put(&result, "signatures", signatures);
    number(&result, "activeSignature", active_signature);
    number(&result, "activeParameter", active_param);
    return result;
}

static const JsonValue *member(const JsonValue *value, const char *key) {
    return value ? json_object_get(value, sv_from_cstr(key)) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int integer(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    double n = value->number;
    return n > (double)INT_MIN - 1 && n < (double)INT_MAX + 1 ? (int)n : INT_MIN;
}

JsonValue ruby_wire_query(const RubyWireDocument *doc, RubyWireRequest request, const JsonValue *params, Str *error) {
    const JsonValue *position_value = member(params, "position");
    const JsonValue *context = member(params, "context");
    const JsonValue *declaration = member(context, "includeDeclaration");
    RubyWireQuery query = {
        .uri = string_value(member(member(params, "textDocument"), "uri")),
        .new_name = string_value(member(params, "newName")),
        .line = integer(member(position_value, "line")),
        .col = integer(member(position_value, "character")),
        .include_declaration = !context || (declaration && declaration->type == JSON_BOOL && declaration->boolean),
    };
    return ruby_wire_analysis_query(doc, request, &query, error);
}
