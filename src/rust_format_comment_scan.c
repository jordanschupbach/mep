// Character classifier ported from rustfmt (MIT OR Apache-2.0).
#include "rust_format_comment_scan.h"

#include "rust_lex_text.h"
#include "rust_format_text.h"

enum {
    SCAN_Normal,
    SCAN_LitString,
    SCAN_LitStringEscape,
    SCAN_LitRawString,
    SCAN_RawStringPrefix,
    SCAN_RawStringSuffix,
    SCAN_LitChar,
    SCAN_LitCharEscape,
    SCAN_BlockComment,
    SCAN_StringInBlockComment,
    SCAN_BlockCommentOpening,
    SCAN_BlockCommentClosing,
    SCAN_LineComment,
};

static void set(RustFormatCommentScan* scan, uint8_t status, uint32_t depth) {
    scan->status = status;
    scan->depth = depth;
}

/* Each peek within one next call looks one character farther ahead. */
static uint32_t peek(RustFormatCommentScan* scan) {
    if (scan->peek >= scan->input.len) return UINT32_MAX;
    size_t len;
    uint32_t c = rust_lex_decode_utf8(scan->input.ptr, scan->input.len, scan->peek, &len);
    scan->peek += len;
    return c;
}

static bool raw_string_suffix(RustFormatCommentScan* scan, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (peek(scan) != '#') return false;
    }
    return true;
}

static uint8_t classified(RustFormatScannedChar* out, uint8_t kind) {
    out->kind = kind;
    return RUST_SCAN_CHAR;
}

bool rust_format_comment_scan_normal(const RustFormatCommentScan* scan) {
    return scan->status == SCAN_Normal;
}

uint8_t rust_format_comment_next(RustFormatCommentScan* scan, RustFormatScannedChar* out) {
    if (scan->pos >= scan->input.len) return RUST_SCAN_DONE;
    size_t len;
    uint32_t chr = rust_lex_decode_utf8(scan->input.ptr, scan->input.len, scan->pos, &len);
    *out = (RustFormatScannedChar){RUST_COMMENT_NORMAL, scan->pos, chr, len};
    scan->pos += len;
    scan->peek = scan->pos;
    uint8_t char_kind = RUST_COMMENT_NORMAL;
    switch (scan->status) {
        case SCAN_LitRawString: {
            uint32_t sharps = scan->depth;
            char_kind = RUST_CODE_STRING;
            if (chr == '"') {
                if (sharps == 0) {
                    char_kind = RUST_COMMENT_NORMAL;
                    set(scan, SCAN_Normal, 0);
                } else if (raw_string_suffix(scan, sharps)) {
                    set(scan, SCAN_RawStringSuffix, sharps);
                } else {
                    set(scan, SCAN_LitRawString, sharps);
                }
            }
            break;
        }
        case SCAN_RawStringPrefix: {
            char_kind = RUST_CODE_STRING;
            if (chr == '#')
                set(scan, SCAN_RawStringPrefix, scan->depth + 1);
            else if (chr == '"')
                set(scan, SCAN_LitRawString, scan->depth);
            else
                set(scan, SCAN_Normal, 0);  // Unreachable.
            break;
        }
        case SCAN_RawStringSuffix: {
            if (chr == '#') {
                if (scan->depth == 1) {
                    set(scan, SCAN_Normal, 0);
                } else {
                    char_kind = RUST_CODE_STRING;
                    set(scan, SCAN_RawStringSuffix, scan->depth - 1);
                }
            } else {
                set(scan, SCAN_Normal, 0);  // Unreachable
            }
            break;
        }
        case SCAN_LitString:
            char_kind = RUST_CODE_STRING;
            if (chr == '"')
                set(scan, SCAN_Normal, 0);
            else if (chr == '\\')
                set(scan, SCAN_LitStringEscape, 0);
            break;
        case SCAN_LitStringEscape:
            char_kind = RUST_CODE_STRING;
            set(scan, SCAN_LitString, 0);
            break;
        case SCAN_LitChar:
            if (chr == '\\')
                set(scan, SCAN_LitCharEscape, 0);
            else if (chr == '\'')
                set(scan, SCAN_Normal, 0);
            break;
        case SCAN_LitCharEscape: set(scan, SCAN_LitChar, 0); break;
        case SCAN_Normal:
            switch (chr) {
                case 'r': {
                    uint32_t p = peek(scan);
                    if ((p == '#' || p == '"')) {
                        char_kind = RUST_CODE_STRING;
                        set(scan, SCAN_RawStringPrefix, 0);
                    } else {
                        set(scan, SCAN_Normal, 0);
                    }
                    break;
                }
                case '"':
                    char_kind = RUST_CODE_STRING;
                    set(scan, SCAN_LitString, 0);
                    break;
                case '\'': {
                    // HACK: Work around mut borrow. (Two successive MultiPeek peeks: the
                    // second one sees the char after the next.)
                    uint32_t p1 = peek(scan);
                    if (p1 == '\\') {
                        set(scan, SCAN_LitChar, 0);
                        return classified(out, char_kind);
                    }
                    uint32_t p2 = peek(scan);
                    if (p2 == '\'')
                        set(scan, SCAN_LitChar, 0);
                    else
                        set(scan, SCAN_Normal, 0);
                    break;
                }
                case '/': {
                    uint32_t p = peek(scan);
                    if (p == '*') {
                        set(scan, SCAN_BlockCommentOpening, 1);
                        return classified(out, RUST_COMMENT_START);
                    }
                    if (p == '/') {
                        set(scan, SCAN_LineComment, 0);
                        return classified(out, RUST_COMMENT_START);
                    }
                    set(scan, SCAN_Normal, 0);
                    break;
                }
                default: set(scan, SCAN_Normal, 0); break;
            }
            break;
        case SCAN_StringInBlockComment: {
            uint32_t deepness = scan->depth;
            char_kind = RUST_COMMENT_STRING;
            if (chr == '"') {
                set(scan, SCAN_BlockComment, deepness);
            } else if (chr == '*') {
                uint32_t p = peek(scan);
                if (p == '/') {
                    char_kind = RUST_COMMENT_BODY;
                    set(scan, SCAN_BlockCommentClosing, deepness - 1);
                }
            }
            break;
        }
        case SCAN_BlockComment: {
            uint32_t deepness = scan->depth;
            if (deepness == 0) return RUST_SCAN_BAD_DEPTH;
            char_kind = RUST_COMMENT_BODY;
            uint32_t p = peek(scan);
            if (p == '/' && chr == '*') {
                set(scan, SCAN_BlockCommentClosing, deepness - 1);
            } else if (p == '*' && chr == '/') {
                set(scan, SCAN_BlockCommentOpening, deepness + 1);
            } else if (chr == '"') {
                set(scan, SCAN_StringInBlockComment, deepness);
            }
            break;
        }
        case SCAN_BlockCommentOpening:
            if (chr != '*') return RUST_SCAN_BAD_OPEN;
            set(scan, SCAN_BlockComment, scan->depth);
            return classified(out, RUST_COMMENT_BODY);
        case SCAN_BlockCommentClosing:
            if (chr != '/') return RUST_SCAN_BAD_CLOSE;
            if (scan->depth == 0) {
                set(scan, SCAN_Normal, 0);
                return classified(out, RUST_COMMENT_END);
            }
            set(scan, SCAN_BlockComment, scan->depth);
            return classified(out, RUST_COMMENT_BODY);
        case SCAN_LineComment:
            if (chr == '\n') {
                set(scan, SCAN_Normal, 0);
                return classified(out, RUST_COMMENT_END);
            }
            return classified(out, RUST_COMMENT_BODY);
    }
    return classified(out, char_kind);
}

static bool searchable(uint8_t kind) { return kind == RUST_COMMENT_NORMAL || kind == RUST_CODE_STRING; }

bool rust_format_class_is_comment(uint8_t kind) {
    return kind >= RUST_COMMENT_START && kind <= RUST_COMMENT_STRING;
}

static uint8_t find_uncommented(StrView source, StrView pattern, size_t* offset) {
    RustFormatCommentScan scan = {.input = source};
    RustFormatScannedChar ch;
    size_t needle = 0;
    uint8_t status;
    while ((status = rust_format_comment_next(&scan, &ch)) == RUST_SCAN_CHAR) {
        if (needle >= pattern.len) {
            *offset = ch.pos - pattern.len;
            return RUST_SCAN_CHAR;
        }
        size_t width;
        uint32_t c = rust_lex_decode_utf8(pattern.ptr, pattern.len, needle, &width);
        needle += width;
        if (!searchable(ch.kind) || ch.codepoint != c) needle = 0;
    }
    if (status != RUST_SCAN_DONE || needle < pattern.len) return status;
    *offset = source.len - pattern.len;
    return RUST_SCAN_CHAR;
}

uint8_t rust_format_find_uncommented(StrView source, StrView pattern, bool last, size_t* offset) {
    uint8_t status = find_uncommented(source, pattern, offset);
    if (!last || status != RUST_SCAN_CHAR) return status;
    for (;;) {
        if (*offset >= source.len) return RUST_SCAN_BAD_BOUNDARY;
        size_t start = *offset + 1;
        if (start < source.len && ((unsigned char)source.ptr[start] & 0xc0) == 0x80)
            return RUST_SCAN_BAD_BOUNDARY;
        size_t next;
        status = find_uncommented(sv_tail(source, start), pattern, &next);
        if (status == RUST_SCAN_DONE) return RUST_SCAN_CHAR;
        if (status != RUST_SCAN_CHAR) return status;
        *offset = start + next;
    }
}

uint8_t rust_format_find_comment_end(StrView source, size_t* offset) {
    RustFormatCommentScan scan = {.input = source};
    RustFormatScannedChar ch;
    uint8_t status;
    while ((status = rust_format_comment_next(&scan, &ch)) == RUST_SCAN_CHAR) {
        if (searchable(ch.kind)) {
            *offset = ch.pos;
            return RUST_SCAN_CHAR;
        }
    }
    if (status != RUST_SCAN_DONE || !rust_format_comment_scan_normal(&scan)) return status;
    *offset = source.len;
    return RUST_SCAN_CHAR;
}

uint8_t rust_format_contains_comment(StrView source) {
    RustFormatCommentScan scan = {.input = source};
    RustFormatScannedChar ch;
    uint8_t status;
    while ((status = rust_format_comment_next(&scan, &ch)) == RUST_SCAN_CHAR) {
        if (rust_format_class_is_comment(ch.kind)) return RUST_SCAN_CHAR;
    }
    return status;
}

uint8_t rust_format_comment_line(RustFormatCommentScan* scan, StrView* line, uint8_t* kind) {
    RustFormatScannedChar ch;
    uint8_t status = rust_format_comment_next(scan, &ch);
    if (status != RUST_SCAN_CHAR) return status;

    size_t start = ch.pos;
    uint8_t first = ch.kind;
    size_t end;
    for (;;) {
        *kind = ch.kind;
        if (ch.codepoint == '\n') {
            if (first == RUST_COMMENT_NORMAL && ch.kind == RUST_CODE_STRING) *kind = RUST_CODE_STRING_START;
            else if (first == RUST_CODE_STRING && ch.kind == RUST_COMMENT_NORMAL) *kind = RUST_CODE_STRING_END;
            else if (first == RUST_COMMENT_BODY && ch.kind == RUST_COMMENT_STRING) *kind = RUST_COMMENT_STRING_START;
            else if (first == RUST_COMMENT_STRING && ch.kind == RUST_COMMENT_BODY) *kind = RUST_COMMENT_STRING_END;
            end = ch.pos;
            break;
        }
        status = rust_format_comment_next(scan, &ch);
        if (status != RUST_SCAN_CHAR) {
            if (status != RUST_SCAN_DONE) return status;
            end = scan->pos;
            break;
        }
    }
    if (end > start && scan->input.ptr[end - 1] == '\r') --end;
    *line = sv_sub(scan->input, start, end - start);
    return RUST_SCAN_CHAR;
}

static bool inside_comment(uint8_t kind) {
    return kind == RUST_COMMENT_BODY || (kind >= RUST_COMMENT_STRING_START && kind <= RUST_COMMENT_STRING);
}

static uint8_t ungrouped_slices(StrView source, RustFormatCommentSlice emit, void* context) {
    RustFormatCommentScan scan = {.input = source};
    RustFormatScannedChar peeked;
    uint8_t status = rust_format_comment_next(&scan, &peeked);
    while (status == RUST_SCAN_CHAR) {
        RustFormatScannedChar first = peeked;
        status = rust_format_comment_next(&scan, &peeked);
        if (searchable(first.kind)) {
            while (status == RUST_SCAN_CHAR && !rust_format_class_is_comment(peeked.kind))
                status = rust_format_comment_next(&scan, &peeked);
        } else if (first.kind == RUST_COMMENT_START) {
            while (status == RUST_SCAN_CHAR) {
                bool inside = inside_comment(peeked.kind);
                status = rust_format_comment_next(&scan, &peeked);
                if (!inside) break;
            }
        } else {
            return RUST_SCAN_BAD_SLICE;
        }
        if (status != RUST_SCAN_CHAR && status != RUST_SCAN_DONE) return status;
        size_t end = status == RUST_SCAN_CHAR ? peeked.pos : source.len;
        emit(context, rust_format_class_is_comment(first.kind), first.pos, sv_sub(source, first.pos, end - first.pos));
    }
    return status;
}

uint8_t rust_format_comment_slices(StrView source, bool grouped, RustFormatCommentSlice emit, void* context) {
    if (!grouped) return ungrouped_slices(source, emit, context);

    bool last_comment = true;
    size_t start = 0;
    while (start < source.len) {
        size_t end = start;
        size_t whitespace = SV_NPOS;
        StrView rest = sv_tail(source, start);
        RustFormatCommentScan scan = {.input = rest};
        RustFormatScannedChar ch;
        uint8_t status;
        while ((status = rust_format_comment_next(&scan, &ch)) == RUST_SCAN_CHAR) {
            bool connector = !last_comment && sv_starts_with(rest, SV_LIT("//")) &&
                             (ch.codepoint == ' ' || ch.codepoint == '\t');
            if (connector && whitespace == SV_NPOS) whitespace = ch.pos;
            if (!connector && rust_format_class_is_comment(ch.kind) == last_comment) {
                end = start + (whitespace == SV_NPOS ? ch.pos : whitespace);
                break;
            }
            if (!connector) whitespace = SV_NPOS;
        }
        if (status != RUST_SCAN_CHAR && status != RUST_SCAN_DONE) return status;

        /* The original lookahead consumes one more character after a split. */
        status = rust_format_comment_next(&scan, &ch);
        if (status != RUST_SCAN_CHAR && status != RUST_SCAN_DONE) return status;
        if (status == RUST_SCAN_DONE && end == start)
            end = whitespace == SV_NPOS ? source.len : start + whitespace;
        last_comment = !last_comment;
        emit(context, last_comment, start, sv_sub(source, start, end - start));
        start = end;
    }
    return RUST_SCAN_DONE;
}

uint8_t rust_format_filter_code(Str* out, StrView source) {
    RustFormatCommentScan scan = {.input = source};
    StrView line;
    uint8_t kind, status;
    while ((status = rust_format_comment_line(&scan, &line, &kind)) == RUST_SCAN_CHAR) {
        if (kind == RUST_COMMENT_NORMAL || kind >= RUST_CODE_STRING) {
            str_append(out, line);
            str_push(out, '\n');
        }
    }
    if (!sv_ends_with(source, SV_LIT("\n")) && sv_ends_with(str_view(out), SV_LIT("\n")))
        str_truncate(out, out->len - 1);
    return status;
}

uint8_t rust_format_filtered_fits(StrView source, size_t width, size_t max_width, size_t last_width, bool* fits) {
    Str code = {0};
    str_reserve(&code, source.len);
    uint8_t status = rust_format_filter_code(&code, source);
    *fits = status == RUST_SCAN_DONE && rust_format_text_fits(str_view(&code), width, max_width, last_width);
    str_free(&code);
    return status;
}

typedef struct {
    Str payload;
    uint8_t error;
} CommentPayload;

static uint8_t comment_body(StrView comment, StrView* body) {
    if (sv_starts_with(comment, SV_LIT("///")) || sv_starts_with(comment, SV_LIT("//!"))) {
        *body = sv_tail(comment, 3);
        return RUST_SCAN_DONE;
    }
    if (sv_starts_with(comment, SV_LIT("//"))) {
        *body = sv_tail(comment, 2);
        return RUST_SCAN_DONE;
    }
    if (!sv_starts_with(comment, SV_LIT("/*"))) return RUST_SCAN_NOT_COMMENT;
    size_t header = 2;
    if ((sv_starts_with(comment, SV_LIT("/**")) && !sv_starts_with(comment, SV_LIT("/**/"))) ||
        sv_starts_with(comment, SV_LIT("/*!"))) header = 3;
    if (comment.len < header + 2) return RUST_SCAN_BAD_HEADER;
    *body = sv_sub(comment, header, comment.len - header - 2);
    return RUST_SCAN_DONE;
}

static uint32_t next_codepoint(StrView body, size_t* offset) {
    if (*offset >= body.len) return UINT32_MAX;
    size_t width;
    uint32_t c = rust_lex_decode_utf8(body.ptr, body.len, *offset, &width);
    *offset += width;
    return c;
}

static void reduce_comment(void* opaque, bool comment, size_t offset, StrView text) {
    (void)offset;
    CommentPayload* result = opaque;
    if (!comment || result->error) return;

    StrView body;
    result->error = comment_body(text, &body);
    if (result->error) return;
    bool block = sv_starts_with(text, SV_LIT("/*"));
    bool after_first_line = false;
    size_t index = 0;
    uint32_t c;
    while ((c = next_codepoint(body, &index)) != UINT32_MAX) {
        if (block && after_first_line) {
            while (rust_format_unicode_whitespace(c)) c = next_codepoint(body, &index);
            if (c == '*') c = next_codepoint(body, &index);
            if (c == UINT32_MAX) break;
        } else if (c == '\n') {
            after_first_line = true;
        }
        if (!rust_format_unicode_whitespace(c)) {
            str_append_n(&result->payload, (const char*)&c, sizeof(c));
        }
    }
}

uint8_t rust_format_comment_content_changed(StrView original, StrView rewritten, bool* changed) {
    CommentPayload a = {STR_INIT, RUST_SCAN_DONE};
    CommentPayload b = {STR_INIT, RUST_SCAN_DONE};
    uint8_t status = rust_format_comment_slices(original, false, reduce_comment, &a);
    if (status == RUST_SCAN_DONE) status = a.error;
    if (status == RUST_SCAN_DONE) {
        status = rust_format_comment_slices(rewritten, false, reduce_comment, &b);
        if (status == RUST_SCAN_DONE) status = b.error;
    }
    *changed = !sv_eq(str_view(&a.payload), str_view(&b.payload));
    str_free(&a.payload);
    str_free(&b.payload);
    return status;
}
