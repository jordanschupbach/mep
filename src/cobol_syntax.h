#ifndef MEP_COBOL_SYNTAX_H
#define MEP_COBOL_SYNTAX_H

// COBOL line structure shared by mep-cobol-lsp (cobol_lsp.h) and mep's
// COBOL formatter (cobol_format.c): which reference format a line is in,
// where its code area is, where a comment starts, and what a doc comment
// says. (Highlighting is the tree-sitter grammar's,
// grammars/tree-sitter-cobol, whose scanner tells the formats apart the
// same way.)
//
// Formats, as GnuCOBOL reads them:
//   - fixed: columns 1-6 are the sequence area (ignored), column 7 the
//     indicator (`*` or `/` comment line, `-` continuation, `D` debugging
//     line), code from column 8. `*>` in columns 7-8 is a comment too.
//   - free: the whole line is code; `*>` starts a comment anywhere outside
//     a literal.
// `>>SOURCE [FORMAT] [IS] FREE|FIXED` (and `$SET SOURCEFORMAT"FREE"`)
// switch format from the next line on. Without a directive the format is
// guessed: fixed (GnuCOBOL's default) unless some line has code in the
// sequence area that is not a sequence number (six characters of anything
// followed by an indicator are a sequence area: GnuCOBOL ignores them).
//
// A doc comment is a line whose comment text starts with `*>>` (rosetta's
// convention; see cobol_lsp.h). It is recognized the same way in both
// formats -- first non-blank `*>>`, or `*>>` at columns 7-9 behind a
// sequence number -- so a copybook in either format documents itself.

#include "base/str.h"

typedef enum CobolSourceFormat { COBOL_FORMAT_FIXED, COBOL_FORMAT_FREE } CobolSourceFormat;

/** @brief Writes one format per line. A directive affects subsequent lines. */
void cobol_line_formats(const StrView *lines, size_t count, CobolSourceFormat *formats);

typedef struct CobolLineInfo {
    bool comment_line;
    bool continuation;
    bool directive;
    int code_start;
    int code_end;
    int comment_start;  // -1 if there is no comment
} CobolLineInfo;

CobolLineInfo cobol_classify_line(StrView line, CobolSourceFormat format);
/** @brief Borrows the text following a *>> marker, if present. */
bool cobol_doc_comment_text(StrView line, StrView *text);
bool cobol_is_keyword(StrView word);
/** @brief Returns the static, sorted, unique reserved-word list. */
const char *const *cobol_keywords(size_t *count);
bool cobol_word_char(char c);
/** @brief Returns an owned uppercase copy. */
Str cobol_upper(StrView text);

#endif  // MEP_COBOL_SYNTAX_H
