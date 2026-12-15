#ifndef MEP_NIX_FORMAT_LAYOUT_H
#define MEP_NIX_FORMAT_LAYOUT_H

#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixLayoutKind { NIX_LAYOUT_TEXT, NIX_LAYOUT_SPACING, NIX_LAYOUT_GROUP } NixLayoutKind;
typedef enum NixLayoutSpacing {
    NIX_SOFTBREAK, NIX_BREAK, NIX_HARDSPACE, NIX_SOFTSPACE, NIX_SPACE, NIX_HARDLINE, NIX_EMPTYLINE, NIX_NEWLINES,
} NixLayoutSpacing;
typedef enum NixLayoutGroup { NIX_GROUP_REGULAR, NIX_GROUP_PRIORITY, NIX_GROUP_TRANSPARENT } NixLayoutGroup;
typedef enum NixLayoutText {
    NIX_TEXT_REGULAR, NIX_TEXT_COMMENT, NIX_TEXT_TRAILING_COMMENT, NIX_TEXT_TRAILING,
} NixLayoutText;

typedef struct NixLayoutElem NixLayoutElem;
typedef struct NixLayoutDoc {
    const NixLayoutElem *items;
    size_t len;
} NixLayoutDoc;

struct NixLayoutElem {
    NixLayoutKind kind;
    NixLayoutText tann;
    NixLayoutSpacing sp;
    NixLayoutGroup group;
    int n, nest, offset;
    StrView text;
    NixLayoutDoc kids;
};

typedef struct NixLayoutBuilder {
    Arena *arena;
    NixLayoutDoc doc;
    size_t capacity;
} NixLayoutBuilder;

// Appends elements in order. A builder can borrow an existing document
// with capacity zero. The arena owns all allocated storage.
void nix_layout_append(NixLayoutBuilder *builder, NixLayoutDoc suffix);
NixLayoutDoc nix_layout_nest(Arena *arena, NixLayoutDoc doc, int nest_delta, int offset_delta);

// Normalizes spacings and group boundaries. New arrays and joined text
// belong to arena; unchanged text borrows from doc.
NixLayoutDoc nix_layout_fixup(Arena *arena, NixLayoutDoc doc);

int nix_layout_text_width(StrView text);
Str nix_layout_render(NixLayoutDoc doc, int width, int indent);
Str nix_layout_dump(NixLayoutDoc doc);

// Flattens a document while it fits the optional width. The result array
// belongs to arena and its text views borrow from doc.
bool nix_layout_compact(Arena *arena, NixLayoutDoc doc, const int *limit, NixLayoutDoc *out);

#ifdef __cplusplus
}
#endif
#endif
