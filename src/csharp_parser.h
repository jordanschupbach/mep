#ifndef MEP_CSHARP_PARSER_H
#define MEP_CSHARP_PARSER_H

// Parsing C#: mep's translation of Roslyn's lexer and parser (see
// csharp_syntax.h) behind one call, and a red layer over the green tree --
// parents, positions, tokens and trivia -- for the language server and the
// formatter.
//
//
// The tree is exactly the one Roslyn's CSharpSyntaxTree.ParseText builds
// (C# preview, DocumentationMode.Parse, no preprocessor symbols): the same
// node kinds, spans, missing tokens, skipped-token trivia and syntax errors.
// Positions are UTF-16 offsets, as Roslyn's; the source index and
// cs_source_line_col translate for callers working in UTF-8.

#include "csharp_parse_driver.h"
#include "csharp_tree_diagnostics.h"

static inline CsSyntaxKind cs_kind(const CsPositionedNode *n) {
    return n ? n->green->kind : CS_SYNTAX_KIND_None;
}
static inline bool cs_is_token(const CsPositionedNode *n) {
    return n && n->green->type == CS_GREEN_TOKEN;
}
static inline bool cs_is_missing(const CsPositionedNode *n) {
    return n && !(n->green->flags & CS_GREEN_NOT_MISSING);
}
static inline CsTextSpan cs_span(const CsPositionedNode *n) {
    if (!n) return (CsTextSpan){0};
    return (CsTextSpan){n->position + cs_green_trivia_width(n->green, false),
                        n->position + n->green->full_width - cs_green_trivia_width(n->green, true)};
}
static inline CsTextSpan cs_full_span(const CsPositionedNode *n) {
    return n ? (CsTextSpan){n->position, n->position + n->green->full_width} : (CsTextSpan){0};
}
static inline CsPositionedChildren cs_field_items(const CsPositionedNode *n, CsSyntaxField f) {
    if (!n || cs_is_token(n)) return (CsPositionedChildren){0};
    CsTreeFieldRange r = cs_tree_field_range(n->green, (unsigned)f, n->children.count);
    return (CsPositionedChildren){r.count ? n->children.items + r.first : NULL, r.count};
}
static inline const CsPositionedNode *cs_field(const CsPositionedNode *n, CsSyntaxField f) {
    CsPositionedChildren items = cs_field_items(n, f);
    return items.count ? items.items[0] : NULL;
}
static inline const CsPositionedNode *cs_find_token(const CsParsedTree *t, int position, bool left) {
    return cs_tree_find_token(&cs_tree_token_reader, t->tokens.data, t->tokens.count, position, left);
}
static inline CsGreenText cs_source_text(const CsParsedTree *t) {
    return (CsGreenText){t->source.text, t->source.length};
}
static inline CsGreenText cs_source_slice(const CsParsedTree *t, CsTextSpan span) {
    return cs_text_slice(cs_source_text(t), (size_t)span.start, (size_t)(span.end - span.start));
}
bool cs_parse_language_utf16(CsParsedTree *tree, CsGreenText text);
#endif
