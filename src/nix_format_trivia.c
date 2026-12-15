#include "nix_format_trivia.h"

typedef enum RawKind { RAW_NEWLINES, RAW_LINE_COMMENT, RAW_BLOCK_COMMENT, RAW_ANNOTATION } RawKind;

typedef struct RawTrivia {
    RawKind kind;
    int n, column;
    bool doc;
    Str text;
    StrList lines;
} RawTrivia;

typedef ARRAY(RawTrivia) RawList;

size_t nixfmt_space_at(StrView source, size_t i) {
    if (i >= source.len) return 0;
    const unsigned char *p = (const unsigned char *)source.ptr + i;
    if (*p == ' ' || (*p >= 0x09 && *p <= 0x0d)) return 1;
    const size_t remaining = source.len - i;
    if (remaining >= 2 && p[0] == 0xc2 && p[1] == 0xa0) return 2;
    if (remaining < 3) return 0;
    if (p[0] == 0xe1 && p[1] == 0x9a && p[2] == 0x80) return 3;
    if (p[0] == 0xe2 && p[1] == 0x80 && ((p[2] >= 0x80 && p[2] <= 0x8a) || p[2] == 0xaf)) return 3;
    if (p[0] == 0xe2 && p[1] == 0x81 && p[2] == 0x9f) return 3;
    if (p[0] == 0xe3 && p[1] == 0x80 && p[2] == 0x80) return 3;
    return 0;
}

size_t nixfmt_space_before(StrView source, size_t end) {
    for (size_t n = 1; n <= 3 && n <= end; ++n) {
        if (nixfmt_space_at(source, end - n) == n) return n;
    }
    return 0;
}

static char byte_at(StrView source, size_t i) { return i < source.len ? source.ptr[i] : '\0'; }

size_t nixfmt_horizontal_end(StrView source, size_t offset) {
    while (byte_at(source, offset) != '\n' && byte_at(source, offset) != '\r') {
        const size_t n = nixfmt_space_at(source, offset);
        if (n == 0) break;
        offset += n;
    }
    return offset;
}

static StrView strip_end(StrView text) {
    size_t n;
    while ((n = nixfmt_space_before(text, text.len))) text.len -= n;
    return text;
}

static StrView strip_start(StrView text) {
    size_t i = 0, n;
    while ((n = nixfmt_space_at(text, i))) i += n;
    return i ? sv_tail(text, i) : text;
}

StrView nixfmt_strip_space(StrView source) { return strip_end(strip_start(source)); }

static size_t leading_spaces(StrView text) {
    size_t n = 0;
    while (n < text.len && text.ptr[n] == ' ') ++n;
    return n;
}

static void trim_lines(StrList *lines) {
    for (size_t i = 0; i < lines->len; ++i) {
        Str *line = &lines->items[i];
        str_truncate(line, strip_end(str_view(line)).len);
    }
    while (lines->len && lines->items[lines->len - 1].len == 0) str_free(&lines->items[--lines->len]);
}

static void remove_stars(StrList *lines, size_t column) {
    for (size_t i = 1; i < lines->len; ++i) {
        const StrView line = str_view(&lines->items[i]);
        if (leading_spaces(line) != column + 1 || byte_at(line, column + 1) != '*') return;
    }
    for (size_t i = 1; i < lines->len; ++i) {
        Str *line = &lines->items[i];
        memmove(line->ptr + column, line->ptr + column + 2, line->len - column - 1);
        line->len -= 2;
    }
}

static StrList block_lines(StrView raw, size_t column) {
    StrList lines = {0};
    for (size_t start = 0; start < raw.len;) {
        const size_t newline = sv_find_char(raw, '\n', start);
        size_t end = newline == SV_NPOS ? raw.len : newline;
        if (newline != SV_NPOS && end > start && raw.ptr[end - 1] == '\r') --end;
        strlist_push(&lines, sv_sub(raw, start, end - start));
        if (newline == SV_NPOS) break;
        start = newline + 1;
    }
    trim_lines(&lines);
    remove_stars(&lines, column);
    trim_lines(&lines);
    if (!lines.len) return lines;

    size_t indent = column + (str_cstr(&lines.items[0])[0] == ' ' ? 3u : 2u);
    for (size_t i = 1; i < lines.len; ++i) {
        const StrView line = str_view(&lines.items[i]);
        const size_t spaces = leading_spaces(line);
        if (spaces != line.len && spaces < indent) indent = spaces;
    }
    str_set(&lines.items[0], nixfmt_strip_space(str_view(&lines.items[0])));
    for (size_t i = 1; i < lines.len; ++i) {
        Str *line = &lines.items[i];
        const StrView text = str_view(line);
        const StrView trimmed = leading_spaces(text) >= indent ? sv_tail(text, indent) : strip_start(text);
        str_set(line, trimmed);
    }

    size_t drop = 0;
    while (drop < lines.len && lines.items[drop].len == 0) str_free(&lines.items[drop++]);
    if (drop) {
        lines.len -= drop;
        memmove(lines.items, lines.items + drop, lines.len * sizeof(*lines.items));
    }
    return lines;
}

static int source_column(StrView source, const size_t *starts, size_t count, size_t offset) {
    size_t first = 0, last = count;
    while (first < last) {
        const size_t mid = first + (last - first) / 2;
        if (starts[mid] <= offset) first = mid + 1;
        else last = mid;
    }
    const size_t start = first ? starts[first - 1] : 0;
    int column = 1;
    for (size_t i = start; i < offset; ++i) {
        const unsigned char c = (unsigned char)source.ptr[i];
        if ((c & 0xc0) == 0x80) continue;
        column += c == '\t' ? 8 - (column - 1) % 8 : 1;
    }
    return column;
}

static size_t newline_end(StrView source, size_t pos) {
    if (byte_at(source, pos) == '\n') return pos + 1;
    if (byte_at(source, pos) == '\r' && byte_at(source, pos + 1) == '\n') return pos + 2;
    return pos;
}

static bool annotation_word(StrView text) {
    if (!text.len || text.len > 30) return false;
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '+' || c == '.' || c == '_') continue;
        return false;
    }
    return true;
}

static bool find_block(StrView source, size_t *offset, const size_t *starts, size_t count, RawTrivia *raw) {
    const size_t column = (size_t)(source_column(source, starts, count, *offset) - 1);
    size_t start = *offset + 2;
    const bool doc = byte_at(source, start) == '*' && start + 1 < source.len && byte_at(source, start + 1) != '/';
    if (doc) ++start;
    const size_t end = sv_find(source, SV_LIT("*/"), start);
    if (end == SV_NPOS) return false;
    *offset = nixfmt_horizontal_end(source, end + 2);

    raw->kind = RAW_BLOCK_COMMENT;
    raw->doc = doc;
    raw->lines = block_lines(sv_sub(source, start, end - start), column);
    if (doc || raw->lines.len != 1) return true;
    const size_t next = nixfmt_horizontal_end(source, newline_end(source, *offset));
    if (byte_at(source, next) != '"' && !sv_starts_with(sv_tail(source, next), SV_LIT("''"))) return true;

    const StrView text = nixfmt_strip_space(str_view(&raw->lines.items[0]));
    if (annotation_word(text)) {
        raw->kind = RAW_ANNOTATION;
        raw->text = str_from(text);
        strlist_free(&raw->lines);
    }
    return true;
}

static bool read_raw(StrView source, size_t *offset, const size_t *starts, size_t count, RawTrivia *raw) {
    const size_t start = *offset;
    const char ch = byte_at(source, start);
    if (ch == '/' && byte_at(source, start + 1) == '*') return find_block(source, offset, starts, count, raw);
    if (ch == '#') {
        size_t end = start + 1;
        while (end < source.len && source.ptr[end] != '\n' && source.ptr[end] != '\r') ++end;
        raw->kind = RAW_LINE_COMMENT;
        raw->column = source_column(source, starts, count, start);
        raw->text = str_from(strip_end(sv_sub(source, start + 1, end - start - 1)));
        *offset = nixfmt_horizontal_end(source, end);
        return true;
    }
    size_t pos = start;
    size_t next;
    while ((next = newline_end(source, pos)) != pos) {
        ++raw->n;
        pos = nixfmt_horizontal_end(source, next);
    }
    if (pos == start) return false;
    *offset = pos;
    raw->kind = RAW_NEWLINES;
    return true;
}

static bool can_trail(const RawTrivia *raw) {
    return raw->kind == RAW_LINE_COMMENT || (raw->kind == RAW_BLOCK_COMMENT && !raw->doc && raw->lines.len <= 1);
}

static size_t trailing_count(const RawList *raw, int next_column) {
    size_t n = 0;
    while (n < raw->len && can_trail(&raw->items[n])) ++n;
    if (n != 1 || raw->items[0].kind != RAW_LINE_COMMENT || raw->len < 2 ||
        raw->items[1].kind != RAW_NEWLINES || raw->items[1].n != 1) return n;
    const int column = raw->items[0].column;
    if (raw->len == 2 && column == next_column) return 0;
    if (raw->len >= 3 && raw->items[2].kind == RAW_LINE_COMMENT && raw->items[2].column == column) return 0;
    return n;
}

static void append_trailing(Str *trailing, const RawTrivia *raw) {
    StrView text = {0};
    if (raw->kind == RAW_LINE_COMMENT) text = str_view(&raw->text);
    else if (raw->lines.len == 1) text = str_view(&raw->lines.items[0]);
    text = nixfmt_strip_space(text);
    if (!text.len) return;
    if (trailing->len) str_push(trailing, ' ');
    str_append(trailing, text);
}

static void append_leading(NixFmtTriviaRun *run, RawTrivia *raw) {
    NixFmtTrivia trivia = {0};
    switch (raw->kind) {
        case RAW_NEWLINES:
            if (raw->n == 1) return;
            trivia.kind = NIX_FMT_EMPTY_LINE;
            break;
        case RAW_LINE_COMMENT:
        case RAW_ANNOTATION:
            trivia.kind = raw->kind == RAW_LINE_COMMENT ? NIX_FMT_LINE_COMMENT : NIX_FMT_LANG_ANNOTATION;
            trivia.text = raw->text;
            raw->text = (Str)STR_INIT;
            break;
        case RAW_BLOCK_COMMENT:
            if (!raw->lines.len) return;
            if (!raw->doc && raw->lines.len == 1) {
                trivia.kind = NIX_FMT_LINE_COMMENT;
                str_push(&trivia.text, ' ');
                str_append(&trivia.text, nixfmt_strip_space(str_view(&raw->lines.items[0])));
            } else {
                trivia.kind = NIX_FMT_BLOCK_COMMENT;
                trivia.doc = raw->doc;
                trivia.lines = raw->lines;
                raw->lines = (StrList){0};
            }
            break;
    }
    array_push(&run->leading, trivia);
}

NixFmtTriviaRun nixfmt_read_trivia(StrView source, size_t *offset, const size_t *line_starts, size_t line_count,
                                  bool split_trailing) {
    NixFmtTriviaRun run = {0};
    RawList raw = ARRAY_INIT;
    for (;;) {
        RawTrivia item = {0};
        if (!read_raw(source, offset, line_starts, line_count, &item)) break;
        array_push(&raw, item);
    }
    const size_t n = split_trailing ? trailing_count(&raw, source_column(source, line_starts, line_count, *offset)) : 0;
    for (size_t i = 0; i < raw.len; ++i) {
        RawTrivia *item = &raw.items[i];
        if (i < n) append_trailing(&run.trailing, item);
        else append_leading(&run, item);
        str_free(&item->text);
        strlist_free(&item->lines);
    }
    array_free(&raw);
    return run;
}

void nixfmt_trivia_free(NixFmtTriviaRun *run) {
    for (size_t i = 0; i < run->leading.len; ++i) {
        str_free(&run->leading.items[i].text);
        strlist_free(&run->leading.items[i].lines);
    }
    array_free(&run->leading);
    str_free(&run->trailing);
}
