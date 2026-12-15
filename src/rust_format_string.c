#include "rust_format_string.h"

#include "rust_lex_text.h"
#include "base/mem.h"

#include <stdlib.h>

static bool is_grapheme_extend(uint32_t c) {
    return (c >= 0x300 && c <= 0x36f) || (c >= 0x483 && c <= 0x489) || (c >= 0x591 && c <= 0x5bd) ||
           (c >= 0x610 && c <= 0x61a) || (c >= 0x64b && c <= 0x65f) || (c >= 0x900 && c <= 0x903) ||
           (c >= 0x93a && c <= 0x94f && c != 0x93d) || (c >= 0x1ab0 && c <= 0x1aff) ||
           (c >= 0x1dc0 && c <= 0x1dff) || c == 0x200c || c == 0x200d || (c >= 0x20d0 && c <= 0x20ff) ||
           (c >= 0xfe00 && c <= 0xfe0f) || (c >= 0xfe20 && c <= 0xfe2f) || (c >= 0x1f3fb && c <= 0x1f3ff) ||
           (c >= 0xe0100 && c <= 0xe01ef) || (c >= 0xe0020 && c <= 0xe007f);
}

static bool is_po(uint32_t c) {
    switch (c) {
        case '!': case '"': case '#': case '%': case '&': case '\'': case '*': case ',': case '.': case '/':
        case ':': case ';': case '?': case '@': case '\\':
        case 0xa1: case 0xa7: case 0xb6: case 0xb7: case 0xbf: case 0x37e: case 0x387:
        case 0x2016: case 0x2017: case 0x2020: case 0x2021: case 0x2022: case 0x2023: case 0x2024: case 0x2025:
        case 0x2026: case 0x2027: case 0x2030: case 0x2031: case 0x2032: case 0x2033: case 0x2034: case 0x2035:
        case 0x2036: case 0x2037: case 0x2038: case 0x203b: case 0x203c: case 0x203d: case 0x203e:
        case 0x3001: case 0x3002: case 0x3003: case 0x30fb: case 0xff01: case 0xff0c: case 0xff0e: case 0xff1a:
        case 0xff1b: case 0xff1f:
            return true;
        default: return false;
    }
}


bool rust_format_string_next_cluster(StrView* remaining, StrView* cluster) {
    if (!remaining->len) return false;
    StrView text = *remaining;
    size_t end;
    uint32_t first = rust_lex_decode_utf8(text.ptr, text.len, 0, &end);
    if (first == '\r' && end < text.len && text.ptr[end] == '\n') {
        ++end;
    } else if (first != '\r' && first != '\n') {
        bool after_joiner = false;
        while (end < text.len) {
            size_t width;
            uint32_t c = rust_lex_decode_utf8(text.ptr, text.len, end, &width);
            if (!is_grapheme_extend(c) && !(after_joiner && c >= 0x1f000)) break;
            after_joiner = c == 0x200d;
            end += width;
        }
    }
    *cluster = sv_make(text.ptr, end);
    *remaining = sv_tail(text, end);
    return true;
}

bool rust_format_string_cluster_space(StrView cluster) {
    for (size_t i = 0; i < cluster.len;) {
        size_t width;
        uint32_t c = rust_lex_decode_utf8(cluster.ptr, cluster.len, i, &width);
        if (!rust_format_unicode_whitespace(c)) return false;
        i += width;
    }
    return true;
}

bool rust_format_string_cluster_punctuation(StrView cluster) {
    for (size_t i = 0; i < cluster.len;) {
        size_t width;
        uint32_t c = rust_lex_decode_utf8(cluster.ptr, cluster.len, i, &width);
        if (!is_po(c)) return false;
        i += width;
    }
    return true;
}

static bool ascii_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

void rust_format_string_strip_continuations(Str* out, StrView text) {
    size_t copied = 0;
    for (size_t i = 0; i < text.len;) {
        size_t width;
        uint32_t c = rust_lex_decode_utf8(text.ptr, text.len, i, &width);
        i += width;
        if (c == '\\') continue;
        size_t end = i;
        while (end < text.len && text.ptr[end] == '\\') ++end;
        if ((end - i) % 2 && end < text.len && (text.ptr[end] == '\n' || text.ptr[end] == '\r')) {
            str_append(out, sv_sub(text, copied, end - 1 - copied));
            i = end + 1;
            while (i < text.len && ascii_space(text.ptr[i])) ++i;
            copied = i;
        }
    }
    if (copied < text.len) str_append(out, sv_tail(text, copied));
}

StrView rust_format_string_trim_keep_newline(StrView text) {
    size_t end = text.len;
    while (end) {
        size_t start = end - 1;
        while (start && ((unsigned char)text.ptr[start] & 0xc0) == 0x80) --start;
        size_t width;
        uint32_t c = rust_lex_decode_utf8(text.ptr, text.len, start, &width);
        if (c == '\n' || !rust_format_unicode_whitespace(c)) break;
        end = start;
    }
    return sv_make(text.ptr, end);
}

typedef struct {
    StrView text;
    size_t width;
} StringCluster;

enum { BREAK_END, BREAK_WRAP, BREAK_FEED };
typedef struct {
    StrView text;
    size_t consumed;
    uint8_t kind;
    bool append_feed;
} StringBreak;

static bool newline(StrView text) {
    return sv_starts_with(text, SV_LIT("\n")) || sv_starts_with(text, SV_LIT("\r\n"));
}

static bool boundary_content(StrView text) {
    return newline(text) || !rust_format_string_cluster_space(text);
}

static StrView cluster_prefix(const StringCluster* input, size_t count) {
    if (!count) return sv_make(NULL, 0);
    StrView last = input[count - 1].text;
    size_t width = (size_t)(last.ptr - input[0].text.ptr) + last.len;
    return sv_make(input[0].text.ptr, width);
}

static size_t url_end(const StringCluster* input, size_t count, size_t index) {
    size_t start = 0;
    for (size_t i = index + 1; i-- > 0;) {
        if (rust_format_string_cluster_space(input[i].text)) {
            start = i + 1;
            break;
        }
    }
    if (count - start < 8) return SV_NPOS;
    StrView tail = cluster_prefix(input + start, count - start);
    if (sv_find(tail, SV_LIT("https://"), 0) == SV_NPOS && sv_find(tail, SV_LIT("http://"), 0) == SV_NPOS &&
        sv_find(tail, SV_LIT("ftp://"), 0) == SV_NPOS && sv_find(tail, SV_LIT("file://"), 0) == SV_NPOS) return SV_NPOS;
    for (size_t i = index; i < count; ++i) {
        if (rust_format_string_cluster_space(input[i].text)) return i - 1;
    }
    return count - 1;
}

static bool valid_break(const StringCluster* input, size_t count, size_t i) {
    StrView text = input[i].text;
    if (rust_format_string_cluster_space(text)) return true;
    if (!rust_format_string_cluster_punctuation(text)) return false;
    if (!sv_eq_cstr(text, ":")) return true;
    return (i == 0 || !sv_eq_cstr(input[i - 1].text, ":")) &&
           (i + 1 == count || !sv_eq_cstr(input[i + 1].text, ":"));
}

static StringBreak break_at(const StringCluster* input, size_t count, size_t index, bool trim) {
    size_t left = index;
    for (size_t i = index + 1; i-- > 0;) {
        if (boundary_content(input[i].text)) { left = i; break; }
    }
    for (size_t i = 0; i <= index; ++i) {
        if (!newline(input[i].text)) continue;
        if (i <= left) {
            StrView text = cluster_prefix(input, i);
            if (trim) text = rust_format_trim_end(text);
            return (StringBreak){text, i + 1, BREAK_FEED, true};
        }
        break;
    }
    size_t right = index;
    for (size_t i = index + 1; i < count; ++i) {
        if (!trim && newline(input[i].text))
            return (StringBreak){cluster_prefix(input, i + 1), i + 1, BREAK_FEED, false};
        if (boundary_content(input[i].text)) { right = i - 1; break; }
    }
    return (StringBreak){cluster_prefix(input, (trim ? left : right) + 1), right + 1, BREAK_WRAP, false};
}

static StringBreak break_string(const StringCluster* input, size_t count, size_t width, bool trim, StrView line_end) {
    size_t used = 0;
    size_t cutoff = 0;
    for (size_t i = 0; i < count; ++i) {
        used += input[i].width;
        cutoff = i;
        if (used > width) break;
    }
    if (!cutoff) return (StringBreak){cluster_prefix(input, count), 0, BREAK_END, false};

    if (!line_end.len && trim && !rust_format_string_cluster_space(input[cutoff - 1].text) &&
        rust_format_string_cluster_space(input[cutoff].text)) return break_at(input, count, cutoff - 1, trim);

    size_t url = url_end(input, count, cutoff);
    if (url != SV_NPOS) {
        size_t right = url;
        for (size_t i = url + 1; i < count; ++i) {
            if (boundary_content(input[i].text)) { right = i - 1; break; }
        }
        return (StringBreak){cluster_prefix(input, (trim ? url : right) + 1), right + 1, BREAK_WRAP, false};
    }

    for (size_t i = cutoff; i-- > 0;) {
        if (!rust_format_string_cluster_space(input[i].text)) continue;
        if (i >= 10) return break_at(input, count, i, trim);
        break;
    }
    for (size_t i = cutoff; i-- > 0;) {
        if (!valid_break(input, count, i)) continue;
        if (i >= 10) return break_at(input, count, i, trim);
        break;
    }
    for (size_t i = cutoff; i < count; ++i) {
        if (valid_break(input, count, i)) return break_at(input, count, i, trim);
    }
    return (StringBreak){cluster_prefix(input, count), 0, BREAK_END, false};
}

static void line_prefix(Str* out, RustFormatStringLayout layout, bool newline_first) {
    if (newline_first) str_push(out, '\n');
    str_append(out, layout.indent);
    str_append(out, layout.line_start);
}

bool rust_format_wrap_string(Str* out, StrView original, RustFormatStringLayout layout) {
    size_t used = layout.opener.len + layout.line_end.len;
    if (used >= layout.width || layout.line_end.len > layout.max_width) return false;
    size_t initial_width = layout.width - used;
    size_t bare_width = layout.max_width - layout.line_end.len;
    bool bare = rust_format_string_cluster_space(layout.line_start);

    Str stripped = STR_INIT;
    rust_format_string_strip_continuations(&stripped, original);
    StrView remaining = str_view(&stripped);
    StringCluster* clusters = xmalloc(xmul(remaining.len, sizeof(*clusters)));
    size_t count = 0;
    size_t total_width = 0;
    StrView cluster;
    while (rust_format_string_next_cluster(&remaining, &cluster)) {
        size_t width = rust_format_display_width(cluster);
        clusters[count++] = (StringCluster){cluster, width};
        total_width += width;
    }

    size_t width = initial_width;
    size_t start = 0;
    str_append(out, layout.opener);
    for (;;) {
        if (total_width <= width) {
            for (size_t i = start; i < count; ++i) {
                StrView text = clusters[i].text;
                if (newline(text)) {
                    if (layout.trim_end) str_truncate(out, rust_format_string_trim_keep_newline(str_view(out)).len);
                    str_push(out, '\n');
                    if (!bare && i + 1 < count) line_prefix(out, layout, false);
                } else {
                    str_append(out, text);
                }
            }
            if (layout.trim_end) str_truncate(out, rust_format_string_trim_keep_newline(str_view(out)).len);
            break;
        }

        StringBreak snippet = break_string(clusters + start, count - start, width, layout.trim_end, layout.line_end);
        if (snippet.kind == BREAK_FEED && layout.trim_end &&
            ((!snippet.text.len && snippet.append_feed) || sv_eq_cstr(snippet.text, "\n"))) {
            str_truncate(out, rust_format_trim_end(str_view(out)).len);
        }
        str_append(out, snippet.text);
        if (snippet.append_feed) str_push(out, '\n');
        if (snippet.kind == BREAK_END) break;
        if (snippet.kind == BREAK_WRAP) {
            str_append(out, layout.line_end);
            line_prefix(out, layout, true);
            width = layout.continuation_width;
        } else if (bare) {
            width = bare_width;
        } else {
            line_prefix(out, layout, false);
            width = initial_width;
        }
        for (size_t i = 0; i < snippet.consumed; ++i) total_width -= clusters[start++].width;
    }
    str_append(out, layout.closer);
    free(clusters);
    str_free(&stripped);
    return true;
}
