#include "csharp_lsp_edits.h"
#include "csharp_lsp_features.h"
#include "csharp_lsp_folds.h"
#include "csharp_lsp_project.h"
#include "lsp_documents.h"
#include "csharp_lsp_server_responses.h"

#include "rpc_json.h"
#include "base/mem.h"

#include <stdlib.h>

static void position(JsonValue* item, int line, int character) {
    json_set_number(json_object_set(item, SV_LIT("line")), line);
    json_set_number(json_object_set(item, SV_LIT("character")), character);
}

void cs_lsp_json_range(JsonValue* value, CsLspDiagnosticRange range) {
    position(json_object_set(value, SV_LIT("start")), range.start_line, range.start_col);
    position(json_object_set(value, SV_LIT("end")), range.end_line, range.end_col);
}

void cs_lsp_publish_diagnostics(StrView uri, JsonValue diagnostics) {
    JsonValue params = {0};
    json_set_string(json_object_set(&params, SV_LIT("uri")), uri);
    *json_object_set(&params, SV_LIT("diagnostics")) = diagnostics;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

static StrView stored_line(const void* context, size_t index) {
    const StrList* lines = context;
    return str_view(&lines->items[index]);
}

static bool parse_lines(const StrList* lines, CsParsedTree* tree) {
    Str text = STR_INIT;
    if (lines) cs_lsp_doc_join_lines(lines, lines->len, stored_line, &text);
    bool parsed = cs_parse_language_utf8(tree, str_cstr(&text), text.len);
    str_free(&text);
    return parsed;
}

void cs_lsp_index_document(CsLspProject* project, StrView path, const StrList* lines) {
    CsParsedTree tree = {0};
    if (parse_lines(lines, &tree)) cs_lsp_project_store_update(project, path, &tree);
    cs_parsed_tree_free(&tree);
}

static bool collect_diagnostics(const StrList* lines, CsLspDiagnosticRows* rows) {
    CsParsedTree tree = {0};
    bool parsed = parse_lines(lines, &tree);
    if (parsed) cs_lsp_run_diagnostics(&tree, rows);
    cs_parsed_tree_free(&tree);
    return parsed;
}

void cs_lsp_publish_document_diagnostics(StrView uri, const StrList* lines) {
    JsonValue result = {0};
    json_set_array(&result);
    CsLspDiagnosticRows rows = {0};
    collect_diagnostics(lines, &rows);
    for (size_t i = 0; i < rows.len; ++i) {
        const CsLspDiagnosticRow* row = &rows.items[i];
        cs_lsp_json_diagnostic(json_array_push(&result), row->range, row->severity,
                               str_view(&row->code), str_view(&row->message), row->unnecessary);
    }
    cs_lsp_free_diagnostics(&rows);
    cs_lsp_publish_diagnostics(uri, result);
}

bool cs_lsp_lint_source(const char* path, StrView text, Str* output) {
    StrList lines = lsp_document_lines(text);
    CsLspDiagnosticRows rows = {0};
    bool failed = !collect_diagnostics(&lines, &rows);
    strlist_free(&lines);
    Str formatted = STR_INIT;
    for (size_t i = 0; i < rows.len; ++i) {
        const CsLspDiagnosticRow* row = &rows.items[i];
        str_truncate(&formatted, 0);
        cs_lsp_render_diagnostic(sv_from_cstr(path), row->range.start_line, row->range.start_col,
                                  row->severity, str_view(&row->message), str_view(&row->code), &formatted);
        str_append_cstr(output, str_cstr(&formatted));
        str_append_cstr(output, "\n");
        failed |= cs_lsp_diagnostic_fails(row->severity);
    }
    str_free(&formatted);
    cs_lsp_free_diagnostics(&rows);
    return failed;
}

void cs_lsp_json_diagnostic(JsonValue* item, CsLspDiagnosticRange range, int severity, StrView code,
                            StrView message, bool unnecessary) {
    cs_lsp_json_range(json_object_set(item, SV_LIT("range")), range);
    json_set_number(json_object_set(item, SV_LIT("severity")), severity);
    json_set_string(json_object_set(item, SV_LIT("code")), code);
    json_set_string(json_object_set(item, SV_LIT("source")), SV_LIT("csharp"));
    json_set_string(json_object_set(item, SV_LIT("message")), message);
    if (unnecessary) {
        JsonValue* tags = json_object_set(item, SV_LIT("tags"));
        json_set_number(json_array_push(tags), 1);  // DiagnosticTag.Unnecessary.
    }
}

static CsLspDiagnosticRange occurrence_range(CsSourceRange range) {
    return (CsLspDiagnosticRange){range.start_line, range.start_col, range.end_line, range.end_col};
}

typedef struct {
    const CsSourceIndex* positions;
    const CsLspSymbolRows* rows;
    const StrList* lines;
} DocumentSymbols;

static CsLspWireSymbol document_symbol(const void* context, size_t index) {
    const DocumentSymbols* doc = context;
    const CsLspSymbolRow* row = &doc->rows->items[index];
    CsSourceRange range = cs_source_range(doc->positions, row->range.start, row->range.end);
    CsSourceRange selection = cs_source_range(doc->positions, row->selection.start, row->selection.end);
    return (CsLspWireSymbol){
        str_view(&row->name), str_view(&row->detail), row->kind, row->parent,
        range.start_line, range.end_line, occurrence_range(selection),
    };
}

static size_t symbol_line_length(const void* context, size_t index) {
    const DocumentSymbols* doc = context;
    return doc->lines ? doc->lines->items[index].len : 0;
}

JsonValue cs_lsp_document_symbols(const StrList* lines) {
    CsParsedTree tree = {0};
    CsLspSymbolRows rows = {0};
    if (parse_lines(lines, &tree)) {
        const CsGreenText text = {tree.source.text, tree.source.length};
        cs_lsp_collect_symbols(&cs_lsp_symbol_ops, text, tree.root, &rows);
    }
    const DocumentSymbols doc = {&tree.source.index, &rows, lines};
    JsonValue result = cs_lsp_json_symbols(&doc, rows.len, lines ? lines->len : 1,
                                           document_symbol, symbol_line_length);
    cs_lsp_free_symbols(&rows);
    cs_parsed_tree_free(&tree);
    return result;
}

JsonValue cs_lsp_folding_ranges(const StrList* lines) {
    CsParsedTree tree = {0};
    CsLspFoldRecords rows = {0};
    if (parse_lines(lines, &tree))
        cs_lsp_document_folds(&tree, lines, lines ? lines->len : 0, stored_line, &rows);
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < rows.len; ++i) {
        const CsLspFoldRecord* row = &rows.items[i];
        cs_lsp_json_fold(json_array_push(&result), row->start_line, row->end_line, sv_from_cstr(row->kind));
    }
    cs_lsp_free_folds(&rows);
    cs_parsed_tree_free(&tree);
    return result;
}

JsonValue cs_lsp_formatting(const StrList* lines) {
    Str empty = STR_INIT;
    const StrList fallback = {.items = &empty, .len = 1};
    if (!lines) lines = &fallback;
    CsLspFormatEdit edit;
    JsonValue result = {0};
    json_set_array(&result);
    if (cs_lsp_format_edit(lines, lines->len, stored_line, &edit)) {
        CsLspDiagnosticRange range = {.start_line = edit.start_line, .end_line = edit.end_line};
        cs_lsp_json_edit(json_array_push(&result), range, str_view(&edit.text));
    }
    str_free(&edit.text);
    return result;
}

void cs_lsp_reply_occurrences(const JsonValue* id, CsLspServerMethod method,
                               const CsLspServerParams* params, const StrList* lines) {
    if (method == CS_LSP_SERVER_RENAME && !cs_lsp_valid_rename(params->new_name)) {
        Str error = str_from(SV_LIT("'"));
        str_append(&error, params->new_name);
        str_append_cstr(&error, "' is not a valid C# identifier");
        rpc_json_reply_error(id, -32803, str_view(&error));
        str_free(&error);
        return;
    }

    CsParsedTree tree = {0};
    CsLspOccurrences occurrences = {0};
    const CsPositionedNode* token = NULL;
    bool found = false;
    if (parse_lines(lines, &tree)) {
        int position = cs_source_offset_of(&tree.source.index, params->line, params->column);
        token = cs_lsp_token_at(&cs_tree_token_reader, tree.tokens.data, tree.tokens.count, position);
        found = cs_lsp_occurrences(&tree, token, &occurrences);
    }

    JsonValue result = {0};
    if (method == CS_LSP_SERVER_PREPARE_RENAME) {
        if (found) {
            Str name = STR_INIT;
            cs_lsp_doc_token_value(token->green, &name);
            cs_lsp_json_rename_target(&result, occurrence_range(occurrences.target), str_view(&name));
            str_free(&name);
        }
    } else {
        json_set_array(&result);
        for (size_t i = 0; i < occurrences.len; ++i) {
            const CsLspOccurrence* row = &occurrences.items[i];
            CsLspDiagnosticRange range = occurrence_range(row->range);
            if (method == CS_LSP_SERVER_REFERENCES) {
                if (params->include_declaration || !row->declaration)
                    cs_lsp_json_location(json_array_push(&result), params->uri, range);
            } else if (method == CS_LSP_SERVER_HIGHLIGHTS) {
                cs_lsp_json_highlight(json_array_push(&result), range, row->declaration || row->write);
            } else {
                cs_lsp_json_edit(json_array_push(&result), range, params->new_name);
            }
        }
    }

    cs_lsp_occurrences_free(&occurrences);
    cs_parsed_tree_free(&tree);
    if (method == CS_LSP_SERVER_RENAME) {
        if (!found) {
            json_free(&result);
            rpc_json_reply_error(id, -32803, SV_LIT("Nothing to rename here"));
            return;
        }
        result = cs_lsp_json_workspace_edit(params->uri, result);
    }
    rpc_json_reply(id, result);
}

void cs_lsp_json_location(JsonValue* item, StrView uri, CsLspDiagnosticRange range) {
    json_set_string(json_object_set(item, SV_LIT("uri")), uri);
    cs_lsp_json_range(json_object_set(item, SV_LIT("range")), range);
}

void cs_lsp_json_highlight(JsonValue* item, CsLspDiagnosticRange range, bool write) {
    cs_lsp_json_range(json_object_set(item, SV_LIT("range")), range);
    json_set_number(json_object_set(item, SV_LIT("kind")), write ? 3 : 2);
}

void cs_lsp_json_edit(JsonValue* item, CsLspDiagnosticRange range, StrView text) {
    cs_lsp_json_range(json_object_set(item, SV_LIT("range")), range);
    json_set_string(json_object_set(item, SV_LIT("newText")), text);
}

void cs_lsp_json_fold(JsonValue* item, int start_line, int end_line, StrView kind) {
    json_set_number(json_object_set(item, SV_LIT("startLine")), start_line);
    json_set_number(json_object_set(item, SV_LIT("endLine")), end_line);
    if (kind.len) json_set_string(json_object_set(item, SV_LIT("kind")), kind);
}

void cs_lsp_json_rename_target(JsonValue* item, CsLspDiagnosticRange range, StrView placeholder) {
    cs_lsp_json_range(json_object_set(item, SV_LIT("range")), range);
    json_set_string(json_object_set(item, SV_LIT("placeholder")), placeholder);
}

JsonValue cs_lsp_json_workspace_edit(StrView uri, JsonValue edits) {
    JsonValue result = {0};
    JsonValue* changes = json_object_set(&result, SV_LIT("changes"));
    *json_object_set(changes, uri) = edits;
    return result;
}

void cs_lsp_json_hover(JsonValue* item, CsLspDiagnosticRange range, StrView markdown) {
    JsonValue* contents = json_object_set(item, SV_LIT("contents"));
    json_set_string(json_object_set(contents, SV_LIT("kind")), SV_LIT("markdown"));
    json_set_string(json_object_set(contents, SV_LIT("value")), markdown);
    cs_lsp_json_range(json_object_set(item, SV_LIT("range")), range);
}

JsonValue* cs_lsp_json_completion_items(JsonValue* result) {
    json_set_bool(json_object_set(result, SV_LIT("isIncomplete")), false);
    JsonValue* items = json_object_set(result, SV_LIT("items"));
    json_set_array(items);
    return items;
}

void cs_lsp_json_completion_item(JsonValue* item, int line, const CsLspWireCompletion* completion) {
    json_set_string(json_object_set(item, SV_LIT("label")), completion->label);
    json_set_number(json_object_set(item, SV_LIT("kind")), completion->kind);
    json_set_string(json_object_set(item, SV_LIT("insertText")), completion->insert_text);
    json_set_number(json_object_set(item, SV_LIT("insertTextFormat")), 1);
    if (completion->detail.len) json_set_string(json_object_set(item, SV_LIT("detail")), completion->detail);
    if (completion->documentation.len) {
        json_set_string(json_object_set(item, SV_LIT("documentation")), completion->documentation);
    }
    json_set_string(json_object_set(item, SV_LIT("sortText")), completion->sort_text);
    CsLspDiagnosticRange range = {line, completion->replace_start, line, completion->replace_end};
    cs_lsp_json_edit(json_object_set(item, SV_LIT("textEdit")), range, completion->insert_text);
}

JsonValue cs_lsp_json_symbols(const void* context, size_t count, size_t lines,
                              CsLspWireSymbol (*symbol)(const void*, size_t),
                              size_t (*line_length)(const void*, size_t)) {
    JsonValue result = {0};
    json_set_array(&result);
    if (!count || !lines) return result;
    JsonValue* nodes = xcalloc(count, sizeof(*nodes));
    for (size_t i = count; i > 0; --i) {
        size_t index = i - 1;
        CsLspWireSymbol view = symbol(context, index);
        JsonValue node = {0};
        json_set_string(json_object_set(&node, SV_LIT("name")), view.name);
        if (view.detail.len) json_set_string(json_object_set(&node, SV_LIT("detail")), view.detail);
        json_set_number(json_object_set(&node, SV_LIT("kind")), view.kind);
        size_t end = (size_t)view.end_line < lines ? (size_t)view.end_line : lines - 1;
        CsLspDiagnosticRange range = {view.start_line, 0, (int)end, (int)line_length(context, end)};
        cs_lsp_json_range(json_object_set(&node, SV_LIT("range")), range);
        cs_lsp_json_range(json_object_set(&node, SV_LIT("selectionRange")), view.selection);

        if (nodes[index].type != JSON_NULL) {
            *json_object_set(&node, SV_LIT("children")) = nodes[index];
            nodes[index] = (JsonValue){0};
        }
        if (view.parent >= 0 && (size_t)view.parent < count) {
            *json_array_push(&nodes[(size_t)view.parent]) = node;
        } else {
            nodes[index] = node;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (symbol(context, i).parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&result) = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        json_free(&nodes[i]);
    }
    free(nodes);
    return result;
}

JsonValue* cs_lsp_json_signature_list(JsonValue* result) {
    JsonValue* signatures = json_object_set(result, SV_LIT("signatures"));
    json_set_array(signatures);
    return signatures;
}

JsonValue* cs_lsp_json_signature_parameters(JsonValue* signature, StrView label, StrView documentation) {
    json_set_string(json_object_set(signature, SV_LIT("label")), label);
    if (documentation.len) json_set_string(json_object_set(signature, SV_LIT("documentation")), documentation);
    JsonValue* parameters = json_object_set(signature, SV_LIT("parameters"));
    json_set_array(parameters);
    return parameters;
}

void cs_lsp_json_signature_parameter(JsonValue* item, StrView label) {
    json_set_string(json_object_set(item, SV_LIT("label")), label);
}

void cs_lsp_json_signature_active(JsonValue* result, int signature, int parameter) {
    json_set_number(json_object_set(result, SV_LIT("activeSignature")), signature);
    if (parameter >= 0) json_set_number(json_object_set(result, SV_LIT("activeParameter")), parameter);
}

JsonValue cs_lsp_completion_result(const void* project, const StrList* lines, int line, int column) {
    CsLspCompletion* completion = cs_lsp_feature_completion(project, lines, line, column);
    JsonValue result = {0};
    JsonValue* items = cs_lsp_json_completion_items(&result);
    if (!completion) return result;
    const int start = cs_lsp_completion_start(completion);
    for (size_t i = 0; i < cs_lsp_completion_count(completion); ++i) {
        const CsLspCompletionRow* row = cs_lsp_completion_at(completion, i);
        const StrView label = str_view(&row->label);
        CsLspWireCompletion item = {label, row->kind, label, str_view(&row->detail),
                                    str_view(&row->documentation), str_view(&row->sort), start, column};
        cs_lsp_json_completion_item(json_array_push(items), line, &item);
    }
    cs_lsp_completion_free(completion);
    return result;
}

JsonValue cs_lsp_signatures_result(const void* project, const StrList* lines, int line, int column) {
    CsLspSignatureRows rows = {0};
    cs_lsp_feature_signatures(project, lines, line, column, &rows);
    JsonValue result = {0};
    if (rows.len) {
        JsonValue* signatures = cs_lsp_json_signature_list(&result);
        for (size_t i = 0; i < rows.len; ++i) {
            const CsLspSignatureRow* row = &rows.items[i];
            JsonValue* parameters = cs_lsp_json_signature_parameters(
                json_array_push(signatures), str_view(&row->label), str_view(&row->documentation));
            for (size_t j = 0; j < row->parameters.len; ++j)
                cs_lsp_json_signature_parameter(json_array_push(parameters), str_view(&row->parameters.items[j]));
        }
        cs_lsp_json_signature_active(&result, rows.active_signature, rows.active_parameter);
    }
    cs_lsp_free_signatures(&rows);
    return result;
}

JsonValue cs_lsp_hover_result(const void* project, const StrList* lines, int line, int column) {
    CsSourceRange range = {0};
    Str text = STR_INIT;
    JsonValue result = {0};
    if (cs_lsp_feature_hover(project, lines, line, column, &range, &text))
        cs_lsp_json_hover(&result, occurrence_range(range), str_view(&text));
    str_free(&text);
    return result;
}

JsonValue cs_lsp_definition_result(const void* project, const StrList* lines, const CsLspServerParams* params) {
    CsSourceRange range = {0};
    Str path = STR_INIT;
    JsonValue result = {0};
    if (cs_lsp_feature_definition(project, lines, params->line, params->column, &range, &path)) {
        Str uri = STR_INIT;
        if (path.len) uri = cs_lsp_path_uri(str_view(&path));
        cs_lsp_json_location(&result, path.len ? str_view(&uri) : params->uri, occurrence_range(range));
        str_free(&uri);
    }
    str_free(&path);
    return result;
}
