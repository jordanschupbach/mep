#ifndef RUST_FORMAT_ATTR_CORE_H
#define RUST_FORMAT_ATTR_CORE_H

#include "rust_format_text.h"
#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { bool before, after; } RustFormatAttrSpacing;
RustFormatAttrSpacing rust_format_attr_spacing(StrView gap);
void rust_format_spell_derive(Str* out, StrView prefix, StrView items, StrView inner, StrView outer,
                              size_t inline_width);

enum { RUST_ATTR_REGULAR, RUST_ATTR_DOC, RUST_ATTR_DERIVE };
typedef struct {
    uint8_t (*kind)(void* context, size_t index);
    StrView (*gap)(void* context, size_t after);
    bool (*rewrite)(void* context, size_t start, size_t count, uint8_t kind, Str* out);
    bool (*recover)(void* context, size_t after, StrView* comment);
} RustFormatAttrRewriteOps;
bool rust_format_rewrite_attrs(Str* out, size_t count, bool merge_derives, StrView indent,
                               const RustFormatAttrRewriteOps* ops, void* context);

typedef uint8_t (*RustFormatMetaTokenAt)(const void* context, uint32_t index);
typedef void (*RustFormatMetaSegment)(void* context, uint32_t index, bool root);
bool rust_format_meta_path(uint32_t* index, uint32_t end, RustFormatMetaTokenAt token,
                           RustFormatMetaSegment segment, void* context);
bool rust_format_meta_open(uint8_t token);
bool rust_format_meta_close(uint8_t token);
bool rust_format_meta_literal(uint8_t kind, StrView symbol, StrView suffix);

typedef bool (*RustFormatMetaListItem)(void* context, uint32_t* index, uint32_t end);
bool rust_format_meta_list(uint32_t start, uint32_t end, RustFormatMetaTokenAt token,
                           RustFormatMetaListItem item, void* context);
typedef struct {
    RustFormatMetaTokenAt token;
    uint32_t (*tree_end)(void* context, uint32_t index);
    bool (*list)(void* context, uint32_t open, uint32_t end);
    bool (*value)(void* context, uint32_t index);
} RustFormatMetaValueOps;
enum { RUST_META_WORD, RUST_META_LIST, RUST_META_VALUE, RUST_META_INVALID };
uint8_t rust_format_meta_value(uint32_t* index, uint32_t end, const RustFormatMetaValueOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
