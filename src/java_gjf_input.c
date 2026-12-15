// Copyright 2015 Google Inc. Licensed under the Apache License, Version 2.0.
// Ported from google-java-format 1.36.1's JavaInput and Newlines.
#include "java_gjf_input.h"

int java_gjf_utf16_length(StrView text) {
    int n = 0;
    for (size_t i = 0; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        if ((c & 0xC0u) != 0x80u) n++;
        if (c >= 0xF0u) n++;
    }
    return n;
}

static uint32_t continuation(StrView text, size_t at) {
    return (unsigned char)text.ptr[at] & 0x3Fu;
}

uint32_t java_gjf_decode(StrView text, size_t i, size_t *length) {
    unsigned char c = i < text.len ? (unsigned char)text.ptr[i] : 0;
    *length = 1;
    if (c < 0x80u) return c;
    if (c >= 0xF0u && text.len - i > 3) {
        *length = 4;
        return ((uint32_t)(c & 0x07u) << 18) | (continuation(text, i + 1) << 12) |
               (continuation(text, i + 2) << 6) | continuation(text, i + 3);
    }
    if (c >= 0xE0u && text.len - i > 2) {
        *length = 3;
        return ((uint32_t)(c & 0x0Fu) << 12) | (continuation(text, i + 1) << 6) | continuation(text, i + 2);
    }
    if (c >= 0xC0u && text.len - i > 1) {
        *length = 2;
        return ((uint32_t)(c & 0x1Fu) << 6) | continuation(text, i + 1);
    }
    return 0xFFFDu;
}

size_t java_gjf_byte_index(StrView text, int utf16) {
    size_t i = 0;
    for (int n = 0; i < text.len && n < utf16;) {
        size_t length;
        n += java_gjf_decode(text, i, &length) >= 0x10000u ? 2 : 1;
        i += length;
    }
    return i;
}

bool java_gjf_guava_whitespace(uint32_t cp) {
    switch (cp) {
    case '\t': case '\n': case '\v': case '\f': case '\r': case ' ':
    case 0x85: case 0xA0: case 0x1680: case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
        return true;
    default:
        return cp >= 0x2000u && cp <= 0x200Au;
    }
}

bool java_gjf_java_whitespace(uint32_t cp) {
    if (cp == '\t' || cp == '\n' || cp == '\v' || cp == '\f' || cp == '\r' || cp == ' ' ||
        (cp >= 0x1Cu && cp <= 0x1Fu)) return true;
    if (cp == 0x1680u || cp == 0x205Fu || cp == 0x3000u || cp == 0x2028u || cp == 0x2029u) return true;
    return cp >= 0x2000u && cp <= 0x200Au && cp != 0x2007u;
}

uint32_t java_gjf_decode_before(StrView text, size_t end, size_t *length) {
    if (!end || end > text.len) {
        *length = 1;
        return 0xFFFDu;
    }
    size_t i = end - 1;
    while (i && ((unsigned char)text.ptr[i] & 0xC0u) == 0x80u && end - i < 4) i--;
    uint32_t cp = java_gjf_decode(text, i, length);
    if (i + *length != end) {
        *length = 1;
        return 0xFFFDu;
    }
    return cp;
}

static size_t leading_whitespace(StrView text) {
    size_t i = 0;
    while (i < text.len) {
        size_t length;
        if (!java_gjf_guava_whitespace(java_gjf_decode(text, i, &length))) break;
        i += length;
    }
    return i;
}

StrView java_gjf_trim_leading(StrView text) { return sv_tail(text, leading_whitespace(text)); }

StrView java_gjf_trim_trailing(StrView text) {
    while (text.len) {
        size_t length;
        if (!java_gjf_guava_whitespace(java_gjf_decode_before(text, text.len, &length))) break;
        text.len -= length;
    }
    return text;
}

StrView java_gjf_trim(StrView text) { return java_gjf_trim_trailing(java_gjf_trim_leading(text)); }

StrView java_gjf_java_trim(StrView text) {
    size_t start = 0;
    while (start < text.len && (unsigned char)text.ptr[start] <= ' ') start++;
    while (text.len > start && (unsigned char)text.ptr[text.len - 1] <= ' ') text.len--;
    return sv_tail(text, start);
}

int java_gjf_first_nonwhitespace(StrView text) {
    size_t i = leading_whitespace(text);
    return i < text.len ? (int)i : -1;
}

int java_gjf_newline_at(StrView text, size_t at) {
    if (at >= text.len) return -1;
    if (text.ptr[at] == '\r') return at + 1 < text.len && text.ptr[at + 1] == '\n' ? 2 : 1;
    if (text.ptr[at] == '\n') return 1;
    return -1;
}

JavaGjfOffsets java_gjf_line_offsets(StrView text) {
    JavaGjfOffsets out = {0};
    array_push(&out, 0);
    for (size_t i = 0; i < text.len; i++) {
        int length = java_gjf_newline_at(text, i);
        if (length < 0) continue;
        i += (size_t)length - 1;
        array_push(&out, (int)(i + 1));
    }
    return out;
}

int java_gjf_newline_count(StrView text) {
    int count = 0;
    for (size_t i = 0; i < text.len; i++) {
        int length = java_gjf_newline_at(text, i);
        if (length < 0) continue;
        i += (size_t)length - 1;
        count++;
    }
    return count;
}

int java_gjf_first_break(StrView text) {
    size_t at = sv_find_any(text, "\n\r", 0);
    return at == SV_NPOS ? -1 : (int)at + java_gjf_newline_at(text, at);
}

bool java_gjf_is_newline(StrView text) {
    int length = java_gjf_newline_at(text, 0);
    return length > 0 && text.len == (size_t)length;
}

bool java_gjf_contains_breaks(StrView text) { return sv_find_any(text, "\n\r", 0) != SV_NPOS; }

StrView java_gjf_line_ending(StrView text) {
    if (sv_ends_with(text, SV_LIT("\r\n"))) return SV_LIT("\r\n");
    if (sv_ends_with(text, SV_LIT("\n"))) return SV_LIT("\n");
    if (sv_ends_with(text, SV_LIT("\r"))) return SV_LIT("\r");
    return (StrView){0};
}

StrView java_gjf_guess_line_separator(StrView text) {
    size_t at = sv_find_any(text, "\n\r", 0);
    return at == SV_NPOS ? SV_LIT("\n") : sv_sub(text, at, (size_t)java_gjf_newline_at(text, at));
}

JavaGjfLines java_gjf_lines(StrView text) {
    JavaGjfLines out = {0};
    size_t begin = 0;
    while (begin < text.len) {
        size_t at = sv_find_any(text, "\n\r", begin);
        size_t end = at == SV_NPOS ? text.len : at + (size_t)java_gjf_newline_at(text, at);
        array_push(&out, sv_sub(text, begin, end - begin));
        begin = end;
    }
    return out;
}

void java_gjf_offsets_free(JavaGjfOffsets *offsets) { array_free(offsets); }
void java_gjf_lines_free(JavaGjfLines *lines) { array_free(lines); }

bool java_gjf_identifier_start(uint32_t cp) {
    if (cp >= 0x80u) return !java_gjf_java_whitespace(cp);
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || cp == '_' || cp == '$';
}

static int next_column(int column, StrView text) {
    size_t last = sv_find_any(text, "\r\n", 0);
    if (last == SV_NPOS) return column + java_gjf_utf16_length(text);
    size_t next;
    do {
        next = last + (size_t)java_gjf_newline_at(text, last);
        last = sv_find_any(text, "\r\n", next);
    } while (last != SV_NPOS);
    return java_gjf_utf16_length(sv_tail(text, next));
}

typedef struct Cursor {
    int index, position, column;
} Cursor;

static void add_token(JavaGjfInput *out, Cursor *cursor, StrView original, StrView text, StrView kind,
                      bool is_token, bool numbered, StrView column_source) {
    JavaGjfInputToken token = {
        .index = numbered ? cursor->index++ : -1, .position = cursor->position, .column = cursor->column,
        .len16 = java_gjf_utf16_length(original), .is_token = is_token, .original = original,
        .text = text, .kind = kind,
    };
    array_push(&out->tokens, token);
    cursor->position += (int)original.len;
    cursor->column = next_column(cursor->column, column_source);
}

static StrView string_literal(JavaGjfInput *out, StrView value) {
    char *text = arena_alloc(&out->literals, value.len + 2);
    text[0] = '"';
    for (size_t i = 0; i < value.len; i++) text[i + 1] = value.ptr[i];
    text[value.len + 1] = '"';
    return sv_make(text, value.len + 2);
}

static JavaGjfLines whitespace_parts(StrView original) {
    JavaGjfLines parts = {0};
    JavaGjfLines lines = java_gjf_lines(original);
    for (size_t i = 0; i < lines.len; i++) {
        StrView line = lines.items[i];
        StrView ending = java_gjf_line_ending(line);
        if (line.len > ending.len) array_push(&parts, sv_sub(line, 0, line.len - ending.len));
        if (ending.len) array_push(&parts, ending);
    }
    java_gjf_lines_free(&lines);
    return parts;
}

static bool build_tokens(JavaGjfInput *out, StrView source, const JavaGjfRawToken *raw, size_t count) {
    Cursor cursor = {0};
    for (size_t i = 0; i < count && raw[i].kind != JAVA_GJF_RAW_EOF; i++) {
        const JavaGjfRawToken *r = &raw[i];
        if (r->pos < 0 || (size_t)r->pos > source.len) return false;
        StrView original = sv_sub(source, (size_t)r->pos, (size_t)r->end - (size_t)r->pos);
        StrView text = r->kind == JAVA_GJF_RAW_STRING ? string_literal(out, r->string_value) : original;
        if (!text.len) continue;
        size_t length;
        uint32_t first = java_gjf_decode(text, 0, &length);
        StrView extra = {0};
        bool is_token = false, numbered = false;
        JavaGjfLines parts = {0};
        if (java_gjf_java_whitespace(first)) {
            parts = whitespace_parts(original);
        } else if (first == '\'' || first == '"') {
            is_token = numbered = true;
            array_push(&parts, original);
        } else if (sv_starts_with(text, SV_LIT("//")) || sv_starts_with(text, SV_LIT("/*"))) {
            if (sv_starts_with(text, SV_LIT("//"))) {
                extra = java_gjf_line_ending(original);
                original.len -= extra.len;
                text.len -= extra.len;
            }
            numbered = true;
            array_push(&parts, original);
        } else if (java_gjf_identifier_start(first) || (first >= '0' && first <= '9') ||
                   (first == '.' && text.len > 1 && text.ptr[1] >= '0' && text.ptr[1] <= '9')) {
            is_token = numbered = true;
            array_push(&parts, text);
        } else {
            is_token = numbered = true;
            for (size_t at = 0; at < text.len; at += length) {
                java_gjf_decode(text, at, &length);
                array_push(&parts, sv_sub(text, at, length));
            }
        }
        if (parts.len == 1) {
            StrView kind = r->kind == JAVA_GJF_RAW_STRING ? SV_LIT("STRINGLITERAL") : r->keyword;
            if (r->kind != JAVA_GJF_RAW_STRING && kind.len)
                kind = sv_make(arena_strndup(&out->literals, kind.ptr, kind.len), kind.len);
            add_token(out, &cursor, original, text, kind, is_token, numbered, original);
        } else {
            if (!sv_eq(text, original)) {
                java_gjf_lines_free(&parts);
                return false;
            }
            for (size_t j = 0; j < parts.len; j++) {
                StrView part = parts.items[j];
                add_token(out, &cursor, part, part, (StrView){0}, is_token, numbered, original);
            }
        }
        java_gjf_lines_free(&parts);
        if (extra.len) add_token(out, &cursor, extra, extra, (StrView){0}, false, false, extra);
    }
    add_token(out, &cursor, (StrView){0}, (StrView){0}, (StrView){0}, true, true, (StrView){0});
    return true;
}

static bool ascii_space(unsigned char ch) { return ch == ' ' || (ch >= '\t' && ch <= '\r'); }

static bool is_param_comment(StrView text) {
    if (text.len < 5 || !sv_starts_with(text, SV_LIT("/*")) || !sv_ends_with(text, SV_LIT("*/"))) return false;
    text = sv_sub(text, 2, text.len - 4);
    while (text.len && ascii_space((unsigned char)text.ptr[text.len - 1])) text.len--;
    if (text.len < 2 || text.ptr[text.len - 1] != '=') return false;
    for (size_t i = 0; i + 1 < text.len; i++) {
        unsigned char ch = (unsigned char)text.ptr[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
              ch == '_' || ch == '-' || ascii_space(ch))) return false;
    }
    return true;
}

static bool starts_group(StrView trivia, StrView token) {
    if (!sv_starts_with(trivia, SV_LIT("/*"))) return false;
    if (sv_eq_cstr(token, "(") || sv_eq_cstr(token, "<") || sv_eq_cstr(token, ".")) return true;
    return sv_eq_cstr(token, ";") && sv_starts_with(trivia, SV_LIT("/**")) &&
           !sv_starts_with(trivia, SV_LIT("/***")) && java_gjf_utf16_length(trivia) > 4;
}

static size_t skip_newlines(const JavaGjfInput *input, size_t k) {
    while (k < input->tokens.len && java_gjf_is_newline(input->tokens.items[k].text)) k++;
    return k;
}

static void build_groups(JavaGjfInput *input) {
    const JavaGjfInputToken *tokens = input->tokens.items;
    size_t k = 0;
    JavaGjfInputGroup group = {0};
    while (k < input->tokens.len) {
        while (!tokens[k].is_token) {
            size_t at = k++;
            array_push(&group.before, at);
            if (is_param_comment(tokens[at].text)) k = skip_newlines(input, k);
        }
        group.token = k++;
        size_t next_param = SIZE_MAX;
        while (k < input->tokens.len && !tokens[k].is_token) {
            StrView trivia = tokens[k].text;
            if (starts_group(trivia, tokens[group.token].text)) break;
            if (is_param_comment(trivia)) {
                next_param = k++;
                k = skip_newlines(input, k);
                break;
            }
            size_t at = k++;
            array_push(&group.after, at);
            if (java_gjf_contains_breaks(trivia)) break;
        }
        array_push(&input->groups, group);
        group = (JavaGjfInputGroup){0};
        if (next_param != SIZE_MAX) array_push(&group.before, next_param);
    }
}

static void index_groups(JavaGjfInput *input) {
    const JavaGjfInputToken *tokens = input->tokens.items;
    array_resize(&input->token_groups, (size_t)input->token_count + 1);
    for (size_t i = 0; i < input->token_groups.len; ++i) input->token_groups.items[i] = SIZE_MAX;
    for (size_t i = 0; i < input->groups.len; ++i) {
        JavaGjfInputGroup *group = &input->groups.items[i];
        group->start = group->end = group->token;
        for (size_t j = 0; j < group->before.len; ++j) {
            size_t index = group->before.items[j];
            if (tokens[index].index < 0) continue;
            if (group->start == group->token) group->start = index;
            input->token_groups.items[tokens[index].index] = i;
        }
        input->token_groups.items[tokens[group->token].index] = i;
        for (size_t j = 0; j < group->after.len; ++j) {
            size_t index = group->after.items[j];
            if (tokens[index].index < 0) continue;
            group->end = index;
            input->token_groups.items[tokens[index].index] = i;
        }
        const JavaGjfInputToken *end = &tokens[group->end];
        int upper = end->position;
        if (end->text.len) upper += (int)end->original.len - 1;
        group->positions = (JavaGjfRange){tokens[group->start].position, upper};
    }
}

static void index_lines(JavaGjfInput *input) {
    int line = 0;
    intmap_init(&input->position_columns, sizeof(int));
    for (size_t i = 0; i < input->tokens.len; ++i) {
        const JavaGjfInputToken *token = &input->tokens.items[i];
        int first = line;
        line += java_gjf_newline_count(token->original);
        if (token->index >= 0) {
            for (int j = first; j <= line; ++j) {
                while ((int)input->ranges.len <= j) {
                    JavaGjfRange empty = {-1, -1};
                    array_push(&input->ranges, empty);
                }
                JavaGjfRange *range = &input->ranges.items[j];
                if (range->lo >= range->hi) range->lo = token->index;
                range->hi = token->index + 1;
            }
        }
        bool added;
        int *column = intmap_put(&input->position_columns, (uint64_t)token->position, &added);
        if (added) *column = token->column;
    }

    input->line_starts = java_gjf_line_offsets(input->source);
    // The text view omits a trailing empty line, while javac's LineMap keeps its start.
    input->line_count = (int)input->line_starts.len;
    if ((size_t)input->line_starts.items[input->line_count - 1] == input->source.len)
        --input->line_count;
}

size_t java_gjf_input_group_at(const JavaGjfInput *input, int position) {
    size_t lo = 0, hi = input->groups.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (position < input->groups.items[mid].positions.lo) hi = mid;
        else lo = mid + 1;
    }
    return lo > 0 && position <= input->groups.items[lo - 1].positions.hi ? lo - 1 : SIZE_MAX;
}

size_t java_gjf_input_group_for_token(const JavaGjfInput *input, int token) {
    return token >= 0 && (size_t)token < input->token_groups.len ? input->token_groups.items[token] : SIZE_MAX;
}

JavaGjfGroupIndices java_gjf_input_groups_intersecting(const JavaGjfInput *input, int lo, int hi) {
    JavaGjfGroupIndices result = {0};
    for (size_t i = 0; i < input->groups.len; ++i) {
        JavaGjfRange range = input->groups.items[i].positions;
        if (range.lo < hi && range.hi >= lo) array_push(&result, i);
    }
    return result;
}

void java_gjf_group_indices_free(JavaGjfGroupIndices *indices) { array_free(indices); }

int java_gjf_input_position_column(const JavaGjfInput *input, int position) {
    const int *column = intmap_get(&input->position_columns, (uint64_t)position);
    return column ? *column : -1;
}

int java_gjf_input_line_number(const JavaGjfInput *input, int position) {
    size_t lo = 0, hi = input->line_starts.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (position < input->line_starts.items[mid]) hi = mid;
        else lo = mid + 1;
    }
    return (int)lo;
}

int java_gjf_input_column_number(const JavaGjfInput *input, int position) {
    int line = java_gjf_input_line_number(input, position);
    int start = input->line_starts.items[line > 0 ? line - 1 : 0];
    int column = 0;
    for (int i = start; i < position && (size_t)i < input->source.len; ++i) {
        unsigned char c = (unsigned char)input->source.ptr[i];
        if (c == '\t') column = (column / 8 + 1) * 8;
        else if ((c & 0xC0u) != 0x80u) ++column;
    }
    return column + 1;
}

JavaGjfRange java_gjf_input_range(const JavaGjfInput *input, int line) {
    return line >= 0 && (size_t)line < input->ranges.len ? input->ranges.items[line] : (JavaGjfRange){-1, -1};
}

static bool is_comment(StrView text) {
    return sv_starts_with(text, SV_LIT("//")) || sv_starts_with(text, SV_LIT("/*"));
}

bool java_gjf_input_actual_size(const JavaGjfInput *input, int position, int length, int *size) {
    size_t first = java_gjf_input_group_at(input, position);
    size_t last = java_gjf_input_group_at(input, position + length - 1);
    if (first == SIZE_MAX || last == SIZE_MAX) return false;

    const JavaGjfInputGroup *left = &input->groups.items[first], *right = &input->groups.items[last];
    const JavaGjfInputToken *tokens = input->tokens.items;
    int start = tokens[left->token].position;
    int end = tokens[right->token].position + (int)tokens[right->token].original.len;
    for (size_t i = 0; i < left->before.len; ++i) {
        const JavaGjfInputToken *token = &tokens[left->before.items[i]];
        if (is_comment(token->text) && token->position < start) start = token->position;
    }
    for (size_t i = 0; i < right->after.len; ++i) {
        const JavaGjfInputToken *token = &tokens[right->after.items[i]];
        int limit = token->position + (int)token->original.len;
        if (is_comment(token->text) && limit > end) end = limit;
    }
    *size = end <= start ? end - start :
            java_gjf_utf16_length(sv_sub(input->source, (size_t)start, (size_t)(end - start)));
    return true;
}

bool java_gjf_input_actual_start(const JavaGjfInput *input, int position, int *start) {
    size_t index = java_gjf_input_group_at(input, position);
    if (index == SIZE_MAX) return false;
    const JavaGjfInputGroup *group = &input->groups.items[index];
    const JavaGjfInputToken *tokens = input->tokens.items;
    *start = tokens[group->token].position;
    int line = java_gjf_input_line_number(input, *start);
    for (size_t i = 0; i < group->before.len; ++i) {
        const JavaGjfInputToken *token = &tokens[group->before.items[i]];
        if (line != java_gjf_input_line_number(input, token->position)) break;
        if (is_comment(token->text) && token->position < *start) *start = token->position;
    }
    return true;
}

bool java_gjf_input_build(JavaGjfInput *out, StrView text, const JavaGjfRawToken *raw, size_t count) {
    *out = (JavaGjfInput){0};
    arena_init(&out->literals);
    if (!build_tokens(out, text, raw, count)) {
        java_gjf_input_free(out);
        return false;
    }
    out->source = text;
    out->token_count = out->tokens.items[out->tokens.len - 1].index;
    build_groups(out);
    index_groups(out);
    index_lines(out);
    return true;
}

void java_gjf_input_free(JavaGjfInput *input) {
    for (size_t i = 0; i < input->groups.len; i++) {
        array_free(&input->groups.items[i].before);
        array_free(&input->groups.items[i].after);
    }
    array_free(&input->groups);
    array_free(&input->tokens);
    array_free(&input->ranges);
    array_free(&input->token_groups);
    java_gjf_offsets_free(&input->line_starts);
    intmap_free(&input->position_columns);
    arena_free(&input->literals);
}
