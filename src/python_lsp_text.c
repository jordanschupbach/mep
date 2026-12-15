#include "python_lsp_text.h"

static bool horizontal(char c) { return c == ' ' || c == '\t'; }

static StrView trim_horizontal(StrView text) {
    while (text.len && horizontal(text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && horizontal(text.ptr[text.len - 1])) --text.len;
    return text;
}

Str python_lsp_doc_summary(StrView doc, size_t limit) {
    size_t begin = 0;
    while (begin < doc.len && doc.ptr[begin] == '\n') ++begin;
    size_t end = sv_find_char(doc, '\n', begin);
    StrView line = sv_sub(doc, begin, end == SV_NPOS ? SV_NPOS : end - begin);
    while (line.len) {
        char last = line.ptr[line.len - 1];
        if (!horizontal(last) && last != '\r') break;
        --line.len;
    }
    line = trim_horizontal(line);
    if (line.len <= limit) return str_from(line);
    if (limit < 3) return str_from(sv_sub(line, 0, limit));
    Str summary = str_from(sv_sub(line, 0, limit - 3));
    str_append(&summary, SV_LIT("..."));
    return summary;
}

static size_t leading_spaces(StrView line) {
    size_t i = 0;
    while (i < line.len && line.ptr[i] == ' ') ++i;
    return i;
}

Str python_lsp_hover_doc(StrView doc) {
    StrList lines = {0};
    Str text = STR_INIT;
    for (size_t i = 0; i < doc.len; ++i) {
        char c = doc.ptr[i];
        if (c == '\n') {
            strlist_push(&lines, str_view(&text));
            str_clear(&text);
        } else if (c == '\t') {
            size_t spaces = 8 - text.len % 8;
            for (size_t j = 0; j < spaces; ++j) str_push(&text, ' ');
        } else if (c != '\r') {
            str_push(&text, c);
        }
    }
    strlist_push(&lines, str_view(&text));
    str_free(&text);

    size_t margin = SV_NPOS;
    for (size_t i = 1; i < lines.len; ++i) {
        StrView line = str_view(&lines.items[i]);
        size_t spaces = leading_spaces(line);
        if (spaces != line.len && spaces < margin) margin = spaces;
    }
    size_t begin = 0, end = lines.len;
    while (begin < end && leading_spaces(str_view(&lines.items[begin])) == lines.items[begin].len) ++begin;
    while (end > begin && leading_spaces(str_view(&lines.items[end - 1])) == lines.items[end - 1].len) --end;

    Str result = STR_INIT;
    size_t limit = end - begin > 200 ? begin + 200 : end;
    for (size_t i = begin; i < limit; ++i) {
        if (i != begin) str_push(&result, '\n');
        StrView line = str_view(&lines.items[i]);
        size_t remove = i == 0 ? leading_spaces(line) : margin == SV_NPOS ? 0 : margin;
        str_append(&result, sv_tail(line, remove));
    }
    if (limit < end) str_append(&result, SV_LIT("\n..."));
    strlist_free(&lines);
    return result;
}

static void append_parameter(StrList *parameters, Str *current) {
    StrView label = trim_horizontal(str_view(current));
    if (label.len) strlist_push(parameters, label);
    str_clear(current);
}

StrList python_lsp_signature_parameters(StrView signature) {
    StrList parameters = {0};
    size_t begin = sv_find_char(signature, '(', 0);
    if (begin == SV_NPOS) return parameters;
    int depth = 0;
    Str current = STR_INIT;
    for (size_t i = begin; i < signature.len; ++i) {
        char c = signature.ptr[i];
        if (c == '(' || c == '[' || c == '{') {
            if (++depth == 1) continue;
        }
        if (c == ')' || c == ']' || c == '}') {
            if (--depth == 0) break;
        }
        if (c == ',' && depth == 1) append_parameter(&parameters, &current);
        else str_push(&current, c);
    }
    append_parameter(&parameters, &current);
    str_free(&current);
    return parameters;
}
