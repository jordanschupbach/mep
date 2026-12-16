// Construction and traversal of the immutable Roslyn-style green tree.
// The current arena is scoped to a single parse, including any nested lexers.
#include "csharp_syntax.h"
#include <stdlib.h>
#include <string.h>
#include <stdalign.h>

CsGreenNode *cs_node_require(CsGreenNode *n) {
    if (!n) abort();
    return n;
}
void *cs_node_alloc(size_t size, size_t alignment) {
    void *ptr = cs_syntax_arena_alloc(cs_syntax_current_arena(), size, alignment);
    if (!ptr) abort();
    return memset(ptr, 0, size);
}
CsGreenNode *cs_factory_allocate_node(CsSyntaxKind kind, CsGreenNode *const *slots, int count, unsigned flags) {
    CsGreenNode *node = cs_node_require(cs_green_make_slots(cs_syntax_current_arena(), kind, false, slots, count));
    node->bool_fields = (uint8_t)flags;
    return node;
}
CsGreenText cs_text_slice(CsGreenText text, size_t start, size_t count) {
    if (start > text.size) start = text.size;
    if (count > text.size - start) count = text.size - start;
    return (CsGreenText){text.data ? text.data + start : NULL, count};
}
bool cs_text_equal(CsGreenText a, CsGreenText b) {
    return a.size == b.size && (!a.size || memcmp(a.data, b.data, a.size * sizeof(char16_t)) == 0);
}
static void append_utf8(void *data, const char *bytes, size_t count) {
    str_append_n(data, bytes, count);
}
Str cs_text_utf8(CsGreenText text) {
    Str result = {0};
    cs_syntax_utf16_to_utf8(text.data, text.size, append_utf8, &result);
    return result;
}
CsGreenText cs_text_utf16(StrView text) {
    if (!text.len) return (CsGreenText){0};
    char16_t *data = cs_node_alloc(text.len * sizeof(*data), alignof(char16_t));
    return (CsGreenText){data, cs_syntax_utf8_to_utf16(text.ptr, text.len, data)};
}
CsGreenText cs_text_copy(CsGreenText text) {
    if (!text.size) return (CsGreenText){0};
    void *data =
        cs_syntax_arena_copy(cs_syntax_current_arena(), text.data, text.size, sizeof(char16_t), alignof(char16_t));
    if (!data) abort();
    return (CsGreenText){data, text.size};
}
CsGreenNode *cs_node_diagnostics(const CsGreenNode *n, const CsGreenDiagnostic *items, int count) {
    return cs_node_require(cs_green_with_diagnostics(cs_syntax_current_arena(), n, items, count, NULL,
                                                     sizeof(CsGreenDiagnostic), alignof(CsGreenDiagnostic)));
}
CsGreenNode *cs_node_diagnostic(const CsGreenNode *n, CsGreenDiagnostic extra) {
    return cs_node_require(cs_green_with_diagnostics(cs_syntax_current_arena(), n, n->diags, n->diag_count, &extra,
                                                     sizeof(CsGreenDiagnostic), alignof(CsGreenDiagnostic)));
}
CsGreenNode *cs_node_replace(const CsGreenNode *n, int slot, CsGreenNode *child) {
    return cs_node_require(cs_green_replace_slot(cs_syntax_current_arena(), n, slot, child, sizeof(CsGreenDiagnostic),
                                                 alignof(CsGreenDiagnostic)));
}
CsSyntaxBuilder *cs_list_builder(void) {
    CsSyntaxBuilder *b = cs_syntax_arena_new_builder(cs_syntax_current_arena());
    if (!b) abort();
    return b;
}
CsSyntaxBuilder *cs_list_acquire(CsSyntaxBuilderPool *pool) {
    CsSyntaxBuilder *b = cs_syntax_pool_acquire(pool);
    return b ? b : cs_list_builder();
}
CsSyntaxBuilder *cs_list_add(CsSyntaxBuilder *b, CsGreenNode *n) {
    if (!cs_green_builder_add(b, n)) abort();
    return b;
}
CsGreenNode *cs_list_build(const CsSyntaxBuilder *b) {
    if (!b) return NULL;
    CsGreenNode *n = NULL;
    if (!cs_green_builder_list(cs_syntax_current_arena(), b, &n)) abort();
    return n;
}
CsGreenNode *cs_list_release(CsSyntaxBuilderPool *pool, CsSyntaxBuilder *b) {
    CsGreenNode *n = cs_list_build(b);
    cs_syntax_pool_release(pool, b);
    return n;
}
