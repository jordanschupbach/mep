#include "cpp_lsp_navigation.h"

#include "base/fs.h"

static StrView name_at(const CppIndexData *index, StrView source, int line, int col, int *start) {
    int end = 0;
    const StrView name = cpp_lsp_word_at(source, col, start, &end);
    if (!name.len || cpp_index_position_in_literal(index, line, col)) return (StrView){0};
    return name;
}

CppIndexLocation cpp_index_definition_at(const CppIndexData *index, const StrView *lines, size_t count,
                                         int line, int col) {
    if (line < 0 || (size_t)line >= count) return (CppIndexLocation){0};

    // An include target takes precedence over cursor-level lookup.
    for (size_t i = 0; i < index->frontend.includes.len; ++i) {
        const CppFrontendInclude *include = &index->frontend.includes.items[i];
        if (include->line == line && include->resolved.len) {
            return (CppIndexLocation){.found = true, .path = str_view(&include->resolved)};
        }
    }

    int start = 0;
    const StrView name = name_at(index, lines[line], line, col, &start);
    if (!name.len) return (CppIndexLocation){0};
    const CppOccurrence *occurrence = cpp_index_occurrence_at(&index->occurrences, line, start);
    if (occurrence && occurrence->symbol >= 0) {
        const int id = cpp_index_definition_target(index, occurrence->symbol);
        if (id < 0) return (CppIndexLocation){0};
        const CppSymbol *symbol = &index->symbols.items[id];
        return (CppIndexLocation){true, symbol->pos.line, symbol->pos.col,
                                  symbol->external ? str_view(&symbol->file) : (StrView){0}};
    }

    const CppPpMacro *macro = cpp_index_source_macro(index, name);
    if (!macro) return (CppIndexLocation){0};
    size_t row = (size_t)macro->line;
    if (row >= count) row = count - 1;
    const int column = cpp_lsp_macro_name_column(lines[row], name);
    return (CppIndexLocation){.found = true, .line = macro->line, .col = column};
}

static CppLexToken read_token(const void *tokens, size_t i) {
    return ((const CppLexToken *)tokens)[i];
}

static CppLspRefOccurrence read_occurrence(const void *raw, size_t i) {
    const CppOccurrence *occurrence = &((const CppOccurrence *)raw)[i];
    return (CppLspRefOccurrence){occurrence->pos, occurrence->symbol, occurrence->length,
                                 occurrence->is_write, occurrence->is_declaration};
}

CppLspRefResult cpp_index_references_at(const CppIndexData *index, StrView source_line, int line, int col,
                                       Str (*file_name)(StrView path)) {
    int start = 0;
    const StrView name = name_at(index, source_line, line, col, &start);
    CppLspRefResult result = {0};
    if (!name.len) return result;
    result.name = str_from(name);

    const CppOccurrence *occurrence = cpp_index_occurrence_at(&index->occurrences, line, start);
    if (!occurrence || occurrence->symbol < 0) {
        const CppPpMacro *macro = cpp_index_source_macro(index, name);
        if (macro) {
            const CppLexResult *lex = &index->frontend.lex;
            const CppLspTokens tokens = {lex->tokens.items, lex->tokens.len, read_token};
            cpp_lsp_macro_references(&result.ranges, tokens, name, macro->line);
        }
        return result;
    }

    cpp_lsp_symbol_references(&result.ranges, occurrence->symbol, index->occurrences.len,
                               index->occurrences.items, read_occurrence);
    const CppSymbol *symbol = &index->symbols.items[occurrence->symbol];
    const bool unresolved_member = !symbol->external &&
        (symbol->kind == CPP_SYMBOL_Method || symbol->kind == CPP_SYMBOL_Field) &&
        index->scopes.items[symbol->scope].lists.unresolved_bases.len != 0;
    Str filename = {0};
    if (symbol->external) {
        const StrView path = str_view(&symbol->file);
        filename = file_name ? file_name(path) : str_from(path_basename(path));
    }
    result.blocked_reason = cpp_lsp_rename_block_reason(name, symbol->external, str_view(&filename), unresolved_member);
    str_free(&filename);
    return result;
}
