// Indentation rules ported from Zig. See zig_ast_core.h for the license.
#include "zig_format_indent.h"
#include "zig_format_driver.h"
#include "zig_ast_metadata.h"
#include "zig_ast_records.h"
#include "zig_ast_diagnostics.h"
#include "zig_parse_token.h"

#include <string.h>

void zig_format_indent_free(ZigFormatIndent *indent) {
    array_free(&indent->scopes);
    array_free(&indent->spaces);
}

void zig_format_indent_set_delta(ZigFormatIndent *indent, size_t delta) {
    if (indent->indent_delta > delta) indent->indent_count *= indent->indent_delta / delta;
    else if (indent->indent_delta < delta) indent->indent_count /= delta / indent->indent_delta;
    indent->indent_delta = delta;
}

void zig_format_indent_newline(ZigFormatIndent *indent) {
    indent->current_line_empty = true;
    if (indent->disable_indent_committing || !indent->scopes.len) return;

    size_t index = indent->scopes.len - 1;
    ZigFormatIndentScope *scopes = indent->scopes.items;
    if (index && scopes[index].kind == ZIG_FORMAT_INDENT_BINOP &&
        scopes[index - 1].kind == ZIG_FORMAT_INDENT_AFTER_EQUALS && scopes[index - 1].realized) return;

    if (scopes[index].kind == ZIG_FORMAT_INDENT_FIELD) {
        while (index && scopes[index - 1].kind == ZIG_FORMAT_INDENT_FIELD) index--;
    }
    if (!scopes[index].realized) {
        scopes[index].realized = true;
        indent->indent_count++;
    }
}

void zig_format_indent_push_space(ZigFormatIndent *indent, unsigned kind) {
    array_push(&indent->spaces, ((ZigFormatSpaceScope){kind, indent->indent_count}));
}

void zig_format_indent_pop_space(ZigFormatIndent *indent) {
    indent->spaces.len--;
}

void zig_format_indent_enable_space(ZigFormatIndent *indent, unsigned kind) {
    if (!indent->spaces.len) return;
    ZigFormatSpaceScope scope = indent->spaces.items[indent->spaces.len - 1];
    if (scope.kind != kind) return;
    indent->space_indent = scope.count;
    indent->space_mode = true;
}

size_t zig_format_indent_last_space(const ZigFormatIndent *indent) {
    return indent->spaces.len ? indent->spaces.items[indent->spaces.len - 1].count * indent->indent_delta : 0;
}

void zig_format_indent_push(ZigFormatIndent *indent, ZigFormatIndentKind kind, bool realized) {
    array_push(&indent->scopes, ((ZigFormatIndentScope){kind, realized}));
    if (realized) indent->indent_count++;
}

void zig_format_indent_pop(ZigFormatIndent *indent) {
    if (indent->scopes.items[--indent->scopes.len].realized) indent->indent_count--;
}

void zig_format_indent_realize_last(ZigFormatIndent *indent, bool realized) {
    ZigFormatIndentScope *scope = &indent->scopes.items[indent->scopes.len - 1];
    if (scope->realized == realized) return;
    scope->realized = realized;
    if (realized) indent->indent_count++;
    else indent->indent_count--;
}

size_t zig_format_indent_current(const ZigFormatIndent *indent) {
    return (indent->space_mode ? indent->space_indent : indent->indent_count) * indent->indent_delta;
}


static bool apply_indent(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled) {
    if (indent->current_line_empty) {
        size_t width = zig_format_indent_current(indent);
        if (width && !disabled && !zig_format_write_repeat(writer, ' ', width)) return false;
        indent->applied_indent = width;
    }
    indent->current_line_empty = false;
    return true;
}

bool zig_format_indent_break(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled) {
    if (!disabled && !zig_format_write(writer, SV_LIT("\n"))) return false;
    zig_format_indent_newline(indent);
    return true;
}

bool zig_format_indent_write(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled,
                             StrView bytes, ZigFormatWriteMode mode) {
    if (mode == ZIG_FORMAT_WRITE_TEXT && !bytes.len) return true;
    if (!apply_indent(indent, writer, disabled)) return false;
    if (!disabled && !zig_format_write(writer, bytes)) return false;
    if (mode == ZIG_FORMAT_WRITE_LINE) return zig_format_indent_break(indent, writer, disabled);
    if (mode == ZIG_FORMAT_WRITE_TEXT && bytes.ptr[bytes.len - 1] == '\n') zig_format_indent_newline(indent);
    return true;
}

bool zig_format_indent_repeat(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled,
                              char byte, size_t count) {
    return apply_indent(indent, writer, disabled) && (disabled || zig_format_write_repeat(writer, byte, count));
}

bool zig_format_write_fixed_whitespace(ZigFormatWriter *writer, StrView bytes, size_t tab_width) {
    for (size_t i = 0; i < bytes.len; i++) {
        char byte = bytes.ptr[i];
        if (byte == '\r') continue;
        if (byte == '\t') {
            if (!zig_format_write_repeat(writer, ' ', tab_width)) return false;
        } else if (!zig_format_write(writer, sv_make(bytes.ptr + i, 1))) {
            return false;
        }
    }
    return true;
}

bool zig_format_render_comments(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                                size_t start, size_t end, size_t *disabled_offset, bool *rendered) {
    size_t index = start;
    while (index < end) {
        size_t comment = index;
        while (comment + 1 < end && (source.ptr[comment] != '/' || source.ptr[comment + 1] != '/')) comment++;
        if (comment + 1 >= end) break;

        const char *newline = memchr(source.ptr + comment, '\n', end - comment);
        size_t comment_end = newline ? (size_t)(newline - source.ptr) : source.len;
        StrView trimmed = sv_trim_right(sv_sub(source, comment, comment_end - comment));
        bool disabled = *disabled_offset != SIZE_MAX;
        if (index != 0) {
            StrView before = sv_sub(source, index, comment - index);
            if (index == start && zig_format_has_blank_line(before)) {
                if (!zig_format_indent_break(indent, writer, disabled) ||
                    !zig_format_indent_break(indent, writer, disabled)) return false;
            } else if (before.len && memchr(before.ptr, '\n', before.len)) {
                if (!zig_format_indent_break(indent, writer, disabled)) return false;
            } else if (index == start) {
                if (!zig_format_indent_write(indent, writer, disabled, SV_LIT(" "), ZIG_FORMAT_WRITE_INLINE))
                    return false;
            }
        }

        index = newline ? comment_end + 1 : end;
        StrView content = sv_trim_left(sv_sub(trimmed, 2, trimmed.len));
        if (disabled && sv_eq(content, SV_LIT("zig fmt: on"))) {
            StrView untouched = sv_sub(source, *disabled_offset, comment - *disabled_offset);
            if (!zig_format_write_fixed_whitespace(writer, untouched, 4) ||
                !zig_format_write(writer, SV_LIT("// zig fmt: on\n"))) return false;
            *disabled_offset = SIZE_MAX;
            zig_format_indent_newline(indent);
        } else if (!disabled && sv_eq(content, SV_LIT("zig fmt: off"))) {
            if (!zig_format_indent_write(indent, writer, false, SV_LIT("// zig fmt: off\n"), ZIG_FORMAT_WRITE_TEXT))
                return false;
            *disabled_offset = index;
        } else if (!zig_format_indent_write(indent, writer, disabled, trimmed, ZIG_FORMAT_WRITE_LINE)) {
            return false;
        }
    }

    *rendered = index != start;
    if (*rendered && end != source.len &&
        zig_format_has_blank_line(sv_sub(source, index - 1, end - (index - 1))))
        return zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
    return true;
}

bool zig_format_render_space(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                             ZigAstView ast, ZigTokenIndex token, size_t lexeme_len,
                             ZigFormatSpace space, size_t *disabled_offset) {
    if (space == ZIG_FMT_SPACE_SKIP) return true;
    bool disabled = *disabled_offset != SIZE_MAX;
    bool ok = true;
    ZigTokenIndex next = token + 1;
    ZigTokenTag tag = ast.tokens[next].tag;
    if (space == ZIG_FMT_SPACE_COMMA && tag != ZIG_TOKEN_comma &&
        !zig_format_indent_write(indent, writer, disabled, SV_LIT(","), ZIG_FORMAT_WRITE_INLINE)) return false;

    if (space == ZIG_FMT_SPACE_COMMA || space == ZIG_FMT_SPACE_SEMICOLON)
        zig_format_indent_enable_space(indent, (unsigned)space);
    bool comment;
    if (!zig_format_render_comments(indent, writer, source, ast.tokens[token].start + lexeme_len,
                                    ast.tokens[next].start, disabled_offset, &comment)) {
        ok = false;
        goto done;
    }

    disabled = *disabled_offset != SIZE_MAX;
    ZigFormatSpace following = ZIG_FMT_SPACE_NONE;
    if (tag == ZIG_TOKEN_comma) {
        if (space == ZIG_FMT_SPACE_COMMA) following = ZIG_FMT_SPACE_NEWLINE;
        if (space == ZIG_FMT_SPACE_COMMA_SPACE) following = ZIG_FMT_SPACE_SPACE;
        if (space == ZIG_FMT_SPACE_COMMA_MAYBE_SPACE) following = ZIG_FMT_SPACE_MAYBE_SPACE;
    } else if (tag == ZIG_TOKEN_semicolon && space == ZIG_FMT_SPACE_SEMICOLON) {
        following = ZIG_FMT_SPACE_NEWLINE;
    }
    if (following != ZIG_FMT_SPACE_NONE) {
        StrView separator = tag == ZIG_TOKEN_comma ? SV_LIT(",") : SV_LIT(";");
        ok = zig_format_indent_write(indent, writer, disabled, separator, ZIG_FORMAT_WRITE_TEXT) &&
             zig_format_render_space(indent, writer, source, ast, next, separator.len, following, disabled_offset);
    } else if (!comment) {
        switch (space) {
            case ZIG_FMT_SPACE_NEWLINE:
            case ZIG_FMT_SPACE_COMMA:
            case ZIG_FMT_SPACE_SEMICOLON: ok = zig_format_indent_break(indent, writer, disabled); break;
            case ZIG_FMT_SPACE_MAYBE_SPACE:
                if (tag != ZIG_TOKEN_multiline_string_literal_line)
                    ok = zig_format_indent_write(indent, writer, disabled, SV_LIT(" "), ZIG_FORMAT_WRITE_INLINE);
                break;
            case ZIG_FMT_SPACE_SPACE:
            case ZIG_FMT_SPACE_COMMA_SPACE:
            case ZIG_FMT_SPACE_COMMA_MAYBE_SPACE:
                ok = zig_format_indent_write(indent, writer, disabled, SV_LIT(" "), ZIG_FORMAT_WRITE_INLINE);
                break;
            default: break;
        }
    }

done:
    indent->space_mode = false;
    return ok;
}


bool zig_format_render_identifier(ZigFormatIndent *indent, ZigFormatWriter *writer, bool disabled,
                                  StrView contents, bool unquote) {
    if (!unquote && !zig_format_indent_write(indent, writer, disabled, SV_LIT("@\""), ZIG_FORMAT_WRITE_TEXT))
        return false;
    Str escaped = {0};
    bool ok = true;
    for (size_t i = 0; i < contents.len;) {
        size_t start = i;
        uint32_t byte = (unsigned char)contents.ptr[i];
        if (byte == '\\') {
            bool decoded = zig_format_parse_escape(contents, &i, &byte);
            StrView original = sv_sub(contents, start, i - start);
            if (!decoded || byte > 0x7f) {
                if (!decoded) {
                    ok = zig_format_indent_write(indent, writer, disabled, SV_LIT("\\"), ZIG_FORMAT_WRITE_INLINE);
                    if (i == start) i++;
                }
                if (ok) ok = zig_format_indent_write(indent, writer, disabled, original, ZIG_FORMAT_WRITE_TEXT);
                if (!ok) break;
                continue;
            }
        } else {
            i++;
            if (byte > 0x7f) {
                ok = zig_format_indent_write(indent, writer, disabled, sv_sub(contents, start, 1), ZIG_FORMAT_WRITE_INLINE);
                if (!ok) break;
                continue;
            }
        }
        char character = (char)byte;
        str_clear(&escaped);
        zig_format_escape_string(sv_make(&character, 1), &escaped);
        ok = zig_format_indent_write(indent, writer, disabled, str_view(&escaped), ZIG_FORMAT_WRITE_INLINE);
        if (!ok) break;
    }
    str_free(&escaped);
    return ok && (unquote || zig_format_indent_write(indent, writer, disabled, SV_LIT("\""), ZIG_FORMAT_WRITE_INLINE));
}


bool zig_format_render_token(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                             ZigAstView ast, ZigTokenIndex token, ZigFormatSpace space, size_t *disabled_offset) {
    StrView slice = zig_format_token_slice(source, ast, token);
    return zig_format_indent_write(indent, writer, *disabled_offset != SIZE_MAX, slice, ZIG_FORMAT_WRITE_TEXT) &&
           zig_format_render_space(indent, writer, source, ast, token, slice.len, space, disabled_offset);
}

bool zig_format_render_doc_comments(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                                    ZigAstView ast, ZigTokenIndex token, bool container, size_t *disabled_offset) {
    ZigTokenTag tag = container ? ZIG_TOKEN_container_doc_comment : ZIG_TOKEN_doc_comment;
    if (!container) {
        ZigTokenIndex end = token;
        while (token > 0 && ast.tokens[token - 1].tag == tag) token--;
        if (token == end) return true;
        if (token && ast.tokens[token - 1].tag != ZIG_TOKEN_l_brace &&
            zig_format_token_has_blank_line(source, ast, token) &&
            !zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX)) return false;
    }

    while (token < ast.token_count && ast.tokens[token].tag == tag) {
        if (!zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_NEWLINE, disabled_offset))
            return false;
        token++;
    }
    if (container && token < ast.token_count && ast.tokens[token].tag != ZIG_TOKEN_doc_comment &&
        zig_format_token_has_blank_line(source, ast, token))
        return zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
    return true;
}

bool zig_format_render_root(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                            ZigAstView ast, bool zon, size_t *disabled_offset, void *context,
                            ZigFormatRootMember member, ZigFormatRootExpression expression) {
    bool comments;
    if (!zig_format_render_comments(indent, writer, source, 0, ast.tokens[0].start, disabled_offset, &comments))
        return false;
    if (ast.tokens[0].tag == ZIG_TOKEN_container_doc_comment &&
        !zig_format_render_doc_comments(indent, writer, source, ast, 0, true, disabled_offset)) return false;

    ZigNodeSlice nodes = zig_ast_root_declarations(ast, zon);
    if (zon) {
        if (nodes.len && !expression(context, nodes.items[0])) return false;
    } else {
        bool tuple = true;
        for (size_t i = 0; i < nodes.len; i++) {
            ZigFieldRecord field;
            if (zig_ast_field_record(ast, nodes.items[i], &field) && !field.tuple_like) {
                tuple = false;
                break;
            }
        }
        for (size_t i = 0; i < nodes.len; i++) {
            ZigNodeIndex node = nodes.items[i];
            if (i && zig_format_token_has_blank_line(source, ast, zig_ast_first_token(ast, node)) &&
                !zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX)) return false;
            if (!member(context, node, tuple)) return false;
        }
    }
    return *disabled_offset == SIZE_MAX ||
           zig_format_write_fixed_whitespace(writer, sv_sub(source, *disabled_offset, source.len), 4);
}

ZigTokenIndex zig_format_fn_prefix(ZigAstView ast, ZigTokenIndex token) {
    while (token) {
        switch (ast.tokens[token - 1].tag) {
            case ZIG_TOKEN_keyword_extern:
            case ZIG_TOKEN_keyword_export:
            case ZIG_TOKEN_keyword_pub:
            case ZIG_TOKEN_string_literal:
            case ZIG_TOKEN_keyword_inline:
            case ZIG_TOKEN_keyword_noinline: token--; break;
            default: return token;
        }
    }
    return token;
}


static bool render_multiline_string(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source,
                                    ZigAstView ast, ZigAstNode record, ZigFormatSpace space, size_t *disabled_offset) {
    if (!indent->current_line_empty && !zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX))
        return false;
    ZigTokenIndex last = record.data.rhs;
    for (ZigTokenIndex token = record.data.lhs; token < last; token++) {
        if (!zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_NEWLINE, disabled_offset))
            return false;
    }
    ZigFormatSpace last_space = space == ZIG_FMT_SPACE_SKIP ? ZIG_FMT_SPACE_SKIP : ZIG_FMT_SPACE_NEWLINE;
    if (!zig_format_render_token(indent, writer, source, ast, last, last_space, disabled_offset)) return false;
    if (last_space == ZIG_FMT_SPACE_SKIP && !zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX))
        return false;

    ZigTokenIndex next = last + 1;
    ZigTokenTag tag = ast.tokens[next].tag;
    if (tag != ZIG_TOKEN_colon && indent->scopes.len &&
        zig_format_indent_last_space(indent) < zig_format_indent_current(indent))
        zig_format_indent_realize_last(indent, false);

    if ((space == ZIG_FMT_SPACE_COMMA && tag == ZIG_TOKEN_comma) ||
        (space == ZIG_FMT_SPACE_SEMICOLON && tag == ZIG_TOKEN_semicolon)) {
        StrView separator = zig_format_token_slice(source, ast, next);
        if (!zig_format_indent_write(indent, writer, *disabled_offset != SIZE_MAX, separator, ZIG_FORMAT_WRITE_TEXT))
            return false;
        zig_format_indent_enable_space(indent, (unsigned)space);
        bool ok = zig_format_render_space(indent, writer, source, ast, next, separator.len,
                                          ZIG_FMT_SPACE_NEWLINE, disabled_offset);
        indent->space_mode = false;
        return ok;
    }
    if (tag == ZIG_TOKEN_comma && (space == ZIG_FMT_SPACE_COMMA_SPACE || space == ZIG_FMT_SPACE_COMMA_MAYBE_SPACE)) {
        ZigFormatSpace after = space == ZIG_FMT_SPACE_COMMA_SPACE ? ZIG_FMT_SPACE_SPACE : ZIG_FMT_SPACE_MAYBE_SPACE;
        return zig_format_render_token(indent, writer, source, ast, next, after, disabled_offset);
    }
    return true;
}

static bool render_error_set(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigAstNode record, ZigFormatSpace space, size_t *disabled_offset);

static bool render_identifier_token(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                    ZigTokenIndex token, ZigFormatSpace space, bool preserve_primitives,
                                    bool unquote_underscore, size_t *disabled_offset);

static bool render_catch(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                         ZigAstNode record, ZigFormatSpace space, size_t *disabled_offset,
                         void *context, ZigFormatRenderChild child) {
    ZigTokenIndex token = record.main_token;
    ZigTokenIndex first = zig_ast_first_token(ast, record.data.rhs);
    bool separate = !zig_ast_tokens_same_line(source, ast, token, first) ||
                    ast.tokens[first].tag == ZIG_TOKEN_multiline_string_literal_line;
    ZigFormatSpace after = separate ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE;
    if (!child(context, record.data.lhs, ZIG_FMT_SPACE_SPACE)) return false;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok;
    if (ast.tokens[first - 1].tag == ZIG_TOKEN_pipe) {
        ok = zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_SPACE, disabled_offset) &&
             zig_format_render_token(indent, writer, source, ast, token + 1, ZIG_FMT_SPACE_NONE, disabled_offset) &&
             render_identifier_token(indent, writer, source, ast, token + 2, ZIG_FMT_SPACE_NONE,
                                     true, false, disabled_offset) &&
             zig_format_render_token(indent, writer, source, ast, token + 3, after, disabled_offset);
    } else {
        ok = zig_format_render_token(indent, writer, source, ast, token, after, disabled_offset);
    }
    if (ok) ok = child(context, record.data.rhs, space);
    zig_format_indent_pop(indent);
    return ok;
}

static bool render_field_access(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigAstNode record, ZigFormatSpace space, size_t *disabled_offset,
                                void *context, ZigFormatRenderChild child) {
    ZigTokenIndex name = record.data.rhs, dot = name - 1;
    ZigTokenIndex last = zig_ast_last_token(ast, record.data.lhs);
    bool same_line = zig_ast_tokens_same_line(source, ast, last, name);
    ZigFormatSpace after = same_line && ast.tokens[last].tag == ZIG_TOKEN_number_literal
        ? ZIG_FMT_SPACE_SPACE : ZIG_FMT_SPACE_NONE;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_FIELD, false);
    bool ok = child(context, record.data.lhs, after);
    if (ok && !same_line && !zig_format_token_range_has_comment(source, ast, last, dot))
        ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
    if (ok) {
        ok = zig_format_render_token(indent, writer, source, ast, dot, ZIG_FMT_SPACE_NONE, disabled_offset) &&
             render_identifier_token(indent, writer, source, ast, name, space, false, true, disabled_offset);
    }
    zig_format_indent_pop(indent);
    return ok;
}

static bool render_destructure(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                void *context, ZigFormatRenderChild child) {
    ZigDestructureRecord record = zig_ast_destructure_record(ast, node);
    ZigTokenIndex comptime = zig_ast_destructure_comptime(ast, record.variables.items[0]);
    if (comptime != ZIG_INDEX_NONE &&
        !zig_format_render_token(indent, writer, source, ast, comptime, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset))
        return false;
    for (size_t i = 0; i < record.variables.len; i++) {
        ZigNodeIndex variable = record.variables.items[i];
        ZigFormatSpace after = i + 1 == record.variables.len ? ZIG_FMT_SPACE_MAYBE_SPACE : ZIG_FMT_SPACE_COMMA_MAYBE_SPACE;
        ZigVarRecord declaration;
        bool ok = zig_ast_var_record(ast, variable, &declaration)
            ? zig_format_render_var_decl(indent, writer, source, ast, variable, true, after, disabled_offset, context, child)
            : child(context, variable, after);
        if (!ok) return false;
    }
    bool separate = !zig_ast_tokens_same_line(source, ast, record.equal, record.equal + 1) ||
                    ast.tokens[record.equal + 1].tag == ZIG_TOKEN_multiline_string_literal_line;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_AFTER_EQUALS, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, record.equal,
                                      separate ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE, disabled_offset) &&
              child(context, record.value, space);
    zig_format_indent_pop(indent);
    return ok;
}

static ZigTokenIndex canonical_builtin(StrView source, ZigAstView ast, ZigTokenIndex token, size_t params) {
    if (params != 1) return token;
    StrView lexeme = zig_ast_token_slice(source, ast, token);
    int kind = zig_format_cast_kind(sv_sub(lexeme, 1, lexeme.len));
    if (kind < 0) return token;
    ZigTokenIndex casts[] = {ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
    casts[kind] = token;
    size_t before = 0;
    for (ZigTokenIndex previous = token; previous >= 2;) {
        previous -= 2;
        if (ast.tokens[previous].tag != ZIG_TOKEN_builtin) break;
        lexeme = zig_ast_token_slice(source, ast, previous);
        kind = zig_format_cast_kind(sv_sub(lexeme, 1, lexeme.len));
        if (kind < 0) break;
        if (casts[kind] != ZIG_INDEX_NONE ||
            zig_format_token_range_has_comment(source, ast, previous, previous + 2)) return token;
        casts[kind] = previous;
        before++;
    }
    for (ZigTokenIndex next = token + 2; next < ast.token_count; next += 2) {
        if (zig_format_token_range_has_comment(source, ast, next - 2, next)) return token;
        if (ast.tokens[next].tag != ZIG_TOKEN_builtin) break;
        lexeme = zig_ast_token_slice(source, ast, next);
        kind = zig_format_cast_kind(sv_sub(lexeme, 1, lexeme.len));
        if (kind < 0) break;
        if (casts[kind] != ZIG_INDEX_NONE) return token;
        casts[kind] = next;
    }
    for (size_t i = 0; i < sizeof(casts) / sizeof(*casts); i++) {
        if (casts[i] == ZIG_INDEX_NONE) continue;
        if (!before) return casts[i];
        before--;
    }
    return token;
}

ZigFormatExpressionResult zig_format_render_common_expression(
    ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast, ZigNodeIndex node,
    ZigFormatSpace space, size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    ZigAstNode record = ast.nodes[node];
    ZigTokenIndex token = record.main_token;
    bool ok;
    switch (record.tag) {
        case ZIG_NODE_number_literal:
        case ZIG_NODE_char_literal:
        case ZIG_NODE_unreachable_literal:
        case ZIG_NODE_anyframe_literal:
        case ZIG_NODE_string_literal:
            ok = zig_format_render_token(indent, writer, source, ast, token, space, disabled_offset);
            break;
        case ZIG_NODE_error_union:
        case ZIG_NODE_switch_range:
        case ZIG_NODE_for_range:
            ok = child(context, record.data.lhs, ZIG_FMT_SPACE_NONE);
            if (!ok) break;
            if (record.tag == ZIG_NODE_for_range && record.data.rhs == ZIG_INDEX_NONE) {
                ok = zig_format_render_token(indent, writer, source, ast, token, space, disabled_offset);
                break;
            }
            ok = zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                 child(context, record.data.rhs, space);
            break;
        case ZIG_NODE_assign:
        case ZIG_NODE_assign_bit_and:
        case ZIG_NODE_assign_bit_or:
        case ZIG_NODE_assign_shl:
        case ZIG_NODE_assign_shl_sat:
        case ZIG_NODE_assign_shr:
        case ZIG_NODE_assign_bit_xor:
        case ZIG_NODE_assign_div:
        case ZIG_NODE_assign_sub:
        case ZIG_NODE_assign_sub_wrap:
        case ZIG_NODE_assign_sub_sat:
        case ZIG_NODE_assign_mod:
        case ZIG_NODE_assign_add:
        case ZIG_NODE_assign_add_wrap:
        case ZIG_NODE_assign_add_sat:
        case ZIG_NODE_assign_mul:
        case ZIG_NODE_assign_mul_wrap:
        case ZIG_NODE_assign_mul_sat:
        case ZIG_NODE_add:
        case ZIG_NODE_add_wrap:
        case ZIG_NODE_add_sat:
        case ZIG_NODE_array_cat:
        case ZIG_NODE_array_mult:
        case ZIG_NODE_bang_equal:
        case ZIG_NODE_bit_and:
        case ZIG_NODE_bit_or:
        case ZIG_NODE_shl:
        case ZIG_NODE_shl_sat:
        case ZIG_NODE_shr:
        case ZIG_NODE_bit_xor:
        case ZIG_NODE_bool_and:
        case ZIG_NODE_bool_or:
        case ZIG_NODE_div:
        case ZIG_NODE_equal_equal:
        case ZIG_NODE_greater_or_equal:
        case ZIG_NODE_greater_than:
        case ZIG_NODE_less_or_equal:
        case ZIG_NODE_less_than:
        case ZIG_NODE_merge_error_sets:
        case ZIG_NODE_mod:
        case ZIG_NODE_mul:
        case ZIG_NODE_mul_wrap:
        case ZIG_NODE_mul_sat:
        case ZIG_NODE_sub:
        case ZIG_NODE_sub_wrap:
        case ZIG_NODE_sub_sat:
        case ZIG_NODE_orelse_:
        {
            ok = child(context, record.data.lhs, ZIG_FMT_SPACE_SPACE);
            if (!ok) break;
            ZigNodeTag assignment;
            ZigFormatIndentKind kind = zig_parse_assignment_tag(ast.tokens[token].tag, &assignment)
                ? ZIG_FORMAT_INDENT_AFTER_EQUALS : ZIG_FORMAT_INDENT_BINOP;
            zig_format_indent_push(indent, kind, false);
            bool separate = !zig_ast_tokens_same_line(source, ast, token, token + 1) ||
                            ast.tokens[token + 1].tag == ZIG_TOKEN_multiline_string_literal_line;
            ok = zig_format_render_token(indent, writer, source, ast, token,
                                         separate ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE, disabled_offset) &&
                 child(context, record.data.rhs, space);
            zig_format_indent_pop(indent);
            break;
        }
        case ZIG_NODE_bit_not:
        case ZIG_NODE_bool_not:
        case ZIG_NODE_negation:
        case ZIG_NODE_negation_wrap:
        case ZIG_NODE_optional_type:
        case ZIG_NODE_address_of:
        case ZIG_NODE_try_:
        case ZIG_NODE_resume_: {
            ZigFormatSpace after = record.tag == ZIG_NODE_try_ || record.tag == ZIG_NODE_resume_
                ? ZIG_FMT_SPACE_MAYBE_SPACE : ZIG_FMT_SPACE_NONE;
            ok = zig_format_render_token(indent, writer, source, ast, token, after, disabled_offset) &&
                 child(context, record.data.lhs, space);
            break;
        }
        case ZIG_NODE_builtin_call_two:
        case ZIG_NODE_builtin_call_two_comma:
        case ZIG_NODE_builtin_call:
        case ZIG_NODE_builtin_call_comma: {
            ZigNodeIndex buffer[2];
            ZigNodeSlice params;
            ok = zig_ast_builtin_parameters(ast, node, buffer, &params);
            if (ok) {
                ZigTokenIndex name = canonical_builtin(source, ast, token, params.len);
                ok = zig_format_render_token(indent, writer, source, ast, name, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                     zig_format_render_arguments(indent, writer, source, ast, name + 1, params, space,
                                                 disabled_offset, context, child);
            }
            break;
        }
        case ZIG_NODE_call_one:
        case ZIG_NODE_call_one_comma:
        case ZIG_NODE_call:
        case ZIG_NODE_call_comma: {
            ZigNodeIndex buffer[1];
            ZigCallRecord call;
            ok = zig_ast_call_record(ast, node, buffer, &call) &&
                 child(context, call.callee, ZIG_FMT_SPACE_NONE) &&
                 zig_format_render_arguments(indent, writer, source, ast, call.paren, call.params, space,
                                             disabled_offset, context, child);
            break;
        }
        case ZIG_NODE_identifier:
            ok = render_identifier_token(indent, writer, source, ast, token, space, true, false, disabled_offset);
            break;
        case ZIG_NODE_enum_literal:
        case ZIG_NODE_error_value: {
            bool error = record.tag == ZIG_NODE_error_value;
            ZigTokenIndex name = error ? token + 2 : token;
            ok = (!error || zig_format_render_token(indent, writer, source, ast, token,
                                                    ZIG_FMT_SPACE_NONE, disabled_offset)) &&
                 zig_format_render_token(indent, writer, source, ast, name - 1, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                 render_identifier_token(indent, writer, source, ast, name, space, false, true, disabled_offset);
            break;
        }
        case ZIG_NODE_errdefer_:
            ok = zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset);
            if (ok && record.data.lhs != ZIG_INDEX_NONE) {
                ZigTokenIndex payload = record.data.lhs;
                ok = zig_format_render_token(indent, writer, source, ast, payload - 1, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                     render_identifier_token(indent, writer, source, ast, payload, ZIG_FMT_SPACE_NONE,
                                             true, false, disabled_offset) &&
                     zig_format_render_token(indent, writer, source, ast, payload + 1,
                                             ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset);
            }
            if (ok) ok = child(context, record.data.rhs, space);
            break;
        case ZIG_NODE_defer_:
        case ZIG_NODE_comptime_:
        case ZIG_NODE_nosuspend_:
        case ZIG_NODE_suspend_:
            ok = zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset) &&
                 child(context, record.data.lhs, space);
            break;
        case ZIG_NODE_break_:
        case ZIG_NODE_continue_: {
            ZigTokenIndex label = record.data.lhs;
            ZigNodeIndex target = record.data.rhs;
            ZigFormatSpace before_target = target != ZIG_INDEX_NONE ? ZIG_FMT_SPACE_MAYBE_SPACE : space;
            ok = zig_format_render_token(indent, writer, source, ast, token,
                                         label != ZIG_INDEX_NONE ? ZIG_FMT_SPACE_SPACE : before_target, disabled_offset);
            if (ok && label != ZIG_INDEX_NONE)
                ok = zig_format_render_token(indent, writer, source, ast, label - 1, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                     render_identifier_token(indent, writer, source, ast, label, before_target, false, true, disabled_offset);
            if (ok && target != ZIG_INDEX_NONE) ok = child(context, target, space);
            break;
        }
        case ZIG_NODE_anyframe_type:
            ok = zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                 zig_format_render_token(indent, writer, source, ast, token + 1, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                 child(context, record.data.rhs, space);
            break;
        case ZIG_NODE_catch_:
            ok = render_catch(indent, writer, source, ast, record, space, disabled_offset, context, child);
            break;
        case ZIG_NODE_field_access:
            ok = render_field_access(indent, writer, source, ast, record, space, disabled_offset, context, child);
            break;
        case ZIG_NODE_assign_destructure:
            ok = render_destructure(indent, writer, source, ast, node, space, disabled_offset, context, child);
            break;
        case ZIG_NODE_error_set_decl:
            ok = render_error_set(indent, writer, source, ast, record, space, disabled_offset);
            break;
        case ZIG_NODE_multiline_string_literal:
            ok = render_multiline_string(indent, writer, source, ast, record, space, disabled_offset);
            break;
        case ZIG_NODE_deref:
            ok = child(context, record.data.lhs, ZIG_FMT_SPACE_NONE) &&
                 zig_format_render_token(indent, writer, source, ast, token, space, disabled_offset);
            break;
        case ZIG_NODE_unwrap_optional:
            ok = child(context, record.data.lhs, ZIG_FMT_SPACE_NONE) &&
                 zig_format_render_token(indent, writer, source, ast, record.data.rhs - 1,
                                         ZIG_FMT_SPACE_NONE, disabled_offset) &&
                 zig_format_render_token(indent, writer, source, ast, record.data.rhs, space, disabled_offset);
            break;
        case ZIG_NODE_return_:
            if (record.data.lhs == ZIG_INDEX_NONE) {
                ok = zig_format_render_token(indent, writer, source, ast, token, space, disabled_offset);
            } else {
                ok = zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset) &&
                     child(context, record.data.lhs, space);
            }
            break;
        case ZIG_NODE_grouped_expression:
            zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
            ok = zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_NONE, disabled_offset) &&
                 child(context, record.data.lhs, ZIG_FMT_SPACE_NONE);
            zig_format_indent_pop(indent);
            if (ok) ok = zig_format_render_token(indent, writer, source, ast, record.data.rhs, space, disabled_offset);
            break;
        default: return ZIG_FORMAT_EXPRESSION_UNHANDLED;
    }
    return ok ? ZIG_FORMAT_EXPRESSION_RENDERED : ZIG_FORMAT_EXPRESSION_FAILED;
}


static bool render_identifier_token(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                    ZigTokenIndex token, ZigFormatSpace space, bool preserve_primitives,
                                    bool unquote_underscore, size_t *disabled_offset) {
    StrView lexeme = zig_format_token_slice(source, ast, token);
    if (lexeme.len < 3 || lexeme.ptr[0] != '@')
        return zig_format_render_token(indent, writer, source, ast, token, space, disabled_offset);
    StrView contents = sv_sub(lexeme, 2, lexeme.len - 3);
    bool unquote = zig_format_can_unquote(contents, preserve_primitives, unquote_underscore);
    return zig_format_render_identifier(indent, writer, *disabled_offset != SIZE_MAX, contents, unquote) &&
           zig_format_render_space(indent, writer, source, ast, token, lexeme.len, space, disabled_offset);
}

bool zig_format_render_block(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                             void *context, ZigFormatRenderChild statement) {
    ZigNodeIndex buffer[2];
    ZigNodeSlice statements;
    if (!zig_ast_block_statements(ast, node, buffer, &statements)) return false;
    ZigTokenIndex brace = ast.nodes[node].main_token;
    const ZigTokenTag label[] = {ZIG_TOKEN_identifier, ZIG_TOKEN_colon};
    if (zig_ast_preceded_by(ast, brace, label, 2)) {
        if (!render_identifier_token(indent, writer, source, ast, brace - 2, ZIG_FMT_SPACE_NONE,
                                     false, true, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, brace - 1,
                                     ZIG_FMT_SPACE_SPACE, disabled_offset)) return false;
    }

    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, brace,
                                      statements.len ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_NONE, disabled_offset);
    for (size_t i = 0; ok && i < statements.len; i++) {
        ZigNodeIndex stmt = statements.items[i];
        if (i && zig_format_token_has_blank_line(source, ast, zig_ast_first_token(ast, stmt))) {
            ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
            if (!ok) break;
        }
        zig_format_indent_push_space(indent, ZIG_FMT_SPACE_SEMICOLON);
        ok = statement(context, stmt, ZIG_FMT_SPACE_SEMICOLON);
        zig_format_indent_pop_space(indent);
    }
    zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, zig_ast_last_token(ast, node),
                                         space, disabled_offset);
}

bool zig_format_render_var_decl(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigNodeIndex node, bool ignore_comptime, ZigFormatSpace space,
                                size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    ZigVarRecord declaration;
    if (!zig_ast_var_record(ast, node, &declaration)) return false;
    ZigDeclModifiers modifiers = zig_ast_decl_modifiers(ast, declaration.token, false);
    const ZigTokenIndex prefix[] = {modifiers.visibility, modifiers.linkage, modifiers.library,
                                    modifiers.threadlocal_token,
                                    ignore_comptime ? ZIG_INDEX_NONE : modifiers.comptime_token, declaration.token};
    for (size_t i = 0; i < sizeof(prefix) / sizeof(*prefix); i++) {
        if (prefix[i] != ZIG_INDEX_NONE &&
            !zig_format_render_token(indent, writer, source, ast, prefix[i], ZIG_FMT_SPACE_SPACE, disabled_offset))
            return false;
    }

    const ZigNodeIndex components[] = {declaration.type, declaration.align, declaration.addrspace,
                                       declaration.section, declaration.init};
    size_t remaining = 0;
    for (size_t i = 0; i < sizeof(components) / sizeof(*components); i++) {
        if (components[i] != ZIG_INDEX_NONE) remaining++;
    }
    ZigFormatSpace after_name = !remaining ? space :
        declaration.type != ZIG_INDEX_NONE ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_SPACE;
    if (!render_identifier_token(indent, writer, source, ast, declaration.token + 1, after_name,
                                 true, false, disabled_offset)) return false;

    if (declaration.type != ZIG_INDEX_NONE) {
        if (!zig_format_render_token(indent, writer, source, ast, declaration.token + 2,
                                     ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset) ||
            !child(context, declaration.type, --remaining ? ZIG_FMT_SPACE_SPACE : space)) return false;
    }

    for (size_t i = 1; i <= 3; i++) {
        ZigNodeIndex component = components[i];
        if (component == ZIG_INDEX_NONE) continue;
        ZigTokenIndex left = zig_ast_first_token(ast, component) - 1;
        ZigTokenIndex right = zig_ast_last_token(ast, component) + 1;
        if (!zig_format_render_token(indent, writer, source, ast, left - 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, left, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !child(context, component, ZIG_FMT_SPACE_NONE) ||
            !zig_format_render_token(indent, writer, source, ast, right,
                                     --remaining ? ZIG_FMT_SPACE_SPACE : space, disabled_offset)) return false;
    }

    if (declaration.init == ZIG_INDEX_NONE) return true;
    ZigTokenIndex equal = zig_ast_first_token(ast, declaration.init) - 1;
    bool separate = !zig_ast_tokens_same_line(source, ast, equal, equal + 1) ||
                    ast.tokens[equal + 1].tag == ZIG_TOKEN_multiline_string_literal_line;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_AFTER_EQUALS, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, equal,
                                      separate ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE, disabled_offset) &&
              child(context, declaration.init, space);
    zig_format_indent_pop(indent);
    return ok;
}


static bool follows_comma(ZigAstView ast, ZigTokenIndex token) {
    return (size_t)token + 1 < ast.token_count && ast.tokens[token + 1].tag == ZIG_TOKEN_comma;
}

static bool render_child_comma(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                               ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                               void *context, ZigFormatRenderChild child) {
    ZigTokenIndex last = zig_ast_last_token(ast, node);
    bool comma = space != ZIG_FMT_SPACE_COMMA && follows_comma(ast, last);
    return child(context, node, comma ? ZIG_FMT_SPACE_NONE : space) &&
           (!comma || zig_format_render_token(indent, writer, source, ast, last + 1, space, disabled_offset));
}

bool zig_format_render_field(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, bool tuple, bool enum_field, ZigFormatSpace space,
                             size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    ZigFieldRecord field;
    if (!zig_ast_field_record(ast, node, &field)) return false;
    if (!tuple && zig_ast_tuple_to_named(ast, field.type, field.tuple_like)) {
        field.type = ZIG_INDEX_NONE;
        field.tuple_like = false;
    }
    ZigTokenIndex comptime = zig_ast_field_comptime(ast, field.token);
    if (comptime != ZIG_INDEX_NONE &&
        !zig_format_render_token(indent, writer, source, ast, comptime, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset))
        return false;

    if (!field.tuple_like) {
        bool terminal = field.type == ZIG_INDEX_NONE && field.align == ZIG_INDEX_NONE && field.value == ZIG_INDEX_NONE;
        bool comma = terminal && space != ZIG_FMT_SPACE_COMMA && follows_comma(ast, field.token);
        ZigFormatSpace after = terminal ? (comma ? ZIG_FMT_SPACE_NONE : space) :
            field.type != ZIG_INDEX_NONE ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_SPACE;
        if (!render_identifier_token(indent, writer, source, ast, field.token, after, false,
                                     !enum_field, disabled_offset)) return false;
        if (terminal)
            return !comma || zig_format_render_token(indent, writer, source, ast, field.token + 1, space, disabled_offset);
    }
    if (field.type != ZIG_INDEX_NONE) {
        if (!field.tuple_like &&
            !zig_format_render_token(indent, writer, source, ast, field.token + 1,
                                     ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset)) return false;
        if (field.align == ZIG_INDEX_NONE && field.value == ZIG_INDEX_NONE)
            return render_child_comma(indent, writer, source, ast, field.type, space, disabled_offset, context, child);
        if (!child(context, field.type, ZIG_FMT_SPACE_SPACE)) return false;
    }
    if (field.align != ZIG_INDEX_NONE) {
        ZigTokenIndex left = zig_ast_first_token(ast, field.align) - 1;
        ZigTokenIndex right = zig_ast_last_token(ast, field.align) + 1;
        bool terminal = field.value == ZIG_INDEX_NONE;
        bool comma = terminal && space != ZIG_FMT_SPACE_COMMA && follows_comma(ast, right);
        ZigFormatSpace after = terminal ? (comma ? ZIG_FMT_SPACE_NONE : space) : ZIG_FMT_SPACE_SPACE;
        if (!zig_format_render_token(indent, writer, source, ast, left - 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, left, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !child(context, field.align, ZIG_FMT_SPACE_NONE) ||
            !zig_format_render_token(indent, writer, source, ast, right, after, disabled_offset)) return false;
        if (terminal)
            return !comma || zig_format_render_token(indent, writer, source, ast, right + 1, space, disabled_offset);
    }
    if (field.value == ZIG_INDEX_NONE) return true;

    ZigTokenIndex equal = zig_ast_first_token(ast, field.value) - 1;
    bool separate = !zig_ast_tokens_same_line(source, ast, equal, equal + 1) ||
                    ast.tokens[equal + 1].tag == ZIG_TOKEN_multiline_string_literal_line;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_AFTER_EQUALS, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, equal,
                                      separate ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE, disabled_offset);
    ZigTokenIndex last = zig_ast_last_token(ast, field.value);
    bool comma = separate && follows_comma(ast, last);
    if (ok && separate) ok = child(context, field.value, comma ? ZIG_FMT_SPACE_NONE : space);
    zig_format_indent_pop(indent);
    if (!ok) return false;
    if (!separate)
        return render_child_comma(indent, writer, source, ast, field.value, space, disabled_offset, context, child);
    return !comma || zig_format_render_token(indent, writer, source, ast, last + 1,
                                             ZIG_FMT_SPACE_NEWLINE, disabled_offset);
}

static bool slice_operator_space(ZigNodeTag tag) {
    switch (tag) {
        case ZIG_NODE_catch_:
        case ZIG_NODE_add:
        case ZIG_NODE_add_wrap:
        case ZIG_NODE_array_cat:
        case ZIG_NODE_array_mult:
        case ZIG_NODE_assign:
        case ZIG_NODE_assign_bit_and:
        case ZIG_NODE_assign_bit_or:
        case ZIG_NODE_assign_shl:
        case ZIG_NODE_assign_shr:
        case ZIG_NODE_assign_bit_xor:
        case ZIG_NODE_assign_div:
        case ZIG_NODE_assign_sub:
        case ZIG_NODE_assign_sub_wrap:
        case ZIG_NODE_assign_mod:
        case ZIG_NODE_assign_add:
        case ZIG_NODE_assign_add_wrap:
        case ZIG_NODE_assign_mul:
        case ZIG_NODE_assign_mul_wrap:
        case ZIG_NODE_bang_equal:
        case ZIG_NODE_bit_and:
        case ZIG_NODE_bit_or:
        case ZIG_NODE_shl:
        case ZIG_NODE_shr:
        case ZIG_NODE_bit_xor:
        case ZIG_NODE_bool_and:
        case ZIG_NODE_bool_or:
        case ZIG_NODE_div:
        case ZIG_NODE_equal_equal:
        case ZIG_NODE_error_union:
        case ZIG_NODE_greater_or_equal:
        case ZIG_NODE_greater_than:
        case ZIG_NODE_less_or_equal:
        case ZIG_NODE_less_than:
        case ZIG_NODE_merge_error_sets:
        case ZIG_NODE_mod:
        case ZIG_NODE_mul:
        case ZIG_NODE_mul_wrap:
        case ZIG_NODE_sub:
        case ZIG_NODE_sub_wrap:
        case ZIG_NODE_orelse_: return true;
        default: return false;
    }
}

bool zig_format_render_array_type(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                  ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                  void *context, ZigFormatRenderChild child, ZigFormatMultiline multiline) {
    ZigArrayTypeRecord array;
    if (!zig_ast_array_type_record(ast, node, &array)) return false;
    ZigTokenIndex right = zig_ast_first_token(ast, array.element) - 1;
    bool one_line = zig_ast_tokens_same_line(source, ast, array.bracket, right) &&
                    !multiline(context, array.count) &&
                    (array.sentinel == ZIG_INDEX_NONE || !multiline(context, array.sentinel));
    ZigFormatSpace inner = one_line ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_NEWLINE;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, array.bracket, inner, disabled_offset) &&
              child(context, array.count, inner);
    if (ok && array.sentinel != ZIG_INDEX_NONE) {
        ZigTokenIndex colon = zig_ast_first_token(ast, array.sentinel) - 1;
        ok = zig_format_render_token(indent, writer, source, ast, colon, inner, disabled_offset) &&
             child(context, array.sentinel, inner);
    }
    zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, right, ZIG_FMT_SPACE_NONE, disabled_offset) &&
           child(context, array.element, space);
}

bool zig_format_render_slice(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                             void *context, ZigFormatRenderChild child) {
    ZigSliceRecord slice;
    if (!zig_ast_slice_record(ast, node, &slice)) return false;
    bool spaced = slice_operator_space(ast.nodes[slice.start].tag) ||
                  (slice.end != ZIG_INDEX_NONE && slice_operator_space(ast.nodes[slice.end].tag));
    ZigFormatSpace before_sentinel = slice.sentinel != ZIG_INDEX_NONE ? ZIG_FMT_SPACE_SPACE : ZIG_FMT_SPACE_NONE;
    ZigFormatSpace after_dots = slice.end == ZIG_INDEX_NONE ? before_sentinel :
        spaced ? ZIG_FMT_SPACE_MAYBE_SPACE : ZIG_FMT_SPACE_NONE;
    if (!child(context, slice.sliced, ZIG_FMT_SPACE_NONE) ||
        !zig_format_render_token(indent, writer, source, ast, slice.bracket, ZIG_FMT_SPACE_NONE, disabled_offset) ||
        !child(context, slice.start, spaced ? ZIG_FMT_SPACE_SPACE : ZIG_FMT_SPACE_NONE) ||
        !zig_format_render_token(indent, writer, source, ast, zig_ast_last_token(ast, slice.start) + 1,
                                 after_dots, disabled_offset)) return false;
    if (slice.end != ZIG_INDEX_NONE && !child(context, slice.end, before_sentinel)) return false;
    if (slice.sentinel != ZIG_INDEX_NONE) {
        ZigTokenIndex colon = zig_ast_first_token(ast, slice.sentinel) - 1;
        if (!zig_format_render_token(indent, writer, source, ast, colon, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !child(context, slice.sentinel, ZIG_FMT_SPACE_NONE)) return false;
    }
    return zig_format_render_token(indent, writer, source, ast, zig_ast_last_token(ast, node), space, disabled_offset);
}

bool zig_format_render_pointer(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                               ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                               void *context, ZigFormatRenderChild child) {
    ZigPtrRecord ptr;
    if (!zig_ast_ptr_record(ast, node, &ptr)) return false;
    ZigPointerModifiers modifiers = zig_ast_pointer_modifiers(ast, ptr.token, ptr.align, ptr.addrspace,
                                                               ptr.sentinel, ptr.bit_end, ptr.child);
    if (modifiers.size == ZIG_POINTER_ONE && ast.tokens[ptr.token].tag == ZIG_TOKEN_asterisk_asterisk &&
        ptr.token == ast.nodes[ptr.child].main_token)
        return child(context, ptr.child, space);

    unsigned prefix_count;
    switch (modifiers.size) {
        case ZIG_POINTER_ONE: prefix_count = 1; break;
        case ZIG_POINTER_MANY: prefix_count = 3; break;
        case ZIG_POINTER_SLICE: prefix_count = 2; break;
        case ZIG_POINTER_C: prefix_count = 4; break;
        default: return false;
    }
    for (unsigned i = 0; i < prefix_count; i++) {
        if (!zig_format_render_token(indent, writer, source, ast, ptr.token + i, ZIG_FMT_SPACE_NONE, disabled_offset))
            return false;
    }
    if (ptr.sentinel != ZIG_INDEX_NONE && (modifiers.size == ZIG_POINTER_MANY || modifiers.size == ZIG_POINTER_SLICE)) {
        if (!child(context, ptr.sentinel, ZIG_FMT_SPACE_NONE) ||
            !zig_format_render_token(indent, writer, source, ast, zig_ast_last_token(ast, ptr.sentinel) + 1,
                                     ZIG_FMT_SPACE_NONE, disabled_offset)) return false;
    }

    const uint32_t qualifiers[] = {modifiers.allowzero, ptr.align, ptr.addrspace,
                                   modifiers.const_token, modifiers.volatile_token};
    size_t remaining = 0;
    for (size_t i = 0; i < sizeof(qualifiers) / sizeof(*qualifiers); i++) {
        if (qualifiers[i] != ZIG_INDEX_NONE) remaining++;
    }
    ZigFormatSpace final = ast.tokens[zig_ast_first_token(ast, ptr.child)].tag == ZIG_TOKEN_multiline_string_literal_line
        ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_SPACE;
    for (size_t i = 0; i < sizeof(qualifiers) / sizeof(*qualifiers); i++) {
        uint32_t qualifier = qualifiers[i];
        if (qualifier == ZIG_INDEX_NONE) continue;
        ZigFormatSpace after = --remaining ? ZIG_FMT_SPACE_SPACE : final;
        if (i != 1 && i != 2) {
            if (!zig_format_render_token(indent, writer, source, ast, qualifier, after, disabled_offset)) return false;
            continue;
        }

        ZigTokenIndex first = zig_ast_first_token(ast, qualifier);
        if (!zig_format_render_token(indent, writer, source, ast, first - 2, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, first - 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !child(context, qualifier, ZIG_FMT_SPACE_NONE)) return false;
        ZigNodeIndex last = qualifier;
        if (i == 1 && ptr.bit_start != ZIG_INDEX_NONE) {
            const ZigNodeIndex bounds[] = {ptr.bit_start, ptr.bit_end};
            for (size_t j = 0; j < sizeof(bounds) / sizeof(*bounds); j++) {
                last = bounds[j];
                if (!zig_format_render_token(indent, writer, source, ast, zig_ast_first_token(ast, last) - 1,
                                             ZIG_FMT_SPACE_NONE, disabled_offset) ||
                    !child(context, last, ZIG_FMT_SPACE_NONE)) return false;
            }
        }
        if (!zig_format_render_token(indent, writer, source, ast, zig_ast_last_token(ast, last) + 1,
                                     after, disabled_offset)) return false;
    }
    return child(context, ptr.child, space);
}

static bool render_asm_operand(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child) {
    ZigAstNode operand = ast.nodes[node];
    ZigTokenIndex name = operand.main_token;
    if (!zig_format_render_token(indent, writer, source, ast, name - 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
        !render_identifier_token(indent, writer, source, ast, name, ZIG_FMT_SPACE_NONE, false, true, disabled_offset) ||
        !zig_format_render_token(indent, writer, source, ast, name + 1, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
        !zig_format_render_token(indent, writer, source, ast, name + 2, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
        !zig_format_render_token(indent, writer, source, ast, name + 3, ZIG_FMT_SPACE_NONE, disabled_offset))
        return false;

    if (operand.tag == ZIG_NODE_asm_output) {
        if (ast.tokens[name + 4].tag != ZIG_TOKEN_arrow) {
            return render_identifier_token(indent, writer, source, ast, name + 4, ZIG_FMT_SPACE_NONE,
                                           false, true, disabled_offset) &&
                   zig_format_render_token(indent, writer, source, ast, name + 5, space, disabled_offset);
        }
        if (!zig_format_render_token(indent, writer, source, ast, name + 4,
                                     ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset)) return false;
    }
    return child(context, operand.data.lhs, ZIG_FMT_SPACE_NONE) &&
           zig_format_render_token(indent, writer, source, ast, operand.data.rhs, space, disabled_offset);
}

static size_t asm_colons(StrView source, ZigAstView ast, ZigAsmRecord assembly, size_t outputs,
                         ZigTokenIndex colons[3]) {
    colons[0] = zig_ast_last_token(ast, assembly.template_expr) + 1;
    if (colons[0] == assembly.rparen) return 0;

    size_t count = 0;
    if (outputs) {
        colons[1] = zig_ast_last_token(ast, assembly.items.items[outputs - 1]) + 1;
        if (ast.tokens[colons[1]].tag == ZIG_TOKEN_comma) colons[1]++;
        count = 1;
    } else {
        colons[1] = colons[0] + 1;
        if (zig_format_token_range_has_comment(source, ast, colons[0], colons[1])) count = 1;
    }
    if (colons[1] == assembly.rparen) return count;
    if (outputs < assembly.items.len || zig_format_token_range_has_comment(source, ast, colons[1], colons[1] + 1))
        count = 2;
    if (assembly.clobbers != ZIG_INDEX_NONE) {
        colons[2] = zig_ast_first_token(ast, assembly.clobbers) - 1;
        count = 3;
    }
    return count;
}

static bool render_asm_operands(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigTokenIndex colon, const ZigNodeIndex *items, size_t count,
                                size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    if (!zig_format_render_token(indent, writer, source, ast, colon,
                                 count ? ZIG_FMT_SPACE_SPACE : ZIG_FMT_SPACE_NEWLINE, disabled_offset))
        return false;
    if (!count) return true;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, true);
    bool ok = true;
    for (size_t i = 0; ok && i + 1 < count; i++) {
        ZigTokenIndex next = zig_ast_first_token(ast, items[i + 1]);
        ok = render_asm_operand(indent, writer, source, ast, items[i], ZIG_FMT_SPACE_NONE,
                                disabled_offset, context, child) &&
             zig_format_render_token(indent, writer, source, ast, next - 1, ZIG_FMT_SPACE_NEWLINE, disabled_offset);
        if (ok && zig_format_token_has_blank_line(source, ast, next))
            ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
    }
    if (ok) {
        zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
        ok = render_asm_operand(indent, writer, source, ast, items[count - 1], ZIG_FMT_SPACE_COMMA,
                                disabled_offset, context, child);
        zig_format_indent_pop_space(indent);
    }
    zig_format_indent_pop(indent);
    return ok;
}

bool zig_format_render_asm(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                           ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                           void *context, ZigFormatRenderChild child) {
    ZigAsmRecord assembly;
    if (!zig_ast_asm_record(ast, node, &assembly)) return false;
    if (!zig_format_render_token(indent, writer, source, ast, assembly.token, ZIG_FMT_SPACE_SPACE, disabled_offset))
        return false;
    ZigTokenIndex volatile_token = zig_ast_asm_volatile(ast, assembly.token);
    if (volatile_token != ZIG_INDEX_NONE &&
        !zig_format_render_token(indent, writer, source, ast, volatile_token, ZIG_FMT_SPACE_SPACE, disabled_offset))
        return false;
    ZigTokenIndex left = (volatile_token == ZIG_INDEX_NONE ? assembly.token : volatile_token) + 1;
    if (!zig_format_render_token(indent, writer, source, ast, left, ZIG_FMT_SPACE_NONE, disabled_offset)) return false;

    size_t outputs = zig_ast_asm_outputs(ast, assembly.items);
    ZigTokenIndex colons[3] = {0};
    size_t count = asm_colons(source, ast, assembly, outputs, colons);
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, true);
    bool ok;
    if (!assembly.items.len && assembly.clobbers != ZIG_INDEX_NONE) {
        ZigTokenIndex first = zig_ast_first_token(ast, assembly.clobbers);
        ok = child(context, assembly.template_expr, ZIG_FMT_SPACE_SPACE) &&
             zig_format_render_token(indent, writer, source, ast, first - 3, ZIG_FMT_SPACE_NONE, disabled_offset) &&
             zig_format_render_token(indent, writer, source, ast, first - 2, ZIG_FMT_SPACE_NONE, disabled_offset) &&
             zig_format_render_token(indent, writer, source, ast, first - 1, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset) &&
             child(context, assembly.clobbers, ZIG_FMT_SPACE_NONE);
    } else if (!assembly.items.len && !count) {
        ok = child(context, assembly.template_expr, ZIG_FMT_SPACE_NONE);
    } else {
        ok = child(context, assembly.template_expr, ZIG_FMT_SPACE_NEWLINE);
        if (ok) {
            zig_format_indent_realize_last(indent, true);
            size_t delta = indent->indent_delta;
            zig_format_indent_set_delta(indent, 2);
            if (count >= 1)
                ok = render_asm_operands(indent, writer, source, ast, colons[0], assembly.items.items, outputs,
                                         disabled_offset, context, child);
            if (ok && count >= 2) {
                const ZigNodeIndex *inputs = outputs ? assembly.items.items + outputs : assembly.items.items;
                ok = render_asm_operands(indent, writer, source, ast, colons[1], inputs, assembly.items.len - outputs,
                                         disabled_offset, context, child);
            }
            if (ok && count >= 3) {
                ok = zig_format_render_token(indent, writer, source, ast, colons[2],
                                             ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset) &&
                     child(context, assembly.clobbers, ZIG_FMT_SPACE_NONE);
                if (ok) zig_format_indent_realize_last(indent, true);
            }
            zig_format_indent_set_delta(indent, delta);
        }
    }
    zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, assembly.rparen, space, disabled_offset);
}

bool zig_format_render_arguments(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                 ZigTokenIndex left, ZigNodeSlice arguments, ZigFormatSpace space,
                                 size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    ZigTokenIndex after_last = arguments.len ? zig_ast_last_token(ast, arguments.items[arguments.len - 1]) + 1 : left + 1;
    bool multiline = arguments.len && ast.tokens[after_last].tag == ZIG_TOKEN_comma;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, left,
                                      multiline ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_NONE, disabled_offset);
    for (size_t i = 0; ok && i < arguments.len; i++) {
        ZigNodeIndex argument = arguments.items[i];
        bool last = i + 1 == arguments.len;
        if (multiline && last) {
            zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
            ok = child(context, argument, ZIG_FMT_SPACE_COMMA);
            zig_format_indent_pop_space(indent);
            break;
        }
        ok = child(context, argument, ZIG_FMT_SPACE_NONE);
        if (!ok || last) continue;
        ZigTokenIndex comma = zig_ast_last_token(ast, argument) + 1;
        ok = zig_format_render_token(indent, writer, source, ast, comma,
                                     multiline ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset);
        if (ok && multiline && zig_format_token_has_blank_line(source, ast, zig_ast_first_token(ast, arguments.items[i + 1])))
            ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
    }
    zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, after_last + (multiline ? 1 : 0),
                                         space, disabled_offset);
}

bool zig_format_render_struct_init(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child) {
    ZigNodeIndex storage[2];
    ZigInitRecord init;
    if (!zig_ast_init_record(ast, node, storage, false, &init)) return false;
    if (init.type != ZIG_INDEX_NONE) {
        if (!child(context, init.type, ZIG_FMT_SPACE_NONE)) return false;
    } else if (!zig_format_render_token(indent, writer, source, ast, init.brace - 1,
                                        ZIG_FMT_SPACE_NONE, disabled_offset)) {
        return false;
    }

    ZigTokenIndex right = init.items.len ? zig_ast_last_token(ast, node) : init.brace + 1;
    bool multiline = init.items.len && (ast.tokens[right - 1].tag == ZIG_TOKEN_comma ||
                      zig_format_token_range_has_comment(source, ast, init.brace, right));
    bool scope = multiline || !init.items.len;
    if (scope) zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    ZigFormatSpace opening = multiline ? ZIG_FMT_SPACE_NEWLINE :
        init.items.len ? ZIG_FMT_SPACE_SPACE : ZIG_FMT_SPACE_NONE;
    bool ok = zig_format_render_token(indent, writer, source, ast, init.brace, opening, disabled_offset);
    for (size_t i = 0; ok && i < init.items.len; i++) {
        ZigNodeIndex value = init.items.items[i];
        ZigTokenIndex dot = zig_ast_first_token(ast, value) - 3;
        if (multiline && i && zig_format_token_has_blank_line(source, ast, dot))
            ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
        if (!ok || !zig_format_render_token(indent, writer, source, ast, dot, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !render_identifier_token(indent, writer, source, ast, dot + 1, ZIG_FMT_SPACE_SPACE, false, true, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, dot + 2, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset)) {
            ok = false;
            break;
        }
        if (multiline) zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
        ok = child(context, value, multiline ? ZIG_FMT_SPACE_COMMA : ZIG_FMT_SPACE_COMMA_SPACE);
        if (multiline) zig_format_indent_pop_space(indent);
    }
    if (scope) zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
}

static ZigTokenIndex after_array_element(ZigAstView ast, ZigNodeIndex node) {
    ZigTokenIndex last = zig_ast_last_token(ast, node);
    return last + (follows_comma(ast, last) ? 1 : 0);
}

static size_t array_row_size(StrView source, ZigAstView ast, ZigNodeSlice elements,
                             const size_t *widths, bool trailing_comma) {
    size_t row = 1;
    for (size_t i = 0; i < elements.len; i++) {
        if (widths[i] == SIZE_MAX) return row;
        row = i + 1;
        ZigTokenIndex after = after_array_element(ast, elements.items[i]);
        if (!zig_ast_tokens_same_line(source, ast, after, after + 1)) return row;
    }
    return trailing_comma ? 1 : row;
}

static size_t array_section_size(StrView source, ZigAstView ast, ZigNodeSlice elements,
                                 const size_t *all_widths, size_t row) {
    size_t line_start = row;
    for (size_t i = row; i < elements.len; i++) {
        ZigNodeIndex node = elements.items[i];
        ZigTokenIndex first = zig_ast_first_token(ast, node);
        // Zig indexes the original width array even after starting a new section.
        if (all_widths[i - 1] == SIZE_MAX || !zig_ast_tokens_same_line(source, ast, first - 1, first))
            line_start = i;
        if (zig_format_token_has_trailing_comment(source, ast, after_array_element(ast, node)))
            return line_start;
    }
    return elements.len;
}

bool zig_format_render_array_rows(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                  ZigNodeSlice elements, const size_t *widths, bool trailing_comma,
                                  size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    ARRAY(size_t) columns = {0};
    bool ok = true;
    for (size_t offset = 0; ok && offset < elements.len;) {
        ZigNodeSlice remaining = {elements.items + offset, elements.len - offset};
        const size_t *section_widths = widths + offset;
        size_t row = array_row_size(source, ast, remaining, section_widths, trailing_comma);
        size_t count = array_section_size(source, ast, remaining, widths, row);
        columns.len = 0;
        for (size_t i = 0; i < row; i++) array_push(&columns, (size_t)0);

        size_t column = 0;
        for (size_t i = 0; i < count; i++) {
            size_t width = section_widths[i];
            if (width == SIZE_MAX) {
                column = 0;
                continue;
            }
            if (width > columns.items[column]) columns.items[column] = width;
            if (++column == row) column = 0;
        }

        column = 0;
        for (size_t i = 0; ok && i < count; i++) {
            size_t width = section_widths[i];
            bool last = i + 1 == count;
            bool end_row = last || column + 1 == row || width == SIZE_MAX || section_widths[i + 1] == SIZE_MAX;
            ok = child(context, remaining.items[i], end_row ? ZIG_FMT_SPACE_COMMA : ZIG_FMT_SPACE_COMMA_SPACE);
            if (!ok) break;
            if (end_row) {
                column = 0;
                if (!last && zig_format_token_has_blank_line(source, ast, zig_ast_first_token(ast, remaining.items[i + 1])))
                    ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
            } else {
                ok = zig_format_indent_repeat(indent, writer, *disabled_offset != SIZE_MAX,
                                              ' ', columns.items[column] - width);
                column++;
            }
        }
        offset += count;
    }
    array_free(&columns);
    return ok;
}

bool zig_format_render_array_init(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                  ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                  void *context, ZigFormatRenderChild child, ZigFormatMeasureArray measure) {
    ZigNodeIndex storage[2];
    ZigInitRecord init;
    if (!zig_ast_init_record(ast, node, storage, true, &init)) return false;
    if (init.type != ZIG_INDEX_NONE) {
        if (!child(context, init.type, ZIG_FMT_SPACE_NONE)) return false;
    } else if (!zig_format_render_token(indent, writer, source, ast, init.brace - 1,
                                        ZIG_FMT_SPACE_NONE, disabled_offset)) {
        return false;
    }
    if (!init.items.len) {
        zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
        bool ok = zig_format_render_token(indent, writer, source, ast, init.brace, ZIG_FMT_SPACE_NONE, disabled_offset);
        zig_format_indent_pop(indent);
        return ok && zig_format_render_token(indent, writer, source, ast, init.brace + 1, space, disabled_offset);
    }

    ZigTokenIndex last = zig_ast_last_token(ast, init.items.items[init.items.len - 1]);
    bool trailing = follows_comma(ast, last);
    ZigTokenIndex right = last + (trailing ? 2 : 1);
    bool sole = init.items.len == 1;
    if (sole && !trailing &&
        ast.tokens[zig_ast_first_token(ast, init.items.items[0])].tag != ZIG_TOKEN_multiline_string_literal_line &&
        !zig_format_token_range_has_comment(source, ast, last, right)) {
        return zig_format_render_token(indent, writer, source, ast, init.brace, ZIG_FMT_SPACE_NONE, disabled_offset) &&
               child(context, init.items.items[0], ZIG_FMT_SPACE_NONE) &&
               zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
    }

    bool multiline = trailing || zig_format_token_range_has_comment(source, ast, init.brace, right) ||
        zig_format_token_range_has_tag(ast, init.brace, right, ZIG_TOKEN_multiline_string_literal_line);
    if (!multiline) {
        if (!zig_format_render_token(indent, writer, source, ast, init.brace,
                                     sole ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_SPACE, disabled_offset)) return false;
        for (size_t i = 0; i < init.items.len; i++) {
            if (!child(context, init.items.items[i], sole ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_COMMA_SPACE))
                return false;
        }
        return zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
    }

    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, init.brace, ZIG_FMT_SPACE_NEWLINE, disabled_offset);
    if (ok) {
        zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
        ARRAY(size_t) widths = {0};
        for (size_t i = 0; i < init.items.len; i++) array_push(&widths, (size_t)0);
        ok = measure(context, init.items, widths.items) &&
             zig_format_render_array_rows(indent, writer, source, ast, init.items, widths.items, trailing,
                                          disabled_offset, context, child);
        array_free(&widths);
        zig_format_indent_pop_space(indent);
    }
    zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
}

static bool container_prefix(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigContainerRecord container, size_t *disabled_offset, void *context,
                             ZigFormatRenderChild child, ZigTokenIndex *brace) {
    ZigTokenIndex layout = zig_ast_container_layout(ast, container.token);
    if (layout != ZIG_INDEX_NONE &&
        !zig_format_render_token(indent, writer, source, ast, layout, ZIG_FMT_SPACE_SPACE, disabled_offset))
        return false;
    bool tagged = container.enum_token != ZIG_INDEX_NONE;
    bool argument = container.arg != ZIG_INDEX_NONE;
    if (!zig_format_render_token(indent, writer, source, ast, container.token,
                                 tagged || argument ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_SPACE, disabled_offset))
        return false;
    if (!tagged && !argument) {
        *brace = container.token + 1;
        return true;
    }
    ZigTokenIndex left = tagged ? container.enum_token - 1 : container.token + 1;
    if (!zig_format_render_token(indent, writer, source, ast, left, ZIG_FMT_SPACE_NONE, disabled_offset)) return false;
    if (tagged) {
        if (!zig_format_render_token(indent, writer, source, ast, container.enum_token,
                                     ZIG_FMT_SPACE_NONE, disabled_offset)) return false;
        if (argument && !zig_format_render_token(indent, writer, source, ast, container.enum_token + 1,
                                                 ZIG_FMT_SPACE_NONE, disabled_offset)) return false;
    }
    ZigTokenIndex right = container.enum_token + 1;
    if (argument) {
        if (!child(context, container.arg, ZIG_FMT_SPACE_NONE)) return false;
        right = zig_ast_last_token(ast, container.arg) + 1;
        if (tagged) {
            if (!zig_format_render_token(indent, writer, source, ast, right, ZIG_FMT_SPACE_NONE, disabled_offset))
                return false;
            right++;
        }
    }
    *brace = right + 1;
    return zig_format_render_token(indent, writer, source, ast, right, ZIG_FMT_SPACE_SPACE, disabled_offset);
}

bool zig_format_render_container(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                 ZigNodeIndex node, bool zon, ZigFormatSpace space, size_t *disabled_offset,
                                 void *context, ZigFormatRenderChild child, ZigFormatContainerMember member) {
    ZigNodeIndex storage[2];
    ZigContainerRecord container;
    if (!zig_ast_container_record(ast, node, storage, zon, &container)) return false;
    bool tuple = ast.tokens[container.token].tag == ZIG_TOKEN_keyword_struct;
    bool enum_field = ast.tokens[container.token].tag == ZIG_TOKEN_keyword_enum;
    bool fields_only = true;
    for (size_t i = 0; i < container.members.len; i++) {
        ZigFieldRecord field;
        if (!zig_ast_field_record(ast, container.members.items[i], &field)) fields_only = false;
        else if (!field.tuple_like) tuple = false;
    }

    ZigTokenIndex left;
    if (!container_prefix(indent, writer, source, ast, container, disabled_offset, context, child, &left)) return false;
    ZigTokenIndex right = zig_ast_last_token(ast, node);
    bool container_doc = ast.tokens[left + 1].tag == ZIG_TOKEN_container_doc_comment;
    bool inline_fields = container.members.len && fields_only && !container_doc &&
        ast.tokens[right - 1].tag != ZIG_TOKEN_comma &&
        !zig_format_token_range_has_tag(ast, left + 1, right, ZIG_TOKEN_doc_comment) &&
        !zig_format_token_range_has_tag(ast, left, right, ZIG_TOKEN_multiline_string_literal_line) &&
        !zig_format_token_range_has_comment(source, ast, left, right);
    if (!inline_fields) zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    ZigFormatSpace opening = inline_fields ? ZIG_FMT_SPACE_SPACE :
        container.members.len || container_doc ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_NONE;
    bool ok = zig_format_render_token(indent, writer, source, ast, left, opening, disabled_offset);
    if (ok && container_doc)
        ok = zig_format_render_doc_comments(indent, writer, source, ast, left + 1, true, disabled_offset);

    for (size_t i = 0; ok && i < container.members.len; i++) {
        ZigNodeIndex item = container.members.items[i];
        if (inline_fields) {
            ok = member(context, item, tuple, enum_field, ZIG_FMT_SPACE_SPACE);
            continue;
        }
        if (i && zig_format_token_has_blank_line(source, ast, zig_ast_first_token(ast, item))) {
            ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
            if (!ok) break;
        }
        ZigFieldRecord field;
        bool comma = zig_ast_field_record(ast, item, &field);
        if (comma) zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
        ok = member(context, item, tuple, enum_field, comma ? ZIG_FMT_SPACE_COMMA : ZIG_FMT_SPACE_NEWLINE);
        if (comma) zig_format_indent_pop_space(indent);
    }
    if (!inline_fields) zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
}

static bool node_is_block(ZigNodeTag tag) {
    switch (tag) {
        case ZIG_NODE_block:
        case ZIG_NODE_block_semicolon:
        case ZIG_NODE_block_two:
        case ZIG_NODE_block_two_semicolon: return true;
        default: return false;
    }
}

static bool node_is_control_flow(ZigNodeTag tag) {
    switch (tag) {
        case ZIG_NODE_if_:
        case ZIG_NODE_if_simple:
        case ZIG_NODE_for_:
        case ZIG_NODE_for_simple:
        case ZIG_NODE_while_:
        case ZIG_NODE_while_simple:
        case ZIG_NODE_while_cont:
        case ZIG_NODE_switch_:
        case ZIG_NODE_switch_comma: return true;
        default: return false;
    }
}

bool zig_format_render_branches(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigTokenIndex prefix, ZigNodeIndex then_node, ZigTokenIndex else_token,
                                ZigTokenIndex error_token, ZigNodeIndex else_node, ZigFormatSpace space,
                                size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    bool block = node_is_block(ast.nodes[then_node].tag);
    ZigTokenIndex first = zig_ast_first_token(ast, then_node);
    bool indent_then = !block && (!zig_ast_tokens_same_line(source, ast, prefix, first) ||
                                  ast.tokens[first].tag == ZIG_TOKEN_multiline_string_literal_line);
    if (indent_then) zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool overindented = block && !indent->current_line_empty &&
                        indent->applied_indent > zig_format_indent_current(indent);
    if (overindented) indent->disable_indent_committing++;
    bool ok = zig_format_render_token(indent, writer, source, ast, prefix,
                                      overindented || indent_then ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE,
                                      disabled_offset);
    if (overindented) indent->disable_indent_committing--;
    if (ok) {
        ZigFormatSpace after = else_node == ZIG_INDEX_NONE ? space :
            indent_then ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE;
        ok = child(context, then_node, after);
    }
    if (indent_then) zig_format_indent_pop(indent);
    if (!ok || else_node == ZIG_INDEX_NONE) return ok;

    if (error_token != ZIG_INDEX_NONE) {
        if (!zig_format_render_token(indent, writer, source, ast, else_token, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, error_token - 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !render_identifier_token(indent, writer, source, ast, error_token, ZIG_FMT_SPACE_NONE,
                                     true, false, disabled_offset)) return false;
        else_token = error_token + 1;
    }

    ZigNodeTag else_tag = ast.nodes[else_node].tag;
    bool indent_else = (indent_then && !node_is_block(else_tag) && !node_is_control_flow(else_tag)) ||
        ast.tokens[zig_ast_first_token(ast, else_node)].tag == ZIG_TOKEN_multiline_string_literal_line;
    if (indent_else) zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    ok = zig_format_render_token(indent, writer, source, ast, else_token,
                                 indent_else ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE, disabled_offset) &&
         child(context, else_node, space);
    if (indent_else) zig_format_indent_pop(indent);
    return ok;
}

static bool render_flow_prefix(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                               ZigFlowTokens tokens, ZigTokenIndex keyword, size_t *disabled_offset) {
    if (tokens.label != ZIG_INDEX_NONE &&
        (!render_identifier_token(indent, writer, source, ast, tokens.label, ZIG_FMT_SPACE_NONE,
                                  false, true, disabled_offset) ||
         !zig_format_render_token(indent, writer, source, ast, tokens.label + 1,
                                  ZIG_FMT_SPACE_SPACE, disabled_offset))) return false;
    if (tokens.inline_token != ZIG_INDEX_NONE &&
        !zig_format_render_token(indent, writer, source, ast, tokens.inline_token,
                                 ZIG_FMT_SPACE_SPACE, disabled_offset)) return false;
    return zig_format_render_token(indent, writer, source, ast, keyword, ZIG_FMT_SPACE_SPACE, disabled_offset);
}

static bool render_capture(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                           ZigTokenIndex payload, size_t *disabled_offset, ZigTokenIndex *closing) {
    ZigTokenIndex name = payload;
    if (!zig_format_render_token(indent, writer, source, ast, name - 1, ZIG_FMT_SPACE_NONE, disabled_offset))
        return false;
    if (ast.tokens[name].tag == ZIG_TOKEN_asterisk) {
        if (!zig_format_render_token(indent, writer, source, ast, name, ZIG_FMT_SPACE_NONE, disabled_offset))
            return false;
        name++;
    }
    if (!render_identifier_token(indent, writer, source, ast, name, ZIG_FMT_SPACE_NONE,
                                 true, false, disabled_offset)) return false;
    *closing = name + 1;
    if (ast.tokens[*closing].tag == ZIG_TOKEN_comma) {
        if (!zig_format_render_token(indent, writer, source, ast, *closing, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
            !render_identifier_token(indent, writer, source, ast, *closing + 1,
                                     ZIG_FMT_SPACE_NONE, true, false, disabled_offset)) return false;
        *closing += 2;
    }
    return true;
}

bool zig_format_render_conditional(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child) {
    ZigWhileRecord flow;
    bool loop = zig_ast_while_record(ast, node, &flow);
    if (!loop) {
        ZigIfRecord conditional;
        if (!zig_ast_if_record(ast, node, &conditional)) return false;
        flow = (ZigWhileRecord){conditional.token, conditional.cond, ZIG_INDEX_NONE,
                                conditional.then_expr, conditional.else_expr};
    }

    ZigFlowTokens tokens = zig_ast_flow_tokens(ast, loop ? flow.token : ZIG_INDEX_NONE,
                                               flow.cond, flow.then_expr, flow.else_expr, false);
    if (!render_flow_prefix(indent, writer, source, ast, tokens, flow.token, disabled_offset) ||
        !zig_format_render_token(indent, writer, source, ast, flow.token + 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
        !child(context, flow.cond, ZIG_FMT_SPACE_NONE)) return false;

    ZigTokenIndex prefix = zig_ast_last_token(ast, flow.cond) + 1;
    if (tokens.payload != ZIG_INDEX_NONE &&
        (!zig_format_render_token(indent, writer, source, ast, prefix, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
         !render_capture(indent, writer, source, ast, tokens.payload, disabled_offset, &prefix))) return false;

    if (flow.continuation != ZIG_INDEX_NONE) {
        ZigTokenIndex left = zig_ast_first_token(ast, flow.continuation) - 1;
        if (!zig_format_render_token(indent, writer, source, ast, prefix, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, left - 1, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, left, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !child(context, flow.continuation, ZIG_FMT_SPACE_NONE)) return false;
        prefix = zig_ast_last_token(ast, flow.continuation) + 1;
    }

    return zig_format_render_branches(indent, writer, source, ast, prefix, flow.then_expr,
                                      tokens.else_token, tokens.error, flow.else_expr, space,
                                      disabled_offset, context, child);
}

bool zig_format_render_for(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                           ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                           void *context, ZigFormatRenderChild child) {
    ZigForRecord loop;
    if (!zig_ast_for_record(ast, node, &loop) || !loop.inputs.len) return false;
    ZigFlowTokens tokens = zig_ast_flow_tokens(ast, loop.token, loop.inputs.items[loop.inputs.len - 1],
                                               loop.then_expr, loop.else_expr, true);
    if (!render_flow_prefix(indent, writer, source, ast, tokens, loop.token, disabled_offset) ||
        !zig_format_render_arguments(indent, writer, source, ast, loop.token + 1, loop.inputs,
                                     ZIG_FMT_SPACE_SPACE, disabled_offset, context, child)) return false;

    ZigTokenIndex current = tokens.payload;
    ZigTokenIndex pipe = current;
    while (pipe < ast.token_count && ast.tokens[pipe].tag != ZIG_TOKEN_pipe) pipe++;
    if (pipe >= ast.token_count) return false;
    bool multiline = ast.tokens[pipe - 1].tag == ZIG_TOKEN_comma;
    if (multiline) zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, current - 1,
                                      multiline ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_NONE, disabled_offset);
    while (ok && current < pipe) {
        if (ast.tokens[current].tag == ZIG_TOKEN_asterisk) {
            ok = zig_format_render_token(indent, writer, source, ast, current++, ZIG_FMT_SPACE_NONE, disabled_offset);
            if (!ok) break;
        }
        ok = render_identifier_token(indent, writer, source, ast, current++, ZIG_FMT_SPACE_NONE,
                                     true, false, disabled_offset);
        if (ok && ast.tokens[current].tag == ZIG_TOKEN_comma)
            ok = zig_format_render_token(indent, writer, source, ast, current++,
                                         multiline ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE, disabled_offset);
    }
    if (multiline) zig_format_indent_pop(indent);
    return ok && zig_format_render_branches(indent, writer, source, ast, pipe, loop.then_expr,
                                            tokens.else_token, ZIG_INDEX_NONE, loop.else_expr, space,
                                            disabled_offset, context, child);
}

bool zig_format_render_switch(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                              ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                              void *context, ZigFormatRenderChild child) {
    ZigSwitchRecord record;
    if (!zig_ast_switch_record(ast, node, &record)) return false;
    if (record.label != ZIG_INDEX_NONE &&
        (!render_identifier_token(indent, writer, source, ast, record.label, ZIG_FMT_SPACE_NONE,
                                  false, true, disabled_offset) ||
         !zig_format_render_token(indent, writer, source, ast, record.label + 1,
                                  ZIG_FMT_SPACE_SPACE, disabled_offset))) return false;

    ZigTokenIndex right = zig_ast_last_token(ast, record.cond) + 1;
    if (!zig_format_render_token(indent, writer, source, ast, record.token, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
        !zig_format_render_token(indent, writer, source, ast, record.token + 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
        !child(context, record.cond, ZIG_FMT_SPACE_NONE) ||
        !zig_format_render_token(indent, writer, source, ast, right, ZIG_FMT_SPACE_SPACE, disabled_offset))
        return false;

    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, right + 1,
                                      record.cases.len ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_NONE, disabled_offset);
    if (ok && record.cases.len) {
        zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
        for (size_t i = 0; ok && i < record.cases.len; i++) {
            ZigNodeIndex item = record.cases.items[i];
            if (i && zig_format_token_has_blank_line(source, ast, zig_ast_first_token(ast, item)))
                ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
            if (ok) ok = child(context, item, ZIG_FMT_SPACE_COMMA);
        }
        zig_format_indent_pop_space(indent);
    }
    zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, zig_ast_last_token(ast, node),
                                         space, disabled_offset);
}

static bool render_error_set(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigAstNode record, ZigFormatSpace space, size_t *disabled_offset) {
    ZigTokenIndex left = record.data.lhs, right = record.data.rhs;
    if (!zig_format_render_token(indent, writer, source, ast, record.main_token, ZIG_FMT_SPACE_NONE, disabled_offset))
        return false;
    bool single = left + 2 == right && ast.tokens[left + 1].tag == ZIG_TOKEN_identifier;
    if (left + 1 == right || single) {
        return zig_format_render_token(indent, writer, source, ast, left, ZIG_FMT_SPACE_NONE, disabled_offset) &&
               (!single || render_identifier_token(indent, writer, source, ast, left + 1,
                                                   ZIG_FMT_SPACE_NONE, false, true, disabled_offset)) &&
               zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
    }

    bool multiline = ast.tokens[right - 1].tag == ZIG_TOKEN_comma ||
        zig_format_token_range_has_tag(ast, left + 1, right, ZIG_TOKEN_doc_comment) ||
        zig_format_token_range_has_comment(source, ast, left, right);
    if (multiline) zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, left,
                                      multiline ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_SPACE, disabled_offset);
    for (ZigTokenIndex i = left + 1; ok && i < right; i++) {
        ZigTokenTag tag = ast.tokens[i].tag;
        if (tag == ZIG_TOKEN_comma) continue;
        if (multiline && i > left + 1 && zig_format_token_has_blank_line(source, ast, i))
            ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
        if (!ok) break;
        if (tag == ZIG_TOKEN_doc_comment && multiline) {
            ok = zig_format_render_token(indent, writer, source, ast, i, ZIG_FMT_SPACE_NEWLINE, disabled_offset);
        } else if (tag == ZIG_TOKEN_identifier) {
            if (multiline) zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
            ok = render_identifier_token(indent, writer, source, ast, i,
                                         multiline ? ZIG_FMT_SPACE_COMMA : ZIG_FMT_SPACE_COMMA_SPACE,
                                         false, true, disabled_offset);
            if (multiline) zig_format_indent_pop_space(indent);
        }
    }
    if (multiline) zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
}

bool zig_format_render_switch_case(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                   ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                   void *context, ZigFormatRenderChild child) {
    ZigSwitchCaseRecord record;
    if (!zig_ast_switch_case_record(ast, node, &record)) return false;
    ZigTokenIndex inlined = zig_ast_case_inline(ast, node, record.arrow, record.values);
    if (inlined != ZIG_INDEX_NONE &&
        !zig_format_render_token(indent, writer, source, ast, inlined, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset))
        return false;

    if (!record.values.len) {
        if (!zig_format_render_token(indent, writer, source, ast, record.arrow - 1,
                                     ZIG_FMT_SPACE_SPACE, disabled_offset)) return false;
    } else {
        bool multiline = ast.tokens[record.arrow - 1].tag == ZIG_TOKEN_comma ||
            zig_format_token_range_has_comment(source, ast, zig_ast_first_token(ast, record.values.items[0]), record.arrow);
        if (multiline) zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
        bool ok = true;
        for (size_t i = 0; ok && i < record.values.len; i++) {
            ZigNodeIndex value = record.values.items[i];
            if (multiline && i && zig_format_token_has_blank_line(source, ast, zig_ast_first_token(ast, value)))
                ok = zig_format_indent_break(indent, writer, *disabled_offset != SIZE_MAX);
            if (ok) ok = child(context, value, multiline ? ZIG_FMT_SPACE_COMMA : ZIG_FMT_SPACE_COMMA_MAYBE_SPACE);
        }
        if (multiline) zig_format_indent_pop_space(indent);
        if (!ok) return false;
    }

    if (!zig_format_render_token(indent, writer, source, ast, record.arrow, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset))
        return false;
    ZigTokenIndex payload = zig_ast_capture_after(ast, record.arrow);
    if (payload != ZIG_INDEX_NONE) {
        ZigTokenIndex closing;
        if (!render_capture(indent, writer, source, ast, payload, disabled_offset, &closing) ||
            !zig_format_render_token(indent, writer, source, ast, closing, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset))
            return false;
    }
    return child(context, record.target, space);
}

static bool fn_params_multiline(StrView source, ZigAstView ast, ZigNodeSlice params,
                                ZigTokenIndex left, ZigTokenIndex right) {
    if (ast.tokens[right - 1].tag == ZIG_TOKEN_comma || zig_format_token_range_has_comment(source, ast, left, right))
        return true;
    ZigTokenIndex after = left + 1;
    for (size_t i = 0; i < params.len; i++) {
        ZigNodeIndex param = params.items[i];
        if (zig_format_token_range_has_tag(ast, after, zig_ast_first_token(ast, param), ZIG_TOKEN_doc_comment))
            return true;
        after = zig_ast_last_token(ast, param) + 1;
    }
    return zig_format_token_range_has_tag(ast, after, right, ZIG_TOKEN_doc_comment);
}

static bool render_fn_params(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeSlice params, ZigTokenIndex left, ZigTokenIndex right, size_t *disabled_offset,
                             void *context, ZigFormatRenderChild child) {
    bool multiline = fn_params_multiline(source, ast, params, left, right);
    if (multiline) zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, left,
                                      multiline ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_NONE, disabled_offset);
    size_t index = 0;
    for (ZigTokenIndex token = left + 1; ok && token < right; token++) {
        ZigTokenTag tag = ast.tokens[token].tag;
        if (tag == ZIG_TOKEN_ellipsis3) {
            ok = zig_format_render_token(indent, writer, source, ast, token,
                                         multiline ? ZIG_FMT_SPACE_COMMA : ZIG_FMT_SPACE_NONE, disabled_offset);
            break;
        }
        if (tag == ZIG_TOKEN_r_paren) break;
        if ((multiline && tag == ZIG_TOKEN_doc_comment) || (!multiline && tag == ZIG_TOKEN_comma)) {
            ok = zig_format_render_token(indent, writer, source, ast, token,
                                         multiline ? ZIG_FMT_SPACE_NEWLINE : ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset);
            continue;
        }
        if (tag == ZIG_TOKEN_keyword_noalias || tag == ZIG_TOKEN_keyword_comptime) {
            if (!zig_format_render_token(indent, writer, source, ast, token++, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset)) {
                ok = false;
                break;
            }
        }
        if (ast.tokens[token].tag == ZIG_TOKEN_identifier && ast.tokens[token + 1].tag == ZIG_TOKEN_colon) {
            if (!render_identifier_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_NONE,
                                         true, false, disabled_offset) ||
                !zig_format_render_token(indent, writer, source, ast, token + 1,
                                         ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset)) {
                ok = false;
                break;
            }
            token += 2;
        }
        ZigFormatSpace after = multiline ? ZIG_FMT_SPACE_COMMA : ZIG_FMT_SPACE_NONE;
        if (ast.tokens[token].tag == ZIG_TOKEN_keyword_anytype) {
            ok = zig_format_render_token(indent, writer, source, ast, token, after, disabled_offset);
        } else {
            if (index >= params.len) {
                ok = false;
                break;
            }
            ZigNodeIndex param = params.items[index++];
            if (multiline) zig_format_indent_push_space(indent, ZIG_FMT_SPACE_COMMA);
            ok = child(context, param, after);
            if (multiline) zig_format_indent_pop_space(indent);
            token = zig_ast_last_token(ast, param);
        }
        if (multiline && follows_comma(ast, token)) token++;
    }
    if (multiline) zig_format_indent_pop(indent);
    return ok;
}

bool zig_format_render_fn_proto(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                                ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                                void *context, ZigFormatRenderChild child) {
    ZigNodeIndex storage[1];
    ZigFnRecord fn;
    if (!zig_ast_fn_record(ast, node, storage, &fn) || fn.result == ZIG_INDEX_NONE) return false;
    ZigTokenIndex left;
    ZigTokenIndex name = zig_ast_fn_name(ast, fn.token, &left);
    if (!zig_format_render_token(indent, writer, source, ast, fn.token, ZIG_FMT_SPACE_SPACE, disabled_offset) ||
        (name != ZIG_INDEX_NONE &&
         !render_identifier_token(indent, writer, source, ast, name, ZIG_FMT_SPACE_NONE,
                                  true, false, disabled_offset))) return false;

    ZigTokenIndex bang = zig_ast_first_token(ast, fn.result) - 1;
    ZigTokenIndex right = ast.tokens[bang].tag == ZIG_TOKEN_bang ? bang - 1 : bang;
    ZigByteOffset earliest = ast.tokens[bang].start;
    const ZigNodeIndex attributes[] = {fn.align, fn.addrspace, fn.section, fn.callconv};
    for (size_t i = 0; i < sizeof(attributes) / sizeof(*attributes); i++) {
        if (attributes[i] == ZIG_INDEX_NONE) continue;
        ZigTokenIndex previous = zig_ast_first_token(ast, attributes[i]) - 3;
        if (ast.tokens[previous].start < earliest) {
            right = previous;
            earliest = ast.tokens[previous].start;
        }
    }
    if (!render_fn_params(indent, writer, source, ast, fn.params, left, right, disabled_offset, context, child) ||
        !zig_format_render_token(indent, writer, source, ast, right, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset))
        return false;

    for (size_t i = 0; i < sizeof(attributes) / sizeof(*attributes); i++) {
        ZigNodeIndex attribute = attributes[i];
        if (attribute == ZIG_INDEX_NONE) continue;
        // Named functions render this convention as a leading inline keyword.
        if (attribute == fn.callconv && name != ZIG_INDEX_NONE &&
            sv_eq(zig_ast_token_slice(source, ast, ast.nodes[attribute].main_token), SV_LIT("@\"inline\""))) continue;
        ZigTokenIndex open = zig_ast_first_token(ast, attribute) - 1;
        ZigTokenIndex close = zig_ast_last_token(ast, attribute) + 1;
        if (!zig_format_render_token(indent, writer, source, ast, open - 1, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !zig_format_render_token(indent, writer, source, ast, open, ZIG_FMT_SPACE_NONE, disabled_offset) ||
            !child(context, attribute, ZIG_FMT_SPACE_NONE) ||
            !zig_format_render_token(indent, writer, source, ast, close, ZIG_FMT_SPACE_MAYBE_SPACE, disabled_offset))
            return false;
    }
    if (ast.tokens[bang].tag == ZIG_TOKEN_bang &&
        !zig_format_render_token(indent, writer, source, ast, bang, ZIG_FMT_SPACE_NONE, disabled_offset)) return false;
    return child(context, fn.result, space);
}

static bool render_fn_member(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex proto, ZigNodeIndex body, ZigFormatSpace space,
                             size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    ZigTokenIndex fn = ast.nodes[proto].main_token;
    for (ZigTokenIndex token = zig_format_fn_prefix(ast, fn); token < fn; token++) {
        if (!zig_format_render_token(indent, writer, source, ast, token, ZIG_FMT_SPACE_SPACE, disabled_offset))
            return false;
    }
    if (body == ZIG_INDEX_NONE) {
        return child(context, proto, ZIG_FMT_SPACE_NONE) &&
               zig_format_render_token(indent, writer, source, ast, zig_ast_last_token(ast, proto) + 1,
                                       space, disabled_offset);
    }

    ZigNodeIndex storage[1];
    ZigFnRecord record;
    if (!zig_ast_fn_record(ast, proto, storage, &record)) return false;
    if (record.callconv != ZIG_INDEX_NONE && ast.nodes[record.callconv].tag == ZIG_NODE_enum_literal &&
        sv_eq(zig_ast_token_slice(source, ast, ast.nodes[record.callconv].main_token), SV_LIT("@\"inline\"")) &&
        !zig_format_write(writer, SV_LIT("inline "))) return false;
    return child(context, proto, ZIG_FMT_SPACE_SPACE) && child(context, body, space);
}

bool zig_format_render_member(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                              ZigNodeIndex node, bool tuple, bool enum_field, ZigFormatSpace space,
                              size_t *disabled_offset, void *context, ZigFormatRenderChild child) {
    if (!zig_format_render_doc_comments(indent, writer, source, ast, zig_ast_first_token(ast, node),
                                        false, disabled_offset)) return false;
    ZigAstNode record = ast.nodes[node];
    switch (record.tag) {
        case ZIG_NODE_fn_decl:
            return render_fn_member(indent, writer, source, ast, record.data.lhs, record.data.rhs,
                                    space, disabled_offset, context, child);
        case ZIG_NODE_fn_proto_simple:
        case ZIG_NODE_fn_proto_multi:
        case ZIG_NODE_fn_proto_one:
        case ZIG_NODE_fn_proto:
            return render_fn_member(indent, writer, source, ast, node, ZIG_INDEX_NONE,
                                    space, disabled_offset, context, child);
        case ZIG_NODE_global_var_decl:
        case ZIG_NODE_local_var_decl:
        case ZIG_NODE_simple_var_decl:
        case ZIG_NODE_aligned_var_decl: {
            zig_format_indent_push_space(indent, ZIG_FMT_SPACE_SEMICOLON);
            bool ok = zig_format_render_var_decl(indent, writer, source, ast, node, false, ZIG_FMT_SPACE_SEMICOLON,
                                                 disabled_offset, context, child);
            zig_format_indent_pop_space(indent);
            return ok;
        }
        case ZIG_NODE_test_decl: {
            if (!zig_format_render_token(indent, writer, source, ast, record.main_token,
                                         ZIG_FMT_SPACE_SPACE, disabled_offset)) return false;
            ZigTokenIndex name = record.data.lhs;
            if (name != ZIG_INDEX_NONE) {
                ZigTokenTag tag = ast.tokens[name].tag;
                if (tag == ZIG_TOKEN_string_literal &&
                    !zig_format_render_token(indent, writer, source, ast, name, ZIG_FMT_SPACE_SPACE, disabled_offset))
                    return false;
                if (tag == ZIG_TOKEN_identifier &&
                    !render_identifier_token(indent, writer, source, ast, name,
                                             ZIG_FMT_SPACE_SPACE, true, false, disabled_offset)) return false;
            }
            return child(context, record.data.rhs, space);
        }
        case ZIG_NODE_container_field_init:
        case ZIG_NODE_container_field_align:
        case ZIG_NODE_container_field:
            return zig_format_render_field(indent, writer, source, ast, node, tuple, enum_field,
                                           space, disabled_offset, context, child);
        case ZIG_NODE_comptime_: return child(context, node, space);
        default: return true;
    }
}

bool zig_format_render_index(ZigFormatIndent *indent, ZigFormatWriter *writer, StrView source, ZigAstView ast,
                             ZigNodeIndex node, ZigFormatSpace space, size_t *disabled_offset,
                             void *context, ZigFormatRenderChild child, ZigFormatMultiline multiline) {
    ZigAstNode record = ast.nodes[node];
    ZigNodeIndex index = record.data.rhs;
    ZigTokenIndex left = zig_ast_first_token(ast, index) - 1;
    ZigTokenIndex right = zig_ast_last_token(ast, index) + 1;
    if (!child(context, record.data.lhs, ZIG_FMT_SPACE_NONE)) return false;
    bool one_line = zig_ast_tokens_same_line(source, ast, left, right) && !multiline(context, index);
    ZigFormatSpace inner = one_line ? ZIG_FMT_SPACE_NONE : ZIG_FMT_SPACE_NEWLINE;
    zig_format_indent_push(indent, ZIG_FORMAT_INDENT_NORMAL, false);
    bool ok = zig_format_render_token(indent, writer, source, ast, left, inner, disabled_offset) &&
              child(context, index, inner);
    zig_format_indent_pop(indent);
    return ok && zig_format_render_token(indent, writer, source, ast, right, space, disabled_offset);
}

typedef struct ZigRender {
    ZigFormatIndent indent;
    ZigFormatWriter writer;
    StrView source;
    ZigAstView ast;
    size_t disabled;
    bool zon;
} ZigRender;

static bool render_expression(void *context, ZigNodeIndex node, ZigFormatSpace space);

static bool render_member(void *context, ZigNodeIndex node, bool tuple, bool enum_field, ZigFormatSpace space) {
    ZigRender *r = context;
    return zig_format_render_member(&r->indent, &r->writer, r->source, r->ast, node, tuple, enum_field,
                                    space, &r->disabled, r, render_expression);
}

static bool render_root_member(void *context, ZigNodeIndex node, bool tuple) {
    return render_member(context, node, tuple, false, ZIG_FMT_SPACE_NEWLINE);
}

static bool render_root_expression(void *context, ZigNodeIndex node) {
    return render_expression(context, node, ZIG_FMT_SPACE_NEWLINE);
}

static bool render_statement(void *context, ZigNodeIndex node, ZigFormatSpace space) {
    ZigRender *r = context;
    ZigVarRecord declaration;
    if (!zig_ast_var_record(r->ast, node, &declaration)) return render_expression(r, node, space);
    return zig_format_render_var_decl(&r->indent, &r->writer, r->source, r->ast, node, false, space,
                                      &r->disabled, r, render_expression);
}

static void free_render(ZigRender *render) {
    str_free(&render->writer.text);
    zig_format_indent_free(&render->indent);
}

static bool renders_multiline(void *context, ZigNodeIndex node) {
    const ZigRender *parent = context;
    if (parent->disabled != SIZE_MAX) return true;
    ZigRender probe = {
        .indent = {.indent_delta = parent->indent.indent_delta,
                   .indent_count = parent->indent.indent_count, .applied_indent = parent->indent.applied_indent,
                   .current_line_empty = parent->indent.current_line_empty},
        .writer = {.no_newline = true}, .source = parent->source, .ast = parent->ast,
        .disabled = SIZE_MAX, .zon = parent->zon,
    };
    bool multiline = !render_expression(&probe, node, ZIG_FMT_SPACE_NONE) || probe.disabled != SIZE_MAX;
    free_render(&probe);
    return multiline;
}

static bool measure_array(void *context, ZigNodeSlice elements, size_t *widths) {
    const ZigRender *parent = context;
    ZigRender probe = {
        .indent = {.indent_delta = 4, .current_line_empty = true},
        .source = parent->source, .ast = parent->ast, .disabled = parent->disabled, .zon = parent->zon,
    };
    bool ok = true;
    for (size_t i = 0; ok && i < elements.len; i++) {
        ZigNodeIndex element = elements.items[i];
        bool disabled = probe.disabled != SIZE_MAX;
        ok = render_child_comma(&probe.indent, &probe.writer, probe.source, probe.ast, element,
                                ZIG_FMT_SPACE_SKIP, &probe.disabled, &probe, render_expression);
        if (!ok) break;
        widths[i] = disabled || probe.disabled != SIZE_MAX ? SIZE_MAX :
            zig_format_column_width(str_view(&probe.writer.text), SIZE_MAX);

        str_clear(&probe.writer.text);
        ZigTokenIndex after = after_array_element(probe.ast, element);
        size_t len = zig_format_token_slice(probe.source, probe.ast, after).len;
        ok = zig_format_render_space(&probe.indent, &probe.writer, probe.source, probe.ast, after,
                                     len, ZIG_FMT_SPACE_NONE, &probe.disabled);
        str_clear(&probe.writer.text);
        probe.indent.indent_count = 0;
        probe.indent.applied_indent = 0;
    }
    free_render(&probe);
    return ok;
}

static bool render_expression(void *context, ZigNodeIndex node, ZigFormatSpace space) {
    ZigRender *r = context;
    ZigFormatIndent *indent = &r->indent;
    ZigFormatWriter *writer = &r->writer;
    StrView source = r->source;
    ZigAstView ast = r->ast;
    size_t *disabled = &r->disabled;
    ZigFormatExpressionResult handled = zig_format_render_common_expression(
        indent, writer, source, ast, node, space, disabled, r, render_expression);
    if (handled != ZIG_FORMAT_EXPRESSION_UNHANDLED) return handled == ZIG_FORMAT_EXPRESSION_RENDERED;

    switch (ast.nodes[node].tag) {
        case ZIG_NODE_block_two:
        case ZIG_NODE_block_two_semicolon:
        case ZIG_NODE_block:
        case ZIG_NODE_block_semicolon:
            return zig_format_render_block(indent, writer, source, ast, node, space, disabled, r, render_statement);
        case ZIG_NODE_array_type:
        case ZIG_NODE_array_type_sentinel:
            return zig_format_render_array_type(indent, writer, source, ast, node, space, disabled,
                                                r, render_expression, renders_multiline);
        case ZIG_NODE_ptr_type_aligned:
        case ZIG_NODE_ptr_type_sentinel:
        case ZIG_NODE_ptr_type:
        case ZIG_NODE_ptr_type_bit_range:
            return zig_format_render_pointer(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_array_init_one:
        case ZIG_NODE_array_init_one_comma:
        case ZIG_NODE_array_init_dot_two:
        case ZIG_NODE_array_init_dot_two_comma:
        case ZIG_NODE_array_init_dot:
        case ZIG_NODE_array_init_dot_comma:
        case ZIG_NODE_array_init:
        case ZIG_NODE_array_init_comma:
            return zig_format_render_array_init(indent, writer, source, ast, node, space, disabled,
                                                r, render_expression, measure_array);
        case ZIG_NODE_struct_init_one:
        case ZIG_NODE_struct_init_one_comma:
        case ZIG_NODE_struct_init_dot_two:
        case ZIG_NODE_struct_init_dot_two_comma:
        case ZIG_NODE_struct_init_dot:
        case ZIG_NODE_struct_init_dot_comma:
        case ZIG_NODE_struct_init:
        case ZIG_NODE_struct_init_comma:
            return zig_format_render_struct_init(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_array_access:
            return zig_format_render_index(indent, writer, source, ast, node, space, disabled,
                                           r, render_expression, renders_multiline);
        case ZIG_NODE_slice_open:
        case ZIG_NODE_slice:
        case ZIG_NODE_slice_sentinel:
            return zig_format_render_slice(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_container_decl:
        case ZIG_NODE_container_decl_trailing:
        case ZIG_NODE_container_decl_arg:
        case ZIG_NODE_container_decl_arg_trailing:
        case ZIG_NODE_container_decl_two:
        case ZIG_NODE_container_decl_two_trailing:
        case ZIG_NODE_tagged_union:
        case ZIG_NODE_tagged_union_trailing:
        case ZIG_NODE_tagged_union_enum_tag:
        case ZIG_NODE_tagged_union_enum_tag_trailing:
        case ZIG_NODE_tagged_union_two:
        case ZIG_NODE_tagged_union_two_trailing:
            return zig_format_render_container(indent, writer, source, ast, node, r->zon, space, disabled,
                                               r, render_expression, render_member);
        case ZIG_NODE_fn_proto_simple:
        case ZIG_NODE_fn_proto_multi:
        case ZIG_NODE_fn_proto_one:
        case ZIG_NODE_fn_proto:
            return zig_format_render_fn_proto(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_switch_:
        case ZIG_NODE_switch_comma:
            return zig_format_render_switch(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_switch_case_one:
        case ZIG_NODE_switch_case_inline_one:
        case ZIG_NODE_switch_case:
        case ZIG_NODE_switch_case_inline:
            return zig_format_render_switch_case(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_while_simple:
        case ZIG_NODE_while_cont:
        case ZIG_NODE_while_:
        case ZIG_NODE_if_simple:
        case ZIG_NODE_if_:
            return zig_format_render_conditional(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_for_simple:
        case ZIG_NODE_for_:
            return zig_format_render_for(indent, writer, source, ast, node, space, disabled, r, render_expression);
        case ZIG_NODE_asm_simple:
        case ZIG_NODE_asm_:
            return zig_format_render_asm(indent, writer, source, ast, node, space, disabled, r, render_expression);
        default: return true;
    }
}

bool zig_format_render(const ZigParseState *parser, bool zon, Str *output) {
    ZigRender render = {
        .indent = {.indent_delta = 4, .current_line_empty = true},
        .source = parser->source, .ast = zig_parse_ast_view(parser), .disabled = SIZE_MAX, .zon = zon,
    };
    bool ok = zig_format_render_root(&render.indent, &render.writer, render.source, render.ast, zon,
                                     &render.disabled, &render, render_root_member, render_root_expression);
    if (ok) {
        *output = render.writer.text;
        render.writer.text = (Str){0};
    }
    free_render(&render);
    return ok;
}
