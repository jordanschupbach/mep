#include "rust_format_visitor_core.h"

#include "rust_format_comment_scan.h"

static size_t line_of_byte(StrView source, uint32_t offset) {
    RustFormatNewlines lines = rust_format_count_lf_crlf(sv_sub(source, 0, offset));
    return lines.lf + lines.crlf + 1;
}

size_t rust_format_visitor_skip_start(StrView source, uint32_t main_start, size_t count,
                                      RustFormatVisitorAttrEnd attr_end, const void* context) {
    uint32_t end = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t next = attr_end(context, i);
        if (next > end) end = next;
    }
    size_t attrs_end = line_of_byte(source, end) + 1;
    size_t main_line = line_of_byte(source, main_start);
    return attrs_end < main_line ? attrs_end : main_line;
}

bool rust_format_visitor_macro_needs_semicolon(StrView rewrite) {
    return !sv_ends_with(rewrite, SV_LIT(";"));
}

StrView rust_format_visitor_rewrite_text(StrView rewritten, StrView original) {
    return rewritten.ptr ? rewritten : rust_format_trim_end(rust_format_trim_start(original));
}

uint8_t rust_format_visitor_empty_stmt(StrView gap, bool preserve, StrView* comment, bool* newline) {
    *comment = rust_format_trim_end(rust_format_trim_start(gap));
    if (!comment->len) return preserve ? RUST_VISITOR_EMPTY_SEMI : RUST_VISITOR_EMPTY_DROP;
    if (preserve) return RUST_VISITOR_EMPTY_MISSING;
    size_t start = 0;
    while (start < gap.len && gap.ptr[start] == ' ') ++start;
    StrView rest = sv_tail(gap, start);
    *newline = sv_starts_with(rest, SV_LIT("\n")) || sv_starts_with(rest, SV_LIT("\r\n"));
    return RUST_VISITOR_EMPTY_COMMENT;
}

uint32_t rust_format_visitor_skip_empty(uint32_t start, uint32_t end, RustFormatVisitorNextLine next,
                                       RustFormatVisitorSnippet snippet, const void* context) {
    uint32_t pos;
    while (next(context, start, end, &pos) && pos > start) {
        StrView line;
        if (!snippet(context, start, pos, &line) || rust_format_trim_start(line).len) break;
        start = pos;
    }
    return start;
}

typedef struct {
    StrView source;
    RustFormatIndent indent;
    RustFormatCloseBlock options;
    const RustFormatCloseBlockOps* ops;
    void* context;
    size_t last_end;
    bool unindented, align_right, previous_newline, extra_newline;
} CloseState;

static void emit_close_comment(CloseState* state, StrView comment, size_t offset) {
    const RustFormatCloseBlockOps* ops = state->ops;
    void* ctx = state->context;
    if (!state->unindented && state->options.unindent_comment && !state->align_right) {
        state->indent = rust_format_block_unindent(state->indent, state->options.tab_spaces);
        state->unindented = true;
    }
    size_t from = state->last_end < offset ? state->last_end : offset;
    size_t to = state->last_end < offset ? offset : state->last_end;
    StrView gap = sv_sub(state->source, from, to - from);
    bool inline_comment = sv_find_char(gap, '\n', 0) == SV_NPOS;
    size_t indent = state->indent.block + state->indent.alignment;
    size_t width = state->options.max_width > indent ? state->options.max_width - indent : 0;
    RustFormatShape shape = {width, state->indent, state->indent.alignment};
    shape = rust_format_comment_shape(shape, state->options.comment_width);

    if (state->options.modern && inline_comment) {
        ops->emit(ctx, SV_LIT(" "));
        size_t newline = sv_find_char(comment, '\n', 0);
        if (newline == SV_NPOS) {
            ops->emit(ctx, comment);
        } else {
            ops->emit(ctx, sv_make(comment.ptr, newline));
            if (newline + 1 < comment.len) {
                ops->indent(ctx, state->indent);
                ops->comment(ctx, sv_tail(comment, newline + 1), shape);
            }
        }
        return;
    }

    if (inline_comment) {
        size_t used = ops->line_width(ctx);
        size_t offset_width = 1 + (used > indent ? used - indent : 0);
        shape = rust_format_visual_shape(shape, offset_width);
        inline_comment = rust_format_sub_shape(&shape, offset_width, false);
        if (!inline_comment) {
            shape = (RustFormatShape){width, state->indent, state->indent.alignment};
            shape = rust_format_comment_shape(shape, state->options.comment_width);
        }
    }

    if (inline_comment) {
        ops->emit(ctx, SV_LIT(" "));
    } else {
        RustFormatNewlines lines = rust_format_count_lf_crlf(gap);
        if (lines.lf + lines.crlf >= 2 || state->extra_newline) ops->emit(ctx, SV_LIT("\n"));
        ops->indent(ctx, state->indent);
    }
    ops->comment(ctx, comment, shape);
}

static void open_slice(void* context, bool comment, size_t offset, StrView text) {
    if (comment || offset != 0) return;
    size_t newline = sv_rfind_char(text, '\n');
    if (newline != SV_NPOS) *(size_t*)context = newline;
}

uint8_t rust_format_visitor_open_block(StrView source, size_t* newline) {
    *newline = 0;
    return rust_format_comment_slices(source, true, open_slice, newline);
}

static void close_slice(void* context, bool comment, size_t offset, StrView text) {
    CloseState* state = context;
    if (comment) {
        emit_close_comment(state, text, offset);
    } else {
        StrView trimmed = rust_format_trim_end(rust_format_trim_start(text));
        size_t semi = 0;
        while (semi < trimmed.len && trimmed.ptr[semi] == ';') ++semi;
        if (semi == trimmed.len) {
            state->extra_newline = state->previous_newline && sv_find_char(text, '\n', 0) != SV_NPOS;
            return;
        }
        state->ops->indent(state->context, state->indent);
        state->ops->emit(state->context, trimmed);
    }
    state->previous_newline = sv_ends_with(text, SV_LIT("\n"));
    state->extra_newline = false;
    state->last_end = offset + text.len;
}

uint8_t rust_format_visitor_close_block(StrView source, RustFormatIndent* indent, RustFormatCloseBlock options,
                                        const RustFormatCloseBlockOps* ops, void* context) {
    CloseState state = {source, *indent, options, ops, context, 0, false, false, false, false};
    if (options.unindent_comment) {
        uint8_t status = rust_format_contains_comment(source);
        if (status == RUST_SCAN_CHAR) {
            StrView before = sv_sub(source, 0, sv_find_char(source, '/', 0));
            state.align_right = rust_format_last_line_width(before) > rust_format_last_line_width(source);
        } else if (status != RUST_SCAN_DONE) {
            return status;
        }
    }
    uint8_t status = rust_format_comment_slices(source, true, close_slice, &state);
    if (status != RUST_SCAN_DONE) return status;
    if (state.unindented) state.indent = rust_format_block_indent(state.indent, options.tab_spaces);
    *indent = rust_format_block_unindent(state.indent, options.tab_spaces);
    ops->indent(context, *indent);
    ops->emit(context, SV_LIT("}"));
    return RUST_SCAN_DONE;
}


bool rust_format_visitor_tail_semicolon(RustFormatVisitorTail tail, bool macro_definition,
                                       bool trailing_semicolon, bool loop_block,
                                       bool edition_2024, bool style_2027) {
    if (macro_definition || !trailing_semicolon) return false;
    if (tail == RUST_VISITOR_TAIL_CONTROL_FLOW) return true;
    // Earlier editions can change temporary lifetimes by adding a tail semicolon.
    return tail == RUST_VISITOR_TAIL_EXPRESSION && loop_block && edition_2024 && style_2027;
}

void rust_format_visitor_walk_stmts(size_t count, const RustFormatVisitorWalkOps* ops, void* context) {
    bool preserve_empty = false;
    size_t index = 0;
    while (index < count) {
        RustFormatVisitorStmtKind kind = ops->kind(context, index);
        if (kind == RUST_VISITOR_STMT_USE) {
            size_t start = index++;
            while (index < count && ops->kind(context, index) == RUST_VISITOR_STMT_USE) ++index;
            ops->imports(context, start, index);
            preserve_empty = false;
            continue;
        }
        ops->statement(context, index++, preserve_empty);
        // Preserve the redundant semicolon after a non-import item for rustfmt compatibility.
        preserve_empty = kind == RUST_VISITOR_STMT_ITEM && index < count &&
                         ops->kind(context, index) == RUST_VISITOR_STMT_EMPTY;
    }
}


uint32_t rust_format_visitor_module(StrView visibility, StrView safety, StrView name, bool inline_module,
                                   uint32_t item_end, uint32_t inner_end,
                                   const RustFormatVisitorModuleOps* ops, void* context) {
    ops->emit(context, visibility);
    ops->emit(context, safety);
    ops->emit(context, SV_LIT("mod "));
    ops->emit(context, name);
    if (!inline_module) {
        ops->emit(context, SV_LIT(";"));
        return item_end;
    }

    ops->emit(context, SV_LIT(" {"));
    uint32_t start = ops->opening_end(context);
    uint32_t end = inner_end - 1;
    StrView body = {0};
    ops->snippet(context, start, end, &body);
    if (rust_format_trim_start(body).len == 0) {
        ops->emit(context, SV_LIT("}"));
    } else {
        ops->visit_body(context, start, end);
    }
    return inner_end;
}
