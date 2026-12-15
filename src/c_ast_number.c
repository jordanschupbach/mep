#include "c_ast_number.h"

// Every suffix a C numeric constant may carry, lower-cased. Deliberately
// generous: the integer and floating sets, the C23 `wb`/`z` additions,
// the decimal-float and `_FloatN` ones, GCC's imaginary `i`/`j` and
// `q`, and MSVC's sized integer suffixes. A suffix outside this set is
// what a mistyped number looks like (`1,0xac0a` with the comma dropped
// becomes the number `10xac0a`), and reporting those is free.
static const char *const suffixes[] = {
    "",    "u",   "l",    "ul",  "lu",  "ll",  "ull", "llu", "lul", "f",   "lf",   "df",  "dd",
    "dl",  "d",   "i",    "j",   "if",  "fi",  "il",  "li",  "ij",  "q",   "iq",   "wb",  "uwb",
    "wbu", "z",   "uz",   "zu",  "f16", "f32", "f64", "f128", "f32x", "f64x", "bf16", "i8", "i16",
    "i32", "i64", "ui8",  "ui16", "ui32", "ui64", "lq", "fl",
    // Not a C suffix: `1b` and `3b` are GNU assembler local-label
    // references, and they reach here through macros like
    // `_ASM_EXTABLE(1b, 3b)` that stringize their arguments.
    "b",
};

static bool valid_suffix(StrView suffix) {
    for (size_t i = 0; i < sizeof suffixes / sizeof suffixes[0]; i++) {
        if (sv_eq_ignore_ascii_case(suffix, sv_from_cstr(suffixes[i]))) return true;
    }
    return false;
}

static bool digit(char c) {
    return c >= '0' && c <= '9';
}

static bool hex_digit(char c) {
    return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// The lexer accepts preprocessing numbers. Validate their mantissa and suffix here.
Str c_ast_number_error(StrView text) {
    if (!text.len) return (Str){0};
    size_t i = 0;
    bool any_digit = false;
    bool is_float = false;
    if (text.len > 1 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'X')) {
        i = 2;
        while (i < text.len && (hex_digit(text.ptr[i]) || text.ptr[i] == '\'')) {
            i++;
            any_digit = true;
        }
        if (i < text.len && text.ptr[i] == '.') {
            i++;
            is_float = true;
            while (i < text.len && hex_digit(text.ptr[i])) {
                i++;
                any_digit = true;
            }
        }
        if (!any_digit) {
            return str_from(SV_LIT("Hexadecimal constant has no digits"));
        }
        if (i < text.len && (text.ptr[i] == 'p' || text.ptr[i] == 'P')) {
            i++;
            if (i < text.len && (text.ptr[i] == '+' || text.ptr[i] == '-')) i++;
            if (i == text.len || !digit(text.ptr[i])) {
                return str_from(SV_LIT("Exponent has no digits"));
            }
            while (i < text.len && digit(text.ptr[i])) i++;
        } else if (is_float) {
            return str_from(SV_LIT("Hexadecimal floating constant needs a `p` exponent"));
        }
    } else if (text.len > 1 && text.ptr[0] == '0' && (text.ptr[1] == 'b' || text.ptr[1] == 'B')) {
        i = 2;
        while (i < text.len && (text.ptr[i] == '0' || text.ptr[i] == '1' || text.ptr[i] == '\'')) {
            i++;
            any_digit = true;
        }
        if (!any_digit) {
            return str_from(SV_LIT("Binary constant has no digits"));
        }
    } else {
        const bool octal = text.ptr[0] == '0';
        size_t bad_octal_digit = SV_NPOS;
        while (i < text.len && (digit(text.ptr[i]) || text.ptr[i] == '\'')) {
            if (octal && (text.ptr[i] == '8' || text.ptr[i] == '9') && bad_octal_digit == SV_NPOS) {
                bad_octal_digit = i;
            }
            i++;
        }
        if (i < text.len && text.ptr[i] == '.') {
            i++;
            is_float = true;
            while (i < text.len && digit(text.ptr[i])) i++;
        }
        if (i < text.len && (text.ptr[i] == 'e' || text.ptr[i] == 'E')) {
            const size_t save = i;
            i++;
            if (i < text.len && (text.ptr[i] == '+' || text.ptr[i] == '-')) i++;
            const size_t first_digit = i;
            while (i < text.len && digit(text.ptr[i])) i++;
            if (i == first_digit) {
                i = save;  // not an exponent after all; `1east` is a bad suffix, not a bad exponent
            } else {
                is_float = true;
            }
        }
        if (octal && !is_float && bad_octal_digit != SV_NPOS) {
            Str reason = str_from(SV_LIT("Octal constant (it starts with `0`) has the digit `"));
            str_push(&reason, text.ptr[bad_octal_digit]);
            str_append(&reason, SV_LIT("` in it"));
            return reason;
        }
    }
    const StrView suffix = sv_tail(text, i);
    if (valid_suffix(suffix)) return (Str){0};
    Str reason = str_from(SV_LIT("`"));
    str_append(&reason, suffix);
    str_append(&reason, SV_LIT("` is not a suffix a number can have"));
    return reason;
}
