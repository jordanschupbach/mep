#include "c_format_lex_support.h"

#include <ctype.h>

typedef struct Entry {
    const char *name;
    uint16_t kind;
} Entry;

static const Entry keywords[] = {
    {"L__FUNCSIG__", CFMT_TOK_kw_other},
    {"L__FUNCTION__", CFMT_TOK_kw_other},
    {"_Alignas", CFMT_TOK_kw_other},
    {"_Alignof", CFMT_TOK_kw_other},
    {"_Atomic", CFMT_TOK_kw__Atomic},
    {"_BitInt", CFMT_TOK_kw_other},
    {"_Bool", CFMT_TOK_kw__Bool},
    {"_Complex", CFMT_TOK_kw_other},
    {"_Countof", CFMT_TOK_kw_other},
    {"_Decimal128", CFMT_TOK_kw_other},
    {"_Decimal32", CFMT_TOK_kw_other},
    {"_Decimal64", CFMT_TOK_kw_other},
    {"_ExtInt", CFMT_TOK_kw_other},
    {"_Float16", CFMT_TOK_kw__Float16},
    {"_Generic", CFMT_TOK_kw__Generic},
    {"_Imaginary", CFMT_TOK_kw_other},
    {"_Nonnull", CFMT_TOK_kw__Nonnull},
    {"_Noreturn", CFMT_TOK_kw_other},
    {"_Null_unspecified", CFMT_TOK_kw__Null_unspecified},
    {"_Nullable", CFMT_TOK_kw__Nullable},
    {"_Nullable_result", CFMT_TOK_kw_other},
    {"_Static_assert", CFMT_TOK_kw_other},
    {"_Thread_local", CFMT_TOK_kw_other},
    {"__FUNCDNAME__", CFMT_TOK_kw_other},
    {"__FUNCSIG__", CFMT_TOK_kw_other},
    {"__FUNCTION__", CFMT_TOK_kw_other},
    {"__PRETTY_FUNCTION__", CFMT_TOK_kw_other},
    {"__alignof", CFMT_TOK_kw_other},
    {"__alignof__", CFMT_TOK_kw_other},
    {"__asm", CFMT_TOK_kw_asm},
    {"__asm__", CFMT_TOK_kw_asm},
    {"__attribute", CFMT_TOK_kw___attribute},
    {"__attribute__", CFMT_TOK_kw___attribute},
    {"__auto_type", CFMT_TOK_kw___auto_type},
    {"__bf16", CFMT_TOK_kw___bf16},
    {"__bridge", CFMT_TOK_kw_other},
    {"__bridge_retain", CFMT_TOK_kw_other},
    {"__bridge_retained", CFMT_TOK_kw_other},
    {"__bridge_transfer", CFMT_TOK_kw_other},
    {"__builtin_COLUMN", CFMT_TOK_kw_other},
    {"__builtin_FILE", CFMT_TOK_kw_other},
    {"__builtin_FILE_NAME", CFMT_TOK_kw_other},
    {"__builtin_FUNCSIG", CFMT_TOK_kw_other},
    {"__builtin_FUNCTION", CFMT_TOK_kw_other},
    {"__builtin_LINE", CFMT_TOK_kw_other},
    {"__builtin_alignof", CFMT_TOK_kw_other},
    {"__builtin_available", CFMT_TOK_kw_other},
    {"__builtin_bit_cast", CFMT_TOK_kw_other},
    {"__builtin_choose_expr", CFMT_TOK_kw_other},
    {"__builtin_convertvector", CFMT_TOK_kw_other},
    {"__builtin_offsetof", CFMT_TOK_kw_other},
    {"__builtin_types_compatible_p", CFMT_TOK_kw_other},
    {"__builtin_va_arg", CFMT_TOK_kw_other},
    {"__cdecl", CFMT_TOK_kw___cdecl},
    {"__complex", CFMT_TOK_kw_other},
    {"__complex__", CFMT_TOK_kw_other},
    {"__const", CFMT_TOK_kw_const},
    {"__const__", CFMT_TOK_kw_const},
    {"__contravariant", CFMT_TOK_kw_other},
    {"__covariant", CFMT_TOK_kw_other},
    {"__declspec", CFMT_TOK_kw___declspec},
    {"__extension__", CFMT_TOK_kw_other},
    {"__fastcall", CFMT_TOK_kw___fastcall},
    {"__finally", CFMT_TOK_kw___finally},
    {"__float128", CFMT_TOK_kw___float128},
    {"__forceinline", CFMT_TOK_kw_other},
    {"__fp16", CFMT_TOK_kw_half},
    {"__func__", CFMT_TOK_kw_other},
    {"__funcref", CFMT_TOK_kw___funcref},
    {"__ibm128", CFMT_TOK_kw___ibm128},
    {"__if_exists", CFMT_TOK_kw_other},
    {"__if_not_exists", CFMT_TOK_kw_other},
    {"__imag", CFMT_TOK_kw_other},
    {"__imag__", CFMT_TOK_kw_other},
    {"__inline", CFMT_TOK_kw_inline},
    {"__inline__", CFMT_TOK_kw_inline},
    {"__int128", CFMT_TOK_kw___int128},
    {"__int16", CFMT_TOK_kw_short},
    {"__int32", CFMT_TOK_kw_int},
    {"__int64", CFMT_TOK_kw___int64},
    {"__int8", CFMT_TOK_kw_char},
    {"__interface", CFMT_TOK_kw_other},
    {"__is_bitwise_cloneable", CFMT_TOK_kw_other},
    {"__is_destructible", CFMT_TOK_kw_other},
    {"__is_nothrow_destructible", CFMT_TOK_kw_other},
    {"__kindof", CFMT_TOK_kw_other},
    {"__label__", CFMT_TOK_kw_other},
    {"__leave", CFMT_TOK_kw_other},
    {"__module_private__", CFMT_TOK_kw_other},
    {"__multiple_inheritance", CFMT_TOK_kw_other},
    {"__nullptr", CFMT_TOK_kw_other},
    {"__objc_no", CFMT_TOK_kw_other},
    {"__objc_yes", CFMT_TOK_kw_other},
    {"__pascal", CFMT_TOK_kw_other},
    {"__private_extern__", CFMT_TOK_kw_other},
    {"__ptr32", CFMT_TOK_kw___ptr32},
    {"__ptr64", CFMT_TOK_kw___ptr64},
    {"__ptrauth", CFMT_TOK_kw_other},
    {"__real", CFMT_TOK_kw_other},
    {"__real__", CFMT_TOK_kw_other},
    {"__regcall", CFMT_TOK_kw___regcall},
    {"__restrict", CFMT_TOK_kw_restrict},
    {"__restrict__", CFMT_TOK_kw_restrict},
    {"__signed", CFMT_TOK_kw_signed},
    {"__signed__", CFMT_TOK_kw_signed},
    {"__single_inheritance", CFMT_TOK_kw_other},
    {"__sptr", CFMT_TOK_kw_other},
    {"__stdcall", CFMT_TOK_kw___stdcall},
    {"__super", CFMT_TOK_kw_other},
    {"__thiscall", CFMT_TOK_kw___thiscall},
    {"__thread", CFMT_TOK_kw_other},
    {"__try", CFMT_TOK_kw___try},
    {"__typeof", CFMT_TOK_kw_typeof},
    {"__typeof__", CFMT_TOK_kw_typeof},
    {"__typeof_unqual", CFMT_TOK_kw_other},
    {"__typeof_unqual__", CFMT_TOK_kw_other},
    {"__unaligned", CFMT_TOK_kw_other},
    {"__uptr", CFMT_TOK_kw_other},
    {"__uuidof", CFMT_TOK_kw_other},
    {"__vectorcall", CFMT_TOK_kw___vectorcall},
    {"__virtual_inheritance", CFMT_TOK_kw_other},
    {"__volatile", CFMT_TOK_kw_volatile},
    {"__volatile__", CFMT_TOK_kw_volatile},
    {"__w64", CFMT_TOK_kw_other},
    {"__wchar_t", CFMT_TOK_kw_wchar_t},
    {"_alignof", CFMT_TOK_kw_other},
    {"_asm", CFMT_TOK_kw_asm},
    {"_cdecl", CFMT_TOK_kw___cdecl},
    {"_declspec", CFMT_TOK_kw___declspec},
    {"_fastcall", CFMT_TOK_kw___fastcall},
    {"_inline", CFMT_TOK_kw_inline},
    {"_int16", CFMT_TOK_kw_short},
    {"_int32", CFMT_TOK_kw_int},
    {"_int64", CFMT_TOK_kw___int64},
    {"_int8", CFMT_TOK_kw_char},
    {"_stdcall", CFMT_TOK_kw___stdcall},
    {"_thiscall", CFMT_TOK_kw___thiscall},
    {"_uuidof", CFMT_TOK_kw_other},
    {"_vectorcall", CFMT_TOK_kw___vectorcall},
    {"alignas", CFMT_TOK_kw_alignas},
    {"alignof", CFMT_TOK_kw_alignof},
    {"asm", CFMT_TOK_kw_asm},
    {"auto", CFMT_TOK_kw_auto},
    {"bool", CFMT_TOK_kw_bool},
    {"break", CFMT_TOK_kw_break},
    {"case", CFMT_TOK_kw_case},
    {"char", CFMT_TOK_kw_char},
    {"char8_t", CFMT_TOK_kw_char8_t},
    {"const", CFMT_TOK_kw_const},
    {"constexpr", CFMT_TOK_kw_constexpr},
    {"continue", CFMT_TOK_kw_continue},
    {"default", CFMT_TOK_kw_default},
    {"do", CFMT_TOK_kw_do},
    {"double", CFMT_TOK_kw_double},
    {"else", CFMT_TOK_kw_else},
    {"enum", CFMT_TOK_kw_enum},
    {"extern", CFMT_TOK_kw_extern},
    {"false", CFMT_TOK_kw_false},
    {"float", CFMT_TOK_kw_float},
    {"for", CFMT_TOK_kw_for},
    {"goto", CFMT_TOK_kw_goto},
    {"if", CFMT_TOK_kw_if},
    {"inline", CFMT_TOK_kw_inline},
    {"int", CFMT_TOK_kw_int},
    {"long", CFMT_TOK_kw_long},
    {"nullptr", CFMT_TOK_kw_other},
    {"register", CFMT_TOK_kw_register},
    {"restrict", CFMT_TOK_kw_restrict},
    {"return", CFMT_TOK_kw_return},
    {"short", CFMT_TOK_kw_short},
    {"signed", CFMT_TOK_kw_signed},
    {"sizeof", CFMT_TOK_kw_sizeof},
    {"static", CFMT_TOK_kw_static},
    {"static_assert", CFMT_TOK_kw_static_assert},
    {"struct", CFMT_TOK_kw_struct},
    {"switch", CFMT_TOK_kw_switch},
    {"thread_local", CFMT_TOK_kw_other},
    {"true", CFMT_TOK_kw_true},
    {"typedef", CFMT_TOK_kw_typedef},
    {"typeof", CFMT_TOK_kw_typeof},
    {"typeof_unqual", CFMT_TOK_kw_other},
    {"union", CFMT_TOK_kw_union},
    {"unsigned", CFMT_TOK_kw_unsigned},
    {"void", CFMT_TOK_kw_void},
    {"volatile", CFMT_TOK_kw_volatile},
    {"while", CFMT_TOK_kw_while},
};

static const Entry directives[] = {
    {"__private_macro", CFMT_PP_other},
    {"__public_macro", CFMT_PP_other},
    {"assert", CFMT_PP_other},
    {"define", CFMT_PP_define},
    {"defined", CFMT_PP_defined},
    {"elif", CFMT_PP_elif},
    {"elifdef", CFMT_PP_elifdef},
    {"elifndef", CFMT_PP_elifndef},
    {"else", CFMT_PP_else_},
    {"embed", CFMT_PP_other},
    {"endif", CFMT_PP_endif},
    {"error", CFMT_PP_error},
    {"ident", CFMT_PP_other},
    {"if", CFMT_PP_if_},
    {"ifdef", CFMT_PP_ifdef},
    {"ifndef", CFMT_PP_ifndef},
    {"import", CFMT_PP_import},
    {"include", CFMT_PP_include},
    {"include_next", CFMT_PP_include_next},
    {"line", CFMT_PP_line},
    {"pragma", CFMT_PP_pragma},
    {"sccs", CFMT_PP_other},
    {"unassert", CFMT_PP_other},
    {"undef", CFMT_PP_undef},
    {"warning", CFMT_PP_warning},
};

static const Entry macros[] = {
    {"BOOST_FOREACH", CFMT_TT_ForEachMacro},
    {"BOOST_PP_STRINGIZE", CFMT_TT_UntouchableMacroFunc},
    {"CF_SWIFT_NAME", CFMT_TT_UntouchableMacroFunc},
    {"KJ_IF_MAYBE", CFMT_TT_IfMacro},
    {"NS_SWIFT_NAME", CFMT_TT_UntouchableMacroFunc},
    {"PP_STRINGIZE", CFMT_TT_UntouchableMacroFunc},
    {"QT_REQUIRE_VERSION", CFMT_TT_StatementMacro},
    {"Q_EMIT", CFMT_TT_StatementAttributeLikeMacro},
    {"Q_FOREACH", CFMT_TT_ForEachMacro},
    {"Q_UNUSED", CFMT_TT_StatementMacro},
    {"STRINGIZE", CFMT_TT_UntouchableMacroFunc},
    {"__capability", CFMT_TT_AttributeMacro},
    {"foreach", CFMT_TT_ForEachMacro},
};

static uint16_t lookup(StrView text, const Entry *table, size_t count, uint16_t fallback) {
    size_t first = 0;
    while (first < count) {
        const size_t middle = first + (count - first) / 2;
        const int order = sv_cmp(text, sv_from_cstr(table[middle].name));
        if (!order) return table[middle].kind;
        if (order < 0) count = middle;
        else first = middle + 1;
    }
    return fallback;
}

uint16_t cfmt_keyword(StrView text) {
    return lookup(text, keywords, sizeof keywords / sizeof keywords[0], CFMT_TOK_identifier);
}

uint8_t cfmt_pp_keyword(StrView text) {
    return (uint8_t)lookup(text, directives, sizeof directives / sizeof directives[0], CFMT_PP_none);
}

uint8_t cfmt_macro_type(StrView text) {
    return (uint8_t)lookup(text, macros, sizeof macros / sizeof macros[0], CFMT_TT_Unknown);
}

bool cfmt_format_toggle(StrView comment, bool on) {
    if (sv_eq_cstr(comment, on ? "/* clang-format on */" : "/* clang-format off */")) return true;
    const StrView prefix = on ? SV_LIT("// clang-format on") : SV_LIT("// clang-format off");
    if (!sv_starts_with(comment, prefix)) return false;
    const StrView rest = sv_tail(comment, prefix.len);
    return !rest.len || rest.ptr[0] == ':' || rest.ptr[0] == ' ' || rest.ptr[0] == '\t';
}

// --- UTF-8 widths -------------------------------------------------------------------

static bool decode_utf8(StrView S, size_t *I, uint32_t *CP) {
    unsigned char C = (unsigned char)S.ptr[*I];
    unsigned Len = C < 0x80 ? 1 : (C >> 5) == 6 ? 2 : (C >> 4) == 14 ? 3 : (C >> 3) == 30 ? 4 : 0;
    if (!Len || *I + Len > S.len) return false;
    *CP = Len == 1 ? C : Len == 2 ? (C & 0x1F) : Len == 3 ? (C & 0x0F) : (C & 0x07);
    for (unsigned k = 1; k < Len; ++k) {
        unsigned char D = (unsigned char)S.ptr[*I + k];
        if ((D & 0xC0) != 0x80) return false;
        *CP = (*CP << 6) | (D & 0x3F);
    }
    *I += Len;
    return true;
}

static int code_point_width(uint32_t CP) {
    if (CP < 0x20 || (CP >= 0x7F && CP < 0xA0)) return -1;
    // Combining marks and zero-width characters.
    if ((CP >= 0x0300 && CP <= 0x036F) || (CP >= 0x0483 && CP <= 0x0489) || (CP >= 0x0591 && CP <= 0x05BD) ||
        (CP >= 0x0610 && CP <= 0x061A) || (CP >= 0x064B && CP <= 0x065F) || (CP >= 0x200B && CP <= 0x200F) ||
        (CP >= 0x20D0 && CP <= 0x20FF) || (CP >= 0xFE00 && CP <= 0xFE0F) || (CP >= 0xFE20 && CP <= 0xFE2F) ||
        CP == 0x00AD)
        return 0;
    if ((CP >= 0x1100 && CP <= 0x115F) || (CP >= 0x2E80 && CP <= 0x303E) || (CP >= 0x3041 && CP <= 0x33FF) ||
        (CP >= 0x3400 && CP <= 0x4DBF) || (CP >= 0x4E00 && CP <= 0x9FFF) || (CP >= 0xA000 && CP <= 0xA4CF) ||
        (CP >= 0xAC00 && CP <= 0xD7A3) || (CP >= 0xF900 && CP <= 0xFAFF) || (CP >= 0xFE30 && CP <= 0xFE4F) ||
        (CP >= 0xFF00 && CP <= 0xFF60) || (CP >= 0xFFE0 && CP <= 0xFFE6) || (CP >= 0x1F300 && CP <= 0x1F64F) ||
        (CP >= 0x1F900 && CP <= 0x1F9FF) || (CP >= 0x20000 && CP <= 0x3FFFD))
        return 2;
    return 1;
}

unsigned cfmt_column_width(StrView Text) {
    size_t I = 0;
    int Width = 0;
    while (I < Text.len) {
        uint32_t CP;
        if (!decode_utf8(Text, &I, &CP)) return (unsigned)(Text.len);
        int W = code_point_width(CP);
        if (W < 0) return (unsigned)(Text.len);
        Width += W;
    }
    return (unsigned)(Width);
}

unsigned cfmt_column_width_tabs(StrView text, unsigned start_column, unsigned tab_width) {
    unsigned total = 0;
    for (;;) {
        const size_t tab = sv_find_char(text, '\t', 0);
        if (tab == SV_NPOS) return total + cfmt_column_width(text);
        total += cfmt_column_width(sv_sub(text, 0, tab));
        if (tab_width) total += tab_width - (start_column + total) % tab_width;
        text = sv_tail(text, tab + 1);
    }
}

unsigned cfmt_code_point_bytes(char FirstChar) {
    unsigned char C = (unsigned char)(FirstChar);
    if (C < 0x80) return 1;
    if ((C >> 5) == 6) return 2;
    if ((C >> 4) == 14) return 3;
    if ((C >> 3) == 30) return 4;
    return 1;
}

unsigned cfmt_escape_length(StrView Text) {
    // encoding::getEscapeSequenceLength.
    if (Text.len < 2) return (unsigned)(Text.len);
    switch (Text.ptr[1]) {
    case 'u':
        return 6;
    case 'U':
        return 10;
    case 'x': {
        unsigned I = 2;  // Point after '\x'.
        while (I < Text.len && isxdigit((unsigned char)(Text.ptr[I]))) ++I;
        return I;
    }
    default:
        if (Text.ptr[1] >= '0' && Text.ptr[1] <= '7') {
            unsigned I = 1;
            while (I < Text.len && I < 4 && Text.ptr[I] >= '0' && Text.ptr[I] <= '7') ++I;
            return I;
        }
        return 1 + cfmt_code_point_bytes(Text.ptr[1]);
    }
}

