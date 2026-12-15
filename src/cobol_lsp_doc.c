#include "cobol_lsp_doc.h"

#include <ctype.h>

static StrView trim(StrView text) {
    size_t start = 0, end = text.len;
    while (start < end && isspace((unsigned char)text.ptr[start])) start++;
    while (end > start && isspace((unsigned char)text.ptr[end - 1])) end--;
    return sv_sub(text, start, end - start);
}

static bool list_item(StrView text) {
    if (text.len >= 2 && text.ptr[1] == ' ' &&
        (text.ptr[0] == '-' || text.ptr[0] == '*' || text.ptr[0] == '+')) return true;
    size_t i = 0;
    while (i < text.len && isdigit((unsigned char)text.ptr[i])) i++;
    return i > 0 && text.len - i >= 2 && (text.ptr[i] == '.' || text.ptr[i] == ')') && text.ptr[i + 1] == ' ';
}

StrList cobol_lsp_unwrap_doc(const StrView *lines, size_t count) {
    StrList out = STRLIST_INIT;
    bool fence = false;
    for (size_t i = 0; i < count; i++) {
        const StrView raw = lines[i];
        const StrView text = trim(raw);
        Str *last = out.len ? &out.items[out.len - 1] : NULL;
        if (!fence && sv_starts_with(raw, SV_LIT("  ")) && text.len && last && !list_item(text)) {
            const StrView prev = trim(str_view(last));
            if (prev.len && !sv_starts_with(prev, SV_LIT("```"))) {
                str_push(last, ' ');
                str_append(last, text);
                continue;
            }
        }
        if (sv_starts_with(text, SV_LIT("```"))) fence = !fence;
        strlist_push(&out, raw);
    }
    return out;
}

static bool is_call(StrView text) {
    if (text.len < 4 || !sv_eq_ignore_ascii_case(sv_sub(text, 0, 4), SV_LIT("CALL"))) return false;
    return text.len == 4 || text.ptr[4] == ' ' || text.ptr[4] == '"' || text.ptr[4] == '\'';
}

static bool is_using(StrView text) {
    const StrView prefix = SV_LIT("PROCEDURE DIVISION USING ");
    return sv_eq_ignore_ascii_case(sv_sub(text, 0, prefix.len), prefix);
}

static bool quoted_name(StrView text, StrView *name) {
    const size_t first = sv_find_any(text, "\"'", 0);
    if (first == SV_NPOS) return false;
    const size_t last = sv_find_char(text, text.ptr[first], first + 1);
    if (last == SV_NPOS) return false;
    *name = sv_sub(text, first + 1, last - first - 1);
    return true;
}

CobolLspDocText cobol_lsp_split_doc(const StrView *lines, size_t count) {
    CobolLspDocText out = {0};
    StrList unwrapped = cobol_lsp_unwrap_doc(lines, count);
    size_t head_end = 0;
    bool has_head = false;
    while (head_end < unwrapped.len) {
        const StrView text = trim(str_view(&unwrapped.items[head_end]));
        if (!text.len) break;
        if (is_call(text) || is_using(text)) has_head = true;
        head_end++;
    }

    size_t body_from = 0;
    if (has_head) {
        for (size_t i = 0; i < head_end; i++) {
            const StrView text = trim(str_view(&unwrapped.items[i]));
            StrView name;
            if (is_call(text) && quoted_name(text, &name)) {
                array_push(&out.calls, ((CobolLspDocCallText){str_from(text), str_from(name)}));
            } else if (is_using(text)) {
                str_set(&out.using_line, text);
            } else if (!out.calls.len && !out.using_line.len) {
                strlist_push(&out.signature, text);
            } else {
                strlist_push(&out.body, text);
            }
        }
        body_from = head_end;
    }
    for (size_t i = body_from; i < unwrapped.len; i++) {
        const StrView text = str_view(&unwrapped.items[i]);
        if (!out.body.len && !trim(text).len) continue;
        strlist_push(&out.body, text);
    }
    while (out.body.len && !trim(str_view(&out.body.items[out.body.len - 1])).len) {
        str_free(&out.body.items[--out.body.len]);
    }
    strlist_free(&unwrapped);
    return out;
}

void cobol_lsp_doc_free(CobolLspDocText *doc) {
    strlist_free(&doc->signature);
    strlist_free(&doc->body);
    str_free(&doc->using_line);
    for (size_t i = 0; i < doc->calls.len; i++) {
        str_free(&doc->calls.items[i].line);
        str_free(&doc->calls.items[i].name);
    }
    array_free(&doc->calls);
}
