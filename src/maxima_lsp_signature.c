#include "maxima_lsp_signature.h"

#include "maxima_lsp_position.h"
#include "maxima_lsp_walker.h"

static size_t count_params(StrView form) {
    StrView rest = maxima_lsp_signature_body(form);
    StrView param;
    size_t count = 0;
    while (maxima_lsp_next_parameter(&rest, &param)) ++count;
    return count;
}

static void set_form(MxLspSignature *out, StrView form, int arg) {
    out->found = true;
    str_append(&out->label, form);
    StrView rest = maxima_lsp_signature_body(str_view(&out->label));
    StrView param;
    while (maxima_lsp_next_parameter(&rest, &param)) array_push(&out->params, param);
    if ((size_t)arg < out->params.len) out->active_param = arg;
}

static void manual_signature(MxLspSignature *out, MxLspCall call) {
    const MaximaBuiltinDecl *decl = maxima_lsp_find_builtin(call.name.ptr, call.name.len);
    if (!decl || *decl->signature == '\0') return;

    StrView rest = sv_from_cstr(decl->signature);
    StrView form;
    size_t best = 0;
    bool selected = false;
    // Pick the first overload that fits the active argument, or the final form.
    while (maxima_lsp_next_signature(&rest, &form)) {
        if (!selected) {
            best = out->alternatives.len;
            selected = count_params(form) > (size_t)call.arg;
        }
        array_push(&out->alternatives, form);
    }
    if (out->alternatives.len == 0) return;
    set_form(out, out->alternatives.items[best], call.arg);
    array_remove(&out->alternatives, best);

    const MaximaLspVocabEntry *entry = maxima_lsp_find_vocab(call.name.ptr, call.name.len);
    if (entry) str_append_cstr(&out->documentation, entry->doc);
    if (*decl->package != '\0') {
        if (out->documentation.len != 0) str_append_cstr(&out->documentation, "\n\n");
        str_appendf(&out->documentation, "From the `%s` package.", decl->package);
    }
}

MxLspSignature mx_lsp_signature_help(const StrView *lines, size_t count, int line, int col) {
    MxLspSignature out = {.active_param = -1};
    MxLexResult lex = {0};
    mx_lex(lines, count, NULL, 0, false, false, &lex);
    const MxLspCall call = mx_lsp_call_at(lex.tokens.items, lex.tokens.len, line, col);
    if (call.name.len != 0) {
        MxLspIndex index;
        mx_lsp_build_index(&index, lines, count);
        // A local definition takes priority over the manual.
        for (size_t i = 0; i < index.bindings.len; ++i) {
            const MxLspBinding *binding = &index.bindings.items[i];
            if (binding->signature.len == 0 || !sv_eq(binding->name, call.name)) continue;
            set_form(&out, binding->signature, call.arg);
            str_appendf(&out.documentation, "Defined on line %lld of this file.", (long long)binding->range.line + 1);
            break;
        }
        mx_lsp_index_free(&index);
        if (!out.found) manual_signature(&out, call);
    }
    mx_lex_free(&lex);
    return out;
}

void mx_lsp_signature_free(MxLspSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    array_free(&signature->params);
    array_free(&signature->alternatives);
    *signature = (MxLspSignature){.active_param = -1};
}
