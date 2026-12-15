#ifndef MEP_PURE_C_EDITOR_INTERNAL_H
#define MEP_PURE_C_EDITOR_INTERNAL_H

// Pure-C replacement of src/editor_internal.h (`namespace editor_internal`,
// helpers shared by the editor*.cpp files) for the .c files in src/pure_c/
// (plans/PURE_C_SPRINT_PLAN.md S3). Each helper is `ed_internal_<snake>`,
// preceded by its C++ declaration and where its body lives. Most were
// `static inline` in the C++ header; their C bodies go in one .c file
// (pure_c/editor_internal.c, written by whoever translates the first
// caller) rather than inline here. The constants are macros.

#ifdef __cplusplus
#error "pure_c/editor_internal.h is C only"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "base/str.h"
#include "editor_buffer_core.h"
#include "editor_org_cards.h"
#include "platform_compat.h"

// bool IsLispFiletype(const std::string &ft)  [src/editor.cpp:437]
bool ed_internal_is_lisp_filetype(StrView ft);
// std::string LispNewlineIndent(const BufferLineField &lines, int row, std::string_view head)  [src/editor.cpp:452]
//   BufferLineField is BufferCore::lines' StrList.
Str ed_internal_lisp_newline_indent(const StrList *lines, int row, StrView head);

// static inline bool IsUtf8Cont(char c)  [src/editor_internal.h:30 (inline)]
bool ed_internal_is_utf8_cont(char c);

// static constexpr float kWheelColsPerNotch = 6.0f;  text/office column step
#define ED_INTERNAL_WHEEL_COLS_PER_NOTCH 6.0f
// static constexpr float kWheelLinesPerNotch = 3.0f;  text/office/sheet/terminal row-or-paragraph step
#define ED_INTERNAL_WHEEL_LINES_PER_NOTCH 3.0f
// static constexpr float kWheelPixelsPerNotch = 50.0f;  pdf/image/html pixel step
#define ED_INTERNAL_WHEEL_PIXELS_PER_NOTCH 50.0f
// static constexpr float kWheelZoomStepPerNotch = 1.25f;  Ctrl-scroll zoom per notch
#define ED_INTERNAL_WHEEL_ZOOM_STEP_PER_NOTCH 1.25f
// static constexpr float kImageZoomStep = 1.25f;
#define ED_INTERNAL_IMAGE_ZOOM_STEP 1.25f
// static constexpr float kMinImageZoom = 0.05f;
#define ED_INTERNAL_MIN_IMAGE_ZOOM 0.05f
// static constexpr float kMaxImageZoom = 20.0f;
#define ED_INTERNAL_MAX_IMAGE_ZOOM 20.0f

// static inline std::string CadLowerExtension(const std::string &path)  [src/editor_internal.h:34 (inline)]
//   The text after the last '.', ASCII-lowercased ("" when there is no '.').
Str ed_internal_cad_lower_extension(StrView path);

// static inline std::vector<std::string> SplitIntoLines(const std::string &content)  [src/editor_internal.h:63 (inline)]
//   std::getline-style: no spurious empty last line, a trailing '\r' stripped
//   from each line; always at least one line.
StrList ed_internal_split_into_lines(StrView content);

// static inline bool ReadFileLines(const std::string &path, std::vector<std::string> &lines)  [src/editor_internal.h:85 (inline)]
//   On success *lines is replaced (freed first); false (lines untouched) when unreadable.
bool ed_internal_read_file_lines(StrView path, StrList *lines);

// static inline std::string FormatOrgTimestampNow()  [src/editor_internal.h:97 (inline)]
//   "YYYY-MM-DD Day HH:MM", local time.
Str ed_internal_format_org_timestamp_now(void);

// static inline std::time_t MakeLocalTime(int y, int mo, int d, int hh, int mm)  [src/editor_internal.h:117 (inline)]
time_t ed_internal_make_local_time(int y, int mo, int d, int hh, int mm);

// static inline void AppendUtf8(std::string &s, int cp)  [src/editor_internal.h:145 (inline)]
//   (str_push_codepoint in base/str.h may already do exactly this; check before writing a new body.)
void ed_internal_append_utf8(Str *s, int cp);

// static inline double MonotonicSeconds()  [src/editor_internal.h:166 (inline)]
//   Seconds of a steady clock (time_monotonic_ns() / 1e9); only differences matter.
double ed_internal_monotonic_seconds(void);

// static inline size_t Utf8PrevBoundary(const std::string &s, size_t i)  [src/editor_internal.h:172 (inline)]
size_t ed_internal_utf8_prev_boundary(StrView s, size_t i);
// static inline size_t Utf8NextBoundary(const std::string &s, size_t i)  [src/editor_internal.h:179 (inline)]
size_t ed_internal_utf8_next_boundary(StrView s, size_t i);

// static inline bool MatchCiLiteral(const std::string &s, size_t pos, const std::string &lit)  [src/editor_internal.h:194 (inline)]
bool ed_internal_match_ci_literal(StrView s, size_t pos, StrView lit);

// static inline size_t SkipWs(const std::string &s, size_t pos)  [src/editor_internal.h:211 (inline)]
size_t ed_internal_skip_ws(StrView s, size_t pos);

// static inline bool ParseOrgBlockMarker(const std::string &line, bool *is_begin, std::string *word, std::string *rest)  [src/editor_internal.h:229 (inline)]
//   The C++ wrapped editor_org_parse_block_marker (editor_org_cards.h), which
//   C can call directly; on failure *word / *rest are left unchanged.
bool ed_internal_parse_org_block_marker(StrView line, bool *is_begin, Str *word, Str *rest);

#endif
