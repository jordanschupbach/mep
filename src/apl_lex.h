#ifndef MEP_APL_LEX_H
#define MEP_APL_LEX_H

// APL tokenizer shared by mep's APL language server (apl_lsp.cpp) and
// formatter (apl_format.c). Works on one line at a time (APL tokens never
// span lines); columns are byte offsets into the line.
//
// Handles GNU APL and Dyalog APL source: UTF-8 glyphs, names with ∆ ⍙ and
// ¯, ⎕names, numbers with ¯ / E / J, '...' strings ('' escapes) and GNU
// "..." strings, ⍝ comments (and a #! line), :Keywords, )commands and
// ]user commands at the start of a line, dotted names (ns.fn, #.a.b).

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AplTok {
    APL_TOK_NAME,         // foo, ∆x
    APL_TOK_QUAL_NAME,    // ns.fn, #.a.b, ⎕SE.x
    APL_TOK_SYS_NAME,     // ⎕IO, ⎕ (bare quad), ⍞ is Primitive
    APL_TOK_ROOT,         // # or ##
    APL_TOK_NUMBER,       // 1, ¯2.5E3, 1J2
    APL_TOK_STRING,       // 'it''s', "gnu"
    APL_TOK_COMMENT,      // ⍝ ... (or a #! line)
    APL_TOK_PRIMITIVE,    // + ⍴ ⍳ ...
    APL_TOK_OPERATOR,     // / ¨ ⍨ . ∘ ...
    APL_TOK_ASSIGN,       // ←
    APL_TOK_BRANCH,       // →
    APL_TOK_DIAMOND,      // ⋄ (Dyalog) or ◊ (GNU APL)
    APL_TOK_LPAREN, APL_TOK_RPAREN, APL_TOK_LBRACKET, APL_TOK_RBRACKET, APL_TOK_LBRACE, APL_TOK_RBRACE,
    APL_TOK_SEMICOLON,    // ;
    APL_TOK_COLON,        // :  (guard or label)
    APL_TOK_DOUBLE_COLON, // ::
    APL_TOK_DEL,          // ∇
    APL_TOK_DEL_DEL,      // ∇∇
    APL_TOK_LOCK,         // ⍫
    APL_TOK_SPECIAL,      // ⍺ ⍵ ⍺⍺ ⍵⍵ λ χ
    APL_TOK_ZILDE,        // ⍬
    APL_TOK_KEYWORD,      // :If :EndFor ...
    APL_TOK_SYS_COMMAND,  // )LOAD ws, ]box on  (the whole rest of the line)
    APL_TOK_UNKNOWN,      // a character APL has no use for
    APL_TOK_BAD_STRING,   // an unterminated string (to the end of the line)
} AplTok;

typedef struct AplToken {
    AplTok kind;
    int col;  // byte offset of the first byte
    int end;  // byte offset past the last byte
    StrView text;
} AplToken;

typedef struct AplTokens {
    AplToken *items;
    size_t len, cap;
} AplTokens;

/** @brief Tokenizes one line. Token text borrows from the line. */
AplTokens apl_lex_line(StrView line);
void apl_tokens_free(AplTokens *tokens);

/** @brief Byte length indicated by the first byte (1 for an invalid lead byte). */
int apl_utf8_len(unsigned char c);
bool apl_is_name_start(StrView cp);
bool apl_is_name_char(StrView cp);

#ifdef __cplusplus
}

#endif

#endif  // MEP_APL_LEX_H
