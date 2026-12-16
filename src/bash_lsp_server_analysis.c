// Translate per-request analysis results to the JSON-RPC wire format.
#include "bash_lsp_server.h"
#include "bash_lsp.h"
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>

static const JsonValue *get(const JsonValue *v, const char *k) {
    return v ? json_object_get(v, sv_from_cstr(k)) : NULL;
}
static int integer(const JsonValue *v, const char *k, int fallback) {
    const JsonValue *n = get(v, k);
    return n && n->type == JSON_NUMBER && n->number >= INT_MIN && n->number <= INT_MAX ? (int)n->number : fallback;
}
static bool flag(const JsonValue *v, const char *k) {
    const JsonValue *b = get(v, k);
    return b && b->type == JSON_BOOL && b->boolean;
}
static StrView string_field(const JsonValue *v, const char *k) {
    const JsonValue *s = get(v, k);
    return s && s->type == JSON_STRING ? str_view(&s->string) : SV_LIT("");
}
static JsonValue *field(JsonValue *v, const char *k) {
    return json_object_set(v, sv_from_cstr(k));
}
static void text(JsonValue *v, const char *k, StrView s) {
    json_set_string(field(v, k), s);
}
static void number(JsonValue *v, const char *k, int n) {
    json_set_number(field(v, k), n);
}
static void position(JsonValue *v, int line, int col) {
    number(v, "line", line);
    number(v, "character", col);
}
static void range(JsonValue *v, const char *k, BashRange r) {
    JsonValue *obj = field(v, k);
    position(field(obj, "start"), r.line, r.col);
    position(field(obj, "end"), r.end_line, r.end_col);
}

static BashIndex document_index(const StrList *lines) {
    Str src = lines ? strlist_join(lines, SV_LIT("\n")) : (Str){0};
    BashIndex ix = bash_build_index(str_view(&src));
    str_free(&src);
    return ix;
}

static void completions(BashPath *path, BashIndex *ix, int line, int col, JsonValue *result) {
    BashCompletions items = bash_lsp_completions(ix, line, col, path);
    json_set_bool(field(result, "isIncomplete"), false);
    JsonValue *arr = field(result, "items");
    json_set_array(arr);
    for (size_t i = 0; i < items.len; i++) {
        const BashLspCompletionItem *it = &items.items[i];
        JsonValue *j = json_array_push(arr);
        text(j, "label", it->label);
        number(j, "kind", (int)it->kind);
        text(j, "insertText", it->insert_text);
        number(j, "insertTextFormat", 1);
        if (it->detail.len) text(j, "detail", it->detail);
        if (it->documentation.len) text(j, "documentation", it->documentation);
        char order[32];
        snprintf(order, sizeof order, "%04zu", i);
        text(j, "sortText", sv_from_cstr(order));
        JsonValue *edit = field(j, "textEdit");
        range(edit, "range", (BashRange){line, it->replace_start, line, it->replace_end});
        text(edit, "newText", it->insert_text);
    }
}

static void symbols(BashIndex *ix, JsonValue *result) {
    BashSymbols syms = bash_lsp_symbols(ix);
    JsonValue *nodes = arena_calloc(&ix->parse.arena, syms.len, sizeof(JsonValue));
    // Move children into each parent before moving that parent to its owner.
    for (size_t i = syms.len; i-- > 0;) {
        const BashLspSymbol *s = &syms.items[i];
        JsonValue j = {0};
        text(&j, "name", s->name);
        if (s->detail.len) text(&j, "detail", s->detail);
        number(&j, "kind", (int)s->kind);
        size_t last = (size_t)s->range.end_line;
        if (last >= ix->lines.len) last = ix->lines.len - 1;
        range(&j, "range", (BashRange){s->range.line, 0, (int)last, (int)ix->lines.items[last].len});
        range(&j, "selectionRange", s->sel_range);
        if (nodes[i].type != JSON_NULL) json_object_append(&j, SV_LIT("children"), &nodes[i]);
        if (s->parent >= 0)
            *json_array_push(&nodes[s->parent]) = j;
        else
            nodes[i] = j;
    }
    json_set_array(result);
    for (size_t i = 0; i < syms.len; i++)
        if (syms.items[i].parent < 0) *json_array_push(result) = nodes[i];
}

static void edits(JsonValue *out, BashEdits list) {
    json_set_array(out);
    for (size_t i = 0; i < list.len; i++) {
        JsonValue *j = json_array_push(out);
        range(j, "range", list.items[i].range);
        text(j, "newText", list.items[i].new_text);
    }
}
static void signature(JsonValue *result, BashLspSignature sig) {
    if (!sig.found) return;
    JsonValue *j = json_array_push(field(result, "signatures"));
    text(j, "label", sig.label);
    if (sig.documentation.len) text(j, "documentation", sig.documentation);
    JsonValue *params = field(j, "parameters");
    json_set_array(params);
    for (size_t i = 0; i < sig.params.len; i++)
        text(json_array_push(params), "label", sig.params.items[i]);
    if (sig.active_param >= 0) number(j, "activeParameter", sig.active_param);
    number(result, "activeSignature", 0);
    if (sig.active_param >= 0) number(result, "activeParameter", sig.active_param);
}

void bash_server_analyze(BashPath *path, BashServerRequest request, const StrList *lines, const JsonValue *params,
                         JsonValue *result, Str *error) {
    BashIndex ix = document_index(lines);
    const JsonValue *pos = get(params, "position");
    int line = integer(pos, "line", 0), col = integer(pos, "character", 0);
    StrView uri = string_field(get(params, "textDocument"), "uri");
    json_set_null(result);
    switch (request) {
        case BASH_SERVER_COMPLETION: completions(path, &ix, line, col, result); break;
        case BASH_SERVER_HOVER: {
            BashLspHoverInfo h = bash_lsp_hover(&ix, line, col);
            if (h.found) {
                JsonValue *contents = field(result, "contents");
                text(contents, "kind", SV_LIT("plaintext"));
                text(contents, "value", h.text);
                range(result, "range", h.range);
            }
            break;
        }
        case BASH_SERVER_SYMBOLS: symbols(&ix, result); break;
        case BASH_SERVER_FOLDS: {
            BashFolds folds = bash_lsp_folds(&ix);
            json_set_array(result);
            for (size_t i = 0; i < folds.len; i++) {
                const BashLspFold *f = &folds.items[i];
                JsonValue *j = json_array_push(result);
                number(j, "startLine", f->start_line);
                number(j, "endLine", f->end_line);
                if (f->kind.len) text(j, "kind", f->kind);
            }
            break;
        }
        case BASH_SERVER_DEFINITION: {
            BashLspLocation loc = bash_lsp_definition(&ix, line, col);
            if (loc.found) {
                text(result, "uri", uri);
                range(result, "range", loc.range);
            }
            break;
        }
        case BASH_SERVER_REFERENCES:
        case BASH_SERVER_HIGHLIGHTS: {
            bool highlight = request == BASH_SERVER_HIGHLIGHTS;
            const JsonValue *context = get(params, "context");
            bool include = highlight || !context || flag(context, "includeDeclaration");
            BashReferences refs = bash_lsp_references(&ix, line, col);
            json_set_array(result);
            for (size_t i = 0; i < refs.len; i++) {
                const BashLspReference *r = &refs.items[i];
                if (r->is_definition && !include) continue;
                JsonValue *j = json_array_push(result);
                if (!highlight) text(j, "uri", uri);
                range(j, "range", r->range);
                if (highlight) number(j, "kind", r->is_write ? 3 : 2);
            }
            break;
        }
        case BASH_SERVER_SIGNATURE: signature(result, bash_lsp_signature_help(&ix, line, col)); break;
        case BASH_SERVER_PREPARE_RENAME: {
            BashLspRenameTarget t = bash_lsp_prepare_rename(&ix, line, col);
            if (t.found) {
                range(result, "range", t.range);
                text(result, "placeholder", t.placeholder);
            }
            break;
        }
        case BASH_SERVER_RENAME: {
            BashEdits list = bash_lsp_rename(&ix, line, col, string_field(params, "newName"), error);
            if (!error->len) edits(json_object_set(field(result, "changes"), uri), list);
            break;
        }
        case BASH_SERVER_FORMATTING: {
            const JsonValue *opts = get(params, "options");
            int n = integer(opts, "tabSize", 4);
            StrView indent = flag(opts, "insertSpaces") ? sv_make("                ", n > 0 && n <= 16 ? (size_t)n : 4)
                                                        : SV_LIT("\t");
            edits(result, bash_lsp_format(&ix, indent));
            break;
        }
    }
    bash_index_free(&ix);
}

void bash_server_diagnostics(const StrList *lines, JsonValue *result) {
    BashIndex ix = document_index(lines);
    BashDiagnostics list = bash_lsp_diagnostics(&ix);
    json_set_array(result);
    for (size_t i = 0; i < list.len; i++) {
        const BashLspDiagnostic *d = &list.items[i];
        JsonValue *j = json_array_push(result);
        range(j, "range", d->range);
        number(j, "severity", (int)d->severity);
        text(j, "code", d->code);
        text(j, "source", SV_LIT("bash"));
        text(j, "message", d->message);
    }
    bash_index_free(&ix);
}

bool bash_server_print_lint(const char *path, const StrList *lines) {
    BashIndex ix = document_index(lines);
    BashDiagnostics list = bash_lsp_diagnostics(&ix);
    bool failed = false;
    for (size_t i = 0; i < list.len; i++) {
        const BashLspDiagnostic *d = &list.items[i];
        Str message = bash_lsp_format_diagnostic(sv_from_cstr(path), d);
        puts(str_cstr(&message));
        str_free(&message);
        if (bash_lsp_diagnostic_fails(d)) failed = true;
    }
    bash_index_free(&ix);
    return failed;
}
