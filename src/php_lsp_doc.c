#include "php_lsp_doc.h"

#include <ctype.h>

static StrView without_line_prefix(StrView line) {
    if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
    size_t start = 0;
    while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) ++start;
    if (start < line.len && line.ptr[start] == '*') {
        ++start;
        if (start < line.len && line.ptr[start] == ' ') ++start;
    }
    while (line.len > start && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\t')) --line.len;
    return sv_tail(line, start);
}

static Str take_type(StrView *rest) {
    size_t end = 0;
    int depth = 0;
    while (end < rest->len) {
        const char c = rest->ptr[end];
        if (c == '<' || c == '(' || c == '{' || c == '[') ++depth;
        else if (c == '>' || c == ')' || c == '}' || c == ']') --depth;
        else if ((c == ' ' || c == '\t') && depth <= 0) break;
        ++end;
    }
    Str type = str_from(sv_sub(*rest, 0, end));
    *rest = sv_trim(sv_tail(*rest, end));
    return type;
}

static bool tagged(StrView name, const char *type) {
    return sv_eq_ignore_ascii_case(name, sv_from_cstr(type));
}

static bool named_tag(StrView tag) {
    return tagged(tag, "param") || tagged(tag, "var") || tagged(tag, "property") || tagged(tag, "property-read") ||
           tagged(tag, "phpstan-param") || tagged(tag, "psalm-param");
}

static PhpDocTag parse_tag(StrView line) {
    const size_t space = sv_find_any(line, " \t", 0);
    const StrView name = sv_sub(line, 1, space == SV_NPOS ? SV_NPOS : space - 1);
    StrView rest = space == SV_NPOS ? SV_LIT("") : sv_trim(sv_tail(line, space));
    PhpDocTag tag = {.tag = str_from(name)};
    if (named_tag(name)) {
        if (rest.len && rest.ptr[0] != '$') tag.type = take_type(&rest);
        if (sv_starts_with(rest, SV_LIT("$")) || sv_starts_with(rest, SV_LIT("...$")) ||
            sv_starts_with(rest, SV_LIT("&$"))) {
            const size_t end = sv_find_any(rest, " \t", 0);
            const StrView spelling = sv_sub(rest, 0, end);
            tag.name = str_from(sv_tail(spelling, sv_find_char(spelling, '$', 0)));
            rest = end == SV_NPOS ? SV_LIT("") : sv_trim(sv_tail(rest, end));
        }
    } else if (tagged(name, "return") || tagged(name, "throws") || tagged(name, "phpstan-return") ||
               tagged(name, "psalm-return")) {
        tag.type = take_type(&rest);
    }
    tag.text = str_from(rest);
    return tag;
}

PhpParsedDoc php_doc_parse(StrView source) {
    PhpParsedDoc out = {0};
    if (sv_starts_with(source, SV_LIT("/**"))) source = sv_tail(source, 3);
    if (sv_ends_with(source, SV_LIT("*/"))) source.len -= 2;
    bool in_fence = false;
    bool started = false;
    StrView line;
    while (sv_split_next(&source, '\n', &line)) {
        line = without_line_prefix(line);
        if (!started && !line.len) continue;
        started = true;
        const StrView trimmed = sv_trim(line);
        if (sv_starts_with(trimmed, SV_LIT("```"))) in_fence = !in_fence;
        if (!in_fence && trimmed.len > 1 && trimmed.ptr[0] == '@' && isalpha((unsigned char)trimmed.ptr[1])) {
            array_push(&out.tags, parse_tag(trimmed));
        } else if (out.tags.len) {
            if (trimmed.len) {
                Str *text = &array_last(&out.tags).text;
                if (text->len) str_push(text, ' ');
                str_append(text, trimmed);
            }
        } else {
            str_append(&out.description, line);
            str_push(&out.description, '\n');
        }
    }
    while (out.description.len) {
        const char last = out.description.ptr[out.description.len - 1];
        if (last != '\n' && last != ' ') break;
        str_truncate(&out.description, out.description.len - 1);
    }
    return out;
}

void php_doc_free(PhpParsedDoc *doc) {
    for (size_t i = 0; i < doc->tags.len; ++i) {
        PhpDocTag *tag = &doc->tags.items[i];
        str_free(&tag->tag);
        str_free(&tag->type);
        str_free(&tag->name);
        str_free(&tag->text);
    }
    array_free(&doc->tags);
    str_free(&doc->description);
}

Str php_doc_summary(StrView source) {
    PhpParsedDoc doc = php_doc_parse(source);
    Str sentence = STR_INIT;
    for (size_t i = 0; i < doc.description.len; ++i) {
        const char c = doc.description.ptr[i];
        if (c == '\n' && sentence.len && sentence.ptr[sentence.len - 1] == ' ') break;
        str_push(&sentence, c == '\n' ? ' ' : c);
    }
    const StrView summary = sv_trim(str_view(&sentence));
    const size_t match = sv_find(summary, SV_LIT(". "), 0);
    Str out = str_from(sv_sub(summary, 0, match != SV_NPOS ? match + 1 : summary.len > 200 ? 197 : summary.len));
    if (match == SV_NPOS && summary.len > 200) str_append_cstr(&out, "...");
    str_free(&sentence);
    php_doc_free(&doc);
    return out;
}

static void backticks(Str *out, StrView text) {
    str_push(out, '`');
    str_append(out, text);
    str_push(out, '`');
}

static void explanation(Str *out, StrView text) {
    if (!text.len) return;
    str_append_cstr(out, " -- ");
    str_append(out, text);
}

static void add_section(Str *out, const char *heading, Str *section) {
    if (section->len) {
        str_append_cstr(out, heading);
        str_append(out, str_view(section));
    }
    str_free(section);
}

Str php_doc_markdown(StrView source) {
    PhpParsedDoc doc = php_doc_parse(source);
    Str params = STR_INIT, returns = STR_INIT, throws = STR_INIT, see = STR_INIT, other = STR_INIT;
    for (size_t i = 0; i < doc.tags.len; ++i) {
        const PhpDocTag *item = &doc.tags.items[i];
        const StrView tag = str_view(&item->tag), type = str_view(&item->type), name = str_view(&item->name);
        const StrView text = str_view(&item->text);
        if (tagged(tag, "param")) {
            str_append_cstr(&params, "\n- ");
            backticks(&params, name.len ? name : SV_LIT("?"));
            if (type.len) {
                str_push(&params, ' ');
                backticks(&params, type);
            }
            explanation(&params, text);
        } else if (tagged(tag, "return") || tagged(tag, "var")) {
            const bool is_return = tagged(tag, "return");
            Str *section = is_return ? &returns : &other;
            str_append_cstr(section, is_return ? "\n**Returns** " : "\n**Type** ");
            backticks(section, type);
            explanation(section, text);
            str_push(section, '\n');
        } else if (tagged(tag, "throws")) {
            str_append_cstr(&throws, "\n- ");
            backticks(&throws, type);
            explanation(&throws, text);
        } else if (tagged(tag, "see")) {
            if (see.len) str_append_cstr(&see, ", ");
            backticks(&see, text);
        } else if (tagged(tag, "deprecated")) {
            str_append_cstr(&other, "\n**Deprecated**");
            if (text.len) {
                str_append_cstr(&other, ": ");
                str_append(&other, text);
            }
            str_push(&other, '\n');
        } else if (tagged(tag, "internal")) {
            str_append_cstr(&other, "\n*Internal.*\n");
        } else if (tagged(tag, "template") || tagged(tag, "since") || tagged(tag, "example") ||
                   tagged(tag, "link") || tagged(tag, "author")) {
            str_append_cstr(&other, "\n*@");
            str_append(&other, tag);
            str_append_cstr(&other, "* ");
            str_append(&other, text);
            str_push(&other, '\n');
        }
    }
    add_section(&doc.description, "\n\n**Parameters**\n", &params);
    add_section(&doc.description, "\n", &returns);
    add_section(&doc.description, "\n**Throws**\n", &throws);
    add_section(&doc.description, "\n", &other);
    add_section(&doc.description, "\n\n**See** ", &see);
    Str tidy = STR_INIT;
    int newlines = 0;
    for (size_t i = 0; i < doc.description.len; ++i) {
        const char c = doc.description.ptr[i];
        if (c == '\n') {
            if (++newlines > 2) continue;
        } else {
            newlines = 0;
        }
        str_push(&tidy, c);
    }
    Str out = str_from(sv_trim(str_view(&tidy)));
    str_free(&tidy);
    php_doc_free(&doc);
    return out;
}
