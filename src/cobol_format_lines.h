#ifndef MEP_COBOL_FORMAT_LINES_H
#define MEP_COBOL_FORMAT_LINES_H

#include "cobol_format_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CobolFmtLineKind {
    COBOL_FMT_BLANK, COBOL_FMT_COMMENT, COBOL_FMT_DIRECTIVE, COBOL_FMT_DEBUG,
    COBOL_FMT_CONTINUATION, COBOL_FMT_CODE,
} CobolFmtLineKind;

typedef struct CobolFmtLine {
    StrView text;
    bool cr;
    CobolSourceFormat format;
    CobolFmtLineKind kind;
    int first;  // first code byte, or -1
    CobolFmtTokens tokens;
    bool keep;
    int col;  // output code column, or -1
    bool pic;
} CobolFmtLine;

typedef ARRAY(CobolFmtLine) CobolFmtLines;

/** @brief Splits and classifies source, borrowing line text from source. */
CobolFmtLines cobol_fmt_read_lines(StrView source, bool *final_newline);
void cobol_fmt_lines_free(CobolFmtLines *lines);
void cobol_fmt_place_lines(CobolFmtLines *lines, int indent);

#ifdef __cplusplus
}
#endif
#endif
