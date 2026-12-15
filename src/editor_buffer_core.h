#ifndef MEP_EDITOR_BUFFER_CORE_H
#define MEP_EDITOR_BUFFER_CORE_H

#include "base/array.h"
#include "base/str.h"
#include "folds.h"
#include "editor_layout_state.h"
#include "editor_decoration.h"
#include "editor_org_render.h"
#include "editor_mepml_render.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_BUFFER_DEFAULT(value) = value
#define MEP_BUFFER_FIELD(cxx, c) cxx
#else
#define MEP_BUFFER_DEFAULT(value)
#define MEP_BUFFER_FIELD(cxx, c) c
#endif

// What a file looked like on disk at the last moment a buffer's text and
// that file's bytes were known to agree -- stamped when the buffer is read
// (FindOrCreateBuffer) and re-stamped after every successful write
// (SaveBuffer). A *different* stamp now means something outside this buffer
// rewrote the file underneath it.
//
// This exists because mep watches nothing. There is no inotify/kqueue/
// FSEvents anywhere in this codebase, so a `git pull` (or a rebase, a
// `git checkout`, a formatter, a second editor, `git` run in one of mep's
// own terminal panes) replaces a file's bytes with no notification of any
// kind, and until this struct there was nothing recorded anywhere that
// could even in principle detect it. The observed consequence was silent
// data loss: pull a branch with an open buffer, save, and the pre-pull text
// is written back over the pulled file -- while `git pull` keeps reporting
// "Already up to date", because HEAD really did move and only the working
// tree was reverted. See SaveBuffer's staleness guard and
// Editor::ReloadChangedBuffersUnder, the two readers.
//
// mtime + size, which is exactly what vim keeps for its own W11/W12 checks
// (b_mtime / b_orig_size) -- not a content hash: this is compared on every
// write and on every git action, and re-reading a large file to hash it
// there would be a real cost for a case two cheap stat fields already
// catch. A rewrite that preserves both the size and the nanosecond mtime is
// the accepted miss.
typedef struct DiskStamp {
    // False means "never stamped" -- a buffer whose file did not exist when
    // it was opened, or any non-file buffer. Readers treat it as "no
    // information", never as "unchanged", so an unstamped buffer behaves
    // exactly as it did before this struct existed.
    bool valid MEP_BUFFER_DEFAULT(false);
    long long mtime MEP_BUFFER_DEFAULT(0);  // last_write_time, in the clock's own ticks
    long long size MEP_BUFFER_DEFAULT(-1);

#ifdef __cplusplus
    bool operator==(const DiskStamp &other) const {
        return valid == other.valid && mtime == other.mtime && size == other.size;
    }
    bool operator!=(const DiskStamp &other) const { return !(*this == other); }
#endif
} DiskStamp;

#ifdef __cplusplus
extern "C" {
#endif

// Transfer the replacement lines into the range, leaving replacement empty.
void editor_buffer_lines_splice(StrList *lines, size_t first, size_t count, StrList *replacement);
// File reads strip CR before LF and suppress the empty line after a final LF.
void editor_buffer_lines_load_file_text(StrList *lines, StrView text);

#ifdef __cplusplus
}

struct BufferFoldField : mep_cxx::ListField<FoldSpan> {
    FoldList *c() { return reinterpret_cast<FoldList *>(this); }
};
static_assert(sizeof(BufferFoldField) == sizeof(FoldList));

struct BufferLineField : mep_cxx::StrListField {
    using mep_cxx::StrListField::operator=;
    operator std::vector<std::string>() const = delete;
    void emplace_back(std::string_view value = {}) { push_back(value); }

    BufferLineField &operator=(std::initializer_list<std::string_view> values) {
        clear();
        for (std::string_view value : values) push_back(value);
        return *this;
    }
    void assign(size_t count, std::string_view value) {
        StrList replacement{};
        for (size_t i = 0; i < count; ++i) strlist_push(&replacement, sv_make(value.data(), value.size()));
        editor_buffer_lines_splice(c(), 0, len, &replacement);
    }
    mep_cxx::StrField *insert(const mep_cxx::StrField *position, std::string_view value) {
        return insert(position, &value, &value + 1);
    }
    template<class It>
    mep_cxx::StrField *insert(const mep_cxx::StrField *position, It first, It last) {
        const size_t index = len ? static_cast<size_t>(position - items) : 0;
        StrList replacement{};
        for (; first != last; ++first) {
            const std::string_view value = *first;
            strlist_push(&replacement, sv_make(value.data(), value.size()));
        }
        editor_buffer_lines_splice(c(), index, 0, &replacement);
        return index ? items + index : items;
    }
    mep_cxx::StrField *erase(const mep_cxx::StrField *position) { return erase(position, position + 1); }
    mep_cxx::StrField *erase(const mep_cxx::StrField *first, const mep_cxx::StrField *last) {
        if (first == last) return len ? items + (first - items) : items;
        const size_t index = static_cast<size_t>(first - items);
        StrList empty{};
        editor_buffer_lines_splice(c(), index, static_cast<size_t>(last - first), &empty);
        return items + index;
    }
    bool operator==(const std::vector<std::string> &other) const {
        if (len != other.size()) return false;
        for (size_t i = 0; i < len; ++i) {
            if (items[i] != other[i]) return false;
        }
        return true;
    }
};
static_assert(sizeof(BufferLineField) == sizeof(StrList));
#endif

// One reverse delta replaces count lines at start and restores their folds.
typedef struct BufferUndoEntry {
    size_t start, count;
    StrList lines;
    FoldList folds;
} BufferUndoEntry;

typedef ARRAY(BufferUndoEntry) BufferUndoStack;

typedef struct BufferHistory {
    BufferUndoStack undo, redo;
    StrList base;
    FoldList pending_folds;
    bool pending;
} BufferHistory;

typedef struct BufferLineDiff {
    size_t start, removed, inserted;
} BufferLineDiff;

typedef ARRAY(int) BufferFoldRows;

enum { EDITOR_BUFFER_MARK_COUNT = 26 };

// One file's (or scratch buffer's) text and everything kept per buffer.
// C++ calls it Buffer (editor_types.h documents the fields).
typedef struct BufferCore Buffer;

typedef struct BufferCore {
#ifdef __cplusplus
    // Buffer's own names for the records its fields hold.
    using OrgImageRender = ::OrgImageRender;
    using OrgLatexRender = ::OrgLatexRender;
    using OrgLatexInlineSpan = ::OrgLatexInlineSpan;
    using OrgLatexPreview = ::OrgLatexPreview;
    using OrgTableWrapRow = ::OrgTableWrapRow;
    using OrgLinkSpan = ::OrgDocLinkSpan;
    using MepmlHeadingLook = ::MepmlHeadingLook;
    using MepmlColumnsBlock = ::MepmlColumnsBlock;
    using MepmlColumnPlace = ::MepmlColumnPlace;
    using MepmlRowScale = ::MepmlRowScale;
    using MepmlTableImage = ::MepmlTableImage;
    using MepmlTableImageRow = ::MepmlTableImageRow;
    using MepmlVirtualBlock = ::MepmlVirtualBlock;
    using MepmlFoldSummary = ::MepmlFoldSummary;
    using MepmlTabRow = ::MepmlTabRow;
    using MepmlAltNote = ::MepmlAltNote;

    size_t UndoDepth() const;
    void ResetUndo();
    int LineCount() const;

    BufferCore();
    ~BufferCore();
    BufferCore(const BufferCore &other);
    BufferCore &operator=(const BufferCore &other);
    BufferCore(BufferCore &&other) noexcept;
    BufferCore &operator=(BufferCore &&other) noexcept;
#endif
    MEP_BUFFER_FIELD(BufferLineField, StrList) lines;
    BufferHistory history;
    MEP_BUFFER_FIELD(DecorationNamespaces, IntMap) decorations;
    int next_decoration_id;
    // Named marks are a-z. An unset slot may still contain its old position.
    CursorPos marks[EDITOR_BUFFER_MARK_COUNT];
    uint32_t mark_mask;
    CursorPos last_jump_from;
    bool has_last_jump;
    MEP_BUFFER_FIELD(BufferFoldField, FoldList) folds;
    // Fold depth and visibility are per buffer. Toggling folding off
    // remembers collapsed start rows so toggling it on can restore them.
    int fold_level;
    bool fold_enabled;
    MEP_BUFFER_FIELD(mep_cxx::ListField<int>, BufferFoldRows) folds_closed_before_disable;
    StrMap fold_closed_rows_by_provider;  // provider -> IntMap of collapsed start rows
    bool fold_providers_suppressed;
    int folds_normalized_line_count;

    MEP_BUFFER_FIELD(mep_cxx::StrField, Str) filename;
    bool modified;
    // NVIM_PARITY_PLAN.md Part III Phase 12: never persisted, `:w` refuses
    // it the same way an unnamed buffer already does (empty filename) --
    // this flag only distinguishes it for :MepScratch's find-or-create and
    // its tab/status-line label ("[Scratch]" instead of "[No Name]").
    bool scratch;
    // The page a mepml presentation shows (Editor::MepmlPresentStart): a
    // generated view of the deck's current slide, never written anywhere
    // -- `:w` refuses it, and edits made in its caret mode are undone.
    bool mepml_present_view;
    // mep.buffer_set_hide_line_numbers(id, true): opts a real, ordinary
    // buffer out of the :set number/relativenumber gutter regardless of
    // that global setting -- for a buffer whose lines aren't really "line
    // N of a file" at all (kBuiltinFileTree's editable tree view is the
    // first caller: each row's own icon+name text is the meaningful
    // "position", not its arbitrary line number).
    bool hide_line_numbers;
    // mep.buffer_set_wrap(id, false): opts a real, ordinary buffer out of
    // :set wrap's soft-wrap regardless of that global setting -- same
    // "this buffer's rows aren't prose to reflow" reasoning as
    // hide_line_numbers just above, and the same first caller
    // (kBuiltinFileTree's editable tree view: a long path wrapping onto a
    // second visual row reads as a second, indented entry rather than a
    // continuation of the first).
    bool no_wrap;
    // mep.buffer_set_row_cursor(id, true): this buffer's cursor selects a
    // whole *row*, not a character within it -- so a pane showing it draws
    // the cursor as a full-width row tint (always, regardless of the global
    // :set cursorline) and skips the per-character block cursor entirely.
    // Same "these rows aren't really text" family as hide_line_numbers/
    // no_wrap above, and the same first caller: kBuiltinFileTree's
    // read-only tree view, whose cursor always sits at column 0 -- which is
    // the row's own icon glyph for a top-level entry. The block cursor
    // repaints the glyph under it in NormalBg (so a normal text cursor
    // stays readable), and on an icon that reads as the icon changing
    // color/going dark as the cursor moves down the tree rather than as a
    // cursor at all. Deliberately not set on the oil.nvim-style directory
    // buffers (mep.oil_open), whose lines are genuinely editable text.
    bool row_cursor;
    // mep.buffer_set_unlisted(id, true): keeps a real, ordinary buffer out
    // of the buffer *lists* -- the Buffers sidebar (kBuiltinBuffers) and
    // the <leader>bb picker, both of which go through BufferLabelForLua --
    // for a pane whose buffer is an implementation detail rather than a
    // document the user opened. The generic counterpart of the
    // IsSidebarPaneBuffer check in that same function: a sidebar hosted in
    // a pane (mep.sidebar_open_pane) is recognisable from C++, but a panel
    // that predates that machinery and just splits a pane onto a buffer of
    // its own is not, so it says so itself. kBuiltinFileTree's tree view is
    // the first caller -- it is a sidebar in every way that matters to the
    // user, and listing it alongside their open files (under the project
    // root's own name, since that is what it sets as its filename) is the
    // same noise. Set on the tree buffer only, not in the shared
    // mep_tree_new_buffer helper: the oil.nvim-style directory buffers
    // (mep.oil_open) are ordinary editable buffers the user navigated to on
    // purpose, and belong in the list like any other. Lists only, like
    // Buffer::deleted's own note: :bnext/:bprev and the tab strip of the
    // pane actually showing it are unaffected.
    bool unlisted;
    // `:bd`/`:bdelete` (Editor::BufferDelete) -- soft-delete, not a real
    // erase from buffers_: buffer_id is treated as a stable index
    // everywhere in this codebase (panes, terminals_, agent-rpc
    // connections' cursor_buffer_id, ...). DropUnusedInitialBuffer used to
    // be the one place that erased-and-shifted instead (a "narrow,
    // startup-only" case, or so the reasoning went) -- it now soft-deletes
    // too, since a directory argument's on_directory_open hook can cache
    // the pre-shift id of a *later* buffer (kBuiltinFileTree's
    // mep_oil_by_dir) before that shift ever ran, silently pointing it
    // at the wrong buffer for the rest of the process. Reindexing every
    // buffer_id-holding site for a general "delete any buffer at any time"
    // command would be exactly the kind of invasive, easy-to-miss-a-site
    // change that class of bug comes from. A deleted buffer is closed out
    // of every pane/tab currently showing it (like `:bd` in real vim) and
    // hidden from buffer_list/
    // bnext/bprev (BufferLabelForLua/BufferNext/BufferPrevious all check
    // this), but its Buffer object -- content, undo history -- stays put
    // at its same index; FindOrCreateBuffer clears this again if the same
    // path is ever opened a second time.
    bool deleted;
    // WORKSPACES_PLAN.md decision 3: which Workspace (by stable id) this
    // buffer belongs to; -1 = unscoped (the startup dashboard buffer,
    // :MepScratch, transient help/quickfix-style buffers). Scoped readers
    // (:bnext, :ls, the buffer picker, agent buffer.list) filter on it;
    // global ones (:wa, the :qa guard) deliberately don't.
    int workspace_id;

    // The file's identity on disk as of the last read or write of it --
    // see DiskStamp for why this is kept and what reads it. Not persisted
    // in the session file: a stamp from a previous run says nothing about
    // the file now, and restore re-reads from disk anyway (which re-stamps).
    DiskStamp disk;

    // The absolute directory a relative `filename` is relative TO: the
    // process cwd at the moment the buffer was created (CreateEmptyBuffer
    // / FindOrCreateBuffer). Buffer::filename is stored exactly as the file was
    // reached (DisplayPathForBuffer's own comment), so `:e notes/x.org`
    // leaves a name that only means anything against the directory mep was
    // sitting in then -- and ChdirToActiveRoot moves that on every
    // workspace switch. Recorded once so BufferAbsolutePath (and through
    // it every org path: inline images, [[file:...]] links, :file/:dir/
    // :tangle targets, #+INCLUDE:, export output) keeps resolving against
    // the document's real location rather than the newest project's root.
    // Empty when unknown, in which case the workspace root / cwd is used.
    MEP_BUFFER_FIELD(mep_cxx::StrField, Str) base_dir;

    // Rendered-in-place records (editor_org_render.h): inline pictures
    // and videos by row, and the video rows taken out while the cursor is
    // in their block (editor_org_video_reveal); display maths renders and
    // mepml HTML/styled results by first row; inline maths spans by row;
    // the maths preview popup's fragment.
    MEP_BUFFER_FIELD(editor_org_render_cxx::RowMapField<OrgImageRowEntry>, IntMap) org_image_rows;
    MEP_BUFFER_FIELD(editor_org_render_cxx::RowMapField<OrgImageRowEntry>, IntMap) mepml_hidden_videos;
    MEP_BUFFER_FIELD(editor_org_render_cxx::RowMapField<OrgLatexRowEntry>, IntMap) org_latex_rows;
    MEP_BUFFER_FIELD(editor_org_render_cxx::RowMapField<OrgLatexRowEntry>, IntMap) mepml_html_rows;
    MEP_BUFFER_FIELD(editor_org_render_cxx::RowMapField<OrgLatexInlineRowEntry>, IntMap) org_latex_inline;
    OrgLatexPreview org_latex_preview;
    // A mepml table's maths: the columns each render (by row and start
    // column, editor_mepml_table_math_cols_*) was laid out at. One landing
    // with other columns bumps mepml_table_math_gen, which lays the table
    // out again.
    IntMap mepml_table_math_cols;  // int by (row << 32 | col)
    unsigned long mepml_table_math_gen;

    // --- mepml render state (editor_mepml_render.h; Editor::MepmlScan) ---
    // Set by the first Editor::RecomputeMepmlFolds on a mepml buffer: that
    // one also closes the folds a document starts with.
    bool mepml_folds_seeded;
    // The render toggle (<leader>kr, :MepmlRawToggle): the document shows
    // as its own text, coloured by its grammar alone.
    bool mepml_raw;
    // The document view toggle (<leader>kv, :MepmlViewToggle): no row is
    // the cursor's, so nothing puts source back for it.
    bool mepml_view;
    // The document is a slide deck (by the last Editor::MepmlScan).
    bool mepml_presentation;
#define MEP_BUFFER_ROWS(E) MEP_BUFFER_FIELD(editor_org_render_cxx::RowMapField<E>, IntMap)
    // mepml headings: row -> `>` depth; their size (heading[level=N]
    // font-size) and look.
    MEP_BUFFER_ROWS(MepmlRowIntEntry) mepml_heading_rows;
    MEP_BUFFER_ROWS(MepmlRowFloatEntry) mepml_heading_scale;
    MEP_BUFFER_ROWS(MepmlHeadingLookEntry) mepml_heading_look;
    // Rows aligned by their sheets: row -> 1 centre, 2 right.
    MEP_BUFFER_ROWS(MepmlRowIntEntry) mepml_row_align;
    // Rows of columns (`\columns(`), and where the pane last laid out
    // (Editor::MepmlColumnsPlace) draws their rows, and by how many slots
    // each moves (may be negative).
    MEP_BUFFER_FIELD(mep_cxx::ListField<MepmlColumnsBlock>, MepmlColumnsBlockList) mepml_columns;
    MEP_BUFFER_FIELD(mutable editor_org_render_cxx::RowMapField<MepmlColumnPlaceEntry>, IntMap) mepml_col_place;
    MEP_BUFFER_FIELD(mutable editor_org_render_cxx::RowMapField<MepmlRowIntEntry>, IntMap) mepml_col_pad;
    // A presented page's paper (Editor::MepmlPresentStart's view buffer).
    OrgCardColor mepml_page_bg;
    // Rows holding text drawn larger than body size.
    MEP_BUFFER_ROWS(MepmlRowScaleEntry) mepml_row_scale;
    // Table rows with a picture in a cell (Editor::MepmlTableImageBoxes).
    MEP_BUFFER_ROWS(MepmlTableImageRowEntry) mepml_table_images;
    // Rows drawn as generated content (\toc, \bibliography).
    MEP_BUFFER_ROWS(MepmlVirtualBlockEntry) mepml_virtual_rows;
    // What a folded document header reads as.
    MEP_BUFFER_ROWS(MepmlFoldSummaryEntry) mepml_fold_summaries;
    // Tabs (Editor::RecomputeMepmlTabFolds): strip and rule rows; the tab
    // each set (by its place in the document) shows; the sets' signature.
    MEP_BUFFER_ROWS(MepmlTabRowEntry) mepml_tab_rows;
    MEP_BUFFER_ROWS(MepmlRowIntEntry) mepml_tab_active;
    uint64_t mepml_tabs_sig;
    // The columns each laid-out table row is drawn across.
    MEP_BUFFER_ROWS(MepmlRowIntEntry) mepml_table_row_cols;
    // The spans the scans conceal on each row, sorted (WrapLenForRow).
    MEP_BUFFER_ROWS(MepmlConcealEntry) mepml_row_conceal;
    // Rows never soft-wrapped (an alt text's source rows).
    MEP_BUFFER_FIELD(editor_org_render_cxx::RowSetField, IntMap) mepml_single_line_rows;
    // Blocks and inline formulas with an alt text.
    MEP_BUFFER_FIELD(mep_cxx::ListField<MepmlAltNote>, MepmlAltNoteList) mepml_alt_notes;
    // A mepml document's include blocks: what each one's file held when
    // the block last took its lines (editor_mepml_fill_includes /
    // editor_mepml_sync_includes_out), by mepml_include_key.
    MepmlSynced mepml_include_synced;

    // Org tables laid out for the screen (Editor::OrgTableWrapScan,
    // editor_mepml_scan's tables): row -> OrgTableWrapRow (see the note in
    // editor_types.h's Buffer).
    MEP_BUFFER_ROWS(OrgTableWrapRowEntry) org_table_wrap_rows;
    // Org links (Editor::OrgLinkScan, the mepml scan): row -> its links.
    MEP_BUFFER_ROWS(OrgLinkSpanRowEntry) org_link_spans;
    // Per-src-block language-server status (<leader>ots), by begin row.
    MEP_BUFFER_ROWS(OrgLspStatusRowEntry) org_lsp_status_rows;
    // mep.buffer_set_footer(id, text, hl?): a one-line key hint drawn along
    // the bottom row of every pane showing this buffer (that row is taken
    // out of the text area). Empty = no footer.
    MEP_BUFFER_FIELD(mep_cxx::StrField, Str) footer_hint;
    MEP_BUFFER_FIELD(mep_cxx::StrField, Str) footer_hint_hl;
#undef MEP_BUFFER_ROWS
} BufferCore;

#undef MEP_BUFFER_DEFAULT
#undef MEP_BUFFER_FIELD

// Buffer objects retain their IDs and addresses when this table grows.
typedef ARRAY(BufferCore *) EditorBufferTable;
struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

void editor_buffer_core_init(BufferCore *buffer);
void editor_buffer_core_free(BufferCore *buffer);
void editor_buffer_core_copy(BufferCore *buffer, const BufferCore *source);
void editor_buffer_core_move(BufferCore *buffer, BufferCore *source);

size_t editor_buffer_undo_depth(const BufferCore *buffer);
void editor_buffer_undo_reset(BufferCore *buffer, bool keep_current_text);
void editor_buffer_undo_checkpoint(BufferCore *buffer, size_t limit);
bool editor_buffer_history_step(BufferCore *buffer, bool redo, size_t limit, BufferLineDiff *diff);

void editor_buffer_mark_set(BufferCore *buffer, char name, const CursorPos *position);
bool editor_buffer_mark_get(const BufferCore *buffer, char name, CursorPos *position);
void editor_buffer_marks_shift(BufferCore *buffer, int at_row, int count);

int editor_buffer_add_decoration(BufferCore *buffer, int ns, Decoration *decoration);

int editor_buffer_table_append(struct EditorState *editor, BufferCore *buffer);
void editor_buffer_table_free(struct EditorState *editor, void (*destroy)(BufferCore *));

#ifdef __cplusplus
}

inline BufferCore::BufferCore() { editor_buffer_core_init(this); }
inline size_t BufferCore::UndoDepth() const { return editor_buffer_undo_depth(this); }
inline void BufferCore::ResetUndo() { editor_buffer_undo_reset(this, false); }
inline int BufferCore::LineCount() const { return static_cast<int>(lines.size()); }
inline BufferCore::~BufferCore() { editor_buffer_core_free(this); }
inline BufferCore::BufferCore(const BufferCore &other) : BufferCore() { editor_buffer_core_copy(this, &other); }
inline BufferCore &BufferCore::operator=(const BufferCore &other) {
    editor_buffer_core_copy(this, &other);
    return *this;
}
inline BufferCore::BufferCore(BufferCore &&other) noexcept : BufferCore() { editor_buffer_core_move(this, &other); }
inline BufferCore &BufferCore::operator=(BufferCore &&other) noexcept {
    editor_buffer_core_move(this, &other);
    return *this;
}
#endif

#endif
