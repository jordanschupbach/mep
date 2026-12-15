#include "rust_format_shape.h"

#include <string.h>

RustFormatIndent rust_format_block_indent(RustFormatIndent indent, size_t tab_spaces) {
    indent.block += tab_spaces;
    return indent;
}

RustFormatIndent rust_format_block_unindent(RustFormatIndent indent, size_t tab_spaces) {
    if (indent.block < tab_spaces) indent.alignment = 0;
    else indent.block -= tab_spaces;
    return indent;
}

RustFormatShape rust_format_visual_shape(RustFormatShape shape, size_t delta) {
    shape.offset += delta;
    shape.indent.alignment = shape.offset;
    return shape;
}

RustFormatShape rust_format_block_shape(RustFormatShape shape, size_t delta) {
    if (shape.indent.alignment == 0) {
        shape.indent.block += delta;
        shape.offset = 0;
    } else {
        shape.indent.alignment += delta;
        shape.offset = shape.indent.alignment;
    }
    return shape;
}

RustFormatShape rust_format_comment_shape(RustFormatShape shape, size_t comment_width) {
    size_t indent = shape.indent.block + shape.indent.alignment;
    size_t usable = comment_width < indent ? 0 : comment_width - indent;
    if (shape.width > usable) shape.width = usable;
    return shape;
}

bool rust_format_sub_shape(RustFormatShape* shape, size_t delta, bool shrink_left) {
    if (delta > shape->width) return false;
    shape->width -= delta;
    if (shrink_left) {
        shape->indent.alignment += delta;
        shape->offset += delta;
    }
    return true;
}

size_t rust_format_indent_text(RustFormatIndent indent, bool newline, char* output) {
    size_t width = indent.block + indent.alignment;
    if (output) {
        if (newline) output[0] = '\n';
        memset(output + (size_t)newline, ' ', width);
    }
    return width + (size_t)newline;
}
