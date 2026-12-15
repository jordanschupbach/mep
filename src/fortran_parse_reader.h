#ifndef MEP_FORTRAN_PARSE_READER_H
#define MEP_FORTRAN_PARSE_READER_H

#include "fortran_parse_expr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*FortranPositionedTokenSink)(void *context, const FortranExprToken *token);

void fortran_position_tokens(StrView text, const FortranSourcePositions *positions,
                             FortranSourcePos macro_start, FortranSourcePos macro_end,
                             FortranPositionedTokenSink emit, void *context);

typedef struct FortranReaderStmt {
    StrView label;
    FortranSourcePos label_pos, pos, end;
    size_t token_start, token_end;
} FortranReaderStmt;

typedef struct FortranReaderOptions {
    bool fixed;
    int fixed_line_length, free_line_length;
} FortranReaderOptions;

typedef struct FortranReaderOps {
    StrView (*line)(void *ctx, size_t index);
    void (*directive)(void *ctx, int line, StrView name, StrView text, bool active);
    void (*include)(void *ctx);
    void (*inactive)(void *ctx, int line);
    void (*comment)(void *ctx, int line, size_t column, StrView text);
    void (*macro)(void *ctx, StrView name, StrView body);
    void (*diagnostic)(void *ctx, FortranSourcePos start, FortranSourcePos end,
                       StrView message, const char *code, int severity);
    void (*statement)(void *ctx, const FortranReaderStmt *statement, FortranExprTokens tokens);
} FortranReaderOps;

void fortran_reader_read(size_t line_count, FortranReaderOptions options, const FortranReaderOps *ops, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
