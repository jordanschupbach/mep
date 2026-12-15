#include "objc_lsp_doc.h"

#include <ctype.h>

StrView objc_trim_whitespace(StrView text) {
    while (text.len && isspace((unsigned char)text.ptr[0])) {
        ++text.ptr;
        --text.len;
    }
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) --text.len;
    return text;
}

static bool next_line(StrView *rest, StrView *line) {
    if (!sv_split_next(rest, '\n', line)) return false;
    if (line->len && line->ptr[line->len - 1] == '\r') --line->len;
    return true;
}

static void append_line(Str *out, StrView line) {
    str_append(out, line);
    str_push(out, '\n');
}

Str objc_collapse_whitespace(StrView text) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < text.len; ++i) {
        const char byte = text.ptr[i];
        if (isspace((unsigned char)byte)) {
            space = out.len != 0;
            continue;
        }
        if (space) str_push(&out, ' ');
        space = false;
        str_push(&out, byte);
    }
    return out;
}

Str objc_doc_body(StrView comment) {
    Str out = STR_INIT;
    if (sv_starts_with(comment, SV_LIT("/*"))) {
        StrView rest = sv_sub(comment, 3, comment.len >= 5 ? comment.len - 5 : 0);
        StrView line;
        while (next_line(&rest, &line)) {
            size_t start = 0;
            while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) ++start;
            if (start < line.len && line.ptr[start] == '*' &&
                !(start + 1 < line.len && line.ptr[start + 1] == '/')) {
                ++start;
                if (start < line.len && line.ptr[start] == ' ') ++start;
            }
            append_line(&out, sv_tail(line, start));
        }
    } else {
        StrView line = comment.len > 3 ? sv_tail(comment, 3) : SV_LIT("");
        if (line.len && line.ptr[0] == '<') line = sv_tail(line, 1);
        if (line.len && line.ptr[0] == ' ') line = sv_tail(line, 1);
        append_line(&out, line);
    }
    return out;
}

typedef struct DocSections {
    Str body, params, returns, throws, see, other;
    Str *continuation;
} DocSections;

static void append_param(Str *out, StrView value) {
    if (sv_starts_with(value, SV_LIT("["))) {
        const size_t close = sv_find_char(value, ']', 0);
        if (close != SV_NPOS) value = objc_trim_whitespace(sv_tail(value, close + 1));
    }
    const size_t space = sv_find_any(value, " \t", 0);
    const StrView name = sv_sub(value, 0, space);
    const StrView detail = space == SV_NPOS ? SV_LIT("") : objc_trim_whitespace(sv_tail(value, space + 1));
    str_append_cstr(out, "- `");
    str_append(out, name);
    str_push(out, '`');
    if (detail.len) {
        str_append_cstr(out, " — ");
        str_append(out, detail);
    }
    str_push(out, '\n');
}

static void render_tag(DocSections *sections, StrView text) {
    const size_t space = sv_find_any(text, " \t", 0);
    const StrView tag = sv_sub(text, 1, space == SV_NPOS ? SV_NPOS : space - 1);
    const StrView value = space == SV_NPOS ? SV_LIT("") : objc_trim_whitespace(sv_tail(text, space + 1));
    sections->continuation = NULL;
    if (sv_eq_cstr(tag, "param")) {
        append_param(&sections->params, value);
        sections->continuation = &sections->params;
    } else if (sv_eq_cstr(tag, "throws") || sv_eq_cstr(tag, "exception") || sv_eq_cstr(tag, "throw")) {
        append_param(&sections->throws, value);
        sections->continuation = &sections->throws;
    } else if (sv_eq_cstr(tag, "return") || sv_eq_cstr(tag, "returns") || sv_eq_cstr(tag, "result")) {
        str_append(&sections->returns, value);
        sections->continuation = &sections->returns;
    } else if (sv_eq_cstr(tag, "see") || sv_eq_cstr(tag, "sa")) {
        str_append_cstr(&sections->see, "- `");
        str_append(&sections->see, value);
        str_append_cstr(&sections->see, "`\n");
    } else if (sv_eq_cstr(tag, "brief") || sv_eq_cstr(tag, "abstract") ||
               sv_eq_cstr(tag, "discussion") || sv_eq_cstr(tag, "details")) {
        append_line(&sections->body, value);
    } else {
        str_append_cstr(&sections->other, "**@");
        str_append(&sections->other, tag);
        str_append_cstr(&sections->other, "** ");
        append_line(&sections->other, value);
        sections->continuation = &sections->other;
    }
}

static void append_section(Str *out, const char *heading, Str *section) {
    if (section->len) {
        str_append_cstr(out, heading);
        str_append(out, str_view(section));
    }
    str_free(section);
}

static Str tidy_markdown(StrView raw) {
    Str out = STR_INIT;
    bool blank = false;
    StrView line;
    while (next_line(&raw, &line)) {
        if (!objc_trim_whitespace(line).len) {
            if (blank || !out.len) continue;
            blank = true;
        } else {
            blank = false;
        }
        append_line(&out, line);
    }
    while (out.len && (out.ptr[out.len - 1] == '\n' || out.ptr[out.len - 1] == ' '))
        str_truncate(&out, out.len - 1);
    return out;
}

Str objc_doc_markdown(StrView raw) {
    if (!objc_trim_whitespace(raw).len) return (Str)STR_INIT;
    DocSections sections = {0};
    bool in_code = false;
    StrView line;
    while (next_line(&raw, &line)) {
        const StrView text = objc_trim_whitespace(line);
        if (in_code) {
            if (sv_eq_cstr(text, "@endcode") || sv_eq_cstr(text, "\\endcode") || sv_eq_cstr(text, "```")) {
                str_append_cstr(&sections.body, "```\n");
                in_code = false;
            } else {
                append_line(&sections.body, line);
            }
        } else if (sv_eq_cstr(text, "@code") || sv_eq_cstr(text, "\\code") ||
                   sv_starts_with(text, SV_LIT("@code{")) || sv_starts_with(text, SV_LIT("```"))) {
            str_append_cstr(&sections.body, "\n```\n");
            in_code = true;
            sections.continuation = NULL;
        } else if (text.len > 1 && (text.ptr[0] == '@' || text.ptr[0] == '\\') &&
                   isalpha((unsigned char)text.ptr[1])) {
            render_tag(&sections, text);
        } else if (sections.continuation && text.len) {
            Str *out = sections.continuation;
            if (out == &sections.returns) {
                str_push(out, ' ');
                str_append(out, text);
            } else if (out->len && out->ptr[out->len - 1] == '\n') {
                out->ptr[out->len - 1] = ' ';
                append_line(out, text);
            }
        } else {
            sections.continuation = NULL;
            append_line(&sections.body, text.len ? line : SV_LIT(""));
        }
    }
    if (in_code) str_append_cstr(&sections.body, "```\n");
    append_section(&sections.body, "\n**Parameters**\n\n", &sections.params);
    if (sections.returns.len) {
        Str value = objc_collapse_whitespace(str_view(&sections.returns));
        str_append_cstr(&sections.body, "\n**Returns** ");
        append_line(&sections.body, str_view(&value));
        str_free(&value);
    }
    str_free(&sections.returns);
    append_section(&sections.body, "\n**Throws**\n\n", &sections.throws);
    append_section(&sections.body, "\n**See also**\n\n", &sections.see);
    append_section(&sections.body, "\n", &sections.other);
    Str out = tidy_markdown(str_view(&sections.body));
    str_free(&sections.body);
    return out;
}

Str objc_doc_first_sentence(StrView raw) {
    Str out = STR_INIT;
    StrView line;
    while (next_line(&raw, &line)) {
        StrView text = objc_trim_whitespace(line);
        if (sv_starts_with(text, SV_LIT("@brief ")) || sv_starts_with(text, SV_LIT("\\brief ")))
            text = objc_trim_whitespace(sv_tail(text, 7));
        if (!text.len) {
            if (out.len) break;
            continue;
        }
        if (text.ptr[0] == '@' || text.ptr[0] == '\\' || sv_starts_with(text, SV_LIT("```"))) break;
        if (out.len) str_push(&out, ' ');
        str_append(&out, text);
    }
    const size_t end = sv_find(str_view(&out), SV_LIT(". "), 0);
    if (end != SV_NPOS) str_truncate(&out, end + 1);
    return out;
}
