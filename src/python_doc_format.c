#include "python_doc_format.h"

#include <ctype.h>
#include <string.h>

static const char kIdentifier[] =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.";

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
static bool space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static StrView trim(StrView text) {
    while (text.len && space(text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && space(text.ptr[text.len - 1])) --text.len;
    return text;
}

static size_t skip_char(StrView text, size_t at, char c) {
    while (at < text.len && text.ptr[at] == c) ++at;
    return at;
}

static size_t indent(StrView line) { return skip_char(line, 0, ' '); }
static bool codepoint_start(char c) { return ((unsigned char)c & 0xc0) != 0x80; }

static size_t columns(StrView text) {
    size_t count = 0;
    for (size_t i = 0; i < text.len; ++i) count += codepoint_start(text.ptr[i]);
    return count;
}

static size_t bytes_for_columns(StrView text, size_t limit) {
    size_t i = 0, count = 0;
    while (i < text.len) {
        if (codepoint_start(text.ptr[i]) && count++ == limit) break;
        ++i;
    }
    return i;
}

static void append_spaces(Str *text, size_t count) {
    for (size_t i = 0; i < count; ++i) str_push(text, ' ');
}

static StrList split_lines(StrView text) {
    StrList lines = {0};
    Str line = STR_INIT;
    size_t col = 0;
    for (size_t i = 0; i < text.len; ++i) {
        char c = text.ptr[i];
        if (c == '\n') {
            strlist_push(&lines, str_view(&line));
            str_clear(&line);
            col = 0;
        } else if (c == '\t') {
            size_t count = 8 - col % 8;
            append_spaces(&line, count);
            col += count;
        } else if (c != '\r') {
            str_push(&line, c);
            col += codepoint_start(c);
        }
    }
    strlist_push(&lines, str_view(&line));
    str_free(&line);
    return lines;
}

static bool rule(StrView line) {
    StrView text = trim(line);
    return text.len >= 3 && (text.ptr[0] == '-' || text.ptr[0] == '=' || text.ptr[0] == '~') &&
           skip_char(text, 0, text.ptr[0]) == text.len;
}

static StrView fence_marker(StrView text) {
    if (text.len < 3 || (text.ptr[0] != '`' && text.ptr[0] != '~')) return (StrView){0};
    size_t length = skip_char(text, 0, text.ptr[0]);
    return length >= 3 ? sv_sub(text, 0, length) : (StrView){0};
}

static bool table(StrView text) {
    return (text.len && text.ptr[0] == '|') ||
           (sv_starts_with(text, SV_LIT("+-")) && text.ptr[text.len - 1] == '+');
}

static bool heading(const StrList *lines, size_t row) {
    StrView line = str_view(&lines->items[row]);
    StrView text = trim(line);
    if (!text.len) return false;
    if (row + 1 < lines->len && rule(str_view(&lines->items[row + 1]))) return true;
    return text.ptr[0] == '#' || (indent(line) == 0 && text.ptr[text.len - 1] == ':') ||
           sv_starts_with(text, SV_LIT(".. "));
}

// The complete list prefix, including indentation and following space.
static size_t list_prefix(StrView line) {
    size_t end = indent(line);
    if (end == line.len) return 0;
    char c = line.ptr[end];
    if (c == '-' || c == '*' || c == '+') ++end;
    else if (sv_starts_with(sv_tail(line, end), SV_LIT("\xe2\x80\xa2"))) end += 3;
    else {
        if (c == '(') ++end;
        const size_t first = end;
        while (end < line.len && isdigit((unsigned char)line.ptr[end])) ++end;
        if (end == first && end < line.len && (isalpha((unsigned char)line.ptr[end]) || line.ptr[end] == '#')) ++end;
        if (end == first || end >= line.len || (line.ptr[end] != '.' && line.ptr[end] != ')')) return 0;
        ++end;
    }
    if (end >= line.len || line.ptr[end] != ' ') return 0;
    end = skip_char(line, end, ' ');
    StrView body = sv_tail(line, end);
    if (sv_starts_with(body, SV_LIT("[ ] ")) || sv_starts_with(body, SV_LIT("[x] ")) ||
        sv_starts_with(body, SV_LIT("[X] "))) end += 4;
    return end;
}

// reST fields and Google argument entries. NumPy definitions are handled separately.
static size_t field_prefix(StrView line) {
    size_t margin = indent(line);
    if (margin == line.len) return 0;
    bool rest = line.ptr[margin] == ':';
    size_t colon = sv_find(line, SV_LIT(":"), margin + rest);
    if (colon == SV_NPOS || colon + 1 == line.len || line.ptr[colon + 1] != ' ') return 0;
    if (!rest && (margin == 0 || line.ptr[colon - 1] == ' ')) return 0;
    size_t body = skip_char(line, colon + 1, ' ');
    return body == line.len ? SV_NPOS : body;
}

static bool definition(StrView line) {
    size_t colon = sv_find(line, SV_LIT(" : "), 0);
    if (colon == SV_NPOS) return false;
    StrView name = trim(sv_sub(line, 0, colon));
    return name.len && (sv_find_char(name, ' ', 0) == SV_NPOS || sv_find_char(name, ',', 0) != SV_NPOS) &&
           sv_find_any(name, "?!", 0) == SV_NPOS;
}

static bool identifier(StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        if (!text.ptr[i] || !strchr(kIdentifier, text.ptr[i])) return false;
    }
    return text.len != 0;
}

static bool code_start(StrView text) {
    size_t open = sv_find_char(text, '(', 0);
    if (open != SV_NPOS && identifier(sv_sub(text, 0, open))) return true;
    return sv_starts_with(text, SV_LIT(">>>")) || sv_starts_with(text, SV_LIT("... ")) ||
           sv_starts_with(text, SV_LIT("import ")) || sv_starts_with(text, SV_LIT("from ")) ||
           sv_starts_with(text, SV_LIT("def ")) || sv_starts_with(text, SV_LIT("class ")) ||
           sv_starts_with(text, SV_LIT("# ")) || sv_find(text, SV_LIT(" = "), 0) != SV_NPOS ||
           (sv_ends_with(text, SV_LIT(":")) &&
            (sv_starts_with(text, SV_LIT("if ")) || sv_starts_with(text, SV_LIT("for ")) ||
             sv_starts_with(text, SV_LIT("with ")) || sv_starts_with(text, SV_LIT("try:"))));
}

static void wrap(StrView body, StrView first, StrView rest, size_t width, StrList *out) {
    Str line = str_from(first);
    size_t used = columns(first);
    bool content = false;
    for (size_t at = 0; at < body.len;) {
        while (at < body.len && space(body.ptr[at])) ++at;
        if (at == body.len) break;
        size_t end = at;
        while (end < body.len && !space(body.ptr[end])) ++end;
        StrView word = sv_sub(body, at, end - at);
        if (content && used + 1 + columns(word) > width) {
            strlist_push(out, str_view(&line));
            str_set(&line, rest);
            used = columns(rest);
            content = false;
        }
        if (content) {
            str_push(&line, ' ');
            ++used;
        }
        while (word.len && used + columns(word) > width) {
            const size_t take = bytes_for_columns(word, width > used ? width - used : 1);
            str_append(&line, sv_sub(word, 0, take));
            word = sv_tail(word, take);
            strlist_push(out, str_view(&line));
            str_set(&line, rest);
            used = columns(rest);
        }
        str_append(&line, word);
        used += columns(word);
        content = word.len != 0;
        at = end;
    }
    if (content || first.len) strlist_push(out, str_view(&line));
    str_free(&line);
}

static bool signature_name(StrView name) {
    if (sv_starts_with(name, SV_LIT("async def "))) name = sv_tail(name, 10);
    else if (sv_starts_with(name, SV_LIT("def "))) name = sv_tail(name, 4);
    else if (sv_starts_with(name, SV_LIT("class "))) name = sv_tail(name, 6);
    return identifier(name);
}

static void push_parameter(StrList *params, StrView text, bool comma) {
    Str param = str_from_cstr("    ");
    str_append(&param, trim(text));
    if (comma) str_push(&param, ',');
    strlist_push(params, str_view(&param));
    str_free(&param);
}

// Complete declaration headers split only at top-level argument commas.
static bool signature(const StrList *lines, size_t *row, size_t width, StrList *out) {
    if (*row != 0) return false;
    StrView line = str_view(&lines->items[0]);
    size_t open = sv_find_char(line, '(', 0);
    if (open == SV_NPOS || !signature_name(sv_sub(line, 0, open))) return false;

    size_t end = 0;
    while (end + 1 < lines->len && trim(str_view(&lines->items[end + 1])).len) ++end;
    bool fits = true;
    for (size_t i = 0; i <= end; ++i) {
        if (columns(str_view(&lines->items[i])) > width) fits = false;
    }
    if (fits) {
        for (; *row <= end; ++*row) strlist_push(out, str_view(&lines->items[*row]));
        return true;
    }

    Str source = STR_INIT;
    for (size_t i = 0; i <= end; ++i) {
        if (i) str_push(&source, ' ');
        str_append(&source, trim(str_view(&lines->items[i])));
    }
    StrList params = {0};
    size_t start = open + 1, close = SV_NPOS;
    int depth = 1;
    char quote = 0;
    bool escape = false;
    StrView text = str_view(&source);
    for (size_t i = start; i < text.len; ++i) {
        char c = text.ptr[i];
        if (quote) {
            if (escape) escape = false;
            else if (c == '\\') escape = true;
            else if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == ')' || c == ']' || c == '}') {
            if (--depth == 0) {
                close = i;
                break;
            }
        } else if (c == ',' && depth == 1) {
            push_parameter(&params, sv_sub(text, start, i - start), true);
            start = i + 1;
        }
    }
    if (close != SV_NPOS) {
        StrView last = trim(sv_sub(text, start, close - start));
        if (last.len) push_parameter(&params, last, false);
        strlist_push(out, sv_sub(text, 0, open + 1));
        for (size_t i = 0; i < params.len; ++i) strlist_push(out, str_view(&params.items[i]));
        strlist_push(out, sv_tail(text, close));
        *row = end + 1;
    }
    strlist_free(&params);
    str_free(&source);
    return close != SV_NPOS;
}

static void quote_paragraph(const StrList *lines, size_t *row, size_t margin, size_t width, StrList *out) {
    StrView line = str_view(&lines->items[*row]);
    Str prefix = str_from(sv_sub(line, 0, margin));
    str_append(&prefix, SV_LIT("> "));
    Str paragraph = str_from(trim(sv_tail(trim(line), 2)));
    while (++*row < lines->len) {
        StrView next = str_view(&lines->items[*row]);
        if (!sv_starts_with(next, str_view(&prefix))) break;
        str_push(&paragraph, ' ');
        str_append(&paragraph, trim(sv_tail(next, prefix.len)));
    }
    wrap(str_view(&paragraph), str_view(&prefix), str_view(&prefix), width, out);
    str_free(&paragraph);
    str_free(&prefix);
}

static bool literal_section(StrView text) {
    return sv_ends_with(text, SV_LIT("::")) || sv_starts_with(text, SV_LIT(".. code-block::")) ||
           sv_starts_with(text, SV_LIT(".. code::")) || sv_starts_with(text, SV_LIT(".. sourcecode::")) ||
           sv_starts_with(text, SV_LIT(".. math::"));
}

static bool example_title(StrView text) {
    StrView title = sv_sub(text, 0, sv_find_char(text, ':', 0));
    return sv_eq_cstr(title, "Examples") || sv_eq_cstr(title, "Example") ||
           sv_eq_cstr(title, "Usage") || sv_eq_cstr(title, "# Examples");
}

static void prose(const StrList *lines, size_t *row, size_t width, bool literal_pending, StrList *out) {
    StrView line = str_view(&lines->items[*row]);
    size_t margin = indent(line), list = list_prefix(line), field = field_prefix(line);
    size_t prefix = list ? list : field && field != SV_NPOS ? field : margin;
    size_t base = min_size(margin, width / 2);
    StrView first = sv_sub(line, 0, prefix);
    Str rest = STR_INIT;
    append_spaces(&rest, list ? min_size(columns(first), width / 2) : field ? min_size(base + 4, width / 2) : base);
    Str paragraph = str_from(sv_tail(line, prefix));
    while (++*row < lines->len && !literal_pending) {
        StrView next = str_view(&lines->items[*row]), text = trim(next);
        size_t next_margin = indent(next);
        if (!text.len || heading(lines, *row) || rule(next) || table(text) || fence_marker(text).len ||
            list_prefix(next) || field_prefix(next) || definition(next) || sv_starts_with(text, SV_LIT(">>>"))) break;
        if ((!list && !field && next_margin != margin) || next_margin < margin) break;
        str_push(&paragraph, ' ');
        str_append(&paragraph, text);
    }
    wrap(str_view(&paragraph), first, str_view(&rest), width, out);
    str_free(&paragraph);
    str_free(&rest);
}

static int clamp_columns(int width) { return width < 8 ? 8 : width > 240 ? 240 : width; }

Str python_doc_format(StrView input, int requested) {
    const size_t width = (size_t)clamp_columns(requested);
    StrList lines = split_lines(input), out = {0};
    StrView fence = {0};
    bool doctest = false, examples = false, example_code = false;
    size_t literal_indent = SV_NPOS, literal_pending = SV_NPOS;
    for (size_t row = 0; row < lines.len;) {
        StrView line = str_view(&lines.items[row]), text = trim(line);
        size_t margin = indent(line);
        StrView marker = fence_marker(text);
        if (fence.len) {
            strlist_push(&out, line);
            if (marker.len >= fence.len && marker.ptr[0] == fence.ptr[0] && sv_eq(text, marker)) fence = (StrView){0};
            ++row;
            continue;
        }
        if (marker.len) {
            fence = marker;
            strlist_push(&out, line);
            ++row;
            continue;
        }
        if (!text.len) {
            if (literal_indent != SV_NPOS || (out.len && out.items[out.len - 1].len)) strlist_push(&out, SV_LIT(""));
            doctest = false;
            example_code = false;
            ++row;
            continue;
        }
        if (literal_pending != SV_NPOS) {
            if (margin > literal_pending) literal_indent = literal_pending;
            literal_pending = SV_NPOS;
        }
        if (literal_indent != SV_NPOS) {
            if (margin > literal_indent) {
                strlist_push(&out, line);
                ++row;
                continue;
            }
            literal_indent = SV_NPOS;
        }
        if (sv_starts_with(text, SV_LIT(">>>"))) doctest = true;
        if (example_code && heading(&lines, row)) example_code = false;
        if (examples && code_start(text)) example_code = true;
        if (doctest || example_code || table(text)) {
            strlist_push(&out, line);
            if (examples && margin) literal_indent = margin - 1;
            ++row;
            continue;
        }
        if (signature(&lines, &row, width, &out)) continue;
        bool is_rule = rule(line);
        if (heading(&lines, row) || is_rule) {
            strlist_push(&out, line);
            if (!is_rule) examples = example_title(text);
            if (literal_section(text)) literal_pending = margin;
            ++row;
        } else if (definition(line)) {
            strlist_push(&out, line);
            ++row;
        } else if (sv_starts_with(text, SV_LIT("> "))) {
            quote_paragraph(&lines, &row, margin, width, &out);
        } else {
            if (sv_ends_with(text, SV_LIT("::"))) literal_pending = margin;
            prose(&lines, &row, width, literal_pending != SV_NPOS, &out);
        }
    }
    while (out.len && !out.items[out.len - 1].len) str_free(&out.items[--out.len]);
    Str result = STR_INIT;
    for (size_t i = 0; i < out.len; ++i) {
        if (result.len) str_push(&result, '\n');
        str_append(&result, str_view(&out.items[i]));
    }
    strlist_free(&out);
    strlist_free(&lines);
    return result;
}

int python_doc_columns(int requested, int screen_width, float char_width) {
    int limit = clamp_columns(requested);
    if (screen_width <= 0 || char_width <= 0.0f) return limit;
    float available = (float)(screen_width - 60) / char_width;
    if (available >= (float)limit) return limit;
    return available >= 8.0f ? (int)available : 8;
}
