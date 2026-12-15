#ifndef RUST_FORMAT_SHAPE_H
#define RUST_FORMAT_SHAPE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { size_t block, alignment; } RustFormatIndent;
typedef struct { size_t width; RustFormatIndent indent; size_t offset; } RustFormatShape;

RustFormatIndent rust_format_block_indent(RustFormatIndent indent, size_t tab_spaces);
RustFormatIndent rust_format_block_unindent(RustFormatIndent indent, size_t tab_spaces);
RustFormatShape rust_format_visual_shape(RustFormatShape shape, size_t delta);
RustFormatShape rust_format_block_shape(RustFormatShape shape, size_t delta);
RustFormatShape rust_format_comment_shape(RustFormatShape shape, size_t comment_width);
bool rust_format_sub_shape(RustFormatShape* shape, size_t delta, bool shrink_left);
size_t rust_format_indent_text(RustFormatIndent indent, bool newline, char* output);

#ifdef __cplusplus
}
#endif

#endif
