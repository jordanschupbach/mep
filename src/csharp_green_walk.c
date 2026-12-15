#include "csharp_green_walk.h"
#include "csharp_green_node.h"
#include "csharp_syntax_metadata.h"

#include <stddef.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static CsGreenNode* cs_green_node_new(CsSyntaxArena* arena) {
    CsGreenNode* node = cs_syntax_arena_alloc(arena, sizeof(*node), _Alignof(CsGreenNode));
    if (node) *node = (CsGreenNode){0};
    return node;
}

static CsGreenNode* cs_green_node_clone(CsSyntaxArena* arena, const CsGreenNode* node) {
    return cs_syntax_arena_copy(arena, node, 1, sizeof(*node), _Alignof(CsGreenNode));
}

const CsGreenNode* cs_green_terminal(const CsGreenNode* node, bool last, bool skip_missing) {
    if (!node) return NULL;
    do {
        const CsGreenNode* terminal = NULL;
        for (int offset = 0; offset < node->slot_count; ++offset) {
            const int index = last ? node->slot_count - 1 - offset : offset;
            const CsGreenNode* child = node->slots[index];
            if (child && (!skip_missing || (child->flags & CS_GREEN_NOT_MISSING))) {
                terminal = child;
                break;
            }
        }
        node = terminal;
    } while (node && node->slot_count > 0);
    return node;
}

int cs_green_trivia_width(const CsGreenNode* node, bool trailing) {
    if (node->type != CS_GREEN_TOKEN) {
        if (node->type == CS_GREEN_TRIVIA || !node->full_width) return 0;
        node = cs_green_terminal(node, trailing, false);
        if (!node || node->type != CS_GREEN_TOKEN) return 0;
    }
    const CsGreenNode* trivia = trailing ? node->trailing : node->leading;
    return trivia ? trivia->full_width : 0;
}

static bool push_node(CsSyntaxBuilder* builder, CsGreenNode* node) {
    CsGreenNode** slot = cs_syntax_builder_append(builder, sizeof(*slot));
    if (!slot) return false;
    *slot = node;
    return true;
}

static bool push_children(CsSyntaxBuilder* stack, const CsGreenNode* node) {
    for (int i = node->slot_count; i > 0;) {
        CsGreenNode* child = node->slots[--i];
        if (!child) continue;
        if (child->type != CS_GREEN_LIST) {
            if (!push_node(stack, child)) return false;
            continue;
        }
        /* ChildNodesAndTokens flattens each immediate list by one level. */
        for (int j = child->slot_count; j > 0;) {
            CsGreenNode* item = child->slots[--j];
            if (item && !push_node(stack, item)) return false;
        }
    }
    return true;
}

bool cs_green_preorder(CsGreenNode* root, CsSyntaxBuilder* output) {
    if (!root) return true;
    CsSyntaxBuilder stack = {0};
    bool ok = push_node(&stack, root);
    while (ok && stack.count) {
        CsGreenNode* node = ((CsGreenNode**)stack.data)[--stack.count];
        ok = push_node(output, node) && (node->type == CS_GREEN_TOKEN || push_children(&stack, node));
    }
    free(stack.data);
    return ok;
}

bool cs_green_builder_add(CsSyntaxBuilder* builder, CsGreenNode* item) {
    if (!item) return true;
    if (item->type != CS_GREEN_LIST) return push_node(builder, item);
    for (int i = 0; i < item->slot_count; ++i) {
        if (!cs_green_builder_add(builder, item->slots[i])) return false;
    }
    return true;
}

bool cs_green_list_any(const CsGreenNode* list, uint16_t kind) {
    if (!list) return false;
    if (list->type != CS_GREEN_LIST) return list->kind == kind;
    for (int i = 0; i < list->slot_count; ++i) {
        if (list->slots[i] && list->slots[i]->kind == kind) return true;
    }
    return false;
}

bool cs_green_builder_any(const CsSyntaxBuilder* builder, uint16_t kind) {
    CsGreenNode* const* items = builder->data;
    for (size_t i = 0; i < builder->count; ++i) {
        if (items[i]->kind == kind) return true;
    }
    return false;
}

bool cs_green_builder_add_range(CsSyntaxBuilder* builder, CsGreenNode* list, int offset, int end) {
    if (!list || offset >= end) return true;
    const bool has_slots = list->type == CS_GREEN_LIST;
    for (int i = offset; i < end; ++i) {
        CsGreenNode* item = has_slots ? list->slots[i] : list;
        if (!cs_green_builder_add(builder, item)) return false;
    }
    return true;
}

bool cs_green_builder_append(CsSyntaxBuilder* builder, const CsSyntaxBuilder* source) {
    if (!source) return true;
    const size_t count = source->count;
    for (size_t i = 0; i < count; ++i) {
        /* Appending to the same builder may relocate the buffer. */
        CsGreenNode* item = ((CsGreenNode**)source->data)[i];
        if (!cs_green_builder_add(builder, item)) return false;
    }
    return true;
}

int cs_green_separated_range_end(int count, int slots) {
    return count > slots / 2 ? slots : count * 2;
}

bool cs_green_builder_list(CsSyntaxArena* arena, const CsSyntaxBuilder* builder, CsGreenNode** result) {
    const size_t count = builder ? builder->count : 0;
    if (count <= 1) {
        *result = count ? ((CsGreenNode**)builder->data)[0] : NULL;
        return true;
    }
    if (count > INT_MAX) return false;
    *result = cs_green_make_slots(arena, CS_SYNTAX_KIND_List, true, builder->data, (int)count);
    return *result != NULL;
}

CsGreenMetadata cs_green_merge_metadata(CsGreenMetadata parent, CsGreenMetadata child, uint16_t inherit_mask) {
    parent.width += child.width;
    parent.flags |= child.flags & inherit_mask;
    return parent;
}

uint16_t cs_green_node_flags(uint16_t kind, bool list, uint16_t inherited) {
    if (list) return inherited;
    const CsSyntaxNodeInfo* info = cs_factory_node_info((CsSyntaxKind)kind);
    if (!info || !info->structured) return inherited;

    uint16_t flags = inherited | CS_GREEN_STRUCTURED_TRIVIA;
    if (kind == CS_SYNTAX_KIND_SkippedTokensTrivia) flags |= CS_GREEN_SKIPPED_TEXT;
    if (info->directive) flags |= CS_GREEN_DIRECTIVES;
    return flags;
}

CsGreenMetadata cs_green_trivia_metadata(uint16_t kind, int text_width) {
    const uint16_t flags = kind == CS_SYNTAX_KIND_SkippedTokensTrivia ? CS_GREEN_SKIPPED_TEXT : 0;
    return (CsGreenMetadata){text_width, flags};
}

CsGreenMetadata cs_green_token_metadata(int text_width, bool missing, bool diagnostics,
                                        CsGreenMetadata leading, CsGreenMetadata trailing) {
    CsGreenMetadata token = {text_width, (uint16_t)(missing ? 0 : CS_GREEN_NOT_MISSING)};
    if (diagnostics) token.flags |= CS_GREEN_DIAGNOSTICS;
    token = cs_green_merge_metadata(token, leading, CS_GREEN_INHERIT_MASK);
    token = cs_green_merge_metadata(token, trailing, CS_GREEN_INHERIT_MASK);
    if (missing) token.flags &= (uint16_t)~CS_GREEN_NOT_MISSING;
    return token;
}

static CsGreenMetadata node_metadata(const CsGreenNode* node) {
    return node ? (CsGreenMetadata){node->full_width, node->flags} : (CsGreenMetadata){0};
}

static void set_token_trivia(CsGreenNode* token, CsGreenNode* leading, CsGreenNode* trailing, bool missing) {
    token->leading = leading;
    token->trailing = trailing;
    const CsGreenMetadata metadata = cs_green_token_metadata((int)token->text.size, missing, token->diag_count > 0,
                                                              node_metadata(leading), node_metadata(trailing));
    token->full_width = metadata.width;
    token->flags = metadata.flags;
}

static CsGreenNode* make_slots(CsSyntaxArena* arena, uint16_t kind, bool list, CsGreenNode* const* slots,
                               int count, int replaced_index, CsGreenNode* replacement) {
    CsGreenNode* node = cs_green_node_new(arena);
    if (!node) return NULL;
    node->kind = kind;
    node->type = list ? CS_GREEN_LIST : CS_GREEN_NODE;
    node->slot_count = count;
    if (count > 0) {
        node->slots = cs_syntax_arena_alloc(arena, (size_t)count * sizeof(*node->slots), _Alignof(CsGreenNode*));
        if (!node->slots) return NULL;
    }
    CsGreenMetadata total = {0};
    for (int i = 0; i < count; ++i) {
        CsGreenNode* child = i == replaced_index ? replacement : slots[i];
        node->slots[i] = child;
        total = cs_green_merge_metadata(total, node_metadata(child), CS_GREEN_INHERIT_MASK);
    }
    node->full_width = total.width;
    node->flags = cs_green_node_flags(kind, list, total.flags);
    return node;
}

CsGreenNode* cs_green_make_slots(CsSyntaxArena* arena, uint16_t kind, bool list,
                                 CsGreenNode* const* slots, int count) {
    return make_slots(arena, kind, list, slots, count, -1, NULL);
}

CsGreenNode* cs_green_make_trivia(CsSyntaxArena* arena, uint16_t kind, CsGreenText text) {
    CsGreenNode* node = cs_green_node_new(arena);
    if (!node) return NULL;
    const CsGreenMetadata metadata = cs_green_trivia_metadata(kind, (int)text.size);
    node->kind = kind;
    node->type = CS_GREEN_TRIVIA;
    node->text = text;
    node->full_width = metadata.width;
    node->flags = metadata.flags;
    return node;
}

static CsGreenNode* make_token(CsSyntaxArena* arena, uint16_t kind, CsGreenText text, CsGreenText value,
                                 CsGreenNode* leading, CsGreenNode* trailing, bool missing) {
    CsGreenNode* node = cs_green_node_new(arena);
    if (!node) return NULL;
    node->kind = kind;
    node->contextual_kind = kind;
    node->type = CS_GREEN_TOKEN;
    node->text = text;
    node->value_text = value;
    set_token_trivia(node, leading, trailing, missing);
    return node;
}

static bool attach_diagnostics(CsSyntaxArena* arena, CsGreenNode* node, const void* records, int count,
                                const void* extra, size_t record_size, size_t alignment) {
    const size_t total = (size_t)count + (extra != NULL);
    if (total == 0) {
        node->diags = NULL;
        node->diag_count = 0;
        return true;
    }
    if (total > SIZE_MAX / record_size) return false;
    unsigned char* copy = cs_syntax_arena_alloc(arena, total * record_size, alignment);
    if (!copy) return false;
    const size_t bytes = (size_t)count * record_size;
    if (bytes) memcpy(copy, records, bytes);
    if (extra) memcpy(copy + bytes, extra, record_size);
    node->diags = (const void*)copy;
    node->diag_count = (int)total;
    node->flags |= CS_GREEN_DIAGNOSTICS;
    return true;
}

CsGreenNode* cs_green_with_diagnostics(CsSyntaxArena* arena, const CsGreenNode* node, const void* records,
                                       int count, const void* extra, size_t record_size, size_t alignment) {
    CsGreenNode* copy = cs_green_node_clone(arena, node);
    if (!copy || !attach_diagnostics(arena, copy, records, count, extra, record_size, alignment)) return NULL;
    return copy;
}

CsGreenNode* cs_green_replace_trivia(CsSyntaxArena* arena, const CsGreenNode* token, CsGreenNode* trivia,
                                     bool trailing) {
    CsGreenNode* copy = cs_green_node_clone(arena, token);
    if (!copy) return NULL;
    set_token_trivia(copy, trailing ? token->leading : trivia, trailing ? trivia : token->trailing,
                     !(token->flags & CS_GREEN_NOT_MISSING));
    return copy;
}

CsGreenNode* cs_green_replace_slot(CsSyntaxArena* arena, const CsGreenNode* node, int index, CsGreenNode* child,
                                   size_t diagnostic_size, size_t diagnostic_alignment) {
    const bool list = node->type == CS_GREEN_LIST;
    CsGreenNode* copy = make_slots(arena, list ? CS_SYNTAX_KIND_List : node->kind, list, node->slots,
                                   node->slot_count, index, child);
    if (!copy) return NULL;
    if (node->diag_count > 0 && !attach_diagnostics(arena, copy, node->diags, node->diag_count, NULL,
                                                    diagnostic_size, diagnostic_alignment)) return NULL;
    return copy;
}

static bool has_fixed_text(uint16_t kind) {
    return kind >= CS_SYNTAX_KIND_TildeToken && kind <= CS_SYNTAX_KIND_EndOfFileToken;
}

CsGreenNode* cs_green_space(void) {
    static CsGreenNode space = {
        .kind = CS_SYNTAX_KIND_WhitespaceTrivia,
        .type = CS_GREEN_TRIVIA,
        .full_width = 1,
        .text = {u" ", 1},
    };
    return &space;
}

CsGreenNode* cs_green_make_comment(CsSyntaxArena* arena, CsGreenText text) {
    const bool multiline = text.size >= 2 && (text.data[0] == '/' || text.data[0] == '@') && text.data[1] == '*';
    const uint16_t kind = multiline ? CS_SYNTAX_KIND_MultiLineCommentTrivia : CS_SYNTAX_KIND_SingleLineCommentTrivia;
    return cs_green_make_trivia(arena, kind, text);
}

CsGreenNode* cs_green_missing_token(CsSyntaxArena* arena, uint16_t kind, CsGreenNode* leading,
                                    CsGreenNode* trailing) {
    const CsGreenText empty = {0};
    return make_token(arena, kind, empty, empty, leading, trailing, true);
}

CsGreenNode* cs_green_default_token(CsSyntaxArena* arena, uint16_t kind, CsGreenNode* leading,
                                    CsGreenNode* trailing) {
    if (!has_fixed_text(kind)) return cs_green_missing_token(arena, kind, leading, trailing);
    const CsFactText spelling = cs_fact_kind_text((CsSyntaxKind)kind);
    const CsGreenText text = {spelling.data, spelling.length};
    return make_token(arena, kind, text, text, leading, trailing, false);
}

static bool text_equal(CsGreenText left, CsGreenText right) {
    return left.size == right.size &&
           (!left.size || memcmp(left.data, right.data, left.size * sizeof(char16_t)) == 0);
}

CsGreenNode* cs_green_text_token(CsSyntaxArena* arena, uint16_t kind, CsGreenText text, CsGreenText value,
                                 CsGreenNode* leading, CsGreenNode* trailing) {
    if (has_fixed_text(kind)) {
        const CsFactText spelling = cs_fact_kind_text((CsSyntaxKind)kind);
        const CsGreenText fixed = {spelling.data, spelling.length};
        if (text_equal(text, fixed) && text_equal(value, fixed))
            return make_token(arena, kind, fixed, fixed, leading, trailing, false);
    }
    return make_token(arena, kind, text, value, leading, trailing, false);
}

CsGreenNode* cs_green_identifier(CsSyntaxArena* arena, uint16_t contextual_kind, CsGreenText text, CsGreenText value,
                                 CsGreenNode* leading, CsGreenNode* trailing) {
    CsGreenNode* node = make_token(arena, CS_SYNTAX_KIND_IdentifierToken, text, value, leading, trailing, false);
    if (node) node->contextual_kind = contextual_kind;
    return node;
}

CsGreenNode* cs_green_value_token(CsSyntaxArena* arena, uint16_t kind, CsGreenText text, CsGreenText value,
                                  const void* literal, CsGreenNode* leading, CsGreenNode* trailing) {
    CsGreenNode* node = make_token(arena, kind, text, value, leading, trailing, false);
    if (node) node->value = literal;
    return node;
}
