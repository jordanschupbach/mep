#include "ruby_lsp_responses.h"

#include "ruby_lsp_document.h"
#include "ruby_lsp_layout.h"
#include "ruby_lsp_markdown.h"
#include "ruby_lsp_navigation.h"
#include "ruby_lsp_signature.h"

RubyWireDocument *ruby_wire_document_new(StrView path, StrView source) {
    ARRAY(StrView) lines = {0};
    size_t start = 0;
    for (size_t i = 0; i <= source.len; ++i) {
        if (i < source.len && source.ptr[i] != '\n') continue;
        size_t end = i > start && source.ptr[i - 1] == '\r' ? i - 1 : i;
        StrView line = source.ptr ? sv_sub(source, start, end - start) : (StrView){0};
        array_push(&lines, line);
        start = i + 1;
    }
    RubyWireDocument *doc = ruby_lsp_document_new(lines.items, lines.len, path);
    array_free(&lines);
    return doc;
}

void ruby_wire_document_free(RubyWireDocument *doc) { ruby_lsp_document_free(doc); }

static RubyWireRange range(RubySourceRange r) {
    return (RubyWireRange){r.line, r.col, r.end_line, r.end_col};
}

JsonValue ruby_wire_diagnostics(const RubyWireDocument *doc) {
    RubySourceDiagnostics diagnostics = ruby_document_diagnostics(doc);
    ARRAY(RubyWireDiagnostic) views = {0};
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const RubySourceDiagnostic *item = &diagnostics.items[i];
        RubyWireDiagnostic view = {range(item->range), sv_from_cstr(item->code), str_view(&item->message),
                                   item->severity, false, false};
        array_push(&views, view);
    }
    JsonValue result = ruby_wire_diagnostics_json(views.items, views.len);
    array_free(&views);
    ruby_lsp_diagnostics_free(&diagnostics);
    return result;
}

static JsonValue complete(const RubyWireDocument *doc, int line, int col) {
    RubySuggestions suggestions = ruby_document_completions(doc, line, col);
    ARRAY(RubyWireCompletion) views = {0};
    for (size_t i = 0; i < suggestions.len; ++i) {
        const RubySuggestion *item = &suggestions.items[i];
        StrView label = str_view(&item->label);
        RubyWireCompletion view = {label, label, str_view(&item->detail), str_view(&item->documentation),
                                   item->kind, item->start, item->end};
        array_push(&views, view);
    }
    JsonValue result = ruby_wire_completion_json(views.items, views.len, line);
    array_free(&views);
    ruby_lsp_suggestions_free(&suggestions);
    return result;
}

static JsonValue symbols(const RubyWireDocument *doc) {
    RubyOutline outline = ruby_document_outline(doc);
    ARRAY(RubyWireSymbol) views = {0};
    for (size_t i = 0; i < outline.len; ++i) {
        const RubyOutlineSymbol *item = &outline.items[i];
        RubyWireSymbol view = {range(item->range), range(item->selection), str_view(&item->name),
                               str_view(&item->detail), item->kind, item->parent};
        array_push(&views, view);
    }
    JsonValue result = ruby_wire_symbols_json(views.items, views.len);
    array_free(&views);
    ruby_lsp_outline_free(&outline);
    return result;
}

static JsonValue folds(const RubyWireDocument *doc) {
    size_t count;
    const StrView *lines = ruby_document_lines(doc, &count);
    RubyFoldRanges ranges = ruby_lsp_fold_ranges(ruby_document_infer(doc).root, lines, count);
    ARRAY(RubyWireFold) views = {0};
    for (size_t i = 0; i < ranges.len; ++i) {
        const RubyFoldRange *item = &ranges.items[i];
        RubyWireFold view = {item->start, item->end, item->comment ? SV_LIT("comment") : (StrView){0}};
        array_push(&views, view);
    }
    JsonValue result = ruby_wire_folds_json(views.items, views.len);
    array_free(&views);
    ruby_lsp_fold_ranges_free(&ranges);
    return result;
}

static JsonValue signatures(const RubyWireDocument *doc, int line, int col) {
    RubyInferOps native = ruby_document_infer(doc);
    RubySignatureHelp help = ruby_lsp_signature_help(&native, ruby_document_offset(doc, line > 40 ? line - 40 : 0, 0),
                                                     ruby_document_offset(doc, line, col));
    if (!help.signatures.len) {
        ruby_lsp_signature_help_free(&help);
        return (JsonValue){0};
    }
    ARRAY(RubyWireParameter) parameters = {0};
    size_t count = 0;
    for (size_t i = 0; i < help.signatures.len; ++i) count += help.signatures.items[i].parameters.len;
    array_reserve(&parameters, count);
    ARRAY(RubyWireSignature) views = {0};
    for (size_t i = 0; i < help.signatures.len; ++i) {
        const RubySignature *item = &help.signatures.items[i];
        const RubyWireParameter *first = parameters.items ? parameters.items + parameters.len : NULL;
        for (size_t j = 0; j < item->parameters.len; ++j) {
            const RubySignatureParameter *param = &item->parameters.items[j];
            RubyWireParameter view = {str_view(&param->label), str_view(&param->documentation)};
            array_push(&parameters, view);
        }
        RubyWireSignature view = {str_view(&item->label), str_view(&item->documentation), first, item->parameters.len};
        array_push(&views, view);
    }
    JsonValue result = ruby_wire_signatures_json(views.items, views.len, help.active_signature, help.active_parameter);
    array_free(&views);
    array_free(&parameters);
    ruby_lsp_signature_help_free(&help);
    return result;
}

static JsonValue format(const RubyWireDocument *doc, Str *error) {
    size_t count;
    const StrView *lines = ruby_document_lines(doc, &count);
    RubyFormatEdit edit = ruby_lsp_format_edit(lines, count, 100, error);
    RubyWireEdit view = {{edit.line, edit.col, edit.end_line, edit.end_col}, str_view(&edit.text)};
    JsonValue result = error->len ? (JsonValue){0} : ruby_wire_edits_json(&view, edit.changed ? 1 : 0, NULL);
    str_free(&edit.text);
    return result;
}

static JsonValue definitions(const RubyInferOps *native, const RubyTarget *target, StrView file, StrView uri) {
    RubyNavigationLocations locations = ruby_navigation_definitions(native, file, target);
    ARRAY(RubyWireLocation) views = {0};
    for (size_t i = 0; i < locations.len; ++i) {
        const RubyNavigationLocation *item = &locations.items[i];
        RubyWireLocation view = {range(item->range), item->path};
        array_push(&views, view);
    }
    JsonValue result = ruby_wire_locations_json(views.items, views.len, uri);
    array_free(&views);
    ruby_navigation_locations_free(&locations);
    return result;
}

static JsonValue references(const RubyInferOps *native, const RubyTarget *target,
                            const RubyWireQuery *query, bool highlights) {
    RubyOccurrences occurrences = ruby_navigation_references(native, target);
    ARRAY(RubyWireReference) views = {0};
    for (size_t i = 0; i < occurrences.len; ++i) {
        const RubyOccurrence *item = &occurrences.items[i];
        RubyWireReference view = {range(ruby_navigation_range(item->node)), item->definition};
        array_push(&views, view);
    }
    JsonValue result = ruby_wire_references_json(views.items, views.len, query, highlights);
    array_free(&views);
    ruby_lsp_occurrences_free(&occurrences);
    return result;
}

static JsonValue rename(const RubyInferOps *native, const RubyTarget *target, const RubyWireQuery *query, Str *error) {
    RubyRenameRanges ranges = ruby_navigation_rename(native, target, query->new_name, error);
    ARRAY(RubyWireEdit) views = {0};
    for (size_t i = 0; i < ranges.len; ++i) {
        RubyWireEdit edit = {range(ranges.items[i]), query->new_name};
        array_push(&views, edit);
    }
    JsonValue result = error->len ? (JsonValue){0} : ruby_wire_edits_json(views.items, views.len, &query->uri);
    array_free(&views);
    ruby_navigation_rename_free(&ranges);
    return result;
}

static JsonValue navigate(const RubyWireDocument *doc, RubyWireRequest request, const RubyWireQuery *query, Str *error) {
    RubyInferOps native = ruby_document_infer(doc);
    RubyTarget target = ruby_document_target(doc, query->line, query->col);
    StrView file = ruby_document_path(doc);
    JsonValue result = {0};
    switch (request) {
    case RUBY_WIRE_HOVER: {
        RubyNavigationHover hover = ruby_navigation_hover(&native, file, &target);
        if (hover.found) result = ruby_wire_hover_json(range(hover.range), str_view(&hover.text));
        str_free(&hover.text);
        break;
    }
    case RUBY_WIRE_DEFINITION:
        result = definitions(&native, &target, file, query->uri);
        break;
    case RUBY_WIRE_REFERENCES:
    case RUBY_WIRE_HIGHLIGHTS:
        result = references(&native, &target, query, request == RUBY_WIRE_HIGHLIGHTS);
        break;
    case RUBY_WIRE_PREPARE_RENAME:
        if (target.kind == RUBY_TARGET_LOCAL) {
            result = ruby_wire_prepare_rename_json(range(ruby_navigation_range(target.node)), target.name);
        }
        break;
    case RUBY_WIRE_RENAME:
        result = rename(&native, &target, query, error);
        break;
    default: break;
    }
    ruby_lsp_target_free(&target);
    return result;
}

JsonValue ruby_wire_analysis_query(const RubyWireDocument *doc, RubyWireRequest request,
                                   const RubyWireQuery *query, Str *error) {
    switch (request) {
    case RUBY_WIRE_COMPLETION: return complete(doc, query->line, query->col);
    case RUBY_WIRE_SYMBOLS: return symbols(doc);
    case RUBY_WIRE_FOLDS: return folds(doc);
    case RUBY_WIRE_SIGNATURE: return signatures(doc, query->line, query->col);
    case RUBY_WIRE_FORMAT: return format(doc, error);
    default: return navigate(doc, request, query, error);
    }
}

bool ruby_wire_lint(const RubyWireDocument *doc, StrView file, Str *output) {
    bool failed = false;
    RubySourceDiagnostics diagnostics = ruby_document_diagnostics(doc);
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const RubySourceDiagnostic *item = &diagnostics.items[i];
        Str label = ruby_lsp_diagnostic_label(file, item->range, item->severity, str_view(&item->message),
                                             sv_from_cstr(item->code));
        str_append(output, str_view(&label));
        str_push(output, '\n');
        str_free(&label);
        if (item->severity == 1 || item->severity == 2) failed = true;
    }
    ruby_lsp_diagnostics_free(&diagnostics);
    return failed;
}

Str ruby_wire_doc_for(const RubyWireDocument *doc, StrView name) {
    return ruby_lsp_doc_for(ruby_document_infer(doc).world, ruby_document_path(doc), name);
}
