#include "haskell_lsp_layout.h"

#include <ctype.h>

#include "haskell_haddock.h"

static const HaskellToken *at(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t index) {
    return &tokens->items[code->items[index]];
}

HaskellCodeTokens haskell_code_tokens(const HaskellTokens *tokens) {
    HaskellCodeTokens code = {0};
    for (size_t i = 0; i < tokens->len; i++) {
        HaskellTokenKind kind = tokens->items[i].kind;
        if (kind != HS_TOK_COMMENT && kind != HS_TOK_PRAGMA && kind != HS_TOK_CPP) array_push(&code, i);
    }
    return code;
}

void haskell_code_tokens_free(HaskellCodeTokens *code) {
    array_free(code);
}

static int body_column(const HaskellTokens *tokens, const HaskellCodeTokens *code) {
    const HaskellToken *first = at(tokens, code, 0);
    if (first->kind != HS_TOK_KEYWORD || !sv_eq_cstr(first->text, "module")) return first->col;
    int col = first->col;
    for (size_t i = 1; i < code->len; i++) {
        const HaskellToken *token = at(tokens, code, i);
        if (token->kind == HS_TOK_KEYWORD && sv_eq_cstr(token->text, "where")) {
            col = i + 1 < code->len ? at(tokens, code, i + 1)->col : 0;
            break;
        }
    }
    if (col > first->col) col = first->col;
    return col < 0 ? 0 : col;
}

HaskellCodeRanges haskell_layout_chunks(const HaskellTokens *tokens, const HaskellCodeTokens *code) {
    HaskellCodeRanges chunks = {0};
    if (!code->len) return chunks;
    int col = body_column(tokens, code);
    size_t start = 0;
    for (size_t i = 1; i <= code->len; i++) {
        if (i == code->len || (at(tokens, code, i)->first && at(tokens, code, i)->col <= col)) {
            HaskellCodeRange chunk = {start, i};
            array_push(&chunks, chunk);
            start = i;
        }
    }
    return chunks;
}

void haskell_code_ranges_free(HaskellCodeRanges *chunks) {
    array_free(chunks);
}

static int bracket(const HaskellToken *token) {
    if (token->kind != HS_TOK_SPECIAL || token->text.len != 1) return 0;
    switch (token->text.ptr[0]) {
    case '(': case '[': case '{': return 1;
    case ')': case ']': case '}': return -1;
    default: return 0;
    }
}

size_t haskell_code_skip(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t start, size_t end) {
    int depth = 0;
    for (size_t i = start; i < end; i++) {
        int change = bracket(at(tokens, code, i));
        depth += change;
        if (change < 0 && depth <= 0) return i + 1;
    }
    return end;
}

size_t haskell_token_lower_bound(const HaskellTokens *tokens, int line, int col) {
    size_t low = 0, high = tokens->len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        const HaskellToken *token = &tokens->items[mid];
        if (token->line < line || (token->line == line && token->col < col)) low = mid + 1;
        else high = mid;
    }
    return low;
}

Str haskell_code_join(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t start, size_t end) {
    Str out = STR_INIT;
    for (size_t i = start; i < end; i++) {
        const HaskellToken *token = at(tokens, code, i);
        if (i > start) {
            const HaskellToken *prev = at(tokens, code, i - 1);
            const bool gap = token->off > prev->off + prev->text.len;
            const bool opening = sv_eq_cstr(prev->text, "(") || sv_eq_cstr(prev->text, "[") || sv_eq_cstr(prev->text, "(#");
            const bool closing = sv_eq_cstr(token->text, ")") || sv_eq_cstr(token->text, "]") || sv_eq_cstr(token->text, ",");
            if (gap && !opening && !closing) str_push(&out, ' ');
        }
        str_append(&out, token->text);
    }
    return out;
}

static StrView trim(StrView text) {
    while (text.len && isspace((unsigned char)text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) text.len--;
    return text;
}

static void trim_str(Str *out) {
    StrView text = trim(str_view(out));
    if (!text.len) {
        str_clear(out);
    } else {
        size_t lead = (size_t)(text.ptr - out->ptr);
        str_erase(out, lead + text.len, out->len - lead - text.len);
        str_erase(out, 0, lead);
    }
}

static void block_body(Str *out, StrView token) {
    StrView body = sv_sub(token, 2, token.len >= 4 ? token.len - 4 : 0);
    size_t i = 0;
    while (i < body.len && isspace((unsigned char)body.ptr[i])) i++;
    if (i < body.len && (body.ptr[i] == '|' || body.ptr[i] == '^')) body = sv_tail(body, i + 1);
    StrView rest = body, line;
    sv_split_next(&rest, '\n', &line);
    StrView tail = rest;
    str_set(out, trim(line));
    size_t indent = SV_NPOS;
    while (sv_split_next(&rest, '\n', &line)) {
        size_t lead = 0;
        while (lead < line.len && (line.ptr[lead] == ' ' || line.ptr[lead] == '\t')) lead++;
        if (lead < line.len && lead < indent) indent = lead;
    }
    while (sv_split_next(&tail, '\n', &line)) {
        str_push(out, '\n');
        str_append(out, indent != SV_NPOS && line.len >= indent ? sv_tail(line, indent) : trim(line));
    }
    trim_str(out);
}

Str haskell_code_pre_doc(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t index) {
    size_t end = code->items[index], start = index ? code->items[index - 1] + 1 : 0;
    Str out = STR_INIT, body = STR_INIT;
    for (size_t i = end; i-- > start;) {
        const HaskellToken *comment = &tokens->items[i];
        if (comment->kind == HS_TOK_PRAGMA) continue;
        if (comment->kind != HS_TOK_COMMENT) break;
        char marker = haskell_haddock_marker(comment->text, &body);
        if (marker == '|') {
            for (size_t j = i; j < end; j++) {
                const HaskellToken *part = &tokens->items[j];
                if (part->kind != HS_TOK_COMMENT) continue;
                if (sv_starts_with(part->text, SV_LIT("{-"))) block_body(&body, part->text);
                else haskell_haddock_marker(part->text, &body);
                if (out.len) str_push(&out, '\n');
                str_append(&out, str_view(&body));
            }
            break;
        }
        if (marker) break;
    }
    str_free(&body);
    trim_str(&out);
    return out;
}

Str haskell_code_post_doc(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t index) {
    size_t start = code->items[index] + 1;
    size_t end = index + 1 < code->len ? code->items[index + 1] : tokens->len;
    Str out = STR_INIT, body = STR_INIT;
    bool continuation = false;
    for (size_t i = start; i < end; i++) {
        const HaskellToken *comment = &tokens->items[i];
        if (comment->kind != HS_TOK_COMMENT) continue;
        char marker = haskell_haddock_marker(comment->text, &body);
        if (marker == '^') {
            if (continuation) break;
            continuation = true;
            if (sv_starts_with(comment->text, SV_LIT("{-"))) block_body(&out, comment->text);
            else str_set(&out, str_view(&body));
        } else if (continuation) {
            if (marker) break;
            str_push(&out, '\n');
            str_append(&out, str_view(&body));
        }
    }
    str_free(&body);
    trim_str(&out);
    return out;
}

static Str docs_in(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t start, size_t end) {
    for (size_t i = start; i < end; i++) {
        Str doc = haskell_code_post_doc(tokens, code, i);
        if (doc.len) return doc;
        str_free(&doc);
    }
    return (Str){0};
}

void haskell_type_parts_free(HaskellTypeParts *parts) {
    for (size_t i = 0; i < parts->len; i++) {
        str_free(&parts->items[i].text);
        str_free(&parts->items[i].doc);
    }
    array_free(parts);
}

HaskellTypeParts haskell_split_type(const HaskellTokens *tokens, const HaskellCodeTokens *code, size_t start, size_t end) {
    HaskellTypeParts parts = {0};
    if (start >= end) return parts;
    int depth = 0;
    size_t first = start;
    for (size_t i = start; i < end; i++) {
        const HaskellToken *token = at(tokens, code, i);
        depth += bracket(token);
        if (depth) continue;
        if (token->kind == HS_TOK_RESERVED_OP && sv_eq_cstr(token->text, "=>")) {
            haskell_type_parts_free(&parts);
            first = i + 1;
        } else if (token->kind == HS_TOK_VAR_ID && sv_eq_cstr(token->text, "forall")) {
            size_t j = i + 1;
            while (j < end && !sv_eq_cstr(at(tokens, code, j)->text, ".") && !sv_eq_cstr(at(tokens, code, j)->text, "->")) j++;
            if (j < end && sv_eq_cstr(at(tokens, code, j)->text, ".")) {
                i = j;
                first = j + 1;
            }
        } else if (token->kind == HS_TOK_RESERVED_OP && sv_eq_cstr(token->text, "->")) {
            HaskellTypePart part = {haskell_code_join(tokens, code, first, i), docs_in(tokens, code, first, i + 1)};
            array_push(&parts, part);
            first = i + 1;
        }
    }
    HaskellTypePart result = {haskell_code_join(tokens, code, first, end), docs_in(tokens, code, first, end)};
    array_push(&parts, result);
    return parts;
}
