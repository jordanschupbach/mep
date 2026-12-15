// Presentation of library docstrings in completion and hover.
#include "lisp_lsp_library_doc.h"

#include "base/array.h"

static bool margin_byte(char ch) {
    return ch == ' ' || ch == '\t';
}

static bool trim_byte(char ch) {
    return margin_byte(ch) || ch == '\r';
}

static StrView trim_line(StrView line) {
    while (line.len && trim_byte(line.ptr[line.len - 1])) --line.len;
    return line;
}

static StrView trim(StrView line) {
    size_t start = 0;
    while (start < line.len && trim_byte(line.ptr[start])) ++start;
    return trim_line(sv_tail(line, start));
}

static bool next_line(StrView *rest, StrView *line) {
    if (!sv_split_next(rest, '\n', line)) return false;
    if (line->len && line->ptr[line->len - 1] == '\r') --line->len;
    return true;
}

static bool indented(StrView line) {
    return line.len && margin_byte(line.ptr[0]) && trim(line).len;
}

static bool folded_name_matches(StrView name, StrView lower) {
    if (name.len != lower.len) return false;
    for (size_t i = 0; i < name.len; ++i) {
        char ch = name.ptr[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        if (ch != lower.ptr[i]) return false;
    }
    return true;
}

static size_t close_form(StrView text) {
    size_t depth = 0;
    bool in_string = false;
    for (size_t i = 0; i < text.len; ++i) {
        char ch = text.ptr[i];
        if (in_string) {
            if (ch == '\\') ++i;
            else if (ch == '"') in_string = false;
        } else if (ch == '"') {
            in_string = true;
        } else if (ch == '(') {
            ++depth;
        } else if (ch == ')' && --depth == 0) {
            return i;
        }
    }
    return SV_NPOS;
}

StrList lisp_lib_doc_signatures(StrView doc, StrView lower_name) {
    StrList out = {0};
    bool fence = false;
    StrView raw;
    while (next_line(&doc, &raw)) {
        StrView line = trim(raw);
        if (sv_starts_with(line, SV_LIT("```"))) {
            fence = !fence;
            continue;
        }
        if (fence || !line.len || !margin_byte(raw.ptr[0]) || line.ptr[0] != '(') continue;
        size_t close = close_form(line);
        if (close == SV_NPOS) continue;
        StrView inner = sv_sub(line, 1, close - 1);
        size_t space = sv_find_any(inner, " \t", 0);
        if (folded_name_matches(sv_sub(inner, 0, space), lower_name))
            strlist_push(&out, space == SV_NPOS ? SV_LIT("") : trim(sv_tail(inner, space)));
    }
    return out;
}

static void append_line(Str *out, StrView line) {
    str_append(out, line);
    str_push(out, '\n');
}

Str lisp_lib_doc_markdown(StrView doc) {
    ARRAY(StrView) lines = {0};
    StrView line;
    while (next_line(&doc, &line)) array_push(&lines, line);
    Str out = {0};
    bool fence = false;
    for (size_t i = 0; i < lines.len;) {
        line = lines.items[i];
        StrView body = trim(line);
        if (sv_starts_with(body, SV_LIT("```"))) {
            fence = !fence;
            append_line(&out, body);
            ++i;
            continue;
        }
        if (fence || !indented(line)) {
            append_line(&out, line);
            ++i;
            continue;
        }

        size_t last = i;
        size_t common = SV_NPOS;
        for (size_t j = i; j < lines.len; ++j) {
            StrView example = lines.items[j];
            if (indented(example)) {
                size_t margin = 0;
                while (margin < example.len && margin_byte(example.ptr[margin])) ++margin;
                if (margin < common) common = margin;
                last = j;
            } else if (trim(example).len) {
                break;
            }
        }
        if (out.len >= 2 && !sv_ends_with(str_view(&out), SV_LIT("\n\n"))) str_push(&out, '\n');
        str_append_cstr(&out, body.ptr[0] == '(' ? "```lisp\n" : "```\n");
        for (; i <= last; ++i) append_line(&out, sv_tail(lines.items[i], common));
        str_append_cstr(&out, "```\n");
        if (i < lines.len && trim(lines.items[i]).len) str_push(&out, '\n');
    }
    size_t end = out.len;
    while (end && (out.ptr[end - 1] == '\n' || out.ptr[end - 1] == ' ')) --end;
    str_truncate(&out, end);
    array_free(&lines);
    return out;
}
