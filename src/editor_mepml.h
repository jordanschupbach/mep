#ifndef MEP_EDITOR_MEPML_H
#define MEP_EDITOR_MEPML_H

// The editor's mepml style state (C_MIGRATION_PLAN.md Stage 10,
// editor_mepml unit 1): the style sheets a document is drawn with, and the
// looks the renderers read from them.
//
// - Sheet files as last read (path -> the parsed MepmlSheet and the mtime
//   it was read at; a missing file is cached too, so Org/Markdown do not
//   stat + fopen per styled span), and the sheets written inside a
//   document (`\raw(style, ...)`), parsed once per distinct text.
// - The sheets a buffer is drawn with: the built-in default, the user's
//   ~/.config/mep/mepml.mepss, then the ones the document names and
//   writes (the host lists those: a presented slide takes its deck's).
//   Within a MepmlScan (EditorMepmlStyles::memo_depth > 0) one buffer's
//   list is collected once.
// - DocSheetStyle's cache: the computed style of an element chain under a
//   media tag, for the Org/Markdown/mepml renderers that read the sheets
//   without a parsed document (cards, tables, headings, list markers).
//   Each computed style is boxed, so a pointer stays valid until the
//   frame's sheets change (doc_styles_generation then moves on).
// - Block card colours (OrgCardColor / OrgCardLook): a card's look as the
//   sheets give it, for DrawPane.
//
// The state is one C struct held by pointer in EditorState (mepml_styles_,
// created on first use). OrgCardColor / OrgCardLook are shared with C++
// (pattern 2): C++ sees `hl` as a std::string-shaped field and gets value
// semantics.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_element.h"
#include "mepml_style.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_EDITOR_MEPML_FIELD(cxx, c) cxx
#else
#define MEP_EDITOR_MEPML_FIELD(cxx, c) c
#endif

struct EditorState;
struct BufferCore;
struct OrgBlockCard;
struct OrgBlockCardList;
struct MepJob;

// One colour of a block card as a style gives it: a highlight group (or a
// literal "#rrggbb") at an opacity; no group is no colour at all (`none`).
// Unset, the painter's own colour for the card stands.
typedef struct OrgCardColor {
#ifdef __cplusplus
    OrgCardColor();
    ~OrgCardColor();
    OrgCardColor(const OrgCardColor &other);
    OrgCardColor &operator=(const OrgCardColor &other);
    OrgCardColor(OrgCardColor &&other) noexcept;
    OrgCardColor &operator=(OrgCardColor &&other) noexcept;
#endif
    bool set;
    MEP_EDITOR_MEPML_FIELD(mep_cxx::StrField, Str) hl;
    float alpha;  // 1 unless set
} OrgCardColor;

// A card's colours when a style sheet sets them (a mepml block: its
// element's computed style, Editor::MepmlBuildCards): the paper behind it,
// its title band, its kind chip, its outline (and the outline while the
// cursor is inside it), the rule down its left edge. Org's cards leave all
// of it empty, and DrawPane paints them as it always has.
typedef struct OrgCardLook {
    OrgCardColor wash, band, chip, border, border_active, stripe;
    // In its title bar: the words on its kind chip, its title, and its
    // option chips (their outline and their names).
    OrgCardColor chip_text, title, option;
    // ... its fold and run buttons, and the bar's plain text (an option's value).
    OrgCardColor button, header_text;
} OrgCardLook;

// A table as DrawPane's org table pass draws it (Editor::OrgTables): a
// run of consecutive `|`-delimited rows, with what it takes to draw a
// real grid over them -- which columns carry a column rule, which rows are
// `|---+---|` horizontal rules (drawn as a line, their dashes concealed),
// and where the header block ends. Org/Markdown's are scanned per call;
// a mepml table's come from its layout (Editor::MepmlTableLayout), in
// *display* columns.
typedef struct OrgTableGrid {
#ifdef __cplusplus
    OrgTableGrid();
    ~OrgTableGrid();
    OrgTableGrid(const OrgTableGrid &other);
    OrgTableGrid &operator=(const OrgTableGrid &other);
    OrgTableGrid(OrgTableGrid &&other) noexcept;
    OrgTableGrid &operator=(OrgTableGrid &&other) noexcept;
#endif
    int start_row, end_row;  // inclusive
    int indent;              // column the leading '|' sits at
    int width;               // columns from `indent` to the trailing '|'
    MEP_EDITOR_MEPML_FIELD(mep_cxx::ListField<int>, MepmlInts) rule_cols;  // columns every body row carries a '|' at
    MEP_EDITOR_MEPML_FIELD(mep_cxx::ListField<int>, MepmlInts) sep_rows;   // rows that are a `|---+---|` rule
    int header_end_row;  // last row above the first rule, -1 when the table has none
    // Rows of a wrapped table that stepped aside for the cursor or a
    // Visual selection (Buffer::org_table_wrap_rows) and so draw their
    // stored columns, which the rest of the grid's geometry is no longer
    // measured in. The renderer draws no wash, no column rule and no
    // horizontal rule on these -- raw text is what the step-aside is for
    // -- and every rule above and below simply stops at them. Always empty
    // for a table rendered as stored, where the grid covers every row
    // including the cursor's.
    MEP_EDITOR_MEPML_FIELD(mep_cxx::ListField<int>, MepmlInts) raw_rows;
    // A mepml table's colours (its element's computed style): `wash` the
    // colour its header and stripes are shades of, `border` and
    // `border_active` its outline, `rule` its grid lines. Unset (org's
    // tables): DrawPane's own.
    OrgCardLook look;
    OrgCardColor rule;
} OrgTableGrid;

typedef struct OrgTableGridList {
    OrgTableGrid *items;
    size_t len, cap;
} OrgTableGridList;

#undef MEP_EDITOR_MEPML_FIELD

#ifdef __cplusplus
extern "C" {
#endif

// OrgTableGrid's init gives header_end_row -1, everything else empty.
void org_table_grid_init(OrgTableGrid *g);
void org_table_grid_free(OrgTableGrid *g);
void org_table_grid_copy(OrgTableGrid *dst, const OrgTableGrid *src);
void org_table_grid_move(OrgTableGrid *dst, OrgTableGrid *src);
void org_table_grid_list_free(OrgTableGridList *l);

void org_card_color_init(OrgCardColor *c);
void org_card_color_free(OrgCardColor *c);
void org_card_color_copy(OrgCardColor *dst, const OrgCardColor *src);
void org_card_color_move(OrgCardColor *dst, OrgCardColor *src);
void org_card_look_init(OrgCardLook *look);
void org_card_look_free(OrgCardLook *look);
void org_card_look_copy(OrgCardLook *dst, const OrgCardLook *src);

// Sheets in cascade order, each holding one reference.
typedef struct EditorMepmlSheetList {
    const MepmlSheet **items;
    size_t len, cap;
} EditorMepmlSheetList;

void editor_mepml_sheet_list_free(EditorMepmlSheetList *list);
// Replaces *dst with src's sheets (each retained).
void editor_mepml_sheet_list_copy(EditorMepmlSheetList *dst, const EditorMepmlSheetList *src);

// A sheet file as last read. `sheet` is NULL for a file that could not be
// read (cached too: it is not retried until its mtime changes).
typedef struct EditorMepmlSheetFile {
    int64_t mtime;
    bool loaded;
    const MepmlSheet *sheet;  // one reference, or NULL
} EditorMepmlSheetFile;

// A file an \import (or include=) read, and its mtime when read (-1: unreadable).
typedef struct EditorMepmlRead {
    Str path;
    int64_t mtime;
} EditorMepmlRead;
typedef ARRAY(EditorMepmlRead) EditorMepmlReads;

// One parse of a buffer, kept for as long as its text is the same
// (Editor::MepmlParseCurrent): keyed on the text itself, compared line by
// line (a memcmp's cost next to a parse), not on an edit counter, so no
// mutation path can leave it stale. Each buffer has a plain entry and, when
// its text uses files (has_imports), an entry parsed with its imports.
typedef ARRAY(MepmlColor) EditorMepmlColors;

typedef struct EditorMepmlParse {
    bool valid;
    Str file;                // with imports: the absolute file it was parsed as
    StrList lines;           // the text parsed
    EditorMepmlReads reads;  // with imports: the files read (any changed: parsed again)
    MepmlDocument doc;
    // `spans` is mepml_highlight(doc), computed on first ask; with them the
    // element tree their paths name, and each block's node in it.
    bool spans_valid;
    MepmlSpans spans;
    MepmlElementPaths paths;
    MepmlInts block_nodes;
    // Plain entry only: whether the text has an \import (or a code block
    // taking a file). Without one the plain parse answers for both.
    bool has_imports;
    unsigned long generation;        // new on every reparse (MepmlScan's patch check)
    unsigned long spans_generation;  // new whenever the spans are made
    // How every node of `paths` looks (editor_mepml_node_styles): the
    // style the sheets compute for it as the document is rendered
    // (`styles_rendered`) and where a line shows as its source
    // (`styles_source`: the cursor's row, or concealment off), and the
    // background behind its text (`inline_bg`: its own, or that of the
    // inline it is inside -- a highlight's, through the bold it holds).
    // Made for the spans of `styles_spans_generation` (0: never) under the
    // sheets whose signature is `styles_signature`; `styles_generation` is
    // new whenever they are made again.
    unsigned long styles_spans_generation;
    unsigned long styles_generation;
    Str styles_signature;
    MepmlComputedList styles_rendered, styles_source;
    EditorMepmlColors inline_bg;
    // Styles of parts no span carries (a header line's `::key`) and of
    // chains under a node, computed on first ask: MepmlComputed * (boxed)
    // by "node|" + the chain's key; cleared with the styles.
    StrMap part_styles;
} EditorMepmlParse;

// What the last full scan of a buffer (Editor::MepmlScan) was made from,
// so a scan that differs only in the cursor's row can re-emit just the rows
// that depend on it (the scan's patch path). Moving the cursor re-ran the
// whole scan -- every decoration in the document rebuilt, every image
// stat'ed, every HTML result laid out -- 35 ms a row at 16k lines
// (plans/MEPML_PERFORMANCE_PLAN.md).
typedef struct EditorMepmlScanState {
    bool valid;
    const struct EditorMepmlParse *doc;  // the imports entry scanned, at its `generation`
    unsigned long generation;
    int ns;
    bool own_diagnostics, conceal, images;
    int text_width, pane_cols, buffer_cols;
    int cur_row;
    bool view;                     // BufferCore::mepml_view at the scan (the toggle takes a full scan)
    Str sheet_signature;           // the sheets' at the scan
    unsigned long table_math_gen;  // BufferCore::mepml_table_math_gen laid out for
    size_t deco_count;  // the namespace's size after the scan: anything else touching it forces a full one
} EditorMepmlScanState;

typedef struct EditorMepmlStyles {
    // Sheet files by path, and inline sheets by "inline:" + their text
    // (EditorMepmlSheetFile values).
    StrMap sheet_files;
    // RefreshDocSheets: the sheets of `doc_sheets_buffer` for frame
    // `doc_sheets_frame`, and the signature they were collected with.
    EditorMepmlSheetList doc_sheets;
    unsigned long doc_sheets_frame;
    int doc_sheets_buffer;
    // DocSheetStyle's cache: MepmlComputed * (boxed) by chain key, valid
    // for `doc_styles_signature`; cleared (and the generation moved on)
    // when the signature changes.
    StrMap doc_styles;
    Str doc_styles_signature;
    unsigned long doc_styles_generation;
    // While a MepmlScan runs (memo_depth > 0): buffer `memo_buffer`'s
    // sheets, collected once.
    int memo_depth;
    int memo_buffer;
    bool memo_sheets_valid;
    EditorMepmlSheetList memo_sheets;
    Str memo_sheet_sig;
    // ... and the parse entries validated in it, without and with imports:
    // 0 none yet, 1 memo_buffer's plain entry, 2 its imports entry.
    signed char memo_entry[2];
    // The parse cache: EditorMepmlParse * (boxed: never removed) by buffer
    // id, without and with imports; the generation counter; the
    // background parses (by buffer id, boxed; editor_mepml_parse_ready).
    IntMap parse[2];
    unsigned long parse_generation;
    IntMap async;
    // The codepoints the sheets' generated text (`content`) uses, for the
    // renderer to bake glyphs for (it has ASCII and a fixed set
    // otherwise): an IntMap set (bool values), and a counter moved on
    // whenever one is added.
    IntMap glyphs;
    unsigned long glyph_generation;
    // The scan state by buffer id (EditorMepmlScanState *, boxed: the scan
    // holds one across its run).
    IntMap scan_state;
    // What the scan lays out per buffer id: its tables' grids
    // (OrgTableGridList *, boxed; editor_mepml_table_layout) and its block
    // cards (struct OrgBlockCardList *, boxed; editor_mepml_build_cards).
    // A buffer the scan cleared has none. C++ keeps a copy of each for
    // OrgTables()/OrgBlockCards() (editor_mepml_host_layout_changed).
    IntMap table_grids;
    IntMap block_cards;
    // The terminal runs inside block results, by ascending id (boxed;
    // editor_mepml_runs.h).
    struct {
        struct EditorMepmlTermRun **items;
        size_t len, cap;
    } terms;
    // The GUI runs (programs with a window, web pages) inside block
    // results, by ascending id (boxed; editor_mepml_runs.h). Freed by
    // editor_mepml_guis_free from ~Editor, while the backend still exists.
    struct {
        struct EditorMepmlGuiRun **items;
        size_t len, cap;
    } guis;
    // The presentation (editor_mepml_present.h), created on its first start.
    struct EditorMepmlPresent *present;
} EditorMepmlStyles;

// The editor's style state, created on first use.
EditorMepmlStyles *editor_mepml_styles(struct EditorState *editor);
// Frees it (EditorState's destructor).
void editor_mepml_styles_free(struct EditorState *editor);

// The sheet file at `path`, read again when its mtime changed; appends
// "path@mtime;" to *signature. A borrowed reference (the cache keeps it),
// or NULL when it cannot be read.
const MepmlSheet *editor_mepml_sheet_file(struct EditorState *editor, StrView path, Str *signature);
// A sheet written in the document (`\raw(style, ...)`), parsed once per
// distinct text; appends its key to *signature. Borrowed.
const MepmlSheet *editor_mepml_inline_sheet(struct EditorState *editor, StrView text, Str *signature);

// The current buffer's sheets, in cascade order (replacing *out, each
// retained), and their signature (when `signature` is not NULL: replaced).
// Within a scan memo, collected once per buffer.
void editor_mepml_sheets(struct EditorState *editor, EditorMepmlSheetList *out, Str *signature);
// The same, never memoized.
void editor_mepml_sheets_collect(struct EditorState *editor, EditorMepmlSheetList *out, Str *signature);

// The scan memo (Editor::MepmlScanMemo): entering the outermost scan and
// leaving it both reset the memoized sheets. The memo is per buffer: a
// call for another buffer resets it first (editor_mepml_memo_use).
void editor_mepml_memo_enter(struct EditorState *editor);
void editor_mepml_memo_leave(struct EditorState *editor);
void editor_mepml_memo_reset(struct EditorState *editor);
// Inside a memo: switches it to buffer `buffer_id` (resetting it when it
// held another). Returns whether a memo is active.
bool editor_mepml_memo_use(struct EditorState *editor, int buffer_id);

// Resolves the document sheets for this frame and buffer (once per frame
// and buffer; frame 0 never reuses). The signature they were collected
// with is editor_mepml_styles(editor)->doc_styles_signature.
void editor_mepml_refresh_doc_sheets(struct EditorState *editor);

// The computed style of `chain` (outermost first, under a "document"
// root) by the current buffer's sheets, for media "editor", "screen" and
// the tags in `media` (one, or several joined by commas: "md,source").
// Borrowed: valid until the frame's sheets change.
const MepmlComputed *editor_mepml_doc_sheet_style(struct EditorState *editor, const MepmlElement *chain, size_t n,
                                                  StrView media);

// A sheet's colour as a highlight group's name: the theme group it names,
// or the literal colour as "#rrggbb"; "" otherwise. Replaces *out.
void editor_mepml_style_hl(const MepmlColor *color, Str *out);
// A sheet's colour as a card's: set, even when it is `none`. Replaces *out.
void editor_mepml_card_color_of(const MepmlColor *color, OrgCardColor *out);

// A block's card colours from the sheets alone (DocSheetStyle): `element`
// itself, its `:active` state, and its header / label / title / option /
// button parts. Replaces *out.
void editor_mepml_doc_card_look(struct EditorState *editor, const MepmlElement *element, StrView media, OrgCardLook *out);
// A table's colours from the sheets: its wash and outline (also while the
// cursor is in it), and the colour of its rules when the sheet sets one
// (*rule is left alone otherwise).
void editor_mepml_doc_table_look(struct EditorState *editor, StrView media, OrgCardLook *look, OrgCardColor *rule);

// The parse of buffer `buffer_id` (`buf`), without or with its imports,
// parsed again when its text (or an imported file) changed. Within a scan
// memo, validated once per memo. Never NULL; valid until the next call.
struct EditorMepmlParse *editor_mepml_parse_entry(struct EditorState *editor, int buffer_id, const struct BufferCore *buf,
                                                  bool with_imports);
// The same, never memoized.
struct EditorMepmlParse *editor_mepml_parse_validate(struct EditorState *editor, int buffer_id,
                                                     const struct BufferCore *buf, bool with_imports);
// Makes entry `e`'s spans (with its tree and block nodes) when they are not
// valid: highlighted as a piece of a document under `context` (NULL: whole).
void editor_mepml_parse_spans(struct EditorState *editor, struct EditorMepmlParse *e,
                              const MepmlHighlightContext *context);
// Whether the parse of a long buffer is ready (shorter ones parse in place
// when asked): if not, one runs on a worker thread, and a later call
// installs it -- when the buffer still holds the text it parsed.
bool editor_mepml_parse_ready(struct EditorState *editor, int buffer_id, const struct BufferCore *buf);

// --- Scan state ---------------------------------------------------------------------

// Buffer `buffer_id`'s scan state, created (invalid) on first ask.
EditorMepmlScanState *editor_mepml_scan_state(struct EditorState *editor, int buffer_id);
// ... or NULL when it has none.
const EditorMepmlScanState *editor_mepml_scan_state_find(const struct EditorState *editor, int buffer_id);
// Every buffer's next scan is a full one (the table wrap toggle).
void editor_mepml_scan_states_invalidate(struct EditorState *editor);

// --- Node styles -----------------------------------------------------------------

// The current buffer's parse entry (editor_mepml_parse_entry) with its
// spans made: a presented page is highlighted as a piece of its document
// (inside its slide; the title page's lines its header's).
struct EditorMepmlParse *editor_mepml_current_spans(struct EditorState *editor, bool with_imports);
// ... and with its node styles current for the current buffer's sheets
// (rendered for media "editor", "screen" -- "present", "slides", "screen"
// for a presented page -- and source with "source" added). Notes the
// glyphs their generated text uses.
struct EditorMepmlParse *editor_mepml_current_styles(struct EditorState *editor, bool with_imports);
// The style of `chain` (n elements, outermost first) under node `node` of
// the current buffer's tree (with imports): node's own for n == 0.
// Borrowed: valid until the styles are made again. A node the tree does
// not have gets a default style.
const MepmlComputed *editor_mepml_chain_style(struct EditorState *editor, int node, const MepmlElement *chain, size_t n);
// The style node `node`'s own part `part` (a box's `::label`): the chain
// of its element with that part.
const MepmlComputed *editor_mepml_part_style(struct EditorState *editor, int node, StrView part);
// The style node `node` would have in state `state` (":active"): its
// element with that attribute, cascaded from its parent. Replaces *out
// (initialized).
void editor_mepml_state_style(struct EditorState *editor, int node, StrView state, MepmlComputed *out);
// Whether codepoint `cp` is one a sheet's generated text uses.
bool editor_mepml_has_glyph(const struct EditorState *editor, int cp);
// Those codepoints, ascending (replacing *out).
void editor_mepml_glyphs(const struct EditorState *editor, MepmlInts *out);

// --- Block cards (editor_mepml_cards.c) ---------------------------------------------

// The current buffer's block cards from its parse `doc` (the imports
// entry's document): its slides, header runs, boxes, abstracts, and code
// blocks each followed by its results' card. Replaces *cards.
void editor_mepml_build_cards(struct EditorState *editor, const MepmlDocument *doc, struct OrgBlockCardList *cards);
// Widens the cards to what is drawn in them once the tables are laid out
// (`grids`): a block and its results to one right edge, a slide or a box
// to the widest card it holds.
void editor_mepml_fit_cards(const struct BufferCore *buf, struct OrgBlockCard *cards, size_t ncards, const OrgTableGrid *grids,
                            size_t ngrids);

// A document header: a run of `//?` lines on consecutive rows (Title,
// Option, Author, MACRO, ...), drawn as one card and folding as one block.
// `//?` lines right above a code fence belong to the block (its options)
// and are not Meta blocks, so they never start a run.
typedef struct EditorMepmlHeaderRun {
    int first, last;
    MepmlSizes entries;  // block indexes
} EditorMepmlHeaderRun;
typedef ARRAY(EditorMepmlHeaderRun) EditorMepmlHeaderRuns;
// `doc`'s header runs, in order (appended; editor_mepml_scan.c).
void editor_mepml_header_runs(const MepmlDocument *doc, EditorMepmlHeaderRuns *runs);
void editor_mepml_header_runs_free(EditorMepmlHeaderRuns *runs);

// --- Folds and tabs (editor_mepml_folds.c) --------------------------------------------

// A set of tabs (`\tabs(` ... `)`) as the editor shows it: closed, and
// holding nothing but its `\tab(Title,` ... `)`s (comments aside).
typedef struct EditorMepmlTab {
    int open_row, close_row;
    Str title;
} EditorMepmlTab;
typedef struct EditorMepmlTabSet {
    int open_row, close_row;
    struct {
        EditorMepmlTab *items;
        size_t len, cap;
    } tabs;
} EditorMepmlTabSet;
typedef ARRAY(EditorMepmlTabSet) EditorMepmlTabSets;

void editor_mepml_tab_sets_free(EditorMepmlTabSets *sets);
// The document's sets of tabs, in the order they open: a set's place in it
// is its key in BufferCore::mepml_tab_active. Replaces *out.
void editor_mepml_tab_sets(const MepmlDocument *doc, EditorMepmlTabSets *out);
// A signature of the sets (BufferCore::mepml_tabs_sig): their rows and titles.
uint64_t editor_mepml_tabs_sig(const EditorMepmlTabSets *sets);
// The current buffer's "mepml-tabs" folds, tab strips and rules
// (Editor::RecomputeMepmlTabFolds): each set folded to the tab it shows --
// the one the cursor is in, else the one last shown.
void editor_mepml_recompute_tab_folds(struct EditorState *editor);
// Shows tab `tab` (wrapping) of set `set` (Editor::MepmlSelectTab).
bool editor_mepml_select_tab(struct EditorState *editor, int set, int tab);
// Steps the set round the cursor (else the next below it) by `delta` tabs;
// *title is the tab now shown ("" when there was none to step).
bool editor_mepml_cycle_tab(struct EditorState *editor, int delta, Str *title);
// j/k across a tab's edge (Editor::MepmlTabStep).
bool editor_mepml_tab_step(struct EditorState *editor, bool down);
// The current buffer's "mepml" folds (Editor::RecomputeMepmlFolds), then its tabs'.
void editor_mepml_recompute_folds(struct EditorState *editor);
// Folds or unfolds every document header of the current buffer at once
// (Editor::MepmlToggleHeaderFolds): closed when any was open. 1 closed,
// 0 opened, -1 when it is no mepml buffer or has no header.
int editor_mepml_toggle_header_folds(struct EditorState *editor);

// --- The scan (editor_mepml_scan.c) -------------------------------------------------

// The current buffer's mepml decorations in namespace `ns` and every
// registry DrawPane reads (Editor::MepmlScan): headings, captions, tables,
// cards, folds' summaries, links, images, conceal runs. A scan that differs
// from the last only in the cursor's row re-emits just the rows that
// depend on it. `own_diagnostics`: draw the parser's diagnostics (off when
// a language server's are drawn instead).
void editor_mepml_scan(struct EditorState *editor, int ns, bool own_diagnostics);
// Whether the current buffer's tables were laid out for other inputs than
// now hold (a sheet saved, a maths render landing at another width, the
// pane's width with wrapped tables): MepmlTablesStale.
bool editor_mepml_tables_stale(struct EditorState *editor);
// Styles generated lines (a caption, the TOC) by the current document's
// sheets: each span's colour and weight from its element's style under
// node `node` (and `under`, when given; `titled`: the first line is the
// node's ::title).
void editor_mepml_style_rendered(struct EditorState *editor, MepmlRenderedLines *lines, int node, const MepmlElement *under,
                                 bool titled);
// Buffer `buffer_id`'s table grids / block cards as the scan left them
// (NULL: none).
const OrgTableGridList *editor_mepml_table_grids(const struct EditorState *editor, int buffer_id);
const struct OrgBlockCardList *editor_mepml_block_cards(const struct EditorState *editor, int buffer_id);
// Places the rows of the current buffer's sets of columns (\columns) side
// by side in pane `pane_cols` wide (Editor::MepmlColumnsPlace): each row's
// column, and the padding that lines the columns' tops up. `cursor_row`
// the pane's; `plain` a pane showing the source as written.
typedef struct EditorMepmlPaneRows {
    // The next row the pane draws after `row`, and the slots `row` takes.
    int (*next_row)(void *ctx, int row);
    int (*row_slots)(void *ctx, int row);
    void *ctx;
} EditorMepmlPaneRows;
void editor_mepml_columns_place(const struct EditorState *editor, struct BufferCore *buf, int pane_cols, int cursor_row,
                                bool plain, const EditorMepmlPaneRows *rows);

// A mepml terminal or program run as the scan sees it (the host's
// mepml_terms_ / mepml_guis_).
typedef struct EditorMepmlRunRef {
    int id;
    bool gui;
    int buffer_id;
    Str code;
    int fence_row;
    int rows;
} EditorMepmlRunRef;
typedef ARRAY(EditorMepmlRunRef) EditorMepmlRunRefs;
void editor_mepml_run_refs_free(EditorMepmlRunRefs *refs);
// The mepml terminal runs, then the program runs, each in id order
// (replacing *out; editor_mepml_guis.c).
void editor_mepml_run_refs(const struct EditorState *editor, EditorMepmlRunRefs *out);
// Where run `id`'s block now is (MepmlScan follows each to its block).
void editor_mepml_run_follow(struct EditorState *editor, int id, bool gui, int fence_row, int results_end);

// A presented page's blocks: the document's fence each shows, and the
// page's own fence where it shows a live run (-1: none).
typedef struct EditorMepmlShown {
    int source_fence, live_fence;
} EditorMepmlShown;
typedef ARRAY(EditorMepmlShown) EditorMepmlShownList;

// A row of a table laid out wrapped (Buffer::OrgTableWrapRow): its lines,
// where each of the stored row's bytes is drawn, and the runs that map the
// layout back to the row's bytes.
typedef struct EditorMepmlWrapRun {
    int src_start, src_end, line, col_start, col_end;
    bool verbatim;
    Str math;
    int math_height;
    float math_baseline;
} EditorMepmlWrapRun;
typedef struct EditorMepmlWrapRow {
    StrList lines;
    int indent, width;
    struct OrgTableWrapPos *caret;  // ncaret entries (org_doc.h)
    size_t ncaret;
    struct {
        EditorMepmlWrapRun *items;
        size_t len, cap;
    } runs;
} EditorMepmlWrapRow;

// The buffer file `filename` as an absolute path (std::filesystem::absolute's:
// the working directory joined on, nothing normalised); "" stays "".
void editor_mepml_absolute_file(StrView filename, Str *out);
// Frees the scan's layouts (EditorMepmlStyles table_grids / block_cards).
void editor_mepml_layout_free(EditorMepmlStyles *s);

// An \import's (or include='s) file as lines, the way std::getline reads
// them (a directory reads as no lines); false when it cannot be read.
// `ctx` NULL, or an EditorMepmlReads to note the file in. (A MepmlReadFileFn.)
bool editor_mepml_read_file_lines(void *ctx, StrView path, StrList *lines);

// --- Include blocks (editor_mepml_include.c) ----------------------------------------
// In the editor, a block with `include=path` on its fence holds the file's
// lines between its fences: they draw, run and edit like any other code.
// editor_mepml_fill_includes puts them there as the document is read;
// editor_mepml_sync_includes_out writes a block's edited lines back to its
// file as the document is saved, and editor_mepml_lines_for_disk leaves
// them out of what the document's own file gets, so on disk a document
// carries only the option. Saving a file re-fills the open documents that
// include it (editor_mepml_resync_includers_of); a block edited since its
// file changed keeps its lines, and the save says so. What each file held
// when its block last took it is BufferCore::mepml_include_synced.

typedef ARRAY(StrView) EditorMepmlLineViews;
typedef ARRAY(size_t) EditorMepmlBlockIndices;

// The lines of an include's synced entry for `key`, or NULL; setting one
// (a copy of `lines`), keeping the list sorted by key; a deep copy (*dst replaced).
const StrList *editor_mepml_synced_get(const MepmlSynced *s, StrView key);
void editor_mepml_synced_set(MepmlSynced *s, StrView key, const StrList *lines);
void editor_mepml_synced_copy(MepmlSynced *dst, const MepmlSynced *src);

// A buffer's text parsed as Editor::MepmlParseBuffer does: alone, or --
// when it uses files -- with its imports, as the absolute `filename`.
// Replaces *out (initialized).
void editor_mepml_parse_lines(StrView filename, const StrList *lines, MepmlDocument *out);

// The pure steps. Applies `edits` (last row first) to `lines`, each
// clamped to the lines there are.
void editor_mepml_apply_line_edits(StrList *lines, const MepmlLineEdits *edits);
// `lines` without the bodies of `doc`'s include blocks that hold exactly
// their file's lines (views into `lines`; *out replaced).
void editor_mepml_lines_for_disk_of(const MepmlDocument *doc, const StrList *lines, EditorMepmlLineViews *out);
// What a save does with the include blocks: `refresh` the blocks unedited
// since their file last synced, which take its new lines; `files` the
// edited ones' lines to write, by file (in path order, bytewise), each
// block in document order.
typedef struct EditorMepmlIncludePut {
    size_t block;
    StrList code;  // its own lines (mepml_include_own_lines)
} EditorMepmlIncludePut;
typedef struct EditorMepmlIncludeFile {
    Str path;  // the block's `include` (resolved)
    struct {
        EditorMepmlIncludePut *items;
        size_t len, cap;
    } puts;
} EditorMepmlIncludeFile;
typedef struct EditorMepmlIncludePlan {
    EditorMepmlBlockIndices refresh;
    struct {
        EditorMepmlIncludeFile *items;
        size_t len, cap;
    } files;
} EditorMepmlIncludePlan;
void editor_mepml_include_plan_free(EditorMepmlIncludePlan *p);
// Fills *out (zeroed) from the document and its lines; blocks already
// equal to their file are noted in `synced`; conflicts go to `notes` (may be NULL).
void editor_mepml_include_plan(const MepmlDocument *doc, const StrList *lines, MepmlSynced *synced, StrList *notes,
                               EditorMepmlIncludePlan *out);
// Writes file `f`'s blocks into its lines `file_lines`, bottom of the file
// up (sorting f's puts so); a block over lines another already took is
// skipped with a note. The blocks written are appended to *written.
void editor_mepml_include_write_puts(const MepmlDocument *doc, EditorMepmlIncludeFile *f, StrList *file_lines,
                                     StrList *notes, EditorMepmlBlockIndices *written);

// Fills (or refreshes) the include blocks of a mepml buffer being read from
// disk straight in its lines (`buf`, not necessarily installed yet; its
// include state reset): no undo, not a modification. `path` is the
// document's, which its includes resolve against. Whether any block changed.
bool editor_mepml_fill_includes(struct EditorState *editor, struct BufferCore *buf, StrView path);
// Brings a live mepml buffer's include blocks up to date with their files,
// through the undo stack, keeping the panes' cursors on their text and the
// buffer's modified flag as it was; notes go to the status line.
bool editor_mepml_sync_includes_in(struct EditorState *editor, int buffer_id);
// Writes a mepml buffer's edited include blocks to their files, the save's
// first step; a block whose file changed under its edits is left alone.
// `notes` (may be NULL) gets what the save should say. Whether any file was written.
bool editor_mepml_sync_includes_out(struct EditorState *editor, int buffer_id, StrList *notes);
// The lines the document's own file gets (views into buf's lines; *out replaced).
void editor_mepml_lines_for_disk(const struct BufferCore *buf, EditorMepmlLineViews *out);
// After a file was written: every other open mepml document's include
// blocks brought up to date (editor_mepml_sync_includes_in).
void editor_mepml_resync_includers_of(struct EditorState *editor, int saved_buffer_id);
// Replaces rows [row, row_end) of buffer `buffer_id` with `lines` (an undoable
// edit), every pane's cursor in it moved past the change.
void editor_mepml_replace_rows(struct EditorState *editor, int buffer_id, int row, int row_end, const StrList *lines);

// --- A code block's settings popup (editor_mepml_settings.c) ---------------------------
// The block settings popup (editor_org.c) on the code block whose fence is
// row `fence_row` of the current buffer: its rows are the block's options
// (the common ones, the language's from Org's catalogue, those written on
// it, and an "Add option" row); a committed value is written on the
// block's fence or `//?` line (one undoable edit) and the rows re-read.
struct EditorOrgSettingsHost;
void editor_mepml_settings_begin(struct EditorState *ed, const struct EditorOrgSettingsHost *host, int fence_row);
void editor_mepml_settings_reload(struct EditorState *ed, const struct EditorOrgSettingsHost *host);
void editor_mepml_settings_apply(struct EditorState *ed, const struct EditorOrgSettingsHost *host, int index, StrView value);

// --- Host (editor_mepml.cpp) ---
// Buffer `id`, or NULL past the end.
struct BufferCore *editor_mepml_host_buffer_at(struct EditorState *editor, int id);
// Whether `path` is a mepml document (LspFiletype).
bool editor_mepml_host_filetype_is_mepml(StrView path);
// Editor::ReplaceLinesAt / SetLineAt (undoable edits of buffer `buffer_id`).
void editor_mepml_host_replace_lines(struct EditorState *editor, int buffer_id, int row, int row_end, const StrList *lines);
void editor_mepml_host_set_line(struct EditorState *editor, int buffer_id, int row, StrView text);
// Buffer `buffer_id`'s file as Editor::ResolveBufferPath resolves it (replacing *out).
void editor_mepml_host_buffer_path(const struct EditorState *editor, int buffer_id, Str *out);
// Editor::ReloadBufferFromDisk(buffer_id, false).
void editor_mepml_host_reload_buffer(struct EditorState *editor, int buffer_id);
// Editor::MepmlStylesStale: a sheet saved since the last scan (looked for a few times a second).
bool editor_mepml_host_styles_stale(struct EditorState *editor);
// Whether HTML can be measured (a renderer installed its measurer).
bool editor_mepml_host_can_measure_html(const struct EditorState *editor);
// The current pane's text columns, and those of the pane showing the
// current buffer in the active tab (TextColsForBuffer; 0 for none).
void editor_mepml_host_pane_cols(const struct EditorState *editor, int *pane_cols, int *buffer_cols);
// The rendered height of `html` at `cols` columns, or -1 with no measurer.
int editor_mepml_host_html_measure(struct EditorState *editor, StrView html, StrView base_dir, int cols);
// Editor::OrgResolvePath (replacing *out).
void editor_mepml_host_resolve_path(const struct EditorState *editor, StrView path, Str *out);
// Buffer `buffer_id`'s grids or cards changed (the host's copies follow).
void editor_mepml_host_layout_changed(struct EditorState *editor, int buffer_id);
// Whether the current buffer is a mepml document (Editor::IsMepmlBuffer).
bool editor_mepml_host_is_mepml_buffer(const struct EditorState *editor);
// The current buffer, to change.
struct BufferCore *editor_mepml_host_buffer(struct EditorState *editor);
// The current pane's buffer and cursor row.
void editor_mepml_host_pane_cursor(const struct EditorState *editor, int *buffer_id, int *row);
// Moves the current pane's cursor to `row` (its column kept; not clamped).
void editor_mepml_host_set_cursor_row(struct EditorState *editor, int row);
// Editor::ClampCursor.
void editor_mepml_host_clamp_cursor(struct EditorState *editor);
// The current buffer.
const struct BufferCore *editor_mepml_host_current_core(const struct EditorState *editor);
int editor_mepml_host_current_buffer(const struct EditorState *editor);
// The frame count (FrameStats::frames): 0 in a windowless editor.
unsigned long editor_mepml_host_frame(const struct EditorState *editor);
// The sheets the current buffer adds after the default and the user's, in
// cascade order: files it names (`//? Style:`, its imports' first; for a
// presented slide, its deck's) as resolved paths, then sheet texts written
// in it. Appended.
void editor_mepml_host_doc_sheet_sources(struct EditorState *editor, StrList *paths, StrList *inline_texts);
// The target of the link (Buffer::org_link_spans) covering 0-based (row,
// col) of the current buffer into *target (replaced); false when none.
bool editor_mepml_link_at(const struct EditorState *editor, int row, int col, Str *target);
// Plays or pauses the video drawn at (or near) the cursor
// (Editor::MepmlVideoToggleAtCursor); false when there is none.
bool editor_mepml_host_video_toggle(struct EditorState *editor);

// --- Accessibility (editor_mepml_a11y.c) ---
struct A11yDocument;
// Buffer `buffer_id`'s document as a screen reader meets it (mep.a11y):
// *doc is `own` (initialized by the caller, refilled here) or a document
// the editor keeps (a PDF's cached tree). False, with *error (replaced),
// when the buffer holds nothing with an accessibility reader.
bool editor_mepml_accessibility(struct EditorState *editor, int buffer_id, struct A11yDocument *own,
                                const struct A11yDocument **doc, Str *error);

#ifdef __cplusplus
}

inline OrgCardColor::OrgCardColor() { org_card_color_init(this); }
inline OrgCardColor::~OrgCardColor() { org_card_color_free(this); }
inline OrgCardColor::OrgCardColor(const OrgCardColor &other) : OrgCardColor() { org_card_color_copy(this, &other); }
inline OrgCardColor &OrgCardColor::operator=(const OrgCardColor &other) {
    org_card_color_copy(this, &other);
    return *this;
}
inline OrgCardColor::OrgCardColor(OrgCardColor &&other) noexcept : OrgCardColor() { org_card_color_move(this, &other); }
inline OrgCardColor &OrgCardColor::operator=(OrgCardColor &&other) noexcept {
    org_card_color_move(this, &other);
    return *this;
}

inline OrgTableGrid::OrgTableGrid() { org_table_grid_init(this); }
inline OrgTableGrid::~OrgTableGrid() { org_table_grid_free(this); }
inline OrgTableGrid::OrgTableGrid(const OrgTableGrid &other) : OrgTableGrid() { org_table_grid_copy(this, &other); }
inline OrgTableGrid &OrgTableGrid::operator=(const OrgTableGrid &other) {
    org_table_grid_copy(this, &other);
    return *this;
}
inline OrgTableGrid::OrgTableGrid(OrgTableGrid &&other) noexcept : OrgTableGrid() { org_table_grid_move(this, &other); }
inline OrgTableGrid &OrgTableGrid::operator=(OrgTableGrid &&other) noexcept {
    org_table_grid_move(this, &other);
    return *this;
}
static_assert(sizeof(mep_cxx::ListField<int>) == sizeof(MepmlInts));

// An EditorMepmlSheetList owned by C++ (Editor::MepmlSheets).
struct MepmlSheetSet {
    EditorMepmlSheetList list = {nullptr, 0, 0};
    MepmlSheetSet() = default;
    ~MepmlSheetSet() { editor_mepml_sheet_list_free(&list); }
    MepmlSheetSet(const MepmlSheetSet &) = delete;
    MepmlSheetSet &operator=(const MepmlSheetSet &) = delete;
    MepmlSheetSet(MepmlSheetSet &&o) noexcept : list(o.list) { o.list = {nullptr, 0, 0}; }
    MepmlSheetSet &operator=(MepmlSheetSet &&o) noexcept {
        if (this != &o) {
            editor_mepml_sheet_list_free(&list);
            list = o.list;
            o.list = {nullptr, 0, 0};
        }
        return *this;
    }
};
#endif

#endif
