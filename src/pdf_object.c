#include "pdf_object.h"

#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"

// --- the value type ----------------------------------------------------------

void pdf_obj_init(PdfObj *o) {
    const PdfObj zero = PDF_OBJ_INIT;
    *o = zero;
}

void pdf_obj_free(PdfObj *o) {
    str_free(&o->str_val);
    for (size_t i = 0; i < o->array_val.len; ++i) pdf_obj_free(&o->array_val.items[i]);
    array_free(&o->array_val);
    for (size_t i = 0; i < o->dict_val.len; ++i) {
        str_free(&o->dict_val.items[i].key);
        pdf_obj_free(&o->dict_val.items[i].value);
    }
    array_free(&o->dict_val);
    pdf_obj_init(o);
}

void pdf_obj_copy(PdfObj *dst, const PdfObj *src) {
    if (dst == src) return;
    PdfObj out = PDF_OBJ_INIT;
    out.type = src->type;
    out.bool_val = src->bool_val;
    out.int_val = src->int_val;
    out.real_val = src->real_val;
    if (src->str_val.len > 0) out.str_val = str_from(str_view(&src->str_val));
    if (src->array_val.len > 0) {
        array_reserve(&out.array_val, src->array_val.len);
        for (size_t i = 0; i < src->array_val.len; ++i) {
            pdf_obj_init(&out.array_val.items[i]);
            pdf_obj_copy(&out.array_val.items[i], &src->array_val.items[i]);
        }
        out.array_val.len = src->array_val.len;
    }
    if (src->dict_val.len > 0) {
        array_reserve(&out.dict_val, src->dict_val.len);
        for (size_t i = 0; i < src->dict_val.len; ++i) {
            PdfDictEntry *e = &out.dict_val.items[i];
            e->key = str_from(str_view(&src->dict_val.items[i].key));
            pdf_obj_init(&e->value);
            pdf_obj_copy(&e->value, &src->dict_val.items[i].value);
        }
        out.dict_val.len = src->dict_val.len;
    }
    out.ref_val = src->ref_val;
    pdf_obj_free(dst);
    *dst = out;
}

void pdf_obj_move(PdfObj *dst, PdfObj *src) {
    if (dst == src) return;
    PdfObj tmp = *src;
    pdf_obj_init(src);
    pdf_obj_free(dst);
    *dst = tmp;
}

double pdf_obj_as_double(const PdfObj *o, double def) {
    if (o->type == PDF_INT) return (double)o->int_val;
    if (o->type == PDF_REAL) return o->real_val;
    return def;
}

long long pdf_obj_as_int(const PdfObj *o, long long def) {
    if (o->type == PDF_INT) return o->int_val;
    if (o->type == PDF_REAL) {
        // A Real outside long long's range (1e400 parses as inf) has no
        // truncation; give it LLONG_MIN, what the conversion produced on
        // x86-64, rather than undefined behaviour.
        if (!(o->real_val >= -9223372036854775808.0 && o->real_val < 9223372036854775808.0)) return LLONG_MIN;
        return (long long)o->real_val;
    }
    return def;
}

StrView pdf_obj_as_sv(const PdfObj *o, StrView def) {
    if (o->type == PDF_NAME || o->type == PDF_STRING) return str_view(&o->str_val);
    return def;
}

bool pdf_obj_text_is(const PdfObj *o, const char *text) {
    return (o->type == PDF_NAME || o->type == PDF_STRING) && sv_eq_cstr(str_view(&o->str_val), text);
}

// The index of the first entry whose key is not less than `key`.
static size_t dict_lower_bound(const PdfDict *d, StrView key) {
    size_t lo = 0, hi = d->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(str_view(&d->items[mid].key), key) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

const PdfObj *pdf_obj_find_sv(const PdfObj *o, StrView key) {
    if (o->type != PDF_DICT) return NULL;
    size_t i = dict_lower_bound(&o->dict_val, key);
    if (i < o->dict_val.len && sv_eq(str_view(&o->dict_val.items[i].key), key)) return &o->dict_val.items[i].value;
    return NULL;
}

const PdfObj *pdf_obj_find(const PdfObj *o, const char *key) { return pdf_obj_find_sv(o, sv_from_cstr(key)); }

PdfObj *pdf_dict_put(PdfObj *o, StrView key) {
    PdfDict *d = &o->dict_val;
    size_t i = dict_lower_bound(d, key);
    if (i < d->len && sv_eq(str_view(&d->items[i].key), key)) return &d->items[i].value;
    PdfDictEntry e;
    e.key = str_from(key);
    pdf_obj_init(&e.value);
    array_insert(d, i, e);
    return &d->items[i].value;
}

bool pdf_dict_emplace(PdfObj *o, StrView key, const PdfObj *value) {
    PdfDict *d = &o->dict_val;
    size_t i = dict_lower_bound(d, key);
    if (i < d->len && sv_eq(str_view(&d->items[i].key), key)) return false;
    PdfDictEntry e;
    e.key = str_from(key);
    pdf_obj_init(&e.value);
    pdf_obj_copy(&e.value, value);
    array_insert(d, i, e);
    return true;
}

bool pdf_dict_erase(PdfObj *o, StrView key) {
    PdfDict *d = &o->dict_val;
    size_t i = dict_lower_bound(d, key);
    if (i >= d->len || !sv_eq(str_view(&d->items[i].key), key)) return false;
    str_free(&d->items[i].key);
    pdf_obj_free(&d->items[i].value);
    array_remove(d, i);
    return true;
}

void pdf_array_push(PdfObj *o, PdfObj *value) {
    array_push(&o->array_val, *value);
    pdf_obj_init(value);
}

// --- the parser --------------------------------------------------------------

static bool is_whitespace(unsigned char c) {
    return c == 0x00 || c == 0x09 || c == 0x0A || c == 0x0C || c == 0x0D || c == 0x20;
}

static bool is_delimiter(unsigned char c) {
    switch (c) {
        case '(':
        case ')':
        case '<':
        case '>':
        case '[':
        case ']':
        case '{':
        case '}':
        case '/':
        case '%':
            return true;
        default:
            return false;
    }
}

static bool is_regular(unsigned char c) { return !is_whitespace(c) && !is_delimiter(c); }

static unsigned char peek_byte(const unsigned char *data, size_t len, size_t pos) {
    return pos < len ? data[pos] : 0;
}

// Matches a literal ASCII keyword (e.g. "obj", "true") at data[pos],
// requiring it not be immediately followed by another regular byte (so
// "trueish" doesn't match "true") -- does NOT skip leading whitespace.
static bool match_keyword(const unsigned char *data, size_t len, size_t pos, const char *keyword) {
    size_t klen = strlen(keyword);
    if (pos + klen > len) return false;
    for (size_t i = 0; i < klen; ++i) {
        if (data[pos + i] != (unsigned char)keyword[i]) return false;
    }
    if (pos + klen < len && is_regular(data[pos + klen])) return false;
    return true;
}

static int hex_digit_value(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decodes a `(...)`-delimited literal string starting at data[*pos]
// (pointing at the opening '('), handling balanced nested parens,
// backslash escapes (\n \r \t \b \f \( \) \\, a backslash-newline line
// continuation that contributes no character, and up to 3-digit octal
// \ddd), and bare CR/CR-LF normalized to LF per spec 7.3.4.2. Advances
// *pos past the closing ')'.
static bool parse_literal_string(const unsigned char *data, size_t len, size_t *pos_io, Str *out) {
    size_t pos = *pos_io;
    if (peek_byte(data, len, pos) != '(') return false;
    ++pos;
    int depth = 1;
    str_clear(out);
    while (pos < len) {
        unsigned char c = data[pos];
        if (c == '\\') {
            ++pos;
            if (pos >= len) break;
            unsigned char e = data[pos];
            switch (e) {
                case 'n':
                    str_push(out, '\n');
                    ++pos;
                    break;
                case 'r':
                    str_push(out, '\r');
                    ++pos;
                    break;
                case 't':
                    str_push(out, '\t');
                    ++pos;
                    break;
                case 'b':
                    str_push(out, '\b');
                    ++pos;
                    break;
                case 'f':
                    str_push(out, '\f');
                    ++pos;
                    break;
                case '(':
                case ')':
                case '\\':
                    str_push(out, (char)e);
                    ++pos;
                    break;
                case '\r':
                    // Backslash-newline line continuation: contributes nothing.
                    ++pos;
                    if (pos < len && data[pos] == '\n') ++pos;
                    break;
                case '\n':
                    ++pos;
                    break;
                default:
                    if (e >= '0' && e <= '7') {
                        int value = 0;
                        int digits = 0;
                        while (digits < 3 && pos < len && data[pos] >= '0' && data[pos] <= '7') {
                            value = value * 8 + (data[pos] - '0');
                            ++pos;
                            ++digits;
                        }
                        str_push(out, (char)(value & 0xFF));
                    } else {
                        // Unknown escape: per spec, the backslash is ignored and
                        // the following char is literal.
                        str_push(out, (char)e);
                        ++pos;
                    }
                    break;
            }
        } else if (c == '(') {
            ++depth;
            str_push(out, '(');
            ++pos;
        } else if (c == ')') {
            --depth;
            ++pos;
            if (depth == 0) {
                *pos_io = pos;
                return true;
            }
            str_push(out, ')');
        } else if (c == '\r') {
            str_push(out, '\n');
            ++pos;
            if (pos < len && data[pos] == '\n') ++pos;
        } else {
            str_push(out, (char)c);
            ++pos;
        }
    }
    *pos_io = pos;
    return true;  // unterminated string: tolerate, return what we have (matches this codebase's lenient-parse convention)
}

// Decodes a `<...>`-delimited hex string starting at data[*pos]
// (pointing at the opening '<' -- caller must have already ruled out
// "<<"). Ignores interior whitespace; an odd trailing digit is padded
// with an implicit trailing 0 per spec 7.3.4.3.
static bool parse_hex_string(const unsigned char *data, size_t len, size_t *pos_io, Str *out) {
    size_t pos = *pos_io;
    if (peek_byte(data, len, pos) != '<') return false;
    ++pos;
    str_clear(out);
    int hi = -1;
    while (pos < len && data[pos] != '>') {
        int v = hex_digit_value(data[pos]);
        ++pos;
        if (v < 0) continue;  // skip whitespace/garbage inside the hex string
        if (hi < 0) {
            hi = v;
        } else {
            str_push(out, (char)((hi << 4) | v));
            hi = -1;
        }
    }
    if (hi >= 0) str_push(out, (char)(hi << 4));
    if (pos < len && data[pos] == '>') ++pos;
    *pos_io = pos;
    return true;
}

// Decodes a `/Name` starting at data[*pos] (pointing at the '/'),
// resolving #xx hex escapes per spec 7.3.5. Advances *pos past the last
// regular-character byte of the name.
static bool parse_name(const unsigned char *data, size_t len, size_t *pos_io, Str *out) {
    size_t pos = *pos_io;
    if (peek_byte(data, len, pos) != '/') return false;
    ++pos;
    str_clear(out);
    while (pos < len && is_regular(data[pos])) {
        if (data[pos] == '#' && pos + 2 < len) {
            int hi = hex_digit_value(data[pos + 1]);
            int lo = hex_digit_value(data[pos + 2]);
            if (hi >= 0 && lo >= 0) {
                str_push(out, (char)((hi << 4) | lo));
                pos += 3;
                continue;
            }
        }
        str_push(out, (char)data[pos]);
        ++pos;
    }
    *pos_io = pos;
    return true;
}

// Parses a numeric token (optional sign, digits, optional '.', digits --
// PDF's own real-number grammar has no exponent, but a handful of
// nonconforming producers emit one anyway; tolerated here rather than
// stopping short and misparsing the rest as a separate token). Returns
// false if data[*pos] can't start a number. Sets only `type` and the
// number field of `*out`.
static bool parse_number_token(const unsigned char *data, size_t len, size_t *pos_io, PdfObj *out) {
    size_t pos = *pos_io;
    size_t start = pos;
    if (pos < len && (data[pos] == '+' || data[pos] == '-')) ++pos;
    bool any_digit = false;
    bool is_real = false;
    while (pos < len && isdigit(data[pos])) {
        ++pos;
        any_digit = true;
    }
    if (pos < len && data[pos] == '.') {
        is_real = true;
        ++pos;
        while (pos < len && isdigit(data[pos])) {
            ++pos;
            any_digit = true;
        }
    }
    if (pos < len && (data[pos] == 'e' || data[pos] == 'E')) {
        size_t save = pos;
        size_t p = pos + 1;
        if (p < len && (data[p] == '+' || data[p] == '-')) ++p;
        if (p < len && isdigit(data[p])) {
            is_real = true;
            pos = p;
            while (pos < len && isdigit(data[pos])) ++pos;
        } else {
            pos = save;
        }
    }
    if (!any_digit) return false;
    char small[64];
    char *token = pos - start < sizeof small ? small : (char *)xmalloc(pos - start + 1);
    memcpy(token, data + start, pos - start);
    token[pos - start] = '\0';
    if (is_real) {
        out->type = PDF_REAL;
        out->real_val = strtod(token, NULL);
    } else {
        out->type = PDF_INT;
        out->int_val = strtoll(token, NULL, 10);
    }
    if (token != small) free(token);
    *pos_io = pos;
    return true;
}

static bool parse_array(const unsigned char *data, size_t len, size_t *pos, PdfObj *out) {
    if (peek_byte(data, len, *pos) != '[') return false;
    ++*pos;
    out->type = PDF_ARRAY;
    while (true) {
        pdf_skip_ws(data, len, pos);
        if (*pos >= len) break;
        if (data[*pos] == ']') {
            ++*pos;
            break;
        }
        PdfObj element = PDF_OBJ_INIT;
        if (!pdf_parse_object(data, len, pos, &element)) break;  // tolerant: stop at first unparseable element
        pdf_array_push(out, &element);
    }
    return true;
}

static int dict_entry_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view(&((const PdfDictEntry *)a)->key), str_view(&((const PdfDictEntry *)b)->key));
}

static bool parse_dict(const unsigned char *data, size_t len, size_t *pos, PdfObj *out) {
    if (*pos + 1 >= len || data[*pos] != '<' || data[*pos + 1] != '<') return false;
    *pos += 2;
    out->type = PDF_DICT;
    // Entries are collected in file order and sorted once at the end: a
    // repeated key keeps its last value, as assigning into a std::map did.
    PdfDict *d = &out->dict_val;
    bool sorted = true;
    while (true) {
        pdf_skip_ws(data, len, pos);
        if (*pos + 1 < len && data[*pos] == '>' && data[*pos + 1] == '>') {
            *pos += 2;
            break;
        }
        if (*pos >= len || data[*pos] != '/') break;  // tolerant: malformed dict, stop here
        PdfDictEntry e;
        str_init(&e.key);
        parse_name(data, len, pos, &e.key);
        pdf_skip_ws(data, len, pos);
        pdf_obj_init(&e.value);
        if (!pdf_parse_object(data, len, pos, &e.value)) {
            str_free(&e.key);
            break;
        }
        if (d->len > 0 && sv_cmp(str_view(&d->items[d->len - 1].key), str_view(&e.key)) >= 0) sorted = false;
        array_push(d, e);
    }
    if (!sorted) {
        sort_stable(d->items, d->len, sizeof d->items[0], dict_entry_cmp, NULL);
        size_t w = 0;
        for (size_t i = 0; i < d->len; ++i) {
            if (i + 1 < d->len && sv_eq(str_view(&d->items[i].key), str_view(&d->items[i + 1].key))) {
                str_free(&d->items[i].key);
                pdf_obj_free(&d->items[i].value);
                continue;  // a later entry has the same key: it wins
            }
            d->items[w++] = d->items[i];
        }
        d->len = w;
    }
    return true;
}

void pdf_skip_ws(const unsigned char *data, size_t len, size_t *pos) {
    while (*pos < len) {
        if (is_whitespace(data[*pos])) {
            ++*pos;
        } else if (data[*pos] == '%') {
            while (*pos < len && data[*pos] != '\n' && data[*pos] != '\r') ++*pos;
        } else {
            break;
        }
    }
}

bool pdf_parse_object(const unsigned char *data, size_t len, size_t *pos, PdfObj *out) {
    pdf_obj_free(out);
    pdf_skip_ws(data, len, pos);
    if (*pos >= len) return false;
    unsigned char c = data[*pos];

    if (c == '/') {
        out->type = PDF_NAME;
        return parse_name(data, len, pos, &out->str_val);
    }
    if (c == '(') {
        out->type = PDF_STRING;
        return parse_literal_string(data, len, pos, &out->str_val);
    }
    if (c == '[') return parse_array(data, len, pos, out);
    if (c == '<') {
        if (*pos + 1 < len && data[*pos + 1] == '<') return parse_dict(data, len, pos, out);
        out->type = PDF_STRING;
        return parse_hex_string(data, len, pos, &out->str_val);
    }
    if (match_keyword(data, len, *pos, "true")) {
        out->type = PDF_BOOL;
        out->bool_val = true;
        *pos += 4;
        return true;
    }
    if (match_keyword(data, len, *pos, "false")) {
        out->type = PDF_BOOL;
        out->bool_val = false;
        *pos += 5;
        return true;
    }
    if (match_keyword(data, len, *pos, "null")) {
        out->type = PDF_NULL;
        *pos += 4;
        return true;
    }
    if (c == '+' || c == '-' || c == '.' || isdigit(c)) {
        // Could be a plain number, or the start of "N G R" (indirect
        // reference) -- only an unsigned-integer-looking token can be
        // the first half of a reference, so try that lookahead before
        // committing to a plain number.
        PdfObj first = PDF_OBJ_INIT;
        if (!parse_number_token(data, len, pos, &first)) return false;
        if (first.type == PDF_INT && first.int_val >= 0) {
            size_t lookahead = *pos;
            pdf_skip_ws(data, len, &lookahead);
            PdfObj second = PDF_OBJ_INIT;
            if (parse_number_token(data, len, &lookahead, &second) && second.type == PDF_INT &&
                second.int_val >= 0) {
                pdf_skip_ws(data, len, &lookahead);
                if (match_keyword(data, len, lookahead, "R")) {
                    out->type = PDF_REFERENCE;
                    out->ref_val.num = (int)first.int_val;
                    out->ref_val.gen = (int)second.int_val;
                    *pos = lookahead + 1;
                    return true;
                }
            }
        }
        *out = first;  // a bare number owns nothing
        return true;
    }
    // Unrecognized byte (stray delimiter like ')'/']'/'}'/'>' with no
    // opener, or garbage) -- tolerant failure, matching this module's
    // documented "caller decides" contract.
    return false;
}

void pdf_indirect_object_free(PdfIndirectObject *ind) {
    pdf_obj_free(&ind->value);
    const PdfIndirectObject zero = PDF_INDIRECT_OBJECT_INIT;
    *ind = zero;
}

bool pdf_parse_indirect_object(const unsigned char *data, size_t len, size_t pos, PdfIndirectObject *out,
                               PdfLengthResolver resolve_length, void *ctx) {
    pdf_indirect_object_free(out);
    size_t p = pos;
    pdf_skip_ws(data, len, &p);
    PdfObj num_obj = PDF_OBJ_INIT;
    if (!parse_number_token(data, len, &p, &num_obj) || num_obj.type != PDF_INT) return false;
    pdf_skip_ws(data, len, &p);
    PdfObj gen_obj = PDF_OBJ_INIT;
    if (!parse_number_token(data, len, &p, &gen_obj) || gen_obj.type != PDF_INT) return false;
    pdf_skip_ws(data, len, &p);
    if (!match_keyword(data, len, p, "obj")) return false;
    p += 3;

    out->num = (int)num_obj.int_val;
    out->gen = (int)gen_obj.int_val;

    if (!pdf_parse_object(data, len, &p, &out->value)) {
        // Tolerant: header parsed fine, value didn't -- leave value Null
        // rather than failing the whole object (matches this codebase's
        // "skip bad content" convention).
        return true;
    }

    pdf_skip_ws(data, len, &p);
    if (match_keyword(data, len, p, "stream")) {
        p += 6;
        // Per spec 7.3.8.1: "stream" is followed by CRLF or bare LF (not
        // bare CR) before the data starts. Tolerate a bare CR too, and
        // tolerate stray spaces before the line break -- real-world
        // producers aren't always spec-exact.
        while (p < len && (data[p] == ' ' || data[p] == '\t')) ++p;
        if (p < len && data[p] == '\r') ++p;
        if (p < len && data[p] == '\n') ++p;

        out->has_stream = true;
        out->stream_offset = p;

        long long length = -1;
        const PdfObj *len_obj = pdf_obj_find(&out->value, "Length");
        if (len_obj) {
            if (len_obj->type == PDF_INT) {
                length = len_obj->int_val;
            } else if (len_obj->type == PDF_REFERENCE && resolve_length) {
                long long resolved = 0;
                if (resolve_length(ctx, len_obj->ref_val.num, len_obj->ref_val.gen, &resolved)) length = resolved;
            }
        }

        bool length_ok = length >= 0 && p + (size_t)length <= len;
        if (length_ok) {
            // Sanity-check that "endstream" actually follows (within a
            // few bytes, allowing an EOL before it) -- an indirect
            // /Length that resolves but points at the wrong place is
            // exactly the kind of malformed-but-real-world case worth
            // falling back on rather than trusting blindly.
            size_t check = p + (size_t)length;
            size_t probe = check;
            while (probe < len && is_whitespace(data[probe]) && probe < check + 2) ++probe;
            if (!match_keyword(data, len, probe, "endstream")) length_ok = false;
        }

        if (length_ok) {
            out->stream_length = (size_t)length;
            p += (size_t)length;
        } else {
            // Fallback: scan forward for the next "endstream" keyword.
            size_t scan = p;
            size_t found = SIZE_MAX;
            while (scan + 9 <= len) {
                if (match_keyword(data, len, scan, "endstream")) {
                    found = scan;
                    break;
                }
                ++scan;
            }
            if (found == SIZE_MAX) {
                out->stream_length = len - p;  // truly unterminated: take the rest of the buffer
                p = len;
            } else {
                size_t stream_end = found;
                // Trim a single trailing EOL immediately before "endstream", per spec.
                if (stream_end > p && data[stream_end - 1] == '\n') --stream_end;
                if (stream_end > p && data[stream_end - 1] == '\r') --stream_end;
                out->stream_length = stream_end - p;
                p = found;
            }
        }
        pdf_skip_ws(data, len, &p);
        if (match_keyword(data, len, p, "endstream")) p += 9;
    }

    pdf_skip_ws(data, len, &p);
    // "endobj" is expected next; not required for a successful parse
    // (tolerant of a missing/misplaced endobj, same reasoning as above).
    return true;
}

static void append_utf8(Str *out, uint32_t cp) {
    if (cp <= 0x7F) {
        str_push(out, (char)cp);
    } else if (cp <= 0x7FF) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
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

void pdf_text_string_to_utf8(StrView raw, Str *out) {
    const unsigned char *b = (const unsigned char *)raw.ptr;
    if (raw.len >= 2 && b[0] == 0xFE && b[1] == 0xFF) {
        for (size_t i = 2; i + 1 < raw.len; i += 2) {
            uint32_t cp = ((uint32_t)b[i] << 8) | b[i + 1];
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < raw.len) {
                const uint32_t lo = ((uint32_t)b[i + 2] << 8) | b[i + 3];
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                }
            }
            append_utf8(out, cp);
        }
        return;
    }
    if (raw.len >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
        str_append(out, sv_make(raw.ptr + 3, raw.len - 3));
        return;
    }
    for (size_t i = 0; i < raw.len; ++i) append_utf8(out, b[i]);
}
