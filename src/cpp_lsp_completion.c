#include "cpp_lsp_completion.h"

#include "cpp_lsp_vocab.h"

static CppLspKind completion_kind(CppSymbolKind kind) {
    switch (kind) {
        case CPP_SYMBOL_Namespace: return CPP_LSP_KIND_Module;
        case CPP_SYMBOL_Class:
        case CPP_SYMBOL_Typedef: return CPP_LSP_KIND_Class;
        case CPP_SYMBOL_Struct:
        case CPP_SYMBOL_Union: return CPP_LSP_KIND_Struct;
        case CPP_SYMBOL_Enum: return CPP_LSP_KIND_Enum;
        case CPP_SYMBOL_Enumerator: return CPP_LSP_KIND_EnumMember;
        case CPP_SYMBOL_Function: return CPP_LSP_KIND_Function;
        case CPP_SYMBOL_Method:
        case CPP_SYMBOL_Destructor: return CPP_LSP_KIND_Method;
        case CPP_SYMBOL_Constructor: return CPP_LSP_KIND_Constructor;
        case CPP_SYMBOL_Variable:
        case CPP_SYMBOL_Parameter: return CPP_LSP_KIND_Variable;
        case CPP_SYMBOL_Field: return CPP_LSP_KIND_Field;
        case CPP_SYMBOL_Macro: return CPP_LSP_KIND_Constant;
        case CPP_SYMBOL_Concept:
        case CPP_SYMBOL_TemplateParam: return CPP_LSP_KIND_TypeParameter;
        case CPP_SYMBOL_Label: return CPP_LSP_KIND_Value;
    }
    return CPP_LSP_KIND_Text;
}

static void add_vocab(CppIndexCompletions *out, CppCompletionRequest request, CppLspVocab vocab, CppLspKind kind) {
    size_t cursor = 0;
    const CppLspVocabEntry *entry;
    while ((entry = cpp_lsp_vocab_next_prefix(vocab, request.prefix, &cursor))) {
        const CppIndexCompletion item = {
            str_from_cstr(entry->name), str_from_cstr(entry->detail), str_from_cstr(entry->doc),
            kind, request.replace_start, request.replace_end,
        };
        array_push(out, item);
    }
}

static void add_scope(CppIndexCompletions *out, const CppIndexData *index, CppCompletionRequest request,
                      int scope, bool unqualified) {
    CppIndexCompletionIds ids = {0};
    cpp_index_completion_ids(index, scope, request.prefix, unqualified, &ids);
    for (size_t i = 0; i < ids.len; ++i) {
        const CppSymbol *symbol = &index->symbols.items[ids.items[i]];
        const StrView name = str_view(&symbol->name);
        const CppIndexCompletion item = {
            str_from(name), cpp_lsp_symbol_detail(name, str_view(&symbol->detail), str_view(&symbol->type_text)),
            symbol->doc.len ? str_from(str_view(&symbol->doc)) :
                              cpp_lsp_doc_above(cpp_index_comments(index), symbol->range_start.line),
            completion_kind(symbol->kind), request.replace_start, request.replace_end,
        };
        array_push(out, item);
    }
    array_free(&ids);
}

static void add_headers(CppIndexCompletions *out, CppCompletionRequest request, StrView root, StrView doc_dir) {
    Str path = str_from(root);
    StrList names = {0};
    cpp_lsp_complete_headers(str_cstr(&path), request.prefix, &names);
    str_free(&path);
    const StrView detail = sv_eq(root, doc_dir) ? SV_LIT("next to this file") : root;
    for (size_t i = 0; i < names.len; ++i) {
        const CppIndexCompletion item = {
            names.items[i], str_from(detail), {0}, CPP_LSP_KIND_File, request.replace_start, request.replace_end,
        };
        array_push(out, item);
    }
    free(names.items);  // The completion records own the names now.
}

static void add_include_paths(CppIndexCompletions *out, CppCompletionRequest request, const CppIndexOptions *options) {
    if (request.angled_include) {
        add_vocab(out, request, cpp_lsp_header_vocab(), CPP_LSP_KIND_File);
        return;
    }
    if (!options || !options->check_files || !options->frontend.doc_dir.len) return;
    const CppFrontendOptions *frontend = &options->frontend;
    add_headers(out, request, frontend->doc_dir, frontend->doc_dir);
    for (size_t i = 0; i < frontend->include_count; ++i) {
        add_headers(out, request, frontend->include_dirs[i], frontend->doc_dir);
    }
}

static void add_members(CppIndexCompletions *out, const CppIndexData *index, CppCompletionRequest request, int line) {
    const CppPos pos = {line, request.replace_start};
    const int scope = cpp_index_scope_at(index, &pos);
    const int object = cpp_index_lookup_name(index, scope, request.qualifier, false);
    if (object < 0) return;
    const StrView type_base = str_view(&index->symbols.items[object].type_base);
    const CppLspMemberTable *members = cpp_lsp_type_members(type_base);
    if (members) {
        add_vocab(out, request, members->members, CPP_LSP_KIND_Method);
        return;
    }
    const int type = cpp_index_resolve_type(index, scope, type_base);
    if (type < 0) return;
    const int inner = index->symbols.items[type].child_scope;
    if (inner >= 0) add_scope(out, index, request, inner, false);
}

CppIndexCompletions cpp_index_complete_at(const CppIndexData *index, StrView source, int line, int col,
                                          const CppIndexOptions *options) {
    CppIndexCompletions out = {0};
    if (line < 0 || (size_t)line >= index->frontend.line_count) return out;
    const CppCompletionRequest request = cpp_lsp_completion_request(source, col);
    if (request.context != CPP_COMPLETE_INCLUDE_PATH && cpp_index_position_in_literal(index, line, col)) return out;
    switch (request.context) {
        case CPP_COMPLETE_DIRECTIVE:
            add_vocab(&out, request, cpp_lsp_directive_vocab(), CPP_LSP_KIND_Keyword);
            break;
        case CPP_COMPLETE_INCLUDE_PATH:
            add_include_paths(&out, request, options);
            break;
        case CPP_COMPLETE_MEMBER:
            add_members(&out, index, request, line);
            break;
        case CPP_COMPLETE_QUALIFIED: {
            if (sv_eq_cstr(request.qualifier, "std")) {
                add_vocab(&out, request, cpp_lsp_std_vocab(), CPP_LSP_KIND_Function);
                break;
            }
            const CppPos pos = {line, request.replace_start};
            const int scope = cpp_index_scope_at(index, &pos);
            const int inner = cpp_index_completion_owner(index, scope, request.qualifier);
            if (inner >= 0) add_scope(&out, index, request, inner, false);
            break;
        }
        case CPP_COMPLETE_EXPRESSION:
        default: {
            const CppPos pos = {line, request.replace_start};
            add_scope(&out, index, request, cpp_index_scope_at(index, &pos), true);
            add_vocab(&out, request, cpp_lsp_keyword_vocab(), CPP_LSP_KIND_Keyword);
            add_vocab(&out, request, cpp_lsp_std_vocab(), CPP_LSP_KIND_Function);
            break;
        }
    }
    return out;
}

void cpp_index_free_completions(CppIndexCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) {
        CppIndexCompletion *item = &items->items[i];
        str_free(&item->label);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(items);
}
