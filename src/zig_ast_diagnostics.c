// Zig AST spans and diagnostic lowering, ported from Zig under the license in zig_ast_core.h.
#include "zig_ast_diagnostics.h"

#include <assert.h>
#include <stdlib.h>

#include "zig_tokenizer.h"

StrView zig_ast_token_slice(StrView source, ZigAstView ast, ZigTokenIndex index) {
    ZigAstTokenEntry entry = ast.tokens[index];
    StrView lexeme = zig_token_lexeme(entry.tag);
    if (lexeme.len) return lexeme;
    ZigTokenizer tokenizer = {source.ptr, source.len, entry.start};
    ZigToken token = zig_tokenizer_next(&tokenizer);
    assert(token.tag == entry.tag);
    return sv_sub(source, token.start, token.end - token.start);
}

bool zig_ast_tokens_same_line(StrView source, ZigAstView ast, ZigTokenIndex first, ZigTokenIndex last) {
    ZigByteOffset start = ast.tokens[first].start, end = ast.tokens[last].start;
    return sv_find_char(sv_sub(source, start, end - start), '\n', 0) == SV_NPOS;
}

ZigAstSpan zig_ast_tokens_to_span(StrView source, ZigAstView ast, ZigTokenIndex start,
                                 ZigTokenIndex end, ZigTokenIndex main) {
    if (!zig_ast_tokens_same_line(source, ast, start, end)) {
        if (zig_ast_tokens_same_line(source, ast, start, main)) end = main;
        else if (zig_ast_tokens_same_line(source, ast, main, end)) start = main;
        else start = end = main;
    }
    return (ZigAstSpan){ast.tokens[start].start,
                        ast.tokens[end].start + (uint32_t)zig_ast_token_slice(source, ast, end).len,
                        ast.tokens[main].start};
}

static Str surround(const char *prefix, StrView value, const char *suffix) {
    Str out = str_from_cstr(prefix);
    str_append(&out, value);
    str_append_cstr(&out, suffix);
    return out;
}

static StrView token_symbol(ZigAstView ast, ZigTokenIndex index) {
    return zig_token_symbol(ast.tokens[index].tag);
}

static Str invalid_byte(StrView source, ZigAstView ast, const ZigAstError *error) {
    StrView text = sv_tail(source, ast.tokens[error->token].start);
    const char *kind;
    switch (text.len ? text.ptr[0] : '\0') {
        case '\'': kind = "character literal"; break;
        case '"':
        case '\\': kind = "string literal"; break;
        case '/': kind = "comment"; break;
        default: assert(false); kind = "token"; break;
    }
    unsigned char c = error->offset < text.len ? (unsigned char)text.ptr[error->offset] : 0;
    Str out = str_from_cstr(kind);
    str_append_cstr(&out, " contains invalid byte: '");
    switch (c) {
        case '\n': str_append_cstr(&out, "\\n"); break;
        case '\r': str_append_cstr(&out, "\\r"); break;
        case '\t': str_append_cstr(&out, "\\t"); break;
        case '\\': str_append_cstr(&out, "\\\\"); break;
        case '\'': str_append_cstr(&out, "\\'"); break;
        default:
            if (c >= ' ' && c <= '~') str_push(&out, (char)c);
            else str_appendf(&out, "\\x%02x", (unsigned)c);
            break;
    }
    str_push(&out, '\'');
    return out;
}

Str zig_ast_render_error(StrView source, ZigAstView ast, const ZigAstError *error) {
    ZigTokenIndex found = error->token + (error->token_is_prev ? 1u : 0u);
    switch (error->tag) {
        case ZIG_ERROR_asterisk_after_ptr_deref: return str_from_cstr("'.*' cannot be followed by '*'; are you missing a space?");
        case ZIG_ERROR_chained_comparison_operators: return str_from_cstr("comparison operators cannot be chained");
        case ZIG_ERROR_decl_between_fields: return str_from_cstr("declarations are not allowed between container fields");
        case ZIG_ERROR_expected_block:
            return surround("expected block, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_block_or_assignment:
            return surround("expected block or assignment, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_block_or_expr:
            return surround("expected block or expression, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_block_or_field:
            return surround("expected block or field, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_container_members:
            return surround("expected test, comptime, var decl, or container field, found '", token_symbol(ast, error->token), "'");
        case ZIG_ERROR_expected_expr:
            return surround("expected expression, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_expr_or_assignment:
            return surround("expected expression or assignment, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_expr_or_var_decl:
            return surround("expected expression or var decl, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_fn:
            return surround("expected function, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_inlinable:
            return surround("expected 'while' or 'for', found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_labelable:
            return surround("expected 'while', 'for', 'inline', or '{', found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_param_list:
            return surround("expected parameter list, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_prefix_expr:
            return surround("expected prefix expression, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_primary_type_expr:
            return surround("expected primary type expression, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_pub_item: return str_from_cstr("expected function or variable declaration after pub");
        case ZIG_ERROR_expected_return_type:
            return surround("expected return type expression, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_semi_or_else: return str_from_cstr("expected ';' or 'else' after statement");
        case ZIG_ERROR_expected_semi_or_lbrace: return str_from_cstr("expected ';' or block after function prototype");
        case ZIG_ERROR_expected_statement:
            return surround("expected statement, found '", token_symbol(ast, error->token), "'");
        case ZIG_ERROR_expected_suffix_op:
            return surround("expected pointer dereference, optional unwrap, or field access, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_type_expr:
            return surround("expected type expression, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_var_decl:
            return surround("expected variable declaration, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_var_decl_or_fn:
            return surround("expected variable declaration or function, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_loop_payload:
            return surround("expected loop payload, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_expected_container:
            return surround("expected a struct, enum or union, found '", token_symbol(ast, found), "'");
        case ZIG_ERROR_extern_fn_body: return str_from_cstr("extern functions have no body");
        case ZIG_ERROR_extra_addrspace_qualifier: return str_from_cstr("extra addrspace qualifier");
        case ZIG_ERROR_extra_align_qualifier: return str_from_cstr("extra align qualifier");
        case ZIG_ERROR_extra_allowzero_qualifier: return str_from_cstr("extra allowzero qualifier");
        case ZIG_ERROR_extra_const_qualifier: return str_from_cstr("extra const qualifier");
        case ZIG_ERROR_extra_volatile_qualifier: return str_from_cstr("extra volatile qualifier");
        case ZIG_ERROR_ptr_mod_on_array_child_type:
            return surround("pointer modifier '", token_symbol(ast, error->token), "' not allowed on array child type");
        case ZIG_ERROR_invalid_bit_range: return str_from_cstr("bit range only allowed on single item pointers");
        case ZIG_ERROR_same_line_doc_comment: return str_from_cstr("same line documentation comment");
        case ZIG_ERROR_unattached_doc_comment: return str_from_cstr("unattached documentation comment");
        case ZIG_ERROR_test_doc_comment: return str_from_cstr("documentation comments cannot be attached to tests");
        case ZIG_ERROR_comptime_doc_comment: return str_from_cstr("documentation comments cannot be attached to comptime blocks");
        case ZIG_ERROR_varargs_nonfinal: return str_from_cstr("function prototype has parameter after varargs");
        case ZIG_ERROR_expected_semi_after_decl: return str_from_cstr("expected ';' after declaration");
        case ZIG_ERROR_expected_semi_after_stmt: return str_from_cstr("expected ';' after statement");
        case ZIG_ERROR_expected_comma_after_field: return str_from_cstr("expected ',' after field");
        case ZIG_ERROR_expected_comma_after_arg: return str_from_cstr("expected ',' after argument");
        case ZIG_ERROR_expected_comma_after_param: return str_from_cstr("expected ',' after parameter");
        case ZIG_ERROR_expected_comma_after_initializer: return str_from_cstr("expected ',' after initializer");
        case ZIG_ERROR_expected_comma_after_switch_prong: return str_from_cstr("expected ',' after switch prong");
        case ZIG_ERROR_expected_comma_after_for_operand: return str_from_cstr("expected ',' after for operand");
        case ZIG_ERROR_expected_comma_after_capture: return str_from_cstr("expected ',' after for capture");
        case ZIG_ERROR_expected_initializer: return str_from_cstr("expected field initializer");
        case ZIG_ERROR_mismatched_binary_op_whitespace:
            return surround("binary operator '", zig_token_lexeme(ast.tokens[error->token].tag),
                            "' has whitespace on one side, but not the other");
        case ZIG_ERROR_invalid_ampersand_ampersand: return str_from_cstr("ambiguous use of '&&'; use 'and' for logical AND, or change whitespace to ' & &' for bitwise AND");
        case ZIG_ERROR_c_style_container: {
            Str out = surround("'", zig_token_symbol(error->expected_tag), " ");
            str_append(&out, zig_ast_token_slice(source, ast, error->token));
            str_append_cstr(&out, "' is invalid");
            return out;
        }
        case ZIG_ERROR_zig_style_container: {
            Str out = surround("to declare a container do 'const ", zig_ast_token_slice(source, ast, error->token), " = ");
            str_append(&out, zig_token_symbol(error->expected_tag));
            str_push(&out, '\'');
            return out;
        }
        case ZIG_ERROR_previous_field: return str_from_cstr("field before declarations here");
        case ZIG_ERROR_next_field: return str_from_cstr("field after declarations here");
        case ZIG_ERROR_expected_var_const: return str_from_cstr("expected 'var' or 'const' before variable declaration");
        case ZIG_ERROR_wrong_equal_var_decl: return str_from_cstr("variable initialized with '==' instead of '='");
        case ZIG_ERROR_var_const_decl: return str_from_cstr("use 'var' or 'const' to declare variable");
        case ZIG_ERROR_extra_for_capture: return str_from_cstr("extra capture in for loop");
        case ZIG_ERROR_for_input_not_captured: return str_from_cstr("for input is not captured");
        case ZIG_ERROR_invalid_byte: return invalid_byte(source, ast, error);
        case ZIG_ERROR_expected_token: {
            Str out = surround("expected '", zig_token_symbol(error->expected_tag), "', found ");
            if (ast.tokens[found].tag == ZIG_TOKEN_invalid) {
                str_append_cstr(&out, "invalid bytes");
            } else {
                str_push(&out, '\'');
                str_append(&out, token_symbol(ast, found));
                str_push(&out, '\'');
            }
            return out;
        }
        case ZIG_ERROR_nesting_too_deep:
            // Not a Zig error: see kMaxNesting.
            return str_printf("nesting too deep: more than %u levels", ZIG_MAX_NESTING);
    }
    return (Str)STR_INIT;
}

static ZigRenderedError rendered(StrView source, size_t offset, Str message, bool note) {
    ZigRenderedError out = {offset, 0, 0, message, note};
    size_t start = 0;
    for (size_t i = 0; i < offset && i < source.len; i++) {
        if (source.ptr[i] == '\n') {
            out.line++;
            start = i + 1;
        }
    }
    out.column = offset - start;
    return out;
}

ZigRenderedErrors zig_ast_render_errors(StrView source, ZigAstView ast, const ZigAstError *errors, size_t count) {
    ZigRenderedErrors out = ARRAY_INIT;
    if (!count) return out;
    const ZigAstError *error = &errors[0];
    ZigTokenIndex tok = error->token + (error->token_is_prev ? 1u : 0u);
    size_t start = ast.tokens[tok].start;
    StrView rest = sv_tail(source, start);
    if (error->tag != ZIG_ERROR_nesting_too_deep && ast.tokens[tok].tag == ZIG_TOKEN_invalid && rest.len &&
        (rest.ptr[0] == '"' || rest.ptr[0] == '\'' || rest.ptr[0] == '/' || sv_starts_with(rest, SV_LIT("\\\\")))) {
        size_t len = zig_ast_token_slice(source, ast, tok).len;
        size_t bad = 0;
        for (; bad < len; bad++) {
            unsigned char c = (unsigned char)rest.ptr[bad];
            if (c <= 0x09 || (c >= 0x0b && c <= 0x1f) || c == 0x7f) break;
        }
        ZigAstError invalid = {.tag = ZIG_ERROR_invalid_byte, .token = tok, .offset = bad};
        ZigRenderedError item = rendered(source, start + bad, zig_ast_render_error(source, ast, &invalid), false);
        array_push(&out, item);
        return out;
    }
    size_t offset = ast.tokens[error->token].start;
    if (error->token_is_prev) offset += zig_ast_token_slice(source, ast, error->token).len;
    ZigRenderedError primary = rendered(source, offset, zig_ast_render_error(source, ast, error), false);
    array_push(&out, primary);
    for (size_t i = 1; i < count && errors[i].is_note; i++) {
        const ZigAstError *note = &errors[i];
        ZigRenderedError item = rendered(source, ast.tokens[note->token].start,
                                         zig_ast_render_error(source, ast, note), true);
        array_push(&out, item);
    }
    return out;
}

void zig_ast_rendered_errors_free(ZigRenderedErrors *errors) {
    for (size_t i = 0; i < errors->len; i++) str_free(&errors->items[i].message);
    array_free(errors);
}

StrView zig_ast_node_source(StrView source, ZigAstView ast, ZigNodeIndex index) {
    ZigTokenIndex first = zig_ast_first_token(ast, index), last = zig_ast_last_token(ast, index);
    size_t start = ast.tokens[first].start;
    size_t end = ast.tokens[last].start + zig_ast_token_slice(source, ast, last).len;
    return sv_sub(source, start, end - start);
}
