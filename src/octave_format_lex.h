#ifndef MEP_OCTAVE_FORMAT_LEX_H
#define MEP_OCTAVE_FORMAT_LEX_H

#include "octave_parser.h"

typedef int OctaveLayoutKind;
enum {
#define OCTAVE_LAYOUT_KIND(name) OCTAVE_LAYOUT_##name
    OCTAVE_LAYOUT_KIND(Newline),
    OCTAVE_LAYOUT_KIND(Comment),
    OCTAVE_LAYOUT_KIND(Continuation),
    OCTAVE_LAYOUT_KIND(Identifier),
    OCTAVE_LAYOUT_KIND(Keyword),
    OCTAVE_LAYOUT_KIND(Number),
    OCTAVE_LAYOUT_KIND(Carray),
    OCTAVE_LAYOUT_KIND(String),
    OCTAVE_LAYOUT_KIND(Comma),
    OCTAVE_LAYOUT_KIND(Semicolon),
    OCTAVE_LAYOUT_KIND(Colon),
    OCTAVE_LAYOUT_KIND(Assignment),
    OCTAVE_LAYOUT_KIND(Operator),
    OCTAVE_LAYOUT_KIND(Bra),
    OCTAVE_LAYOUT_KIND(Ket),
    OCTAVE_LAYOUT_KIND(MBra),
    OCTAVE_LAYOUT_KIND(MKet),
    OCTAVE_LAYOUT_KIND(CBra),
    OCTAVE_LAYOUT_KIND(CKet),
    OCTAVE_LAYOUT_KIND(ABra),
    OCTAVE_LAYOUT_KIND(AKet),
    OCTAVE_LAYOUT_KIND(Selection),
    OCTAVE_LAYOUT_KIND(At),
    OCTAVE_LAYOUT_KIND(Metaclass),
};
#undef OCTAVE_LAYOUT_KIND

typedef struct OctaveLayoutFix {
    bool del /* default: false */;
    bool ws_before /* default: false */, ws_after /* default: false */, trim_before /* default: false */, trim_after /* default: false */;
    bool maxgap_before /* default: false */, maxgap_after /* default: false */;
    bool add_newline /* default: false */, add_semicolon_after /* default: false */, change_to_semicolon /* default: false */, replace_with_newline /* default: false */;
    bool spurious /* default: false */, statement_terminator /* default: false */, flag_continuations /* default: false */;
    bool unary /* default: false */, binary /* default: false */, postfix /* default: false */;
    int correct_indent /* default: -1 */;
} OctaveLayoutFix;

typedef struct OctaveLayoutLexToken {
    OctaveLayoutKind kind;
    StrView raw, value;
    int line, cs, ce;  // 1-based line and inclusive 0-based columns
    int begin;         // byte offset
    bool fil, fis, anon, block, continued;
    int mt;            // parser token index, or -1
    bool top_level_open;
    bool linked, causes, fn_end;
    int level;
    OctaveLayoutFix fix;
} OctaveLayoutLexToken;

typedef ARRAY(OctaveLayoutLexToken) OctaveLayoutLexTokens;

/** Appends layout tokens whose text borrows source. Free the array after use. */
bool octave_layout_lex(StrView source, const OctaveParseResult *parsed, OctaveLayoutLexTokens *out, Str *error);

#endif
