#include "json.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// --- Building and freeing ---------------------------------------------------------

void json_init(JsonValue *v) { memset(v, 0, sizeof *v); }

void json_free(JsonValue *v) {
    str_free(&v->string);
    for (size_t i = 0; i < v->len; i++) json_free(&v->items[i]);
    free(v->items);
    for (size_t i = 0; i < v->nmembers; i++) {
        str_free(&v->members[i].key);
        json_free(&v->members[i].value);
    }
    free(v->members);
    json_init(v);
}

void json_set_null(JsonValue *v) { json_free(v); }

// Builds a deep copy of `src` into the uninitialized-or-null `dst`.
static void json_copy_into(JsonValue *dst, const JsonValue *src) {
    json_init(dst);
    dst->type = src->type;
    dst->boolean = src->boolean;
    dst->number = src->number;
    if (src->type == JSON_STRING) dst->string = str_from(str_view(&src->string));
    if (src->len) {
        dst->items = (JsonValue *)xmalloc(src->len * sizeof *dst->items);
        dst->len = dst->cap = src->len;
        for (size_t i = 0; i < src->len; i++) json_copy_into(&dst->items[i], &src->items[i]);
    }
    if (src->nmembers) {
        dst->members = (JsonMember *)xmalloc(src->nmembers * sizeof *dst->members);
        dst->nmembers = dst->members_cap = src->nmembers;
        for (size_t i = 0; i < src->nmembers; i++) {
            dst->members[i].key = str_from(str_view(&src->members[i].key));
            json_copy_into(&dst->members[i].value, &src->members[i].value);
        }
    }
}

void json_copy(JsonValue *dst, const JsonValue *src) {
    if (dst == src) return;
    JsonValue tmp;
    json_copy_into(&tmp, src);
    json_free(dst);
    *dst = tmp;
}


void json_set_bool(JsonValue *v, bool b) {
    json_free(v);
    v->type = JSON_BOOL;
    v->boolean = b;
}

void json_set_number(JsonValue *v, double n) {
    json_free(v);
    v->type = JSON_NUMBER;
    v->number = n;
}

void json_set_string(JsonValue *v, StrView s) {
    Str copy = str_from(s);  // before freeing: `s` may view v's own string
    json_free(v);
    v->type = JSON_STRING;
    v->string = copy;
}

void json_set_array(JsonValue *v) {
    json_free(v);
    v->type = JSON_ARRAY;
}

void json_set_object(JsonValue *v) {
    json_free(v);
    v->type = JSON_OBJECT;
}

JsonValue *json_array_push(JsonValue *arr) {
    if (arr->type != JSON_ARRAY) json_set_array(arr);
    arr->items = (JsonValue *)array_grow_(arr->items, &arr->cap, arr->len + 1, sizeof *arr->items);
    JsonValue *slot = &arr->items[arr->len++];
    json_init(slot);
    return slot;
}

JsonValue *json_object_set(JsonValue *obj, StrView key) {
    if (obj->type != JSON_OBJECT) json_set_object(obj);
    for (size_t i = 0; i < obj->nmembers; i++)
        if (sv_eq(str_view(&obj->members[i].key), key)) return &obj->members[i].value;
    obj->members = (JsonMember *)array_grow_(obj->members, &obj->members_cap, obj->nmembers + 1, sizeof *obj->members);
    JsonMember *m = &obj->members[obj->nmembers++];
    m->key = str_from(key);
    json_init(&m->value);
    return &m->value;
}

void json_object_append(JsonValue *obj, StrView key, JsonValue *value) {
    if (obj->type != JSON_OBJECT) json_set_object(obj);
    obj->members = (JsonMember *)array_grow_(obj->members, &obj->members_cap, obj->nmembers + 1, sizeof *obj->members);
    JsonMember *m = &obj->members[obj->nmembers++];
    m->key = str_from(key);
    m->value = *value;
    json_init(value);
}

const JsonValue *json_object_get(const JsonValue *obj, StrView key) {
    if (obj->type != JSON_OBJECT) return NULL;
    for (size_t i = 0; i < obj->nmembers; i++)
        if (sv_eq(str_view(&obj->members[i].key), key)) return &obj->members[i].value;
    return NULL;
}

size_t json_size(const JsonValue *v) {
    return v->type == JSON_ARRAY ? v->len : v->type == JSON_OBJECT ? v->nmembers : 0;
}

// --- Numbers ---------------------------------------------------------------------------

// The shortest decimal that reads back as exactly `x`, laid out the way
// C++17's std::to_chars(double) does with no format argument: fixed or
// scientific, whichever is shorter, fixed on a tie; scientific as printf's
// %e would print those digits (at least two exponent digits, no point
// after a lone digit). The C++ this replaces wrote non-integers that way,
// and what lands in a state file or on the wire must not change.
static void format_shortest(Str *out, double x) {
    char buf[64];
    int precision = 0;
    for (; precision < 17; precision++) {
        snprintf(buf, sizeof buf, "%.*e", precision, x);
        if (strtod(buf, NULL) == x) break;
    }
    if (precision == 17) snprintf(buf, sizeof buf, "%.*e", precision, x);
    // buf is "[-]d[.ddd]e[+-]XX": split it into sign, digits and exponent.
    const char *p = buf;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        p++;
    }
    char digits[32];
    int nd = 0;
    while (*p && *p != 'e') {
        if (*p != '.') digits[nd++] = *p;
        p++;
    }
    digits[nd] = '\0';
    const int exp10 = atoi(p + 1);  // value = 0.d1d2..dn * 10^(exp10+1), i.e. d1.d2..dn * 10^exp10

    Str sci = STR_INIT;
    if (neg) str_push(&sci, '-');
    str_push(&sci, digits[0]);
    if (nd > 1) {
        str_push(&sci, '.');
        str_append_n(&sci, digits + 1, (size_t)(nd - 1));
    }
    str_appendf(&sci, "e%c%02d", exp10 < 0 ? '-' : '+', exp10 < 0 ? -exp10 : exp10);

    Str fixed = STR_INIT;
    if (neg) str_push(&fixed, '-');
    const int point = exp10 + 1;  // digits before the decimal point
    if (point <= 0) {
        str_append(&fixed, SV_LIT("0."));
        for (int i = 0; i < -point; i++) str_push(&fixed, '0');
        str_append_n(&fixed, digits, (size_t)nd);
    } else if (point >= nd) {
        // No fraction digits, so `x` is an integer, and to_chars writes
        // the integer exactly (12345678901234567168, not the shortest
        // digits padded out with zeros). The length is the same either way.
        str_appendf(&fixed, "%.0f", neg ? -x : x);
    } else {
        str_append_n(&fixed, digits, (size_t)point);
        str_push(&fixed, '.');
        str_append_n(&fixed, digits + point, (size_t)(nd - point));
    }

    str_append(out, fixed.len <= sci.len ? str_view(&fixed) : str_view(&sci));
    str_free(&fixed);
    str_free(&sci);
}

void json_format_number(Str *out, double x) {
    if (fabs(x) < 1e15 && x == (double)(long long)x) {
        str_appendf(out, "%lld", (long long)x);
    } else if (!isfinite(x)) {
        str_append(out, SV_LIT("null"));
    } else {
        format_shortest(out, x);
    }
}

// --- Serializing -------------------------------------------------------------------------

static void dump_string(Str *out, StrView s) {
    str_push(out, '"');
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char c = (unsigned char)s.ptr[i];
        switch (c) {
        case '"': str_append(out, SV_LIT("\\\"")); break;
        case '\\': str_append(out, SV_LIT("\\\\")); break;
        case '\n': str_append(out, SV_LIT("\\n")); break;
        case '\r': str_append(out, SV_LIT("\\r")); break;
        case '\t': str_append(out, SV_LIT("\\t")); break;
        default:
            if (c < 0x20) str_appendf(out, "\\u%04x", c);
            else str_push(out, (char)c);
        }
    }
    str_push(out, '"');
}

void json_dump(Str *out, const JsonValue *v) {
    switch (v->type) {
    case JSON_NULL: str_append(out, SV_LIT("null")); break;
    case JSON_BOOL: str_append(out, v->boolean ? SV_LIT("true") : SV_LIT("false")); break;
    case JSON_NUMBER: json_format_number(out, v->number); break;
    case JSON_STRING: dump_string(out, str_view(&v->string)); break;
    case JSON_ARRAY:
        str_push(out, '[');
        for (size_t i = 0; i < v->len; i++) {
            if (i > 0) str_push(out, ',');
            json_dump(out, &v->items[i]);
        }
        str_push(out, ']');
        break;
    case JSON_OBJECT:
        str_push(out, '{');
        for (size_t i = 0; i < v->nmembers; i++) {
            if (i > 0) str_push(out, ',');
            dump_string(out, str_view(&v->members[i].key));
            str_push(out, ':');
            json_dump(out, &v->members[i].value);
        }
        str_push(out, '}');
        break;
    }
}

// --- Parsing -----------------------------------------------------------------------------

typedef struct Parser {
    StrView s;
    size_t pos;
} Parser;

static bool parse_value(Parser *p, JsonValue *out);

static void skip_ws(Parser *p) {
    while (p->pos < p->s.len) {
        const char c = p->s.ptr[p->pos];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        p->pos++;
    }
}

static bool at_word(const Parser *p, const char *word) {
    return sv_starts_with(sv_tail(p->s, p->pos), sv_from_cstr(word));
}

// strtoul(base 16) of the (up to) four characters at `at`, as the C++ did
// with strtoul(s.substr(at, 4).c_str(), nullptr, 16) -- same function on
// the same bytes, so its leniency (leading blanks, a sign, a "0x", digits
// up to the first non-hex) is kept exactly.
static unsigned int hex4(StrView s, size_t at) {
    char buf[5];
    const StrView part = sv_sub(s, at, 4);
    memcpy(buf, part.ptr, part.len);
    buf[part.len] = '\0';
    return (unsigned int)strtoul(buf, NULL, 16);
}

static bool parse_string(Parser *p, Str *out) {
    const StrView s = p->s;
    if (p->pos >= s.len || s.ptr[p->pos] != '"') return false;
    p->pos++;
    Str result = STR_INIT;
    while (p->pos < s.len && s.ptr[p->pos] != '"') {
        const char c = s.ptr[p->pos];
        if (c != '\\') {
            // Copy the run up to the next quote or backslash in one go.
            size_t end = p->pos;
            while (end < s.len && s.ptr[end] != '"' && s.ptr[end] != '\\') end++;
            str_append_n(&result, s.ptr + p->pos, end - p->pos);
            p->pos = end;
            continue;
        }
        p->pos++;
        if (p->pos >= s.len) {
            str_free(&result);
            return false;
        }
        switch (s.ptr[p->pos]) {
        case '"': str_push(&result, '"'); break;
        case '\\': str_push(&result, '\\'); break;
        case '/': str_push(&result, '/'); break;
        case 'n': str_push(&result, '\n'); break;
        case 't': str_push(&result, '\t'); break;
        case 'r': str_push(&result, '\r'); break;
        case 'b': str_push(&result, '\b'); break;
        case 'f': str_push(&result, '\f'); break;
        case 'u': {
            if (p->pos + 4 >= s.len) {
                str_free(&result);
                return false;
            }
            unsigned int cp = hex4(s, p->pos + 1);
            size_t next_pos = p->pos + 5;
            if (cp >= 0xD800 && cp <= 0xDBFF && next_pos + 5 < s.len && s.ptr[next_pos] == '\\' &&
                s.ptr[next_pos + 1] == 'u') {
                const unsigned int lo = hex4(s, next_pos + 2);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + (cp - 0xD800) * 0x400 + (lo - 0xDC00);
                    next_pos += 6;
                }
            }
            p->pos = next_pos - 1;  // the pos++ after this switch brings it to next_pos
            // Encoded the way the C++ did: no surrogate or range check (a
            // lone surrogate becomes its 3-byte form), unlike utf8_encode.
            if (cp < 0x80) {
                str_push(&result, (char)cp);
            } else if (cp < 0x800) {
                str_push(&result, (char)(0xC0 | (cp >> 6)));
                str_push(&result, (char)(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                str_push(&result, (char)(0xE0 | (cp >> 12)));
                str_push(&result, (char)(0x80 | ((cp >> 6) & 0x3F)));
                str_push(&result, (char)(0x80 | (cp & 0x3F)));
            } else {
                str_push(&result, (char)(0xF0 | (cp >> 18)));
                str_push(&result, (char)(0x80 | ((cp >> 12) & 0x3F)));
                str_push(&result, (char)(0x80 | ((cp >> 6) & 0x3F)));
                str_push(&result, (char)(0x80 | (cp & 0x3F)));
            }
            break;
        }
        default: str_free(&result); return false;
        }
        p->pos++;
    }
    if (p->pos >= s.len) {
        str_free(&result);
        return false;
    }
    p->pos++;  // consume closing '"'
    str_free(out);
    *out = result;
    return true;
}

static bool parse_number(Parser *p, JsonValue *out) {
    const StrView s = p->s;
    const size_t start = p->pos;
    if (p->pos < s.len && s.ptr[p->pos] == '-') p->pos++;
    if (p->pos >= s.len || !isdigit((unsigned char)s.ptr[p->pos])) return false;
    while (p->pos < s.len && isdigit((unsigned char)s.ptr[p->pos])) p->pos++;
    if (p->pos < s.len && s.ptr[p->pos] == '.') {
        p->pos++;
        while (p->pos < s.len && isdigit((unsigned char)s.ptr[p->pos])) p->pos++;
    }
    if (p->pos < s.len && (s.ptr[p->pos] == 'e' || s.ptr[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < s.len && (s.ptr[p->pos] == '+' || s.ptr[p->pos] == '-')) p->pos++;
        while (p->pos < s.len && isdigit((unsigned char)s.ptr[p->pos])) p->pos++;
    }
    // strtod over exactly that span, as the C++ did with substr().
    char small[64];
    const size_t n = p->pos - start;
    char *text = n < sizeof small ? small : (char *)malloc(n + 1);
    memcpy(text, s.ptr + start, n);
    text[n] = '\0';
    const double val = strtod(text, NULL);
    if (text != small) free(text);
    json_set_number(out, val);
    return true;
}

static bool parse_object(Parser *p, JsonValue *out) {
    p->pos++;  // consume '{'
    JsonValue obj;
    json_init(&obj);
    obj.type = JSON_OBJECT;
    skip_ws(p);
    if (p->pos < p->s.len && p->s.ptr[p->pos] == '}') {
        p->pos++;
        json_free(out);
        *out = obj;
        return true;
    }
    for (;;) {
        skip_ws(p);
        if (p->pos >= p->s.len || p->s.ptr[p->pos] != '"') goto fail;
        Str key = STR_INIT;
        if (!parse_string(p, &key)) goto fail;
        skip_ws(p);
        if (p->pos >= p->s.len || p->s.ptr[p->pos] != ':') {
            str_free(&key);
            goto fail;
        }
        p->pos++;
        JsonValue val;
        json_init(&val);
        if (!parse_value(p, &val)) {
            str_free(&key);
            json_free(&val);
            goto fail;
        }
        // Appended, not json_object_set: a duplicate key is kept as a
        // second member, as the C++ (emplace_back) kept it.
        json_object_append(&obj, str_view(&key), &val);
        str_free(&key);
        skip_ws(p);
        if (p->pos >= p->s.len) goto fail;
        if (p->s.ptr[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s.ptr[p->pos] == '}') {
            p->pos++;
            break;
        }
        goto fail;
    }
    json_free(out);
    *out = obj;
    return true;
fail:
    json_free(&obj);
    return false;
}

static bool parse_array(Parser *p, JsonValue *out) {
    p->pos++;  // consume '['
    JsonValue arr;
    json_init(&arr);
    arr.type = JSON_ARRAY;
    skip_ws(p);
    if (p->pos < p->s.len && p->s.ptr[p->pos] == ']') {
        p->pos++;
        json_free(out);
        *out = arr;
        return true;
    }
    for (;;) {
        JsonValue *slot = json_array_push(&arr);
        if (!parse_value(p, slot)) goto fail;
        skip_ws(p);
        if (p->pos >= p->s.len) goto fail;
        if (p->s.ptr[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s.ptr[p->pos] == ']') {
            p->pos++;
            break;
        }
        goto fail;
    }
    json_free(out);
    *out = arr;
    return true;
fail:
    json_free(&arr);
    return false;
}

static bool parse_value(Parser *p, JsonValue *out) {
    skip_ws(p);
    if (p->pos >= p->s.len) return false;
    const char c = p->s.ptr[p->pos];
    if (c == '{') return parse_object(p, out);
    if (c == '[') return parse_array(p, out);
    if (c == '"') {
        Str str = STR_INIT;
        if (!parse_string(p, &str)) return false;
        json_free(out);
        out->type = JSON_STRING;
        out->string = str;
        return true;
    }
    if (at_word(p, "true")) {
        p->pos += 4;
        json_set_bool(out, true);
        return true;
    }
    if (at_word(p, "false")) {
        p->pos += 5;
        json_set_bool(out, false);
        return true;
    }
    if (at_word(p, "null")) {
        p->pos += 4;
        json_set_null(out);
        return true;
    }
    return parse_number(p, out);
}

bool json_parse(StrView text, JsonValue *out) {
    Parser p = {text, 0};
    skip_ws(&p);
    JsonValue result;
    json_init(&result);
    if (!parse_value(&p, &result)) {
        json_free(&result);
        return false;
    }
    json_free(out);
    *out = result;
    return true;
}
