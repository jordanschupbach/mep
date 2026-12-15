#ifndef MEP_OBJC_LSP_FORMAT_EDITS_H
#define MEP_OBJC_LSP_FORMAT_EDITS_H

#include "objc_lsp_navigation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcFormatEdit {
    ObjcNavRange range;
    Str text;
} ObjcFormatEdit;

typedef ARRAY(ObjcFormatEdit) ObjcFormatEdits;

// Pairs original byte ranges with lines returned by clang-format.
ObjcFormatEdits objc_format_edits(const StrView *original, size_t count, StrView formatted);
ObjcFormatEdits objc_format_document(const StrView *lines, size_t count, StrView path, Str *error);
void objc_format_edits_free(ObjcFormatEdits *edits);

#ifdef __cplusplus
}
#endif
#endif
