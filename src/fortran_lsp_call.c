#include "fortran_lsp_call.h"

#include "fortran_lsp_text.h"

static StrView argument_keyword(StrView arg) {
    size_t start = 0;
    while (start < arg.len && (arg.ptr[start] == ' ' || arg.ptr[start] == '\t')) start++;
    size_t end = start;
    while (end < arg.len && fortran_lsp_name_char(arg.ptr[end])) end++;
    if (end == start) return SV_LIT("");
    size_t op = end;
    while (op < arg.len && arg.ptr[op] == ' ') op++;
    if (op < arg.len && arg.ptr[op] == '=' && (op + 1 == arg.len || arg.ptr[op + 1] != '=')) {
        return sv_sub(arg, start, end - start);
    }
    return SV_LIT("");
}

bool fortran_call_site(StrView line, int column, FortranCallSite *site) {
    if (column <= 0) return false;
    int limit = (size_t)column < line.len ? column : (int)line.len;
    int depth = 0, commas = 0, last_comma = -1;
    int open = limit - 1;
    for (; open >= 0; open--) {
        char c = line.ptr[open];
        if (c == ')') depth++;
        else if (c == '(') {
            if (depth == 0) break;
            depth--;
        } else if (c == ',' && depth == 0) {
            if (last_comma < 0) last_comma = open;
            commas++;
        }
    }
    if (open <= 0) return false;
    int end = open - 1;
    while (end >= 0 && line.ptr[end] == ' ') end--;
    if (end < 0) return false;
    int start;
    StrView name = fortran_lsp_word_at(line, end, &start, NULL);
    if (!name.len) return false;
    int percent = start - 1;
    while (percent >= 0 && line.ptr[percent] == ' ') percent--;
    if (percent >= 0 && line.ptr[percent] != '%') percent = -1;
    int argument = (last_comma < 0 ? open : last_comma) + 1;
    *site = (FortranCallSite){
        name, argument_keyword(sv_sub(line, (size_t)argument, (size_t)(limit - argument))), percent, commas,
    };
    return true;
}

int fortran_signature_parameter(int commas, size_t count) {
    if (!count) return 0;
    return (size_t)commas < count ? commas : (int)(count - 1);
}

static int keyword_index(const FortranSignatureView *view, size_t signature, StrView keyword) {
    if (!keyword.len) return -1;
    size_t count = view->param_count(view->ctx, signature);
    for (size_t i = 0; i < count; i++) {
        if (sv_eq_ignore_ascii_case(view->param(view->ctx, signature, i), keyword)) return (int)i;
    }
    return -1;
}

FortranSignatureSelection fortran_signature_select(const FortranSignatureView *view, const FortranCallSite *site) {
    FortranSignatureSelection result = {0};
    if (!view->count) return result;
    for (size_t i = 0; i < view->count; i++) {
        bool matches = site->keyword.len ? keyword_index(view, i, site->keyword) >= 0 :
                       view->param_count(view->ctx, i) > (size_t)site->commas;
        if (matches) {
            result.signature = (int)i;
            break;
        }
    }
    size_t index = (size_t)result.signature;
    int keyword = keyword_index(view, index, site->keyword);
    result.parameter = keyword >= 0 ? keyword : fortran_signature_parameter(site->commas, view->param_count(view->ctx, index));
    return result;
}

StrView fortran_signature_first_line(StrView signature) {
    return sv_sub(signature, 0, sv_find_char(signature, '\n', 0));
}

StrList fortran_signature_intrinsic_params(StrView signature) {
    StrList params = STRLIST_INIT;
    size_t open = sv_find_char(signature, '(', 0);
    size_t close = signature.len;
    while (close > 0 && signature.ptr[close - 1] != ')') close--;
    if (open == SV_NPOS || close <= open + 1) return params;
    close--;
    size_t start = open + 1;
    for (size_t i = start; i <= close; i++) {
        if (i != close && signature.ptr[i] != ',') continue;
        size_t a = start, b = i;
        while (a < b && (signature.ptr[a] == ' ' || signature.ptr[a] == '[')) a++;
        while (b > a && (signature.ptr[b - 1] == ' ' || signature.ptr[b - 1] == ']')) b--;
        if (a < b) strlist_push(&params, sv_sub(signature, a, b - a));
        start = i + 1;
    }
    return params;
}

FortranSignatureLabel fortran_signature_label(StrView name, StrView skipped, bool procedure,
                                              size_t count, StrView (*param)(const void *ctx, size_t index),
                                              const void *ctx) {
    FortranSignatureLabel label = {.text = str_from(name)};
    str_push(&label.text, '(');
    for (size_t i = 0; i < count; i++) {
        StrView word = param(ctx, i);
        if (procedure && (sv_eq_cstr(word, "*") || sv_eq_ignore_ascii_case(word, skipped))) continue;
        if (label.params.len) str_append_cstr(&label.text, ", ");
        str_append(&label.text, word);
        strlist_push(&label.params, word);
    }
    str_push(&label.text, ')');
    return label;
}

void fortran_signature_label_free(FortranSignatureLabel *label) {
    str_free(&label->text);
    strlist_free(&label->params);
}

Str fortran_signature_note(StrView summary, StrView kind, StrView spelling) {
    Str out = str_from(summary);
    if (summary.len) str_append_cstr(&out, "\n\n");
    str_push(&out, '*');
    str_append(&out, kind);
    str_append_cstr(&out, " `");
    str_append(&out, spelling);
    str_append_cstr(&out, "`*");
    return out;
}

Str fortran_signature_passed_dummy(StrView pass, StrView first_dummy) {
    if (sv_eq_cstr(pass, "-")) return (Str){0};
    if (pass.len) return str_from(pass);
    Str out = str_from(first_dummy);
    str_ascii_lower(&out);
    return out;
}

Str fortran_signature_argument_docs(const FortranArgumentDocs *args, StrView skipped, StrView returns) {
    Str out = STR_INIT;
    Str description = STR_INIT;
    for (size_t i = 0; i < args->count; i++) {
        StrView name = args->name(args->ctx, i);
        if (sv_eq_cstr(name, "*") || sv_eq_ignore_ascii_case(name, skipped)) continue;
        bool optional = false;
        str_clear(&description);
        args->describe(args->ctx, name, &description, &optional);
        if (!description.len && !optional) continue;
        if (!out.len) str_append_cstr(&out, "**Arguments**\n");
        str_append_cstr(&out, "\n- `");
        str_append(&out, name);
        str_push(&out, '`');
        if (optional) str_append_cstr(&out, " *(optional)*");
        if (description.len) {
            str_append_cstr(&out, ": ");
            for (size_t j = 0; j < description.len; j++) {
                str_push(&out, description.ptr[j] == '\n' ? ' ' : description.ptr[j]);
            }
        }
    }
    str_free(&description);
    if (returns.len) {
        if (out.len) str_append_cstr(&out, "\n\n");
        str_append_cstr(&out, "**Returns:** ");
        str_append(&out, returns);
    }
    return out;
}
