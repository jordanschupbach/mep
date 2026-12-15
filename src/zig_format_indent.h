#ifndef MEP_ZIG_FORMAT_INDENT_H
#define MEP_ZIG_FORMAT_INDENT_H

#include <stdbool.h>

#include "base/array.h"
#include "zig_format_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ZigFormatIndentKind {
    ZIG_FORMAT_INDENT_NORMAL, ZIG_FORMAT_INDENT_AFTER_EQUALS, ZIG_FORMAT_INDENT_BINOP, ZIG_FORMAT_INDENT_FIELD
} ZigFormatIndentKind;

typedef struct ZigFormatIndentScope {
    ZigFormatIndentKind kind;
    bool realized;
} ZigFormatIndentScope;

typedef struct ZigFormatSpaceScope {
    unsigned kind;
    size_t count;
} ZigFormatSpaceScope;

typedef struct ZigFormatIndent {
    ARRAY(ZigFormatIndentScope) scopes;
    ARRAY(ZigFormatSpaceScope) spaces;
    size_t indent_count, indent_delta;
    size_t space_indent, disable_indent_committing;
    size_t applied_indent;
    bool current_line_empty, space_mode;
} ZigFormatIndent;

void zig_format_indent_free(ZigFormatIndent *indent);
void zig_format_indent_set_delta(ZigFormatIndent *indent, size_t delta);
void zig_format_indent_newline(ZigFormatIndent *indent);
void zig_format_indent_push_space(ZigFormatIndent *indent, unsigned kind);
void zig_format_indent_pop_space(ZigFormatIndent *indent);
void zig_format_indent_enable_space(ZigFormatIndent *indent, unsigned kind);
size_t zig_format_indent_last_space(const ZigFormatIndent *indent);
void zig_format_indent_push(ZigFormatIndent *indent, ZigFormatIndentKind kind, bool realized);
void zig_format_indent_pop(ZigFormatIndent *indent);
void zig_format_indent_realize_last(ZigFormatIndent *indent, bool realized);
size_t zig_format_indent_current(const ZigFormatIndent *indent);

typedef enum ZigFormatWriteMode {
    ZIG_FORMAT_WRITE_TEXT,
    ZIG_FORMAT_WRITE_LINE,
    ZIG_FORMAT_WRITE_INLINE,
} ZigFormatWriteMode;

bool zig_format_indent_write(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled,
                             StrView bytes, ZigFormatWriteMode mode);
bool zig_format_indent_repeat(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled,
                              char byte, size_t count);
bool zig_format_indent_break(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled);

bool zig_format_render_identifier(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled,
                                  StrView contents, bool unquote);
bool zig_format_write_fixed_whitespace(ZigFormatWriter *writer, StrView bytes, size_t tab_width);
bool zig_format_render_comments(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                                size_t start, size_t end, size_t *disabled_offset, bool *rendered);

typedef enum ZigFormatSpace {
    ZIG_FMT_SPACE_NONE, ZIG_FMT_SPACE_SPACE, ZIG_FMT_SPACE_NEWLINE, ZIG_FMT_SPACE_COMMA,
    ZIG_FMT_SPACE_COMMA_SPACE, ZIG_FMT_SPACE_SEMICOLON, ZIG_FMT_SPACE_MAYBE_SPACE,
    ZIG_FMT_SPACE_COMMA_MAYBE_SPACE, ZIG_FMT_SPACE_SKIP,
} ZigFormatSpace;

bool zig_format_render_space(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                             ZigAstView ast, ZigTokenIndex token, size_t lexeme_len,
                             ZigFormatSpace space, size_t *disabled_offset);

bool zig_format_render_token(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                             ZigAstView ast, ZigTokenIndex token, ZigFormatSpace space, size_t *disabled_offset);
bool zig_format_render_doc_comments(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                                    ZigAstView ast, ZigTokenIndex token, bool container, size_t *disabled_offset);

typedef bool (*ZigFormatRootMember)(void *context, ZigNodeIndex node, bool tuple);
typedef bool (*ZigFormatRootExpression)(void *context, ZigNodeIndex node);

bool zig_format_render_root(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                            ZigAstView ast, bool zon, size_t *disabled_offset, void *context,
                            ZigFormatRootMember member, ZigFormatRootExpression expression);
ZigTokenIndex zig_format_fn_prefix(ZigAstView ast, ZigTokenIndex token);

typedef enum ZigFormatExpressionResult {
    ZIG_FORMAT_EXPRESSION_UNHANDLED,
    ZIG_FORMAT_EXPRESSION_RENDERED,
    ZIG_FORMAT_EXPRESSION_FAILED,
} ZigFormatExpressionResult;

typedef bool (*ZigFormatRenderChild)(void *context, ZigNodeIndex node, ZigFormatSpace space);
ZigFormatExpressionResult zig_format_render_common_expression(
    ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast, ZigNodeIndex node,
    ZigFormatSpace space, size_t *disabled_offset, void *context, ZigFormatRenderChild child);

bool zig_format_render_block(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                             void *context, ZigFormatRenderChild statement);

bool zig_format_render_var_decl(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigNodeIndex node, bool ignore_comptime, ZigFormatSpace space,
                                size_t *disabled_offset, void *context, ZigFormatRenderChild child);

bool zig_format_render_field(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, bool tuple, bool enum_field, ZigFormatSpace space,
                             size_t *disabled_offset, void *context, ZigFormatRenderChild child);

typedef bool (*ZigFormatMultiline)(void *context, ZigNodeIndex node);
bool zig_format_render_array_type(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                  ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                  void *context, ZigFormatRenderChild child, ZigFormatMultiline multiline);
bool zig_format_render_slice(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                             void *context, ZigFormatRenderChild child);

bool zig_format_render_pointer(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                               ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                               void *context, ZigFormatRenderChild child);

bool zig_format_render_asm(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child);

bool zig_format_render_arguments(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                 ZigTokenIndex left, ZigNodeSlice arguments, ZigFormatSpace space,
                                 size_t *disabled_offset, void *context, ZigFormatRenderChild child);

bool zig_format_render_struct_init(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child);

bool zig_format_render_array_rows(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                  ZigNodeSlice elements, const size_t *widths, bool trailing_comma,
                                  size_t *disabled_offset, void *context, ZigFormatRenderChild child);

typedef bool (*ZigFormatMeasureArray)(void *context, ZigNodeSlice elements, size_t *widths);
bool zig_format_render_array_init(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                  ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                  void *context, ZigFormatRenderChild child, ZigFormatMeasureArray measure);

typedef bool (*ZigFormatContainerMember)(void *context, ZigNodeIndex node, bool tuple, bool enum_field,
                                         ZigFormatSpace space);
bool zig_format_render_container(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                 ZigNodeIndex node, bool zon, ZigFormatSpace space, size_t *disabled_offset,
                                 void *context, ZigFormatRenderChild child, ZigFormatContainerMember member);

bool zig_format_render_branches(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigTokenIndex prefix, ZigNodeIndex then_node, ZigTokenIndex else_token,
                                ZigTokenIndex error_token, ZigNodeIndex else_node, ZigFormatSpace space,
                                size_t *disabled_offset, void *context, ZigFormatRenderChild child);

bool zig_format_render_conditional(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child);

bool zig_format_render_for(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                           ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                           void *context, ZigFormatRenderChild child);

bool zig_format_render_switch(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                              ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                              void *context, ZigFormatRenderChild child);

bool zig_format_render_switch_case(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child);

bool zig_format_render_fn_proto(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                void *context, ZigFormatRenderChild child);

bool zig_format_render_member(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                              ZigNodeIndex node, bool tuple, bool enum_field, ZigFormatSpace space,
                              size_t *disabled_offset, void *context, ZigFormatRenderChild child);

bool zig_format_render_index(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                             void *context, ZigFormatRenderChild child, ZigFormatMultiline multiline);

#ifdef __cplusplus
}
#endif
#endif
