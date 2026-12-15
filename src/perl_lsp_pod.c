#include "perl_lsp_pod.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }
static bool pod_code(char c) { return c && strchr("BICLEFSXZ", c); }

static void repeat(Str *out, char c, size_t count) {
    for (size_t i = 0; i < count; ++i) str_push(out, c);
}

static Str collapse(StrView text) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < text.len; ++i) {
        const unsigned char c = (unsigned char)text.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = out.len != 0;
        } else {
            if (space) str_push(&out, ' ');
            str_push(&out, (char)c);
            space = false;
        }
    }
    return out;
}

static void entity(Str *out, StrView inner) {
    static const struct { const char *name; char value; } entities[] = {
        {"lt", '<'}, {"gt", '>'}, {"verbar", '|'}, {"sol", '/'}, {"quot", '"'},
        {"amp", '&'}, {"apos", '\''}, {"nbsp", ' '},
    };
    for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
        if (sv_eq_cstr(inner, entities[i].name)) {
            str_push(out, entities[i].value);
            return;
        }
    }
    if (inner.len && isdigit((unsigned char)inner.ptr[0])) {
        Str number = str_from(inner);
        const bool hex = inner.len > 1 && inner.ptr[0] == '0' && (inner.ptr[1] == 'x' || inner.ptr[1] == 'X');
        const long value = strtol(str_cstr(&number), NULL, hex ? 16 : 10);
        if (value > 0 && value < 128) str_push(out, (char)value);
        str_free(&number);
    } else {
        str_append(out, inner);
    }
}

static size_t inline_end(StrView text, size_t *start, size_t brackets, size_t *after) {
    if (brackets > 1) {
        Str closer = str_from_cstr(" ");
        repeat(&closer, '>', brackets);
        const size_t end = sv_find(text, str_view(&closer), *start);
        if (end != SV_NPOS) {
            *after = end + closer.len;
            while (*start < end && text.ptr[*start] == ' ') ++*start;
        }
        str_free(&closer);
        return end;
    }
    size_t depth = 1;
    for (size_t i = *start; i < text.len; ++i) {
        if (text.ptr[i] == '<' && pod_code(text.ptr[i - 1])) ++depth;
        else if (text.ptr[i] == '>' && --depth == 0) {
            *after = i + 1;
            return i;
        }
    }
    return SV_NPOS;
}

static void inline_text(Str *out, StrView text, bool plain, bool code);

static void inline_link(Str *out, StrView inner, bool plain, bool code) {
    const size_t bar = sv_find_char(inner, '|', 0);
    if (bar != SV_NPOS) {
        inline_text(out, sv_sub(inner, 0, bar), plain, code);
        return;
    }
    const size_t slash = sv_find_char(inner, '/', 0);
    if (slash == SV_NPOS) {
        inline_text(out, inner, plain, code);
        return;
    }
    StrView section = sv_tail(inner, slash + 1);
    if (section.len >= 2 && section.ptr[0] == '"' && section.ptr[section.len - 1] == '"') {
        section = sv_sub(section, 1, section.len - 2);
    }
    Str label = str_from(section);
    if (slash) {
        str_append_cstr(&label, " in ");
        str_append(&label, sv_sub(inner, 0, slash));
    }
    inline_text(out, str_view(&label), plain, code);
    str_free(&label);
}

static void inline_text(Str *out, StrView text, bool plain, bool code) {
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (!pod_code(c) || i + 1 >= text.len || text.ptr[i + 1] != '<') {
            str_push(out, c);
            continue;
        }
        size_t start = i + 1;
        while (start < text.len && text.ptr[start] == '<') ++start;
        const size_t brackets = start - i - 1;
        size_t after = 0;
        const size_t end = inline_end(text, &start, brackets, &after);
        if (end == SV_NPOS) {
            str_push(out, c);
            continue;
        }
        const StrView inner = sv_sub(text, start, end - start);
        switch (c) {
        case 'B':
        case 'I': {
            const char *mark = c == 'B' ? "**" : "*";
            if (!plain && !code) str_append_cstr(out, mark);
            inline_text(out, inner, plain, code);
            if (!plain && !code) str_append_cstr(out, mark);
            break;
        }
        case 'C':
        case 'F': {
            Str literal = STR_INIT;
            inline_text(&literal, inner, true, true);
            const bool ticks = sv_find_char(str_view(&literal), '`', 0) != SV_NPOS;
            if (!plain && !code) str_append_cstr(out, ticks ? "`` " : "`");
            str_append(out, str_view(&literal));
            if (!plain && !code) str_append_cstr(out, ticks ? " ``" : "`");
            str_free(&literal);
            break;
        }
        case 'L': inline_link(out, inner, plain, code); break;
        case 'E': entity(out, inner); break;
        case 'S': inline_text(out, inner, plain, code); break;
        default: break;
        }
        i = after - 1;
    }
}

Str perl_pod_inline(StrView text, bool plain) {
    Str out = STR_INIT;
    inline_text(&out, text, plain, false);
    return out;
}

typedef enum ParagraphKind { ORDINARY, COMMAND, VERBATIM } ParagraphKind;

typedef struct Paragraph {
    ParagraphKind kind;
    Str text;
    StrView command;
    StrView content;
} Paragraph;

typedef ARRAY(Paragraph) Paragraphs;

static StrView strip_cr(StrView line) {
    if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
    return line;
}

static void flush_paragraph(Paragraphs *paragraphs, Str *text) {
    if (!text->len) return;
    Paragraph p = {.text = *text, .content = str_view(text)};
    if (text->ptr[0] == '=') {
        p.kind = COMMAND;
        size_t end = 1;
        while (end < text->len && ident_char((unsigned char)text->ptr[end])) ++end;
        p.command = sv_sub(p.content, 1, end - 1);
        p.content = sv_trim(sv_tail(p.content, end));
    } else if (text->ptr[0] == ' ' || text->ptr[0] == '\t') {
        p.kind = VERBATIM;
    }
    array_push(paragraphs, p);
    *text = (Str)STR_INIT;
}

static Paragraphs paragraphs(StrView pod) {
    Paragraphs result = {0};
    Str part = STR_INIT;
    StrView line;
    while (sv_split_next(&pod, '\n', &line)) {
        line = strip_cr(line);
        if (!sv_trim(line).len) {
            flush_paragraph(&result, &part);
        } else {
            if (part.len) str_push(&part, '\n');
            str_append(&part, line);
        }
    }
    flush_paragraph(&result, &part);
    return result;
}

static void paragraphs_free(Paragraphs *paragraphs) {
    for (size_t i = 0; i < paragraphs->len; ++i) str_free(&paragraphs->items[i].text);
    array_free(paragraphs);
}

static void emit(Str *out, StrView block) {
    if (!block.len) return;
    if (out->len) str_append_cstr(out, "\n\n");
    str_append(out, block);
}

static Str dedent(StrView text) {
    size_t common = SV_NPOS;
    StrView rest = text, line;
    while (sv_split_next(&rest, '\n', &line)) {
        line = strip_cr(line);
        if (!sv_trim(line).len) continue;
        size_t i = 0;
        while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
        if (i < common) common = i;
    }
    if (common == SV_NPOS) common = 0;
    Str out = STR_INIT;
    while (sv_split_next(&text, '\n', &line)) {
        str_append(&out, sv_tail(strip_cr(line), common));
        if (text.ptr) str_push(&out, '\n');
    }
    size_t end = out.len;
    while (end && out.ptr[end - 1] == '\n') --end;
    str_truncate(&out, end);
    return out;
}

static void flush_verbatim(Str *out, Str *pending, size_t depth) {
    if (!pending->len) return;
    Str body = dedent(str_view(pending)), fence = STR_INIT;
    repeat(&fence, ' ', depth * 2);
    str_append_cstr(&fence, "```perl\n");
    StrView rest = str_view(&body), line;
    while (sv_split_next(&rest, '\n', &line)) {
        repeat(&fence, ' ', depth * 2);
        str_append(&fence, line);
        str_push(&fence, '\n');
    }
    repeat(&fence, ' ', depth * 2);
    str_append_cstr(&fence, "```");
    emit(out, str_view(&fence));
    str_clear(pending);
    str_free(&body);
    str_free(&fence);
}

static void emit_item(Str *out, StrView content, size_t depth) {
    Str item = STR_INIT, label = collapse(content);
    repeat(&item, ' ', depth ? (depth - 1) * 2 : 0);
    StrView text = str_view(&label);
    if (!text.len || sv_eq_cstr(text, "*")) {
        str_push(&item, '-');
    } else if (text.len > 1 && isdigit((unsigned char)text.ptr[0]) &&
               (text.ptr[text.len - 1] == '.' || text.ptr[text.len - 1] == ')')) {
        str_append(&item, text);
    } else {
        if (sv_starts_with(text, SV_LIT("* "))) text = sv_tail(text, 2);
        str_append_cstr(&item, "- ");
        inline_text(&item, text, false, false);
    }
    emit(out, str_view(&item));
    str_free(&label);
    str_free(&item);
}

Str perl_pod_markdown(StrView pod) {
    Str out = STR_INIT, pending = STR_INIT;
    size_t depth = 0;
    bool skipping = false;
    Paragraphs list = paragraphs(pod);
    for (size_t i = 0; i < list.len; ++i) {
        const Paragraph *p = &list.items[i];
        if (p->kind != VERBATIM) flush_verbatim(&out, &pending, depth);
        if (p->kind == COMMAND) {
            const StrView command = p->command;
            if (sv_eq_cstr(command, "begin")) {
                skipping = !(sv_starts_with(p->content, SV_LIT("text")) ||
                             sv_starts_with(p->content, SV_LIT("markdown")));
            } else if (sv_eq_cstr(command, "end")) {
                skipping = false;
            } else if (!skipping) {
                if (command.len == 5 && sv_starts_with(command, SV_LIT("head"))) {
                    int level = command.ptr[4] - '0' + 1;
                    if (level < 1) level = 1;
                    if (level > 6) level = 6;
                    Str heading = STR_INIT, content = collapse(p->content);
                    repeat(&heading, '#', (size_t)level);
                    str_push(&heading, ' ');
                    inline_text(&heading, str_view(&content), true, false);
                    emit(&out, str_view(&heading));
                    str_free(&content);
                    str_free(&heading);
                } else if (sv_eq_cstr(command, "over")) ++depth;
                else if (sv_eq_cstr(command, "back") && depth) --depth;
                else if (sv_eq_cstr(command, "item")) emit_item(&out, p->content, depth);
            }
            continue;
        }
        if (skipping) continue;
        if (p->kind == VERBATIM) {
            if (pending.len) str_append_cstr(&pending, "\n\n");
            str_append(&pending, p->content);
            continue;
        }
        Str content = collapse(p->content);
        if (depth && out.len && out.ptr[out.len - 1] == '-' &&
            (out.len == 1 || out.ptr[out.len - 2] == ' ' || out.ptr[out.len - 2] == '\n')) {
            str_push(&out, ' ');
            inline_text(&out, str_view(&content), false, false);
        } else {
            Str block = STR_INIT;
            repeat(&block, ' ', depth * 2);
            inline_text(&block, str_view(&content), false, false);
            emit(&out, str_view(&block));
            str_free(&block);
        }
        str_free(&content);
    }
    flush_verbatim(&out, &pending, depth);
    str_free(&pending);
    paragraphs_free(&list);
    return out;
}

Str perl_pod_summary(StrView pod) {
    Paragraphs list = paragraphs(pod);
    Str summary = STR_INIT;
    for (size_t i = 0; i < list.len; ++i) {
        if (list.items[i].kind != ORDINARY) continue;
        Str text = collapse(list.items[i].content);
        inline_text(&summary, str_view(&text), true, false);
        str_free(&text);
        const size_t stop = sv_find(str_view(&summary), SV_LIT(". "), 0);
        if (stop != SV_NPOS) str_truncate(&summary, stop + 1);
        else if (summary.len > 200) {
            str_truncate(&summary, 197);
            str_append_cstr(&summary, "...");
        }
        break;
    }
    paragraphs_free(&list);
    return summary;
}

Str perl_pod_heading_name(StrView title) {
    Str rendered = perl_pod_inline(title, true);
    StrView text = sv_trim(str_view(&rendered));
    size_t arrow = 0;
    for (size_t i = 0; i + 1 < text.len; ++i) {
        if (text.ptr[i] == '-' && text.ptr[i + 1] == '>') arrow = i + 2;
    }
    text = sv_tail(text, arrow);
    size_t start = 0;
    while (start < text.len && (text.ptr[start] == '$' || text.ptr[start] == '&' || text.ptr[start] == ' ')) ++start;
    size_t end = start;
    while (end < text.len && (ident_char((unsigned char)text.ptr[end]) || text.ptr[end] == ':')) ++end;
    for (size_t i = end; i > start + 1; --i) {
        if (text.ptr[i - 2] == ':' && text.ptr[i - 1] == ':') {
            start = i;
            break;
        }
    }
    Str name = str_from(sv_sub(text, start, end - start));
    str_free(&rendered);
    return name;
}

static bool package_name(StrView text) {
    if (!text.len || !(isalpha((unsigned char)text.ptr[0]) || text.ptr[0] == '_' ||
                       (unsigned char)text.ptr[0] >= 0x80)) return false;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == ':') {
            if (i + 2 >= text.len || text.ptr[i + 1] != ':') return false;
            ++i;
        } else if (!ident_char((unsigned char)text.ptr[i])) {
            return false;
        }
    }
    return true;
}

Str perl_pod_returns_package(StrView pod) {
    static const char *const articles[] = {"a ", "an ", "the ", "new ", "a new "};
    const StrView marker = SV_LIT("Returns ");
    size_t from = 0;
    for (;;) {
        const size_t hit = sv_find(pod, marker, from);
        if (hit == SV_NPOS) break;
        from = hit + marker.len;
        if (hit && ident_char((unsigned char)pod.ptr[hit - 1])) continue;
        StrView tail = sv_tail(pod, from);
        for (size_t i = 0; i < sizeof(articles) / sizeof(articles[0]); ++i) {
            const StrView article = sv_from_cstr(articles[i]);
            if (sv_starts_with(tail, article)) tail = sv_tail(tail, article.len);
        }
        if (tail.len > 1 && pod_code(tail.ptr[0]) && tail.ptr[1] == '<') tail = sv_tail(tail, 2);
        size_t len = 0;
        while (len < tail.len && (ident_char((unsigned char)tail.ptr[len]) || tail.ptr[len] == ':')) ++len;
        while (len && tail.ptr[len - 1] == ':') --len;
        const StrView name = sv_sub(tail, 0, len);
        if (name.len && isupper((unsigned char)name.ptr[0]) && package_name(name)) return str_from(name);
    }
    return (Str)STR_INIT;
}

static int bracket_delta(char c) {
    if (c == '(' || c == '[' || c == '{') return 1;
    if (c == ')' || c == ']' || c == '}') return -1;
    return 0;
}

static bool usage_line(StrView line, StrView call, StrList *params) {
    size_t at = 0;
    while ((at = sv_find(line, call, at)) != SV_NPOS) {
        if (at && ident_char((unsigned char)line.ptr[at - 1])) {
            ++at;
            continue;
        }
        const size_t open = at + call.len - 1;
        size_t close = open;
        int depth = 0;
        for (; close < line.len; ++close) {
            depth += bracket_delta(line.ptr[close]);
            if (!depth) break;
        }
        if (close == line.len) break;
        size_t begin = open + 1;
        for (size_t i = begin; i <= close; ++i) {
            if (i < close) {
                depth += bracket_delta(line.ptr[i]);
                if (line.ptr[i] != ',' || depth) continue;
            }
            const StrView param = sv_trim(sv_sub(line, begin, i - begin));
            if (param.len) strlist_push(params, param);
            begin = i + 1;
        }
        return true;
    }
    return false;
}

StrList perl_pod_usage_params(StrView pod, StrView name, bool *found) {
    StrList params = {0};
    Paragraphs list = paragraphs(pod);
    Str call = str_from(name);
    str_push(&call, '(');
    *found = false;
    for (size_t i = 0; i < list.len && !*found; ++i) {
        if (list.items[i].kind != VERBATIM) continue;
        StrView rest = list.items[i].content, line;
        while (sv_split_next(&rest, '\n', &line)) {
            if (usage_line(line, str_view(&call), &params)) {
                *found = true;
                break;
            }
        }
    }
    str_free(&call);
    paragraphs_free(&list);
    return params;
}
