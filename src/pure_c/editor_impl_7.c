// Pure-C core (plans/PURE_C_SPRINT_PLAN.md S3), slice E7 of src/editor.cpp:
// the definitions whose first line is in src/editor.cpp:10965-12699 --
// files that changed underneath their buffers (reload/merge), the Org and
// Markdown document styling (emphasis, list markers, rules, headings,
// concealment), Markdown tables and folds, buffer-word / path completion
// helpers, and the snippet engine's session handling.

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/sort.h"
#include "base/str.h"
#include "editor_decoration.h"
#include "editor_git.h"
#include "editor_mepml_render.h"
#include "editor_motion.h"
#include "editor_org.h"
#include "editor_org_cards.h"
#include "editor_org_render.h"
#include "editor_syntax.h"
#include "mepml_doc.h"
#include "mepml_element.h"
#include "mepml_style.h"
#include "org_doc.h"

// --- small local helpers ------------------------------------------------------

// std::string's operator[] / the C++ `at` lambdas: the byte at `idx`, or
// NUL out of range.
static char sv_at(StrView s, long idx) {
    return (idx >= 0 && (size_t)idx < s.len) ? s.ptr[idx] : '\0';
}

static StrView line_at(const BufferCore *buf, int row) {
    return str_view(&buf->lines.items[(size_t)row]);
}

static int buf_line_count(const BufferCore *buf) { return (int)buf->lines.len; }

// DiskStamp::operator!=.
static bool disk_stamp_ne(const DiskStamp *a, const DiskStamp *b) {
    return !(a->valid == b->valid && a->mtime == b->mtime && a->size == b->size);
}

// --- Files that changed underneath their buffers ----------------------------
// The third sibling of CloseBuffersForRemovedPath / RetargetBuffersForRenamed
// Path above: the filesystem moved under open buffers and they have to be
// told. The difference is that those two are driven by mep's own file tree
// (which knows it did the delete/rename), while this one has to be driven by
// whoever ran the command that rewrote the tree -- mep watches nothing (see
// DiskStamp), so `git pull` finishing is the only moment anybody knows the
// working tree just changed.

bool ed_buffer_text_is_file_bytes(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    // Starts from BufferHasFileText -- the git gutter's own "is this buffer's
    // text related to its file at all" test -- rather than re-listing every
    // viewer pane kind here, so a new pane kind only has to be added in one
    // place. This is the STRICTER question, though: not "does this text
    // relate to the file" but "are these lines the file's bytes", which is
    // what a re-read with SplitIntoLines needs to be true.
    if (!ed_buffer_has_file_text(e, buffer_id)) return false;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    // A notebook passes BufferHasFileText on purpose (its text is editable
    // and `:w` writes it back, so diffing it is meaningful), but its lines
    // are the percent-format cell sources while the file is nbformat JSON --
    // re-reading the file as text would replace the cells with raw JSON.
    // (An .Rmd notebook's lines ARE its file, so it reloads like any text.)
    if (ed_is_notebook_buffer(e, buffer_id) && !ed_is_rmd_notebook(e, buffer_id)) return false;
    // Same shape: a deck's lines are not its .pptx/.odp bytes.
    if (ed_is_pres_buffer(e, buffer_id)) return false;
    // A generated view of a deck's current slide, which `:w` already refuses.
    if (buf->mepml_present_view) return false;
    // An oil-style directory view: Lua owns its contents through the write
    // hook, and there is no file whose bytes these lines are.
    if (ed_buffer_hook_ref(e, EDITOR_HOOK_WRITE, buffer_id)) return false;
    return true;
}

bool ed_buffer_changed_on_disk(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    if (buf->deleted || buf->filename.len == 0) return false;
    // Never stamped (a new file, the wasm build) means no information, which
    // is reported as "not changed" rather than guessed at: every caller uses
    // this to decide whether to disturb the user, and a false alarm on every
    // unsaved new file would make the whole mechanism noise.
    if (!buf->disk.valid || !ed_buffer_text_is_file_bytes(e, buffer_id)) return false;
    Str path = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
    const DiskStamp now = StatDiskStamp(str_view(&path));
    str_free(&path);
    // Deleted out from under us is not "changed": there is nothing newer to
    // show or to protect (SaveBuffer's guard takes the same view).
    if (!now.valid) return false;
    return disk_stamp_ne(&now, &buf->disk);
}

bool ed_reload_buffer_from_disk(EditorState *e, int buffer_id, bool force) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (buf->deleted || buf->filename.len == 0) return false;
    if (!ed_buffer_text_is_file_bytes(e, buffer_id)) return false;
    if (buf->modified && !force) return false;

    Str io_path = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
    // (std::ifstream in binary mode, read whole. One edge differs: an
    // ifstream opens a directory and reads nothing, where fs_read_file
    // fails -- such a buffer is left alone here instead of emptied.)
    Str content = STR_INIT;
    if (!fs_read_file(str_cstr(&io_path), &content)) {
        str_free(&content);
        str_free(&io_path);
        return false;
    }

    // Through the undo stack, so a reload is never the thing that loses
    // text: `u` in that buffer brings back exactly what was on screen
    // before, which is what makes the forced (buf.modified) reload safe to
    // offer at all.
    ed_push_undo_for_buffer(e, buffer_id);
    StrList before = buf->lines;
    buf->lines = (StrList)STRLIST_INIT;
    editor_buffer_lines_load_file_text(&buf->lines, str_view(&content));
    str_free(&content);
    ed_mepml_fill_includes(e, buf, str_view(&io_path));
    buf->modified = false;
    buf->disk = StatDiskStamp(str_view(&io_path));
    // Same recovery ReloadCurrentBuffer does, and for the same reason: the
    // file may have grown or shrunk above these folds/marks, and without
    // this they keep their old row numbers and end up covering lines the
    // user never chose.
    ed_shift_folds_for_text_swap(e, buf, &before);
    ed_shift_marks_for_text_swap(e, buf, &before);
    ed_normalize_folds_if_stale(buf);

    // Every pane showing this buffer, in every workspace of every project --
    // not just the active tab: the same file is commonly open in a split, and
    // one left with a cursor past the new end of a file that shrank would
    // then be drawing from an out-of-range row. ClampCursor (fold-aware) for
    // the focused pane, ClampPositionInBuffer for the rest, matching how
    // BufferDeleteById's own cross-pane fixup splits those two.
    for (size_t pi = 0; pi < e->projects_.len; pi++) {
        Project *project = &e->projects_.items[pi];
        for (size_t wi = 0; wi < project->workspaces.len; wi++) {
            Workspace *ws = &project->workspaces.items[wi];
            for (size_t ti = 0; ti < ws->tabs.len; ti++) {
                Tab *tab = &ws->tabs.items[ti];
                EdIntList pane_ids = ARRAY_INIT;
                ed_collect_leaves(e, tab->root, &pane_ids);
                for (size_t k = 0; k < pane_ids.len; k++) {
                    SplitNode *node = ed_find_node(e, tab->root, pane_ids.items[k]);
                    if (!node || node->pane.buffer_id != buffer_id) continue;
                    node->pane.cursor = ed_clamp_position_in_buffer(e, buffer_id, node->pane.cursor);
                }
                array_free(&pane_ids);
            }
        }
    }
    if (ed_cur_pane(e)->buffer_id == buffer_id) ed_clamp_cursor(e);
    // The cached git-gutter diff for this buffer was computed against the
    // old text and the old HEAD; both just moved.
    editor_git_gutter_invalidate(e, buffer_id);
    strlist_free(&before);
    str_free(&io_path);
    return true;
}

int ed_reload_changed_buffers_under(EditorState *e, StrView root, StrList *conflicts) {
    Str want_root = root.len == 0 ? (Str)STR_INIT : edh_normalized_absolute_path(root);
    int reloaded = 0;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        const int buffer_id = (int)i;
        const BufferCore *buf = ed_buffer_at_2(e, i);
        if (buf->deleted || buf->filename.len == 0) continue;
        if (!ed_buffer_text_is_file_bytes(e, buffer_id)) continue;
        if (want_root.len != 0) {
            Str resolved = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
            Str abs = edh_normalized_absolute_path(str_view(&resolved));
            Str suffix = STR_INIT;
            const bool under = edh_path_suffix_under(str_view(&abs), str_view(&want_root), &suffix);
            str_free(&suffix);
            str_free(&abs);
            str_free(&resolved);
            if (!under) continue;
        }
        if (!ed_buffer_changed_on_disk(e, buffer_id)) continue;
        if (buf->modified) {
            // NOT reloaded, and deliberately not forced: this buffer holds
            // edits that exist nowhere else, and throwing them away to take
            // the file's version would be the same class of silent loss this
            // whole mechanism exists to stop -- just pointed the other way.
            // Reported instead, because this is precisely the buffer whose
            // next save was going to be the data-loss case, and the user is
            // the only one who can decide which version wins.
            if (conflicts) {
                Str shown = ed_display_path_for_buffer(e, buf);
                strlist_push(conflicts, str_view(&shown));
                str_free(&shown);
            }
            continue;
        }
        if (ed_reload_buffer_from_disk(e, buffer_id, false)) reloaded++;
    }
    str_free(&want_root);
    return reloaded;
}

void ed_syntax_highlight_csv(EditorState *e, int ns) { editor_syntax_highlight_csv(ed_buf(e), ns); }

void ed_syntax_highlight_fallback(EditorState *e, int ns, const StrList *keywords, StrView comment_prefix) {
    StrMap map;
    strmap_init(&map, sizeof(bool));
    for (size_t i = 0; i < keywords->len; i++) strmap_put(&map, str_view(&keywords->items[i]), NULL);
    editor_syntax_highlight_fallback(ed_buf(e), ns, &map, comment_prefix);
    strmap_free(&map);
}

// --- Document styling shared by the Org and Markdown scans -------------------

// mepml::Element(name), pushed onto a chain.
static MepmlElement *chain_push(MepmlElements *chain, const char *name) {
    MepmlElement *el = array_push_zeroed(chain, 1);
    mepml_element_make(el, sv_from_cstr(name));
    return el;
}

// A copy of `src`, pushed onto a chain.
static void chain_push_copy(MepmlElements *chain, const MepmlElement *src) {
    MepmlElement *el = array_push_zeroed(chain, 1);
    mepml_element_init(el);
    mepml_element_copy(el, src);
}

// src.Part(part), pushed onto a chain.
static void chain_push_part(MepmlElements *chain, const MepmlElement *src, const char *part) {
    MepmlElement *el = array_push_zeroed(chain, 1);
    mepml_element_part(src, sv_from_cstr(part), el);
}

// DocSheetStyle({a, b}, media) / DocSheetStyle({a, b, b.Part(part)}, media).
static const MepmlComputed *doc_style2(EditorState *e, const MepmlElement *a, const MepmlElement *b, const char *part,
                                       StrView media) {
    MepmlElements chain = {NULL, 0, 0};
    chain_push_copy(&chain, a);
    chain_push_copy(&chain, b);
    if (part) chain_push_part(&chain, b, part);
    const MepmlComputed *st = ed_doc_sheet_style(e, &chain, media);
    mepml_elements_free(&chain);
    return st;
}

// `media + ",source"`.
static Str media_source(StrView media) {
    Str m = str_from(media);
    str_append(&m, SV_LIT(",source"));
    return m;
}

// What a sheet's computed style says about a run of text, on one
// decoration: its colour (a theme group's name or "#rrggbb"), weight,
// slant and lines. The Org and Markdown scans draw from the same default
// sheet mepml does (ed_doc_sheet_style), so a `*bold*` in any of the
// three looks the same.
static void style_decoration(Decoration *d, const MepmlComputed *st) {
    if (st->has_color) {
        str_free(&d->hl_group);
        d->hl_group = DocStyleHl(&st->color);
    }
    d->bold = st->bold;
    d->italic = st->italic;
    d->underline = st->underline;
    d->strikethrough = st->strike;
}

// The styled run of a concealed span: one overlay carrying the text
// between the markers and every style the sheet gives it (DrawPane draws
// an overlay's own text bold / italic / struck the way it would buffer
// text).
static void add_styled_overlay(EditorState *e, int ns, int row, int col_start, int col_end, StrView text,
                               const MepmlComputed *st) {
    Decoration d;
    editor_decoration_init(&d);
    d.row = row;
    d.col_start = col_start;
    d.col_end = col_end;
    str_set(&d.virt_text, text);
    d.virt_overlay = true;
    d.priority = 10;
    style_decoration(&d, st);
    str_set(&d.virt_text_hl, str_view(&d.hl_group));
    str_clear(&d.hl_group);
    ed_add_decoration(e, ns, d);
}

// A span shown as its source: its text styled in place (one decoration per
// style, as ed_mepml_scan emits them -- a decoration carrying
// `underline` recolours only the line, not the text), and its markers
// coloured as `::markup`.
typedef enum StyledSourceFlag { SSF_NONE, SSF_BOLD, SSF_ITALIC, SSF_UNDERLINE, SSF_STRIKE } StyledSourceFlag;

static void add_styled_source_one(EditorState *e, int ns, int row, int inner_start, int inner_end, StrView hl,
                                  StyledSourceFlag flag) {
    Decoration d;
    editor_decoration_init(&d);
    d.row = row;
    d.col_start = inner_start;
    d.col_end = inner_end;
    str_set(&d.hl_group, hl.len == 0 ? SV_LIT("Normal") : hl);
    switch (flag) {
        case SSF_NONE: break;
        case SSF_BOLD: d.bold = true; break;
        case SSF_ITALIC: d.italic = true; break;
        case SSF_UNDERLINE: d.underline = true; break;
        case SSF_STRIKE: d.strikethrough = true; break;
    }
    d.priority = 10;
    ed_add_decoration(e, ns, d);
}

static void add_styled_source(EditorState *e, int ns, int row, int inner_start, int inner_end, const MepmlComputed *st,
                              const EdIntPair *markers, size_t marker_count, const MepmlComputed *markup) {
    Str hl = st->has_color ? DocStyleHl(&st->color) : (Str)STR_INIT;
    // (Always a colour: with none of the sheet's, the text's own, over
    // whatever the filetype's grammar coloured the construct -- a
    // Markdown `**bold**` is Yellow to its tree-sitter query, plain to
    // the sheet.)
    add_styled_source_one(e, ns, row, inner_start, inner_end, str_view(&hl), SSF_NONE);
    if (st->bold) add_styled_source_one(e, ns, row, inner_start, inner_end, str_view(&hl), SSF_BOLD);
    if (st->italic) add_styled_source_one(e, ns, row, inner_start, inner_end, str_view(&hl), SSF_ITALIC);
    if (st->underline) add_styled_source_one(e, ns, row, inner_start, inner_end, str_view(&hl), SSF_UNDERLINE);
    if (st->strike) add_styled_source_one(e, ns, row, inner_start, inner_end, str_view(&hl), SSF_STRIKE);
    for (size_t k = 0; k < marker_count; k++) {
        const EdIntPair *m = &markers[k];
        if (m->second <= m->first) continue;
        Decoration d;
        editor_decoration_init(&d);
        d.row = row;
        d.col_start = m->first;
        d.col_end = m->second;
        if (markup->has_color) {
            str_free(&d.hl_group);
            d.hl_group = DocStyleHl(&markup->color);
        } else {
            str_set(&d.hl_group, SV_LIT("Comment"));
        }
        d.priority = 10;
        ed_add_decoration(e, ns, d);
    }
    str_free(&hl);
}

// A line's list marker: `- `, `+ `, `* ` (`star_bullets`: at the margin
// too; Org's `*` there is a headline), `1. ` or `1) `, each optionally
// followed by a checkbox `[ ]`, `[X]`, `[x]` or `[-]`.
typedef struct DocListMarker {
    int indent;    // columns before the marker
    int end;       // the column after the marker (and checkbox) and its blank
    bool ordered;
    int checked;   // -1 none, 0 unchecked (or in progress), 1 checked
} DocListMarker;

static bool parse_doc_list_marker(StrView line, bool star_bullets, DocListMarker *out) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    if (i >= line.len) return false;
    DocListMarker m = {0, 0, false, -1};
    m.indent = (int)i;
    const char c = line.ptr[i];
    if (c == '-' || c == '+' || (c == '*' && (star_bullets || i > 0))) {
        ++i;
    } else if (isdigit((unsigned char)c)) {
        size_t d = i;
        while (d < line.len && isdigit((unsigned char)line.ptr[d])) ++d;
        if (d >= line.len || (line.ptr[d] != '.' && line.ptr[d] != ')') || d - i > 9) return false;
        i = d + 1;
        m.ordered = true;
    } else {
        return false;
    }
    if (i >= line.len || line.ptr[i] != ' ') return false;
    while (i < line.len && line.ptr[i] == ' ') ++i;
    // A marker and nothing after it is a line being typed, not an item.
    if (i >= line.len) return false;
    // (line[i + 3] may be one past the end: std::string reads '\0' there.)
    if (i + 2 < line.len && line.ptr[i] == '[' && line.ptr[i + 2] == ']' &&
        (sv_at(line, (long)(i + 3)) == ' ' || i + 3 == line.len) && strchr(" Xx-", line.ptr[i + 1]) != NULL) {
        m.checked = (line.ptr[i + 1] == 'X' || line.ptr[i + 1] == 'x') ? 1 : 0;
        i += 3;
        while (i < line.len && line.ptr[i] == ' ') ++i;
    }
    m.end = (int)i;
    *out = m;
    return true;
}

// Repeats a glyph `n` times (a rule's `content` across the line).
static Str repeat_glyph(StrView glyph, int n) {
    Str out = STR_INIT;
    for (int i = 0; i < n; ++i) str_append(&out, glyph);
    return out;
}

// The marker of a list item, drawn as the sheet says (`list-item::marker`:
// its `content` in its `color`): shared by the Org and Markdown scans.
// A marker whose content is `none` (the default sheet's numbered items)
// keeps its text, coloured; a checked item's text is struck through when
// `list-item[checked=true]` asks for it.
void ed_doc_list_marker_decorations(EditorState *e, int ns, int row, StrView line, const DocListMarkerArgs *a) {
    DocListMarker m;
    if (!parse_doc_list_marker(line, a->star_bullets, &m)) return;
    MepmlElement item;
    mepml_element_make(&item, SV_LIT("list-item"));
    if (m.ordered) mepml_element_with(&item, SV_LIT("ordered"), SV_LIT(""));
    if (m.checked >= 0) mepml_element_with(&item, SV_LIT("checked"), m.checked ? SV_LIT("true") : SV_LIT("false"));
    const StrView media = str_view(&a->media);
    MepmlElements chain = {NULL, 0, 0};
    chain_push(&chain, "list");
    chain_push_copy(&chain, &item);
    chain_push_part(&chain, &item, "marker");
    const MepmlComputed *ms = ed_doc_sheet_style(e, &chain, media);
    mepml_elements_free(&chain);
    Str hl = ms->has_color ? DocStyleHl(&ms->color) : (Str)STR_INIT;
    if (a->conceal && ms->has_content && ms->content.len != 0) {
        Decoration d;
        editor_decoration_init(&d);
        d.row = row;
        d.col_start = 0;
        d.col_end = m.end;
        for (int k = 0; k < m.indent; k++) str_push(&d.virt_text, ' ');
        str_append(&d.virt_text, str_view(&ms->content));
        str_push(&d.virt_text, ' ');
        str_set(&d.virt_text_hl, hl.len == 0 ? SV_LIT("Normal") : str_view(&hl));
        d.virt_overlay = true;
        d.bold = ms->bold;
        d.italic = ms->italic;
        d.priority = 10;
        ed_add_decoration(e, ns, d);
    } else if (hl.len != 0) {
        Decoration d;
        editor_decoration_init(&d);
        d.row = row;
        d.col_start = m.indent;
        d.col_end = m.end;
        str_set(&d.hl_group, str_view(&hl));
        d.priority = 10;
        ed_add_decoration(e, ns, d);
    }
    if (m.checked >= 0) {
        chain = (MepmlElements){NULL, 0, 0};
        chain_push(&chain, "list");
        chain_push_copy(&chain, &item);
        const MepmlComputed *is = ed_doc_sheet_style(e, &chain, media);
        mepml_elements_free(&chain);
        if (is->strike && m.end < (int)line.len) {
            Decoration d;
            editor_decoration_init(&d);
            d.row = row;
            d.col_start = m.end;
            d.col_end = (int)line.len;
            d.strikethrough = true;
            if (is->has_decoration_color) {
                str_free(&d.hl_group);
                d.hl_group = DocStyleHl(&is->decoration_color);
            } else if (is->has_color) {
                str_free(&d.hl_group);
                d.hl_group = DocStyleHl(&is->color);
            } else {
                str_set(&d.hl_group, SV_LIT("Normal"));
            }
            d.priority = 10;
            ed_add_decoration(e, ns, d);
        }
    }
    str_free(&hl);
    mepml_element_free(&item);
}

// A horizontal rule (`-----` in Org, `---` / `***` / `___` in Markdown):
// drawn as the sheet's `rule` content, repeated over the markup's own
// width, in its colour -- or, shown as source, coloured only.
void ed_doc_rule_decorations(EditorState *e, int ns, int row, int col_start, int col_end, bool conceal, StrView media) {
    MepmlElements chain = {NULL, 0, 0};
    chain_push(&chain, "rule");
    const MepmlComputed *rs = ed_doc_sheet_style(e, &chain, media);
    mepml_elements_free(&chain);
    Decoration d;
    editor_decoration_init(&d);
    d.row = row;
    d.col_start = col_start;
    d.col_end = col_end;
    Str hl = rs->has_color ? DocStyleHl(&rs->color) : str_from(SV_LIT("Comment"));
    if (conceal) {
        // Across the text width (never wider than the pane), as mepml draws
        // its rule and as a rule on paper runs across the page.
        const int pane_cols = ed_text_cols_for_buffer(e, ed_current_buffer_id(e));
        int tw = ed_text_width(e);
        if (pane_cols > 0 && pane_cols - 1 < tw) tw = pane_cols - 1;
        int width = col_end - col_start;
        if (tw - col_start > width) width = tw - col_start;
        Str glyphs = repeat_glyph(rs->has_content && rs->content.len != 0 ? str_view(&rs->content) : SV_LIT("─"), width);
        str_free(&d.virt_text);
        d.virt_text = glyphs;
        str_set(&d.virt_text_hl, str_view(&hl));
        d.virt_overlay = true;
    } else {
        str_set(&d.hl_group, str_view(&hl));
    }
    d.priority = 10;
    ed_add_decoration(e, ns, d);
    str_free(&hl);
}

// A heading's size, weight, slant, alignment, lines and colour, as the
// sheet gives `heading[level=N]`: recorded for the walkers and DrawPane the
// way ed_mepml_scan records a mepml heading's (Buffer::mepml_heading_scale,
// mepml_heading_look), so an Org or Markdown heading is drawn alike.
void ed_doc_heading_style(EditorState *e, BufferCore *buf, int row, int level, StrView media) {
    char level_text[16];
    const int level_len = snprintf(level_text, sizeof level_text, "%d", level);
    MepmlElements chain = {NULL, 0, 0};
    MepmlElement *heading = array_push_zeroed(&chain, 1);
    mepml_element_make_attr(heading, SV_LIT("heading"), SV_LIT("level"), sv_make(level_text, (size_t)level_len));
    const MepmlComputed *hs = ed_doc_sheet_style(e, &chain, media);
    mepml_elements_free(&chain);
    // std::clamp(hs.font_size, 0.5f, 3.0f)
    float scale = hs->font_size;
    if (scale < 0.5f) scale = 0.5f;
    else if (3.0f < scale) scale = 3.0f;
    MepmlRowFloatEntry *se = editor_org_row_map_put(&buf->mepml_heading_scale, row, sizeof(MepmlRowFloatEntry),
                                                    mepml_row_float_entry_init, NULL);
    se->value = scale;
    MepmlHeadingLook look;
    mepml_heading_look_init(&look);
    look.bold = hs->bold;
    look.italic = hs->italic;
    look.align = hs->text_align == MEPML_TALIGN_CENTER ? 1 : hs->text_align == MEPML_TALIGN_RIGHT ? 2 : 0;
    look.underline = hs->underline;
    look.strike = hs->strike;
    if (hs->has_decoration_color) {
        str_free(&look.line_hl);
        look.line_hl = DocStyleHl(&hs->decoration_color);
    } else if (hs->has_color) {
        str_free(&look.line_hl);
        look.line_hl = DocStyleHl(&hs->color);
    }
    if (hs->has_color) {
        str_free(&look.color_hl);
        look.color_hl = DocStyleHl(&hs->color);
    }
    if (look.bold || look.italic || look.align || look.underline || look.strike || look.color_hl.len != 0) {
        MepmlHeadingLookEntry *le = editor_org_row_map_put(&buf->mepml_heading_look, row, sizeof(MepmlHeadingLookEntry),
                                                           mepml_heading_look_entry_init, NULL);
        mepml_heading_look_copy(&le->value, &look);
    }
    mepml_heading_look_free(&look);
}

// Org's markers, as mepml's elements: `*bold*`, `/italic/`, `_underline_`,
// `+strike+`; `=verbatim=` is what mep's Org export writes `|mono|` as and
// `~code~` what it writes `` `verbatim` `` as, so each is drawn as that
// element -- one default sheet, one look for a document and its export.
// (kMarkerElement.)
static const char *org_marker_element(char ch) {
    switch (ch) {
        case '*': return "bold";
        case '/': return "italic";
        case '_': return "underline";
        case '+': return "strike";
        case '=': return "mono";
        case '~': return "verbatim";
        default: return NULL;
    }
}

// OrgHighlightEmphasis's process_row lambda's captures.
typedef struct OrgEmphasisCtx {
    EditorState *e;
    BufferCore *buf;
    int ns;
    int cur_row;
    bool conceal_on;
    StrView media;
    const MepmlElement *paragraph;
} OrgEmphasisCtx;

// One row's rendering; `in_box` is the block state the full pass below
// carries from row to row (and records, for the rows-only form).
static void org_emphasis_process_row(OrgEmphasisCtx *c, int row, bool in_box) {
    EditorState *e = c->e;
    const int ns = c->ns;
    const StrView line = line_at(c->buf, row);
    if (in_box) {
        // (In the text's own colour: the org grammar paints a special
        // block's lines as a block, a mepml box's text is prose.)
        Decoration plain;
        editor_decoration_init(&plain);
        plain.row = row;
        plain.col_start = 0;
        plain.col_end = (int)line.len;
        str_set(&plain.hl_group, SV_LIT("Normal"));
        plain.priority = 5;
        if (plain.col_end > 0) ed_add_decoration(e, ns, plain);
        else editor_decoration_free(&plain);
    }
    // A headline's own leading stars are its structure, not emphasis
    // -- and DrawPane may be drawing this whole row at a scaled size
    // (ed_heading_style_for_row), where a column-anchored overlay
    // would land in the wrong place anyway. The marker rules below
    // already reject the stars themselves (a space always follows
    // them); this skips concealing a headline's *title* markup too,
    // so the two renderers never both claim the same row.
    const int headline = ed_org_headline_level_of(line);
    const bool is_headline = headline > 0;
    if (is_headline) ed_doc_heading_style(e, c->buf, row, headline, c->media);
    const bool conceal_row = c->conceal_on && row != c->cur_row && !is_headline;
    // A rule (`-----`), and a list item's marker.
    {
        size_t i = 0;
        while (i < line.len && line.ptr[i] == ' ') ++i;
        size_t dashes = i;
        while (dashes < line.len && line.ptr[dashes] == '-') ++dashes;
        // (line.find_first_not_of(" \t", dashes) == npos: only blanks from there.)
        bool only_blank = true;
        for (size_t k = dashes; k < line.len; k++)
            if (line.ptr[k] != ' ' && line.ptr[k] != '\t') only_blank = false;
        if (dashes - i >= 5 && only_blank) {
            ed_doc_rule_decorations(e, ns, row, (int)i, (int)dashes, conceal_row, c->media);
            return;
        }
    }
    if (!is_headline) {
        DocListMarkerArgs args;
        doc_list_marker_args_init(&args);
        args.conceal = conceal_row;
        args.star_bullets = false;
        str_set(&args.media, c->media);
        ed_doc_list_marker_decorations(e, ns, row, line, &args);
        doc_list_marker_args_free(&args);
    }
    int i = 0;
    const int len = (int)line.len;
    while (i < len) {
        char ch = line.ptr[i];
        const char *element_name = org_marker_element(ch);
        if (!element_name) {
            i++;
            continue;
        }
        // Org's own PRE/border rules (OrgEmphasisPreOk, org_doc.h):
        // a marker only opens after start-of-line, whitespace, or one
        // of `-('"{`, and only with a non-blank character just inside
        // it. The `/` in `https://...` is the reason this is org's
        // exact set rather than "any non-word character" -- see
        // OrgEmphasisPreOk's own comment.
        char pre = sv_at(line, i - 1);
        char nxt = sv_at(line, i + 1);
        bool boundary_ok = org_emphasis_pre_ok(pre) && nxt != '\0' && !org_emphasis_border_blank(nxt) && nxt != ch;
        if (!boundary_ok) {
            i++;
            continue;
        }
        size_t search_from = (size_t)i + 1;
        int found_end = -1;
        while (true) {
            size_t s = sv_find_char(line, ch, search_from);
            if (s == SV_NPOS) break;
            char prev_char = sv_at(line, (long)s - 1);
            char after_char = sv_at(line, (long)s + 1);
            if (!org_emphasis_border_blank(prev_char) && prev_char != ch && org_emphasis_post_ok(after_char)) {
                found_end = (int)s;
                break;
            }
            search_from = s + 1;
        }
        if (found_end < 0) {
            i++;
            continue;
        }
        MepmlElement element;
        mepml_element_make(&element, sv_from_cstr(element_name));
        const MepmlComputed *st = doc_style2(e, c->paragraph, &element, NULL, c->media);
        // (Byte offsets, as every decoration's columns are -- DrawPane's own
        // convention, see its DispCol.)
        const int c0 = i, c1 = found_end;
        if (conceal_row) {
            // Hide the two markers by drawing the text *between* them
            // over the whole `*bold*` span (the virt_overlay
            // primitive, same as ed_md_conceal), styled as the
            // sheet says.
            add_styled_overlay(e, ns, row, c0, c1 + 1, sv_sub(line, (size_t)i + 1, (size_t)(found_end - i - 1)), st);
        } else {
            // Shown as source: the text styled in place, the markers
            // muted (`*::markup`, under the `source` medium).
            Str msrc = media_source(c->media);
            const MepmlComputed *markup = doc_style2(e, c->paragraph, &element, "markup", str_view(&msrc));
            str_free(&msrc);
            const EdIntPair markers[2] = {{c0, c0 + 1}, {c1, c1 + 1}};
            add_styled_source(e, ns, row, c0 + 1, c1, st, markers, 2, markup);
        }
        mepml_element_free(&element);
        i = found_end + 1;
    }
}

static bool int_list_contains(const EdIntList *l, int v) {
    for (size_t k = 0; k < l->len; k++)
        if (l->items[k] == v) return true;
    return false;
}

bool ed_org_highlight_emphasis(EditorState *e, int ns, EdIntList *only_rows) {
    {
        Str ft = LspFiletype(str_view(&ed_buf(e)->filename));
        const bool is_org = sv_eq_cstr(str_view(&ft), "org");
        str_free(&ft);
        if (!is_org) return false;
    }
    BufferCore *buf = ed_buf(e);
    // The cursor's own row keeps its markers visible even while
    // concealment is on -- the same reveal-to-edit rule ed_md_conceal
    // and OrgLinkScan follow, so `*bold*` is always editable as the six
    // characters it really is by putting the cursor on its line. In view
    // mode (Buffer::mepml_view, :OrgViewToggle) no row is the cursor's:
    // the document renders as itself alone.
    int cur_row = 0, cur_col = 0;
    ed_get_cursor_for_lua(e, &cur_row, &cur_col);
    if (buf->mepml_view) cur_row = -1;
    const bool conceal_on = e->org_conceal_visible_ || buf->mepml_view;
    MepmlElement paragraph;
    mepml_element_make(&paragraph, SV_LIT("paragraph"));
    OrgEmphasisCtx ctx = {e, buf, ns, cur_row, conceal_on, SV_LIT("org"), &paragraph};
    const int n = buf_line_count(buf);
    if (only_rows) {
        const OrgRowScanState *st = &e->org_row_scan_;
        bool stale = !st->emphasis_valid || st->buffer_id != ed_current_buffer_id(e);
        if (!stale) {
            BufferContentKey key = ed_content_key_of(e, buf);
            stale = !buffer_content_key_equal(&st->key, &key);
            buffer_content_key_free(&key);
        }
        if (stale || st->emphasis.len != (size_t)n) {
            mepml_element_free(&paragraph);
            return false;
        }
        EdIntList rows = ARRAY_INIT;
        for (size_t k = 0; k < only_rows->len; k++) {
            const int r = only_rows->items[k];
            if (r >= 0 && r < n) array_push(&rows, r);
        }
        DecorationList *have = editor_decorations_get(&buf->decorations, ns);
        size_t keep = 0;
        for (size_t k = 0; k < have->len; k++) {
            if (int_list_contains(&rows, have->items[k].row)) {
                editor_decoration_free(&have->items[k]);
            } else {
                if (keep != k) have->items[keep] = have->items[k];
                keep++;
            }
        }
        have->len = keep;
        for (size_t k = 0; k < rows.len; k++) {
            const int r = rows.items[k];
            if (st->emphasis.items[r] != 1) org_emphasis_process_row(&ctx, r, st->emphasis.items[r] == 2);
        }
        e->doc_conceal_namespaces_[0] = ns;
        ed_doc_conceal_runs_rebuild_rows(e, &rows);
        array_free(&rows);
        mepml_element_free(&paragraph);
        return true;
    }
    // Headings: their size and look are the sheet's (Buffer::mepml_heading_scale,
    // mepml_heading_look, read back through ed_heading_style_for_row and
    // DrawPane). Rebuilt here, with the rest of the document's rendering.
    editor_org_row_map_clear(&buf->mepml_heading_scale, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_heading_look, mepml_heading_look_entry_free);
    EdByteList state = ARRAY_INIT;
    if (n > 0) (void)array_push_zeroed(&state, (size_t)n);
    bool in_block = false, in_box = false;
    for (int row = 0; row < n; row++) {
        const StrView line = line_at(buf, row);
        if (in_block) {
            if (editor_org_matches_block_marker(line, "end_")) in_block = false;
            state.items[row] = 1;
            continue;
        }
        {
            bool is_begin = false;
            Str word = STR_INIT, rest = STR_INIT;
            if (editor_org_parse_block_marker(line, &is_begin, &word, &rest)) {
                // A box's block (`#+begin_definition`, `#+begin_box_axiom`)
                // holds prose, scanned like any other; every other block's
                // interior is literal.
                const bool box = mepml_find_box_kind(str_view(&word)) != NULL ||
                                 sv_starts_with(str_view(&word), SV_LIT("box_"));
                if (is_begin && !box) in_block = true;
                if (box) in_box = is_begin;
                state.items[row] = 1;
                str_free(&word);
                str_free(&rest);
                continue;
            }
            str_free(&word);
            str_free(&rest);
        }
        state.items[row] = in_box ? 2 : 0;
        org_emphasis_process_row(&ctx, row, in_box);
    }
    {
        bool moved = e->org_row_scan_.buffer_id != ed_current_buffer_id(e);
        BufferContentKey key = ed_content_key_of(e, buf);
        if (!moved) moved = !buffer_content_key_equal(&e->org_row_scan_.key, &key);
        if (moved) {
            e->org_row_scan_.links_valid = false;
            e->org_row_scan_.buffer_id = ed_current_buffer_id(e);
            buffer_content_key_free(&e->org_row_scan_.key);
            e->org_row_scan_.key = key;
        } else {
            buffer_content_key_free(&key);
        }
    }
    array_free(&e->org_row_scan_.emphasis);
    e->org_row_scan_.emphasis = state;
    e->org_row_scan_.emphasis_valid = true;
    e->doc_conceal_namespaces_[0] = ns;
    ed_doc_conceal_runs_rebuild(e);
    mepml_element_free(&paragraph);
    return true;
}

void ed_md_toggle_checkbox(EditorState *e) {
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    const StrView line = line_at(ed_buf(e), row);
    size_t i = 0;
    while (i < line.len && isspace((unsigned char)line.ptr[i])) i++;
    bool ok = i < line.len && (line.ptr[i] == '-' || line.ptr[i] == '*' || line.ptr[i] == '+');
    if (ok) {
        i++;
        while (i < line.len && isspace((unsigned char)line.ptr[i])) i++;
        ok = i < line.len && line.ptr[i] == '[';
    }
    char mark = 0;
    if (ok) {
        i++;
        ok = i < line.len;
        if (ok) {
            mark = line.ptr[i];
            ok = (mark == ' ' || mark == 'x' || mark == 'X');
        }
    }
    if (!ok) {
        ed_notify(e, SV_LIT("No checkbox on this line"), EDITOR_NOTIFY_WARN);
        return;
    }
    char newmark = (mark == ' ') ? 'x' : ' ';
    Str out = str_from(sv_sub(line, 0, i));
    str_push(&out, newmark);
    str_append(&out, sv_tail(line, i + 1));
    ed_set_line_for_lua(e, row, str_view(&out));
    str_free(&out);
}

// MdComputeFolds's heading stack entry.
typedef struct MdFoldEntry {
    int level;
    int row;
} MdFoldEntry;
typedef ARRAY(MdFoldEntry) MdFoldEntryList;

void ed_md_compute_folds(EditorState *e) {
    ed_clear_folds_from_provider(e, SV_LIT("markdown"));
    MdFoldEntryList stack = ARRAY_INIT;
    bool in_fence = false;
    int fence_start = 0;
    const int n = buf_line_count(ed_buf(e));
    for (int i = 0; i < n; i++) {
        const StrView line = line_at(ed_buf(e), i);
        if (sv_starts_with(line, SV_LIT("```"))) {
            if (in_fence) {
                ed_create_fold(e, fence_start, i, true, SV_LIT("markdown"));
                in_fence = false;
            } else {
                in_fence = true;
                fence_start = i;
            }
        } else if (!in_fence) {
            size_t h = 0;
            while (h < line.len && line.ptr[h] == '#') h++;
            if (h > 0 && h < line.len && isspace((unsigned char)line.ptr[h])) {
                int level = (int)h;
                while (stack.len != 0 && array_last(&stack).level >= level) {
                    MdFoldEntry top = array_pop(&stack);
                    if (top.row < i - 1) ed_create_fold(e, top.row, i - 1, true, SV_LIT("markdown"));
                }
                MdFoldEntry entry = {level, i};
                array_push(&stack, entry);
            }
        }
    }
    while (stack.len != 0) {
        MdFoldEntry top = array_pop(&stack);
        if (top.row < n - 1) ed_create_fold(e, top.row, n - 1, true, SV_LIT("markdown"));
    }
    array_free(&stack);
}

// A GFM pipe-table row, parsed by parse_md_table_row (mep_md_table_row's own
// C++ port): either not a table row at all, a separator row (---/:--/--:/
// :-:) carrying per-column alignment, or a data row carrying trimmed
// cell text.
typedef struct MdTableRowResult {
    bool is_table_row;
    bool is_sep;
    StrList cells;   // data row only
    StrList aligns;  // sep row only: "left"/"right"/"center"/"none"
} MdTableRowResult;

static void md_table_row_result_free(MdTableRowResult *r) {
    strlist_free(&r->cells);
    strlist_free(&r->aligns);
}

// ^:?-+:?$ -- a single GFM separator cell (optional leading/trailing ':'
// around one-or-more '-').
static bool is_md_sep_cell(StrView c) {
    size_t i = 0, n = c.len;
    if (i < n && c.ptr[i] == ':') i++;
    size_t dash_start = i;
    while (i < n && c.ptr[i] == '-') i++;
    if (i == dash_start) return false;
    if (i < n && c.ptr[i] == ':') i++;
    return i == n;
}

// Parses a single line as a GFM pipe-table row, classifying it as a
// separator row or a data row. Caller frees (md_table_row_result_free).
static MdTableRowResult parse_md_table_row(StrView line) {
    MdTableRowResult r = {false, false, STRLIST_INIT, STRLIST_INIT};
    size_t i = 0;
    while (i < line.len && isspace((unsigned char)line.ptr[i])) i++;
    if (i >= line.len || line.ptr[i] != '|') return r;
    r.is_table_row = true;
    StrView rest = sv_tail(line, i + 1);
    size_t end = rest.len;
    while (end > 0 && isspace((unsigned char)rest.ptr[end - 1])) end--;
    StrView inner = (end > 0 && rest.ptr[end - 1] == '|') ? sv_sub(rest, 0, end - 1) : sv_sub(rest, 0, end);
    StrList cells = STRLIST_INIT;
    size_t start = 0;
    for (size_t p = 0; p <= inner.len; p++) {
        if (p == inner.len || inner.ptr[p] == '|') {
            size_t a = start, b = p;
            while (a < b && isspace((unsigned char)inner.ptr[a])) a++;
            while (b > a && isspace((unsigned char)inner.ptr[b - 1])) b--;
            strlist_push(&cells, sv_sub(inner, a, b - a));
            start = p + 1;
        }
    }
    bool is_sep = cells.len != 0;
    for (size_t k = 0; k < cells.len; k++) {
        if (!is_md_sep_cell(str_view(&cells.items[k]))) {
            is_sep = false;
            break;
        }
    }
    if (is_sep) {
        r.is_sep = true;
        for (size_t k = 0; k < cells.len; k++) {
            const StrView c = str_view(&cells.items[k]);
            bool l = c.len != 0 && c.ptr[0] == ':';
            bool rr = c.len != 0 && c.ptr[c.len - 1] == ':';
            strlist_push_cstr(&r.aligns, (l && rr) ? "center" : (rr ? "right" : (l ? "left" : "none")));
        }
        strlist_free(&cells);
    } else {
        r.cells = cells;
    }
    return r;
}

static bool md_is_table_row(StrView line) {
    MdTableRowResult r = parse_md_table_row(line);
    const bool yes = r.is_table_row;
    md_table_row_result_free(&r);
    return yes;
}

static void str_push_n(Str *s, char c, int n) {
    for (int k = 0; k < n; k++) str_push(s, c);
}

// Appends a GFM table separator cell of a given display width for a given
// column alignment: dashes, with leading/trailing ':' markers according
// to `al` ("left", "right", "center", or anything else for none).
static void md_sep_cell(Str *out, int w, StrView al) {
    if (sv_eq_cstr(al, "left")) {
        str_push(out, ':');
        str_push_n(out, '-', w - 1 > 1 ? w - 1 : 1);
    } else if (sv_eq_cstr(al, "right")) {
        str_push_n(out, '-', w - 1 > 1 ? w - 1 : 1);
        str_push(out, ':');
    } else if (sv_eq_cstr(al, "center")) {
        str_push(out, ':');
        str_push_n(out, '-', w - 2 > 1 ? w - 2 : 1);
        str_push(out, ':');
    } else {
        str_push_n(out, '-', w);
    }
}

// MdTableAlign's row entries.
typedef struct MdTableRowEntry {
    int row;
    MdTableRowResult r;
} MdTableRowEntry;
typedef ARRAY(MdTableRowEntry) MdTableRowEntryList;

void ed_md_table_align(EditorState *e) {
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    if (!md_is_table_row(line_at(ed_buf(e), row))) {
        ed_notify(e, SV_LIT("Not on a table row"), EDITOR_NOTIFY_WARN);
        return;
    }
    int top = row;
    while (top > 0 && md_is_table_row(line_at(ed_buf(e), top - 1))) top--;
    int bot = row;
    const int n = buf_line_count(ed_buf(e));
    while (bot < n - 1 && md_is_table_row(line_at(ed_buf(e), bot + 1))) bot++;

    EdIntList widths = ARRAY_INIT;
    StrList aligns = STRLIST_INIT;
    MdTableRowEntryList rows = ARRAY_INIT;
    for (int i = top; i <= bot; i++) {
        MdTableRowResult r = parse_md_table_row(line_at(ed_buf(e), i));
        if (r.is_sep) {
            for (size_t ci = 0; ci < r.aligns.len; ci++) {
                if (aligns.len <= ci) array_resize(&aligns, ci + 1);
                str_set(&aligns.items[ci], str_view(&r.aligns.items[ci]));
            }
        } else {
            for (size_t ci = 0; ci < r.cells.len; ci++) {
                if (widths.len <= ci) {
                    while (widths.len < ci + 1) array_push(&widths, 3);
                }
                const int cw = (int)r.cells.items[ci].len;
                if (cw > widths.items[ci]) widths.items[ci] = cw;
            }
        }
        MdTableRowEntry entry = {i, r};
        array_push(&rows, entry);
    }
    for (size_t ri = 0; ri < rows.len; ri++) {
        const MdTableRowEntry *entry = &rows.items[ri];
        Str out = str_from(SV_LIT("|"));
        for (size_t ci = 0; ci < widths.len; ci++) {
            StrView al = (ci < aligns.len && aligns.items[ci].len != 0) ? str_view(&aligns.items[ci]) : SV_LIT("none");
            if (entry->r.is_sep) {
                str_push(&out, ' ');
                md_sep_cell(&out, widths.items[ci], al);
                str_append(&out, SV_LIT(" |"));
            } else {
                StrView cell = ci < entry->r.cells.len ? str_view(&entry->r.cells.items[ci]) : SV_LIT("");
                int pad = widths.items[ci] - (int)cell.len;
                if (pad < 0) pad = 0;
                str_push(&out, ' ');
                if (sv_eq_cstr(al, "right")) {
                    str_push_n(&out, ' ', pad);
                    str_append(&out, cell);
                } else if (sv_eq_cstr(al, "center")) {
                    int lp = pad / 2;
                    str_push_n(&out, ' ', lp);
                    str_append(&out, cell);
                    str_push_n(&out, ' ', pad - lp);
                } else {
                    str_append(&out, cell);
                    str_push_n(&out, ' ', pad);
                }
                str_append(&out, SV_LIT(" |"));
            }
        }
        ed_set_line_for_lua(e, entry->row, str_view(&out));
        str_free(&out);
    }
    for (size_t ri = 0; ri < rows.len; ri++) md_table_row_result_free(&rows.items[ri].r);
    array_free(&rows);
    strlist_free(&aligns);
    array_free(&widths);
}

void ed_md_table_insert_row(EditorState *e) {
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    MdTableRowResult r = parse_md_table_row(line_at(ed_buf(e), row));
    if (!r.is_table_row || r.is_sep) {
        ed_notify(e, SV_LIT("Not on a table data row"), EDITOR_NOTIFY_WARN);
        md_table_row_result_free(&r);
        return;
    }
    Str blank = str_from(SV_LIT("|"));
    for (size_t i = 0; i < r.cells.len; i++) str_append(&blank, SV_LIT(" |"));
    StrList newlines = STRLIST_INIT;
    strlist_push(&newlines, line_at(ed_buf(e), row));
    strlist_push(&newlines, str_view(&blank));
    ed_replace_lines_for_lua(e, row, row + 1, &newlines);
    ed_set_cursor_for_lua(e, row + 1, 1);
    ed_md_table_align(e);
    strlist_free(&newlines);
    str_free(&blank);
    md_table_row_result_free(&r);
}

void ed_md_table_insert_col(EditorState *e) {
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    if (!md_is_table_row(line_at(ed_buf(e), row))) {
        ed_notify(e, SV_LIT("Not on a table row"), EDITOR_NOTIFY_WARN);
        return;
    }
    int top = row;
    while (top > 0 && md_is_table_row(line_at(ed_buf(e), top - 1))) top--;
    int bot = row;
    const int n = buf_line_count(ed_buf(e));
    while (bot < n - 1 && md_is_table_row(line_at(ed_buf(e), bot + 1))) bot++;
    StrList newlines = STRLIST_INIT;
    for (int i = top; i <= bot; i++) {
        MdTableRowResult pr = parse_md_table_row(line_at(ed_buf(e), i));
        const StrView suffix = pr.is_sep ? SV_LIT("---|") : SV_LIT(" |");
        md_table_row_result_free(&pr);
        const StrView line = line_at(ed_buf(e), i);
        size_t end = line.len;
        while (end > 0 && isspace((unsigned char)line.ptr[end - 1])) end--;
        Str out = str_from(sv_sub(line, 0, end));
        str_append(&out, suffix);
        strlist_push(&newlines, str_view(&out));
        str_free(&out);
    }
    ed_replace_lines_for_lua(e, top, bot + 1, &newlines);
    ed_md_table_align(e);
    strlist_free(&newlines);
}

// One inline construct of a Markdown line, as mepml's element: `**x**` is
// `bold`, `` `x` `` `verbatim`, `[x](url)` `link`, `<u>x</u>` `underline`
// ... -- what mep's Markdown export writes each mepml inline as, read
// back, so the document and its export are drawn from one sheet.
typedef struct MdInlineSpan {
    int start, end;              // the whole construct
    int inner_start, inner_end;  // its text
    const char *element;         // (a string literal)
    bool tag;  // an HTML tag pair: its markers hide, its text stays in place (nesting inside is scanned too)
} MdInlineSpan;
typedef ARRAY(MdInlineSpan) MdInlineSpanList;

static bool md_is_word(char c) { return c != '\0' && (isalnum((unsigned char)c) || c == '_'); }

// (kTags.)
static const char *md_tag_element(StrView tag) {
    static const char *const kTags[][2] = {
        {"u", "underline"}, {"sup", "superscript"}, {"sub", "subscript"}, {"mark", "highlight"}, {"ins", "insert"},
        {"del", "delete"},  {"code", "mono"},       {"kbd", "mono"},      {"small", "small"},    {"big", "big"},
        {"s", "strike"},    {"strike", "strike"},   {"em", "italic"},     {"i", "italic"},       {"strong", "bold"},
        {"b", "bold"},
    };
    for (size_t k = 0; k < sizeof kTags / sizeof kTags[0]; k++)
        if (sv_eq_cstr(tag, kTags[k][0])) return kTags[k][1];
    return NULL;
}

static void md_span_push(MdInlineSpanList *spans, int start, int end, int inner_start, int inner_end, const char *element,
                         bool tag) {
    MdInlineSpan sp = {start, end, inner_start, inner_end, element, tag};
    array_push(spans, sp);
}

// A single-pass scanner (not two independent regexes, specifically so
// `**bold**` can't also be misparsed as `*bold*` wrapped in stray `*`s):
// code spans, `**`/`__` bold, `*`/`_` italic (with the same
// mid-identifier exclusion OrgHighlightEmphasis uses), `~~` strike,
// `[text](url)` / `[text][ref]` links, and the inline HTML the Markdown
// export falls back to for what Markdown has no syntax for.
static MdInlineSpanList scan_md_inline_spans(StrView line) {
    MdInlineSpanList spans = ARRAY_INIT;
    const int n = (int)line.len;
    int i = 0;
    while (i < n) {
        const char c0 = line.ptr[i];
        const char c1 = sv_at(line, i + 1);
        if (c0 == '\\' && i + 1 < n) {  // an escaped character is text
            i += 2;
            continue;
        }
        if (c0 == '`') {
            int k = 0;
            while (sv_at(line, i + k) == '`') ++k;
            // The next run of exactly k backticks closes it.
            int j = i + k, close = -1;
            while (j < n) {
                if (line.ptr[j] != '`') {
                    ++j;
                    continue;
                }
                int m = 0;
                while (sv_at(line, j + m) == '`') ++m;
                if (m == k) {
                    close = j;
                    break;
                }
                j += m;
            }
            if (close < 0) {
                i += k;
                continue;
            }
            md_span_push(&spans, i, close + k, i + k, close, "verbatim", false);
            i = close + k;
            continue;
        }
        if ((c0 == '*' && c1 == '*') || (c0 == '_' && c1 == '_') || (c0 == '~' && c1 == '~')) {
            const char two[2] = {c0, c1};
            const size_t close = sv_find(line, sv_make(two, 2), (size_t)i + 2);
            if (close != SV_NPOS && (int)close > i + 2 && !(c0 == '_' && md_is_word(sv_at(line, (long)close + 2)))) {
                md_span_push(&spans, i, (int)close + 2, i + 2, (int)close, c0 == '~' ? "strike" : "bold", false);
                i = (int)close + 2;
            } else {
                i += 2;
            }
            continue;
        }
        if (c0 == '*' || c0 == '_') {
            const char before = sv_at(line, i - 1);
            long close = -1;
            if (!md_is_word(before) && c1 != ' ' && c1 != '\0') {
                size_t s = (size_t)i + 1;
                while ((s = sv_find_char(line, c0, s)) != SV_NPOS) {
                    if (line.ptr[s - 1] != ' ' && !(c0 == '_' && md_is_word(sv_at(line, (long)s + 1))) &&
                        !(c0 == '*' && sv_at(line, (long)s + 1) == '*'))
                        break;
                    ++s;
                }
                if (s != SV_NPOS) close = (long)s;
            }
            if (close >= 0 && close > i + 1) {
                md_span_push(&spans, i, (int)close + 1, i + 1, (int)close, "italic", false);
                i = (int)close + 1;
            } else {
                i++;
            }
            continue;
        }
        if (c0 == '!' && c1 == '[') {
            // An image: left as it is (the picture is drawn elsewhere, if at all).
            const size_t closeb = sv_find(line, SV_LIT("]("), (size_t)i + 2);
            const size_t closep = closeb == SV_NPOS ? closeb : sv_find_char(line, ')', closeb + 2);
            i = closep == SV_NPOS ? i + 2 : (int)closep + 1;
            continue;
        }
        if (c0 == '[') {
            // (Not a footnote reference `[^1]`, nor a checkbox.)
            const size_t closeb = sv_find_char(line, ']', (size_t)i + 1);
            const char after = closeb != SV_NPOS ? sv_at(line, (long)closeb + 1) : '\0';
            if (closeb != SV_NPOS && (after == '(' || after == '[') && c1 != '^') {
                const size_t closer = sv_find_char(line, after == '(' ? ')' : ']', closeb + 2);
                if (closer != SV_NPOS && closeb > (size_t)i + 1) {
                    md_span_push(&spans, i, (int)closer + 1, i + 1, (int)closeb, "link", false);
                    i = (int)closer + 1;
                    continue;
                }
            }
            i++;
            continue;
        }
        if (c0 == '<' && isalpha((unsigned char)c1)) {
            size_t j = (size_t)i + 1;
            while (j < line.len && isalpha((unsigned char)line.ptr[j])) ++j;
            const StrView tag = sv_sub(line, (size_t)i + 1, j - (size_t)i - 1);
            const char *element = md_tag_element(tag);
            if (element && j < line.len && line.ptr[j] == '>') {
                Str closing = str_from(SV_LIT("</"));
                str_append(&closing, tag);
                str_push(&closing, '>');
                const size_t close = sv_find(line, str_view(&closing), j + 1);
                const size_t closing_len = closing.len;
                str_free(&closing);
                if (close != SV_NPOS) {
                    md_span_push(&spans, i, (int)(close + closing_len), (int)j + 1, (int)close, element, true);
                    i = (int)j + 1;  // scan on inside the tag
                    continue;
                }
            }
            i++;
            continue;
        }
        i++;
    }
    return spans;
}

// A fenced code block's opener: up to three spaces, three or more backticks
// or tildes, then an info string (a backtick fence's may not hold a
// backtick). `*fence` is the fence run, `*info` what follows it (both
// replaced on success, untouched otherwise).
static bool md_fence_open(StrView line, Str *fence, Str *info) {
    Str f = STR_INIT, i = STR_INIT;
    const bool ok = editor_md_fence_open(line, &f, &i);
    if (ok) {
        str_free(fence);
        *fence = f;
        str_free(info);
        *info = i;
    } else {
        str_free(&f);
        str_free(&i);
    }
    return ok;
}

// ... and its closer: the same character, at least as many, nothing else.
static bool md_fence_close(StrView line, StrView fence) { return editor_md_fence_close(line, fence); }

// A thematic break: three or more `-`, `*` or `_` (one kind, blanks
// between allowed) and nothing else. `*from`/`*to` bound the marks.
static bool md_rule_line(StrView line, int *from, int *to) {
    size_t i = 0;
    while (i < line.len && i < 3 && line.ptr[i] == ' ') ++i;
    if (i >= line.len) return false;
    const char c = line.ptr[i];
    if (c != '-' && c != '*' && c != '_') return false;
    int count = 0;
    size_t last = i;
    for (size_t j = i; j < line.len; ++j) {
        if (line.ptr[j] == c) {
            ++count;
            last = j;
        } else if (line.ptr[j] != ' ' && line.ptr[j] != '\t') {
            return false;
        }
    }
    if (count < 3) return false;
    *from = (int)i;
    *to = (int)last + 1;
    return true;
}

// The language of a Markdown fence's info string: its first word, with a
// mepml-style `{lang, opts}` or `{opts}` brace group read past.
Str MdFenceLang(StrView info) { return str_from(editor_md_fence_lang(info)); }

bool MdFenceOpenLine(StrView line, Str *fence, Str *info) { return md_fence_open(line, fence, info); }

static int int_pair_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const EdIntPair *x = a, *y = b;
    if (x->first != y->first) return x->first < y->first ? -1 : 1;
    if (x->second != y->second) return x->second < y->second ? -1 : 1;
    return 0;
}

static int cell_link_start_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OrgDocTableCellLink *x = a, *y = b;
    return x->start < y->start ? -1 : (y->start < x->start ? 1 : 0);
}

// out_pos: where byte `byte` of the cell lands in the drawn text.
static int md_cell_out_pos(const EdIntPairList *removed, int byte) {
    int gone = 0;
    for (size_t k = 0; k < removed->len; k++) {
        const EdIntPair *r = &removed->items[k];
        if (r->second <= byte) gone += r->second - r->first;
        else if (r->first < byte) gone += byte - r->first;
    }
    return byte - gone;
}

// A Markdown table cell as it is drawn (the Markdown counterpart of
// OrgTableCellDisplayText, for ed_org_table_wrap_scan): with `conceal`,
// its inline markup stood down to its text -- a link to its text, a code
// span or emphasis to what is inside, an HTML tag pair to what it wraps
// -- each span reported with the look `styles` gives its element.
Str edh_md_table_cell_display_text(StrView cell, bool conceal, OrgDocTableCellLinkArray *links, const StrView *style_names,
                                   const OrgDocCellEmphasisStyle *styles, size_t style_count) {
    if (links) org_table_cell_links_free(links);
    if (!conceal) return str_from(cell);
    MdInlineSpanList spans = scan_md_inline_spans(cell);
    if (spans.len == 0) {
        array_free(&spans);
        return str_from(cell);
    }
    // Bytes the drawn text leaves out (markers, tags, a link's target).
    EdIntPairList removed = ARRAY_INIT;
    for (size_t k = 0; k < spans.len; k++) {
        const MdInlineSpan *sp = &spans.items[k];
        EdIntPair a = {sp->start, sp->inner_start}, b = {sp->inner_end, sp->end};
        array_push(&removed, a);
        array_push(&removed, b);
    }
    sort_like_std(removed.items, removed.len, sizeof *removed.items, int_pair_cmp, NULL);
    Str out = STR_INIT;
    int pos = 0;
    for (size_t k = 0; k < removed.len; k++) {
        const EdIntPair *r = &removed.items[k];
        if (r->first < pos) continue;
        str_append(&out, sv_sub(cell, (size_t)pos, (size_t)(r->first - pos)));
        pos = r->second;
    }
    {
        const size_t from = (size_t)(pos < (int)cell.len ? pos : (int)cell.len);
        str_append(&out, sv_tail(cell, from));
    }
    if (links) {
        for (size_t k = 0; k < spans.len; k++) {
            const MdInlineSpan *sp = &spans.items[k];
            OrgDocTableCellLink span;
            memset(&span, 0, sizeof span);
            span.start = md_cell_out_pos(&removed, sp->inner_start);
            span.end = md_cell_out_pos(&removed, sp->inner_end);
            span.concealed = true;
            if (strcmp(sp->element, "link") == 0) {
                // `[text](url)` / `[text][ref]`: what follows the text, less its brackets.
                const StrView tail = sv_sub(cell, (size_t)sp->inner_end, (size_t)(sp->end - sp->inner_end));
                if (tail.len > 3) str_set(&span.target, sv_sub(tail, 2, tail.len - 3));
                if (span.target.len == 0) str_set(&span.target, SV_LIT("#"));
            }
            if (style_names) {
                for (size_t si = 0; si < style_count; si++) {
                    if (!sv_eq_cstr(style_names[si], sp->element)) continue;
                    str_set(&span.hl, styles[si].hl);
                    span.bold = styles[si].bold;
                    span.italic = styles[si].italic;
                    span.underline = styles[si].underline;
                    span.strike = styles[si].strike;
                    break;
                }
            }
            if (span.end > span.start) array_push(links, span);
            else org_table_cell_link_free(&span);
        }
        sort_like_std(links->items, links->len, sizeof *links->items, cell_link_start_cmp, NULL);
    }
    array_free(&removed);
    array_free(&spans);
    return out;
}

bool MdFenceCloseLine(StrView line, StrView fence) { return md_fence_close(line, fence); }

// One prose row of ed_md_conceal: its rule, list marker and inline markup.
static void md_conceal_row(EditorState *e, int ns, int row, StrView line, bool conceal_row,
                           const MepmlElement *paragraph) {
    const StrView media = SV_LIT("md");
    int rule_from = 0, rule_to = 0;
    if (md_rule_line(line, &rule_from, &rule_to)) {
        ed_doc_rule_decorations(e, ns, row, rule_from, rule_to, conceal_row, media);
        return;
    }
    DocListMarkerArgs args;
    doc_list_marker_args_init(&args);
    args.conceal = conceal_row;
    args.star_bullets = true;
    str_set(&args.media, media);
    ed_doc_list_marker_decorations(e, ns, row, line, &args);
    doc_list_marker_args_free(&args);
    MdInlineSpanList spans = scan_md_inline_spans(line);
    for (size_t k = 0; k < spans.len; k++) {
        const MdInlineSpan *sp = &spans.items[k];
        MepmlElement element;
        mepml_element_make(&element, sv_from_cstr(sp->element));
        const MepmlComputed *st = doc_style2(e, paragraph, &element, NULL, media);
        const StrView inner = sv_sub(line, (size_t)sp->inner_start, (size_t)(sp->inner_end - sp->inner_start));
        const int start = sp->start, end = sp->end, inner_start = sp->inner_start, inner_end = sp->inner_end;
        const EdIntPair markers[2] = {{start, inner_start}, {inner_end, end}};
        if (sp->tag) {
            // The tags hide (pure concealment, no replacement text);
            // the text between them is styled where it is, so what is
            // nested inside it can be scanned on its own.
            if (conceal_row) {
                for (size_t mi = 0; mi < 2; mi++) {
                    Decoration d;
                    editor_decoration_init(&d);
                    d.row = row;
                    d.col_start = markers[mi].first;
                    d.col_end = markers[mi].second;
                    d.virt_overlay = true;
                    d.conceal = true;
                    d.priority = 10;
                    ed_add_decoration(e, ns, d);
                }
                add_styled_source(e, ns, row, inner_start, inner_end, st, NULL, 0, st);
            } else {
                Str msrc = media_source(media);
                const MepmlComputed *markup = doc_style2(e, paragraph, &element, "markup", str_view(&msrc));
                str_free(&msrc);
                add_styled_source(e, ns, row, inner_start, inner_end, st, markers, 2, markup);
            }
            mepml_element_free(&element);
            continue;
        }
        if (conceal_row) {
            add_styled_overlay(e, ns, row, start, end, inner, st);
        } else {
            Str msrc = media_source(media);
            const MepmlComputed *markup = doc_style2(e, paragraph, &element, "markup", str_view(&msrc));
            str_free(&msrc);
            add_styled_source(e, ns, row, inner_start, inner_end, st, markers, 2, markup);
        }
        mepml_element_free(&element);
    }
    array_free(&spans);
}

static void md_conceal_remember(EditorState *e, int ns) {
    BufferCore *buf = ed_buf(e);
    MdRowScanState *st = &e->md_row_scan_;
    buffer_content_key_free(&st->key);
    st->key = ed_content_key_of(e, buf);
    st->buffer_id = ed_current_buffer_id(e);
    st->ns = ns;
    st->theme_epoch = e->theme_epoch_;
    st->conceal_on = e->org_conceal_visible_;
    st->view = buf->mepml_view;
    const DecorationList *have = editor_decorations_find(&buf->decorations, ns);
    st->decorations = have ? have->len : 0;
    st->valid = true;
}

bool ed_md_conceal_moved(EditorState *e, int ns, int from, int to) {
    BufferCore *buf = ed_buf(e);
    const MdRowScanState *st = &e->md_row_scan_;
    const int n = buf_line_count(buf);
    if (!st->valid || st->buffer_id != ed_current_buffer_id(e) || st->ns != ns || st->theme_epoch != e->theme_epoch_ ||
        st->conceal_on != e->org_conceal_visible_ || st->view != buf->mepml_view || st->skipped.len != (size_t)n ||
        from < 0 || to < 0 || from >= n || to >= n)
        return false;
    DecorationList *have = editor_decorations_find(&buf->decorations, ns);
    if ((have ? have->len : 0) != st->decorations) return false;
    BufferContentKey key = ed_content_key_of(e, buf);
    const bool same = buffer_content_key_equal(&st->key, &key);
    buffer_content_key_free(&key);
    if (!same) return false;
    if (st->view || !st->conceal_on) return true;  // no row steps aside for the cursor
    int items[2] = {from, to};
    const EdIntList rows = {items, from == to ? 1 : 2, 2};
    if (have) {
        size_t keep = 0;
        for (size_t k = 0; k < have->len; k++) {
            const int r = have->items[k].row;
            if (r == from || r == to) editor_decoration_free(&have->items[k]);
            else if (keep != k) have->items[keep++] = have->items[k];
            else keep++;
        }
        have->len = keep;
        have->indexed = false;
    }
    MepmlElement paragraph;
    mepml_element_make(&paragraph, SV_LIT("paragraph"));
    for (size_t k = 0; k < rows.len; k++)
        if (!st->skipped.items[items[k]])
            md_conceal_row(e, ns, items[k], line_at(buf, items[k]), items[k] != to, &paragraph);
    mepml_element_free(&paragraph);
    ed_doc_conceal_runs_rebuild_rows(e, &rows);
    md_conceal_remember(e, ns);
    return true;
}

void ed_md_conceal(EditorState *e, int ns) {
    BufferCore *buf = ed_buf(e);
    {
        Str ft = LspFiletype(str_view(&buf->filename));
        const bool md = IsMarkdownFiletype(str_view(&ft));
        str_free(&ft);
        if (!md) return;
    }
    int cur_row = 0, col = 0;
    ed_get_cursor_for_lua(e, &cur_row, &col);
    // View mode (Buffer::mepml_view, :MarkdownViewToggle): no row is the
    // cursor's, and concealment is on whatever the org toggle says.
    if (buf->mepml_view) cur_row = -1;
    const bool conceal_on = e->org_conceal_visible_ || buf->mepml_view;
    const StrView media = SV_LIT("md");
    MepmlElement paragraph;
    mepml_element_make(&paragraph, SV_LIT("paragraph"));
    // Headings: which rows are one (ed_heading_level_for_row), and
    // their size and look from the sheet (DocHeadingStyle).
    editor_org_row_map_clear(&buf->mepml_heading_rows, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_heading_scale, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_heading_look, mepml_heading_look_entry_free);
    Str fence = STR_INIT;
    bool in_frontmatter = false;
    const int n = buf_line_count(buf);
    EdByteList skipped = ARRAY_INIT;
    array_resize(&skipped, (size_t)n);
    if (n) memset(skipped.items, 1, (size_t)n);
    for (int row = 0; row < n; row++) {
        const StrView line = line_at(buf, row);
        if (fence.len != 0) {
            if (md_fence_close(line, str_view(&fence))) str_clear(&fence);
            continue;
        }
        if (row == 0 && sv_eq_cstr(line, "---")) {
            in_frontmatter = true;
            continue;
        }
        if (in_frontmatter) {
            if (sv_eq_cstr(line, "---") || sv_eq_cstr(line, "...")) in_frontmatter = false;
            continue;
        }
        Str info = STR_INIT;
        const bool fence_open = md_fence_open(line, &fence, &info);
        str_free(&info);
        if (fence_open) continue;
        const int level = MdHeadingLevel(line);
        if (level > 0) {
            // (Drawn scaled by DrawPane, where a column-anchored overlay
            // would land in the wrong place: its inline markup stays.)
            MepmlRowIntEntry *he = editor_org_row_map_put(&buf->mepml_heading_rows, row, sizeof(MepmlRowIntEntry),
                                                          mepml_row_int_entry_init, NULL);
            he->value = level;
            ed_doc_heading_style(e, buf, row, level, media);
            continue;
        }
        skipped.items[row] = 0;
        md_conceal_row(e, ns, row, line, conceal_on && row != cur_row, &paragraph);
    }
    str_free(&fence);
    mepml_element_free(&paragraph);
    e->doc_conceal_namespaces_[0] = ns;
    ed_doc_conceal_runs_rebuild(e);
    array_free(&e->md_row_scan_.skipped);
    e->md_row_scan_.skipped = skipped;
    md_conceal_remember(e, ns);
}

// One decoration's concealed run, if it is one (DocConcealRunsRebuild's
// filter), appended to Buffer::mepml_row_conceal.
static void doc_conceal_add_run(BufferCore *buf, const Decoration *d) {
    if (d->whole_line || !d->virt_overlay || (d->virt_text.len == 0 && !d->conceal) || d->virt_text_eol) return;
    if (d->col_end <= d->col_start) return;
    int cp = 0;
    for (size_t k = 0; k < d->virt_text.len; k++) cp += ((unsigned char)d->virt_text.ptr[k] & 0xC0) != 0x80;
    editor_mepml_conceal_add(buf, d->row, d->col_start, d->col_end, cp);
}

// What each row of an Org or Markdown buffer conceals (Buffer::mepml_row_conceal),
// from the overlays the document scans emitted (their namespaces are
// remembered as they run): what ed_wrap_len_for_row soft-wraps a row by,
// so a line whose markup collapsed wraps where it is drawn, not where its
// source would -- as a mepml row does (ed_mepml_scan).
void ed_doc_conceal_runs_rebuild(EditorState *e) {
    BufferCore *buf = ed_buf(e);
    {
        Str ft = LspFiletype(str_view(&buf->filename));
        const bool mepml = sv_eq_cstr(str_view(&ft), "mepml");
        str_free(&ft);
        if (mepml) return;  // (its scan's own)
    }
    editor_org_row_map_clear(&buf->mepml_row_conceal, mepml_conceal_entry_free);
    for (size_t k = 0; k < sizeof e->doc_conceal_namespaces_ / sizeof e->doc_conceal_namespaces_[0]; k++) {
        const int ns = e->doc_conceal_namespaces_[k];
        if (ns < 0) continue;
        const DecorationList *found = editor_decorations_find(&buf->decorations, ns);
        if (!found) continue;
        for (size_t di = 0; di < found->len; di++) doc_conceal_add_run(buf, &found->items[di]);
    }
    editor_mepml_conceal_sort_all(buf);
}

void ed_doc_conceal_runs_rebuild_rows(EditorState *e, const EdIntList *rows) {
    BufferCore *buf = ed_buf(e);
    {
        Str ft = LspFiletype(str_view(&buf->filename));
        const bool mepml = sv_eq_cstr(str_view(&ft), "mepml");
        str_free(&ft);
        if (mepml) return;
    }
    for (size_t k = 0; k < rows->len; k++)
        editor_org_row_map_remove(&buf->mepml_row_conceal, rows->items[k], mepml_conceal_entry_free);
    for (size_t k = 0; k < sizeof e->doc_conceal_namespaces_ / sizeof e->doc_conceal_namespaces_[0]; k++) {
        const int ns = e->doc_conceal_namespaces_[k];
        if (ns < 0) continue;
        const DecorationList *found = editor_decorations_find(&buf->decorations, ns);
        if (!found) continue;
        for (size_t di = 0; di < found->len; di++) {
            const Decoration *d = &found->items[di];
            if (!int_list_contains(rows, d->row)) continue;
            doc_conceal_add_run(buf, d);
        }
    }
    for (size_t k = 0; k < rows->len; k++) editor_mepml_conceal_sort_row(buf, rows->items[k]);
}

// --- Completion helpers -------------------------------------------------------

StrList ed_completion_scan_buffer_words(EditorState *e, StrView prefix) {
    // ORDER: `seen` was a std::unordered_set used only for membership; the
    // result's order is the scan's, as in C++.
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    StrList words = STRLIST_INIT;
    const BufferCore *buf = ed_buf_2(e);
    const int n = buf_line_count(buf);
    for (int i = 0; i < n; i++) {
        const StrView line = line_at(buf, i);
        size_t j = 0;
        const size_t len = line.len;
        while (j < len) {
            if (isalnum((unsigned char)line.ptr[j]) || line.ptr[j] == '_') {
                size_t start = j;
                while (j < len && (isalnum((unsigned char)line.ptr[j]) || line.ptr[j] == '_')) j++;
                const StrView w = sv_sub(line, start, j - start);
                if (w.len > prefix.len && sv_starts_with(w, prefix) && !strmap_has(&seen, w)) {
                    strmap_put(&seen, w, NULL);
                    strlist_push(&words, w);
                }
            } else {
                j++;
            }
        }
    }
    strmap_free(&seen);
    return words;
}

// ctx contains "word" immediately followed by exactly one whitespace
// character somewhere -- mep_completion_path_prefix's own
// ctx:find('import%s')/ctx:find('from%s') (a bare %s, not %s*, so this is
// a plain substring-then-one-whitespace-char search, not a general regex).
static bool find_word_followed_by_space(StrView s, StrView word) {
    size_t pos = 0;
    while ((pos = sv_find(s, word, pos)) != SV_NPOS) {
        size_t after = pos + word.len;
        if (after < s.len && isspace((unsigned char)s.ptr[after])) return true;
        pos++;
    }
    return false;
}

// ctx:find('require%s*%(%s*$') -- does ctx, ignoring trailing whitespace,
// end with "require", optional whitespace, then "("?
static bool ends_with_require_call_open(StrView ctx) {
    size_t end = ctx.len;
    while (end > 0 && isspace((unsigned char)ctx.ptr[end - 1])) end--;
    if (end == 0 || ctx.ptr[end - 1] != '(') return false;
    end--;
    while (end > 0 && isspace((unsigned char)ctx.ptr[end - 1])) end--;
    static const char kRequire[] = "require";
    const size_t klen = sizeof kRequire - 1;
    if (end < klen) return false;
    return memcmp(ctx.ptr + end - klen, kRequire, klen) == 0;
}

CompletionPathPrefix ed_completion_path_prefix_for(EditorState *e, StrView prefix, int col, StrView line) {
    (void)e;
    CompletionPathPrefix result;
    completion_path_prefix_init(&result);
    int start = col - 1 - (int)prefix.len;
    if (start < 0) start = 0;
    const StrView before = sv_sub(line, 0, (size_t)start < line.len ? (size_t)start : line.len);
    char trigger = before.len == 0 ? '\0' : before.ptr[before.len - 1];
    bool is_path_dot = false;
    if (trigger == '.') {
        char prev = before.len >= 2 ? before.ptr[before.len - 2] : '\0';
        is_path_dot = !(isalnum((unsigned char)prev) || prev == '_');
    }
    if (trigger == '/' || is_path_dot) {
        size_t p = before.len;
        while (p > 0) {
            char c = before.ptr[p - 1];
            if (isalnum((unsigned char)c) || c == '_' || c == '.' || c == '-' || c == '/') {
                p--;
            } else {
                break;
            }
        }
        const StrView token = sv_tail(before, p);
        const size_t slash = sv_rfind_char(token, '/');
        result.found = true;
        str_set(&result.dir, slash == SV_NPOS ? SV_LIT(".") : sv_sub(token, 0, slash + 1));
        str_set(&result.base, prefix);
        return result;
    }
    if (trigger == '"' || trigger == '\'') {
        const StrView without_quote = sv_sub(before, 0, before.len - 1);
        const StrView ctx = without_quote.len > 40 ? sv_tail(without_quote, without_quote.len - 40) : without_quote;
        if (ends_with_require_call_open(ctx) || find_word_followed_by_space(ctx, SV_LIT("import")) ||
            find_word_followed_by_space(ctx, SV_LIT("from"))) {
            result.found = true;
            str_set(&result.dir, SV_LIT("."));
            str_set(&result.base, prefix);
        }
    }
    return result;
}

// --- Snippets -------------------------------------------------------------------

static bool snip_eq(SnipPos a, SnipPos b) { return a.row == b.row && a.col == b.col; }
static bool snip_lt(SnipPos a, SnipPos b) { return a.row < b.row || (a.row == b.row && a.col < b.col); }
static bool snip_le(SnipPos a, SnipPos b) { return !snip_lt(b, a); }
static CursorPos snip_cursor(SnipPos p) {
    CursorPos c = {p.row, p.col};
    return c;
}
static SnippetBufferEdit snip_buffer_edit(const SnipEdit *ed) {
    SnippetBufferEdit edit = {snip_cursor(ed->start), snip_cursor(ed->old_end), snip_cursor(ed->new_end)};
    return edit;
}

static SnippetParseResult parse_snippet_body(const StrList *body) {
    StrView *source = body->len ? malloc(body->len * sizeof *source) : NULL;
    for (size_t i = 0; i < body->len; i++) source[i] = str_view(&body->items[i]);
    SnippetParseResult result;
    memset(&result, 0, sizeof result);
    editor_snippet_parse(source, body->len, &result);
    free(source);
    return result;
}

void ed_snippet_parse(const StrList *body, StrList *lines_out, SnippetStopList *stops_out, SnippetMirrorList *mirrors_out) {
    SnippetParseResult result = parse_snippet_body(body);
    strlist_free(lines_out);
    for (size_t i = 0; i < result.lines.len; i++) strlist_push(lines_out, str_view(&result.lines.items[i]));
    snippet_stop_list_free(stops_out);
    array_reserve(stops_out, result.fields.len);
    for (size_t i = 0; i < result.fields.len; ++i) {
        const SnippetParsedField *field = &result.fields.items[i];
        SnippetStop stop;
        snippet_stop_init(&stop);
        stop.num = field->number;
        stop.s.row = field->start.row;
        stop.s.col = field->start.col;
        stop.e.row = field->end.row;
        stop.e.col = field->end.col;
        for (size_t c = 0; c < field->choices.len; c++) strlist_push(&stop.choices, str_view(&field->choices.items[c]));
        array_push(stops_out, stop);
    }
    array_free(mirrors_out);
    array_reserve(mirrors_out, result.mirrors.len);
    for (size_t i = 0; i < result.mirrors.len; ++i) {
        const SnippetParsedMirror *mirror = &result.mirrors.items[i];
        SnippetMirror m;
        m.num = mirror->number;
        m.s.row = mirror->start.row;
        m.s.col = mirror->start.col;
        m.e.row = mirror->end.row;
        m.e.col = mirror->end.col;
        array_push(mirrors_out, m);
    }
    editor_snippet_parse_free(&result);
}

SnipPos ed_snippet_map_pos(SnipPos p, const SnipEdit *ed, bool right_gravity) {
    CursorPos position = snip_cursor(p);
    const SnippetBufferEdit edit = snip_buffer_edit(ed);
    editor_snippet_map_position(&position, &edit, right_gravity);
    SnipPos out = {position.row, position.col};
    return out;
}

bool ed_snippet_pos_valid(EditorState *e, SnipPos p) {
    if (e->snip_stack_.len == 0) return false;
    const int bid = array_last(&e->snip_stack_).buffer_id;
    if (bid < 0 || bid >= (int)e->buffers_.len) return false;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)bid);
    return p.row >= 0 && p.row < buf_line_count(buf) && p.col >= 0 && p.col <= (int)buf->lines.items[p.row].len;
}

void ed_snippet_take_snapshot(EditorState *e) {
    if (e->snip_stack_.len == 0) {
        strlist_free(&e->snip_snapshot_);
        return;
    }
    const int bid = array_last(&e->snip_stack_).buffer_id;
    if (bid < 0 || bid >= (int)e->buffers_.len) return;
    editor_snippet_snapshot(&e->snip_snapshot_, &ed_buffer_at_2(e, (size_t)bid)->lines);
}

// Moves every open session through one edit. Each session's current stop
// is the one being typed into: its start stays put and its end grows with
// an insertion at either edge. Every other stop and mirror moves as a
// whole past text inserted at its start (an empty one stays empty), and a
// session's region is anchored the same way as a current stop.
void ed_snippet_apply_edit(EditorState *e, const SnipEdit *ed) {
    const SnippetBufferEdit edit = snip_buffer_edit(ed);
    editor_snippet_sessions_apply(&e->snip_stack_, &edit);
}

void ed_snippet_clear(EditorState *e) {
    if (e->snip_ns_ >= 0) {
        for (size_t i = 0; i < e->snip_stack_.len; i++)
            ed_clear_namespace_in_buffer(e, e->snip_stack_.items[i].buffer_id, e->snip_ns_);
    }
    editor_snippet_sessions_truncate(&e->snip_stack_, 0);
    strlist_free(&e->snip_snapshot_);
    e->snip_select_pending_ = false;
}

void ed_snippet_sync(EditorState *e) {
    if (e->snip_stack_.len == 0) return;
    const int bid = array_last(&e->snip_stack_).buffer_id;
    if (bid < 0 || bid >= (int)e->buffers_.len || ed_buffer_at_2(e, (size_t)bid)->deleted) {
        ed_snippet_clear(e);
        return;
    }
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)bid);
    SnippetBufferEdit edit;
    memset(&edit, 0, sizeof edit);
    const bool here = ed_cur_pane(e)->buffer_id == bid;
    const CursorPos cursor = ed_cur_pane(e)->cursor;
    const SnipPos hint = {cursor.row, cursor.col};
    bool changed = editor_snippet_diff(&e->snip_snapshot_, &buf->lines, here ? &cursor : NULL, &edit);
    if (changed) {
        // An edit that reaches across a snippet's edge, or replaces all of
        // it (undo, `dd`, the buffer rewritten wholesale), ends that
        // session and every one nested in it. Typing inside, or right at
        // an edge, does not.
        for (size_t i = 0; i < e->snip_stack_.len; i++) {
            const SnippetSession *ss = &e->snip_stack_.items[i];
            if (editor_snippet_crosses_region(&edit, snip_cursor(ss->region_s), snip_cursor(ss->region_e))) {
                for (size_t j = i; j < e->snip_stack_.len; j++)
                    ed_clear_namespace_in_buffer(e, e->snip_stack_.items[j].buffer_id, e->snip_ns_);
                editor_snippet_sessions_truncate(&e->snip_stack_, i);
                e->snip_select_pending_ = false;
                break;
            }
        }
        if (e->snip_stack_.len == 0) {
            strlist_free(&e->snip_snapshot_);
            return;
        }
        const SnipEdit ed = {{edit.start.row, edit.start.col},
                             {edit.old_end.row, edit.old_end.col},
                             {edit.new_end.row, edit.new_end.col}};
        ed_snippet_apply_edit(e, &ed);
        ed_snippet_take_snapshot(e);
        // A session whose text is gone entirely (undone, deleted) is over;
        // so is any session a stray edit left pointing outside the buffer.
        while (e->snip_stack_.len != 0) {
            const SnippetSession *top = &array_last(&e->snip_stack_);
            bool ok = snip_lt(top->region_s, top->region_e) && ed_snippet_pos_valid(e, top->region_s) &&
                      ed_snippet_pos_valid(e, top->region_e);
            for (size_t k = 0; k < top->stops.len; k++) {
                const SnippetSessionStop *st = &top->stops.items[k];
                ok = ok && ed_snippet_pos_valid(e, st->s) && ed_snippet_pos_valid(e, st->e);
            }
            if (ok) break;
            ed_clear_namespace_in_buffer(e, top->buffer_id, e->snip_ns_);
            editor_snippet_sessions_truncate(&e->snip_stack_, e->snip_stack_.len - 1);
            e->snip_select_pending_ = false;
        }
        if (e->snip_stack_.len == 0) {
            strlist_free(&e->snip_snapshot_);
            return;
        }
        ed_snippet_update_mirrors(e);
    }
    if (e->snip_select_pending_) {
        const SnippetSession *top = &array_last(&e->snip_stack_);
        const SnippetSessionStop *st = &top->stops.items[top->index];
        if (!here || !snip_eq(hint, st->e) || snip_eq(st->s, st->e) || e->mode_ != EDITOR_MODE_INSERT) {
            e->snip_select_pending_ = false;
            changed = true;
        }
    }
    if (changed) ed_snippet_refresh_decorations(e);
}

Str ed_snippet_range_text(EditorState *e, SnipPos s, SnipPos e_) {
    if (e->snip_stack_.len == 0 || snip_lt(e_, s)) return (Str)STR_INIT;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)array_last(&e->snip_stack_).buffer_id);
    const MotionRange range = {{s.row, s.col}, {e_.row, e_.col}};
    return editor_motion_extract_range(buf, range, false);
}

// Replaces [s, e) of the session buffer with `text` -- the engine's own
// edits (placeholder removal, mirror copies, choice cycling). They go
// straight into the line vector, without an undo step of their own: they
// happen mid-Insert, and the Insert session's undo entry already covers
// them. `target`, if given, is the stop or mirror being rewritten: it takes
// the new text exactly rather than the default gravity.
void ed_snippet_replace_range(EditorState *e, SnipPos s, SnipPos e_, StrView text, SnippetSessionStop *target,
                              SnippetSessionMirror *mirror_target) {
    BufferCore *buf = ed_buffer_at(e, (size_t)array_last(&e->snip_stack_).buffer_id);
    SnippetBufferEdit edit;
    memset(&edit, 0, sizeof edit);
    editor_snippet_replace(buf, snip_cursor(s), snip_cursor(e_), text, &edit);
    const SnipEdit ed = {s, e_, {edit.new_end.row, edit.new_end.col}};
    const int delta = ed.new_end.row - e_.row;
    if (delta != 0 && ed_cur_pane(e)->buffer_id == array_last(&e->snip_stack_).buffer_id) {
        ed_shift_marks_for_line_edit(e, s.row + 1, delta);
        ed_shift_folds_for_line_edit(e, s.row + 1, delta);
        ed_shift_decorations_for_line_edit(e, s.row + 1, delta);
    }
    buf->modified = true;
    e->change_epoch_++;
    ed_snippet_apply_edit(e, &ed);
    if (target) {
        target->s = ed.start;
        target->e = ed.new_end;
    }
    if (mirror_target) {
        mirror_target->s = ed.start;
        mirror_target->e = ed.new_end;
    }
    // The cursor rides the same edit when it sits in this buffer.
    if (ed_cur_pane(e)->buffer_id == array_last(&e->snip_stack_).buffer_id) {
        CursorPos *c = &ed_cur_pane(e)->cursor;
        const SnipPos at = {c->row, c->col};
        SnipPos cp = ed_snippet_map_pos(at, &ed, true);
        c->row = cp.row;
        c->col = cp.col;
    }
    ed_snippet_take_snapshot(e);
}

void ed_snippet_update_mirrors(EditorState *e) {
    for (size_t si = 0; si < e->snip_stack_.len; si++) {
        for (size_t mi = 0; mi < e->snip_stack_.items[si].mirrors.len; mi++) {
            SnippetSession *ss = &e->snip_stack_.items[si];
            SnippetSessionMirror *m = &ss->mirrors.items[mi];
            const SnippetSessionStop *src = NULL;
            for (size_t k = 0; k < ss->stops.len; k++) {
                if (ss->stops.items[k].num == m->num) src = &ss->stops.items[k];
            }
            if (!src) continue;
            Str want = ed_snippet_range_text(e, src->s, src->e);
            Str have = ed_snippet_range_text(e, m->s, m->e);
            const bool same = sv_eq(str_view(&have), str_view(&want));
            str_free(&have);
            if (!same) ed_snippet_replace_range(e, m->s, m->e, str_view(&want), NULL, m);
            str_free(&want);
        }
    }
}

void ed_snippet_refresh_decorations(EditorState *e) {
    if (e->snip_ns_ < 0) e->snip_ns_ = ed_create_namespace(e, SV_LIT("mep_snippet"));
    for (size_t i = 0; i < e->snip_stack_.len; i++)
        ed_clear_namespace_in_buffer(e, e->snip_stack_.items[i].buffer_id, e->snip_ns_);
    if (e->snip_stack_.len == 0) return;
    const SnippetSession *top = &array_last(&e->snip_stack_);
    const SnippetSessionStop *st = &top->stops.items[top->index];
    if (e->snip_select_pending_ && snip_lt(st->s, st->e)) {
        const BufferCore *buf = ed_buffer_at_2(e, (size_t)top->buffer_id);
        for (int r = st->s.row; r <= st->e.row; r++) {
            Decoration d;
            editor_decoration_init(&d);
            d.row = r;
            d.col_start = r == st->s.row ? st->s.col : 0;
            d.col_end = r == st->e.row ? st->e.col : (int)buf->lines.items[r].len;
            str_set(&d.hl_group, SV_LIT("Visual"));
            d.bg_fill = true;
            ed_add_decoration_to_buffer(e, top->buffer_id, e->snip_ns_, d);
        }
    }
    if (st->choices.len != 0) {
        Str hint = str_from(SV_LIT("  choice:"));
        for (size_t i = 0; i < st->choices.len; i++) {
            const StrView c = st->choices.items[i].len == 0 ? SV_LIT("(none)") : str_view(&st->choices.items[i]);
            if ((int)i == st->choice) {
                str_append(&hint, SV_LIT(" ["));
                str_append(&hint, c);
                str_push(&hint, ']');
            } else {
                str_push(&hint, ' ');
                str_append(&hint, c);
            }
        }
        str_append(&hint, SV_LIT("  (C-j/C-k)"));
        Decoration d;
        editor_decoration_init(&d);
        d.row = st->e.row;
        d.col_start = d.col_end = st->e.col;
        str_free(&d.virt_text);
        d.virt_text = hint;
        str_set(&d.virt_text_hl, SV_LIT("Comment"));
        d.virt_text_eol = true;
        ed_add_decoration_to_buffer(e, top->buffer_id, e->snip_ns_, d);
    }
}

void ed_snippet_go_to_stop(EditorState *e, int index) {
    SnippetSession *ss = &array_last(&e->snip_stack_);
    const int last = (int)ss->stops.len - 1;
    index = index < last ? index : last;
    index = index > 0 ? index : 0;
    ss->index = index;
    const SnippetSessionStop *st = &ss->stops.items[index];
    if (ed_cur_pane(e)->buffer_id == ss->buffer_id) {
        ed_cur_pane(e)->cursor.row = st->e.row;
        ed_cur_pane(e)->cursor.col = st->e.col;
    }
    if (st->num == 0) {
        // The exit point: this session is over. A parent, if any, stays on
        // the stop the child was expanded in.
        ed_clear_namespace_in_buffer(e, ss->buffer_id, e->snip_ns_);
        editor_snippet_sessions_truncate(&e->snip_stack_, e->snip_stack_.len - 1);
        e->snip_select_pending_ = false;
        if (e->snip_stack_.len == 0) strlist_free(&e->snip_snapshot_);
        ed_snippet_refresh_decorations(e);
        return;
    }
    e->snip_select_pending_ = snip_lt(st->s, st->e);
    ed_snippet_refresh_decorations(e);
}

void ed_snippet_splice(EditorState *e, int row, StrView before, StrView after, const StrList *body) {
    if (row < 0 || row >= buf_line_count(ed_buf(e))) return;
    ed_snippet_sync(e);
    if (e->snip_stack_.len != 0 && array_last(&e->snip_stack_).buffer_id != ed_cur_pane(e)->buffer_id) ed_snippet_clear(e);
    SnippetParseResult parsed = parse_snippet_body(body);
    StrList text = STRLIST_INIT;
    for (size_t i = 0; i < parsed.lines.len; i++) strlist_push(&text, str_view(&parsed.lines.items[i]));
    if (text.len == 0) strlist_push(&text, SV_LIT(""));
    size_t ws = 0;
    while (ws < before.len && (before.ptr[ws] == ' ' || before.ptr[ws] == '\t')) ws++;
    const StrView indent = sv_sub(before, 0, ws);
    StrList out_lines = STRLIST_INIT;
    for (size_t li = 0; li < text.len; li++) {
        Str line = str_from(li == 0 ? before : indent);
        str_append(&line, str_view(&text.items[li]));
        if (li + 1 == text.len) str_append(&line, after);
        array_push(&out_lines, line);
    }
    // The exact edit, for the sessions already open around this one: the
    // text between `before` and `after` on `row` became the expansion.
    Str old_line = str_from(line_at(ed_buf(e), row));
    SnipEdit ed;
    const bool exact = old_line.len >= before.len + after.len && sv_starts_with(str_view(&old_line), before) &&
                       sv_ends_with(str_view(&old_line), after);
    ed.start.row = row;
    ed.start.col = exact ? (int)before.len : 0;
    ed.old_end.row = row;
    ed.old_end.col = (int)(old_line.len - (exact ? after.len : 0));
    ed.new_end.row = row + (int)out_lines.len - 1;
    ed.new_end.col = (int)(array_last(&out_lines).len - (exact ? after.len : 0));
    if (out_lines.len == 1) {
        ed_set_line_for_lua(e, row, str_view(&out_lines.items[0]));
    } else {
        ed_replace_lines_for_lua(e, row, row + 1, &out_lines);
    }
    if (e->snip_stack_.len != 0) {
        // Anything still pending from before this splice was synced above,
        // so the splice itself is the only change since the snapshot.
        ed_snippet_apply_edit(e, &ed);
    }
    const SnippetBufferEdit edit = snip_buffer_edit(&ed);
    editor_snippet_session_push(&e->snip_stack_, &parsed, ed_cur_pane(e)->buffer_id, row, (int)before.len, (int)indent.len,
                                &edit);
    editor_snippet_parse_free(&parsed);
    e->snip_select_pending_ = false;
    ed_snippet_take_snapshot(e);
    ed_snippet_go_to_stop(e, 0);
    str_free(&old_line);
    strlist_free(&out_lines);
    strlist_free(&text);
}

void ed_snippet_jump(EditorState *e, int delta) {
    ed_snippet_sync(e);
    if (e->snip_stack_.len == 0) return;
    SnippetSession *ss = &array_last(&e->snip_stack_);
    int n = ss->index + delta;
    if (n < 0) {
        if (e->snip_stack_.len > 1) {
            // Back past a nested snippet's first stop: leave it for the
            // stop before the one it was expanded in.
            ed_clear_namespace_in_buffer(e, ss->buffer_id, e->snip_ns_);
            editor_snippet_sessions_truncate(&e->snip_stack_, e->snip_stack_.len - 1);
            SnippetSession *parent = &array_last(&e->snip_stack_);
            ed_snippet_go_to_stop(e, parent->index - 1 > 0 ? parent->index - 1 : 0);
            return;
        }
        n = 0;
    }
    ed_snippet_go_to_stop(e, n);
}

bool ed_snippet_active(EditorState *e) {
    ed_snippet_sync(e);
    while (e->snip_stack_.len != 0) {
        const SnippetSession *ss = &array_last(&e->snip_stack_);
        const SnipPos c = {ed_cur_pane(e)->cursor.row, ed_cur_pane(e)->cursor.col};
        if (ss->buffer_id == ed_cur_pane(e)->buffer_id && snip_le(ss->region_s, c) && snip_le(c, ss->region_e)) return true;
        ed_clear_namespace_in_buffer(e, ss->buffer_id, e->snip_ns_);
        editor_snippet_sessions_truncate(&e->snip_stack_, e->snip_stack_.len - 1);
        e->snip_select_pending_ = false;
    }
    strlist_free(&e->snip_snapshot_);
    return false;
}

bool ed_snippet_tab_jump(EditorState *e, bool back) {
    if (!ed_snippet_active(e)) return false;
    ed_snippet_jump(e, back ? -1 : 1);
    return true;
}

bool ed_snippet_choice_active(EditorState *e) {
    ed_snippet_sync(e);
    if (e->snip_stack_.len == 0 || array_last(&e->snip_stack_).buffer_id != ed_cur_pane(e)->buffer_id) return false;
    const SnippetSession *ss = &array_last(&e->snip_stack_);
    return ss->stops.items[ss->index].choices.len != 0;
}

bool ed_snippet_choice_cycle(EditorState *e, int dir) {
    if (!ed_snippet_choice_active(e)) return false;
    SnippetSession *ss = &array_last(&e->snip_stack_);
    SnippetSessionStop *st = &ss->stops.items[ss->index];
    editor_snippet_choose(st, dir);
    Str choice = str_from(str_view(&st->choices.items[st->choice]));
    ed_snippet_replace_range(e, st->s, st->e, str_view(&choice), st, NULL);
    str_free(&choice);
    ed_cur_pane(e)->cursor.row = st->e.row;
    ed_cur_pane(e)->cursor.col = st->e.col;
    ed_snippet_update_mirrors(e);
    e->snip_select_pending_ = snip_lt(st->s, st->e);
    ed_snippet_refresh_decorations(e);
    return true;
}

SnippetInfo ed_snippet_info_now(EditorState *e) {
    ed_snippet_sync(e);
    SnippetInfo info;
    memset(&info, 0, sizeof info);
    info.depth = (int)e->snip_stack_.len;
    if (e->snip_stack_.len == 0) return info;
    const SnippetSession *ss = &array_last(&e->snip_stack_);
    const SnippetSessionStop *st = &ss->stops.items[ss->index];
    info.num = st->num;
    info.s = st->s;
    info.e = st->e;
    info.selected = e->snip_select_pending_;
    info.choice = st->choices.len != 0;
    return info;
}

bool ed_snippet_before_insert_key(EditorState *e, int key) {
    // A raw control character (the 0x09 a Tab also queues as a char event)
    // inserts nothing -- InsertChar drops it -- so it must not count as
    // typing or deselect the placeholder the Tab just selected.
    if (key > 0 && key < 32) return false;
    if (key > 0) e->insert_typed_count_++;
    if (!e->snip_select_pending_) return false;
    ed_snippet_sync(e);
    if (!e->snip_select_pending_ || e->snip_stack_.len == 0) return false;
    const bool printable = key >= 32;
    const bool erase = key == kReplayBackspace || key == kReplayDelete;
    if (!printable && !erase) {
        e->snip_select_pending_ = false;
        ed_snippet_refresh_decorations(e);
        return false;
    }
    SnippetSession *ss = &array_last(&e->snip_stack_);
    SnippetSessionStop *st = &ss->stops.items[ss->index];
    e->snip_select_pending_ = false;
    ed_snippet_replace_range(e, st->s, st->e, SV_LIT(""), st, NULL);
    ed_cur_pane(e)->cursor.row = st->s.row;
    ed_cur_pane(e)->cursor.col = st->s.col;
    ed_snippet_update_mirrors(e);
    ed_snippet_refresh_decorations(e);
    return erase;
}
