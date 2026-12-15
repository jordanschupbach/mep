#include "c_format_token_traits.h"

#include "c_format_token_kind.h"

CFmtPrecedence cfmt_token_precedence(uint16_t kind)
{
    switch (kind) {
    case CFMT_TOK_greater:
        return CFMT_PREC_RELATIONAL;
    case CFMT_TOK_greatergreater:
        return CFMT_PREC_SHIFT;
    case CFMT_TOK_comma:
        return CFMT_PREC_COMMA;
    case CFMT_TOK_equal:
    case CFMT_TOK_starequal:
    case CFMT_TOK_slashequal:
    case CFMT_TOK_percentequal:
    case CFMT_TOK_plusequal:
    case CFMT_TOK_minusequal:
    case CFMT_TOK_lesslessequal:
    case CFMT_TOK_greatergreaterequal:
    case CFMT_TOK_ampequal:
    case CFMT_TOK_caretequal:
    case CFMT_TOK_pipeequal:
        return CFMT_PREC_ASSIGNMENT;
    case CFMT_TOK_question:
        return CFMT_PREC_CONDITIONAL;
    case CFMT_TOK_pipepipe:
        return CFMT_PREC_LOGICAL_OR;
    case CFMT_TOK_ampamp:
        return CFMT_PREC_LOGICAL_AND;
    case CFMT_TOK_pipe:
        return CFMT_PREC_INCLUSIVE_OR;
    case CFMT_TOK_caret:
        return CFMT_PREC_EXCLUSIVE_OR;
    case CFMT_TOK_amp:
        return CFMT_PREC_AND;
    case CFMT_TOK_exclaimequal:
    case CFMT_TOK_equalequal:
        return CFMT_PREC_EQUALITY;
    case CFMT_TOK_lessequal:
    case CFMT_TOK_less:
    case CFMT_TOK_greaterequal:
        return CFMT_PREC_RELATIONAL;
    case CFMT_TOK_lessless:
        return CFMT_PREC_SHIFT;
    case CFMT_TOK_plus:
    case CFMT_TOK_minus:
        return CFMT_PREC_ADDITIVE;
    case CFMT_TOK_percent:
    case CFMT_TOK_slash:
    case CFMT_TOK_star:
        return CFMT_PREC_MULTIPLICATIVE;
    default:
        return CFMT_PREC_UNKNOWN;
    }
}

bool cfmt_token_is_string(uint16_t kind)
{
    switch (kind) {
    case CFMT_TOK_string_literal:
    case CFMT_TOK_wide_string_literal:
    case CFMT_TOK_utf8_string_literal:
    case CFMT_TOK_utf16_string_literal:
    case CFMT_TOK_utf32_string_literal:
        return true;
    default:
        return false;
    }
}

bool cfmt_token_is_literal(uint16_t kind)
{
    switch (kind) {
    case CFMT_TOK_numeric_constant:
    case CFMT_TOK_char_constant:
    case CFMT_TOK_wide_char_constant:
    case CFMT_TOK_utf8_char_constant:
    case CFMT_TOK_utf16_char_constant:
    case CFMT_TOK_utf32_char_constant:
        return true;
    default:
        return cfmt_token_is_string(kind);
    }
}

bool cfmt_token_is_type_specifier(uint16_t kind)
{
    switch (kind) {
    case CFMT_TOK_kw_short:
    case CFMT_TOK_kw_long:
    case CFMT_TOK_kw___int64:
    case CFMT_TOK_kw___int128:
    case CFMT_TOK_kw_signed:
    case CFMT_TOK_kw_unsigned:
    case CFMT_TOK_kw_void:
    case CFMT_TOK_kw_char:
    case CFMT_TOK_kw_int:
    case CFMT_TOK_kw_half:
    case CFMT_TOK_kw_float:
    case CFMT_TOK_kw_double:
    case CFMT_TOK_kw___bf16:
    case CFMT_TOK_kw__Float16:
    case CFMT_TOK_kw___float128:
    case CFMT_TOK_kw___ibm128:
    case CFMT_TOK_kw_wchar_t:
    case CFMT_TOK_kw_bool:
    case CFMT_TOK_kw__Bool:
    case CFMT_TOK_kw___auto_type:
    case CFMT_TOK_kw_typeof:
    case CFMT_TOK_kw_char8_t:
        return true;
    default:
        return false;
    }
}

bool cfmt_token_is_type_name(uint16_t kind, StrView text)
{
    if (cfmt_token_is_type_specifier(kind)) return true;
    if (kind != CFMT_TOK_identifier) return false;
    static const char *const names[] = {
        "clock_t", "int16_t", "int32_t", "int64_t",
        "int8_t", "intptr_t", "ptrdiff_t", "size_t",
        "time_t", "uint16_t", "uint32_t", "uint64_t",
        "uint8_t", "uintptr_t",
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
        if (sv_eq_cstr(text, names[i])) return true;
    return false;
}

bool cfmt_token_is_pointer_qualifier(uint16_t kind, bool attribute)
{
    switch (kind) {
    case CFMT_TOK_kw_const:
    case CFMT_TOK_kw_restrict:
    case CFMT_TOK_kw_volatile:
    case CFMT_TOK_kw__Nonnull:
    case CFMT_TOK_kw__Nullable:
    case CFMT_TOK_kw__Null_unspecified:
    case CFMT_TOK_kw___ptr32:
    case CFMT_TOK_kw___ptr64:
    case CFMT_TOK_kw___funcref:
        return true;
    default:
        return attribute;
    }
}

bool cfmt_token_is_function_like_keyword(uint16_t kind, bool attribute)
{
    switch (kind) {
    case CFMT_TOK_kw_return:
    case CFMT_TOK_kw_sizeof:
    case CFMT_TOK_kw_alignof:
    case CFMT_TOK_kw_alignas:
    case CFMT_TOK_kw_static_assert:
    case CFMT_TOK_kw__Atomic:
        return true;
    default:
        return attribute;
    }
}

bool cfmt_token_is_label_string(uint16_t kind, StrView text)
{
    if (kind != CFMT_TOK_string_literal) return false;
    if (text.len && (text.ptr[0] == '"' || text.ptr[0] == '\''))
        text = sv_sub(text, 1, SV_NPOS);
    if (text.len && (text.ptr[text.len - 1] == '"' || text.ptr[text.len - 1] == '\''))
        --text.len;
    if (text.len < 2) return false;
    text = sv_trim(text);
    return text.len > 1 && (text.ptr[text.len - 1] == ':' || text.ptr[text.len - 1] == '=');
}

bool cfmt_token_is_line_comment(uint16_t kind, StrView text)
{
    return kind == CFMT_TOK_comment && !sv_starts_with(text, SV_LIT("/*"));
}

bool cfmt_token_opens_block_or_list(uint16_t kind, uint8_t type, bool block)
{
    return type == CFMT_TT_ArrayInitializerLSquare ||
           (kind == CFMT_TOK_l_brace && (block || type == CFMT_TT_DictLiteral));
}

bool cfmt_token_starts_parameter(uint16_t previous_kind, bool trailing_comment)
{
    return previous_kind == CFMT_TOK_comma && !trailing_comment;
}
