#include "crystal_format_layout.h"

#include "base/mem.h"

#include <string.h>

void crystal_format_state_init(CrystalFormatState* state, StrView source) {
    *state = (CrystalFormatState){.exp_needs_indent_ = true};
    intmap_init(&state->hash_same_line_, sizeof(bool));
    state->source_ = str_from(source);
}

void crystal_format_state_free(CrystalFormatState* state, void (*destroy_token)(void*)) {
    while (state->heredoc_infos_) {
        CrystalFormatHeredoc* info = state->heredoc_infos_;
        state->heredoc_infos_ = info->next;
        destroy_token(info->token);
        free(info);
    }
    str_free(&state->source_);
    str_free(&state->output_);
    str_free(&state->line_output_);
    str_free(&state->last_write_);
    array_free(&state->when_infos_);
    array_free(&state->hash_infos_);
    array_free(&state->assign_infos_);
    array_free(&state->heredoc_fixes_);
    array_free(&state->comment_columns_);
    array_free(&state->preserve_lines_);
    array_free(&state->doc_comments_);
    intmap_free(&state->hash_same_line_);
    while (state->scopes_.len) crystal_format_pop_scope(state);
    array_free(&state->scopes_);
}

CrystalFormatHeredoc* crystal_format_queue_heredoc(CrystalFormatState* state, void* node, void* token) {
    CrystalFormatHeredoc* info = xmalloc(sizeof(*info));
    *info = (CrystalFormatHeredoc){
        state->heredoc_infos_, node, token, state->line_, state->column_, state->indent_, state->string_continuation_
    };
    state->heredoc_infos_ = info;
    return info;
}

void crystal_format_add_align(CrystalFormatAlignArray* array, const CrystalFormatAlignInfo* info) {
    array_push(array, *info);
}

void crystal_format_drop_align(CrystalFormatAlignArray* array, uint64_t id) {
    size_t kept = 0;
    for (size_t i = 0; i < array->len; ++i) {
        if (array->items[i].id != id) array->items[kept++] = array->items[i];
    }
    array->len = kept;
}

void crystal_format_add_heredoc(CrystalFormatState* state, const CrystalFormatHeredocFix* fix) {
    array_push(&state->heredoc_fixes_, *fix);
}

void crystal_format_add_comment_column(CrystalFormatState* state, int column) {
    array_push(&state->comment_columns_, column);
}

void crystal_format_record_fence(CrystalFormatState* state, bool bare, bool format) {
    if (state->doc_open_ && bare) {
        if (state->doc_needs_format_) {
            const CrystalFormatDocRange range = {state->doc_start_, state->line_ - 1};
            array_push(&state->doc_comments_, range);
        }
        state->doc_open_ = false;
    } else {
        state->doc_start_ = state->line_ + 1;
        state->doc_open_ = true;
        state->doc_needs_format_ = format;
    }
}

static size_t preserve_position(const CrystalFormatColumnArray* lines, int line) {
    size_t left = 0;
    size_t right = lines->len;
    while (left < right) {
        const size_t middle = left + (right - left) / 2;
        if (lines->items[middle] < line) left = middle + 1;
        else right = middle;
    }
    return left;
}

void crystal_format_preserve_line(CrystalFormatState* state, int line) {
    CrystalFormatColumnArray* lines = &state->preserve_lines_;
    const size_t position = preserve_position(lines, line);
    if (position == lines->len) array_push(lines, line);
    else if (lines->items[position] != line) array_insert(lines, position, line);
}

void crystal_format_preserve_lines(CrystalFormatState* state, int start, int end) {
    for (int line = start; line < end; ++line) crystal_format_preserve_line(state, line);
}

void crystal_format_merge_preserved(CrystalFormatState* state, const CrystalFormatState* source, int offset) {
    for (size_t i = 0; i < source->preserve_lines_.len; ++i)
        crystal_format_preserve_line(state, source->preserve_lines_.items[i] + offset);
}

bool crystal_format_line_preserved(const CrystalFormatState* state, int line) {
    const CrystalFormatColumnArray* lines = &state->preserve_lines_;
    const size_t position = preserve_position(lines, line);
    return position < lines->len && lines->items[position] == line;
}

void crystal_format_mark_hash(CrystalFormatState* state, uint64_t id) {
    intmap_put(&state->hash_same_line_, id, NULL);
}

void crystal_format_finish_hash(CrystalFormatState* state, uint64_t id) {
    if (intmap_has(&state->hash_same_line_, id)) crystal_format_drop_align(&state->hash_infos_, id);
}

bool crystal_format_assignment_gap(CrystalFormatState* state, int target, int* gap) {
    if (!state->has_assign_length_) return false;
    *gap = state->assign_length_ - target;
    state->has_assign_length_ = false;
    return true;
}

void crystal_format_push_scope(CrystalFormatState* state) {
    StrMap scope;
    strmap_init(&scope, sizeof(bool));
    array_push(&state->scopes_, scope);
}

void crystal_format_pop_scope(CrystalFormatState* state) {
    strmap_free(&array_last(&state->scopes_));
    --state->scopes_.len;
}

void crystal_format_scope_add(CrystalFormatState* state, StrView name) {
    strmap_put(&array_last(&state->scopes_), name, NULL);
}

int crystal_format_enter_indent(CrystalFormatState* state, int column) {
    const int previous = state->indent_;
    state->indent_ = column;
    return previous;
}

void crystal_format_leave_indent(CrystalFormatState* state, int previous, bool clear_continuation) {
    if (clear_continuation) state->passed_backslash_newline_ = false;
    state->indent_ = previous;
}

void crystal_format_state_write(CrystalFormatState* state, const char* text, size_t size) {
    str_append_n(&state->output_, text, size);
    str_append_n(&state->line_output_, text, size);
    size_t start = size;
    while (start && text[start - 1] != '\n') --start;
    if (start) state->column_ = (int)crystal_utf8_length(text + start, size - start);
    else if (size) state->column_ += (int)crystal_utf8_length(text, size);
    state->wrote_newline_ = false;
    state->wrote_double_newlines_ = false;
    str_set(&state->last_write_, sv_make(text, size));
}

void crystal_format_state_line(CrystalFormatState* state) {
    state->wrote_double_newlines_ = false;
    if (!state->wrote_comment_) state->doc_open_ = false;
    state->wrote_comment_ = false;
    str_push(&state->output_, '\n');
    str_clear(&state->line_output_);
    state->column_ = 0;
    state->wrote_newline_ = true;
}

void crystal_format_state_finish_line(CrystalFormatState* state) {
    str_clear(&state->last_write_);
    if (state->passed_backslash_newline_) {
        state->passed_backslash_newline_ = false;
        state->indent_ -= 2;
    }
}

CrystalFormatArgsResult crystal_format_positional_args(size_t count, int indent, bool consume,
                                                       const CrystalFormatArgsOps* ops, void* context) {
    CrystalFormatArgsResult result = {0};
    bool next_needs_indent = ops->state(context).token == CRYSTAL_TOK_NEWLINE;
    if (next_needs_indent) {
        if (consume) {
            ops->action(context, CRYSTAL_ARGS_CONSUME_NEWLINES, indent);
            ops->action(context, CRYSTAL_ARGS_SKIP_NEWLINES, indent);
        } else {
            ops->action(context, CRYSTAL_ARGS_WRITE_LINE, indent);
            ops->action(context, CRYSTAL_ARGS_ADVANCE_LINE, indent);
        }
        result.newlines = true;
    }

    ops->action(context, CRYSTAL_ARGS_SKIP_NEWLINES, indent);
    for (size_t i = 0; i < count; ++i) {
        ops->argument(context, i, next_needs_indent, indent);
        next_needs_indent = false;
        if (i + 1 == count) break;

        const CrystalFormatArgsState after_argument = ops->state(context);
        if (after_argument.heredoc && after_argument.token == CRYSTAL_TOK_NEWLINE) {
            ops->action(context, CRYSTAL_ARGS_SKIP_NEWLINES, indent);
            ops->action(context, CRYSTAL_ARGS_WRITE_INDENT, indent);
        } else {
            ops->action(context, CRYSTAL_ARGS_SKIP_SPACE, indent);
        }
        ops->action(context, CRYSTAL_ARGS_WRITE_COMMA, indent);
        if (ops->state(context).continuation) {
            ops->action(context, CRYSTAL_ARGS_WRITE_LINE, indent);
            next_needs_indent = true;
            result.newlines = true;
        } else {
            result.comment = ops->comment(context, indent);
            if (!result.comment && ops->state(context).token == CRYSTAL_TOK_NEWLINE) {
                ops->action(context, CRYSTAL_ARGS_CONSUME_NEWLINES, indent);
                next_needs_indent = true;
                result.newlines = true;
            } else if (!result.comment) {
                ops->action(context, CRYSTAL_ARGS_WRITE_SPACE, indent);
            }
        }
        ops->action(context, CRYSTAL_ARGS_SKIP_NEWLINES, indent);
    }
    return result;
}

CrystalCallArgsResult crystal_format_call_arguments(bool positional, bool named, bool block, int indent, bool consume,
                                                     const CrystalCallArgsOps* ops, void* context) {
    CrystalCallArgsResult result = {.indent = indent};
    if (positional) result = ops->positional(context, indent, consume);
    if (named) {
        const CrystalCallArgsResult named_result = ops->named(context, result.indent);
        result.newlines = named_result.newlines;
        result.indent = named_result.indent;
        if (!positional && named_result.comment) result.comment = true;
    }
    if (block) result.newlines = ops->block(context, result.indent);
    return result;
}

void crystal_format_close_arguments(int column, bool multiline, bool final_newline, bool comment,
                                    const CrystalCloseArgsOps* ops, void* context) {
    if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
        ops->action(context, CRYSTAL_CLOSE_ADVANCE, column);
        comment = ops->skip(context, column + 2, true) || comment;
        if (ops->token(context) == CRYSTAL_TOK_NEWLINE && multiline) {
            ops->action(context, CRYSTAL_CLOSE_COMMA, column);
            ops->action(context, CRYSTAL_CLOSE_LINE, column);
            ops->skip(context, column + 2, false);
            ops->action(context, CRYSTAL_CLOSE_INDENT, column);
            ops->skip(context, column, false);
        } else {
            comment = ops->skip(context, column + 2, false) || comment;
            if (multiline) {
                if (!comment) {
                    ops->action(context, CRYSTAL_CLOSE_COMMA, column);
                    ops->action(context, CRYSTAL_CLOSE_LINE, column);
                }
                ops->action(context, CRYSTAL_CLOSE_INDENT, column);
            }
        }
    } else if (comment) {
        ops->action(context, CRYSTAL_CLOSE_INDENT, column);
    }
    ops->action(context, CRYSTAL_CLOSE_CHECK, column);
    if (final_newline) {
        if (!ops->wrote_newline(context)) ops->action(context, CRYSTAL_CLOSE_LINE, column);
        ops->action(context, CRYSTAL_CLOSE_INDENT, column);
    }
    ops->action(context, CRYSTAL_CLOSE_PAREN, column);
    ops->action(context, CRYSTAL_CLOSE_ADVANCE, column);
}

void crystal_format_named_separator(bool positional, int indent, const CrystalExtraArgOps* ops, void* context) {
    ops->skip(context, indent);
    if (!positional) return;
    ops->action(context, CRYSTAL_ARG_TOKEN_COMMA, indent);
    const bool comment = ops->skip(context, indent);
    const CrystalFormatArgsState state = ops->state(context);
    if (comment || state.token == CRYSTAL_TOK_NEWLINE) {
        if (!state.heredoc) ops->action(context, CRYSTAL_ARG_INDENT, indent);
    } else {
        ops->action(context, CRYSTAL_ARG_SPACE, indent);
    }
}

bool crystal_format_block_separator(int indent, const CrystalExtraArgOps* ops, void* context) {
    bool newline = false;
    ops->action(context, CRYSTAL_ARG_SKIP_NEWLINES, indent);
    if (ops->state(context).token == CRYSTAL_TOK_OP_COMMA) {
        ops->action(context, CRYSTAL_ARG_RAW_COMMA, indent);
        ops->action(context, CRYSTAL_ARG_ADVANCE_SPACE, indent);
        newline = ops->state(context).token == CRYSTAL_TOK_NEWLINE;
        if (newline) {
            ops->action(context, CRYSTAL_ARG_LINE, indent);
            ops->action(context, CRYSTAL_ARG_INDENT, indent);
        } else {
            ops->action(context, CRYSTAL_ARG_SPACE, indent);
        }
    }
    ops->action(context, CRYSTAL_ARG_SKIP_NEWLINES, indent);
    ops->action(context, CRYSTAL_ARG_TOKEN_AMP, indent);
    ops->action(context, CRYSTAL_ARG_SKIP_NEWLINES, indent);
    return newline;
}

void crystal_format_binary_layout(CrystalTokenKind token, CrystalTokenKind alternative, int column,
                                  const CrystalBinaryLayoutOps* ops,
                                  void* context) {
    ops->left(context);
    ops->skip(context);
    if (ops->token(context) == alternative) {
        ops->assignment(context, alternative);
        return;
    }
    const bool comment = ops->operator_token(context, token);
    if (comment || ops->token(context) == CRYSTAL_TOK_NEWLINE) {
        const CrystalBinaryIndent state = ops->indent(context);
        const int next_indent = state.inside_call ? (column == 0 ? 2 : column) :
                                (state.inside_condition ? state.indent : state.indent + 2);
        ops->right(context, true, next_indent);
        return;
    }
    ops->skip(context);
    ops->right(context, false, 0);
}

void crystal_format_assignment_value(CrystalNodeKind kind, bool after_equals, bool align,
                                     const CrystalAssignLayoutOps* ops, void* context) {
    CrystalAssignLayoutState state = ops->state(context);
    if (after_equals) {
        if (state.token == CRYSTAL_TOK_NEWLINE) {
            ops->multiline(context);
            return;
        }
        ops->space(context);
        state = ops->state(context);
    }
    const bool align_to_column = state.keyword == CRYSTAL_KW_IF || state.keyword == CRYSTAL_KW_CASE ||
                                 kind == CRYSTAL_NODE_MacroIf;
    ops->inline_value(context, align_to_column);
    if (align && kind == CRYSTAL_NODE_NumberLiteral) ops->align(context, state.column);
}

void crystal_format_control_layout(const void* expression, const CrystalControlLayoutOps* ops, void* context) {
    const bool parenthesized = ops->token(context) == CRYSTAL_TOK_OP_LPAREN;
    if (parenthesized) ops->open(context);
    if (expression) {
        if (!parenthesized) ops->space(context);
        ops->skip(context);
        const void* first;
        bool arguments = false;
        if (ops->tuple(expression, &first)) {
            const int braces = ops->opening_braces(context);
            int depth = 1;
            while (first && ops->tuple(first, &first)) ++depth;
            /* The parser can wrap several arguments in an implicit tuple. */
            arguments = braces < depth;
        }
        ops->expression(context, arguments, parenthesized);
        if (!arguments || parenthesized) ops->skip(context);
    }
    if (parenthesized) ops->close(context);
}

void crystal_format_yield_layout(bool scoped, bool arguments, const CrystalYieldLayoutOps* ops, void* context) {
    if (scoped) {
        ops->scope(context);
        ops->space(context);
    }
    ops->keyword(context);
    if (ops->token(context) == CRYSTAL_TOK_OP_LPAREN) {
        ops->parenthesized(context);
    } else {
        if (arguments) ops->space(context);
        ops->arguments(context);
    }
}

void crystal_format_multi_values(size_t count, const CrystalMultiValueOps* ops, void* context) {
    for (size_t i = 0; i < count; ++i) {
        ops->value(context, i);
        if (i + 1 < count && ops->skip(context) == CRYSTAL_TOK_OP_COMMA) ops->comma(context);
    }
}

void crystal_format_when_conditions(size_t count, const CrystalWhenConditionsOps* ops, void* context) {
    bool indent = false;
    for (size_t i = 0; i < count; ++i) {
        ops->condition(context, i, indent);
        indent = false;
        if (i + 1 == count || ops->skip(context) != CRYSTAL_TOK_OP_COMMA) continue;
        ops->comma(context);
        const bool comment = ops->comment(context);
        if (comment || ops->token(context) == CRYSTAL_TOK_NEWLINE) {
            if (!comment) ops->line(context);
            ops->skip(context);
            indent = true;
        } else {
            ops->space(context);
        }
    }
}

bool crystal_format_align_numeric_arms(size_t count, CrystalNumericWhen numeric, const void* context) {
    for (size_t i = 0; i < count; ++i) {
        if (!numeric(context, i)) return false;
    }
    return true;
}

void crystal_format_select_layout(size_t arms, bool otherwise, const CrystalSelectLayoutOps* ops, void* context) {
    ops->begin(context);
    for (size_t i = 0; i < arms; ++i) {
        const bool comment = ops->condition(context, i);
        const CrystalAssignLayoutState state = ops->state(context);
        bool nested = true;
        if (state.token == CRYSTAL_TOK_OP_SEMICOLON || state.keyword == CRYSTAL_KW_THEN) {
            ops->advance(context);
            nested = ops->state(context).token == CRYSTAL_TOK_NEWLINE;
            if (nested) ops->line(context);
            else ops->separator(context, state.token != CRYSTAL_TOK_OP_SEMICOLON);
        } else if (!comment) {
            ops->line(context);
        }
        ops->skip(context);
        ops->body(context, i, nested);
        if (!nested) ops->line(context);
        ops->skip(context);
    }
    if (otherwise) ops->otherwise(context);
    ops->end(context);
}

void crystal_format_when_body(int start_line, const CrystalWhenBodyOps* ops, void* context) {
    const CrystalWhenBodyState head = ops->state(context);
    const bool semicolon = head.token == CRYSTAL_TOK_OP_SEMICOLON;
    if (!semicolon && head.keyword != CRYSTAL_KW_THEN) {
        ops->body(context, true);
        return;
    }
    ops->advance(context, semicolon);
    if (ops->state(context).token == CRYSTAL_TOK_NEWLINE) {
        ops->body(context, true);
        return;
    }
    ops->separator(context);
    const int end_column = ops->state(context).column;
    ops->body(context, false);
    const CrystalWhenBodyState after = ops->state(context);
    if (after.line == start_line) ops->align(context, end_column);
    const bool comment = ops->comment(context);
    if (!comment && !after.wrote_newline) ops->line(context);
}

void crystal_format_case_layout(size_t arms, bool otherwise, const CrystalCaseLayoutOps* ops, void* context) {
    ops->begin(context);
    const bool align = crystal_format_align_numeric_arms(arms, ops->numeric, context);
    for (size_t i = 0; i < arms; ++i) {
        ops->arm(context, i, align);
        ops->after_arm(context);
    }
    ops->before_else(context);
    if (otherwise) {
        const bool comment = ops->else_header(context);
        if (comment || ops->token(context) == CRYSTAL_TOK_NEWLINE) {
            if (!comment) ops->line(context);
            ops->else_nested(context);
            ops->after_arm(context);
        } else {
            ops->else_inline(context);
        }
    }
    ops->end(context);
}

void crystal_format_exception_layout(bool implicit, bool suffix, size_t rescues, bool otherwise, bool ensure,
                                     const CrystalExceptionLayoutOps* ops, void* context) {
    if (!implicit && suffix) {
        const bool inline_begin = ops->keyword(context) == CRYSTAL_KW_BEGIN;
        if (inline_begin) ops->suffix_begin(context);
        ops->body(context, false, true);
        ops->suffix_space(context, ops->continuation(context));
        ops->suffix_clause(context, ops->keyword(context));
        if (inline_begin) ops->suffix_end(context);
        return;
    }
    const int column = ops->body(context, implicit, false);
    for (size_t i = 0; i < rescues; ++i) ops->rescue(context, i, column);
    if (otherwise) ops->clause(context, CRYSTAL_KW_ELSE, column);
    if (ensure) ops->clause(context, CRYSTAL_KW_ENSURE, column);
    if (!implicit) ops->end(context, column);
}

void crystal_format_rescue_layout(bool named, bool typed, size_t types, const CrystalRescueLayoutOps* ops, void* context) {
    if (named) ops->name(context);
    if (!typed) return;
    ops->type_prefix(context, named);
    for (size_t i = 0; i < types; ++i) {
        ops->type(context, i);
        if (i + 1 < types && ops->skip(context) == CRYSTAL_TOK_OP_BAR) ops->union_bar(context);
    }
}

void crystal_format_proc_args(size_t count, bool literal, const CrystalProcArgsOps* ops, void* context) {
    if (ops->token(context) != CRYSTAL_TOK_OP_LPAREN) return;
    if (count) ops->write(context, "(");
    ops->advance(context, literal);
    for (size_t i = 0; i < count; ++i) {
        ops->argument(context, i);
        ops->skip(context);
        if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
            if (i + 1 < count) ops->write(context, ", ");
            ops->advance(context, true);
        }
    }
    if (literal) ops->check_close(context);
    if (count) ops->write(context, ")");
    ops->advance(context, literal);
}

void crystal_format_proc_body(bool typed, bool empty, const CrystalProcBodyOps* ops, void* context) {
    if (typed) ops->return_type(context);
    const bool do_block = ops->do_block(context);
    ops->open(context, do_block, empty);
    if (ops->token(context) == CRYSTAL_TOK_NEWLINE) {
        ops->body(context, true);
    } else {
        ops->skip_inline(context);
        if (!empty) ops->body(context, false);
    }
    ops->close(context, do_block);
}

void crystal_format_type_vars(size_t count, int splat_index, const CrystalTypeVarsOps* ops, void* context) {
    ops->skip(context, false);
    ops->token(context, CRYSTAL_TOK_OP_LPAREN);
    ops->skip(context, true);
    for (size_t i = 0; i < count; ++i) {
        if (splat_index >= 0 && i == (size_t)splat_index) ops->token(context, CRYSTAL_TOK_OP_STAR);
        ops->name(context, i);
        if (ops->advance(context) == CRYSTAL_TOK_OP_COMMA) {
            if (i + 1 < count) ops->separator(context);
            ops->advance(context);
        }
    }
    ops->token(context, CRYSTAL_TOK_OP_RPAREN);
    ops->skip(context, false);
}

void crystal_format_annotation_end(CrystalTokenKind token, const CrystalAnnotationEndOps* ops, void* context) {
    const bool semicolon = token == CRYSTAL_TOK_OP_SEMICOLON;
    ops->skip(context, semicolon);
    ops->check_end(context);
    if (!semicolon) ops->line_indent(context);
    ops->write(context, semicolon ? "; end" : "end");
}

void crystal_format_type_declaration(CrystalTokenKind token, bool has_value, bool* needs_indent,
                                     const CrystalTypeDeclarationOps* ops, void* context) {
    if (token == CRYSTAL_TOK_OP_COMMA) {
        *needs_indent = false;
        ops->write(context, ", ");
        ops->next(context);
        return;
    }

    ops->check(context, CRYSTAL_TOK_OP_COLON);
    ops->advance(context);
    ops->write(context, " : ");
    ops->expression(context, false);
    if (has_value) {
        ops->skip_space(context);
        ops->check(context, CRYSTAL_TOK_OP_EQ);
        ops->advance(context);
        ops->write(context, " = ");
        ops->expression(context, true);
    }
}

void crystal_format_declaration(CrystalKeyword keyword, bool is_abstract, bool special, bool has_base,
                                int* depth, const CrystalDeclarationOps* ops, void* context) {
    const bool library = keyword == CRYSTAL_KW_LIB;
    const bool foreign = keyword == CRYSTAL_KW_STRUCT;
    if (library) ++*depth;
    if (keyword == CRYSTAL_KW_CLASS && is_abstract) ops->keyword(context, CRYSTAL_KW_ABSTRACT);
    CrystalKeyword spelling = keyword;
    if (keyword == CRYSTAL_KW_CLASS && special) spelling = CRYSTAL_KW_STRUCT;
    if (foreign && special) spelling = CRYSTAL_KW_UNION;
    ops->keyword(context, spelling);
    ops->name(context, foreign);
    if (keyword == CRYSTAL_KW_CLASS || keyword == CRYSTAL_KW_MODULE) ops->type_vars(context);
    if (has_base) ops->base(context, keyword == CRYSTAL_KW_ENUM ? CRYSTAL_TOK_OP_COLON : CRYSTAL_TOK_OP_LT);
    if (depth && !library) ++*depth;
    ops->body(context);
    if (depth) --*depth;
}

static bool asm_colon(CrystalTokenKind token) {
    return token == CRYSTAL_TOK_OP_COLON || token == CRYSTAL_TOK_OP_COLON_COLON;
}

void crystal_format_asm_parts(size_t count, int colon_column, bool newline,
                              const CrystalAsmPartOps* ops, void* context) {
    ops->action(context, newline ? CRYSTAL_ASM_INDENT : CRYSTAL_ASM_SPACE, -1);
    const int column = ops->column(context);
    for (size_t i = 0; i < count; ++i) {
        const bool last = i + 1 == count;
        ops->part(context, i);
        ops->action(context, CRYSTAL_ASM_SKIP_SPACE, 0);
        if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
            if (!last) ops->action(context, CRYSTAL_ASM_COMMA, 0);
            ops->action(context, CRYSTAL_ASM_ADVANCE_SPACE, 0);
        }
        if (ops->token(context) != CRYSTAL_TOK_NEWLINE) {
            ops->action(context, CRYSTAL_ASM_SKIP_LAYOUT, 0);
            if (!last || asm_colon(ops->token(context))) ops->action(context, CRYSTAL_ASM_SPACE, 0);
        } else if (last) {
            ops->action(context, CRYSTAL_ASM_ADVANCE_LAYOUT, 0);
            if (asm_colon(ops->token(context))) {
                ops->action(context, CRYSTAL_ASM_LINE, 0);
                ops->action(context, CRYSTAL_ASM_INDENT, colon_column);
            }
        } else {
            ops->action(context, CRYSTAL_ASM_CONSUME_NEWLINES, 0);
            ops->action(context, CRYSTAL_ASM_INDENT, column);
            ops->action(context, CRYSTAL_ASM_SKIP_LAYOUT, 0);
        }
    }
}

bool crystal_format_asm_layout(bool outputs, bool inputs, bool clobbers, bool options,
                               int* indent, const CrystalAsmLayoutOps* ops, void* context) {
    const int column = ops->column(context);
    ops->write_token(context, CRYSTAL_TOK_OP_LPAREN);
    ops->action(context, CRYSTAL_ASM_SKIP_SPACE, 0);
    const bool multiline = ops->token(context) == CRYSTAL_TOK_NEWLINE;
    if (multiline) {
        *indent += 2;
        ops->action(context, CRYSTAL_ASM_CONSUME_NEWLINES, 0);
    }
    ops->action(context, CRYSTAL_ASM_SKIP_LAYOUT, 0);
    ops->template_string(context, multiline);
    ops->action(context, CRYSTAL_ASM_SKIP_SPACE, 0);
    if (ops->token(context) == CRYSTAL_TOK_NEWLINE) {
        ops->action(context, CRYSTAL_ASM_CONSUME_NEWLINES, 0);
        if (outputs || inputs) ops->action(context, CRYSTAL_ASM_INDENT, column + 4);
    }
    ops->action(context, CRYSTAL_ASM_SKIP_LAYOUT, 0);

    const bool parts[] = {false, outputs, inputs, clobbers, options};
    int expected = 4;
    while (expected > 0 && !parts[expected]) --expected;
    if (expected) ops->action(context, CRYSTAL_ASM_SPACE, 0);
    const int colon_column = ops->column(context);
    int index = 0;
    while (index < expected) {
        const CrystalTokenKind token = ops->token(context);
        if (asm_colon(token)) {
            ops->write_token(context, token);
            index += token == CRYSTAL_TOK_OP_COLON_COLON ? 2 : 1;
        } else if (index) {
            return false;
        }
        ops->action(context, CRYSTAL_ASM_SKIP_SPACE, 0);
        ops->action(context, CRYSTAL_ASM_CONSUME_NEWLINES, 0);
        if (index == 0 || index > 4) break;
        if (parts[index] || index == 4) ops->part(context, index, colon_column);
    }
    while (asm_colon(ops->token(context))) ops->action(context, CRYSTAL_ASM_ADVANCE_LAYOUT, 0);
    ops->action(context, CRYSTAL_ASM_SKIP_LAYOUT, 0);
    if (multiline) {
        *indent -= 2;
        if (!ops->wrote_newline(context)) ops->action(context, CRYSTAL_ASM_LINE, 0);
        ops->action(context, CRYSTAL_ASM_INDENT, -1);
    }
    ops->write_token(context, CRYSTAL_TOK_OP_RPAREN);
    return true;
}

void crystal_format_external_var(const CrystalExternalVarOps* ops, void* context) {
    ops->check_global(context);
    if (ops->value(context) == CRYSTAL_TOK_OP_EQ) {
        ops->equals(context);
        ops->value(context);
    }
    ops->type(context);
}

void crystal_format_type_binding(CrystalKeyword keyword, const CrystalTypeBindingOps* ops, void* context) {
    const bool uninitialized = keyword == CRYSTAL_KW_UNINITIALIZED;
    if (!uninitialized) ops->keyword(context, keyword);
    ops->name(context);
    ops->skip(context, uninitialized);
    ops->equals(context);
    ops->skip(context, true);
    if (uninitialized) {
        ops->keyword(context, keyword);
        ops->skip(context, true);
    }
    ops->type(context);
}

void crystal_format_proc_pointer(bool global, bool receiver, const CrystalProcPointerOps* ops, void* context) {
    ops->token(context, CRYSTAL_TOK_OP_MINUS_GT);
    ops->skip(context, true);
    if (global) {
        ops->token(context, CRYSTAL_TOK_OP_COLON_COLON);
        ops->skip(context, true);
    }
    if (receiver) {
        ops->receiver(context);
        ops->skip(context, false);
        ops->token(context, CRYSTAL_TOK_OP_PERIOD);
        ops->skip(context, true);
    }
    if (ops->name(context) == CRYSTAL_TOK_OP_EQ) ops->advance(context);
    ops->arguments(context);
}

void crystal_format_asm_operand(const CrystalAsmOperandOps* ops, void* context) {
    ops->expression(context, true);
    ops->skip(context);
    ops->token(context, CRYSTAL_TOK_OP_LPAREN);
    ops->skip(context);
    ops->expression(context, false);
    ops->skip(context);
    ops->token(context, CRYSTAL_TOK_OP_RPAREN);
}

void crystal_format_block_layout(bool needs_space, int* indent, const CrystalBlockLayoutOps* ops, void* context) {
    bool comma = false;
    bool comment = false;
    if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
        ops->advance(context);
        if (ops->token(context) == CRYSTAL_TOK_SPACE) ops->advance(context);
        comment = ops->token(context) == CRYSTAL_TOK_COMMENT;
        comma = !comment;
        if (comment) {
            ops->write(context, ",");
            *indent += 2;
        }
        ops->skip(context);
        if (comment) *indent -= 2;
    }

    if (ops->is_do(context)) {
        ops->do_block(context, comment);
    } else if (ops->token(context) == CRYSTAL_TOK_OP_LCURLY) {
        if (comma) ops->write(context, ",");
        const bool empty = ops->brace_open(context);
        if (ops->token(context) == CRYSTAL_TOK_NEWLINE) {
            ops->brace_body(context, true);
            ops->skip(context);
            ops->indent(context);
        } else {
            if (!empty) {
                ops->write(context, " ");
                ops->brace_body(context, false);
            }
            ops->skip(context);
            ops->write(context, " ");
        }
        ops->brace_close(context);
    } else {
        if (comma) ops->write(context, ",");
        if (needs_space) ops->write(context, " ");
        ops->short_block(context);
    }
}

static bool format_block_arg(const CrystalBlockArgsOps* ops, void* context) {
    if (ops->token(context) == CRYSTAL_TOK_OP_STAR) ops->write_token(context, CRYSTAL_TOK_OP_STAR, false);
    switch (ops->token(context)) {
        case CRYSTAL_TOK_OP_LPAREN:
            ops->write(context, "(");
            ops->advance(context, true);
            for (;;) {
                if (!format_block_arg(ops, context)) return false;
                if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) ops->advance(context, true);
                if (ops->token(context) == CRYSTAL_TOK_OP_RPAREN) break;
                ops->write(context, ", ");
            }
            ops->advance(context, false);
            ops->write(context, ")");
            break;
        case CRYSTAL_TOK_IDENT:
            ops->identifier(context);
            ops->advance(context, false);
            break;
        case CRYSTAL_TOK_UNDERSCORE:
            ops->write(context, "_");
            ops->advance(context, false);
            break;
        default:
            return false;
    }
    ops->skip(context, true);
    return true;
}

bool crystal_format_block_args(size_t count, const CrystalBlockArgsOps* ops, void* context) {
    if (!count) return true;
    ops->write_token(context, CRYSTAL_TOK_OP_BAR, true);
    ops->skip(context, true);
    for (size_t i = 0; i < count; ++i) {
        if (!format_block_arg(ops, context)) return false;
        if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
            ops->advance(context, true);
            if (i + 1 < count) ops->write(context, ", ");
        }
    }
    ops->skip(context, true);
    ops->write_token(context, CRYSTAL_TOK_OP_BAR, false);
    ops->skip(context, false);
    return true;
}

CrystalCallArgsLayout crystal_format_call_args_layout(bool remove_empty, bool has_arguments, bool continuation,
                                                     const CrystalCallArgsLayoutOps* ops, void* context) {
    CrystalCallArgsLayout layout = {0};
    if (ops->token(context) == CRYSTAL_TOK_OP_LPAREN) {
        ops->open(context);
        if (remove_empty) {
            ops->discard_empty(context);
            layout.ended = true;
            return layout;
        }
        ops->write(context, "(");
        layout.parenthesized = true;
    } else {
        if (!has_arguments) return layout;
        if (!continuation) ops->write(context, " ");
        ops->skip_space(context);
    }

    const CrystalFormatArgsResult arguments = ops->arguments(context, layout.parenthesized);
    layout.newlines = arguments.newlines;
    layout.comment = arguments.comment;
    if (layout.parenthesized) {
        if (!layout.comment) layout.comment = ops->skip_space(context);
        layout.ends_with_newline = ops->token(context) == CRYSTAL_TOK_NEWLINE;
        ops->trailing_space(context, layout.ends_with_newline);
    }
    return layout;
}

bool crystal_format_call_block(CrystalCallArgsLayout* layout, bool has_args, int indent,
                               const CrystalCallBlockOps* ops, void* context) {
    bool needs_space = !layout->parenthesized || has_args;
    ops->skip(context, false);
    if (!layout->parenthesized) {
        ops->block(context, indent, needs_space);
        return false;
    }
    if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
        ops->advance(context, false);
        const bool comment_newline = ops->comma_comment(context, indent);
        if (comment_newline || ops->token(context) == CRYSTAL_TOK_NEWLINE) {
            if (!comment_newline) {
                ops->advance(context, true);
                ops->write(context, ",");
                ops->line(context);
            }
            needs_space = false;
            if (ops->token(context) != CRYSTAL_TOK_OP_RPAREN) indent += 2;
            ops->indent(context, indent);
        } else if (ops->token(context) != CRYSTAL_TOK_OP_RPAREN) {
            ops->write(context, ",");
        }
    }
    const bool outside = ops->token(context) == CRYSTAL_TOK_OP_RPAREN;
    if (outside) {
        if (layout->ends_with_newline) {
            if (!layout->comment && !ops->wrote_newline(context)) ops->line(context);
            ops->indent(context, -1);
        }
        ops->write(context, ")");
        ops->advance(context, true);
    }
    ops->block(context, indent, needs_space);
    if (!outside) {
        ops->skip(context, false);
        if (ops->token(context) == CRYSTAL_TOK_NEWLINE) layout->ends_with_newline = true;
        ops->skip(context, true);
    }
    return outside;
}

void crystal_format_setter(CrystalTokenKind index, const CrystalSetterOps* ops, void* context) {
    if (index == CRYSTAL_TOK_OP_LSQUARE) {
        ops->write(context, "[");
        ops->advance(context, true, true);
        ops->arguments(context, true);
        ops->skip(context, true);
        ops->token_write(context, CRYSTAL_TOK_OP_RSQUARE);
        ops->skip(context, true);
    } else if (index == CRYSTAL_TOK_OP_LSQUARE_RSQUARE) {
        ops->token_write(context, index);
        ops->advance(context, true, true);
    } else {
        ops->skip(context, false);
        ops->advance(context, false, false);
        if (ops->token(context) == CRYSTAL_TOK_OP_LPAREN) {
            ops->write(context, "=(");
            ops->regex(context);
            ops->advance(context, false, false);
            ops->arguments(context, false);
            ops->skip(context, true);
            ops->token_write(context, CRYSTAL_TOK_OP_RPAREN);
            return;
        }
    }
    ops->write(context, " =");
    if (index == CRYSTAL_TOK_OP_LSQUARE || index == CRYSTAL_TOK_OP_LSQUARE_RSQUARE) {
        ops->advance(context, true, false);
    } else {
        ops->skip(context, false);
    }
    ops->value(context);
}

void crystal_format_index_close(bool newlines, bool block, bool has_args, bool optional, bool assignment,
                                const CrystalIndexCloseOps* ops, void* context) {
    const CrystalTokenKind token = ops->token(context);
    if (token == CRYSTAL_TOK_OP_COMMA || token == CRYSTAL_TOK_NEWLINE) {
        if (newlines) {
            ops->write(context, ",");
            if (!ops->advance(context, true, false)) ops->line(context);
            ops->indent(context);
            ops->skip(context, true);
        } else {
            ops->advance(context, true, true);
        }
    } else if (ops->skip(context, true)) {
        ops->indent(context);
    }

    if (block && ops->token(context) == CRYSTAL_TOK_OP_AMP) {
        if (has_args) ops->write(context, ",");
        ops->block(context, has_args);
    }
    ops->close(context);
    if (optional) {
        ops->skip(context, false);
        if (ops->token(context) == CRYSTAL_TOK_OP_QUESTION) {
            ops->write(context, "?");
            ops->advance(context, false, false);
        }
    }
    if (assignment) {
        ops->skip(context, true);
        ops->write(context, " =");
        ops->assignment(context);
    }
}

void crystal_format_infix_call(bool needs_space, bool continuation, int column, const int* indent,
                               const int* in_call_or_assign, const CrystalInfixCallOps* ops, void* context) {
    if (needs_space && !continuation) ops->space(context);
    const bool continued = ops->operator_token(context);
    if (ops->line_break(context)) {
        const int next_indent = *in_call_or_assign == 0 ? *indent + 2 : (column == 0 ? 2 : column);
        ops->right(context, true, next_indent);
    } else {
        if (needs_space && !continued) ops->space(context);
        ops->right(context, false, 0);
    }
}

int crystal_format_receiver(bool dot, int previous, const int* indent,
                            const CrystalReceiverOps* ops, void* context) {
    if (dot) ops->next_dot(context);
    else ops->operator_context(context);
    ops->skip(context, false);
    if (ops->newline(context)) {
        previous = *indent + 2;
        ops->consume(context, previous);
        ops->indent(context, previous);
    }
    if (dot) {
        ops->dot(context);
        ops->skip(context, true);
    }
    return previous;
}

static bool call_name(const char* name, size_t size, const char* spelling) {
    return size == strlen(spelling) && memcmp(name, spelling, size) == 0;
}

bool crystal_format_special_call(const char* name, size_t size) {
    return call_name(name, size, "as") || call_name(name, size, "as?") ||
           call_name(name, size, "is_a?") || call_name(name, size, "nil?") ||
           call_name(name, size, "responds_to?");
}

bool crystal_format_operator_space(CrystalTokenKind token, const char* name, size_t size) {
    return token == CRYSTAL_TOK_SPACE || !(call_name(name, size, "*") || call_name(name, size, "/") ||
                                         call_name(name, size, "**") || call_name(name, size, "//"));
}

CrystalIndexCall crystal_format_index_call(const char* name, size_t size, CrystalTokenKind token) {
    if (token == CRYSTAL_TOK_OP_LSQUARE || token == CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX) {
        if (call_name(name, size, "[]")) return CRYSTAL_INDEX_READ;
        if (call_name(name, size, "[]?")) return CRYSTAL_INDEX_OPTIONAL;
    }
    if ((token == CRYSTAL_TOK_OP_LSQUARE || token == CRYSTAL_TOK_OP_LSQUARE_RSQUARE) &&
        call_name(name, size, "[]=")) return CRYSTAL_INDEX_ASSIGN;
    return CRYSTAL_INDEX_NONE;
}

bool crystal_format_implicit_receiver(bool special, bool nop, bool self, bool explicit_self) {
    return nop || (special && self && !explicit_self);
}

bool crystal_format_unwrap_call_arg(size_t count, CrystalTokenKind token, bool named, bool block,
                                    bool single_parenthesized_expression, bool empty) {
    return count == 1 && token == CRYSTAL_TOK_SPACE && !named && !block &&
           single_parenthesized_expression && !empty;
}

void crystal_format_close_list(CrystalTokenKind token, CrystalTokenKind suffix, bool newlines, bool comment,
                               bool first_newline, bool space, const CrystalCloseListOps* ops, void* context) {
    const bool immediate = token == suffix && !first_newline;
    if (!immediate) {
        if (!comment) comment = ops->skip(context);
        ops->check(context, suffix);
    }
    if (ops->wrote_newline(context)) {
        ops->indent(context);
    } else if (!immediate && newlines) {
        if (!comment) {
            ops->write(context, ",");
            ops->line(context);
        }
        ops->indent(context);
    } else if (space) {
        ops->write(context, " ");
    }
    if (!immediate) ops->skip(context);
    ops->close(context, suffix);
}

static bool list_needs_brace_space(CrystalListState state) {
    return state.token == CRYSTAL_TOK_OP_LCURLY || state.token == CRYSTAL_TOK_OP_LCURLY_LCURLY ||
           state.token == CRYSTAL_TOK_OP_LCURLY_PERCENT || state.token == CRYSTAL_TOK_OP_PERCENT ||
           state.raw_percent;
}

void crystal_format_list(size_t count, CrystalTokenKind prefix, CrystalTokenKind suffix,
                         const CrystalListOps* ops, void* context) {
    ops->open(context, prefix);
    bool comment = ops->space(context);
    CrystalListState state = ops->state(context);
    const bool first_line = comment || state.token == CRYSTAL_TOK_NEWLINE;
    bool newlines = first_line;
    bool next_indent = first_line;
    int offset = state.indent;
    int start_column = state.column;
    if (first_line) {
        offset += 2;
        start_column = offset;
        if (!count) {
            ops->empty(context, offset, suffix);
            return;
        }
        ops->line(context, offset);
    }

    bool closing_space = false;
    for (size_t i = 0; i < count; ++i) {
        if (!i && !first_line && prefix == CRYSTAL_TOK_OP_LCURLY) {
            if (list_needs_brace_space(ops->state(context))) {
                ops->write(context, " ");
                closing_space = true;
            }
        }
        ops->element(context, i, offset, next_indent);
        const bool heredoc = ops->state(context).heredoc;
        const bool last = i + 1 == count;
        comment = ops->comment(context, offset, (last || heredoc) && newlines);
        if (ops->state(context).token != CRYSTAL_TOK_OP_COMMA) continue;

        const bool wrote_comma = !comment && (!last || heredoc);
        if (wrote_comma) ops->write(context, ",");
        ops->advance(context);
        comment = ops->comment(context, offset, last && newlines);
        if (ops->state(context).token == CRYSTAL_TOK_NEWLINE) {
            if (last && !comment && !wrote_comma) {
                ops->write(context, ",");
                comment = true;
            }
            ops->line(context, offset);
            next_indent = true;
            newlines = true;
            offset = start_column;
        } else if (!last && !comment) {
            ops->write(context, " ");
            next_indent = false;
        } else if (comment) {
            next_indent = true;
            offset = start_column;
        }
    }
    ops->finish(context, suffix, newlines, comment, first_line, closing_space);
}

bool crystal_format_percent_array(size_t count, const CrystalPercentArrayOps* ops, void* context) {
    ops->raw(context, false);
    for (size_t i = 0;; ++i) {
        const bool newline = ops->newline(context);
        if (newline) ops->line(context, i == count);
        const CrystalTokenKind token = ops->advance(context);
        if (token == CRYSTAL_TOK_STRING_ARRAY_END) {
            ops->raw(context, false);
            ops->finish(context);
            return true;
        }
        if (token != CRYSTAL_TOK_STRING) return false;
        ops->raw(context, i != 0 && !newline);
    }
}

void crystal_format_hash_entry(bool named, bool string_key, const CrystalHashEntryOps* ops, void* context) {
    ops->key(context);
    if (!named) ops->skip(context);
    int middle = ops->column(context);
    const bool literal_colon = string_key && ops->token(context) == CRYSTAL_TOK_OP_COLON;
    const bool colon = named || literal_colon;
    ops->separator(context, colon ? CRYSTAL_TOK_OP_COLON : CRYSTAL_TOK_OP_EQ_GT, literal_colon);
    if (colon) middle = ops->column(context);
    const bool same_line = ops->alignment(context, middle);
    ops->skip(context);
    ops->value(context);
    if (same_line) ops->same_line(context);
}

bool crystal_format_type_open(int* depth, const CrystalTypeTokenOps* ops, void* context) {
    if (ops->token(context) != CRYSTAL_TOK_OP_LPAREN) return false;
    do {
        ops->write(context, "(");
        ops->advance(context, true, false);
        ++*depth;
    } while (ops->token(context) == CRYSTAL_TOK_OP_LPAREN);
    return true;
}

void crystal_format_type_close(int* depth, const CrystalTypeTokenOps* ops, void* context) {
    while (*depth > 0 && ops->token(context) == CRYSTAL_TOK_OP_RPAREN) {
        --*depth;
        ops->write_token(context, CRYSTAL_TOK_OP_RPAREN);
    }
}

void crystal_format_type_global(bool global, const CrystalTypeTokenOps* ops, void* context) {
    if (global && ops->token(context) == CRYSTAL_TOK_OP_COLON_COLON) {
        ops->write(context, "::");
        ops->advance(context, true, true);
    }
}

void crystal_format_type_path(size_t count, bool global, const CrystalTypeTokenOps* ops, void* context) {
    crystal_format_type_global(global, ops, context);
    for (size_t i = 0; i < count; ++i) {
        ops->skip(context, true);
        ops->constant(context);
        ops->advance(context, false, false);
        if (i + 1 < count) ops->skip(context, false);
        if (ops->token(context) == CRYSTAL_TOK_OP_COLON_COLON) {
            ops->write(context, "::");
            ops->advance(context, false, false);
        }
    }
}

void crystal_format_type_stars(int count, const CrystalTypeTokenOps* ops, void* context) {
    while (count > 0) {
        ops->skip(context, false);
        if (count >= 2 && ops->token(context) == CRYSTAL_TOK_OP_STAR_STAR) {
            ops->write(context, "**");
            ops->advance(context, false, false);
            count -= 2;
        } else {
            ops->write_token(context, CRYSTAL_TOK_OP_STAR);
            --count;
        }
    }
}

void crystal_format_tuple_items(size_t count, const CrystalTupleTypeOps* ops, void* context) {
    for (size_t i = 0; i < count; ++i) {
        ops->element(context, i);
        ops->skip(context);
        if (ops->state(context).token == CRYSTAL_TOK_OP_COMMA) {
            if (i + 1 < count) ops->write(context, ", ");
            ops->advance(context);
        }
    }
}

void crystal_format_tuple_type(size_t count, bool named, const CrystalTupleTypeOps* ops, void* context) {
    ops->token(context, CRYSTAL_TOK_OP_LCURLY);
    const bool comment = ops->skip(context);
    const bool space = count && !named && !comment && list_needs_brace_space(ops->state(context));
    if (space) ops->write(context, " ");
    crystal_format_tuple_items(count, ops, context);
    if (space) ops->write(context, " ");
    ops->token(context, CRYSTAL_TOK_OP_RCURLY);
}

void crystal_format_union_type(size_t count, int column, int* depth, bool nilable_self,
                               const CrystalUnionTypeOps* ops, void* context, void* formatter) {
    const CrystalTypeTokenOps* tokens = ops->tokens;
    if (nilable_self) {
        tokens->write(formatter, "self?");
        tokens->advance(formatter, false, false);
    } else {
        for (size_t i = 0; i < count; ++i) {
            if (tokens->token(formatter) == CRYSTAL_TOK_OP_QUESTION) {
                tokens->write(formatter, "?");
                tokens->advance(formatter, false, false);
                break;
            }
            ops->operand(context, i);
            tokens->skip(formatter, i + 1 < count);
            for (;;) {
                const CrystalTokenKind token = tokens->token(formatter);
                if (token == CRYSTAL_TOK_OP_BAR) {
                    tokens->write(formatter, " | ");
                    tokens->advance(formatter, true, false);
                    if (tokens->token(formatter) == CRYSTAL_TOK_NEWLINE) {
                        ops->line(context, column);
                        tokens->advance(formatter, true, true);
                    }
                } else if (token == CRYSTAL_TOK_OP_RPAREN && *depth > 0) {
                    --*depth;
                    tokens->write(formatter, ")");
                    tokens->advance(formatter, true, false);
                } else {
                    break;
                }
            }
        }
    }
    crystal_format_type_close(depth, tokens, formatter);
}

void crystal_format_if(bool elsif, bool close, const CrystalIfOps* ops, void* context) {
    ops->condition(context);
    ops->body(context, false);
    ops->after_body(context);
    const CrystalKeyword keyword = ops->keyword(context);
    if (keyword == CRYSTAL_KW_ELSE) {
        ops->else_header(context);
        ops->body(context, true);
    } else if (elsif && keyword == CRYSTAL_KW_ELSIF) {
        ops->elsif(context);
    }
    if (close) ops->end(context);
}

bool crystal_format_nested_end(bool empty, int column, bool end_line, const CrystalNestedEndOps* ops, void* context) {
    if (ops->skip(context, column + 2) == CRYSTAL_TOK_OP_SEMICOLON) {
        if (empty) {
            ops->inline_end(context);
            return false;
        }
        ops->advance(context);
    }
    ops->body(context, column, end_line);
    ops->end(context, column);
    return true;
}

void crystal_format_nested_body(bool empty, bool end_line, bool indented, int column, int* indent,
                                bool* continuation, const CrystalNestedBodyOps* ops, void* context) {
    ops->regex(context);
    if (empty) {
        ops->line(context);
        return;
    }
    const int previous = *indent;
    if (indented) *indent = column + 2;
    ops->line(context);
    ops->skip(context);
    ops->body(context, indented, indented ? column + 2 : column);
    if (end_line) ops->line(context);
    if (indented) {
        *continuation = false;
        *indent = previous;
    }
}

bool crystal_format_def_arg(bool newline, bool more, bool trailing_comma, const CrystalDefArgOps* ops, void* context) {
    if (newline) ops->indent(context);
    ops->argument(context);
    if (more || (newline && ops->token(context) == CRYSTAL_TOK_OP_COMMA) || trailing_comma)
        ops->write(context, ",");

    bool wrote_line = ops->skip(context, false);
    if (ops->token(context) == CRYSTAL_TOK_NEWLINE) {
        if (more) {
            ops->newlines(context);
            wrote_line = true;
        } else {
            wrote_line = ops->skip(context, true);
        }
    }

    const CrystalTokenKind token = ops->token(context);
    if (token == CRYSTAL_TOK_OP_COMMA) {
        if (ops->advance(context)) {
            wrote_line = true;
        } else if (ops->token(context) == CRYSTAL_TOK_NEWLINE) {
            if (more && !wrote_line) {
                ops->newlines(context);
                wrote_line = true;
            } else {
                wrote_line = ops->skip(context, true) || wrote_line;
            }
        } else if (more && !wrote_line) {
            ops->write(context, " ");
        }
    } else if (token == CRYSTAL_TOK_OP_RPAREN && more && !wrote_line) {
        ops->write(context, " ");
    }
    return wrote_line;
}

void crystal_format_def_params(size_t count, int splat, bool double_splat, bool block, bool yields, bool variadic,
                               const CrystalDefParamsOps* ops, void* context) {
    if (!count && !block && !double_splat && !variadic) {
        ops->empty(context);
        return;
    }

    const bool first_newline = ops->open(context);
    bool newline = first_newline;
    for (size_t i = 0; i < count; ++i) {
        const bool more = i + 1 < count || double_splat || block || yields || variadic;
        const CrystalDefParam kind = splat >= 0 && (size_t)splat == i ? CRYSTAL_PARAM_SPLAT : CRYSTAL_PARAM_POSITIONAL;
        newline = ops->argument(context, kind, i, newline, more, first_newline && !more);
    }
    if (double_splat)
        newline = ops->argument(context, CRYSTAL_PARAM_DOUBLE_SPLAT, 0, newline, block || yields, first_newline);
    if (block)
        newline = ops->argument(context, CRYSTAL_PARAM_BLOCK, 0, newline, false, false);
    else if (yields)
        newline = ops->argument(context, CRYSTAL_PARAM_YIELDS, 0, newline, false, false);
    if (variadic)
        newline = ops->argument(context, CRYSTAL_PARAM_VARIADIC, 0, newline, false, false);
    ops->close(context, first_newline, newline);
}

void crystal_format_parameter_annotations(size_t count, const CrystalParameterAnnotationOps* ops, void* context) {
    for (size_t i = 0; i < count; ++i) {
        ops->annotation(context, i);
        ops->skip(context, false);
        ops->separator(context, ops->newline(context));
        ops->skip(context, true);
    }
    if (ops->newline(context)) {
        ops->skip(context, true);
        ops->separator(context, true);
    }
}

void crystal_format_def_tail(bool typed, bool has_names, size_t names, bool is_abstract,
                             const CrystalDefTailOps* ops, void* context) {
    const int skip = ops->parameters(context);
    if (typed) ops->return_type(context);
    if (has_names) {
        ops->skip(context);
        ops->write(context, " forall ");
        ops->advance(context, false);
        for (size_t i = 0; i < names; ++i) {
            ops->skip(context);
            ops->name(context, i);
            ops->advance(context, false);
            if (i + 1 < names) ops->skip(context);
            if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
                ops->write(context, ", ");
                ops->advance(context, true);
            }
        }
    }
    ops->body(context, skip, !is_abstract);
}

void crystal_format_foreign_def(bool typed, bool has_body, const CrystalForeignDefOps* ops, void* context) {
    ops->name(context);
    ops->advance(context, false);
    if (ops->token(context) == CRYSTAL_TOK_OP_EQ) {
        ops->write(context, " = ");
        ops->advance(context, false);
        if (ops->token(context) == CRYSTAL_TOK_NEWLINE) {
            ops->line(context);
            ops->advance(context, true);
            ops->indent(context);
        }
        const bool quoted = ops->token(context) == CRYSTAL_TOK_DELIMITER_START;
        ops->alias(context, quoted);
        if (!quoted) ops->advance(context, false);
    }
    ops->parameters(context);
    if (typed) ops->return_type(context);
    if (has_body) ops->body(context);
}

void crystal_format_macro_body(bool empty, const CrystalMacroBodyOps* ops, void* context) {
    if (ops->keyword_end(context)) {
        ops->end(context, true);
        return;
    }
    ops->advance(context);
    if (ops->token(context) == CRYSTAL_TOK_MACRO_END) {
        ops->end(context, true);
    } else if (empty) {
        do {
            ops->advance(context);
        } while (ops->token(context) != CRYSTAL_TOK_MACRO_END);
        ops->end(context, true);
    } else {
        ops->body(context);
        ops->end(context, false);
    }
}

void crystal_format_macro_expression(bool output, bool in_macro, int* indent,
                                     const CrystalMacroExpressionOps* ops, void* context) {
    const int old_column = ops->column(context);
    if (output) {
        ops->check(context, in_macro ? CRYSTAL_TOK_MACRO_EXPRESSION_START : CRYSTAL_TOK_OP_LCURLY_LCURLY);
    } else {
        const CrystalTokenKind token = ops->token(context);
        if (token != CRYSTAL_TOK_MACRO_CONTROL_START && token != CRYSTAL_TOK_OP_LCURLY_PERCENT)
            ops->check(context, CRYSTAL_TOK_MACRO_CONTROL_START);
    }
    ops->slashes(context);
    ops->write(context, output ? "{{" : "{%");
    ops->macro_state(context, true);
    ops->advance(context);

    const bool space = ops->token(context) == CRYSTAL_TOK_SPACE;
    ops->skip(context, false);
    const bool newline = ops->token(context) == CRYSTAL_TOK_NEWLINE;
    const int previous_indent = *indent;
    *indent = ops->column(context);
    if (newline) {
        ops->line(context);
        ops->indent(context, -1);
        ops->skip(context, true);
        ops->expression(context, true, *indent);
    } else {
        ops->skip(context, true);
        if (space || !output) ops->write(context, " ");
        ops->expression(context, false, ops->column(context));
    }
    *indent = previous_indent;
    ops->skip(context, true);
    ops->macro_state(context, false);

    if (!output) ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    if (ops->wrote_newline(context)) {
        ops->indent(context, old_column);
    } else if (newline) {
        ops->line(context);
        ops->indent(context, old_column);
    } else if (space || !output) {
        ops->write(context, " ");
    }
    if (output) {
        ops->check(context, CRYSTAL_TOK_OP_RCURLY);
        ops->advance(context);
        ops->check(context, CRYSTAL_TOK_OP_RCURLY);
    }
    ops->write(context, output ? "}}" : "%}");
    ops->finish(context);
}

void crystal_format_macro_for(bool inside_macro, const CrystalMacroForOps* ops, void* context) {
    ops->check(context, inside_macro ? CRYSTAL_TOK_MACRO_CONTROL_START : CRYSTAL_TOK_OP_LCURLY_PERCENT);
    ops->slashes(context);
    ops->write(context, "{% ");
    ops->advance(context);
    ops->header(context);
    ops->skip(context);
    ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    ops->write(context, " %}");
    ops->body(context);

    ops->check(context, CRYSTAL_TOK_MACRO_CONTROL_START);
    ops->advance(context);
    ops->check_end(context);
    ops->advance(context);
    ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    ops->slashes(context);
    ops->write(context, "{% end %}");
    ops->finish(context);
}

void crystal_format_macro_if(bool otherwise, bool close, const CrystalMacroIfOps* ops, void* context) {
    ops->skip(context);
    ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    ops->write(context, " %}");
    ops->body(context, false);
    if (otherwise) {
        ops->check(context, CRYSTAL_TOK_MACRO_CONTROL_START);
        ops->advance(context);
        if (ops->is_elsif(context)) {
            ops->elsif(context);
        } else {
            ops->else_keyword(context);
            ops->advance(context);
            ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
            ops->slashes(context);
            ops->write(context, "{% else %}");
            ops->body(context, true);
        }
    }
    ops->restore(context);
    if (close) {
        ops->check(context, CRYSTAL_TOK_MACRO_CONTROL_START);
        ops->advance(context);
        ops->end_keyword(context);
        ops->advance(context);
        ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
        ops->slashes(context);
        ops->write(context, "{% end %}");
        ops->finish(context);
    }
}

void crystal_format_macro_verbatim(bool inside_macro, const CrystalMacroVerbatimOps* ops, void* context) {
    ops->check(context, inside_macro ? CRYSTAL_TOK_MACRO_CONTROL_START : CRYSTAL_TOK_OP_LCURLY_PERCENT);
    ops->write(context, "{%");
    ops->advance(context, true);
    ops->keyword(context, CRYSTAL_KW_VERBATIM);
    ops->write(context, " verbatim");
    ops->advance(context, false);
    ops->keyword(context, CRYSTAL_KW_DO);
    ops->write(context, " do");
    ops->advance(context, false);
    ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    ops->write(context, " %}");

    ops->body(context);

    ops->check(context, CRYSTAL_TOK_MACRO_CONTROL_START);
    ops->write(context, "{%");
    ops->advance(context, true);
    ops->keyword(context, CRYSTAL_KW_END);
    ops->write(context, " end");
    ops->advance(context, false);
    ops->check(context, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    ops->write(context, " %}");
    ops->finish(context);
}

void crystal_format_proc_type(bool inputs, size_t count, bool output, int* depth,
                              const CrystalProcTypeOps* ops, void* context, void* formatter) {
    const CrystalTypeTokenOps* tokens = ops->tokens;
    crystal_format_type_open(depth, tokens, formatter);
    const int outer = *depth;
    if (inputs) {
        crystal_format_type_open(depth, tokens, formatter);
        const int inner = *depth;
        for (size_t i = 0; i < count; ++i) {
            ops->input(context, i);
            if (*depth != inner) continue;
            tokens->skip(formatter, true);
            if (tokens->token(formatter) == CRYSTAL_TOK_OP_COMMA) {
                if (i + 1 < count) tokens->write(formatter, ", ");
                tokens->advance(formatter, true, true);
            }
        }
        if (inner != outer) crystal_format_type_close(depth, tokens, formatter);
    }
    if (outer == *depth) tokens->skip(formatter, true);
    crystal_format_type_close(depth, tokens, formatter);
    tokens->skip(formatter, false);
    if (inputs) tokens->write(formatter, " ");
    tokens->write_token(formatter, CRYSTAL_TOK_OP_MINUS_GT);
    if (output) {
        tokens->write(formatter, " ");
        tokens->skip(formatter, true);
        ops->output(context);
    } else {
        tokens->skip(formatter, false);
    }
    crystal_format_type_close(depth, tokens, formatter);
}

bool crystal_format_string_parts(const CrystalStringPartsOps* ops, void* context) {
    for (;;) {
        switch (ops->token(context)) {
            case CRYSTAL_TOK_STRING: ops->text(context); break;
            case CRYSTAL_TOK_INTERPOLATION_START: ops->interpolation(context); break;
            case CRYSTAL_TOK_DELIMITER_END: return true;
            default: return false;
        }
        ops->advance(context);
    }
}

void crystal_format_interpolated_parts(size_t count, bool heredoc, const CrystalInterpolatedStringOps* ops,
                                       void* context) {
    for (size_t i = 0; i < count; ++i) {
        if (ops->token(context) == CRYSTAL_TOK_DELIMITER_END) {
            if (heredoc) break;
            ops->continuation(context);
        }
        const bool literal = ops->literal(context, i);
        if (!literal || ops->token(context) == CRYSTAL_TOK_INTERPOLATION_START) {
            ops->expression(context, i, literal);
        } else {
            do {
                ops->text(context);
            } while (heredoc && ops->token(context) == CRYSTAL_TOK_STRING);
        }
    }
}

CrystalExpressionSeparator crystal_format_expression_separator(bool last, bool blank_line, bool indent_next, bool* indent_expression,
    const bool* wrote_line, bool* wrote_double_line, const CrystalExpressionSeparatorOps* ops, void* context) {
    CrystalExpressionSeparator result = {true, false};
    bool comment = ops->action(context, CRYSTAL_EXPR_SKIP_SPACE);
    if (ops->token(context) == CRYSTAL_TOK_OP_SEMICOLON) {
        if (blank_line) {
            ops->action(context, CRYSTAL_EXPR_SKIP_SEMICOLON_LAYOUT);
            result.indent_next = indent_next;
        } else {
            comment = ops->action(context, CRYSTAL_EXPR_SKIP_SEMICOLON);
            if (ops->token(context) == CRYSTAL_TOK_NEWLINE) {
                ops->action(context, CRYSTAL_EXPR_LINE);
                ops->action(context, CRYSTAL_EXPR_ADVANCE_SPACE);
            } else {
                if (!last && !comment) ops->action(context, CRYSTAL_EXPR_SEPARATOR);
                ops->action(context, CRYSTAL_EXPR_SKIP_LAYOUT);
                result.indent_next = comment;
            }
        }
    }
    if (!*indent_expression) {
        result.indent_next = false;
        *indent_expression = true;
    }
    if (last) {
        result.last_comment = ops->action(context, CRYSTAL_EXPR_SKIP_LAST);
    } else if (!blank_line) {
        ops->action(context, CRYSTAL_EXPR_CONSUME_LINES);
    } else if (!comment) {
        if (!*wrote_double_line) {
            if (!*wrote_line) ops->action(context, CRYSTAL_EXPR_LINE);
            ops->action(context, CRYSTAL_EXPR_LINE);
        }
        *wrote_double_line = true;
        if (!ops->action(context, CRYSTAL_EXPR_SKIP_LAYOUT) && !*wrote_double_line)
            ops->action(context, CRYSTAL_EXPR_LINE);
    }
    return result;
}

CrystalExpressionDelimiters crystal_format_expression_open(bool paren, bool begin, bool empty, int* indent,
    const CrystalExpressionDelimOps* ops, void* context) {
    CrystalExpressionDelimiters result = {false, false, false};
    if (paren && ops->token(context) == CRYSTAL_TOK_OP_LPAREN) {
        result.paren = true;
        ops->write(context, "(");
        const bool wrote_line = ops->advance_space(context);
        if (ops->token(context) == CRYSTAL_TOK_NEWLINE || wrote_line) {
            *indent += 2;
            if (!wrote_line) ops->line(context);
            ops->advance(context, true);
            result.newline = true;
        }
    } else if (begin) {
        result.begin = true;
        result.newline = true;
        ops->write(context, "begin");
        *indent += 2;
        ops->line(context);
        ops->advance(context, false);
        if (!empty) {
            ops->skip(context);
            if (ops->token(context) == CRYSTAL_TOK_OP_SEMICOLON) ops->advance(context, true);
        }
    }
    return result;
}

void crystal_format_expression_close(CrystalExpressionDelimiters delimiters, bool empty, bool comment, bool newline,
    const CrystalExpressionDelimOps* ops, void* context) {
    if (delimiters.newline) {
        if (!comment && (!newline || empty)) {
            ops->line(context);
            ops->indent(context);
        } else if (comment && newline) {
            ops->indent(context);
        }
    }
    if (delimiters.paren) ops->close_paren(context);
    if (delimiters.begin) {
        ops->check_end(context);
        ops->advance(context, false);
        ops->write(context, "end");
    }
}

CrystalAssignmentGroup crystal_format_assignment_group(size_t first, size_t count,
    const CrystalAssignmentGroupOps* ops, void* context) {
    CrystalAssignmentGroup group = {first, ops->length(context, first)};
    for (size_t i = first + 1; i < count; ++i) {
        int line, previous;
        if (!ops->line(context, i, &line) || !ops->line(context, group.last, &previous) ||
            (int64_t)previous + 1 != line) break;
        group.last = i;
        const int width = ops->length(context, i);
        if (width > group.width) group.width = width;
    }
    return group;
}

static bool definition_needs_blank(CrystalNodeKind kind) {
    switch (kind) {
        case CRYSTAL_NODE_Def:
        case CRYSTAL_NODE_ClassDef:
        case CRYSTAL_NODE_ModuleDef:
        case CRYSTAL_NODE_LibDef:
        case CRYSTAL_NODE_CStructOrUnionDef:
        case CRYSTAL_NODE_Macro:
            return true;
        default:
            return false;
    }
}

bool crystal_format_blank_between(CrystalNodeKind first, CrystalNodeKind first_unwrapped, bool first_abstract,
                                  CrystalNodeKind second_unwrapped, bool second_abstract) {
    if (first == CRYSTAL_NODE_Annotation || first == CRYSTAL_NODE_MacroIf) return false;
    if (first_unwrapped == CRYSTAL_NODE_Def && first_abstract &&
        second_unwrapped == CRYSTAL_NODE_Def && second_abstract) return false;
    return definition_needs_blank(first_unwrapped) || definition_needs_blank(second_unwrapped);
}

void crystal_format_single_expression(const CrystalSingleExpressionOps* ops, void* context) {
    const CrystalExpressionDelimOps* delimiters = &ops->delimiters;
    delimiters->write(context, "(");
    ops->advance_space(context);
    if (delimiters->token(context) == CRYSTAL_TOK_NEWLINE) {
        delimiters->advance(context, true);
        delimiters->line(context);
        ops->expression(context, true);
        ops->trailing_line(context);
        delimiters->skip(context);
        delimiters->indent(context);
        delimiters->close_paren(context);
        return;
    }
    delimiters->skip(context);
    ops->expression(context, false);
    ops->skip_space(context);
    if (delimiters->token(context) == CRYSTAL_TOK_NEWLINE) {
        delimiters->skip(context);
        delimiters->line(context);
        ops->inner_indent(context);
    }
    delimiters->skip(context);
    delimiters->write(context, ")");
    delimiters->advance(context, false);
}

void crystal_format_simple_node(CrystalNodeKind kind, bool bool_value, const CrystalSimpleNodeOps* ops, void* context) {
    CrystalTokenKind raw_token;
    switch (kind) {
        case CRYSTAL_NODE_NilLiteral:
            ops->keyword(context, CRYSTAL_KW_NIL);
            return;
        case CRYSTAL_NODE_BoolLiteral:
            ops->boolean(context, bool_value);
            break;
        case CRYSTAL_NODE_CharLiteral:
            raw_token = CRYSTAL_TOK_CHAR;
            goto raw;
        case CRYSTAL_NODE_SymbolLiteral:
            raw_token = CRYSTAL_TOK_SYMBOL;
            goto raw;
        case CRYSTAL_NODE_NumberLiteral:
            if (ops->token(context) == CRYSTAL_TOK_MAGIC_LINE) {
                ops->magic(context);
                break;
            }
            raw_token = CRYSTAL_TOK_NUMBER;
        raw:
            ops->check(context, raw_token);
            ops->raw(context);
            break;
        case CRYSTAL_NODE_Var:
        case CRYSTAL_NODE_InstanceVar:
        case CRYSTAL_NODE_ClassVar:
        case CRYSTAL_NODE_Global:
            ops->name(context);
            break;
        case CRYSTAL_NODE_Underscore:
            ops->check(context, CRYSTAL_TOK_UNDERSCORE);
            ops->write(context, "_");
            break;
        case CRYSTAL_NODE_MagicConstant:
            ops->magic(context);
            break;
        default:
            return;
    }
    ops->advance(context);
}

CrystalBuiltinCall crystal_format_builtin_call(CrystalNodeKind kind, bool nil_check) {
    switch (kind) {
        case CRYSTAL_NODE_IsA:
            if (nil_check) return (CrystalBuiltinCall){"nil?", CRYSTAL_BUILTIN_RECEIVER};
            return (CrystalBuiltinCall){"is_a?", CRYSTAL_BUILTIN_RECEIVER_RIGHT};
        case CRYSTAL_NODE_RespondsTo: return (CrystalBuiltinCall){"responds_to?", CRYSTAL_BUILTIN_SYMBOL};
        case CRYSTAL_NODE_Cast: return (CrystalBuiltinCall){"as", CRYSTAL_BUILTIN_RECEIVER_RIGHT};
        case CRYSTAL_NODE_NilableCast: return (CrystalBuiltinCall){"as?", CRYSTAL_BUILTIN_RECEIVER_RIGHT};
        case CRYSTAL_NODE_TypeOf: return (CrystalBuiltinCall){"typeof", CRYSTAL_BUILTIN_EXPRESSIONS};
        case CRYSTAL_NODE_SizeOf: return (CrystalBuiltinCall){"sizeof", CRYSTAL_BUILTIN_EXPRESSION};
        case CRYSTAL_NODE_InstanceSizeOf: return (CrystalBuiltinCall){"instance_sizeof", CRYSTAL_BUILTIN_EXPRESSION};
        case CRYSTAL_NODE_AlignOf: return (CrystalBuiltinCall){"alignof", CRYSTAL_BUILTIN_EXPRESSION};
        case CRYSTAL_NODE_InstanceAlignOf: return (CrystalBuiltinCall){"instance_alignof", CRYSTAL_BUILTIN_EXPRESSION};
        case CRYSTAL_NODE_OffsetOf: return (CrystalBuiltinCall){"offsetof", CRYSTAL_BUILTIN_PAIR};
        case CRYSTAL_NODE_PointerOf: return (CrystalBuiltinCall){"pointerof", CRYSTAL_BUILTIN_EXPRESSION};
        default: return (CrystalBuiltinCall){0};
    }
}

void crystal_format_joined_expression(CrystalNodeKind kind, bool exclusive,
                                      const CrystalJoinedExpressionOps* ops, void* context) {
    const bool range = kind == CRYSTAL_NODE_RangeLiteral;
    const bool ternary = kind == CRYSTAL_NODE_If;
    const CrystalTokenKind separator = range ? (exclusive ? CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD
                                                         : CRYSTAL_TOK_OP_PERIOD_PERIOD)
                                             : (ternary ? CRYSTAL_TOK_OP_QUESTION : CRYSTAL_TOK_OP_PERIOD);
    ops->expression(context, 0);
    ops->skip(context, !range);
    ops->token(context, separator, ternary);
    ops->skip(context, !range);
    if (kind == CRYSTAL_NODE_ReadInstanceVar) {
        ops->member(context);
    } else {
        ops->expression(context, 1);
        if (ternary) {
            ops->skip(context, true);
            ops->token(context, CRYSTAL_TOK_OP_COLON, true);
            ops->skip(context, true);
            ops->expression(context, 2);
        }
    }
}

CrystalKeyword crystal_format_node_keyword(CrystalNodeKind kind) {
    switch (kind) {
        case CRYSTAL_NODE_If: return CRYSTAL_KW_IF;
        case CRYSTAL_NODE_Unless: return CRYSTAL_KW_UNLESS;
        case CRYSTAL_NODE_While: return CRYSTAL_KW_WHILE;
        case CRYSTAL_NODE_Until: return CRYSTAL_KW_UNTIL;
        case CRYSTAL_NODE_Require: return CRYSTAL_KW_REQUIRE;
        case CRYSTAL_NODE_Include: return CRYSTAL_KW_INCLUDE;
        case CRYSTAL_NODE_Extend: return CRYSTAL_KW_EXTEND;
        case CRYSTAL_NODE_Return: return CRYSTAL_KW_RETURN;
        case CRYSTAL_NODE_Break: return CRYSTAL_KW_BREAK;
        case CRYSTAL_NODE_Next: return CRYSTAL_KW_NEXT;
        case CRYSTAL_NODE_Alias: return CRYSTAL_KW_ALIAS;
        case CRYSTAL_NODE_TypeDef: return CRYSTAL_KW_TYPE;
        case CRYSTAL_NODE_Out: return CRYSTAL_KW_OUT;
        default: return CRYSTAL_KW_None;
    }
}

CrystalNodeOperator crystal_format_node_operator(CrystalNodeKind kind) {
    switch (kind) {
        case CRYSTAL_NODE_Splat: return (CrystalNodeOperator){CRYSTAL_TOK_OP_STAR, 0};
        case CRYSTAL_NODE_DoubleSplat: return (CrystalNodeOperator){CRYSTAL_TOK_OP_STAR_STAR, 0};
        case CRYSTAL_NODE_Or: return (CrystalNodeOperator){CRYSTAL_TOK_OP_BAR_BAR, CRYSTAL_TOK_OP_BAR_BAR_EQ};
        case CRYSTAL_NODE_And: return (CrystalNodeOperator){CRYSTAL_TOK_OP_AMP_AMP, CRYSTAL_TOK_OP_AMP_AMP_EQ};
        default: return (CrystalNodeOperator){0};
    }
}

static bool parameter_is_skipped(CrystalTokenKind token) {
    return token == CRYSTAL_TOK_INSTANCE_VAR || token == CRYSTAL_TOK_CLASS_VAR;
}

void crystal_format_parameter(bool foreign, bool named, bool external, bool typed, bool default_value,
                              bool* skip_argument, bool* needs_indent, const CrystalParameterOps* ops, void* context) {
    *skip_argument = false;
    if (foreign && typed && ops->token(context) != CRYSTAL_TOK_IDENT) {
        ops->type(context, true);
        return;
    }
    if (named) {
        ops->declare(context);
        const CrystalTokenKind token = ops->token(context);
        if (external && !parameter_is_skipped(token)) ops->external_name(context, token);
        *skip_argument = parameter_is_skipped(ops->token(context));
        ops->name(context);
    } else {
        ops->skip(context);
    }
    if (typed) ops->type(context, false);
    if (default_value) {
        const bool previous_skip = *skip_argument;
        ops->value(context);
        *skip_argument = previous_skip;
    }
    if (ops->token(context) != CRYSTAL_TOK_OP_SEMICOLON) return;
    ops->semicolon(context);
    const CrystalTokenKind token = ops->token(context);
    if (token == CRYSTAL_TOK_COMMENT) {
        ops->comment(context);
        *needs_indent = true;
    } else {
        if (token == CRYSTAL_TOK_CONST) ops->write(context, ";");
        ops->write(context, " ");
        *needs_indent = ops->token(context) == CRYSTAL_TOK_NEWLINE;
    }
}

void crystal_format_type_suffix(CrystalTokenKind suffix, const CrystalTypeSuffixOps* ops,
                                void* context, void* formatter) {
    const CrystalTypeTokenOps* tokens = ops->tokens;
    int stars = 1;
    if (suffix == CRYSTAL_TOK_OP_STAR) {
        while (ops->step_pointer(context)) ++stars;
    }
    ops->argument(context, 0);
    tokens->skip(formatter, suffix != CRYSTAL_TOK_OP_QUESTION);
    if (suffix == CRYSTAL_TOK_OP_STAR) {
        crystal_format_type_stars(stars, tokens, formatter);
    } else if (suffix == CRYSTAL_TOK_OP_LSQUARE) {
        tokens->write_token(formatter, suffix);
        tokens->skip(formatter, true);
        ops->argument(context, 1);
        tokens->skip(formatter, true);
        tokens->write_token(formatter, CRYSTAL_TOK_OP_RSQUARE);
    } else {
        tokens->write_token(formatter, suffix);
    }
}

void crystal_format_generic_args(bool named, int* depth, const CrystalGenericArgsOps* ops,
                                 void* context, void* formatter) {
    const CrystalTypeTokenOps* tokens = ops->tokens;
    const int previous = *depth;
    *depth = 0;
    if (named) {
        tokens->write_token(formatter, CRYSTAL_TOK_OP_LPAREN);
        tokens->skip(formatter, false);
        const bool newlines = ops->arguments(context, true);
        if (*depth == 0 && tokens->token(formatter) == CRYSTAL_TOK_OP_COMMA) {
            tokens->advance(formatter, true, true);
            if (newlines) {
                tokens->write(formatter, ",");
                ops->line_indent(context);
            }
        }
        if (*depth == 0) tokens->skip(formatter, true);
        tokens->write_token(formatter, CRYSTAL_TOK_OP_RPAREN);
    } else {
        ops->arguments(context, false);
    }
    *depth = previous;
}

bool crystal_format_skip_semicolons(CrystalSemicolonMode mode, const CrystalStatementSpaceOps* ops, void* context) {
    if (mode == CRYSTAL_SKIP_AROUND_SEMICOLONS) ops->space(context);
    bool comment = false;
    for (;;) {
        const CrystalTokenKind token = ops->token(context);
        if (token == CRYSTAL_TOK_OP_SEMICOLON) {
            ops->advance(context, false);
        } else if (mode == CRYSTAL_SKIP_SEMICOLONS_SPACE && token == CRYSTAL_TOK_SPACE) {
            if (!comment) comment = ops->space(context);
        } else if (mode == CRYSTAL_SKIP_SEMICOLONS_LAYOUT &&
                   (token == CRYSTAL_TOK_SPACE || token == CRYSTAL_TOK_NEWLINE)) {
            ops->layout(context, false, false);
        } else {
            break;
        }
    }
    if (mode == CRYSTAL_SKIP_AROUND_SEMICOLONS) ops->layout(context, false, false);
    return comment;
}

void crystal_format_consume_lines(CrystalFormatState* state, bool next_end, const CrystalStatementSpaceOps* ops,
                                  void* context) {
    if (ops->token(context) != CRYSTAL_TOK_NEWLINE) return;
    if (!state->wrote_newline_) ops->line(context);
    ops->advance(context, true);
    if (ops->token(context) == CRYSTAL_TOK_NEWLINE && !next_end) {
        ops->line(context);
        state->wrote_double_newlines_ = true;
    }
    ops->layout(context, next_end, true);
}

bool crystal_format_space_line(CrystalFormatState* state, const CrystalStatementSpaceOps* ops, void* context) {
    const bool comment = ops->space(context);
    if (!comment && !state->wrote_newline_) ops->line(context);
    return comment;
}

bool crystal_format_skip_space(CrystalFormatState* state, bool comma, bool consume_newline,
                               const CrystalWhitespaceOps* ops, void* context) {
    const CrystalStatementSpaceOps* statement = ops->statement;
    for (;;) {
        const int base_column = state->column_;
        const bool space = statement->token(context) == CRYSTAL_TOK_SPACE;
        if (space && ops->token_continuation(context)) {
            ops->write(context, comma ? ", " : " ");
            ops->write(context, "\\");
            statement->line(context);
            if (!state->passed_backslash_newline_) state->indent_ += 2;
            ops->indent(context);
            statement->advance(context, false);
            state->passed_backslash_newline_ = true;
            continue;
        }
        if (space) statement->advance(context, false);
        if (statement->token(context) != CRYSTAL_TOK_COMMENT) return false;
        const bool needs_space = space && base_column != 0;
        if (comma || needs_space) ops->write(context, comma ? ", " : " ");
        ops->comment(context, !needs_space, consume_newline, false);
        return true;
    }
}

bool crystal_format_skip_layout(CrystalFormatState* state, bool last, bool at_least_one,
                                const CrystalWhitespaceOps* ops, void* context) {
    const CrystalStatementSpaceOps* statement = ops->statement;
    const bool just_wrote_line = state->wrote_newline_;
    const int base_column = state->column_;
    bool space = false;
    int newlines = 0;
    for (;;) {
        const CrystalTokenKind token = statement->token(context);
        if (token == CRYSTAL_TOK_SPACE) space = true;
        else if (token == CRYSTAL_TOK_NEWLINE) ++newlines;
        else if (token != CRYSTAL_TOK_OP_SEMICOLON) break;
        statement->advance(context, false);
    }
    if (statement->token(context) != CRYSTAL_TOK_COMMENT) return false;
    const bool needs_space = space && newlines == 0 && base_column != 0;
    if (needs_space) {
        ops->write(context, " ");
    } else if (last && newlines > 0) {
        if (newlines > 1) {
            if (!just_wrote_line && !state->wrote_newline_) statement->line(context);
            statement->line(context);
        } else if (!state->wrote_newline_ || at_least_one) {
            statement->line(context);
        }
    }
    ops->comment(context, !needs_space, true, last);
    return true;
}

bool crystal_format_finish(const CrystalFormatState* state, const CrystalFinishOps* ops, void* context) {
    if (state->paren_count_ > 0) return false;
    ops->space(context);
    ops->line(context);
    ops->trailing(context);
    ops->split(context);
    ops->pass(context, CRYSTAL_FINISH_HEREDOCS);
    ops->pass(context, CRYSTAL_FINISH_WHENS);
    ops->pass(context, CRYSTAL_FINISH_HASHES);
    ops->pass(context, CRYSTAL_FINISH_ASSIGNMENTS);
    ops->pass(context, CRYSTAL_FINISH_COMMENTS);
    ops->pass(context, CRYSTAL_FINISH_DOCS);
    ops->join(context);
    if (state->shebang_) ops->shebang(context);
    return true;
}
