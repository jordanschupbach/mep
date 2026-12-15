#include "python_lsp_signature.h"

#include "python_lsp_call.h"
#include "python_lsp_text.h"

static const PythonBinding *resolve(const PythonLspAnalysis *analysis, int scope, StrView name) {
    int index = python_scope_resolve(&analysis->scopes, scope, name, true);
    return index >= 0 ? &analysis->bindings.bound.items[index] : NULL;
}

const PythonLspVocabEntry *python_lsp_import_vocab(const PythonBinding *binding) {
    if (!binding || !binding->import_module.len || !binding->import_symbol.len) return NULL;
    PythonLspVocab members = python_lsp_module_members(str_view(&binding->import_module));
    for (size_t i = 0; i < members.len; ++i) {
        if (sv_eq_cstr(str_view(&binding->import_symbol), members.items[i].name)) return &members.items[i];
    }
    return NULL;
}

static void signature_label(PythonSignature *out, StrView owner, StrView name, StrView detail) {
    str_set(&out->label, owner);
    if (owner.len) str_push(&out->label, '.');
    str_append(&out->label, name);
    str_append(&out->label, detail);
}

static void member_signature(PythonSignature *out, StrView owner, StrView name,
                             const PythonClassMember *member) {
    signature_label(out, owner, name, str_view(&member->detail));
    str_free(&out->documentation);
    out->documentation = python_lsp_doc_summary(str_view(&member->doc), 400);
}

static void vocab_signature(PythonSignature *out, StrView owner, StrView name,
                            PythonLspVocab vocab, bool exception) {
    for (size_t i = 0; i < vocab.len; ++i) {
        const PythonLspVocabEntry *entry = &vocab.items[i];
        if (!sv_eq_cstr(name, entry->name) || (!exception && entry->detail[0] != '(')) continue;
        signature_label(out, owner, name, exception ? SV_LIT("(*args)") : sv_from_cstr(entry->detail));
        str_set(&out->documentation, sv_from_cstr(entry->doc));
    }
}

static bool bare_signature(PythonSignature *out, const PythonLspAnalysis *analysis, int scope, StrView name) {
    const PythonBinding *binding = resolve(analysis, scope, name);
    if (binding && binding->kind == PY_BIND_FUNCTION) {
        signature_label(out, (StrView){0}, str_view(&binding->name), str_view(&binding->detail));
        out->documentation = python_lsp_doc_summary(str_view(&binding->doc), 400);
    } else if (binding && binding->kind == PY_BIND_CLASS) {
        StrView class_name = str_view(&binding->name);
        const PythonClass *cls = python_class_named(&analysis->classes, class_name);
        PythonInheritedMembers members = python_class_members(&analysis->classes, cls);
        for (size_t i = 0; i < members.len; ++i) {
            const PythonClassMember *member = members.items[i];
            if (sv_eq_cstr(str_view(&member->name), "__init__")) {
                member_signature(out, (StrView){0}, class_name, member);
            }
        }
        python_inherited_members_free(&members);
        if (out->label.len) return true;
        signature_label(out, (StrView){0}, class_name, SV_LIT("()"));
        out->documentation = python_lsp_doc_summary(str_view(&binding->doc), 400);
    }
    if (!out->label.len) {
        const PythonLspVocabEntry *entry = python_lsp_import_vocab(binding);
        if (entry && entry->detail[0] == '(') {
            signature_label(out, (StrView){0}, name, sv_from_cstr(entry->detail));
            str_set(&out->documentation, sv_from_cstr(entry->doc));
        }
    }
    if (!out->label.len) vocab_signature(out, (StrView){0}, name, python_lsp_builtin_vocab(), false);
    if (!out->label.len) vocab_signature(out, (StrView){0}, name, python_lsp_exception_vocab(), true);
    return false;
}

static void module_signature(PythonSignature *out, StrView module_name, StrView components, StrView method) {
    Str module = str_from(module_name);
    StrView part;
    while (sv_split_next(&components, '.', &part)) {
        Str candidate = str_from(str_view(&module));
        str_push(&candidate, '.');
        str_append(&candidate, part);
        if (!python_lsp_module_members(str_view(&candidate)).len) {
            str_free(&candidate);
            break;
        }
        str_free(&module);
        module = candidate;
    }
    StrView qualified = str_view(&module);
    vocab_signature(out, qualified, method, python_lsp_module_members(qualified), false);
    str_free(&module);
}

static bool dotted_signature(PythonSignature *out, const PythonLspAnalysis *analysis, int scope,
                             StrView callee, size_t first, size_t last) {
    StrView head = sv_sub(callee, 0, first);
    StrView tail = sv_tail(callee, last + 1);
    StrView components = last > first ? sv_sub(callee, first + 1, last - first - 1) : (StrView){0};
    const PythonBinding *binding = resolve(analysis, scope, head);
    StrView type = {0};
    if (binding) {
        type = str_view(&binding->type_name);
        if (!type.len && binding->kind == PY_BIND_CLASS) type = str_view(&binding->name);
    }
    if (sv_starts_with(type, SV_LIT("module:"))) {
        module_signature(out, sv_tail(type, 7), components, tail);
    } else if (!type.len && python_lsp_module_members(head).len) {
        module_signature(out, head, components, tail);
    } else if (type.len) {
        const PythonClass *cls = python_class_named(&analysis->classes, type);
        if (!cls) {
            vocab_signature(out, type, tail, python_lsp_type_members(type), false);
            return false;
        }
        PythonInheritedMembers members = python_class_members(&analysis->classes, cls);
        for (size_t i = 0; i < members.len; ++i) {
            const PythonClassMember *member = members.items[i];
            if (member->kind == 6 && sv_eq(str_view(&member->name), tail)) {
                member_signature(out, type, tail, member);
            }
        }
        python_inherited_members_free(&members);
        return out->label.len != 0;
    }
    return false;
}

PythonSignature python_lsp_signature(const PythonLspAnalysis *analysis, const PythonTokens *tokens,
                                     PythonPosition pos) {
    PythonSignature result = {0};
    // A string argument is still part of a call. The token scan treats it as one token.
    PythonCallSite site = python_lsp_call_site(tokens->items, tokens->len, pos);
    StrView callee = str_view(&site.callee);
    if (callee.len) {
        int scope = python_scope_at(&analysis->scopes, (PyPos){pos.line, pos.col});
        size_t first = sv_find_char(callee, '.', 0);
        size_t last = sv_rfind_char(callee, '.');
        bool drop_self = last == SV_NPOS || last == callee.len - 1
                             ? bare_signature(&result, analysis, scope, callee)
                             : dotted_signature(&result, analysis, scope, callee, first, last);
        if (result.label.len) {
            result.params = python_lsp_signature_parameters(str_view(&result.label));
            if (drop_self && result.params.len) {
                StrView first_param = str_view(&result.params.items[0]);
                if (sv_eq_cstr(first_param, "self") || sv_eq_cstr(first_param, "cls")) {
                    str_free(&result.params.items[0]);
                    array_remove(&result.params, 0);
                }
            }
            result.active_param = site.active_param;
            for (size_t i = 0; site.keyword.len && i < result.params.len; ++i) {
                StrView param = str_view(&result.params.items[i]);
                if (!sv_starts_with(param, site.keyword)) continue;
                StrView suffix = sv_tail(param, site.keyword.len);
                if (!suffix.len || suffix.ptr[0] == '=' || suffix.ptr[0] == ':') result.active_param = (int)i;
            }
            if (result.active_param >= (int)result.params.len) {
                result.active_param = result.params.len ? (int)result.params.len - 1 : 0;
            }
        }
    }
    str_free(&site.callee);
    return result;
}

void python_lsp_signature_free(PythonSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
}
