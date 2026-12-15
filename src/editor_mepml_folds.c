// A mepml document's folds and tabs (editor_mepml.h): heading sections,
// the header, slides, boxes, columns, code blocks and their results, and
// the folds that show one tab of a `\tabs(` set at a time.

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "editor_bridge.h"
#include "editor_fold.h"
#include "editor_mepml.h"
#include "editor_mepml_present.h"
#include "editor_mepml_runs.h"
#include "editor_org_render.h"
#include "editor_state.h"
#include "folds.h"

void editor_mepml_tab_sets_free(EditorMepmlTabSets *sets) {
    for (size_t i = 0; i < sets->len; i++) {
        EditorMepmlTabSet *set = &sets->items[i];
        for (size_t k = 0; k < set->tabs.len; k++) str_free(&set->tabs.items[k].title);
        array_free(&set->tabs);
    }
    array_free(sets);
}

typedef struct MepmlOpenSet {
    bool tabs, tab, sound;
    EditorMepmlTabSet set;
} MepmlOpenSet;

static void mepml_open_set_free(MepmlOpenSet *o) {
    for (size_t k = 0; k < o->set.tabs.len; k++) str_free(&o->set.tabs.items[k].title);
    array_free(&o->set.tabs);
}

static int mepml_tab_set_cmp(const void *a, const void *b) {
    const EditorMepmlTabSet *x = a, *y = b;
    return x->open_row < y->open_row ? -1 : x->open_row > y->open_row;
}

void editor_mepml_tab_sets(const MepmlDocument *doc, EditorMepmlTabSets *out) {
    editor_mepml_tab_sets_free(out);
    // The boxes, columns and tabs open, innermost last.
    struct {
        MepmlOpenSet *items;
        size_t len, cap;
    } open = {NULL, 0, 0};
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len) continue;
        if (b->kind == MEPML_BLOCK_SLIDE_BEGIN || b->kind == MEPML_BLOCK_SLIDE_END) {
            // (A set left open ends with its slide: not shown as tabs.)
            for (size_t k = 0; k < open.len; k++) mepml_open_set_free(&open.items[k]);
            open.len = 0;
            continue;
        }
        const bool opens = (b->kind == MEPML_BLOCK_BOX_BEGIN && !b->box_closed) || b->kind == MEPML_BLOCK_LAYOUT_BEGIN;
        const bool closes = b->kind == MEPML_BLOCK_BOX_END || b->kind == MEPML_BLOCK_LAYOUT_END;
        if (closes) {
            if (open.len == 0) continue;
            MepmlOpenSet done = array_pop(&open);
            if (done.tab && open.len && array_last(&open).tabs && array_last(&open).set.tabs.len)
                array_last(&array_last(&open).set.tabs).close_row = b->line_end;
            if (done.tabs && done.sound && done.set.tabs.len) {
                done.set.close_row = b->line_end;
                array_push(out, done.set);
            } else {
                mepml_open_set_free(&done);
            }
            continue;
        }
        // Directly inside a set: a tab, or a comment; anything else and the
        // set is shown as written.
        const bool in_set = open.len && array_last(&open).tabs;
        const bool is_tab = b->kind == MEPML_BLOCK_LAYOUT_BEGIN && sv_eq(str_view(&b->keyword), SV_LIT("tab"));
        if (in_set) {
            MepmlOpenSet *top = &array_last(&open);
            if (is_tab) {
                EditorMepmlTab t = {b->line_start, b->line_start, STR_INIT};
                if (b->caption.len == 0) {
                    str_appendf(&t.title, "Tab %zu", top->set.tabs.len + 1);
                } else {
                    str_set(&t.title, str_view(&b->caption));
                }
                array_push(&top->set.tabs, t);
            } else if (b->kind != MEPML_BLOCK_COMMENT && b->kind != MEPML_BLOCK_CALLOUT) {
                top->sound = false;
            }
        }
        if (opens) {
            MepmlOpenSet o;
            memset(&o, 0, sizeof o);
            o.sound = true;
            o.tabs = b->kind == MEPML_BLOCK_LAYOUT_BEGIN && sv_eq(str_view(&b->keyword), SV_LIT("tabs"));
            o.tab = is_tab && in_set;
            o.set.open_row = b->line_start;
            array_push(&open, o);
        }
    }
    for (size_t k = 0; k < open.len; k++) mepml_open_set_free(&open.items[k]);
    array_free(&open);
    // (Each set opens on a row of its own: the order is total.)
    if (out->len > 1) qsort(out->items, out->len, sizeof *out->items, mepml_tab_set_cmp);
}

uint64_t editor_mepml_tabs_sig(const EditorMepmlTabSets *sets) {
    uint64_t h = sets->len;
#define MIX(v) (h ^= (uint64_t)(v) + UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2))
    for (size_t i = 0; i < sets->len; i++) {
        const EditorMepmlTabSet *set = &sets->items[i];
        MIX((uint64_t)(int64_t)set->open_row);
        MIX((uint64_t)(int64_t)set->close_row);
        for (size_t k = 0; k < set->tabs.len; k++) {
            MIX((uint64_t)(int64_t)set->tabs.items[k].open_row);
            MIX((uint64_t)(int64_t)set->tabs.items[k].close_row);
            MIX(editor_mepml_text_hash(str_view(&set->tabs.items[k].title)));
        }
    }
#undef MIX
    return h;
}

static void mepml_current_tab_sets(EditorState *editor, EditorMepmlTabSets *sets) {
    const EditorMepmlParse *e = editor_mepml_parse_entry(editor, editor_mepml_host_current_buffer(editor),
                                                         editor_mepml_host_current_core(editor), false);
    editor_mepml_tab_sets(&e->doc, sets);
}

// The row of the current pane's cursor when it shows the current buffer, else -1.
static int mepml_cursor_row(const EditorState *editor) {
    int pane_buffer = -1, row = -1;
    editor_mepml_host_pane_cursor(editor, &pane_buffer, &row);
    return pane_buffer == editor_mepml_host_current_buffer(editor) ? row : -1;
}

// The folds of `provider` as they are now, for a rebuild to keep their state.
static void mepml_folds_of(const BufferCore *buf, StrView provider, FoldList *out) {
    for (size_t i = 0; i < buf->folds.len; i++) {
        const FoldSpan *f = &buf->folds.items[i];
        if (sv_eq(str_view(&f->provider), provider)) folds_list_push(out, f->start_row, f->end_row, f->closed, provider);
    }
}

void editor_mepml_recompute_tab_folds(EditorState *editor) {
    BufferCore *buf = editor_mepml_host_buffer(editor);
    const StrView provider = SV_LIT("mepml-tabs");
    FoldList old_folds = {NULL, 0, 0};
    mepml_folds_of(buf, provider, &old_folds);
    editor_fold_clear_provider(buf, provider);
    editor_org_row_map_clear(&buf->mepml_tab_rows, mepml_tab_row_entry_free);
    buf->mepml_tabs_sig = 0;
    if (!editor_mepml_host_is_mepml_buffer(editor)) {
        folds_list_free(&old_folds);
        return;
    }
    EditorMepmlTabSets sets = {NULL, 0, 0};
    mepml_current_tab_sets(editor, &sets);
    buf->mepml_tabs_sig = editor_mepml_tabs_sig(&sets);
    const int cursor_row = mepml_cursor_row(editor);
    for (size_t si = 0; si < sets.len; ++si) {
        const EditorMepmlTabSet *set = &sets.items[si];
        const int n = (int)set->tabs.len;
        MepmlRowIntEntry *act = editor_org_row_map_put(&buf->mepml_tab_active, (int)si, sizeof(MepmlRowIntEntry),
                                                       mepml_row_int_entry_init, NULL);
        // The cursor in one of the tabs (one just written, say) shows that
        // one: what is being edited is never folded away under it.
        for (int k = 0; k < n; ++k)
            if (cursor_row >= set->tabs.items[k].open_row && cursor_row <= set->tabs.items[k].close_row) act->value = k;
        if (act->value > n - 1) act->value = n - 1;
        if (act->value < 0) act->value = 0;
        const int active = act->value;
        const EditorMepmlTab *shown = &set->tabs.items[active];
        // The set's opening line down to the shown tab's own, read as the
        // strip; its closing line down to the set's, as the rule under it.
        // Closed, unless the user has opened it (zo) since it was built.
        const int spans[2][2] = {{set->open_row, shown->open_row}, {shown->close_row, set->close_row}};
        for (int f = 0; f < 2; f++) {
            bool closed = buf->fold_enabled;
            for (size_t o = 0; o < old_folds.len; o++)
                if (old_folds.items[o].start_row == spans[f][0] && old_folds.items[o].end_row == spans[f][1])
                    closed = old_folds.items[o].closed;
            folds_list_push(&buf->folds, spans[f][0], spans[f][1], closed, provider);
        }
        for (int footer = 0; footer < 2; footer++) {
            MepmlTabRowEntry *row = editor_org_row_map_put(&buf->mepml_tab_rows, footer ? shown->close_row : set->open_row,
                                                           sizeof(MepmlTabRowEntry), mepml_tab_row_entry_init, NULL);
            MepmlTabRow fresh;
            mepml_tab_row_init(&fresh);
            for (int k = 0; k < n; k++) strlist_push(&fresh.titles, str_view(&set->tabs.items[k].title));
            fresh.active = active;
            fresh.set = (int)si;
            fresh.footer = footer != 0;
            mepml_tab_row_free(&row->value);
            row->value = fresh;
        }
    }
    folds_normalize(&buf->folds, (int)buf->lines.len);
    editor_mepml_tab_sets_free(&sets);
    folds_list_free(&old_folds);
}

bool editor_mepml_select_tab(EditorState *editor, int set, int tab) {
    if (!editor_mepml_host_is_mepml_buffer(editor)) return false;
    EditorMepmlTabSets sets = {NULL, 0, 0};
    mepml_current_tab_sets(editor, &sets);
    if (set < 0 || (size_t)set >= sets.len) {
        editor_mepml_tab_sets_free(&sets);
        return false;
    }
    const EditorMepmlTabSet *s = &sets.items[set];
    const int n = (int)s->tabs.len;
    BufferCore *buf = editor_mepml_host_buffer(editor);
    ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_tab_active, set, sizeof(MepmlRowIntEntry),
                                                mepml_row_int_entry_init, NULL))
        ->value = ((tab % n) + n) % n;
    // The cursor in the set goes to its strip: not left in a tab now
    // folded away, nor pulling the set back to that tab.
    const int row = mepml_cursor_row(editor);
    if (row >= 0 && row >= s->open_row && row <= s->close_row) editor_lua_set_cursor(editor, s->open_row, 0);
    editor_mepml_tab_sets_free(&sets);
    editor_mepml_recompute_tab_folds(editor);
    return true;
}

static int mepml_folds_tab_shown(const BufferCore *buf, int set) {
    const MepmlRowIntEntry *e = editor_org_row_map_get(&buf->mepml_tab_active, set);
    return e ? e->value : 0;
}

bool editor_mepml_cycle_tab(EditorState *editor, int delta, Str *title) {
    str_clear(title);
    if (!editor_mepml_host_is_mepml_buffer(editor)) return false;
    EditorMepmlTabSets sets = {NULL, 0, 0};
    mepml_current_tab_sets(editor, &sets);
    int pane_buffer = -1, row = -1;
    editor_mepml_host_pane_cursor(editor, &pane_buffer, &row);
    // The innermost set around the cursor, else the first below it.
    int pick = -1;
    for (int k = 0; k < (int)sets.len; ++k)
        if (row >= sets.items[k].open_row && row <= sets.items[k].close_row) pick = k;
    for (int k = 0; pick < 0 && k < (int)sets.len; ++k)
        if (sets.items[k].open_row > row) pick = k;
    bool ok = false;
    if (pick >= 0) {
        // (Which tab it shows now: the folds' own record, the cursor's tab
        // having been made the shown one when they were built.)
        editor_mepml_recompute_tab_folds(editor);
        BufferCore *buf = editor_mepml_host_buffer(editor);
        const int now = ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_tab_active, pick,
                                                                     sizeof(MepmlRowIntEntry), mepml_row_int_entry_init,
                                                                     NULL))
                            ->value;
        if (editor_mepml_select_tab(editor, pick, now + delta)) {
            const EditorMepmlTabSet *s = &sets.items[pick];
            str_set(title, str_view(&s->tabs.items[mepml_folds_tab_shown(buf, pick)].title));
            ok = true;
        }
    }
    editor_mepml_tab_sets_free(&sets);
    return ok;
}

// Whether the fold of the tabs starting at `start` is closed (shown as
// tabs, not opened out with zo/zR).
static bool mepml_tab_folded(const BufferCore *buf, int start) {
    for (size_t i = 0; i < buf->folds.len; i++) {
        const FoldSpan *f = &buf->folds.items[i];
        if (sv_eq(str_view(&f->provider), SV_LIT("mepml-tabs")) && f->start_row == start) return f->closed;
    }
    return false;
}

bool editor_mepml_tab_step(EditorState *editor, bool down) {
    BufferCore *buf = editor_mepml_host_buffer(editor);
    if (intmap_len(&buf->mepml_tab_rows) == 0 || buf->mepml_view || !editor_mepml_host_is_mepml_buffer(editor)) return false;
    int pane_buffer = -1, row = -1;
    editor_mepml_host_pane_cursor(editor, &pane_buffer, &row);
    if (pane_buffer != editor_mepml_host_current_buffer(editor)) return false;
    EditorMepmlTabSets sets = {NULL, 0, 0};
    mepml_current_tab_sets(editor, &sets);
    bool stepped = false;
    // Innermost first (a later-opening set is nested in, or after, an
    // earlier one): the cursor on the last line of a set nested at the end
    // of a tab is past that inner set's tabs, so the outer one steps.
    for (int si = (int)sets.len - 1; si >= 0; --si) {
        const EditorMepmlTabSet *set = &sets.items[si];
        const int n = (int)set->tabs.len;
        const MepmlRowIntEntry *act = editor_org_row_map_get(&buf->mepml_tab_active, si);
        if (!act) continue;
        const int k = act->value;
        if (k < 0 || k >= n) continue;
        const EditorMepmlTab *shown = &set->tabs.items[k];
        if (row <= shown->open_row || row >= shown->close_row) continue;
        if (!mepml_tab_folded(buf, set->open_row) || !mepml_tab_folded(buf, shown->close_row)) continue;
        if (down) {
            // Not the shown tab's last line, or no tab after it: an ordinary step.
            if (editor_fold_visible_step(buf, row, 1) < shown->close_row || k + 1 >= n) break;
            const EditorMepmlTab *next = &set->tabs.items[k + 1];
            ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_tab_active, si, sizeof(MepmlRowIntEntry),
                                                        mepml_row_int_entry_init, NULL))
                ->value = k + 1;
            // Its first line (an empty tab: the rule under it). Set before
            // the folds are built, which show the tab the cursor is in.
            editor_mepml_host_set_cursor_row(editor,
                                             next->open_row + 1 < next->close_row ? next->open_row + 1 : next->close_row);
            editor_mepml_recompute_tab_folds(editor);
        } else {
            if (editor_fold_visible_step(buf, row, -1) > shown->open_row || k == 0) break;
            const EditorMepmlTab *prev = &set->tabs.items[k - 1];
            ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_tab_active, si, sizeof(MepmlRowIntEntry),
                                                        mepml_row_int_entry_init, NULL))
                ->value = k - 1;
            editor_mepml_host_set_cursor_row(editor, prev->close_row);  // (inside the tab, so the folds show it)
            editor_mepml_recompute_tab_folds(editor);
            // Its last visible line: up from the rule that now closes it
            // (an empty tab: the strip).
            editor_mepml_host_set_cursor_row(editor, editor_fold_visible_step(buf, prev->close_row, -1));
        }
        editor_mepml_host_clamp_cursor(editor);
        stepped = true;
        break;
    }
    editor_mepml_tab_sets_free(&sets);
    return stepped;
}

typedef struct MepmlFoldAdd {
    BufferCore *buf;
    const FoldList *old_folds;
    bool seed;
    int cursor_row;
} MepmlFoldAdd;

static void mepml_fold_add(const MepmlFoldAdd *x, int start, int end, bool seed_closed) {
    if (end < start) return;
    bool closed = x->seed && seed_closed && !(x->cursor_row >= start && x->cursor_row <= end);
    for (size_t i = 0; i < x->old_folds->len; i++) {
        if (x->old_folds->items[i].start_row == start) {
            closed = x->old_folds->items[i].closed;
            break;
        }
    }
    folds_list_push(&x->buf->folds, start, end, closed, SV_LIT("mepml"));
}

// Whether a code block's code is left out of the exports.
static bool mepml_code_hidden(const MepmlDocument *doc, const MepmlBlock *b) {
    bool code = true, results = true;
    mepml_code_exports(doc, b, &code, &results, SV_LIT("both"));
    return !code;
}

static bool mepml_blank(StrView l) {
    for (size_t i = 0; i < l.len; i++)
        if (l.ptr[i] != ' ' && l.ptr[i] != '\t') return false;
    return true;
}

void editor_mepml_recompute_folds(EditorState *editor) {
    BufferCore *buf = editor_mepml_host_buffer(editor);
    FoldList old_folds = {NULL, 0, 0};
    mepml_folds_of(buf, SV_LIT("mepml"), &old_folds);
    editor_fold_clear_provider(buf, SV_LIT("mepml"));
    if (!editor_mepml_host_is_mepml_buffer(editor)) {
        folds_list_free(&old_folds);
        return;
    }
    const EditorMepmlParse *e = editor_mepml_parse_entry(editor, editor_mepml_host_current_buffer(editor), buf, false);
    const MepmlDocument *doc = &e->doc;
    const int n = (int)buf->lines.len;
    // The first build on a buffer starts the code the exports leave out
    // folded (Buffer::mepml_folds_seeded) -- not the presentation's own
    // page buffer, nor with folding off, nor around the cursor.
    const bool seed = !buf->mepml_folds_seeded && buf->fold_enabled && !editor_mepml_presenting(editor);
    buf->mepml_folds_seeded = true;
    const MepmlFoldAdd x = {buf, &old_folds, seed, mepml_cursor_row(editor)};
    // Heading sections: to the line before the next heading of the same or
    // shallower depth, trailing blank lines excluded -- and never past the
    // end of the slide the heading is on (its closer is the slide's).
    MepmlSlides slides = {NULL, 0, 0};
    mepml_slides(doc, n, &slides);
    EditorMepmlTabSets tab_sets = {NULL, 0, 0};
    editor_mepml_tab_sets(doc, &tab_sets);
    MepmlSizes heads = {NULL, 0, 0};
    for (size_t i = 0; i < doc->blocks.len; i++)
        if (doc->blocks.items[i].kind == MEPML_BLOCK_HEADING) array_push(&heads, i);
    for (size_t k = 0; k < heads.len; ++k) {
        const MepmlBlock *h = &doc->blocks.items[heads.items[k]];
        int end = n - 1;
        for (size_t j = k + 1; j < heads.len; ++j) {
            const MepmlBlock *hj = &doc->blocks.items[heads.items[j]];
            if (hj->level <= h->level) {
                end = hj->line_start - 1;
                break;
            }
        }
        for (size_t s = 0; s < slides.len; s++) {
            const MepmlSlide *sl = &slides.items[s];
            if (h->line_start <= sl->line_start || h->line_start > sl->line_end) continue;
            const int last = sl->closed ? sl->line_end - 1 : sl->line_end;
            if (last < end) end = last;
        }
        // ... nor past the end of the tab it is in (a fold crossing the
        // tabs' own would be merged with them).
        for (size_t s = 0; s < tab_sets.len; s++)
            for (size_t t = 0; t < tab_sets.items[s].tabs.len; t++) {
                const EditorMepmlTab *tab = &tab_sets.items[s].tabs.items[t];
                if (h->line_start > tab->open_row && h->line_start < tab->close_row && tab->close_row - 1 < end)
                    end = tab->close_row - 1;
            }
        while (end > h->line_start && mepml_blank(str_view(&buf->lines.items[end]))) --end;
        mepml_fold_add(&x, h->line_start, end, false);
    }
    // The header: each run of `//?` lines.
    for (size_t i = 0; i < doc->blocks.len;) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len || b->kind != MEPML_BLOCK_META) {
            i++;
            continue;
        }
        const int first = b->line_start;
        int last = b->line_end;
        size_t j = i + 1;
        for (; j < doc->blocks.len; j++) {
            const MepmlBlock *c = &doc->blocks.items[j];
            if (c->origin.len || c->kind != MEPML_BLOCK_META) continue;
            if (last + 1 != c->line_start) break;
            last = c->line_end;
        }
        mepml_fold_add(&x, first, last, false);
        i = j;
    }
    for (size_t s = 0; s < slides.len; s++) mepml_fold_add(&x, slides.items[s].line_start, slides.items[s].line_end, false);
    // Boxes (\definition ...) and columns: from the opening line to the
    // closing `)`.
    {
        MepmlSizes open = {NULL, 0, 0};
        for (size_t i = 0; i < doc->blocks.len; i++) {
            const MepmlBlock *b = &doc->blocks.items[i];
            if (b->origin.len) continue;
            if (b->kind == MEPML_BLOCK_BOX_BEGIN && b->box_closed) {
                mepml_fold_add(&x, b->line_start, b->line_end, false);
            } else if (b->kind == MEPML_BLOCK_BOX_BEGIN || b->kind == MEPML_BLOCK_LAYOUT_BEGIN) {
                array_push(&open, i);
            } else if ((b->kind == MEPML_BLOCK_BOX_END || b->kind == MEPML_BLOCK_LAYOUT_END) && open.len) {
                const MepmlBlock *o = &doc->blocks.items[array_last(&open)];
                // (Tabs fold their own way: editor_mepml_recompute_tab_folds.)
                if (o->kind != MEPML_BLOCK_LAYOUT_BEGIN ||
                    (!sv_eq(str_view(&o->keyword), SV_LIT("tabs")) && !sv_eq(str_view(&o->keyword), SV_LIT("tab"))))
                    mepml_fold_add(&x, o->line_start, b->line_end, false);
                open.len--;
            }
        }
        free(open.items);
    }
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        // \toc/\bibliography: one row of source drawn as a block of
        // generated lines -- folding it (a one-row fold, hiding no rows)
        // collapses the rendering to its title (the scan's summary).
        if (b->kind == MEPML_BLOCK_TABLE_OF_CONTENTS || b->kind == MEPML_BLOCK_BIBLIOGRAPHY) {
            mepml_fold_add(&x, b->line_start, b->line_start, false);
            continue;
        }
        // A code block and its results fold separately: the code (its
        // option lines and fences), and the result_begin..result_end region.
        if (b->kind == MEPML_BLOCK_CODE && b->result_line_start >= 0) {
            mepml_fold_add(&x, b->line_start, b->result_line_start - 1, mepml_code_hidden(doc, b));
            mepml_fold_add(&x, b->result_line_start, b->result_line_end, false);
            continue;
        }
        if (b->kind == MEPML_BLOCK_CODE) {
            mepml_fold_add(&x, b->line_start, b->line_end, mepml_code_hidden(doc, b));
            continue;
        }
        if (b->kind == MEPML_BLOCK_CITATION || b->kind == MEPML_BLOCK_MATH_BLOCK || b->kind == MEPML_BLOCK_COMMENT ||
            b->kind == MEPML_BLOCK_TABLE || b->kind == MEPML_BLOCK_LIST || b->kind == MEPML_BLOCK_ABSTRACT ||
            b->kind == MEPML_BLOCK_SVG || b->kind == MEPML_BLOCK_HTML)
            mepml_fold_add(&x, b->line_start, b->line_end, false);
    }
    free(heads.items);
    editor_mepml_tab_sets_free(&tab_sets);
    mepml_slides_free(&slides);
    folds_list_free(&old_folds);
    editor_mepml_recompute_tab_folds(editor);
}

int editor_mepml_toggle_header_folds(EditorState *editor) {
    if (!editor_mepml_host_is_mepml_buffer(editor)) return -1;
    editor_mepml_recompute_folds(editor);
    BufferCore *buf = editor_mepml_host_buffer(editor);
    const EditorMepmlParse *e = editor_mepml_parse_entry(editor, editor_mepml_host_current_buffer(editor), buf, false);
    EditorMepmlHeaderRuns runs = {NULL, 0, 0};
    editor_mepml_header_runs(&e->doc, &runs);
    ARRAY(size_t) heads = ARRAY_INIT;
    for (size_t r = 0; r < runs.len; r++)
        for (size_t f = 0; f < buf->folds.len; f++) {
            const FoldSpan *fold = &buf->folds.items[f];
            if (sv_eq(str_view(&fold->provider), SV_LIT("mepml")) && fold->start_row == runs.items[r].first &&
                fold->end_row == runs.items[r].last)
                array_push(&heads, f);
        }
    editor_mepml_header_runs_free(&runs);
    if (!heads.len) {
        array_free(&heads);
        return -1;
    }
    bool any_open = false;
    for (size_t i = 0; i < heads.len; i++) any_open = any_open || !buf->folds.items[heads.items[i]].closed;
    for (size_t i = 0; i < heads.len; i++) buf->folds.items[heads.items[i]].closed = any_open;
    array_free(&heads);
    return any_open ? 1 : 0;
}
