#include "vb_lsp_responses.h"

#include <stdlib.h>

#include "base/mem.h"
#include "lsp_uri.h"
#include "vb_lsp_complete.h"
#include "vb_lsp_edits.h"
#include "vb_lsp_presentation.h"
#include "vb_lsp_refs.h"
#include "vb_lsp_syntax.h"

static JsonValue *field(JsonValue *obj, const char *key) {
    return json_object_set(obj, sv_from_cstr(key));
}

static void text(JsonValue *obj, const char *key, StrView value) {
    json_set_string(field(obj, key), value);
}

static void number(JsonValue *obj, const char *key, int value) {
    json_set_number(field(obj, key), value);
}

static void flag(JsonValue *obj, const char *key, bool value) {
    json_set_bool(field(obj, key), value);
}

static JsonValue array(void) {
    JsonValue out = {0};
    json_set_array(&out);
    return out;
}

static JsonValue position(int line, int col) {
    JsonValue out = {0};
    number(&out, "line", line);
    number(&out, "character", col);
    return out;
}

static JsonValue range(VbDeclRange r) {
    JsonValue out = {0};
    *field(&out, "start") = position(r.line, r.col);
    *field(&out, "end") = position(r.end_line, r.end_col);
    return out;
}

static JsonValue markdown(StrView value) {
    JsonValue out = {0};
    text(&out, "kind", SV_LIT("markdown"));
    text(&out, "value", value);
    return out;
}

static JsonValue edit(VbDeclRange selection, StrView replacement) {
    JsonValue out = {0};
    *field(&out, "range") = range(selection);
    text(&out, "newText", replacement);
    return out;
}

JsonValue vb_lsp_capabilities(void) {
    JsonValue caps = {0}, sync = {0}, completion = {0}, signature = {0}, rename = {0}, info = {0};
    flag(&sync, "openClose", true);
    number(&sync, "change", 1);
    flag(&sync, "save", true);
    flag(&completion, "resolveProvider", false);
    json_set_string(json_array_push(field(&completion, "triggerCharacters")), SV_LIT("."));
    JsonValue *triggers = field(&signature, "triggerCharacters");
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));
    flag(&rename, "prepareProvider", true);
    text(&caps, "positionEncoding", SV_LIT("utf-8"));
    *field(&caps, "textDocumentSync") = sync;
    *field(&caps, "completionProvider") = completion;
    *field(&caps, "signatureHelpProvider") = signature;
    *field(&caps, "renameProvider") = rename;
    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider", "documentFormattingProvider",
        "documentRangeFormattingProvider"
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); i++) flag(&caps, providers[i], true);
    text(&info, "name", SV_LIT("mep-vb-lsp"));
    text(&info, "version", SV_LIT("1"));
    JsonValue out = {0};
    *field(&out, "capabilities") = caps;
    *field(&out, "serverInfo") = info;
    return out;
}

JsonValue vb_lsp_diagnostics_json(const VbNativeDocument *doc, StrView uri) {
    JsonValue entries = array();
    if (doc) {
        VbSyntaxDiagnostics diagnostics = vb_lsp_syntax_diagnostics(doc->source);
        for (size_t i = 0; i < diagnostics.len; i++) {
            const VbSyntaxDiagnostic *d = &diagnostics.items[i];
            JsonValue *item = json_array_push(&entries);
            *field(item, "range") = range((VbDeclRange){d->line, d->col, d->end_line, d->end_col});
            number(item, "severity", 1);
            text(item, "code", sv_from_cstr(d->code));
            text(item, "source", SV_LIT("vb"));
            text(item, "message", str_view(&d->message));
        }
        vb_lsp_syntax_diagnostics_free(&diagnostics);
    }
    JsonValue out = {0};
    text(&out, "uri", uri);
    *field(&out, "diagnostics") = entries;
    return out;
}

JsonValue vb_lsp_completion_json(const VbResolveContext *ctx, int line, int col) {
    VbNativeCompletions completions = vb_lsp_complete(ctx, line, col);
    JsonValue items = array();
    for (size_t i = 0; i < completions.len; i++) {
        const VbNativeCompletion *c = &completions.items[i];
        JsonValue *item = json_array_push(&items);
        text(item, "label", str_view(&c->label));
        number(item, "kind", c->kind);
        text(item, "insertText", str_view(&c->label));
        number(item, "insertTextFormat", 1);
        if (c->detail.len) text(item, "detail", str_view(&c->detail));
        if (c->documentation.len) *field(item, "documentation") = markdown(str_view(&c->documentation));
        Str sort = str_printf("%04zu", i);
        text(item, "sortText", str_view(&sort));
        str_free(&sort);
        *field(item, "textEdit") = edit((VbDeclRange){line, c->replace_start, line, c->replace_end},
                                        str_view(&c->label));
    }
    vb_lsp_completions_free(&completions);
    JsonValue out = {0};
    flag(&out, "isIncomplete", false);
    *field(&out, "items") = items;
    return out;
}

JsonValue vb_lsp_hover_json(const VbResolveContext *ctx, int line, int col) {
    VbNativeHover hover = vb_lsp_hover(ctx, line, col);
    JsonValue out = {0};
    if (hover.found) {
        *field(&out, "contents") = markdown(str_view(&hover.text));
        *field(&out, "range") = range(hover.range);
    }
    str_free(&hover.text);
    return out;
}

JsonValue vb_lsp_symbols_json(const VbNativeDocument *doc) {
    const VbDeclarations *decls = &doc->file.declarations;
    JsonValue *nodes = xcalloc(decls->len, sizeof(*nodes));
    for (size_t i = decls->len; i-- > 0;) {
        const VbDeclaration *decl = &decls->items[i];
        JsonValue item = {0};
        text(&item, "name", str_view(&decl->name));
        if (decl->signature.len) text(&item, "detail", str_view(&decl->signature));
        number(&item, "kind", vb_lsp_symbol_kind(decl->kind));
        *field(&item, "range") = range(decl->range);
        *field(&item, "selectionRange") = range(decl->selection);
        if (nodes[i].type != JSON_NULL) *field(&item, "children") = nodes[i];
        if (decl->parent >= 0 && (size_t)decl->parent < i) {
            *json_array_push(&nodes[decl->parent]) = item;
            nodes[i] = (JsonValue){0};
        } else {
            nodes[i] = item;
        }
    }
    JsonValue out = array();
    for (size_t i = 0; i < decls->len; i++) {
        if (decls->items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&out) = nodes[i];
        } else {
            json_free(&nodes[i]);
        }
    }
    free(nodes);
    return out;
}

JsonValue vb_lsp_folds_json(const VbNativeDocument *doc) {
    VbSyntaxFolds folds = vb_lsp_syntax_folds(doc->source);
    JsonValue out = array();
    for (size_t i = 0; i < folds.len; i++) {
        const VbSyntaxFold *fold = &folds.items[i];
        JsonValue *item = json_array_push(&out);
        number(item, "startLine", fold->start_line);
        number(item, "endLine", fold->end_line);
        if (fold->kind[0]) text(item, "kind", sv_from_cstr(fold->kind));
    }
    array_free(&folds);
    return out;
}

JsonValue vb_lsp_definition_json(const VbResolveContext *ctx, StrView uri, int line, int col) {
    VbNativeDefinition result = vb_lsp_definition(ctx, line, col);
    if (!result.found) return (JsonValue){0};
    JsonValue out = array();
    JsonValue *item = json_array_push(&out);
    Str remote = STR_INIT;
    if (result.file) remote = lsp_path_to_uri(str_view(&ctx->files[result.file]->path));
    text(item, "uri", result.file ? str_view(&remote) : uri);
    *field(item, "range") = range(result.range);
    str_free(&remote);
    return out;
}

JsonValue vb_lsp_references_json(const VbResolveContext *ctx, StrView uri, int line, int col,
                                 bool highlights, bool include_declaration) {
    VbNativeReferences refs = vb_lsp_references(ctx, line, col);
    JsonValue out = array();
    for (size_t i = 0; i < refs.len; i++) {
        const VbNativeReference *ref = &refs.items[i];
        if (ref->is_definition && !include_declaration && !highlights) continue;
        JsonValue *item = json_array_push(&out);
        *field(item, "range") = range(ref->range);
        if (highlights) number(item, "kind", ref->is_definition ? 3 : 2);
        else text(item, "uri", uri);
    }
    array_free(&refs);
    return out;
}

JsonValue vb_lsp_prepare_rename_json(const VbNativeDocument *doc, int line, int col) {
    VbNativeRenameTarget target = vb_lsp_prepare_rename(doc->source, line, col);
    JsonValue out = {0};
    if (target.found) {
        *field(&out, "range") = range(target.range);
        text(&out, "placeholder", target.placeholder);
    }
    return out;
}

JsonValue vb_lsp_rename_json(const VbResolveContext *ctx, StrView uri, int line, int col, StrView name, Str *error) {
    if (!vb_lsp_validate_rename(name, error)) return (JsonValue){0};
    VbNativeReferences refs = vb_lsp_references(ctx, line, col);
    JsonValue out = {0};
    if (refs.len) {
        JsonValue edits = array();
        for (size_t i = 0; i < refs.len; i++) {
            const VbNativeReference *ref = &refs.items[i];
            Str replacement = vb_lsp_rename_text(name, ref->escaped);
            *json_array_push(&edits) = edit(ref->range, str_view(&replacement));
            str_free(&replacement);
        }
        *json_object_set(field(&out, "changes"), uri) = edits;
    } else {
        str_set(error, SV_LIT("nothing to rename here"));
    }
    array_free(&refs);
    return out;
}

JsonValue vb_lsp_signature_json(const VbResolveContext *ctx, int line, int col) {
    VbNativeSignature sig = vb_lsp_signature(ctx, line, col);
    JsonValue out = {0};
    if (sig.found) {
        JsonValue item = {0}, params = array();
        text(&item, "label", str_view(&sig.label));
        if (sig.documentation.len) *field(&item, "documentation") = markdown(str_view(&sig.documentation));
        for (size_t i = 0; i < sig.params.len; i++)
            text(json_array_push(&params), "label", str_view(&sig.params.items[i]));
        *field(&item, "parameters") = params;
        *json_array_push(field(&out, "signatures")) = item;
        number(&out, "activeSignature", 0);
        number(&out, "activeParameter", sig.active_param);
    }
    vb_lsp_signature_free(&sig);
    return out;
}

JsonValue vb_lsp_format_json(const StrView *lines, size_t count, int indent, int first, int last, Str *error) {
    VbLspFormatEdits changes = ARRAY_INIT;
    bool ok = vb_lsp_format_edits(lines, count, indent, first, last, &changes, error);
    JsonValue out = {0};
    if (ok) {
        json_set_array(&out);
        for (size_t i = 0; i < changes.len; i++) {
            const VbLspFormatEdit *item = &changes.items[i];
            *json_array_push(&out) = edit((VbDeclRange){item->line, 0, item->line, item->end_col},
                                          str_view(&item->new_text));
        }
    }
    vb_lsp_format_edits_free(&changes);
    return out;
}
