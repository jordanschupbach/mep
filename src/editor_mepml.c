// The editor's mepml style state: sheet files, the sheets a buffer is drawn
// with, DocSheetStyle's cache and block card looks (editor_mepml.h).

#include "editor_mepml.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "base/tls.h"
#include "editor_mepml_present.h"
#include "editor_mepml_runs.h"
#include "editor_state.h"
#include "editor_mepml_runs.h"
#include "job.h"

// --- Card colours ------------------------------------------------------------

void org_card_color_init(OrgCardColor *c) {
    c->set = false;
    str_init(&c->hl);
    c->alpha = 1.0f;
}

void org_card_color_free(OrgCardColor *c) {
    str_free(&c->hl);
    c->set = false;
    c->alpha = 1.0f;
}

void org_card_color_copy(OrgCardColor *dst, const OrgCardColor *src) {
    if (dst == src) return;
    dst->set = src->set;
    str_set(&dst->hl, str_view(&src->hl));
    dst->alpha = src->alpha;
}

void org_card_color_move(OrgCardColor *dst, OrgCardColor *src) {
    if (dst == src) return;
    str_free(&dst->hl);
    dst->set = src->set;
    dst->hl = src->hl;
    dst->alpha = src->alpha;
    org_card_color_init(src);
}

#define LOOK_COLORS(look) \
    &(look)->wash, &(look)->band, &(look)->chip, &(look)->border, &(look)->border_active, &(look)->stripe, \
        &(look)->chip_text, &(look)->title, &(look)->option, &(look)->button, &(look)->header_text

void org_card_look_init(OrgCardLook *look) {
    OrgCardColor *colors[] = {LOOK_COLORS(look)};
    for (size_t i = 0; i < sizeof colors / sizeof colors[0]; i++) org_card_color_init(colors[i]);
}

void org_card_look_free(OrgCardLook *look) {
    OrgCardColor *colors[] = {LOOK_COLORS(look)};
    for (size_t i = 0; i < sizeof colors / sizeof colors[0]; i++) org_card_color_free(colors[i]);
}

void org_card_look_copy(OrgCardLook *dst, const OrgCardLook *src) {
    OrgCardColor *d[] = {LOOK_COLORS(dst)};
    const OrgCardColor *s[] = {LOOK_COLORS(src)};
    for (size_t i = 0; i < sizeof d / sizeof d[0]; i++) org_card_color_copy(d[i], s[i]);
}

#undef LOOK_COLORS

// --- Sheet lists --------------------------------------------------------------

void editor_mepml_sheet_list_free(EditorMepmlSheetList *list) {
    for (size_t i = 0; i < list->len; i++) mepml_sheet_release(list->items[i]);
    array_free(list);
}

static void SheetListClear(EditorMepmlSheetList *list) {
    for (size_t i = 0; i < list->len; i++) mepml_sheet_release(list->items[i]);
    list->len = 0;
}

static void SheetListPush(EditorMepmlSheetList *list, const MepmlSheet *sheet) {
    array_push(list, mepml_sheet_retain(sheet));
}

void editor_mepml_sheet_list_copy(EditorMepmlSheetList *dst, const EditorMepmlSheetList *src) {
    if (dst == src) return;
    SheetListClear(dst);
    for (size_t i = 0; i < src->len; i++) SheetListPush(dst, src->items[i]);
}

// --- The state ------------------------------------------------------------------

static void editor_mepml_parse_cache_free(EditorMepmlStyles *s);

EditorMepmlStyles *editor_mepml_styles(EditorState *editor) {
    if (!editor->mepml_styles_) {
        EditorMepmlStyles *s = xcalloc(1, sizeof *s);
        strmap_init(&s->sheet_files, sizeof(EditorMepmlSheetFile));
        strmap_init(&s->doc_styles, sizeof(MepmlComputed *));
        s->doc_sheets_buffer = -1;
        s->memo_buffer = -1;
        s->doc_styles_generation = 1;
        editor->mepml_styles_ = s;
    }
    return editor->mepml_styles_;
}

static void DocStylesClear(EditorMepmlStyles *s) {
    for (size_t i = 0; i < strmap_len(&s->doc_styles); i++) {
        MepmlComputed *st = *(MepmlComputed **)strmap_value_at(&s->doc_styles, i);
        mepml_computed_free(st);
        free(st);
    }
    strmap_clear(&s->doc_styles);
    s->doc_styles_generation++;
}

void editor_mepml_styles_free(EditorState *editor) {
    EditorMepmlStyles *s = editor->mepml_styles_;
    if (!s) return;
    for (size_t i = 0; i < strmap_len(&s->sheet_files); i++)
        mepml_sheet_release(((EditorMepmlSheetFile *)strmap_value_at(&s->sheet_files, i))->sheet);
    strmap_free(&s->sheet_files);
    editor_mepml_sheet_list_free(&s->doc_sheets);
    DocStylesClear(s);
    strmap_free(&s->doc_styles);
    str_free(&s->doc_styles_signature);
    editor_mepml_sheet_list_free(&s->memo_sheets);
    str_free(&s->memo_sheet_sig);
    editor_mepml_parse_cache_free(s);
    if (s->glyphs.core.value_size) intmap_free(&s->glyphs);
    for (size_t i = 0; s->scan_state.core.value_size && i < intmap_len(&s->scan_state); i++) {
        EditorMepmlScanState *st = *(EditorMepmlScanState **)intmap_value_at(&s->scan_state, i);
        str_free(&st->sheet_signature);
        free(st);
    }
    if (s->scan_state.core.value_size) intmap_free(&s->scan_state);
    editor_mepml_layout_free(s);
    editor_mepml_terms_free(s);
    array_free(&s->guis);  // (the runs themselves went with ~Editor: editor_mepml_guis_free)
    editor_mepml_present_free(s);
    free(s);
    editor->mepml_styles_ = NULL;
}

// --- Sheet files ------------------------------------------------------------------

// A text file as std::getline reads it, each line ending in "\n" with a
// trailing "\r" dropped: what the sheet parser has always been given.
static bool ReadSheetText(const char *path, Str *out) {
    Str raw = STR_INIT;
    if (!fs_read_file(path, &raw)) return false;
    str_clear(out);
    size_t at = 0;
    while (at < raw.len) {
        const char *nl = memchr(raw.ptr + at, '\n', raw.len - at);
        size_t end = nl ? (size_t)(nl - raw.ptr) : raw.len;
        size_t len = end - at;
        if (len > 0 && raw.ptr[at + len - 1] == '\r') len--;
        str_append(out, sv_make(raw.ptr + at, len));
        str_push(out, '\n');
        at = end + 1;
    }
    str_free(&raw);
    return true;
}

const MepmlSheet *editor_mepml_sheet_file(EditorState *editor, StrView path, Str *signature) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    Str p = str_from(path);
    int64_t mtime = -1;
    if (!fs_mtime_ns(str_cstr(&p), &mtime)) mtime = -1;
    str_append(signature, path);
    str_appendf(signature, "@%lld;", (long long)mtime);
    EditorMepmlSheetFile *e = strmap_put(&s->sheet_files, path, NULL);
    // (A missing file is cached too: retrying the open on every call cost
    // Org/Markdown a stat + fopen per styled span, plans/PERFORMANCE_PLAN.md R3.)
    if (e->loaded && e->mtime == mtime) {
        str_free(&p);
        return e->sheet;
    }
    e->mtime = mtime;
    e->loaded = true;
    mepml_sheet_release(e->sheet);
    e->sheet = NULL;
    Str text = STR_INIT;
    if (ReadSheetText(str_cstr(&p), &text)) e->sheet = mepml_style_parse(str_view(&text), path);
    str_free(&text);
    str_free(&p);
    return e->sheet;
}

// FNV-1a: the inline sheet's name in a signature.
static uint64_t TextHash(StrView text) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < text.len; i++) {
        h ^= (unsigned char)text.ptr[i];
        h *= 1099511628211ull;
    }
    return h;
}

const MepmlSheet *editor_mepml_inline_sheet(EditorState *editor, StrView text, Str *signature) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    str_appendf(signature, "inline:%016llx;", (unsigned long long)TextHash(text));
    Str key = STR_INIT;
    str_append_cstr(&key, "inline:");
    str_append(&key, text);
    EditorMepmlSheetFile *e = strmap_put(&s->sheet_files, str_view(&key), NULL);
    if (!e->sheet) {
        e->sheet = mepml_style_parse(text, SV_LIT("document"));
        e->loaded = true;
    }
    str_free(&key);
    return e->sheet;
}

void editor_mepml_sheets_collect(EditorState *editor, EditorMepmlSheetList *out, Str *signature) {
    SheetListClear(out);
    Str sig = STR_INIT;
    // The built-in sheet is mep's default look (assets/mepml/default.mepss).
    SheetListPush(out, mepml_style_default_sheet());
    // The user's own, for every document.
    Str config = STR_INIT;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) {
        str_append_cstr(&config, xdg);
    } else if (home && *home) {
        str_append_cstr(&config, home);
        str_append_cstr(&config, "/.config");
    }
    if (config.len > 0) {
        str_append_cstr(&config, "/mep/mepml.mepss");
        const MepmlSheet *user = editor_mepml_sheet_file(editor, str_view(&config), &sig);
        if (user) SheetListPush(out, user);
    }
    str_free(&config);
    // Then the ones the document names (`//? Style:`), its imports' first --
    // a presented slide is styled by the document it is a page of -- and
    // last, the sheets written in the document itself (`\raw(style, ...)`).
    StrList paths = {NULL, 0, 0}, texts = {NULL, 0, 0};
    editor_mepml_host_doc_sheet_sources(editor, &paths, &texts);
    for (size_t i = 0; i < paths.len; i++) {
        const MepmlSheet *sheet = editor_mepml_sheet_file(editor, str_view(&paths.items[i]), &sig);
        if (sheet) SheetListPush(out, sheet);
    }
    for (size_t i = 0; i < texts.len; i++) SheetListPush(out, editor_mepml_inline_sheet(editor, str_view(&texts.items[i]), &sig));
    strlist_free(&paths);
    strlist_free(&texts);
    if (signature) {
        str_free(signature);
        *signature = sig;
    } else {
        str_free(&sig);
    }
}

// --- The scan memo ------------------------------------------------------------------

void editor_mepml_memo_reset(EditorState *editor) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    s->memo_buffer = -1;
    s->memo_sheets_valid = false;
    SheetListClear(&s->memo_sheets);
    str_clear(&s->memo_sheet_sig);
    s->memo_entry[0] = s->memo_entry[1] = 0;
}

void editor_mepml_memo_enter(EditorState *editor) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (s->memo_depth++ == 0) editor_mepml_memo_reset(editor);
}

void editor_mepml_memo_leave(EditorState *editor) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (--s->memo_depth == 0) editor_mepml_memo_reset(editor);
}

bool editor_mepml_memo_use(EditorState *editor, int buffer_id) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (s->memo_depth <= 0) return false;
    if (s->memo_buffer != buffer_id) {
        editor_mepml_memo_reset(editor);
        s->memo_buffer = buffer_id;
    }
    return true;
}

void editor_mepml_sheets(EditorState *editor, EditorMepmlSheetList *out, Str *signature) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (!editor_mepml_memo_use(editor, editor_mepml_host_current_buffer(editor))) {
        editor_mepml_sheets_collect(editor, out, signature);
        return;
    }
    if (!s->memo_sheets_valid) {
        editor_mepml_sheets_collect(editor, &s->memo_sheets, &s->memo_sheet_sig);
        s->memo_sheets_valid = true;
    }
    if (signature) str_set(signature, str_view(&s->memo_sheet_sig));
    editor_mepml_sheet_list_copy(out, &s->memo_sheets);
}

// --- DocSheetStyle ------------------------------------------------------------------

void editor_mepml_refresh_doc_sheets(EditorState *editor) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    // Once per frame and buffer (frame 0, a windowless editor, never reuses).
    const unsigned long frame = editor_mepml_host_frame(editor);
    const int buffer = editor_mepml_host_current_buffer(editor);
    if (frame != 0 && frame == s->doc_sheets_frame && buffer == s->doc_sheets_buffer) return;
    Str signature = STR_INIT;
    editor_mepml_sheets(editor, &s->doc_sheets, &signature);
    s->doc_sheets_frame = frame;
    s->doc_sheets_buffer = buffer;
    if (!sv_eq(str_view(&signature), str_view(&s->doc_styles_signature))) {
        DocStylesClear(s);
        str_free(&s->doc_styles_signature);
        s->doc_styles_signature = signature;
    } else {
        str_free(&signature);
    }
}

static void ChainKey(const MepmlElement *chain, size_t n, StrView media, Str *key) {
    str_append(key, media);
    str_push(key, '|');
    for (size_t i = 0; i < n; i++) {
        const MepmlElement *e = &chain[i];
        str_append(key, str_view(&e->name));
        str_push(key, ':');
        str_append(key, str_view(&e->part));
        for (size_t a = 0; a < e->attrs.len; a++) {
            str_push(key, '[');
            str_append(key, str_view(&e->attrs.items[a].name));
            str_push(key, '=');
            str_append(key, str_view(&e->attrs.items[a].value));
            str_push(key, ']');
        }
        str_push(key, '>');
    }
}

const MepmlComputed *editor_mepml_doc_sheet_style(EditorState *editor, const MepmlElement *chain, size_t n, StrView media) {
    editor_mepml_refresh_doc_sheets(editor);
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    Str key = STR_INIT;
    ChainKey(chain, n, media, &key);
    MepmlComputed **found = strmap_get(&s->doc_styles, str_view(&key));
    if (found) {
        str_free(&key);
        return *found;
    }
    MepmlCascade cascade;
    mepml_cascade_init(&cascade);
    for (size_t i = 0; i < s->doc_sheets.len; i++) mepml_cascade_add_sheet(&cascade, s->doc_sheets.items[i]);
    strlist_push(&cascade.media, SV_LIT("editor"));
    strlist_push(&cascade.media, SV_LIT("screen"));
    // (`media` is one tag, or several joined by commas: "md,source".)
    StrView rest = media;
    for (;;) {
        const size_t comma = sv_find_char(rest, ',', 0);
        const StrView tag = comma == SV_NPOS ? rest : sv_sub(rest, 0, comma);
        if (tag.len > 0) strlist_push(&cascade.media, tag);
        if (comma == SV_NPOS) break;
        rest = sv_tail(rest, comma + 1);
    }
    MepmlElement root;
    mepml_element_make(&root, SV_LIT("document"));
    const MepmlElement **path = xmalloc((n + 1) * sizeof *path);
    path[0] = &root;
    MepmlComputed st;
    MepmlComputed none;
    mepml_computed_init(&none);
    mepml_cascade_compute(&cascade, path, 1, &none, &st);
    mepml_computed_free(&none);
    for (size_t i = 0; i < n; i++) {
        path[i + 1] = &chain[i];
        MepmlComputed next;
        mepml_cascade_compute(&cascade, path, i + 2, &st, &next);
        mepml_computed_free(&st);
        st = next;
    }
    free(path);
    mepml_element_free(&root);
    mepml_cascade_free(&cascade);
    MepmlComputed *boxed = xmalloc(sizeof *boxed);
    *boxed = st;
    *(MepmlComputed **)strmap_put(&s->doc_styles, str_view(&key), NULL) = boxed;
    str_free(&key);
    return boxed;
}

// --- Looks ----------------------------------------------------------------------------

void editor_mepml_style_hl(const MepmlColor *color, Str *out) {
    str_clear(out);
    if (color->kind == MEPML_COLOR_THEME) {
        str_set(out, str_view(&color->group));
    } else if (color->kind == MEPML_COLOR_RGB) {
        str_appendf(out, "#%06x", (unsigned)(color->rgb & 0xffffffu));
    }
}

void editor_mepml_card_color_of(const MepmlColor *color, OrgCardColor *out) {
    out->set = true;
    editor_mepml_style_hl(color, &out->hl);
    out->alpha = color->alpha;
}

static const MepmlComputed *Style2(EditorState *editor, const MepmlElement *a, const MepmlElement *b, StrView media) {
    if (!b) return editor_mepml_doc_sheet_style(editor, a, 1, media);
    MepmlElement chain[2];
    chain[0] = *a;  // (borrowed: only read)
    chain[1] = *b;
    return editor_mepml_doc_sheet_style(editor, chain, 2, media);
}

static const MepmlComputed *PartStyle(EditorState *editor, const MepmlElement *element, const char *part, StrView media) {
    MepmlElement p;
    mepml_element_part(element, sv_from_cstr(part), &p);
    const MepmlComputed *st = Style2(editor, element, &p, media);
    mepml_element_free(&p);
    return st;
}

void editor_mepml_doc_card_look(EditorState *editor, const MepmlElement *element, StrView media, OrgCardLook *look) {
    // (The same reading of a block's computed style as MepmlBuildCards'
    // look_of, from the default and user sheets alone.)
    org_card_look_free(look);
    org_card_look_init(look);
    const MepmlComputed *own = Style2(editor, element, NULL, media);
    MepmlElement active;
    mepml_element_init(&active);
    mepml_element_copy(&active, element);
    mepml_element_with(&active, SV_LIT(":active"), SV_LIT(""));
    const MepmlComputed *on = Style2(editor, &active, NULL, media);
    mepml_element_free(&active);
    const MepmlComputed *band = PartStyle(editor, element, "header", media);
    const MepmlComputed *chip = PartStyle(editor, element, "label", media);
    editor_mepml_card_color_of(&own->background, &look->wash);
    editor_mepml_card_color_of(&own->border_color, &look->border);
    editor_mepml_card_color_of(&on->border_color, &look->border_active);
    editor_mepml_card_color_of(&own->border_left_color, &look->stripe);
    editor_mepml_card_color_of(&band->background, &look->band);
    if (chip->background.kind != MEPML_COLOR_NONE) {
        editor_mepml_card_color_of(&chip->background, &look->chip);
    } else if (chip->has_color) {
        editor_mepml_card_color_of(&chip->color, &look->chip);
    } else {
        MepmlColor none;
        mepml_color_init(&none);
        editor_mepml_card_color_of(&none, &look->chip);
        mepml_color_free(&none);
    }
    if (chip->background.kind != MEPML_COLOR_NONE && chip->has_color) editor_mepml_card_color_of(&chip->color, &look->chip_text);
    const MepmlComputed *title = PartStyle(editor, element, "title", media);
    if (title->has_color) editor_mepml_card_color_of(&title->color, &look->title);
    const MepmlComputed *option = PartStyle(editor, element, "option", media);
    if (option->has_color) editor_mepml_card_color_of(&option->color, &look->option);
    const MepmlComputed *button = PartStyle(editor, element, "button", media);
    if (button->has_color && !mepml_color_equal(&button->color, &own->color)) editor_mepml_card_color_of(&button->color, &look->button);
    if (band->has_color && !mepml_color_equal(&band->color, &own->color)) editor_mepml_card_color_of(&band->color, &look->header_text);
}

void editor_mepml_doc_table_look(EditorState *editor, StrView media, OrgCardLook *look, OrgCardColor *rule) {
    MepmlElement table;
    mepml_element_make(&table, SV_LIT("table"));
    const MepmlComputed *ts = Style2(editor, &table, NULL, media);
    editor_mepml_card_color_of(&ts->background, &look->wash);
    editor_mepml_card_color_of(&ts->border_color, &look->border);
    MepmlElement active;
    mepml_element_init(&active);
    mepml_element_copy(&active, &table);
    mepml_element_with(&active, SV_LIT(":active"), SV_LIT(""));
    editor_mepml_card_color_of(&Style2(editor, &active, NULL, media)->border_color, &look->border_active);
    mepml_element_free(&active);
    const MepmlComputed *rs = PartStyle(editor, &table, "rule", media);
    if (rs->has_color) editor_mepml_card_color_of(&rs->color, rule);
    mepml_element_free(&table);
}

// --- Render records (editor_mepml_render.h) ----------------------------------

void mepml_heading_look_init(MepmlHeadingLook *l) { memset(l, 0, sizeof *l); }

void mepml_heading_look_free(MepmlHeadingLook *l) {
    str_free(&l->line_hl);
    str_free(&l->color_hl);
    mepml_heading_look_init(l);
}

void mepml_heading_look_copy(MepmlHeadingLook *dst, const MepmlHeadingLook *src) {
    if (dst == src) return;
    dst->bold = src->bold;
    dst->italic = src->italic;
    dst->align = src->align;
    dst->underline = src->underline;
    dst->strike = src->strike;
    str_set(&dst->line_hl, str_view(&src->line_hl));
    str_set(&dst->color_hl, str_view(&src->color_hl));
}

void mepml_columns_block_init(MepmlColumnsBlock *b) { memset(b, 0, sizeof *b); }

void mepml_columns_block_free(MepmlColumnsBlock *b) {
    array_free(&b->columns);
    array_free(&b->prose_rows);
    mepml_columns_block_init(b);
}

void mepml_columns_block_copy(MepmlColumnsBlock *dst, const MepmlColumnsBlock *src) {
    if (dst == src) return;
    dst->start_row = src->start_row;
    dst->end_row = src->end_row;
    dst->columns.len = 0;
    for (size_t i = 0; i < src->columns.len; i++) array_push(&dst->columns, src->columns.items[i]);
    dst->prose_rows.len = 0;
    for (size_t i = 0; i < src->prose_rows.len; i++) array_push(&dst->prose_rows, src->prose_rows.items[i]);
}

void mepml_table_image_init(MepmlTableImage *i) { memset(i, 0, sizeof *i); }

void mepml_table_image_free(MepmlTableImage *i) {
    str_free(&i->path);
    mepml_table_image_init(i);
}

void mepml_table_image_copy(MepmlTableImage *dst, const MepmlTableImage *src) {
    if (dst == src) return;
    str_set(&dst->path, str_view(&src->path));
    dst->width = src->width;
    dst->height = src->height;
    dst->col = src->col;
    dst->cols = src->cols;
}

void mepml_table_image_row_init(MepmlTableImageRow *r) { memset(r, 0, sizeof *r); }

void mepml_table_image_row_free(MepmlTableImageRow *r) {
    for (size_t i = 0; i < r->cells.len; i++) mepml_table_image_free(&r->cells.items[i]);
    array_free(&r->cells);
    mepml_table_image_row_init(r);
}

void mepml_table_image_row_copy(MepmlTableImageRow *dst, const MepmlTableImageRow *src) {
    if (dst == src) return;
    MepmlTableImageRow fresh;
    mepml_table_image_row_init(&fresh);
    for (size_t i = 0; i < src->cells.len; i++) {
        MepmlTableImage img;
        mepml_table_image_init(&img);
        mepml_table_image_copy(&img, &src->cells.items[i]);
        array_push(&fresh.cells, img);
    }
    fresh.text_hash = src->text_hash;
    mepml_table_image_row_free(dst);
    *dst = fresh;
}

void mepml_virtual_block_init(MepmlVirtualBlock *b) {
    memset(b, 0, sizeof *b);
    org_card_color_init(&b->wash);
    org_card_color_init(&b->border);
}

void mepml_virtual_block_free(MepmlVirtualBlock *b) {
    mepml_rendered_lines_free(&b->lines);
    org_card_color_free(&b->wash);
    org_card_color_free(&b->border);
    mepml_virtual_block_init(b);
}

void mepml_virtual_block_copy(MepmlVirtualBlock *dst, const MepmlVirtualBlock *src) {
    if (dst == src) return;
    org_rendered_lines_copy(&dst->lines, &src->lines);
    dst->text_hash = src->text_hash;
    org_card_color_copy(&dst->wash, &src->wash);
    org_card_color_copy(&dst->border, &src->border);
}

void mepml_fold_summary_init(MepmlFoldSummary *s) {
    memset(s, 0, sizeof *s);
    s->title_scale = 1.0f;
    str_set(&s->title_hl, sv_from_cstr("OrgHeadlineLevel1"));
}

void mepml_fold_summary_free(MepmlFoldSummary *s) {
    str_free(&s->title);
    str_free(&s->detail);
    str_free(&s->title_hl);
    mepml_fold_summary_init(s);
}

void mepml_fold_summary_copy(MepmlFoldSummary *dst, const MepmlFoldSummary *src) {
    if (dst == src) return;
    str_set(&dst->title, str_view(&src->title));
    str_set(&dst->detail, str_view(&src->detail));
    dst->title_scale = src->title_scale;
    dst->text_hash = src->text_hash;
    str_set(&dst->title_hl, str_view(&src->title_hl));
    dst->keep_under_cursor = src->keep_under_cursor;
}

void mepml_tab_row_init(MepmlTabRow *r) { memset(r, 0, sizeof *r); }

void mepml_tab_row_free(MepmlTabRow *r) {
    strlist_free(&r->titles);
    mepml_tab_row_init(r);
}

void mepml_tab_row_copy(MepmlTabRow *dst, const MepmlTabRow *src) {
    if (dst == src) return;
    StrList titles = STRLIST_INIT;
    for (size_t i = 0; i < src->titles.len; i++) strlist_push(&titles, str_view(&src->titles.items[i]));
    strlist_free(&dst->titles);
    dst->titles = titles;
    dst->active = src->active;
    dst->set = src->set;
    dst->footer = src->footer;
}

void mepml_alt_note_init(MepmlAltNote *n) {
    memset(n, 0, sizeof *n);
    n->first = n->last = n->alt_first = n->alt_last = -1;
    n->col_first = n->col_last = -1;
}

void mepml_alt_note_free(MepmlAltNote *n) {
    str_free(&n->text);
    mepml_alt_note_init(n);
}

void mepml_alt_note_copy(MepmlAltNote *dst, const MepmlAltNote *src) {
    if (dst == src) return;
    dst->first = src->first;
    dst->last = src->last;
    dst->alt_first = src->alt_first;
    dst->alt_last = src->alt_last;
    str_set(&dst->text, str_view(&src->text));
    dst->col_first = src->col_first;
    dst->col_last = src->col_last;
}

// Entries: zeroed with their row set (editor_org_row_map_put) before init.
void mepml_row_int_entry_init(void *e) { ((MepmlRowIntEntry *)e)->value = 0; }
void mepml_row_plain_entry_free(void *e) { (void)e; }
void mepml_row_float_entry_init(void *e) { ((MepmlRowFloatEntry *)e)->value = 0.0f; }
void mepml_row_flag_entry_init(void *e) { ((MepmlRowFlagEntry *)e)->value = false; }
void mepml_heading_look_entry_init(void *e) { mepml_heading_look_init(&((MepmlHeadingLookEntry *)e)->value); }
void mepml_heading_look_entry_free(void *e) { mepml_heading_look_free(&((MepmlHeadingLookEntry *)e)->value); }
void mepml_column_place_entry_init(void *e) {
    ((MepmlColumnPlaceEntry *)e)->value = (MepmlColumnPlace){.drawn_cols = -1};
}
void mepml_row_scale_entry_init(void *e) { ((MepmlRowScaleEntry *)e)->value = (MepmlRowScale){.scale = 1.0f}; }
void mepml_table_image_row_entry_init(void *e) { mepml_table_image_row_init(&((MepmlTableImageRowEntry *)e)->value); }
void mepml_table_image_row_entry_free(void *e) { mepml_table_image_row_free(&((MepmlTableImageRowEntry *)e)->value); }
void mepml_virtual_block_entry_init(void *e) { mepml_virtual_block_init(&((MepmlVirtualBlockEntry *)e)->value); }
void mepml_virtual_block_entry_free(void *e) { mepml_virtual_block_free(&((MepmlVirtualBlockEntry *)e)->value); }
void mepml_fold_summary_entry_init(void *e) { mepml_fold_summary_init(&((MepmlFoldSummaryEntry *)e)->value); }
void mepml_fold_summary_entry_free(void *e) { mepml_fold_summary_free(&((MepmlFoldSummaryEntry *)e)->value); }
void mepml_tab_row_entry_init(void *e) { mepml_tab_row_init(&((MepmlTabRowEntry *)e)->value); }
void mepml_tab_row_entry_free(void *e) { mepml_tab_row_free(&((MepmlTabRowEntry *)e)->value); }
void mepml_conceal_entry_init(void *e) { memset(&((MepmlConcealEntry *)e)->value, 0, sizeof(MepmlConcealRunList)); }
void mepml_conceal_entry_free(void *e) { array_free(&((MepmlConcealEntry *)e)->value); }

// Copies for the raw entries editor_org_row_map_copy hands over (uninitialised).
static void mepml_plain_entry_copy_int(void *dst, const void *src) { memcpy(dst, src, sizeof(MepmlRowIntEntry)); }
static void mepml_plain_entry_copy_float(void *dst, const void *src) { memcpy(dst, src, sizeof(MepmlRowFloatEntry)); }
static void mepml_plain_entry_copy_flag(void *dst, const void *src) { memcpy(dst, src, sizeof(MepmlRowFlagEntry)); }
static void mepml_plain_entry_copy_place(void *dst, const void *src) { memcpy(dst, src, sizeof(MepmlColumnPlaceEntry)); }
static void mepml_plain_entry_copy_scale(void *dst, const void *src) { memcpy(dst, src, sizeof(MepmlRowScaleEntry)); }
static void mepml_heading_look_entry_copy(void *dst, const void *src) {
    MepmlHeadingLookEntry *d = dst;
    const MepmlHeadingLookEntry *s = src;
    d->row = s->row;
    mepml_heading_look_init(&d->value);
    mepml_heading_look_copy(&d->value, &s->value);
}
static void mepml_table_image_row_entry_copy(void *dst, const void *src) {
    MepmlTableImageRowEntry *d = dst;
    const MepmlTableImageRowEntry *s = src;
    d->row = s->row;
    mepml_table_image_row_init(&d->value);
    mepml_table_image_row_copy(&d->value, &s->value);
}
static void mepml_virtual_block_entry_copy(void *dst, const void *src) {
    MepmlVirtualBlockEntry *d = dst;
    const MepmlVirtualBlockEntry *s = src;
    d->row = s->row;
    mepml_virtual_block_init(&d->value);
    mepml_virtual_block_copy(&d->value, &s->value);
}
static void mepml_fold_summary_entry_copy(void *dst, const void *src) {
    MepmlFoldSummaryEntry *d = dst;
    const MepmlFoldSummaryEntry *s = src;
    d->row = s->row;
    mepml_fold_summary_init(&d->value);
    mepml_fold_summary_copy(&d->value, &s->value);
}
static void mepml_tab_row_entry_copy(void *dst, const void *src) {
    MepmlTabRowEntry *d = dst;
    const MepmlTabRowEntry *s = src;
    d->row = s->row;
    mepml_tab_row_init(&d->value);
    mepml_tab_row_copy(&d->value, &s->value);
}
static void mepml_conceal_entry_copy(void *dst, const void *src) {
    MepmlConcealEntry *d = dst;
    const MepmlConcealEntry *s = src;
    d->row = s->row;
    memset(&d->value, 0, sizeof d->value);
    for (size_t i = 0; i < s->value.len; i++) array_push(&d->value, s->value.items[i]);
}

uint64_t editor_mepml_text_hash(StrView text) { return sv_hash(text); }

// The maps, each with its entry size and callbacks.
typedef struct MepmlRowMapOps {
    size_t offset;  // of the IntMap in BufferCore
    size_t entry_size;
    void (*free_entry)(void *);
    void (*copy_entry)(void *, const void *);
} MepmlRowMapOps;

#define MEPML_MAP(field, E, free_fn, copy_fn) {offsetof(BufferCore, field), sizeof(E), free_fn, copy_fn}
static const MepmlRowMapOps kMepmlRowMaps[] = {
    MEPML_MAP(mepml_heading_rows, MepmlRowIntEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_int),
    MEPML_MAP(mepml_heading_scale, MepmlRowFloatEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_float),
    MEPML_MAP(mepml_heading_look, MepmlHeadingLookEntry, mepml_heading_look_entry_free, mepml_heading_look_entry_copy),
    MEPML_MAP(mepml_row_align, MepmlRowIntEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_int),
    MEPML_MAP(mepml_col_place, MepmlColumnPlaceEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_place),
    MEPML_MAP(mepml_col_pad, MepmlRowIntEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_int),
    MEPML_MAP(mepml_row_scale, MepmlRowScaleEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_scale),
    MEPML_MAP(mepml_table_images, MepmlTableImageRowEntry, mepml_table_image_row_entry_free,
              mepml_table_image_row_entry_copy),
    MEPML_MAP(mepml_virtual_rows, MepmlVirtualBlockEntry, mepml_virtual_block_entry_free, mepml_virtual_block_entry_copy),
    MEPML_MAP(mepml_fold_summaries, MepmlFoldSummaryEntry, mepml_fold_summary_entry_free, mepml_fold_summary_entry_copy),
    MEPML_MAP(mepml_tab_rows, MepmlTabRowEntry, mepml_tab_row_entry_free, mepml_tab_row_entry_copy),
    MEPML_MAP(mepml_tab_active, MepmlRowIntEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_int),
    MEPML_MAP(mepml_table_row_cols, MepmlRowIntEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_int),
    MEPML_MAP(mepml_row_conceal, MepmlConcealEntry, mepml_conceal_entry_free, mepml_conceal_entry_copy),
    MEPML_MAP(mepml_single_line_rows, MepmlRowFlagEntry, mepml_row_plain_entry_free, mepml_plain_entry_copy_flag),
};
#undef MEPML_MAP

static IntMap *mepml_row_map_at(BufferCore *buf, size_t i) {
    return (IntMap *)(void *)((unsigned char *)buf + kMepmlRowMaps[i].offset);
}

void editor_mepml_render_buffer_free(BufferCore *buf) {
    for (size_t i = 0; i < sizeof kMepmlRowMaps / sizeof kMepmlRowMaps[0]; i++)
        editor_org_row_map_free(mepml_row_map_at(buf, i), kMepmlRowMaps[i].free_entry);
    for (size_t i = 0; i < buf->mepml_columns.len; i++) mepml_columns_block_free(&buf->mepml_columns.items[i]);
    array_free(&buf->mepml_columns);
    for (size_t i = 0; i < buf->mepml_alt_notes.len; i++) mepml_alt_note_free(&buf->mepml_alt_notes.items[i]);
    array_free(&buf->mepml_alt_notes);
    org_card_color_free(&buf->mepml_page_bg);
    buf->mepml_tabs_sig = 0;
    mepml_synced_free(&buf->mepml_include_synced);
}

void editor_mepml_render_buffer_copy(BufferCore *dst, const BufferCore *src) {
    for (size_t i = 0; i < sizeof kMepmlRowMaps / sizeof kMepmlRowMaps[0]; i++) {
        IntMap *d = mepml_row_map_at(dst, i);
        memset(d, 0, sizeof *d);
        editor_org_row_map_copy(d, mepml_row_map_at((BufferCore *)(uintptr_t)src, i), kMepmlRowMaps[i].entry_size,
                                kMepmlRowMaps[i].free_entry, kMepmlRowMaps[i].copy_entry);
    }
    memset(&dst->mepml_columns, 0, sizeof dst->mepml_columns);
    for (size_t i = 0; i < src->mepml_columns.len; i++) {
        MepmlColumnsBlock b;
        mepml_columns_block_init(&b);
        mepml_columns_block_copy(&b, &src->mepml_columns.items[i]);
        array_push(&dst->mepml_columns, b);
    }
    memset(&dst->mepml_alt_notes, 0, sizeof dst->mepml_alt_notes);
    for (size_t i = 0; i < src->mepml_alt_notes.len; i++) {
        MepmlAltNote n;
        mepml_alt_note_init(&n);
        mepml_alt_note_copy(&n, &src->mepml_alt_notes.items[i]);
        array_push(&dst->mepml_alt_notes, n);
    }
    org_card_color_init(&dst->mepml_page_bg);
    org_card_color_copy(&dst->mepml_page_bg, &src->mepml_page_bg);
    memset(&dst->mepml_include_synced, 0, sizeof dst->mepml_include_synced);
    editor_mepml_synced_copy(&dst->mepml_include_synced, &src->mepml_include_synced);
}

void editor_mepml_conceal_add(BufferCore *buf, int row, int col_start, int col_end, int cols) {
    MepmlConcealEntry *e =
        editor_org_row_map_put(&buf->mepml_row_conceal, row, sizeof(MepmlConcealEntry), mepml_conceal_entry_init, NULL);
    array_push(&e->value, ((MepmlConcealRun){col_start, col_end, cols}));
}

static int mepml_conceal_run_cmp(const void *a, const void *b) {
    const MepmlConcealRun *x = a, *y = b;
    if (x->col_start != y->col_start) return x->col_start < y->col_start ? -1 : 1;
    if (x->col_end != y->col_end) return x->col_end < y->col_end ? -1 : 1;
    if (x->cols != y->cols) return x->cols < y->cols ? -1 : 1;
    return 0;
}

static void mepml_conceal_sort_list(MepmlConcealRunList *l) {
    if (l->len > 1) qsort(l->items, l->len, sizeof *l->items, mepml_conceal_run_cmp);
}

void editor_mepml_conceal_sort_all(BufferCore *buf) {
    for (size_t i = 0; i < intmap_len(&buf->mepml_row_conceal); i++)
        mepml_conceal_sort_list(&((MepmlConcealEntry *)intmap_value_at(&buf->mepml_row_conceal, i))->value);
}

void editor_mepml_conceal_sort_row(BufferCore *buf, int row) {
    MepmlConcealEntry *e = editor_org_row_map_get(&buf->mepml_row_conceal, row);
    if (e) mepml_conceal_sort_list(&e->value);
}

void editor_mepml_alt_note_add(BufferCore *buf, int first, int last, int alt_first, int alt_last, StrView text,
                               int col_first, int col_last) {
    MepmlAltNote n;
    mepml_alt_note_init(&n);
    n.first = first;
    n.last = last;
    n.alt_first = alt_first;
    n.alt_last = alt_last;
    str_set(&n.text, text);
    n.col_first = col_first;
    n.col_last = col_last;
    array_push(&buf->mepml_alt_notes, n);
}

// --- The parse cache (editor_mepml.h) ----------------------------------------

static void mepml_reads_free(EditorMepmlReads *reads) {
    for (size_t i = 0; i < reads->len; i++) str_free(&reads->items[i].path);
    array_free(reads);
}

static void mepml_parse_entry_styles_free(EditorMepmlParse *e);

static void mepml_parse_entry_free(EditorMepmlParse *e) {
    mepml_parse_entry_styles_free(e);
    str_free(&e->file);
    strlist_free(&e->lines);
    mepml_reads_free(&e->reads);
    mepml_document_free(&e->doc);
    mepml_spans_free(&e->spans);
    mepml_element_paths_free(&e->paths);
    free(e->block_nodes.items);
    free(e);
}

static EditorMepmlParse *mepml_parse_entry_new(void) {
    EditorMepmlParse *e = xcalloc(1, sizeof *e);
    mepml_document_init(&e->doc);
    mepml_element_paths_init(&e->paths);
    return e;
}

typedef struct EditorMepmlAsyncResult {
    StrList lines;
    Str file;
    MepmlDocument plain;
    MepmlSpans plain_spans;
    MepmlElementPaths plain_paths;
    MepmlInts plain_nodes;
    bool has_imports;
    MepmlDocument imports;
    MepmlSpans imports_spans;
    MepmlElementPaths imports_paths;
    MepmlInts imports_nodes;
    EditorMepmlReads reads;
} EditorMepmlAsyncResult;

typedef struct EditorMepmlAsync {
    bool running;
    MepJob *job;
    EditorMepmlAsyncResult *result;  // the job's ctx
} EditorMepmlAsync;

static void mepml_async_result_free(void *ctx) {
    EditorMepmlAsyncResult *r = ctx;
    strlist_free(&r->lines);
    str_free(&r->file);
    mepml_document_free(&r->plain);
    mepml_spans_free(&r->plain_spans);
    mepml_element_paths_free(&r->plain_paths);
    free(r->plain_nodes.items);
    mepml_document_free(&r->imports);
    mepml_spans_free(&r->imports_spans);
    mepml_element_paths_free(&r->imports_paths);
    free(r->imports_nodes.items);
    mepml_reads_free(&r->reads);
    free(r);
}

static void mepml_async_result_init(EditorMepmlAsyncResult *r) {
    memset(r, 0, sizeof *r);
    mepml_document_init(&r->plain);
    mepml_element_paths_init(&r->plain_paths);
    mepml_document_init(&r->imports);
    mepml_element_paths_init(&r->imports_paths);
}

// Empties `r`, freeing what it held on a thread of its own: a large document
// is some hundred thousand allocations, milliseconds of a frame.
static void mepml_async_result_discard(EditorMepmlAsyncResult *r) {
    EditorMepmlAsyncResult *old = xmalloc(sizeof *old);
    *old = *r;
    mepml_async_result_init(r);
    Thread thread;
    if (thread_start(&thread, mepml_async_result_free, old)) thread_detach(&thread);
    else mepml_async_result_free(old);
}

static IntMap *mepml_parse_map(EditorMepmlStyles *s, bool with_imports) {
    IntMap *m = &s->parse[with_imports ? 1 : 0];
    if (m->core.value_size == 0) intmap_init(m, sizeof(EditorMepmlParse *));
    return m;
}

// The entry for `buffer_id`, created (empty, invalid) when missing.
static EditorMepmlParse *mepml_parse_slot(EditorMepmlStyles *s, int buffer_id, bool with_imports) {
    bool added = false;
    EditorMepmlParse **slot = intmap_put(mepml_parse_map(s, with_imports), (uint64_t)(int64_t)buffer_id, &added);
    if (added) *slot = mepml_parse_entry_new();
    return *slot;
}

static void editor_mepml_parse_cache_free(EditorMepmlStyles *s) {
    for (size_t i = 0; i < intmap_len(&s->async); i++) {
        EditorMepmlAsync *a = *(EditorMepmlAsync **)intmap_value_at(&s->async, i);
        if (a->job) job_free(a->job);  // (frees a->result; waits for a running parse)
        free(a);
    }
    if (s->async.core.value_size) intmap_free(&s->async);
    for (int k = 0; k < 2; k++) {
        for (size_t i = 0; i < intmap_len(&s->parse[k]); i++)
            mepml_parse_entry_free(*(EditorMepmlParse **)intmap_value_at(&s->parse[k], i));
        if (s->parse[k].core.value_size) intmap_free(&s->parse[k]);
    }
}

MEP_TLS_DEFINE(static, size_t, mepml_lines_differed)
#ifdef __TINYC__
#define MEPML_LINES_DIFFERED (*mepml_lines_differed_slot())
#else
#define MEPML_LINES_DIFFERED mepml_lines_differed
#endif

static bool mepml_lines_equal(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    // While a parse of the edited text is pending this is asked many times a
    // frame, and the row that differed last time still does.
    size_t *differed = &MEPML_LINES_DIFFERED;
    if (*differed < a->len && !sv_eq(str_view(&a->items[*differed]), str_view(&b->items[*differed]))) return false;
    for (size_t i = 0; i < a->len; i++) {
        if (sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) continue;
        *differed = i;
        return false;
    }
    return true;
}

static void mepml_lines_copy(StrList *dst, const StrList *src) {
    StrList fresh = STRLIST_INIT;
    for (size_t i = 0; i < src->len; i++) strlist_push(&fresh, str_view(&src->items[i]));
    strlist_free(dst);
    *dst = fresh;
}

// The lines as views, for the parser.
static StrView *mepml_line_views(const StrList *lines) {
    StrView *v = xmalloc(xmul(lines->len ? lines->len : 1, sizeof *v));
    for (size_t i = 0; i < lines->len; i++) v[i] = str_view(&lines->items[i]);
    return v;
}

static int64_t mepml_file_mtime(StrView path) {
    Str name = STR_INIT;
    str_set(&name, path);
    int64_t ns = 0;
    const bool ok = fs_mtime_ns(name.ptr, &ns);
    str_free(&name);
    return ok ? ns : -1;
}

// An \import's (or include='s) file as lines, the way std::getline reads
// them (a final newline ends the last line rather than starting another;
// a line's trailing '\r' dropped), noting it with its mtime in `ctx`'s
// reads (once per file). A directory reads as no lines, as an ifstream
// opened on one does.
static bool mepml_read_import(void *ctx, StrView path, StrList *lines) {
    EditorMepmlReads *reads = ctx;
    if (reads) {
        bool seen = false;
        for (size_t i = 0; i < reads->len && !seen; i++) seen = sv_eq(str_view(&reads->items[i].path), path);
        if (!seen) {
            EditorMepmlRead r = {STR_INIT, mepml_file_mtime(path)};
            str_set(&r.path, path);
            array_push(reads, r);
        }
    }
    Str name = STR_INIT, text = STR_INIT;
    str_set(&name, path);
    bool ok = fs_read_file(name.ptr, &text);
    if (!ok && fs_is_dir(name.ptr)) ok = true;
    if (ok) {
        StrView rest = str_view(&text);
        while (rest.len) {
            const char *nl = memchr(rest.ptr, '\n', rest.len);
            StrView line = nl ? sv_make(rest.ptr, (size_t)(nl - rest.ptr)) : rest;
            if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
            strlist_push(lines, line);
            if (!nl) break;
            rest = sv_make(nl + 1, rest.len - (size_t)(nl - rest.ptr) - 1);
        }
    }
    str_free(&text);
    str_free(&name);
    return ok;
}

bool editor_mepml_read_file_lines(void *ctx, StrView path, StrList *lines) { return mepml_read_import(ctx, path, lines); }

// The buffer's file as an absolute path (std::filesystem::absolute's: the
// working directory joined on, nothing normalised); "" stays "".
void editor_mepml_absolute_file(StrView filename, Str *out) {
    str_clear(out);
    if (filename.len == 0 || filename.ptr[0] == '/') {
        str_set(out, filename);
        return;
    }
#ifdef _WIN32
    Str name = STR_INIT;
    str_set(&name, filename);
    if (!fs_windows_full_path(name.ptr, out)) str_clear(out);
    str_free(&name);
#else
    Str cwd = STR_INIT;
    if (fs_cwd(&cwd)) {
        str_set(out, str_view(&cwd));
        if (out->len == 0 || out->ptr[out->len - 1] != '/') str_push(out, '/');
        str_append(out, filename);
    }
    str_free(&cwd);
#endif
}

static void mepml_parse_entry_reset_spans(EditorMepmlParse *e) {
    e->spans_valid = false;
    mepml_spans_free(&e->spans);
}

EditorMepmlParse *editor_mepml_parse_validate(EditorState *editor, int buffer_id, const BufferCore *buf,
                                              bool with_imports) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    EditorMepmlParse *plain = mepml_parse_slot(s, buffer_id, false);
    if (!(plain->valid && mepml_lines_equal(&plain->lines, &buf->lines))) {
        StrView *v = mepml_line_views(&buf->lines);
        MepmlDocument doc;
        mepml_document_init(&doc);
        mepml_parse(v, buf->lines.len, false, &doc);
        free(v);
        mepml_document_free(&plain->doc);
        plain->doc = doc;
        mepml_lines_copy(&plain->lines, &buf->lines);
        plain->valid = true;
        mepml_parse_entry_reset_spans(plain);
        // (An \import, or a code block whose code is a file's.)
        plain->has_imports = mepml_uses_files(&plain->doc);
        plain->generation = ++s->parse_generation;
    }
    if (!with_imports || !plain->has_imports) return plain;

    Str file = STR_INIT;
    editor_mepml_absolute_file(str_view(&buf->filename), &file);
    EditorMepmlParse *c = mepml_parse_slot(s, buffer_id, true);
    if (c->valid && sv_eq(str_view(&c->file), str_view(&file)) && mepml_lines_equal(&c->lines, &buf->lines)) {
        bool fresh = true;
        for (size_t i = 0; i < c->reads.len && fresh; i++)
            fresh = mepml_file_mtime(str_view(&c->reads.items[i].path)) == c->reads.items[i].mtime;
        if (fresh) {
            str_free(&file);
            return c;
        }
    }
    mepml_reads_free(&c->reads);
    StrView *v = mepml_line_views(&buf->lines);
    const MepmlReader reader = {mepml_read_import, &c->reads};
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse_with_imports(str_view(&file), v, buf->lines.len, &reader, &doc);
    free(v);
    mepml_document_free(&c->doc);
    c->doc = doc;
    str_free(&c->file);
    c->file = file;
    mepml_lines_copy(&c->lines, &buf->lines);
    c->valid = true;
    mepml_parse_entry_reset_spans(c);
    c->generation = ++s->parse_generation;
    return c;
}

EditorMepmlParse *editor_mepml_parse_entry(EditorState *editor, int buffer_id, const BufferCore *buf, bool with_imports) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    const int k = with_imports ? 1 : 0;
    if (!editor_mepml_memo_use(editor, buffer_id)) return editor_mepml_parse_validate(editor, buffer_id, buf, with_imports);
    if (s->memo_entry[k]) {
        EditorMepmlParse **slot = intmap_get(mepml_parse_map(s, s->memo_entry[k] == 2), (uint64_t)(int64_t)buffer_id);
        if (slot) return *slot;
    }
    EditorMepmlParse *found = editor_mepml_parse_validate(editor, buffer_id, buf, with_imports);
    s->memo_entry[k] = (signed char)(found == mepml_parse_slot(s, buffer_id, false) ? 1 : 2);
    return found;
}

void editor_mepml_parse_spans(EditorState *editor, EditorMepmlParse *e, const MepmlHighlightContext *context) {
    if (e->spans_valid) return;
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    mepml_element_paths_free(&e->paths);
    mepml_element_paths_init(&e->paths);
    mepml_spans_free(&e->spans);
    mepml_highlight(&e->doc, &e->paths, &e->block_nodes, context, &e->spans);
    e->spans_valid = true;
    e->spans_generation = ++s->parse_generation;
}

// Buffers shorter than this parse in place when asked (a few hundred
// microseconds); only above it is the parse worth a thread and a frame's delay.
enum { kMepmlAsyncParseMinLines = 2000 };

// The worker half of the background parse: everything from the snapshot
// in `ctx` (an EditorMepmlAsyncResult) into it. Parse, highlight and the
// import parse keep no shared mutable state, so the snapshot is all it needs.
static int mepml_async_parse_run(void *ctx, MepJob *job) {
    (void)job;
    EditorMepmlAsyncResult *r = ctx;
    StrView *v = mepml_line_views(&r->lines);
    mepml_parse(v, r->lines.len, false, &r->plain);
    r->has_imports = mepml_uses_files(&r->plain);
    mepml_highlight(&r->plain, &r->plain_paths, &r->plain_nodes, NULL, &r->plain_spans);
    if (r->has_imports) {
        const MepmlReader reader = {mepml_read_import, &r->reads};
        mepml_parse_with_imports(str_view(&r->file), v, r->lines.len, &reader, &r->imports);
        mepml_highlight(&r->imports, &r->imports_paths, &r->imports_nodes, NULL, &r->imports_spans);
    }
    free(v);
    return 0;
}

// Exchanges a finished parse's document, spans, tree and block nodes with `e`'s old ones.
static void mepml_parse_install(EditorMepmlStyles *s, EditorMepmlParse *e, MepmlDocument *doc, MepmlSpans *spans,
                                MepmlElementPaths *paths, MepmlInts *nodes) {
    const MepmlDocument old_doc = e->doc;
    const MepmlSpans old_spans = e->spans;
    const MepmlElementPaths old_paths = e->paths;
    const MepmlInts old_nodes = e->block_nodes;
    e->doc = *doc;
    e->spans = *spans;
    e->paths = *paths;
    e->block_nodes = *nodes;
    *doc = old_doc;
    *spans = old_spans;
    *paths = old_paths;
    *nodes = old_nodes;
    e->spans_valid = true;
    e->valid = true;
    e->generation = ++s->parse_generation;
    e->spans_generation = ++s->parse_generation;
}

bool editor_mepml_parse_ready(EditorState *editor, int buffer_id, const BufferCore *buf) {
    if (buf->lines.len < kMepmlAsyncParseMinLines) return true;
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    EditorMepmlParse *plain = mepml_parse_slot(s, buffer_id, false);
    bool fresh = plain->valid && mepml_lines_equal(&plain->lines, &buf->lines);
    if (fresh && plain->has_imports) {
        const EditorMepmlParse *imp = mepml_parse_slot(s, buffer_id, true);
        fresh = imp->valid && mepml_lines_equal(&imp->lines, &buf->lines);
    }
    if (fresh) return true;

    if (s->async.core.value_size == 0) intmap_init(&s->async, sizeof(EditorMepmlAsync *));
    bool added = false;
    EditorMepmlAsync **slot = intmap_put(&s->async, (uint64_t)(int64_t)buffer_id, &added);
    if (added) *slot = xcalloc(1, sizeof **slot);
    EditorMepmlAsync *a = *slot;
    if (a->running && (job_finished(a->job) || job_spawn_failed(a->job))) {
        // (No worker thread could start: the parse runs here instead.)
        if (!job_finished(a->job)) mepml_async_parse_run(a->result, a->job);
        EditorMepmlAsyncResult *r = a->result;
        a->running = false;
        if (mepml_lines_equal(&r->lines, &buf->lines)) {
            mepml_parse_install(s, plain, &r->plain, &r->plain_spans, &r->plain_paths, &r->plain_nodes);
            plain->has_imports = r->has_imports;
            if (r->has_imports) {
                EditorMepmlParse *imp = mepml_parse_slot(s, buffer_id, true);
                mepml_parse_install(s, imp, &r->imports, &r->imports_spans, &r->imports_paths, &r->imports_nodes);
                mepml_lines_copy(&imp->lines, &r->lines);
                str_set(&imp->file, str_view(&r->file));
                mepml_reads_free(&imp->reads);
                imp->reads = r->reads;
                memset(&r->reads, 0, sizeof r->reads);
            }
            const StrList old_lines = plain->lines;
            plain->lines = r->lines;
            r->lines = old_lines;
            mepml_async_result_discard(r);
            job_free(a->job);  // (frees the result)
            a->job = NULL;
            a->result = NULL;
            return true;
        }
        mepml_async_result_discard(r);
        job_free(a->job);
        a->job = NULL;
        a->result = NULL;
    }
    if (!a->running) {
        EditorMepmlAsyncResult *r = xmalloc(sizeof *r);
        mepml_async_result_init(r);
        mepml_lines_copy(&r->lines, &buf->lines);
        editor_mepml_absolute_file(str_view(&buf->filename), &r->file);
        a->result = r;
        a->job = job_spawn_task((JobTask){mepml_async_parse_run, NULL, mepml_async_result_free, r});
        a->running = true;
    }
    return false;
}

// --- Table grids ------------------------------------------------------------------

void org_table_grid_init(OrgTableGrid *g) {
    memset(g, 0, sizeof *g);
    g->header_end_row = -1;
    org_card_look_init(&g->look);
    org_card_color_init(&g->rule);
}

void org_table_grid_free(OrgTableGrid *g) {
    free(g->rule_cols.items);
    free(g->sep_rows.items);
    free(g->raw_rows.items);
    org_card_look_free(&g->look);
    org_card_color_free(&g->rule);
    org_table_grid_init(g);
}

static void mepml_ints_assign(MepmlInts *dst, const MepmlInts *src) {
    dst->len = 0;
    array_reserve(dst, src->len);
    if (src->len) memcpy(dst->items, src->items, src->len * sizeof *src->items);
    dst->len = src->len;
}

void org_table_grid_copy(OrgTableGrid *dst, const OrgTableGrid *src) {
    if (dst == src) return;
    dst->start_row = src->start_row;
    dst->end_row = src->end_row;
    dst->indent = src->indent;
    dst->width = src->width;
    dst->header_end_row = src->header_end_row;
    mepml_ints_assign(&dst->rule_cols, &src->rule_cols);
    mepml_ints_assign(&dst->sep_rows, &src->sep_rows);
    mepml_ints_assign(&dst->raw_rows, &src->raw_rows);
    org_card_look_copy(&dst->look, &src->look);
    org_card_color_copy(&dst->rule, &src->rule);
}

void org_table_grid_move(OrgTableGrid *dst, OrgTableGrid *src) {
    if (dst == src) return;
    org_table_grid_free(dst);
    *dst = *src;
    org_table_grid_init(src);
}

void org_table_grid_list_free(OrgTableGridList *l) {
    for (size_t i = 0; i < l->len; i++) org_table_grid_free(&l->items[i]);
    array_free(l);
}

// --- Scan state ---------------------------------------------------------------------

EditorMepmlScanState *editor_mepml_scan_state(EditorState *editor, int buffer_id) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (!s->scan_state.core.value_size) intmap_init(&s->scan_state, sizeof(EditorMepmlScanState *));
    bool added = false;
    EditorMepmlScanState **slot = intmap_put(&s->scan_state, (uint64_t)(int64_t)buffer_id, &added);
    if (added) {
        *slot = xcalloc(1, sizeof **slot);
        (*slot)->ns = -1;
        (*slot)->cur_row = -1;
    }
    return *slot;
}

const EditorMepmlScanState *editor_mepml_scan_state_find(const EditorState *editor, int buffer_id) {
    const EditorMepmlStyles *s = editor->mepml_styles_;
    if (!s || !s->scan_state.core.value_size) return NULL;
    EditorMepmlScanState **slot = intmap_get(&s->scan_state, (uint64_t)(int64_t)buffer_id);
    return slot ? *slot : NULL;
}

void editor_mepml_scan_states_invalidate(EditorState *editor) {
    EditorMepmlStyles *s = editor->mepml_styles_;
    if (!s || !s->scan_state.core.value_size) return;
    for (size_t i = 0; i < intmap_len(&s->scan_state); i++)
        (*(EditorMepmlScanState **)intmap_value_at(&s->scan_state, i))->valid = false;
}

// --- Node styles ------------------------------------------------------------------

static void mepml_part_styles_clear(StrMap *m) {
    if (!m->core.value_size) {
        strmap_init(m, sizeof(MepmlComputed *));
        return;
    }
    for (size_t i = 0; i < strmap_len(m); i++) {
        MepmlComputed *st = *(MepmlComputed **)strmap_value_at(m, i);
        mepml_computed_free(st);
        free(st);
    }
    strmap_clear(m);
}

static void mepml_colors_free(EditorMepmlColors *l) {
    for (size_t i = 0; i < l->len; i++) mepml_color_free(&l->items[i]);
    array_free(l);
}

static void mepml_parse_entry_styles_free(EditorMepmlParse *e) {
    str_free(&e->styles_signature);
    mepml_computed_list_free(&e->styles_rendered);
    mepml_computed_list_free(&e->styles_source);
    mepml_colors_free(&e->inline_bg);
    if (e->part_styles.core.value_size) {
        mepml_part_styles_clear(&e->part_styles);
        strmap_free(&e->part_styles);
    }
}

// A cascade over the current buffer's sheets for its media (with "source"
// added when `source`).
static void mepml_node_cascade(EditorState *editor, bool source, MepmlCascade *cascade) {
    mepml_cascade_init(cascade);
    EditorMepmlSheetList sheets = {NULL, 0, 0};
    editor_mepml_sheets(editor, &sheets, NULL);
    for (size_t i = 0; i < sheets.len; i++) mepml_cascade_add_sheet(cascade, sheets.items[i]);
    editor_mepml_sheet_list_free(&sheets);
    if (editor_mepml_presenting(editor)) {
        strlist_push(&cascade->media, SV_LIT("present"));
        strlist_push(&cascade->media, SV_LIT("slides"));
    } else {
        strlist_push(&cascade->media, SV_LIT("editor"));
    }
    strlist_push(&cascade->media, SV_LIT("screen"));
    if (source) strlist_push(&cascade->media, SV_LIT("source"));
}

// Notes the non-ASCII codepoints of `text` (UTF-8 as the renderer decodes
// it: a lead byte's length, a truncated tail skipped).
static void mepml_note_glyphs(EditorMepmlStyles *s, StrView t) {
    if (!s->glyphs.core.value_size) intmap_init(&s->glyphs, sizeof(bool));
    for (size_t i = 0; i < t.len;) {
        const unsigned char b = (unsigned char)t.ptr[i];
        const size_t len = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
        if (len > 1 && i + len <= t.len) {
            int cp = b & (0xFF >> (len + 1));
            for (size_t k = 1; k < len; ++k) cp = (int)(((unsigned)cp << 6) | ((unsigned char)t.ptr[i + k] & 0x3Fu));
            bool added = false;
            *(bool *)intmap_put(&s->glyphs, (uint64_t)(int64_t)cp, &added) = true;
            if (added) s->glyph_generation++;
        }
        i += len;
    }
}

EditorMepmlParse *editor_mepml_current_spans(EditorState *editor, bool with_imports) {
    EditorMepmlParse *e = editor_mepml_parse_entry(editor, editor_mepml_host_current_buffer(editor),
                                                   editor_mepml_host_current_core(editor), with_imports);
    if (!e->spans_valid) {
        MepmlHighlightContext ctx;
        ctx.title_page = false;
        mepml_element_init(&ctx.container);
        const bool page = editor_mepml_present_context(editor, &ctx);
        editor_mepml_parse_spans(editor, e, page ? &ctx : NULL);
        mepml_element_free(&ctx.container);
    }
    return e;
}

EditorMepmlParse *editor_mepml_current_styles(EditorState *editor, bool with_imports) {
    EditorMepmlParse *e = editor_mepml_current_spans(editor, with_imports);
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    Str signature = STR_INIT;
    EditorMepmlSheetList sheets = {NULL, 0, 0};
    editor_mepml_sheets(editor, &sheets, &signature);
    editor_mepml_sheet_list_free(&sheets);
    if (e->styles_spans_generation == e->spans_generation && e->styles_spans_generation != 0 &&
        sv_eq(str_view(&signature), str_view(&e->styles_signature))) {
        str_free(&signature);
        return e;
    }
    MepmlCascade cascade;
    mepml_node_cascade(editor, false, &cascade);
    mepml_computed_list_free(&e->styles_rendered);
    mepml_cascade_compute_all(&cascade, &e->paths, &e->styles_rendered);
    strlist_push(&cascade.media, SV_LIT("source"));
    mepml_computed_list_free(&e->styles_source);
    mepml_cascade_compute_all(&cascade, &e->paths, &e->styles_source);
    mepml_cascade_free(&cascade);
    // The background behind a node's text: its own, else the nearest
    // inline ancestor's (a block's background is its box's, not its text's).
    const size_t n = e->paths.nodes.len;
    mepml_colors_free(&e->inline_bg);
    array_reserve(&e->inline_bg, n);
    for (size_t i = 0; i < n; i++) {
        MepmlColor none;
        mepml_color_init(&none);
        array_push(&e->inline_bg, none);
    }
    for (size_t i = 0; i < n; i++) {
        const MepmlElementNode *node = &e->paths.nodes.items[i];
        if (mepml_is_block_element(str_view(&node->element.name)) && node->element.part.len == 0) continue;
        const MepmlColor *bg = &e->styles_rendered.items[i].background;
        if (bg->kind != MEPML_COLOR_NONE) {
            mepml_color_copy(&e->inline_bg.items[i], bg);
        } else if (node->parent >= 0) {
            mepml_color_copy(&e->inline_bg.items[i], &e->inline_bg.items[(size_t)node->parent]);
        }
    }
    e->styles_spans_generation = e->spans_generation;
    e->styles_generation = ++s->parse_generation;
    str_free(&e->styles_signature);
    e->styles_signature = signature;
    mepml_part_styles_clear(&e->part_styles);
    // The characters the sheets' generated text uses.
    for (int k = 0; k < 2; k++) {
        const MepmlComputedList *set = k == 0 ? &e->styles_rendered : &e->styles_source;
        for (size_t i = 0; i < set->len; i++)
            if (set->items[i].has_content) mepml_note_glyphs(s, str_view(&set->items[i].content));
    }
    return e;
}

static const MepmlComputed *editor_mepml_none_style(void) {
    static MepmlComputed none;
    static bool made = false;
    if (!made) {
        mepml_computed_init(&none);
        made = true;
    }
    return &none;
}

const MepmlComputed *editor_mepml_chain_style(EditorState *editor, int node, const MepmlElement *chain, size_t n) {
    EditorMepmlParse *e = editor_mepml_current_styles(editor, true);
    if (node < 0 || (size_t)node >= e->paths.nodes.len) return editor_mepml_none_style();
    if (n == 0) return &e->styles_rendered.items[node];
    Str key = STR_INIT;
    str_appendf(&key, "%d|", node);
    ChainKey(chain, n, SV_LIT(""), &key);
    MepmlComputed **found = strmap_get(&e->part_styles, str_view(&key));
    if (found) {
        str_free(&key);
        return *found;
    }
    MepmlCascade cascade;
    mepml_node_cascade(editor, false, &cascade);
    MepmlElementPtrs path = {NULL, 0, 0};
    mepml_element_paths_path(&e->paths, node, &path);
    MepmlComputed st;
    mepml_computed_init(&st);
    mepml_computed_copy(&st, &e->styles_rendered.items[node]);
    for (size_t i = 0; i < n; i++) {
        array_push(&path, &chain[i]);
        MepmlComputed next;
        mepml_cascade_compute(&cascade, path.items, path.len, &st, &next);
        mepml_computed_free(&st);
        st = next;
    }
    free(path.items);
    mepml_cascade_free(&cascade);
    MepmlComputed *boxed = xmalloc(sizeof *boxed);
    *boxed = st;
    *(MepmlComputed **)strmap_put(&e->part_styles, str_view(&key), NULL) = boxed;
    str_free(&key);
    return boxed;
}

const MepmlComputed *editor_mepml_part_style(EditorState *editor, int node, StrView part) {
    EditorMepmlParse *e = editor_mepml_current_spans(editor, true);
    if (node < 0 || (size_t)node >= e->paths.nodes.len) return editor_mepml_none_style();
    MepmlElement p;
    mepml_element_part(&e->paths.nodes.items[node].element, part, &p);
    const MepmlComputed *st = editor_mepml_chain_style(editor, node, &p, 1);
    mepml_element_free(&p);
    return st;
}

void editor_mepml_state_style(EditorState *editor, int node, StrView state, MepmlComputed *out) {
    EditorMepmlParse *e = editor_mepml_current_styles(editor, true);
    mepml_computed_free(out);
    mepml_computed_init(out);
    if (node < 0 || (size_t)node >= e->paths.nodes.len) return;
    MepmlCascade cascade;
    mepml_node_cascade(editor, false, &cascade);
    MepmlElementPtrs path = {NULL, 0, 0};
    mepml_element_paths_path(&e->paths, node, &path);
    MepmlElement in_state;
    mepml_element_init(&in_state);
    mepml_element_copy(&in_state, &e->paths.nodes.items[node].element);
    mepml_element_with(&in_state, state, SV_LIT(""));
    path.items[path.len - 1] = &in_state;
    const int parent = e->paths.nodes.items[node].parent;
    mepml_computed_free(out);
    mepml_cascade_compute(&cascade, path.items, path.len,
                          parent >= 0 ? &e->styles_rendered.items[parent] : editor_mepml_none_style(), out);
    mepml_element_free(&in_state);
    free(path.items);
    mepml_cascade_free(&cascade);
}

bool editor_mepml_has_glyph(const EditorState *editor, int cp) {
    const EditorMepmlStyles *s = editor->mepml_styles_;
    return s && s->glyphs.core.value_size && intmap_has(&s->glyphs, (uint64_t)(int64_t)cp);
}

static int mepml_int_cmp(const void *a, const void *b) {
    const int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

void editor_mepml_glyphs(const EditorState *editor, MepmlInts *out) {
    out->len = 0;
    const EditorMepmlStyles *s = editor->mepml_styles_;
    if (!s || !s->glyphs.core.value_size) return;
    for (size_t i = 0; i < intmap_len(&s->glyphs); i++) array_push(out, (int)(int64_t)intmap_key_at(&s->glyphs, i));
    if (out->len > 1) qsort(out->items, out->len, sizeof *out->items, mepml_int_cmp);
}
