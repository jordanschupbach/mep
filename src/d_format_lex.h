#ifndef MEP_D_FORMAT_LEX_H
#define MEP_D_FORMAT_LEX_H

// The D lexer behind mep's D formatter (d_format.c): libdparse's lexer
// (dparse.lexer, the one dfmt formats from) as dfmt drives it -- whitespace
// skipped, comments kept as tokens, string literals as source text. Token
// types, their classes (keyword, basic type, operator, literal) and the
// line numbers are libdparse's, so the formatter ported from dfmt can make
// the same decisions. A lexing error or warning (dfmt then refuses the
// file) is reported as `ok == false`.

#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/str.h"

// An intended switch fall-through (clang's -Wimplicit-fallthrough wants the attribute).
#if defined(__GNUC__) || defined(__clang__)
#define D_FALLTHROUGH __attribute__((fallthrough))
#else
#define D_FALLTHROUGH ((void)0)
#endif

// Every token type: X(enum suffix, spelling). Operators first, then the
// keywords, then the "dynamic" tokens whose text is their source.
#define D_TOK_OPERATORS(X)                                                                                    \
    X(COMMA, ",") X(DOT, ".") X(DOTDOT, "..") X(ELLIPSIS, "...") X(SLASH, "/") X(SLASH_EQ, "/=")              \
    X(NOT, "!") X(NOT_LT, "!<") X(NOT_LE, "!<=") X(NOT_LG, "!<>") X(NOT_LGE, "!<>=") X(NOT_EQ, "!=")          \
    X(NOT_GT, "!>") X(NOT_GE, "!>=") X(DOLLAR, "$") X(PERCENT, "%") X(PERCENT_EQ, "%=") X(AMP, "&")           \
    X(AMPAMP, "&&") X(AMP_EQ, "&=") X(LPAREN, "(") X(RPAREN, ")") X(STAR, "*") X(STAR_EQ, "*=") X(PLUS, "+")  \
    X(PLUSPLUS, "++") X(PLUS_EQ, "+=") X(MINUS, "-") X(MINUSMINUS, "--") X(MINUS_EQ, "-=") X(COLON, ":")      \
    X(SEMI, ";") X(LT, "<") X(SHL, "<<") X(SHL_EQ, "<<=") X(LE, "<=") X(LG, "<>") X(LGE, "<>=") X(ASSIGN, "=") \
    X(EQEQ, "==") X(ARROW, "=>") X(GT, ">") X(GE, ">=") X(SHR, ">>") X(SHR_EQ, ">>=") X(USHR, ">>>")         \
    X(USHR_EQ, ">>>=") X(QUESTION, "?") X(AT, "@") X(LBRACKET, "[") X(RBRACKET, "]") X(CARET, "^")           \
    X(CARET_EQ, "^=") X(POW, "^^") X(POW_EQ, "^^=") X(LBRACE, "{") X(PIPE, "|") X(PIPE_EQ, "|=")              \
    X(PIPEPIPE, "||") X(RBRACE, "}") X(TILDE, "~") X(TILDE_EQ, "~=")

#define D_TOK_KEYWORDS(X)                                                                                     \
    X(ABSTRACT, "abstract") X(ALIAS, "alias") X(ALIGN, "align") X(ASM, "asm") X(ASSERT, "assert")            \
    X(AUTO, "auto") X(BOOL, "bool") X(BREAK, "break") X(BYTE, "byte") X(CASE, "case") X(CAST, "cast")        \
    X(CATCH, "catch") X(CDOUBLE, "cdouble") X(CENT, "cent") X(CFLOAT, "cfloat") X(CHAR, "char")              \
    X(CLASS, "class") X(CONST, "const") X(CONTINUE, "continue") X(CREAL, "creal") X(DCHAR, "dchar")          \
    X(DEBUG, "debug") X(DEFAULT, "default") X(DELEGATE, "delegate") X(DELETE, "delete")                      \
    X(DEPRECATED, "deprecated") X(DO, "do") X(DOUBLE, "double") X(ELSE, "else") X(ENUM, "enum")              \
    X(EXPORT, "export") X(EXTERN, "extern") X(FALSE, "false") X(FINAL, "final") X(FINALLY, "finally")        \
    X(FLOAT, "float") X(FOR, "for") X(FOREACH, "foreach") X(FOREACH_REVERSE, "foreach_reverse")              \
    X(FUNCTION, "function") X(GOTO, "goto") X(IDOUBLE, "idouble") X(IF, "if") X(IFLOAT, "ifloat")            \
    X(IMMUTABLE, "immutable") X(IMPORT, "import") X(IN, "in") X(INOUT, "inout") X(INT, "int")               \
    X(INTERFACE, "interface") X(INVARIANT, "invariant") X(IREAL, "ireal") X(IS, "is") X(LAZY, "lazy")        \
    X(LONG, "long") X(MACRO, "macro") X(MIXIN, "mixin") X(MODULE, "module") X(NEW, "new")                    \
    X(NOTHROW, "nothrow") X(NULL_, "null") X(OUT, "out") X(OVERRIDE, "override") X(PACKAGE, "package")        \
    X(PRAGMA, "pragma") X(PRIVATE, "private") X(PROTECTED, "protected") X(PUBLIC, "public") X(PURE, "pure")  \
    X(REAL, "real") X(REF, "ref") X(RETURN, "return") X(SCOPE, "scope") X(SHARED, "shared")                  \
    X(SHORT, "short") X(STATIC, "static") X(STRUCT, "struct") X(SUPER, "super") X(SWITCH, "switch")          \
    X(SYNCHRONIZED, "synchronized") X(TEMPLATE, "template") X(THIS, "this") X(THROW, "throw")                \
    X(TRUE, "true") X(TRY, "try") X(TYPEDEF, "typedef") X(TYPEID, "typeid") X(TYPEOF, "typeof")              \
    X(UBYTE, "ubyte") X(UCENT, "ucent") X(UINT, "uint") X(ULONG, "ulong") X(UNION, "union")                  \
    X(UNITTEST, "unittest") X(USHORT, "ushort") X(VERSION, "version") X(VOID, "void") X(WCHAR, "wchar")      \
    X(WHILE, "while") X(WITH, "with") X(U_DATE, "__DATE__") X(U_EOF, "__EOF__") X(U_FILE, "__FILE__")       \
    X(U_FILE_FULL_PATH, "__FILE_FULL_PATH__") X(U_FUNCTION, "__FUNCTION__") X(U_GSHARED, "__gshared")         \
    X(U_LINE, "__LINE__") X(U_MODULE, "__MODULE__") X(U_PARAMETERS, "__parameters")                         \
    X(U_PRETTY_FUNCTION, "__PRETTY_FUNCTION__") X(U_TIME, "__TIME__") X(U_TIMESTAMP, "__TIMESTAMP__")        \
    X(U_TRAITS, "__traits") X(U_VECTOR, "__vector") X(U_VENDOR, "__VENDOR__") X(U_VERSION, "__VERSION__")

#define D_TOK_DYNAMIC(X)                                                                                       \
    X(SPECIAL_TOKEN_SEQUENCE, "specialTokenSequence") X(COMMENT, "comment") X(IDENTIFIER, "identifier")       \
    X(SCRIPT_LINE, "scriptLine") X(DOUBLE_LITERAL, "doubleLiteral") X(FLOAT_LITERAL, "floatLiteral")          \
    X(IDOUBLE_LITERAL, "idoubleLiteral") X(IFLOAT_LITERAL, "ifloatLiteral") X(INT_LITERAL, "intLiteral")      \
    X(LONG_LITERAL, "longLiteral") X(REAL_LITERAL, "realLiteral") X(IREAL_LITERAL, "irealLiteral")            \
    X(UINT_LITERAL, "uintLiteral") X(ULONG_LITERAL, "ulongLiteral") X(CHARACTER_LITERAL, "characterLiteral")  \
    X(DSTRING_LITERAL, "dstringLiteral") X(STRING_LITERAL, "stringLiteral") X(WSTRING_LITERAL, "wstringLiteral")

typedef enum DTok {
    DT_NONE = 0,  // libdparse's tok!""
#define D_TOK_ENUM(name, text) DT_##name,
    D_TOK_OPERATORS(D_TOK_ENUM) D_TOK_KEYWORDS(D_TOK_ENUM) D_TOK_DYNAMIC(D_TOK_ENUM)
#undef D_TOK_ENUM
    DT_COUNT
} DTok;

typedef struct DToken {
    DTok type;
    size_t index;  // byte offset of the token's first byte
    size_t len;    // its source text is src[index .. index + len]
    size_t line;   // 1-based, libdparse's count
} DToken;

typedef ARRAY(DToken) DTokenList;

typedef struct DLexResult {
    DTokenList tokens;
    bool ok;            // false: libdparse reports an error or a warning
    size_t error_line;  // 1-based, when !ok
    Str error;
} DLexResult;

/** @brief Lexes D source as libdparse's byToken does for dfmt (a leading BOM must already be gone). */
DLexResult d_lex(StrView src);
void d_lex_free(DLexResult *result);

/** @brief The token type's spelling ("(", "while", "identifier", ...). */
const char *d_tok_str(DTok type);
bool d_tok_is_keyword(DTok type);
bool d_tok_is_basic_type(DTok type);
bool d_tok_is_operator(DTok type);
bool d_tok_is_string_literal(DTok type);
bool d_tok_is_number_literal(DTok type);

#endif  // MEP_D_FORMAT_LEX_H
