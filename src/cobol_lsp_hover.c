#include "cobol_lsp_hover.h"

#include <ctype.h>

static void surround(Str *out, const char *left, StrView text, const char *right) {
    str_append_cstr(out, left);
    str_append(out, text);
    str_append_cstr(out, right);
}

StrView cobol_lsp_display_basename(StrView path) {
    const size_t slash = sv_rfind_char(path, '/');
    return slash == SV_NPOS ? path : sv_tail(path, slash + 1);
}

static void footer(Str *out, const CobolLspSourceDocument *doc, size_t unit, const CobolLspUnitItem *item) {
    if (!unit) {
        str_appendf(out, "\n\n*line %d*", item->line + 1);
    } else {
        surround(out, "\n\n*", cobol_lsp_display_basename(str_view(&doc->units.items[unit]->path)), ":");
        str_appendf(out, "%d*", item->line + 1);
    }
}

static StrView trim(StrView raw) {
    size_t start = 0, end = raw.len;
    while (start < end && isspace((unsigned char)raw.ptr[start])) start++;
    while (start < end && isspace((unsigned char)raw.ptr[end - 1])) end--;
    return sv_sub(raw, start, end - start);
}

static void append_compact(Str *out, const StrList *lines, const char *prefix) {
    Str text = STR_INIT;
    for (size_t i = 0; i < lines->len; i++) {
        const StrView line = trim(str_view(&lines->items[i]));
        if (!line.len) {
            if (text.len) break;
            continue;
        }
        if (text.len) str_push(&text, ' ');
        str_append(&text, line);
    }
    if (text.len > 120) {
        str_truncate(&text, 117);
        str_append_cstr(&text, "...");
    }
    if (text.len) surround(out, prefix, str_view(&text), "");
    str_free(&text);
}

static bool looks_cpp(const StrList *lines) {
    if (lines->len && sv_starts_with(str_view(&lines->items[0]), SV_LIT("C++ "))) return false;
    for (size_t i = 0; i < lines->len; i++) {
        const StrView line = str_view(&lines->items[i]);
        if (sv_find(line, SV_LIT("::"), 0) != SV_NPOS || sv_find_char(line, '(', 0) != SV_NPOS ||
            sv_find(line, SV_LIT("->"), 0) != SV_NPOS) return true;
    }
    return false;
}

static Str doc_head(const CobolLspDocText *docs, StrView decl) {
    Str out = STR_INIT;
    if (docs->signature.len) {
        Str signature = strlist_join(&docs->signature, SV_LIT("\n"));
        const bool cpp = looks_cpp(&docs->signature);
        surround(&out, cpp ? "```cpp\n" : "", str_view(&signature), cpp ? "\n```\n" : "\n\n");
        str_free(&signature);
    }
    str_append_cstr(&out, "```cobol\n");
    for (size_t i = 0; i < docs->calls.len; i++) surround(&out, "", str_view(&docs->calls.items[i].line), "\n");
    if (docs->using_line.len) surround(&out, "", str_view(&docs->using_line), "\n");
    surround(&out, "", decl, "\n```");
    return out;
}

static void append_body(Str *out, const CobolLspDocText *docs) {
    if (!docs->body.len) return;
    Str body = strlist_join(&docs->body, SV_LIT("\n"));
    surround(out, "\n\n", str_view(&body), "");
    str_free(&body);
}

Str cobol_lsp_short_doc(const CobolLspUnitItem *item) {
    CobolLspDocText docs = cobol_lsp_item_doc(item);
    Str out = doc_head(&docs, str_view(&item->decl));
    append_body(&out, &docs);
    cobol_lsp_doc_free(&docs);
    return out;
}

static void list_fields(Str *out, const CobolLspParsedUnit *unit, const CobolLspUnitItem *item,
                        int depth, int *count) {
    for (size_t i = 0; i < item->children.len; i++) {
        const CobolLspUnitItem *field = &unit->items.items[item->children.items[i]];
        if (field->level == 88 || ++*count > 60) continue;
        str_push(out, '\n');
        for (int j = 0; j < depth; j++) str_append_cstr(out, "  ");
        surround(out, "- `", field->name.len ? field->name : SV_LIT("FILLER"), "`");
        if (field->clauses.len) surround(out, " `", str_view(&field->clauses), "`");
        append_compact(out, &field->doc, ": ");
        list_fields(out, unit, field, depth + 1, count);
    }
}

static Str record_hover(const CobolLspSourceDocument *doc, size_t unit, const CobolLspUnitItem *item) {
    Str out = cobol_lsp_short_doc(item);
    Str fields = STR_INIT;
    int count = 0;
    list_fields(&fields, &doc->units.items[unit]->parsed, item, 0, &count);
    if (fields.len) {
        surround(&out, "\n\n**Fields**\n", str_view(&fields), "");
        if (count > 60) str_appendf(&out, "\n- ... and %d more", count - 60);
    }
    str_free(&fields);
    footer(&out, doc, unit, item);
    return out;
}

Str cobol_lsp_item_hover(const CobolLspSourceDocument *doc, size_t unit, const CobolLspUnitItem *item) {
    if (item->level == 1 && (item->children.len || item->calls.len)) return record_hover(doc, unit, item);
    const CobolLspUnitItem *items = doc->units.items[unit]->parsed.items.items;
    const CobolLspUnitItem *parent = item->parent >= 0 ? &items[item->parent] : NULL;
    CobolLspDocText docs = cobol_lsp_item_doc(item);
    Str out = doc_head(&docs, str_view(&item->decl));
    if (item->level == 0) {
        str_append_cstr(&out, "\n\nParagraph");
        if (parent) surround(&out, " in section `", parent->name, "`");
    }
    if (item->level == -1) str_append_cstr(&out, "\n\nSection");
    if (item->level == 78 || item->level == 88) {
        Str upper = cobol_upper(str_view(&item->clauses));
        const size_t value = sv_find(str_view(&upper), SV_LIT("VALUE"), 0);
        if (value != SV_NPOS) {
            surround(&out, "\n\n**Value:** `", trim(sv_tail(str_view(&item->clauses), value + 5)), "`");
        }
        str_free(&upper);
    }
    append_body(&out, &docs);
    cobol_lsp_doc_free(&docs);
    if (item->level == 88 && !item->doc.len && parent) append_compact(&out, &parent->doc, "\n\n");
    bool values = false;
    for (size_t i = 0; i < item->children.len; i++) {
        const CobolLspUnitItem *value = &items[item->children.items[i]];
        if (value->level != 88) continue;
        if (!values) str_append_cstr(&out, "\n\n**Values**\n");
        values = true;
        surround(&out, "\n- `", value->name, "`");
        if (value->clauses.len) surround(&out, " ", str_view(&value->clauses), "");
        append_compact(&out, &value->doc, ": ");
    }
    if (item->level >= 2 && item->level <= 88 && parent) {
        const CobolLspUnitItem *top = parent;
        while (top->parent >= 0) top = &items[top->parent];
        if (item->level == 88) {
            surround(&out, "\n\nCondition on `", parent->name, "`");
            if (top != parent) surround(&out, ", in `", top->name, "`");
        } else {
            surround(&out, "\n\nIn `", top->name, "`");
        }
        if (top->call_name.len) surround(&out, " (`CALL \"", top->call_name, "\"`)");
    }
    footer(&out, doc, unit, item);
    return out;
}

static Str copy_hover(const CobolLspSourceDocument *doc, size_t copy) {
    const StrView resolved = str_view(&doc->resolved.items[copy]);
    Str out = STR_INIT;
    if (!resolved.len) {
        surround(&out, "`COPY ", doc->own.parsed.copies.items[copy].name, "`: copybook not found. Searched:\n");
        for (size_t i = 0; i < doc->dirs.len; i++) surround(&out, "\n- `", str_view(&doc->dirs.items[i]), "`");
        return out;
    }
    surround(&out, "Copybook `", resolved, "`");
    const CobolLspSourceUnit *book = NULL;
    for (size_t i = 1; i < doc->units.len; i++) {
        if (sv_eq(str_view(&doc->units.items[i]->path), resolved)) book = doc->units.items[i];
    }
    if (!book) return out;
    int count = 0;
    for (size_t i = 0; i < book->parsed.items.len; i++) {
        const CobolLspUnitItem *item = &book->parsed.items.items[i];
        if (!item->key.len || (item->level != 1 && item->level != 77 && item->level != 78)) continue;
        if (++count > 40) continue;
        if (count == 1) str_append_cstr(&out, "\n\n**Records**\n");
        surround(&out, "\n- `", item->name, "`");
        if (item->call_name.len) surround(&out, " `CALL \"", item->call_name, "\"`");
        CobolLspDocText docs = cobol_lsp_item_doc(item);
        append_compact(&out, &docs.body, ": ");
        cobol_lsp_doc_free(&docs);
    }
    if (count > 40) str_appendf(&out, "\n- ... and %d more", count - 40);
    return out;
}

CobolLspHoverResult cobol_lsp_hover(const CobolLspSourceDocument *doc, int line, int col) {
    const CobolLspParsedUnit *unit = &doc->own.parsed;
    const int copy = cobol_lsp_unit_copy_at(unit, line, col);
    if (copy >= 0) {
        const CobolLspUnitCopy *item = &unit->copies.items[copy];
        return (CobolLspHoverResult){true, copy_hover(doc, (size_t)copy),
                                     {item->line, item->col, item->line, item->end_col}};
    }
    const int index = cobol_lsp_unit_token_at(unit, line, col);
    if (index < 0) return (CobolLspHoverResult){0};
    const CobolLspUnitToken *token = &unit->tokens.items[index];
    const bool call = token->lex.kind == COBOL_LSP_STRING && index > 0 &&
                      token[-1].lex.kind == COBOL_LSP_WORD && sv_eq_cstr(str_view(&token[-1].lex.value), "CALL");
    CobolLspDefinitionRef ref;
    if (call) {
        if (!cobol_lsp_call_target(doc, str_view(&token->lex.value), &ref)) return (CobolLspHoverResult){0};
    } else if (token->lex.kind != COBOL_LSP_WORD || !cobol_lsp_resolve_word(doc, unit, index, &ref)) {
        return (CobolLspHoverResult){0};
    }
    const CobolLspUnitItem *item = &doc->units.items[ref.unit]->parsed.items.items[ref.item];
    Str text = call ? record_hover(doc, ref.unit, item) : cobol_lsp_item_hover(doc, ref.unit, item);
    return (CobolLspHoverResult){true, text, {line, token->lex.col, line, token->lex.end_col}};
}
