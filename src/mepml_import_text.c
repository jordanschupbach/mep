#include "mepml_import_text.h"

#include <ctype.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "mepml_doc.h"

static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static bool marker(char c) { return c && strchr("*~_^<>|=-+!,", c); }

bool mepml_import_marker_pre(char c) {
    return !c || space(c) || strchr("([{\"'/", c) || marker(c);
}

bool mepml_import_marker_post(char c) {
    return !c || space(c) || strchr(".,;:!?)]}\"'/", c) || marker(c);
}

void mepml_import_escape_inline(StrView text, Str *out) {
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        const char prev = i ? text.ptr[i - 1] : ' ';
        const char next = i + 1 < text.len ? text.ptr[i + 1] : ' ';
        bool escape = false;
        switch (c) {
            case '\\': escape = !space(next); break;
            case '`':
            case '{':
            case '}':
            case '^':
            case ']': escape = true; break;
            case '$': escape = !space(next) && !isdigit((unsigned char)next); break;
            case ',': escape = next == ','; break;
            case '/': escape = next == '/' && (space(prev) || i == 0); break;
            default:
                if (marker(c)) escape = (mepml_import_marker_pre(prev) && !space(next)) ||
                                       (!space(prev) && mepml_import_marker_post(next));
                break;
        }
        if (escape) str_push(out, '\\');
        str_push(out, c);
    }
}

static bool starts_block(StrView t) {
    const char first = t.ptr[0];
    if (first == '\\') return false;
    if (first == '>') {
        size_t i = 0;
        while (i < t.len && t.ptr[i] == '>') ++i;
        return i == t.len || t.ptr[i] == ' ' || t.ptr[i] == '\t';
    }
    if (first == '|' || first == '@' || sv_starts_with(t, SV_LIT("//")) ||
        sv_starts_with(t, SV_LIT("```")) || sv_starts_with(t, SV_LIT("$$"))) return true;
    if ((first == '-' || first == '*' || first == '+') && t.len > 1 &&
        (t.ptr[1] == ' ' || t.ptr[1] == '\t')) return true;
    if (isdigit((unsigned char)first)) {
        size_t i = 1;
        while (i < t.len && isdigit((unsigned char)t.ptr[i])) ++i;
        return i + 1 < t.len && (t.ptr[i] == '.' || t.ptr[i] == ')') && t.ptr[i + 1] == ' ';
    }
    if (t.len >= 3 && strchr("-=_*", first)) {
        size_t i = 1;
        while (i < t.len && t.ptr[i] == first) ++i;
        if (i == t.len) return true;
    }
    if (first == '<') {
        Str tag = STR_INIT;
        mepml_markup_block_tag(t, &tag);
        const bool block = tag.len != 0;
        str_free(&tag);
        return block;
    }
    return false;
}

void mepml_import_escape_line_start(StrView line, Str *out) {
    size_t head = 0;
    while (head < line.len && (line.ptr[head] == ' ' || line.ptr[head] == '\t')) ++head;
    const StrView tail = sv_sub(line, head, line.len - head);
    if (!tail.len || !starts_block(tail)) {
        str_append(out, line);
        return;
    }
    str_append(out, sv_sub(line, 0, head));
    str_push(out, '\\');
    str_append(out, tail);
}

void mepml_import_escape_parentheses(StrView text, Str *out) {
    if (sv_find_any(text, "()", 0) == SV_NPOS) {
        str_append(out, text);
        return;
    }
    typedef ARRAY(size_t) Indices;
    Indices open = ARRAY_INIT;
    bool *escape = xcalloc(text.len, sizeof(*escape));
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '\\') ++i;
        else if (text.ptr[i] == '(') array_push(&open, i);
        else if (text.ptr[i] == ')') {
            if (open.len) --open.len;
            else escape[i] = true;
        }
    }
    for (size_t i = 0; i < open.len; ++i) escape[open.items[i]] = true;
    for (size_t i = 0; i < text.len; ++i) {
        if (escape[i]) str_push(out, '\\');
        str_push(out, text.ptr[i]);
    }
    free(escape);
    array_free(&open);
}

static StrView trim(StrView text) {
    while (text.len && space(text.ptr[0])) {
        ++text.ptr;
        --text.len;
    }
    while (text.len && space(text.ptr[text.len - 1])) --text.len;
    return text;
}

static StrView next_line(StrView *text) {
    const size_t end = sv_find_char(*text, '\n', 0);
    const StrView line = sv_sub(*text, 0, end == SV_NPOS ? text->len : end);
    const size_t next = end == SV_NPOS ? text->len : end + 1;
    *text = sv_sub(*text, next, text->len - next);
    return line;
}

static void strip_zero_width(StrView text, Str *out) {
    const StrView zero_width = SV_LIT("\xE2\x80\x8B");
    size_t pos = 0;
    for (;;) {
        const size_t skip = sv_find(text, zero_width, pos);
        const size_t end = skip == SV_NPOS ? text.len : skip;
        str_append(out, sv_sub(text, pos, end - pos));
        if (skip == SV_NPOS) break;
        pos = skip + zero_width.len;
    }
}

static void plain_paragraph(StrView paragraph, Str *out) {
    Str clean = STR_INIT;
    strip_zero_width(paragraph, &clean);
    const StrView core = trim(str_view(&clean));
    if (!core.len) {
        str_free(&clean);
        return;
    }
    const StrView raw = trim(paragraph);
    const size_t video_prefix = sv_starts_with(raw, SV_LIT("[video: ")) ? 8 :
                                sv_starts_with(raw, SV_LIT("[video output: ")) ? 15 : 0;
    if (video_prefix && sv_ends_with(raw, SV_LIT("]")) && sv_find_char(raw, '\n', 0) == SV_NPOS) {
        const StrView path = trim(sv_sub(raw, video_prefix, raw.len - video_prefix - 1));
        if (path.len) {
            if (out->len) str_append(out, SV_LIT("\n\n"));
            str_append(out, SV_LIT("\\video("));
            mepml_import_escape_parentheses(path, out);
            str_push(out, ')');
        }
    } else {
        Str escaped = STR_INIT;
        mepml_import_escape_inline(core, &escaped);
        StrView rest = str_view(&escaped);
        bool first = true;
        while (rest.len) {
            const StrView line = trim(next_line(&rest));
            if (!line.len) continue;
            if (out->len) str_append(out, first ? SV_LIT("\n\n") : SV_LIT("\n"));
            mepml_import_escape_line_start(line, out);
            first = false;
        }
        str_free(&escaped);
    }
    str_free(&clean);
}

void mepml_import_plain_text(StrView text, Str *out) {
    Str result = STR_INIT, paragraph = STR_INIT;
    while (text.len) {
        StrView line = next_line(&text);
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        if (!trim(line).len) {
            if (paragraph.len) plain_paragraph(str_view(&paragraph), &result);
            str_clear(&paragraph);
        } else {
            if (paragraph.len) str_push(&paragraph, '\n');
            str_append(&paragraph, line);
        }
    }
    if (paragraph.len) plain_paragraph(str_view(&paragraph), &result);
    str_append(out, str_view(&result));
    str_push(out, '\n');
    str_free(&paragraph);
    str_free(&result);
}

typedef struct Marker {
    unsigned flag;
    const char *open, *close;
    bool intraword;
} Marker;

static const Marker markers[] = {
    {MEPML_MARK_BOLD, "*", "*", false},
    {MEPML_MARK_ITALIC, "~", "~", false},
    {MEPML_MARK_UNDERLINE, "_", "_", false},
    {MEPML_MARK_STRIKE, "-", "-", false},
    {MEPML_MARK_INSERT, "+", "+", false},
    {MEPML_MARK_DELETE, "!", "!", false},
    {MEPML_MARK_HIGHLIGHT, "=", "=", false},
    {MEPML_MARK_MONO, "|", "|", false},
    {MEPML_MARK_SMALL, "<", ">", false},
    {MEPML_MARK_BIG, ">", "<", false},
    {MEPML_MARK_SUPER, "^", "^", true},
    {MEPML_MARK_SUB, ",,", ",,", true},
};

static void argument(StrView arg, Str *out) {
    // Trim after removing delimiters, since they can hide edge whitespace.
    Str clean = STR_INIT;
    for (size_t i = 0; i < arg.len; ++i)
        if (arg.ptr[i] != ',' && arg.ptr[i] != '(' && arg.ptr[i] != ')') str_push(&clean, arg.ptr[i]);
    str_append(out, trim(str_view(&clean)));
    str_free(&clean);
}

static char next_char(const MepmlImportRun *runs, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (runs[i].kind == MEPML_IMPORT_BREAK) return '\n';
        if (runs[i].kind != MEPML_IMPORT_TEXT) return 'x';
        if (runs[i].text.len) return runs[i].text.ptr[0];
    }
    return 0;
}

static void wrap(Str *body, Str *scratch, const char *prefix, StrView arg) {
    if (!arg.len) return;
    str_clear(scratch);
    str_append_cstr(scratch, prefix);
    argument(arg, scratch);
    str_append(scratch, SV_LIT(", "));
    str_append(scratch, str_view(body));
    str_push(scratch, ')');
    const Str saved = *body;
    *body = *scratch;
    *scratch = saved;
}

static void render_text(const MepmlImportRun *run, const MepmlImportRun *next, size_t count, Str *out) {
    Str text = STR_INIT;
    strip_zero_width(run->text, &text);

    size_t first = 0, last = text.len;
    while (first < last && space(text.ptr[first])) ++first;
    while (last > first && space(text.ptr[last - 1])) --last;
    const StrView view = str_view(&text);
    str_append(out, sv_sub(view, 0, first));
    if (first == last) {
        str_free(&text);
        return;
    }
    const StrView trailing = sv_sub(view, last, text.len - last);
    const char prev = out->len ? out->ptr[out->len - 1] : 0;
    const char following = trailing.len ? trailing.ptr[0] : next_char(next, count);
    const bool bounds = mepml_import_marker_pre(prev) && mepml_import_marker_post(following);
    Str body = STR_INIT, scratch = STR_INIT;
    mepml_import_escape_inline(sv_sub(view, first, last - first), &body);

    // Apply inner markers first, preserving the parser's word boundaries.
    size_t i = sizeof(markers) / sizeof(markers[0]);
    while (i) {
        const Marker *m = &markers[--i];
        if (!(run->markers & m->flag)) continue;
        if (!m->intraword && (!bounds || body.ptr[0] == m->open[0])) continue;
        str_clear(&scratch);
        str_append_cstr(&scratch, m->open);
        str_append(&scratch, str_view(&body));
        str_append_cstr(&scratch, m->close);
        const Str saved = body;
        body = scratch;
        scratch = saved;
    }

    if (run->size.len || run->font.len || run->color.len || run->class_name.len) {
        str_clear(&scratch);
        mepml_import_escape_parentheses(str_view(&body), &scratch);
        const Str saved = body;
        body = scratch;
        scratch = saved;
        wrap(&body, &scratch, "\\class(", run->class_name);
        wrap(&body, &scratch, "\\fs(", run->size);
        wrap(&body, &scratch, "\\f(", run->font);
        wrap(&body, &scratch, "\\color(", run->color);
    }
    str_append(out, str_view(&body));
    str_append(out, trailing);
    str_free(&scratch);
    str_free(&body);
    str_free(&text);
}

static void render_runs(const MepmlImportRun *runs, size_t count, Str *out) {
    for (size_t i = 0; i < count; ++i) {
        const MepmlImportRun *run = &runs[i];
        switch (run->kind) {
            case MEPML_IMPORT_BREAK: str_push(out, '\n'); break;
            case MEPML_IMPORT_CODE:
                if (run->text.len && sv_find_char(run->text, '`', 0) == SV_NPOS) {
                    str_push(out, '`');
                    str_append(out, run->text);
                    str_push(out, '`');
                } else {
                    mepml_import_escape_inline(run->text, out);
                }
                break;
            case MEPML_IMPORT_MATH:
                str_append(out, SV_LIT("\\("));
                str_append(out, trim(run->text));
                str_append(out, SV_LIT("\\)"));
                break;
            case MEPML_IMPORT_DISPLAY_MATH:
                str_append(out, SV_LIT("$$"));
                str_append(out, trim(run->text));
                str_append(out, SV_LIT("$$"));
                break;
            case MEPML_IMPORT_FOOTNOTE:
                str_append(out, SV_LIT("\\fn("));
                mepml_import_escape_parentheses(run->text, out);
                str_push(out, ')');
                break;
            case MEPML_IMPORT_CITE:
            case MEPML_IMPORT_CITE_P:
                str_append(out, run->kind == MEPML_IMPORT_CITE ? SV_LIT("\\cite(") : SV_LIT("\\citep("));
                argument(run->text, out);
                str_push(out, ')');
                break;
            case MEPML_IMPORT_TEXT: render_text(run, runs + i + 1, count - i - 1, out); break;
        }
    }
}

static void link_target(StrView url, Str *out) {
    for (size_t i = 0; i < url.len; ++i) {
        const char c = url.ptr[i];
        if (c == '|') str_append(out, SV_LIT("%7C"));
        else if (c == ']') str_append(out, SV_LIT("%5D"));
        else if (c == ' ') str_append(out, SV_LIT("%20"));
        else str_push(out, c);
    }
}

void mepml_import_render_runs(const MepmlImportRun *runs, size_t count, Str *out) {
    size_t start = 0;
    while (start < count) {
        const StrView url = runs[start].link;
        size_t end = start + 1;
        while (end < count && sv_eq(runs[end].link, url) && runs[end].kind != MEPML_IMPORT_BREAK) ++end;
        if (!url.len) {
            render_runs(runs + start, end - start, out);
        } else {
            Str text = str_from_cstr("["), escaped_url = STR_INIT;
            render_runs(runs + start, end - start, &text);
            const StrView label = trim(sv_sub(str_view(&text), 1, text.len - 1));
            mepml_import_escape_inline(url, &escaped_url);
            str_push(out, '[');
            if (label.len && !sv_eq(label, str_view(&escaped_url))) {
                str_append(out, label);
                str_push(out, '|');
            }
            link_target(url, out);
            str_push(out, ']');
            str_free(&escaped_url);
            str_free(&text);
        }
        start = end;
    }
}

void mepml_import_output_free(MepmlImportOutput *out) {
    strlist_free(&out->metadata);
    strlist_free(&out->blocks);
    out->last = MEPML_IMPORT_BLOCK_NONE;
}

void mepml_import_add_metadata(MepmlImportOutput *out, StrView line, bool first) {
    StrList *metadata = &out->metadata;
    strlist_push(metadata, line);
    if (first && metadata->len > 1) {
        const Str added = metadata->items[metadata->len - 1];
        memmove(metadata->items + 1, metadata->items, (metadata->len - 1) * sizeof(*metadata->items));
        metadata->items[0] = added;
    }
}

bool mepml_import_has_metadata(const MepmlImportOutput *out, StrView prefix, bool ignore_case) {
    for (size_t i = 0; i < out->metadata.len; ++i) {
        const StrView line = str_view(&out->metadata.items[i]);
        if (ignore_case ? sv_eq_ignore_ascii_case(sv_sub(line, 0, prefix.len), prefix)
                        : sv_starts_with(line, prefix)) return true;
    }
    return false;
}

void mepml_import_add_block(MepmlImportOutput *out, StrView block, MepmlImportBlockKind kind) {
    if (!trim(block).len) return;
    strlist_push(&out->blocks, block);
    out->last = kind;
}

void mepml_import_attach(MepmlImportOutput *out, StrView text) {
    if (!out->blocks.len) {
        strlist_push(&out->blocks, text);
    } else {
        Str *block = &out->blocks.items[out->blocks.len - 1];
        str_push(block, '\n');
        str_append(block, text);
    }
}

void mepml_import_assemble(const MepmlImportOutput *out, Str *text) {
    for (size_t i = 0; i < out->metadata.len; ++i) {
        str_append(text, str_view(&out->metadata.items[i]));
        str_push(text, '\n');
    }
    if (out->metadata.len && out->blocks.len) str_push(text, '\n');
    for (size_t i = 0; i < out->blocks.len; ++i) {
        if (i) str_append(text, SV_LIT("\n\n"));
        str_append(text, str_view(&out->blocks.items[i]));
    }
    str_push(text, '\n');
}

void mepml_import_heading(MepmlImportOutput *out, int level, StrView text) {
    Str line = STR_INIT;
    const int depth = level < 1 ? 1 : level > 6 ? 6 : level;
    text = trim(text);
    for (int i = 0; i < depth; ++i) str_push(&line, '>');
    str_push(&line, ' ');
    for (size_t i = 0; i < text.len; ++i) str_push(&line, text.ptr[i] == '\n' ? ' ' : text.ptr[i]);
    mepml_import_add_block(out, str_view(&line), MEPML_IMPORT_BLOCK_OTHER);
    str_free(&line);
}

static void append_figure_spec(Str *out, StrView source, bool video) {
    str_append(out, video ? SV_LIT("\\video(") : SV_LIT("\\image("));
    mepml_import_escape_parentheses(source, out);
    str_push(out, ')');
}

void mepml_import_figure(MepmlImportOutput *out, StrView source, StrView alt, bool video, bool decorative) {
    if (!source.len) return;
    Str block = STR_INIT;
    append_figure_spec(&block, source, video);
    if (alt.len || decorative) {
        str_append(&block, SV_LIT("\n\\alttext("));
        mepml_import_escape_parentheses(alt, &block);
        str_push(&block, ')');
    }
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_FIGURE);
    str_free(&block);
}

void mepml_import_math(MepmlImportOutput *out, StrView tex) {
    Str block = str_from_cstr("$$\n");
    str_append(&block, trim(tex));
    str_append(&block, SV_LIT("\n$$"));
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_FIGURE);
    str_free(&block);
}

void mepml_import_code(MepmlImportOutput *out, StrView lang, const MepmlImportOption *options, size_t count, StrView body) {
    Str block = str_from_cstr("```");
    if (count) {
        str_push(&block, '{');
        str_append(&block, lang.len ? lang : SV_LIT("text"));
        for (size_t i = 0; i < count; ++i) {
            str_append(&block, SV_LIT(", "));
            str_append(&block, options[i].key);
            str_append(&block, SV_LIT("=\""));
            const StrView value = options[i].value;
            for (size_t j = 0; j < value.len; ++j) {
                if (value.ptr[j] == '"' || value.ptr[j] == '\\') str_push(&block, '\\');
                str_push(&block, value.ptr[j]);
            }
            str_push(&block, '"');
        }
        str_push(&block, '}');
    } else {
        str_append(&block, lang);
    }
    str_push(&block, '\n');
    while (body.len && body.ptr[body.len - 1] == '\n') --body.len;
    // A body line equal to the fence must not close the code block.
    do {
        StrView line = next_line(&body);
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        if (sv_eq_cstr(trim(line), "```")) str_push(&block, ' ');
        str_append(&block, line);
        str_push(&block, '\n');
    } while (body.len);
    str_append(&block, SV_LIT("```"));
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_CODE);
    str_free(&block);
}

static void result_line(Str *out, StrView line) {
    str_append(out, line.len ? SV_LIT("\n// ") : SV_LIT("\n//"));
    str_append(out, line);
}

void mepml_import_results(MepmlImportOutput *out, const StrView *lines, size_t count, StrView format) {
    Str text = STR_INIT;
    if (out->last != MEPML_IMPORT_BLOCK_CODE) {
        for (size_t i = 0; i < count; ++i) {
            str_append(&text, lines[i]);
            str_push(&text, '\n');
        }
        mepml_import_code(out, sv_make(NULL, 0), NULL, 0, str_view(&text));
    } else {
        str_append(&text, SV_LIT("// result_begin:"));
        if (format.len) {
            str_push(&text, ' ');
            str_append(&text, format);
        }
        for (size_t i = 0; i < count; ++i) result_line(&text, lines[i]);
        str_append(&text, SV_LIT("\n// result_end"));
        mepml_import_attach(out, str_view(&text));
    }
    str_free(&text);
}

bool mepml_import_result_images(MepmlImportOutput *out, const StrView *paths, size_t count) {
    if (out->last != MEPML_IMPORT_BLOCK_CODE || !count) return false;
    Str *block = &out->blocks.items[out->blocks.len - 1];
    const StrView end = SV_LIT("\n// result_end");
    const bool attach = sv_ends_with(str_view(block), end) &&
                        sv_find(str_view(block), SV_LIT("// result_begin:\n"), 0) != SV_NPOS;
    if (attach) str_truncate(block, block->len - end.len);
    else str_append(block, SV_LIT("\n// result_begin:"));
    for (size_t i = 0; i < count; ++i) {
        str_append(block, SV_LIT("\n// "));
        append_figure_spec(block, paths[i], mepml_is_video_path(paths[i]));
    }
    str_append(block, end);
    return true;
}

static void append_lines(StrView text, bool escape, Str *out) {
    while (text.len) {
        const StrView line = trim(next_line(&text));
        if (!line.len) continue;
        if (out->len) str_push(out, '\n');
        if (escape) mepml_import_escape_line_start(line, out);
        else str_append(out, line);
    }
}

static void append_flat(Str *out, StrView text, bool escape_pipe) {
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (escape_pipe && c == '|') str_push(out, '\\');
        str_push(out, c == '\n' ? ' ' : c);
    }
}

void mepml_import_paragraph(MepmlImportOutput *out, StrView text, StrView plain) {
    text = trim(text);
    if (!text.len) return;
    plain = trim(plain);
    if (sv_ends_with(plain, SV_LIT("]")) && sv_find_char(plain, '\n', 0) == SV_NPOS) {
        if (sv_starts_with(plain, SV_LIT("[video: "))) {
            const StrView path = trim(sv_sub(plain, 8, plain.len - 9));
            mepml_import_figure(out, path, sv_make(NULL, 0), true, false);
            return;
        }
        if (sv_starts_with(plain, SV_LIT("[video output: "))) {
            const StrView path = trim(sv_sub(plain, 15, plain.len - 16));
            if (!mepml_import_result_images(out, &path, 1))
                mepml_import_figure(out, path, sv_make(NULL, 0), true, false);
            return;
        }
    }
    Str block = STR_INIT;
    append_lines(text, true, &block);
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_OTHER);
    str_free(&block);
}

void mepml_import_caption(MepmlImportOutput *out, StrView text, StrView plain) {
    text = trim(text);
    if (!text.len) return;
    if (out->last != MEPML_IMPORT_BLOCK_FIGURE && out->last != MEPML_IMPORT_BLOCK_TABLE &&
        out->last != MEPML_IMPORT_BLOCK_CODE) {
        mepml_import_paragraph(out, text, plain);
        return;
    }
    Str flat = STR_INIT, caption = str_from_cstr("\\caption(");
    append_flat(&flat, text, false);
    mepml_import_escape_parentheses(str_view(&flat), &caption);
    str_push(&caption, ')');
    mepml_import_attach(out, str_view(&caption));
    str_free(&caption);
    str_free(&flat);
}

void mepml_import_callout(MepmlImportOutput *out, StrView kind, StrView text) {
    Str lower = STR_INIT;
    for (size_t i = 0; i < kind.len; ++i) str_push(&lower, (char)tolower((unsigned char)kind.ptr[i]));
    StrView name = str_view(&lower);
    if (sv_eq_cstr(name, "caution") || sv_eq_cstr(name, "danger") || sv_eq_cstr(name, "error") ||
        sv_eq_cstr(name, "attention")) name = SV_LIT("warning");
    else if (sv_eq_cstr(name, "hint") || sv_eq_cstr(name, "success")) name = SV_LIT("tip");
    if (!mepml_find_box_kind(name) || sv_eq_cstr(name, "proof")) name = SV_LIT("note");
    Str block = str_from_cstr("\\");
    str_append(&block, name);
    str_push(&block, '(');
    append_lines(trim(text), true, &block);
    str_append(&block, SV_LIT("\n)"));
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_OTHER);
    str_free(&block);
    str_free(&lower);
}

void mepml_import_abstract(MepmlImportOutput *out, const StrView *paragraphs, size_t count) {
    Str body = STR_INIT, paragraph = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        str_clear(&paragraph);
        append_lines(trim(paragraphs[i]), false, &paragraph);
        if (!paragraph.len) continue;
        if (body.len) str_append(&body, SV_LIT("\n\n"));
        str_append(&body, str_view(&paragraph));
    }
    if (body.len) {
        Str block = str_from_cstr("\\abstract(\n");
        mepml_import_escape_parentheses(str_view(&body), &block);
        str_append(&block, SV_LIT("\n)"));
        mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_OTHER);
        str_free(&block);
    }
    str_free(&paragraph);
    str_free(&body);
}

void mepml_import_box_open(MepmlImportOutput *out, StrView kind, StrView title) {
    Str safe = STR_INIT, block = STR_INIT;
    title = trim(title);
    int depth = 0;
    for (size_t i = 0; i < title.len; ++i) {
        const char c = title.ptr[i];
        if (c == '\\' && i + 1 < title.len) {
            str_push(&safe, c);
            const char escaped = title.ptr[++i];
            str_push(&safe, escaped == '\n' ? ' ' : escaped);
            continue;
        }
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (c == ',' && !depth) str_push(&safe, '\\');
        str_push(&safe, c == '\n' ? ' ' : c);
    }
    mepml_box_opener_text(kind, &block);
    mepml_import_escape_parentheses(str_view(&safe), &block);
    str_push(&block, ',');
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_OTHER);
    str_free(&block);
    str_free(&safe);
}

void mepml_import_comment(MepmlImportOutput *out, StrView text) {
    Str block = STR_INIT;
    while (text.len) {
        if (block.len) str_push(&block, '\n');
        str_append(&block, SV_LIT("// "));
        str_append(&block, trim(next_line(&text)));
    }
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_OTHER);
    str_free(&block);
}

void mepml_import_list(MepmlImportOutput *out, const MepmlImportListItem *items, size_t count) {
    Str block = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        const MepmlImportListItem *item = &items[i];
        if (i) str_push(&block, '\n');
        for (int j = 0; j < item->indent; ++j) str_push(&block, ' ');
        if (item->ordered) str_appendf(&block, "%d. ", item->number);
        else str_append(&block, SV_LIT("- "));
        if (item->checkbox >= 0) str_append(&block, item->checkbox ? SV_LIT("[x] ") : SV_LIT("[ ] "));
        append_flat(&block, trim(item->text), false);
    }
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_OTHER);
    str_free(&block);
}

void mepml_import_table(MepmlImportOutput *out, const MepmlImportTableRow *rows, size_t count, int header,
                        const MepmlImportAlignment *alignments, size_t alignment_count) {
    size_t columns = 0;
    for (size_t i = 0; i < count; ++i)
        if (rows[i].count > columns) columns = rows[i].count;
    if (!columns) return;

    Str block = STR_INIT;
    for (size_t r = 0; r < count; ++r) {
        if (r) str_push(&block, '\n');
        str_push(&block, '|');
        for (size_t c = 0; c < columns; ++c) {
            const StrView text = c < rows[r].count ? trim(rows[r].cells[c]) : sv_make(NULL, 0);
            str_push(&block, ' ');
            append_flat(&block, text.len ? text : SV_LIT(" "), true);
            str_append(&block, SV_LIT(" |"));
        }
        // Aligned tables need a separator even without an explicit header.
        if ((header > 0 && r + 1 == (size_t)header) || (header <= 0 && !r && alignment_count)) {
            str_append(&block, SV_LIT("\n|"));
            for (size_t c = 0; c < columns; ++c) {
                const MepmlImportAlignment align = c < alignment_count ? alignments[c] : MEPML_IMPORT_ALIGN_DEFAULT;
                switch (align) {
                    case MEPML_IMPORT_ALIGN_LEFT: str_append(&block, SV_LIT(" :--- |")); break;
                    case MEPML_IMPORT_ALIGN_RIGHT: str_append(&block, SV_LIT(" ---: |")); break;
                    case MEPML_IMPORT_ALIGN_CENTER: str_append(&block, SV_LIT(" :---: |")); break;
                    case MEPML_IMPORT_ALIGN_DEFAULT: str_append(&block, SV_LIT(" --- |")); break;
                }
            }
        }
    }
    mepml_import_add_block(out, str_view(&block), MEPML_IMPORT_BLOCK_TABLE);
    str_free(&block);
}
