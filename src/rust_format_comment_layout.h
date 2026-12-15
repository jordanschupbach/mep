#ifndef RUST_FORMAT_COMMENT_LAYOUT_H
#define RUST_FORMAT_COMMENT_LAYOUT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

void rust_format_comment_bridge(Str* out, StrView left, StrView right, StrView comment, StrView original,
                                StrView indent, size_t width, bool extend);
bool rust_format_comment_recover(Str* out, StrView comment, StrView original, StrView indent,
                                 size_t used_width, size_t max_width);
bool rust_format_comment_light(Str* out, StrView original, StrView indent, bool doc);

enum {
    RUST_STYLE_LINE, RUST_STYLE_OUTER_DOC, RUST_STYLE_INNER_DOC, RUST_STYLE_BLOCK,
    RUST_STYLE_OUTER_BLOCK_DOC, RUST_STYLE_INNER_BLOCK_DOC, RUST_STYLE_CUSTOM
};
typedef struct {
    StrView opener, closer, continuation;
    bool line, block, doc;
} RustFormatCommentStyle;
uint8_t rust_format_comment_style(StrView original, bool normalize, StrView* custom);
RustFormatCommentStyle rust_format_comment_style_parts(uint8_t kind, StrView custom);
bool rust_format_comment_alphanumeric(uint32_t codepoint);

enum { RUST_COMMENT_RENDER_PRESERVE, RUST_COMMENT_RENDER_LIGHT, RUST_COMMENT_RENDER_FULL };
typedef bool (*RustFormatCommentRender)(void* context, StrView group, uint8_t style, StrView custom,
                                        bool doc, uint8_t mode, Str* out);
enum { RUST_COMMENT_LAYOUT_OK, RUST_COMMENT_LAYOUT_FAILED, RUST_COMMENT_LAYOUT_BOUNDARY };
uint8_t rust_format_render_comment(Str* out, StrView original, StrView indent, bool normalize, bool wrap,
                                   bool format_code, bool doc, RustFormatCommentRender render, void* context);

bool rust_format_doc_rust_fence(StrView attributes);
size_t rust_format_doc_list_marker(StrView line);
size_t rust_format_doc_quote_depth(StrView line);
bool rust_format_doc_has_url(StrView line);
bool rust_format_doc_table_row(StrView line);
void rust_format_doc_hide_line(Str* out, StrView line);
void rust_format_doc_restore_lines(Str* out, StrView text);

void rust_format_comment_join_block(Str* out, StrView text, StrView separator);
enum { RUST_DOC_LINE_CONTINUE, RUST_DOC_LINE_SKIP, RUST_DOC_LINE_FINISH };
enum { RUST_DOC_PREFIX_NONE, RUST_DOC_PREFIX_SPACE, RUST_DOC_PREFIX_COMMENT, RUST_DOC_PREFIX_INDENT };
typedef struct { uint8_t action, prefix; bool trim_space; } RustFormatDocLine;
RustFormatDocLine rust_format_doc_line(StrView opener, StrView result, StrView line, bool leading_space,
                                     bool previous_multiline, bool last, bool multiline_original, bool has_closer);
bool rust_format_doc_wrap_line(StrView line, bool doc, bool wrap, size_t width);
size_t rust_format_doc_wrap_offset(StrView result, size_t marker_width);

typedef struct { Str buffer; uint8_t kind; } RustFormatDocFence;
bool rust_format_doc_fence_start(RustFormatDocFence* fence, StrView line);
void rust_format_doc_fence_line(RustFormatDocFence* fence, StrView line, StrView separator, Str* out);
void rust_format_doc_fence_finish(RustFormatDocFence* fence, StrView separator, Str* out);

typedef bool (*RustFormatDocContentLine)(void* context, StrView line, bool leading_space,
                                        bool last, bool multiline_original);
bool rust_format_doc_content(StrView original, uint8_t style, StrView custom, bool doc, bool normalize,
                             RustFormatDocContentLine line, void* context);

#ifdef __cplusplus
}
#endif

#endif
