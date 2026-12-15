#ifndef MEP_FORTRAN_LSP_CALL_H
#define MEP_FORTRAN_LSP_CALL_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranCallSite {
    StrView name, keyword;
    int member_percent;
    int commas;
} FortranCallSite;

typedef struct FortranSignatureView {
    const void *ctx;
    size_t count;
    size_t (*param_count)(const void *ctx, size_t signature);
    StrView (*param)(const void *ctx, size_t signature, size_t index);
} FortranSignatureView;

typedef struct FortranSignatureSelection {
    int signature, parameter;
} FortranSignatureSelection;

bool fortran_call_site(StrView line, int column, FortranCallSite *site);
FortranSignatureSelection fortran_signature_select(const FortranSignatureView *view, const FortranCallSite *site);
StrView fortran_signature_first_line(StrView signature);
StrList fortran_signature_intrinsic_params(StrView signature);
int fortran_signature_parameter(int commas, size_t count);

typedef struct FortranSignatureLabel {
    Str text;
    StrList params;
} FortranSignatureLabel;

FortranSignatureLabel fortran_signature_label(StrView name, StrView skipped, bool procedure,
                                              size_t count, StrView (*param)(const void *ctx, size_t index),
                                              const void *ctx);
void fortran_signature_label_free(FortranSignatureLabel *label);
Str fortran_signature_note(StrView summary, StrView kind, StrView spelling);
Str fortran_signature_passed_dummy(StrView pass, StrView first_dummy);

typedef struct FortranArgumentDocs {
    const void *ctx;
    size_t count;
    StrView (*name)(const void *ctx, size_t index);
    void (*describe)(const void *ctx, StrView name, Str *description, bool *optional);
} FortranArgumentDocs;

Str fortran_signature_argument_docs(const FortranArgumentDocs *arguments, StrView skipped, StrView returns);

#ifdef __cplusplus
}
#endif
#endif
