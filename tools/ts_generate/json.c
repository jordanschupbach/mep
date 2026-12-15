#include "json_c.h"

typedef struct Parser {
    StrView input;
    size_t pos;
    Str *error;
} Parser;

void ts_json_free(TsJson *value) {
    str_free(&value->number);
    str_free(&value->string);
    for (size_t i = 0; i < value->array.len; ++i) ts_json_free(&value->array.items[i]);
    for (size_t i = 0; i < value->object.len; ++i) {
        TsJsonMember *member = &value->object.items[i];
        str_free(&member->key);
        ts_json_free(&member->value);
    }
    array_free(&value->array);
    array_free(&value->object);
    *value = (TsJson)TS_JSON_INIT;
}

const TsJson *ts_json_get(const TsJson *object, StrView key) {
    if (!object || object->kind != TS_JSON_OBJECT) return NULL;
    for (size_t i = object->object.len; i > 0; --i) {
        const TsJsonMember *member = &object->object.items[i - 1];
        if (sv_eq(str_view(&member->key), key)) return &member->value;
    }
    return NULL;
}

TsJson *ts_json_array_push(TsJson *array) {
    return array_push_zeroed(&array->array, 1);
}

TsJson *ts_json_object_append(TsJson *object, StrView key) {
    TsJsonMember *member = array_push_zeroed(&object->object, 1);
    member->key = str_from(key);
    return &member->value;
}

static void skip_space(Parser *parser) {
    while (parser->pos < parser->input.len) {
        const char c = parser->input.ptr[parser->pos];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        ++parser->pos;
    }
}

static bool fail(Parser *parser, const char *message) {
    str_appendf(parser->error, "%s at byte %zu", message, parser->pos);
    return false;
}

static bool take(Parser *parser, char expected) {
    if (parser->pos == parser->input.len || parser->input.ptr[parser->pos] != expected) return false;
    ++parser->pos;
    return true;
}

static bool hex4(Parser *parser, uint32_t *out) {
    if (parser->input.len - parser->pos < 4) return fail(parser, "truncated \\u escape");
    *out = 0;
    for (int i = 0; i < 4; ++i) {
        const char c = parser->input.ptr[parser->pos++];
        *out <<= 4;
        if (c >= '0' && c <= '9') *out |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') *out |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') *out |= (uint32_t)(c - 'A' + 10);
        else return fail(parser, "bad \\u escape");
    }
    return true;
}

static bool unicode_escape(Parser *parser, Str *out) {
    uint32_t cp;
    if (!hex4(parser, &cp)) return false;
    if (cp >= 0xd800u && cp < 0xdc00u && sv_starts_with(sv_tail(parser->input, parser->pos), SV_LIT("\\u"))) {
        const size_t saved = parser->pos;
        parser->pos += 2;
        uint32_t low;
        if (!hex4(parser, &low)) return false;
        if (low >= 0xdc00u && low < 0xe000u) {
            str_push_codepoint(out, 0x10000u + ((cp - 0xd800u) << 10) + (low - 0xdc00u));
            return true;
        }
        parser->pos = saved;
    }
    if (cp >= 0xd800u && cp < 0xe000u) return fail(parser, "lone surrogate in string");
    str_push_codepoint(out, cp);
    return true;
}

static bool parse_string(Parser *parser, Str *out) {
    while (parser->pos < parser->input.len) {
        const char c = parser->input.ptr[parser->pos++];
        if (c == '"') return true;
        if (c != '\\') {
            str_push(out, c);
            continue;
        }
        if (parser->pos == parser->input.len) return fail(parser, "unterminated escape");
        const char escape = parser->input.ptr[parser->pos++];
        switch (escape) {
            case '"': case '\\': case '/': str_push(out, escape); break;
            case 'b': str_push(out, '\b'); break;
            case 'f': str_push(out, '\f'); break;
            case 'n': str_push(out, '\n'); break;
            case 'r': str_push(out, '\r'); break;
            case 't': str_push(out, '\t'); break;
            case 'u':
                if (!unicode_escape(parser, out)) return false;
                break;
            default: return fail(parser, "bad escape");
        }
    }
    return fail(parser, "unterminated string");
}

static bool parse_value(Parser *parser, TsJson *out);

static void set_member(TsJson *out, TsJsonMember member) {
    // A repeated key replaces its value at the key's original position.
    for (size_t i = 0; i < out->object.len; ++i) {
        TsJsonMember *previous = &out->object.items[i];
        if (sv_eq(str_view(&previous->key), str_view(&member.key))) {
            str_free(&member.key);
            ts_json_free(&previous->value);
            previous->value = member.value;
            return;
        }
    }
    array_push(&out->object, member);
}

static bool parse_object(Parser *parser, TsJson *out) {
    out->kind = TS_JSON_OBJECT;
    skip_space(parser);
    if (take(parser, '}')) return true;
    for (;;) {
        skip_space(parser);
        if (!take(parser, '"')) return fail(parser, "expected key");
        TsJsonMember member = {0};
        bool ok = parse_string(parser, &member.key);
        if (ok) {
            skip_space(parser);
            if (!take(parser, ':')) ok = fail(parser, "expected ':'");
            else ok = parse_value(parser, &member.value);
        }
        if (!ok) {
            str_free(&member.key);
            ts_json_free(&member.value);
            return false;
        }
        set_member(out, member);
        skip_space(parser);
        if (take(parser, '}')) return true;
        if (!take(parser, ',')) return fail(parser, "expected ',' or '}'");
    }
}

static bool parse_array(Parser *parser, TsJson *out) {
    out->kind = TS_JSON_ARRAY;
    skip_space(parser);
    if (take(parser, ']')) return true;
    for (;;) {
        TsJson *item = ts_json_array_push(out);
        if (!parse_value(parser, item)) return false;
        skip_space(parser);
        if (take(parser, ']')) return true;
        if (!take(parser, ',')) return fail(parser, "expected ',' or ']'");
    }
}

static bool literal(Parser *parser, StrView value) {
    if (!sv_starts_with(sv_tail(parser->input, parser->pos), value)) return false;
    parser->pos += value.len;
    return true;
}

static bool number_char(char c) {
    return (c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-';
}

static bool parse_value(Parser *parser, TsJson *out) {
    skip_space(parser);
    if (parser->pos == parser->input.len) return fail(parser, "unexpected end of input");
    if (take(parser, '{')) return parse_object(parser, out);
    if (take(parser, '[')) return parse_array(parser, out);
    if (take(parser, '"')) {
        out->kind = TS_JSON_STRING;
        return parse_string(parser, &out->string);
    }
    if (literal(parser, SV_LIT("true"))) {
        out->kind = TS_JSON_BOOL;
        out->boolean = true;
        return true;
    }
    if (literal(parser, SV_LIT("false"))) {
        out->kind = TS_JSON_BOOL;
        return true;
    }
    if (literal(parser, SV_LIT("null"))) return true;
    const size_t start = parser->pos;
    const char first = parser->input.ptr[start];
    if (first != '-' && (first < '0' || first > '9')) return fail(parser, "unexpected character");
    ++parser->pos;
    while (parser->pos < parser->input.len && number_char(parser->input.ptr[parser->pos])) ++parser->pos;
    out->kind = TS_JSON_NUMBER;
    str_set(&out->number, sv_sub(parser->input, start, parser->pos - start));
    return true;
}

bool ts_json_parse(StrView input, TsJson *out, Str *error) {
    str_clear(error);
    Parser parser = {input, 0, error};
    TsJson parsed = TS_JSON_INIT;
    bool ok = parse_value(&parser, &parsed);
    if (ok) {
        skip_space(&parser);
        if (parser.pos != input.len) ok = fail(&parser, "trailing characters");
    }
    if (ok) {
        ts_json_free(out);
        *out = parsed;
    } else {
        ts_json_free(&parsed);
    }
    return ok;
}

static void escape_string(Str *out, StrView text) {
    str_push(out, '"');
    for (size_t i = 0; i < text.len; ++i) {
        const unsigned char ch = (unsigned char)text.ptr[i];
        switch (ch) {
            case '"': str_append_cstr(out, "\\\""); break;
            case '\\': str_append_cstr(out, "\\\\"); break;
            case '\b': str_append_cstr(out, "\\b"); break;
            case '\f': str_append_cstr(out, "\\f"); break;
            case '\n': str_append_cstr(out, "\\n"); break;
            case '\r': str_append_cstr(out, "\\r"); break;
            case '\t': str_append_cstr(out, "\\t"); break;
            default:
                if (ch < 0x20) str_appendf(out, "\\u%04x", (unsigned)ch);
                else str_push(out, (char)ch);
        }
    }
    str_push(out, '"');
}

static void indent(Str *out, size_t level) {
    for (size_t i = 0; i < level; ++i) str_append_cstr(out, "  ");
}

static void pretty(Str *out, const TsJson *value, size_t level) {
    switch (value->kind) {
        case TS_JSON_NULL: str_append_cstr(out, "null"); break;
        case TS_JSON_BOOL: str_append_cstr(out, value->boolean ? "true" : "false"); break;
        case TS_JSON_NUMBER: str_append(out, str_view(&value->number)); break;
        case TS_JSON_STRING: escape_string(out, str_view(&value->string)); break;
        case TS_JSON_ARRAY:
        case TS_JSON_OBJECT: {
            const bool object = value->kind == TS_JSON_OBJECT;
            const size_t count = object ? value->object.len : value->array.len;
            str_push(out, object ? '{' : '[');
            for (size_t i = 0; i < count; ++i) {
                if (i) str_push(out, ',');
                str_push(out, '\n');
                indent(out, level + 1);
                if (object) {
                    const TsJsonMember *member = &value->object.items[i];
                    escape_string(out, str_view(&member->key));
                    str_append_cstr(out, ": ");
                    pretty(out, &member->value, level + 1);
                } else {
                    pretty(out, &value->array.items[i], level + 1);
                }
            }
            if (count) {
                str_push(out, '\n');
                indent(out, level);
            }
            str_push(out, object ? '}' : ']');
            break;
        }
    }
}

void ts_json_pretty(Str *out, const TsJson *value) { pretty(out, value, 0); }
