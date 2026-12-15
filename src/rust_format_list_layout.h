#ifndef RUST_FORMAT_LIST_LAYOUT_H
#define RUST_FORMAT_LIST_LAYOUT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { RUST_LIST_VERTICAL, RUST_LIST_HORIZONTAL, RUST_LIST_MIXED, RUST_LIST_SPECIAL_MACRO };
enum { RUST_LIST_WANT_VERTICAL, RUST_LIST_WANT_HORIZONTAL, RUST_LIST_WANT_HORIZONTAL_VERTICAL,
       RUST_LIST_WANT_LIMITED, RUST_LIST_WANT_MIXED };
enum { RUST_LIST_TRAILING_ALWAYS, RUST_LIST_TRAILING_NEVER, RUST_LIST_TRAILING_VERTICAL };
enum { RUST_LIST_SEPARATOR_FRONT, RUST_LIST_SEPARATOR_BACK };

typedef struct {
    StrView text, pre_comment, post_comment;
} RustFormatListMeasure;

typedef RustFormatListMeasure (*RustFormatListMeasureAt)(const void* context, size_t index);
size_t rust_format_list_item_width(RustFormatListMeasure item);
uint8_t rust_format_choose_list_layout(size_t count, RustFormatListMeasureAt measure, const void* context,
                                       uint8_t tactic, size_t limit, size_t width, size_t separator_width);
uint8_t rust_format_list_separator_place(uint8_t place, uint8_t layout, StrView separator);
bool rust_format_list_trailing_separator(uint8_t trailing, uint8_t layout, uint8_t place);

bool rust_format_list_emit_separator(uint8_t place, bool first, bool last, bool trailing);
bool rust_format_list_inline_pre_comment(uint8_t layout, bool normalize, uint8_t style,
                                         size_t item_width, size_t separator_width, size_t width);
typedef struct {
    StrView text;
    size_t width, indent_offset;
    bool block;
} RustFormatListPostLayout;
RustFormatListPostLayout rust_format_list_post_layout(StrView comment, size_t width, size_t last_line_width,
                                                      bool aligned, size_t aligned_width,
                                                      bool last, bool ends_with_newline);

enum { RUST_LIST_COMMENT_SAME_LINE, RUST_LIST_COMMENT_DIFFERENT_LINE, RUST_LIST_COMMENT_NONE };
StrView rust_format_list_pre_comment(StrView snippet, uint8_t* style);
StrView rust_format_list_post_comment(StrView snippet, StrView separator, bool last);
typedef size_t (*RustFormatListSearch)(StrView snippet, StrView pattern);
typedef size_t (*RustFormatListCommentEnd)(StrView snippet);
size_t rust_format_list_comment_end(StrView snippet, StrView separator, StrView terminator, bool last,
                                    RustFormatListSearch search, RustFormatListCommentEnd block_end);
bool rust_format_list_extra_newline(StrView snippet, size_t comment_end);

typedef struct {
    uint32_t (*lo)(void* context, size_t index);
    uint32_t (*hi)(void* context, size_t index);
    StrView (*snippet)(void* context, uint32_t lo, uint32_t hi);
    RustFormatListSearch search;
    RustFormatListCommentEnd block_end;
    void (*append)(void* context, size_t index, StrView pre, uint8_t style, StrView post,
                   bool blank_line, bool defer);
} RustFormatListSource;

bool rust_format_itemize_list(const RustFormatListSource* source, void* context, size_t count,
                              StrView terminator, StrView separator, uint32_t previous_end,
                              uint32_t next_start, bool leave_last);

/* Returns the whitespace preceding an item: space, newline, or zero. */
char rust_format_list_item_break(uint8_t layout, size_t index, size_t special,
                                 bool item_empty, bool output_empty, bool force_break,
                                 size_t item_width, size_t width, size_t* line_width);

typedef struct {
    RustFormatListMeasure measure;
    uint8_t pre_style;
    bool valid, new_lines;
} RustFormatListRenderItem;

typedef struct {
    StrView separator, indent;
    size_t width, max_width, special;
    uint8_t layout, place, trailing;
    bool normalize, nested, ends_with_newline, align, preserve_newline;
} RustFormatListRenderOptions;

enum { RUST_LIST_REWRITE_PRE, RUST_LIST_REWRITE_INLINE_POST, RUST_LIST_REWRITE_POST };
typedef RustFormatListRenderItem (*RustFormatListRenderAt)(void* context, size_t index);
typedef bool (*RustFormatListRewrite)(void* context, StrView text, uint8_t kind, bool block,
                                      size_t width, size_t offset, StrView* out);
bool rust_format_render_list(Str* out, size_t count, RustFormatListRenderOptions options,
                             RustFormatListRenderAt at, RustFormatListRewrite rewrite, void* context);

#ifdef __cplusplus
}
#endif

#endif
