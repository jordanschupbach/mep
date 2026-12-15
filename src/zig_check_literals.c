#include "zig_check_literals.h"

bool zig_check_is_primitive(StrView name) {
    static const char *const kNames[] = {
        "anyerror", "anyframe", "anyopaque", "bool", "c_int", "c_long", "c_longdouble", "c_longlong",
        "c_char", "c_short", "c_uint", "c_ulong", "c_ulonglong", "c_ushort", "comptime_float", "comptime_int",
        "f128", "f16", "f32", "f64", "f80", "false", "i16", "i32", "i64", "i128", "i8", "isize", "noreturn",
        "null", "true", "type", "u16", "u29", "u32", "u64", "u128", "u1", "u8", "undefined", "usize", "void",
    };
    for (size_t i = 0; i < sizeof kNames / sizeof *kNames; ++i)
        if (sv_eq_cstr(name, kNames[i])) return true;
    if (name.len < 2) return false;
    if (name.ptr[0] != 'i' && name.ptr[0] != 'u') return false;
    for (size_t i = 1; i < name.len; ++i)
        if (name.ptr[i] < '0' || name.ptr[i] > '9') return false;
    return true;
}

// Fixed-name primitive values/types (primitive_instrs).
bool zig_check_is_primitive_instruction(StrView name) {
    if (!zig_check_is_primitive(name)) return false;
    // isPrimitive also accepts every iN/uN; primitive_instrs only the named
    // ones, the others go through the integer path.
    if (name.len >= 2 && (name.ptr[0] == 'i' || name.ptr[0] == 'u') && name.ptr[1] >= '0' && name.ptr[1] <= '9') return false;
    return true;
}

ZigCheckPrimitiveUse zig_check_primitive_use(StrView name) {
    if (zig_check_is_primitive_instruction(name)) return ZIG_PRIMITIVE_VALID;
    if (name.len < 2 || (name.ptr[0] != 'i' && name.ptr[0] != 'u')) return ZIG_PRIMITIVE_NAME;
    if (name.len >= 3 && name.ptr[1] == '0') return ZIG_PRIMITIVE_LEADING_ZERO;
    if (!zig_check_is_primitive(name)) return ZIG_PRIMITIVE_NAME;
    uint32_t bits = 0;
    for (size_t i = 1; i < name.len; ++i) {
        bits = bits * 10 + (uint32_t)(name.ptr[i] - '0');
        if (bits > UINT16_MAX) return ZIG_PRIMITIVE_TOO_WIDE;
    }
    return ZIG_PRIMITIVE_VALID;
}

static void append_utf8(Str *out, uint32_t cp) {
    if (cp < 0x80) {
        str_push(out, (char)(cp));
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    }
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The bytes of a string literal token ("..."), escapes decoded.
Str zig_check_decode_string(StrView lit) {
    Str out = STR_INIT;
    if (lit.len < 2) return out;
    StrView bytes = sv_sub(lit, 1, lit.len - 2);
    for (size_t i = 0; i < bytes.len; ++i) {
        char c = bytes.ptr[i];
        if (c != '\\' || i + 1 >= bytes.len) {
            str_push(&out, c);
            continue;
        }
        char e = bytes.ptr[++i];
        switch (e) {
            case 'n': str_push(&out, '\n'); break;
            case 'r': str_push(&out, '\r'); break;
            case 't': str_push(&out, '\t'); break;
            case '\\': str_push(&out, '\\'); break;
            case '\'': str_push(&out, '\''); break;
            case '"': str_push(&out, '"'); break;
            case 'x':
                if (i + 2 < bytes.len && hex_value(bytes.ptr[i + 1]) >= 0 && hex_value(bytes.ptr[i + 2]) >= 0) {
                    str_push(&out, (char)(hex_value(bytes.ptr[i + 1]) * 16 + hex_value(bytes.ptr[i + 2])));
                    i += 2;
                }
                break;
            case 'u': {
                size_t j = i + 1;
                if (j < bytes.len && bytes.ptr[j] == '{') {
                    uint32_t cp = 0;
                    ++j;
                    while (j < bytes.len && bytes.ptr[j] != '}') {
                        int h = hex_value(bytes.ptr[j]);
                        if (h < 0) break;
                        cp = cp * 16 + (uint32_t)h;
                        ++j;
                    }
                    append_utf8(&out, cp);
                    i = j;
                }
                break;
            }
            default: str_push(&out, e); break;
        }
    }
    return out;
}

bool zig_check_identifiers_equal(StrView left, StrView right) {
    if (sv_eq(left, right)) return true;
    Str left_name = STR_INIT, right_name = STR_INIT;
    if (left.len && left.ptr[0] == '@') {
        left_name = zig_check_decode_string(sv_sub(left, 1, left.len - 1));
        left = str_view(&left_name);
    }
    if (right.len && right.ptr[0] == '@') {
        right_name = zig_check_decode_string(sv_sub(right, 1, right.len - 1));
        right = str_view(&right_name);
    }
    bool equal = sv_eq(left, right);
    str_free(&left_name);
    str_free(&right_name);
    return equal;
}

const char *zig_check_library_name_error(StrView literal) {
    Str value = zig_check_decode_string(literal);
    const char *error = NULL;
    if (!value.len) error = "library name cannot be empty";
    else if (sv_find(str_view(&value), sv_make("\0", 1), 0) != SV_NPOS)
        error = "library name cannot contain null bytes";
    str_free(&value);
    return error;
}

const char *zig_check_test_name_error(StrView literal) {
    Str value = zig_check_decode_string(literal);
    const char *error = NULL;
    if (!value.len) error = "empty test name must be omitted";
    else if (sv_find(str_view(&value), sv_make("\0", 1), 0) != SV_NPOS)
        error = "test name cannot contain null bytes";
    str_free(&value);
    return error;
}
