#ifndef MEP_PURE_C_EDITOR_HELPERS_H
#define MEP_PURE_C_EDITOR_HELPERS_H

// Pure-C core: the free helper functions of src/editor.cpp shared between
// the translated slices, as `edh_<snake_name>` (plans/pure_c_translation_brief.md).
// APPEND-ONLY while the translation agents work: each entry says which C++
// function it translates and where.

#include "editor.h"

// std::string LuaQuote(const std::string &text)  [src/editor.cpp:3468] (slice E3, editor_impl_3.c)
//   A Lua long-bracket string literal for `text`.
Str edh_lua_quote(StrView text);
// std::string BasenameOrPath(const std::string &root)  [src/editor.cpp:3747] (slice E3, editor_impl_3.c)
//   std::filesystem::path(root).filename(), or `root` itself when that is empty.
Str edh_basename_or_path(StrView root);
// std::string RelativeToRoot(const std::string &filename, const std::string &root)  [src/editor.cpp:3877] (slice E3, editor_impl_3.c)
Str edh_relative_to_root(StrView filename, StrView root);

// bool CommandTakesFileArg(const std::string &name)  [src/editor.cpp:8561] (declared by slice E6 as a caller; owner: the slice holding 8561)
bool edh_command_takes_file_arg(StrView name);
// std::string ExpandCmdlineTilde(const std::string &path)  [src/editor.cpp:8574] (declared by slice E6 as a caller; owner: the slice holding 8574)
Str edh_expand_cmdline_tilde(StrView path);
// std::string NormalizedAbsolutePath(const std::string &path)  [src/editor.cpp:10851] (slice E6, editor_impl_6.c)
//   Absolute ('/'-separated), lexically normalized; `path` unchanged when the cwd is unreadable.
Str edh_normalized_absolute_path(StrView path);
// std::optional<std::string> PathSuffixUnder(const std::string &candidate, const std::string &root)  [src/editor.cpp:10904] (slice E6, editor_impl_6.c)
//   True when `candidate` is `root` or below it; *out (if non-NULL, replaced) gets "" or "/rest".
bool edh_path_suffix_under(StrView candidate, StrView root, Str *out);

// std::pair<int, size_t> DecodeInsertedCodepoint(std::string_view text, size_t offset)  [src/editor.cpp:5380] (declared by slice E8 as a caller; owner: the slice holding 5380)
//   Returns .first (the codepoint, -1 when malformed); *length gets .second.
int edh_decode_inserted_codepoint(StrView text, size_t offset, size_t *length);
// std::string MdTableCellDisplayText(const std::string &cell, bool conceal, std::vector<OrgTableCellLink> *links,
//                                    const std::map<std::string, OrgCellEmphasisStyle> *styles)  [src/editor.cpp:11988] (declared by slice E8 as a caller; owner: the slice holding 11988)
//   links: replaced (NULL: not wanted). The styles map is two parallel arrays,
//   style_names[i] -> styles[i] (style_count entries; style_names NULL = no map).
Str edh_md_table_cell_display_text(StrView cell, bool conceal, OrgDocTableCellLinkArray *links, const StrView *style_names,
                                   const OrgDocCellEmphasisStyle *styles, size_t style_count);

// std::string ProcessCwd()  [src/editor.cpp:504] (slice E1)
//   The process's current working directory, or "" when it can't be read.
Str edh_process_cwd(void);

// --- slice E1 (editor_impl_1.c; src/editor.cpp:1-1749) ---
// std::string ProcessCwd()  [src/editor.cpp:504] (slice E1, editor_impl_1.c)
//   The process's current working directory, or "" when it can't be read
//   (and always under wasm, which has no meaningful one).
Str edh_process_cwd(void);
// bool MatchesOrgBlockMarker(const std::string &line, const char *keyword)  [src/editor.cpp:1083] (slice E1, editor_impl_1.c)
bool edh_matches_org_block_marker(StrView line, const char *keyword);
// struct OrgTableRow {is_row, is_sep, std::vector<std::string> cells}  [src/editor.cpp:1129] (slice E1)
//   cells are owned copies; free with edh_org_table_row_free.
typedef struct EdhOrgTableRow {
    bool is_row;
    bool is_sep;
    StrList cells;
} EdhOrgTableRow;
void edh_org_table_row_free(EdhOrgTableRow *row);
// OrgTableRow ParseOrgTableRowImpl(const std::string &line)  [src/editor.cpp:1135] (slice E1, editor_impl_1.c)
//   returns: caller owns (edh_org_table_row_free)
EdhOrgTableRow edh_parse_org_table_row_impl(StrView line);
// int OrgTableCellWidth(const std::string &cell)  [src/editor.cpp:1147] (slice E1, editor_impl_1.c)
int edh_org_table_cell_width(StrView cell);
// std::vector<OrgTableWrapPos> OrgTableCursorRowLayout(const std::string &line, const std::vector<int> &widths, int indent,
//     mep_cxx::ListField<OrgTableWrapLine> *lines)  [src/editor.cpp:1151] (slice E1, editor_impl_1.c)
//   *lines is replaced (freed first) with the layout; returns the caret map (caller owns, array_free).
OrgDocTableWrapPosList edh_org_table_cursor_row_layout(StrView line, const EdIntList *widths, int indent,
                                                       OrgDocTableWrapLineArray *lines);
// template <class Callback> void ReplaceEditorCallback(Callback &slot, Callback next = {})  [src/editor.cpp:1254] (slice E1, editor_impl_1.c)
//   One function per callback type: `*slot = next`, then the previous
//   value's ctx_free(ctx). Pass a zeroed struct for C++'s `next = {}`.
//   ScopedEditorCallback (an RAII guard: release on scope exit unless
//   Release()d) has no C type: call edh_replace_*_callback(&local, (T){0})
//   at each exit where the guard was still armed. FreeEditorCallbackBox
//   (deletes a boxed std::function) has no C counterpart: C closures carry
//   their own ctx_free.
void edh_replace_prompt_callback(EditorPromptCallback *slot, EditorPromptCallback next);
void edh_replace_confirm_callback(EditorConfirmCallback *slot, EditorConfirmCallback next);
void edh_replace_html_measure_callback(EditorHtmlMeasureCallback *slot, EditorHtmlMeasureCallback next);
#if defined(__EMSCRIPTEN__)
// The wasm launcher bridges (EM_JS, src/editor.cpp:149-389; defined in
// editor_impl_1.c). Each returned char * is malloc'd; the caller frees it.
#include <emscripten/em_js.h>
char *mep_js_read_file(const char *path_ptr) EM_IMPORT(mep_js_read_file);
char *mep_js_read_file_binary(const char *path_ptr) EM_IMPORT(mep_js_read_file_binary);
char *mep_js_write_file(const char *path_ptr, const char *content_ptr) EM_IMPORT(mep_js_write_file);
char *mep_js_list_dir(const char *path_ptr) EM_IMPORT(mep_js_list_dir);
char *mep_js_project_list(void) EM_IMPORT(mep_js_project_list);
char *mep_js_project_mutate(const char *action_ptr, const char *path_ptr) EM_IMPORT(mep_js_project_mutate);
void mep_js_clipboard_write(const char *text_ptr) EM_IMPORT(mep_js_clipboard_write);
char *mep_js_clipboard_read(void) EM_IMPORT(mep_js_clipboard_read);
#endif

// --- slice E4 (editor_impl_4.c; src/editor.cpp:5224-7505) ---
// int Utf8CodepointLen(const std::string &line, size_t i)  [src/editor.cpp:5528] (slice E4, editor_impl_4.c)
//   UTF-8 byte length of the codepoint starting at line[i] (1 for ASCII or an invalid lead byte).
int edh_utf8_codepoint_len(StrView line, size_t i);
// (DecodeInsertedCodepoint [src/editor.cpp:5380], declared above, is defined in editor_impl_4.c.)

// --- slice E5 (editor_impl_5.c; src/editor.cpp:7506-9757) ---
// (CommandTakesFileArg [8561] and ExpandCmdlineTilde [8574], declared above, are defined in editor_impl_5.c.)
// std::string ToLowerAscii(std::string_view s)  [src/editor.cpp:8829] (slice E5, editor_impl_5.c)
//   ASCII-only lowercase copy of `s`.
Str edh_to_lower_ascii(StrView s);

#endif
