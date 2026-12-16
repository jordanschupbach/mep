#ifndef MEP_CSHARP_GREEN_NODE_H
#define MEP_CSHARP_GREEN_NODE_H

#include "csharp_syntax_arena.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uchar.h>

enum { CS_GREEN_NODE, CS_GREEN_LIST, CS_GREEN_TOKEN, CS_GREEN_TRIVIA };

typedef struct {
    const char16_t* data;
    size_t size;
} CsGreenText;

typedef struct CsGreenDiagnostic {
    int offset;
    int width;
    uint16_t code;
    uint8_t arg_count;
    CsGreenText args[4];
} CsGreenDiagnostic;

typedef struct CsGreenNode {
    uint16_t kind;
    uint8_t type;
    uint16_t flags;
    uint8_t bool_fields;
    int full_width;
    int slot_count;
    struct CsGreenNode** slots;
    uint16_t contextual_kind;
    CsGreenText text;
    CsGreenText value_text;
    struct CsGreenNode* leading;
    struct CsGreenNode* trailing;
    const struct CsGreenLiteralValue* value;
    const struct CsGreenDiagnostic* diags;
    int diag_count;

} CsGreenNode;

const CsGreenNode* cs_green_terminal(const CsGreenNode* node, bool last, bool skip_missing);
int cs_green_trivia_width(const CsGreenNode* node, bool trailing);
bool cs_green_preorder(CsGreenNode* root, CsSyntaxBuilder* output);
bool cs_green_list_any(const CsGreenNode* list, uint16_t kind);
bool cs_green_builder_any(const CsSyntaxBuilder* builder, uint16_t kind);
bool cs_green_builder_add(CsSyntaxBuilder* builder, CsGreenNode* item);
bool cs_green_builder_add_range(CsSyntaxBuilder* builder, CsGreenNode* list, int offset, int end);
bool cs_green_builder_append(CsSyntaxBuilder* builder, const CsSyntaxBuilder* source);
bool cs_green_builder_list(CsSyntaxArena* arena, const CsSyntaxBuilder* builder, CsGreenNode** result);

CsGreenNode* cs_green_make_slots(CsSyntaxArena* arena, uint16_t kind, bool list,
                                 CsGreenNode* const* slots, int count);
CsGreenNode* cs_green_make_trivia(CsSyntaxArena* arena, uint16_t kind, CsGreenText text);
CsGreenNode* cs_green_space(void);
CsGreenNode* cs_green_make_comment(CsSyntaxArena* arena, CsGreenText text);
CsGreenNode* cs_green_default_token(CsSyntaxArena* arena, uint16_t kind, CsGreenNode* leading,
                                    CsGreenNode* trailing);
CsGreenNode* cs_green_missing_token(CsSyntaxArena* arena, uint16_t kind, CsGreenNode* leading,
                                    CsGreenNode* trailing);
CsGreenNode* cs_green_text_token(CsSyntaxArena* arena, uint16_t kind, CsGreenText text, CsGreenText value,
                                 CsGreenNode* leading, CsGreenNode* trailing);
CsGreenNode* cs_green_identifier(CsSyntaxArena* arena, uint16_t contextual_kind, CsGreenText text, CsGreenText value,
                                 CsGreenNode* leading, CsGreenNode* trailing);
CsGreenNode* cs_green_value_token(CsSyntaxArena* arena, uint16_t kind, CsGreenText text, CsGreenText value,
                                  const void* literal, CsGreenNode* leading, CsGreenNode* trailing);
CsGreenNode* cs_green_replace_trivia(CsSyntaxArena* arena, const CsGreenNode* token, CsGreenNode* trivia,
                                     bool trailing);
CsGreenNode* cs_green_replace_slot(CsSyntaxArena* arena, const CsGreenNode* node, int index, CsGreenNode* child,
                                   size_t diagnostic_size, size_t diagnostic_alignment);
CsGreenNode* cs_green_with_diagnostics(CsSyntaxArena* arena, const CsGreenNode* node, const void* records,
                                       int count, const void* extra, size_t record_size, size_t alignment);

#endif
