#ifndef MEP_CSHARP_SYNTAX_METADATA_H
#define MEP_CSHARP_SYNTAX_METADATA_H

#include "csharp_syntax_kind_facts.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
#define CS_FIELD(name) CS_FIELD_##name,
#include "csharp_syntax_fields.inc"
#undef CS_FIELD
    CS_FIELD_Count
} CsSyntaxField;

typedef struct {
    CsSyntaxKind kind;
    const char* class_name;
    bool structured;
    bool directive;
    const uint16_t* fields;
    size_t field_count;
} CsSyntaxNodeInfo;

const char* cs_factory_field_name(unsigned field);
const CsSyntaxNodeInfo* cs_factory_node_info(CsSyntaxKind kind);
const CsSyntaxNodeInfo* cs_factory_nodes(size_t* count);
int cs_factory_field_slot(CsSyntaxKind kind, unsigned field);
bool cs_factory_kind_derives_from(CsSyntaxKind kind, const char* base);

#ifdef __cplusplus
}
#endif

#endif
