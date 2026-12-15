#include "fortran_lsp_text.h"
#include "base/array.h"

bool fortran_lsp_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

StrView fortran_lsp_word_at(StrView line, int column, int *start, int *end) {
    int length = (int)line.len;
    int first = column < 0 ? 0 : column < length ? column : length;
    int last = first;
    while (first > 0 && fortran_lsp_name_char(line.ptr[first - 1])) first--;
    while (last < length && fortran_lsp_name_char(line.ptr[last])) last++;
    if (start) *start = first;
    if (end) *end = last;
    return sv_sub(line, (size_t)first, (size_t)(last - first));
}

bool fortran_lsp_in_comment(StrView line, int column) {
    char quote = 0;
    for (size_t i = 0; i < line.len && column > 0 && i < (size_t)column; i++) {
        char c = line.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '!') {
            return true;
        }
    }
    return false;
}

static Str lower(StrView word) {
    Str text = str_from(word);
    str_ascii_lower(&text);
    return text;
}

Str fortran_lsp_type_name(StrView type) {
    size_t start;
    if (sv_starts_with(type, SV_LIT("type("))) start = 5;
    else if (sv_starts_with(type, SV_LIT("class("))) start = 6;
    else return (Str){0};
    while (start < type.len && type.ptr[start] == ' ') start++;
    size_t end = start;
    while (end < type.len && fortran_lsp_name_char(type.ptr[end])) end++;
    return lower(sv_sub(type, start, end - start));
}

StrList fortran_lsp_member_chain(StrView line, int percent) {
    StrList names = STRLIST_INIT;
    if (percent <= 0 || (size_t)percent > line.len) return names;
    int pos = percent - 1;
    for (int guard = 0; guard < 64; guard++) {
        while (pos >= 0 && line.ptr[pos] == ' ') pos--;
        if (pos >= 0 && line.ptr[pos] == ')') {
            int depth = 0;
            for (; pos >= 0; pos--) {
                if (line.ptr[pos] == ')') depth++;
                else if (line.ptr[pos] == '(' && --depth == 0) break;
            }
            pos--;
            while (pos >= 0 && line.ptr[pos] == ' ') pos--;
        }
        int end = pos + 1;
        while (pos >= 0 && fortran_lsp_name_char(line.ptr[pos])) pos--;
        int start = pos + 1;
        if (end <= start) {
            strlist_free(&names);
            return names;
        }
        Str name = lower(sv_sub(line, (size_t)start, (size_t)(end - start)));
        array_push(&names, name);
        while (pos >= 0 && line.ptr[pos] == ' ') pos--;
        if (pos < 0 || line.ptr[pos] != '%') break;
        pos--;
    }
    for (size_t i = 0; i < names.len / 2; i++) {
        size_t end = names.len - 1 - i;
        Str name = names.items[i];
        names.items[i] = names.items[end];
        names.items[end] = name;
    }
    return names;
}

static bool horizontal_space(char c) { return c == ' ' || c == '\t'; }

StrList fortran_lsp_scan_modules(StrView source) {
    StrList names = STRLIST_INIT;
    for (size_t i = 0; i < source.len;) {
        size_t end = sv_find_char(source, '\n', i);
        if (end == SV_NPOS) end = source.len;
        StrView line = sv_sub(source, i, end - i);
        i = end + 1;
        size_t start = 0;
        while (start < line.len && horizontal_space(line.ptr[start])) start++;
        if (line.len - start <= 7 || !sv_eq_ignore_ascii_case(sv_sub(line, start, 6), SV_LIT("module")) ||
            !horizontal_space(line.ptr[start + 6])) continue;
        start += 6;
        while (start < line.len && horizontal_space(line.ptr[start])) start++;
        size_t stop = start;
        while (stop < line.len && fortran_lsp_name_char(line.ptr[stop])) stop++;
        if (start == stop || (line.ptr[start] >= '0' && line.ptr[start] <= '9')) continue;
        size_t rest = stop;
        while (rest < line.len && (horizontal_space(line.ptr[rest]) || line.ptr[rest] == '\r')) rest++;
        if (rest < line.len && line.ptr[rest] != '!') continue;
        StrView name = sv_sub(line, start, stop - start);
        if (sv_eq_ignore_ascii_case(name, SV_LIT("procedure"))) continue;
        bool found = false;
        for (size_t k = 0; k < names.len && !found; k++) {
            found = sv_eq_ignore_ascii_case(name, str_view(&names.items[k]));
        }
        if (!found) {
            Str value = lower(name);
            array_push(&names, value);
        }
    }
    return names;
}

static bool doc_space(char c) { return horizontal_space(c) || c == '\r'; }

bool fortran_lsp_doc_line(StrView line, char mark, StrView *text) {
    size_t i = 0;
    while (i < line.len && horizontal_space(line.ptr[i])) i++;
    if (line.len - i < 2 || line.ptr[i] != '!' || line.ptr[i + 1] != mark) return false;
    if (text) {
        i += 2;
        if (i < line.len && line.ptr[i] == ' ') i++;
        size_t end = line.len;
        while (end > i && doc_space(line.ptr[end - 1])) end--;
        *text = sv_sub(line, i, end - i);
    }
    return true;
}

StrView fortran_lsp_doc_trim(StrView text) {
    size_t start = 0, end = text.len;
    while (start < end && horizontal_space(text.ptr[start])) start++;
    while (end > start && doc_space(text.ptr[end - 1])) end--;
    return sv_sub(text, start, end - start);
}

Str fortran_lsp_doc_inline_tags(StrView text) {
    Str out = STR_INIT;
    for (size_t i = 0; i < text.len; i++) {
        const char *p = text.ptr + i;
        if ((*p == '@' || *p == '\\') && i + 2 < text.len &&
            (p[1] == 'p' || p[1] == 'c' || p[1] == 'a') && p[2] == ' ' &&
            (i == 0 || p[-1] == ' ' || p[-1] == '(')) {
            size_t start = i + 3, end = start;
            while (end < text.len && fortran_lsp_name_char(text.ptr[end])) end++;
            if (end > start) {
                str_push(&out, '`');
                str_append(&out, sv_sub(text, start, end - start));
                str_push(&out, '`');
                i = end - 1;
                continue;
            }
        }
        str_push(&out, *p);
    }
    return out;
}

Str fortran_lsp_doc_summary(StrView text) {
    Str out = STR_INIT;
    for (size_t i = 0; i < text.len;) {
        size_t end = sv_find_char(text, '\n', i);
        if (end == SV_NPOS) end = text.len;
        StrView line = fortran_lsp_doc_trim(sv_sub(text, i, end - i));
        if (!line.len || sv_starts_with(line, SV_LIT("```"))) break;
        if (out.len) str_push(&out, ' ');
        str_append(&out, line);
        i = end + 1;
    }
    return out;
}
