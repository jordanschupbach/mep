#ifndef MEP_C_FORMAT_TOKEN_FIELDS_H
#define MEP_C_FORMAT_TOKEN_FIELDS_H

#include "c_format_lex.h"
#include "c_format_cursor.h"
#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

enum {
    CFMT_TOKEN_BIN_PACKED, CFMT_TOKEN_ONE_PER_LINE, CFMT_TOKEN_PACKING_INCONCLUSIVE,
    CFMT_TOKEN_UNFORMATTED = 0, CFMT_TOKEN_CONTINUE, CFMT_TOKEN_BREAK,
};

typedef struct CFmtTokenFields CFmtTokenFields;
typedef struct CFmtAnnotatedLineFields CFmtAnnotatedLineFields;

typedef ARRAY(CFmtAnnotatedLineFields *) CFmtLayoutLines;

struct CFmtIndentList;

struct CFmtTokenFields {
    uint16_t Kind, ParentBracket;
    uint8_t PPKind, Type, BlockKind, PackingKind, Decision;
    CFmtTokenFields *NextOperator, *MatchingParen, *Previous, *Next;
    CFmtLayoutLines Children;
    struct CFmtIndentList *Role;
    bool HasIdentifierInfo;  // an identifier or a keyword
    StrView TokenText;
    // The whitespace before the token: [WhitespaceStart, WhitespaceEnd) in the
    // source. Tokens split out of one source token (`>>`) have an empty range.
    size_t WhitespaceStart;
    size_t WhitespaceEnd;
    bool HasUnescapedNewline;
    bool IsMultiline;
    bool IsFirst;
    bool MustBreakBefore;
    bool MustBreakBeforeFinalized;
    bool IsUnterminatedLiteral;
    bool CanBreakBefore;
    bool ClosesTemplateDeclaration;
    bool StartsBinaryExpression;
    bool EndsBinaryExpression;
    bool PartOfMultiVariableDeclStmt;
    bool ContinuesLineCommentSection;
    bool Finalized;
    bool EndsCppAttributeGroup;
    bool TypeIsFinalized;
    unsigned NewlinesBefore;
    int Newlines;
    unsigned LastNewlineOffset;
    unsigned ColumnWidth;
    unsigned LastLineColumnWidth;
    unsigned SpacesRequiredBefore;
    unsigned ParameterCount;
    unsigned BlockParameterCount;
    unsigned TotalLength;
    unsigned OriginalColumn;
    unsigned UnbreakableTailLength;
    unsigned BindingStrength;
    unsigned NestingLevel;
    unsigned IndentLevel;
    unsigned SplitPenalty;
    unsigned LongestObjCSelectorName;
    unsigned ObjCSelectorNameParts;
    unsigned ParameterIndex;
    ARRAY(CFmtPrecedence) FakeLParens;
    unsigned FakeRParens;
    unsigned OperatorIndex;
    bool StartsColumn;
    bool Optional;
    bool MightBeFunctionDeclParen;
    bool FirstAfterPPLine;

};

#ifdef __cplusplus
extern "C" {
#endif

CFmtTokenFields cfmt_token_fields(const CFmtLexToken *record);
CFmtCursorToken cfmt_describe_cursor_token(const void *token);
void cfmt_token_add_fake_paren(CFmtTokenFields *token, CFmtPrecedence precedence);
void cfmt_token_role_comma(CFmtTokenFields *token, const void *comma);
void cfmt_token_role_clear(CFmtTokenFields *token);
void cfmt_token_fields_free(CFmtTokenFields *token);

#ifdef __cplusplus
}
#endif

#endif
