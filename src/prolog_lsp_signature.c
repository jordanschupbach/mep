#include "prolog_lsp_signature.h"

static StrView signature_label(const PrologPredicate *p, const PrologDocBlock *block) {
    if (block) {
        const StrView predicate = str_view(&p->name);
        for (size_t i = 0; i < block->modes.len; ++i) {
            const StrView mode = str_view(&block->modes.items[i]);
            Str name = {0};
            int arity;
            bool dcg;
            const bool match = prolog_lsp_parse_mode(mode, &name, &arity, &dcg) && arity == p->arity &&
                               sv_eq(str_view(&name), predicate);
            str_free(&name);
            if (match) return mode;
        }
    }
    return str_view(&p->head);
}

static PrologSignature predicate_signature(const PrologResolvedRef *ref) {
    const PrologDeclarations *file = &ref->file->native;
    const PrologPredicate *p = &file->predicates.items[ref->index];
    const PrologDocBlock *block = p->doc_block >= 0 ? &file->blocks.items[p->doc_block] : NULL;
    const StrView label = signature_label(p, block);
    const StrView raw = block ? str_view(&block->body) : SV_LIT("");
    return (PrologSignature){str_from(label), prolog_lsp_doc_summary(raw), prolog_lsp_parameters(label, raw)};
}

static PrologSignature builtin_signature(const PrologBuiltin *builtin) {
    const StrView name = sv_from_cstr(builtin->name);
    Str label = *builtin->head ? str_from_cstr(builtin->head) : prolog_lsp_indicator(name, builtin->arity, false);
    if (sv_find_char(str_view(&label), '(', 0) == SV_NPOS || !sv_starts_with(str_view(&label), name)) {
        str_free(&label);
        label = prolog_lsp_quote_atom(name);
        str_push(&label, '(');
        for (int i = 0; i < builtin->arity; ++i) str_appendf(&label, i ? ", Arg%d" : "Arg%d", i + 1);
        str_push(&label, ')');
    }
    return (PrologSignature){label, str_from_cstr(builtin->summary), prolog_lsp_parameters(str_view(&label), SV_LIT(""))};
}

static bool select_signature(const PrologResolved *resolved, PrologSignature *out) {
    for (size_t i = 0; i < resolved->refs.len; ++i) {
        const PrologResolvedRef *ref = &resolved->refs.items[i];
        if (ref->file->native.predicates.items[ref->index].dcg) continue;
        *out = predicate_signature(ref);
        return true;
    }
    for (size_t i = 0; i < resolved->builtins.len; ++i) {
        const PrologBuiltin *builtin = resolved->builtins.items[i];
        if (builtin->dcg) continue;
        *out = builtin_signature(builtin);
        return true;
    }
    return false;
}

PrologSignatures prolog_lsp_signature_at(const PrologLspDocument *doc, int line, int col,
                                         PrologModuleLoader load_module) {
    PrologSignatures help = {0};
    PrologCall call = prolog_lsp_call_at(&doc->source, line, col);
    if (!call.name.len) {
        str_free(&call.name);
        return help;
    }

    int active = -1;
    for (int arity = 0; arity <= 16; ++arity) {
        PrologResolved resolved = prolog_lsp_resolve(doc, str_view(&call.name), arity, call.qualifier, load_module);
        PrologSignature candidate;
        if (select_signature(&resolved, &candidate)) {
            if (active < 0 && arity > call.argument) active = (int)help.signatures.len;
            array_push(&help.signatures, candidate);
        }
        prolog_lsp_resolved_free(&resolved);
    }
    if (help.signatures.len) {
        help.active_parameter = call.argument;
        help.active_signature = active < 0 ? (int)help.signatures.len - 1 : active;
    }
    str_free(&call.name);
    return help;
}

void prolog_lsp_signatures_free(PrologSignatures *help) {
    for (size_t i = 0; i < help->signatures.len; ++i) {
        PrologSignature *signature = &help->signatures.items[i];
        str_free(&signature->label);
        str_free(&signature->documentation);
        prolog_lsp_parameters_free(&signature->params);
    }
    array_free(&help->signatures);
}
