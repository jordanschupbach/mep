#ifndef MEP_FORTRAN_FORMAT_TEXT_H
#define MEP_FORTRAN_FORMAT_TEXT_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranFormatInputStatus {
    const char *error;
    int line;
} FortranFormatInputStatus;

bool fortran_format_space(uint32_t codepoint);
bool fortran_format_word(uint32_t codepoint);
FortranFormatInputStatus fortran_format_prepare(StrView input, bool fixed,
    void (*codepoint)(void *context, uint32_t value), void *context);
Str fortran_format_encode(size_t count, uint32_t (*codepoint)(const void *, size_t), const void *context);

typedef struct FortranFormatChars {
    const void *data;
    long length;
} FortranFormatChars;

bool fortran_format_not_code(FortranFormatChars text, long offset, bool fypp);
bool fortran_format_fypp_line(FortranFormatChars text, long offset);
bool fortran_format_fypp_open(FortranFormatChars text, long offset);

typedef struct FortranFormatScan {
    FortranFormatChars text;
    long offset;
    uint32_t quote;
    bool in_fypp, comment, stop_at_comment, skip_strings, fypp;
} FortranFormatScan;

bool fortran_format_scan_next(FortranFormatScan *scan, long *position, uint32_t *codepoint);

typedef enum FortranFormatShape {
    FORTRAN_SHAPE_IF_THEN, FORTRAN_SHAPE_ELSE, FORTRAN_SHAPE_DO, FORTRAN_SHAPE_SELECT,
    FORTRAN_SHAPE_CASE, FORTRAN_SHAPE_ASSOCIATE, FORTRAN_SHAPE_BLOCK
} FortranFormatShape;

bool fortran_format_statement_shape(FortranFormatChars text, FortranFormatShape shape);
bool fortran_format_end_shape(FortranFormatChars text, const char *keyword, bool accepts_name);

typedef enum FortranFormatDeclaration {
    FORTRAN_DECL_SUBROUTINE, FORTRAN_DECL_FUNCTION, FORTRAN_DECL_MODULE, FORTRAN_DECL_PROGRAM,
    FORTRAN_DECL_SUBMODULE, FORTRAN_DECL_TYPE, FORTRAN_DECL_INTERFACE, FORTRAN_DECL_END_INTERFACE,
    FORTRAN_DECL_ENUM, FORTRAN_DECL_CONTAINS, FORTRAN_DECL_END
} FortranFormatDeclaration;

bool fortran_format_declaration_shape(FortranFormatChars text, FortranFormatDeclaration form);

typedef struct FortranFormatIndent {
    ARRAY(int) scopes;
    ARRAY(long) levels;
    bool initial;
} FortranFormatIndent;

void fortran_format_indent_init(FortranFormatIndent *indent, long first, long step);
void fortran_format_indent_free(FortranFormatIndent *indent);
long fortran_format_current_indent(const FortranFormatIndent *indent);
void fortran_format_apply_indent(FortranFormatIndent *indent, FortranFormatChars statement,
    FortranFormatChars (*line)(const void *, size_t), const void *context, size_t lines, long step, long *offsets);

bool fortran_format_linebreak_amp(FortranFormatChars text, long offset);
const char *fortran_format_align(FortranFormatChars (*line)(const void *, size_t), const void *context,
    size_t count, bool declaration, bool use, long step, long *offsets);

typedef struct FortranFormatOperator {
    long start, first, last, end;
} FortranFormatOperator;

bool fortran_format_next_relational(FortranFormatChars text, long start, FortranFormatOperator *match);
bool fortran_format_next_logical(FortranFormatChars text, long start, FortranFormatOperator *match);
bool fortran_format_ends_in_mantissa(FortranFormatChars text);
// Returns an owned diagnostic on a token mismatch, or an empty string.
Str fortran_format_verify(FortranFormatChars before, FortranFormatChars after, int *error_line);

typedef struct FortranFormatEmitOps {
    void (*text)(void *context, FortranFormatChars text);
    void (*spaces)(void *context, long count);
} FortranFormatEmitOps;

void fortran_format_render_line(FortranFormatChars line, FortranFormatChars original,
    FortranFormatChars label, long indent, long width, bool omp, const FortranFormatEmitOps *ops, void *context);

typedef ARRAY(uint32_t) FortranFormatU32;
typedef ARRAY(FortranFormatU32) FortranFormatLines;
typedef ARRAY(long) FortranFormatBreaks;

typedef enum FortranFormatSpacing {
    FORTRAN_SPACE_RELATIONAL, FORTRAN_SPACE_LOGICAL, FORTRAN_SPACE_ADD_SUBTRACT,
    FORTRAN_SPACE_MULTIPLY_DIVIDE, FORTRAN_SPACE_PRINT_READ, FORTRAN_SPACE_NAMELIST,
    FORTRAN_SPACE_REMOVE_EXTRA
} FortranFormatSpacing;

FortranFormatU32 fortran_format_operator_spacing(FortranFormatChars text, FortranFormatSpacing mode);
FortranFormatU32 fortran_format_punctuation(FortranFormatChars text, const char **error);
void fortran_format_space_end(FortranFormatU32 *text, bool fypp);
FortranFormatU32 fortran_format_space_statement(FortranFormatChars text);
bool fortran_format_use_statement(FortranFormatChars text);
bool fortran_format_declaration_spacing(FortranFormatChars text);

FortranFormatBreaks fortran_format_find_breaks(size_t count, bool fypp,
    FortranFormatChars (*line)(const void *context, size_t index), const void *context);
const char *fortran_format_split_breaks(FortranFormatChars original, FortranFormatChars formatted,
    const FortranFormatBreaks *breaks, const long *amp_spacing, size_t amp_count, FortranFormatLines *out);
void fortran_format_lines_free(FortranFormatLines *lines);

typedef struct FortranFormatLogicalLine {
    FortranFormatU32 joined;
    FortranFormatLines comments, lines;
} FortranFormatLogicalLine;

typedef struct FortranFormatReader FortranFormatReader;
FortranFormatReader *fortran_format_reader_new(size_t count, bool fypp,
    FortranFormatChars (*line)(const void *context, size_t index), const void *context);
void fortran_format_reader_free(FortranFormatReader *reader);
void fortran_format_logical_line_free(FortranFormatLogicalLine *line);
const char *fortran_format_reader_next(FortranFormatReader *reader, FortranFormatLogicalLine *out, int *line_number);
#ifdef __cplusplus
}
#endif

#endif
