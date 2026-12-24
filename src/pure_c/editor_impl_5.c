// Pure-C core, slice E5 (plans/PURE_C_SPRINT_PLAN.md S3): the definitions
// of src/editor.cpp whose first line is in 7506-9757 -- fuzzy picker, roam
// graph view, whichkey, hints, quick jump, completion engine, inline
// suggestion / ghost text, command-line completion, mode transitions,
// search, motions, text objects, operators, paste and undo/redo.
// Translated faithfully from the former C++.

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "editor_complete.h"
#include "editor_decoration.h"
#include "editor_motion.h"
#include "editor_org_render.h"
#include "editor_overlay.h"
#include "editor_pdf.h"
#include "editor_picker.h"
#include "editor_register.h"
#include "editor_visual.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "indent.h"
#include "line_edit.h"
#include "lua_env.h"
#include "m_dialect.h"
#include "mepml_doc.h"
#include "pl_dialect.h"

// Buffer::LineCount().
static int buf_line_count(const BufferCore *buf) { return (int)buf->lines.len; }

// The view of line `row` of the active buffer.
static StrView cur_line_view(EditorState *e, int row) {
    return str_view(&ed_buf(e)->lines.items[(size_t)row]);
}

static bool key_pressed_or_repeat(GfxKey key) { return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key); }

// --- Fuzzy picker ----------------------------------------------------------

int FuzzyScore(StrView str, StrView query, EdIntList *positions) {
    if (positions) array_resize(positions, str.len < query.len ? str.len : query.len);
    int score = editor_picker_fuzzy_score(str, query, positions ? positions->items : NULL);
    if (score < 0 && positions) array_clear(positions);
    return score;
}

void ed_open_picker(EditorState *e, StrView title, const PickerItemRecordList *items, int on_select_ref,
                    int on_query_change_ref, int on_key_ref, int on_select_change_ref, bool raw_results) {
    e->overlay_previous_mode_ = e->mode_;
    e->picker_open_ = true;
    str_set(&e->picker_title_, title);
    str_clear(&e->picker_hint_);
    e->picker_hint_replaces_standard_ = false;
    str_clear(&e->picker_query_);
    // C++ moved `items` in; the C caller keeps its list, so take a copy.
    picker_item_list_copy(&e->picker_items_, items);
    e->picker_items_generation_++;
    e->picker_selected_ = 0;
    e->picker_on_select_ref_ = on_select_ref;
    e->picker_on_query_change_ref_ = on_query_change_ref;
    e->picker_on_key_ref_ = on_key_ref;
    e->picker_on_select_change_ref_ = on_select_change_ref;
    e->picker_raw_results_ = raw_results;
    PickerHlSpanList no_spans = ARRAY_INIT;
    ed_set_picker_preview(e, SV_LIT(""), &no_spans, SV_LIT(""));
    PickerDocPreview reset = PICKER_DOC_PREVIEW_INIT;
    e->picker_doc_preview_ = reset;
    strlist_free(&e->picker_tabs_);
    e->picker_active_tab_ = 0;
    e->mode_ = EDITOR_MODE_PICKER;
}

void ed_set_picker_doc_preview(EditorState *e, PickerDocPreviewKind kind, int buffer_id, int index) {
    PickerDocPreview reset = PICKER_DOC_PREVIEW_INIT;
    e->picker_doc_preview_ = reset;
    if (index < 0) return;
    e->picker_doc_preview_.kind = kind;
    e->picker_doc_preview_.buffer_id = buffer_id;
    e->picker_doc_preview_.index = index;
    if (kind == PICKER_DOC_PREVIEW_KIND_PDF) {
        const PdfSession *sess = ed_any_pdf_session_for_buffer(e, buffer_id);
        if (sess) e->picker_doc_preview_.pane_id = sess->pane_id;
    }
}

void ed_close_picker(EditorState *e) {
    ed_clear_picker_file_preview(e);
    e->picker_open_ = false;
    if (e->mode_ == EDITOR_MODE_PICKER) ed_restore_from_overlay(e);
}

void ed_close_picker_discarding_callbacks(EditorState *e) {
    int select_ref = e->picker_on_select_ref_;
    int query_ref = e->picker_on_query_change_ref_;
    int key_ref = e->picker_on_key_ref_;
    int select_change_ref = e->picker_on_select_change_ref_;
    ed_close_picker(e);
    if (!e->lua_) return;
    if (select_ref != 0) lua_env_unref(e->lua_, select_ref);
    if (query_ref != 0) lua_env_unref(e->lua_, query_ref);
    if (key_ref != 0) lua_env_unref(e->lua_, key_ref);
    if (select_change_ref != 0) lua_env_unref(e->lua_, select_change_ref);
}

void ed_set_picker_items(EditorState *e, const PickerItemRecordList *items) {
    // C++ moved `items` in; the C caller keeps its list, so take a copy.
    picker_item_list_copy(&e->picker_items_, items);
    e->picker_items_generation_++;
    int max_idx = (int)ed_picker_filtered_results(e)->len - 1;
    int sel = e->picker_selected_ < max_idx ? e->picker_selected_ : max_idx;
    e->picker_selected_ = sel > 0 ? sel : 0;
}

const PickerItemRecordList *ed_picker_filtered_results(EditorState *e) {
    if (e->picker_raw_results_ || e->picker_query_.len == 0) return &e->picker_items_;
    if (e->picker_filtered_generation_ == e->picker_items_generation_ &&
        sv_eq(str_view(&e->picker_filtered_query_), str_view(&e->picker_query_)))
        return &e->picker_filtered_;
    size_t n = e->picker_items_.len;
    PickerMatchText *text = n ? (PickerMatchText *)malloc(n * sizeof *text) : NULL;
    size_t *order = n ? (size_t *)malloc(n * sizeof *order) : NULL;
    for (size_t i = 0; i < n; i++) {
        text[i].display = str_view(&e->picker_items_.items[i].display);
        text[i].key = str_view(&e->picker_items_.items[i].key);
    }
    size_t count = editor_picker_rank(text, n, str_view(&e->picker_query_), order);
    picker_item_list_free(&e->picker_filtered_);
    array_reserve(&e->picker_filtered_, count);
    for (size_t i = 0; i < count; ++i) {
        PickerItem item;
        picker_item_init(&item);
        picker_item_copy(&item, &e->picker_items_.items[order[i]]);
        array_push(&e->picker_filtered_, item);
    }
    free(text);
    free(order);
    e->picker_filtered_generation_ = e->picker_items_generation_;
    str_set(&e->picker_filtered_query_, str_view(&e->picker_query_));
    return &e->picker_filtered_;
}

static bool picker_op_selection(void *context, StrView *data) {
    EditorState *e = (EditorState *)context;
    const PickerItemRecordList *results = ed_picker_filtered_results(e);
    int selected = e->picker_selected_;
    if (selected < 0 || (size_t)selected >= results->len) return false;
    *data = str_view(&results->items[(size_t)selected].data);
    return true;
}

static size_t picker_op_result_count(void *context) {
    return ed_picker_filtered_results((EditorState *)context)->len;
}

static int picker_op_next_char(void *context) {
    (void)context;
    return gfx_get_char_pressed();
}

static void picker_op_call_string(void *context, int ref, StrView text) {
    EditorState *e = (EditorState *)context;
    if (!e->lua_) return;
    Str copy = str_from(text);  // C++ passed a std::string copy
    lua_env_call_ref_with_string(e->lua_, ref, str_view(&copy));
    str_free(&copy);
}

static void picker_op_close(void *context) { ed_close_picker((EditorState *)context); }

static void picker_op_selected(void *context, int ref, bool present, StrView data) {
    EditorState *e = (EditorState *)context;
    if (!e->lua_) return;
    if (present) {
        Str copy = str_from(data);  // C++ passed a std::string copy
        lua_env_call_ref_with_string(e->lua_, ref, str_view(&copy));
        str_free(&copy);
    } else {
        lua_env_call_ref(e->lua_, ref);
    }
}

static void picker_op_unref(void *context, int ref) {
    EditorState *e = (EditorState *)context;
    if (e->lua_) lua_env_unref(e->lua_, ref);
}

void ed_handle_picker_input(EditorState *e) {
    PickerInput input;
    memset(&input, 0, sizeof input);
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) input.escape = true;
        else if (key == GFX_KEY_ENTER) input.enter = true;
        else if (key == GFX_KEY_BACKSPACE) input.backspace = true;
        else if (key == GFX_KEY_TAB) input.tab = true;
    }
    const bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    input.shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    input.backspace = input.backspace || gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE);
    input.next = (ctrl && key_pressed_or_repeat(GFX_KEY_N)) || key_pressed_or_repeat(GFX_KEY_DOWN);
    input.previous = (ctrl && key_pressed_or_repeat(GFX_KEY_P)) || key_pressed_or_repeat(GFX_KEY_UP);
    if (ctrl && e->picker_on_key_ref_ != 0 && e->lua_) {
        for (int k = GFX_KEY_A; k <= GFX_KEY_Z; k++) {
            GfxKey key = (GfxKey)k;
            if (key == GFX_KEY_N || key == GFX_KEY_P || !gfx_is_key_pressed(key)) continue;
            input.shortcut = (char)('a' + (k - GFX_KEY_A));
            break;
        }
    }

    static const PickerInputOps ops = {
        picker_op_selection, picker_op_result_count, picker_op_next_char, picker_op_call_string,
        picker_op_close,     picker_op_selected,     picker_op_unref,
    };
    editor_picker_input(e, &e->picker_query_, input, e->lua_ != NULL, &ops, e);
}

// --- Roam backlink-graph view (NVIM_PARITY_PLAN.md Phase 37's flagged
// "no fuzzy backlink-graph visualization" gap, closed) ---------------------
//
// Scope decision (see NVIM_PARITY_PLAN.md's updated Phase 37 section for
// the full writeup): a real force-directed/physics graph layout was judged
// genuinely excessive for this editor, so the layout here is deterministic
// -- hop distance from the note the view was opened on picks a ring
// (ui_orgview.c's ui_roam_graph_positions), index within that ring picks an
// angle. No iterative relaxation, no edge-crossing minimization. What *is*
// real: the node/edge graph itself (parsed straight from every roam note's
// `[[id:...]]` links by the Lua side, reusing the same file-scanning
// helpers the flat backlinks sidebar already used), the fuzzy filter
// (Phase 8's FuzzyScore, same scorer the picker uses), and the
// navigation/selection/Enter-to-open flow below.

void ed_open_roam_graph(EditorState *e, StrView title, const RoamGraphNodeList *nodes, const RoamGraphEdgeList *edges,
                        int on_select_ref) {
    e->overlay_previous_mode_ = e->mode_;
    e->roam_graph_open_ = true;
    str_set(&e->roam_graph_title_, title);
    // C++ moved the lists in; the C caller keeps its lists, so take copies.
    if (nodes != &e->roam_graph_nodes_) {
        RoamGraphNodeList copy = ARRAY_INIT;
        array_reserve(&copy, nodes->len);
        for (size_t i = 0; i < nodes->len; i++) {
            RoamGraphNode n;
            roam_graph_node_init(&n);
            roam_graph_node_copy(&n, &nodes->items[i]);
            array_push(&copy, n);
        }
        roam_graph_node_list_free(&e->roam_graph_nodes_);
        e->roam_graph_nodes_ = copy;
    }
    if (edges != &e->roam_graph_edges_) {
        RoamGraphEdgeList copy = ARRAY_INIT;
        for (size_t i = 0; i < edges->len; i++) array_push(&copy, edges->items[i]);
        array_free(&e->roam_graph_edges_);
        e->roam_graph_edges_ = copy;
    }
    str_clear(&e->roam_graph_query_);
    // Start on the first non-center node (index 0 is always the note the
    // view was opened *on* -- re-opening it from its own graph is rarely
    // what Enter is for), falling back to 0 if it's the only node (an
    // isolated note with no links either direction). Valid because the
    // filtered-index list is the identity mapping at open time (query
    // starts empty).
    e->roam_graph_selected_ = e->roam_graph_nodes_.len > 1 ? 1 : 0;
    if (e->roam_graph_on_select_ref_ != 0 && e->lua_) lua_env_unref(e->lua_, e->roam_graph_on_select_ref_);
    e->roam_graph_on_select_ref_ = on_select_ref;
    e->mode_ = EDITOR_MODE_ROAM_GRAPH;
}

void ed_close_roam_graph_discarding_callback(EditorState *e) {
    e->roam_graph_open_ = false;
    if (e->mode_ == EDITOR_MODE_ROAM_GRAPH) ed_restore_from_overlay(e);
    int ref = e->roam_graph_on_select_ref_;
    e->roam_graph_on_select_ref_ = 0;
    if (ref != 0 && e->lua_) lua_env_unref(e->lua_, ref);
}

EdIntList ed_roam_graph_filtered_indices(EditorState *e) {
    EdIntList out = ARRAY_INIT;
    for (int i = 0; i < (int)e->roam_graph_nodes_.len; i++) {
        // Node 0 (the center note the view was opened on) is always kept
        // visible/selectable -- it's the anchor, not a search result.
        if (i == 0 || e->roam_graph_query_.len == 0 ||
            FuzzyScore(str_view(&e->roam_graph_nodes_.items[(size_t)i].title), str_view(&e->roam_graph_query_),
                       NULL) >= 0) {
            array_push(&out, i);
        }
    }
    return out;
}

static int roam_op_next_char(void *context) {
    (void)context;
    return gfx_get_char_pressed();
}

static int roam_op_count(void *context) {
    EdIntList filtered = ed_roam_graph_filtered_indices((EditorState *)context);
    int n = (int)filtered.len;
    array_free(&filtered);
    return n;
}

void ed_handle_roam_graph_input(EditorState *e) {
    bool escape = false, enter = false, backspace = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
        else if (key == GFX_KEY_BACKSPACE) backspace = true;
    }
    if (escape) {
        int ref = e->roam_graph_on_select_ref_;
        e->roam_graph_on_select_ref_ = 0;
        e->roam_graph_open_ = false;
        ed_restore_from_overlay(e);
        if (e->lua_ && ref != 0) {
            lua_env_call_ref(e->lua_, ref);  // no argument: same nil-on-cancel convention as the picker
            lua_env_unref(e->lua_, ref);
        }
        return;
    }
    if (enter) {
        EdIntList filtered = ed_roam_graph_filtered_indices(e);
        bool has_selection = e->roam_graph_selected_ >= 0 && e->roam_graph_selected_ < (int)filtered.len;
        Str path = STR_INIT;
        if (has_selection)
            path = str_from(str_view(
                &e->roam_graph_nodes_.items[(size_t)filtered.items[(size_t)e->roam_graph_selected_]].path));
        array_free(&filtered);
        int ref = e->roam_graph_on_select_ref_;
        e->roam_graph_on_select_ref_ = 0;
        e->roam_graph_open_ = false;
        ed_restore_from_overlay(e);
        if (e->lua_ && ref != 0) {
            if (has_selection) lua_env_call_ref_with_string(e->lua_, ref, str_view(&path));
            else lua_env_call_ref(e->lua_, ref);
            lua_env_unref(e->lua_, ref);
        }
        str_free(&path);
        return;
    }
    const bool next = key_pressed_or_repeat(GFX_KEY_RIGHT) || key_pressed_or_repeat(GFX_KEY_DOWN);
    const bool previous = key_pressed_or_repeat(GFX_KEY_LEFT) || key_pressed_or_repeat(GFX_KEY_UP);
    static const OverlayRoamOps ops = {roam_op_next_char, roam_op_count};
    editor_overlay_roam_edit(&e->roam_graph_query_, &e->roam_graph_selected_,
                             backspace || gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE), next, previous, &ops, e);
}

// --- Whichkey (NVIM_PARITY_PLAN.md Part II Phase 11) -----------------------

// Enter is the only non-printable key a leader sequence can contain (see
// HandleWhichKeyInput); it's a literal '\r' byte internally, spelled
// "<CR>" at the Lua/display boundary. Case-insensitive on the way in
// ("<cr>"/"<Cr>"), and "<Return>"/"<Enter>" are accepted too, since all
// three spellings are common in vim configs -- the display form is
// always the canonical "<CR>". "<Space>"/"<Spc>" spell a literal space
// (the leader itself, e.g. <leader><Space> for the command runner),
// displayed back as "<Space>".
Str ed_normalize_which_key_sequence(StrView seq) { return editor_overlay_normalize_sequence(seq); }

Str ed_which_key_sequence_display(StrView seq) { return editor_overlay_display_sequence(seq); }

void ed_register_which_key(EditorState *e, StrView sequence, StrView description, int lua_ref, int icon,
                           StrView icon_hl) {
    WhichKeyBinding b;
    which_key_binding_init(&b);
    b.sequence = ed_normalize_which_key_sequence(sequence);
    b.description = str_from(description);
    b.lua_ref = lua_ref;
    b.icon = icon;
    b.icon_hl = str_from(icon_hl);
    array_push(&e->whichkey_bindings_, b);
}

void ed_trigger_which_key(EditorState *e) {
    str_clear(&e->whichkey_prefix_);
    // The key queue outlives the frame (backend_native.c's key_queue is
    // only bounded, never cleared), and modes that read keys by state --
    // IsKeyPressed in the media panes -- never drain it. HandleWhichKeyInput
    // drains it first thing, so an Enter or Escape left over from a
    // previous frame would become the sequence's first key: Enter pressed
    // in the YouTube pane to play a video later turned `<leader>yt` into
    // `<leader><CR>` (a terminal). Start the overlay from an empty queue.
    while (gfx_get_key_pressed() != GFX_KEY_NONE) {
    }
    e->overlay_previous_mode_ = e->mode_;
    e->mode_ = EDITOR_MODE_WHICH_KEY;
}

EdStrPairList ed_which_key_matches(EditorState *e) {
    EdStrPairList out = ARRAY_INIT;
    StrView prefix = str_view(&e->whichkey_prefix_);
    for (size_t i = 0; i < e->whichkey_bindings_.len; i++) {
        const WhichKeyBinding *b = &e->whichkey_bindings_.items[i];
        StrView seq = str_view(&b->sequence);
        if (seq.len >= prefix.len && sv_starts_with(seq, prefix)) {
            EdStrPair p;
            p.first = str_from(sv_tail(seq, prefix.len));
            p.second = str_from(str_view(&b->description));
            array_push(&out, p);
        }
    }
    return out;
}

// The first byte of `s` as std::string::operator[](0) read it ('\0' when empty).
static char first_char(const Str *s) { return s->len ? s->ptr[0] : '\0'; }

WhichKeyDisplayEntryList ed_which_key_display_entries(EditorState *e) {
    // Bucket the raw (remaining-suffix, description) matches by their very
    // next character -- a "()" (empty-remainder) entry can't occur here,
    // since HandleWhichKeyInput fires and leaves WhichKey mode the instant
    // whichkey_prefix_ exactly equals some binding's full sequence.
    // (C++: a std::map<char, ...>, iterated in `char` order -- signed where
    // char is signed -- which the loop over `c` below reproduces.)
    EdStrPairList matches = ed_which_key_matches(e);

    WhichKeyDisplayEntryList out = ARRAY_INIT;
    for (int ci = CHAR_MIN; ci <= CHAR_MAX; ci++) {
        const char c = (char)ci;
        bool any = false;
        for (size_t i = 0; i < matches.len && !any; i++) any = first_char(&matches.items[i].first) == c;
        if (!any) continue;
        Str group_key = str_from(str_view(&e->whichkey_prefix_));
        str_push(&group_key, c);
        WhichKeyGroup **group_slot = (WhichKeyGroup **)strmap_get(&e->whichkey_groups_, str_view(&group_key));
        str_free(&group_key);
        if (group_slot) {
            const WhichKeyGroup *g = *group_slot;
            WhichKeyDisplayEntry d;
            which_key_display_entry_init(&d);
            d.key = ed_which_key_sequence_display(sv_make(&c, 1));
            d.label = str_from(str_view(&g->label));
            d.icon = g->icon;
            d.icon_hl = str_from(str_view(&g->icon_hl));
            array_push(&out, d);
        } else {
            for (size_t i = 0; i < matches.len; i++) {
                const EdStrPair *leaf = &matches.items[i];
                if (first_char(&leaf->first) != c) continue;
                Str sequence = str_from(str_view(&e->whichkey_prefix_));
                str_append(&sequence, str_view(&leaf->first));
                const WhichKeyBinding *binding = NULL;
                for (size_t j = 0; j < e->whichkey_bindings_.len; j++) {
                    if (sv_eq(str_view(&e->whichkey_bindings_.items[j].sequence), str_view(&sequence))) {
                        binding = &e->whichkey_bindings_.items[j];
                        break;
                    }
                }
                str_free(&sequence);
                WhichKeyDisplayEntry d;
                which_key_display_entry_init(&d);
                d.key = ed_which_key_sequence_display(str_view(&leaf->first));
                d.label = str_from(str_view(&leaf->second));
                d.icon = binding == NULL ? 0 : binding->icon;
                d.icon_hl = binding == NULL ? str_from(SV_LIT("")) : str_from(str_view(&binding->icon_hl));
                array_push(&out, d);
            }
        }
    }
    ed_str_pair_list_free(&matches);
    return out;
}

static StrView whichkey_sequence_at(const void *context, size_t index) {
    const WhichKeyBindingList *bindings = (const WhichKeyBindingList *)context;
    return str_view(&bindings->items[index].sequence);
}

void ed_handle_which_key_input(EditorState *e) {
    // Enter arrives only through the key queue -- raylib's char queue
    // (GetCharPressed) never carries it -- so it's picked up here, as the
    // one non-printable key a sequence may contain (stored as '\r', see
    // NormalizeWhichKeySequence). Escape still cancels, as before.
    int cp = 0;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) {
            str_clear(&e->preview_closed_by_leader_);
            ed_restore_from_overlay(e);
            return;
        }
        if (key == GFX_KEY_ENTER || key == GFX_KEY_KP_ENTER) cp = '\r';
    }
    if (cp == 0) {
        cp = gfx_get_char_pressed();
        if (cp <= 0) return;
        if (cp < 32 || cp > 127) return;
    }
    str_push(&e->whichkey_prefix_, (char)cp);

    bool has_prefix;
    size_t index = editor_overlay_match_sequence(str_view(&e->whichkey_prefix_), e->whichkey_bindings_.len,
                                                 whichkey_sequence_at, &e->whichkey_bindings_, &has_prefix);
    if (index != SV_NPOS) {
        int ref = e->whichkey_bindings_.items[index].lua_ref;
        ed_restore_from_overlay(e);
        if (e->lua_) lua_env_call_ref(e->lua_, ref);
        str_clear(&e->preview_closed_by_leader_);
        return;
    }
    if (!has_prefix) {
        Str display = ed_which_key_sequence_display(str_view(&e->whichkey_prefix_));
        str_set(&e->status_message_, SV_LIT("No such group: "));
        str_append(&e->status_message_, str_view(&display));
        str_free(&display);
        str_clear(&e->preview_closed_by_leader_);
        ed_restore_from_overlay(e);
    }
}

// --- Hints (NVIM_PARITY_PLAN.md Part III Phase 13) -------------------------

void ed_begin_hints(EditorState *e) {
    hint_match_list_free(&e->hint_matches_);
    str_clear(&e->hint_typed_);
    e->overlay_previous_mode_ = e->mode_;
    e->mode_ = EDITOR_MODE_HINT_CHAR;
}

void ed_handle_hint_char_input(EditorState *e) {
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) {
            ed_restore_from_overlay(e);
            return;
        }
    }
    int cp = gfx_get_char_pressed();
    if (cp <= 0) return;
    if (cp < 32 || cp > 127) return;
    char target = (char)cp;

    const Pane *pane = ed_cur_pane(e);
    OverlayJumpMatches matches = ARRAY_INIT;
    OverlayJumpPane source = {&ed_buf(e)->lines, pane->id,          pane->scroll_row,
                              pane->visible_lines, pane->cursor.row, pane->cursor.col};
    editor_overlay_hint_matches(source, target, &matches);
    if (!matches.len) {
        str_set(&e->status_message_, SV_LIT("No matches for '"));
        str_push(&e->status_message_, target);
        str_push(&e->status_message_, '\'');
        ed_restore_from_overlay(e);
    } else if (matches.len == 1) {
        CursorPos at = {matches.items[0].row, matches.items[0].col};
        ed_cur_pane(e)->cursor = at;
        ed_clamp_cursor(e);
        ed_restore_from_overlay(e);
    } else {
        hint_match_list_free(&e->hint_matches_);
        array_reserve(&e->hint_matches_, matches.len);
        for (size_t i = 0; i < matches.len; ++i) {
            const OverlayJumpMatch *match = &matches.items[i];
            HintMatch h;
            hint_match_init(&h);
            h.row = match->row;
            h.col = match->col;
            h.label = str_from_cstr(match->label);
            array_push(&e->hint_matches_, h);
        }
        e->mode_ = EDITOR_MODE_HINT_LABEL;
    }
    editor_overlay_jump_matches_free(&matches);
}

static StrView hint_label_at(const void *context, size_t index) {
    const HintMatchList *matches = (const HintMatchList *)context;
    return str_view(&matches->items[index].label);
}

void ed_handle_hint_label_input(EditorState *e) {
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) {
            ed_restore_from_overlay(e);
            return;
        }
    }
    int cp = gfx_get_char_pressed();
    if (cp <= 0) return;
    if (cp < 32 || cp > 127) return;
    str_push(&e->hint_typed_, (char)cp);

    bool has_prefix;
    size_t index = editor_overlay_match_sequence(str_view(&e->hint_typed_), e->hint_matches_.len, hint_label_at,
                                                 &e->hint_matches_, &has_prefix);
    if (index != SV_NPOS) {
        CursorPos target = {e->hint_matches_.items[index].row, e->hint_matches_.items[index].col};
        ed_restore_from_overlay(e);
        ed_cur_pane(e)->cursor = target;
        ed_clamp_cursor(e);
        return;
    }
    if (!has_prefix) ed_restore_from_overlay(e);
}

// --- Quick jump (TODO.org "quickjump capability") --------------------------
//
// flash.nvim/leap-style typed-query jump, bound to `s` in Normal mode by
// kBuiltinQuickJump (builtin_lua.c) via mep.quick_jump(). Distinct from the
// HintChar/HintLabel pair above (one fixed target character, then a
// separate label phase): here the query grows one character per
// keystroke, and after every keystroke every text pane on screen is
// rescanned -- not just the active one: every leaf of the active tab's
// split tree (or only the zoomed pane while one is zoomed, since that's
// all that's drawn then -- see DrawEditor's zoomed_leaf branch), plus a
// floating pane if one is open, each over its own visible rows. Panes
// showing a terminal/image/PDF/office/... buffer are skipped
// (IsQuickJumpTextBuffer): their content isn't buf.lines text and their
// DrawPane path never runs the row loop that paints the overlay anyway.
// DrawPane dims every scanned pane and repaints that pane's own matches
// at full strength with their labels; picking a match in another pane
// focuses it (FocusPaneById) before moving its cursor. There's no
// separate label phase because a keystroke is never ambiguous: labels
// are drawn from the hint label pool *minus* every character that would
// extend the query at some current match (the character right after
// that match's text, across all panes) -- so a key that is some match's
// label can't possibly narrow the query, and a key that could narrow the
// query is never a label. Whichever one a key is decides what it does:
// label -> jump there; anything else -> append to the query and rescan.
// Matches are ordered active pane first (nearest-to-cursor within it),
// then the other panes in split-tree order, so the home-row labels land
// on the likeliest targets; a scan with more matches than usable labels
// leaves the far ones unlabeled (still highlighted) -- typing more
// narrows them down. Smart-case: an all-lowercase query matches
// case-insensitively, any uppercase in it makes the whole query exact. A
// query that narrows to exactly one match jumps immediately (the user is
// done typing at that point, by the TODO's own description); Enter jumps
// to the first match, Escape cancels, Backspace shortens the query.
// Landing records the jumplist on the pane being left (RecordJumpFrom,
// so `` and Ctrl-O return there), which HintLabel's own jump doesn't.

bool ed_is_quick_jump_text_buffer(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    // The same buffer kinds SyncModeToActivePaneBuffer routes to a
    // non-text mode -- each has its own DrawPane branch instead of the
    // buf.lines row loop.
    return !ed_is_terminal_buffer(e, buffer_id) && !ed_is_image_buffer(e, buffer_id) &&
           !ed_is_image_editor_active(e, buffer_id) && !ed_is_model3_d_buffer(e, buffer_id) &&
           !ed_is_cad_sketch_buffer(e, buffer_id) && !ed_is_cad_buffer(e, buffer_id) && !ed_is_pdf_buffer(e, buffer_id) &&
           !ed_is_video_buffer(e, buffer_id) && !ed_is_youtube_buffer(e, buffer_id) &&
           !ed_is_html_buffer(e, buffer_id) && !ed_is_sidebar_pane_buffer(e, buffer_id) &&
           !ed_is_office_buffer(e, buffer_id) && !ed_is_sheet_buffer(e, buffer_id) && !ed_is_pres_buffer(e, buffer_id) &&
           !ed_is_kanban_view_active(e, buffer_id) && !ed_is_gantt_view_active(e, buffer_id);
}

bool ed_can_insert_at_text_cursor(EditorState *e) {
    const int buffer = ed_current_buffer_id(e);
    const bool text_mode = e->mode_ == EDITOR_MODE_NORMAL || e->mode_ == EDITOR_MODE_INSERT ||
                           e->mode_ == EDITOR_MODE_VISUAL || e->mode_ == EDITOR_MODE_VISUAL_LINE ||
                           e->mode_ == EDITOR_MODE_VISUAL_BLOCK;
    return text_mode && ed_is_quick_jump_text_buffer(e, buffer) && !ed_is_navigator_pane_buffer(e, buffer);
}

void ed_begin_quick_jump(EditorState *e) {
    quick_jump_match_list_free(&e->quickjump_matches_);
    str_clear(&e->quickjump_query_);
    str_clear(&e->status_message_);
    e->overlay_previous_mode_ = e->mode_;
    e->mode_ = EDITOR_MODE_QUICK_JUMP;
}

typedef ARRAY(const Pane *) QuickJumpPaneList;

// The `collect` lambda of RecomputeQuickJumpMatches.
static void quick_jump_collect(const SplitNode *node, const Pane *active, QuickJumpPaneList *panes) {
    if (!node) return;
    if (node->dir == SPLIT_LEAF) {
        if (node->pane.id != active->id) array_push(panes, &node->pane);
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) quick_jump_collect(node->children.items[i], active, panes);
}

void ed_recompute_quick_jump_matches(EditorState *e) {
    quick_jump_match_list_free(&e->quickjump_matches_);
    const StrView query = str_view(&e->quickjump_query_);
    if (query.len == 0) return;
    // The panes to scan, mirroring what DrawEditor actually draws this
    // frame: the active pane first (so its matches take the first
    // labels), then every other visible leaf in split-tree order.
    const Pane *active = ed_cur_pane(e);
    QuickJumpPaneList panes = ARRAY_INIT;
    array_push(&panes, active);
    if (e->zoomed_pane_id_ == -1 || e->zoomed_pane_id_ != ed_active_pane_id(e)) {
        quick_jump_collect(ed_active_tab_root(e), active, &panes);
    }

    ARRAY(OverlayJumpPane) sources = ARRAY_INIT;
    array_reserve(&sources, panes.len);
    for (size_t i = 0; i < panes.len; i++) {
        const Pane *pane = panes.items[i];
        if (!ed_is_quick_jump_text_buffer(e, pane->buffer_id)) continue;
        const BufferCore *buf = ed_get_buffer(e, pane->buffer_id);
        OverlayJumpPane source = {&buf->lines, pane->id, pane->scroll_row, pane->visible_lines, pane->cursor.row,
                                  pane->cursor.col};
        array_push(&sources, source);
    }
    OverlayJumpMatches matches = ARRAY_INIT;
    editor_overlay_quick_matches(sources.items, sources.len, query, &matches);
    array_reserve(&e->quickjump_matches_, matches.len);
    for (size_t i = 0; i < matches.len; ++i) {
        const OverlayJumpMatch *match = &matches.items[i];
        QuickJumpMatch m;
        quick_jump_match_init(&m);
        m.pane_id = match->pane_id;
        m.row = match->row;
        m.col = match->col;
        m.label = str_from_cstr(match->label);
        array_push(&e->quickjump_matches_, m);
    }
    editor_overlay_jump_matches_free(&matches);
    array_free(&sources);
    array_free(&panes);
}

void ed_quick_jump_to(EditorState *e, const QuickJumpMatch *m) {
    // `m` may point into quickjump_matches_: read what is needed up front.
    const int m_pane_id = m->pane_id, m_row = m->row, m_col = m->col;
    CursorPos from = ed_cur_pane(e)->cursor;
    const bool same_pane = m_pane_id == ed_cur_pane(e)->id;
    ed_restore_from_overlay(e);
    // Another pane: the jumplist entry belongs to the pane being left
    // (RecordJumpFrom works on CurPane()), so record before focusing.
    if (!same_pane || from.row != m_row || from.col != m_col) ed_record_jump_from(e, from);
    if (!same_pane) {
        ed_focus_pane_by_id(e, m_pane_id);
        if (ed_cur_pane(e)->id != m_pane_id) return;  // pane vanished mid-scan (e.g. closed by a job); stay put
    }
    CursorPos at = {m_row, m_col};
    ed_cur_pane(e)->cursor = at;
    ed_clamp_cursor(e);
}

void ed_handle_quick_jump_input(EditorState *e) {
    // Same gfx::GetKeyPressed()-vs-gfx::IsKeyPressed() reasoning as HandleCommandInput.
    bool escape = false, enter = false, backspace = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER || key == GFX_KEY_KP_ENTER) enter = true;
        else if (key == GFX_KEY_BACKSPACE) backspace = true;
    }
    if (escape) {
        ed_restore_from_overlay(e);
        return;
    }
    if (backspace) {
        if (e->quickjump_query_.len) str_truncate(&e->quickjump_query_, e->quickjump_query_.len - 1);
        ed_recompute_quick_jump_matches(e);
        return;
    }
    if (enter) {
        if (e->quickjump_matches_.len == 0) {
            if (e->quickjump_query_.len) {
                str_set(&e->status_message_, SV_LIT("No matches for '"));
                str_append(&e->status_message_, str_view(&e->quickjump_query_));
                str_push(&e->status_message_, '\'');
            }
            ed_restore_from_overlay(e);
            return;
        }
        ed_quick_jump_to(e, &e->quickjump_matches_.items[0]);
        return;
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp < 32 || cp > 126) continue;  // printable ASCII only, same as the hint modes above
        if (ed_quick_jump_type_char(e, (char)cp)) return;
    }
}

bool ed_quick_jump_type_char(EditorState *e, char c) {
    if (e->mode_ != EDITOR_MODE_QUICK_JUMP) return true;
    for (size_t i = 0; i < e->quickjump_matches_.len; i++) {
        const QuickJumpMatch *m = &e->quickjump_matches_.items[i];
        if (m->label.len && m->label.ptr[0] == c) {
            ed_quick_jump_to(e, m);
            return true;
        }
    }
    str_push(&e->quickjump_query_, c);
    ed_recompute_quick_jump_matches(e);
    if (e->quickjump_matches_.len == 1) {
        ed_quick_jump_to(e, &e->quickjump_matches_.items[0]);
        return true;
    }
    // No matches at all: stay open (the command line says so) so
    // Backspace can fix a typo, rather than dropping the whole query.
    return false;
}

void ed_quick_jump_feed(EditorState *e, StrView text) {
    for (size_t i = 0; i < text.len; i++) {
        char c = text.ptr[i];
        if (c < 32 || c > 126) continue;
        if (ed_quick_jump_type_char(e, c)) return;
    }
}

bool ed_quick_jump_pick(EditorState *e, StrView label) {
    if (e->mode_ != EDITOR_MODE_QUICK_JUMP || label.len == 0) return false;
    for (size_t i = 0; i < e->quickjump_matches_.len; i++) {
        const QuickJumpMatch *m = &e->quickjump_matches_.items[i];
        if (sv_eq(str_view(&m->label), label)) {
            ed_quick_jump_to(e, m);
            return true;
        }
    }
    return false;
}

// --- Completion engine (NVIM_PARITY_PLAN.md Part V Phase 22) --------------

void ed_set_completion_keyword_triggers(EditorState *e, StrView filetype, const StrList *words) {
    if (filetype.len == 0) return;
    if (words->len == 0) {
        StrList *old = NULL;
        if (strmap_remove(&e->completion_keyword_triggers_, filetype, &old) && old) {
            strlist_free(old);
            free(old);
        }
        return;
    }
    bool added = false;
    StrList **slot = (StrList **)strmap_put(&e->completion_keyword_triggers_, filetype, &added);
    if (added || !*slot) {
        *slot = (StrList *)calloc(1, sizeof(StrList));
    }
    // C++ moved `words` in; the C caller keeps its list, so take a copy.
    ed_strlist_copy(*slot, words);
}

bool ed_completion_keyword_trigger_active(EditorState *e, StrView line) {
    if (strmap_len(&e->completion_keyword_triggers_) == 0) return false;
    Str ft = LspFiletype(str_view(&ed_buf(e)->filename));
    StrList **slot = (StrList **)strmap_get(&e->completion_keyword_triggers_, str_view(&ft));
    str_free(&ft);
    if (!slot) return false;
    StrView first = editor_completion_first_word(line);
    if (!first.len) return false;
    const StrList *words = *slot;
    for (size_t i = 0; i < words->len; i++) {
        if (sv_eq(first, str_view(&words->items[i]))) return true;
    }
    return false;
}

void ed_invalidate_completion_query(EditorState *e) { editor_completion_invalidate(e, &e->completion_query_); }

void ed_update_completion_popup(EditorState *e) {
    if (e->completion_source_ref_ == 0 || !e->lua_) {
        e->completion_open_ = false;
        return;
    }
    const CursorPos cursor = ed_cur_pane(e)->cursor;
    const StrView line = cur_line_view(e, cursor.row);
    StrView prefix = {NULL, 0};
    int start = 0;
    if (!editor_completion_prepare(e, &e->completion_query_, line, cursor, ed_is_note_buffer(e),
                                   ed_completion_keyword_trigger_active(e, line), gfx_get_time(), &prefix, &start))
        return;

    StrList texts = STRLIST_INIT, kinds = STRLIST_INIT, details = STRLIST_INIT, docs = STRLIST_INIT;
    Str prefix_copy = str_from(prefix);  // C++ passed a std::string copy
    const bool ok = lua_env_call_ref_with_string_for_completion_items(
        e->lua_, e->completion_source_ref_, str_view(&prefix_copy), &texts, &kinds, &details, &docs);
    str_free(&prefix_copy);
    if (!ok || texts.len == 0) {
        strlist_free(&texts);
        strlist_free(&kinds);
        strlist_free(&details);
        strlist_free(&docs);
        e->completion_open_ = false;
        return;
    }
    completion_candidate_list_free(&e->completion_items_);
    for (size_t i = 0; i < texts.len; i++) {
        CompletionCandidate c;
        completion_candidate_init(&c);
        // Moved out of the lists (their arrays are freed below without the strings).
        c.text = texts.items[i];
        c.kind = kinds.items[i];
        c.detail = details.items[i];
        c.doc = docs.items[i];
        array_push(&e->completion_items_, c);
    }
    array_free(&texts);
    array_free(&kinds);
    array_free(&details);
    array_free(&docs);
    editor_completion_publish(e, start);
}

void ed_completion_next(EditorState *e) { editor_completion_select(e, e->completion_items_.len, true); }

void ed_completion_prev(EditorState *e) { editor_completion_select(e, e->completion_items_.len, false); }

void ed_dismiss_completion_popup(EditorState *e) {
    const CursorPos at = ed_cur_pane(e)->cursor;
    editor_completion_dismiss(e, &e->completion_query_, cur_line_view(e, at.row), at);
}

void ed_force_completion_popup(EditorState *e) {
    const CursorPos at = ed_cur_pane(e)->cursor;
    editor_completion_force(e, &e->completion_query_, cur_line_view(e, at.row), at);
    ed_update_completion_popup(e);
}

bool ed_is_note_buffer(EditorState *e) {
    Str ft = LspFiletype(str_view(&ed_buf(e)->filename));
    StrView v = str_view(&ft);
    const bool note = sv_eq_cstr(v, "org") || sv_eq_cstr(v, "tex") || sv_eq_cstr(v, "md") ||
                      sv_eq_cstr(v, "markdown") || sv_eq_cstr(v, "Rmd") || sv_eq_cstr(v, "rmd");
    str_free(&ft);
    return note;
}

void ed_accept_completion(EditorState *e) {
    if (!editor_completion_can_accept(e, e->completion_items_.len)) return;
    Str word = str_from(str_view(&e->completion_items_.items[(size_t)e->completion_selected_].text));
    ed_push_undo(e);
    editor_completion_replace(e, ed_buf(e), &ed_cur_pane(e)->cursor, str_view(&word));
    // Phase 23 LSP-snippet gap: let a registered Lua hook inspect what was
    // just inserted (cursor is already at its end) and, if `word` turns out
    // to be a Snippet-format LSP item's raw insertText rather than plain
    // text, replace it with a real tabstop expansion. See
    // SetCompletionAcceptHookRef's comment (old C++ editor.h) for why this passes
    // just the text rather than a richer struct.
    if (e->completion_accept_hook_ref_ != 0 && e->lua_) {
        lua_env_call_ref_with_string(e->lua_, e->completion_accept_hook_ref_, str_view(&word));
    }
    str_free(&word);
}

// --- Inline suggestion / "ghost text" ---------------------------------
// See SetInlineSuggestion's own comment (old C++ editor.h) for the anchoring
// rationale; these are deliberately dumb about *where* the text came from
// (kBuiltinCopilot is the only producer today) so any other async
// suggestion source can reuse them unchanged.

// Length of `s` in UTF-16 code units -- what LSP counts positions and
// (for didPartiallyAcceptCompletion) accepted lengths in. Astral-plane
// codepoints are one Lua/UTF-8 character but two UTF-16 units, which is
// the only reason this isn't just a codepoint count.
static int Utf16Length(StrView s) {
    int units = 0;
    for (size_t i = 0; i < s.len;) {
        unsigned char b = (unsigned char)s.ptr[i];
        size_t len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 1;
        units += len == 4 ? 2 : 1;
        i += len;
    }
    return units;
}

void ed_set_inline_suggestion(EditorState *e, StrView text, int row, int col) {
    if (text.len == 0) {
        ed_clear_inline_suggestion(e);
        return;
    }
    str_set(&e->inline_suggestion_, text);
    e->inline_suggestion_row_ = row;
    e->inline_suggestion_col_ = col;
    e->inline_suggestion_buffer_ = ed_cur_pane(e)->buffer_id;
    e->inline_suggestion_accepted_ = 0;
}

void ed_clear_inline_suggestion(EditorState *e) {
    str_clear(&e->inline_suggestion_);
    e->inline_suggestion_row_ = -1;
    e->inline_suggestion_col_ = -1;
    e->inline_suggestion_buffer_ = -1;
    e->inline_suggestion_accepted_ = 0;
}

bool ed_inline_suggestion_visible(EditorState *e) {
    if (e->inline_suggestion_.len == 0) return false;
    if (e->mode_ != EDITOR_MODE_INSERT) return false;
    const Pane *pane = ed_cur_pane(e);
    if (pane->buffer_id != e->inline_suggestion_buffer_) return false;
    return pane->cursor.row == e->inline_suggestion_row_ && pane->cursor.col == e->inline_suggestion_col_;
}

bool ed_accept_inline_suggestion(EditorState *e) {
    if (!ed_inline_suggestion_visible(e)) return false;
    Str text_owned = str_from(str_view(&e->inline_suggestion_));
    const StrView text = str_view(&text_owned);
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    ed_push_undo(e);
    // Spliced in directly rather than through InsertTextAsTyped: the
    // suggestion already carries its own indentation (the language server
    // computed it against the real file), so replaying it as keystrokes
    // would run every newline through auto-indent and double it. Raw byte
    // insertion is also what keeps non-ASCII intact -- InsertChar/
    // ProcessInsertKey drop anything outside 32..126.
    Str *line = &ed_buf(e)->lines.items[(size_t)cursor->row];
    Str tail = str_from(sv_tail(str_view(line), (size_t)cursor->col));
    str_truncate(line, (size_t)cursor->col);
    size_t start = 0;
    int inserted_rows = 0;
    for (;;) {
        size_t nl = sv_find_char(text, '\n', start);
        const StrView piece = sv_sub(text, start, nl == SV_NPOS ? SV_NPOS : nl - start);
        if (start == 0) {
            str_append(&ed_buf(e)->lines.items[(size_t)cursor->row], piece);
            cursor->col += (int)piece.len;
        } else {
            inserted_rows++;
            BufferCore *buf = ed_buf(e);
            Str row_text = str_from(piece);
            array_insert(&buf->lines, (size_t)(cursor->row + inserted_rows), row_text);
            cursor->col = (int)piece.len;
        }
        if (nl == SV_NPOS) break;
        start = nl + 1;
    }
    if (inserted_rows > 0) {
        ed_shift_marks_for_line_edit(e, cursor->row + 1, inserted_rows);
        ed_shift_folds_for_line_edit(e, cursor->row + 1, inserted_rows);
        ed_shift_decorations_for_line_edit(e, cursor->row + 1, inserted_rows);
        cursor->row += inserted_rows;
    }
    str_append(&ed_buf(e)->lines.items[(size_t)cursor->row], str_view(&tail));
    str_free(&tail);
    str_free(&text_owned);
    ed_buf(e)->modified = true;
    ed_clear_inline_suggestion(e);
    // The popup's own candidate list was computed against the word prefix
    // that existed before this splice and is meaningless now -- and
    // leaving it open would let the very next Tab "accept" a stale entry
    // on top of what was just inserted.
    e->completion_open_ = false;
    if (e->inline_suggestion_accept_hook_ref_ != 0 && e->lua_) {
        lua_env_call_ref_with_int(e->lua_, e->inline_suggestion_accept_hook_ref_, 0);
    }
    return true;
}

void ed_reanchor_inline_suggestion_after_edit(EditorState *e) {
    if (e->inline_suggestion_.len == 0) return;
    const Pane *pane = ed_cur_pane(e);
    if (e->mode_ != EDITOR_MODE_INSERT || pane->buffer_id != e->inline_suggestion_buffer_ ||
        pane->cursor.row != e->inline_suggestion_row_) {
        ed_clear_inline_suggestion(e);
        return;
    }
    const int col = pane->cursor.col;
    if (col == e->inline_suggestion_col_) return;  // no edit this frame
    // Backspace, or a motion back over the anchor: whatever the
    // suggestion was computed from no longer describes the line.
    if (col < e->inline_suggestion_col_) {
        ed_clear_inline_suggestion(e);
        return;
    }
    const int typed_len = col - e->inline_suggestion_col_;
    const StrView line = cur_line_view(e, pane->cursor.row);
    if (typed_len > (int)e->inline_suggestion_.len || e->inline_suggestion_col_ + typed_len > (int)line.len) {
        ed_clear_inline_suggestion(e);
        return;
    }
    const StrView typed = sv_sub(line, (size_t)e->inline_suggestion_col_, (size_t)typed_len);
    if (!sv_eq(sv_sub(str_view(&e->inline_suggestion_), 0, (size_t)typed_len), typed)) {
        ed_clear_inline_suggestion(e);
        return;
    }
    str_erase(&e->inline_suggestion_, 0, (size_t)typed_len);
    e->inline_suggestion_col_ = col;
    // Typed-through text counts toward the server's acceptedLength the
    // same way an explicit partial accept does -- both leave that prefix
    // of the original insertText sitting in the buffer.
    e->inline_suggestion_accepted_ += Utf16Length(typed);
    if (e->inline_suggestion_.len == 0) ed_clear_inline_suggestion(e);
}

// A byte that belongs to an identifier. Non-ASCII lead/continuation
// bytes count as word bytes so a UTF-8 identifier is taken whole
// rather than split mid-codepoint.
static bool inline_is_word_byte(char c) {
    unsigned char u = (unsigned char)c;
    return u >= 0x80 || isalnum(u) != 0 || c == '_';
}

int ed_accept_inline_suggestion_partial(EditorState *e, bool whole_line) {
    if (!ed_inline_suggestion_visible(e)) return 0;
    const StrView text = str_view(&e->inline_suggestion_);
    // How much of the remaining suggestion this accept takes. A word
    // accept steps over any leading whitespace and then one run of
    // word-or-punctuation characters, so the very common "accept just the
    // identifier Copilot guessed" lands where you expect; a line accept
    // takes everything up to (but not including) the next break.
    size_t take = 0;
    if (whole_line) {
        size_t nl = sv_find_char(text, '\n', 0);
        take = nl == SV_NPOS ? text.len : nl;
        // A suggestion that *starts* with a newline (the whole thing is on
        // following lines) would otherwise accept nothing at all and leave
        // the key looking dead -- take the break itself plus the next line.
        if (take == 0) {
            size_t next = sv_find_char(text, '\n', 1);
            take = next == SV_NPOS ? text.len : next;
        }
    } else {
        while (take < text.len && (text.ptr[take] == ' ' || text.ptr[take] == '\t')) take++;
        if (take < text.len && text.ptr[take] == '\n') {
            take++;
            while (take < text.len && (text.ptr[take] == ' ' || text.ptr[take] == '\t')) take++;
        }
        if (take < text.len && text.ptr[take] != '\n') {
            if (inline_is_word_byte(text.ptr[take])) {
                while (take < text.len && inline_is_word_byte(text.ptr[take])) take++;
            } else {
                take++;  // a run of punctuation is accepted one character at a time
            }
        }
    }
    if (take == 0) return 0;
    Str accepted = str_from(sv_sub(text, 0, take));
    Str rest = str_from(sv_tail(text, take));
    // Reuses the full-accept splice by temporarily making `accepted` the
    // whole suggestion, then re-anchoring the remainder at the cursor it
    // left behind. The accept hook is suppressed for that inner call (it
    // reports a *full* accept, which this isn't) and fired once here with
    // the real partial length instead.
    int saved_hook = e->inline_suggestion_accept_hook_ref_;
    int already = e->inline_suggestion_accepted_;
    e->inline_suggestion_accept_hook_ref_ = 0;
    str_set(&e->inline_suggestion_, str_view(&accepted));
    bool ok = ed_accept_inline_suggestion(e);
    e->inline_suggestion_accept_hook_ref_ = saved_hook;
    if (!ok) {
        str_free(&accepted);
        str_free(&rest);
        return 0;
    }
    int accepted_len = already + Utf16Length(str_view(&accepted));
    if (rest.len) {
        const CursorPos cursor = ed_cur_pane(e)->cursor;
        ed_set_inline_suggestion(e, str_view(&rest), cursor.row, cursor.col);
        e->inline_suggestion_accepted_ = accepted_len;
    }
    if (saved_hook != 0 && e->lua_) lua_env_call_ref_with_int(e->lua_, saved_hook, accepted_len);
    str_free(&accepted);
    str_free(&rest);
    return accepted_len;
}

bool ed_completion_resolve_info(EditorState *e, StrView text, Str *detail, Str *doc) {
    if (e->completion_resolve_hook_ref_ == 0 || !e->lua_) return false;
    Str d = STR_INIT, o = STR_INIT;
    const bool ok = lua_env_call_ref_with_string_for_detail_doc(e->lua_, e->completion_resolve_hook_ref_, text, &d, &o);
    if (ok) {
        str_set(detail, str_view(&d));
        str_set(doc, str_view(&o));
    }
    str_free(&d);
    str_free(&o);
    return ok;
}

// Display name for a Mode -- the status line's own label (the UI) and,
// since the addition of the agent-control socket, event.modeChanged's
// "mode" field (agent_rpc_events.c) both want the same string for the same
// mode, hence living here rather than as a UI-private helper.
const char *ModeName(EditorMode m, bool replace_mode, bool settings_panel) {
    switch (m) {
        case EDITOR_MODE_NORMAL: return "NORMAL";
        case EDITOR_MODE_INSERT: return replace_mode ? "REPLACE" : "INSERT";
        case EDITOR_MODE_VISUAL: return "VISUAL";
        case EDITOR_MODE_VISUAL_LINE: return "V-LINE";
        case EDITOR_MODE_VISUAL_BLOCK: return "V-BLOCK";
        case EDITOR_MODE_COMMAND: return "COMMAND";
        case EDITOR_MODE_SEARCH_FORWARD:
        case EDITOR_MODE_SEARCH_BACKWARD:
            return "SEARCH";
        case EDITOR_MODE_PROMPT: return "INPUT";
        case EDITOR_MODE_CONFIRM: return "CONFIRM";
        case EDITOR_MODE_SELECT: return "SELECT";
        case EDITOR_MODE_PREVIEW: return "PREVIEW";
        case EDITOR_MODE_ORG_BLOCK_SETTINGS: return settings_panel ? "SETTINGS" : "BLOCK-SETTINGS";
        case EDITOR_MODE_SIDEBAR: return "SIDEBAR";
        case EDITOR_MODE_PICKER: return "PICKER";
        case EDITOR_MODE_ROAM_GRAPH: return "ROAM-GRAPH";
        case EDITOR_MODE_WHICH_KEY: return "WHICHKEY";
        case EDITOR_MODE_HINT_CHAR:
        case EDITOR_MODE_HINT_LABEL:
            return "HINT";
        case EDITOR_MODE_QUICK_JUMP: return "QUICKJUMP";
        case EDITOR_MODE_TERMINAL: return "TERMINAL";
        case EDITOR_MODE_IMAGE: return "IMAGE";
        case EDITOR_MODE_IMAGE_EDITOR: return "IMAGE-EDIT";
        case EDITOR_MODE_MODEL3_D: return "3D-MODEL";
        case EDITOR_MODE_CAD_SKETCH: return "SKETCH";
        case EDITOR_MODE_CAD: return "CAD";
        case EDITOR_MODE_VIEWER: return "VIEWER";
        case EDITOR_MODE_PDF: return "PDF";
        case EDITOR_MODE_PDF_NAV: return "PDF-NAV";
        case EDITOR_MODE_PDF_ANNOTATE: return "PDF-ANNOT";
        case EDITOR_MODE_VIDEO: return "VIDEO";
        case EDITOR_MODE_MUSIC: return "MUSIC";
        case EDITOR_MODE_EXEC_APP: return "APP";
        case EDITOR_MODE_YOUTUBE: return "YOUTUBE";
        case EDITOR_MODE_HTML: return "HTML";
        case EDITOR_MODE_SIDEBAR_PANE: return "SIDEBAR";
        case EDITOR_MODE_OFFICE_NORMAL: return "NORMAL";
        case EDITOR_MODE_OFFICE_INSERT: return "INSERT";
        case EDITOR_MODE_OFFICE_VISUAL: return "VISUAL";
        case EDITOR_MODE_SHEET_NORMAL: return "NORMAL";
        case EDITOR_MODE_SHEET_INSERT: return "INSERT";
        case EDITOR_MODE_PRES_NORMAL: return "NORMAL";
        case EDITOR_MODE_PRES_INSERT: return "INSERT";
        case EDITOR_MODE_SHEET_VISUAL: return "VISUAL";
        case EDITOR_MODE_KANBAN_NORMAL: return "NORMAL";
        case EDITOR_MODE_KANBAN_INSERT: return "INSERT";
        case EDITOR_MODE_GANTT_NORMAL: return "NORMAL";
        case EDITOR_MODE_GANTT_INSERT: return "INSERT";
        case EDITOR_MODE_HOVER_FOCUS: return "HOVER";
    }
    return "?";
}

ThemeColor ParticipantColor(StrView id) {
    // A small fixed palette of vivid, mutually-distinguishable colors --
    // chosen to read reasonably against both a light and a dark theme's
    // background without per-theme tuning (this codebase has no existing
    // "identity color" infrastructure to hook into, see this function's
    // own declaration comment in the old C++ editor.h).
    static const ThemeColor kPalette[] = {
        {230, 76, 60, 255},   // red
        {230, 148, 40, 255},  // orange
        {170, 185, 40, 255},  // yellow-green
        {46, 184, 110, 255},  // green
        {32, 178, 170, 255},  // teal
        {52, 130, 230, 255},  // blue
        {155, 89, 220, 255},  // purple
        {230, 90, 160, 255},  // pink
    };
    // FNV-1a: cheap, stable across runs (unlike std::hash<std::string>,
    // which is only guaranteed stable within one process execution --
    // fine here since ids aren't persisted across restarts anyway, but
    // FNV-1a is just as simple to write directly).
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < id.len; i++) {
        unsigned char c = (unsigned char)id.ptr[i];
        hash ^= c;
        hash *= 16777619u;
    }
    return kPalette[hash % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

// --- Command-line completion (`:` command bar) -----------------------------

// Every literal name ExecuteCommandLine's dispatch chain recognizes after
// the range-command special cases (:s :g :v :d :y :m :t/:co, which take
// inline syntax rather than a plain "name<space>args" shape and aren't
// useful to offer here). Kept as a plain list rather than derived from the
// dispatch chain itself since that chain is an if/else ladder, not a table.
static const char *const kBuiltinCommandNames[] = {
    "w", "write", "w!", "write!", "wa", "wall", "q", "quit", "q!", "quit!", "qa", "qall", "qa!", "qall!",
    "wq", "x", "wq!", "x!", "wqa", "xa", "wqall", "xall", "e", "edit", "e!", "edit!", "split", "sp", "vsplit", "vs",
    "terminal", "term",
    "music", "exec", "youtube", "yt", "MepYoutube",
    "Mail", "MailSetup", "MailSignIn", "MailLock", "MailLog", "MailCompose", "MailSend", "MailSend!", "MailAttach", "MailDiscard",
    "close", "tabnew", "tabdelete", "tabclose", "tabnext", "tabn", "tabprevious", "tabp", "tabN",
    "wsnew", "wsnew!", "wsdelete", "wsdelete!", "wsclose", "wsclose!", "wsnext", "wsn", "wsprevious", "wsp",
    "wsrename", "ws", "workspace", "wslist", "workspaces", "wsadopt", "wsprune", "wssave", "wsrestore",
    "project", "projectclose", "projectclose!", "projectnext", "projectn", "projectprevious", "projectprev",
    "projectp", "projects",
    "bnext", "bn", "bprevious", "bprev", "bp", "bNext", "bN", "bdelete", "bd", "bdelete!", "bd!",
    "set", "normal", "norm", "normal!", "norm!", "MepNotifyClear", "MepNotifyDismiss",
    "MepNotifyPanel", "MepLayout", "MepScratch", "MepDraw", "MepZen", "MepPaneZoom", "colorscheme", "colo", "lua", "source",
    "MepNextSheet", "MepPrevSheet", "MepSheetSort", "MepSheetSortClear", "MepSheetFilter", "MepSheetFilterClear", "MepSheetFreeze", "MepSheetUnfreeze", "MepSheetZoom", "MepSheetWidth", "MepSheetHeight", "MepSheetAutofit", "MepSheetWrap", "MepSheetText", "MepSheetGrid", "MepSheetToggle", "MepSheetStats", "MepSheetFind", "MepSheetApply", "PresNew", "PresImage", "PresExport", "PresPresent", "PresBackground", "PresMath", "Model3DNew", "SketchNew", "CadNew", "CadExport", "Viewer", "ViewerBind", "ViewerRun", "Kanban", "Gantt", "Org", "Text", "CollabJoin", "CollabLeave",
    "CollabStatus", "AgentSocket",
};

// Commands whose last argument is a filesystem path, so completion after
// the command name should list directory entries rather than command names.
bool edh_command_takes_file_arg(StrView name) {
    static const char *const kFileCommands[] = {
        "w", "write", "w!", "write!", "wq", "x", "wq!", "x!", "wqa", "xa", "wqall", "xall", "e", "edit", "e!", "edit!",
        "split", "sp", "vsplit", "vs", "tabnew", "source", "project",
    };
    for (size_t i = 0; i < sizeof kFileCommands / sizeof kFileCommands[0]; i++) {
        if (sv_eq_cstr(name, kFileCommands[i])) return true;
    }
    return false;
}

// Expands a leading tilde in a command-line path to the user's home
// directory (`~user` forms are left alone); `path` unchanged when no home
// directory is available.
Str edh_expand_cmdline_tilde(StrView path) {
    if (path.len == 0 || path.ptr[0] != '~') return str_from(path);
    if (path.len > 1 && path.ptr[1] != '/'
#if defined(_WIN32)
        && path.ptr[1] != '\\'
#endif
    ) return str_from(path);
    const char *home = getenv("HOME");
#if defined(_WIN32)
    if (home == NULL || home[0] == '\0') home = getenv("USERPROFILE");
#endif
    if (home == NULL || home[0] == '\0') return str_from(path);
    Str out = str_from_cstr(home);
    str_append(&out, sv_tail(path, 1));
    return out;
}

// Directories sort before files; within each group, sort by name.
static int cmdline_dir_entry_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const DirEntry *a = (const DirEntry *)pa, *b = (const DirEntry *)pb;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    return sv_cmp(str_view(&a->name), str_view(&b->name));
}

static int cmdline_str_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view((const Str *)pa), str_view((const Str *)pb));
}

// command_line_.replace(word_start, npos, with)
static void cmdline_replace_tail(EditorState *e, int word_start, StrView with) {
    Str copy = str_from(with);  // `with` may point into command_line_
    str_truncate(&e->command_line_, (size_t)word_start);
    str_append(&e->command_line_, str_view(&copy));
    str_free(&copy);
}

// Recomputed only on Tab (unlike the Insert-mode popup, which recomputes on
// every keystroke) -- command names and directory listings are cheap, small
// sets that don't need to auto-narrow as you type the way word completion
// does. A single match completes in place with no popup; multiple matches
// splice in their longest common prefix (classic shell-style partial
// completion) and open the popup so Ctrl-N/Ctrl-P/Enter can pick one.
void ed_update_cmdline_completion(EditorState *e) {
    e->cmdline_completion_open_ = false;
    picker_item_list_free(&e->cmdline_completion_items_);

    StrList candidates = STRLIST_INIT;
    int word_start = 0;

    size_t sp = sv_find_char(str_view(&e->command_line_), ' ', 0);
    if (sp == SV_NPOS) {
        const StrView prefix = str_view(&e->command_line_);
        if (prefix.len == 0) return;
        for (size_t i = 0; i < sizeof kBuiltinCommandNames / sizeof kBuiltinCommandNames[0]; i++) {
            StrView n = sv_from_cstr(kBuiltinCommandNames[i]);
            if (sv_starts_with(n, prefix)) strlist_push(&candidates, n);
        }
        StrList lua_names = ed_lua_command_names(e);
        for (size_t i = 0; i < lua_names.len; i++) {
            StrView n = str_view(&lua_names.items[i]);
            if (sv_starts_with(n, prefix)) strlist_push(&candidates, n);
        }
        strlist_free(&lua_names);
        sort_like_std(candidates.items, candidates.len, sizeof(Str), cmdline_str_cmp, NULL);
        // std::unique
        size_t w = 0;
        for (size_t r = 0; r < candidates.len; r++) {
            if (w > 0 && sv_eq(str_view(&candidates.items[w - 1]), str_view(&candidates.items[r]))) {
                str_free(&candidates.items[r]);
                continue;
            }
            candidates.items[w++] = candidates.items[r];
        }
        candidates.len = w;
        word_start = 0;
    } else {
        const StrView cmdline = str_view(&e->command_line_);
        if (!edh_command_takes_file_arg(sv_sub(cmdline, 0, sp))) return;
        size_t token_start = sv_rfind_char(cmdline, ' ') + 1;
        Str token = str_from(sv_tail(cmdline, token_start));
        size_t slash = sv_rfind_char(str_view(&token), '/');
        Str dir = slash == SV_NPOS ? str_from(SV_LIT("")) : str_from(sv_sub(str_view(&token), 0, slash + 1));
        Str base_prefix =
            slash == SV_NPOS ? str_from(str_view(&token)) : str_from(sv_tail(str_view(&token), slash + 1));
        // A bare `~` completes to `~/` so the next Tab lists the home dir.
        if (sv_eq_cstr(str_view(&token), "~")) {
            str_push(&e->command_line_, '/');
            str_free(&token);
            str_free(&dir);
            str_free(&base_prefix);
            return;
        }
        // `~/...` lists $HOME but the typed `~` stays in the command line
        // (ExecuteCommandLine expands it when the command runs).
        Str list_dir = dir.len == 0 ? str_from(SV_LIT(".")) : edh_expand_cmdline_tilde(str_view(&dir));

        DirEntryList entries = ed_list_directory(e, str_view(&list_dir));
        // Drop entries whose name doesn't start with the already-typed
        // prefix, and dotfiles unless the prefix itself starts with '.'
        // (shell/vim behaviour -- otherwise .git & co. crowd the list).
        const bool want_hidden = base_prefix.len && base_prefix.ptr[0] == '.';
        size_t w = 0;
        for (size_t r = 0; r < entries.len; r++) {
            const DirEntry *de = &entries.items[r];
            bool drop;
            if (!want_hidden && de->name.len && de->name.ptr[0] == '.') drop = true;
            else drop = !sv_starts_with(str_view(&de->name), str_view(&base_prefix));
            if (drop) {
                dir_entry_free(&entries.items[r]);
                continue;
            }
            entries.items[w++] = entries.items[r];
        }
        entries.len = w;
        sort_like_std(entries.items, entries.len, sizeof(DirEntry), cmdline_dir_entry_cmp, NULL);
        for (size_t i = 0; i < entries.len; i++) {
            Str c = str_from(str_view(&dir));
            str_append(&c, str_view(&entries.items[i].name));
            if (entries.items[i].is_dir) str_push(&c, '/');
            strlist_push(&candidates, str_view(&c));
            str_free(&c);
        }
        word_start = (int)token_start;
        dir_entry_list_free(&entries);
        str_free(&list_dir);
        str_free(&token);
        str_free(&dir);
        str_free(&base_prefix);
    }

    if (candidates.len == 0) {
        strlist_free(&candidates);
        return;
    }

    if (candidates.len == 1) {
        cmdline_replace_tail(e, word_start, str_view(&candidates.items[0]));
        strlist_free(&candidates);
        return;
    }

    StrView common = str_view(&candidates.items[0]);
    for (size_t i = 1; i < candidates.len; i++) {
        size_t j = 0;
        const Str *c = &candidates.items[i];
        while (j < common.len && j < c->len && common.ptr[j] == c->ptr[j]) j++;
        common.len = j;
    }
    cmdline_replace_tail(e, word_start, common);

    for (size_t i = 0; i < candidates.len; i++) {
        PickerItem item;
        picker_item_init(&item);
        item.display = str_from(str_view(&candidates.items[i]));
        item.data = str_from(str_view(&candidates.items[i]));
        array_push(&e->cmdline_completion_items_, item);
    }
    strlist_free(&candidates);
    e->cmdline_completion_selected_ = 0;
    e->cmdline_completion_word_start_ = word_start;
    e->cmdline_completion_open_ = true;
}

void ed_cmdline_completion_next(EditorState *e) {
    if (e->cmdline_completion_selected_ + 1 < (int)e->cmdline_completion_items_.len) {
        e->cmdline_completion_selected_++;
    }
}

void ed_cmdline_completion_prev(EditorState *e) {
    if (e->cmdline_completion_selected_ > 0) e->cmdline_completion_selected_--;
}

void ed_accept_cmdline_completion(EditorState *e) {
    if (e->cmdline_completion_selected_ < 0 ||
        e->cmdline_completion_selected_ >= (int)e->cmdline_completion_items_.len) {
        e->cmdline_completion_open_ = false;
        return;
    }
    const Str *item = &e->cmdline_completion_items_.items[(size_t)e->cmdline_completion_selected_].data;
    cmdline_replace_tail(e, e->cmdline_completion_word_start_, str_view(item));
    e->cmdline_completion_open_ = false;
}

// --- Mode transitions ----------------------------------------------------

void ed_enter_insert(EditorState *e) {
    e->mode_ = EDITOR_MODE_INSERT;
    str_clear(&e->status_message_);
}

void ed_enter_normal(EditorState *e) {
    // PushUndo() (and the change_epoch_ bump inside it) fires once at
    // Insert-mode *entry*, capturing the pre-edit state as the undo
    // checkpoint -- matching vim's own "one insert session = one undo
    // step" semantics, but leaving change_epoch_ stale for the entire
    // duration of an insert session: a poller (mep.on_buffer_changed)
    // watching change_epoch_ would see the buffer as unchanged from the
    // moment typing starts until the *next* distinct edit begins,
    // completely missing whatever was just typed. Bump the epoch again
    // here (not PushUndo() -- that would record a second, spurious undo
    // checkpoint) so leaving Insert mode also counts as a change.
    if (e->mode_ == EDITOR_MODE_INSERT) e->change_epoch_++;
    // A new Insert session must query again even when it starts with the same prefix.
    editor_completion_reset_query(&e->completion_query_);
    // Same staleness argument for the inline suggestion: it's already
    // invisible outside Insert mode (InlineSuggestionVisible), but leaving
    // it in place would make it reappear on re-entering Insert at the same
    // spot in a buffer that may have changed in between.
    ed_clear_inline_suggestion(e);
    // Remember the selection being left so `gv` can restore it later --
    // must happen before mode_ is overwritten below. Vim's `gv` also
    // restores Visual Block as a block; mep's last-visual memory only has
    // room for a linewise/charwise bool (has_last_visual_/
    // last_visual_linewise_), so a block selection is remembered as a
    // plain charwise one covering the same anchor/cursor -- a known,
    // small degradation versus restoring the actual block shape.
    if (e->mode_ == EDITOR_MODE_VISUAL || e->mode_ == EDITOR_MODE_VISUAL_LINE ||
        e->mode_ == EDITOR_MODE_VISUAL_BLOCK) {
        e->has_last_visual_ = true;
        e->last_visual_linewise_ = (e->mode_ == EDITOR_MODE_VISUAL_LINE);
        e->last_visual_anchor_ = ed_cur_pane(e)->visual_anchor;
        e->last_visual_cursor_ = ed_cur_pane(e)->cursor;
    }
    e->mode_ = EDITOR_MODE_NORMAL;
    e->replace_mode_ = false;
    str_clear(&e->replace_overwritten_);
    e->pending_op_ = 0;
    e->pending_op_count_ = 0;
    e->pending_g_ = false;
    e->pending_find_ = 0;
    e->pending_mark_jump_ = 0;
    e->pending_mark_set_ = false;
    e->pending_textobj_scope_ = 0;
    e->pending_ctrl_w_ = false;
    e->pending_org_export_ = false;
    e->pending_z_ = false;
    e->pending_capital_z_ = false;
    e->pending_count_ = 0;
    e->awaiting_register_name_ = false;
    e->pending_register_ = 0;
    e->pending_register_append_ = false;
    e->pending_macro_record_ = false;
    e->awaiting_macro_play_ = false;
    e->pending_replace_ = false;
    e->pending_replace_count_ = 0;
    // last_find_cmd_/last_find_char_ deliberately NOT reset here: ; and ,
    // should keep working after a trip through Insert mode or another
    // buffer, matching Vim.
    str_clear(&e->command_line_);
    ed_clamp_cursor(e);
}

void ed_enter_visual(EditorState *e, bool linewise) {
    e->mode_ = linewise ? EDITOR_MODE_VISUAL_LINE : EDITOR_MODE_VISUAL;
    e->visual_direction_ = 1;
    ed_cur_pane(e)->visual_anchor = ed_cur_pane(e)->cursor;
}

void ed_enter_visual_block(EditorState *e) {
    e->mode_ = EDITOR_MODE_VISUAL_BLOCK;
    e->visual_direction_ = 1;
    ed_cur_pane(e)->visual_anchor = ed_cur_pane(e)->cursor;
    e->block_to_eol_ = false;
    e->block_want_col_ = ed_cur_pane(e)->cursor.col;
}

void ed_enter_command(EditorState *e) {
    e->mode_ = EDITOR_MODE_COMMAND;
    str_clear(&e->command_line_);
    e->cmd_history_index_ = -1;
}

void ed_enter_search(EditorState *e, bool forward) {
    e->mode_ = forward ? EDITOR_MODE_SEARCH_FORWARD : EDITOR_MODE_SEARCH_BACKWARD;
    str_clear(&e->search_query_);
    e->search_history_index_ = -1;
    // incsearch previews matches from -- and Escape restores the cursor
    // to -- wherever the cursor was when the prompt opened, not wherever a
    // pending operator's own start was (the two coincide whenever '/'/'?'
    // is the very first key of the command, which is every case reachable
    // today, but keeping them conceptually separate matches how
    // pending_op_start_ itself is captured independently of the cursor).
    e->search_anchor_ = ed_cur_pane(e)->cursor;
    ed_clear_namespace(e, ed_create_namespace(e, SV_LIT("__mep_incsearch")));
}

// MotionPosition <-> CursorPos.
static MotionPosition AsMotion(CursorPos pos) {
    MotionPosition m = {pos.row, pos.col};
    return m;
}
static CursorPos AsCursor(MotionPosition pos) {
    CursorPos c = {pos.row, pos.col};
    return c;
}
static MotionRange AsRange(CursorPos start, CursorPos end) {
    MotionRange r = {AsMotion(start), AsMotion(end)};
    return r;
}

// Live preview for the search prompt (VIM_PARITY_PLAN.md Phase 4's
// incsearch stretch item): re-searches from search_anchor_ on every
// keystroke, previewing the cursor at the match (scrolling it into view
// for free, since the normal per-frame scroll-follows-cursor logic doesn't
// care why the cursor moved) and highlighting the matched span via the
// same Decoration/hl_group pipeline every other feature (diagnostics,
// git-gutter, colorizer, ...) uses. An empty query or a failed search
// leaves the cursor at the anchor with nothing highlighted, matching Vim's
// incsearch (it doesn't jump around on a pattern that doesn't match yet).
void ed_update_inc_search(EditorState *e) {
    int ns = ed_create_namespace(e, SV_LIT("__mep_incsearch"));
    ed_clear_namespace(e, ns);
    ed_cur_pane(e)->cursor = e->search_anchor_;
    ed_clamp_cursor(e);
    MotionRange match;
    memset(&match, 0, sizeof match);
    bool wrapped = false;
    if (!editor_motion_search(ed_buf(e), str_view(&e->search_query_), AsMotion(e->search_anchor_),
                              e->mode_ == EDITOR_MODE_SEARCH_FORWARD, e->ignore_case_, false, &match, &wrapped))
        return;
    ed_cur_pane(e)->cursor = AsCursor(match.start);
    ed_clamp_cursor(e);
    editor_motion_highlight_search(ed_buf(e), ns, match);
}

// --- Search --------------------------------------------------------------

// Lowercases a string using ASCII-only case folding (no locale/Unicode support).
Str edh_to_lower_ascii(StrView s) {
    Str out = str_from(s);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

size_t ed_ci_find(EditorState *e, StrView hay, StrView needle, size_t from) {
    return editor_motion_find_literal(hay, needle, from, e->ignore_case_);
}

bool ed_find_next(EditorState *e, StrView pattern, bool forward, CursorPos *result, bool *wrapped) {
    const CursorPos cursor = ed_cur_pane(e)->cursor;
    MotionRange match;
    memset(&match, 0, sizeof match);
    if (!editor_motion_search(ed_buf(e), pattern, AsMotion(cursor), forward, e->ignore_case_, e->wrapscan_, &match,
                              wrapped))
        return false;
    *result = AsCursor(match.start);
    return true;
}

void ed_perform_search(EditorState *e, bool forward) {
    CursorPos result = {0, 0};
    bool wrapped = false;
    if (ed_find_next(e, str_view(&e->last_search_), forward, &result, &wrapped)) {
        ed_record_jump_from(e, ed_cur_pane(e)->cursor);
        ed_cur_pane(e)->cursor = result;
        ed_clamp_cursor(e);
        str_set(&e->status_message_, wrapped ? (forward ? SV_LIT("search hit BOTTOM, continuing at TOP")
                                                        : SV_LIT("search hit TOP, continuing at BOTTOM"))
                                             : SV_LIT(""));
    } else {
        str_set(&e->status_message_, SV_LIT("E486: Pattern not found: "));
        str_append(&e->status_message_, str_view(&e->last_search_));
    }
}

void ed_search_word_under_cursor(EditorState *e, bool forward) {
    CursorPos start = {0, 0}, end = {0, 0};
    ed_word_object_range(e, ed_cur_pane(e)->cursor, false, false, &start, &end);
    if (start.row != end.row || end.col <= start.col) {
        str_set(&e->status_message_, SV_LIT("E348: No string under cursor"));
        return;
    }
    str_set(&e->last_search_,
            sv_sub(cur_line_view(e, start.row), (size_t)start.col, (size_t)(end.col - start.col)));
    e->last_search_forward_ = forward;
    ed_perform_search(e, forward);
}

// --- Motions ---------------------------------------------------------------

// word motion: stops at the boundary between whitespace, "word" chars
// (alnum/'_'), and "punct" chars (everything else) -- so "foo.bar" is
// three words. Crosses line boundaries at start/end of line, stopping on
// a blank line as a word of its own, matching Vim.

CursorPos ed_move_word_forward(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_word_forward(ed_buf(e), AsMotion(from), false));
}

CursorPos ed_move_word_backward(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_word_backward(ed_buf(e), AsMotion(from), false));
}

// MoveWORDForward
CursorPos ed_move_word_forward_2(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_word_forward(ed_buf(e), AsMotion(from), true));
}

// MoveWORDBackward
CursorPos ed_move_word_backward_2(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_word_backward(ed_buf(e), AsMotion(from), true));
}

CursorPos ed_move_word_end_forward(EditorState *e, CursorPos from, bool big) {
    return AsCursor(editor_motion_word_end_forward(ed_buf(e), AsMotion(from), big));
}

CursorPos ed_move_word_end_backward(EditorState *e, CursorPos from, bool big) {
    return AsCursor(editor_motion_word_end_backward(ed_buf(e), AsMotion(from), big));
}

CursorPos ed_first_non_blank(EditorState *e, int row) {
    return AsCursor(editor_motion_first_nonblank(ed_buf(e), row));
}

CursorPos ed_move_paragraph_forward(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_paragraph(ed_buf(e), AsMotion(from), true));
}

CursorPos ed_move_paragraph_backward(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_paragraph(ed_buf(e), AsMotion(from), false));
}

CursorPos ed_move_sentence_forward(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_sentence(ed_buf(e), AsMotion(from), true));
}

CursorPos ed_move_sentence_backward(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_sentence(ed_buf(e), AsMotion(from), false));
}

CursorPos ed_move_matching_bracket(EditorState *e, CursorPos from) {
    return AsCursor(editor_motion_match_bracket(ed_buf(e), AsMotion(from)));
}

// --- Text objects ------------------------------------------------------

void ed_word_object_range(EditorState *e, CursorPos cursor, bool around, bool big, CursorPos *start, CursorPos *end) {
    const MotionRange range = editor_motion_word_object(ed_buf(e), AsMotion(cursor), around, big);
    *start = AsCursor(range.start);
    *end = AsCursor(range.end);
}

bool ed_paragraph_object_range(EditorState *e, CursorPos cursor, bool around, CursorPos *start, CursorPos *end,
                               int count, int direction) {
    MotionRange range;
    memset(&range, 0, sizeof range);
    if (!editor_motion_paragraph_object(ed_buf(e), AsMotion(cursor), around, count, direction, &range)) return false;
    *start = AsCursor(range.start);
    *end = AsCursor(range.end);
    return true;
}

bool ed_resolve_text_object(EditorState *e, char scope, char obj, CursorPos cursor, CursorPos *start, CursorPos *end,
                            bool *linewise, int count) {
    MotionRange range;
    memset(&range, 0, sizeof range);
    if (!editor_motion_text_object(ed_buf(e), AsMotion(cursor), scope, obj, count, &range, linewise)) return false;
    *start = AsCursor(range.start);
    *end = AsCursor(range.end);
    return true;
}

bool ed_resolve_motion(EditorState *e, char c, CursorPos from, int count, CursorPos *target, bool *linewise,
                       bool *inclusive) {
    MotionPosition resolved = {0, 0};
    if (!editor_motion_resolve(ed_buf(e), ed_cur_pane(e), c, AsMotion(from), count, &resolved, linewise, inclusive))
        return false;
    *target = AsCursor(resolved);
    return true;
}

bool ed_resolve_find(EditorState *e, char cmd, CursorPos from, char ch, int count, CursorPos *target) {
    MotionPosition resolved = {0, 0};
    if (!editor_motion_find(ed_buf(e), cmd, AsMotion(from), ch, count, &resolved)) return false;
    *target = AsCursor(resolved);
    return true;
}

// `` `x `` jumps to a mark's exact position; `'x` jumps to the first
// non-blank of its line (linewise). `` `` ``/`''` reuse this for the
// "previous jump" pseudo-mark: cmd == mark (`` `` `` or `''`) means "the
// spot recorded by the last RecordJumpFrom call" rather than a named mark.
bool ed_resolve_mark(EditorState *e, char cmd, char mark, CursorPos *target, bool *linewise) {
    return editor_motion_mark(ed_buf(e), cmd, mark, target, linewise);
}

// Keeps marks pointing at the same TEXT (not the same row number) across
// edits that insert/delete whole lines -- called right after the
// Buf().lines.insert/erase that does the actual shifting, so LineCount()
// already reflects the new state. See the declaration in the old C++ editor.h for the
// at_row/count sign convention. The rule itself (including what happens
// to a mark that pointed inside a deleted run: it collapses to the
// deletion point rather than going stale or vanishing) is
// ShiftRowForLineEdit in line_edit.h, shared with the fold shifter below
// and unit-tested there.
void ed_shift_marks_for_line_edit(EditorState *e, int at_row, int count) {
    ed_shift_marks_for_line_edit_2(e, ed_buf(e), at_row, count);
}

void ed_shift_marks_for_line_edit_2(EditorState *e, BufferCore *buf, int at_row, int count) {
    (void)e;
    editor_buffer_marks_shift(buf, at_row, count);
}

void ed_shift_marks_for_text_swap(EditorState *e, BufferCore *buf, const StrList *before) {
    (void)e;
    if (!buf->mark_mask && !buf->has_last_jump) return;
    const int delta = (int)buf->lines.len - (int)before->len;
    if (delta == 0) return;
    StrView *old_views = before->len ? (StrView *)malloc(before->len * sizeof(StrView)) : NULL;
    StrView *new_views = buf->lines.len ? (StrView *)malloc(buf->lines.len * sizeof(StrView)) : NULL;
    for (size_t i = 0; i < before->len; i++) old_views[i] = str_view(&before->items[i]);
    for (size_t i = 0; i < buf->lines.len; i++) new_views[i] = str_view(&buf->lines.items[i]);
    const int first = line_edit_first_differing_row(old_views, before->len, new_views, buf->lines.len);
    free(old_views);
    free(new_views);
    editor_buffer_marks_shift(buf, first, delta);
}

// Shifts the active buffer's decorations to follow the same line insert/delete
// the marks/folds shifters above track, so highlight (and every other)
// decoration stays glued to its text between rebuilds. See the declaration in
// the old C++ editor.h for the full rationale (the "text reverts to white while deleting
// lines" symptom) and the at_row/count sign convention.
void ed_shift_decorations_for_line_edit(EditorState *e, int at_row, int count) {
    if (count == 0) return;
    // The inline-maths renders too, so a line opened or deleted above a
    // table of formulas leaves them matching what the next LaTeX scan
    // finds, and it keeps them (OrgLatexScanDelta) instead of rendering
    // every one below the edit again.
    // (Not mepml's: its layout keys its own records by row, and its scan
    // registers every span afresh anyway.)
    if (intmap_len(&ed_buf(e)->org_latex_inline) != 0 && !ed_is_mepml_buffer(e))
        editor_org_shift_latex_inline(ed_buf(e), at_row, count);
    editor_decorations_shift(&ed_buf(e)->decorations, at_row, count, buf_line_count(ed_buf(e)));
}

// Records where a "big jump" (G, gg, a mark jump, a search) started from,
// so `` `` ``/`''` can return to it. Called with the pre-jump cursor.
void ed_record_jump_from(EditorState *e, CursorPos pos) { editor_motion_record_jump(ed_buf(e), ed_cur_pane(e), &pos); }

void ed_push_jump(EditorState *e, CursorPos pos, int buffer_id) {
    editor_motion_push_jump(ed_cur_pane(e), &pos, buffer_id);
}

void ed_jump_list_back(EditorState *e) {
    if (editor_motion_jump_step(ed_cur_pane(e), e->buffers_.len, false)) ed_clamp_cursor(e);
}

void ed_jump_list_forward(EditorState *e) {
    if (editor_motion_jump_step(ed_cur_pane(e), e->buffers_.len, true)) ed_clamp_cursor(e);
}

// lua_commands_.find(name) + lua_->CallRefWithString(ref, "").
static void call_lua_command_empty(EditorState *e, const char *name) {
    const int *ref = (const int *)strmap_get(&e->lua_commands_, sv_from_cstr(name));
    if (ref && e->lua_) lua_env_call_ref_with_string(e->lua_, *ref, SV_LIT(""));
}

static bool filename_is_org(EditorState *e) {
    const StrView filename = str_view(&ed_buf(e)->filename);
    return !(filename.len < 4 || !sv_ends_with(filename, SV_LIT(".org")));
}

void ed_try_run_org_babel_at_cursor(EditorState *e) {
    // A presented slide's code runs as the document's block (its options
    // and results are the document's, not the slide's).
    if (ed_mepml_present_active(e) && ed_cur_pane(e)->buffer_id == ed_mepml_present_view_buffer(e)) {
        ed_mepml_present_run_blocks(e, ed_cur_pane(e)->cursor.row);
        return;
    }
    // C-c C-c in a mepml document runs its code block (kBuiltinMepml).
    if (ed_is_mepml_buffer(e)) {
        call_lua_command_empty(e, "MepmlExecute");
        return;
    }
    if (!filename_is_org(e)) return;
    call_lua_command_empty(e, "MepOrgBabelExecute");
}

void ed_try_run_org_export(EditorState *e, char format_key) {
    if (ed_is_mepml_buffer(e) && format_key == 'h') {
        call_lua_command_empty(e, "MepmlExportHtml");
        return;
    }
    if (!filename_is_org(e)) return;
    const char *command = NULL;
    switch (format_key) {
        case 'h': command = "MepOrgExportHtml"; break;
        case 'p': command = "MepOrgExportPdf"; break;
        case 'o': command = "MepOrgExportOdt"; break;
        case 'm': command = "MepOrgExportMarkdown"; break;
        case 'a': command = "MepOrgExportAscii"; break;
        default: return;
    }
    call_lua_command_empty(e, command);
}

// --- Operators -------------------------------------------------------------

// registers_[name] (std::unordered_map::operator[]: created empty when absent).
static Register *register_slot(EditorState *e, char name) {
    const uint64_t key = (uint64_t)(unsigned char)name;
    Register **slot = (Register **)intmap_get(&e->registers_, key);
    if (slot && *slot) return *slot;
    Register *reg = (Register *)malloc(sizeof *reg);
    editor_register_init(reg);
    *(Register **)intmap_put(&e->registers_, key, NULL) = reg;
    return reg;
}

static void op_register_write(void *context, char reg, StrView text, bool linewise, bool append, bool clear_blockwise) {
    Register *target = register_slot((EditorState *)context, reg);
    StrView data = text.ptr ? text : SV_LIT("");
    if (append) {
        str_append(&target->text, data);
        target->linewise = target->linewise || linewise;
    } else {
        str_set(&target->text, data);
        target->linewise = linewise;
    }
    if (clear_blockwise) target->blockwise = false;
}

static void op_register_copy(void *context, char destination, char source) {
    EditorState *e = (EditorState *)context;
    // C++17 `registers[destination] = registers[source]`: the right side first.
    Register *src = register_slot(e, source);
    Register *dst = register_slot(e, destination);
    editor_register_copy(dst, src);
}

static void op_sync_clipboard(void *context) { ed_sync_unnamed_to_system_clipboard((EditorState *)context); }

static void op_checkpoint(void *context) { ed_push_undo((EditorState *)context); }

static void op_indent(void *context, int first, int last, int levels) {
    ed_indent_lines((EditorState *)context, first, last, levels);
}

static void op_format(void *context, int first, int last) { ed_format_lines((EditorState *)context, first, last); }

static void op_shift(void *context, MotionLineEdit edit) {
    EditorState *e = (EditorState *)context;
    ed_shift_marks_for_line_edit(e, edit.row, edit.delta);
    ed_shift_folds_for_line_edit(e, edit.row, edit.delta);
    ed_shift_decorations_for_line_edit(e, edit.row, edit.delta);
}

static void op_finish(void *context, MotionPosition cursor, bool insert) {
    EditorState *e = (EditorState *)context;
    ed_cur_pane(e)->cursor = AsCursor(cursor);
    if (insert) ed_enter_insert(e);
    else ed_clamp_cursor(e);
}

void ed_apply_operator(EditorState *e, char op, CursorPos start, CursorPos end, bool linewise) {
    static const MotionOperatorOps ops = {
        {op_register_write, op_register_copy, op_sync_clipboard},
        op_checkpoint,
        op_indent,
        op_format,
        op_shift,
        op_finish,
    };
    // Consume the register prefix even for operators that do not write a register.
    char name = 0;
    bool append = false;
    ed_take_register_spec(e, &name, &append);
    editor_motion_apply_operator(ed_buf(e), AsRange(start, end), linewise, op, name, append, &ops, e);
}

void ed_apply_operator_to_selection_or_current_line(EditorState *e, char op) {
    if (ed_has_visual_selection(e)) {
        CursorPos s = {0, 0}, en = {0, 0};
        ed_visual_range(e, &s, &en);
        bool linewise = (e->mode_ == EDITOR_MODE_VISUAL_LINE);
        if (!linewise) en.col += 1;
        ed_apply_operator(e, op, s, en, linewise);
    } else {
        int row = ed_cur_pane(e)->cursor.row;
        CursorPos at = {row, 0};
        ed_apply_operator(e, op, at, at, true);
    }
}

void ed_apply_case_change(EditorState *e, CursorPos start, CursorPos end, bool linewise, char mode) {
    ed_push_undo(e);
    editor_motion_case_range(ed_buf(e), AsRange(start, end), linewise, mode);
}

// The delimiters Visual-mode `gc` wraps a line in (ToggleCommentLines),
// looked up by the buffer's own file extension (LspFiletype). Grouped by
// comment syntax rather than listed one extension per row -- one entry
// per marker, its extensions space-separated. `suffix` is empty for the
// ordinary line-comment languages and non-empty only where the language
// has no line comment at all and a single-line block comment is the only
// way to say it (CSS, HTML/XML, Maxima). An extension that isn't here
// gets no guess: `gc` says so and leaves the text alone, rather than
// inserting a marker the language would choke on.
typedef struct CommentSyntax {
    const char *prefix;
    const char *suffix;
    const char *extensions;
} CommentSyntax;
static const CommentSyntax kCommentSyntaxes[] = {
    {"//", "",
     "c h cpp cc cxx hpp hh hxx ino cs java js mjs cjs jsx ts tsx go rs swift kt kts scala dart zig "
     "d php proto glsl vert frag wgsl scss less mepml"},
    {"#", "",
     "py pyi sh bash zsh fish ksh rb pl pm r jl nix yaml yml toml cmake mk tf hcl ex exs cr awk tcl "
     "ps1 conf gitignore dockerfile org"},
    {"--", "", "lua hs sql elm adb ads vhd vhdl"},
    {";", "", "el lisp cl clj cljs scm rkt ss ini asm s"},
    {"\"", "", "vim"},
    {"'", "", "vb"},
    {"//", "", "pas pp lpr dpr inc"},  // Pascal
    // Objective-C: .mm, and "objc" for a .m or .h that reads as it
    // (CommentFiletypeOf); an Octave .m is "octave".
    {"//", "", "mm objc"},
    {"%", "", "octave"},
    // Prolog: .pro, .prolog, and "prolog" for a .pl that reads as it
    // (CommentFiletypeOf, pl_dialect.h); a Perl .pl keeps "#".
    {"%", "", "prolog pro"},
    {"%", "", "tex sty cls bib erl hrl"},
    {"!", "", "f for f90 f95 f03"},
    // COBOL's floating comment: valid anywhere in free format and, written at
    // the line's indentation, from column 8 on in fixed format.
    {"*>", "", "cob cbl cobol cpy"},
    {"/*", "*/", "css mac dem mc max"},
    {"<!--", "-->", "html htm xhtml xml svg vue"},
};

// Is `c` whitespace as `std::istringstream >> std::string` skips it (the C locale's isspace)?
static bool is_stream_space(char c) { return isspace((unsigned char)c) != 0; }

// The next whitespace-separated word of `s` from *pos (std::istringstream >>
// std::string); false at the end.
static bool next_stream_word(StrView s, size_t *pos, StrView *word) {
    size_t i = *pos;
    while (i < s.len && is_stream_space(s.ptr[i])) i++;
    if (i >= s.len) {
        *pos = i;
        return false;
    }
    size_t j = i;
    while (j < s.len && !is_stream_space(s.ptr[j])) j++;
    *word = sv_sub(s, i, j - i);
    *pos = j;
    return true;
}

// Looks up a filetype's line-comment delimiters for Visual-mode `gc`.
// `ft` is the buffer's extension-derived filetype, already lowercased.
// True if `ft` has a known comment syntax; false (outputs untouched) otherwise.
static bool CommentSyntaxForFiletype(StrView ft, const char **prefix, const char **suffix) {
    if (ft.len == 0) return false;
    for (size_t i = 0; i < sizeof kCommentSyntaxes / sizeof kCommentSyntaxes[0]; i++) {
        const CommentSyntax *syntax = &kCommentSyntaxes[i];
        StrView exts = sv_from_cstr(syntax->extensions);
        size_t pos = 0;
        StrView ext;
        while (next_stream_word(exts, &pos, &ext)) {
            if (!sv_eq(ext, ft)) continue;
            *prefix = syntax->prefix;
            *suffix = syntax->suffix;
            return true;
        }
    }
    return false;
}

// The filetype comment markers are looked up by: the extension, except that
// a .m is "objc" or "octave", an .h that reads as Objective-C is "objc"
// (m_dialect.h) and a .pl that reads as Prolog is "prolog" (pl_dialect.h),
// from the buffer's first lines.
static Str CommentFiletypeOf(StrView filename, const StrList *lines) {
    Str ft = LspFiletype(filename);
    str_ascii_lower(&ft);
    StrView v = str_view(&ft);
    if (!sv_eq_cstr(v, "m") && !sv_eq_cstr(v, "h") && !sv_eq_cstr(v, "pl")) return ft;
    Str text = STR_INIT;
    for (size_t i = 0; i < lines->len && i < 600 && text.len < 32768; i++) {
        str_append(&text, str_view(&lines->items[i]));
        str_push(&text, '\n');
    }
    Str out;
    if (sv_eq_cstr(v, "pl")) {
        out = strcmp(pl_dialect(str_view(&text)), "prolog") == 0 ? str_from(SV_LIT("prolog")) : str_from(v);
    } else if (sv_eq_cstr(v, "m")) {
        out = str_from_cstr(m_dialect(str_view(&text)));
    } else {
        out = m_dialect_objc_header(str_view(&text)) ? str_from(SV_LIT("objc")) : str_from(v);
    }
    str_free(&text);
    str_free(&ft);
    return out;
}

// gc: see the declaration in the old C++ editor.h for the contract.
void ed_toggle_comment_lines(EditorState *e, int start_row, int end_row) {
    const char *prefix_c = "", *suffix_c = "";
    Str ft = CommentFiletypeOf(str_view(&ed_buf(e)->filename), &ed_buf(e)->lines);
    if (!CommentSyntaxForFiletype(str_view(&ft), &prefix_c, &suffix_c)) {
        if (ft.len == 0) {
            ed_set_status_message(e, SV_LIT("No comment marker known for this buffer"));
        } else {
            Str msg = str_from(SV_LIT("No comment marker known for ."));
            str_append(&msg, str_view(&ft));
            str_append(&msg, SV_LIT(" files"));
            ed_set_status_message(e, str_view(&msg));
            str_free(&msg);
        }
        str_free(&ft);
        return;
    }
    str_free(&ft);
    const StrView prefix = sv_from_cstr(prefix_c), suffix = sv_from_cstr(suffix_c);
    if (start_row < 0) start_row = 0;
    if (buf_line_count(ed_buf(e)) - 1 < end_row) end_row = buf_line_count(ed_buf(e)) - 1;
    if (start_row > end_row) return;

    // One pass to decide the direction, a second to carry it out -- the
    // whole range toggles together (vim-commentary's own rule: uncomment
    // only when there is nothing left in the range to comment), so a
    // selection with one stray uncommented line still comments cleanly
    // rather than inverting line by line. Blank lines are neither
    // inspected nor touched: a blank separator inside a block stays
    // blank, and the marker column below ignores it rather than being
    // dragged to column 0 by it.
    EdIntList rows = ARRAY_INIT;
    size_t marker_col = SV_NPOS;
    bool all_commented = true;
    for (int r = start_row; r <= end_row; r++) {
        const StrView line = cur_line_view(e, r);
        // find_first_not_of(" \t") (line.size() standing in for npos)
        size_t indent = 0;
        while (indent < line.len && (line.ptr[indent] == ' ' || line.ptr[indent] == '\t')) indent++;
        if (indent == line.len) continue;
        array_push(&rows, r);
        if (indent < marker_col) marker_col = indent;
        if (!sv_starts_with(sv_tail(line, indent), prefix)) all_commented = false;
    }
    if (rows.len == 0) {  // nothing but blank lines selected
        array_free(&rows);
        return;
    }

    ed_push_undo(e);
    for (size_t k = 0; k < rows.len; k++) {
        Str *line = &ed_buf(e)->lines.items[(size_t)rows.items[k]];
        if (all_commented) {
            size_t indent = 0;
            while (indent < line->len && (line->ptr[indent] == ' ' || line->ptr[indent] == '\t')) indent++;
            str_erase(line, indent, prefix.len);
            // Takes back the single space `gc` itself inserts, and only
            // that one -- deeper padding is the author's own alignment.
            if (indent < line->len && line->ptr[indent] == ' ') str_erase(line, indent, 1);
            // find_last_not_of(" \t")
            size_t last = SV_NPOS;
            for (size_t i = line->len; i > 0; i--) {
                if (line->ptr[i - 1] != ' ' && line->ptr[i - 1] != '\t') {
                    last = i - 1;
                    break;
                }
            }
            if (suffix.len && last != SV_NPOS && last + 1 >= suffix.len &&
                sv_eq(sv_sub(str_view(line), last + 1 - suffix.len, suffix.len), suffix)) {
                size_t cut = last + 1 - suffix.len;
                if (cut > 0 && line->ptr[cut - 1] == ' ') cut--;
                str_truncate(line, cut);  // last is the final non-blank char, so this takes the suffix and any trailing blanks
            }
        } else {
            // Every added marker lands on the range's *smallest* indent so
            // the block keeps its internal shape (Vim and commentary.vim
            // both do this; commenting at each line's own indent instead
            // would leave a staircase of markers).
            Str marker = str_from(prefix);
            str_push(&marker, ' ');
            str_insert(line, marker_col, str_view(&marker));
            str_free(&marker);
            if (suffix.len) {
                str_push(line, ' ');
                str_append(line, suffix);
            }
        }
    }
    ed_buf(e)->modified = true;
    Str msg = str_from(all_commented ? SV_LIT("Uncommented ") : SV_LIT("Commented "));
    str_appendf(&msg, "%zu", rows.len);
    str_append(&msg, rows.len == 1 ? SV_LIT(" line") : SV_LIT(" lines"));
    ed_set_status_message(e, str_view(&msg));
    str_free(&msg);
    array_free(&rows);
}

void ed_indent_lines(EditorState *e, int start_row, int end_row, int levels) {
    static const StrView kShift = {"    ", 4};  // fixed 4-space shiftwidth
    ed_push_undo(e);
    if (buf_line_count(ed_buf(e)) - 1 < end_row) end_row = buf_line_count(ed_buf(e)) - 1;
    for (int r = start_row > 0 ? start_row : 0; r <= end_row; r++) {
        Str *line = &ed_buf(e)->lines.items[(size_t)r];
        if (levels > 0) {
            for (int i = 0; i < levels; i++) str_insert(line, 0, kShift);
        } else {
            for (int i = 0; i < -levels; i++) {
                size_t remove = 0;
                while (remove < line->len && remove < kShift.len && line->ptr[remove] == ' ') remove++;
                str_erase(line, 0, remove);
            }
        }
    }
    ed_buf(e)->modified = true;
}

// The line-comment leaders gq keeps at the head of every line it wraps
// (Vim's 'comments'), by file extension and longest first, so `///` is
// kept whole rather than read as `//` plus a word starting with `/`.
// Prose formats have none: a Markdown `# Heading` is not a comment.
// Each list is NULL-terminated.
static const char *const kLeadersNone[] = {NULL};
static const char *const kLeadersSlash[] = {"///", "//!", "//", NULL};
static const char *const kLeadersHash[] = {"#", NULL};
static const char *const kLeadersRoxygen[] = {"#'", "#", NULL};
static const char *const kLeadersDash[] = {"---", "--", NULL};
static const char *const kLeadersSemi[] = {";;;;", ";;;", ";;", ";", NULL};
static const char *const kLeadersIni[] = {"#", ";", NULL};
static const char *const kLeadersPercent[] = {"%%", "%", NULL};
static const char *const kLeadersQuote[] = {"\"", NULL};
static const char *const kLeadersApostrophe[] = {"'''", "'", NULL};  // VB, doc comments first
static const char *const kLeadersPhp[] = {"//", "#", "*", NULL};     // `*` continues a /** ... */ block
static const char *const kLeadersPascal[] = {"///", "//", NULL};     // Pascal, XML doc comments first
static const char *const kLeadersUnknown[] = {"//", "#", NULL};

typedef struct FormatLeadersByExt {
    const char *ext;
    const char *const *leaders;
} FormatLeadersByExt;

static const FormatLeadersByExt kFormatLeadersByExt[] = {
    {"c", kLeadersSlash},     {"h", kLeadersSlash},      {"cc", kLeadersSlash},     {"cpp", kLeadersSlash},
    {"cxx", kLeadersSlash},   {"hpp", kLeadersSlash},    {"hh", kLeadersSlash},     {"hxx", kLeadersSlash},
    {"java", kLeadersSlash},  {"js", kLeadersSlash},     {"jsx", kLeadersSlash},    {"mjs", kLeadersSlash},
    {"cjs", kLeadersSlash},   {"ts", kLeadersSlash},     {"tsx", kLeadersSlash},    {"rs", kLeadersSlash},
    {"go", kLeadersSlash},    {"cs", kLeadersSlash},     {"swift", kLeadersSlash},  {"kt", kLeadersSlash},
    {"kts", kLeadersSlash},   {"scala", kLeadersSlash},  {"dart", kLeadersSlash},   {"d", kLeadersSlash},
    {"zig", kLeadersSlash},   {"proto", kLeadersSlash},  {"glsl", kLeadersSlash},   {"vert", kLeadersSlash},
    {"frag", kLeadersSlash},  {"groovy", kLeadersSlash}, {"mepml", kLeadersSlash},  {"py", kLeadersHash},
    {"pyw", kLeadersHash},    {"r", kLeadersRoxygen},    {"sh", kLeadersHash},      {"bash", kLeadersHash},
    {"zsh", kLeadersHash},    {"fish", kLeadersHash},    {"rb", kLeadersHash},      {"pl", kLeadersHash},
    {"pm", kLeadersHash},     {"jl", kLeadersHash},      {"toml", kLeadersHash},    {"yaml", kLeadersHash},
    {"yml", kLeadersHash},    {"nix", kLeadersHash},     {"cmake", kLeadersHash},   {"mk", kLeadersHash},
    {"conf", kLeadersHash},   {"cfg", kLeadersHash},     {"tcl", kLeadersHash},     {"ps1", kLeadersHash},
    {"ex", kLeadersHash},     {"exs", kLeadersHash},     {"awk", kLeadersHash},     {"g", kLeadersHash},
    {"gap", kLeadersHash},    {"org", kLeadersHash},     {"lua", kLeadersDash},     {"sql", kLeadersDash},
    {"hs", kLeadersDash},     {"elm", kLeadersDash},     {"ada", kLeadersDash},     {"adb", kLeadersDash},
    {"ads", kLeadersDash},    {"el", kLeadersSemi},      {"lisp", kLeadersSemi},    {"lsp", kLeadersSemi},
    {"cl", kLeadersSemi},     {"scm", kLeadersSemi},     {"ss", kLeadersSemi},      {"rkt", kLeadersSemi},
    {"clj", kLeadersSemi},    {"cljs", kLeadersSemi},    {"edn", kLeadersSemi},     {"asm", kLeadersSemi},
    {"ini", kLeadersIni},     {"tex", kLeadersPercent},  {"sty", kLeadersPercent},  {"cls", kLeadersPercent},
    {"bib", kLeadersPercent}, {"m", kLeadersPercent},    {"erl", kLeadersPercent},  {"hrl", kLeadersPercent},
    {"vim", kLeadersQuote},   {"md", kLeadersNone},      {"markdown", kLeadersNone}, {"txt", kLeadersNone},
    {"html", kLeadersNone},   {"htm", kLeadersNone},     {"xml", kLeadersNone},     {"rst", kLeadersNone},
    {"just", kLeadersHash},   {"vb", kLeadersApostrophe}, {"php", kLeadersPhp},
    {"t", kLeadersHash},  // Perl tests (.pl and .pm above)
    {"pas", kLeadersPascal},  {"pp", kLeadersPascal},    {"lpr", kLeadersPascal},   {"dpr", kLeadersPascal},
    {"inc", kLeadersPascal},
    {"mm", kLeadersSlash},    {"objc", kLeadersSlash},   {"octave", kLeadersPercent},  // CommentFiletypeOf's .m / .h
    {"prolog", kLeadersPercent}, {"pro", kLeadersPercent},  // Prolog (and CommentFiletypeOf's Prolog .pl)
};

static const char *const *FormatCommentLeaders(StrView filename, const StrList *lines) {
    Str ext = CommentFiletypeOf(filename, lines);
    const char *const *found = kLeadersUnknown;
    for (size_t i = 0; i < sizeof kFormatLeadersByExt / sizeof kFormatLeadersByExt[0]; i++) {
        if (sv_eq_cstr(str_view(&ext), kFormatLeadersByExt[i].ext)) {
            found = kFormatLeadersByExt[i].leaders;
            break;
        }
    }
    str_free(&ext);
    return found;
}

// How a line opens, for gq: its indent, the comment leader after it (""
// for none), and where its text starts. A leader counts only when
// whitespace or the end of the line follows it, so `#include`, `#+TITLE:`,
// a mepml `//?` header line and `--flag` stay text. (`indent` views the
// line; `leader` views a static string.)
typedef struct FormatLineHead {
    StrView indent, leader;
    size_t text;
} FormatLineHead;

static FormatLineHead FormatHeadOf(StrView line, const char *const *leaders) {
    FormatLineHead h;
    h.leader = SV_LIT("");
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    h.indent = sv_sub(line, 0, i);
    for (const char *const *lp = leaders; *lp; lp++) {
        const StrView l = sv_from_cstr(*lp);
        if (!sv_starts_with(sv_tail(line, i), l)) continue;
        const size_t after = i + l.len;
        if (after < line.len && line.ptr[after] != ' ' && line.ptr[after] != '\t') continue;
        h.leader = l;
        break;
    }
    h.text = i + h.leader.len;
    return h;
}

// find_first_not_of(" \t", from); SV_NPOS when none.
static size_t first_not_blank(StrView s, size_t from) {
    for (size_t i = from; i < s.len; i++) {
        if (s.ptr[i] != ' ' && s.ptr[i] != '\t') return i;
    }
    return SV_NPOS;
}

// A line gq leaves exactly as it is and never joins to its neighbours: a
// mepml `//?` header line or `>` heading, a Markdown `#` heading, an org
// `*` headline or `#+KEYWORD:` line. Each is one line by its syntax, so
// wrapping it, or pulling the prose under it up into it, would change what
// it says.
static bool FormatStandaloneLine(StrView line, StrView ext) {
    if (sv_eq_cstr(ext, "mepml")) {
        const size_t i = first_not_blank(line, 0);
        return (i != SV_NPOS && sv_starts_with(sv_tail(line, i), SV_LIT("//?"))) ||
               mepml_line_heading_level(line) > 0;
    }
    if (sv_eq_cstr(ext, "md") || sv_eq_cstr(ext, "markdown")) {
        size_t i = 0;
        while (i < line.len && i < 3 && line.ptr[i] == ' ') i++;  // up to three spaces of indent
        size_t n = 0;
        while (i + n < line.len && line.ptr[i + n] == '#') n++;
        return n >= 1 && n <= 6 && (i + n == line.len || line.ptr[i + n] == ' ' || line.ptr[i + n] == '\t');
    }
    if (sv_eq_cstr(ext, "org")) {
        size_t n = 0;
        while (n < line.len && line.ptr[n] == '*') n++;
        if (n > 0 && (n == line.len || line.ptr[n] == ' ')) return true;
        const size_t i = first_not_blank(line, 0);
        return i != SV_NPOS && sv_starts_with(sv_tail(line, i), SV_LIT("#+"));
    }
    return false;
}

// The `no_text` lambda of FormatLines.
static bool format_no_text(StrView line, const FormatLineHead *h) { return first_not_blank(line, h->text) == SV_NPOS; }

// gq: reflows [start_row, end_row] to wrap at text_width_ columns
// (":set textwidth="/"tw=", default 80; 0 = the window's width), one paragraph at a time. A
// paragraph is a run of lines with text that open the same way: plain
// lines (whatever their indent), or comment lines sharing an indent and a
// leader (FormatCommentLeaders) -- so a comment is wrapped as a comment,
// every new line starting with the first line's indent, leader and the
// space after it, and a comment never swallows the code next to it (nor
// the reverse). A blank line, a comment line with nothing after its
// leader, or a header or heading line (FormatStandaloneLine) separates
// paragraphs and is left as it is. A paragraph that
// extends beyond end_row is only rewrapped where it overlaps [start_row,
// end_row], matching Vim's gq{motion} (not the whole paragraph the motion
// happens to graze). Every wrapped line reuses the *first* line's leading
// whitespace as its indent.
void ed_format_lines(EditorState *e, int start_row, int end_row) {
    const int tw = ed_text_width(e);
    const int kFormatWidth = tw > 1 ? tw : 1;
    if (buf_line_count(ed_buf(e)) - 1 < end_row) end_row = buf_line_count(ed_buf(e)) - 1;
    if (start_row > end_row) return;
    ed_push_undo(e);
    const char *const *leaders = FormatCommentLeaders(str_view(&ed_buf(e)->filename), &ed_buf(e)->lines);
    Str ext_owned = LspFiletype(str_view(&ed_buf(e)->filename));
    str_ascii_lower(&ext_owned);
    const StrView ext = str_view(&ext_owned);

    int row = start_row > 0 ? start_row : 0;
    while (row <= end_row) {
        const FormatLineHead head = FormatHeadOf(cur_line_view(e, row), leaders);
        if (format_no_text(cur_line_view(e, row), &head) || FormatStandaloneLine(cur_line_view(e, row), ext)) {
            row++;
            continue;
        }
        int para_start = row;
        int para_end = row;
        while (para_end + 1 <= end_row) {
            const StrView next = cur_line_view(e, para_end + 1);
            const FormatLineHead h = FormatHeadOf(next, leaders);
            if (format_no_text(next, &h) || !sv_eq(h.leader, head.leader) || FormatStandaloneLine(next, ext)) break;
            if (head.leader.len && !sv_eq(h.indent, head.indent)) break;
            para_end++;
        }

        // What every wrapped line starts with: the first line's indent,
        // and its comment leader with the whitespace that follows it.
        const StrView first_line = cur_line_view(e, para_start);
        Str prefix = str_from(head.indent);
        if (head.leader.len) {
            const size_t text_at = first_not_blank(first_line, head.text);
            str_set(&prefix, sv_sub(first_line, 0, text_at));
        }

        StrList words = STRLIST_INIT;
        for (int r = para_start; r <= para_end; r++) {
            const StrView l = cur_line_view(e, r);
            const StrView rest = sv_tail(l, FormatHeadOf(l, leaders).text);
            size_t pos = 0;
            StrView w;
            while (next_stream_word(rest, &pos, &w)) strlist_push(&words, w);
        }

        StrList wrapped = STRLIST_INIT;
        Str cur = str_from(str_view(&prefix));
        bool cur_has_word = false;
        for (size_t k = 0; k < words.len; k++) {
            const StrView w = str_view(&words.items[k]);
            if (cur_has_word && cur.len + 1 + w.len > (size_t)kFormatWidth) {
                array_push(&wrapped, cur);
                cur = str_from(str_view(&prefix));
                str_append(&cur, w);
            } else {
                if (cur_has_word) str_push(&cur, ' ');
                str_append(&cur, w);
            }
            cur_has_word = true;
        }
        array_push(&wrapped, cur);
        strlist_free(&words);
        str_free(&prefix);

        int old_count = para_end - para_start + 1;
        int new_count = (int)wrapped.len;
        {
            BufferCore *buf = ed_buf(e);
            for (int r = para_start; r <= para_end; r++) str_free(&buf->lines.items[(size_t)r]);
            array_remove_n(&buf->lines, (size_t)para_start, (size_t)old_count);
        }
        ed_shift_marks_for_line_edit(e, para_start, -old_count);
        ed_shift_folds_for_line_edit(e, para_start, -old_count);
        ed_shift_decorations_for_line_edit(e, para_start, -old_count);
        {
            BufferCore *buf = ed_buf(e);
            for (size_t k = 0; k < wrapped.len; k++) array_insert(&buf->lines, (size_t)para_start + k, wrapped.items[k]);
            array_free(&wrapped);  // the strings moved into the buffer
        }
        ed_shift_marks_for_line_edit(e, para_start, new_count);
        ed_shift_folds_for_line_edit(e, para_start, new_count);
        ed_shift_decorations_for_line_edit(e, para_start, new_count);

        end_row += new_count - old_count;
        row = para_start + new_count;
    }
    str_free(&ext_owned);
    ed_buf(e)->modified = true;
}

void ed_join_lines(EditorState *e, int count, bool with_space) {
    int n = count > 2 ? count : 2;  // Vim: "Join [count] lines, with a minimum of two."
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    int row = cursor->row;
    int joins = n - 1;
    if (buf_line_count(ed_buf(e)) - 1 - row < joins) joins = buf_line_count(ed_buf(e)) - 1 - row;
    if (joins <= 0) return;
    ed_push_undo(e);
    int join_col = ed_line_len(e, row);
    for (int i = 0; i < joins; i++) {
        BufferCore *buf = ed_buf(e);
        Str next = buf->lines.items[(size_t)row + 1];  // moved out of the buffer
        array_remove(&buf->lines, (size_t)row + 1);
        ed_shift_marks_for_line_edit(e, row + 1, -1);
        ed_shift_folds_for_line_edit(e, row + 1, -1);
        ed_shift_decorations_for_line_edit(e, row + 1, -1);
        size_t s = 0;
        while (s < next.len && isspace((unsigned char)next.ptr[s])) s++;
        str_erase(&next, 0, s);
        Str *line = &ed_buf(e)->lines.items[(size_t)row];
        join_col = (int)line->len;
        if (with_space && next.len && next.ptr[0] != ')' && line->len) {
            str_push(line, ' ');
            join_col = (int)line->len - 1;
        }
        str_append(line, str_view(&next));
        str_free(&next);
    }
    CursorPos at = {row, join_col};
    *cursor = at;
    ed_buf(e)->modified = true;
    ed_clamp_cursor(e);
}

int ed_move_lines(EditorState *e, int first, int last, int delta) {
    const int count = buf_line_count(ed_buf(e));
    first = first > 0 ? first : 0;
    last = last < count - 1 ? last : count - 1;
    if (first > last || delta == 0) return 0;
    const int n = last - first + 1;
    int dest = first + delta < count - n ? first + delta : count - n;
    if (dest < 0) dest = 0;
    if (dest == first) return 0;  // already against the top or bottom
    ed_push_undo(e);
    BufferCore *buf = ed_buf(e);
    StrList block = STRLIST_INIT;
    for (int r = first; r <= last; r++) array_push(&block, buf->lines.items[(size_t)r]);  // moved
    // As a delete followed by an insert, so the marks, folds and
    // decorations of every line around the block follow it the same way
    // they would for `ddp`.
    array_remove_n(&buf->lines, (size_t)first, (size_t)n);
    ed_shift_marks_for_line_edit(e, first, -n);
    ed_shift_folds_for_line_edit(e, first, -n);
    ed_shift_decorations_for_line_edit(e, first, -n);
    buf = ed_buf(e);
    for (size_t k = 0; k < block.len; k++) array_insert(&buf->lines, (size_t)dest + k, block.items[k]);
    array_free(&block);  // the strings moved back into the buffer
    ed_shift_marks_for_line_edit(e, dest, n);
    ed_shift_folds_for_line_edit(e, dest, n);
    ed_shift_decorations_for_line_edit(e, dest, n);
    ed_buf(e)->modified = true;
    return dest - first;
}

void ed_move_lines_at_cursor(EditorState *e, int delta) {
    const int id = ed_cur_pane(e)->buffer_id;
    if (ed_is_terminal_buffer(e, id) || ed_is_image_buffer(e, id) || ed_is_mail_buffer(e, id)) return;
    Pane *pane = ed_cur_pane(e);
    const bool visual = e->mode_ == EDITOR_MODE_VISUAL || e->mode_ == EDITOR_MODE_VISUAL_LINE ||
                        e->mode_ == EDITOR_MODE_VISUAL_BLOCK;
    const int lo = pane->cursor.row < pane->visual_anchor.row ? pane->cursor.row : pane->visual_anchor.row;
    const int hi = pane->cursor.row > pane->visual_anchor.row ? pane->cursor.row : pane->visual_anchor.row;
    const int first = visual ? lo : pane->cursor.row;
    const int last = visual ? hi : pane->cursor.row;
    const int moved = ed_move_lines(e, first, last, delta);
    if (moved == 0) return;
    // The cursor stays on the line it was on, now `moved` rows away.
    pane->cursor.row += moved;
    if (visual) pane->visual_anchor.row += moved;
    ed_clamp_cursor(e);
}

Str ed_extract_range_text(EditorState *e, CursorPos start, CursorPos end, bool linewise) {
    return editor_motion_extract_range(ed_buf(e), AsRange(start, end), linewise);
}

// Used for linewise yank text, which extraction always terminates with a
// trailing '\n' (one after every line, including the last) -- so every
// segment split out here is a real line, and any text after a final '\n'
// (there never is any) would correctly be dropped.
static StrList SplitYankLines(StrView text) {
    StrList lines = STRLIST_INIT;
    size_t start = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n') {
            strlist_push(&lines, sv_sub(text, start, i - start));
            start = i + 1;
        }
    }
    return lines;
}

// Used for charwise yank text, which -- unlike the linewise case above --
// is spliced into whatever line already surrounds the insertion point, so
// the content after the final '\n' (if any) is real "continues on this
// line" text, not a line of its own, and must be kept.
static StrList SplitKeepingLast(StrView text) {
    StrList parts = STRLIST_INIT;
    size_t start = 0;
    while (true) {
        size_t nl = sv_find_char(text, '\n', start);
        if (nl == SV_NPOS) {
            strlist_push(&parts, sv_tail(text, start));
            break;
        }
        strlist_push(&parts, sv_sub(text, start, nl - start));
        start = nl + 1;
    }
    return parts;
}

// Splices `text` (which may itself contain embedded newlines, e.g. a
// multi-line charwise yank) into the buffer at `pos`, joining rather than
// overwriting whatever's already on that line -- the charwise-paste
// equivalent of DeleteRange's multi-line branch above. Returns the
// position just past the inserted text.
CursorPos ed_insert_charwise_text_at(EditorState *e, CursorPos pos, StrView text) {
    if (sv_find_char(text, '\n', 0) == SV_NPOS) {
        Str *line = &ed_buf(e)->lines.items[(size_t)pos.row];
        int at = (int)line->len < pos.col ? (int)line->len : pos.col;
        str_insert(line, (size_t)at, text);
        CursorPos out = {pos.row, at + (int)text.len};
        return out;
    }
    StrList parts = SplitKeepingLast(text);
    Str *line = &ed_buf(e)->lines.items[(size_t)pos.row];
    int at = (int)line->len < pos.col ? (int)line->len : pos.col;
    Str suffix = str_from(sv_tail(str_view(line), (size_t)at));
    Str new_first = str_from(sv_sub(str_view(line), 0, (size_t)at));
    str_append(&new_first, str_view(&parts.items[0]));
    Str new_last = str_from(str_view(&parts.items[parts.len - 1]));
    str_append(&new_last, str_view(&suffix));
    str_free(&suffix);

    str_free(line);
    *line = new_first;
    StrList to_insert = STRLIST_INIT;
    for (size_t k = 1; k + 1 < parts.len; k++) strlist_push(&to_insert, str_view(&parts.items[k]));
    array_push(&to_insert, new_last);
    {
        BufferCore *buf = ed_buf(e);
        for (size_t k = 0; k < to_insert.len; k++)
            array_insert(&buf->lines, (size_t)pos.row + 1 + k, to_insert.items[k]);
    }
    const int inserted = (int)to_insert.len;
    array_free(&to_insert);  // the strings moved into the buffer
    ed_shift_marks_for_line_edit(e, pos.row + 1, inserted);
    ed_shift_folds_for_line_edit(e, pos.row + 1, inserted);
    ed_shift_decorations_for_line_edit(e, pos.row + 1, inserted);

    int end_row = pos.row + (int)parts.len - 1;
    int end_col = (int)parts.items[parts.len - 1].len;
    strlist_free(&parts);
    CursorPos out = {end_row, end_col};
    return out;
}

// The indent a paste landing on row `row` belongs at -- see the declaration in
// the old C++ editor.h.
Str ed_paste_target_indent(EditorState *e, int row) {
    if (row < 0 || row >= buf_line_count(ed_buf(e))) return str_from(SV_LIT(""));
    return str_from(indent_leading_whitespace(cur_line_view(e, row)));
}

Str ed_reindented_for_paste(EditorState *e, StrView text, StrView target_indent, bool indent_first_line) {
    if (!e->paste_indent_) return str_from(text);
    return indent_reindent_pasted_text(text, target_indent, indent_first_line);
}

// The linewise branch of PasteAfter/PasteBefore: `count` copies of the
// register's lines (re-aligned onto `cursor`'s row) inserted at `insert_at`.
static void paste_linewise(EditorState *e, const Register *reg, int count, int insert_at, CursorPos *cursor) {
    Str indent = ed_paste_target_indent(e, cursor->row);
    Str reindented = ed_reindented_for_paste(e, str_view(&reg->text), str_view(&indent), /*indent_first_line=*/true);
    StrList block = SplitYankLines(str_view(&reindented));
    str_free(&reindented);
    str_free(&indent);
    StrList new_lines = STRLIST_INIT;
    for (int i = 0; i < count; i++) {
        for (size_t k = 0; k < block.len; k++) strlist_push(&new_lines, str_view(&block.items[k]));
    }
    strlist_free(&block);
    {
        BufferCore *buf = ed_buf(e);
        for (size_t k = 0; k < new_lines.len; k++) array_insert(&buf->lines, (size_t)insert_at + k, new_lines.items[k]);
    }
    const int inserted = (int)new_lines.len;
    array_free(&new_lines);  // the strings moved into the buffer
    ed_shift_marks_for_line_edit(e, insert_at, inserted);
    ed_shift_folds_for_line_edit(e, insert_at, inserted);
    ed_shift_decorations_for_line_edit(e, insert_at, inserted);
    CursorPos at = {insert_at, 0};
    *cursor = at;
}

// The charwise text of PasteAfter/PasteBefore: `count` copies of the
// register's text, re-aligned onto `row`'s indent.
static Str paste_charwise_text(EditorState *e, const Register *reg, int count, int row) {
    Str indent = ed_paste_target_indent(e, row);
    Str once = ed_reindented_for_paste(e, str_view(&reg->text), str_view(&indent), /*indent_first_line=*/false);
    str_free(&indent);
    Str text = STR_INIT;
    for (int i = 0; i < count; i++) str_append(&text, str_view(&once));
    str_free(&once);
    return text;
}

void ed_paste_after(EditorState *e, int count, char reg_name) {
    // Pasting from the unnamed register (plain p, "+p, "*p) picks up
    // whatever another app copied since mep last touched the clipboard.
    if (reg_name == 0 || reg_name == '"' || reg_name == '+' || reg_name == '*') ed_pull_system_clipboard(e);
    Register *reg = ed_register_for(e, reg_name);
    if (reg->text.len == 0 || count <= 0) return;
    ed_push_undo(e);
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    if (reg->blockwise) {
        cursor->col = editor_visual_block_paste(ed_buf(e), *cursor, str_view(&reg->text), false);
    } else if (reg->linewise) {
        // `:set pasteindent`: re-align the block onto the indent of the line
        // it is pasted onto, keeping the block's own internal shape. Blockwise
        // paste above is left alone -- its columns are the point.
        paste_linewise(e, reg, count, cursor->row + 1, cursor);
    } else {
        int at = ed_line_len(e, cursor->row) < cursor->col + 1 ? ed_line_len(e, cursor->row) : cursor->col + 1;
        // A multi-line block goes in at the line's indent, not one space into
        // it: see mepindent::PasteSpliceCol. Only while `:set pasteindent` is
        // on -- off, a paste is byte-for-byte at exactly the Vim position.
        if (e->paste_indent_ && sv_find_char(str_view(&reg->text), '\n', 0) != SV_NPOS) {
            at = indent_paste_splice_col(cur_line_view(e, cursor->row), at);
        }
        Str text = paste_charwise_text(e, reg, count, cursor->row);
        CursorPos from = {cursor->row, at};
        CursorPos end = ed_insert_charwise_text_at(e, from, str_view(&text));
        str_free(&text);
        // Land on the last inserted character (Vim's `p`), not just past it.
        *cursor = end;
        if (cursor->col > 0) cursor->col--;
    }
    ed_buf(e)->modified = true;
    ed_clamp_cursor(e);
}

void ed_paste_before(EditorState *e, int count, char reg_name) {
    if (reg_name == 0 || reg_name == '"' || reg_name == '+' || reg_name == '*') ed_pull_system_clipboard(e);
    Register *reg = ed_register_for(e, reg_name);
    if (reg->text.len == 0 || count <= 0) return;
    ed_push_undo(e);
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    if (reg->blockwise) {
        cursor->col = editor_visual_block_paste(ed_buf(e), *cursor, str_view(&reg->text), true);
    } else if (reg->linewise) {
        // Same alignment as `p`: the row the paste lands on.
        paste_linewise(e, reg, count, cursor->row, cursor);
    } else {
        int at = ed_line_len(e, cursor->row) < cursor->col ? ed_line_len(e, cursor->row) : cursor->col;
        // Same snap as `p` above.
        if (e->paste_indent_ && sv_find_char(str_view(&reg->text), '\n', 0) != SV_NPOS) {
            at = indent_paste_splice_col(cur_line_view(e, cursor->row), at);
        }
        Str text = paste_charwise_text(e, reg, count, cursor->row);
        CursorPos pos = {cursor->row, at};
        ed_insert_charwise_text_at(e, pos, str_view(&text));
        str_free(&text);
        *cursor = pos;  // land on the first inserted character (Vim's `P`)
    }
    ed_buf(e)->modified = true;
    ed_clamp_cursor(e);
}

// --- Undo/redo ---------------------------------------------------------

void ed_push_undo(EditorState *e) { ed_push_undo_in(e, ed_buf(e)); }

void ed_push_undo_in(EditorState *e, BufferCore *buf) { editor_motion_undo_checkpoint(e, buf, kMaxUndo); }

void ed_undo(EditorState *e) { ed_step_buffer_history(e, false); }

void ed_redo(EditorState *e) { ed_step_buffer_history(e, true); }

void ed_step_buffer_history(EditorState *e, bool redo) {
    if (editor_motion_history_step(e, ed_buf(e), kMaxUndo, redo)) ed_clamp_cursor(e);
}
