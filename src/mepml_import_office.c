#include "mepml_import_office.h"

#include <stdlib.h>

#include "base/array.h"
#include "base/fs.h"

static bool space(char c) { return c == ' ' || c == '\r' || c == '\n' || c == '\t'; }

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
    StrView line = sv_sub(*text, 0, end == SV_NPOS ? text->len : end);
    if (end != SV_NPOS && line.len && line.ptr[line.len - 1] == '\r') --line.len;
    const size_t next = end == SV_NPOS ? text->len : end + 1;
    *text = sv_sub(*text, next, text->len - next);
    return line;
}

void mepml_import_group_escape(StrView text, Str *out) {
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (c == '{' || c == '}' || c == '\\') str_push(out, '\\');
        str_push(out, c);
    }
}

void mepml_import_citation_entry(StrView key, StrView fields, Str *out) {
    int depth = 0;
    for (size_t i = 0; i < fields.len && depth >= 0; ++i) {
        if (fields.ptr[i] == '\\') ++i;
        else if (fields.ptr[i] == '(') ++depth;
        else if (fields.ptr[i] == ')') --depth;
    }
    if (depth != 0) {
        str_append(out, SV_LIT("@citation{"));
        str_append(out, key);
        str_append(out, SV_LIT("}{"));
        str_append(out, fields);
        str_append(out, SV_LIT("\n}"));
        return;
    }
    Str safe = STR_INIT;
    for (size_t i = 0; i < key.len; ++i) {
        const char c = key.ptr[i];
        if (c != ',' && c != '(' && c != ')') str_push(&safe, c);
    }
    str_append(out, SV_LIT("\\citation("));
    str_append(out, trim(str_view(&safe)));
    str_push(out, ',');
    str_append(out, fields);
    str_append(out, SV_LIT("\n)"));
    str_free(&safe);
}

void mepml_office_props_init(StrMap *props) { strmap_init(props, sizeof(Str)); }

void mepml_office_props_free(StrMap *props) {
    for (size_t i = 0; i < strmap_len(props); ++i) str_free(strmap_value_at(props, i));
    strmap_free(props);
}

void mepml_office_props_set(StrMap *props, StrView name, StrView raw) {
    Str *value = strmap_put(props, name, NULL);
    str_clear(value);
    for (size_t i = 0; i < raw.len; ++i) {
        char c = raw.ptr[i];
        if (c == '\\' && i + 1 < raw.len) {
            c = raw.ptr[++i];
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
        }
        str_push(value, c);
    }
}

static void citation(StrView key, StrView value, StrList *out) {
    Str fields = STR_INIT, entry = STR_INIT;
    while (value.len) {
        const StrView line = next_line(&value);
        const size_t tab = sv_find_char(line, '\t', 0);
        if (tab == SV_NPOS) continue;
        str_append(&fields, SV_LIT("\n  "));
        str_append(&fields, sv_sub(line, 0, tab));
        str_append(&fields, SV_LIT(" = {"));
        mepml_import_group_escape(sv_sub(line, tab + 1, line.len - tab - 1), &fields);
        str_append(&fields, SV_LIT("},"));
    }
    if (fields.len) str_truncate(&fields, fields.len - 1);
    mepml_import_citation_entry(key, str_view(&fields), &entry);
    strlist_push(out, str_view(&entry));
    str_free(&entry);
    str_free(&fields);
}

void mepml_office_props_apply(const StrMap *props, MepmlImportOutput *out, StrList *citations) {
    IntMap metadata;
    intmap_init(&metadata, sizeof(StrView));
    size_t *order = strmap_sorted_order(props);
    for (size_t i = 0; i < strmap_len(props); ++i) {
        const StrView key = strmap_key_at(props, order[i]);
        const StrView value = str_view(strmap_value_at(props, order[i]));
        if (sv_starts_with(key, SV_LIT("mepml.meta."))) {
            Str suffix = str_from(sv_sub(key, 11, key.len - 11));
            const int index = atoi(str_cstr(&suffix));
            str_free(&suffix);
            // Fold the sign bit so the unsigned ordering matches the signed index.
            const uint64_t ordered = (uint64_t)(int64_t)index ^ (UINT64_C(1) << 63);
            *(StrView *)intmap_put(&metadata, ordered, NULL) = value;
        }
        if (sv_starts_with(key, SV_LIT("mepml.cite."))) citation(sv_sub(key, 11, key.len - 11), value, citations);
    }
    free(order);
    order = intmap_sorted_order(&metadata);
    Str line = STR_INIT;
    for (size_t i = 0; i < intmap_len(&metadata); ++i) {
        str_set(&line, SV_LIT("//? "));
        str_append(&line, *(const StrView *)intmap_value_at(&metadata, order[i]));
        mepml_import_add_metadata(out, str_view(&line), false);
    }
    str_free(&line);
    free(order);
    intmap_free(&metadata);
}

const Str *mepml_office_prop(const StrMap *props, const char *prefix, int index) {
    Str key = str_printf("%s%d", prefix, index);
    const Str *value = strmap_get(props, str_view(&key));
    str_free(&key);
    return value;
}

bool mepml_office_code(const StrMap *props, int index, MepmlOfficeCode *code) {
    *code = (MepmlOfficeCode){0};
    const Str *value = mepml_office_prop(props, "mepml.code.", index);
    if (!value) return false;
    StrView text = str_view(value);
    code->lang = next_line(&text);
    typedef ARRAY(MepmlImportOption) Options;
    Options opts = ARRAY_INIT;
    while (text.len) {
        const StrView line = next_line(&text);
        const size_t tab = sv_find_char(line, '\t', 0);
        if (tab == SV_NPOS) continue;
        const MepmlImportOption option = {sv_sub(line, 0, tab), sv_sub(line, tab + 1, line.len - tab - 1)};
        array_push(&opts, option);
    }
    code->options = opts.items;
    code->count = opts.len;
    return true;
}

void mepml_office_save_media(StrView dir, StrView relative, int *count, StrView bytes, StrView extension, Str *out) {
    if (!bytes.len) return;
    Str name = str_printf("image%d.", ++*count);
    str_append(&name, extension.len ? extension : SV_LIT("png"));
    Str directory = str_from(dir);
    fs_mkdir_p(str_cstr(&directory));
    str_push(&directory, '/');
    str_append(&directory, str_view(&name));
    fs_write_file(str_cstr(&directory), bytes);
    str_append(out, relative);
    str_push(out, '/');
    str_append(out, str_view(&name));
    str_free(&directory);
    str_free(&name);
}

typedef ARRAY(StrView) Views;
typedef ARRAY(MepmlImportOption) Options;
typedef ARRAY(MepmlImportListItem) ListItems;

static void flush_abstract(MepmlOfficeAssembly *state, MepmlImportOutput *out) {
    if (!state->abstract.len) return;
    Views paragraphs = ARRAY_INIT;
    for (size_t i = 0; i < state->abstract.len; ++i) array_push(&paragraphs, str_view(&state->abstract.items[i]));
    mepml_import_abstract(out, paragraphs.items, paragraphs.len);
    array_free(&paragraphs);
    strlist_free(&state->abstract);
}

static void free_list(MepmlOfficeAssembly *state) {
    for (size_t i = 0; i < state->list.len; ++i) str_free(&state->list.items[i].text);
    array_free(&state->list);
}

void mepml_office_assembly_free(MepmlOfficeAssembly *state) {
    strlist_free(&state->code);
    strlist_free(&state->results);
    strlist_free(&state->abstract);
    str_free(&state->lang);
    str_free(&state->html_result);
    str_free(&state->caption);
    str_free(&state->caption_plain);
    strlist_free(&state->citations);
    strlist_free(&state->option_keys);
    strlist_free(&state->option_values);
    free_list(state);
}

void mepml_office_flush_code(MepmlOfficeAssembly *state, MepmlImportOutput *out) {
    flush_abstract(state, out);
    if (state->code.len) {
        Options options = ARRAY_INIT;
        for (size_t i = 0; i < state->option_keys.len; ++i) {
            const MepmlImportOption option = {str_view(&state->option_keys.items[i]), str_view(&state->option_values.items[i])};
            array_push(&options, option);
        }
        Str body = strlist_join(&state->code, SV_LIT("\n"));
        str_push(&body, '\n');
        mepml_import_code(out, str_view(&state->lang), options.items, options.len, str_view(&body));
        str_free(&body);
        array_free(&options);
        strlist_free(&state->code);
    }
    if (state->html_result.len) {
        StrView html = str_view(&state->html_result);
        Views lines = ARRAY_INIT;
        while (html.len) {
            const StrView line = next_line(&html);
            array_push(&lines, line);
        }
        mepml_import_results(out, lines.items, lines.len, SV_LIT("html"));
        array_free(&lines);
        strlist_free(&state->results);
        str_clear(&state->html_result);
    }
    str_clear(&state->lang);
    strlist_free(&state->option_keys);
    strlist_free(&state->option_values);
    if (state->results.len) {
        Views lines = ARRAY_INIT;
        for (size_t i = 0; i < state->results.len; ++i) array_push(&lines, str_view(&state->results.items[i]));
        mepml_import_results(out, lines.items, lines.len, sv_make(NULL, 0));
        array_free(&lines);
        strlist_free(&state->results);
    }
}

void mepml_office_start_code(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView lang,
                              const MepmlImportOption *options, size_t count, StrView html_result) {
    mepml_office_flush_code(state, out);
    str_set(&state->lang, lang);
    str_set(&state->html_result, html_result);
    for (size_t i = 0; i < count; ++i) {
        strlist_push(&state->option_keys, options[i].key);
        strlist_push(&state->option_values, options[i].value);
    }
}

void mepml_office_code_line(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView line, bool gray) {
    if (gray && state->code.len) {
        strlist_push(&state->results, line);
    } else {
        if (state->results.len) mepml_office_flush_code(state, out);
        strlist_push(&state->code, line);
    }
}

void mepml_office_flush_list(MepmlOfficeAssembly *state, MepmlImportOutput *out) {
    flush_abstract(state, out);
    if (!state->list.len) return;
    ListItems items = ARRAY_INIT;
    for (size_t i = 0; i < state->list.len; ++i) {
        const MepmlOfficeListItem *stored = &state->list.items[i];
        const MepmlImportListItem item = {str_view(&stored->text), stored->indent, stored->number,
                                          stored->checkbox, stored->ordered};
        array_push(&items, item);
    }
    mepml_import_list(out, items.items, items.len);
    array_free(&items);
    free_list(state);
}

void mepml_office_add_list_item(MepmlOfficeAssembly *state, const MepmlImportListItem *item) {
    const MepmlOfficeListItem stored = {str_from(item->text), item->indent, item->number, item->checkbox, item->ordered};
    array_push(&state->list, stored);
}

int mepml_office_list_number(const MepmlOfficeAssembly *state, int indent, bool ordered) {
    int number = 1;
    for (size_t i = 0; i < state->list.len; ++i)
        if (state->list.items[i].indent == indent && state->list.items[i].ordered == ordered) ++number;
    return number;
}

void mepml_office_add_abstract(MepmlOfficeAssembly *state, StrView text) {
    strlist_push(&state->abstract, text);
}

static void flush(MepmlOfficeAssembly *state, MepmlImportOutput *out) {
    mepml_office_flush_code(state, out);
    mepml_office_flush_list(state, out);
}

void mepml_office_hold_caption(MepmlOfficeAssembly *state, StrView text, StrView plain) {
    str_set(&state->caption, text);
    str_set(&state->caption_plain, plain);
    state->has_caption = true;
}

void mepml_office_caption(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView text, StrView plain) {
    if (out->last == MEPML_IMPORT_BLOCK_FIGURE || out->last == MEPML_IMPORT_BLOCK_TABLE ||
        out->last == MEPML_IMPORT_BLOCK_CODE) {
        mepml_import_caption(out, text, plain);
    } else {
        mepml_office_hold_caption(state, text, plain);
    }
}

static void add_held_caption(MepmlOfficeAssembly *state, MepmlImportOutput *out) {
    if (!state->has_caption) return;
    mepml_import_caption(out, str_view(&state->caption), str_view(&state->caption_plain));
    state->has_caption = false;
}

static void attach_alt(MepmlImportOutput *out, StrView alt) {
    Str text = str_from_cstr("\\alttext(");
    mepml_import_escape_parentheses(alt, &text);
    str_push(&text, ')');
    mepml_import_attach(out, str_view(&text));
    str_free(&text);
}

void mepml_office_finish_table(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView description, bool has_rows) {
    description = trim(description);
    if (has_rows && description.len) attach_alt(out, description);
    add_held_caption(state, out);
}

void mepml_office_image(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView path, StrView alt) {
    flush(state, out);
    const StrView result = SV_LIT("\x02" "result:");
    if (sv_starts_with(alt, result)) {
        alt = sv_sub(alt, result.len, alt.len - result.len);
        if (mepml_import_result_images(out, &path, 1)) return;
    }
    const bool decorative = sv_eq(alt, SV_LIT("\x01" "decorative"));
    mepml_import_figure(out, path, decorative ? sv_make(NULL, 0) : alt, false, decorative);
    add_held_caption(state, out);
}

void mepml_office_markup(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView markup, StrView alt, bool has_alt) {
    flush(state, out);
    mepml_import_add_block(out, markup, MEPML_IMPORT_BLOCK_FIGURE);
    if (has_alt) attach_alt(out, alt);
}

void mepml_office_bibliography(MepmlOfficeAssembly *state, MepmlImportOutput *out) {
    flush(state, out);
    mepml_import_add_block(out, SV_LIT("\\bibliography"), MEPML_IMPORT_BLOCK_OTHER);
    state->bibliography = true;
}

void mepml_office_finish(MepmlOfficeAssembly *state, MepmlImportOutput *out) {
    flush(state, out);
    if (state->has_caption) mepml_import_paragraph(out, str_view(&state->caption), str_view(&state->caption_plain));
    for (size_t i = 0; i < state->citations.len; ++i) strlist_push(&out->blocks, str_view(&state->citations.items[i]));
}

void mepml_office_restore_format(MepmlImportRun *run, StrView sheet_tag) {
    if (sv_eq_cstr(run->size, "9")) {
        run->markers |= MEPML_MARK_SMALL;
        run->size = sv_make(NULL, 0);
    } else if (sv_eq_cstr(run->size, "15")) {
        run->markers |= MEPML_MARK_BIG;
        run->size = sv_make(NULL, 0);
    }
    if (sv_eq_cstr(sheet_tag, "ins") && (run->markers & MEPML_MARK_UNDERLINE)) {
        run->markers = (run->markers | MEPML_MARK_INSERT) & ~(unsigned)MEPML_MARK_UNDERLINE;
    } else if (sv_eq_cstr(sheet_tag, "del") && (run->markers & MEPML_MARK_STRIKE)) {
        run->markers = (run->markers | MEPML_MARK_DELETE) & ~(unsigned)MEPML_MARK_STRIKE;
    } else if (sv_eq_cstr(run->color, "#2e7d32") && (run->markers & MEPML_MARK_UNDERLINE)) {
        run->markers = (run->markers | MEPML_MARK_INSERT) & ~(unsigned)MEPML_MARK_UNDERLINE;
        run->color = sv_make(NULL, 0);
    } else if (sv_eq_cstr(run->color, "#c62828") && (run->markers & MEPML_MARK_STRIKE)) {
        run->markers = (run->markers | MEPML_MARK_DELETE) & ~(unsigned)MEPML_MARK_STRIKE;
        run->color = sv_make(NULL, 0);
    }
}

void mepml_office_collapse_spaces(MepmlImportRunKind kind, StrView text, char *previous, Str *out) {
    if (kind != MEPML_IMPORT_TEXT) {
        *previous = kind == MEPML_IMPORT_BREAK ? '\n' : 'x';
        return;
    }
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (c == ' ' && (*previous == ' ' || *previous == '\n')) continue;
        str_push(out, c);
        *previous = c;
    }
}

static bool same_format(const MepmlImportRun *a, const MepmlImportRun *b) {
    return a->kind == MEPML_IMPORT_TEXT && b->kind == MEPML_IMPORT_TEXT && a->markers == b->markers &&
           sv_eq(a->link, b->link) && sv_eq(a->class_name, b->class_name) && sv_eq(a->size, b->size) &&
           sv_eq(a->font, b->font) && sv_eq(a->color, b->color);
}

static void render_compact(const MepmlImportRun *runs, size_t count, Str *text) {
    typedef ARRAY(MepmlImportRun) Runs;
    Runs compact = ARRAY_INIT;
    StrList owned = STRLIST_INIT;
    for (size_t i = 0; i < count;) {
        MepmlImportRun run = runs[i++];
        if (i < count && same_format(&run, &runs[i])) {
            Str merged = str_from(run.text);
            do {
                str_append(&merged, runs[i++].text);
            } while (i < count && same_format(&run, &runs[i]));
            strlist_push(&owned, str_view(&merged));
            run.text = str_view(&owned.items[owned.len - 1]);
            str_free(&merged);
        }
        array_push(&compact, run);
    }
    mepml_import_render_runs(compact.items, compact.len, text);
    array_free(&compact);
    strlist_free(&owned);
}

static void append_plain(const MepmlImportRun *runs, size_t count, bool only_text, Str *out) {
    for (size_t i = 0; i < count; ++i) {
        if (only_text && runs[i].kind != MEPML_IMPORT_TEXT) {
            str_clear(out);
            return;
        }
        str_append(out, runs[i].kind == MEPML_IMPORT_BREAK ? SV_LIT("\n") : runs[i].text);
    }
}

static void trim_label(MepmlImportRun *runs, size_t count, Str *storage) {
    for (size_t i = 0; i < count && runs[i].kind == MEPML_IMPORT_TEXT; ++i) {
        StrView text = runs[i].text;
        while (text.len && text.ptr[0] == ' ') {
            ++text.ptr;
            --text.len;
        }
        if (!text.len) continue;
        size_t prefix = sv_starts_with(text, SV_LIT("Figure ")) ? 7 :
                        sv_starts_with(text, SV_LIT("Table ")) ? 6 : 0;
        if (prefix) {
            while (prefix < text.len && text.ptr[prefix] >= '0' && text.ptr[prefix] <= '9') ++prefix;
            if (prefix < text.len && text.ptr[prefix] == ':') {
                str_append(storage, trim(sv_sub(text, prefix + 1, text.len - prefix - 1)));
                if (text.ptr[text.len - 1] == ' ') str_push(storage, ' ');
                runs[i].text = str_view(storage);
            }
        }
        return;
    }
}

static const char *meta_prefix(MepmlOfficeParagraphKind kind) {
    switch (kind) {
        case MEPML_OFFICE_TITLE: return "//? Title: ";
        case MEPML_OFFICE_SUBTITLE: return "//? Subtitle: ";
        case MEPML_OFFICE_AUTHOR: return "//? Author: ";
        case MEPML_OFFICE_DATE: return "//? Date: ";
        default: return NULL;
    }
}

static void prepare_runs(MepmlImportRun *runs, size_t count, bool collapse, StrList *storage) {
    char previous = 0;
    Str text = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        MepmlImportRun *run = &runs[i];
        mepml_office_restore_format(run, run->sheet_tag);
        if (!collapse) continue;
        str_clear(&text);
        mepml_office_collapse_spaces(run->kind, run->text, &previous, &text);
        if (run->kind == MEPML_IMPORT_TEXT && !sv_eq(run->text, str_view(&text))) {
            strlist_push(storage, str_view(&text));
            run->text = str_view(&storage->items[storage->len - 1]);
        }
    }
    str_free(&text);
}

void mepml_office_paragraph(MepmlOfficeAssembly *state, MepmlImportOutput *out, MepmlOfficeParagraphKind kind,
                            int level, MepmlImportRun *runs, size_t count, bool gray) {
    if (kind == MEPML_OFFICE_TOC || (kind == MEPML_OFFICE_BIBLIOGRAPHY && state->bibliography)) return;
    if (kind == MEPML_OFFICE_ABSTRACT_TITLE) {
        flush(state, out);
        return;
    }
    Str plain = STR_INIT;
    append_plain(runs, count, false, &plain);
    const bool empty_before = !trim(str_view(&plain)).len;
    if (kind == MEPML_OFFICE_RULE && empty_before) {
        flush(state, out);
        mepml_import_add_block(out, SV_LIT("---"), MEPML_IMPORT_BLOCK_OTHER);
        str_free(&plain);
        return;
    }
    StrList storage = STRLIST_INIT;
    prepare_runs(runs, count, kind != MEPML_OFFICE_CODE, &storage);
    str_clear(&plain);
    append_plain(runs, count, false, &plain);
    const bool empty = !trim(str_view(&plain)).len;
    if (kind == MEPML_OFFICE_ABSTRACT) {
        if (!state->abstract.len) flush(state, out);
        if (!empty) {
            Str rendered = STR_INIT;
            render_compact(runs, count, &rendered);
            mepml_office_add_abstract(state, str_view(&rendered));
            str_free(&rendered);
        }
        str_free(&plain);
        strlist_free(&storage);
        return;
    }
    if (kind != MEPML_OFFICE_CODE) mepml_office_flush_code(state, out);

    const MepmlImportRun *single = NULL;
    for (size_t i = 0; i < count; ++i) {
        if (runs[i].kind == MEPML_IMPORT_TEXT && !trim(runs[i].text).len) continue;
        if (single) {
            single = NULL;
            break;
        }
        single = &runs[i];
    }
    if (single && (single->kind == MEPML_IMPORT_DISPLAY_MATH ||
                   (kind == MEPML_OFFICE_MATH_DISPLAY && single->kind == MEPML_IMPORT_MATH))) {
        mepml_office_flush_list(state, out);
        mepml_import_math(out, single->text);
    } else if (kind == MEPML_OFFICE_CODE) {
        mepml_office_flush_list(state, out);
        mepml_office_code_line(state, out, str_view(&plain), gray);
    } else if (!empty) {
        mepml_office_flush_list(state, out);
        const char *prefix = meta_prefix(kind);
        if (prefix) {
            Str metadata = str_from_cstr(prefix);
            str_append(&metadata, trim(str_view(&plain)));
            mepml_import_add_metadata(out, str_view(&metadata), false);
            str_free(&metadata);
        } else if (kind == MEPML_OFFICE_TOC_HEADING) {
            mepml_import_add_block(out, SV_LIT("\\toc"), MEPML_IMPORT_BLOCK_OTHER);
        } else {
            Str rendered = STR_INIT, label = STR_INIT;
            StrView quote = SV_LIT("NOTE");
            if (kind == MEPML_OFFICE_QUOTE && count && (runs[0].markers & MEPML_MARK_BOLD)) {
                const StrView first = trim(runs[0].text);
                if (sv_ends_with(first, SV_LIT(":"))) {
                    quote = sv_sub(first, 0, first.len - 1);
                    ++runs;
                    --count;
                }
            }
            if (kind == MEPML_OFFICE_CAPTION) {
                trim_label(runs, count, &label);
                if (count && runs[0].kind == MEPML_IMPORT_TEXT && !trim(runs[0].text).len) {
                    ++runs;
                    --count;
                }
            }
            render_compact(runs, count, &rendered);
            if (kind == MEPML_OFFICE_HEADING) mepml_import_heading(out, level, str_view(&rendered));
            else if (kind == MEPML_OFFICE_QUOTE) mepml_import_callout(out, quote, str_view(&rendered));
            else {
                str_clear(&plain);
                append_plain(runs, count, true, &plain);
                if (kind == MEPML_OFFICE_CAPTION)
                    mepml_office_caption(state, out, str_view(&rendered), str_view(&plain));
                else
                    mepml_import_paragraph(out, str_view(&rendered), str_view(&plain));
            }
            str_free(&label);
            str_free(&rendered);
        }
    }
    str_free(&plain);
    strlist_free(&storage);
}

void mepml_office_item(MepmlOfficeAssembly *state, MepmlImportOutput *out, MepmlImportListItem item,
                        MepmlImportRun *runs, size_t count) {
    mepml_office_flush_code(state, out);
    StrList storage = STRLIST_INIT;
    prepare_runs(runs, count, true, &storage);
    if (count && runs[0].kind == MEPML_IMPORT_TEXT) {
        const StrView text = runs[0].text;
        if (sv_starts_with(text, SV_LIT("☐ ")) || sv_starts_with(text, SV_LIT("☒ "))) {
            item.checkbox = sv_starts_with(text, SV_LIT("☒ "));
            runs[0].text = sv_sub(text, 4, text.len - 4);
        }
    }
    Str rendered = STR_INIT;
    render_compact(runs, count, &rendered);
    item.text = str_view(&rendered);
    mepml_office_add_list_item(state, &item);
    str_free(&rendered);
    strlist_free(&storage);
}

void mepml_office_defer_caption(MepmlOfficeAssembly *state, MepmlImportOutput *out,
                                 MepmlImportRun *runs, size_t count) {
    StrList storage = STRLIST_INIT;
    Str label = STR_INIT, rendered = STR_INIT, plain = STR_INIT;
    prepare_runs(runs, count, true, &storage);
    trim_label(runs, count, &label);
    if (count && runs[0].kind == MEPML_IMPORT_TEXT && !trim(runs[0].text).len) {
        ++runs;
        --count;
    }
    mepml_office_flush_code(state, out);
    render_compact(runs, count, &rendered);
    append_plain(runs, count, true, &plain);
    mepml_office_hold_caption(state, str_view(&rendered), str_view(&plain));
    str_free(&label);
    str_free(&rendered);
    str_free(&plain);
    strlist_free(&storage);
}

void mepml_import_run_table(MepmlOfficeAssembly *state, MepmlImportOutput *out, const MepmlImportRunRow *rows,
                            size_t count, int header, const MepmlImportAlignment *alignments,
                            size_t alignment_count, StrView description) {
    if (state) flush(state, out);
    size_t cell_count = 0;
    for (size_t r = 0; r < count; ++r) cell_count += rows[r].count;
    if (cell_count) {
        typedef ARRAY(MepmlImportTableRow) Table;
        Table rendered_rows = ARRAY_INIT;
        Views rendered_cells = ARRAY_INIT;
        StrList storage = STRLIST_INIT;
        array_reserve(&rendered_cells, cell_count);
        for (size_t r = 0; r < count; ++r) {
            const MepmlImportTableRow row = {rendered_cells.items + rendered_cells.len, rows[r].count};
            array_push(&rendered_rows, row);
            for (size_t c = 0; c < row.count; ++c) {
                const MepmlImportRunCell *cell = &rows[r].cells[c];
                for (size_t i = 0; i < cell->count; ++i) {
                    MepmlImportRun *run = &cell->runs[i];
                    if (state) mepml_office_restore_format(run, run->sheet_tag);
                    if (run->kind == MEPML_IMPORT_TEXT && (run->markers & MEPML_MARK_MONO) && run->text.len &&
                        sv_find_char(run->text, '`', 0) == SV_NPOS) {
                        run->kind = MEPML_IMPORT_CODE;
                        run->markers &= ~(unsigned)MEPML_MARK_MONO;
                    }
                }
                Str rendered = STR_INIT;
                render_compact(cell->runs, cell->count, &rendered);
                strlist_push(&storage, str_view(&rendered));
                array_push(&rendered_cells, str_view(&storage.items[storage.len - 1]));
                str_free(&rendered);
            }
        }
        if (state) {
            bool any = false;
            for (size_t i = 0; i < alignment_count; ++i)
                if (alignments[i] != MEPML_IMPORT_ALIGN_DEFAULT) any = true;
            if (!any) alignment_count = 0;
        }
        mepml_import_table(out, rendered_rows.items, rendered_rows.len, header, alignments, alignment_count);
        strlist_free(&storage);
        array_free(&rendered_rows);
        array_free(&rendered_cells);
    }
    if (state) mepml_office_finish_table(state, out, description, count != 0);
}

bool mepml_office_bookmarks(MepmlOfficeAssembly *state, MepmlImportOutput *out, const StrMap *props,
                            const StrList *bookmarks) {
    for (size_t i = 0; i < bookmarks->len; ++i) {
        const Str *bookmark = &bookmarks->items[i];
        const StrView name = str_view(bookmark);
        if (sv_eq_cstr(name, "mepml_bibliography")) {
            mepml_office_bibliography(state, out);
            return true;
        }
        if (sv_starts_with(name, SV_LIT("mepml_markup_"))) {
            const int index = atoi(bookmark->ptr + 13);
            const Str *markup = mepml_office_prop(props, "mepml.markup.", index);
            if (markup && markup->len) {
                const Str *alt = mepml_office_prop(props, "mepml.markup-alt.", index);
                mepml_office_markup(state, out, str_view(markup), alt ? str_view(alt) : sv_make(NULL, 0), alt != NULL);
                return true;
            }
        }
        if (sv_starts_with(name, SV_LIT("mepml_code_"))) {
            const int index = atoi(bookmark->ptr + 11);
            MepmlOfficeCode code;
            const Str *result = mepml_office_prop(props, "mepml.result.", index);
            mepml_office_code(props, index, &code);
            mepml_office_start_code(state, out, code.lang, code.options, code.count,
                                    result ? str_view(result) : sv_make(NULL, 0));
            free(code.options);
        }
    }
    return false;
}

void mepml_office_footnote(MepmlImportRun *runs, size_t count, Str *out) {
    for (size_t i = 0; i < count; ++i) mepml_office_restore_format(&runs[i], runs[i].sheet_tag);
    Str rendered = STR_INIT;
    render_compact(runs, count, &rendered);
    const StrView text = trim(str_view(&rendered));
    for (size_t i = 0; i < text.len; ++i) str_push(out, text.ptr[i] == '\n' ? ' ' : text.ptr[i]);
    str_free(&rendered);
}
