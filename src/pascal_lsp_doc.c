#include "pascal_lsp_doc.h"

#include <ctype.h>
#include <string.h>

#include "pascal_lexer.h"

static void decode_entities(Str *text) {
    static const char *const entities[][2] = {
        {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"},
    };
    for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
        str_replace_all(text, sv_from_cstr(entities[i][0]), sv_from_cstr(entities[i][1]));
    }
}

static StrView attribute(StrView tag, const char *name) {
    Str key = str_printf("%s=", name);
    const size_t at = sv_find(tag, str_view(&key), 0);
    const size_t start = at + key.len;
    str_free(&key);
    if (at == SV_NPOS || start >= tag.len) return SV_LIT("");
    const char quote = tag.ptr[start];
    if (quote != '"' && quote != '\'') return SV_LIT("");
    const size_t end = sv_find_char(tag, quote, start + 1);
    return end == SV_NPOS ? SV_LIT("") : sv_sub(tag, start + 1, end - start - 1);
}

static StrView strip_cref_kind(StrView name) {
    return name.len > 2 && name.ptr[1] == ':' ? sv_sub(name, 2, SV_NPOS) : name;
}

static void append_code(Str *out, StrView text) {
    str_push(out, '`');
    str_append(out, text);
    str_push(out, '`');
}

static Str inline_xml(StrView source) {
    Str out = STR_INIT;
    for (size_t i = 0; i < source.len;) {
        if (source.ptr[i] != '<') {
            str_push(&out, source.ptr[i++]);
            continue;
        }
        const size_t end = sv_find_char(source, '>', i);
        if (end == SV_NPOS) {
            str_append(&out, sv_sub(source, i, SV_NPOS));
            break;
        }
        const StrView tag = sv_sub(source, i + 1, end - i - 1);
        size_t name_len = 0;
        while (name_len < tag.len && (isalnum((unsigned char)tag.ptr[name_len]) || tag.ptr[name_len] == '/')) {
            ++name_len;
        }
        const StrView name = sv_sub(tag, 0, name_len);
        i = end + 1;
        if (sv_eq_ignore_ascii_case(name, SV_LIT("c")) || sv_eq_ignore_ascii_case(name, SV_LIT("/c"))) {
            str_push(&out, '`');
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("b")) || sv_eq_ignore_ascii_case(name, SV_LIT("/b")) ||
                   sv_eq_ignore_ascii_case(name, SV_LIT("strong")) || sv_eq_ignore_ascii_case(name, SV_LIT("/strong"))) {
            str_append_cstr(&out, "**");
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("i")) || sv_eq_ignore_ascii_case(name, SV_LIT("/i")) ||
                   sv_eq_ignore_ascii_case(name, SV_LIT("em")) || sv_eq_ignore_ascii_case(name, SV_LIT("/em"))) {
            str_push(&out, '*');
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("see")) || sv_eq_ignore_ascii_case(name, SV_LIT("seealso"))) {
            StrView ref = attribute(tag, "cref");
            if (!ref.len) ref = attribute(tag, "href");
            if (ref.len) append_code(&out, strip_cref_kind(ref));
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("paramref")) ||
                   sv_eq_ignore_ascii_case(name, SV_LIT("typeparamref"))) {
            append_code(&out, attribute(tag, "name"));
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("para"))) {
            if (out.len && out.ptr[out.len - 1] != '\n') str_append_cstr(&out, "\n\n");
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("/para"))) {
            str_append_cstr(&out, "\n\n");
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("br")) || sv_eq_ignore_ascii_case(name, SV_LIT("br/"))) {
            str_push(&out, '\n');
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("code"))) {
            const size_t close = sv_find(source, SV_LIT("</code>"), i);
            StrView body = sv_sub(source, i, close == SV_NPOS ? SV_NPOS : close - i);
            while (body.len && body.ptr[0] == '\n') body = sv_sub(body, 1, SV_NPOS);
            while (body.len && (body.ptr[body.len - 1] == '\n' || body.ptr[body.len - 1] == ' ')) --body.len;
            Str decoded = str_from(body);
            decode_entities(&decoded);
            str_append_cstr(&out, "\n\n```\n");
            str_append(&out, str_view(&decoded));
            str_append_cstr(&out, "\n```\n\n");
            str_free(&decoded);
            i = close == SV_NPOS ? source.len : close + sizeof("</code>") - 1;
        } else if (sv_eq_ignore_ascii_case(name, SV_LIT("item"))) {
            str_append_cstr(&out, "\n- ");
        }
    }
    decode_entities(&out);
    return out;
}

static StrView next_line(StrView text, size_t *at) {
    const size_t end = sv_find_char(text, '\n', *at);
    const StrView line = sv_sub(text, *at, end == SV_NPOS ? SV_NPOS : end - *at);
    *at = end == SV_NPOS ? text.len : end + 1;
    return line;
}

static Str tidy_markdown(StrView text) {
    Str out = STR_INIT;
    bool blank = false, code = false;
    for (size_t at = 0; at < text.len;) {
        StrView line = next_line(text, &at);
        const StrView trimmed = sv_trim(line);
        if (sv_starts_with(trimmed, SV_LIT("```"))) code = !code;
        if (!code) line = trimmed;
        while (line.len && line.ptr[line.len - 1] == ' ') --line.len;
        if (!line.len && (blank || !out.len)) continue;
        blank = !line.len;
        str_append(&out, line);
        str_push(&out, '\n');
    }
    size_t end = out.len;
    while (end && out.ptr[end - 1] == '\n') --end;
    str_truncate(&out, end);
    return out;
}

typedef struct Element {
    StrView open, body;
} Element;

static bool element_at(StrView raw, StrView lower, const char *tag, size_t *at, Element *element) {
    Str key = str_printf("<%s", tag);
    const size_t key_len = key.len;
    size_t start = *at;
    while ((start = sv_find(lower, str_view(&key), start)) != SV_NPOS) {
        const size_t after = start + key_len;
        const char c = after < lower.len ? lower.ptr[after] : '>';
        if (c == '>' || c == ' ' || c == '/') break;
        ++start;
    }
    str_free(&key);
    if (start == SV_NPOS) return false;
    const size_t gt = sv_find_char(raw, '>', start);
    if (gt == SV_NPOS) return false;
    element->open = sv_sub(raw, start + 1, gt - start - 1);
    if (element->open.len && raw.ptr[gt - 1] == '/') {
        element->body = SV_LIT("");
        *at = gt + 1;
        return true;
    }
    key = str_printf("</%s>", tag);
    const size_t close = sv_find(lower, str_view(&key), gt);
    element->body = sv_sub(raw, gt + 1, close == SV_NPOS ? SV_NPOS : close - gt - 1);
    *at = close == SV_NPOS ? raw.len : close + key.len;
    str_free(&key);
    return true;
}

static void append_collapsed(Str *out, StrView text) {
    bool space = false, seen = false;
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (isspace((unsigned char)c)) {
            space = seen;
            continue;
        }
        if (space) str_push(out, ' ');
        str_push(out, c);
        seen = true;
        space = false;
    }
}

static void append_element(Str *out, StrView raw, StrView lower, const char *tag, const char *heading,
                           bool collapse) {
    size_t next = 0;
    Element element;
    if (!element_at(raw, lower, tag, &next, &element)) return;
    Str body = inline_xml(element.body);
    str_append_cstr(out, heading);
    if (collapse) append_collapsed(out, str_view(&body));
    else str_append(out, str_view(&body));
    str_append_cstr(out, "\n\n");
    str_free(&body);
}

static void append_list(Str *out, StrView raw, StrView lower, const char *const *tags, size_t count,
                        const char *heading, const char *attr) {
    bool started = false;
    for (size_t i = 0; i < count; ++i) {
        size_t next = 0;
        Element element;
        while (element_at(raw, lower, tags[i], &next, &element)) {
            if (!started) str_append_cstr(out, heading);
            started = true;
            StrView label = attribute(element.open, attr);
            if (strcmp(attr, "cref") == 0) label = strip_cref_kind(label);
            str_append_cstr(out, "- ");
            append_code(out, label);
            str_append_cstr(out, " — ");
            Str body = inline_xml(element.body);
            append_collapsed(out, str_view(&body));
            str_push(out, '\n');
            str_free(&body);
        }
    }
    if (started) str_push(out, '\n');
}

Str pascal_lsp_render_doc(StrView raw) {
    Str lower = STR_INIT;
    pascal_lower(raw, &lower);
    const StrView xml = str_view(&lower);
    const bool has_tags = sv_find(xml, SV_LIT("<summary"), 0) != SV_NPOS || sv_find(xml, SV_LIT("<param"), 0) != SV_NPOS ||
                          sv_find(xml, SV_LIT("<remarks"), 0) != SV_NPOS || sv_find(xml, SV_LIT("<returns"), 0) != SV_NPOS;
    Str out = STR_INIT;
    if (has_tags) {
        const char *const params[] = {"param", "typeparam"};
        const char *const raises[] = {"exception"};
        append_element(&out, raw, xml, "summary", "", false);
        append_element(&out, raw, xml, "remarks", "", false);
        append_list(&out, raw, xml, params, 2, "**Parameters**\n\n", "name");
        append_element(&out, raw, xml, "returns", "**Returns** ", true);
        append_list(&out, raw, xml, raises, 1, "**Raises**\n\n", "cref");
        append_element(&out, raw, xml, "example", "**Example**\n\n", false);
    }
    Str result = tidy_markdown(has_tags ? str_view(&out) : raw);
    str_free(&out);
    str_free(&lower);
    return result;
}

Str pascal_lsp_doc_summary(StrView raw) {
    Str markdown = pascal_lsp_render_doc(raw);
    const StrView text = str_view(&markdown);
    Str paragraph = STR_INIT;
    for (size_t at = 0; at < text.len;) {
        const StrView line = sv_trim(next_line(text, &at));
        if (!line.len) {
            if (paragraph.len) break;
            continue;
        }
        if (sv_starts_with(line, SV_LIT("- ")) || sv_starts_with(line, SV_LIT("```")) ||
            sv_starts_with(line, SV_LIT("**"))) break;
        if (paragraph.len) str_push(&paragraph, ' ');
        str_append(&paragraph, line);
    }
    str_free(&markdown);
    const size_t end = sv_find(str_view(&paragraph), SV_LIT(". "), 0);
    if (end != SV_NPOS) str_truncate(&paragraph, end + 1);
    return paragraph;
}
