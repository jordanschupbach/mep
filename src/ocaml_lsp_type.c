#include "ocaml_lsp_type.h"

#include "ocaml_lex.h"
#include "ocaml_lsp_source.h"

static size_t skip_quantifiers(const OcamlToken *tokens, size_t count) {
    size_t first = count && sv_eq_cstr(tokens[0].text, "type") ? 1 : 0;
    size_t end = first;
    while (end < count && (tokens[end].kind == OCAML_TOKEN_TYVAR || tokens[end].kind == OCAML_TOKEN_IDENT)) ++end;
    return end > first && end < count && sv_eq_cstr(tokens[end].text, ".") ? end + 1 : 0;
}

static int delimiter_change(StrView text) {
    static const char *const open[] = {"(", "[", "{", "[|", "[<", "[>", "{<", "<"};
    static const char *const close[] = {")", "]", "}", "|]", ">}", ">"};
    for (size_t i = 0; i < sizeof open / sizeof *open; ++i) {
        if (sv_eq_cstr(text, open[i])) return 1;
    }
    for (size_t i = 0; i < sizeof close / sizeof *close; ++i) {
        if (sv_eq_cstr(text, close[i])) return -1;
    }
    return 0;
}

static Str piece_text(StrView type, const OcamlToken *tokens, size_t start, size_t end) {
    if (start >= end) return (Str){0};
    size_t offset = tokens[start].begin;
    return ocaml_lsp_collapse(sv_sub(type, offset, tokens[end - 1].end - offset));
}

static OcamlArrowParam parameter(StrView type, const OcamlToken *tokens, size_t start, size_t end) {
    OcamlArrowParam result = {.text = piece_text(type, tokens, start, end)};
    if (start >= end) return result;
    const OcamlToken *first = &tokens[start];
    if (first->kind == OCAML_TOKEN_LABEL) {
        result.optional = first->text.ptr[0] == '?';
        result.label = sv_tail(first->text, 1);
        if (sv_ends_with(result.label, SV_LIT(":"))) --result.label.len;
    } else if (first->kind == OCAML_TOKEN_IDENT && start + 1 < end && sv_eq_cstr(tokens[start + 1].text, ":")) {
        result.label = first->text;
    }
    return result;
}

OcamlArrows ocaml_split_arrows(StrView type) {
    OcamlArrows result = {0};
    OcamlLex lex = ocaml_lex(type);
    if (!lex.error) {
        OcamlToken *tokens = lex.tokens.items;
        size_t count = 0;
        for (size_t i = 0; i < lex.tokens.len; ++i) {
            if (tokens[i].kind != OCAML_TOKEN_COMMENT) tokens[count++] = tokens[i];
        }

        size_t start = skip_quantifiers(tokens, count);
        size_t piece = start;
        int depth = 0;
        for (size_t i = start; i < count; ++i) {
            depth += delimiter_change(tokens[i].text);
            if (depth < 0) depth = 0;
            if (!depth && sv_eq_cstr(tokens[i].text, "->")) {
                OcamlArrowParam param = parameter(type, tokens, piece, i);
                array_push(&result.parameters, param);
                piece = i + 1;
            }
        }
        result.result = piece_text(type, tokens, piece, count);
        result.valid = true;
    }
    ocaml_lex_free(&lex);
    return result;
}

void ocaml_arrows_free(OcamlArrows *arrows) {
    for (size_t i = 0; i < arrows->parameters.len; ++i) str_free(&arrows->parameters.items[i].text);
    array_free(&arrows->parameters);
    str_free(&arrows->result);
    arrows->valid = false;
}
