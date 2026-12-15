#include "editor.h"
#include "editor_mepml.h"
#include "base/mem.h"
#include "base/thread.h"
#include "editor_org_render.h"
#include "ui_state.h"

bool ed_mepml_tab_step(EditorState *e, bool down) {
    return editor_mepml_tab_step(e, down);
}

void ed_refresh_doc_sheets(EditorState *e) {
    editor_mepml_refresh_doc_sheets(e);
}

int ed_heading_extra_slots_for_level(int level) {
    return editor_heading_extra_slots_for_level(level);
}

int ed_row_top_pad_slots(EditorState *e, const BufferCore *buf, int row, int text_cols) {
    return editor_row_top_pad_slots(e, buf, row, text_cols);
}

int ed_row_headroom_slots(EditorState *e, const BufferCore *buf, int row, int text_cols) {
    return editor_row_headroom_slots(e, buf, row, text_cols);
}

int ed_row_line_pitch_slots(EditorState *e, const BufferCore *buf, int row) {
    return editor_row_line_pitch_slots(e, buf, row);
}

float ed_inline_math_top_offset(EditorState *e, const OrgLatexInlineSpan *span) {
    return editor_row_inline_math_top(e, span);
}

void ed_mepml_scan(EditorState *e, int ns, bool own_diagnostics) {
    editor_mepml_scan(e, ns, own_diagnostics);
}

bool ed_mepml_terminal_stop(EditorState *e, int run_id) {
    return editor_mepml_run_stop(e, run_id);
}

int ed_mepml_terminal_run_at(EditorState *e, int row) {
    return editor_mepml_run_at_row(e, ed_current_buffer_id(e), row);
}

bool ed_mepml_terminal_focus(EditorState *e, int run_id) {
    return editor_mepml_run_focus(e, run_id);
}

void ed_mepml_present_stop(EditorState *e) {
    editor_mepml_present_stop(e);
}

void ed_mepml_present_goto(EditorState *e, int page) {
    editor_mepml_present_goto(e, page);
}

void ed_mepml_present_set_fullscreen(EditorState *e, bool on) {
    editor_mepml_present_set_fullscreen(e, on);
}

void ed_mepml_present_set_caret(EditorState *e, bool on) {
    editor_mepml_present_set_caret(e, on);
}

bool ed_mepml_present_scroll(EditorState *e, int slots) {
    return editor_mepml_present_scroll(e, slots);
}

void ed_mepml_present_rebuild(EditorState *e) {
    editor_mepml_present_rebuild(e);
}

bool ed_handle_mepml_present_input(EditorState *e) {
    return editor_mepml_present_handle_input(e);
}

void ed_mepml_present_tick(EditorState *e) {
    editor_mepml_present_tick(e);
}

bool ed_mepml_present_run_blocks(EditorState *e, int view_row) {
    return editor_mepml_present_run_blocks(e, view_row);
}

int ed_mepml_present_source_fence(EditorState *e, int run_id) {
    return editor_mepml_present_source_fence(e, run_id);
}

int ed_mepml_present_running_at(EditorState *e, int fence) {
    return editor_mepml_present_running_at(e, fence);
}

void ed_mepml_gui_place(EditorState *e, int run_id, const GuiEmbedRect *full, const GuiEmbedRect *clip) {
    editor_mepml_gui_place(e, run_id, *full, *clip);
}

void ed_mepml_guis_end_frame(EditorState *e) {
    editor_mepml_guis_end_frame(e);
}

void ed_mepml_guis_tick(EditorState *e) {
    editor_mepml_guis_tick(e);
}

GuiEmbedApp *ed_mepml_gui_app_of(EditorState *e, int run_id) {
    return editor_mepml_gui_app_of(e, run_id);
}

void ed_recompute_mepml_folds(EditorState *e) {
    editor_mepml_recompute_folds(e);
}

void ed_recompute_mepml_tab_folds(EditorState *e) {
    editor_mepml_recompute_tab_folds(e);
}

bool ed_mepml_select_tab(EditorState *e, int set, int tab) {
    return editor_mepml_select_tab(e, set, tab);
}

bool ed_mepml_fill_includes(EditorState *e, BufferCore *buf, StrView path) {
    return editor_mepml_fill_includes(e, buf, path);
}

bool ed_mepml_sync_includes_in(EditorState *e, int buffer_id) {
    return editor_mepml_sync_includes_in(e, buffer_id);
}

void ed_mepml_resync_includers_of(EditorState *e, int saved_buffer_id) {
    editor_mepml_resync_includers_of(e, saved_buffer_id);
}

void ed_mepml_present_outputs(EditorState *e, MepmlInts *out) {
    editor_mepml_present_outputs(e, out);
}

int ed_mepml_run_at_fence(EditorState *e, int buffer_id, int fence_row, StrView code) {
    return editor_mepml_run_at_fence(e, buffer_id, fence_row, code);
}

const MepmlFoldSummary *ed_mepml_fold_summary_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row) {
    return editor_row_fold_summary(e, buf, row, cursor_row);
}

void ed_doc_table_look(EditorState *e, OrgTableGrid *grid, StrView media) {
    editor_mepml_doc_table_look(e, media, &grid->look, &grid->rule);
}

int ed_wrap_len_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row) {
    return editor_row_wrap_len(e, buf, row, cursor_row);
}

void ed_begin_mepml_block_settings(EditorState *e, int fence_row) {
    editor_mepml_settings_begin(e, ed_org_settings_host(), fence_row);
}

void ed_mepml_settings_reload(EditorState *e) {
    editor_mepml_settings_reload(e, ed_org_settings_host());
}

void ed_mepml_settings_apply(EditorState *e, int index, StrView value) {
    editor_mepml_settings_apply(e, ed_org_settings_host(), index, value);
}

void ed_mepml_present_place_scroll(EditorState *e, Pane *pane, const BufferCore *buf, int wrap_cols, int move) {
    editor_view_present_place_scroll(e, pane, buf, wrap_cols, move);
}

Str DocStyleHl(const MepmlColor *c) {
    Str out = {0};
    editor_mepml_style_hl(c, &out);
    return out;
}

OrgCardLook ed_doc_card_look(EditorState *e, const MepmlElement *element, StrView media) {
    OrgCardLook look;
    editor_mepml_doc_card_look(e, element, media, &look);
    return look;
}

bool editor_mepml_host_filetype_is_mepml(StrView path) {
    Str ft = LspFiletype(path);
    bool match = sv_eq(str_view(&ft), SV_LIT("mepml"));
    str_free(&ft);
    return match;
}

bool ed_is_mepml_buffer(EditorState *e) {
    return editor_mepml_host_filetype_is_mepml(str_view(&ed_buf(e)->filename));
}

bool IsMarkdownFiletype(StrView ft) { return editor_filetype_is_markdown(ft); }
int MdHeadingLevel(StrView line) { return editor_md_heading_level(line); }
int MdHeadingMarkupLen(StrView line) { return editor_md_heading_markup_len(line); }

int ed_heading_level_for_row(const BufferCore *buf, int row) { return editor_row_heading_level(buf, row); }

OrgHeadingStyle ed_heading_style_for_row(const BufferCore *buf, int row) {
    OrgHeadingStyle style = {1.0f, 1};
    editor_row_heading_style(buf, row, &style.scale, &style.slots);
    return style;
}

int ed_heading_extra_slots_for_row(const BufferCore *buf, int row) {
    return ed_heading_style_for_row(buf, row).slots - 1;
}

int ed_heading_hide_len_for_row(const BufferCore *buf, int row) {
    if (row < 0 || (size_t)row >= buf->lines.len) return 0;
    StrView line = str_view(&buf->lines.items[row]);
    Str ft = LspFiletype(str_view(&buf->filename));
    int len = 0;
    if (sv_eq(str_view(&ft), SV_LIT("org"))) len = org_headline_star_hide_len(line);
    else if (ed_heading_level_for_row(buf, row) > 0) {
        if (sv_eq(str_view(&ft), SV_LIT("mepml"))) len = mepml_line_heading_markup_len(line);
        else if (IsMarkdownFiletype(str_view(&ft))) len = MdHeadingMarkupLen(line);
    }
    str_free(&ft);
    return len;
}

int ed_heading_indent_cols_for_row(const BufferCore *buf, int row) {
    if (row < 0 || (size_t)row >= buf->lines.len) return 0;
    Str ft = LspFiletype(str_view(&buf->filename));
    int cols = 0;
    if (sv_eq(str_view(&ft), SV_LIT("org"))) cols = org_headline_star_indent_cols(str_view(&buf->lines.items[row]));
    else if (sv_eq(str_view(&ft), SV_LIT("mepml")) || IsMarkdownFiletype(str_view(&ft)))
        cols = ed_heading_level_for_row(buf, row) - 1;
    str_free(&ft);
    return cols > 0 ? cols : 0;
}

StrView ed_doc_sheets_signature(EditorState *e) {
    return str_view(&editor_mepml_styles(e)->doc_styles_signature);
}

const MepmlComputed *ed_doc_sheet_style(EditorState *e, const MepmlElements *chain, StrView media) {
    return editor_mepml_doc_sheet_style(e, chain->items, chain->len, media);
}

typedef struct ColumnRows {
    EditorState *e;
    const Pane *pane;
    const BufferCore *buf;
    int wrap_cols;
} ColumnRows;

static int next_row(void *ctx, int row) {
    ColumnRows *r = ctx;
    return ed_pane_next_drawn_row(r->e, r->pane, r->buf, row);
}

static int row_slots(void *ctx, int row) {
    ColumnRows *r = ctx;
    return ed_pane_row_slots(r->e, r->pane, r->buf, row, r->wrap_cols);
}

void ed_mepml_columns_place(EditorState *e, const Pane *pane, const BufferCore *buf, int wrap_cols) {
    ColumnRows rows = {e, pane, buf, wrap_cols};
    EditorMepmlPaneRows walk = {.next_row = next_row, .row_slots = row_slots, .ctx = &rows};
    editor_mepml_columns_place(e, (BufferCore *)buf, pane->text_cols, pane->cursor.row, ed_pane_org_plain(e, pane), &walk);
}

EdIntList ed_mepml_tab_strip_lines(const MepmlTabRow *row, int cols) {
    EdIntList lines = {0};
    array_resize(&lines, row->titles.len);
    editor_mepml_tab_strip_lines(row, cols, lines.items);
    return lines;
}

EdIntPairList ed_mepml_tab_pins(const BufferCore *buf, int top_row) {
    EditorRowPairList pairs = {0};
    editor_mepml_tab_pins(buf, top_row, &pairs);
    EdIntPairList pins = {0};
    for (size_t i = 0; i < pairs.len; i++) {
        EdIntPair pair = {pairs.items[i].first, pairs.items[i].second};
        array_push(&pins, pair);
    }
    array_free(&pairs);
    return pins;
}

InlineMathPad ed_inline_math_pad_for(EditorState *e, const BufferCore *buf, int row) {
    InlineMathPad pad;
    editor_row_inline_math_pad(e, buf, row, &pad.top, &pad.bottom);
    return pad;
}

int ed_row_math_extra_slots(EditorState *e, const BufferCore *buf, int row, int sublines, int wrap_cols, int cursor_row) {
    (void)wrap_cols;
    (void)cursor_row;
    return editor_row_math_extra_slots(e, buf, row, sublines);
}

int ed_mepml_table_image_boxes(EditorState *e, const BufferCore *buf, int row, MepmlCellImageBoxList *out) {
    EditorCellImageBoxList boxes = {0};
    int slots = editor_row_table_image_boxes(e, buf, row, out ? &boxes : NULL);
    if (out) {
        out->len = 0;
        for (size_t i = 0; i < boxes.len; ++i) {
            const EditorCellImageBox *b = &boxes.items[i];
            MepmlCellImageBox box = {b->image, b->x, b->y, b->w, b->h};
            array_push(out, box);
        }
    }
    array_free(&boxes);
    return slots;
}

const MepmlVirtualBlock *ed_mepml_virtual_block_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row) {
    (void)cursor_row;
    return editor_row_virtual_block(e, buf, row);
}

bool ed_mepml_toggle_raw(EditorState *e) {
    BufferCore *buf = ed_buf(e);
    buf->mepml_raw = !buf->mepml_raw;
    return buf->mepml_raw;
}

bool ed_mepml_toggle_view(EditorState *e) {
    BufferCore *buf = ed_buf(e);
    buf->mepml_view = !buf->mepml_view;
    if (buf->mepml_view) buf->mepml_raw = false;
    return buf->mepml_view;
}

BufferCore *editor_mepml_host_buffer_at(EditorState *e, int id) {
    return id < 0 || (size_t)id >= e->buffers_.len ? NULL : ed_buffer_at(e, (size_t)id);
}

bool ed_mepml_raw(EditorState *e, int id) {
    BufferCore *buf = editor_mepml_host_buffer_at(e, id);
    return buf && buf->mepml_raw;
}

bool ed_mepml_view(EditorState *e, int id) {
    BufferCore *buf = editor_mepml_host_buffer_at(e, id);
    return buf && buf->mepml_view;
}

bool ed_mepml_is_presentation(EditorState *e, int id) {
    BufferCore *buf = editor_mepml_host_buffer_at(e, id);
    return buf && buf->mepml_presentation;
}

Str ed_mepml_current_file(EditorState *e) {
    Str file = {0};
    editor_mepml_absolute_file(str_view(&ed_buf(e)->filename), &file);
    return file;
}

// The parse entry owns the document and styles. Refresh the borrowed
// pointers together so they always describe the same generation.
MepmlParseCache *ed_mepml_cache_view(EditorState *e, const EditorMepmlParse *c) {
    bool added;
    MepmlParseCache **slot = intmap_put(&e->mepml_parse_cxx_, (uintptr_t)c, &added);
    if (added) {
        *slot = xmalloc(sizeof **slot);
        mepml_parse_cache_init(*slot);
    }
    MepmlParseCache *view = *slot;
    view->c = c;
    view->doc = &c->doc;
    view->generation = c->generation;
    view->spans_generation = c->spans_generation;
    view->spans = &c->spans;
    view->paths = &c->paths;
    view->block_nodes = &c->block_nodes;
    view->styles_generation = c->styles_generation;
    view->styles = (MepmlNodeStyles){&c->styles_rendered, &c->styles_source, &c->inline_bg};
    return view;
}

MepmlParseCache *ed_mepml_cache_entry(EditorState *e, bool with_imports) {
    return ed_mepml_cache_view(e, editor_mepml_parse_entry(e, ed_current_buffer_id(e), ed_buf(e), with_imports));
}

const MepmlDocument *ed_mepml_parse_current(EditorState *e, bool with_imports) {
    return ed_mepml_cache_entry(e, with_imports)->doc;
}

MepmlDocument ed_mepml_parse_buffer(EditorState *e, const BufferCore *buf) {
    (void)e;
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    return doc;
}

const MepmlSpans *ed_mepml_spans_current(EditorState *e, bool with_imports) {
    return &editor_mepml_current_spans(e, with_imports)->spans;
}

const MepmlInts *ed_mepml_block_nodes_current(EditorState *e, bool with_imports) {
    return &editor_mepml_current_spans(e, with_imports)->block_nodes;
}

bool ed_mepml_present_context(EditorState *e, MepmlHighlightContext *out) {
    return editor_mepml_present_context(e, out);
}

EditorMepmlSheetList ed_mepml_sheets(EditorState *e, Str *signature) {
    EditorMepmlSheetList sheets = {0};
    editor_mepml_sheets(e, &sheets, signature);
    return sheets;
}

void ed_mepml_host_sheet_sources(EditorState *e, StrList *paths, StrList *inline_texts) {
    if (editor_mepml_present_sheet_sources(e, paths, inline_texts) || !ed_is_mepml_buffer(e)) return;
    Str file = ed_mepml_current_file(e);
    const MepmlDocument *doc = ed_mepml_parse_current(e, true);
    for (size_t i = 0; i < doc->styles.len; ++i) {
        const MepmlStyleRef *ref = &doc->styles.items[i];
        Str path = {0};
        mepml_resolve_path(ref->base.len ? str_view(&ref->base) : str_view(&file), str_view(&ref->path), &path);
        array_push(paths, path);
    }
    mepml_inline_style_sheets(doc, inline_texts);
    str_free(&file);
}

bool ed_mepml_parse_ready(EditorState *e) {
    return !ed_is_mepml_buffer(e) || editor_mepml_parse_ready(e, ed_current_buffer_id(e), ed_buf(e));
}

bool ed_mepml_styles_stale(EditorState *e) {
    if (!ed_is_mepml_buffer(e)) return false;
    const EditorMepmlScanState *state = editor_mepml_scan_state_find(e, ed_current_buffer_id(e));
    if (!state || !state->valid) return false;
    int64_t now = time_monotonic_ns();
    if (now - e->mepml_sheets_checked_ < 300000000) return false;
    e->mepml_sheets_checked_ = now;
    if (!ed_mepml_parse_ready(e)) return false;
    Str signature = {0};
    EditorMepmlSheetList sheets = ed_mepml_sheets(e, &signature);
    bool stale = !sv_eq(str_view(&signature), str_view(&state->sheet_signature));
    editor_mepml_sheet_list_free(&sheets);
    str_free(&signature);
    return stale;
}

const MepmlNodeStyles *ed_mepml_styles_current(EditorState *e, bool with_imports) {
    ed_mepml_spans_current(e, with_imports);
    return &ed_mepml_cache_view(e, editor_mepml_current_styles(e, with_imports))->styles;
}

const MepmlComputed *ed_mepml_style_view(EditorState *e, const MepmlComputed *style) {
    ed_mepml_styles_current(e, true);
    return style;
}

const MepmlComputed *ed_mepml_chain_style(EditorState *e, int node, const MepmlElements *chain) {
    return editor_mepml_chain_style(e, node, chain->items, chain->len);
}

const MepmlComputed *ed_mepml_part_style(EditorState *e, int node, StrView part) {
    return editor_mepml_part_style(e, node, part);
}

MepmlComputed ed_mepml_state_style(EditorState *e, int node, const char *state) {
    MepmlComputed out;
    mepml_computed_init(&out);
    editor_mepml_state_style(e, node, sv_from_cstr(state), &out);
    return out;
}

Str ed_mepml_cycle_tab(EditorState *e, int delta) {
    Str title = {0};
    editor_mepml_cycle_tab(e, delta, &title);
    return title;
}

uint64_t ed_mepml_tabs_sig_current(EditorState *e) {
    EditorMepmlTabSets sets = {0};
    editor_mepml_tab_sets(ed_mepml_parse_current(e, false), &sets);
    uint64_t sig = editor_mepml_tabs_sig(&sets);
    editor_mepml_tab_sets_free(&sets);
    return sig;
}

OrgDocLatexFragments ed_mepml_latex_fragments(EditorState *e) {
    OrgDocLatexFragments out = {0};
    editor_mepml_latex_fragments(e, &out);
    return out;
}

OrgLiteralSpanList ed_mepml_literal_spans(EditorState *e) {
    OrgLiteralSpanList out = {0};
    editor_mepml_literal_spans(e, &out.items, &out.len);
    out.cap = out.len;
    return out;
}

const EditorTerminalSession *ed_mepml_terminal_session(EditorState *e, int run_id) {
    const EditorMepmlTermRun *run = editor_mepml_term_run(e, run_id);
    return run ? &run->sess : NULL;
}

void ed_mepml_terminals_tick(EditorState *e) {
    editor_mepml_terminals_tick(e);
    ed_mepml_guis_tick(e);
}

bool ed_mepml_gui_view_of(EditorState *e, int run_id, MepmlGuiView *out) {
    return editor_mepml_gui_view_of(e, run_id, &out->cols, &out->shown, &out->focused, &out->status);
}

void ed_mepml_replace_rows(EditorState *e, int buffer_id, int row, int row_end, const StrList *lines) {
    editor_mepml_replace_rows(e, buffer_id, row, row_end, lines);
}

bool ed_mepml_sync_includes_out(EditorState *e, int buffer_id, StrList *notes) {
    StrList discard = {0};
    bool wrote = editor_mepml_sync_includes_out(e, buffer_id, notes ? notes : &discard);
    strlist_free(&discard);
    return wrote;
}

EdStrViewList ed_mepml_lines_for_disk(EditorState *e, const BufferCore *buf) {
    (void)e;
    EditorMepmlLineViews lines = {0};
    editor_mepml_lines_for_disk(buf, &lines);
    return (EdStrViewList){lines.items, lines.len, lines.cap};
}

// Hooks used by the shared parser, layout and inclusion code.
int editor_mepml_host_current_buffer(const EditorState *e) { return ed_current_buffer_id((EditorState *)e); }
unsigned long editor_mepml_host_frame(const EditorState *e) { return ed_last_frame_stats((EditorState *)e)->frames; }
const BufferCore *editor_mepml_host_current_core(const EditorState *e) { return ed_current_buffer((EditorState *)e); }
void editor_mepml_host_doc_sheet_sources(EditorState *e, StrList *paths, StrList *texts) {
    ed_mepml_host_sheet_sources(e, paths, texts);
}
bool editor_mepml_host_is_mepml_buffer(const EditorState *e) { return ed_is_mepml_buffer((EditorState *)e); }
BufferCore *editor_mepml_host_buffer(EditorState *e) { return ed_mepml_host_buf(e); }
void editor_mepml_host_pane_cursor(const EditorState *e, int *id, int *row) {
    ed_mepml_host_pane_cursor((EditorState *)e, id, row);
}
void editor_mepml_host_set_cursor_row(EditorState *e, int row) { ed_mepml_host_set_cursor_row(e, row); }
void editor_mepml_host_clamp_cursor(EditorState *e) { ed_mepml_host_clamp_cursor(e); }
void editor_mepml_host_pane_cols(const EditorState *editor, int *pane_cols, int *buffer_cols) {
    EditorState *e = (EditorState *)editor;
    *pane_cols = ed_cur_pane(e)->text_cols;
    *buffer_cols = ed_text_cols_for_buffer(e, ed_current_buffer_id(e));
}
bool editor_mepml_host_can_measure_html(const EditorState *e) { return e->html_measure_.fn != NULL; }
int editor_mepml_host_html_measure(EditorState *e, StrView html, StrView base_dir, int cols) {
    if (!e->html_measure_.fn) return -1;
    return e->html_measure_.fn(e->html_measure_.ctx, html, base_dir, cols);
}
void editor_mepml_host_resolve_path(const EditorState *e, StrView path, Str *out) {
    Str resolved = ed_org_resolve_path((EditorState *)e, path);
    str_free(out);
    *out = resolved;
}
bool editor_mepml_host_styles_stale(EditorState *e) { return ed_mepml_styles_stale(e); }

void editor_mepml_host_layout_changed(EditorState *e, int id) {
    const OrgTableGridList *grids = editor_mepml_table_grids(e, id);
    const OrgBlockCardList *cards = editor_mepml_block_cards(e, id);
    uint64_t key = (uint64_t)id;
    bool added;
    OrgTableGridList *old_grids;
    if (grids) {
        OrgTableGridList **slot = intmap_put(&e->mepml_table_grids_, key, &added);
        if (added) *slot = xcalloc(1, sizeof **slot);
        org_table_grid_list_copy(*slot, grids);
    } else if (intmap_remove(&e->mepml_table_grids_, key, &old_grids)) {
        org_table_grid_list_free(old_grids);
        free(old_grids);
    }
    OrgBlockCardList *old_cards;
    if (cards) {
        OrgBlockCardList **slot = intmap_put(&e->mepml_block_cards_, key, &added);
        if (added) *slot = xcalloc(1, sizeof **slot);
        org_block_card_list_copy(*slot, cards);
    } else if (intmap_remove(&e->mepml_block_cards_, key, &old_cards)) {
        org_block_cards_free(old_cards);
        free(old_cards);
    }
}

void editor_mepml_host_replace_lines(EditorState *e, int id, int row, int end, const StrList *lines) {
    ed_replace_lines_at(e, id, row, end, lines);
}
void editor_mepml_host_set_line(EditorState *e, int id, int row, StrView text) { ed_set_line_at(e, id, row, text); }
void editor_mepml_host_buffer_path(const EditorState *editor, int id, Str *out) {
    EditorState *e = (EditorState *)editor;
    const BufferCore *buf = ed_buffer_at(e, (size_t)id);
    Str path = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
    str_free(out);
    *out = path;
}
void editor_mepml_host_reload_buffer(EditorState *e, int id) { ed_reload_buffer_from_disk(e, id, false); }

void editor_mepml_host_highlight_rgb(const EditorState *e, const char *name, unsigned char rgb[3]) {
    ThemeColor c = {0};
    ed_resolve_highlight((EditorState *)e, sv_from_cstr(name), &c);
    rgb[0] = c.r;
    rgb[1] = c.g;
    rgb[2] = c.b;
}
void editor_mepml_host_active_root(const EditorState *e, Str *out) {
    Str root = ed_active_root((EditorState *)e);
    str_free(out);
    *out = root;
}
void editor_mepml_host_notify(EditorState *e, StrView text, bool warn) {
    ed_notify(e, text, warn ? EDITOR_NOTIFY_WARN : EDITOR_NOTIFY_INFO);
}

GuiEmbedBackend *editor_mepml_host_gui_backend(EditorState *e, bool create) {
    if (create) ed_ensure_gui_backend(e);
    return e->gui_backend_;
}
GuiEmbedWindow *editor_mepml_host_create_web_view(EditorState *e, Str *why) {
    GuiEmbedWindow *view = gui_embed_create_web_view(editor_mepml_host_gui_backend(e, true), e->native_window_handle_,
                                                    ed_reserved_embed_chord, e, why);
    if (view) {
        GuiEmbedTheme theme = ed_browser_theme(e, false);
        gui_embed_web_view_set_theme(view, &theme);
    }
    return view;
}
void editor_mepml_host_exec_apps_tick(EditorState *e, bool allow_unowned) { ed_exec_apps_tick(e, allow_unowned); }
void editor_mepml_host_run_reserved_chord(EditorState *e, StrView key, unsigned mods) { ed_run_reserved_chord(e, key, mods); }
void editor_mepml_host_invalidate_image(StrView path) { InvalidateOrgInlineImageTexture(path); }

// Presentation view, pane navigation and application callbacks.
void editor_mepml_host_cur_pane(const EditorState *editor, EditorMepmlPaneInfo *out) {
    EditorState *e = (EditorState *)editor;
    const Pane *p = ed_cur_pane(e);
    *out = (EditorMepmlPaneInfo){ed_active_pane_id(e), p->buffer_id, p->cursor.row, p->cursor.col, p->scroll_row,
                                 p->text_cols, p->visible_lines, p->wrap_cols};
}
void editor_mepml_host_pane_set_buffer(EditorState *e, int id) { ed_cur_pane(e)->buffer_id = id; }
void editor_mepml_host_pane_set_cursor(EditorState *e, int row, int col) { ed_cur_pane(e)->cursor = (CursorPos){row, col}; }
void editor_mepml_host_pane_set_scroll_row(EditorState *e, int row) { ed_cur_pane(e)->scroll_row = row; }
void editor_mepml_host_pane_scroll_top(EditorState *e, int row, int sub) { ed_set_pane_scroll_top(e, ed_cur_pane(e), row, sub); }
void editor_mepml_host_present_place_scroll(EditorState *e, int move) {
    Pane *pane = ed_cur_pane(e);
    BufferCore *view = ed_buffer_at(e, (size_t)editor_mepml_present(e)->view_buffer);
    ed_mepml_present_place_scroll(e, pane, view, pane->wrap_cols, move);
}
void editor_mepml_host_focus_pane(EditorState *e, int id) { ed_focus_pane_by_id(e, id); }
void editor_mepml_host_sync_mode(EditorState *e) { ed_sync_mode_to_active_pane_buffer(e); }
int editor_mepml_host_create_empty_buffer(EditorState *e) { return ed_create_empty_buffer(e); }
void editor_mepml_host_enter_command(EditorState *e) { ed_enter_command(e); }
bool editor_mepml_host_lua_do(EditorState *e, const char *code) {
    if (!e->lua_) return false;
    lua_env_do_string(e->lua_, code);
    return true;
}
bool editor_mepml_host_has_lua(const EditorState *e) { return e->lua_ != NULL; }
float editor_mepml_host_font_px(void) { return GetFontSizePx(); }
void editor_mepml_host_set_font_px(float px) { SetFontSizePx(px); }
void editor_mepml_host_view_reset(EditorState *e, int id) {
    BufferCore *buf = ed_buffer_at(e, (size_t)id);
    editor_buffer_undo_reset(buf, false);
    folds_list_free(&buf->folds);
}
int editor_mepml_host_present_slots(EditorState *e) {
    const Pane *pane = ed_cur_pane(e);
    const BufferCore *view = ed_buffer_at(e, (size_t)editor_mepml_present(e)->view_buffer);
    int slots = 0;
    for (size_t i = 0; i < view->lines.len; i++) {
        int first = 0;
        if (ed_render_containing(e, pane, view, (int)i, &first)) continue;
        slots += ed_pane_row_slots(e, pane, view, (int)i, pane->text_cols);
    }
    return slots;
}
bool editor_mepml_host_video_toggle(EditorState *e) { return ed_mepml_video_toggle_at_cursor(e); }
