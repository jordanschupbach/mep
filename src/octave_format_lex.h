#ifndef MEP_OCTAVE_FORMAT_LEX_H
#define MEP_OCTAVE_FORMAT_LEX_H

#include "base/defaults.h"
#include "octave_parser.h"

#ifdef __cplusplus
enum class OctaveLayoutKind {
#define OCTAVE_LAYOUT_KIND(name) name
#else
typedef int OctaveLayoutKind;
enum {
#define OCTAVE_LAYOUT_KIND(name) OCTAVE_LAYOUT_##name
#endif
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
    bool del MEP_DEFAULT(false);
    bool ws_before MEP_DEFAULT(false), ws_after MEP_DEFAULT(false), trim_before MEP_DEFAULT(false), trim_after MEP_DEFAULT(false);
    bool maxgap_before MEP_DEFAULT(false), maxgap_after MEP_DEFAULT(false);
    bool add_newline MEP_DEFAULT(false), add_semicolon_after MEP_DEFAULT(false), change_to_semicolon MEP_DEFAULT(false), replace_with_newline MEP_DEFAULT(false);
    bool spurious MEP_DEFAULT(false), statement_terminator MEP_DEFAULT(false), flag_continuations MEP_DEFAULT(false);
    bool unary MEP_DEFAULT(false), binary MEP_DEFAULT(false), postfix MEP_DEFAULT(false);
    int correct_indent MEP_DEFAULT(-1);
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

#ifdef __cplusplus
extern "C" {
#endif

/** Appends layout tokens whose text borrows source. Free the array after use. */
bool octave_layout_lex(StrView source, const OctaveParseResult *parsed, OctaveLayoutLexTokens *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
