#ifndef MEP_EDITOR_ORG_H
#define MEP_EDITOR_ORG_H

// The editor's Org line parsers and outline queries (C_MIGRATION_PLAN.md
// Stage 10, editor_org): the headline parse behind mep.org_parse_headline
// and the editor's own Org commands, the drawer / property / clock line
// matchers, and the subtree and property queries over a buffer's lines.
// Each is a port of the Lua pattern the builtin Org modules used before
// (kept as written there, including its corner cases).
//
// OrgHeadlineParse is shared with C++ (pattern 2): C++ sees the strings as
// std::string-shaped fields and gets value semantics.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "org_doc.h"

#ifdef __cplusplus
#include <cstring>
#include <utility>

#include "base/cxx_fields.h"
#define MEP_EDITOR_ORG_FIELD(cxx, c) cxx
#else
#define MEP_EDITOR_ORG_FIELD(cxx, c) c
#endif

// Which of the two the block settings popup (Mode::OrgBlockSettings) is
// editing. Everything except "where a committed value goes" is identical
// between them, which is why one mode, one renderer and one input handler
// serve both.
#ifdef __cplusplus
enum class SettingsPanelSource : int {
#define MEP_SETTINGS_SOURCE(cxx, c) cxx,
#else
typedef enum EditorSettingsSource {
#define MEP_SETTINGS_SOURCE(cxx, c) EDITOR_SETTINGS_##c,
#endif
    // Header arguments of an org block: a committed value is written into
    // the buffer, and the rows are re-read from the block afterwards.
    MEP_SETTINGS_SOURCE(OrgBlock, ORG_BLOCK)
    MEP_SETTINGS_SOURCE(MepmlBlock, MEPML_BLOCK)
    // mep's own preferences: a committed value goes to a Lua callback,
    // which applies it and persists it. The rows are owned by whoever
    // opened the panel and are never re-derived from a buffer.
    MEP_SETTINGS_SOURCE(MepSettings, MEP_SETTINGS)
#ifdef __cplusplus
};
typedef SettingsPanelSource EditorSettingsSource;
#else
} EditorSettingsSource;
#endif
#undef MEP_SETTINGS_SOURCE

// One row of the block settings popup (Mode::OrgBlockSettings; C++'s
// OrgBlockSettingRow, editor_types.h, converted per call): an option's spec (org_doc.h -- what it is and what input it takes) paired
// with what this block currently has for it, and the buffer row that
// value lives on. `row` is the `#+HEADER:` line an argument was written
// on when it came from one, so editing it writes it back where the user
// put it instead of shadowing it from the `#+begin_` line.
typedef struct EditorSettingRow {
    OrgDocHeaderArgSpec spec;
    // The value as written on the block, "" when the block doesn't set
    // this option at all. For a switch row: "yes" or "".
    MEP_EDITOR_ORG_FIELD(mep_cxx::StrField, Str) value;
    // Where `value` was written, or -1 when the option is unset -- a new
    // value then goes on the block's own `#+begin_` line.
    int row;
} EditorSettingRow;
typedef ARRAY(EditorSettingRow) EditorSettingRowList;

// One line read as an Org headline (mep_org_parse_headline's fields).
typedef struct OrgHeadlineParse {
#ifdef __cplusplus
    OrgHeadlineParse();
    ~OrgHeadlineParse();
    OrgHeadlineParse(const OrgHeadlineParse &other);
    OrgHeadlineParse &operator=(const OrgHeadlineParse &other);
    OrgHeadlineParse(OrgHeadlineParse &&other) noexcept;
    OrgHeadlineParse &operator=(OrgHeadlineParse &&other) noexcept;
#endif
    bool is_headline;
    int level;
    MEP_EDITOR_ORG_FIELD(mep_cxx::StrField, Str) todo;  // empty if has_todo is false
    bool has_todo;
    MEP_EDITOR_ORG_FIELD(mep_cxx::StrField, Str) priority;  // single letter, empty if has_priority is false
    bool has_priority;
    MEP_EDITOR_ORG_FIELD(mep_cxx::StrField, Str) title;
    MEP_EDITOR_ORG_FIELD(mep_cxx::StrField, Str) tags;  // colon-joined, e.g. "work:urgent"; empty if has_tags is false
    bool has_tags;
} OrgHeadlineParse;

#undef MEP_EDITOR_ORG_FIELD

#ifdef __cplusplus
extern "C" {
#endif

void org_headline_parse_init(OrgHeadlineParse *h);
void org_headline_parse_free(OrgHeadlineParse *h);
void org_headline_parse_copy(OrgHeadlineParse *dst, const OrgHeadlineParse *src);
void org_headline_parse_move(OrgHeadlineParse *dst, OrgHeadlineParse *src);

// `stars`, whitespace, then an optional TODO keyword (one of `keywords`,
// followed by a space), an optional `[#A]` priority, the title and a
// trailing `:tag:tag:` block. Replaces *out (is_headline false for any
// other line).
void editor_org_parse_headline(StrView line, const StrView *keywords, size_t n_keywords, OrgHeadlineParse *out);
// Whether `rest` ends (modulo trailing whitespace) with a `:tags:` block:
// `tags` is what is between its outer colons, `start` where it begins.
bool editor_org_extract_tags(StrView rest, StrView *tags, size_t *start);

// A drawer line that is only `:LOGBOOK:` / `:PROPERTIES:` / `:END:` (modulo
// surrounding whitespace).
bool editor_org_is_logbook_open_line(StrView line);
bool editor_org_is_properties_open_line(StrView line);
bool editor_org_is_drawer_end_line(StrView line);
// `^%s*:([%w_]+):%s*(.*)$`: a `:KEY: value` drawer line.
bool editor_org_match_property_line(StrView line, StrView *key, StrView *value);
// `^%s*:([%w_]+):`: the key a drawer line starts with.
bool editor_org_match_drawer_key_prefix(StrView line, StrView *key);
// ASCII case-insensitive equality.
bool editor_org_equals_ignore_case(StrView a, StrView b);
// `(%d%d%d%d)-(%d%d)-(%d%d) %a+ (%d%d):(%d%d)`, unanchored. As the Lua
// port did, the fields of a partial match may be written before it fails.
bool editor_org_parse_clock_timestamp(StrView s, int *y, int *mo, int *d, int *hh, int *mm);
// `=>%s*(%d+):(%d%d)%s*$`: a closed CLOCK line's duration, in minutes.
// False as well when the hours do not fit an int.
bool editor_org_match_clock_duration(StrView line, int *total_minutes);

// The 1-based row of the headline at or above 1-based `row`, or 0.
int editor_org_current_headline_row(const StrView *lines, size_t n, int row, const StrView *keywords, size_t n_keywords);
// The 1-based row after the subtree of the headline on 1-based `row`
// (the next headline at its level or above), or n + 1.
int editor_org_subtree_end(const StrView *lines, size_t n, int row, const StrView *keywords, size_t n_keywords);
// A property of the headline on 1-based `row` (false for row <= 0), from
// its `:PROPERTIES:` drawer; the key matches ASCII case-insensitively.
// *value borrows from `lines`.
bool editor_org_property_get(const StrView *lines, size_t n, int row, StrView key, const StrView *keywords,
                             size_t n_keywords, StrView *value);

// --- Small line matchers (each borrows its results from its input) ---

// `*` matches any run (no other wildcard), the whole of `name`.
bool editor_org_matches_glob(StrView name, StrView glob);
// `tag` (first occurrence), blanks, then `<...>` with something inside.
bool editor_org_match_planning_tag(StrView line, StrView tag, StrView *inside);
bool editor_org_has_org_extension(StrView name);
// `#+TITLE:` (any case) at the start of the line: the rest after blanks.
bool editor_org_match_title_keyword(StrView line, StrView *title);
// `:ID:` (after blanks), blanks, then the id up to the next blank.
bool editor_org_match_id_property(StrView line, StrView *id);
// Each `[[id:` followed by letters, digits and `-`: the id. Appended.
void editor_org_extract_id_link_targets(StrView line, StrList *out);
// A png/jpg/jpeg/bmp/gif/svg path (extension any case).
bool editor_org_is_image_extension(StrView path);
// A link's inside `target][desc`: the target and, when there is one, the
// description (*has_desc). The whole inside is the target otherwise.
void editor_org_split_link_target_desc(StrView inner, StrView *target, bool *has_desc, StrView *desc);
// `count` ASCII digits at `pos`.
bool editor_org_is_digit_run(StrView s, size_t pos, int count);
// A timestamp body's text after `YYYY-MM-DD`, its blanks and its weekday
// ("" for a body shorter than the date: the C++ substr threw there).
StrView editor_org_timestamp_rest(StrView body);

// --- Shared line helpers -----------------------------------------------------------------

// ^\s*#\+KEYWORD\a (case-insensitive; `keyword` lowercase, e.g. "begin_").
bool editor_org_matches_block_marker(StrView line, const char *keyword);
// `#+BEGIN_SRC` / `#+END_SRC` (any case, after blanks).
bool editor_org_is_src_block_open(StrView line);
bool editor_org_is_src_close(StrView line);
// Leading and trailing whitespace off.
StrView editor_org_trim(StrView s);
// The local time as `YYYY-MM-DD Day HH:MM` / `YYYY-MM-DD Day`.
void editor_org_format_timestamp_now(Str *out);
void editor_org_format_date_now(Str *out);

// --- Babel src blocks ---------------------------------------------------------------------

// A `#+BEGIN_SRC [lang] [args]` line: the language (none when the first
// token is a `:` argument) and the rest. Both borrow from `header`.
void editor_org_parse_src_header(StrView header, bool *has_lang, StrView *lang, StrView *args);
// Each `:var name=value` (a quoted value unescaped), as a std::map: sorted
// by name, later wins. Replaces both lists.
void editor_org_parse_vars(StrView args, StrList *names, StrList *values);
// The words of the first `:results` value, sorted and unique. Replaces `modes`.
void editor_org_parse_results(StrView args, StrList *modes);
bool editor_org_babel_should_wrap_main(StrView lang_key, StrView args);
// A number as written, anything else as a double-quoted, escaped string.
void editor_org_babel_format_literal(StrView raw, Str *out);
// The header-argument layers a block on 1-based `start_row` inherits,
// least significant first (`#+PROPERTY: header-args`, `header-args:<lang>`,
// then the affiliated `#+HEADER:` lines). Appended to `out`.
void editor_org_header_arg_layers(const StrView *lines, size_t n, int start_row, StrView lang, StrList *out);
// The block's affiliated `#+NAME:` ("" when none). Borrows from `lines`.
StrView editor_org_affiliated_name(const StrView *lines, size_t n, int start_row);

// The src block around 1-based `row` (OrgSrcBlock).
typedef struct EditorOrgSrcBlock {
    bool found;
    int start_row, end_row;
    bool has_lang;
    Str lang;  // lowercased
    StrList var_names, var_values;  // sorted by name
    bool has_tangle, has_cache, has_file;
    Str tangle, cache, file;
    StrList results_modes;  // sorted, unique
    Str args_str, own_args_str, begin_line, name, body;
} EditorOrgSrcBlock;
void editor_org_src_block_init(EditorOrgSrcBlock *b);
void editor_org_src_block_free(EditorOrgSrcBlock *b);
void editor_org_src_block_at(const StrView *lines, size_t n, int row, EditorOrgSrcBlock *out);

// --- Buffer commands ----------------------------------------------------------------------

// What the Org commands need from the editor (the current pane's buffer).
// Rows and columns are as the Lua API's: 0-based unless said otherwise.
typedef struct EditorOrgEditHost {
    void *ctx;
    // The buffer's lines; re-read after every edit.
    const StrList *(*lines)(void *ctx);
    // Replaces 0-based lines [start, end) with `with` (ReplaceLinesForLua).
    void (*replace_lines)(void *ctx, int start, int end, const StrList *with);
    void (*set_line)(void *ctx, int row, StrView text);
    void (*get_cursor)(void *ctx, int *row, int *col);
    void (*set_cursor)(void *ctx, int row, int col);
    void (*notify)(void *ctx, StrView text, bool warn);
} EditorOrgEditHost;

// The headline row for a command: `row` when positive, else the one at or
// above the cursor (0 when none).
int editor_org_headline_row_or_cursor(const EditorOrgEditHost *host, int row, const StrView *kws, size_t nk);
void editor_org_clock_in(const EditorOrgEditHost *host, const StrView *kws, size_t nk);
void editor_org_clock_out(const EditorOrgEditHost *host);
// The `=> H:MM` minutes on 1-based rows [a, b] (saturating at INT_MAX).
int editor_org_clock_minutes_in_range(const StrView *lines, size_t n, int a, int b);
// "<indent><title>  H:MM" per headline with clocked time. Appended.
void editor_org_clock_table_items(const StrView *lines, size_t n, const StrView *kws, size_t nk, StrList *out);
void editor_org_property_set(const EditorOrgEditHost *host, int row, StrView key, StrView value, const StrView *kws,
                             size_t nk);
void editor_org_property_remove(const EditorOrgEditHost *host, int row, StrView key, const StrView *kws, size_t nk);
void editor_org_drill_grade(const EditorOrgEditHost *host, int row, int quality, const StrView *kws, size_t nk);

// A document's directory from its buffer filename and absolute path.
void editor_org_document_dir(StrView filename, StrView abs_path, Str *out);
// `dir/stem` (".org" off the file name, "untitled" when none).
void editor_org_document_base(StrView filename, StrView dir, Str *out);
// An absolute, `~`, or document-relative path.
void editor_org_resolve_path(StrView path, StrView dir, Str *out);
// Calls `set_row(ctx, 0-based row, resolved path)` for each image link
// (Org `[[file:x.png]]`, or a Markdown `![alt](x.png)` line) whose file exists.
void editor_org_image_scan(const StrView *lines, size_t n, bool markdown, StrView dir,
                           void (*set_row)(void *ctx, int row, StrView path), void *ctx);

typedef ARRAY(bool) EditorOrgBoolArray;
// Lists a directory's entry names and whether each is a directory.
typedef void (*EditorOrgListDirFn)(void *ctx, StrView dir, StrList *names, EditorOrgBoolArray *is_dir);
// Appends one entry to a listing (for C++ listers).
void editor_org_dir_entry_add(StrList *names, EditorOrgBoolArray *is_dir, StrView name, bool dir);
// A `dir/pat*tern` glob's files (the pattern itself when it has no `*`
// in its last component). Appended.
void editor_org_agenda_expand_glob(StrView pattern, EditorOrgListDirFn list, void *ctx, StrList *out);

typedef struct EditorOrgAgendaEntry {
    int line;  // 1-based
    OrgHeadlineParse h;
    bool has_scheduled, has_deadline;
    StrView scheduled, deadline;  // borrowed from the lines
} EditorOrgAgendaEntry;
typedef ARRAY(EditorOrgAgendaEntry) EditorOrgAgendaEntryArray;
void editor_org_agenda_entries_free(EditorOrgAgendaEntryArray *a);
void editor_org_agenda_scan_lines(const StrView *lines, size_t n, const StrView *kws, size_t nk,
                                  EditorOrgAgendaEntryArray *out);
void editor_org_expand_capture_template(StrView tmpl, StrView filename, Str *out);
int editor_org_refile_move(const EditorOrgEditHost *host, int target_row, const StrView *kws, size_t nk);

// The buffer's LaTeX fragments; for an Rmd (`rmd`) its prose only, with
// fragments around inline code left out.
void editor_org_latex_scan(const StrView *lines, size_t n, bool rmd, OrgDocLatexFragments *out);

typedef struct EditorOrgBibEntry {
    Str type, key;
    StrList field_names, field_values;  // sorted by name
    size_t file_index;
} EditorOrgBibEntry;
typedef ARRAY(EditorOrgBibEntry) EditorOrgBibEntryArray;
void editor_org_bib_entries_free(EditorOrgBibEntryArray *a);
void editor_org_bib_parse_files(const StrView *texts, size_t n, bool first_crossref, EditorOrgBibEntryArray *out);
typedef struct EditorOrgCiteSpan {
    int col_start, col_end;  // 1-based, inclusive
    StrList keys;
} EditorOrgCiteSpan;
typedef ARRAY(EditorOrgCiteSpan) EditorOrgCiteSpanArray;
void editor_org_cite_spans_free(EditorOrgCiteSpanArray *a);
void editor_org_bib_cite_spans(StrView line, EditorOrgCiteSpanArray *out);
// The keys of the citation under the cursor. Appended.
void editor_org_bib_cite_at_cursor(const EditorOrgEditHost *host, StrList *out);

void editor_org_roam_files_in(const StrView *dirs, size_t n, EditorOrgListDirFn list, void *ctx, StrList *out);
bool editor_org_roam_title_of(const StrView *lines, size_t n, const StrView *kws, size_t nk, StrView *title);
void editor_org_roam_ensure_id(const EditorOrgEditHost *host, Str *out);
void editor_org_roam_find_backlink_lines(const StrView *lines, size_t n, StrView target_id, OrgIntArray *out);
typedef struct EditorOrgRoamIndex {
    bool has_id, has_title;
    StrView id, title;  // borrowed
    StrList links;
} EditorOrgRoamIndex;
void editor_org_roam_parse_file_index(const StrView *lines, size_t n, const StrView *kws, size_t nk,
                                      EditorOrgRoamIndex *out);

// A `|`-table row: a separator, or its trimmed cells (borrowed).
typedef struct EditorOrgTableRow {
    bool is_row, is_sep;
    ARRAY(StrView) cells;
} EditorOrgTableRow;
void editor_org_table_row_parse(StrView line, EditorOrgTableRow *out);
void editor_org_table_row_free(EditorOrgTableRow *r);
void editor_org_table_align(const EditorOrgEditHost *host);

typedef struct EditorOrgLinkAt {
    bool found, has_desc;
    StrView target, desc;  // borrowed from the host's lines
} EditorOrgLinkAt;
void editor_org_link_at_cursor(const EditorOrgEditHost *host, EditorOrgLinkAt *out);
typedef struct EditorOrgTimestampAt {
    bool found, active;
    int col_start, col_end;  // 1-based, inclusive
    StrView body;
} EditorOrgTimestampAt;
void editor_org_timestamp_at(StrView line, int col, EditorOrgTimestampAt *out);
void editor_org_timestamp_insert(const EditorOrgEditHost *host, bool active);
void editor_org_timestamp_shift(const EditorOrgEditHost *host, int delta_days);
void editor_org_footnote_jump(const EditorOrgEditHost *host);
void editor_org_set_planning(const EditorOrgEditHost *host, StrView kind, const StrView *kws, size_t nk);

// --- The block settings popup (Mode::OrgBlockSettings) ---------------------
// Its state is EditorState's org_settings_* / settings_* members; what it
// needs of the rest of the editor comes through this host.
struct EditorState;
struct BufferCore;
struct OrgBlockCard;
typedef struct EditorOrgSettingsHost {
    // Buffer `id`, or NULL past the end.
    struct BufferCore *(*buffer)(struct EditorState *ed, int id);
    // The block card of buffer `buffer_id` whose `#+begin_` line is `begin_row`, or NULL.
    const struct OrgBlockCard *(*find_card)(struct EditorState *ed, int buffer_id, int begin_row);
    void (*notify)(struct EditorState *ed, StrView text, bool warn);
    void (*restore_from_overlay)(struct EditorState *ed);
    void (*push_undo)(struct EditorState *ed, int buffer_id);
    // The Settings panel's on_change(key, value, commit) Lua callback, and its release.
    void (*lua_change)(struct EditorState *ed, int ref, StrView key, StrView value, bool commit);
    void (*lua_unref)(struct EditorState *ed, int ref);
    // The mepml block settings (editor_mepml.cpp).
    void (*begin_mepml)(struct EditorState *ed, int fence_row);
    void (*mepml_reload)(struct EditorState *ed);
    void (*mepml_apply)(struct EditorState *ed, int index, StrView value);
} EditorOrgSettingsHost;

void editor_setting_row_init(EditorSettingRow *row);
void editor_setting_row_free(EditorSettingRow *row);
// A deep copy of `src` into `dst` (initialised here).
void editor_setting_row_copy(EditorSettingRow *dst, const EditorSettingRow *src);
void editor_setting_rows_clear(EditorSettingRowList *rows);
void editor_setting_rows_free(EditorSettingRowList *rows);
// Appends an initialised row and returns it.
EditorSettingRow *editor_setting_rows_push(EditorSettingRowList *rows);
// Frees the popup's state (EditorState's destructor).
void editor_org_settings_free(struct EditorState *ed);

// Opens the popup on the block whose `#+begin_` line is `begin_row` of the
// current buffer (a mepml buffer's code block: begin_mepml).
void editor_org_settings_begin(struct EditorState *ed, const EditorOrgSettingsHost *host, int buffer_id, bool mepml,
                               int begin_row);
// Re-reads the rows from the block (closing the popup when it is gone).
void editor_org_settings_reload(struct EditorState *ed, const EditorOrgSettingsHost *host);
// Commits `value` for row `index`: into the block (one undo entry), or to the
// Settings panel's callback.
void editor_org_settings_apply(struct EditorState *ed, const EditorOrgSettingsHost *host, int index, StrView value);
// The Settings panel: tries `value` out (live_preview) without committing it.
void editor_org_settings_preview(struct EditorState *ed, const EditorOrgSettingsHost *host, int index, StrView value);
// The focused row's choices the list filter matches (value or label), in
// order. Replaces *out.
void editor_org_settings_list_matches(const struct EditorState *ed, OrgIntArray *out);
void editor_org_settings_list_open_at_focus(struct EditorState *ed);
void editor_org_settings_list_close(struct EditorState *ed, const EditorOrgSettingsHost *host, bool commit);
void editor_org_settings_list_step(struct EditorState *ed, const EditorOrgSettingsHost *host, int direction);
void editor_org_settings_list_clamp_to_filter(struct EditorState *ed, const EditorOrgSettingsHost *host);
void editor_org_settings_list_choose(struct EditorState *ed, const EditorOrgSettingsHost *host, int choice_index);
void editor_org_settings_select(struct EditorState *ed, const EditorOrgSettingsHost *host, int index, bool begin_edit);
void editor_org_settings_commit_edit(struct EditorState *ed, const EditorOrgSettingsHost *host);
// Ends a Settings panel session (releasing its callback) and clears the list state.
void editor_org_settings_end_panel_session(struct EditorState *ed, const EditorOrgSettingsHost *host);
// Opens the popup as mep's Settings panel on `rows` (taken; emptied here),
// with `on_change_ref` its callback (released when the panel has no rows).
void editor_org_settings_begin_panel(struct EditorState *ed, const EditorOrgSettingsHost *host,
                                     EditorSettingRowList *rows, StrView title, int on_change_ref);
void editor_org_settings_close(struct EditorState *ed, const EditorOrgSettingsHost *host);

#ifdef __cplusplus
}


inline OrgHeadlineParse::OrgHeadlineParse() { org_headline_parse_init(this); }
inline OrgHeadlineParse::~OrgHeadlineParse() { org_headline_parse_free(this); }
inline OrgHeadlineParse::OrgHeadlineParse(const OrgHeadlineParse &other) : OrgHeadlineParse() {
    org_headline_parse_copy(this, &other);
}
inline OrgHeadlineParse &OrgHeadlineParse::operator=(const OrgHeadlineParse &other) {
    org_headline_parse_copy(this, &other);
    return *this;
}
inline OrgHeadlineParse::OrgHeadlineParse(OrgHeadlineParse &&other) noexcept : OrgHeadlineParse() {
    org_headline_parse_move(this, &other);
}
inline OrgHeadlineParse &OrgHeadlineParse::operator=(OrgHeadlineParse &&other) noexcept {
    org_headline_parse_move(this, &other);
    return *this;
}
#endif

#endif
