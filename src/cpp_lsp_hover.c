#include "cpp_lsp_hover.h"

#include "base/fs.h"
#include "cpp_lsp_vocab.h"

bool cpp_index_callable(CppSymbolKind kind) {
    return kind == CPP_SYMBOL_Function || kind == CPP_SYMBOL_Method || kind == CPP_SYMBOL_Constructor;
}

static Str symbol_detail(const CppSymbol *symbol) {
    return cpp_lsp_symbol_detail(str_view(&symbol->name), str_view(&symbol->detail), str_view(&symbol->type_text));
}

CppLspArity cpp_index_read_symbol_arity(const void *context, int id) {
    const CppIndexData *index = context;
    Str detail = symbol_detail(&index->symbols.items[id]);
    const CppLspArity arity = cpp_lsp_arity(str_view(&detail));
    str_free(&detail);
    return arity;
}

static CppLspOverloadSymbol read_overload_symbol(const void *context, size_t id) {
    const CppIndexData *index = context;
    const CppSymbol *symbol = &index->symbols.items[id];
    return (CppLspOverloadSymbol){str_view(&symbol->name), str_view(&symbol->detail), str_view(&symbol->type_text),
                                  symbol->scope, cpp_index_callable(symbol->kind)};
}

void cpp_index_collect_overloads(const CppIndexData *index, int id, CppLspOverloadIds *out) {
    cpp_lsp_collect_overloads(out, id, index->symbols.len, index, read_overload_symbol);
}

typedef Str (*ReadFileName)(StrView path);

static Str describe_symbol(const CppIndexData *index, int id, ReadFileName file_name) {
    const CppSymbol *symbol = &index->symbols.items[id];
    Str detail = symbol_detail(symbol);
    Str filename = {0}, comment = {0};
    if (symbol->external) {
        const StrView path = str_view(&symbol->file);
        filename = file_name ? file_name(path) : str_from(path_basename(path));
    } else if (!symbol->doc.len) {
        comment = cpp_lsp_doc_above(cpp_index_comments(index), symbol->range_start.line);
    }
    const StrView doc = str_view(symbol->doc.len ? &symbol->doc : &comment);
    Str text = cpp_lsp_describe_symbol(str_view(&symbol->name), str_view(&detail), str_view(&symbol->qualified),
                                       doc, symbol->external, str_view(&filename), symbol->pos.line);
    str_free(&comment);
    str_free(&filename);
    str_free(&detail);
    return text;
}

static Str describe_overloads(const CppIndexData *index, int id, int args, ReadFileName file_name) {
    CppLspOverloadIds overloads = {0};
    cpp_index_collect_overloads(index, id, &overloads);
    const int chosen = cpp_lsp_pick_overload(overloads.items, overloads.len, id, args, index,
                                             cpp_index_read_symbol_arity);
    Str text = describe_symbol(index, chosen, file_name);
    if (overloads.len > 1) {
        cpp_lsp_describe_overload_note(&text, overloads.len - 1);
        for (size_t i = 0; i < overloads.len; ++i) {
            const int other = overloads.items[i];
            if (other == chosen) continue;
            Str detail = symbol_detail(&index->symbols.items[other]);
            str_append_cstr(&text, "\n  ");
            str_append(&text, str_view(&detail));
            str_free(&detail);
        }
    }
    array_free(&overloads);
    return text;
}

static const CppPpDirective *include_at(const CppIndexData *index, int line) {
    const CppPpDriver *pp = &index->frontend.preprocessed;
    for (size_t i = 0; i < pp->directives.len; ++i) {
        const CppPpDirective *directive = &pp->directives.items[i];
        if (directive->kind == CPP_PP_INCLUDE && directive->start.line == line) return directive;
    }
    return NULL;
}

static Str describe_include(const CppIndexData *index, const CppPpDirective *directive) {
    const StrView header = str_view(&directive->header);
    Str text = str_from_cstr(directive->angled ? "#include <" : "#include \"");
    str_append(&text, header);
    str_push(&text, directive->angled ? '>' : '"');
    for (size_t i = 0; i < index->frontend.includes.len; ++i) {
        const CppFrontendInclude *include = &index->frontend.includes.items[i];
        if (include->line == directive->start.line && include->resolved.len) {
            str_push(&text, '\n');
            str_append(&text, str_view(&include->resolved));
        }
    }
    const CppLspVocab headers = cpp_lsp_header_vocab();
    for (size_t i = 0; i < headers.count; ++i) {
        if (!sv_eq_cstr(header, headers.items[i].name)) continue;
        str_append_cstr(&text, "\n\n");
        str_append_cstr(&text, headers.items[i].doc);
    }
    return text;
}

static CppLexToken read_macro_token(const void *tokens, size_t i) {
    return ((const CppPpExpandToken *)tokens)[i].lex;
}

static bool describe_word(const CppIndexData *index, StrView name, Str *out) {
    const CppPpMacro *macro = cpp_index_source_macro(index, name);
    if (macro) {
        const CppPpMacroView *view = &macro->view;
        const CppLspTokens tokens = {view->body, view->body_count, read_macro_token};
        Str doc = cpp_lsp_doc_above(cpp_index_comments(index), macro->line);
        *out = cpp_lsp_describe_macro(name, view->function_like, view->params, view->param_count,
                                      tokens, macro->line, str_view(&doc));
        str_free(&doc);
        return true;
    }
    const CppLspVocabEntry *entry = cpp_lsp_vocab_find(cpp_lsp_keyword_vocab(), name);
    if (entry) {
        *out = str_from_cstr(entry->detail);
    } else {
        entry = cpp_lsp_vocab_find(cpp_lsp_std_vocab(), name);
        if (!entry) return false;
        *out = str_from_cstr("std::");
        str_append_cstr(out, entry->name);
        str_push(out, '\n');
        str_append_cstr(out, entry->detail);
    }
    str_append_cstr(out, "\n\n");
    str_append_cstr(out, entry->doc);
    return true;
}

static bool describe_member_guess(const CppIndexData *index, StrView word, int args, ReadFileName file_name, Str *out) {
    CppIndexCompletionIds candidates = {0};
    Str note = cpp_index_guess_members(index, word, CPP_SYMBOL_Method, CPP_SYMBOL_Field, true, &candidates);
    const bool found = candidates.len != 0;
    if (found) {
        const int chosen = cpp_lsp_pick_overload(candidates.items, candidates.len, candidates.items[0], args,
                                                 index, cpp_index_read_symbol_arity);
        Str description = describe_overloads(index, chosen, args, file_name);
        str_push(&note, '\n');
        str_append(&note, str_view(&description));
        str_free(&description);
        *out = note;
    } else {
        str_free(&note);
    }
    array_free(&candidates);
    return found;
}

CppIndexHover cpp_index_hover_at(const CppIndexData *index, const StrView *lines, size_t count,
                                 int line, int col, ReadFileName file_name) {
    CppIndexHover info = {0};
    if (line < 0 || (size_t)line >= count) return info;
    const StrView source = lines[line];
    const CppPpDirective *directive = include_at(index, line);
    if (directive) {
        return (CppIndexHover){true, describe_include(index, directive), line, directive->start.col, (int)source.len};
    }

    int start = 0, end = 0;
    const StrView word = cpp_lsp_word_at(source, col, &start, &end);
    if (!word.len || cpp_index_position_in_literal(index, line, col)) return info;
    info.line = line;
    info.col_start = start;
    info.col_end = end;

    const int args = cpp_lsp_call_arg_count(lines, count, line, end);
    const CppOccurrence *occurrence = cpp_index_occurrence_at(&index->occurrences, line, start);
    if (occurrence && occurrence->symbol >= 0) {
        info.found = true;
        info.text = describe_overloads(index, occurrence->symbol, args, file_name);
        return info;
    }
    const CppLspHoverContext hover = cpp_lsp_hover_context(source, (size_t)start, (size_t)end);
    if (hover.member && describe_member_guess(index, word, args, file_name, &info.text)) {
        info.found = true;
        return info;
    }
    const CppPos pos = {line, start};
    const int scope = cpp_index_scope_at(index, &pos);
    const int type = cpp_index_lookup_type(index, scope, hover.qualified);
    if (type >= 0 && sv_eq(str_view(&index->symbols.items[type].name), word)) {
        info.found = true;
        info.text = describe_symbol(index, type, file_name);
        return info;
    }
    if (hover.namespace_qualifier) {
        const int ns = cpp_index_lookup_name(index, scope, word, false);
        if (ns >= 0 && index->symbols.items[ns].kind == CPP_SYMBOL_Namespace) {
            info.found = true;
            info.text = describe_symbol(index, ns, file_name);
            return info;
        }
    }
    info.found = describe_word(index, word, &info.text);
    return info;
}
