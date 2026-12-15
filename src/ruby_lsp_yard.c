// Parses Ruby YARD comments, preserving Markdown and indented tag bodies.
#include "ruby_lsp_yard.h"

#include "base/mem.h"

#include <ctype.h>
#include <stdlib.h>

typedef struct {
    const StrView *items;
    size_t len;
} Lines;

typedef ARRAY(StrView) LineArray;

static size_t indent(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i;
}

static LineArray dedent(Lines lines) {
    size_t first = 0, last = lines.len;
    while (first < last && !sv_trim(lines.items[first]).len) ++first;
    while (last > first && !sv_trim(lines.items[last - 1]).len) --last;
    size_t common = SIZE_MAX;
    for (size_t i = first; i < last; ++i) {
        StrView line = lines.items[i];
        if (!sv_trim(line).len) continue;
        size_t n = indent(line);
        if (n < common) common = n;
    }
    LineArray result = {0};
    for (size_t i = first; i < last; ++i) {
        StrView line = lines.items[i];
        StrView text = sv_trim(line).len ? sv_sub(line, common, line.len - common) : (StrView){0};
        array_push(&result, text);
    }
    return result;
}

static Str join_dedented(Lines input) {
    LineArray lines = dedent(input);
    Str text = {0};
    for (size_t i = 0; i < lines.len; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines.items[i]);
    }
    array_free(&lines);
    return text;
}

static void flow_line(Str *text, StrView line) {
    line = sv_trim(line);
    bool mid_paragraph = text->len && text->ptr[text->len - 1] != '\n';
    if (line.len) {
        if (mid_paragraph) str_push(text, ' ');
        str_append(text, line);
    } else if (mid_paragraph) {
        str_append_cstr(text, "\n\n");
    }
}

static Str flow(StrView first, Lines body) {
    Str text = {0};
    flow_line(&text, first);
    for (size_t i = 0; i < body.len; ++i) flow_line(&text, body.items[i]);
    str_truncate(&text, sv_trim_right(str_view(&text)).len);
    return text;
}

static bool take_types(StrView *rest, Str *types) {
    StrView text = sv_trim(*rest);
    if (!text.len || text.ptr[0] != '[') return false;
    size_t depth = 1;
    for (size_t i = 1; i < text.len; ++i) {
        if (text.ptr[i] == '[') ++depth;
        else if (text.ptr[i] == ']' && --depth == 0) {
            *types = str_from(sv_trim(sv_sub(text, 1, i - 1)));
            *rest = sv_trim(sv_sub(text, i + 1, text.len - i - 1));
            return true;
        }
    }
    return false;
}

static StrView take_word(StrView *rest) {
    StrView text = sv_trim(*rest);
    size_t i = 0;
    while (i < text.len && !isspace((unsigned char)text.ptr[i])) ++i;
    *rest = sv_trim(sv_sub(text, i, text.len - i));
    return sv_sub(text, 0, i);
}

static YardParam parse_param(StrView rest, Lines body) {
    YardParam param = {0};
    bool leading_types = take_types(&rest, &param.types);
    param.name = str_from(take_word(&rest));
    if (!leading_types) take_types(&rest, &param.types);
    param.text = flow(rest, body);
    return param;
}

static YardOption parse_option(StrView rest, Lines body) {
    YardOption option = {0};
    option.hash = str_from(take_word(&rest));
    take_types(&rest, &option.types);
    option.key = str_from(take_word(&rest));
    if (rest.len && rest.ptr[0] == '(') {
        size_t close = sv_find_char(rest, ')', 1);
        if (close != SV_NPOS) {
            option.def = str_from(sv_trim(sv_sub(rest, 1, close - 1)));
            rest = sv_sub(rest, close + 1, rest.len - close - 1);
        }
    }
    option.text = flow(rest, body);
    return option;
}

static void set_flow(Str *dest, StrView rest, Lines body) {
    str_free(dest);
    *dest = flow(rest, body);
}

static void parse_tag(YardDoc *doc, StrView tag, StrView rest, Lines body) {
    if (sv_eq_cstr(tag, "param")) {
        array_push(&doc->params, parse_param(rest, body));
    } else if (sv_eq_cstr(tag, "yieldparam")) {
        array_push(&doc->yieldparams, parse_param(rest, body));
    } else if (sv_eq_cstr(tag, "option")) {
        array_push(&doc->options, parse_option(rest, body));
    } else if (sv_eq_cstr(tag, "return") || sv_eq_cstr(tag, "raise") || sv_eq_cstr(tag, "yieldreturn")) {
        YardTypes *list = sv_eq_cstr(tag, "return") ? &doc->returns :
                          sv_eq_cstr(tag, "raise") ? &doc->raises : &doc->yieldreturn;
        YardTyped typed = {0};
        take_types(&rest, &typed.types);
        typed.text = flow(rest, body);
        array_push(list, typed);
    } else if (sv_eq_cstr(tag, "yield")) {
        set_flow(&doc->yield, rest, body);
    } else if (sv_eq_cstr(tag, "example")) {
        YardExample example = {str_from(rest), join_dedented(body)};
        array_push(&doc->examples, example);
    } else if (sv_eq_cstr(tag, "overload")) {
        YardOverload overload = {str_from(rest), ruby_yard_parse(body.items, body.len)};
        array_push(&doc->overloads, overload);
    } else if (sv_eq_cstr(tag, "note")) {
        array_push(&doc->notes, flow(rest, body));
    } else if (sv_eq_cstr(tag, "see")) {
        array_push(&doc->see, flow(rest, body));
    } else if (sv_eq_cstr(tag, "todo")) {
        array_push(&doc->todo, flow(rest, body));
    } else if (sv_eq_cstr(tag, "deprecated")) {
        doc->deprecated_tag = true;
        set_flow(&doc->deprecated, rest, body);
    } else if (sv_eq_cstr(tag, "since")) {
        set_flow(&doc->since, rest, body);
    } else if (sv_eq_cstr(tag, "api")) {
        set_flow(&doc->api, rest, body);
    } else if (sv_eq_cstr(tag, "author")) {
        set_flow(&doc->author, rest, body);
    } else if (sv_eq_cstr(tag, "version")) {
        set_flow(&doc->version, rest, body);
    } else if (sv_eq_cstr(tag, "private")) {
        doc->private_tag = true;
    } else if (sv_eq_cstr(tag, "abstract")) {
        doc->abstract_tag = true;
        if (rest.len) {
            Str note = str_from(sv_from_cstr("Abstract: "));
            Str text = flow(rest, body);
            str_append(&note, str_view(&text));
            str_free(&text);
            array_push(&doc->notes, note);
        }
    }
}

static size_t tag_end(const LineArray *lines, size_t start) {
    size_t i = start;
    while (i < lines->len) {
        StrView line = lines->items[i];
        if (!sv_trim(line).len) {
            size_t next = i + 1;
            while (next < lines->len && !sv_trim(lines->items[next]).len) ++next;
            if (next == lines->len || !indent(lines->items[next])) break;
            i = next;
        } else if (indent(line)) {
            ++i;
        } else {
            break;
        }
    }
    return i;
}

YardDoc *ruby_yard_parse(const StrView *input, size_t count) {
    YardDoc *doc = xcalloc(1, sizeof(*doc));
    LineArray lines = dedent((Lines){input, count});
    LineArray description = {0};
    bool in_fence = false;
    size_t i = 0;
    while (i < lines.len) {
        StrView line = lines.items[i++];
        StrView text = sv_trim(line);
        if (sv_starts_with(text, sv_from_cstr("```"))) in_fence = !in_fence;
        if (in_fence || indent(line) || text.len < 2 || text.ptr[0] != '@' ||
            !(isalpha((unsigned char)text.ptr[1]) || text.ptr[1] == '!')) {
            array_push(&description, line);
            continue;
        }
        StrView rest = sv_sub(text, 1, text.len - 1);
        StrView tag = take_word(&rest);
        size_t end = tag_end(&lines, i);
        parse_tag(doc, tag, rest, (Lines){lines.items + i, end - i});
        i = end;
    }
    doc->text = join_dedented((Lines){description.items, description.len});
    array_free(&description);
    array_free(&lines);
    return doc;
}

static void free_params(YardParams *params) {
    for (size_t i = 0; i < params->len; ++i) {
        YardParam *param = &params->items[i];
        str_free(&param->name);
        str_free(&param->types);
        str_free(&param->text);
    }
    array_free(params);
}

static void free_types(YardTypes *types) {
    for (size_t i = 0; i < types->len; ++i) {
        str_free(&types->items[i].types);
        str_free(&types->items[i].text);
    }
    array_free(types);
}

static void free_strings(YardStrings *strings) {
    for (size_t i = 0; i < strings->len; ++i) str_free(&strings->items[i]);
    array_free(strings);
}

void ruby_yard_free(YardDoc *doc) {
    if (!doc) return;
    str_free(&doc->text);
    str_free(&doc->yield);
    str_free(&doc->deprecated);
    str_free(&doc->since);
    str_free(&doc->api);
    str_free(&doc->author);
    str_free(&doc->version);
    free_params(&doc->params);
    free_params(&doc->yieldparams);
    free_types(&doc->returns);
    free_types(&doc->raises);
    free_types(&doc->yieldreturn);
    free_strings(&doc->notes);
    free_strings(&doc->see);
    free_strings(&doc->todo);
    for (size_t i = 0; i < doc->options.len; ++i) {
        YardOption *option = &doc->options.items[i];
        str_free(&option->hash);
        str_free(&option->key);
        str_free(&option->types);
        str_free(&option->def);
        str_free(&option->text);
    }
    array_free(&doc->options);
    for (size_t i = 0; i < doc->examples.len; ++i) {
        str_free(&doc->examples.items[i].title);
        str_free(&doc->examples.items[i].code);
    }
    array_free(&doc->examples);
    for (size_t i = 0; i < doc->overloads.len; ++i) {
        str_free(&doc->overloads.items[i].signature);
        ruby_yard_free(doc->overloads.items[i].doc);
    }
    array_free(&doc->overloads);
    free(doc);
}

bool ruby_yard_empty(const YardDoc *doc) {
    return !doc->text.len && !doc->params.len && !doc->options.len && !doc->returns.len && !doc->raises.len &&
           !doc->examples.len && !doc->overloads.len && !doc->yield.len && !doc->yieldparams.len &&
           !doc->yieldreturn.len && !doc->notes.len && !doc->see.len && !doc->deprecated.len && !doc->deprecated_tag;
}

Str ruby_yard_summary(const YardDoc *doc) {
    Str first = {0};
    for (size_t i = 0; i < doc->text.len; ++i) {
        char ch = doc->text.ptr[i];
        if (ch == '\n') {
            if (first.len && first.ptr[first.len - 1] == ' ') break;
            ch = ' ';
        }
        str_push(&first, ch);
    }
    StrView summary = sv_trim(str_view(&first));
    size_t end = sv_find(summary, sv_from_cstr(". "), 0);
    if (end != SV_NPOS) summary.len = end + 1;
    Str result = str_from(summary);
    str_free(&first);
    return result;
}

Str ruby_yard_first_type(StrView types) {
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i <= types.len; ++i) {
        if (i < types.len) {
            char ch = types.ptr[i];
            if (ch == '<' || ch == '{' || ch == '(' || ch == '[') ++depth;
            if (ch == '>' || ch == '}' || ch == ')' || ch == ']') --depth;
            if (ch != ',' || depth != 0) continue;
        }
        StrView type = sv_trim(sv_sub(types, start, i - start));
        start = i + 1;
        if (type.len && type.ptr[0] != '#' && !sv_eq_cstr(type, "nil") &&
            !sv_eq_cstr(type, "void") && !sv_eq_cstr(type, "NilClass")) {
            return str_from(type);
        }
    }
    return (Str){0};
}

static void paragraph(Str *out, const char *prefix) {
    if (out->len) str_append_cstr(out, "\n\n");
    str_append_cstr(out, prefix);
}

static void append_code(Str *out, const Str *value) {
    StrView text = str_view(value);
    const char *ticks = sv_find_char(text, '`', 0) == SV_NPOS ? "`" : "``";
    str_append_cstr(out, ticks);
    str_append(out, text);
    str_append_cstr(out, ticks);
}

static void append_field(Str *out, const char *prefix, const Str *value) {
    if (!value->len) return;
    str_append_cstr(out, prefix);
    str_append(out, str_view(value));
}

static void append_parameter(Str *out, const YardParam *param, StrView highlight) {
    bool selected = highlight.len && sv_eq(highlight, str_view(&param->name));
    str_append_cstr(out, "\n- ");
    if (selected) str_append_cstr(out, "**");
    append_code(out, &param->name);
    if (selected) str_append_cstr(out, "**");
    if (param->types.len) {
        str_append_cstr(out, " (");
        append_code(out, &param->types);
        str_push(out, ')');
    }
    append_field(out, " — ", &param->text);
}

static void append_option(Str *out, const YardOption *option) {
    str_append_cstr(out, "\n- ");
    append_code(out, &option->key);
    if (option->types.len || option->def.len) {
        str_append_cstr(out, " (");
        if (option->types.len) append_code(out, &option->types);
        if (option->def.len) {
            if (option->types.len) str_append_cstr(out, ", ");
            str_append_cstr(out, "default ");
            append_code(out, &option->def);
        }
        str_push(out, ')');
    }
    if (option->hash.len) {
        str_append_cstr(out, " in ");
        append_code(out, &option->hash);
    }
    append_field(out, " — ", &option->text);
}

static void append_types(Str *out, const char *heading, const YardTypes *items) {
    for (size_t i = 0; i < items->len; ++i) {
        const YardTyped *item = &items->items[i];
        paragraph(out, heading);
        if (item->types.len) {
            str_push(out, ' ');
            append_code(out, &item->types);
        }
        append_field(out, " — ", &item->text);
    }
}

Str ruby_yard_markdown(const YardDoc *doc, StrView highlight) {
    Str out = {0};
    if (doc->deprecated_tag) {
        paragraph(&out, "**Deprecated.**");
        append_field(&out, " ", &doc->deprecated);
    }
    if (doc->abstract_tag) paragraph(&out, "*Abstract.*");
    if (doc->text.len) {
        paragraph(&out, "");
        str_append(&out, str_view(&doc->text));
    }
    if (doc->params.len) {
        paragraph(&out, "**Parameters**");
        for (size_t i = 0; i < doc->params.len; ++i) append_parameter(&out, &doc->params.items[i], highlight);
    }
    if (doc->options.len) {
        paragraph(&out, "**Options**");
        for (size_t i = 0; i < doc->options.len; ++i) append_option(&out, &doc->options.items[i]);
    }
    if (doc->yield.len || doc->yieldparams.len || doc->yieldreturn.len) {
        paragraph(&out, "**Yields**");
        append_field(&out, " ", &doc->yield);
        for (size_t i = 0; i < doc->yieldparams.len; ++i) {
            append_parameter(&out, &doc->yieldparams.items[i], (StrView){0});
        }
        for (size_t i = 0; i < doc->yieldreturn.len; ++i) {
            const YardTyped *item = &doc->yieldreturn.items[i];
            str_append_cstr(&out, "\n- block returns ");
            if (item->types.len) append_code(&out, &item->types);
            append_field(&out, " — ", &item->text);
        }
    }
    append_types(&out, "**Returns**", &doc->returns);
    append_types(&out, "**Raises**", &doc->raises);
    for (size_t i = 0; i < doc->examples.len; ++i) {
        const YardExample *example = &doc->examples.items[i];
        paragraph(&out, "**Example**");
        append_field(&out, " ", &example->title);
        str_append_cstr(&out, "\n```ruby\n");
        str_append(&out, str_view(&example->code));
        str_append_cstr(&out, "\n```");
    }
    for (size_t i = 0; i < doc->notes.len; ++i) {
        paragraph(&out, "**Note:** ");
        str_append(&out, str_view(&doc->notes.items[i]));
    }
    for (size_t i = 0; i < doc->todo.len; ++i) {
        paragraph(&out, "**TODO:** ");
        str_append(&out, str_view(&doc->todo.items[i]));
    }
    if (doc->see.len) {
        paragraph(&out, "**See also:**");
        for (size_t i = 0; i < doc->see.len; ++i) {
            str_append_cstr(&out, i ? ", " : " ");
            str_append(&out, str_view(&doc->see.items[i]));
        }
    }
    if (doc->since.len) {
        paragraph(&out, "*Since ");
        str_append(&out, str_view(&doc->since));
        str_push(&out, '*');
    }
    return out;
}
