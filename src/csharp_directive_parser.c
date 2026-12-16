// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

void cs_dir_re_initialize(CsParser *self, CsDirectiveState context) {
    cs_base_re_initialize(self);
    self->_context = context;
}

CsGreenNode *cs_dir_parse_directive(CsParser *self, bool isActive, bool endIsActive, bool isFollowingToken) {
    int hashPosition = self->lexer->TextWindow.position;
    CsGreenNode *hash = cs_base_eat_token_report(self, CS_SYNTAX_KIND_HashToken, false);
    // The behavior of these directives when isActive is false is somewhat complicated.
    // The key functions in the native compiler are ScanPreprocessorIfSection and
    // ScanAndIgnoreDirective in CSourceData::CPreprocessor.
    // Key points:
    //   1) #error, #warning, #line, and #pragma have no effect and produce no diagnostics.
    //   2) #if, #else, #elif, #endif, #region, and #endregion must still nest correctly.
    //   3) #define and #undef produce diagnostics but have no effect.
    // #reference, #load and #! are new, but they do not require nesting behavior, so we'll
    // ignore their diagnostics (as in (1) above).
    CsGreenNode *result;
    CsSyntaxKind contextualKind = cs_base_current_token(self)->contextual_kind;
    switch (cs_directive_parse_kind(contextualKind, hash->trailing != NULL)) {
        case CS_SYNTAX_KIND_IfKeyword:
        case CS_SYNTAX_KIND_ElifKeyword:
        case CS_SYNTAX_KIND_ElseKeyword:
        case CS_SYNTAX_KIND_EndIfKeyword:
        case CS_SYNTAX_KIND_RegionKeyword:
        case CS_SYNTAX_KIND_EndRegionKeyword:
            result = cs_dir_parse_conditional_directive(self, hash, cs_base_eat_contextual_token(self, contextualKind),
                                                        isActive, endIsActive);
            break;
        case CS_SYNTAX_KIND_DefineKeyword:
            result = cs_dir_parse_define_or_undef_directive(
                self, hash, cs_base_eat_contextual_token(self, contextualKind), isActive, isFollowingToken);
            break;
        case CS_SYNTAX_KIND_ErrorKeyword:
            result = cs_dir_parse_error_or_warning_directive(
                self, hash, cs_base_eat_contextual_token(self, contextualKind), isActive);
            break;
        case CS_SYNTAX_KIND_LineKeyword: {
            CsGreenNode *lineKeyword = cs_base_eat_contextual_token(self, contextualKind);
            result = cs_dir_parse_line_directive(self, hash, lineKeyword, isActive);
            break;
        }
        case CS_SYNTAX_KIND_PragmaKeyword:
            result =
                cs_dir_parse_pragma_directive(self, hash, cs_base_eat_contextual_token(self, contextualKind), isActive);
            break;
        case CS_SYNTAX_KIND_ReferenceKeyword:
        case CS_SYNTAX_KIND_LoadKeyword:
            result = cs_dir_parse_script_file_directive(self, hash, cs_base_eat_contextual_token(self, contextualKind),
                                                        isActive);
            break;
        case CS_SYNTAX_KIND_NullableKeyword:
            result = cs_dir_parse_nullable_directive(self, hash, cs_base_eat_contextual_token(self, contextualKind),
                                                     isActive);
            break;
        case CS_SYNTAX_KIND_ExclamationToken:
            if (hashPosition != 0 || hash->trailing != NULL) {
                hash = cs_base_add_error(self, hash, CS_ERROR_ERR_BadDirectivePlacement);
            }
            result = cs_dir_parse_shebang_directive(
                self, hash, cs_base_eat_token_kind(self, CS_SYNTAX_KIND_ExclamationToken), isActive);
            break;
        case CS_SYNTAX_KIND_ColonToken:
            result = cs_dir_parse_ignored_directive(self, hash, cs_base_eat_token_kind(self, CS_SYNTAX_KIND_ColonToken),
                                                    isActive, isFollowingToken);
            break;
        default: {
            CsDirectiveSymbol unknown = {0};
            cs_directive_parse_unknown(cs_dir_token_ops(), self, hash, &unknown);
            result = cs_factory_make_BadDirectiveTrivia(((CsGreenNode *)unknown.prefix), ((CsGreenNode *)unknown.name),
                                                        ((CsGreenNode *)unknown.end), isActive);
            break;
        }
    }
    return result;
}

static void *dir_parse_conditional_directive_expression(void *context) {
    return cs_dir_parse_expression(((CsParser *)context));
}

static void *dir_parse_conditional_directive_end(void *context, bool optionalMessage) {
    CsParser *parser = ((CsParser *)context);
    return optionalMessage ? cs_dir_parse_end_of_directive_with_optional_preprocessing_message(parser)
                           : cs_dir_parse_end_of_directive(parser, false, false, false);
}

static bool dir_parse_conditional_directive_evaluate(void *context, void *expression) {
    return cs_dir_evaluate_bool(((CsParser *)context), ((CsGreenNode *)expression));
}

static void *dir_parse_conditional_directive_preserve(void *end, void *expression) {
    CsGreenNode *eod = ((CsGreenNode *)end);
    CsGreenNode *expr = ((CsGreenNode *)expression);
    return cs_green_replace_trivia(
        cs_syntax_current_arena(), eod,
        cs_list_concat(cs_trivia(CS_SYNTAX_KIND_DisabledTextTrivia, cs_node_string(expr, true)), eod->leading), false);
}

CsGreenNode *cs_dir_parse_conditional_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword, bool isActive,
                                                bool endIsActive) {
    static const CsDirectiveConditionalOps ops = {
        dir_parse_conditional_directive_expression,
        dir_parse_conditional_directive_end,
        dir_parse_conditional_directive_evaluate,
        dir_parse_conditional_directive_preserve,
    };
    CsDirectiveConditional parsed = {0};
    cs_directive_parse_conditional(&ops, self, self->_context, keyword->kind, isActive, endIsActive, &parsed);
    CsGreenNode *end = ((CsGreenNode *)parsed.end);
    CsGreenNode *expr = ((CsGreenNode *)parsed.expression);
    if (parsed.diagnostic != 0) {
        return cs_base_add_error(self, cs_factory_make_BadDirectiveTrivia(hash, keyword, end, parsed.active),
                                 ((CsErrorCode)parsed.diagnostic));
    }
    switch (keyword->kind) {
        case CS_SYNTAX_KIND_IfKeyword:
            return cs_factory_make_IfDirectiveTrivia(hash, keyword, expr, end, parsed.active, parsed.taken,
                                                     parsed.condition);
        case CS_SYNTAX_KIND_ElifKeyword:
            return cs_factory_make_ElifDirectiveTrivia(hash, keyword, expr, end, parsed.active, parsed.taken,
                                                       parsed.condition);
        case CS_SYNTAX_KIND_ElseKeyword:
            return cs_factory_make_ElseDirectiveTrivia(hash, keyword, end, parsed.active, parsed.taken);
        case CS_SYNTAX_KIND_EndIfKeyword:
            return cs_factory_make_EndIfDirectiveTrivia(hash, keyword, end, parsed.active);
        case CS_SYNTAX_KIND_RegionKeyword:
            return cs_factory_make_RegionDirectiveTrivia(hash, keyword, end, parsed.active);
        default: return cs_factory_make_EndRegionDirectiveTrivia(hash, keyword, end, parsed.active);
    }
}

static void *dir_parse_define_or_undef_directive_truncate_identifier(void *token) {
    return cs_dir_truncate_identifier(((CsGreenNode *)token));
}

CsGreenNode *cs_dir_parse_define_or_undef_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword,
                                                    bool isActive, bool isFollowingToken) {
    CsDirectiveSymbol symbol = {0};
    cs_directive_parse_symbol(cs_dir_token_ops(), self, keyword, isFollowingToken,
                              dir_parse_define_or_undef_directive_truncate_identifier, &symbol);
    keyword = ((CsGreenNode *)symbol.prefix);
    CsGreenNode *name = ((CsGreenNode *)symbol.name);
    CsGreenNode *end = ((CsGreenNode *)symbol.end);
    if (keyword->kind == CS_SYNTAX_KIND_DefineKeyword) {
        return cs_factory_make_DefineDirectiveTrivia(hash, keyword, name, end, isActive);
    } else {
        return cs_factory_make_UndefDirectiveTrivia(hash, keyword, name, end, isActive);
    }
}

static int dir_parse_error_or_warning_directive_count(const void *list) {
    return cs_list_count((*(CsGreenNode *const *)list));
}

static const void *dir_parse_error_or_warning_directive_item(const void *list, int index) {
    return cs_list_at(*(CsGreenNode *const *)list, index);
}

static CsSyntaxKind dir_parse_error_or_warning_directive_kind(const void *node) {
    return ((CsSyntaxKind)((const CsGreenNode *)node)->kind);
}

static int dir_parse_error_or_warning_directive_append(void *buffer, const void *node) {
    const CsGreenNode *trivia = ((const CsGreenNode *)node);
    cs_buffer_write(buffer, trivia);
    return trivia->full_width;
}

CsGreenNode *cs_dir_parse_error_or_warning_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword,
                                                     bool isActive) {
    CsGreenNode *eod = cs_dir_parse_end_of_directive_with_optional_preprocessing_message(self);
    bool isError = keyword->kind == CS_SYNTAX_KIND_ErrorKeyword;
    if (isActive) {
        static const CsDirectiveMessageOps ops = {
            dir_parse_error_or_warning_directive_count,
            dir_parse_error_or_warning_directive_item,
            dir_parse_error_or_warning_directive_kind,
            dir_parse_error_or_warning_directive_append,
        };
        CsTextBuffer buffer = {0};
        CsGreenNode *trailing = keyword->trailing;
        CsGreenNode *leading = eod->leading;
        const int width = cs_directive_message(&ops, &trailing, &leading, &buffer);
        CsGreenText text = cs_buffer_text(buffer);
        const CsSyntaxKind kind = keyword->kind;
        const CsErrorCode error = ((CsErrorCode)cs_directive_message_error(kind));
        // The diagnostic is relative to the end token's start and can include keyword trivia.
        eod = cs_base_add_error_span(self, eod, -width, width, error,
                                     (CsErrorArgs){.items = {cs_base_arg_text(text)}, .len = 1});
        if (cs_directive_message_is_version(kind, (CsFactText){text.data, text.size})) {
            // Report the version this port follows and the selected Preview language version.
            eod = cs_base_add_error_span(
                self, eod, -width, width, CS_ERROR_ERR_CompilerAndLanguageVersion,
                (CsErrorArgs){.items = {CS_TEXT(u"5.6.0-2.26329.109 (35b593be)"), CS_TEXT(u"preview"), CS_TEXT(u"")},
                              .len = 3});
        }
    }
    if (isError) {
        return cs_factory_make_ErrorDirectiveTrivia(hash, keyword, eod, isActive);
    } else {
        return cs_factory_make_WarningDirectiveTrivia(hash, keyword, eod, isActive);
    }
}

static void *dir_token_ops_current(void *context) {
    return cs_base_current_token(((CsParser *)context));
}

static void *dir_token_ops_eat(void *context, CsSyntaxKind expected, unsigned int diagnostic, bool report) {
    CsParser *parser = ((CsParser *)context);
    if (expected == CS_SYNTAX_KIND_None) return cs_base_eat_token(parser);
    CsSyntaxKind kind = expected;
    if (diagnostic == 0) return cs_base_eat_token_report(parser, kind, report);
    return cs_base_eat_token_error(parser, kind, ((CsErrorCode)diagnostic), report);
}

static CsDirectiveToken dir_token_ops_read(const void *data) {
    const CsGreenNode *token = ((const CsGreenNode *)data);
    return (CsDirectiveToken){((CsSyntaxKind)token->kind),
                              ((token->flags & CS_GREEN_NOT_MISSING) == 0),
                              cs_green_trivia_width(token, false) > 0,
                              cs_green_trivia_width(token, true) > 0,
                              token->kind == CS_SYNTAX_KIND_NumericLiteralToken
                                  ? (token->value ? (int32_t)(uint32_t)token->value->bits : 0)
                                  : 0,
                              ((CsSyntaxKind)token->contextual_kind),
                              ((token->flags & CS_GREEN_DIAGNOSTICS) != 0),
                              {token->value_text.data, token->value_text.size}};
}

static void *dir_token_ops_error(void *context, void *node, unsigned int diagnostic) {
    return cs_base_add_error(((CsParser *)context), ((CsGreenNode *)node), ((CsErrorCode)diagnostic));
}

static void *dir_token_ops_position(void *open, void *line, void *comma, void *character, void *close) {
    return cs_factory_make_LineDirectivePosition(((CsGreenNode *)open), ((CsGreenNode *)line), ((CsGreenNode *)comma),
                                                 ((CsGreenNode *)character), ((CsGreenNode *)close));
}

static void *dir_token_ops_end(void *context, bool ignoreErrors, bool afterPragma, bool afterLineNumber) {
    return cs_dir_parse_end_of_directive(((CsParser *)context), ignoreErrors, afterPragma, afterLineNumber);
}

static void *dir_token_ops_eat_contextual(void *context, CsSyntaxKind expected) {
    return cs_base_eat_contextual_token(((CsParser *)context), expected);
}

const CsDirectiveTokenOps *cs_dir_token_ops(void) {
    static const CsDirectiveTokenOps ops = {
        dir_token_ops_current,  dir_token_ops_eat, dir_token_ops_read,           dir_token_ops_error,
        dir_token_ops_position, dir_token_ops_end, dir_token_ops_eat_contextual,
    };
    return &ops;
}

CsGreenNode *cs_dir_parse_line_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword, bool isActive) {
    CsDirectiveLine result = {0};
    const bool span = cs_directive_parse_line(cs_dir_token_ops(), self, keyword, isActive, &result);
    CsGreenNode *file = ((CsGreenNode *)result.file);
    CsGreenNode *end = ((CsGreenNode *)result.end);
    if (!span) {
        return cs_factory_make_LineDirectiveTrivia(hash, keyword, ((CsGreenNode *)result.line), file, end, isActive);
    }
    return cs_factory_make_LineSpanDirectiveTrivia(hash, keyword, ((CsGreenNode *)result.start),
                                                   ((CsGreenNode *)result.minus), ((CsGreenNode *)result.end_position),
                                                   ((CsGreenNode *)result.offset), file, end, isActive);
}

CsGreenNode *cs_dir_parse_script_file_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword,
                                                bool isActive) {
    CsDirectiveScriptFile result = {0};
    const bool load = cs_directive_parse_script_file(cs_dir_token_ops(), self, keyword, isActive, &result);
    CsGreenNode *file = ((CsGreenNode *)result.file);
    CsGreenNode *end = ((CsGreenNode *)result.end);
    keyword = ((CsGreenNode *)result.keyword);
    return load ? cs_factory_make_LoadDirectiveTrivia(hash, keyword, file, end, isActive)
                : cs_factory_make_ReferenceDirectiveTrivia(hash, keyword, file, end, isActive);
}

CsGreenNode *cs_dir_parse_nullable_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *token, bool isActive) {
    if (isActive) {
        token = cs_base_check_feature_availability(token, 0, false);
        // MessageID.IDS_FeatureNullableReferenceTypes
    }
    CsDirectiveNullable result = {0};
    cs_directive_parse_nullable(cs_dir_token_ops(), self, isActive, &result);
    return cs_factory_make_NullableDirectiveTrivia(hash, token, ((CsGreenNode *)result.setting),
                                                   ((CsGreenNode *)result.target), ((CsGreenNode *)result.end),
                                                   isActive);
}

static void dir_parse_pragma_directive_is_null(void *data, void *value, CsSyntaxKind kind) {
    CsSyntaxBuilder **list = ((CsSyntaxBuilder **)data);
    CsGreenNode *token = ((CsGreenNode *)value);
    if ((*list) == NULL) (*list) = cs_list_builder();
    if (kind == CS_SYNTAX_KIND_CommaToken) {
        cs_list_add((*list), token);
    } else if (kind == CS_SYNTAX_KIND_IdentifierToken) {
        cs_list_add((*list), cs_factory_make_IdentifierName(token));
    } else {
        cs_list_add((*list), cs_factory_make_LiteralExpression(CS_SYNTAX_KIND_NumericLiteralExpression, token));
    }
}

CsGreenNode *cs_dir_parse_pragma_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *pragma, bool isActive) {
    if (isActive) {
        pragma = cs_base_check_feature_availability(pragma, 0, false);
        // MessageID.IDS_FeaturePragma
    }
    CsSyntaxBuilder *ids = NULL;

    CsDirectivePragma result = {0};
    const bool checksum = cs_directive_parse_pragma(cs_dir_token_ops(), self, isActive,
                                                    dir_parse_pragma_directive_is_null, &ids, &result);
    CsGreenNode *keyword = ((CsGreenNode *)result.keyword);
    CsGreenNode *end = ((CsGreenNode *)result.end);
    if (checksum) {
        return cs_factory_make_PragmaChecksumDirectiveTrivia(hash, pragma, keyword, ((CsGreenNode *)result.file),
                                                             ((CsGreenNode *)result.guid),
                                                             ((CsGreenNode *)result.bytes), end, isActive);
    }
    return cs_factory_make_PragmaWarningDirectiveTrivia(hash, pragma, keyword, ((CsGreenNode *)result.style),
                                                        cs_list_build(ids), end, isActive);
}

CsGreenNode *cs_dir_parse_shebang_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *exclamation,
                                            bool isActive) {
    exclamation =
        ((CsGreenNode *)cs_directive_keyword_placement(cs_dir_token_ops(), self, exclamation, isActive, false, false));
    return cs_factory_make_ShebangDirectiveTrivia(
        hash, exclamation, cs_dir_parse_end_of_directive_with_optional_preprocessing_message(self), isActive);
}

CsGreenNode *cs_dir_parse_ignored_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *colon, bool isActive,
                                            bool isFollowingToken) {
    colon = ((CsGreenNode *)cs_directive_keyword_placement(cs_dir_token_ops(), self, colon, isActive, isFollowingToken,
                                                           self->_context.seen_any_if));
    CsGreenNode *content = NULL;
    CsGreenNode *endOfDirective = cs_lex_lex_end_of_directive_with_optional_content(self->lexer, &content);
    return cs_factory_make_IgnoredDirectiveTrivia(hash, colon, content, endOfDirective, isActive);
}

CsGreenNode *cs_dir_parse_end_of_directive_with_optional_preprocessing_message(CsParser *self) {
    return cs_lex_lex_end_of_directive_with_optional_preprocessing_message(self->lexer);
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *skippedTokens;
} DirParseEndOfDirectiveRecovery;

static CsSyntaxKind dir_parse_end_of_directive_current(void *context) {
    DirParseEndOfDirectiveRecovery *state = ((DirParseEndOfDirectiveRecovery *)context);
    return cs_base_current_token(state->parser)->kind;
}

static void dir_parse_end_of_directive_skip(void *context, unsigned int diagnostic) {
    DirParseEndOfDirectiveRecovery *state = ((DirParseEndOfDirectiveRecovery *)context);
    if (state->skippedTokens == NULL) state->skippedTokens = cs_list_builder();
    CsGreenNode *token = cs_node_diagnostics(cs_base_eat_token(state->parser), NULL, 0);
    if (diagnostic != 0) token = cs_base_add_error(state->parser, token, ((CsErrorCode)diagnostic));
    cs_list_add(state->skippedTokens, token);
}

static void *dir_parse_end_of_directive_finish(void *context, bool consumeEnd) {
    DirParseEndOfDirectiveRecovery *state = ((DirParseEndOfDirectiveRecovery *)context);
    CsGreenNode *end =
        consumeEnd ? cs_base_eat_token(state->parser) : cs_default_token(CS_SYNTAX_KIND_EndOfDirectiveToken);
    if ((state->skippedTokens != NULL)) {
        end = cs_green_replace_trivia(cs_syntax_current_arena(), end,
                                      cs_factory_make_SkippedTokensTrivia(cs_list_build(state->skippedTokens)), false);
    }
    return end;
}

CsGreenNode *cs_dir_parse_end_of_directive(CsParser *self, bool ignoreErrors, bool afterPragma, bool afterLineNumber) {
    DirParseEndOfDirectiveRecovery recovery = {self, NULL};
    static const CsDirectiveEndOps ops = {
        dir_parse_end_of_directive_current,
        dir_parse_end_of_directive_skip,
        dir_parse_end_of_directive_finish,
    };
    return ((CsGreenNode *)cs_directive_parse_end(&ops, &recovery, ignoreErrors, afterPragma, afterLineNumber));
}

static CsSyntaxKind dir_parse_expression_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static void *dir_parse_expression_eat(void *context, CsSyntaxKind expected) {
    CsParser *parser = ((CsParser *)context);
    return expected == CS_SYNTAX_KIND_None ? cs_base_eat_token(parser) : cs_base_eat_token_kind(parser, expected);
}

static void *dir_parse_expression_identifier(void *context, bool valid) {
    CsParser *parser = ((CsParser *)context);
    CsGreenNode *identifier =
        valid ? cs_dir_truncate_identifier(cs_base_eat_token(parser))
              : cs_base_eat_token_error(parser, CS_SYNTAX_KIND_IdentifierToken, CS_ERROR_ERR_InvalidPreprocExpr, true);
    return cs_factory_make_IdentifierName(identifier);
}

static void *dir_parse_expression_make(CsSyntaxKind rawKind, void *first, void *second, void *third) {
    const CsSyntaxKind kind = rawKind;
    CsGreenNode *a = ((CsGreenNode *)first);
    CsGreenNode *b = ((CsGreenNode *)second);
    CsGreenNode *c = ((CsGreenNode *)third);
    switch (kind) {
        case CS_SYNTAX_KIND_LogicalNotExpression: return cs_factory_make_PrefixUnaryExpression(kind, a, b);
        case CS_SYNTAX_KIND_ParenthesizedExpression: return cs_factory_make_ParenthesizedExpression(a, b, c);
        case CS_SYNTAX_KIND_TrueLiteralExpression:
        case CS_SYNTAX_KIND_FalseLiteralExpression: return cs_factory_make_LiteralExpression(kind, a);
        default: return cs_factory_make_BinaryExpression(kind, a, b, c);
    }
}

CsGreenNode *cs_dir_parse_expression(CsParser *self) {
    static const CsDirectiveParseOps ops = {
        dir_parse_expression_current,
        dir_parse_expression_eat,
        dir_parse_expression_identifier,
        dir_parse_expression_make,
    };
    return ((CsGreenNode *)cs_directive_parse_expression(&ops, self));
}

CsGreenNode *cs_dir_truncate_identifier(CsGreenNode *identifier) {
    const size_t limit = cs_directive_identifier_limit();
    if (cs_node_width(identifier) > ((int)limit)) {
        CsGreenNode *leading = identifier->leading;
        CsGreenNode *trailing = identifier->trailing;
        CsGreenText text = identifier->text;
        CsGreenText identifierPart = cs_text_slice(text, 0, limit);
        identifier = cs_identifier_token(CS_SYNTAX_KIND_IdentifierToken, leading, text, identifierPart, trailing);
    }
    return identifier;
}

static CsSyntaxKind dir_evaluate_bool_kind(const void *data) {
    return ((CsSyntaxKind)((const CsGreenNode *)data)->kind);
}

static const void *dir_evaluate_bool_field(const void *data, CsDirectiveExprField role) {
    static const CsSyntaxField fields[] = {CS_FIELD_Expression, CS_FIELD_Left, CS_FIELD_Right, CS_FIELD_Operand,
                                           CS_FIELD_Token};
    return cs_node_field(((const CsGreenNode *)data), fields[role]);
}

static CsFactText dir_evaluate_bool_identifier(const void *data) {
    const CsGreenNode *token = cs_node_field(((const CsGreenNode *)data), CS_FIELD_Identifier);
    const CsGreenText text = token ? token->value_text : (CsGreenText){0};
    return (CsFactText){text.data, text.size};
}

static bool dir_evaluate_bool_defined(const void *data, CsFactText name) {
    CsDirectiveState context = (*((const CsDirectiveState *)data));
    return cs_directive_is_defined(context, name) == CS_DIRECTIVE_DEFINED;
}

bool cs_dir_evaluate_bool(CsParser *self, CsGreenNode *expr) {
    static const CsDirectiveExprOps ops = {
        dir_evaluate_bool_kind,
        dir_evaluate_bool_field,
        dir_evaluate_bool_identifier,
        dir_evaluate_bool_defined,
    };
    return cs_directive_eval(&ops, &self->_context, expr);
}
