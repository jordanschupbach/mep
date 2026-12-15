#ifndef MEP_MAXIMA_AST_READER_H
#define MEP_MAXIMA_AST_READER_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MxReader MxReader;

typedef enum MxReaderKind {
    MX_READER_ERROR,
    MX_READER_NUM,
    MX_READER_STR,
    MX_READER_IDENT,
    MX_READER_LISP,
    MX_READER_LIST,
    MX_READER_SET,
    MX_READER_CALL,
    MX_READER_INDEX,
    MX_READER_PAREN,
    MX_READER_BINARY,
    MX_READER_UNARY,
    MX_READER_POSTFIX,
    MX_READER_QUOTE,
    MX_READER_IF,
    MX_READER_DO,
    MX_READER_LISP_ESC,
    MX_READER_LABEL,
} MxReaderKind;

typedef struct MxReaderRange {
    int line, col, end_line, end_col;
} MxReaderRange;

typedef struct MxReaderNode {
    MxReaderKind kind;
    MxReaderRange range;
    StrView text;
    const int *kids;
    size_t kid_count, arg_count;
} MxReaderNode;

typedef struct MxReaderArg {
    StrView name;
    int value;
} MxReaderArg;

typedef struct MxReaderError {
    MxReaderRange range;
    StrView code, message;
} MxReaderError;

// Parses UTF-8 source with byte-column ranges. A null result indicates
// a failure to construct the reader, rather than a parse diagnostic.
// All views in returned values borrow from the reader until it is freed.
// The index accessors require an in-range index.
MxReader *mx_reader_parse(StrView text);
void mx_reader_free(MxReader *reader);
size_t mx_reader_statement_count(const MxReader *reader);
int mx_reader_statement(const MxReader *reader, size_t index);
MxReaderNode mx_reader_node(const MxReader *reader, int index);
MxReaderArg mx_reader_arg(const MxReader *reader, int node, size_t index);
size_t mx_reader_error_count(const MxReader *reader);
MxReaderError mx_reader_error(const MxReader *reader, size_t index);
size_t mx_reader_user_operator_count(const MxReader *reader);

#ifdef __cplusplus
}
#endif
#endif
