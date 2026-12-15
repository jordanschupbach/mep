#ifndef MEP_CRYSTAL_LSP_POSITIONS_H
#define MEP_CRYSTAL_LSP_POSITIONS_H

#include "crystal_ast_storage.h"
#include "crystal_lsp_diagnostics.h"
#include "crystal_lsp_project.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef StrView (*CrystalPositionLine)(const void* context, size_t index);
typedef CrystalDiagRange (*CrystalPositionRange)(const void* context, size_t index);
int crystal_lsp_byte_column(StrView line, int column);
bool crystal_lsp_position_before(int line, int column, int other_line, int other_column);
bool crystal_lsp_range_contains(CrystalDiagRange range, int line, int column);
CrystalDiagRange crystal_lsp_location_range(CrystalAstLocation start, CrystalAstLocation end,
                                           size_t count, CrystalPositionLine line_at, const void* context);
CrystalDiagRange crystal_lsp_range_at(CrystalAstLocation start, int chars,
                                     size_t count, CrystalPositionLine line_at, const void* context);
CrystalDiagRange crystal_lsp_argument_range(CrystalAstLocation start, StrView name, StrView external,
                                           size_t count, CrystalPositionLine line_at, const void* context);
int crystal_lsp_scope_at(size_t count, CrystalPositionRange scope_at, const void* context, int line, int column);

typedef enum { CRYSTAL_TARGET_NONE, CRYSTAL_TARGET_LOCAL, CRYSTAL_TARGET_NAME } CrystalTargetKind;
typedef struct {
    CrystalTargetKind kind;
    size_t index;
    CrystalDiagRange range;
} CrystalCursorTarget;
CrystalCursorTarget crystal_lsp_cursor_target(int line, int column, size_t local_count, size_t name_count,
                                              CrystalPositionRange local_at, CrystalPositionRange name_at,
                                              const void* context);

typedef struct {
    int start, end, prefix_start, prefix_end, before_col;
    char before;
} CrystalCursorWord;
bool crystal_lsp_identifier_byte(unsigned char byte);
CrystalCursorWord crystal_lsp_cursor_word(StrView line, int column);

StrView crystal_lsp_receiver_text(StrView line, int end);
typedef struct {
    int line, name_start, commas;
    StrView name, receiver;
    bool has_receiver;
} CrystalSignatureSite;
bool crystal_lsp_signature_site(size_t count, CrystalPositionLine line_at, const void* context,
                                int line, int column, CrystalSignatureSite* site);

typedef void (*CrystalSignaturePart)(void* context, StrView part);
StrView crystal_lsp_signature_params(StrView signature);
void crystal_lsp_split_nested_commas(StrView input, CrystalSignaturePart emit, void* context);

typedef struct { StrView label, documentation, parameters; } CrystalSignatureRow;
typedef void (*CrystalSignatureBegin)(void* context, StrView label, StrView documentation);
typedef struct {
    CrystalSignatureRow (*read)(const void* context, size_t index);
    CrystalSignatureBegin begin;
    CrystalSignaturePart parameter;
} CrystalSignatureOps;
int crystal_lsp_render_signatures(size_t count, int active_parameter, const CrystalSignatureOps* ops, void* context);

bool crystal_lsp_document_signatures(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                     CrystalSignatureBegin begin, CrystalSignaturePart parameter, void* context,
                                     int* active_signature, int* active_parameter);

typedef struct { StrView name, type; } CrystalMethodReturn;
typedef CrystalMethodReturn (*CrystalMethodReturnRead)(const void* context, size_t index);
void crystal_lsp_method_return(Str* output, StrView type, StrView name, bool class_side,
                               size_t count, CrystalMethodReturnRead read, const void* context);

typedef struct {
    void (*initial_name)(void* context, Str* output, StrView name, bool member);
    void (*method_return)(void* context, Str* output, StrView type, StrView method, bool class_side);
} CrystalReceiverOps;
bool crystal_lsp_resolve_receiver(Str* output, StrView text, const CrystalReceiverOps* ops, void* context);

typedef enum {
    CRYSTAL_RENAME_LOCAL, CRYSTAL_RENAME_METHOD, CRYSTAL_RENAME_PATH,
    CRYSTAL_RENAME_INSTANCE, CRYSTAL_RENAME_CLASS
} CrystalRenameKind;
bool crystal_lsp_rename_name(StrView name, CrystalRenameKind kind, size_t* add_sigils);

#ifdef __cplusplus
}
#endif

#endif
