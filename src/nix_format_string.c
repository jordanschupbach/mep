#include "nix_format_string.h"

#include "base/array.h"

typedef ARRAY(NixFmtSyntaxStringPart) Parts;
typedef ARRAY(NixFmtStrLine) Lines;

static char byte_at(StrView source, size_t pos) { return pos < source.len ? source.ptr[pos] : '\0'; }

static bool alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

size_t nixfmt_path_text_end(StrView source, size_t pos) {
    while (pos < source.len) {
        const char c = source.ptr[pos];
        if (!alnum(c) && c != '.' && c != '_' && c != '-' && c != '+' && c != '~') break;
        ++pos;
    }
    return pos;
}

size_t nixfmt_uri_end(StrView source, size_t start) {
    size_t pos = start;
    while (pos < source.len) {
        const char c = source.ptr[pos];
        if (!alnum(c) && c != '-' && c != '.' && c != '+') break;
        ++pos;
    }
    if (pos == start || byte_at(source, pos) != ':') return start;
    const size_t body = ++pos;
    while (pos < source.len) {
        const char c = source.ptr[pos];
        if (!alnum(c) && (c == '\0' || !strchr("~!@$%&*-=_+:',./?", c))) break;
        ++pos;
    }
    return pos == body ? start : pos;
}

static size_t simple_text_end(StrView source, size_t pos) {
    while (pos < source.len) {
        const char c = source.ptr[pos];
        const char next = byte_at(source, pos + 1);
        if (c == '\\') {
            if (pos + 1 >= source.len) break;
            pos += 2;
        } else if (c == '$' && next == '$') {
            pos += 2;
        } else if (c == '"' || (c == '$' && next == '{')) {
            break;
        } else {
            ++pos;
        }
    }
    return pos;
}

static size_t indented_text_end(StrView source, size_t pos) {
    while (pos < source.len) {
        const char c = source.ptr[pos];
        const char next = byte_at(source, pos + 1);
        if (c != '$' && c != '\'' && c != '\n') {
            ++pos;
        } else if (c == '$' && pos + 1 < source.len && next != '{' && next != '\'' && next != '\n') {
            pos += 2;
        } else if (c == '\'' && pos + 1 < source.len && next != '\'' && next != '$' && next != '\n') {
            pos += 2;
        } else if (c == '\'' && next == '\'' && (byte_at(source, pos + 2) == '$' || byte_at(source, pos + 2) == '\'')) {
            pos += 3;
        } else if (c == '\'' && next == '\'' && byte_at(source, pos + 2) == '\\') {
            pos += 3;
            if (pos < source.len && source.ptr[pos] != '\n') ++pos;
        } else if ((c == '$' && next != '{') || (c == '\'' && next != '\'')) {
            ++pos;
        } else {
            break;
        }
    }
    return pos;
}

size_t nixfmt_string_text_end(StrView source, size_t pos, bool indented) {
    return indented ? indented_text_end(source, pos) : simple_text_end(source, pos);
}

static size_t leading_spaces(StrView text) {
    size_t i = 0;
    while (i < text.len && text.ptr[i] == ' ') ++i;
    return i;
}

static bool empty_line(NixFmtStrLine line) {
    if (line.count == 0) return true;
    const NixFmtSyntaxStringPart first = line.items[0];
    return line.count == 1 && !first.interp && leading_spaces(first.text) == first.text.len;
}

static NixFmtStrLine copy_parts(Arena *arena, const NixFmtSyntaxStringPart *parts, size_t count) {
    if (!count) return (NixFmtStrLine){0};
    NixFmtSyntaxStringPart *copy = arena_alloc(arena, xmul(count, sizeof(*copy)));
    memcpy(copy, parts, count * sizeof(*copy));
    return (NixFmtStrLine){copy, count};
}

static void normalize(Arena *arena, Parts *out, NixFmtStrLine line) {
    for (size_t i = 0; i < line.count;) {
        const NixFmtSyntaxStringPart first = line.items[i];
        if (first.interp) {
            array_push(out, first);
            ++i;
            continue;
        }
        const size_t start = i++;
        size_t size = first.text.len;
        while (i < line.count && !line.items[i].interp) size += line.items[i++].text.len;
        if (!size) continue;
        if (size == first.text.len) {
            array_push(out, first);
            continue;
        }
        char *joined = arena_alloc(arena, size);
        size_t written = 0;
        for (size_t j = start; j < i; ++j) {
            const StrView part = line.items[j].text;
            if (part.len) memcpy(joined + written, part.ptr, part.len);
            written += part.len;
        }
        array_push(out, ((NixFmtSyntaxStringPart){.text = sv_make(joined, size)}));
    }
}

static NixFmtStrLine normalize_line(Arena *arena, NixFmtStrLine line) {
    Parts normalized = ARRAY_INIT;
    normalize(arena, &normalized, line);
    const NixFmtStrLine result = copy_parts(arena, normalized.items, normalized.len);
    array_free(&normalized);
    return result;
}

static void finish_line(Arena *arena, Lines *out, Parts *pending) {
    const NixFmtStrLine line = normalize_line(arena, (NixFmtStrLine){pending->items, pending->len});
    array_push(out, line);
    array_clear(pending);
}

static void split_line(Arena *arena, Lines *out, NixFmtStrLine line) {
    Parts pending = ARRAY_INIT;
    for (size_t i = 0; i < line.count; ++i) {
        const NixFmtSyntaxStringPart part = line.items[i];
        if (part.interp) {
            array_push(&pending, part);
            continue;
        }
        for (size_t start = 0;;) {
            const size_t newline = sv_find_char(part.text, '\n', start);
            const size_t end = newline == SV_NPOS ? part.text.len : newline;
            if (end != start)
                array_push(&pending, ((NixFmtSyntaxStringPart){.text = sv_sub(part.text, start, end - start)}));
            if (newline == SV_NPOS) break;
            finish_line(arena, out, &pending);
            start = newline + 1;
        }
    }
    finish_line(arena, out, &pending);
    array_free(&pending);
}

static void split_indented(Arena *arena, Lines *out, NixFmtStrLines input) {
    if (!input.count) return;
    NixFmtStrLine *prepared = arena_alloc(arena, xmul(input.count, sizeof(*prepared)));
    memcpy(prepared, input.items, input.count * sizeof(*prepared));
    size_t start = 0;
    prepared[0] = normalize_line(arena, prepared[0]);
    if (input.count > 1 && empty_line(prepared[0])) ++start;

    const size_t last = input.count - 1;
    prepared[last] = normalize_line(arena, prepared[last]);
    if (empty_line(prepared[last])) prepared[last] = (NixFmtStrLine){0};

    size_t indent = SIZE_MAX;
    for (size_t i = start; i < input.count; ++i) {
        if (empty_line(prepared[i])) continue;
        const NixFmtSyntaxStringPart first = prepared[i].items[0];
        const size_t width = first.interp ? 0 : leading_spaces(first.text);
        if (width < indent) indent = width;
    }
    Parts trimmed = ARRAY_INIT;
    for (size_t i = start; i < input.count; ++i) {
        NixFmtStrLine line = prepared[i];
        if (indent == SIZE_MAX) line = (NixFmtStrLine){0};
        if (indent != 0 && line.count && !line.items[0].interp) {
            array_reserve(&trimmed, line.count);
            memcpy(trimmed.items, line.items, line.count * sizeof(*trimmed.items));
            trimmed.len = line.count;
            StrView *text = &trimmed.items[0].text;
            *text = leading_spaces(*text) >= indent ? sv_tail(*text, indent) : (StrView){0};
            line.items = trimmed.items;
        }
        split_line(arena, out, line);
    }
    array_free(&trimmed);
}

static bool can_use_simple(const Lines *lines) {
    if (lines->len > 1) return false;
    for (size_t i = 0; i < lines->len; ++i) {
        const NixFmtStrLine line = lines->items[i];
        for (size_t j = 0; j < line.count; ++j) {
            const NixFmtSyntaxStringPart part = line.items[j];
            if (!part.interp && sv_find_any(part.text, "\"\\", 0) != SV_NPOS) return false;
        }
    }
    return true;
}

static StrView simple_escapes(Arena *arena, StrView text) {
    if (sv_find(text, SV_LIT("''"), 0) == SV_NPOS) return text;
    char *rewritten = arena_alloc(arena, text.len);
    size_t end = 0;
    for (size_t i = 0; i < text.len;) {
        const StrView suffix = sv_tail(text, i);
        if (sv_starts_with(suffix, SV_LIT("''$"))) {
            rewritten[end++] = '\\';
            rewritten[end++] = '$';
            i += 3;
        } else if (sv_starts_with(suffix, SV_LIT("'''"))) {
            rewritten[end++] = '\'';
            rewritten[end++] = '\'';
            i += 3;
        } else {
            rewritten[end++] = text.ptr[i++];
        }
    }
    return sv_make(rewritten, end);
}

NixFmtStrLines nixfmt_normalize_string(Arena *arena, NixFmtStrLines input, NixFmtStringMode mode,
                                           bool *simple_string) {
    Lines lines = ARRAY_INIT;
    if (mode == NIX_FMT_STRING_INDENTED) {
        split_indented(arena, &lines, input);
    } else {
        for (size_t i = 0; i < input.count; ++i) {
            if (mode == NIX_FMT_STRING_PATH)
                array_push(&lines, normalize_line(arena, input.items[i]));
            else
                split_line(arena, &lines, input.items[i]);
        }
    }

    if (simple_string) {
        *simple_string = mode == NIX_FMT_STRING_SIMPLE || (mode == NIX_FMT_STRING_INDENTED && can_use_simple(&lines));
        if (mode == NIX_FMT_STRING_INDENTED && *simple_string) {
            for (size_t i = 0; i < lines.len; ++i) {
                NixFmtStrLine *line = &lines.items[i];
                if (!line->count) continue;
                NixFmtSyntaxStringPart *parts = arena_alloc(arena, xmul(line->count, sizeof(*parts)));
                memcpy(parts, line->items, line->count * sizeof(*parts));
                for (size_t j = 0; j < line->count; ++j)
                    if (!parts[j].interp) parts[j].text = simple_escapes(arena, parts[j].text);
                line->items = parts;
            }
        }
    }

    NixFmtStrLines result = {0};
    if (lines.len) {
        NixFmtStrLine *copy = arena_alloc(arena, xmul(lines.len, sizeof(*copy)));
        memcpy(copy, lines.items, lines.len * sizeof(*copy));
        result = (NixFmtStrLines){copy, lines.len};
    }
    array_free(&lines);
    return result;
}
