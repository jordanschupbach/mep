#include "prolog_lsp_text.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

Str prolog_lsp_unquote_atom(StrView name) {
    if (name.len < 2 || name.ptr[0] != '\'' || name.ptr[name.len - 1] != '\'') return str_from(name);
    Str out = {0};
    for (size_t i = 1; i + 1 < name.len; ++i) {
        char c = name.ptr[i];
        if (c == '\'' && i + 2 < name.len && name.ptr[i + 1] == '\'') {
            ++i;
        } else if (c == '\\' && i + 2 < name.len) {
            c = name.ptr[++i];
            if (c == '\n') continue;
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
        }
        str_push(&out, c);
    }
    return out;
}

static bool identifier_char(unsigned char c) {
    return isalnum(c) || c == '_';
}

static bool plain_atom(StrView name) {
    if (!name.len) return false;
    if (sv_eq_cstr(name, "!") || sv_eq_cstr(name, ";") || sv_eq_cstr(name, "[]") ||
        sv_eq_cstr(name, "{}") || sv_eq_cstr(name, ",")) return true;
    const bool identifier = islower((unsigned char)name.ptr[0]) != 0;
    for (size_t i = 0; i < name.len; ++i) {
        const unsigned char c = (unsigned char)name.ptr[i];
        if (identifier ? !identifier_char(c) : !c || !strchr("#$&*+-./:<=>?@^~\\", c)) return false;
    }
    return true;
}

Str prolog_lsp_quote_atom(StrView name) {
    if (plain_atom(name)) return str_from(name);
    Str out = str_from_cstr("'");
    for (size_t i = 0; i < name.len; ++i) {
        const char c = name.ptr[i];
        if (c == '\'') str_append_cstr(&out, "''");
        else if (c == '\\') str_append_cstr(&out, "\\\\");
        else if (c == '\n') str_append_cstr(&out, "\\n");
        else str_push(&out, c);
    }
    str_push(&out, '\'');
    return out;
}

Str prolog_lsp_indicator(StrView name, int arity, bool dcg) {
    Str out = prolog_lsp_quote_atom(name);
    str_appendf(&out, dcg ? "//%lld" : "/%lld", (long long)arity - (dcg ? 2 : 0));
    return out;
}

static Str mode_name(StrView mode, size_t start, size_t *end) {
    if (start >= mode.len) return (Str){0};
    size_t i = start;
    if (mode.ptr[i] == '\'') {
        for (++i; i < mode.len; ++i) {
            if (mode.ptr[i] != '\'') continue;
            if (i + 1 < mode.len && mode.ptr[i + 1] == '\'') {
                ++i;
                continue;
            }
            *end = i + 1;
            return prolog_lsp_unquote_atom(sv_sub(mode, start, *end - start));
        }
    } else if (islower((unsigned char)mode.ptr[i])) {
        while (i < mode.len && identifier_char((unsigned char)mode.ptr[i])) ++i;
        *end = i;
        return str_from(sv_sub(mode, start, i - start));
    }
    return (Str){0};
}

static bool mode_arguments(StrView mode, size_t *end, int *args) {
    const size_t open = *end;
    int depth = 0;
    char quote = 0;
    *args = 1;
    for (size_t i = open; i < mode.len; ++i) {
        const char c = mode.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"' || c == '`') {
            if (c == '\'' && i > 0 && mode.ptr[i - 1] == '0') ++i;
            else quote = c;
        } else if (c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == ')' || c == ']' || c == '}') {
            if (--depth == 0) {
                *end = i + 1;
                if (*args == 1 && !sv_trim(sv_sub(mode, open + 1, i - open - 1)).len) *args = 0;
                return true;
            }
        } else if (c == ',' && depth == 1) {
            ++*args;
        }
    }
    return false;
}

bool prolog_lsp_parse_mode(StrView mode, Str *name, int *arity, bool *dcg) {
    while (mode.len && isspace((unsigned char)mode.ptr[0])) mode = sv_tail(mode, 1);
    size_t end = 0;
    Str parsed = mode_name(mode, 0, &end);
    if (!parsed.len) {
        str_free(&parsed);
        return false;
    }
    if (end + 1 < mode.len && mode.ptr[end] == ':' && mode.ptr[end + 1] != '-') {
        size_t qualified_end = 0;
        Str qualified = mode_name(mode, end + 1, &qualified_end);
        if (qualified.len) {
            str_free(&parsed);
            parsed = qualified;
            end = qualified_end;
        } else {
            str_free(&qualified);
        }
    }
    int args = 0;
    bool valid = true;
    if (end < mode.len) {
        const unsigned char suffix = (unsigned char)mode.ptr[end];
        if (suffix == '(') valid = mode_arguments(mode, &end, &args);
        else valid = isspace(suffix) || suffix == '/' || suffix == '.';
    }
    if (valid) {
        StrView rest = sv_tail(mode, end);
        while (rest.len && rest.ptr[0] == ' ') rest = sv_tail(rest, 1);
        *dcg = sv_starts_with(rest, SV_LIT("//"));
        valid = *dcg || !rest.len || sv_starts_with(rest, SV_LIT("is ")) || sv_starts_with(rest, SV_LIT("is\t")) ||
                sv_eq_cstr(rest, ".") || sv_starts_with(rest, SV_LIT("as ")) || sv_starts_with(rest, SV_LIT("%"));
    }
    if (!valid) {
        str_free(&parsed);
        return false;
    }
    *name = parsed;
    *arity = args + (*dcg ? 2 : 0);
    return true;
}

Str prolog_lsp_code_span(StrView text) {
    const bool ticks = sv_find_char(text, '`', 0) != SV_NPOS;
    Str result = str_from_cstr(ticks ? "`` " : "`");
    str_append(&result, text);
    str_append_cstr(&result, ticks ? " ``" : "`");
    return result;
}

typedef struct {
    StrView tag;
    Str text;
} DocTag;
typedef ARRAY(DocTag) DocTags;

static void paragraph_break(Str *out) {
    if (out->len) str_append_cstr(out, "\n\n");
}

static void flush_paragraph(Str *out, Str *paragraph) {
    if (!paragraph->len) return;
    paragraph_break(out);
    str_append(out, str_view(paragraph));
    str_clear(paragraph);
}

static void append_tag_line(DocTag *tag, StrView line) {
    str_push(&tag->text, ' ');
    str_append(&tag->text, line);
}

static void append_doc_line(Str *paragraph, StrView line) {
    const bool item = sv_starts_with(line, SV_LIT("- ")) || sv_starts_with(line, SV_LIT("* ")) ||
                      (line.len > 2 && isdigit((unsigned char)line.ptr[0]) && sv_find(line, SV_LIT(". "), 0) < 4);
    if (paragraph->len) {
        const StrView previous = str_view(paragraph);
        const bool multiline = sv_starts_with(previous, SV_LIT("- ")) || sv_find_char(previous, '\n', 0) != SV_NPOS;
        str_push(paragraph, item || multiline ? '\n' : ' ');
    }
    str_append(paragraph, line);
}

static void append_section(Str *out, const char *title, Str *value) {
    while (value->len && value->ptr[value->len - 1] == '\n') str_truncate(value, value->len - 1);
    if (!value->len) return;
    paragraph_break(out);
    if (title) {
        str_append_cstr(out, "**");
        str_append_cstr(out, title);
        str_append_cstr(out, "**\n\n");
    }
    str_append(out, str_view(value));
}

static void render_tags(Str *out, const DocTags *tags) {
    Str arguments = {0}, throws = {0}, see = {0}, other = {0};
    for (size_t i = 0; i < tags->len; ++i) {
        const DocTag *tag = &tags->items[i];
        if (!tag->tag.len) continue;
        const StrView text = str_view(&tag->text);
        if (sv_eq_cstr(tag->tag, "arg") || sv_eq_cstr(tag->tag, "param")) {
            const size_t space = sv_find_char(text, ' ', 0);
            const StrView name = sv_sub(text, 0, space);
            const StrView body = space == SV_NPOS ? SV_LIT("") : sv_trim(sv_tail(text, space + 1));
            Str code = prolog_lsp_code_span(name);
            str_append_cstr(&arguments, "- ");
            str_append(&arguments, str_view(&code));
            str_free(&code);
            if (body.len) {
                str_append_cstr(&arguments, " — ");
                str_append(&arguments, body);
            }
            str_push(&arguments, '\n');
        } else if (sv_eq_cstr(tag->tag, "throws") || sv_eq_cstr(tag->tag, "error") || sv_eq_cstr(tag->tag, "see")) {
            Str *section = sv_eq_cstr(tag->tag, "see") ? &see : &throws;
            str_append_cstr(section, "- ");
            str_append(section, text);
            str_push(section, '\n');
        } else {
            str_append_cstr(&other, "*@");
            str_append(&other, tag->tag);
            str_append_cstr(&other, "* ");
            str_append(&other, text);
            str_append_cstr(&other, "\n\n");
        }
    }
    append_section(out, "Arguments", &arguments);
    append_section(out, "Throws", &throws);
    append_section(out, "See also", &see);
    append_section(out, NULL, &other);
    str_free(&arguments);
    str_free(&throws);
    str_free(&see);
    str_free(&other);
}

Str prolog_lsp_doc_markdown(StrView raw) {
    Str out = {0}, paragraph = {0};
    DocTags tags = ARRAY_INIT;
    bool code = false;
    StrView line;
    while (raw.len && sv_split_next(&raw, '\n', &line)) {
        const StrView trimmed = sv_trim(line);
        if (sv_eq_cstr(trimmed, "==") || sv_starts_with(trimmed, SV_LIT("```"))) {
            if (code) {
                str_append_cstr(&out, "\n```");
            } else {
                flush_paragraph(&out, &paragraph);
                paragraph_break(&out);
                str_append_cstr(&out, "```prolog");
            }
            code = !code;
        } else if (code) {
            str_push(&out, '\n');
            str_append(&out, line);
        } else if (trimmed.len > 1 && trimmed.ptr[0] == '@' && isalpha((unsigned char)trimmed.ptr[1])) {
            flush_paragraph(&out, &paragraph);
            size_t end = 1;
            while (end < trimmed.len && isalpha((unsigned char)trimmed.ptr[end])) ++end;
            const DocTag tag = {sv_sub(trimmed, 1, end - 1), str_from(sv_trim(sv_tail(trimmed, end)))};
            array_push(&tags, tag);
        } else if (!trimmed.len) {
            flush_paragraph(&out, &paragraph);
            if (tags.len) array_push(&tags, ((DocTag){0}));
        } else if (tags.len && !paragraph.len &&
                   (tags.items[tags.len - 1].tag.len || isspace((unsigned char)line.ptr[0]))) {
            append_tag_line(&tags.items[tags.len - 1], trimmed);
        } else {
            append_doc_line(&paragraph, trimmed);
        }
    }
    if (code) str_append_cstr(&out, "\n```");
    flush_paragraph(&out, &paragraph);
    str_free(&paragraph);
    render_tags(&out, &tags);
    for (size_t i = 0; i < tags.len; ++i) str_free(&tags.items[i].text);
    array_free(&tags);
    return out;
}

Str prolog_lsp_doc_summary(StrView raw) {
    Str out = {0};
    StrView line;
    while (raw.len && sv_split_next(&raw, '\n', &line)) {
        line = sv_trim(line);
        if (!line.len) {
            if (out.len) break;
            continue;
        }
        if (sv_eq_cstr(line, "==") || line.ptr[0] == '@') break;
        if (out.len) str_push(&out, ' ');
        str_append(&out, line);
    }
    const size_t stop = sv_find(str_view(&out), SV_LIT(". "), 0);
    if (stop != SV_NPOS) str_truncate(&out, stop + 1);
    else if (out.len > 200) {
        str_truncate(&out, 200);
        str_append_cstr(&out, "…");
    }
    return out;
}

static Str doc_argument(StrView raw, StrView name) {
    Str out = {0};
    bool matching = false;
    StrView line;
    while (raw.len && sv_split_next(&raw, '\n', &line)) {
        const StrView trimmed = sv_trim(line);
        if (matching) {
            if (!trimmed.len || trimmed.ptr[0] == '@') break;
            str_push(&out, ' ');
            str_append(&out, trimmed);
        } else if (sv_starts_with(trimmed, SV_LIT("@arg ")) || sv_starts_with(trimmed, SV_LIT("@param "))) {
            const StrView rest = sv_trim(sv_tail(trimmed, sv_find_char(trimmed, ' ', 0) + 1));
            const size_t space = sv_find_char(rest, ' ', 0);
            if (sv_eq(sv_sub(rest, 0, space), name)) {
                matching = true;
                if (space != SV_NPOS) str_append(&out, sv_trim(sv_tail(rest, space + 1)));
            }
        }
    }
    return out;
}

static Str dedent(const Str *lines, size_t count) {
    size_t common = SV_NPOS;
    for (size_t i = 0; i < count; ++i) {
        const StrView line = str_view(&lines[i]);
        size_t start = 0;
        while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) ++start;
        if (start < line.len && start < common) common = start;
    }
    if (common == SV_NPOS) common = 0;
    Str out = {0};
    for (size_t i = 0; i < count; ++i) {
        const StrView line = str_view(&lines[i]);
        const StrView text = line.len > common ? sv_trim_right(sv_tail(line, common)) : sv_trim(line);
        if (!out.len && !text.len) continue;
        str_append(&out, text);
        str_push(&out, '\n');
    }
    while (out.len && out.ptr[out.len - 1] == '\n') str_truncate(&out, out.len - 1);
    return out;
}

static bool balanced_parens(StrView text) {
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' && i && text.ptr[i - 1] == '0') continue;
        if (c == '\'' || c == '"') quote = c;
        else if (c == '(' || c == '[' || c == '{') ++depth;
        else if (c == ')' || c == ']' || c == '}') --depth;
    }
    return depth <= 0;
}

static void add_mode(StrList *modes, StrView mode) {
    Str display = {0};
    bool space = false;
    for (size_t i = 0; i < mode.len; ++i) {
        const unsigned char c = (unsigned char)mode.ptr[i];
        if (isspace(c)) {
            space = true;
        } else {
            if (space && display.len) str_push(&display, ' ');
            space = false;
            str_push(&display, (char)c);
        }
    }
    if (display.len && display.ptr[display.len - 1] == '.') str_truncate(&display, display.len - 1);
    strlist_push(modes, str_view(&display));
    str_free(&display);
}

static void continue_mode(Str *mode, StrView line) {
    str_push(mode, ' ');
    str_append(mode, sv_trim(line));
}

static size_t block_modes(PrologDocBlock *block, const StrList *body) {
    size_t i = 0;
    while (i < body->len && !sv_trim(str_view(&body->items[i])).len) ++i;
    for (; i < body->len; ++i) {
        Str mode = str_from(sv_trim(str_view(&body->items[i])));
        if (!mode.len) {
            str_free(&mode);
            break;
        }
        while (!balanced_parens(str_view(&mode)) && i + 1 < body->len) {
            ++i;
            continue_mode(&mode, str_view(&body->items[i]));
        }
        Str name = {0};
        int arity;
        bool dcg;
        const bool valid = prolog_lsp_parse_mode(str_view(&mode), &name, &arity, &dcg);
        str_free(&name);
        if (valid) add_mode(&block->modes, str_view(&mode));
        str_free(&mode);
        if (!valid) break;
    }
    return block->modes.len ? i : 0;
}

static PrologDocBlock block_comment(const StrView *lines, size_t count, size_t start) {
    PrologDocBlock block = {.start_line = (int)start};
    const StrView top = lines[start];
    block.structured = sv_starts_with(top, SV_LIT("/**")) && !sv_starts_with(top, SV_LIT("/***"));
    StrList body = {0};
    size_t end = start;
    for (; end < count; ++end) {
        StrView line = end == start ? sv_tail(top, block.structured ? 3 : 2) : lines[end];
        const size_t closing = sv_find(line, SV_LIT("*/"), 0);
        line = sv_sub(line, 0, closing);
        strlist_push(&body, line);
        if (end != start) {
            const StrView trimmed = sv_trim(line);
            if (sv_starts_with(trimmed, SV_LIT("* ")) || sv_eq_cstr(trimmed, "*")) {
                body.items[body.len - 1].ptr[sv_find_char(line, '*', 0)] = ' ';
            }
        }
        if (closing != SV_NPOS) break;
    }
    block.end_line = (int)(end < count ? end : count - 1);
    size_t first = 0;
    if (block.structured) {
        const StrView head = sv_trim(str_view(&body.items[0]));
        block.module_doc = sv_starts_with(head, SV_LIT("<module>"));
        if (block.module_doc) {
            block.title = str_from(sv_trim(sv_tail(head, 8)));
            first = 1;
        } else {
            first = block_modes(&block, &body);
        }
    }
    block.body = dedent(body.items + first, body.len - first);
    strlist_free(&body);
    return block;
}

static bool mode_comment(StrView line) {
    return sv_starts_with(line, SV_LIT("%!")) ||
           (sv_starts_with(line, SV_LIT("%%")) && !sv_starts_with(line, SV_LIT("%%%")));
}

static bool percent_comment(StrView line) { return line.len && line.ptr[0] == '%'; }

static PrologDocBlock line_comments(const StrView *lines, size_t count, size_t start) {
    size_t end = start;
    while (end + 1 < count && percent_comment(lines[end + 1])) ++end;
    PrologDocBlock block = {.start_line = (int)start, .end_line = (int)end, .structured = mode_comment(lines[start])};
    size_t i = start;
    if (block.structured) {
        for (; i <= end && mode_comment(lines[i]); ++i) {
            Str mode = str_from(sv_trim(sv_tail(lines[i], 2)));
            while (!balanced_parens(str_view(&mode)) && i < end) {
                ++i;
                continue_mode(&mode, sv_tail(lines[i], 1));
            }
            if (mode.len) add_mode(&block.modes, str_view(&mode));
            str_free(&mode);
        }
    }
    StrList body = {0};
    for (; i <= end; ++i) strlist_push(&body, sv_tail(lines[i], 1));
    block.body = dedent(body.items, body.len);
    strlist_free(&body);
    return block;
}

PrologDocBlocks prolog_lsp_scan_docs(const StrView *lines, size_t count) {
    PrologDocBlocks blocks = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        PrologDocBlock block;
        if (sv_starts_with(lines[i], SV_LIT("/*"))) block = block_comment(lines, count, i);
        else if (percent_comment(lines[i])) block = line_comments(lines, count, i);
        else continue;
        array_push(&blocks, block);
        i = (size_t)block.end_line;
    }
    return blocks;
}

void prolog_lsp_doc_blocks_free(PrologDocBlocks *blocks) {
    for (size_t i = 0; i < blocks->len; ++i) {
        PrologDocBlock *block = &blocks->items[i];
        strlist_free(&block->modes);
        str_free(&block->body);
        str_free(&block->title);
    }
    array_free(blocks);
}

static StrView argument_name(StrView text) {
    while (text.len) {
        const unsigned char c = (unsigned char)text.ptr[0];
        if ((!c || !strchr("+-?@:!*", c)) && !isdigit(c)) break;
        text = sv_tail(text, 1);
    }
    return sv_trim(sv_sub(text, 0, sv_find_char(text, ':', 0)));
}

static void add_parameter(PrologParameters *params, StrView label, size_t start, size_t end, StrView doc, bool final) {
    while (start < end && label.ptr[start] == ' ') ++start;
    while (end > start && label.ptr[end - 1] == ' ') --end;
    if (final && end == start) return;
    PrologParameter param = {.start = (int)start, .end = (int)end};
    if (doc.len) param.documentation = doc_argument(doc, argument_name(sv_sub(label, start, end - start)));
    array_push(params, param);
}

PrologParameters prolog_lsp_parameters(StrView label, StrView raw_doc) {
    PrologParameters params = ARRAY_INIT;
    const size_t open = sv_find_char(label, '(', 0);
    if (open == SV_NPOS) return params;
    int depth = 0;
    size_t start = open + 1;
    char quote = 0;
    for (size_t i = open; i < label.len; ++i) {
        const char c = label.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '\'' && i > 0 && label.ptr[i - 1] == '0') {
            continue;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == ')' || c == ']' || c == '}') {
            if (--depth == 0) {
                add_parameter(&params, label, start, i, raw_doc, true);
                break;
            }
        } else if (c == ',' && depth == 1) {
            add_parameter(&params, label, start, i, raw_doc, false);
            start = i + 1;
        }
    }
    return params;
}

void prolog_lsp_parameters_free(PrologParameters *params) {
    for (size_t i = 0; i < params->len; ++i) str_free(&params->items[i].documentation);
    array_free(params);
}

Str prolog_lsp_rename_spelling(StrView name, bool variable, Str *error) {
    name = sv_trim(name);
    if (!variable) {
        Str atom = prolog_lsp_unquote_atom(name);
        Str quoted = {0};
        if (atom.len) quoted = prolog_lsp_quote_atom(str_view(&atom));
        else str_append_cstr(error, "empty predicate name");
        str_free(&atom);
        return quoted;
    }
    bool valid = name.len && (isupper((unsigned char)name.ptr[0]) || name.ptr[0] == '_');
    for (size_t i = 1; valid && i < name.len; ++i) valid = identifier_char((unsigned char)name.ptr[i]);
    if (valid) return str_from(name);
    str_push(error, '`');
    str_append(error, name);
    str_append_cstr(error, "` is not a variable name (a capital letter or _, then letters, digits, _)");
    return (Str){0};
}

int prolog_lsp_adjacent_doc(const PrologDocBlocks *blocks, const StrView *lines, size_t count, int line, StrView name) {
    if (line <= 0 || (size_t)line > count) return -1;
    int previous = line - 1;
    for (int skipped = 0; previous >= 0 && skipped < 4; ++skipped) {
        const StrView text = lines[previous];
        if (!sv_starts_with(text, SV_LIT(":-")) || !sv_ends_with(sv_trim(text), SV_LIT("."))) break;
        --previous;
    }
    if (previous < 0) return -1;
    size_t left = 0, right = blocks->len;
    while (left < right) {
        const size_t mid = left + (right - left) / 2;
        if (blocks->items[mid].end_line < previous) left = mid + 1;
        else right = mid;
    }
    if (left == blocks->len || blocks->items[left].end_line != previous) return -1;
    const PrologDocBlock *block = &blocks->items[left];
    if (block->module_doc) return -1;
    const StrView body = str_view(&block->body);
    if (!block->structured && (sv_starts_with(body, SV_LIT("---")) || sv_starts_with(body, SV_LIT("===")) ||
                               sv_starts_with(body, SV_LIT("%%%")))) return -1;
    if (!block->modes.len) return (int)left;
    for (size_t i = 0; i < block->modes.len; ++i) {
        Str predicate = {0};
        int arity;
        bool dcg;
        const bool match = prolog_lsp_parse_mode(str_view(&block->modes.items[i]), &predicate, &arity, &dcg) &&
                           sv_eq(str_view(&predicate), name);
        str_free(&predicate);
        if (match) return (int)left;
    }
    return -1;
}

StrList prolog_lsp_predicate_modes(const PrologPredicateDoc *predicate) {
    StrList modes = {0}, other = {0};
    if (!predicate->block) return modes;
    const StrList *source = &predicate->block->modes;
    for (size_t i = 0; i < source->len; ++i) {
        const StrView mode = str_view(&source->items[i]);
        Str name = {0};
        int arity;
        bool dcg;
        if (prolog_lsp_parse_mode(mode, &name, &arity, &dcg) && sv_eq(str_view(&name), predicate->name)) {
            strlist_push(arity == predicate->arity ? &modes : &other, mode);
        }
        str_free(&name);
    }
    for (size_t i = 0; i < other.len; ++i) strlist_push(&modes, str_view(&other.items[i]));
    strlist_free(&other);
    return modes;
}

static Str predicate_head(const PrologPredicateDoc *predicate) {
    Str head = str_from(predicate->head);
    if (predicate->dcg) str_append_cstr(&head, " //");
    return head;
}

Str prolog_lsp_predicate_signature(const PrologPredicateDoc *predicate) {
    StrList modes = prolog_lsp_predicate_modes(predicate);
    Str signature = {0};
    if (modes.len) {
        signature = modes.items[0];
        modes.items[0] = (Str){0};
    } else {
        signature = predicate_head(predicate);
    }
    strlist_free(&modes);
    return signature;
}

Str prolog_lsp_predicate_markdown(const PrologPredicateDoc *predicate) {
    Str markdown = str_from_cstr("```prolog\n");
    StrList modes = prolog_lsp_predicate_modes(predicate);
    if (!modes.len) {
        Str head = predicate_head(predicate);
        str_append(&markdown, str_view(&head));
        str_push(&markdown, '\n');
        str_free(&head);
    }
    for (size_t i = 0; i < modes.len && i < 8; ++i) {
        str_append(&markdown, str_view(&modes.items[i]));
        str_push(&markdown, '\n');
    }
    strlist_free(&modes);
    str_append_cstr(&markdown, "```");
    if (predicate->block && predicate->block->body.len) {
        Str body = prolog_lsp_doc_markdown(str_view(&predicate->block->body));
        str_append_cstr(&markdown, "\n\n");
        str_append(&markdown, str_view(&body));
        str_free(&body);
    }
    str_append_cstr(&markdown, "\n\n*");
    const StrView module = predicate->qualifier.len ? predicate->qualifier : predicate->module;
    if (module.len) {
        Str qualifier = prolog_lsp_quote_atom(module);
        str_append(&markdown, str_view(&qualifier));
        str_push(&markdown, ':');
        str_free(&qualifier);
    }
    Str indicator = prolog_lsp_indicator(predicate->name, predicate->arity, predicate->dcg);
    str_append(&markdown, str_view(&indicator));
    str_free(&indicator);
    str_push(&markdown, '*');
    if (predicate->declaration.len && !sv_eq_cstr(predicate->declaration, "meta_predicate")) {
        str_append_cstr(&markdown, ", ");
        str_append(&markdown, predicate->declaration);
    }
    if (predicate->clause_count > 1) str_appendf(&markdown, ", %zu clauses", predicate->clause_count);
    if (predicate->module.len && !predicate->qualifier.len && !predicate->exported)
        str_append_cstr(&markdown, ", not exported");
    return markdown;
}

bool prolog_lsp_parse_doc_query(StrView text, PrologDocQuery *query) {
    *query = (PrologDocQuery){.arity = -1};
    StrView name = sv_trim(text);
    if (!name.len) return false;
    const size_t colon = sv_find_char(name, ':', 0);
    if (colon && colon != SV_NPOS && colon + 1 < name.len && name.ptr[colon + 1] != '-' && name.ptr[0] != '\'') {
        query->qualifier = sv_sub(name, 0, colon);
        name = sv_tail(name, colon + 1);
    }
    const size_t slash = sv_rfind_char(name, '/');
    if (slash && slash != SV_NPOS && slash + 1 < name.len && isdigit((unsigned char)name.ptr[slash + 1])) {
        const bool dcg = slash > 1 && name.ptr[slash - 1] == '/';
        const int extra = dcg ? 2 : 0;
        Str digits = str_from(sv_tail(name, slash + 1));
        const long arity = strtol(str_cstr(&digits), NULL, 10);
        str_free(&digits);
        if (arity <= INT_MAX - extra) query->arity = (int)arity + extra;
        name = sv_sub(name, 0, slash - (dcg ? 1 : 0));
    }
    query->name = prolog_lsp_unquote_atom(name);
    return true;
}
