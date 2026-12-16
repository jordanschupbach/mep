#ifndef MEP_CSHARP_PARSER_INTERNAL_H
#define MEP_CSHARP_PARSER_INTERNAL_H

// Lexer and parser state for Roslyn's C# grammar (MIT, .NET Foundation
// and Contributors). See csharp_syntax.h for the source revision.
// All parsers share token buffering and reset logic. Only documentation
// comments switch lexer modes and re-lex lookahead.
#include "csharp_syntax.h"
#include "csharp_pattern_grammar.h"
#include "csharp_parser_cursor.h"
#include "csharp_lexer_cursor.h"
#include "csharp_doc_grammar.h"
#include "csharp_directive_state.h"
#include "csharp_parser_directives.h"
#include "csharp_member_grammar.h"
#include "csharp_variable_grammar.h"
#include "csharp_statement_grammar.h"
#include "csharp_interpolation_grammar.h"
#include "base/array.h"
#include <string.h>
#include <stdlib.h>
#include <stdalign.h>

typedef uint32_t CsLexerMode;
enum {
    CS_LEXER_MODE_None = 0,
    CS_LEXER_MODE_Syntax = 1,
    CS_LEXER_MODE_DebuggerSyntax = 2,
    CS_LEXER_MODE_Directive = 4,
    CS_LEXER_MODE_XmlDocComment = 8,
    CS_LEXER_MODE_XmlElementTag = 16,
    CS_LEXER_MODE_XmlAttributeTextQuote = 32,
    CS_LEXER_MODE_XmlAttributeTextDoubleQuote = 64,
    CS_LEXER_MODE_XmlCrefQuote = 128,
    CS_LEXER_MODE_XmlCrefDoubleQuote = 256,
    CS_LEXER_MODE_XmlNameQuote = 512,
    CS_LEXER_MODE_XmlNameDoubleQuote = 1024,
    CS_LEXER_MODE_XmlCDataSectionText = 2048,
    CS_LEXER_MODE_XmlCommentText = 4096,
    CS_LEXER_MODE_XmlProcessingInstructionText = 8192,
    CS_LEXER_MODE_XmlCharacter = 16384,
    CS_LEXER_MODE_MaskLexMode = 65535,
    CS_LEXER_MODE_XmlDocCommentLocationStart = 0,
    CS_LEXER_MODE_XmlDocCommentLocationInterior = 65536,
    CS_LEXER_MODE_XmlDocCommentLocationExterior = 131072,
    CS_LEXER_MODE_XmlDocCommentLocationEnd = 262144,
    CS_LEXER_MODE_MaskXmlDocCommentLocation = 983040,
    CS_LEXER_MODE_XmlDocCommentStyleSingleLine = 0,
    CS_LEXER_MODE_XmlDocCommentStyleDelimited = 1048576,
    CS_LEXER_MODE_MaskXmlDocCommentStyle = 3145728,
};
typedef uint32_t CsXmlDocCommentLocation;
enum {
    CS_XML_DOC_COMMENT_LOCATION_Start = 0,
    CS_XML_DOC_COMMENT_LOCATION_Interior = 1,
    CS_XML_DOC_COMMENT_LOCATION_Exterior = 2,
    CS_XML_DOC_COMMENT_LOCATION_End = 4,
};
typedef uint32_t CsXmlDocCommentStyle;
enum {
    CS_XML_DOC_COMMENT_STYLE_SingleLine = 0,
    CS_XML_DOC_COMMENT_STYLE_Delimited = 1,
};
typedef uint32_t CsDefineState;
enum {
    CS_DEFINE_STATE_Defined = 0,
    CS_DEFINE_STATE_Undefined = 1,
    CS_DEFINE_STATE_Unspecified = 2,
};
typedef uint32_t CsSpecialType;
enum {
    CS_SPECIAL_TYPE_None = 0,
    CS_SPECIAL_TYPE_System_Int32 = 1,
    CS_SPECIAL_TYPE_System_UInt32 = 2,
    CS_SPECIAL_TYPE_System_Int64 = 3,
    CS_SPECIAL_TYPE_System_UInt64 = 4,
    CS_SPECIAL_TYPE_System_Single = 5,
    CS_SPECIAL_TYPE_System_Double = 6,
    CS_SPECIAL_TYPE_System_Decimal = 7,
};
typedef uint32_t CsInterpolatedStringKind;
enum {
    CS_INTERPOLATED_STRING_KIND_Normal = 0,
    CS_INTERPOLATED_STRING_KIND_Verbatim = 1,
    CS_INTERPOLATED_STRING_KIND_SingleLineRaw = 2,
    CS_INTERPOLATED_STRING_KIND_MultiLineRaw = 3,
};
typedef uint32_t CsDeclarationModifiers;
enum {
    CS_DECLARATION_MODIFIERS_None = 0,
    CS_DECLARATION_MODIFIERS_Abstract = 1,
    CS_DECLARATION_MODIFIERS_Sealed = 2,
    CS_DECLARATION_MODIFIERS_Static = 4,
    CS_DECLARATION_MODIFIERS_New = 8,
    CS_DECLARATION_MODIFIERS_Public = 16,
    CS_DECLARATION_MODIFIERS_Protected = 32,
    CS_DECLARATION_MODIFIERS_Internal = 64,
    CS_DECLARATION_MODIFIERS_ProtectedInternal = 128,
    CS_DECLARATION_MODIFIERS_Private = 256,
    CS_DECLARATION_MODIFIERS_PrivateProtected = 512,
    CS_DECLARATION_MODIFIERS_ReadOnly = 1024,
    CS_DECLARATION_MODIFIERS_Const = 2048,
    CS_DECLARATION_MODIFIERS_Volatile = 4096,
    CS_DECLARATION_MODIFIERS_Extern = 8192,
    CS_DECLARATION_MODIFIERS_Partial = 16384,
    CS_DECLARATION_MODIFIERS_Unsafe = 32768,
    CS_DECLARATION_MODIFIERS_Fixed = 65536,
    CS_DECLARATION_MODIFIERS_Virtual = 131072,
    CS_DECLARATION_MODIFIERS_Override = 262144,
    CS_DECLARATION_MODIFIERS_Indexer = 524288,
    CS_DECLARATION_MODIFIERS_Async = 1048576,
    CS_DECLARATION_MODIFIERS_Ref = 2097152,
    CS_DECLARATION_MODIFIERS_Required = 4194304,
    CS_DECLARATION_MODIFIERS_Scoped = 8388608,
    CS_DECLARATION_MODIFIERS_File = 16777216,
    CS_DECLARATION_MODIFIERS_All = 33554431,
    CS_DECLARATION_MODIFIERS_Unset = 33554432,
    CS_DECLARATION_MODIFIERS_AccessibilityMask = 1008,
};
typedef uint32_t CsTerminatorState;
enum {
    CS_TERMINATOR_STATE_EndOfFile = 0,
    CS_TERMINATOR_STATE_IsNamespaceMemberStartOrStop = 1,
    CS_TERMINATOR_STATE_IsAttributeDeclarationTerminator = 2,
    CS_TERMINATOR_STATE_IsPossibleAggregateClauseStartOrStop = 4,
    CS_TERMINATOR_STATE_IsPossibleMemberStartOrStop = 8,
    CS_TERMINATOR_STATE_IsEndOfReturnType = 16,
    CS_TERMINATOR_STATE_IsEndOfParameterList = 32,
    CS_TERMINATOR_STATE_IsEndOfFieldDeclaration = 64,
    CS_TERMINATOR_STATE_IsPossibleEndOfVariableDeclaration = 128,
    CS_TERMINATOR_STATE_IsEndOfTypeArgumentList = 256,
    CS_TERMINATOR_STATE_IsPossibleStatementStartOrStop = 512,
    CS_TERMINATOR_STATE_IsEndOfFixedStatement = 1024,
    CS_TERMINATOR_STATE_IsEndOfTryBlock = 2048,
    CS_TERMINATOR_STATE_IsEndOfCatchClause = 4096,
    CS_TERMINATOR_STATE_IsEndOfFilterClause = 8192,
    CS_TERMINATOR_STATE_IsEndOfCatchBlock = 16384,
    CS_TERMINATOR_STATE_IsEndOfDoWhileExpression = 32768,
    CS_TERMINATOR_STATE_IsEndOfForStatementArgument = 65536,
    CS_TERMINATOR_STATE_IsEndOfDeclarationClause = 131072,
    CS_TERMINATOR_STATE_IsEndOfArgumentList = 262144,
    CS_TERMINATOR_STATE_IsSwitchSectionStart = 524288,
    CS_TERMINATOR_STATE_IsEndOfTypeParameterList = 1048576,
    CS_TERMINATOR_STATE_IsEndOfMethodSignature = 2097152,
    CS_TERMINATOR_STATE_IsEndOfNameInExplicitInterface = 4194304,
    CS_TERMINATOR_STATE_IsEndOfFunctionPointerParameterList = 8388608,
    CS_TERMINATOR_STATE_IsEndOfFunctionPointerParameterListErrored = 16777216,
    CS_TERMINATOR_STATE_IsEndOfFunctionPointerCallingConvention = 33554432,
    CS_TERMINATOR_STATE_IsEndOfTypeSignature = 67108864,
    CS_TERMINATOR_STATE_IsExpressionOrPatternInCaseLabelOfSwitchStatement = 134217728,
    CS_TERMINATOR_STATE_IsPatternInSwitchExpressionArm = 268435456,
};
typedef uint32_t CsAccessorDeclaringKind;
enum {
    CS_ACCESSOR_DECLARING_KIND_Property = 0,
    CS_ACCESSOR_DECLARING_KIND_Indexer = 1,
    CS_ACCESSOR_DECLARING_KIND_Event = 2,
};
typedef uint32_t CsPostSkipAction;
enum {
    CS_POST_SKIP_ACTION_Continue = 0,
    CS_POST_SKIP_ACTION_Abort = 1,
};
typedef uint32_t CsVariableFlags;
enum {
    CS_VARIABLE_FLAGS_None = 0,
    CS_VARIABLE_FLAGS_Fixed = 1,
    CS_VARIABLE_FLAGS_Const = 2,
    CS_VARIABLE_FLAGS_LocalOrField = 4,
    CS_VARIABLE_FLAGS_ForStatement = 8,
};
typedef uint32_t CsNameOptions;
enum {
    CS_NAME_OPTIONS_None = 0,
    CS_NAME_OPTIONS_InExpression = 1,
    CS_NAME_OPTIONS_InTypeList = 2,
    CS_NAME_OPTIONS_PossiblePattern = 4,
    CS_NAME_OPTIONS_AfterIs = 8,
    CS_NAME_OPTIONS_DefinitePattern = 16,
    CS_NAME_OPTIONS_AfterOut = 32,
    CS_NAME_OPTIONS_AfterTupleComma = 64,
    CS_NAME_OPTIONS_FirstElementOfPossibleTupleLiteral = 128,
};
typedef uint32_t CsScanTypeArgumentListKind;
enum {
    CS_SCAN_TYPE_ARGUMENT_LIST_KIND_NotTypeArgumentList = 0,
    CS_SCAN_TYPE_ARGUMENT_LIST_KIND_PossibleTypeArgumentList = 1,
    CS_SCAN_TYPE_ARGUMENT_LIST_KIND_DefiniteTypeArgumentList = 2,
};
typedef uint32_t CsScanTypeFlags;
enum {
    CS_SCAN_TYPE_FLAGS_NotType = 0,
    CS_SCAN_TYPE_FLAGS_MustBeType = 1,
    CS_SCAN_TYPE_FLAGS_GenericTypeOrMethod = 2,
    CS_SCAN_TYPE_FLAGS_GenericTypeOrExpression = 3,
    CS_SCAN_TYPE_FLAGS_NonGenericTypeOrExpression = 4,
    CS_SCAN_TYPE_FLAGS_AliasQualifiedName = 5,
    CS_SCAN_TYPE_FLAGS_NullableType = 6,
    CS_SCAN_TYPE_FLAGS_PointerOrMultiplication = 7,
    CS_SCAN_TYPE_FLAGS_TupleType = 8,
};
typedef uint32_t CsParseTypeMode;
enum {
    CS_PARSE_TYPE_MODE_Normal = 0,
    CS_PARSE_TYPE_MODE_Parameter = 1,
    CS_PARSE_TYPE_MODE_AfterIs = 2,
    CS_PARSE_TYPE_MODE_DefinitePattern = 3,
    CS_PARSE_TYPE_MODE_AfterOut = 4,
    CS_PARSE_TYPE_MODE_AfterRef = 5,
    CS_PARSE_TYPE_MODE_AfterTupleComma = 6,
    CS_PARSE_TYPE_MODE_AsExpression = 7,
    CS_PARSE_TYPE_MODE_NewExpression = 8,
    CS_PARSE_TYPE_MODE_FirstElementOfPossibleTupleLiteral = 9,
};
typedef uint32_t CsPrecedence;
enum {
    CS_PRECEDENCE_Expression = 0,
    CS_PRECEDENCE_Assignment = 0,
    CS_PRECEDENCE_Lambda = 0,
    CS_PRECEDENCE_Conditional = 1,
    CS_PRECEDENCE_Coalescing = 2,
    CS_PRECEDENCE_ConditionalOr = 3,
    CS_PRECEDENCE_ConditionalAnd = 4,
    CS_PRECEDENCE_LogicalOr = 5,
    CS_PRECEDENCE_LogicalXor = 6,
    CS_PRECEDENCE_LogicalAnd = 7,
    CS_PRECEDENCE_Equality = 8,
    CS_PRECEDENCE_Relational = 9,
    CS_PRECEDENCE_Shift = 10,
    CS_PRECEDENCE_Additive = 11,
    CS_PRECEDENCE_Multiplicative = 12,
    CS_PRECEDENCE_Switch = 13,
    CS_PRECEDENCE_Range = 14,
    CS_PRECEDENCE_Unary = 15,
    CS_PRECEDENCE_Cast = 16,
    CS_PRECEDENCE_PointerIndirection = 17,
    CS_PRECEDENCE_AddressOf = 18,
    CS_PRECEDENCE_Primary = 19,
};
typedef uint32_t CsXmlParseErrorCode;
enum {
    CS_XML_PARSE_ERROR_CODE_XML_RefUndefinedEntity_1 = 0,
    CS_XML_PARSE_ERROR_CODE_XML_InvalidCharEntity = 1,
    CS_XML_PARSE_ERROR_CODE_XML_InvalidUnicodeChar = 2,
    CS_XML_PARSE_ERROR_CODE_XML_InvalidWhitespace = 3,
    CS_XML_PARSE_ERROR_CODE_XML_MissingEqualsAttribute = 4,
    CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNoStartQuote = 5,
    CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNoEndQuote = 6,
    CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNonAsciiQuote = 7,
    CS_XML_PARSE_ERROR_CODE_XML_LessThanInAttributeValue = 8,
    CS_XML_PARSE_ERROR_CODE_XML_IncorrectComment = 9,
    CS_XML_PARSE_ERROR_CODE_XML_ElementTypeMatch = 10,
    CS_XML_PARSE_ERROR_CODE_XML_DuplicateAttribute = 11,
    CS_XML_PARSE_ERROR_CODE_XML_WhitespaceMissing = 12,
    CS_XML_PARSE_ERROR_CODE_XML_EndTagNotExpected = 13,
    CS_XML_PARSE_ERROR_CODE_XML_CDataEndTagNotAllowed = 14,
    CS_XML_PARSE_ERROR_CODE_XML_ExpectedIdentifier = 15,
    CS_XML_PARSE_ERROR_CODE_XML_ExpectedEndOfTag = 16,
    CS_XML_PARSE_ERROR_CODE_XML_InvalidToken = 17,
    CS_XML_PARSE_ERROR_CODE_XML_ExpectedEndOfXml = 18,
    CS_XML_PARSE_ERROR_CODE_XML_EndTagExpected = 19,
};
typedef uint32_t CsSkipResult;
enum {
    CS_SKIP_RESULT_Continue = 0,
    CS_SKIP_RESULT_Abort = 1,
};
typedef struct CsParser CsParser;
typedef struct CsLexer CsLexer;
typedef struct {
    int start, end;
} CsTextRange;
typedef struct {
    int first, second;
} CsSpanPair;
typedef struct {
    CsSyntaxKind first, second;
} CsKindPair;
typedef struct {
    CsGreenText items[4];
    size_t len;
} CsErrorArgs;
typedef struct {
    CsTextRange OpenBraceRange, ColonRange, CloseBraceRange;
} CsInterpolation;
typedef ARRAY(CsInterpolation) CsInterpolations;
typedef ARRAY(CsGreenNode *) CsNodes;
typedef ARRAY(CsGreenDiagnostic) CsErrors;
typedef struct {
    CsSyntaxKind Kind, ContextualKind;
    CsGreenText Text_;
    bool HasText;
    CsSpecialType ValueKind;
    bool RequiresTextForXmlEntity, HasIdentifierEscapeSequence;
    CsGreenText StringValue;
    bool HasStringValue;
    char16_t CharValue;
    int32_t IntValue;
    uint32_t UintValue;
    int64_t LongValue;
    uint64_t UlongValue;
    float FloatValue;
    double DoubleValue, DecimalValue;
    bool IsVerbatim;
} CsTokenInfo;
typedef struct {
    CsGreenDiagnostic Error;
    CsLexer *_lexer;
    bool _isInterpolatedString;
} CsStringScanner;
typedef struct {
    CsSyntaxBuilder *Externs, *Usings, *Attributes, *Members;
} CsNamespaceBodyBuilder;
typedef struct {
    int ResetCount;
    CsLexerMode Mode;
    int Position;
    CsGreenNode *PrevTokenTrailingTrivia;
} CsBaseResetPoint;
typedef struct {
    CsBaseResetPoint BaseResetPoint;
    CsTerminatorState TerminatorState_;
    bool IsInAsync, IsInQuery, IsInFieldKeywordContext;
} CsResetPoint;
typedef struct {
    CsParser *parser;
    CsResetPoint point;
    bool saved;
} CsInterfaceCheckpoint;
typedef struct {
    CsParser *parser;
    bool reset;
    CsResetPoint point;
} CsDisposableResetPoint;
typedef struct {
    bool IsInAsync, ForceConditionalAccessExpression, IsInQuery, IsInFieldKeywordContext;
} CsSyntaxFactoryContext;
typedef struct {
    CsParser *parser;
    CsSyntaxFactoryContext saved;
} CsParserSyntaxContextResetter;

typedef struct {
    int NewPosition;
    CsDirectiveState NewDirectives;
    CsLexerMode NewLexerDrivenMode;
} CsBlenderState;
typedef struct {
    CsGreenNode *Token;
    int NewPosition;
    CsDirectiveState NewDirectives;
    CsLexerMode NewLexerDrivenMode;
} CsBlendedToken;
typedef ARRAY(CsBlendedToken) CsBlendedTokens;
typedef struct {
    char16_t *data;
    size_t size, capacity;
} CsTextBuffer;
struct CsLexer {
    CsLexerCursor TextWindow;
    int LexemeStartPosition;
    CsErrors _errors;
    CsLexerMode _mode;
    CsTextBuffer _builder, _identBuffer;
    CsGreenText _decimalValueText;
    CsDirectiveState _directives;
    bool _allowPreprocessorDirectives, _interpolationFollowedByColon;
    int _badTokenCount;
    CsParser *_xmlParser, *_directiveParser;
    CsGreenNode *xml_tokens[CS_DOC_KNOWN_TOKEN_COUNT];
    CsSyntaxBuilder *_leadingTriviaCache, *_trailingTriviaCache, *_directiveTriviaCache;
};
struct CsParser {
    CsLexer *lexer;
    bool _allowModeReset;
    CsLexerMode _mode;
    CsGreenNode *_currentToken;
    CsNodes _lexedTokens;
    CsBlendedTokens _blendedTokens;
    CsBlenderState _firstBlender;
    CsGreenNode *_prevTokenTrailingTrivia;
    CsParserCursor _cursor;
    CsSyntaxBuilderPool _pool;
    int _recursionDepth;
    CsTerminatorState _termState;
    CsSyntaxFactoryContext _syntaxFactoryContext;
    CsDirectiveState _context;
    bool _isDelimited;
    ARRAY(CsGreenText) _attributesSeen;
    bool stack_exhausted;
    int stack_error_position;
};
typedef bool (*CsParserPredicate)(CsParser *);
typedef bool (*CsKindPredicate)(CsParser *, CsSyntaxKind);
typedef bool (*CsIsPossibleElementFn)(CsParser *);
typedef bool (*CsImmediatelyAbortFn)(CsGreenNode *);
typedef CsGreenNode *(*CsParseElementFn)(CsParser *);
typedef CsPostSkipAction (*CsSkipBadTokensFn)(CsParser *, CsGreenNode **, CsSyntaxBuilder *, CsSyntaxKind,
                                              CsSyntaxKind);
CsNamespaceBodyBuilder cs_namespace_new(CsSyntaxBuilderPool *pool);
void cs_namespace_free(CsNamespaceBodyBuilder body, CsSyntaxBuilderPool *pool);
CsDisposableResetPoint cs_checkpoint(CsParser *p, bool reset);
void cs_checkpoint_reset(CsDisposableResetPoint *point);
void cs_checkpoint_free(CsDisposableResetPoint *point);
CsParserSyntaxContextResetter cs_context_save(CsParser *p, int async, int query, int field, int force);
void cs_context_restore(CsParserSyntaxContextResetter *state);
bool cs_check_depth(CsParser *p);
CsGreenNode *cs_lang_parse_with_stack_guard(CsParser *p, CsParseElementFn parse, CsParseElementFn empty);
static inline CsGreenNode *cs_missing_token(CsSyntaxKind kind) {
    return cs_node_require(cs_green_missing_token(cs_syntax_current_arena(), kind, NULL, NULL));
}
static inline CsGreenNode *cs_default_token(CsSyntaxKind kind) {
    return cs_node_require(cs_green_default_token(cs_syntax_current_arena(), kind, NULL, NULL));
}
static inline CsGreenText cs_window_text(const CsLexerCursor *w) {
    return (CsGreenText){w->text, (size_t)w->length};
}
void cs_lexer_init(CsLexer *lexer, CsGreenText text, bool allow_directives, bool followed_by_colon);
void cs_lexer_dispose(CsLexer *lexer);
void cs_parser_init(CsParser *parser, CsLexer *lexer, CsLexerMode mode, bool reset_mode);
void cs_parser_dispose(CsParser *parser);
static inline CsGreenNode *cs_literal_token(CsGreenNode *l, CsGreenText text, CsSyntaxKind k, CsGreenText value,
                                            CsGreenNode *r) {
    return cs_node_require(cs_green_value_token(cs_syntax_current_arena(), k, text, value, NULL, l, r));
}
static inline CsGreenNode *cs_text_token(CsGreenNode *l, CsSyntaxKind k, CsGreenText text, CsGreenText value,
                                         CsGreenNode *r) {
    return cs_node_require(cs_green_text_token(cs_syntax_current_arena(), k, text, value, l, r));
}
static inline CsGreenNode *cs_identifier_token(CsSyntaxKind k, CsGreenNode *l, CsGreenText text, CsGreenText value,
                                               CsGreenNode *r) {
    return cs_node_require(cs_green_identifier(cs_syntax_current_arena(), k, text, value, l, r));
}
void cs_buffer_append(CsTextBuffer *b, CsGreenText text);
void cs_buffer_write(CsTextBuffer *b, const CsGreenNode *node);
CsGreenText cs_node_string(const CsGreenNode *node, bool full);
CsGreenNode *cs_list_concat(CsGreenNode *a, CsGreenNode *b);
void cs_apply_directives(CsLexer *lexer, const CsGreenNode *node);
static inline CsGreenText cs_buffer_text(CsTextBuffer b) {
    return (CsGreenText){b.data, b.size};
}
static inline void cs_buffer_push(CsTextBuffer *b, char16_t ch) {
    cs_buffer_append(b, (CsGreenText){&ch, 1});
}
static inline CsGreenNode *cs_trivia(CsSyntaxKind k, CsGreenText text) {
    return cs_node_require(cs_green_make_trivia(cs_syntax_current_arena(), k, text));
}
CsGreenText cs_xml_error_name(CsXmlParseErrorCode code);
CsGreenText cs_diagnostic_message(CsGreenDiagnostic error);
static inline CsGreenText cs_char_text(char16_t ch) {
    return cs_text_copy((CsGreenText){&ch, 1});
}

// LanguageParser
CsGreenNode *cs_lang_parse_compilation_unit(CsParser *self);
bool cs_lang_is_some_word(CsSyntaxKind kind);
bool cs_lang_is_terminator(CsParser *self);
CsGreenNode *cs_lang_parse_compilation_unit_core(CsParser *self);
CsGreenNode *cs_lang_create_for_global_failure(CsParser *self, int position, CsGreenNode *node);
CsGreenNode *cs_lang_parse_namespace_declaration(CsParser *self, CsGreenNode *attributeLists,
                                                 CsSyntaxBuilder *modifiers);
CsGreenNode *cs_lang_parse_namespace_declaration_core(CsParser *self, CsGreenNode *attributeLists,
                                                      CsSyntaxBuilder *modifiers);
bool cs_lang_is_type_modifier_or_type_keyword(CsSyntaxKind kind);
void cs_lang_add_skipped_namespace_text(CsParser *self, CsGreenNode **openBraceOrSemicolon,
                                        CsNamespaceBodyBuilder *body, CsSyntaxBuilder **initialBadNodes,
                                        CsGreenNode *skippedSyntax);
void cs_lang_parse_namespace_body(CsParser *self, CsGreenNode **openBraceOrSemicolon, CsNamespaceBodyBuilder *body,
                                  CsSyntaxBuilder **initialBadNodes, CsSyntaxKind parentKind);
void cs_lang_parse_namespace_body_worker(CsParser *self, CsGreenNode **openBraceOrSemicolon,
                                         CsNamespaceBodyBuilder *body, CsSyntaxBuilder **initialBadNodes,
                                         CsSyntaxKind parentKind,
                                         bool *sawMemberDeclarationOnlyValidWithinTypeDeclaration);
void cs_lang_add_incomplete_members(CsSyntaxBuilder **incompleteMembers, CsNamespaceBodyBuilder *body);
void cs_lang_reduce_incomplete_members(CsParser *self, CsSyntaxBuilder **incompleteMembers,
                                       CsGreenNode **openBraceOrSemicolon, CsNamespaceBodyBuilder *body,
                                       CsSyntaxBuilder **initialBadNodes);
bool cs_lang_is_possible_namespace_member_declaration(CsParser *self);
bool cs_lang_is_namespace_member_start_or_stop(CsParser *self);
CsGreenNode *cs_lang_parse_namespace_container(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                               bool compilationUnit);
const CsUsingParserOps *cs_lang_using_parser_ops(void);
CsGreenNode *cs_lang_parse_name_equals(CsParser *self);
CsGreenNode *cs_lang_parse_using_directive(CsParser *self);
bool cs_lang_is_possible_global_attribute_declaration(CsParser *self);
const CsAttributeParserOps *cs_lang_attribute_parser_ops(void);
bool cs_lang_is_possible_attribute_declaration(CsParser *self);
CsGreenNode *cs_lang_parse_attribute_declarations(CsParser *self, bool inExpressionContext);
bool cs_lang_is_attribute_declaration_terminator(CsParser *self);
CsGreenNode *cs_lang_try_parse_attribute_declaration(CsParser *self, bool inExpressionContext);
bool cs_lang_is_possible_attribute(CsParser *self);
CsGreenNode *cs_lang_parse_attribute(CsParser *self);
bool cs_lang_is_possible_attribute_argument(CsParser *self);
CsGreenNode *cs_lang_parse_attribute_argument(CsParser *self);
CsDeclarationModifiers cs_lang_get_modifier_excluding_scoped(CsGreenNode *token);
CsDeclarationModifiers cs_lang_get_modifier_excluding_scoped_kind(CsSyntaxKind kind, CsSyntaxKind contextualKind);
void cs_lang_parse_modifiers(CsParser *self, CsSyntaxBuilder *tokens, bool forAccessors, bool forTopLevelStatements,
                             bool *isPossibleTypeDeclaration);
bool cs_lang_should_contextual_keyword_be_treated_as_modifier(CsParser *self, bool parsingStatementNotDeclaration);
const CsModifierParserOps *cs_lang_modifier_parser_ops(void);
bool cs_lang_is_partial_type(CsParser *self);
bool cs_lang_is_partial_member(CsParser *self);
bool cs_lang_is_possible_member_name(CsParser *self);
CsGreenNode *cs_lang_parse_type_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers);
CsGreenNode *cs_lang_parse_main_type_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers);
const CsTypeBodyOps *cs_lang_type_body_ops(void);
void cs_lang_skip_bad_member_list_tokens(CsParser *self, CsGreenNode **previousNode);
bool cs_lang_is_possible_member_start_or_stop(CsParser *self);
bool cs_lang_is_possible_aggregate_clause_start_or_stop(CsParser *self);
const CsConstraintParserOps *cs_lang_constraint_parser_ops(void);
CsGreenNode *cs_lang_parse_base_list(CsParser *self);
bool cs_lang_is_current_token_where_of_constraint_clause(CsParser *self);
void cs_lang_parse_type_parameter_constraint_clauses(CsParser *self, CsSyntaxBuilder *list);
bool cs_lang_is_possible_type_parameter_constraint(CsParser *self);
bool cs_lang_is_possible_member_start(CsParser *self);
bool cs_lang_can_start_member(CsSyntaxKind kind);
bool cs_lang_is_type_declaration_start(CsParser *self);
CsGreenNode *cs_lang_parse_member_declaration(CsParser *self);
CsGreenNode *cs_lang_parse_member_declaration_or_statement(CsParser *self, CsSyntaxKind parentKind);
CsGreenNode *cs_lang_parse_member_declaration_or_statement_core(CsParser *self, CsSyntaxKind parentKind);
const CsIncompleteMemberOps *cs_lang_incomplete_member_ops(void);
bool cs_lang_is_misplaced_modifier(CsParser *self, CsSyntaxBuilder *modifiers, CsGreenNode *attributes,
                                   CsGreenNode *type, CsGreenNode **result);
bool cs_lang_is_none_or_incomplete_member(CsParser *self, CsSyntaxKind parentKind, CsGreenNode *attributes,
                                          CsSyntaxBuilder *modifiers, CsGreenNode *type,
                                          CsGreenNode *explicitInterfaceOpt, CsGreenNode *identifierOrThisOpt,
                                          CsGreenNode *typeParameterListOpt, CsGreenNode **result);
bool cs_lang_reconsidered_type_as_async_modifier(CsParser *self, CsSyntaxBuilder **modifiers, CsGreenNode **type,
                                                 CsResetPoint *afterTypeResetPoint, CsGreenNode **explicitInterfaceOpt,
                                                 CsGreenNode **identifierOrThisOpt, CsGreenNode **typeParameterListOpt);
bool cs_lang_try_parse_indexer_or_property_declaration(CsParser *self, CsGreenNode *attributes,
                                                       CsSyntaxBuilder *modifiers, CsGreenNode *type,
                                                       CsGreenNode *explicitInterfaceOpt,
                                                       CsGreenNode *identifierOrThisOpt,
                                                       CsGreenNode *typeParameterListOpt, CsGreenNode **result);
bool cs_lang_is_start_of_property_body(CsParser *self, int index);
CsGreenNode *cs_lang_parse_member_declaration_in_type(CsParser *self, CsSyntaxKind parentKind);
CsGreenNode *cs_lang_parse_member_declaration_core(CsParser *self, CsSyntaxKind parentKind);
bool cs_lang_is_extension_container_start(CsParser *self);
bool cs_lang_is_field_declaration(CsParser *self, bool isEvent, bool isGlobalScriptLevel);
bool cs_lang_is_operator_keyword(CsParser *self);
bool cs_lang_is_complete(CsGreenNode *node);
CsGreenNode *cs_lang_parse_constructor_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers);
const CsMemberBodyOps *cs_lang_member_body_ops(void);
CsGreenNode *cs_lang_parse_constructor_initializer(CsParser *self);
CsGreenNode *cs_lang_parse_destructor_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers);
void cs_lang_parse_block_and_expression_bodies_with_semicolon(CsParser *self, CsGreenNode **blockBody,
                                                              CsGreenNode **expressionBody, CsGreenNode **semicolon,
                                                              bool parseSemicolonAfterBlock);
bool cs_lang_is_end_of_type_parameter_list(CsParser *self);
bool cs_lang_is_end_of_method_signature(CsParser *self);
bool cs_lang_is_end_of_type_signature(CsParser *self);
bool cs_lang_is_end_of_name_in_explicit_interface(CsParser *self);
bool cs_lang_is_end_of_function_pointer_parameter_list(CsParser *self, bool errored);
bool cs_lang_is_end_of_function_pointer_calling_convention(CsParser *self);
CsGreenNode *cs_lang_parse_method_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                              CsGreenNode *type, CsGreenNode *explicitInterfaceOpt,
                                              CsGreenNode *identifier, CsGreenNode *typeParameterList);
CsGreenNode *cs_lang_parse_return_type(CsParser *self);
bool cs_lang_is_end_of_return_type(CsParser *self);
CsGreenNode *cs_lang_try_parse_conversion_operator_declaration(CsParser *self, CsGreenNode *attributes,
                                                               CsSyntaxBuilder *modifiers);
CsGreenNode *cs_lang_try_eat_checked_or_handle_unchecked(CsParser *self, CsGreenNode **operatorKeyword);
CsGreenNode *cs_lang_parse_operator_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                                CsGreenNode *type, CsGreenNode *explicitInterfaceOpt);
const CsPropertyParserOps *cs_lang_property_parser_ops(void);
CsGreenNode *cs_lang_parse_indexer_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                               CsGreenNode *type, CsGreenNode *explicitInterfaceOpt,
                                               CsGreenNode *thisKeyword, CsGreenNode *typeParameterList);
CsGreenNode *cs_lang_parse_property_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                                CsGreenNode *type, CsGreenNode *explicitInterfaceOpt,
                                                CsGreenNode *identifier, CsGreenNode *typeParameterList);
const CsAccessorParserOps *cs_lang_accessor_parser_ops(void);
CsGreenNode *cs_lang_parse_accessor_list(CsParser *self, CsAccessorDeclaringKind declaringKind);
CsGreenNode *cs_lang_parse_arrow_expression_clause(CsParser *self);
CsGreenNode *cs_lang_parse_possible_ref_expression(CsParser *self);
CsPostSkipAction cs_lang_skip_bad_accessor_list_tokens(CsParser *self, CsGreenNode **openBrace, CsSyntaxBuilder *list,
                                                       CsErrorCode error);
bool cs_lang_is_possible_accessor(CsParser *self);
bool cs_lang_is_possible_accessor_modifier(CsParser *self);
CsPostSkipAction cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
    CsParser *self, CsGreenNode **startToken, CsSyntaxBuilder *list, CsIsPossibleElementFn isNotExpectedFunction,
    CsKindPredicate abortFunction, CsSyntaxKind expected, CsSyntaxKind closeKind);
CsPostSkipAction cs_lang_skip_bad_list_tokens_with_error_code(CsParser *self, CsGreenNode **startToken,
                                                              CsSyntaxBuilder *list,
                                                              CsIsPossibleElementFn isNotExpectedFunction,
                                                              CsIsPossibleElementFn abortFunction, CsErrorCode error);
CsPostSkipAction cs_lang_skip_bad_list_tokens_with_expected_kind_helper(CsParser *self, CsSyntaxBuilder *list,
                                                                        CsIsPossibleElementFn isNotExpectedFunction,
                                                                        CsKindPredicate abortFunction,
                                                                        CsSyntaxKind expected, CsSyntaxKind closeKind,
                                                                        CsGreenNode **trailingTrivia);
CsPostSkipAction cs_lang_skip_bad_list_tokens_with_error_code_helper(CsParser *self, CsSyntaxBuilder *list,
                                                                     CsIsPossibleElementFn isNotExpectedFunction,
                                                                     CsIsPossibleElementFn abortFunction,
                                                                     CsErrorCode error, CsGreenNode **trailingTrivia);
CsPostSkipAction cs_lang_skip_bad_tokens_with_expected_kind(CsParser *self, CsIsPossibleElementFn isNotExpectedFunction,
                                                            CsKindPredicate abortFunction, CsSyntaxKind expected,
                                                            CsSyntaxKind closeKind, CsGreenNode **trailingTrivia);
CsPostSkipAction cs_lang_skip_bad_tokens_with_error_code(CsParser *self, CsIsPossibleElementFn isNotExpectedFunction,
                                                         CsIsPossibleElementFn abortFunction, CsErrorCode errorCode,
                                                         CsGreenNode **trailingTrivia);
CsGreenNode *cs_lang_parse_accessor_declaration(CsParser *self, CsAccessorDeclaringKind declaringKind);
CsGreenNode *cs_lang_eat_accessor_semicolon(CsParser *self);
CsGreenNode *cs_lang_parse_parameter_list_node(CsParser *self, bool bracketed, bool required);
CsGreenNode *cs_lang_parse_parenthesized_parameter_list(CsParser *self, bool forExtensionOrUnion);
CsGreenNode *cs_lang_parse_bracketed_parameter_list(CsParser *self);
bool cs_lang_is_end_of_parameter_list(CsParser *self);
const CsParameterParserOps *cs_lang_parameter_parser_ops(void);
bool cs_lang_is_possible_parameter(CsParser *self);
CsGreenNode *cs_lang_parse_parameter(CsParser *self, bool identifierIsOptional);
bool cs_lang_no_trivia_between(CsGreenNode *token1, CsGreenNode *token2);
bool cs_lang_is_parameter_modifier_including_scoped(CsGreenNode *token);
bool cs_lang_is_parameter_modifier_excluding_scoped(CsGreenNode *token);
void cs_lang_parse_parameter_modifiers(CsParser *self, CsSyntaxBuilder *modifiers, bool isFunctionPointerParameter,
                                       bool isLambdaParameter);
const CsFieldParserOps *cs_lang_field_parser_ops(void);
CsGreenNode *cs_lang_parse_fixed_size_buffer_declaration(CsParser *self, CsGreenNode *attributes,
                                                         CsSyntaxBuilder *modifiers, CsSyntaxKind parentKind);
CsGreenNode *cs_lang_parse_event_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                             CsSyntaxKind parentKind);
CsGreenNode *cs_lang_parse_normal_field_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                                    CsGreenNode *type, CsSyntaxKind parentKind);
bool cs_lang_is_end_of_field_declaration(CsParser *self);
CsGreenNode *cs_lang_parse_field_declaration_variable_declarators(CsParser *self, CsGreenNode *type,
                                                                  CsVariableFlags flags, CsSyntaxKind parentKind);
void cs_lang_parse_variable_declarators(CsParser *self, CsGreenNode *type, CsVariableFlags flags,
                                        CsSyntaxBuilder *variables, bool variableDeclarationsExpected,
                                        bool allowLocalFunctions, bool stopOnCloseParen, CsGreenNode *attributes,
                                        CsGreenNode *mods, CsGreenNode **localFunction);
CsPostSkipAction cs_lang_skip_bad_variable_list_tokens(CsParser *self, CsSyntaxBuilder *list, CsSyntaxKind expected);
const CsVariableRecoveryOps *cs_lang_variable_recovery_ops(void);
CsGreenNode *cs_lang_parse_variable_declarator(CsParser *self, CsGreenNode *parentType, CsVariableFlags flags,
                                               bool isFirst, bool allowLocalFunctions, CsGreenNode *attributes,
                                               CsGreenNode *mods, CsGreenNode **localFunction,
                                               bool isExpressionContext);
bool cs_lang_is_local_function_after_identifier(CsParser *self);
bool cs_lang_is_possible_end_of_variable_declaration(CsParser *self);
CsGreenNode *cs_lang_parse_variable_initializer(CsParser *self);
bool cs_lang_is_possible_variable_initializer(CsParser *self);
const CsDeclarationParserOps *cs_lang_declaration_parser_ops(void);
CsGreenNode *cs_lang_parse_constant_field_declaration(CsParser *self, CsGreenNode *attributes,
                                                      CsSyntaxBuilder *modifiers, CsSyntaxKind parentKind);
CsGreenNode *cs_lang_parse_delegate_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers);
CsGreenNode *cs_lang_parse_enum_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers);
CsGreenNode *cs_lang_parse_enum_member_declaration(CsParser *self);
bool cs_lang_is_possible_enum_member_declaration(CsParser *self);
bool cs_lang_is_dot_or_colon_colon(CsParser *self);
CsGreenNode *cs_lang_parse_name(CsParser *self);
const CsNameParserOps *cs_lang_name_parser_ops(void);
CsGreenNode *cs_lang_create_missing_identifier_name(CsParser *self);
CsGreenNode *cs_lang_create_missing_identifier_token(void);
bool cs_lang_is_true_identifier(CsParser *self);
bool cs_lang_is_true_identifier_token(CsParser *self, CsGreenNode *token);
CsGreenNode *cs_lang_parse_identifier_name(CsParser *self, CsErrorCode code);
CsGreenNode *cs_lang_parse_identifier_token(CsParser *self, CsErrorCode code);
bool cs_lang_is_current_token_query_keyword_in_query(CsParser *self);
bool cs_lang_is_current_token_partial_keyword_of_partial_member_or_type(CsParser *self);
bool cs_lang_is_current_token_field_in_keyword_context(CsParser *self);
CsGreenNode *cs_lang_parse_type_parameter_list(CsParser *self);
bool cs_lang_is_start_of_type_parameter(CsParser *self);
CsGreenNode *cs_lang_parse_type_parameter(CsParser *self);
const CsQualifiedNameOps *cs_lang_qualified_name_ops(void);
CsGreenNode *cs_lang_parse_simple_name(CsParser *self, CsNameOptions options);
const CsTypeArgumentScanOps *cs_lang_type_argument_scan_ops(void);
CsScanTypeArgumentListKind cs_lang_scan_type_argument_list(CsParser *self, CsNameOptions options);
CsScanTypeFlags cs_lang_scan_possible_type_argument_list(CsParser *self, CsGreenNode **greaterThanToken,
                                                         bool *isDefinitelyTypeArgumentList);
void cs_lang_parse_type_argument_list(CsParser *self, CsGreenNode **open, CsSyntaxBuilder *types, CsGreenNode **close);
CsPostSkipAction cs_lang_skip_bad_type_argument_list_tokens(CsParser *self, CsSyntaxBuilder *list,
                                                            CsSyntaxKind expected);
bool cs_lang_is_end_of_type_argument_list(CsParser *self);
bool cs_lang_is_open_name(CsParser *self);
const CsInterfaceNameOps *cs_lang_interface_name_ops(void);
void cs_lang_parse_member_name(CsParser *self, CsGreenNode **explicitInterfaceOpt, CsGreenNode **identifierOrThisOpt,
                               CsGreenNode **typeParameterListOpt, bool isEvent);
void cs_lang_accumulate_explicit_interface_name(CsParser *self, CsGreenNode **explicitInterfaceName,
                                                CsGreenNode **separator);
bool cs_lang_is_operator_start(CsParser *self, CsGreenNode **explicitInterfaceOpt, bool advanceParser);
CsGreenNode *cs_lang_parse_alias_qualified_name(CsParser *self, CsNameOptions allowedParts);
CsGreenNode *cs_lang_parse_qualified_name(CsParser *self, CsNameOptions options);
CsGreenNode *cs_lang_parse_qualified_name_right(CsParser *self, CsNameOptions options, CsGreenNode *left,
                                                CsGreenNode *separator);
CsGreenNode *cs_lang_convert_to_missing_with_trailing_trivia(CsParser *self, CsGreenNode *token,
                                                             CsSyntaxKind expectedKind);
bool cs_lang_is_possible_type(CsParser *self);
CsScanTypeFlags cs_lang_scan_type(CsParser *self, bool forPattern);
CsScanTypeFlags cs_lang_scan_type_last(CsParser *self, CsGreenNode **lastTokenOfType, bool forPattern);
const CsSpeculativeTypeOps *cs_lang_speculative_type_ops(void);
void cs_lang_scan_named_type_part(CsParser *self);
CsScanTypeFlags cs_lang_scan_named_type_part_last(CsParser *self, CsGreenNode **lastTokenOfType);
CsScanTypeFlags cs_lang_scan_type_mode(CsParser *self, CsParseTypeMode mode, CsGreenNode **lastTokenOfType);
CsScanTypeFlags cs_lang_scan_tuple_type(CsParser *self, CsGreenNode **lastTokenOfType);
CsScanTypeFlags cs_lang_scan_function_pointer_type(CsParser *self, CsGreenNode **lastTokenOfType);
bool cs_lang_is_predefined_type(CsSyntaxKind keyword);
CsGreenNode *cs_lang_parse_type_name(CsParser *self);
CsGreenNode *cs_lang_parse_type_or_void(CsParser *self);
CsGreenNode *cs_lang_parse_type(CsParser *self, CsParseTypeMode mode);
CsGreenNode *cs_lang_try_eat_nullable_qualifier_if_applicable(CsParser *self, CsGreenNode *typeParsedSoFar,
                                                              CsParseTypeMode mode);
bool cs_lang_pointer_type_mods_followed_by_rank_and_dimension_specifier(CsParser *self);
const CsCompositeTypeOps *cs_lang_composite_type_ops(void);
CsGreenNode *cs_lang_parse_array_rank_specifier(CsParser *self, bool *sawNonOmittedSize);
CsGreenNode *cs_lang_parse_tuple_type(CsParser *self);
CsPostSkipAction cs_lang_skip_bad_array_rank_specifier_tokens(CsParser *self, CsGreenNode **openBracket,
                                                              CsSyntaxBuilder *list, CsSyntaxKind expected);
CsGreenNode *cs_lang_parse_function_pointer_type_syntax(CsParser *self);
bool cs_lang_is_function_pointer_start(CsParser *self);
bool cs_lang_is_possible_function_pointer_parameter_list_start(CsGreenNode *token);
CsGreenNode *cs_lang_parse_statement(CsParser *self);
CsGreenNode *cs_lang_parse_possibly_attributed_statement(CsParser *self);
CsGreenNode *cs_lang_parse_statement_attribute_declarations(CsParser *self);
CsGreenNode *cs_lang_parse_statement_core(CsParser *self, CsGreenNode *attributes, bool isGlobal);
CsGreenNode *cs_lang_try_reuse_statement(CsParser *self, CsGreenNode *attributes, bool isGlobal);
CsGreenNode *cs_lang_parse_statement_core_rest(CsParser *self, CsGreenNode *attributes, bool isGlobal,
                                               CsResetPoint *resetPointBeforeStatement);
CsGreenNode *cs_lang_try_parse_statement_starting_with_identifier(CsParser *self, CsGreenNode *attributes,
                                                                  bool isGlobal);
CsGreenNode *cs_lang_parse_statement_starting_with_using(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_try_parse_statement_starting_with_unsafe(CsParser *self, CsGreenNode *attributes);
bool cs_lang_is_possible_await_using(CsParser *self);
bool cs_lang_is_possible_labeled_statement(CsParser *self);
bool cs_lang_is_possible_unsafe_statement(CsParser *self);
bool cs_lang_is_possible_yield_statement(CsParser *self);
const CsDeclarationLookaheadOps *cs_lang_declaration_lookahead_ops(void);
bool cs_lang_is_possible_local_declaration_statement(CsParser *self, bool isGlobalScriptLevel);
bool cs_lang_is_possible_first_typed_identifier_in_local_declaration_statement(CsParser *self,
                                                                               bool isGlobalScriptLevel);
bool cs_lang_is_possible_top_level_using_local_declaration_statement(CsParser *self);
bool cs_lang_is_possible_declaration_statement_following_nullable_type(CsParser *self, bool isGlobalScriptLevel);
bool cs_lang_is_anonymous_delegate_expression(CsParser *self);
bool cs_lang_is_possible_new_expression(CsParser *self);
int cs_lang_is_possible_typed_identifier_start(CsParser *self, CsGreenNode *current, CsGreenNode *next,
                                               bool allowThisKeyword);
CsGreenNode *cs_lang_parse_possibly_attributed_block(CsParser *self);
CsGreenNode *cs_lang_parse_method_or_accessor_body_block(CsParser *self, CsGreenNode *attributes, bool isAccessorBody);
CsGreenNode *cs_lang_parse_block(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_block_core(CsParser *self, CsGreenNode *attributes, bool methodBody, bool accessorBody);
void cs_lang_parse_statements(CsParser *self, CsGreenNode **previousNode, CsSyntaxBuilder *statements,
                              bool stopOnSwitchSections);
bool cs_lang_is_possible_statement_start_or_stop(CsParser *self);
CsPostSkipAction cs_lang_skip_bad_statement_list_tokens(CsParser *self, CsSyntaxBuilder *statements,
                                                        CsSyntaxKind expected, CsGreenNode **trailingTrivia);
bool cs_lang_is_definite_statement(CsParser *self);
bool cs_lang_is_possible_statement(CsParser *self);
CsGreenNode *cs_lang_parse_fixed_statement(CsParser *self, CsGreenNode *attributes);
bool cs_lang_is_end_of_fixed_statement(CsParser *self);
CsGreenNode *cs_lang_parse_embedded_statement(CsParser *self);
CsGreenNode *cs_lang_parse_jump_statement(CsParser *self, CsGreenNode *attributes, CsSyntaxKind keyword);
CsGreenNode *cs_lang_parse_break_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_continue_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_try_statement(CsParser *self, CsGreenNode *attributes);
bool cs_lang_is_end_of_try_block(CsParser *self);
bool cs_lang_is_end_of_catch_clause(CsParser *self);
bool cs_lang_is_end_of_filter_clause(CsParser *self);
bool cs_lang_is_end_of_catch_block(CsParser *self);
CsGreenNode *cs_lang_parse_checked_statement(CsParser *self, CsGreenNode *attributes);
const CsLoopParserOps *cs_lang_loop_parser_ops(void);
CsGreenNode *cs_lang_parse_do_statement(CsParser *self, CsGreenNode *attributes);
bool cs_lang_is_end_of_do_while_expression(CsParser *self);
CsGreenNode *cs_lang_parse_for_or_for_each_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_for_statement(CsParser *self, CsGreenNode *attributes);
bool cs_lang_is_end_of_for_statement_argument(CsParser *self);
CsGreenNode *cs_lang_parse_for_each_statement(CsParser *self, CsGreenNode *attributes, CsGreenNode *awaitTokenOpt);
CsGreenNode *cs_lang_parse_expression_or_declaration(CsParser *self, CsParseTypeMode mode, bool permitTupleDesignation);
bool cs_lang_is_possible_declaration_expression(CsParser *self, CsParseTypeMode mode, bool permitTupleDesignation,
                                                bool *isScoped);
bool cs_lang_is_valid_foreach_variable(CsGreenNode *variable);
CsGreenNode *cs_lang_parse_goto_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_expression_for_parenthesized_construct(CsParser *self);
CsGreenNode *cs_lang_parse_errant_expression_when_no_close_paren_token(CsParser *self, CsGreenNode *expression);
const CsConditionStatementOps *cs_lang_condition_statement_ops(void);
CsGreenNode *cs_lang_parse_if_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_misplaced_else(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_lock_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_return_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_yield_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_switch_statement(CsParser *self, CsGreenNode *attributes);
bool cs_lang_is_possible_switch_section(CsParser *self);
CsGreenNode *cs_lang_parse_switch_section(CsParser *self);
const CsSwitchParserOps *cs_lang_switch_parser_ops(void);
CsGreenNode *cs_lang_parse_throw_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_unsafe_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_using_statement(CsParser *self, CsGreenNode *attributes, CsGreenNode *awaitTokenOpt);
CsGreenNode *cs_lang_parse_while_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_labeled_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_local_declaration_statement(CsParser *self, CsGreenNode *attributes);
bool cs_lang_is_definite_scoped_modifier(CsParser *self, bool isFunctionPointerParameter, bool isLambdaParameter);
CsGreenNode *cs_lang_parse_possible_scoped_keyword(CsParser *self, bool isFunctionPointerParameter,
                                                   bool isLambdaParameter);
CsGreenNode *cs_lang_parse_designation(CsParser *self, bool forPattern);
CsGreenNode *cs_lang_parse_simple_designation(CsParser *self);
CsGreenNode *cs_lang_parse_when_clause(CsParser *self, CsPrecedence precedence);
CsGreenNode *cs_lang_parse_parenthesized_variable_declaration(CsParser *self, CsVariableFlags initialFlags,
                                                              CsGreenNode *scopedKeyword);
void cs_lang_parse_local_declaration(CsParser *self, CsSyntaxBuilder *variables, bool allowLocalFunctions,
                                     bool stopOnCloseParen, CsGreenNode *attributes, CsGreenNode *mods,
                                     CsGreenNode *scopedKeyword, CsVariableFlags initialFlags, CsGreenNode **type,
                                     CsGreenNode **localFunction);
bool cs_lang_is_end_of_declaration_clause(CsParser *self);
void cs_lang_parse_local_declaration_statement_modifiers(CsParser *self, CsSyntaxBuilder *list,
                                                         bool isUsingDeclaration);
bool cs_lang_is_declaration_modifier(CsSyntaxKind kind);
bool cs_lang_is_additional_local_function_modifier(CsSyntaxKind kind);
bool cs_lang_is_accessibility_modifier(CsSyntaxKind kind);
CsGreenNode *cs_lang_try_parse_local_function_statement_body(CsParser *self, CsGreenNode *attributes,
                                                             CsGreenNode *modifiers, CsGreenNode *type,
                                                             CsGreenNode *identifier);
CsGreenNode *cs_lang_parse_expression_statement(CsParser *self, CsGreenNode *attributes);
CsGreenNode *cs_lang_parse_expression_statement_expression(CsParser *self, CsGreenNode *attributes,
                                                           CsGreenNode *expression);
CsGreenNode *cs_lang_parse_expression(CsParser *self);
CsGreenNode *cs_lang_parse_expression_core(CsParser *self);
bool cs_lang_can_start_expression(CsParser *self);
bool cs_lang_is_possible_expression(CsParser *self);
bool cs_lang_is_possible_expression_options(CsParser *self, bool allowBinaryExpressions,
                                            bool allowAssignmentExpressions);
CsPrecedence cs_lang_get_precedence(CsSyntaxKind op);
bool cs_lang_is_expected_binary_operator(CsSyntaxKind kind);
bool cs_lang_is_expected_assignment_operator(CsSyntaxKind kind);
bool cs_lang_is_possible_await_expression_statement(CsParser *self);
bool cs_lang_is_await_expression(CsParser *self);
CsGreenNode *cs_lang_parse_sub_expression(CsParser *self, CsPrecedence precedence);
CsGreenNode *cs_lang_parse_sub_expression_core(CsParser *self, CsPrecedence precedence);
CsGreenNode *cs_lang_parse_conditional_expression_tail(CsParser *self, CsGreenNode *leftOperand);
CsGreenNode *cs_lang_parse_expression_continued(CsParser *self, CsGreenNode *unaryOrPrimaryExpression,
                                                CsPrecedence precedence);
CsKindPair cs_lang_get_expression_operator_token_kind_and_expression_kind(CsParser *self);
CsGreenNode *cs_lang_eat_expression_operator_token(CsParser *self, CsSyntaxKind operatorTokenKind);
CsGreenNode *cs_lang_parse_assignment_expression(CsParser *self, CsSyntaxKind operatorExpressionKind,
                                                 CsGreenNode *leftOperand, CsGreenNode *operatorToken);
bool cs_lang_is_at_dot_dot_token(CsParser *self);
CsGreenNode *cs_lang_eat_dot_dot_token(CsParser *self);
CsGreenNode *cs_lang_parse_declaration_expression(CsParser *self, CsParseTypeMode mode, bool isScoped);
CsGreenNode *cs_lang_parse_throw_expression(CsParser *self);
CsGreenNode *cs_lang_parse_is_expression(CsParser *self, CsGreenNode *leftOperand, CsGreenNode *opToken);
CsGreenNode *cs_lang_parse_primary_expression(CsParser *self, CsPrecedence precedence);
bool cs_lang_is_possible_deconstruction_left(CsParser *self, CsPrecedence precedence);
bool cs_lang_is_possible_anonymous_method_expression(CsParser *self);
bool cs_lang_try_parse_conditional_access_expression(CsParser *self, CsGreenNode *primaryExpression,
                                                     CsGreenNode **conditionalAccessExpression);
CsGreenNode *cs_lang_parse_parenthesized_argument_list(CsParser *self);
CsGreenNode *cs_lang_parse_bracketed_argument_list(CsParser *self);
CsGreenNode *cs_lang_parse_argument_list(CsParser *self, bool indexer);
bool cs_lang_is_end_of_argument_list(CsParser *self);
bool cs_lang_is_possible_argument_expression(CsParser *self);
CsGreenNode *cs_lang_parse_argument_expression(CsParser *self, bool isIndexer);
bool cs_lang_scan_parenthesized_lambda(CsParser *self, CsPrecedence precedence);
bool cs_lang_scan_implicitly_typed_lambda_or_simple_explicitly_typed_parenthesized_lambda(CsParser *self,
                                                                                          CsPrecedence precedence);
bool cs_lang_scan_explicitly_typed_lambda(CsParser *self, CsPrecedence precedence);
CsGreenNode *cs_lang_parse_cast_or_paren_expression_or_tuple(CsParser *self);
bool cs_lang_scan_cast(CsParser *self, bool forPattern, bool inSwitchArmPattern);
bool cs_lang_is_possible_lambda_expression(CsParser *self, CsPrecedence precedence);
CsGreenNode *cs_lang_parse_new_expression(CsParser *self);
CsGreenNode *cs_lang_parse_collection_expression(CsParser *self);
bool cs_lang_is_possible_collection_element(CsParser *self);
CsGreenNode *cs_lang_parse_collection_element(CsParser *self);
CsGreenNode *cs_lang_parse_anonymous_type_member_initializer(CsParser *self);
bool cs_lang_is_initializer_member(CsParser *self);
bool cs_lang_is_complex_element_initializer(CsParser *self);
bool cs_lang_is_named_assignment(CsParser *self);
bool cs_lang_is_named_member_initializer(CsParser *self);
bool cs_lang_is_dictionary_initializer(CsParser *self);
bool cs_lang_is_implicit_object_creation(CsParser *self);
CsGreenNode *cs_lang_parse_with_expression(CsParser *self, CsGreenNode *receiverExpression, CsGreenNode *withKeyword);
CsGreenNode *cs_lang_parse_object_or_collection_initializer(CsParser *self);
CsGreenNode *cs_lang_parse_initializer(CsParser *self, CsInitializerMode mode);
CsGreenNode *cs_lang_parse_object_or_collection_initializer_member(CsParser *self);
CsPostSkipAction cs_lang_skip_bad_initializer_list_tokens(CsParser *self, CsGreenNode **startToken,
                                                          CsSyntaxBuilder *list, CsSyntaxKind expectedKind,
                                                          CsSyntaxKind closeKind);
CsGreenNode *cs_lang_parse_array_initializer(CsParser *self);
CsGreenNode *cs_lang_parse_stack_alloc_expression(CsParser *self);
CsGreenNode *cs_lang_parse_anonymous_method_expression(CsParser *self);
CsGreenNode *cs_lang_parse_anonymous_function_modifiers(CsParser *self);
bool cs_lang_is_anonymous_function_async_modifier(CsParser *self);
CsGreenNode *cs_lang_try_parse_lambda_expression(CsParser *self);
CsGreenNode *cs_lang_parse_lambda_expression(CsParser *self);
CsGreenNode *cs_lang_parse_lambda_parameter_list(CsParser *self);
bool cs_lang_is_possible_lambda_parameter(CsParser *self);
const CsLambdaParameterLookahead *cs_lang_lambda_parameter_lookahead(void);
CsGreenNode *cs_lang_parse_lambda_parameter(CsParser *self);
bool cs_lang_should_parse_lambda_parameter_type(CsParser *self);
bool cs_lang_is_current_token_query_contextual_keyword(CsParser *self);
bool cs_lang_is_token_query_contextual_keyword(CsGreenNode *token);
bool cs_lang_is_token_start_of_new_query_clause(CsGreenNode *token);
bool cs_lang_is_query_expression(CsParser *self, bool mayBeVariableDeclaration, bool mayBeMemberDeclaration);
bool cs_lang_is_query_expression_after_from(CsParser *self, bool mayBeVariableDeclaration, bool mayBeMemberDeclaration);
CsGreenNode *cs_lang_parse_query_expression(CsParser *self, CsPrecedence precedence);
CsGreenNode *cs_lang_parse_query_body(CsParser *self);
CsGreenNode *cs_lang_parse_query_clause(CsParser *self, CsSyntaxKind kind);
CsGreenNode *cs_lang_parse_comma_separated_syntax_list(CsParser *self, CsGreenNode **openToken,
                                                       CsSyntaxKind closeTokenKind,
                                                       CsIsPossibleElementFn isPossibleElement,
                                                       CsParseElementFn parseElement, CsSkipBadTokensFn skipBadTokens,
                                                       bool allowTrailingSeparator, bool requireOneElement,
                                                       bool allowSemicolonAsSeparator);
CsGreenNode *cs_lang_parse_comma_separated_syntax_list_until(
    CsParser *self, CsGreenNode **openToken, CsSyntaxKind closeTokenKind, CsIsPossibleElementFn isPossibleElement,
    CsParseElementFn parseElement, CsImmediatelyAbortFn immediatelyAbort, CsSkipBadTokensFn skipBadTokens,
    bool allowTrailingSeparator, bool requireOneElement, bool allowSemicolonAsSeparator);
CsGreenNode *cs_lang_consume_unexpected_tokens(CsParser *self, CsGreenNode *node);
bool cs_lang_contains_error_diagnostic(CsGreenNode *node);
CsGreenNode *cs_lang_parse_type_or_pattern_for_is_operator(CsParser *self);
const CsPatternConversion *cs_lang_pattern_conversion(void);
bool cs_lang_convert_expression_to_type(CsParser *self, CsGreenNode *expression, CsGreenNode **type);
CsGreenNode *cs_lang_parse_pattern(CsParser *self, CsPrecedence precedence, bool afterIs, bool inSwitchArmPattern);
bool cs_lang_looks_like_type_of_pattern(CsParser *self);
bool cs_lang_scan_designation(CsParser *self, bool permitTuple);
CsGreenNode *cs_lang_parse_primary_pattern(CsParser *self, CsPrecedence precedence, bool afterIs,
                                           bool inSwitchArmPattern);
bool cs_lang_can_token_follow_type_in_pattern(CsParser *self, CsPrecedence precedence);
CsGreenNode *cs_lang_parse_pattern_continued(CsParser *self, CsGreenNode *type, CsPrecedence precedence,
                                             bool inSwitchArmPattern);
CsGreenNode *cs_lang_try_parse_simple_designation(CsParser *self, bool whenIsKeyword);
bool cs_lang_is_valid_pattern_designation(CsParser *self, bool inSwitchArmPattern);
CsGreenNode *cs_lang_parse_expression_or_pattern_for_switch_statement(CsParser *self);
CsGreenNode *cs_lang_convert_pattern_to_expression_if_possible(CsParser *self, CsGreenNode *pattern,
                                                               bool permitTypeArguments);
bool cs_lang_convert_type_to_expression(CsParser *self, CsGreenNode *type, CsGreenNode **expr,
                                        bool permitTypeArguments);
bool cs_lang_looks_like_tuple_array_type(CsParser *self);
CsGreenNode *cs_lang_parse_property_pattern_clause(CsParser *self);
CsGreenNode *cs_lang_parse_delimited_pattern(CsParser *self, bool list, bool switchArm);
CsGreenNode *cs_lang_parse_subpattern_element(CsParser *self);
bool cs_lang_is_possible_subpattern_element(CsParser *self);
CsPostSkipAction cs_lang_skip_bad_pattern_list_tokens(CsParser *self, CsGreenNode **open, CsSyntaxBuilder *list,
                                                      CsSyntaxKind expectedKind, CsSyntaxKind closeKind);
CsGreenNode *cs_lang_parse_switch_expression(CsParser *self, CsGreenNode *governingExpression,
                                             CsGreenNode *switchKeyword);
CsGreenNode *cs_lang_parse_list_pattern(CsParser *self, bool inSwitchArmPattern);
CsGreenNode *cs_lang_parse_raw_string_token(CsParser *self);
CsGreenNode *cs_lang_parse_interpolated_string_token(CsParser *self);
CsGreenNode *cs_lang_parse_interpolated_or_raw_string_token(CsParser *self, CsGreenNode *originalToken,
                                                            bool isInterpolatedString);
CsGreenText cs_lang_char_to_string(char16_t ch);
CsGreenNode *cs_lang_parse_interpolation(CsGreenText text, CsInterpolation interpolation, CsInterpolatedStringKind kind,
                                         bool isInAsyncContext, bool isInFieldKeywordContext);
CsGreenNode *cs_lang_parse_interpolation_body(CsParser *self, CsGreenText text, CsInterpolation interpolation,
                                              CsInterpolatedStringKind kind, CsGreenNode *openBraceToken);
CsGreenNode *cs_lang_make_interpolated_string_text_token(CsParser *self, CsInterpolatedStringKind kind,
                                                         CsGreenText text);
bool cs_lang_is_in_async(CsParser *self);
void cs_lang_set_is_in_async(CsParser *self, bool v);
bool cs_lang_is_in_query(CsParser *self);
void cs_lang_set_is_in_query(CsParser *self, bool v);
bool cs_lang_is_in_field_keyword_context(CsParser *self);
void cs_lang_set_is_in_field_keyword_context(CsParser *self, bool v);
bool cs_lang_force_conditional_access_expression(CsParser *self);
CsResetPoint cs_lang_get_reset_point(CsParser *self);
void cs_lang_reset(CsParser *self, CsResetPoint *state);
void cs_lang_release(CsParser *self, CsResetPoint *state);

// SyntaxParser
void cs_base_re_initialize(CsParser *self);
CsBaseResetPoint cs_base_get_reset_point(CsParser *self);
void cs_base_reset(CsParser *self, CsBaseResetPoint *point);
void cs_base_release(CsParser *self, CsBaseResetPoint *point);
bool cs_base_is_script(CsParser *self);
CsLexerMode cs_base_mode(CsParser *self);
void cs_base_set_mode(CsParser *self, CsLexerMode value);
CsGreenNode *cs_base_current_token(CsParser *self);
CsGreenNode *cs_base_peek_token(CsParser *self, int n);
CsGreenNode *cs_base_eat_token(CsParser *self);
CsGreenNode *cs_base_try_eat_token(CsParser *self, CsSyntaxKind kind);
void cs_base_force_end_of_file(CsParser *self);
CsGreenNode *cs_base_eat_token_kind(CsParser *self, CsSyntaxKind kind);
CsGreenNode *cs_base_eat_token_with_policy(CsParser *self, CsSyntaxKind kind, CsParserEatPolicy policy, bool contextual,
                                           CsErrorCode code);
CsGreenNode *cs_base_eat_token_as_kind(CsParser *self, CsSyntaxKind expected);
CsGreenNode *cs_base_create_missing_token(CsParser *self, CsSyntaxKind expected, CsSyntaxKind actual);
CsGreenNode *cs_base_create_missing_token_error(CsParser *self, CsSyntaxKind expected, CsErrorCode code,
                                                bool reportError);
CsGreenNode *cs_base_eat_token_report(CsParser *self, CsSyntaxKind kind, bool reportError);
CsGreenNode *cs_base_eat_token_error(CsParser *self, CsSyntaxKind kind, CsErrorCode code, bool reportError);
CsGreenNode *cs_base_eat_token_even_with_incorrect_kind(CsParser *self, CsSyntaxKind kind);
CsGreenNode *cs_base_eat_token_with_prejudice(CsParser *self, CsErrorCode errorCode, CsErrorArgs args);
CsGreenNode *cs_base_eat_contextual_token_error(CsParser *self, CsSyntaxKind kind, CsErrorCode code);
CsGreenNode *cs_base_eat_contextual_token(CsParser *self, CsSyntaxKind kind);
CsGreenDiagnostic cs_base_get_expected_token_error(CsParser *self, CsSyntaxKind expected, CsSyntaxKind actual,
                                                   int offset, int width);
CsGreenDiagnostic cs_base_get_expected_missing_node_or_token_error(CsParser *self, CsGreenNode *missingNodeOrToken,
                                                                   CsSyntaxKind expected, CsSyntaxKind actual);
CsErrorCode cs_base_get_expected_token_error_code(CsSyntaxKind expected, CsSyntaxKind actual);
CsGreenNode *cs_base_with_additional_diagnostics(CsParser *self, CsGreenNode *node, CsGreenDiagnostic diagnostic);
CsGreenNode *cs_base_add_error(CsParser *self, CsGreenNode *node, CsErrorCode code);
CsGreenNode *cs_base_add_error_args(CsParser *self, CsGreenNode *nodeOrToken, CsErrorCode code, CsErrorArgs args);
CsGreenNode *cs_base_add_error_as_warning(CsParser *self, CsGreenNode *node, CsErrorCode code, CsErrorArgs args);
CsSpanPair cs_base_get_diagnostic_span_for_missing_node_or_token(CsParser *self, CsGreenNode *missingNodeOrToken);
CsGreenNode *cs_base_add_error_span(CsParser *self, CsGreenNode *node, int offset, int length, CsErrorCode code,
                                    CsErrorArgs args);
CsGreenNode *cs_base_add_error_to_first_token(CsParser *self, CsGreenNode *node, CsErrorCode code, CsErrorArgs args);
CsGreenNode *cs_base_add_error_to_last_token(CsParser *self, CsGreenNode *node, CsErrorCode code);
void cs_base_get_offset_and_width_for_last_token(CsGreenNode *node, int *offset, int *width);
CsGreenDiagnostic cs_base_make_error_span(int offset, int width, CsErrorCode code, CsErrorArgs args);
CsGreenDiagnostic cs_base_make_error_node(CsGreenNode *node, CsErrorCode code, CsErrorArgs args);
CsGreenDiagnostic cs_base_make_error(CsErrorCode code, CsErrorArgs args);
CsGreenNode *cs_base_add_leading_skipped_syntax(CsParser *self, CsGreenNode *node, CsGreenNode *skippedSyntax);
void cs_base_add_trailing_skipped_syntax_list(CsParser *self, CsSyntaxBuilder *list, CsGreenNode *skippedSyntax);
CsGreenNode *cs_base_add_trailing_skipped_syntax(CsParser *self, CsGreenNode *node, CsGreenNode *skippedSyntax);
CsGreenNode *cs_base_add_skipped_syntax(CsParser *self, CsGreenNode *target, CsGreenNode *skippedSyntax, bool trailing);
CsGreenNode *cs_base_convert_to_keyword(CsGreenNode *token);
CsGreenNode *cs_base_convert_to_identifier(CsGreenNode *token);
CsGreenNode *cs_base_check_feature_availability(CsGreenNode *node, int arg1, bool arg2);
bool cs_base_is_feature_enabled(int arg0);
bool cs_base_is_making_progress(CsParser *self, int *lastTokenPosition, bool assertIfFalse);
int cs_base_current_token_position(CsParser *self);
CsGreenText cs_base_arg_int(int64_t value);
CsGreenText cs_base_arg_text(CsGreenText s);
CsGreenText cs_base_arg_kind(CsSyntaxKind kind);
CsBlendedToken cs_base_read_blended_token(CsParser *self, const CsBlenderState *from, CsLexerMode mode);
CsGreenNode *cs_base_fetch_current_token(CsParser *self);
void cs_base_add_new_token(CsParser *self);
void cs_base_move_to_next_token(CsParser *self);

// DirectiveParser
void cs_dir_re_initialize(CsParser *self, CsDirectiveState context);
CsGreenNode *cs_dir_parse_directive(CsParser *self, bool isActive, bool endIsActive, bool isFollowingToken);
CsGreenNode *cs_dir_parse_conditional_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword, bool isActive,
                                                bool endIsActive);
CsGreenNode *cs_dir_parse_define_or_undef_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword,
                                                    bool isActive, bool isFollowingToken);
CsGreenNode *cs_dir_parse_error_or_warning_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword,
                                                     bool isActive);
const CsDirectiveTokenOps *cs_dir_token_ops(void);
CsGreenNode *cs_dir_parse_line_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *id, bool isActive);
CsGreenNode *cs_dir_parse_script_file_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *keyword, bool isActive);
CsGreenNode *cs_dir_parse_nullable_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *token, bool isActive);
CsGreenNode *cs_dir_parse_pragma_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *pragma, bool isActive);
CsGreenNode *cs_dir_parse_shebang_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *exclamation, bool isActive);
CsGreenNode *cs_dir_parse_ignored_directive(CsParser *self, CsGreenNode *hash, CsGreenNode *colon, bool isActive,
                                            bool isFollowingToken);
CsGreenNode *cs_dir_parse_end_of_directive_with_optional_preprocessing_message(CsParser *self);
CsGreenNode *cs_dir_parse_end_of_directive(CsParser *self, bool ignoreErrors, bool afterPragma, bool afterLineNumber);
CsGreenNode *cs_dir_parse_expression(CsParser *self);
CsGreenNode *cs_dir_truncate_identifier(CsGreenNode *identifier);
bool cs_dir_evaluate_bool(CsParser *self, CsGreenNode *expr);

// DocumentationCommentParser
void cs_document_re_initialize(CsParser *self, CsLexerMode modeflags);
CsGreenNode *cs_document_parse_documentation_comment(CsParser *self, bool *isTerminated);
void cs_document_parse_text_run(CsParser *self, CsDocTextRun run, CsSyntaxBuilder *tokens);
void cs_document_parse_remainder(CsParser *self, CsSyntaxBuilder *nodes, bool endTag);
CsGreenDiagnostic cs_document_get_expected_token_error(CsParser *self, CsSyntaxKind expected, CsSyntaxKind actual,
                                                       int offset, int width);
CsGreenDiagnostic cs_document_get_expected_missing_node_or_token_error(CsParser *self, CsGreenNode *missingNodeOrToken,
                                                                       CsSyntaxKind expected, CsSyntaxKind actual);
CsGreenNode *cs_document_with_additional_diagnostics(CsParser *self, CsGreenNode *node, CsGreenDiagnostic diagnostic);
CsLexerMode cs_document_swap_mode(CsParser *self, CsLexerMode mode);
void cs_document_reset_mode(CsParser *self, CsLexerMode mode);
void cs_document_parse_xml_nodes(CsParser *self, CsSyntaxBuilder *nodes);
bool cs_document_is_xml_node_start_or_stop(CsParser *self);
CsGreenNode *cs_document_parse_xml_text(CsParser *self);
CsGreenNode *cs_document_parse_xml_element(CsParser *self);
bool cs_document_matching_xml_names(CsGreenNode *name, CsGreenNode *endName);
void cs_document_parse_xml_attributes(CsParser *self, CsGreenNode **elementName, CsSyntaxBuilder *attrs);
CsSkipResult cs_document_skip_bad_tokens(CsParser *self, CsGreenNode **startNode, CsSyntaxBuilder *list,
                                         CsParserPredicate isNotExpectedFunction, CsParserPredicate abortFunction,
                                         CsXmlParseErrorCode error);
CsGreenNode *cs_document_parse_xml_attribute(CsParser *self, CsGreenNode *elementName);
bool cs_document_is_verbatim_cref(CsParser *self);
CsGreenNode *cs_document_parse_xml_attribute_start_quote(CsParser *self);
CsGreenNode *cs_document_parse_xml_attribute_end_quote(CsParser *self, CsSyntaxKind quoteKind);
CsGreenNode *cs_document_skip_non_ascii_quotation_mark(CsParser *self);
bool cs_document_is_non_ascii_quotation_mark(CsGreenNode *token);
CsGreenNode *cs_document_parse_xml_name(CsParser *self);
CsGreenNode *cs_document_parse_xml_section(CsParser *self, CsDocNodeKind section);
CsGreenNode *cs_document_with_xml_parse_error(CsParser *self, CsGreenNode *node, CsXmlParseErrorCode code,
                                              CsErrorArgs args);
CsGreenNode *cs_document_parse_cref_attribute_value(CsParser *self);
CsGreenNode *cs_document_parse_member_cref(CsParser *self);
CsGreenNode *cs_document_parse_name_member_cref(CsParser *self);
CsGreenNode *cs_document_parse_indexer_member_cref(CsParser *self);
CsGreenNode *cs_document_parse_possible_extension_member_cref(CsParser *self);
CsGreenNode *cs_document_parse_operator_member_cref(CsParser *self);
const CsDocConversionOps *cs_document_conversion_ops(void);
CsGreenNode *cs_document_try_eat_checked_keyword(CsParser *self, CsGreenNode **operatorKeyword);
CsGreenNode *cs_document_parse_conversion_operator_member_cref(CsParser *self);
CsGreenNode *cs_document_parse_cref_parameter_list(CsParser *self);
CsGreenNode *cs_document_parse_bracketed_cref_parameter_list(CsParser *self);
CsGreenNode *cs_document_parse_base_cref_parameter_list(CsParser *self, bool useSquareBrackets);
CsGreenNode *cs_document_parse_cref_parameter(CsParser *self);
CsGreenNode *cs_document_parse_cref_name(CsParser *self, bool typeArgumentsMustBeIdentifiers);
CsGreenNode *cs_document_parse_type_arguments(CsParser *self, bool typeArgumentsMustBeIdentifiers);
CsGreenNode *cs_document_parse_cref_type(CsParser *self, bool typeArgumentsMustBeIdentifiers, bool checkForMember);
CsGreenNode *cs_document_parse_cref_type_helper(CsParser *self, bool typeArgumentsMustBeIdentifiers,
                                                bool checkForMember);
CsGreenNode *cs_document_parse_cref_type_suffix(CsParser *self, CsGreenNode *type);
bool cs_document_is_end_of_cref_attribute(CsParser *self);
bool cs_document_in_cref(CsParser *self);
CsGreenNode *cs_document_recover_attribute_value(CsParser *self, CsGreenNode *node, bool cref);
CsGreenNode *cs_document_parse_name_attribute_value(CsParser *self);
bool cs_document_is_end_of_name_attribute(CsParser *self);

// DocumentationCommentXmlTokens
CsGreenNode *cs_xml_lookup_token(CsLexer *self, CsGreenText text, CsSyntaxBuilder *leading);

// Lexer
CsGreenNode *cs_lex_lex(CsLexer *self, CsLexerMode mode);
CsGreenNode *cs_lex_lex_ref(CsLexer *self, CsLexerMode *mode);
CsDirectiveState cs_lex_directives(CsLexer *self);
bool cs_lex_interpolation_followed_by_colon(CsLexer *self);
bool cs_lex_suppress_documentation_comment_parse(CsLexer *self);
void cs_lex_reset(CsLexer *self, int position, CsDirectiveState directives);
CsGreenNode *cs_lex_lex_syntax_leading_trivia(CsLexer *self);
CsGreenNode *cs_lex_lex_syntax_trailing_trivia(CsLexer *self);
CsGreenNode *cs_lex_lex_end_of_directive_with_optional_preprocessing_message(CsLexer *self);
CsGreenNode *cs_lex_lex_end_of_directive_with_optional_content(CsLexer *self, CsGreenNode **content);
void cs_lex_scan_interpolated_or_raw_string_literal_top(CsLexer *self, CsTokenInfo *info, bool isInterpolatedString,
                                                        CsGreenDiagnostic *error, CsInterpolatedStringKind *kind,
                                                        CsTextRange *openQuoteRange, CsInterpolations *interpolations,
                                                        CsTextRange *closeQuoteRange);
bool cs_lex_try_scan_xml_entity(CsLexer *self, char16_t *ch, char16_t *surrogate);
void cs_lex_start(CsLexer *self);
bool cs_lex_has_errors(CsLexer *self);
void cs_lex_add_error_at(CsLexer *self, int position, int width, CsErrorCode code);
void cs_lex_add_error_at_args(CsLexer *self, int position, int width, CsErrorCode code, CsErrorArgs args);
void cs_lex_add_error(CsLexer *self, CsErrorCode code);
void cs_lex_add_error_args(CsLexer *self, CsErrorCode code, CsErrorArgs args);
void cs_lex_add_error_optional(CsLexer *self, CsGreenDiagnostic error);
void cs_lex_add_error_diagnostic(CsLexer *self, CsGreenDiagnostic error);
CsGreenDiagnostic cs_lex_make_error_at(CsLexer *self, int position, int width, CsErrorCode code);
CsGreenDiagnostic cs_lex_make_error_at_args(CsLexer *self, int position, int width, CsErrorCode code, CsErrorArgs args);
CsGreenDiagnostic cs_lex_make_error(CsErrorCode code);
CsGreenDiagnostic cs_lex_make_error_args(CsErrorCode code, CsErrorArgs args);
int cs_lex_get_lexeme_offset_from_position(CsLexer *self, int position);
CsGreenText cs_lex_get_non_interned_lexeme_text(CsLexer *self);
CsGreenText cs_lex_get_interned_lexeme_text(CsLexer *self);
int cs_lex_current_lexeme_width(CsLexer *self);
CsLexerMode cs_lex_mode_of(CsLexerMode mode);
bool cs_lex_mode_is(CsLexer *self, CsLexerMode mode);
bool cs_lex_location_is(CsLexer *self, CsXmlDocCommentLocation location);
void cs_lex_mutate_location(CsLexer *self, CsXmlDocCommentLocation location);
bool cs_lex_style_is(CsLexer *self, CsXmlDocCommentStyle style);
bool cs_lex_in_documentation_comment(CsLexer *self);
CsGreenText cs_lex_intern(CsGreenText s);
CsErrors cs_lex_get_errors(CsLexer *self);
CsGreenNode *cs_lex_lex_token_with_trivia(CsLexer *self, bool directive);
CsGreenNode *cs_lex_create(CsLexer *self, const CsTokenInfo *info, CsGreenNode *leading, CsGreenNode *trailing,
                           CsErrors errors);
void cs_lex_scan_syntax_token(CsLexer *self, CsTokenInfo *info);
bool cs_lex_try_scan_prefixed_string(CsLexer *self, CsTokenInfo *info);
bool cs_lex_scan_numeric_literal(CsLexer *self, CsTokenInfo *info);
int32_t cs_lex_get_value_int32(CsLexer *self, CsGreenText text, bool isHex);
uint64_t cs_lex_get_value_u_int64(CsLexer *self, CsGreenText text, bool isHex, bool isBinary);
double cs_lex_get_value_double(CsLexer *self, CsGreenText text);
float cs_lex_get_value_single(CsLexer *self, CsGreenText text);
double cs_lex_get_value_decimal(CsLexer *self, CsGreenText text, int start, int end);
void cs_lex_reset_ident_buffer(CsLexer *self);
void cs_lex_add_ident_char(CsLexer *self, char16_t ch);
bool cs_lex_scan_identifier(CsLexer *self, CsTokenInfo *info);
bool cs_lex_scan_identifier_fast_path(CsLexer *self, CsTokenInfo *info);
bool cs_lex_scan_identifier_slow_path(CsLexer *self, CsTokenInfo *info);
bool cs_lex_scan_identifier_cref_slow_path(CsLexer *self, CsTokenInfo *info);
bool cs_lex_scan_identifier_or_keyword(CsLexer *self, CsTokenInfo *info);
void cs_lex_lex_syntax_trivia(CsLexer *self, bool isFollowingToken, bool isTrailing, CsSyntaxBuilder **triviaList);
void cs_lex_lex_conflict_marker_trivia(CsLexer *self, CsSyntaxBuilder **triviaList);
CsSyntaxBuilder *cs_lex_lex_conflict_marker_disabled_text(CsLexer *self, bool atSecondMiddleMarker,
                                                          CsSyntaxBuilder **triviaList);
void cs_lex_lex_conflict_marker_end_of_line(CsLexer *self, CsSyntaxBuilder **triviaList);
void cs_lex_lex_conflict_marker_header(CsLexer *self, CsSyntaxBuilder **triviaList);
void cs_lex_add_trivia(CsLexer *self, CsGreenNode *trivia, CsSyntaxBuilder **list);
void cs_lex_scan_multi_line_comment(CsLexer *self, bool *isTerminated, char16_t delimiter);
void cs_lex_scan_to_end_of_line(CsLexer *self);
CsGreenNode *cs_lex_scan_end_of_line(CsLexer *self);
CsGreenNode *cs_lex_scan_whitespace(CsLexer *self);
void cs_lex_lex_directive_and_excluded_trivia(CsLexer *self, bool isFollowingToken, CsSyntaxBuilder **triviaList);
CsGreenNode *cs_lex_lex_single_directive(CsLexer *self, bool isActive, bool endIsActive, bool isFollowingToken,
                                         CsSyntaxBuilder **triviaList);
CsGreenNode *cs_lex_parse_directive(CsLexer *self, bool isActive, bool endIsActive, bool isFollowingToken);
CsGreenNode *cs_lex_lex_disabled_text(CsLexer *self, bool *followedByDirective);
CsGreenText cs_lex_lex_optional_preprocessing_message(CsLexer *self);
CsGreenNode *cs_lex_lex_end_of_directive_after_optional_preprocessing_message(CsLexer *self, CsGreenNode *leading);
bool cs_lex_scan_directive_token(CsLexer *self, CsTokenInfo *info);
void cs_lex_lex_directive_trailing_trivia(CsLexer *self, bool includeEndOfLine, CsSyntaxBuilder **trivia);
CsGreenNode *cs_lex_lex_directive_trivia(CsLexer *self);
CsGreenNode *cs_lex_lex_xml_doc_comment(CsLexer *self, CsXmlDocCommentStyle style);
CsGreenNode *cs_lex_lex_xml_token(CsLexer *self);
void cs_lex_scan_xml_token(CsLexer *self, CsTokenInfo *info, CsLexerXmlTextMode mode, char16_t quote);
void cs_lex_scan_xml_text_literal_new_line_token(CsLexer *self, CsTokenInfo *info);
void cs_lex_scan_xml_entity(CsLexer *self, CsTokenInfo *info);
CsGreenNode *cs_lex_lex_xml_element_tag_token(CsLexer *self);
CsGreenNode *cs_lex_lex_xml_attribute_text_token(CsLexer *self);
CsGreenNode *cs_lex_lex_xml_character(CsLexer *self);
bool cs_lex_scan_xml_character(CsLexer *self, CsTokenInfo *info);
CsGreenNode *cs_lex_lex_xml_cref_or_name_token(CsLexer *self);
bool cs_lex_scan_xml_cref_token(CsLexer *self, CsTokenInfo *info);
bool cs_lex_advance_if_matches(CsLexer *self, char16_t ch);
bool cs_lex_in_xml_cref_or_name_attribute_value(CsLexer *self);
bool cs_lex_in_xml_name_attribute_value(CsLexer *self);
void cs_lex_add_cref_error_args(CsLexer *self, CsErrorCode code, CsErrorArgs args);
void cs_lex_add_cref_error_optional(CsLexer *self, CsGreenDiagnostic info);
CsGreenNode *cs_lex_lex_xml_section_text_token(CsLexer *self, CsLexerXmlTextMode mode);
void cs_lex_lex_xml_doc_comment_leading_trivia(CsLexer *self, CsSyntaxBuilder **trivia);
void cs_lex_lex_xml_doc_comment_leading_trivia_with_whitespace(CsLexer *self, CsSyntaxBuilder **trivia);
bool cs_lex_is_unicode_escape(CsLexer *self);
char16_t cs_lex_peek_char_or_unicode_escape(CsLexer *self, char16_t *surrogateCharacter);
char16_t cs_lex_peek_unicode_escape(CsLexer *self, char16_t *surrogateCharacter);
char16_t cs_lex_next_char_or_unicode_escape(CsLexer *self, char16_t *surrogateCharacter, CsGreenDiagnostic *info);
char16_t cs_lex_next_unicode_escape(CsLexer *self, char16_t *surrogateCharacter, CsGreenDiagnostic *info);
char16_t cs_lex_scan_unicode_escape(CsLexer *self, bool peek, char16_t *surrogateCharacter, CsGreenDiagnostic *info);
CsGreenDiagnostic cs_lex_create_illegal_escape_diagnostic(CsLexer *self, int start);
char16_t cs_lex_get_chars_from_utf32(uint32_t codepoint, char16_t *lowSurrogate);
void cs_lex_add_xml_error(CsLexer *self, int xmlParseErrorCode, CsErrorArgs args);
void cs_lex_scan_string_literal(CsLexer *self, CsTokenInfo *info, bool inDirective);
char16_t cs_lex_scan_escape_sequence(CsLexer *self, char16_t *surrogateCharacter);
void cs_lex_scan_verbatim_string_literal(CsLexer *self, CsTokenInfo *info);
void cs_lex_scan_interpolated_string_literal(CsLexer *self, CsTokenInfo *info);
CsGreenNode *cs_lex_rescan_interpolated_string(CsGreenNode *interpolatedString);
int cs_lex_consume_at_sign_sequence(CsLexer *self);
void cs_lex_scan_raw_string_literal(CsLexer *self, CsTokenInfo *info, bool inDirective);

// InterpolatedOrRawStringScanner
void cs_string_scan_string_literal_top(CsStringScanner *self, CsInterpolatedStringKind *kind,
                                       CsTextRange *openQuoteRange, CsInterpolations *interpolations,
                                       CsTextRange *closeQuoteRange);
void cs_string_try_set_error(CsStringScanner *self, CsGreenDiagnostic error);
void cs_string_scan_interpolated_string_literal_contents(CsStringScanner *self, CsInterpolatedStringKind kind,
                                                         int startingDollarSignCount, int startingQuoteCount,
                                                         CsInterpolations *interpolations);
void cs_string_scan_brace_in_content(CsStringScanner *self, CsInterpolatedStringKind kind, int dollars, bool opening,
                                     CsInterpolations *interpolations);
void cs_string_scan_interpolated_string_literal_hole_balanced_text(CsStringScanner *self, CsInterpolatedStringKind kind,
                                                                   char16_t endingChar, bool isHole,
                                                                   CsTextRange *colonRange);
bool cs_string_recovering_from_runaway_lexing(CsStringScanner *self);

#endif
