// Copyright 2015 Google Inc. Licensed under the Apache License, Version 2.0.
// Ported from google-java-format 1.36.1's JavaCommentsHelper.
#include "java_gjf_comments.h"

#include "java_gjf_input.h"
#include "java_gjf_javadoc.h"

static bool java_s(uint32_t cp) { return cp == ' ' || (cp >= '\t' && cp <= '\r'); }
static bool identifier_part(uint32_t cp) { return java_gjf_identifier_start(cp) || (cp >= '0' && cp <= '9'); }

Str java_gjf_parameter_comment(StrView text, StrView original) {
    Str out = {0};
    if (!sv_starts_with(text, SV_LIT("/*")) || !sv_starts_with(original, SV_LIT("/*")) ||
        !sv_ends_with(original, SV_LIT("*/")) || original.len < 4) return out;
    size_t i = 2, end = original.len - 2, length;
    while (i < end && java_s((unsigned char)original.ptr[i])) i++;
    if (i == end || !java_gjf_identifier_start(java_gjf_decode(original, i, &length))) return out;
    size_t start = i;
    i += length;
    while (i < end && identifier_part(java_gjf_decode(original, i, &length))) i += length;
    if (i + 3 <= end && sv_starts_with(sv_tail(original, i), SV_LIT("..."))) i += 3;
    StrView name = sv_sub(original, start, i - start);
    while (i < end && java_s((unsigned char)original.ptr[i])) i++;
    if (i >= end || original.ptr[i++] != '=') return out;
    while (i < end && java_s((unsigned char)original.ptr[i])) i++;
    if (i != end) return out;
    str_append_cstr(&out, "/* ");
    str_append(&out, name);
    str_append_cstr(&out, "= */");
    return out;
}

static void spaces(Str *out, int count) {
    static const char padding[] = "                                                                ";
    while (count > 0) {
        size_t size = (size_t)count < sizeof(padding) ? (size_t)count : sizeof(padding) - 1;
        str_append_n(out, padding, size);
        count -= (int)size;
    }
}

static size_t missing_space_prefix(StrView line) {
    size_t n = 0;
    while (n < line.len && line.ptr[n] == '/') n++;
    if (n < 2 || n == line.len) return 0;
    StrView rest = sv_tail(line, n);
    if (sv_starts_with(rest, SV_LIT("noinspection"))) return 0;
    if (sv_starts_with(rest, SV_LIT("$NON-NLS-"))) {
        size_t i = 9;
        while (i < rest.len && rest.ptr[i] >= '0' && rest.ptr[i] <= '9') i++;
        if (i > 9 && i < rest.len && rest.ptr[i] == '$') return 0;
    }
    size_t length;
    return java_s(java_gjf_decode(line, n, &length)) ? 0 : n;
}

typedef ARRAY(uint16_t) Utf16;

static Utf16 to_utf16(StrView line) {
    Utf16 out = {0};
    for (size_t at = 0; at < line.len;) {
        size_t length;
        uint32_t cp = java_gjf_decode(line, at, &length);
        if (cp >= 0x10000u) {
            array_push(&out, (uint16_t)(0xD800u + ((cp - 0x10000u) >> 10)));
            array_push(&out, (uint16_t)(0xDC00u + ((cp - 0x10000u) & 0x3FFu)));
        } else {
            array_push(&out, (uint16_t)cp);
        }
        at += length;
    }
    return out;
}

static void encode(Str *out, uint32_t cp) {
    if (cp < 0x80u) {
        str_push(out, (char)cp);
    } else if (cp < 0x800u) {
        str_push(out, (char)(0xC0u | (cp >> 6)));
        str_push(out, (char)(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        str_push(out, (char)(0xE0u | (cp >> 12)));
        str_push(out, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
        str_push(out, (char)(0x80u | (cp & 0x3Fu)));
    } else {
        str_push(out, (char)(0xF0u | (cp >> 18)));
        str_push(out, (char)(0x80u | ((cp >> 12) & 0x3Fu)));
        str_push(out, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
        str_push(out, (char)(0x80u | (cp & 0x3Fu)));
    }
}

static Str from_utf16(const uint16_t *text, size_t count, bool continuation) {
    Str out = {0};
    if (continuation) str_append_cstr(&out, "//");
    for (size_t i = 0; i < count; i++) {
        uint32_t cp = text[i];
        if (cp >= 0xD800u && cp < 0xDC00u && i + 1 < count && text[i + 1] >= 0xDC00u && text[i + 1] < 0xE000u) {
            cp = 0x10000u + ((cp - 0xD800u) << 10) + ((uint32_t)text[++i] - 0xDC00u);
        }
        encode(&out, cp);
    }
    return out;
}

static void append_line(Str *out, StrView line, StrView separator, int column, bool *first) {
    if (!*first) {
        str_append(out, separator);
        spaces(out, column);
    }
    *first = false;
    str_append(out, java_gjf_java_trim(line));
}

static void wrap_line(Str *out, StrView line, StrView separator, int column, bool *first) {
    Str spaced = {0};
    size_t slash_count = missing_space_prefix(line);
    if (slash_count) {
        str_append(&spaced, sv_sub(line, 0, slash_count));
        str_push(&spaced, ' ');
        str_append(&spaced, sv_tail(line, slash_count));
        line = str_view(&spaced);
    }
    if (sv_starts_with(line, SV_LIT("// MOE:")) || java_gjf_utf16_length(line) + column <= 100) {
        append_line(out, line, separator, column, first);
        str_free(&spaced);
        return;
    }

    Utf16 utf16 = to_utf16(line);
    bool continuation = false;
    size_t start = 0;
    for (;;) {
        int width = 100 - column - (continuation ? 2 : 0);
        if (width < 0 || (size_t)width >= utf16.len - start) break;
        size_t end = start + (size_t)width;
        size_t minimum = start + (continuation ? 0u : 2u);
        while (end > minimum && !java_gjf_guava_whitespace(utf16.items[end])) end--;
        if (end <= minimum) break;
        Str segment = from_utf16(utf16.items + start, end - start, continuation);
        append_line(out, str_view(&segment), separator, column, first);
        str_free(&segment);
        start = end;
        continuation = true;
    }
    Str tail = from_utf16(utf16.items ? utf16.items + start : NULL, utf16.len - start, continuation);
    append_line(out, str_view(&tail), separator, column, first);
    str_free(&tail);
    array_free(&utf16);
    str_free(&spaced);
}

static bool javadoc_shaped(const JavaGjfLines *lines) {
    if (!lines->len) return false;
    StrView first = java_gjf_java_trim(lines->items[0]);
    if (sv_starts_with(first, SV_LIT("/**"))) return true;
    if (!sv_starts_with(first, SV_LIT("/*"))) return false;
    for (size_t i = 1; i < lines->len; i++) {
        if (!sv_starts_with(java_gjf_java_trim(lines->items[i]), SV_LIT("*"))) return false;
    }
    return true;
}

static Str indent_block(const JavaGjfLines *lines, StrView separator, int column) {
    Str out = {0};
    if (!lines->len) return out;
    bool javadoc = javadoc_shaped(lines);
    int start_col = -1;
    if (!javadoc) {
        for (size_t i = 1; i < lines->len; i++) {
            int at = java_gjf_first_nonwhitespace(lines->items[i]);
            if (at < 0) continue;
            int indent = java_gjf_utf16_length(sv_sub(lines->items[i], 0, (size_t)at));
            if (start_col < 0 || indent < start_col) start_col = indent;
        }
    }
    str_append(&out, javadoc ? java_gjf_java_trim(lines->items[0]) : lines->items[0]);
    for (size_t i = 1; i < lines->len; i++) {
        StrView line = lines->items[i];
        str_append(&out, separator);
        spaces(&out, column + (javadoc ? 1 : 0));
        if (javadoc) {
            line = java_gjf_java_trim(line);
            if (!sv_starts_with(line, SV_LIT("*"))) str_append_cstr(&out, "* ");
        } else if (java_gjf_utf16_length(line) >= start_col) {
            line = sv_tail(line, java_gjf_byte_index(line, start_col));
        }
        str_append(&out, line);
    }
    return out;
}

Str java_gjf_rewrite_comment(StrView text, StrView original, StrView separator, int column, bool format_javadoc) {
    bool slash_slash = sv_starts_with(text, SV_LIT("//"));
    if (!slash_slash && !sv_starts_with(text, SV_LIT("/*"))) return str_from(original);
    Str formatted = {0};
    if (format_javadoc && sv_starts_with(text, SV_LIT("/**")) && !sv_starts_with(text, SV_LIT("/***")) &&
        java_gjf_utf16_length(text) > 4) {
        formatted = java_gjf_format_javadoc(original, column);
        original = str_view(&formatted);
    }
    JavaGjfLines lines = java_gjf_lines(original);
    Str out = {0};
    if (slash_slash) {
        bool first = true;
        for (size_t i = 0; i < lines.len; i++) wrap_line(&out, java_gjf_trim(lines.items[i]), separator, column, &first);
    } else {
        out = java_gjf_parameter_comment(text, original);
        if (!out.len) {
            for (size_t i = 0; i < lines.len; i++) lines.items[i] = java_gjf_trim_trailing(lines.items[i]);
            out = indent_block(&lines, separator, column);
        }
    }
    java_gjf_lines_free(&lines);
    str_free(&formatted);
    return out;
}
