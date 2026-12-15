#include "maxima_lsp_presentation.h"

#include "base/map.h"
#include "base/sort.h"

#include <limits.h>
#include "maxima_lsp_position.h"
#include "maxima_lsp_walker.h"

static void describe_binding(Str *text, const MxLspBinding *binding) {
    const StrView signature = binding->signature;
    const char *description = "variable";
    switch (binding->kind) {
        case MX_BIND_FUNCTION: description = "function"; break;
        case MX_BIND_ARRAY_FUN: description = "array function"; break;
        case MX_BIND_MACRO: description = "macro"; break;
        case MX_BIND_PARAM: description = "parameter"; break;
        case MX_BIND_LOCAL: description = "block local"; break;
        case MX_BIND_LOOP_VAR: description = "loop variable"; break;
        case MX_BIND_OPERATOR: description = "operator"; break;
        case MX_BIND_GLOBAL: break;
    }
    if (signature.len == 0) {
        str_append_cstr(text, description);
    } else {
        str_append(text, signature);
        if (binding->kind == MX_BIND_ARRAY_FUN || binding->kind == MX_BIND_MACRO)
            str_appendf(text, "  (%s)", description);
    }
}

static void append_vocabulary_hover(Str *text, const MaximaLspVocabEntry *entry) {
    str_appendf(text, "`%s` -- %s\n\n%s", entry->name, entry->detail, entry->doc);
}

MxLspHover mx_lsp_hover(const StrView *lines, size_t count, int line, int col) {
    MxLspHover out = {0};
    if (line < 0 || (size_t)line >= count) return out;
    const MxLspWord word = mx_lsp_name_at(lines[line], col);
    if (word.text.len == 0) {
        int start, end;
        const MaximaLspVocabEntry *entry = mx_lsp_operator_at(lines[line], col, &start, &end);
        if (entry) {
            out.found = true;
            out.range = (MxLexRange){line, start, line, end};
            append_vocabulary_hover(&out.text, entry);
        }
        return out;
    }

    out.found = true;
    out.range = (MxLexRange){line, word.start, line, word.end};
    MxLspIndex index;
    mx_lsp_build_index(&index, lines, count);
    const int binding = mx_lsp_resolved_binding_at(&index, line, word.start);
    if (binding >= 0) {
        const MxLspBinding *b = &index.bindings.items[binding];
        str_push(&out.text, '`');
        str_append(&out.text, b->name);
        str_append_cstr(&out.text, "` -- ");
        describe_binding(&out.text, b);
        str_appendf(&out.text, "\n\nDefined on line %lld of this file.", (long long)b->range.line + 1);
        mx_lsp_index_free(&index);
        return out;
    }
    mx_lsp_index_free(&index);

    const MaximaLspVocabEntry *entry = maxima_lsp_find_vocab(word.text.ptr, word.text.len);
    if (entry) {
        append_vocabulary_hover(&out.text, entry);
        return out;
    }

    const MaximaBuiltinDecl *decl = maxima_lsp_find_builtin(word.text.ptr, word.text.len);
    if (decl) {
        str_appendf(&out.text, "`%s` -- Maxima %s", *decl->signature ? decl->signature : decl->name, decl->kind);
        if (*decl->package)
            str_appendf(&out.text, "\n\nFrom the `%s` package: `load(%s)` before using it.",
                        decl->package, decl->package);
        return out;
    }

    str_push(&out.text, '`');
    str_append(&out.text, word.text);
    str_append_cstr(&out.text, "` -- an unbound symbol.\n\nNothing in this file binds it, so Maxima treats it as "
                               "an algebraic unknown.");
    return out;
}

static StrView own_text(Arena *arena, StrView text) {
    return text.len ? sv_make(arena_strndup(arena, text.ptr, text.len), text.len) : (StrView){0};
}

static void add_completion(MxLspCompletions *out, StrView label, MxLspCompletionKind kind, StrView detail,
                           StrView documentation) {
    MxLspCompletion item = {own_text(&out->text, label), own_text(&out->text, detail), documentation, kind};
    array_push(&out->items, item);
}

static bool add_name(StrMap *seen, StrView name, StrView prefix) {
    if (!sv_starts_with(name, prefix)) return false;
    bool added;
    (void)strmap_put(seen, name, &added);
    return added;
}

static void add_vocabulary(MxLspCompletions *out, StrMap *seen, StrView prefix, const MaximaLspVocabEntry *entries,
                           size_t count, MxLspCompletionKind kind) {
    for (size_t i = 0; i < count; ++i) {
        const MaximaLspVocabEntry *entry = &entries[i];
        const StrView name = sv_from_cstr(entry->name);
        if (!add_name(seen, name, prefix)) continue;
        add_completion(out, name, kind, sv_from_cstr(entry->detail), sv_from_cstr(entry->doc));
    }
}

MxLspCompletions mx_lsp_completions(const StrView *lines, size_t count, int line, int col) {
    MxLspCompletions out = {.replace_start = col, .replace_end = col};
    arena_init(&out.text);
    StrView prefix = {0};
    if (line >= 0 && (size_t)line < count) {
        const MxLspWord word = mx_lsp_name_at(lines[line], col);
        if (word.text.len != 0) {
            out.replace_start = word.start;
            out.replace_end = col < word.start ? word.start : col;
            prefix = sv_sub(word.text, 0, (size_t)(out.replace_end - word.start));
        }
    }

    MxDocument doc = {0};
    MxLspIndex index;
    mx_parse_document(lines, count, &doc);
    mx_lsp_index_init(&index);
    mx_lsp_walk(&doc, &index);
    StrMap seen;
    strmap_init(&seen, 1);
    Str detail = STR_INIT;
    for (size_t i = 0; i < index.bindings.len; ++i) {
        const MxLspBinding *b = &index.bindings.items[i];
        if (b->name.len == 0 || !add_name(&seen, b->name, prefix)) continue;
        MxLspCompletionKind kind = MX_COMPLETION_VARIABLE;
        if (b->kind == MX_BIND_FUNCTION || b->kind == MX_BIND_MACRO) kind = MX_COMPLETION_FUNCTION;
        if (b->kind == MX_BIND_ARRAY_FUN) kind = MX_COMPLETION_FIELD;
        str_clear(&detail);
        describe_binding(&detail, b);
        add_completion(&out, b->name, kind, str_view(&detail), SV_LIT("Defined in this file."));
    }
    for (size_t i = 0; i < doc.operators.len; ++i) {
        const MxOperatorDecl *op = &doc.operators.items[i];
        if (!add_name(&seen, op->text, prefix)) continue;
        str_clear(&detail);
        if (op->package.len == 0) {
            str_append_cstr(&detail, "operator declared in this file");
        } else {
            str_append_cstr(&detail, "operator from ");
            str_append(&detail, op->package);
        }
        add_completion(&out, op->text, MX_COMPLETION_OPERATOR, str_view(&detail), (StrView){0});
    }
    add_vocabulary(&out, &seen, prefix, kMaximaLspKeywords, kMaximaLspKeywordsCount, MX_COMPLETION_KEYWORD);
    add_vocabulary(&out, &seen, prefix, kMaximaLspConstants, kMaximaLspConstantsCount, MX_COMPLETION_CONSTANT);
    for (size_t i = 0; i < kMaximaBuiltinDeclCount; ++i) {
        const MaximaBuiltinDecl *decl = &kMaximaBuiltinDecls[i];
        const StrView name = sv_from_cstr(decl->name);
        if (name.len == 0 || !mx_lex_is_name_start(*name.ptr) || !add_name(&seen, name, prefix)) continue;
        const MaximaLspVocabEntry *vocab = maxima_lsp_find_vocab(name.ptr, name.len);
        StrView rest = sv_from_cstr(decl->signature);
        StrView form;
        if (!maxima_lsp_next_signature(&rest, &form)) form = sv_from_cstr(decl->kind);
        str_clear(&detail);
        str_append(&detail, form);
        if (*decl->package) str_appendf(&detail, "  [%s]", decl->package);
        const MxLspCompletionKind kind = strcmp(decl->kind, "function") == 0 ? MX_COMPLETION_FUNCTION
                                                                          : MX_COMPLETION_VARIABLE;
        add_completion(&out, name, kind, str_view(&detail), sv_from_cstr(vocab ? vocab->doc : NULL));
    }
    str_free(&detail);
    strmap_free(&seen);
    mx_lsp_index_free(&index);
    mx_document_free(&doc);
    return out;
}

void mx_lsp_completions_free(MxLspCompletions *result) {
    array_free(&result->items);
    arena_free(&result->text);
    *result = (MxLspCompletions){0};
}

// A ruled comment such as /* ---- Utilities ---- */ introduces a section.
static StrView banner_title(Str *scratch, StrView comment) {
    if (comment.len < 4) return (StrView){0};
    str_clear(scratch);
    size_t run = 0;
    bool has_rule = false;
    for (size_t i = 2; i < comment.len - 2; ++i) {
        const char c = comment.ptr[i];
        if (c == '-' || c == '=' || c == '*' || c == '_' || c == '#') {
            if (++run >= 3) has_rule = true;
            continue;
        }
        run = 0;
        str_push(scratch, c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
    }
    if (!has_rule) return (StrView){0};

    const StrView title = str_view(scratch);
    size_t first = 0, end = title.len;
    while (first < end && title.ptr[first] == ' ') ++first;
    while (end > first && title.ptr[end - 1] == ' ') --end;
    return end - first < 80 ? sv_sub(title, first, end - first) : (StrView){0};
}

static int compare_symbols(const void *left, const void *right, void *ctx) {
    (void)ctx;
    const MxLspSymbol *a = left;
    const MxLspSymbol *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}

static void finish_section(MxLspSymbol *section, int end_line) {
    if (section->range.end_line < end_line) section->range.end_line = end_line;
    section->range.end_col = 0;
}

MxLspSymbols mx_lsp_symbols(const StrView *lines, size_t count) {
    MxLspSymbols out = {0};
    arena_init(&out.text);
    MxDocument doc = {0};
    MxLspIndex index;
    mx_parse_document(lines, count, &doc);
    mx_lsp_index_init(&index);
    mx_lsp_walk(&doc, &index);
    Str scratch = STR_INIT;
    for (size_t i = 0; i < doc.tokens.comments.len; ++i) {
        const MxLexComment *comment = &doc.tokens.comments.items[i];
        const StrView title = banner_title(&scratch, comment->text);
        if (title.len == 0) continue;
        const MxLspSymbol symbol = {
            own_text(&out.text, title), SV_LIT("section"), comment->range, comment->range, MX_SYMBOL_NAMESPACE, -1,
        };
        array_push(&out.items, symbol);
    }
    for (size_t i = 0; i < index.bindings.len; ++i) {
        const MxLspBinding *binding = &index.bindings.items[i];
        if (binding->scope != 0) continue;
        MxLspSymbolKind kind = MX_SYMBOL_VARIABLE;
        switch (binding->kind) {
            case MX_BIND_FUNCTION:
            case MX_BIND_MACRO: kind = MX_SYMBOL_FUNCTION; break;
            case MX_BIND_ARRAY_FUN: kind = MX_SYMBOL_ARRAY; break;
            case MX_BIND_OPERATOR: kind = MX_SYMBOL_OPERATOR; break;
            default: break;
        }

        str_clear(&scratch);
        describe_binding(&scratch, binding);
        const MxLspSymbol symbol = {
            own_text(&out.text, binding->name), own_text(&out.text, str_view(&scratch)),
            binding->def_range, binding->range, kind, -1,
        };
        array_push(&out.items, symbol);
    }
    for (size_t i = 0; i < doc.operators.len; ++i) {
        const MxOperatorDecl *op = &doc.operators.items[i];
        if (op->package.len != 0) continue;
        const MxLspSymbol symbol = {
            own_text(&out.text, op->text), SV_LIT("operator"), op->range, op->range, MX_SYMBOL_OPERATOR, -1,
        };
        array_push(&out.items, symbol);
    }
    str_free(&scratch);
    mx_lsp_index_free(&index);
    mx_document_free(&doc);

    sort_stable(out.items.items, out.items.len, sizeof(*out.items.items), compare_symbols, NULL);
    int section = -1;
    for (size_t i = 0; i < out.items.len; ++i) {
        MxLspSymbol *symbol = &out.items.items[i];
        if (symbol->kind == MX_SYMBOL_NAMESPACE) {
            if (section >= 0) finish_section(&out.items.items[section], symbol->range.line - 1);
            section = (int)i;
        } else {
            symbol->parent = section;
        }
    }
    if (section >= 0) finish_section(&out.items.items[section], count > INT_MAX ? INT_MAX : (int)count - 1);
    return out;
}

void mx_lsp_symbols_free(MxLspSymbols *result) {
    array_free(&result->items);
    arena_free(&result->text);
    *result = (MxLspSymbols){0};
}
