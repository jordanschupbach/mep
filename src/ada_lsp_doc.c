#include "ada_lsp_internal.h"

StrView ada_param_text(Arena *a, Param p) {
    Str out = str_from(p.name);
    str_append_cstr(&out, " :");
    if (p.mode.len) {
        str_push(&out, ' ');
        str_append(&out, p.mode);
    }
    if (p.type.len) {
        str_push(&out, ' ');
        str_append(&out, p.type);
    }
    if (p.def.len) {
        str_append_cstr(&out, " := ");
        str_append(&out, p.def);
    }
    return indexed_take(a, &out);
}

StrView ada_nominal(Arena *a, StrView type) {
    if (!type.len) return SV_LIT("");
    StrView t = indexed_lower(a, sv_trim(type));
    const char *const words[] = {"not null ", "access ", "all ", "constant ",  "aliased ",
                                 "in out ",   "in ",     "out ", "protected ", "limited "};
    for (bool again = true; again;) {
        again = false;
        for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++) {
            StrView w = sv_from_cstr(words[i]);
            if (sv_starts_with(t, w)) {
                t = sv_trim(sv_tail(t, w.len));
                again = true;
            }
        }
    }
    return sv_sub(t, 0, sv_find_any(t, "( ';[", 0));
}
StrView ada_first_sentence(Arena *a, StrView raw) {
    Str para = {0};
    StrView line;
    while (sv_split_next(&raw, '\n', &line)) {
        StrView t = sv_trim(line);
        if (!t.len) {
            if (para.len) break;
            continue;
        }
        if (t.ptr[0] == '@' || sv_starts_with(line, SV_LIT("   "))) break;
        if (para.len) str_push(&para, ' ');
        str_append(&para, t);
    }
    size_t stop = sv_find(str_view(&para), SV_LIT(". "), 0);
    if (stop != SV_NPOS) str_truncate(&para, stop + 1);
    return indexed_take(a, &para);
}
static void append_line(Str *out, StrView t) {
    str_append(out, t);
    str_push(out, '\n');
}
static void flush_code(Str *body, IndexedStrings *code) {
    if (!code->len) return;
    size_t indent = SIZE_MAX;
    for (size_t i = 0; i < code->len; i++) {
        StrView c = code->items[i];
        if (!sv_trim(c).len) continue;
        size_t k = 0;
        while (k < c.len && c.ptr[k] == ' ')
            k++;
        if (k < indent) indent = k;
    }
    while (code->len && !sv_trim(code->items[code->len - 1]).len)
        code->len--;
    str_append_cstr(body, "\n```\n");
    for (size_t i = 0; i < code->len; i++) {
        StrView c = code->items[i];
        append_line(body, c.len >= indent ? sv_tail(c, indent) : sv_trim(c));
    }
    str_append_cstr(body, "```\n\n");
    code->len = 0;
}
static StrView tidy(Arena *a, StrView raw) {
    Str out = {0};
    bool code = false, blank = false;
    StrView line;
    while (sv_split_next(&raw, '\n', &line)) {
        StrView t = sv_trim(line);
        bool fence = sv_starts_with(t, SV_LIT("```"));
        if (fence)
            code = !code;
        else if (code)
            t = line;
        while (t.len && t.ptr[t.len - 1] == ' ')
            t.len--;
        if (!t.len && (blank || !out.len)) continue;
        blank = !t.len;
        append_line(&out, t);
    }
    while (out.len && out.ptr[out.len - 1] == '\n')
        out.len--;
    return indexed_take(a, &out);
}
static StrView word(StrView *rest) {
    size_t i = sv_find_char(*rest, ' ', 0);
    StrView w = sv_sub(*rest, 0, i);
    *rest = i == SV_NPOS ? SV_LIT("") : sv_trim(sv_tail(*rest, i + 1));
    return w;
}
// GNATdoc attaches continuation lines to the last tag. Indented prose
// becomes a fenced block with its common leading margin removed.
StrView ada_render_doc(Arena *a, StrView raw) {
    Str body = {0}, params = {0}, returns = {0}, raises = {0}, other = {0}, *cur = NULL;
    IndexedStrings code = {0};
    StrView line;
    while (sv_split_next(&raw, '\n', &line)) {
        StrView t = sv_trim(line);
        if (t.len && t.ptr[0] == '@') {
            flush_code(&body, &code);
            StrView rest = sv_tail(t, 1);
            StrView tag = indexed_lower(a, word(&rest));
            bool exception = sv_eq_cstr(tag, "exception") || sv_eq_cstr(tag, "raise");
            if (exception || sv_eq_cstr(tag, "param") || sv_eq_cstr(tag, "field") || sv_eq_cstr(tag, "value")) {
                StrView name = word(&rest);
                cur = exception ? &raises : &params;
                str_append_cstr(cur, "- `");
                str_append(cur, name);
                str_push(cur, '`');
                if (rest.len) str_append_cstr(cur, " — ");
                append_line(cur, rest);
            } else if (sv_eq_cstr(tag, "return")) {
                str_append(&returns, rest);
                cur = &returns;
            } else if (sv_eq_cstr(tag, "summary") || sv_eq_cstr(tag, "description")) {
                append_line(&body, rest);
                cur = NULL;
            } else {
                str_append_cstr(&other, "**@");
                str_append(&other, tag);
                str_append_cstr(&other, "** ");
                append_line(&other, rest);
                cur = &other;
            }
        } else if (cur && t.len) {
            if (cur == &returns) {
                str_push(cur, ' ');
                str_append(cur, t);
            } else if (cur->len && cur->ptr[cur->len - 1] == '\n') {
                cur->ptr[cur->len - 1] = ' ';
                append_line(cur, t);
            }
        } else if (!t.len) {
            cur = NULL;
            if (code.len)
                arena_push(a, &code, SV_LIT(""));
            else
                str_push(&body, '\n');
        } else if (sv_starts_with(line, SV_LIT("   "))) {
            arena_push(a, &code, line);
        } else {
            flush_code(&body, &code);
            append_line(&body, line);
        }
    }
    flush_code(&body, &code);
    if (params.len) {
        str_append_cstr(&body, "\n**Parameters**\n\n");
        str_append(&body, str_view(&params));
    }
    if (returns.len) {
        str_append_cstr(&body, "\n**Returns** ");
        append_line(&body, indexed_collapse(a, str_view(&returns)));
    }
    if (raises.len) {
        str_append_cstr(&body, "\n**Raises**\n\n");
        str_append(&body, str_view(&raises));
    }
    if (other.len) {
        str_push(&body, '\n');
        str_append(&body, str_view(&other));
    }
    StrView result = tidy(a, str_view(&body));
    str_free(&body);
    str_free(&params);
    str_free(&returns);
    str_free(&raises);
    str_free(&other);
    return result;
}
