// UTF-8 positions are zero-based byte columns throughout.
#include "indexed_lsp_server.h"
#include "lsp_uri.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

static JsonValue *field(JsonValue *v, const char *key) {
    return json_object_set(v, sv_from_cstr(key));
}
static void text(JsonValue *v, const char *key, StrView s) {
    json_set_string(field(v, key), s);
}
static void number(JsonValue *v, const char *key, int n) {
    json_set_number(field(v, key), n);
}
static void markdown(JsonValue *v, const char *key, StrView value) {
    JsonValue *doc = field(v, key);
    text(doc, "kind", SV_LIT("markdown"));
    text(doc, "value", value);
}
static void position(JsonValue *v, int line, int col) {
    number(v, "line", line);
    number(v, "character", col);
}
static void range(JsonValue *v, IndexedRange r) {
    position(field(v, "start"), r.line, r.col);
    position(field(v, "end"), r.end_line, r.end_col);
}
static void edit(JsonValue *v, IndexedRange r, StrView replacement) {
    range(field(v, "range"), r);
    text(v, "newText", replacement);
}
static void edits(JsonValue *v, IndexedEdits list) {
    json_set_array(v);
    for (size_t i = 0; i < list.len; i++)
        edit(json_array_push(v), list.items[i].range, list.items[i].new_text);
}
static const JsonValue *get(const JsonValue *v, const char *name) {
    return v ? json_object_get(v, sv_from_cstr(name)) : NULL;
}
static int integer(const JsonValue *v, const char *key) {
    const JsonValue *n = get(v, key);
    if (!n || n->type != JSON_NUMBER) return 0;
    return n->number > (double)INT_MIN - 1 && n->number < (double)INT_MAX + 1 ? (int)n->number : INT_MIN;
}

JsonValue indexed_diagnostics_json(IndexedDiagnostics diagnostics) {
    JsonValue arr = {0};
    json_set_array(&arr);
    for (size_t i = 0; i < diagnostics.len; i++) {
        const IndexedDiagnostic *d = &diagnostics.items[i];
        JsonValue *j = json_array_push(&arr);
        range(field(j, "range"), d->range);
        number(j, "severity", d->severity);
        text(j, "code", d->code);
        text(j, "source", sv_from_cstr(indexed_name));
        text(j, "message", d->message);
        if (d->unnecessary || d->deprecated) {
            JsonValue *tags = field(j, "tags");
            if (d->unnecessary) json_set_number(json_array_push(tags), 1);
            if (d->deprecated) json_set_number(json_array_push(tags), 2);
        }
    }
    return arr;
}
static JsonValue completion(IndexedQuery q) {
    IndexedCompletions items = indexed_completions(q);
    JsonValue result = {0};
    json_set_bool(field(&result, "isIncomplete"), false);
    JsonValue *arr = field(&result, "items");
    json_set_array(arr);
    for (size_t i = 0; i < items.len; i++) {
        const IndexedCompletion *it = &items.items[i];
        JsonValue *j = json_array_push(arr);
        text(j, "label", it->label);
        number(j, "kind", it->kind);
        text(j, "insertText", it->insert_text);
        number(j, "insertTextFormat", 1);
        if (it->detail.len) text(j, "detail", it->detail);
        if (it->documentation.len) markdown(j, "documentation", it->documentation);
        char sort[32];
        snprintf(sort, sizeof sort, "%04zu", i);
        text(j, "sortText", sv_from_cstr(sort));
        edit(field(j, "textEdit"), (IndexedRange){q.line, it->replace_start, q.line, it->replace_end}, it->insert_text);
    }
    return result;
}
static JsonValue symbols(IndexedQuery q) {
    IndexedSymbols syms = indexed_symbols(q);
    JsonValue *nodes = arena_calloc(q.arena, syms.len, sizeof(*nodes));
    // The outline is in preorder. Assemble children in reverse traversal
    // order, then emit the roots in source order, as in the original servers.
    for (size_t i = syms.len; i-- > 0;) {
        const IndexedSymbol *s = &syms.items[i];
        JsonValue j = {0};
        text(&j, "name", s->name);
        if (s->detail.len) text(&j, "detail", s->detail);
        number(&j, "kind", s->kind);
        range(field(&j, "range"), s->range);
        range(field(&j, "selectionRange"), s->selection);
        if (nodes[i].type != JSON_NULL) *field(&j, "children") = nodes[i];
        if (s->parent >= 0 && (size_t)s->parent < i)
            *json_array_push(&nodes[s->parent]) = j;
        else
            nodes[i] = j;
    }
    JsonValue out = {0};
    json_set_array(&out);
    for (size_t i = 0; i < syms.len; i++)
        if (nodes[i].type == JSON_OBJECT) *json_array_push(&out) = nodes[i];
    return out;
}
static JsonValue signature(IndexedQuery q) {
    IndexedSignature s = indexed_signature(q);
    JsonValue out = {0};
    if (!s.found) return out;
    JsonValue *sig = json_array_push(field(&out, "signatures"));
    text(sig, "label", s.label);
    if (s.documentation.len) markdown(sig, "documentation", s.documentation);
    JsonValue *params = field(sig, "parameters");
    json_set_array(params);
    for (size_t i = 0; i < s.params.len; i++)
        text(json_array_push(params), "label", s.params.items[i]);
    number(&out, "activeSignature", 0);
    number(&out, "activeParameter", s.active_param);
    return out;
}

JsonValue indexed_response(IndexedQuery q, StrView method, StrView uri, StrView path, StrView source,
                           const JsonValue *params, Str *error, int *code) {
    JsonValue out = {0};
    *code = -32803;
    q.line = integer(get(params, "position"), "line");
    q.col = integer(get(params, "position"), "character");
    if (sv_eq_cstr(method, "textDocument/completion")) return completion(q);
    if (sv_eq_cstr(method, "textDocument/documentSymbol")) return symbols(q);
    if (sv_eq_cstr(method, "textDocument/signatureHelp")) return signature(q);
    if (sv_eq_cstr(method, "textDocument/hover")) {
        IndexedHover h = indexed_hover(q);
        if (h.found) {
            markdown(&out, "contents", h.text);
            range(field(&out, "range"), h.range);
        }
    } else if (sv_eq_cstr(method, "textDocument/foldingRange")) {
        IndexedFolds list = indexed_folds(q);
        json_set_array(&out);
        for (size_t i = 0; i < list.len; i++) {
            IndexedFold f = list.items[i];
            JsonValue *j = json_array_push(&out);
            number(j, "startLine", f.start_line);
            number(j, "endLine", f.end_line);
            if (f.kind.len) text(j, "kind", f.kind);
        }
    } else if (sv_eq_cstr(method, "textDocument/definition")) {
        IndexedLocations list = indexed_definition(q);
        for (size_t i = 0; i < list.len; i++) {
            IndexedLocation loc = list.items[i];
            JsonValue *j = json_array_push(&out);
            if (loc.path.len) {
                Str target = lsp_path_to_uri(loc.path);
                text(j, "uri", str_view(&target));
                str_free(&target);
            } else
                text(j, "uri", uri);
            range(field(j, "range"), loc.range);
        }
    } else if (sv_eq_cstr(method, "textDocument/references") || sv_eq_cstr(method, "textDocument/documentHighlight")) {
        bool highlight = sv_eq_cstr(method, "textDocument/documentHighlight");
        const JsonValue *ctx = get(params, "context"), *include = get(ctx, "includeDeclaration");
        bool decl = highlight || !ctx || (include && include->type == JSON_BOOL && include->boolean);
        IndexedReferences list = indexed_references(q);
        json_set_array(&out);
        for (size_t i = 0; i < list.len; i++) {
            IndexedReference ref = list.items[i];
            if (ref.is_definition && !decl) continue;
            JsonValue *j = json_array_push(&out);
            range(field(j, "range"), ref.range);
            if (highlight)
                number(j, "kind", ref.is_definition ? 3 : 2);
            else
                text(j, "uri", uri);
        }
    } else if (sv_eq_cstr(method, "textDocument/prepareRename")) {
        IndexedRenameTarget t = indexed_prepare_rename(q);
        if (t.found) {
            range(field(&out, "range"), t.range);
            text(&out, "placeholder", t.placeholder);
        }
    } else if (sv_eq_cstr(method, "textDocument/rename")) {
        const JsonValue *name = get(params, "newName");
        IndexedEdits list =
            indexed_rename(q, name && name->type == JSON_STRING ? str_view(&name->string) : SV_LIT(""), error);
        if (!error->len) edits(json_object_set(field(&out, "changes"), uri), list);
    } else if (indexed_formatter.edits && (sv_eq_cstr(method, "textDocument/formatting") ||
                                           ((indexed_language == INDEXED_SWIFT || indexed_language == INDEXED_SCHEME) &&
                                            sv_eq_cstr(method, "textDocument/rangeFormatting")))) {
        int indent = integer(get(params, "options"), "tabSize");
        if (indent <= 0 || indent > 16) indent = 4;
        int first = -1, last = -1;
        if (sv_eq_cstr(method, "textDocument/rangeFormatting")) {
            const JsonValue *r = get(params, "range");
            first = integer(get(r, "start"), "line");
            last = integer(get(r, "end"), "line");
            if (!integer(get(r, "end"), "character") && last > first) last--;
        }
        IndexedEdits list = indexed_formatter.edits(q.arena, source, path, indent, first, last, error);
        if (!error->len) edits(&out, list);
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        if (params) json_copy(&out, params);
    } else {
        *code = -32601;
        str_append_cstr(error, "Unsupported method: ");
        str_append(error, method);
    }
    return out;
}
