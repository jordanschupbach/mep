#ifndef MEP_PURE_C_EDITOR_TYPES_H
#define MEP_PURE_C_EDITOR_TYPES_H

// Pure-C replacement of src/editor_types.h for the .c files in src/pure_c/
// (plans/PURE_C_SPRINT_PLAN.md S3). Its C++ structs are C types in
// editor_core_types.h (pulled in by editor_state.h);
// this header adds the C-capable headers the C++ one includes and C
// prototypes of its free functions. Each prototype is preceded by the C++
// declaration and, in brackets, where the C++ body lives; the translator of
// that file defines the C function. Free functions keep their C++ names.
// Mapping rules are editor_api.h's (std::string param -> StrView, returned
// std::string -> Str the caller frees, std::vector<std::string> -> StrList,
// std::map<std::string, std::string> -> EdStrPairList sorted by `first`,
// std::set<std::string> -> StrList sorted and unique).

#ifdef __cplusplus
#error "pure_c/editor_types.h is C only"
#endif

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "editor_state.h"
#include "editor_imgedit.h"
#include "editor_layout_state.h"
#include "editor_sidebar.h"
#include "editor_picker.h"
#include "editor_register.h"
#include "editor_mepml.h"
#include "editor_org_cards.h"
#include "editor_org.h"
#include "folds.h"
#include "gfx/types.h"
#include "json.h"
#include "lua_env.h"
#include "mepml_doc.h"
#include "mepml_style.h"
#include "model3d_doc.h"
#include "org_doc.h"
#include "editor_model3d.h"
#include "text_diff.h"
#include "workspace_git.h"

// constexpr int kHoverFocusVisibleRows = EDITOR_HOVER_FOCUS_VISIBLE_ROWS;
#define kHoverFocusVisibleRows EDITOR_HOVER_FOCUS_VISIBLE_ROWS

// const char *ModeName(Mode m, bool replace_mode = false, bool settings_panel = false)  [src/editor.cpp:8434]
//   defaults: replace_mode = false, settings_panel = false
const char *ModeName(EditorMode m, bool replace_mode, bool settings_panel);
// ThemeColor ParticipantColor(const std::string &id)  [src/editor.cpp:8491]
ThemeColor ParticipantColor(StrView id);
// int FuzzyScore(const std::string &str, const std::string &query, std::vector<int> *positions = nullptr)  [src/editor.cpp:7508]
//   defaults: positions = NULL
int FuzzyScore(StrView str, StrView query, EdIntList *positions);
// std::string IconForFilename(const std::string &name)  [src/editor.cpp:7407]
Str IconForFilename(StrView name);
// std::string HlGroupForFilename(const std::string &name)  [src/editor.cpp:7457]
Str HlGroupForFilename(StrView name);
// std::string Utf8FromCodepoint(int cp)  [src/editor.cpp:7387]
Str Utf8FromCodepoint(int cp);
// DiskStamp StatDiskStamp(const std::string &path)  [src/editor.cpp:398]
DiskStamp StatDiskStamp(StrView path);
// std::vector<VisibleSplitChild> VisibleSplitChildren(const SplitNode *node)  [src/editor.cpp:4591]
VisibleSplitChildrenList VisibleSplitChildren(const SplitNode *node);
// std::string LspFiletype(const std::string &fname)  [src/editor.cpp:484]
Str LspFiletype(StrView fname);
// bool IsMarkdownFiletype(const std::string &ft)  [src/editor_mepml.cpp:134]
bool IsMarkdownFiletype(StrView ft);
// int MdHeadingLevel(const std::string &line)  [src/editor_mepml.cpp:136]
int MdHeadingLevel(StrView line);
// int MdHeadingMarkupLen(const std::string &line)  [src/editor_mepml.cpp:138]
int MdHeadingMarkupLen(StrView line);
// bool MdFenceOpenLine(const std::string &line, std::string *fence, std::string *info)  [src/editor.cpp:11981]
bool MdFenceOpenLine(StrView line, Str *fence, Str *info);
// bool MdFenceCloseLine(const std::string &line, const std::string &fence)  [src/editor.cpp:12045]
bool MdFenceCloseLine(StrView line, StrView fence);
// std::string MdFenceLang(const std::string &info)  [src/editor.cpp:11979]
Str MdFenceLang(StrView info);
// std::string DocStyleHl(const mepml::style::Color &c)  [src/editor_mepml.cpp:114]
Str DocStyleHl(const MepmlColor *c);
// std::string LspAbspath(const std::string &fname)  [src/editor.cpp:490]
Str LspAbspath(StrView fname);
// std::string OrgRoamSlugify(const std::string &title)  [src/editor.cpp:515]
Str OrgRoamSlugify(StrView title);
// std::string OrgExportHeading(const std::string &format, int level, const std::string &title)  [src/editor.cpp:535]
Str OrgExportHeading(StrView format, int level, StrView title);
// std::string OrgHtmlEscape(const std::string &s)  [src/editor.cpp:548]
Str OrgHtmlEscape(StrView s);
// int OrgSubtreeEndLines(const std::vector<std::string> &lines, int row, const std::vector<std::string> &todo_keywords)  [src/editor.cpp:565]
int OrgSubtreeEndLines(const StrList *lines, int row, const StrList *todo_keywords);
// std::map<std::string, std::string> OrgCollectMacros(const std::vector<std::string> &lines)  [src/editor.cpp:608]
//   returns: name -> expansion, sorted by name (std::map order), unique names
EdStrPairList OrgCollectMacros(const StrList *lines);
// std::string OrgExpandMacroLine(const std::string &line, const std::map<std::string, std::string> &macros)  [src/editor.cpp:664]
Str OrgExpandMacroLine(StrView line, const EdStrPairList *macros);
// bool OrgBabelShouldWrapMain(const std::string &lang_key, const std::string &args_str)  [src/editor.cpp:741]
bool OrgBabelShouldWrapMain(StrView lang_key, StrView args_str);
// std::string OrgBabelFormatLiteral(const std::string &raw)  [src/editor.cpp:745]
Str OrgBabelFormatLiteral(StrView raw);
// std::map<std::string, std::string> OrgParseVars(const std::string &args_str)  [src/editor.cpp:768]
//   returns: sorted by name (std::map order), unique names
EdStrPairList OrgParseVars(StrView args_str);
// std::set<std::string> OrgParseResults(const std::string &args_str)  [src/editor.cpp:774]
//   returns: sorted, unique (std::set order)
StrList OrgParseResults(StrView args_str);
// inline OrgBlockPlayInput OrgBlockPlayInputOf(const OrgBlockCard &card)  [src/editor_types.h:1031 (inline)]
//   returns OrgBlockPlayInput's C twin; its views borrow from `card`.
OrgDocBlockPlayInput OrgBlockPlayInputOf(const OrgBlockCard *card);
// std::vector<std::string> LspDiagWrap(const std::string &text, int width)  [src/editor.cpp:945]
StrList LspDiagWrap(StrView text, int width);
// OrgHeadlineParse ParseOrgHeadline(const std::string &line, const std::vector<std::string> &todo_keywords)  [src/editor.cpp:1017]
OrgHeadlineParse ParseOrgHeadline(StrView line, const StrList *todo_keywords);
// using mep::diff::MyersDiffHunks -- text_diff.h's C API (text_diff_*) is what C calls.

#endif
