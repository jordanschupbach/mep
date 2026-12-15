#include "python_lsp_responses.h"

static JsonValue position(int line, int col) {
    JsonValue result = {0};
    json_set_number(json_object_set(&result, SV_LIT("line")), line);
    json_set_number(json_object_set(&result, SV_LIT("character")), col);
    return result;
}

static JsonValue range(int start_line, int start_col, int end_line, int end_col) {
    JsonValue result = {0};
    *json_object_set(&result, SV_LIT("start")) = position(start_line, start_col);
    *json_object_set(&result, SV_LIT("end")) = position(end_line, end_col);
    return result;
}

JsonValue python_wire_range(int line, int start, int end) {
    return range(line, start, line, end);
}

JsonValue python_wire_diagnostics(StrView uri, const PythonTreeDiagnostics *diagnostics) {
    JsonValue result = {0};
    json_set_string(json_object_set(&result, SV_LIT("uri")), uri);
    JsonValue *items = json_object_set(&result, SV_LIT("diagnostics"));
    json_set_array(items);
    for (size_t i = 0; i < diagnostics->len; ++i) {
        const PythonTreeDiagnostic *diag = &diagnostics->items[i];
        JsonValue *item = json_array_push(items);
        *json_object_set(item, SV_LIT("range")) = python_wire_range(diag->line, diag->col_start, diag->col_end);
        json_set_number(json_object_set(item, SV_LIT("severity")), diag->severity);
        json_set_string(json_object_set(item, SV_LIT("code")), sv_from_cstr(diag->code));
        json_set_string(json_object_set(item, SV_LIT("source")), SV_LIT("python"));
        json_set_string(json_object_set(item, SV_LIT("message")), str_view(&diag->message));
    }
    return result;
}

JsonValue python_wire_completion(int line, const PythonCompletions *items) {
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    JsonValue *array = json_object_set(&result, SV_LIT("items"));
    json_set_array(array);
    for (size_t i = 0; i < items->len; ++i) {
        const PythonCompletion *completion = &items->items[i];
        JsonValue *item = json_array_push(array);
        StrView text = str_view(&completion->insert_text);
        json_set_string(json_object_set(item, SV_LIT("label")), str_view(&completion->label));
        json_set_number(json_object_set(item, SV_LIT("kind")), completion->kind);
        json_set_string(json_object_set(item, SV_LIT("insertText")), text);
        json_set_number(json_object_set(item, SV_LIT("insertTextFormat")), 1);
        if (completion->detail.len) {
            json_set_string(json_object_set(item, SV_LIT("detail")), str_view(&completion->detail));
        }
        if (completion->documentation.len) {
            json_set_string(json_object_set(item, SV_LIT("documentation")), str_view(&completion->documentation));
        }
        Str order = str_printf("%04zu", i);
        json_set_string(json_object_set(item, SV_LIT("sortText")), str_view(&order));
        str_free(&order);
        JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
        *json_object_set(edit, SV_LIT("range")) =
            python_wire_range(line, completion->replace_start, completion->replace_end);
        json_set_string(json_object_set(edit, SV_LIT("newText")), text);
    }
    return result;
}

JsonValue python_wire_hover(const PythonHover *hover) {
    JsonValue result = {0};
    if (!hover->text.len) return result;
    JsonValue *contents = json_object_set(&result, SV_LIT("contents"));
    json_set_string(json_object_set(contents, SV_LIT("kind")), SV_LIT("plaintext"));
    json_set_string(json_object_set(contents, SV_LIT("value")), str_view(&hover->text));
    *json_object_set(&result, SV_LIT("range")) = python_wire_range(hover->line, hover->col_start, hover->col_end);
    return result;
}

typedef ARRAY(size_t) SymbolChildren;

static JsonValue symbol_node(PythonLspSource source, const PythonSymbols *symbols,
                             const SymbolChildren *children, size_t index) {
    const PythonSymbol *symbol = &symbols->items[index];
    JsonValue result = {0};
    json_set_string(json_object_set(&result, SV_LIT("name")), symbol->name);
    if (symbol->detail.len) json_set_string(json_object_set(&result, SV_LIT("detail")), str_view(&symbol->detail));
    json_set_number(json_object_set(&result, SV_LIT("kind")), symbol->kind);
    size_t end = (size_t)symbol->line_end;
    if (end >= source.count) end = source.count ? source.count - 1 : 0;
    int end_col = source.count ? (int)source.lines[end].len : 0;
    *json_object_set(&result, SV_LIT("range")) = range(symbol->line_start, 0, (int)end, end_col);
    *json_object_set(&result, SV_LIT("selectionRange")) =
        python_wire_range(symbol->sel_line, symbol->sel_col_start, symbol->sel_col_end);
    if (children[index].len) {
        JsonValue *kids = json_object_set(&result, SV_LIT("children"));
        for (size_t i = 0; i < children[index].len; ++i) {
            *json_array_push(kids) = symbol_node(source, symbols, children, children[index].items[i]);
        }
    }
    return result;
}

JsonValue python_wire_symbols(PythonLspSource source, const PythonSymbols *symbols) {
    JsonValue result = {0};
    json_set_array(&result);
    ARRAY(SymbolChildren) children = {0};
    array_resize(&children, symbols->len);
    for (size_t i = 0; i < symbols->len; ++i) {
        int parent = symbols->items[i].parent;
        if (parent >= 0 && (size_t)parent < symbols->len) array_push(&children.items[parent], i);
    }
    for (size_t i = 0; i < symbols->len; ++i) {
        if (symbols->items[i].parent < 0) *json_array_push(&result) = symbol_node(source, symbols, children.items, i);
    }
    for (size_t i = 0; i < children.len; ++i) array_free(&children.items[i]);
    array_free(&children);
    return result;
}

JsonValue python_wire_folds(const PythonFolds *folds) {
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < folds->len; ++i) {
        const PythonFold *fold = &folds->items[i];
        JsonValue *item = json_array_push(&result);
        json_set_number(json_object_set(item, SV_LIT("startLine")), fold->start_line);
        json_set_number(json_object_set(item, SV_LIT("endLine")), fold->end_line);
        if (fold->kind && *fold->kind) json_set_string(json_object_set(item, SV_LIT("kind")), sv_from_cstr(fold->kind));
    }
    return result;
}

JsonValue python_wire_signature(const PythonSignature *signature) {
    JsonValue result = {0};
    if (!signature->label.len) return result;
    JsonValue *item = json_array_push(json_object_set(&result, SV_LIT("signatures")));
    json_set_string(json_object_set(item, SV_LIT("label")), str_view(&signature->label));
    if (signature->documentation.len) {
        json_set_string(json_object_set(item, SV_LIT("documentation")), str_view(&signature->documentation));
    }
    JsonValue *parameters = json_object_set(item, SV_LIT("parameters"));
    json_set_array(parameters);
    for (size_t i = 0; i < signature->params.len; ++i) {
        JsonValue *param = json_array_push(parameters);
        json_set_string(json_object_set(param, SV_LIT("label")), str_view(&signature->params.items[i]));
    }
    json_set_number(json_object_set(&result, SV_LIT("activeSignature")), 0);
    json_set_number(json_object_set(&result, SV_LIT("activeParameter")), signature->active_param);
    return result;
}

JsonValue python_wire_semantic(const PythonSemanticData *data) {
    JsonValue result = {0};
    JsonValue *array = json_object_set(&result, SV_LIT("data"));
    json_set_array(array);
    for (size_t i = 0; i < data->len; ++i) json_set_number(json_array_push(array), data->items[i]);
    return result;
}

JsonValue python_wire_references(StrView uri, const PythonReferences *refs, bool include_declaration) {
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < refs->refs.len; ++i) {
        const PythonReference *ref = &refs->refs.items[i];
        if (ref->is_write && !include_declaration) continue;
        JsonValue *item = json_array_push(&result);
        json_set_string(json_object_set(item, SV_LIT("uri")), uri);
        *json_object_set(item, SV_LIT("range")) = python_wire_range(ref->line, ref->col_start, ref->col_end);
    }
    return result;
}

JsonValue python_wire_highlights(const PythonReferences *refs) {
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < refs->refs.len; ++i) {
        const PythonReference *ref = &refs->refs.items[i];
        JsonValue *item = json_array_push(&result);
        *json_object_set(item, SV_LIT("range")) = python_wire_range(ref->line, ref->col_start, ref->col_end);
        json_set_number(json_object_set(item, SV_LIT("kind")), ref->is_write ? 3 : 2);
    }
    return result;
}
