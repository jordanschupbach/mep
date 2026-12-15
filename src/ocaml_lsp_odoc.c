// Convert OCaml odoc comments to Markdown for documentation and hover.
#include "ocaml_lsp_odoc.h"

#include <ctype.h>
#include <string.h>

#include "base/array.h"
#include "ocaml_lsp_source.h"

static StrView trim(StrView text) {
    size_t start = 0;
    while (start < text.len && isspace((unsigned char)text.ptr[start])) ++start;
    while (text.len > start && isspace((unsigned char)text.ptr[text.len - 1])) --text.len;
    return sv_tail(text, start);
}

static void collapse(Str *out, StrView text) {
    bool space = false, wrote = false;
    for (size_t i = 0; i < text.len; ++i) {
        if (isspace((unsigned char)text.ptr[i])) {
            space = true;
            continue;
        }
        if (space && wrote) str_push(out, ' ');
        str_push(out, text.ptr[i]);
        space = false;
        wrote = true;
    }
}

static void dedent(Str *out, StrView rest) {
    ARRAY(StrView) lines = ARRAY_INIT;
    StrView line;
    size_t common = SIZE_MAX, last = 0;
    while (sv_split_next(&rest, '\n', &line)) {
        while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\r')) --line.len;
        if (trim(line).len) {
            size_t spaces = 0;
            while (spaces < line.len && line.ptr[spaces] == ' ') ++spaces;
            if (spaces < common) common = spaces;
            last = lines.len + 1;
        } else if (!lines.len) {
            continue;
        }
        array_push(&lines, line);
    }
    for (size_t i = 0; i < last; ++i) {
        if (i) str_push(out, '\n');
        line = lines.items[i];
        str_append(out, line.len >= common ? sv_tail(line, common) : trim(line));
    }
    array_free(&lines);
}

static void clean_reference(Str *out, StrView target) {
    StrList parts = ocaml_lsp_split_path(target);
    size_t start = out->len;
    for (size_t i = 0; i < parts.len; ++i) {
        StrView part = str_view(&parts.items[i]);
        size_t dash = sv_find_char(part, '-', 0);
        if (dash > 0 && dash < 12 && islower((unsigned char)part.ptr[0])) part = sv_tail(part, dash + 1);
        if (out->len > start) str_push(out, '.');
        str_append(out, part);
    }
    if (out->len == start) str_append(out, target);
    strlist_free(&parts);
}

typedef struct Converter {
    StrView source;
    size_t pos;
} Converter;

static void render_inline(Converter *converter, Str *out, bool in_brace);

static void inline_code(Converter *converter, Str *out) {
    StrView text = converter->source;
    size_t end = converter->pos;
    int depth = 0;
    for (; end < text.len; ++end) {
        char c = text.ptr[end];
        if (c == '\\' && end + 1 < text.len) {
            ++end;
            continue;
        }
        if (c == '[') ++depth;
        if (c == ']' && --depth == 0) break;
    }
    StrView code = sv_sub(text, converter->pos + 1, end - converter->pos - 1);
    converter->pos = end < text.len ? end + 1 : end;
    StrView fence = sv_find_char(code, '`', 0) == SV_NPOS ? SV_LIT("`") : SV_LIT("``");
    str_append(out, fence);
    collapse(out, code);
    str_append(out, fence);
}

static void code_block(Converter *converter, Str *out, StrView language, StrView close) {
    StrView rest = sv_tail(converter->source, converter->pos);
    size_t end = sv_find(rest, close, 0);
    StrView code = end == SV_NPOS ? rest : sv_sub(rest, 0, end);
    converter->pos += end == SV_NPOS ? rest.len : end + close.len;
    str_append_cstr(out, "\n\n```");
    str_append(out, language);
    str_push(out, '\n');
    dedent(out, code);
    str_append_cstr(out, "\n```\n\n");
}

static void render_list(Converter *converter, Str *out, bool ordered) {
    StrView text = converter->source;
    size_t number = 1;
    str_append_cstr(out, "\n\n");
    while (converter->pos < text.len) {
        while (converter->pos < text.len && isspace((unsigned char)text.ptr[converter->pos])) ++converter->pos;
        if (converter->pos >= text.len) break;
        StrView rest = sv_tail(text, converter->pos);
        if (rest.ptr[0] == '}') {
            ++converter->pos;
            break;
        }
        bool item = true;
        if (sv_starts_with(rest, SV_LIT("{li")) && rest.len > 3 && isspace((unsigned char)rest.ptr[3])) {
            converter->pos += 3;
        } else if (sv_starts_with(rest, SV_LIT("{-"))) {
            converter->pos += 2;
        } else {
            item = false;
        }
        Str content = STR_INIT;
        render_inline(converter, &content, true);
        if (item) {
            if (ordered) str_appendf(out, "%zu. ", number++);
            else str_append_cstr(out, "- ");
        }
        collapse(out, str_view(&content));
        str_free(&content);
        str_push(out, '\n');
        if (!item) break;
    }
    str_push(out, '\n');
}

static void render_reference(Converter *converter, Str *out, StrView rest, bool labelled, bool url) {
    size_t end = sv_find_char(rest, '}', 0);
    if (end == SV_NPOS) {
        ++converter->pos;
        str_push(out, '{');
        return;
    }
    size_t skip = labelled ? 3 : 2;
    StrView target = sv_sub(rest, skip, end - skip);
    converter->pos += end + 1;
    if (!labelled && url) {
        str_push(out, '<');
        str_append(out, target);
        str_push(out, '>');
        return;
    }
    Str body = STR_INIT;
    if (labelled) render_inline(converter, &body, true);
    StrView label = trim(str_view(&body));
    if (url) {
        str_push(out, '[');
        str_append(out, label.len ? label : target);
        str_append_cstr(out, "](");
        str_append(out, target);
        str_push(out, ')');
    } else if (label.len) {
        str_append(out, label);
    } else {
        str_push(out, '`');
        clean_reference(out, target);
        str_push(out, '`');
    }
    str_free(&body);
}

static void render_brace(Converter *converter, Str *out) {
    StrView rest = sv_tail(converter->source, converter->pos);
    if (sv_starts_with(rest, SV_LIT("{["))) {
        converter->pos += 2;
        code_block(converter, out, SV_LIT("ocaml"), SV_LIT("]}"));
        return;
    }
    if (sv_starts_with(rest, SV_LIT("{@"))) {
        size_t bracket = sv_find_char(rest, '[', 0);
        if (bracket != SV_NPOS) {
            StrView language = sv_sub(rest, 2, bracket - 2);
            size_t length = 0;
            while (length < language.len && language.ptr[length] != ' ' && language.ptr[length] != ':') ++length;
            language.len = length;
            converter->pos += bracket + 1;
            code_block(converter, out, language, SV_LIT("]}"));
            return;
        }
    }
    if (sv_starts_with(rest, SV_LIT("{v"))) {
        converter->pos += 2;
        code_block(converter, out, SV_LIT(""), SV_LIT("v}"));
        return;
    }
    if (sv_starts_with(rest, SV_LIT("{%"))) {
        size_t end = sv_find(rest, SV_LIT("%}"), 0);
        converter->pos += end == SV_NPOS ? rest.len : end + 2;
        return;
    }
    if (sv_starts_with(rest, SV_LIT("{{!")) || sv_starts_with(rest, SV_LIT("{{:"))) {
        render_reference(converter, out, rest, true, rest.ptr[2] == ':');
        return;
    }
    if (sv_starts_with(rest, SV_LIT("{!")) || sv_starts_with(rest, SV_LIT("{:"))) {
        render_reference(converter, out, rest, false, rest.ptr[1] == ':');
        return;
    }

    size_t end = 1;
    while (end < rest.len && !isspace((unsigned char)rest.ptr[end]) && rest.ptr[end] != '}' && rest.ptr[end] != '{') ++end;
    StrView tag = sv_sub(rest, 1, end - 1);
    converter->pos += end;
    if (sv_eq_cstr(tag, "ul") || sv_eq_cstr(tag, "ol")) {
        render_list(converter, out, sv_eq_cstr(tag, "ol"));
        return;
    }

    Str body = STR_INIT;
    render_inline(converter, &body, true);
    StrView inner = trim(str_view(&body));
    if (sv_eq_cstr(tag, "-") || sv_eq_cstr(tag, "li")) {
        str_append_cstr(out, "\n- ");
        collapse(out, inner);
        str_push(out, '\n');
    } else if (sv_eq_cstr(tag, "b")) {
        str_append_cstr(out, "**");
        str_append(out, inner);
        str_append_cstr(out, "**");
    } else if (sv_eq_cstr(tag, "i") || sv_eq_cstr(tag, "e")) {
        str_push(out, '*');
        str_append(out, inner);
        str_push(out, '*');
    } else if (tag.len && isdigit((unsigned char)tag.ptr[0])) {
        int level = tag.ptr[0] - '0' + 1;
        if (level > 6) level = 6;
        str_append_cstr(out, "\n\n");
        for (int i = 0; i < level; ++i) str_push(out, '#');
        str_push(out, ' ');
        collapse(out, inner);
        str_append_cstr(out, "\n\n");
    } else {
        if (sv_eq_cstr(tag, "^") || sv_eq_cstr(tag, "_")) str_push(out, tag.ptr[0]);
        str_append(out, inner);
    }
    str_free(&body);
}

static void render_inline(Converter *converter, Str *out, bool in_brace) {
    // The previous renderer used a separate buffer for each inline span.
    size_t span_start = out->len;
    StrView text = converter->source;
    while (converter->pos < text.len) {
        size_t pos = converter->pos;
        char byte = text.ptr[pos];
        if (byte == '\\' && pos + 1 < text.len && strchr("{}[]@", text.ptr[pos + 1])) {
            str_push(out, text.ptr[pos + 1]);
            converter->pos += 2;
        } else if (byte == '}' && in_brace) {
            ++converter->pos;
            return;
        } else if (byte == '[') {
            if (out->len > span_start && out->ptr[out->len - 1] == '`') str_push(out, ' ');
            inline_code(converter, out);
        } else if (byte == '{') {
            render_brace(converter, out);
        } else {
            str_push(out, byte);
            ++converter->pos;
        }
    }
}

static Str convert(StrView text) {
    Converter converter = {.source = text};
    Str markdown = STR_INIT, result = STR_INIT;
    render_inline(&converter, &markdown, false);
    size_t newlines = 0;
    StrView body = trim(str_view(&markdown));
    for (size_t i = 0; i < body.len; ++i) {
        if (body.ptr[i] == '\n') {
            if (++newlines <= 2) str_push(&result, '\n');
        } else {
            newlines = 0;
            str_push(&result, body.ptr[i]);
        }
    }
    str_free(&markdown);
    return result;
}

typedef struct Tag {
    StrView name, argument;
    Str text;
} Tag;
typedef ARRAY(Tag) Tags;

static Tag parse_tag(StrView line) {
    size_t end = 1;
    while (end < line.len && isalpha((unsigned char)line.ptr[end])) ++end;
    Tag tag = {.name = sv_sub(line, 1, end - 1)};
    StrView text = trim(sv_tail(line, end));
    if (sv_eq_cstr(tag.name, "param") || sv_eq_cstr(tag.name, "raise") ||
        sv_eq_cstr(tag.name, "raises") || sv_eq_cstr(tag.name, "before")) {
        size_t space = 0;
        while (space < text.len && text.ptr[space] != ' ' && text.ptr[space] != '\t') ++space;
        tag.argument = sv_sub(text, 0, space);
        text = trim(sv_tail(text, space));
    } else if (sv_eq_cstr(tag.name, "see") && text.len &&
               (text.ptr[0] == '<' || text.ptr[0] == '\'' || text.ptr[0] == '"')) {
        char close = text.ptr[0] == '<' ? '>' : text.ptr[0];
        size_t delimiter = sv_find_char(text, close, 1);
        if (delimiter != SV_NPOS) {
            tag.argument = sv_sub(text, 0, delimiter + 1);
            text = trim(sv_tail(text, delimiter + 1));
        }
    }
    tag.text = str_from(text);
    str_push(&tag.text, '\n');
    return tag;
}

static void split_tags(StrView raw, Str *body, Tags *tags) {
    bool in_code = false;
    StrView line;
    while (sv_split_next(&raw, '\n', &line)) {
        // Match getline's treatment of the empty line after the final newline.
        if (!raw.ptr && !line.len) break;
        StrView text = trim(line);
        if (sv_find(text, SV_LIT("{["), 0) != SV_NPOS || sv_find(text, SV_LIT("{v"), 0) != SV_NPOS) in_code = true;
        bool closes = in_code && (sv_find(text, SV_LIT("]}"), 0) != SV_NPOS || sv_find(text, SV_LIT("v}"), 0) != SV_NPOS);
        if (closes) in_code = false;
        if (!closes && !in_code && text.len > 1 && text.ptr[0] == '@' && isalpha((unsigned char)text.ptr[1])) {
            Tag tag = parse_tag(text);
            array_push(tags, tag);
        } else {
            Str *destination = tags->len ? &array_last(tags).text : body;
            str_append(destination, line);
            str_push(destination, '\n');
        }
    }
}

static void argument_item(Str *items, StrView argument, StrView text) {
    str_append_cstr(items, "- `");
    str_append(items, argument);
    str_push(items, '`');
    if (text.len) {
        str_append_cstr(items, ": ");
        str_append(items, text);
    }
    str_push(items, '\n');
}

static void see_item(Str *items, StrView target, StrView text) {
    str_append_cstr(items, "- ");
    if (target.len > 2 && target.ptr[0] == '<') {
        str_append(items, target);
    } else if (target.len) {
        str_push(items, '`');
        str_append(items, sv_sub(target, 1, target.len - 2));
        str_push(items, '`');
    }
    if (text.len) {
        if (target.len) str_push(items, ' ');
        str_append(items, text);
    }
    str_push(items, '\n');
}

static bool is_directive(StrView name) {
    return sv_eq_cstr(name, "canonical") || sv_eq_cstr(name, "inline") || sv_eq_cstr(name, "open") ||
           sv_eq_cstr(name, "closed") || sv_eq_cstr(name, "hidden");
}

static void other_item(Str *items, const Tag *tag, StrView text) {
    if (is_directive(tag->name)) return;
    if (sv_eq_cstr(tag->name, "before")) {
        str_append_cstr(items, "**Before ");
        str_append(items, tag->argument);
        str_append_cstr(items, ":** ");
    } else if (sv_eq_cstr(tag->name, "author")) {
        str_append_cstr(items, "**Author:** ");
    } else if (sv_eq_cstr(tag->name, "version")) {
        str_append_cstr(items, "**Version:** ");
    } else {
        str_append_cstr(items, "**@");
        str_append(items, tag->name);
        str_append_cstr(items, "** ");
    }
    str_append(items, text);
    str_append_cstr(items, "\n\n");
}

static void section(Str *out, StrView heading, StrView text) {
    if (out->len) str_append_cstr(out, "\n\n");
    str_append(out, heading);
    str_append(out, text);
}

static StrView list_body(const Str *value) {
    return sv_sub(str_view(value), 0, value->len - 1);
}

Str ocaml_odoc_markdown(StrView raw) {
    Str body = STR_INIT;
    Tags tags = ARRAY_INIT;
    split_tags(raw, &body, &tags);
    Str out = convert(str_view(&body));
    str_free(&body);

    Str parameters = STR_INIT, returns = STR_INIT, raises = STR_INIT, sees = STR_INIT;
    Str since = STR_INIT, deprecated = STR_INIT, other = STR_INIT;
    bool has_deprecated = false;
    for (size_t i = 0; i < tags.len; ++i) {
        Tag *tag = &tags.items[i];
        Str converted = convert(str_view(&tag->text));
        StrView text = str_view(&converted);
        if (sv_eq_cstr(tag->name, "param")) {
            argument_item(&parameters, tag->argument, text);
        } else if (sv_eq_cstr(tag->name, "return") || sv_eq_cstr(tag->name, "returns")) {
            if (returns.len) str_push(&returns, ' ');
            str_append(&returns, text);
        } else if (sv_eq_cstr(tag->name, "raise") || sv_eq_cstr(tag->name, "raises")) {
            argument_item(&raises, tag->argument, text);
        } else if (sv_eq_cstr(tag->name, "see")) {
            see_item(&sees, tag->argument, text);
        } else if (sv_eq_cstr(tag->name, "since")) {
            str_set(&since, text);
        } else if (sv_eq_cstr(tag->name, "deprecated")) {
            has_deprecated = true;
            str_set(&deprecated, text);
        } else {
            other_item(&other, tag, text);
        }
        str_free(&converted);
        str_free(&tag->text);
    }
    array_free(&tags);

    if (has_deprecated) {
        section(&out, deprecated.len ? SV_LIT("**Deprecated.** ") : SV_LIT("**Deprecated.**"), str_view(&deprecated));
    }
    if (parameters.len) section(&out, SV_LIT("**Parameters**\n"), list_body(&parameters));
    if (returns.len) section(&out, SV_LIT("**Returns:** "), str_view(&returns));
    if (raises.len) section(&out, SV_LIT("**Raises**\n"), list_body(&raises));
    if (sees.len) section(&out, SV_LIT("**See also:**\n"), list_body(&sees));
    if (since.len) section(&out, SV_LIT("**Since:** "), str_view(&since));
    if (other.len) section(&out, SV_LIT(""), trim(str_view(&other)));
    str_free(&parameters);
    str_free(&returns);
    str_free(&raises);
    str_free(&sees);
    str_free(&since);
    str_free(&deprecated);
    str_free(&other);
    return out;
}

Str ocaml_odoc_summary(StrView raw) {
    Str markdown = ocaml_odoc_markdown(raw);
    StrView paragraph = str_view(&markdown);
    size_t end = sv_find(paragraph, SV_LIT("\n\n"), 0);
    if (end != SV_NPOS) paragraph.len = end;
    Str result = STR_INIT;
    collapse(&result, paragraph);
    if (result.len > 160) {
        str_truncate(&result, 157);
        str_append_cstr(&result, "...");
    }
    str_free(&markdown);
    return result;
}

typedef struct ParameterDoc {
    StrView name;
    Str body;
    bool matched;
} ParameterDoc;

static void format_parameter_doc(Str *out, const ParameterDoc *doc) {
    str_set(out, SV_LIT("`"));
    str_append(out, doc->name);
    str_append_cstr(out, "`: ");
    Str summary = ocaml_odoc_summary(str_view(&doc->body));
    str_append(out, str_view(&summary));
    str_free(&summary);
}

StrList ocaml_odoc_parameter_docs(StrView raw, const StrView *labels, size_t count) {
    ARRAY(ParameterDoc) docs = {0};
    StrView line;
    bool continuing = false;
    while (sv_split_next(&raw, '\n', &line)) {
        size_t start = 0;
        while (start < line.len && isspace((unsigned char)line.ptr[start])) ++start;
        line = sv_tail(line, start);
        if (sv_starts_with(line, SV_LIT("@param "))) {
            // A tag needs the literal space. The following name is a whitespace-delimited word.
            size_t name_start = 7;
            while (name_start < line.len && isspace((unsigned char)line.ptr[name_start])) ++name_start;
            size_t end = name_start;
            while (end < line.len && !isspace((unsigned char)line.ptr[end])) ++end;
            ParameterDoc doc = {sv_sub(line, name_start, end - name_start), str_from(sv_tail(line, end)), false};
            array_push(&docs, doc);
            continuing = true;
        } else if (sv_starts_with(line, SV_LIT("@"))) {
            continuing = false;
        } else if (continuing && line.len) {
            Str *body = &array_last(&docs).body;
            str_push(body, ' ');
            str_append(body, line);
        }
    }

    StrList out = STRLIST_INIT;
    for (size_t i = 0; i < count; ++i) {
        strlist_push(&out, SV_LIT(""));
        if (!labels[i].len) continue;
        const ParameterDoc *last = NULL;
        for (size_t j = 0; j < docs.len; ++j) {
            ParameterDoc *doc = &docs.items[j];
            if (!sv_eq(labels[i], doc->name)) continue;
            doc->matched = true;
            last = doc;
        }
        if (last) format_parameter_doc(&out.items[i], last);
    }
    size_t next = 0;
    for (size_t i = 0; i < count; ++i) {
        if (labels[i].len) continue;
        while (next < docs.len && docs.items[next].matched) ++next;
        if (next == docs.len) break;
        format_parameter_doc(&out.items[i], &docs.items[next++]);
    }
    for (size_t i = 0; i < docs.len; ++i) str_free(&docs.items[i].body);
    array_free(&docs);
    return out;
}

Str ocaml_odoc_item(StrView signature, StrView qualifier, StrView kind, StrView owner,
                    StrView raw, bool deprecated, StrView deprecation) {
    size_t lines = 0, end = signature.len;
    for (size_t i = 0; i < signature.len; ++i) {
        if (signature.ptr[i] == '\n' && ++lines == 30) {
            end = i;
            break;
        }
    }
    Str out = str_from_cstr("```ocaml\n");
    str_append(&out, sv_sub(signature, 0, end));
    if (end < signature.len) str_append_cstr(&out, "\n...");
    str_append_cstr(&out, "\n```");
    if (kind.len) {
        str_append_cstr(&out, "\n\n");
        str_append(&out, kind);
        str_append_cstr(&out, " of type `");
        if (qualifier.len) {
            str_append(&out, qualifier);
            str_push(&out, '.');
        }
        str_append(&out, owner);
        str_push(&out, '`');
    } else if (qualifier.len) {
        str_append_cstr(&out, "\n\n`");
        str_append(&out, qualifier);
        str_push(&out, '`');
    }
    Str doc = ocaml_odoc_markdown(raw);
    if (deprecated && sv_find(str_view(&doc), SV_LIT("**Deprecated.**"), 0) == SV_NPOS) {
        str_append_cstr(&out, "\n\n**Deprecated.**");
        if (deprecation.len) {
            str_push(&out, ' ');
            str_append(&out, deprecation);
        }
    }
    if (doc.len) {
        str_append_cstr(&out, "\n\n---\n\n");
        str_append(&out, str_view(&doc));
    }
    str_free(&doc);
    return out;
}
