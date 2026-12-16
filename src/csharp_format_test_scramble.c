// Perturb gaps between tokens and keep only edits preserving the parse signature.
#include "csharp_parser.h"
#include "csharp_format_test_scramble.h"
#include "base/array.h"
#include "base/umap.h"
#include <stdlib.h>
#include <string.h>

static void signature_trivia(StrList *parts, CsPositionedTriviaRange range) {
    for (size_t i = 0; i < range.count; ++i)
        cs_scramble_signature_trivia(parts, range.items[i].green->kind);
}
void cs_format_scramble_signature(StrView source, StrList *parts) {
    CsParsedTree tree = {0};
    if (!cs_parse_language_utf8(&tree, source.ptr, source.len)) abort();
    const CsPositionedNode *const *tokens = tree.tokens.data;
    for (size_t i = 0; i < tree.tokens.count; ++i) {
        const CsPositionedNode *n = tokens[i];
        Str text = cs_text_utf8(n->green->text);
        cs_scramble_signature_token(parts, cs_kind(n), str_view(&text));
        str_free(&text);
        signature_trivia(parts, n->leading);
        signature_trivia(parts, n->trailing);
    }
    for (size_t i = 0; i < tree.diagnostics.count; ++i) {
        char id[CS_SYNTAX_ERROR_ID_CAPACITY];
        cs_syntax_error_id(((CsTreeDiagnostic *)tree.diagnostics.data)[i].code, id);
        cs_scramble_signature_error(parts, sv_from_cstr(id));
    }
    cs_parsed_tree_free(&tree);
}
unsigned long long cs_format_scramble_path_hash(const char *path) {
    return umap_hash_bytes(path, strlen(path));
}
static void summarize(CsPositionedTriviaRange range, int *lines, bool *nonspace) {
    for (size_t i = 0; i < range.count; i++) {
        CsSyntaxKind kind = range.items[i].green->kind;
        if (kind == CS_SYNTAX_KIND_EndOfLineTrivia)
            ++*lines;
        else if (kind != CS_SYNTAX_KIND_WhitespaceTrivia)
            *nonspace = true;
    }
}
typedef ARRAY(char16_t) Units;
static void append(void *data, const char16_t *text, size_t size) {
    if (!size) return;
    Units *u = data;
    size_t offset = u->len;
    array_resize(u, offset + size);
    memcpy(u->items + offset, text, size * sizeof(*text));
}
bool cs_format_scramble_try(StrView source, const StrList *signature, unsigned long long *seed, int level,
                            Str *result) {
    CsParsedTree tree = {0};
    if (!cs_parse_language_utf8(&tree, source.ptr, source.len)) abort();
    ARRAY(CsScrambleToken) views = ARRAY_INIT;
    const CsPositionedNode *const *tokens = tree.tokens.data;
    for (size_t i = 0; i < tree.tokens.count; ++i) {
        const CsPositionedNode *n = tokens[i];
        CsTextSpan span = cs_span(n);
        CsGreenText token = n->green->text;
        CsScrambleToken view = {cs_kind(n),
                                cs_kind(n->parent),
                                span.start,
                                span.end,
                                !token.size,
                                token.size ? token.data[0] : ' ',
                                token.size ? token.data[token.size - 1] : ' ',
                                0,
                                0,
                                false,
                                false};
        summarize(n->leading, &view.leading_eols, &view.leading_nonspace);
        summarize(n->trailing, &view.trailing_eols, &view.trailing_nonspace);
        array_push(&views, view);
    }
    Units out = ARRAY_INIT;
    cs_format_scramble_text(tree.source.text, tree.source.length, views.items, views.len, seed, level, &out, append);
    array_free(&views);
    cs_parsed_tree_free(&tree);
    Str candidate = cs_text_utf8((CsGreenText){out.items, out.len});
    array_free(&out);
    StrList actual = STRLIST_INIT;
    cs_format_scramble_signature(str_view(&candidate), &actual);
    bool same = cs_scramble_signatures_equal(signature, &actual);
    strlist_free(&actual);
    if (same) {
        size_t length = source.len;
        if (cs_parse_without_bom(source.ptr, &length) != source.ptr) str_append_n(result, source.ptr, 3);
        str_append(result, str_view(&candidate));
    }
    str_free(&candidate);
    return same;
}
