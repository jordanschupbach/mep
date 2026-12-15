#ifndef MEP_FORTRAN_PARSE_UNIT_H
#define MEP_FORTRAN_PARSE_UNIT_H

#include "fortran_parse_decl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FortranUnitField {
    FORTRAN_UNIT_PREFIX, FORTRAN_UNIT_TYPE, FORTRAN_UNIT_RESULT, FORTRAN_UNIT_END_OF, FORTRAN_UNIT_GROUP,
    FORTRAN_UNIT_PARENT,
} FortranUnitField;

typedef enum FortranUnitFlag {
    FORTRAN_UNIT_HAS_ARGS, FORTRAN_UNIT_INTRINSIC, FORTRAN_UNIT_ONLY, FORTRAN_UNIT_ABSTRACT, FORTRAN_UNIT_GENERIC,
} FortranUnitFlag;

typedef struct FortranUnitSink {
    FortranDeclSink stmt;
    void (*name)(void *ctx, StrView name, StrView spelling, FortranSourcePos pos, FortranSourcePos end);
    void (*field)(void *ctx, FortranUnitField field, StrView value);
    void (*flag)(void *ctx, FortranUnitFlag flag, bool value);
    void (*dummy)(void *ctx, size_t index, bool alternate_return);
    void (*use_entity)(void *ctx, size_t index, StrView rename);
} FortranUnitSink;

typedef enum FortranUnitParse {
    FORTRAN_UNIT_UNMATCHED, FORTRAN_UNIT_PARSED, FORTRAN_UNIT_INVALID
} FortranUnitParse;

FortranUnitParse fortran_classify_unit(FortranExprTokens tokens, size_t start, StrView word,
                                       const FortranUnitSink *sink);
bool fortran_unit_prefix(StrView word);
bool fortran_parse_unit(FortranExprTokens tokens, size_t start, const FortranUnitSink *sink);
bool fortran_parse_end(FortranExprTokens tokens, size_t start, const FortranUnitSink *sink);
bool fortran_parse_use(FortranExprTokens tokens, size_t start, const FortranUnitSink *sink);
bool fortran_parse_derived_type(FortranExprTokens tokens, size_t start, const FortranUnitSink *sink);
bool fortran_parse_interface(FortranExprTokens tokens, size_t start, bool abstract, const FortranUnitSink *sink);

#ifdef __cplusplus
}
#endif
#endif
