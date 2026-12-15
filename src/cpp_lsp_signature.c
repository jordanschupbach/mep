#include "cpp_lsp_signature.h"

#include "cpp_lsp_hover.h"
#include "cpp_lsp_vocab.h"

typedef struct SignatureCall {
    const CppIndexData *index;
    const CppLexToken *callee;
    int typed, total;
} SignatureCall;

static CppLexToken read_token(const void *context, size_t i) {
    return ((const CppLexToken *)context)[i];
}

void cpp_index_free_signature(CppIndexSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
    strlist_free(&signature->param_docs);
    *signature = (CppIndexSignature){0};
}

static void fill_signature(const CppIndexData *index, int id, CppIndexSignature *signature) {
    const CppSymbol *symbol = &index->symbols.items[id];
    const StrView name = str_view(&symbol->name);
    signature->found = true;
    signature->label = cpp_lsp_symbol_detail(name, str_view(&symbol->detail), str_view(&symbol->type_text));
    if (!signature->label.len) str_set(&signature->label, name);
    cpp_lsp_split_parameters(str_view(&signature->label), &signature->params);

    Str comment = {0};
    if (!symbol->doc.len && !symbol->external) {
        comment = cpp_lsp_doc_above(cpp_index_comments(index), symbol->range_start.line);
    }
    const StrView doc = str_view(symbol->doc.len ? &symbol->doc : &comment);
    ARRAY(StrView) params = {0};
    array_reserve(&params, signature->params.len);
    for (size_t i = 0; i < signature->params.len; ++i) {
        array_push(&params, str_view(&signature->params.items[i]));
    }
    cpp_lsp_signature_docs(doc, params.items, params.len, &signature->documentation, &signature->param_docs);
    array_free(&params);
    str_free(&comment);
}

static int pick_signature_overload(const SignatureCall *call, int id) {
    CppLspOverloadIds overloads = {0};
    cpp_index_collect_overloads(call->index, id, &overloads);
    const int chosen = cpp_lsp_pick_signature_overload(overloads.items, overloads.len, id, call->typed, call->total,
                                                       call->index, cpp_index_read_symbol_arity);
    array_free(&overloads);
    return chosen;
}

static bool answer_symbol(const SignatureCall *call, int id, CppIndexSignature *signature) {
    if (id < 0) return false;
    const CppIndexData *index = call->index;
    const CppSymbol *symbol = &index->symbols.items[id];
    if (symbol->kind == CPP_SYMBOL_Macro) {
        fill_signature(index, id, signature);
        return true;
    }
    if (cpp_index_callable(symbol->kind)) {
        fill_signature(index, pick_signature_overload(call, id), signature);
        return true;
    }
    int type = -1;
    if (symbol->kind == CPP_SYMBOL_Class || symbol->kind == CPP_SYMBOL_Struct || symbol->kind == CPP_SYMBOL_Typedef) {
        type = id;
    } else if (symbol->kind == CPP_SYMBOL_Variable || symbol->kind == CPP_SYMBOL_Field) {
        // In a declaration such as Widget w(, the parentheses call the type's constructor.
        const CppPos pos = call->callee->start;
        const CppOccurrence *occurrence = cpp_index_occurrence_at(&index->occurrences, pos.line, pos.col);
        if (!occurrence || !occurrence->is_declaration) return false;
        const StrView spelling = str_view(symbol->type_base.len ? &symbol->type_base : &symbol->type_text);
        if (!spelling.len || sv_eq_cstr(spelling, "auto")) return false;
        type = cpp_index_lookup_type(index, symbol->scope, spelling);
    }
    const int constructor = cpp_index_constructor(index, type);
    if (constructor < 0) return false;
    fill_signature(index, pick_signature_overload(call, constructor), signature);
    return true;
}

static bool answer_member_guess(const SignatureCall *call, CppIndexSignature *signature) {
    CppIndexCompletionIds candidates = {0};
    Str note = cpp_index_guess_members(call->index, call->callee->text, CPP_SYMBOL_Method, CPP_SYMBOL_Field,
                                       false, &candidates);
    const bool found = candidates.len != 0;
    if (found) {
        const int args = call->typed > call->total ? call->typed : call->total;
        int chosen = cpp_lsp_pick_overload(candidates.items, candidates.len, -1, args,
                                          call->index, cpp_index_read_symbol_arity);
        if (chosen < 0) {
            chosen = cpp_lsp_pick_overload(candidates.items, candidates.len, candidates.items[0], call->typed,
                                           call->index, cpp_index_read_symbol_arity);
        }
        fill_signature(call->index, chosen, signature);
        if (signature->documentation.len) {
            str_push(&note, '\n');
            str_append(&note, str_view(&signature->documentation));
        }
        str_free(&signature->documentation);
        signature->documentation = note;
    } else {
        str_free(&note);
    }
    array_free(&candidates);
    return found;
}

CppIndexSignature cpp_index_signature_at(const CppIndexData *index, const StrView *lines, size_t count,
                                          int line, int col) {
    CppIndexSignature signature = {0};
    if (line < 0 || (size_t)line >= count || cpp_index_position_in_literal(index, line, col)) return signature;
    const CppLexResult *lex = &index->frontend.lex;
    const CppLspTokens tokens = {lex->tokens.items, lex->tokens.len, read_token};
    const CppLspCallSite site = cpp_lsp_call_site(tokens, line, col);
    if (site.callee < 0) return signature;
    const CppLexToken *callee = &lex->tokens.items[site.callee];
    const SignatureCall call = {index, callee, site.active_param + 1,
                                cpp_lsp_call_arg_count(lines, count, callee->end.line, callee->end.col)};
    signature.active_param = site.active_param;
    const int scope = cpp_index_scope_at(index, &callee->start);
    const CppLexToken *before = site.callee > 0 ? &lex->tokens.items[site.callee - 1] : NULL;

    // A partially typed declaration may only be recognizable in the tokens.
    if (before && before->kind == CPP_LEX_IDENT) {
        Str spelling = cpp_lsp_spell_qualified(tokens, site.callee - 1);
        const int type = cpp_index_lookup_type(index, scope, str_view(&spelling));
        str_free(&spelling);
        const int constructor = cpp_index_constructor(index, type);
        if (constructor >= 0) {
            fill_signature(index, pick_signature_overload(&call, constructor), &signature);
            return signature;
        }
    }

    const CppOccurrence *occurrence = cpp_index_occurrence_at(&index->occurrences, callee->start.line, callee->start.col);
    if (occurrence && occurrence->symbol >= 0) {
        if (answer_symbol(&call, occurrence->symbol, &signature) || occurrence->is_declaration) return signature;
    }

    Str spelling = cpp_lsp_spell_qualified(tokens, site.callee);
    const int type = cpp_index_lookup_type(index, scope, str_view(&spelling));
    const bool unqualified = sv_eq(str_view(&spelling), callee->text);
    str_free(&spelling);
    if (type >= 0 && sv_eq(str_view(&index->symbols.items[type].name), callee->text) &&
        answer_symbol(&call, type, &signature)) return signature;
    if (unqualified && answer_symbol(&call, cpp_index_lookup_name(index, scope, callee->text, false), &signature)) {
        return signature;
    }

    if (before && before->kind == CPP_LEX_OP &&
        (sv_eq_cstr(before->text, ".") || sv_eq_cstr(before->text, "->")) &&
        answer_member_guess(&call, &signature)) return signature;

    const CppLspVocabEntry *entry = cpp_lsp_vocab_find(cpp_lsp_std_vocab(), callee->text);
    if (entry) {
        signature.found = true;
        signature.label = str_from_cstr(entry->detail);
        signature.documentation = str_from_cstr(entry->doc);
        cpp_lsp_split_parameters(str_view(&signature.label), &signature.params);
    }
    return signature;
}
