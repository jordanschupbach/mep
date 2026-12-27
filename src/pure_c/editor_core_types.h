#ifndef MEP_PURE_C_EDITOR_CORE_TYPES_H
#define MEP_PURE_C_EDITOR_CORE_TYPES_H

// The types for editor_core_fields.h. Included by editor_state.h before
// `struct EditorState`, so it must not include editor_state.h itself.
//
// Conventions (plans/PURE_C_SPRINT_PLAN.md S3; follow them when adding):
//   - A C++ struct keeps its name and its field names:
//       struct PickerItem { std::string display; ... }
//       -> typedef struct PickerItem { Str display; ... } PickerItem;
//     A type nested in `class Editor` (Editor::FilePreview) drops the
//     `Editor::`; one nested in a struct (FilePreview::Kind) concatenates
//     (FilePreviewKind).
//   - std::vector<T> -> TList (ARRAY(T)); std::vector<std::string> ->
//     StrList. TList frees with t_list_free(), which frees each element.
//   - Types with owned memory get t_init / t_free / t_copy (dst initialised;
//     becomes a deep copy of src). t_free leaves the value re-initialised
//     (SidebarInstance: zeroed, as its init allocates), so freeing twice is
//     harmless and nothing is allocated by a free. POD types (no Str/list members) need
//     none: `= {0}` or the listed initialiser macro.
//   - `enum class E { Foo, BarBaz }` -> typedef enum E { E_FOO, E_BAR_BAZ }
//     (UPPER_SNAKE of the type, then of the value); a nested one gets the
//     concatenated name (SidebarLine::Kind::Widget -> SIDEBAR_LINE_KIND_WIDGET).
//   - Where C already had the record (a "C twin"), the C++ name is a typedef
//     of it (PickerItem = PickerItemRecord, Palette = EditorPalette, ...).
//     Field names then are the twin's; differences are noted at the typedef.
//   - Maps in fields: IntMap/StrMap (base/map.h) iterate in insertion order,
//     not libstdc++'s order. Values that C++ handed out by reference across
//     calls (caches) are stored as owned heap pointers so they do not move
//     on the next put; each field's comment names its value type.
//
// C++ name -> C name for types the API and the fields use that are not
// defined here (from the C types in the headers named):
//   LuaEnv -> LuaEnvState (lua_env.h),
//   Buffer -> BufferCore (Buffer is also a C typedef of it), Mode ->
//   EditorMode, NotifyLevel -> EditorNotifyLevel, NotifyEntry ->
//   EditorNotifyEntry, ModKey -> EditorModKey, EmbeddedPointerState ->
//   EditorEmbeddedPointer, Palette -> EditorPalette, Json (value) ->
//   JsonValue, Fold -> FoldSpan, FoldAnchor -> FoldAnchorC, DiffHunk ->
//   TextDiffHunk, Vec3f/Vec2f/RgbaColorF/Scene(model3d) -> Model3DVec3/
//   Model3DVec2/Model3DColor/Model3DScene, PrimitiveKind ->
//   Model3DPrimitiveKind, LightType -> Model3DLightType, TextureMapKind ->
//   int (0 albedo, 1 normal, 2 roughness, 3 metallic), view::Scene ->
//   ViewScene, NotebookCell/NotebookDoc/NotebookCellSpan/NotebookOutput ->
//   NbCell/NbDoc/NbCellSpan/NbOutput, NotebookCellType -> NbCellType,
//   NotebookKernelSpec -> NbKernelSpec, NotebookSession::KernelProc ->
//   NotebookKernelProc, DocParagraph::Align (OfficeParaAlign) -> DocAlign,
//   DocParagraph::ListKind (OfficeParaListKind) -> DocListKind, OfficeFontFamily ->
//   DocFontFamily, pres::Shape/Slide/ShapeKind/Align -> PresShape/PresSlide/
//   PresShapeKind/PresAlign, SheetSortKind -> SheetSortMode, SheetEditStart
//   -> EditorSheetEditStart, CellValue -> SheetValue, PdfTextMatch ->
//   PdfTextHit, PdfSession::AnnotTarget -> PdfAnnotTarget,
//   pdfannots::PdfAnnot -> PdfMarkupAnnot, gfx::Vector2 -> GfxVector2,
//   gfx::Key -> GfxKey, mep::gui_embed::Rect -> GuiEmbedRect,
//   mep::gui_embed::WebView::Theme -> GuiEmbedTheme, mep::gui_embed::Backend
//   -> GuiEmbedBackend, spell::SpellChecker -> SpellDict, mepml::Document/
//   Span/Element/ElementPaths/HighlightContext -> MepmlDocument/MepmlSpan/
//   MepmlElement/MepmlElementPaths/MepmlHighlightContext,
//   mepml::style::Computed/Color -> MepmlComputed/MepmlColor, MepmlSheetSet
//   -> EditorMepmlSheetList, OrgLatexFragments -> OrgDocLatexFragments,
//   DecorationNamespaces -> IntMap, Buffer::OrgLinkSpan -> OrgDocLinkSpan,
//   Buffer::<X> (OrgImageRender, OrgLatexRender, OrgLatexInlineSpan,
//   OrgTableWrapRow, MepmlTableImage, MepmlVirtualBlock, MepmlFoldSummary,
//   MepmlTabRow, ...) -> the global C struct <X>, mep_cxx::StrField -> Str,
//   mep_cxx::ListField<T> -> the C list the field's C side names,
//   mep_cxx::OwnedPtr<T> / std::unique_ptr<T> -> T * (owned),
//   TerminalSession -> EditorTerminalSession, std::set<int> -> EdIntList
//   (sorted, unique), std::optional<T> -> bool has_x + T.
//
// Editor::MepmlScanMemo (an RAII guard) has no C type: call
// editor_mepml_memo_enter(e) where it was constructed and
// editor_mepml_memo_leave(e) at every exit of that scope.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "base/umap.h"
#include "editor_callbacks.h"
#include "editor_complete.h"
#include "editor_exec_state.h"
#include "editor_html.h"
#include "editor_insert.h"
#include "editor_layout_state.h"
#include "editor_mepml.h"
#include "editor_model3d.h"
#include "editor_notebook.h"
#include "editor_notify.h"
#include "editor_org.h"
#include "editor_org_cards.h"
#include "editor_picker.h"
#include "editor_register.h"
#include "editor_sidebar.h"
#include "editor_theme.h"
#include "editor_workspace.h"
#include "gui_embed.h"
#include "lua_env.h"
#include "mepml_doc.h"
#include "mepml_element.h"
#include "mepml_style.h"
#include "model3d_doc.h"
#include "notebook_doc.h"
#include "spell.h"
#include "text_diff.h"

// ---------------------------------------------------------------------------
// Generic lists and pairs (std::vector<int>, std::pair<...>, ...).
// ---------------------------------------------------------------------------

typedef ARRAY(int) EdIntList;                // std::vector<int>; std::set<int> (kept sorted, unique)
typedef ARRAY(double) EdDoubleList;          // std::vector<double>
typedef ARRAY(float) EdFloatList;            // std::vector<float>
typedef ARRAY(size_t) EdSizeList;            // std::vector<size_t>
typedef ARRAY(unsigned) EdUintList;          // std::vector<unsigned int>
typedef ARRAY(unsigned char) EdByteList;     // std::vector<unsigned char>
typedef ARRAY(char) EdCharList;              // std::vector<char>
typedef ARRAY(CursorPos) EdCursorPosList;    // std::vector<CursorPos>
typedef ARRAY(Model3DVec2) Model3DVec2List;  // std::vector<Vec2f>
typedef ARRAY(Model3DTransformUpdate) Model3DTransformUpdateList;  // std::vector<Model3DTransformUpdate>
typedef ARRAY(Model3DMaterialUpdate) Model3DMaterialUpdateList;    // std::vector<Model3DMaterialUpdate>

// std::pair<std::string, std::string>
typedef struct EdStrPair {
    Str first, second;
} EdStrPair;
typedef ARRAY(EdStrPair) EdStrPairList;
// std::pair<int, int>
typedef struct EdIntPair {
    int first, second;
} EdIntPair;
typedef ARRAY(EdIntPair) EdIntPairList;
// std::pair<size_t, size_t>
typedef struct EdSizePair {
    size_t first, second;
} EdSizePair;
typedef ARRAY(EdSizePair) EdSizePairList;
// std::pair<int, std::string>
typedef struct EdIntStrPair {
    int first;
    Str second;
} EdIntStrPair;
typedef ARRAY(EdIntStrPair) EdIntStrPairList;
// std::pair<SplitNode *, int> (FindPathToPane's path)
typedef struct EdSplitPathStep {
    SplitNode *first;
    int second;
} EdSplitPathStep;
typedef ARRAY(EdSplitPathStep) EdSplitPath;
// std::vector<Pane> (BuildSpiralLayout)
typedef ARRAY(Pane) EdPaneList;
// std::vector<StrView>
typedef ARRAY(StrView) EdStrViewList;
// std::vector<OrgLiteralSpan>
typedef OrgLiteralSpanArray OrgLiteralSpanList;
// std::vector<FoldAnchor>
typedef WorkspaceFoldAnchors EdFoldAnchorList;  // ARRAY(FoldAnchorC), editor_workspace.h

// ---------------------------------------------------------------------------
// editor_types.h
// ---------------------------------------------------------------------------

// class SidebarSections: owned the C SidebarPayload. `sections.size()` ->
// `.len`, `sections[i]` -> `.items[i]`, `native()` -> `&sections`; freed
// with editor_sidebar_payload_free(&s, NULL, NULL), moved with
// editor_sidebar_payload_replace(&dst, &src, NULL, NULL). Not copyable.
typedef SidebarPayload SidebarSections;

typedef struct SidebarInstance {
    int id;  // 0
    Str title;
    SidebarSections sections;
    Str position;  // "right"
    int size;      // 34
    bool open;
    int on_key_ref;
    int on_preview_ref;
    StrList tabs;
    int active_tab;
    int on_tab_ref;
    float stack_share;  // 1.0f
    Str tab_group;
    bool popout_only;
    bool parent_column;
    Str parent_text, parent_title;
    PickerHlSpanList parent_spans;
    int parent_current_row;  // -1
    EdStrPairList help_keys;  // std::vector<std::pair<std::string, std::string>>
    bool help_open;
    int help_saved_cursor;
    int help_saved_scroll;
    int wrap_cols;
    int last_current_row;  // -1
    int scroll_offset;
    bool activate_on_double_click;
} SidebarInstance;
typedef ARRAY(SidebarInstance) SidebarInstanceList;

typedef enum SidebarLineKind {
    SIDEBAR_LINE_KIND_SECTION_HEADER,
    SIDEBAR_LINE_KIND_WIDGET,
    SIDEBAR_LINE_KIND_TEXT,
} SidebarLineKind;

typedef struct SidebarLine {
    SidebarLineKind kind;  // SectionHeader
    int section_index;
    int widget_index;  // -1
    Str text;
    Str hl;
    bool current;
    PickerHlSpanList spans;
    Str image;
    int image_index;
    int image_rows;
} SidebarLine;
typedef ARRAY(SidebarLine) SidebarLineList;

// using Palette = EditorPalette (editor_theme.h).
typedef EditorPalette Palette;

// struct PickerItem {display, data, spans, key} is editor_picker.h's
// PickerItemRecord (same field names, different order).
typedef PickerItemRecord PickerItem;
typedef PickerItemRecordList PickerItemList;

typedef struct CompletionCandidate {
    Str text;
    Str kind;
    Str detail;
    Str doc;
} CompletionCandidate;
typedef ARRAY(CompletionCandidate) CompletionCandidateList;

typedef struct RoamGraphNode {
    Str id;
    Str title;
    Str path;
    int hop;
} RoamGraphNode;
typedef ARRAY(RoamGraphNode) RoamGraphNodeList;

typedef struct RoamGraphEdge {
    int a, b;
} RoamGraphEdge;
typedef ARRAY(RoamGraphEdge) RoamGraphEdgeList;

typedef struct HintMatch {
    int row, col;
    Str label;
} HintMatch;
typedef ARRAY(HintMatch) HintMatchList;

typedef struct QuickJumpMatch {
    int pane_id;  // -1
    int row, col;
    Str label;
} QuickJumpMatch;
typedef ARRAY(QuickJumpMatch) QuickJumpMatchList;

typedef struct WhichKeyBinding {
    Str sequence;
    Str description;
    int lua_ref;
    int icon;
    Str icon_hl;
} WhichKeyBinding;
typedef ARRAY(WhichKeyBinding) WhichKeyBindingList;

typedef struct WhichKeyGroup {
    Str label;
    int icon;
    Str icon_hl;
} WhichKeyGroup;
typedef ARRAY(WhichKeyGroup) WhichKeyGroupList;

typedef struct WhichKeyDisplayEntry {
    Str key;
    Str label;
    int icon;
    Str icon_hl;
} WhichKeyDisplayEntry;
typedef ARRAY(WhichKeyDisplayEntry) WhichKeyDisplayEntryList;

typedef struct OrgHeadingStyle {
    float scale;
    int slots;
} OrgHeadingStyle;
// constexpr OrgHeadingStyle kOrgHeadingStyles[] (editor_core_types.c).
#define ORG_HEADING_STYLE_COUNT 4
extern const OrgHeadingStyle kOrgHeadingStyles[ORG_HEADING_STYLE_COUNT];

// struct OrgSrcBlock is editor_org.h's EditorOrgSrcBlock. Differences:
// `std::map<std::string, std::string> vars` is var_names/var_values (two
// parallel StrLists sorted by name), `std::set<std::string> results_modes`
// is a sorted, unique StrList. editor_org_src_block_init/free.
typedef EditorOrgSrcBlock OrgSrcBlock;

// struct OrgBlockSettingRow {OrgHeaderArgSpec spec; value; row} is
// editor_org.h's EditorSettingRow (spec is OrgDocHeaderArgSpec; row -1 when
// unset). The C++ aliases SettingRow/SettingRowSpec/SettingRowKind are
// EditorSettingRow / OrgDocHeaderArgSpec / OrgDocHeaderArgKind.
typedef EditorSettingRow OrgBlockSettingRow;
typedef EditorSettingRowList OrgBlockSettingRowList;
typedef EditorSettingRow SettingRow;
typedef EditorSettingRowList SettingRowList;

// using DiffHunk = mep::diff::DiffHunk (text_diff.h's TextDiffHunk).
typedef TextDiffHunk DiffHunk;

// ---------------------------------------------------------------------------
// Types nested in class Editor (editor.h), in declaration order.
// ---------------------------------------------------------------------------

// Editor::FrameStats (POD; all zero).
typedef struct FrameStats {
    double work_ms;
    double hooks_ms;
    double draw_ms;
    double swap_ms;
    double end;  // when the frame was done, in mep.clock() seconds
    unsigned long frames;
} FrameStats;

// Editor::NotifyOptions. `std::span<const unsigned char> preview` is
// preview + preview_len (borrowed for the call).
typedef struct NotifyOptions {
    Str subtitle;
    const unsigned char *preview;
    size_t preview_len;
    int preview_width, preview_height;
    bool always_toast;
} NotifyOptions;

// Editor::HtmlSourceLine is editor_html.h's EditorHtmlSourceLine.
typedef EditorHtmlSourceLine HtmlSourceLine;
typedef EditorHtmlSourceLineList HtmlSourceLineList;

typedef struct TodoMatch {
    int row;
    int col_start;
    int col_end;
    Str keyword;
} TodoMatch;
typedef ARRAY(TodoMatch) TodoMatchList;

typedef struct CompletionPathPrefix {
    bool found;
    Str dir;
    Str base;
} CompletionPathPrefix;

// using SnipPos = SnippetPosition (editor_complete.h).
typedef SnippetPosition SnipPos;

typedef struct SnipEdit {
    SnipPos start, old_end, new_end;
} SnipEdit;

typedef struct SnippetStop {
    int num;
    SnipPos s, e;
    StrList choices;
    int choice;
} SnippetStop;
typedef ARRAY(SnippetStop) SnippetStopList;

typedef struct SnippetMirror {
    int num;
    SnipPos s, e;
} SnippetMirror;
typedef ARRAY(SnippetMirror) SnippetMirrorList;

typedef struct SnippetInfo {
    int depth;
    int num;
    SnipPos s, e;
    bool selected;
    bool choice;
} SnippetInfo;

typedef struct FileTreeRow {
    Str full_path;
    Str name;
    bool is_dir;
    int depth;
    bool expanded;
} FileTreeRow;
typedef ARRAY(FileTreeRow) FileTreeRowList;

// using OrgLinkSpanList = mep_cxx::ListField<Buffer::OrgLinkSpan>.
typedef OrgDocLinkSpanArray OrgLinkSpanList;

// using OrgTableGrid = ::OrgTableGrid (editor_mepml.h); its list is
// OrgTableGridList (org_table_grid_list_free). OrgBlockCard's is
// OrgBlockCardList (editor_org_cards.h, org_block_cards_free).

// Editor::BufferContentKey. operator== is buffer_content_key_equal.
typedef struct BufferContentKey {
    int epoch;  // -1
    size_t lines;
    size_t bytes;
    Str filetype;
} BufferContentKey;

// Editor::MepmlNodeStyles. In C++ these were converted copies of the C
// entry's styles; in C they borrow EditorMepmlParse's styles_rendered,
// styles_source and inline_bg (NULL until set).
typedef struct MepmlNodeStyles {
    const MepmlComputedList *rendered, *source;
    const EditorMepmlColors *inline_bg;
} MepmlNodeStyles;

// Editor::MepmlParseCache: the C++ view of a C parse-cache entry. The C
// entry (EditorMepmlParse) already holds everything as C, so the C version
// borrows instead of converting: `doc`, `spans`, `paths` and `block_nodes`
// point into *c (valid while c's generation is `generation` /
// `spans_generation`). `part_styles` maps (uintptr_t)const MepmlComputed *
// -> const MepmlComputed * (a borrowed pointer, as the C style is already
// the answer).
typedef struct MepmlParseCache {
    const EditorMepmlParse *c;
    unsigned long generation;
    const MepmlDocument *doc;
    unsigned long spans_generation;
    const MepmlSpans *spans;
    const MepmlElementPaths *paths;
    const MepmlInts *block_nodes;
    MepmlNodeStyles styles;
    unsigned long styles_generation;
    IntMap part_styles;
} MepmlParseCache;

typedef struct LspTextEdit {
    int start_line;
    int start_char;
    int end_line;
    int end_char;
    Str new_text;
} LspTextEdit;
typedef ARRAY(LspTextEdit) LspTextEditList;

typedef struct MappingDescription {
    char mode;
    Str key;
    Str description;
} MappingDescription;
typedef ARRAY(MappingDescription) MappingDescriptionList;

typedef struct DirEntry {
    Str name;
    bool is_dir;
    double mtime;
} DirEntry;
typedef ARRAY(DirEntry) DirEntryList;

typedef struct CollaborationPeerInfo {
    Str id, name;
    int row, col;
    bool has_location;
} CollaborationPeerInfo;
typedef ARRAY(CollaborationPeerInfo) CollaborationPeerInfoList;

typedef enum ParticipantKind { PARTICIPANT_KIND_HUMAN, PARTICIPANT_KIND_AGENT } ParticipantKind;

typedef struct ParticipantInfo {
    Str id, name;
    ParticipantKind kind;  // Human
    int buffer_id;         // -1
    int row, col;
    bool has_location;
    Str status;
    int terminal_buffer_id;  // -1
} ParticipantInfo;
typedef ARRAY(ParticipantInfo) ParticipantInfoList;

typedef struct InlineMathPad {
    int top, bottom;
} InlineMathPad;

typedef struct MepmlCellImageBox {
    const MepmlTableImage *image;  // Buffer::MepmlTableImage
    float x, y, w, h;
} MepmlCellImageBox;
typedef ARRAY(MepmlCellImageBox) MepmlCellImageBoxList;

typedef struct MepmlGuiView {
    Str status;
    int cols;
    bool shown;
    bool focused;
} MepmlGuiView;

typedef struct ExecAppView {
    Str status;
    bool shown;
    bool focused;
} ExecAppView;

// using EmbeddedPointerState = EditorEmbeddedPointer (editor_exec_state.h).
typedef EditorEmbeddedPointer EmbeddedPointerState;

typedef struct DocListMarkerArgs {
    bool conceal;
    bool star_bullets;
    Str media;
} DocListMarkerArgs;

// What the last ed_md_conceal went by, so that a cursor move patches the two
// rows whose markup it shows and hides instead of scanning the document.
typedef struct MdRowScanState {
    BufferContentKey key;
    int buffer_id, ns, theme_epoch;
    bool valid, conceal_on, view;
    size_t decorations;  // the namespace's length then
    EdByteList skipped;  // 1 for a row with nothing to conceal (code, headings)
} MdRowScanState;

typedef struct OrgRowScanState {
    BufferContentKey key;
    int buffer_id;          // -1
    EdByteList emphasis;    // 0 prose, 1 skipped, 2 inside a box
    EdByteList links;       // 0 scanned, 1 skipped
    bool emphasis_valid;
    bool links_valid;
} OrgRowScanState;

// Editor::PickerDocPreview (POD). Its plain `enum Kind { kNone, kPdf, kHtml }`.
typedef enum PickerDocPreviewKind {
    PICKER_DOC_PREVIEW_KIND_NONE,  // PickerDocPreview::kNone
    PICKER_DOC_PREVIEW_KIND_PDF,   // PickerDocPreview::kPdf
    PICKER_DOC_PREVIEW_KIND_HTML,  // PickerDocPreview::kHtml
} PickerDocPreviewKind;

typedef struct PickerDocPreview {
    PickerDocPreviewKind kind;  // kNone
    int buffer_id;              // -1
    int pane_id;                // -1
    int index;                  // -1
} PickerDocPreview;
#define PICKER_DOC_PREVIEW_INIT {PICKER_DOC_PREVIEW_KIND_NONE, -1, -1, -1}

typedef enum FilePreviewKind { FILE_PREVIEW_KIND_NONE, FILE_PREVIEW_KIND_TEXT, FILE_PREVIEW_KIND_IMAGE } FilePreviewKind;

typedef struct FilePreview {
    FilePreviewKind kind;  // None
    int anchor_buffer;     // -1
    Str title;
    Str text;
    PickerHlSpanList spans;
    Str pending_path;
    double requested_at;
    EdByteList rgba;
    int w, h;
    Str info;
    unsigned generation;
} FilePreview;

typedef enum PomodoroPhase { POMODORO_PHASE_IDLE, POMODORO_PHASE_WORK, POMODORO_PHASE_BREAK } PomodoroPhase;

// Editor::ReplayKey (a plain enum: names kept as in C++).
typedef enum ReplayKey {
    kReplayEscape = INSERT_REPLAY_ESCAPE,
    kReplayEnter = INSERT_REPLAY_ENTER,
    kReplayBackspace = INSERT_REPLAY_BACKSPACE,
    kReplayDelete = INSERT_REPLAY_DELETE,
    kReplayCtrlR = -5,
    kReplayCtrlW = -6,
    kReplayInsertCtrlW = INSERT_REPLAY_DELETE_WORD,
    kReplayInsertCtrlU = INSERT_REPLAY_DELETE_TO_START,
    kReplayCtrlV = -9,
} ReplayKey;

typedef struct PendingPaneRestore {
    int pane_id;             // 0
    int saved_pane_id;       // -1
    int placeholder_buffer;  // -1
    Str kind;
    Str file;
    StrList buffer_tabs;
    int cursor_row;
    int cursor_col;
    int scroll_row;
} PendingPaneRestore;
typedef ARRAY(PendingPaneRestore) PendingPaneRestoreList;

typedef struct OrgCardsCache {
    BufferContentKey key;
    Str sheets;
    int theme;  // -1
    bool rmd_notebook;
    OrgBlockCardList cards;
} OrgCardsCache;

typedef struct OrgTablesCache {
    BufferContentKey key;
    size_t wrap_signature;
    OrgTableGridList tables;
} OrgTablesCache;

// Editor's static constexpr members.
#define kMaxUndo ((size_t)200)
#define kDefaultResizeStep 0.05f
#define kMinPaneShare 0.05f
#define kCtrlCChordTimeoutSec 0.6

// ---------------------------------------------------------------------------
// editor_sessions.h
// ---------------------------------------------------------------------------

// enum class SheetEditStart { AtStart, AtEnd, Replace } is editor_sheet.h's
// EditorSheetEditStart (included by pure_c/editor_sessions.h).
// struct TerminalSession : EditorTerminalSession -> EditorTerminalSession
// (editor_term.h); `LiveTitle()` is editor_term_session_title().
// kGanttLabelColW -> EDITOR_GANTT_LABEL_COL_W (editor_orgview.h).

// ---------------------------------------------------------------------------
// init / free / copy (editor_core_types.c)
// ---------------------------------------------------------------------------

void ed_int_list_free(EdIntList *l);
void ed_str_pair_init(EdStrPair *p);
void ed_str_pair_free(EdStrPair *p);
void ed_str_pair_copy(EdStrPair *dst, const EdStrPair *src);
void ed_str_pair_list_free(EdStrPairList *l);
void ed_int_str_pair_list_free(EdIntStrPairList *l);
// StrList deep copy (dst initialised; its old contents are freed).
void ed_strlist_copy(StrList *dst, const StrList *src);
// PickerHlSpanList deep copy (dst initialised; its old contents are freed).
void ed_picker_span_list_copy(PickerHlSpanList *dst, const PickerHlSpanList *src);

void sidebar_instance_init(SidebarInstance *s);
void sidebar_instance_free(SidebarInstance *s);  // frees `sections` without releasing Lua refs
void sidebar_instance_list_free(SidebarInstanceList *l);

void sidebar_line_init(SidebarLine *l);
void sidebar_line_free(SidebarLine *l);
void sidebar_line_copy(SidebarLine *dst, const SidebarLine *src);
void sidebar_line_list_free(SidebarLineList *l);

void picker_item_init(PickerItem *p);
void picker_item_free(PickerItem *p);
void picker_item_copy(PickerItem *dst, const PickerItem *src);
void picker_item_list_free(PickerItemList *l);  // = editor_picker_item_records_free
void picker_item_list_copy(PickerItemList *dst, const PickerItemList *src);

void completion_candidate_init(CompletionCandidate *c);
void completion_candidate_free(CompletionCandidate *c);
void completion_candidate_copy(CompletionCandidate *dst, const CompletionCandidate *src);
void completion_candidate_list_free(CompletionCandidateList *l);

void roam_graph_node_init(RoamGraphNode *n);
void roam_graph_node_free(RoamGraphNode *n);
void roam_graph_node_copy(RoamGraphNode *dst, const RoamGraphNode *src);
void roam_graph_node_list_free(RoamGraphNodeList *l);

void hint_match_init(HintMatch *m);
void hint_match_free(HintMatch *m);
void hint_match_copy(HintMatch *dst, const HintMatch *src);
void hint_match_list_free(HintMatchList *l);

void quick_jump_match_init(QuickJumpMatch *m);
void quick_jump_match_free(QuickJumpMatch *m);
void quick_jump_match_copy(QuickJumpMatch *dst, const QuickJumpMatch *src);
void quick_jump_match_list_free(QuickJumpMatchList *l);

void which_key_binding_init(WhichKeyBinding *b);
void which_key_binding_free(WhichKeyBinding *b);
void which_key_binding_copy(WhichKeyBinding *dst, const WhichKeyBinding *src);
void which_key_binding_list_free(WhichKeyBindingList *l);

void which_key_group_init(WhichKeyGroup *g);
void which_key_group_free(WhichKeyGroup *g);
void which_key_group_copy(WhichKeyGroup *dst, const WhichKeyGroup *src);

void which_key_display_entry_init(WhichKeyDisplayEntry *d);
void which_key_display_entry_free(WhichKeyDisplayEntry *d);
void which_key_display_entry_copy(WhichKeyDisplayEntry *dst, const WhichKeyDisplayEntry *src);
void which_key_display_entry_list_free(WhichKeyDisplayEntryList *l);

void notify_options_init(NotifyOptions *o);
void notify_options_free(NotifyOptions *o);

void todo_match_init(TodoMatch *m);
void todo_match_free(TodoMatch *m);
void todo_match_list_free(TodoMatchList *l);

void completion_path_prefix_init(CompletionPathPrefix *p);
void completion_path_prefix_free(CompletionPathPrefix *p);

void snippet_stop_init(SnippetStop *s);
void snippet_stop_free(SnippetStop *s);
void snippet_stop_copy(SnippetStop *dst, const SnippetStop *src);
void snippet_stop_list_free(SnippetStopList *l);

void file_tree_row_init(FileTreeRow *r);
void file_tree_row_free(FileTreeRow *r);
void file_tree_row_copy(FileTreeRow *dst, const FileTreeRow *src);
void file_tree_row_list_free(FileTreeRowList *l);

void buffer_content_key_init(BufferContentKey *k);
void buffer_content_key_free(BufferContentKey *k);
void buffer_content_key_copy(BufferContentKey *dst, const BufferContentKey *src);
// BufferContentKey::operator== (defaulted: every field).
bool buffer_content_key_equal(const BufferContentKey *a, const BufferContentKey *b);

void mepml_parse_cache_init(MepmlParseCache *c);
void mepml_parse_cache_free(MepmlParseCache *c);

void lsp_text_edit_init(LspTextEdit *t);
void lsp_text_edit_free(LspTextEdit *t);
void lsp_text_edit_copy(LspTextEdit *dst, const LspTextEdit *src);
void lsp_text_edit_list_free(LspTextEditList *l);

void mapping_description_init(MappingDescription *m);
void mapping_description_free(MappingDescription *m);
void mapping_description_list_free(MappingDescriptionList *l);

void dir_entry_init(DirEntry *d);
void dir_entry_free(DirEntry *d);
void dir_entry_copy(DirEntry *dst, const DirEntry *src);
void dir_entry_list_free(DirEntryList *l);

void collaboration_peer_info_init(CollaborationPeerInfo *p);
void collaboration_peer_info_free(CollaborationPeerInfo *p);
void collaboration_peer_info_list_free(CollaborationPeerInfoList *l);

void participant_info_init(ParticipantInfo *p);
void participant_info_free(ParticipantInfo *p);
void participant_info_copy(ParticipantInfo *dst, const ParticipantInfo *src);
void participant_info_list_free(ParticipantInfoList *l);

void mepml_gui_view_init(MepmlGuiView *v);
void mepml_gui_view_free(MepmlGuiView *v);

void exec_app_view_init(ExecAppView *v);
void exec_app_view_free(ExecAppView *v);

void doc_list_marker_args_init(DocListMarkerArgs *a);
void doc_list_marker_args_free(DocListMarkerArgs *a);
void doc_list_marker_args_copy(DocListMarkerArgs *dst, const DocListMarkerArgs *src);

void org_row_scan_state_init(OrgRowScanState *s);
void org_row_scan_state_free(OrgRowScanState *s);

void file_preview_init(FilePreview *p);
void file_preview_free(FilePreview *p);
// `*p = FilePreview{}` (a reset, keeping nothing).
void file_preview_reset(FilePreview *p);

void pending_pane_restore_init(PendingPaneRestore *p);
void pending_pane_restore_free(PendingPaneRestore *p);
void pending_pane_restore_list_free(PendingPaneRestoreList *l);

void org_cards_cache_init(OrgCardsCache *c);
void org_cards_cache_free(OrgCardsCache *c);
void org_tables_cache_init(OrgTablesCache *c);
void org_tables_cache_free(OrgTablesCache *c);

// Deep copies of the C lists the editor copies whole.
void org_block_card_list_copy(OrgBlockCardList *dst, const OrgBlockCardList *src);
void org_table_grid_list_copy(OrgTableGridList *dst, const OrgTableGridList *src);
void nb_kernel_spec_copy(NbKernelSpec *dst, const NbKernelSpec *src);  // dst zeroed/initialised
void nb_kernel_spec_list_copy(NbKernelSpecArray *dst, const NbKernelSpecArray *src);

// Forward declaration: the full struct is editor_state.h's.
struct EditorState;
// Default member initialisers of the editor_core_fields.h fields (call
// right after editor_state_init), and their release (all of them; safe
// to call after ~Editor's body already freed some).
void ed_core_fields_init(struct EditorState *e);
void ed_core_fields_free(struct EditorState *e);

#endif
