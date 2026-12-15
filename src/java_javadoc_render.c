#include "java_javadoc_render.h"

#include <ctype.h>

#include "base/array.h"

static void append_owned(Str *out, Str value) {
    str_append(out, str_view(&value));
    str_free(&value);
}

static void code_span(Str *out, StrView value) {
    str_push(out, '`');
    str_append(out, value);
    str_push(out, '`');
}

static void decode_entities(Str *out, StrView text) {
    static const struct { const char *entity, *value; } entities[] = {
        {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"},
        {"&quot;", "\""}, {"&#39;", "'"}, {"&apos;", "'"},
        {"&#64;", "@"}, {"&nbsp;", " "}, {"&#47;", "/"},
        {"&#42;", "*"}, {"&#123;", "{"}, {"&#125;", "}"},
    };
    while (text.len) {
        size_t consumed = 0;
        if (text.ptr[0] == '&') {
            for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); i++) {
                StrView entity = sv_from_cstr(entities[i].entity);
                if (!sv_starts_with(text, entity)) continue;
                str_append_cstr(out, entities[i].value);
                consumed = entity.len;
                break;
            }
        }
        if (!consumed) {
            str_push(out, text.ptr[0]);
            consumed = 1;
        }
        text = sv_tail(text, consumed);
    }
}

static void link_text(Str *out, StrView arg) {
    StrView text = sv_trim(arg);
    size_t depth = 0;
    for (size_t i = 0; i < text.len; i++) {
        char c = text.ptr[i];
        if (c == '(') depth++;
        if (c == ')' && depth) depth--;
        if (!depth && isspace((unsigned char)c)) {
            str_append(out, sv_trim(sv_tail(text, i + 1)));
            return;
        }
    }
    if (sv_starts_with(text, SV_LIT("#"))) text = sv_tail(text, 1);
    str_push(out, '`');
    for (size_t i = 0; i < text.len; i++) str_push(out, text.ptr[i] == '#' ? '.' : text.ptr[i]);
    str_push(out, '`');
}

static void inline_text(Str *out, StrView text);

static size_t inline_tag(Str *out, StrView text) {
    size_t end = 2, depth = 1;
    while (end < text.len) {
        char c = text.ptr[end];
        if (c == '{') depth++;
        if (c == '}' && --depth == 0) break;
        end++;
    }
    StrView inner = sv_sub(text, 2, end - 2);
    size_t space = 0;
    while (space < inner.len && !isspace((unsigned char)inner.ptr[space])) space++;
    StrView tag = sv_sub(inner, 0, space);
    StrView arg = sv_tail(inner, space + 1);
    if (sv_eq_cstr(tag, "code")) code_span(out, sv_trim(arg));
    else if (sv_eq_cstr(tag, "link") || sv_eq_cstr(tag, "linkplain")) link_text(out, arg);
    else if (sv_eq_cstr(tag, "value")) {
        if (arg.len) code_span(out, sv_trim(arg));
        else str_append_cstr(out, "(value)");
    } else if (sv_eq_cstr(tag, "inheritDoc")) str_append_cstr(out, "(inherited documentation)");
    else if (sv_eq_cstr(tag, "summary")) inline_text(out, arg);
    else str_append(out, sv_trim(arg));
    return end < text.len ? end + 1 : end;
}

static bool html_tag(Str *out, StrView tag) {
    bool close = tag.len && tag.ptr[0] == '/';
    if (close) tag = sv_tail(tag, 1);
    size_t length = 0;
    while (length < tag.len && isalnum((unsigned char)tag.ptr[length])) length++;
    if (!length) return false;
    StrView name = sv_sub(tag, 0, length);
    const char *replacement = "";
    if (sv_eq_ignore_ascii_case(name, SV_LIT("p"))) replacement = close ? "" : "\n\n";
    else if (sv_eq_ignore_ascii_case(name, SV_LIT("br"))) replacement = "  \n";
    else if (sv_eq_ignore_ascii_case(name, SV_LIT("code")) || sv_eq_ignore_ascii_case(name, SV_LIT("tt"))) replacement = "`";
    else if (sv_eq_ignore_ascii_case(name, SV_LIT("b")) || sv_eq_ignore_ascii_case(name, SV_LIT("strong"))) replacement = "**";
    else if (sv_eq_ignore_ascii_case(name, SV_LIT("i")) || sv_eq_ignore_ascii_case(name, SV_LIT("em")) ||
             sv_eq_ignore_ascii_case(name, SV_LIT("var"))) replacement = "*";
    else if (sv_eq_ignore_ascii_case(name, SV_LIT("li")) || sv_eq_ignore_ascii_case(name, SV_LIT("dt"))) replacement = close ? "" : "\n- ";
    else if (sv_eq_ignore_ascii_case(name, SV_LIT("ul")) || sv_eq_ignore_ascii_case(name, SV_LIT("ol")) ||
             sv_eq_ignore_ascii_case(name, SV_LIT("dl"))) replacement = "\n";
    else if (sv_eq_ignore_ascii_case(name, SV_LIT("dd"))) replacement = close ? "" : ": ";
    else if (name.len == 2 && tolower((unsigned char)name.ptr[0]) == 'h' && isdigit((unsigned char)name.ptr[1])) {
        replacement = close ? "**\n\n" : "\n\n**";
    }
    str_append_cstr(out, replacement);
    return true;
}

static void inline_text(Str *out, StrView text) {
    Str raw = {0};
    while (text.len) {
        if (sv_starts_with(text, SV_LIT("{@"))) {
            size_t consumed = inline_tag(&raw, text);
            text = sv_tail(text, consumed);
            continue;
        }
        if (text.ptr[0] == '<') {
            size_t end = sv_find_char(text, '>', 0);
            if (end != SV_NPOS && html_tag(&raw, sv_sub(text, 1, end - 1))) {
                text = sv_tail(text, end + 1);
                continue;
            }
        }
        str_push(&raw, text.ptr[0]);
        text = sv_tail(text, 1);
    }
    decode_entities(out, str_view(&raw));
    str_free(&raw);
}

static size_t preformatted(StrView text) {
    for (size_t i = 0; i + 4 <= text.len; i++) {
        StrView prefix = sv_sub(text, i, 4);
        if ((sv_eq_cstr(prefix, "<pre") || sv_eq_cstr(prefix, "<PRE")) &&
            (i + 4 == text.len || text.ptr[i + 4] == '>' || text.ptr[i + 4] == ' ')) return i;
    }
    return SV_NPOS;
}

static Str description(StrView text) {
    Str raw = {0};
    for (;;) {
        size_t pre = preformatted(text);
        inline_text(&raw, sv_sub(text, 0, pre));
        if (pre == SV_NPOS) break;
        size_t body = sv_find_char(text, '>', pre);
        if (body == SV_NPOS) break;
        size_t close = sv_find(text, SV_LIT("</pre>"), body);
        if (close == SV_NPOS) close = sv_find(text, SV_LIT("</PRE>"), body);
        size_t end = close == SV_NPOS ? text.len : close;
        StrView code = sv_sub(text, body + 1, end - body - 1);
        StrView trimmed = sv_trim(code);
        if (sv_starts_with(trimmed, SV_LIT("{@code")) && sv_ends_with(trimmed, SV_LIT("}"))) {
            code = sv_sub(trimmed, 6, trimmed.len - 7);
        }
        while (code.len && code.ptr[0] == '\n') code = sv_tail(code, 1);
        while (code.len && (code.ptr[code.len - 1] == '\n' || code.ptr[code.len - 1] == ' ')) code.len--;
        str_append_cstr(&raw, "\n\n```java\n");
        decode_entities(&raw, code);
        str_append_cstr(&raw, "\n```\n\n");
        if (close == SV_NPOS) break;
        text = sv_tail(text, close + 6);
    }
    Str tidy = {0};
    int newlines = 0;
    for (size_t i = 0; i < raw.len; i++) {
        char c = raw.ptr[i];
        if (c == '\n') {
            if (++newlines > 2) continue;
        } else {
            newlines = 0;
        }
        str_push(&tidy, c);
    }
    str_free(&raw);
    Str result = str_from(sv_trim(str_view(&tidy)));
    str_free(&tidy);
    return result;
}

typedef struct DocTag {
    StrView name;
    Str text;
} DocTag;

typedef ARRAY(DocTag) DocTags;

static DocTags collect_tags(StrView text, Str *body) {
    DocTags tags = {0};
    bool in_pre = false;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        StrView trimmed = sv_trim(line);
        if (sv_find(line, SV_LIT("<pre"), 0) != SV_NPOS) in_pre = true;
        if (!in_pre && trimmed.len > 1 && trimmed.ptr[0] == '@' && isalpha((unsigned char)trimmed.ptr[1])) {
            size_t space = 1;
            while (space < trimmed.len && !isspace((unsigned char)trimmed.ptr[space])) space++;
            DocTag tag = {sv_sub(trimmed, 1, space - 1), str_from(sv_trim(sv_tail(trimmed, space)))};
            array_push(&tags, tag);
        } else if (tags.len) {
            Str *content = &tags.items[tags.len - 1].text;
            if (content->len) str_push(content, '\n');
            str_append(content, line);
        } else {
            str_append(body, line);
            str_push(body, '\n');
        }
        if (sv_find(line, SV_LIT("</pre>"), 0) != SV_NPOS) in_pre = false;
    }
    return tags;
}

static void section(Str *out, const char *title, StrView content) {
    if (!title[0] && !content.len) return;
    if (out->len) str_append_cstr(out, "\n\n");
    str_append_cstr(out, title);
    str_append(out, content);
}

static void one_line(Str *out, StrView content) {
    size_t first = out->len;
    inline_text(out, sv_trim(content));
    for (size_t i = first; i < out->len; i++) {
        if (out->ptr[i] == '\n') out->ptr[i] = ' ';
    }
}

static void list_tag(Str *out, StrView content) {
    StrView text = sv_trim(content);
    size_t space = 0;
    int angle = 0;
    while (space < text.len && (angle > 0 || !isspace((unsigned char)text.ptr[space]))) {
        if (text.ptr[space] == '<') angle++;
        if (text.ptr[space] == '>') angle--;
        space++;
    }
    str_append_cstr(out, "\n- ");
    code_span(out, sv_sub(text, 0, space));
    StrView rest = sv_trim(sv_tail(text, space));
    if (rest.len) {
        str_append_cstr(out, " -- ");
        one_line(out, rest);
    }
}

static bool hidden_tag(StrView tag) {
    return sv_eq_cstr(tag, "deprecated") || sv_eq_cstr(tag, "author") || sv_eq_cstr(tag, "version") ||
           sv_eq_cstr(tag, "serial") || sv_eq_cstr(tag, "serialField") || sv_eq_cstr(tag, "serialData") ||
           sv_eq_cstr(tag, "hidden");
}

Str java_javadoc_render(StrView doc) {
    Str out = {0}, body = {0};
    DocTags tags = collect_tags(doc, &body);
    for (size_t i = 0; i < tags.len; i++) {
        const DocTag *tag = &tags.items[i];
        if (!sv_eq_cstr(tag->name, "deprecated")) continue;
        section(&out, "**Deprecated.** ", (StrView){0});
        one_line(&out, str_view(&tag->text));
    }
    Str desc = description(str_view(&body));
    section(&out, "", str_view(&desc));
    str_free(&desc);
    str_free(&body);
    Str params = {0}, exceptions = {0}, see = {0}, extra = {0}, returns = {0}, since = {0};
    for (size_t i = 0; i < tags.len; i++) {
        DocTag *tag = &tags.items[i];
        StrView name = tag->name, text = str_view(&tag->text);
        if (sv_eq_cstr(name, "param")) {
            list_tag(&params, text);
        } else if (sv_eq_cstr(name, "throws") || sv_eq_cstr(name, "exception")) {
            list_tag(&exceptions, text);
        } else if (sv_eq_cstr(name, "return") || sv_eq_cstr(name, "since")) {
            Str *value = sv_eq_cstr(name, "return") ? &returns : &since;
            str_clear(value);
            one_line(value, text);
        } else if (sv_eq_cstr(name, "see")) {
            StrView ref = sv_trim(text);
            if (see.len) str_append_cstr(&see, ", ");
            if (ref.len && ref.ptr[0] != '"' && ref.ptr[0] != '<') link_text(&see, ref);
            else one_line(&see, ref);
        } else {
            const char *title = NULL;
            if (sv_eq_cstr(name, "apiNote")) title = "**API Note:** ";
            else if (sv_eq_cstr(name, "implNote")) title = "**Implementation Note:** ";
            else if (sv_eq_cstr(name, "implSpec")) title = "**Implementation Requirements:** ";
            if (title) {
                Str note = description(text);
                section(&extra, title, str_view(&note));
                str_free(&note);
            } else if (!hidden_tag(name)) {
                section(&extra, "**@", name);
                str_append_cstr(&extra, "** ");
                one_line(&extra, text);
            }
        }
        str_free(&tag->text);
    }
    array_free(&tags);
    if (params.len) section(&out, "**Parameters:**", str_view(&params));
    if (returns.len) section(&out, "**Returns:** ", str_view(&returns));
    if (exceptions.len) section(&out, "**Throws:**", str_view(&exceptions));
    section(&out, "", str_view(&extra));
    if (see.len) section(&out, "**See also:** ", str_view(&see));
    if (since.len) section(&out, "**Since:** ", str_view(&since));
    str_free(&params);
    str_free(&returns);
    str_free(&exceptions);
    str_free(&extra);
    str_free(&see);
    str_free(&since);
    return out;
}

Str java_javadoc_render_decl(StrView signature, StrView kind, StrView package, StrView owner,
                             StrView doc, StrView file, int line) {
    Str out = str_from_cstr("```java\n");
    str_append(&out, signature);
    str_append_cstr(&out, "\n```\n\n");
    str_append(&out, kind);
    if (package.len || owner.len) {
        str_append_cstr(&out, " in `");
        str_append(&out, package);
        if (package.len && owner.len) str_push(&out, '.');
        str_append(&out, owner);
        str_push(&out, '`');
    }
    Str body = java_javadoc_render(doc);
    if (body.len) str_append_cstr(&out, "\n\n");
    append_owned(&out, body);
    if (file.len) {
        str_append_cstr(&out, "\n\n");
        str_append(&out, file);
        str_appendf(&out, ":%d", line);
    }
    return out;
}
