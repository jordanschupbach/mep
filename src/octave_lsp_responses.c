#include "octave_lsp_responses.h"

#include "base/mem.h"
#include "octave_lsp_format.h"
#include "octave_lsp_navigation.h"
#include "octave_lsp_queries.h"
#include "octave_lsp_signature.h"

#define NUMBER(obj, key, value) json_set_number(json_object_set((obj), SV_LIT(key)), (value))
#define STRING(obj, key, value) json_set_string(json_object_set((obj), SV_LIT(key)), (value))
#define CHILD(obj, key) (*json_object_set((obj), SV_LIT(key)))

static JsonValue array(void) {
    JsonValue result = {0};
    json_set_array(&result);
    return result;
}

static JsonValue position(int line, int column) {
    JsonValue result = {0};
    NUMBER(&result, "line", line);
    NUMBER(&result, "character", column);
    return result;
}

static JsonValue range_json(OctaveLspRange range) {
    JsonValue result = {0};
    CHILD(&result, "start") = position(range.line, range.col);
    CHILD(&result, "end") = position(range.end_line, range.end_col);
    return result;
}

static JsonValue markup(StrView text) {
    JsonValue result = {0};
    STRING(&result, "kind", SV_LIT("markdown"));
    STRING(&result, "value", text);
    return result;
}

static JsonValue edit_json(OctaveLspRange range, StrView text) {
    JsonValue result = {0};
    CHILD(&result, "range") = range_json(range);
    STRING(&result, "newText", text);
    return result;
}

JsonValue octave_lsp_diagnostics_json(const OctaveLspNativeDocument *doc) {
    OctaveLspDiagnosticsList diagnostics = {0};
    octave_lsp_document_diagnostics(doc, &diagnostics);
    JsonValue result = array();
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const OctaveLspNativeDiagnostic *d = &diagnostics.items[i];
        JsonValue *entry = json_array_push(&result);
        CHILD(entry, "range") = range_json(d->range);
        NUMBER(entry, "severity", d->severity);
        STRING(entry, "code", sv_from_cstr(d->code));
        STRING(entry, "source", SV_LIT("octave"));
        STRING(entry, "message", str_view(&d->message));
        if (d->unnecessary) {
            JsonValue tags = array();
            json_set_number(json_array_push(&tags), 1);
            CHILD(entry, "tags") = tags;
        }
    }
    octave_lsp_diagnostics_free(&diagnostics);
    return result;
}

static JsonValue completion_json(const OctaveLspNativeDocument *doc, const OctaveLspOutlineInput *input,
                                 const OctaveLspQuery *query) {
    OctaveLspCompletionList completions = {0};
    octave_lsp_completions(input, doc->line_views, doc->lines.len, str_view(&doc->path), query->line, query->col,
                           &completions);
    JsonValue items = array();
    Str order = {0};
    for (size_t i = 0; i < completions.len; ++i) {
        const OctaveLspNativeCompletion *item = &completions.items[i];
        const StrView label = str_view(&item->label);
        JsonValue *entry = json_array_push(&items);
        STRING(entry, "label", label);
        NUMBER(entry, "kind", item->kind);
        STRING(entry, "insertText", label);
        NUMBER(entry, "insertTextFormat", 1);
        if (item->detail.len) STRING(entry, "detail", str_view(&item->detail));
        str_clear(&order);
        str_appendf(&order, "%04zu", i);
        STRING(entry, "sortText", str_view(&order));
        const OctaveLspRange range = {query->line, item->replace_start, query->line, item->replace_end};
        CHILD(entry, "textEdit") = edit_json(range, label);
    }
    str_free(&order);
    octave_lsp_completions_free(&completions);
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    CHILD(&result, "items") = items;
    return result;
}

static JsonValue hover_json(const OctaveLspNativeDocument *doc, const OctaveLspOutlineInput *input,
                            const OctaveLspQuery *query) {
    OctaveLspNativeHover hover;
    octave_lsp_hover(input, doc->line_views, doc->lines.len, str_view(&doc->path), query->line, query->col, &hover);
    JsonValue result = {0};
    if (hover.found) {
        CHILD(&result, "contents") = markup(str_view(&hover.text));
        CHILD(&result, "range") = range_json(hover.range);
    }
    str_free(&hover.text);
    return result;
}

static JsonValue symbols_json(const OctaveLspOutlineInput *input) {
    OctaveLspSymbolList symbols = {0};
    octave_lsp_symbols(input, &symbols);
    JsonValue *nodes = xcalloc(symbols.len, sizeof(*nodes));
    for (size_t i = symbols.len; i-- > 0;) {
        const OctaveLspNativeSymbol *symbol = &symbols.items[i];
        JsonValue entry = {0};
        STRING(&entry, "name", str_view(&symbol->name));
        if (symbol->detail.len) STRING(&entry, "detail", str_view(&symbol->detail));
        NUMBER(&entry, "kind", symbol->kind);
        CHILD(&entry, "range") = range_json(symbol->range);
        CHILD(&entry, "selectionRange") = range_json(symbol->selection);
        if (nodes[i].type != JSON_NULL) {
            CHILD(&entry, "children") = nodes[i];
            nodes[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < symbols.len) {
            *json_array_push(&nodes[symbol->parent]) = entry;
        } else {
            nodes[i] = entry;
        }
    }
    JsonValue result = array();
    for (size_t i = 0; i < symbols.len; ++i) {
        if (symbols.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&result) = nodes[i];
        } else {
            json_free(&nodes[i]);
        }
    }
    free(nodes);
    octave_lsp_symbols_free(&symbols);
    return result;
}

static JsonValue folds_json(const OctaveLspNativeDocument *doc, const OctaveLspOutlineInput *input) {
    const OctaveComments *comments = &octave_lsp_document_tree(doc)->comments;
    OctaveLspFoldList folds = {0};
    octave_lsp_folds(input, comments->items, comments->len, &folds);
    JsonValue result = array();
    for (size_t i = 0; i < folds.len; ++i) {
        const OctaveLspNativeFold fold = folds.items[i];
        JsonValue *entry = json_array_push(&result);
        NUMBER(entry, "startLine", fold.start);
        NUMBER(entry, "endLine", fold.end);
        if (fold.comment) STRING(entry, "kind", SV_LIT("comment"));
    }
    array_free(&folds);
    return result;
}

static JsonValue location(StrView uri, OctaveLspRange range) {
    JsonValue entry = {0};
    STRING(&entry, "uri", uri);
    CHILD(&entry, "range") = range_json(range);
    return entry;
}

static JsonValue match_json(const OctaveLspOutlineInput *input, const OctaveLspQuery *query) {
    OctaveLspNameMatch match;
    octave_lsp_match_name(input->tokens, input->analysis, query->line, query->col, &match);
    JsonValue result = {0};
    switch (query->request) {
    case OCTAVE_REQUEST_DEFINITION:
        if (match.has_definition) *json_array_push(&result) = location(query->uri, match.definition);
        break;
    case OCTAVE_REQUEST_PREPARE_RENAME:
        if (match.references.len) {
            CHILD(&result, "range") = range_json(match.selected);
            STRING(&result, "placeholder", match.placeholder);
        }
        break;
    case OCTAVE_REQUEST_REFERENCES:
    case OCTAVE_REQUEST_HIGHLIGHTS:
        result = array();
        for (size_t i = 0; i < match.references.len; ++i) {
            const OctaveLspNativeReference *ref = &match.references.items[i];
            if (query->request == OCTAVE_REQUEST_HIGHLIGHTS) {
                JsonValue *entry = json_array_push(&result);
                CHILD(entry, "range") = range_json(ref->range);
                NUMBER(entry, "kind", ref->is_definition ? 3 : 2);
            } else if (!ref->is_definition || query->include_declaration) {
                *json_array_push(&result) = location(query->uri, ref->range);
            }
        }
        break;
    default:
        break;
    }
    array_free(&match.references);
    return result;
}

static JsonValue rename_json(const OctaveLspNativeDocument *doc, const OctaveLspOutlineInput *input,
                             const OctaveLspQuery *query, Str *error) {
    OctaveLspNameMatch match;
    const bool syntax_ok = !doc->syntax.original.error.len;
    const bool ok = octave_lsp_match_rename(input->tokens, input->analysis, query->line, query->col, syntax_ok,
                                            query->new_name, &match, error);
    JsonValue result = {0};
    if (ok) {
        JsonValue edits = array();
        for (size_t i = 0; i < match.references.len; ++i)
            *json_array_push(&edits) = edit_json(match.references.items[i].range, query->new_name);
        *json_object_set(json_object_set(&result, SV_LIT("changes")), query->uri) = edits;
    }
    array_free(&match.references);
    return result;
}

static JsonValue signature_json(const OctaveLspNativeDocument *doc, const OctaveLspOutlineInput *input,
                                const OctaveLspQuery *query) {
    OctaveLspNativeSignature signature;
    octave_lsp_signature_at(input, doc->line_views, doc->lines.len, str_view(&doc->path), query->line, query->col,
                            &signature);
    JsonValue result = {0};
    if (signature.found) {
        JsonValue parameters = array();
        for (size_t i = 0; i < signature.parameters.len; ++i) {
            JsonValue *parameter = json_array_push(&parameters);
            STRING(parameter, "label", str_view(&signature.parameters.items[i]));
        }
        JsonValue signatures = array();
        JsonValue *entry = json_array_push(&signatures);
        STRING(entry, "label", str_view(&signature.label));
        if (signature.documentation.len) CHILD(entry, "documentation") = markup(str_view(&signature.documentation));
        CHILD(entry, "parameters") = parameters;
        CHILD(&result, "signatures") = signatures;
        NUMBER(&result, "activeSignature", 0);
        NUMBER(&result, "activeParameter", signature.active_parameter);
    }
    octave_lsp_signature_free(&signature);
    return result;
}

static JsonValue format_json(const OctaveLspNativeDocument *doc, Str *error) {
    OctaveLspNativeEdit edit;
    const bool ok = octave_lsp_format(doc->line_views, doc->lines.len, 100, &edit, error);
    JsonValue result = {0};
    if (ok) {
        result = array();
        if (edit.changed) *json_array_push(&result) = edit_json(edit.range, str_view(&edit.replacement));
    }
    str_free(&edit.replacement);
    return result;
}

JsonValue octave_lsp_query_json(const OctaveLspNativeDocument *doc, const OctaveLspQuery *query, Str *error) {
    OctaveLspOutlineInput input;
    octave_lsp_document_outline_input(doc, &input);
    switch (query->request) {
    case OCTAVE_REQUEST_COMPLETION:
        return completion_json(doc, &input, query);
    case OCTAVE_REQUEST_HOVER:
        return hover_json(doc, &input, query);
    case OCTAVE_REQUEST_SYMBOLS:
        return symbols_json(&input);
    case OCTAVE_REQUEST_FOLDS:
        return folds_json(doc, &input);
    case OCTAVE_REQUEST_DEFINITION:
    case OCTAVE_REQUEST_REFERENCES:
    case OCTAVE_REQUEST_HIGHLIGHTS:
    case OCTAVE_REQUEST_PREPARE_RENAME:
        return match_json(&input, query);
    case OCTAVE_REQUEST_RENAME:
        return rename_json(doc, &input, query, error);
    case OCTAVE_REQUEST_SIGNATURE:
        return signature_json(doc, &input, query);
    case OCTAVE_REQUEST_FORMAT:
        return format_json(doc, error);
    }
    return (JsonValue){0};
}
