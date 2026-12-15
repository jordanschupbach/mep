#include "ocaml_format_core.h"

#include "base/mem.h"
#include "ocaml_format_indent.h"
#include "ocaml_format_render.h"

#include <stdlib.h>

static Str format_once(StrView source, const OcamlLex *lex, int width, int step, bool break_lines,
                       Str *error, int *error_line) {
    const size_t count = lex->tokens.len;
    const OcamlToken *tokens = lex->tokens.items;
    unsigned char *forced = xcalloc(count, sizeof *forced);
    int *columns = xcalloc(count, sizeof *columns);
    unsigned char *binding_eq = xcalloc(count, sizeof *binding_eq);
    unsigned char *body_arrow = xcalloc(count, sizeof *body_arrow);
    Str out = STR_INIT;
    for (int round = 0; round < 64; ++round) {
        OcamlSpacing spacing = ocaml_format_spacing(source, tokens, count, forced);
        str_free(&out);
        const bool ok = ocaml_format_indent(&spacing, tokens, count, step, columns, binding_eq,
                                            body_arrow, error, error_line);
        bool added = false;
        if (ok) {
            out = ocaml_format_render(&spacing, tokens, columns);
            if (break_lines) {
                OcamlBreaks breaks = ocaml_format_breaks(&spacing, tokens, columns, binding_eq, body_arrow, width);
                for (size_t i = 0; i < breaks.len; ++i) {
                    const size_t token = breaks.items[i];
                    if (!forced[token]) {
                        forced[token] = true;
                        added = true;
                    }
                }
                ocaml_format_breaks_free(&breaks);
            }
        }
        ocaml_format_spacing_free(&spacing);
        if (!added) break;
    }
    free(body_arrow);
    free(binding_eq);
    free(columns);
    free(forced);
    return out;
}

OcamlFormatResult ocaml_format(StrView source, int width, int indent, bool break_lines) {
    OcamlFormatResult result = {0};
    const int step = indent > 0 ? indent : OCAML_FORMAT_DEFAULT_INDENT;
    OcamlLex lex = ocaml_lex(source);
    const bool empty = lex.tokens.len == 0;
    Str out = STR_INIT;
    if (lex.error) {
        result.error = str_from_cstr(lex.error);
        result.error_line = lex.error_line;
    } else if (!empty) {
        out = format_once(source, &lex, width, step, break_lines, &result.error, &result.error_line);
    }
    ocaml_lex_free(&lex);
    if (result.error.len) goto failure;
    if (empty) {
        result.ok = true;
        return result;
    }

    // Reformat to a fixed point before checking that the token stream is preserved.
    for (int round = 0; round < 3; ++round) {
        const StrView formatted = str_view(&out);
        lex = ocaml_lex(formatted);
        if (lex.error) {
            str_appendf(&result.error, "internal error: the result does not lex (%s)", lex.error);
            ocaml_lex_free(&lex);
            goto failure;
        }
        Str error = STR_INIT;
        int error_line = 0;
        Str next = format_once(formatted, &lex, width, step, break_lines, &error, &error_line);
        ocaml_lex_free(&lex);
        if (error.len) {
            str_set(&result.error, SV_LIT("internal error: the result does not format ("));
            str_append(&result.error, str_view(&error));
            str_append_cstr(&result.error, ")");
            str_free(&error);
            str_free(&next);
            goto failure;
        }
        const bool settled = sv_eq(str_view(&next), formatted);
        str_free(&out);
        out = next;
        if (settled) break;
        if (round == 2) {
            result.error = str_from_cstr("internal error: the layout does not settle; nothing changed");
            goto failure;
        }
    }
    Str why = STR_INIT;
    if (!ocaml_same_tokens(source, str_view(&out), &why)) {
        str_set(&result.error, SV_LIT("refusing to format: the result would change the code ("));
        str_append(&result.error, str_view(&why));
        str_append_cstr(&result.error, ")");
        str_free(&why);
        goto failure;
    }
    result.ok = true;
    result.text = out;
    return result;

failure:
    str_free(&out);
    str_set(&result.text, source);
    return result;
}

void ocaml_format_result_free(OcamlFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (OcamlFormatResult){0};
}
