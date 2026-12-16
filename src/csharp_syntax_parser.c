// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"
#include "csharp_tree_diagnostics.h"
#include <stdio.h>
#include <inttypes.h>

static CsNodes cs_enumerate_nodes(CsGreenNode *root) {
    CsSyntaxBuilder nodes = {0};
    if (!cs_green_preorder(root, &nodes)) abort();
    return (CsNodes){nodes.data, nodes.count, nodes.count};
}

static bool is_token(const void *node) {
    return ((const CsGreenNode *)node)->type == CS_GREEN_TOKEN;
}
static bool is_list(const void *node) {
    return ((const CsGreenNode *)node)->type == CS_GREEN_LIST;
}
static int slot_count(const void *node) {
    return ((const CsGreenNode *)node)->slot_count;
}
static void *slot_at(const void *node, int slot) {
    return ((const CsGreenNode *)node)->slots[slot];
}
static void *with_slot(void *node, int slot, void *child) {
    return cs_node_replace(node, slot, child);
}
static void *shift_diagnostics(void *node, int delta) {
    CsGreenNode *n = node;
    if (!n->diag_count) return n;
    CsGreenNode *copy = cs_node_diagnostics(n, n->diags, n->diag_count);
    CsGreenDiagnostic *diagnostics = (CsGreenDiagnostic *)copy->diags;
    for (int i = 0; i < copy->diag_count; ++i)
        diagnostics[i].offset += delta;
    return copy;
}
static const CsParserReplaceOps tokenReplacer = {is_token, is_list, slot_count, slot_at, with_slot, shift_diagnostics};

void cs_base_re_initialize(CsParser *self) {
    self->_cursor = (CsParserCursor){0};
    self->_currentToken = NULL;
    self->_prevTokenTrailingTrivia = NULL;
    self->_lexedTokens.len = 0;
    self->_blendedTokens.len = 0;
    if (self->_allowModeReset)
        self->_firstBlender =
            (CsBlenderState){self->lexer->TextWindow.position, cs_directive_empty(), CS_LEXER_MODE_None};
}

CsBaseResetPoint cs_base_get_reset_point(CsParser *self) {
    const int count = cs_parser_save(&self->_cursor);
    return (CsBaseResetPoint){count, self->_mode, cs_base_current_token_position(self), self->_prevTokenTrailingTrivia};
}

static void base_reset_add_new_token(void *context) {
    cs_base_add_new_token(((CsParser *)context));
}

void cs_base_reset(CsParser *self, CsBaseResetPoint *point) {
    cs_parser_restore(&self->_cursor, point->Position, base_reset_add_new_token, self);
    self->_mode = point->Mode;
    self->_currentToken = NULL;
    self->_prevTokenTrailingTrivia = point->PrevTokenTrailingTrivia;
    // (Roslyn then drops blended slots holding nodes rather than tokens; without an old tree there are none.)
}

void cs_base_release(CsParser *self, CsBaseResetPoint *point) {
    (void)(*point);
    cs_parser_release(&self->_cursor);
}

void cs_base_set_mode(CsParser *self, CsLexerMode value) {
    if (self->_mode != value) {
        self->_mode = value;
        self->_currentToken = NULL;
        cs_parser_invalidate_lookahead(&self->_cursor);
    }
}

CsGreenNode *cs_base_current_token(CsParser *self) {
    if (self->_currentToken == NULL) self->_currentToken = cs_base_fetch_current_token(self);
    return self->_currentToken;
}

CsGreenNode *cs_base_fetch_current_token(CsParser *self) {
    return cs_base_peek_token(self, 0);
}

CsBlendedToken cs_base_read_blended_token(CsParser *self, const CsBlenderState *from, CsLexerMode mode) {
    // Blender.Reader.LexNewToken with no old tree.
    if (self->lexer->TextWindow.position != from->NewPosition)
        cs_lex_reset(self->lexer, from->NewPosition, from->NewDirectives);
    if (mode >= CS_LEXER_MODE_XmlDocComment) mode = mode | from->NewLexerDrivenMode;
    CsGreenNode *token = cs_lex_lex_ref(self->lexer, &mode);
    CsBlendedToken result = {0};
    result.Token = token;
    result.NewDirectives = cs_lex_directives(self->lexer);
    result.NewLexerDrivenMode = mode & (CS_LEXER_MODE_MaskXmlDocCommentLocation | CS_LEXER_MODE_MaskXmlDocCommentStyle);
    result.NewPosition = from->NewPosition + token->full_width;
    return result;
}

static void base_add_new_token_plain(void *context, int index) {
    CsParser *parser = ((CsParser *)context);
    CsGreenNode *token = cs_lex_lex(parser->lexer, parser->_mode);
    CsNodes *tokens = &parser->_lexedTokens;
    const size_t slot = ((size_t)index);
    if (slot >= tokens->len) array_resize(tokens, slot + 1);
    tokens->items[slot] = token;
}

static void base_add_new_token_blended(void *context, int index, int previous) {
    CsParser *parser = ((CsParser *)context);
    CsBlendedTokens *tokens = &parser->_blendedTokens;
    CsBlenderState from = {0};
    if (previous < 0) {
        from = parser->_firstBlender;
    } else {
        CsBlendedToken token = tokens->items[((size_t)previous)];
        from = (CsBlenderState){token.NewPosition, token.NewDirectives, token.NewLexerDrivenMode};
    }
    CsBlendedToken token = cs_base_read_blended_token(parser, &from, parser->_mode);
    const size_t slot = ((size_t)index);
    if (slot >= tokens->len) array_resize(tokens, slot + 1);
    tokens->items[slot] = token;
}

void cs_base_add_new_token(CsParser *self) {
    static const CsParserBufferOps ops = {
        base_add_new_token_plain,
        base_add_new_token_blended,
    };
    cs_parser_buffer_token(&self->_cursor, self->_allowModeReset, &ops, self);
}

static void base_peek_token_add_new_token(void *context) {
    cs_base_add_new_token(((CsParser *)context));
}

CsGreenNode *cs_base_peek_token(CsParser *self, int n) {
    const size_t index = ((size_t)cs_parser_lookahead(&self->_cursor, n, base_peek_token_add_new_token, self));
    return self->_allowModeReset ? self->_blendedTokens.items[index].Token : self->_lexedTokens.items[index];
}

CsGreenNode *cs_base_eat_token(CsParser *self) {
    CsGreenNode *ct = cs_base_current_token(self);
    cs_base_move_to_next_token(self);
    return ct;
}

CsGreenNode *cs_base_try_eat_token(CsParser *self, CsSyntaxKind kind) {
    return cs_base_eat_token_with_policy(self, kind, CS_PARSER_EAT_TRY, false, CS_ERROR_Void);
}

void cs_base_move_to_next_token(CsParser *self) {
    self->_prevTokenTrailingTrivia = self->_currentToken->trailing;
    self->_currentToken = NULL;
    cs_parser_advance(&self->_cursor);
}

void cs_base_force_end_of_file(CsParser *self) {
    self->_currentToken = cs_default_token(CS_SYNTAX_KIND_EndOfFileToken);
}

typedef struct {
    CsParser *parser;
    CsErrorCode code;
} BaseEatTokenWithPolicyState;

static void *base_eat_token_with_policy_current(void *context) {
    return cs_base_current_token(((BaseEatTokenWithPolicyState *)context)->parser);
}

static CsSyntaxKind base_eat_token_with_policy_kind(void *token, bool contextualKind) {
    CsGreenNode *node = ((CsGreenNode *)token);
    return contextualKind ? node->contextual_kind : node->kind;
}

static void base_eat_token_with_policy_advance(void *context) {
    cs_base_move_to_next_token(((BaseEatTokenWithPolicyState *)context)->parser);
}

static void *base_eat_token_with_policy_missing(void *context, CsSyntaxKind expected, CsSyntaxKind actual,
                                                CsParserEatPolicy action) {
    BaseEatTokenWithPolicyState *state = ((BaseEatTokenWithPolicyState *)context);
    const CsSyntaxKind wanted = expected;
    if (action == CS_PARSER_EAT_QUIET) return cs_missing_token(wanted);
    if (action == CS_PARSER_EAT_EXPLICIT)
        return cs_base_create_missing_token_error(state->parser, wanted, state->code, true);
    return cs_base_create_missing_token(state->parser, wanted, actual);
}

static void *base_eat_token_with_policy_skip(void *context, void *replacement, void *token) {
    return cs_base_add_trailing_skipped_syntax(((BaseEatTokenWithPolicyState *)context)->parser,
                                               ((CsGreenNode *)replacement), ((CsGreenNode *)token));
}

static void *base_eat_token_with_policy_wrong(void *context, void *token, CsSyntaxKind expected) {
    CsParser *parser = ((BaseEatTokenWithPolicyState *)context)->parser;
    CsGreenNode *node = ((CsGreenNode *)token);
    CsGreenNode *previous = parser->_prevTokenTrailingTrivia;
    const bool previousEndsLine = cs_green_list_any(previous, CS_SYNTAX_KIND_EndOfLineTrivia);
    const CsParserSpan span = cs_parser_missing_span(cs_green_trivia_width(node, false), 0, 0, previousEndsLine,
                                                     previous ? previous->full_width : 0, 0, cs_node_width(node));
    return cs_base_with_additional_diagnostics(
        parser, node,
        (parser->_allowModeReset ? cs_document_get_expected_token_error : cs_base_get_expected_token_error)(
            parser, expected, node->kind, span.offset, span.width));
}

static void *base_eat_token_with_policy_keyword(void *token) {
    return cs_base_convert_to_keyword(((CsGreenNode *)token));
}

CsGreenNode *cs_base_eat_token_with_policy(CsParser *self, CsSyntaxKind kind, CsParserEatPolicy policy, bool contextual,
                                           CsErrorCode code) {
    BaseEatTokenWithPolicyState frame = {self, code};
    static const CsParserEatOps ops = {
        base_eat_token_with_policy_current, base_eat_token_with_policy_kind, base_eat_token_with_policy_advance,
        base_eat_token_with_policy_missing, base_eat_token_with_policy_skip, base_eat_token_with_policy_wrong,
        base_eat_token_with_policy_keyword,
    };
    return ((CsGreenNode *)cs_parser_eat(&ops, &frame, kind, policy, contextual));
}

CsGreenNode *cs_base_eat_token_kind(CsParser *self, CsSyntaxKind kind) {
    return cs_base_eat_token_with_policy(self, kind, CS_PARSER_EAT_EXPECTED, false, CS_ERROR_Void);
}

CsGreenNode *cs_base_eat_token_as_kind(CsParser *self, CsSyntaxKind expected) {
    return cs_base_eat_token_with_policy(self, expected, CS_PARSER_EAT_AS_KIND, false, CS_ERROR_Void);
}

CsGreenNode *cs_base_create_missing_token(CsParser *self, CsSyntaxKind expected, CsSyntaxKind actual) {
    CsGreenNode *token = cs_missing_token(expected);
    return cs_base_with_additional_diagnostics(
        self, token,
        (self->_allowModeReset ? cs_document_get_expected_missing_node_or_token_error
                               : cs_base_get_expected_missing_node_or_token_error)(self, token, expected, actual));
}

CsGreenNode *cs_base_create_missing_token_error(CsParser *self, CsSyntaxKind expected, CsErrorCode code,
                                                bool reportError) {
    CsGreenNode *token = cs_missing_token(expected);
    if (reportError) token = cs_base_add_error(self, token, code);
    return token;
}

CsGreenNode *cs_base_eat_token_report(CsParser *self, CsSyntaxKind kind, bool reportError) {
    return cs_base_eat_token_with_policy(self, kind, reportError ? CS_PARSER_EAT_EXPECTED : CS_PARSER_EAT_QUIET, false,
                                         CS_ERROR_Void);
}

CsGreenNode *cs_base_eat_token_error(CsParser *self, CsSyntaxKind kind, CsErrorCode code, bool reportError) {
    return cs_base_eat_token_with_policy(self, kind, reportError ? CS_PARSER_EAT_EXPLICIT : CS_PARSER_EAT_QUIET, false,
                                         code);
}

CsGreenNode *cs_base_eat_token_even_with_incorrect_kind(CsParser *self, CsSyntaxKind kind) {
    return cs_base_eat_token_with_policy(self, kind, CS_PARSER_EAT_INCORRECT, false, CS_ERROR_Void);
}

CsGreenNode *cs_base_eat_token_with_prejudice(CsParser *self, CsErrorCode errorCode, CsErrorArgs args) {
    CsGreenNode *token = cs_base_eat_token(self);
    return cs_base_with_additional_diagnostics(self, token,
                                               cs_base_make_error_span(0, cs_node_width(token), errorCode, args));
}

CsGreenNode *cs_base_eat_contextual_token_error(CsParser *self, CsSyntaxKind kind, CsErrorCode code) {
    return cs_base_eat_token_with_policy(self, kind, CS_PARSER_EAT_EXPLICIT, true, code);
}

CsGreenNode *cs_base_eat_contextual_token(CsParser *self, CsSyntaxKind kind) {
    return cs_base_eat_token_with_policy(self, kind, CS_PARSER_EAT_EXPECTED, true, CS_ERROR_Void);
}

CsGreenDiagnostic cs_base_get_expected_token_error(CsParser *self, CsSyntaxKind expected, CsSyntaxKind actual,
                                                   int offset, int width) {
    (void)self;
    CsErrorCode code = cs_base_get_expected_token_error_code(expected, actual);
    if (code == CS_ERROR_ERR_SyntaxError)
        return cs_base_make_error_span(offset, width, code, (CsErrorArgs){.items = {cs_kind_text(expected)}, .len = 1});
    if (code == CS_ERROR_ERR_IdentifierExpectedKW) {
        return cs_base_make_error_span(offset, width, code,
                                       (CsErrorArgs){.items = {(CsGreenText){0}, cs_kind_text(actual)}, .len = 2});
    }
    return cs_base_make_error_span(offset, width, code, (CsErrorArgs){0});
}

CsGreenDiagnostic cs_base_get_expected_missing_node_or_token_error(CsParser *self, CsGreenNode *missingNodeOrToken,
                                                                   CsSyntaxKind expected, CsSyntaxKind actual) {
    CsSpanPair pair = cs_base_get_diagnostic_span_for_missing_node_or_token(self, missingNodeOrToken);
    int offset = pair.first, width = pair.second;
    return (self->_allowModeReset ? cs_document_get_expected_token_error
                                  : cs_base_get_expected_token_error)(self, expected, actual, offset, width);
}

CsErrorCode cs_base_get_expected_token_error_code(CsSyntaxKind expected, CsSyntaxKind actual) {
    return ((CsErrorCode)cs_parser_expected_error(expected, actual));
}

CsGreenNode *cs_base_with_additional_diagnostics(CsParser *self, CsGreenNode *node, CsGreenDiagnostic diagnostic) {
    if (self->_allowModeReset) return cs_document_with_additional_diagnostics(self, node, diagnostic);
    return cs_node_diagnostic(node, diagnostic);
}

CsGreenNode *cs_base_add_error(CsParser *self, CsGreenNode *node, CsErrorCode code) {
    return cs_base_add_error_args(self, node, code, (CsErrorArgs){0});
}

CsGreenNode *cs_base_add_error_as_warning(CsParser *self, CsGreenNode *node, CsErrorCode code, CsErrorArgs args) {
    // WRN_ErrorOverride: "{0}. See also error CS{1}." with the inner message and number.
    CsGreenDiagnostic inner = cs_base_make_error_node(node, code, args);
    Str formatted = STR_INIT;
    cs_tree_format_diagnostic(&inner, &formatted);
    CsGreenText message = cs_text_utf16(str_view(&formatted));
    str_free(&formatted);
    return cs_base_add_error_args(
        self, node, CS_ERROR_WRN_ErrorOverride,
        (CsErrorArgs){.items = {cs_base_arg_text(message), cs_base_arg_int(((int)code))}, .len = 2});
}

CsGreenNode *cs_base_add_error_args(CsParser *self, CsGreenNode *nodeOrToken, CsErrorCode code, CsErrorArgs args) {
    if (!((nodeOrToken->flags & CS_GREEN_NOT_MISSING) == 0)) {
        // A real node or token (or the EOF token): the diagnostic covers its width, from its start.
        return cs_base_with_additional_diagnostics(self, nodeOrToken, cs_base_make_error_node(nodeOrToken, code, args));
    }
    CsSpanPair pair = cs_base_get_diagnostic_span_for_missing_node_or_token(self, nodeOrToken);
    int offset = pair.first, width = pair.second;
    return cs_base_with_additional_diagnostics(self, nodeOrToken, cs_base_make_error_span(offset, width, code, args));
}

typedef struct {
    CsNodes nodes;
    size_t index;
} BaseGetDiagnosticSpanForMissingNodeOrTokenState;

static const void *base_get_diagnostic_span_for_missing_node_or_token_next(void *context) {
    BaseGetDiagnosticSpanForMissingNodeOrTokenState *state =
        ((BaseGetDiagnosticSpanForMissingNodeOrTokenState *)context);
    if (state->index == state->nodes.len) return NULL;
    return state->nodes.items[state->index++];
}

static CsParserDiagnosticNode base_get_diagnostic_span_for_missing_node_or_token_read(const void *data) {
    const CsGreenNode *node = ((const CsGreenNode *)data);
    if (!(node->type == CS_GREEN_TOKEN)) {
        const bool skipped = (node->kind == CS_SYNTAX_KIND_SkippedTokensTrivia);
        return (CsParserDiagnosticNode){false, skipped, node->full_width, skipped ? cs_node_width(node) : 0,
                                        NULL,  NULL};
    }
    const bool skipped = ((node->flags & CS_GREEN_SKIPPED_TEXT) != 0);
    return (CsParserDiagnosticNode){
        true, skipped, node->full_width, 0, skipped ? node->leading : NULL, skipped ? node->trailing : NULL};
}

static int base_get_diagnostic_span_for_missing_node_or_token_trivia_count(const void *list) {
    return cs_list_count(((CsGreenNode *)((const CsGreenNode *)list)));
}

static const void *base_get_diagnostic_span_for_missing_node_or_token_trivia_at(const void *list, int index) {
    return cs_list_at(((CsGreenNode *)((const CsGreenNode *)list)), index);
}

CsSpanPair cs_base_get_diagnostic_span_for_missing_node_or_token(CsParser *self, CsGreenNode *missingNodeOrToken) {
    if (!((missingNodeOrToken->flags & CS_GREEN_SKIPPED_TEXT) != 0)) {
        // No skipped text: on the token that follows, or, when the previous token ends its line, a zero-width
        // diagnostic at the end of that line.
        CsGreenNode *trivia = self->_prevTokenTrailingTrivia;
        const bool previousEndsLine = cs_green_list_any(trivia, CS_SYNTAX_KIND_EndOfLineTrivia);
        CsGreenNode *next = previousEndsLine ? NULL : cs_base_current_token(self);
        const CsParserSpan span = cs_parser_missing_span(
            cs_green_trivia_width(missingNodeOrToken, false), cs_node_width(missingNodeOrToken),
            cs_green_trivia_width(missingNodeOrToken, true), previousEndsLine, trivia ? trivia->full_width : 0,
            next ? cs_green_trivia_width(next, false) : 0, next ? cs_node_width(next) : 0);
        return (CsSpanPair){span.offset, span.width};
    }
    BaseGetDiagnosticSpanForMissingNodeOrTokenState frame = {cs_enumerate_nodes(missingNodeOrToken), 0};
    static const CsParserDiagnosticOps ops = {
        base_get_diagnostic_span_for_missing_node_or_token_next,
        base_get_diagnostic_span_for_missing_node_or_token_read,
        base_get_diagnostic_span_for_missing_node_or_token_trivia_count,
        base_get_diagnostic_span_for_missing_node_or_token_trivia_at,
    };
    const CsParserSpan span = cs_parser_skipped_span(&ops, &frame);
    array_free(&frame.nodes);
    return (CsSpanPair){span.offset, span.width};
}

CsGreenNode *cs_base_add_error_span(CsParser *self, CsGreenNode *node, int offset, int length, CsErrorCode code,
                                    CsErrorArgs args) {
    return cs_base_with_additional_diagnostics(self, node, cs_base_make_error_span(offset, length, code, args));
}

CsGreenNode *cs_base_add_error_to_first_token(CsParser *self, CsGreenNode *node, CsErrorCode code, CsErrorArgs args) {
    CsGreenNode *firstToken = ((CsGreenNode *)cs_green_terminal(node, false, false));
    return cs_base_with_additional_diagnostics(self, node,
                                               cs_base_make_error_span(0, cs_node_width(firstToken), code, args));
}

CsGreenNode *cs_base_add_error_to_last_token(CsParser *self, CsGreenNode *node, CsErrorCode code) {
    int offset = 0, width = 0;
    cs_base_get_offset_and_width_for_last_token(node, &offset, &width);
    return cs_base_with_additional_diagnostics(self, node,
                                               cs_base_make_error_span(offset, width, code, (CsErrorArgs){0}));
}

void cs_base_get_offset_and_width_for_last_token(CsGreenNode *node, int *offset, int *width) {
    CsGreenNode *lastToken = ((CsGreenNode *)cs_green_terminal(node, true, true));
    const CsParserSpan span = cs_parser_last_span(cs_node_width(node), cs_green_trivia_width(node, true),
                                                  lastToken != NULL, lastToken ? lastToken->full_width : 0,
                                                  lastToken ? cs_green_trivia_width(lastToken, false) : 0,
                                                  lastToken ? cs_node_width(lastToken) : 0);
    (*offset) = span.offset;
    (*width) = span.width;
}

CsGreenDiagnostic cs_base_make_error_span(int offset, int width, CsErrorCode code, CsErrorArgs args) {
    CsGreenDiagnostic d = {0};
    d.offset = offset;
    d.width = width;
    d.code = code;
    for (size_t i = 0; i < args.len && i < 4; ++i)
        d.args[d.arg_count++] = args.items[i];
    return d;
}

CsGreenDiagnostic cs_base_make_error_node(CsGreenNode *node, CsErrorCode code, CsErrorArgs args) {
    return cs_base_make_error_span(0, cs_node_width(node), code, args);
}

CsGreenDiagnostic cs_base_make_error(CsErrorCode code, CsErrorArgs args) {
    return cs_base_make_error_span(0, 0, code, args);
}

CsGreenText cs_base_arg_int(int64_t value) {
    char buffer[32];
    snprintf(buffer, sizeof buffer, "%" PRId64, value);
    return cs_text_utf16(sv_from_cstr(buffer));
}

CsGreenText cs_base_arg_kind(CsSyntaxKind kind) {
    return cs_text_utf16(sv_from_cstr(cs_syntax_kind_name(kind)));
}

CsGreenNode *cs_base_add_leading_skipped_syntax(CsParser *self, CsGreenNode *node, CsGreenNode *skippedSyntax) {
    if (skippedSyntax == NULL) return node;
    CsGreenNode *oldToken =
        (node->type == CS_GREEN_TOKEN) ? node : ((CsGreenNode *)cs_green_terminal(node, false, false));
    CsGreenNode *newToken = cs_base_add_skipped_syntax(self, oldToken, skippedSyntax, false);
    return ((CsGreenNode *)cs_parser_replace_first(&tokenReplacer, node, newToken, skippedSyntax->full_width));
}

void cs_base_add_trailing_skipped_syntax_list(CsParser *self, CsSyntaxBuilder *list, CsGreenNode *skippedSyntax) {
    ((CsGreenNode **)list->data)[((int)list->count) - 1] =
        cs_base_add_trailing_skipped_syntax(self, ((CsGreenNode **)list->data)[((int)list->count) - 1], skippedSyntax);
}

CsGreenNode *cs_base_add_trailing_skipped_syntax(CsParser *self, CsGreenNode *node, CsGreenNode *skippedSyntax) {
    if (node->type == CS_GREEN_TOKEN) return cs_base_add_skipped_syntax(self, node, skippedSyntax, true);
    CsGreenNode *lastToken = ((CsGreenNode *)cs_green_terminal(node, true, false));
    CsGreenNode *newToken = cs_base_add_skipped_syntax(self, lastToken, skippedSyntax, true);
    return ((CsGreenNode *)cs_parser_replace_last(&tokenReplacer, node, newToken));
}

typedef struct {
    CsParser *parser;
    CsNodes nodes;
    size_t index;
    CsSyntaxBuilder *builder;
} BaseAddSkippedSyntaxState;

static const void *base_add_skipped_syntax_next(void *context) {
    BaseAddSkippedSyntaxState *state = ((BaseAddSkippedSyntaxState *)context);
    return state->index < state->nodes.len ? state->nodes.items[state->index++] : NULL;
}

static CsParserSkippedNode base_add_skipped_syntax_read(const void *data) {
    const CsGreenNode *node = ((const CsGreenNode *)data);
    CsParserSkippedNode result = {0};
    const bool token = (node->type == CS_GREEN_TOKEN);
    result.token = token;
    if (token) {
        result.leading = node->leading;
        result.trailing = node->trailing;
        result.leading_width = cs_green_trivia_width(node, false);
        result.trailing_width = cs_green_trivia_width(node, true);
        result.width = cs_node_width(node);
        result.full_width = node->full_width;
    }
    if (node->diag_count > 0 && (token || ((node->flags & CS_GREEN_DIAGNOSTICS) != 0))) {
        result.diagnostic = &node->diags[0];
        result.diagnostic_offset = node->diags[0].offset;
        if (!token) result.leading_width = cs_green_trivia_width(node, false);
    }
    return result;
}

static void base_add_skipped_syntax_add_trivia(void *context, const void *trivia) {
    cs_list_add(((BaseAddSkippedSyntaxState *)context)->builder, ((CsGreenNode *)((const CsGreenNode *)trivia)));
}

static void base_add_skipped_syntax_add_token(void *context, const void *token) {
    CsGreenNode *node = ((CsGreenNode *)((const CsGreenNode *)token));
    CsGreenNode *bare = cs_green_replace_trivia(
        cs_syntax_current_arena(), cs_green_replace_trivia(cs_syntax_current_arena(), node, NULL, false), NULL, true);
    cs_list_add(((BaseAddSkippedSyntaxState *)context)->builder, cs_factory_make_SkippedTokensTrivia(bare));
}

static void *base_add_skipped_syntax_finish(void *context, void *targetNode, bool trailingTrivia,
                                            const void *diagnostic, int offset) {
    BaseAddSkippedSyntaxState *state = ((BaseAddSkippedSyntaxState *)context);
    CsGreenNode *node = ((CsGreenNode *)targetNode);
    if (diagnostic) {
        CsGreenDiagnostic moved = (*((const CsGreenDiagnostic *)diagnostic));
        moved.offset = offset;
        node = cs_base_with_additional_diagnostics(state->parser, node, moved);
    }
    if (trailingTrivia)
        return cs_green_replace_trivia(cs_syntax_current_arena(), node, cs_list_build(state->builder), true);
    cs_green_builder_add_range(state->builder, node->leading, 0, cs_list_count(node->leading));
    return cs_green_replace_trivia(cs_syntax_current_arena(), node, cs_list_build(state->builder), false);
}

CsGreenNode *cs_base_add_skipped_syntax(CsParser *self, CsGreenNode *target, CsGreenNode *skippedSyntax,
                                        bool trailing) {
    BaseAddSkippedSyntaxState frame = {self, cs_enumerate_nodes(skippedSyntax), 0, cs_list_builder()};
    static const CsParserSkippedOps ops = {
        base_add_skipped_syntax_next,      base_add_skipped_syntax_read,   base_add_skipped_syntax_add_trivia,
        base_add_skipped_syntax_add_token, base_add_skipped_syntax_finish,
    };
    CsGreenNode *result = cs_parser_add_skipped(&ops, &frame, target, skippedSyntax->full_width, trailing);
    array_free(&frame.nodes);
    return result;
}

CsGreenNode *cs_base_convert_to_keyword(CsGreenNode *token) {
    if (token->kind != token->contextual_kind) {
        CsGreenNode *kw =
            ((token->flags & CS_GREEN_NOT_MISSING) == 0)
                ? cs_node_require(cs_green_missing_token(cs_syntax_current_arena(), token->contextual_kind,
                                                         token->leading, token->trailing))
                : cs_node_require(cs_green_default_token(cs_syntax_current_arena(), token->contextual_kind,
                                                         token->leading, token->trailing));
        if (token->diag_count > 0) kw = cs_node_diagnostics(kw, token->diags, token->diag_count);
        return kw;
    }
    return token;
}

CsGreenNode *cs_base_convert_to_identifier(CsGreenNode *token) {
    CsGreenNode *identifier =
        cs_identifier_token(token->kind, token->leading, token->text, token->value_text, token->trailing);
    if (((token->flags & CS_GREEN_DIAGNOSTICS) != 0))
        identifier = cs_node_diagnostics(identifier, token->diags, token->diag_count);
    return identifier;
}

bool cs_base_is_making_progress(CsParser *self, int *lastTokenPosition, bool assertIfFalse) {
    (void)assertIfFalse;
    return cs_parser_making_progress(&self->_cursor, lastTokenPosition);
}
