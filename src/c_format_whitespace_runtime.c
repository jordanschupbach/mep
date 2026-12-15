#include "c_format_whitespace_runtime.h"

static const CFmtTokenFields *previous_noncomment(const CFmtTokenFields *token) {
    token = token->Previous;
    while (token && token->Kind == CFMT_TOK_comment) token = token->Previous;
    return token;
}

static bool skip_comment_alignment_after(const CFmtTokenFields *token) {
    if (token->Kind == CFMT_TOK_semi) {
        token = previous_noncomment(token);
        if (!token) return false;
    }
    if (token->Kind == CFMT_TOK_r_paren) {
        token = token->MatchingParen;
        if (!token) return false;
        token = previous_noncomment(token);
        if (!token) return false;
        if (token->Type == CFMT_TT_DoWhile) {
            const CFmtTokenFields *left = previous_noncomment(token);
            if (!left) return true;
            token = left;
        }
    }
    if (token->Kind != CFMT_TOK_r_brace) return false;
    while (token->Previous && token->Previous->Kind == CFMT_TOK_r_brace) token = token->Previous;
    return token->NewlinesBefore > 0;
}

static CFmtWhitespaceToken describe_whitespace(const CFmtWhitespaceChange *change, const void *previous,
                                               CFmtConditionalNesting *scopes) {
    const CFmtTokenFields *token = change->token;
    CFmtWhitespaceToken info = {0};
    info.width = token->ColumnWidth;
    info.indent = token->IndentLevel;
    info.nesting = token->NestingLevel;
    info.min_spaces = token->SpacesRequiredBefore;
    info.eof = token->Kind == CFMT_TOK_eof;
    info.line_comment = token->Type == CFMT_TT_LineComment;
    info.skip_comment_alignment = previous && token->Kind == CFMT_TOK_comment &&
                                  skip_comment_alignment_after(previous);
    if (!scopes) {
        if (token->Kind == CFMT_TOK_comment) info.flags = CFMT_ALIGN_COMMENT;
        return info;
    }
    unsigned flags = 0;
    if (token->Kind == CFMT_TOK_comment) flags |= CFMT_ALIGN_COMMENT;
    if (token->Kind == CFMT_TOK_string_literal) flags |= CFMT_ALIGN_STRING;
    if (token->Kind == CFMT_TOK_comma) flags |= CFMT_ALIGN_COMMA;
    if (token->Type == CFMT_TT_FunctionDeclarationName) flags |= CFMT_ALIGN_FUNCTION;
    if (token->Type == CFMT_TT_LambdaLBrace) flags |= CFMT_ALIGN_LAMBDA_BRACE;
    if (token->Kind == CFMT_TOK_identifier) flags |= CFMT_ALIGN_IDENTIFIER;
    if (token->Type == CFMT_TT_TemplateCloser) flags |= CFMT_ALIGN_TEMPLATE_CLOSE;
    if (token->Kind == CFMT_TOK_l_paren) flags |= CFMT_ALIGN_LEFT_PAREN;
    if (token->Type == CFMT_TT_LambdaLSquare) flags |= CFMT_ALIGN_LAMBDA_SQUARE;
    if (token->MatchingParen && token->MatchingParen->Type == CFMT_TT_LambdaLBrace) flags |= CFMT_ALIGN_MATCHING_LAMBDA_BRACE;
    if (token->Kind == CFMT_TOK_l_brace && token->BlockKind == CFMT_BRACE_INITIALIZER) flags |= CFMT_ALIGN_INITIALIZER_BRACE;
    if (token->Type == CFMT_TT_ConditionalExpr) flags |= CFMT_ALIGN_CONDITIONAL;
    if (token->Type == CFMT_TT_DesignatedInitializerPeriod) flags |= CFMT_ALIGN_DESIGNATOR;
    if (token->Previous && token->Previous->Type == CFMT_TT_ConditionalExpr) flags |= CFMT_ALIGN_FOLLOWS_CONDITIONAL;
    if (token->Kind == CFMT_TOK_l_brace) flags |= CFMT_ALIGN_LEFT_BRACE;
    if (token->Kind == CFMT_TOK_r_brace) flags |= CFMT_ALIGN_RIGHT_BRACE;
    if (token->Type == CFMT_TT_TemplateOpener) flags |= CFMT_ALIGN_TEMPLATE_OPEN;
    if (token->Kind == CFMT_TOK_equal) flags |= CFMT_ALIGN_EQUAL;
    if (token->Kind == CFMT_TOK_r_paren) flags |= CFMT_ALIGN_RIGHT_PAREN;
    if (token->Type == CFMT_TT_PointerOrReference) flags |= CFMT_ALIGN_POINTER;
    if (token->Type == CFMT_TT_ConditionalExpr &&
        ((token->Kind == CFMT_TOK_question && !change->newlines) ||
         (token->Kind == CFMT_TOK_colon && token->Next &&
          (!token->Next->FakeLParens.len || token->Next->FakeLParens.items[token->Next->FakeLParens.len - 1] != CFMT_PREC_CONDITIONAL))))
        flags |= CFMT_ALIGN_MATCH;
    info.flags = flags;
    const size_t open_count = token->FakeLParens.len;
    for (size_t i = 0; i < open_count; ++i) {
        const bool conditional = token->FakeLParens.items[open_count - 1 - i] == CFMT_PREC_CONDITIONAL &&
                                 !(i == 0 && (flags & CFMT_ALIGN_FOLLOWS_CONDITIONAL) && token->Previous->Kind == CFMT_TOK_colon);
        cfmt_whitespace_conditional_push(scopes, conditional);
    }
    info.conditional_level = cfmt_whitespace_conditional_level(scopes, NULL, 0, token->FakeRParens);
    return info;
}

CFmtWhitespaceRuntime cfmt_whitespace_runtime(StrView source, const CFmtStyle *style, bool crlf) {
    return (CFmtWhitespaceRuntime){
        .source = source,
        .style = {
            style->UseTab, style->TabWidth, style->IndentWidth, style->ColumnLimit,
            crlf, style->BreakBeforeTernaryOperators, style->AlignTrailingComments, style->AlignEscapedNewlinesRight,
            style->BinPackArguments, style->PointerAlignment == CFMT_POINTER_RIGHT,
        },
    };
}

void cfmt_whitespace_replace(CFmtWhitespaceRuntime *runtime, CFmtTokenFields *token, unsigned newlines,
                             unsigned spaces, unsigned column, bool aligned, bool directive) {
    if (token->Finalized) return;
    token->Decision = newlines ? CFMT_TOKEN_BREAK : CFMT_TOKEN_CONTINUE;
    CFmtWhitespaceChange change = {
        .token = token, .start = token->WhitespaceStart, .end = token->WhitespaceEnd,
        .column = column, .newlines = newlines, .spaces = (int)spaces, .replace = true, .aligned = aligned,
        .continued = directive && !token->IsFirst,
    };
    cfmt_whitespace_record(&runtime->changes, change, (StrView){0}, (StrView){0});
}

void cfmt_whitespace_preserve(CFmtWhitespaceRuntime *runtime, const CFmtTokenFields *token, bool directive) {
    if (token->Finalized) return;
    CFmtWhitespaceChange change = {
        .token = token, .start = token->WhitespaceStart, .end = token->WhitespaceEnd,
        .column = token->OriginalColumn, .newlines = token->NewlinesBefore, .continued = directive && !token->IsFirst,
    };
    cfmt_whitespace_record(&runtime->changes, change, (StrView){0}, (StrView){0});
}

void cfmt_whitespace_replace_inside(CFmtWhitespaceRuntime *runtime, const CFmtTokenFields *token,
                                    unsigned offset, unsigned length, StrView postfix, StrView prefix,
                                    bool directive, unsigned newlines, int spaces) {
    if (token->Finalized) return;
    size_t start = (size_t)(token->TokenText.ptr - runtime->source.ptr) + offset;
    CFmtWhitespaceChange change = {
        .token = token, .start = start, .end = start + length, .column = spaces > 0 ? (unsigned)spaces : 0,
        .newlines = newlines, .spaces = spaces, .replace = true, .aligned = true,
        .continued = directive && !token->IsFirst, .inside_token = true,
    };
    cfmt_whitespace_record(&runtime->changes, change, postfix, prefix);
}

CFmtReplacements cfmt_whitespace_finish(CFmtWhitespaceRuntime *runtime) {
    return cfmt_whitespace_generate(runtime->source, &runtime->changes, runtime->style, describe_whitespace);
}

void cfmt_whitespace_runtime_free(CFmtWhitespaceRuntime *runtime) {
    cfmt_whitespace_changes_free(&runtime->changes);
}
