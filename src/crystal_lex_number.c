#include "crystal_lex_number.h"

#include "uint128.h"

int crystal_digit_value(uint32_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a') + 10;
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A') + 10;
    return 99;
}

size_t crystal_number_to_decimal(const char* text, size_t length, int base, char out[39]) {
    MepU128 value = {0};
    const MepU128 max = mep_u128_limit(128, false);
    bool any = false;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == '_') continue;
        int digit = crystal_digit_value((unsigned char)text[i]);
        if (digit >= base || !mep_u128_append(&value, (unsigned)base, (unsigned)digit, max)) return 0;
        any = true;
    }
    if (!any) return 0;
    size_t digits = 0;
    do {
        out[digits++] = (char)('0' + mep_u128_divide(&value, 10));
    } while (!mep_u128_is_zero(value));
    for (size_t i = 0; i < digits / 2; ++i) {
        char digit = out[i];
        out[i] = out[digits - 1 - i];
        out[digits - 1 - i] = digit;
    }
    return digits;
}

bool crystal_decimal_fits(const char* text, size_t length, bool is_unsigned, int bits) {
    if (!length) return false;
    bool negative = text[0] == '-';
    if (negative || text[0] == '+') {
        ++text;
        --length;
    }
    if (!length) return false;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
    }
    while (length > 1 && *text == '0') {
        ++text;
        --length;
    }
    if (is_unsigned && negative) return length == 1 && *text == '0';
    unsigned magnitude_bits = (unsigned)(is_unsigned ? bits : bits - 1);
    MepU128 limit = mep_u128_limit(magnitude_bits, !is_unsigned && negative);
    MepU128 value = {0};
    for (size_t i = 0; i < length; ++i) {
        if (!mep_u128_append(&value, 10, (unsigned)(text[i] - '0'), limit)) return false;
    }
    return true;
}

int crystal_number_base(uint32_t prefix) {
    switch (prefix) {
    case 'b': return 2;
    case 'o': return 8;
    case 'x': return 16;
    default: return 10;
    }
}

const char* crystal_number_suffix(uint32_t prefix, CrystalNumberNext next, void* context, CrystalNumberKind* kind) {
    if (prefix == 'i' || prefix == 'u') {
        bool is_unsigned = prefix == 'u';
        switch (next(context)) {
        case '8': *kind = is_unsigned ? CRYSTAL_NUM_U8 : CRYSTAL_NUM_I8; return NULL;
        case '1':
            switch (next(context)) {
            case '2':
                if (next(context) == '8') {
                    *kind = is_unsigned ? CRYSTAL_NUM_U128 : CRYSTAL_NUM_I128;
                    return NULL;
                }
                break;
            case '6': *kind = is_unsigned ? CRYSTAL_NUM_U16 : CRYSTAL_NUM_I16; return NULL;
            default: break;
            }
            break;
        case '3':
            if (next(context) == '2') {
                *kind = is_unsigned ? CRYSTAL_NUM_U32 : CRYSTAL_NUM_I32;
                return NULL;
            }
            break;
        case '6':
            if (next(context) == '4') {
                *kind = is_unsigned ? CRYSTAL_NUM_U64 : CRYSTAL_NUM_I64;
                return NULL;
            }
            break;
        default: break;
        }
        return is_unsigned ? "invalid uint suffix" : "invalid int suffix";
    }
    if (prefix == 'f') {
        switch (next(context)) {
        case '3':
            if (next(context) == '2') {
                *kind = CRYSTAL_NUM_F32;
                return NULL;
            }
            break;
        case '6':
            if (next(context) == '4') {
                *kind = CRYSTAL_NUM_F64;
                return NULL;
            }
            break;
        default: break;
        }
        return "invalid float suffix";
    }
    return "BUG: invalid suffix";
}

static bool decimal_digit(uint32_t c) {
    return c >= '0' && c <= '9';
}

const char* crystal_scan_number_body(int start, const CrystalNumberCursor* cursor, void* context,
                                     CrystalNumberBody* body) {
    *body = (CrystalNumberBody){.base = 10, .after_prefix = start, .kind = CRYSTAL_NUM_I32};
    bool last_underscore = false;
    bool exponent = false;
    int exponent_start = -1;
    if (cursor->current(context) == '0') {
        const uint32_t c = cursor->next(context);
        body->base = crystal_number_base(c);
        if (body->base == 10 && decimal_digit(c)) return "octal constants should be prefixed with 0o";
        if (body->base == 10 && c == '_') {
            if (decimal_digit(cursor->next(context))) return "octal constants should be prefixed with 0o";
            body->underscores = last_underscore = true;
        }
        if (body->base != 10) {
            const uint32_t first = cursor->next(context);
            body->after_prefix = cursor->position(context);
            if (first == '_') return "unexpected '_' in number";
            if (crystal_digit_value(first) >= body->base) return "numeric literal without digits";
        }
    }

    for (;;) {
        uint32_t c = cursor->current(context);
        while (crystal_digit_value(c) < body->base) {
            if (body->digits || c != '0') ++body->digits;
            c = cursor->next(context);
            last_underscore = false;
        }
        if (exponent_start >= 0 && cursor->position(context) <= exponent_start)
            return "invalid decimal number exponent";
        switch (c) {
            case '_':
                if (last_underscore) return "consecutive underscores in numbers aren't allowed";
                body->underscores = last_underscore = true;
                break;
            case '.':
                if (last_underscore) return "unexpected '_' in number";
                if (body->decimal || body->base != 10 || !decimal_digit(cursor->peek(context))) return NULL;
                body->decimal = true;
                break;
            case 'e':
            case 'E': {
                last_underscore = false;
                if (exponent || body->base != 10) return NULL;
                exponent = body->decimal = true;
                const uint32_t next = cursor->peek(context);
                if (next == '+' || next == '-') cursor->next(context);
                if (cursor->peek(context) == '_') return "unexpected '_' in number";
                exponent_start = cursor->position(context) + 1;
                break;
            }
            case 'i':
            case 'u':
            case 'f': {
                if (c == 'f' && body->base != 10) {
                    if (body->base == 2) return "binary float literal is not supported";
                    if (body->base == 8) return "octal float literal is not supported";
                    return NULL;
                }
                const int suffix_start = cursor->position(context);
                const char* error = crystal_number_suffix(c, cursor->next, context, &body->kind);
                if (error) {
                    body->suffix_error = true;
                    return error;
                }
                cursor->next(context);
                body->suffix_size = cursor->position(context) - suffix_start + (last_underscore ? 1 : 0);
                return NULL;
            }
            default:
                return last_underscore ? "trailing '_' in number" : NULL;
        }
        cursor->next(context);
    }
}

CrystalNumberType crystal_number_type(const CrystalNumberBody* body, int digits, const char* text, size_t size,
                                     bool negative, bool has_value) {
    CrystalNumberType result = {.kind = body->kind};
    if (body->decimal) {
        if (!body->suffix_size) result.kind = CRYSTAL_NUM_F64;
        result.invalid_decimal_suffix = result.kind != CRYSTAL_NUM_F32 && result.kind != CRYSTAL_NUM_F64;
        return result;
    }
    if (body->suffix_size) {
        static const struct {
            const char* type;
            int bits, digits;
            bool unsigned_type;
        } limits[] = {
            [CRYSTAL_NUM_I8] = {"Int8", 8, 3, false},
            [CRYSTAL_NUM_U8] = {"UInt8", 8, 3, true},
            [CRYSTAL_NUM_I16] = {"Int16", 16, 5, false},
            [CRYSTAL_NUM_U16] = {"UInt16", 16, 5, true},
            [CRYSTAL_NUM_I32] = {"Int32", 32, 10, false},
            [CRYSTAL_NUM_U32] = {"UInt32", 32, 10, true},
            [CRYSTAL_NUM_I64] = {"Int64", 64, 19, false},
            [CRYSTAL_NUM_U64] = {"UInt64", 64, 20, true},
            [CRYSTAL_NUM_I128] = {"Int128", 128, 39, false},
            [CRYSTAL_NUM_U128] = {"UInt128", 128, 39, true},
        };
        if (result.kind >= sizeof(limits) / sizeof(*limits) || !limits[result.kind].type) return result;
        const bool unsigned_type = limits[result.kind].unsigned_type;
        result.negative_unsigned = unsigned_type && negative;
        if (result.negative_unsigned || !has_value || digits > limits[result.kind].digits ||
            (digits == limits[result.kind].digits &&
             !crystal_decimal_fits(text, size, unsigned_type, limits[result.kind].bits)))
            result.bounds_type = limits[result.kind].type;
        return result;
    }

    const char* bounds = negative ? "Int64" : "UInt64";
    if (!has_value) {
        result.bounds_type = bounds;
    } else if (digits <= 9 || (digits == 10 && crystal_decimal_fits(text, size, false, 32))) {
        result.kind = CRYSTAL_NUM_I32;
    } else if (digits <= 18 || (digits == 19 && crystal_decimal_fits(text, size, false, 64))) {
        result.kind = CRYSTAL_NUM_I64;
    } else if (!negative && (digits == 19 || (digits == 20 && crystal_decimal_fits(text, size, true, 64)))) {
        result.kind = CRYSTAL_NUM_U64;
        result.unsigned_warning = true;
    } else {
        result.bounds_type = bounds;
        if (digits < 39 || (digits == 39 && crystal_decimal_fits(text, size, false, 128))) {
            result.alternative = "i128";
        } else if (digits == 39 && crystal_decimal_fits(text, size, true, 128)) {
            result.bounds_type = "UInt64";
            result.alternative = "u128";
        }
    }
    return result;
}

bool crystal_number_normalize(const CrystalNumberBody* body, StrView raw, char sign, Str* value, int* digits) {
    *digits = body->digits;
    if (body->base == 10) {
        if (!body->underscores) {
            str_set(value, raw);
        } else {
            str_clear(value);
            str_reserve(value, raw.len);
            for (size_t i = 0; i < raw.len; ++i)
                if (raw.ptr[i] != '_') str_push(value, raw.ptr[i]);
        }
        return true;
    }

    char decimal[39];
    const size_t count = crystal_number_to_decimal(raw.ptr, raw.len, body->base, decimal);
    if (!count) return false;
    *digits = (int)count;
    str_clear(value);
    if (sign == '+' || sign == '-') str_push(value, sign);
    str_append_n(value, decimal, count);
    return true;
}
