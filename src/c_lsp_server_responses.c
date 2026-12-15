#include "c_lsp_server_responses.h"

#include "c_lsp_diagnostics.h"
#include "c_format.h"
#include "c_lsp_symbols.h"
#include "c_lsp_folds.h"
#include "c_lsp_references.h"
#include "c_lsp_signature.h"
#include "c_lsp_query.h"
#include "c_lsp_completion.h"
#include "lsp_uri.h"
#include "lsp_documents.h"
#include "base/mem.h"
#include "rpc_json.h"

#include <stdio.h>
#include <stdlib.h>

static JsonValue position(int line, int col) {
    JsonValue result = {0};
    json_set_number(json_object_set(&result, SV_LIT("line")), line);
    json_set_number(json_object_set(&result, SV_LIT("character")), col);
    return result;
}

JsonValue c_lsp_wire_range(CLspWireSpan span) {
    JsonValue result = {0};
    *json_object_set(&result, SV_LIT("start")) = position(span.line, span.start);
    *json_object_set(&result, SV_LIT("end")) = position(span.line, span.end);
    return result;
}

static void wire_diagnostic(JsonValue *array, CLspWireSpan span, int severity, StrView code, StrView message) {
    JsonValue *item = json_array_push(array);
    *json_object_set(item, SV_LIT("range")) = c_lsp_wire_range(span);
    json_set_number(json_object_set(item, SV_LIT("severity")), severity);
    json_set_string(json_object_set(item, SV_LIT("code")), code);
    json_set_string(json_object_set(item, SV_LIT("source")), SV_LIT("c"));
    json_set_string(json_object_set(item, SV_LIT("message")), message);
}

void c_lsp_wire_publish(StrView uri, JsonValue diagnostics) {
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    *json_object_set(&note, SV_LIT("diagnostics")) = diagnostics;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static JsonValue wire_hover(CLspWireSpan span, StrView text) {
    JsonValue result = {0};
    JsonValue *contents = json_object_set(&result, SV_LIT("contents"));
    json_set_string(json_object_set(contents, SV_LIT("kind")), SV_LIT("plaintext"));
    json_set_string(json_object_set(contents, SV_LIT("value")), text);
    *json_object_set(&result, SV_LIT("range")) = c_lsp_wire_range(span);
    return result;
}

static void wire_fold(JsonValue *array, int start, int end, StrView kind) {
    JsonValue *item = json_array_push(array);
    json_set_number(json_object_set(item, SV_LIT("startLine")), start);
    json_set_number(json_object_set(item, SV_LIT("endLine")), end);
    if (kind.len) json_set_string(json_object_set(item, SV_LIT("kind")), kind);
}

JsonValue c_lsp_wire_location(StrView uri, CLspWireSpan span) {
    JsonValue result = {0};
    json_set_string(json_object_set(&result, SV_LIT("uri")), uri);
    *json_object_set(&result, SV_LIT("range")) = c_lsp_wire_range(span);
    return result;
}

static void wire_highlight(JsonValue *array, CLspWireSpan span, bool is_write) {
    JsonValue *item = json_array_push(array);
    *json_object_set(item, SV_LIT("range")) = c_lsp_wire_range(span);
    json_set_number(json_object_set(item, SV_LIT("kind")), is_write ? 3 : 2);
}

void c_lsp_wire_edit(JsonValue *array, CLspWireSpan span, StrView text) {
    JsonValue *item = json_array_push(array);
    *json_object_set(item, SV_LIT("range")) = c_lsp_wire_range(span);
    json_set_string(json_object_set(item, SV_LIT("newText")), text);
}

JsonValue c_lsp_wire_workspace_edit(StrView uri, JsonValue edits) {
    JsonValue result = {0};
    JsonValue *changes = json_object_set(&result, SV_LIT("changes"));
    *json_object_set(changes, uri) = edits;
    return result;
}

static JsonValue line_range(int start, int end, int end_col) {
    JsonValue result = {0};
    *json_object_set(&result, SV_LIT("start")) = position(start, 0);
    *json_object_set(&result, SV_LIT("end")) = position(end, end_col);
    return result;
}

static void wire_completion(JsonValue *items, CLspWireSpan span, int kind, StrView label, StrView text,
                           StrView detail, StrView documentation, size_t order) {
    JsonValue *item = json_array_push(items);
    json_set_string(json_object_set(item, SV_LIT("label")), label);
    json_set_number(json_object_set(item, SV_LIT("kind")), kind);
    json_set_string(json_object_set(item, SV_LIT("insertText")), text);
    json_set_number(json_object_set(item, SV_LIT("insertTextFormat")), 1);
    if (detail.len) json_set_string(json_object_set(item, SV_LIT("detail")), detail);
    if (documentation.len) json_set_string(json_object_set(item, SV_LIT("documentation")), documentation);
    // Preserve the analysis order in clients that sort completion items.
    char sort_text[3 * sizeof(size_t) + 1];
    snprintf(sort_text, sizeof sort_text, "%04zu", order);
    json_set_string(json_object_set(item, SV_LIT("sortText")), sv_from_cstr(sort_text));
    JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
    *json_object_set(edit, SV_LIT("range")) = c_lsp_wire_range(span);
    json_set_string(json_object_set(edit, SV_LIT("newText")), text);
}

static JsonValue wire_completion_list(JsonValue items) {
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    *json_object_set(&result, SV_LIT("items")) = items;
    return result;
}

static void wire_parameter(JsonValue *parameters, StrView label) {
    json_set_string(json_object_set(json_array_push(parameters), SV_LIT("label")), label);
}

static JsonValue wire_signature(StrView label, StrView documentation, JsonValue parameters, int active) {
    JsonValue result = {0};
    JsonValue *signatures = json_object_set(&result, SV_LIT("signatures"));
    JsonValue *signature = json_array_push(signatures);
    json_set_string(json_object_set(signature, SV_LIT("label")), label);
    if (documentation.len) {
        json_set_string(json_object_set(signature, SV_LIT("documentation")), documentation);
    }
    *json_object_set(signature, SV_LIT("parameters")) = parameters;
    json_set_number(json_object_set(&result, SV_LIT("activeSignature")), 0);
    json_set_number(json_object_set(&result, SV_LIT("activeParameter")), active);
    return result;
}

typedef struct SymbolLinks {
    size_t child, sibling;
} SymbolLinks;

static JsonValue symbol_node(const StrList *document, const CLspWireSymbol *symbols,
                             const SymbolLinks *links, size_t index) {
    const CLspWireSymbol *symbol = &symbols[index];
    const size_t line_count = document ? document->len : 1;
    const size_t end = (size_t)symbol->end < line_count ? (size_t)symbol->end : line_count - 1;
    const int end_col = document ? (int)document->items[end].len : 0;

    JsonValue result = {0};
    json_set_string(json_object_set(&result, SV_LIT("name")), symbol->name);
    if (symbol->detail.len) json_set_string(json_object_set(&result, SV_LIT("detail")), symbol->detail);
    json_set_number(json_object_set(&result, SV_LIT("kind")), symbol->kind);
    *json_object_set(&result, SV_LIT("range")) = line_range(symbol->start, (int)end, end_col);
    *json_object_set(&result, SV_LIT("selectionRange")) = c_lsp_wire_range(symbol->selection);
    if (links[index].child) {
        JsonValue *children = json_object_set(&result, SV_LIT("children"));
        for (size_t child = links[index].child; child; child = links[child - 1].sibling) {
            *json_array_push(children) = symbol_node(document, symbols, links, child - 1);
        }
    }
    return result;
}

JsonValue c_lsp_wire_symbols(const StrList *document, const CLspWireSymbol *symbols, size_t count) {
    JsonValue result = {0};
    json_set_array(&result);
    if (!count) return result;
    // Use one-based links so zero denotes the end of the child list.
    SymbolLinks *links = xcalloc(count, sizeof *links);
    for (size_t i = count; i > 0; i--) {
        const int parent = symbols[i - 1].parent;
        if (parent < 0 || (size_t)parent >= count) continue;
        links[i - 1].sibling = links[parent].child;
        links[parent].child = i;
    }
    for (size_t i = 0; i < count; i++) {
        if (symbols[i].parent < 0) *json_array_push(&result) = symbol_node(document, symbols, links, i);
    }
    free(links);
    return result;
}

JsonValue c_lsp_wire_folds(const StrList *document) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document)
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    CLspFoldRanges ranges = c_lsp_folds(lines.items, lines.len);
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < ranges.len; ++i) {
        const CLspFoldRange *range = &ranges.items[i];
        wire_fold(&result, range->start, range->end, c_lsp_fold_kind_name(range->kind));
    }
    c_lsp_fold_ranges_free(&ranges);
    array_free(&lines);
    return result;
}

JsonValue c_lsp_wire_document_symbols(const StrList *document) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document)
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    CLspOutline outline = c_lsp_outline(lines.items, lines.len);
    ARRAY(CLspWireSymbol) symbols = ARRAY_INIT;
    for (size_t i = 0; i < outline.len; ++i) {
        const CLspOutlineSymbol *s = &outline.items[i];
        array_push(&symbols, ((CLspWireSymbol){
            str_view(&s->name), str_view(&s->detail), s->kind, s->line_start, s->line_end, s->parent,
            {s->sel_line, s->sel_col_start, s->sel_col_end},
        }));
    }
    JsonValue result = c_lsp_wire_symbols(document, symbols.items, symbols.len);
    array_free(&symbols);
    c_lsp_outline_free(&outline);
    array_free(&lines);
    return result;
}

JsonValue c_lsp_wire_formatting(const StrList *document) {
    JsonValue result = {0};
    json_set_array(&result);
    Str empty_line = {0};
    const StrList empty = {.items = &empty_line, .len = 1};
    if (!document) document = &empty;
    Str source = strlist_join(document, SV_LIT("\n"));
    CFmtResult formatted;
    if (cfmt_format(str_view(&source), NULL, &formatted) && formatted.ok &&
        !sv_eq(str_view(&source), str_view(&formatted.text))) {
        StrList lines = lsp_document_lines(str_view(&formatted.text));
        size_t head = 0;
        while (head < document->len && head < lines.len &&
               sv_eq(str_view(&document->items[head]), str_view(&lines.items[head]))) head++;
        size_t tail = 0;
        while (tail < document->len - head && tail < lines.len - head &&
               sv_eq(str_view(&document->items[document->len - 1 - tail]),
                     str_view(&lines.items[lines.len - 1 - tail]))) tail++;
        Str replacement = {0};
        for (size_t i = head; i < lines.len - tail; i++) {
            str_append(&replacement, str_view(&lines.items[i]));
            str_push(&replacement, '\n');
        }
        JsonValue *edit = json_array_push(&result);
        *json_object_set(edit, SV_LIT("range")) = line_range((int)head, (int)(document->len - tail), 0);
        json_set_string(json_object_set(edit, SV_LIT("newText")), str_view(&replacement));
        str_free(&replacement);
        strlist_free(&lines);
    }
    cfmt_result_free(&formatted);
    str_free(&source);
    return result;
}

void c_lsp_wire_reference_query(const StrList *document, const JsonValue *id, StrView uri, CPos position,
                                CLspReferenceMethod method, bool include_declaration, StrView new_name) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document)
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    CLspOccurrences refs;
    c_lsp_references(lines.items, lines.len, position, &refs);

    JsonValue result = {0};
    if (method == C_LSP_PREPARE_RENAME) {
        if (refs.spans.len && !refs.rename_blocked.len) {
            const CLspOccurrence *first = &refs.spans.items[0];
            result = c_lsp_wire_range((CLspWireSpan){first->line, first->start, first->end});
        }
        rpc_json_reply(id, result);
    } else if (method == C_LSP_RENAME && !refs.spans.len) {
        rpc_json_reply_error(id, -32803, SV_LIT("Nothing to rename here"));
    } else if (method == C_LSP_RENAME && refs.rename_blocked.len) {
        Str reason = str_from_cstr("Cannot rename: ");
        str_append(&reason, str_view(&refs.rename_blocked));
        rpc_json_reply_error(id, -32803, str_view(&reason));
        str_free(&reason);
    } else {
        json_set_array(&result);
        for (size_t i = 0; i < refs.spans.len; ++i) {
            const CLspOccurrence *r = &refs.spans.items[i];
            CLspWireSpan span = {r->line, r->start, r->end};
            if (method == C_LSP_RENAME) {
                c_lsp_wire_edit(&result, span, new_name);
            } else if (method == C_LSP_HIGHLIGHTS) {
                wire_highlight(&result, span, r->write);
            } else if (!r->write || include_declaration) {
                *json_array_push(&result) = c_lsp_wire_location(uri, span);
            }
        }
        if (method == C_LSP_RENAME) result = c_lsp_wire_workspace_edit(uri, result);
        rpc_json_reply(id, result);
    }
    c_lsp_occurrences_free(&refs);
    array_free(&lines);
}

JsonValue c_lsp_wire_signature_help(const StrList *document, CPos cursor) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document)
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    CLspSignatureResult signature;
    c_lsp_signature_help(lines.items, lines.len, cursor, &signature);
    JsonValue result = {0};
    if (signature.found) {
        JsonValue parameters = {0};
        json_set_array(&parameters);
        for (size_t i = 0; i < signature.parameters.len; ++i)
            wire_parameter(&parameters, str_view(&signature.parameters.items[i]));
        result = wire_signature(str_view(&signature.label), str_view(&signature.documentation),
                                parameters, signature.active_parameter);
    }
    c_lsp_signature_result_free(&signature);
    array_free(&lines);
    return result;
}

JsonValue c_lsp_wire_definition(const StrList *document, StrView uri, CPos cursor) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document)
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    Str path = lsp_uri_to_path(uri);
    StrView directory, filename;
    lsp_document_path_parts(str_view(&path), &directory, &filename);
    CLspDefinitionResult definition;
    c_lsp_definition(lines.items, lines.len, cursor, directory, &definition);
    JsonValue result = {0};
    if (definition.found) {
        Str url = {0};
        if (definition.path.len) url = lsp_path_to_uri(str_view(&definition.path));
        const CPos pos = definition.position;
        result = c_lsp_wire_location(definition.path.len ? str_view(&url) : uri,
                                     (CLspWireSpan){pos.line, pos.col, pos.col});
        str_free(&url);
    }
    c_lsp_definition_free(&definition);
    str_free(&path);
    array_free(&lines);
    return result;
}

JsonValue c_lsp_wire_hover(const StrList *document, CPos cursor) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document)
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    CLspHoverResult hover;
    c_lsp_hover(lines.items, lines.len, cursor, &hover);
    JsonValue result = {0};
    if (hover.found)
        result = wire_hover((CLspWireSpan){hover.line, hover.start, hover.end}, str_view(&hover.text));
    c_lsp_hover_free(&hover);
    array_free(&lines);
    return result;
}

JsonValue c_lsp_wire_complete(const StrList *document, StrView uri, CPos cursor) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document)
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    Str path = lsp_uri_to_path(uri);
    StrView directory, filename;
    lsp_document_path_parts(str_view(&path), &directory, &filename);
    CLspCandidates candidates;
    c_lsp_complete(lines.items, lines.len, cursor, directory, &candidates);
    JsonValue items = {0};
    json_set_array(&items);
    CLspWireSpan span = {cursor.line, candidates.start, candidates.end};
    for (size_t i = 0; i < candidates.entries.len; ++i) {
        const CLspCandidate *candidate = &candidates.entries.items[i];
        StrView label = str_view(&candidate->label);
        wire_completion(&items, span, candidate->kind, label, label, str_view(&candidate->detail),
                        str_view(&candidate->documentation), i);
    }
    c_lsp_candidates_free(&candidates);
    str_free(&path);
    array_free(&lines);
    return wire_completion_list(items);
}

void c_lsp_wire_publish_diagnostics(const StrList *document, StrView uri, int max_line_length) {
    ARRAY(StrView) lines = ARRAY_INIT;
    if (document) {
        for (size_t i = 0; i < document->len; ++i) array_push(&lines, str_view(&document->items[i]));
    } else {
        array_push(&lines, SV_LIT(""));
    }

    Str path = lsp_uri_to_path(uri);
    StrView directory, filename;
    lsp_document_path_parts(str_view(&path), &directory, &filename);
    CLspDiags diags;
    c_lsp_analyze_diagnostics(lines.items, lines.len, directory, filename, max_line_length, &diags);
    JsonValue array = {0};
    json_set_array(&array);
    for (size_t i = 0; i < diags.len; ++i) {
        const CLspDiag *d = &diags.items[i];
        wire_diagnostic(&array, (CLspWireSpan){d->line, d->start, d->end}, (int)d->severity,
                        sv_from_cstr(d->code), str_view(&d->message));
    }
    c_lsp_wire_publish(uri, array);
    c_lsp_diags_free(&diags);
    str_free(&path);
    array_free(&lines);
}
