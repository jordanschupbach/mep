#include "crystal_format_internal.h"
CrNode *cf_string_literal(CrFormatter *self, StrView value) {
    CrNode *n = cf_make(self, CRYSTAL_NODE_StringLiteral);
    n->value = value;
    return n;
}
CrNode *cf_new_call(CrFormatter *self, CrNode *obj, StrView name, CrNodes args) {
    CrNode *n = cf_make(self, CRYSTAL_NODE_Call);
    n->obj = obj;
    n->name = name;
    n->args = args;
    return n;
}
CrNode *cf_expressions_from(CrFormatter *self, CrNodes exps) {
    if ((!exps.len))
        return cf_nop(self);
    if (exps.len == 1)
        return exps.items[0];
    CrNode *e = cf_make(self, CRYSTAL_NODE_Expressions);
    e->exps = exps;
    return e;
}
CrToken *cf_next_token(CrFormatter *self) {
    const int current_line_number = self->lexer_.cursor.line_number;
    self->tok_ = cr_next(&self->lexer_);
    if (self->tok_->type == CRYSTAL_TOK_DELIMITER_START) {
        cf_increment_lines(self, self->lexer_.cursor.line_number - current_line_number);
    } else if (self->tok_->type == CRYSTAL_TOK_NEWLINE) {
        if (!(!self->lexer_.heredocs.len) && !self->state.consuming_heredocs_) {
            cf_write_line(self);
            cf_consume_heredocs(self);
        }
    }
    return self->tok_;
}
CrToken *cf_next_string_token(CrFormatter *self) {
    const int current_line_number = self->lexer_.cursor.line_number;
    const CrystalDelimiterState ds = self->tok_->delimiter_state;
    self->tok_ = cr_next_string(&self->lexer_, ds);
    cf_increment_lines(self, self->lexer_.cursor.line_number - current_line_number);
    return self->tok_;
}
CrToken *cf_next_string_array_token(CrFormatter *self) {
    self->tok_ = cr_next_array(&self->lexer_);
    return self->tok_;
}
void cf_next_macro_token(CrFormatter *self) {
    const int current_line_number = self->lexer_.cursor.line_number;
    const uint32_t ch = self->lexer_.cursor.cur_;
    const CrMacro ms = self->macro_state_;
    self->tok_ = cr_next_macro(&self->lexer_, ms, false);
    self->macro_state_ = self->tok_->macro_state;
    cf_increment_lines(self, self->lexer_.cursor.line_number - current_line_number);
    // Unescape
    if (ch == '\\' && !sv_starts_with(self->tok_->raw, SV_LIT("\\")))
        self->tok_->raw = cr_concat(self->lexer_.arena, SV_LIT("\\"), self->tok_->raw);
}
static bool cf_ops_write(const void *data) { return ((const CrFormatter *)data)->tok_->passed_backslash_newline; }
static void cf_ops_indent(void *data, const char *text) { cf_write(((CrFormatter *)data), sv_from_cstr(text)); }
static void cf_ops_comment(void *data) { cf_write_indent_here(((CrFormatter *)data)); }
static void cf_ops_callback(void *data, bool indent, bool consume_newline, bool next_end) {
    cf_write_comment(((CrFormatter *)data), indent, consume_newline, next_end);
}
const CrystalWhitespaceOps whitespace_ops_ = {
    &statement_space_ops_, cf_ops_write, cf_ops_indent, cf_ops_comment, cf_ops_callback,
};
bool cf_skip_space(CrFormatter *self, bool write_comma, bool consume_newline) {
    return crystal_format_skip_space(&self->state, write_comma, consume_newline, &whitespace_ops_, self);
}
bool cf_skip_space_at(CrFormatter *self, int indent, bool write_comma) {
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = indent;
        bool value_ = cf_skip_space(self, write_comma, true);
        crystal_format_leave_indent(&self->state, saved_indent_, true);
        return value_;
    }
}
bool cf_skip_space_or_newline(CrFormatter *self, bool last, bool at_least_one, bool next_comes_end) {
    (void)next_comes_end;
    return crystal_format_skip_layout(&self->state, last, at_least_one, &whitespace_ops_, self);
}
bool cf_skip_space_or_newline_at(CrFormatter *self, int indent, bool last, bool at_least_one, bool next_comes_end) {
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = indent;
        bool value_ = cf_skip_space_or_newline(self, last, at_least_one, next_comes_end);
        crystal_format_leave_indent(&self->state, saved_indent_, true);
        return value_;
    }
}
static CrystalTokenKind cf_ops_token(const void *data) { return ((const CrFormatter *)data)->tok_->type; }
static void cf_ops_advance(void *data, bool skip_space) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (skip_space)
        cf_next_token_skip_space(formatter);
    else
        cf_next_token(formatter);
}
static bool cf_ops_space(void *data) { return cf_skip_space(((CrFormatter *)data), false, true); }
static void cf_ops_layout(void *data, bool last, bool at_least_one) {
    cf_skip_space_or_newline(((CrFormatter *)data), last, at_least_one, false);
}
static void cf_ops_line(void *data) { cf_write_line(((CrFormatter *)data)); }
const CrystalStatementSpaceOps statement_space_ops_ = {
    cf_ops_token, cf_ops_advance, cf_ops_space, cf_ops_layout, cf_ops_line,
};
bool cf_skip_space_write_line(CrFormatter *self) {
    return crystal_format_space_line(&self->state, &statement_space_ops_, self);
}
void cf_skip_semicolon(CrFormatter *self) {
    crystal_format_skip_semicolons(CRYSTAL_SKIP_SEMICOLONS, &statement_space_ops_, self);
}
bool cf_skip_semicolon_or_space(CrFormatter *self) {
    return crystal_format_skip_semicolons(CRYSTAL_SKIP_SEMICOLONS_SPACE, &statement_space_ops_, self);
}
void cf_skip_semicolon_or_space_or_newline(CrFormatter *self) {
    crystal_format_skip_semicolons(CRYSTAL_SKIP_SEMICOLONS_LAYOUT, &statement_space_ops_, self);
}
void cf_jump_semicolon(CrFormatter *self) {
    crystal_format_skip_semicolons(CRYSTAL_SKIP_AROUND_SEMICOLONS, &statement_space_ops_, self);
}
typedef struct {
    CrFormatter *formatter;
    StrView raw;
} CrWriteCommentContext;
static bool cf_write_comment_is_comment(const void *data) {
    return ((const CrWriteCommentContext *)data)->formatter->tok_->type == CRYSTAL_TOK_COMMENT;
}
static bool cf_write_comment_empty_line(const void *data) {
    return ((const CrWriteCommentContext *)data)->formatter->state.line_output_.len == 0;
}
static void cf_write_comment_indent(void *data) { cf_write_indent_here(((CrWriteCommentContext *)data)->formatter); }
static CrystalFormatView cf_write_comment_raw(void *data) {
    CrWriteCommentContext *ctx = ((CrWriteCommentContext *)data);
    ctx->raw = cr_value(ctx->formatter->lexer_.arena, (*ctx->formatter->tok_));
    return (CrystalFormatView){ctx->raw.ptr, ctx->raw.len};
}
static bool cf_write_comment_needs_space(const void *data) {
    Str last = ((const CrWriteCommentContext *)data)->formatter->state.last_write_;
    return last.len && !AsciiWhitespace(((unsigned char)last.ptr[last.len - 1]));
}
static void cf_write_comment_space(void *data) { cf_write(((CrWriteCommentContext *)data)->formatter, SV_LIT(" ")); }
static void cf_write_comment_align(void *data) {
    CrFormatter *formatter = ((CrWriteCommentContext *)data)->formatter;
    Str line = formatter->state.line_output_;
    if (crystal_format_lstrip(line.ptr, line.len) < line.len)
        formatter->state.comment_columns_.items[formatter->state.comment_columns_.len - 1] = formatter->state.column_;
}
static void cf_write_comment_fence(void *data, bool bare, bool format) {
    crystal_format_record_fence(&((CrWriteCommentContext *)data)->formatter->state, bare, format);
}
static void cf_write_comment_write(void *data, CrystalFormatComment text) {
    CrFormatter *formatter = ((CrWriteCommentContext *)data)->formatter;
    StrView value = cr_concat(formatter->lexer_.arena, sv_make(text.prefix.data, text.prefix.size),
                              sv_make(text.body.data, text.body.size));

    formatter->state.wrote_comment_ = true;
    cf_write(formatter, value);
}
static void cf_write_comment_advance(void *data) {
    cf_next_token_skip_space(((CrWriteCommentContext *)data)->formatter);
}
static void cf_write_comment_next_line(void *data, bool next_end) {
    CrFormatter *formatter = ((CrWriteCommentContext *)data)->formatter;
    cf_consume_newlines(formatter, next_end);
    cf_skip_space_or_newline(formatter, false, false, false);
}
void cf_write_comment(CrFormatter *self, bool needs_indent, bool consume_newline, bool next_comes_end) {
    CrWriteCommentContext context = (CrWriteCommentContext){.formatter = self, .raw = SV_LIT("")};
    const CrystalFormatCommentOps ops = {
        cf_write_comment_is_comment,  cf_write_comment_empty_line, cf_write_comment_indent,    cf_write_comment_raw,
        cf_write_comment_needs_space, cf_write_comment_space,      cf_write_comment_align,     cf_write_comment_fence,
        cf_write_comment_write,       cf_write_comment_advance,    cf_write_comment_next_line,
    };
    crystal_format_comments(needs_indent, consume_newline, next_comes_end, &ops, &context);
}
void cf_consume_newlines(CrFormatter *self, bool next_comes_end) {
    crystal_format_consume_lines(&self->state, next_comes_end, &statement_space_ops_, self);
}
void cf_indent_node(CrFormatter *self, CrNode *node) {
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = self->state.indent_ + 2;
        cf_accept(self, node);
        self->state.indent_ = saved_indent_;
    };
}
void cf_indent_node_at(CrFormatter *self, int indent, CrNode *node) {
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = indent;
        cf_accept(self, node);
        crystal_format_leave_indent(&self->state, saved_indent_, true);
    };
}
void cf_no_indent(CrFormatter *self, CrNode *node) {
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = 0;
        cf_accept(self, node);
        self->state.indent_ = saved_indent_;
    };
}
void cf_write_indent(CrFormatter *self, int indent) {
    for (int i = 0; i < indent; i++)
        cf_write(self, SV_LIT(" "));
}
void cf_write_indent_at(CrFormatter *self, int indent, CrNode *node) {
    if (!(node->kind == CRYSTAL_NODE_Nop))
        cf_write_indent(self, indent);
    cf_indent_node_at(self, indent, node);
}
void cf_write(CrFormatter *self, StrView s) { crystal_format_state_write(&self->state, s.ptr, s.len); }
void cf_write_line(CrFormatter *self) {
    crystal_format_state_line(&self->state);
    cf_increment_line(self);
    crystal_format_state_finish_line(&self->state);
}
void cf_increment_line(CrFormatter *self) {
    self->state.line_++;
    crystal_format_add_comment_column(&self->state, CR_NO_COLUMN);
}
void cf_decrement_line(CrFormatter *self) {
    self->state.line_--;
    if (!self->state.comment_columns_.len) {
        cf_error(self, SV_LIT("Index out of bounds"));
        return;
    }
    --self->state.comment_columns_.len;
}
void cf_increment_lines(CrFormatter *self, int count) {
    if (count < 0) {
        for (int i = 0; i < -count; i++)
            cf_decrement_line(self);
    } else {
        for (int i = 0; i < count; i++)
            cf_increment_line(self);
    }
}
void cf_write_keyword(CrFormatter *self, CrystalKeyword keyword) {
    cf_check_keyword(self, keyword);
    cf_write_kw(self, keyword);
    cf_next_token(self);
}
void cf_write_keyword_before(CrFormatter *self, const char *before, CrystalKeyword keyword) {
    cf_write(self, sv_from_cstr(before));
    cf_write_keyword(self, keyword);
}
void cf_write_keyword_after(CrFormatter *self, CrystalKeyword keyword, const char *after, bool skip_space_or_newline) {
    cf_write_keyword(self, keyword);
    cf_write(self, sv_from_cstr(after));
    if (skip_space_or_newline)
        cf_skip_space_or_newline(self, false, false, false);
}
void cf_write_keyword_both(CrFormatter *self, const char *before, CrystalKeyword keyword, const char *after) {
    const bool passed_backslash_newline = self->tok_->passed_backslash_newline;
    cf_skip_space(self, false, true);
    if (passed_backslash_newline && strcmp(before, " ") == 0) {
        // Nothing
    } else {
        cf_write(self, sv_from_cstr(before));
    }
    cf_write_keyword(self, keyword);
    cf_write(self, sv_from_cstr(after));
    cf_skip_space_or_newline(self, false, false, false);
}
void cf_write_token(CrFormatter *self, CrystalTokenKind type) {
    cf_check(self, type);
    cf_write_tok(self, type);
    cf_next_token(self);
}
void cf_write_token_before(CrFormatter *self, const char *before, CrystalTokenKind type) {
    cf_write(self, sv_from_cstr(before));
    cf_write_token(self, type);
}
void cf_write_token_after(CrFormatter *self, CrystalTokenKind type, const char *after) {
    cf_write_token(self, type);
    cf_write(self, sv_from_cstr(after));
}
void cf_write_token_both(CrFormatter *self, const char *before, CrystalTokenKind type, const char *after) {
    cf_write(self, sv_from_cstr(before));
    cf_write_token(self, type);
    cf_write(self, sv_from_cstr(after));
}
void cf_unexpected(CrFormatter *self, StrView expecting) {
    cf_error(
        self,
        cr_concat(
            self->lexer_.arena,
            cr_concat(
                self->lexer_.arena,
                cr_concat(self->lexer_.arena,
                          cr_concat(self->lexer_.arena,
                                    cr_concat(self->lexer_.arena,
                                              cr_concat(self->lexer_.arena,
                                                        cr_concat(self->lexer_.arena,
                                                                  cr_concat(self->lexer_.arena,
                                                                            cr_concat(self->lexer_.arena,
                                                                                      SV_LIT("expecting "), expecting),
                                                                            SV_LIT(", not `")),
                                                                  sv_from_cstr(crystal_token_name(self->tok_->type))),
                                                        SV_LIT(", ")),
                                              cr_value(self->lexer_.arena, (*self->tok_))),
                                    SV_LIT("`, at :")),
                          integer(self->lexer_.arena, (long long)(self->tok_->line_number))),
                SV_LIT(":")),
            integer(self->lexer_.arena, (long long)(self->tok_->column_number))));
}
void cf_check_keyword(CrFormatter *self, CrystalKeyword k) {
    if (!cr_is_keyword((*self->tok_), k))
        cf_unexpected(self, cr_concat(self->lexer_.arena, SV_LIT("keyword "), sv_from_cstr(crystal_keyword_name(k))));
}
void cf_check_keyword_either(CrFormatter *self, CrystalKeyword a, CrystalKeyword b) {
    if (!cr_is_keyword((*self->tok_), a) && !cr_is_keyword((*self->tok_), b))
        cf_unexpected(self, cr_concat(self->lexer_.arena,
                                      cr_concat(self->lexer_.arena,
                                                cr_concat(self->lexer_.arena, SV_LIT("keyword "),
                                                          sv_from_cstr(crystal_keyword_name(a))),
                                                SV_LIT(" or ")),
                                      sv_from_cstr(crystal_keyword_name(b))));
}
void cf_check(CrFormatter *self, CrystalTokenKind type) {
    if (self->tok_->type != type)
        cf_unexpected(self, sv_from_cstr(crystal_token_name(type)));
}
void cf_check_either(CrFormatter *self, CrystalTokenKind a, CrystalTokenKind b) {
    if (self->tok_->type != a && self->tok_->type != b)
        cf_unexpected(self,
                      cr_concat(self->lexer_.arena,
                                cr_concat(self->lexer_.arena, sv_from_cstr(crystal_token_name(a)), SV_LIT(" or ")),
                                sv_from_cstr(crystal_token_name(b))));
}
void cf_check_end(CrFormatter *self) {
    if (self->tok_->type == CRYSTAL_TOK_OP_SEMICOLON)
        cf_next_token_skip_space_or_newline(self);
    cf_check_keyword(self, CRYSTAL_KW_END);
}
bool cf_check_macro_whitespace(CrFormatter *self) {
    if (self->lexer_.cursor.cur_ == '\\' && AsciiWhitespace(cr_peek(&self->lexer_))) {
        cr_next_char(&self->lexer_);
        cf_write(self, SV_LIT("\\"));
        cf_write(self, cr_skip_macro_space(&self->lexer_));
        self->macro_state_.state.whitespace = true;
        cf_increment_line(self);
        return true;
    }
    return false;
}

void cf_init(CrFormatter *self, StrView source) {
    *self = (CrFormatter){.macro_state_ = cr_macro()};
    crystal_format_state_init(&self->state, source);
    cr_lexer_init(&self->lexer_, &self->synth_.arena, str_view(&self->state.source_));
    self->lexer_.comments_enabled = true;
    self->lexer_.count_whitespace = true;
    self->lexer_.wants_raw = true;
    self->tok_ = cr_next(&self->lexer_);
    self->state.shebang_ = self->tok_->type == CRYSTAL_TOK_COMMENT &&
                           sv_starts_with(cr_value(self->lexer_.arena, *self->tok_), SV_LIT("#!"));
    crystal_format_push_scope(&self->state);
    crystal_format_add_comment_column(&self->state, CR_NO_COLUMN);
}
void cf_free(CrFormatter *self) {
    crystal_format_state_free(&self->state, free);
    arena_free(&self->synth_.arena);
}

typedef struct {
    CrChecked before, after;
    CrFormatter formatter;
    Str message;
} FormatContext;
static CrystalFormatStatus source_error(FormatContext *ctx, CrystalFormatStep *step, CrError error) {
    ctx->message = str_from(error.message);
    step->error = str_cstr(&ctx->message);
    step->error_line = error.line;
    return CRYSTAL_FORMAT_SOURCE_ERROR;
}
static CrystalFormatStatus layout(void *data, CrystalFormatView src, CrystalFormatStep *step) {
    FormatContext *ctx = data;
    StrView source = sv_make(src.data, src.size);
    ctx->before = cr_parse_for_check(source, false);
    if (!ctx->before.root)
        return source_error(ctx, step, ctx->before.error);
    CrFormatter *f = &ctx->formatter;
    cf_init(f, source);
    cf_skip_space_or_newline(f, false, false, false);
    cf_accept(f, ctx->before.root);
    StrView output = {0};
    if (!f->error.len && !f->lexer_.error.message.len)
        output = cf_finish(f);
    if (f->error.len) {
        ctx->message = str_from(f->error);
        step->error = str_cstr(&ctx->message);
        return CRYSTAL_FORMAT_LAYOUT_ERROR;
    }
    if (f->lexer_.error.message.len)
        return source_error(ctx, step, f->lexer_.error);
    step->text = (CrystalFormatView){output.ptr, output.len};
    return CRYSTAL_FORMAT_OK;
}
static bool parse_check(void *data, CrystalFormatView input, bool formatted, CrystalFormatStep *step) {
    FormatContext *ctx = data;
    if (!formatted) {
        // Layout rewrites some nodes in place. Compare against a fresh parse.
        arena_free(&ctx->before.ast.arena);
        ctx->before = cr_parse_for_check(sv_make(input.data, input.size), true);
        if (!ctx->before.root)
            source_error(ctx, step, ctx->before.error);
        return ctx->before.root != NULL;
    }
    ctx->after = cr_parse_for_check(sv_make(input.data, input.size), true);
    if (!ctx->after.root)
        source_error(ctx, step, ctx->after.error);
    return ctx->after.root != NULL;
}
static bool same_tree(void *data, CrystalFormatView source, CrystalFormatView formatted) {
    (void)source;
    (void)formatted;
    FormatContext *ctx = data;
    return cr_same_program(&ctx->before, &ctx->after);
}
static bool same_comments(void *data) {
    FormatContext *ctx = data;
    return cr_same_comments(ctx->before.comments, ctx->after.comments);
}
CrystalFormatResult crystal_format_source(StrView source, bool verify) {
    static const CrystalFormatOps ops = {layout, parse_check, same_tree, same_comments};
    FormatContext ctx = {0};
    CrystalFormatStep step;
    CrystalFormatStatus status =
        crystal_format_run((CrystalFormatView){source.ptr, source.len}, verify, &ops, &ctx, &step);
    CrystalFormatResult r = {.ok = status == CRYSTAL_FORMAT_OK};
    r.text = str_from(r.ok ? sv_make(step.text.data, step.text.size) : source);
    switch (status) {
    case CRYSTAL_FORMAT_SOURCE_ERROR:
        r.error = str_printf("syntax error: %s", step.error);
        r.error_line = step.error_line;
        break;
    case CRYSTAL_FORMAT_LAYOUT_ERROR:
        r.error = str_printf("couldn't format: %s", step.error);
        break;
    case CRYSTAL_FORMAT_OUTPUT_ERROR:
        r.error = str_printf("the formatted text does not parse (%s at line %d)", step.error, step.error_line);
        break;
    case CRYSTAL_FORMAT_TREE_CHANGED:
        r.error = str_from(SV_LIT("the formatted text does not parse to the same program"));
        break;
    case CRYSTAL_FORMAT_COMMENTS_CHANGED:
        r.error = str_from(SV_LIT("the formatted text does not have the same comments"));
        break;
    case CRYSTAL_FORMAT_OK:
        break;
    }
    arena_free(&ctx.before.ast.arena);
    arena_free(&ctx.after.ast.arena);
    if (ctx.formatter.lexer_.arena)
        cf_free(&ctx.formatter);
    str_free(&ctx.message);
    return r;
}
