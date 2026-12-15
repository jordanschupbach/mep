#include "csharp_tree_positions.h"
#include "csharp_syntax_metadata.h"
#include "csharp_parse_driver.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    const CsGreenNode* parent;
    const CsGreenNode* list;
    int slot;
    int item;
    int position;
    int index;
} CsTreeChildCursor;

static bool cs_tree_next_child(CsTreeChildCursor* cursor, CsTreePosition* child) {
    for (;;) {
        const CsGreenNode* green;
        if (cursor->list) {
            if (cursor->item == cursor->list->slot_count) {
                cursor->list = NULL;
                continue;
            }
            green = cursor->list->slots[cursor->item++];
        } else {
            if (cursor->slot == cursor->parent->slot_count) return false;
            green = cursor->parent->slots[cursor->slot++];
            if (green && green->type == CS_GREEN_LIST) {
                cursor->list = green;
                cursor->item = 0;
                continue;
            }
        }
        if (!green) continue;
        *child = (CsTreePosition){green, cursor->position, cursor->index++};
        cursor->position += green->full_width;
        return true;
    }
}

static const CsGreenNode* trivia_root(const CsGreenNode* token, bool trailing) {
    return trailing ? token->trailing : token->leading;
}

static int cs_tree_trivia_count(const CsGreenNode* token, bool trailing) {
    const CsGreenNode* root = trivia_root(token, trailing);
    if (!root) return 0;
    return root->type == CS_GREEN_LIST ? root->slot_count : 1;
}

static CsTreePosition cs_tree_next_trivia(const CsGreenNode* token, bool trailing, int index, int* position) {
    const CsGreenNode* root = trivia_root(token, trailing);
    const CsGreenNode* green = root->type == CS_GREEN_LIST ? root->slots[index] : root;
    const CsTreePosition result = {green, *position, index};
    *position += green->full_width;
    return result;
}

static int cs_tree_trailing_start(const CsGreenNode* token, int position) {
    return position + (token->leading ? token->leading->full_width : 0) + (int)token->text.size;
}


typedef struct {
    CsSyntaxArena* arena;
    CsSyntaxBuilder* tokens;
} TreeBuild;

static CsPositionedNode* build_node(const TreeBuild* build, CsTreePosition position,
                                    CsPositionedNode* parent, CsPositionedTrivia* parent_trivia, bool in_trivia);

static bool build_trivia(const TreeBuild* build, CsTreePosition token, CsPositionedNode* node, bool trailing) {
    const int count = cs_tree_trivia_count(token.green, trailing);
    if (!count) return true;
    size_t size = (size_t)count;
    if (size > SIZE_MAX / sizeof(CsPositionedTrivia)) return false;
    CsPositionedTrivia* entries = cs_syntax_arena_alloc(build->arena, size * sizeof(*entries),
                                                        _Alignof(CsPositionedTrivia));
    if (!entries) return false;
    CsPositionedTriviaRange* range = trailing ? &node->trailing : &node->leading;
    *range = (CsPositionedTriviaRange){entries, size};
    int position = trailing ? cs_tree_trailing_start(token.green, token.position) : token.position;
    for (int i = 0; i < count; ++i) {
        CsTreePosition item = cs_tree_next_trivia(token.green, trailing, i, &position);
        CsPositionedTrivia* trivia = &entries[i];
        *trivia = (CsPositionedTrivia){item.green, item.position, node, NULL};
        if (item.green->type == CS_GREEN_NODE) {
            item.index = 0;
            trivia->structure = build_node(build, item, NULL, trivia, true);
            if (!trivia->structure) return false;
        }
    }
    return true;
}

static CsPositionedNode* build_node(const TreeBuild* build, CsTreePosition position,
                                    CsPositionedNode* parent, CsPositionedTrivia* parent_trivia, bool in_trivia) {
    CsPositionedNode* node = cs_syntax_arena_alloc(build->arena, sizeof(*node), _Alignof(CsPositionedNode));
    if (!node) return NULL;
    *node = (CsPositionedNode){
        .green = position.green, .parent = parent, .parent_trivia = parent_trivia,
        .position = position.position, .index = position.index,
    };
    if (position.green->type == CS_GREEN_TOKEN) {
        if (!in_trivia) {
            const void** token = cs_syntax_builder_append(build->tokens, sizeof(*token));
            if (!token) return NULL;
            *token = node;
        }
        if (!build_trivia(build, position, node, false) || !build_trivia(build, position, node, true)) return NULL;
    } else {
        const CsTreeChildCursor start = {.parent = position.green, .position = position.position};
        CsTreeChildCursor cursor = start;
        CsTreePosition child;
        size_t count = 0;
        while (cs_tree_next_child(&cursor, &child)) ++count;
        if (!count) return node;
        if (count > SIZE_MAX / sizeof(*node->children.items)) return NULL;
        const CsPositionedNode** children = cs_syntax_arena_alloc(build->arena, count * sizeof(*children),
                                                                 _Alignof(CsPositionedNode*));
        if (!children) return NULL;
        node->children = (CsPositionedChildren){children, count};
        cursor = start;
        for (size_t i = 0; cs_tree_next_child(&cursor, &child); ++i) {
            children[i] = build_node(build, child, node, NULL, in_trivia);
            if (!children[i]) return NULL;
        }
    }
    return node;
}

CsPositionedNode* cs_tree_build(const CsGreenNode* root, CsSyntaxArena* arena, CsSyntaxBuilder* tokens) {
    const TreeBuild build = {arena, tokens};
    return build_node(&build, (CsTreePosition){.green = root}, NULL, NULL, false);
}

CsSourceRange cs_tree_positioned_range(const CsSourceIndex* index, const CsPositionedNode* node) {
    if (!node) return (CsSourceRange){0};
    const CsGreenNode* green = node->green;
    int start = node->position + cs_green_trivia_width(green, false);
    int end = node->position + green->full_width - cs_green_trivia_width(green, true);
    return cs_source_range(index, start, end);
}

CsTreeNodeView cs_tree_positioned_view(const void* data) {
    const CsPositionedNode* node = data;
    return (CsTreeNodeView){node->green, node->parent, node->children.count, node->position, node->index};
}

const void* cs_tree_positioned_child(const void* data, size_t index) {
    const CsPositionedNode* node = data;
    return node->children.items[index];
}

static const void* positioned_token(const void* data, size_t index) {
    const void* const* tokens = data;
    return tokens[index];
}

const CsTreeReadOps cs_tree_node_reader = {cs_tree_positioned_view, cs_tree_positioned_child};
const CsTreeReadOps cs_tree_token_reader = {cs_tree_positioned_view, positioned_token};

CsTreeFieldRange cs_tree_field_range(const CsGreenNode* green, unsigned field, size_t child_count) {
    const int slot = cs_factory_field_slot((CsSyntaxKind)green->kind, field);
    if (slot < 0 || slot >= green->slot_count) return (CsTreeFieldRange){0};
    size_t first = 0;
    for (int i = 0; i <= slot; ++i) {
        const CsGreenNode* child = green->slots[i];
        if (!child) continue;
        const size_t count = child->type == CS_GREEN_LIST ? (size_t)child->slot_count : 1;
        if (i == slot && first < child_count) {
            const size_t available = child_count - first;
            return (CsTreeFieldRange){first, count < available ? count : available};
        }
        first += count;
    }
    return (CsTreeFieldRange){0};
}

const void* cs_tree_edge_token(const CsTreeReadOps* ops, const void* node, bool last) {
    while (node) {
        const CsTreeNodeView view = ops->view(node);
        if (view.green->type == CS_GREEN_TOKEN) return node;
        if (!view.child_count) return NULL;
        node = ops->child(node, last ? view.child_count - 1 : 0);
    }
    return NULL;
}

const void* cs_tree_step_token(const CsTreeReadOps* ops, const void* node, int direction) {
    while (node) {
        const CsTreeNodeView view = ops->view(node);
        if (!view.parent) return NULL;
        const CsTreeNodeView parent = ops->view(view.parent);
        node = view.parent;
        for (int i = view.index + direction; i >= 0 && (size_t)i < parent.child_count; i += direction) {
            const void* sibling = ops->child(view.parent, (size_t)i);
            const void* token = cs_tree_edge_token(ops, sibling, direction < 0);
            if (!token) continue;
            if (ops->view(token).green->flags & CS_GREEN_NOT_MISSING) return token;
            node = token;
            break;
        }
    }
    return NULL;
}

static const void* find_token(const CsTreeReadOps* ops, const void* context, size_t count, int position) {
    size_t first = 0;
    size_t last = count;
    while (first < last) {
        const size_t mid = first + (last - first) / 2;
        if (ops->view(ops->child(context, mid)).position <= position) first = mid + 1;
        else last = mid;
    }
    return ops->child(context, first ? first - 1 : 0);
}

const void* cs_tree_find_token(const CsTreeReadOps* ops, const void* context, size_t count,
                               int position, bool on_left) {
    if (!count) return NULL;
    const void* token = find_token(ops, context, count, position);
    if (!on_left || position <= 0) return token;
    const CsTreeNodeView view = ops->view(token);
    if (view.position + cs_green_trivia_width(view.green, false) < position) return token;
    const void* previous = find_token(ops, context, count, position - 1);
    const CsTreeNodeView prev = ops->view(previous);
    const int end = prev.position + prev.green->full_width - cs_green_trivia_width(prev.green, true);
    return end == position ? previous : token;
}

typedef struct {
    CsSyntaxTextSink write;
    void* context;
} DumpWriter;

static void dump_text(DumpWriter out, const char* text) {
    out.write(out.context, text, strlen(text));
}

static void dump_indent(DumpWriter out, size_t depth) {
    for (size_t i = 0; i < depth; ++i) out.write(out.context, "  ", 2);
}

static void dump_span(DumpWriter out, int start, int end) {
    char text[32];
    const int length = snprintf(text, sizeof(text), " %d %d", start, end);
    out.write(out.context, text, (size_t)length);
}

static void dump_node(DumpWriter out, const CsGreenNode* green, int position, size_t depth);

static void dump_trivia(DumpWriter out, const CsGreenNode* token, int position, size_t depth, bool trailing) {
    const int count = cs_tree_trivia_count(token, trailing);
    if (trailing) position = cs_tree_trailing_start(token, position);
    for (int i = 0; i < count; ++i) {
        const CsTreePosition item = cs_tree_next_trivia(token, trailing, i, &position);
        const bool structured = item.green->type == CS_GREEN_NODE;
        int start = item.position;
        int end = start + item.green->full_width;
        if (structured) {
            start += cs_green_trivia_width(item.green, false);
            end -= cs_green_trivia_width(item.green, true);
        }
        dump_indent(out, depth);
        out.write(out.context, trailing ? "R " : "L ", 2);
        dump_text(out, cs_syntax_kind_name(item.green->kind));
        dump_span(out, start, end);
        out.write(out.context, "\n", 1);
        if (structured) dump_node(out, item.green, item.position, depth + 1);
    }
}

static void dump_node(DumpWriter out, const CsGreenNode* green, int position, size_t depth) {
    const bool token = green->type == CS_GREEN_TOKEN;
    if (token) dump_trivia(out, green, position, depth, false);
    dump_indent(out, depth);
    out.write(out.context, token ? "T " : "N ", 2);
    dump_text(out, cs_syntax_kind_name(green->kind));
    dump_span(out, position + cs_green_trivia_width(green, false),
              position + green->full_width - cs_green_trivia_width(green, true));
    if (!(green->flags & CS_GREEN_NOT_MISSING)) out.write(out.context, " missing", 8);
    out.write(out.context, "\n", 1);
    if (token) {
        dump_trivia(out, green, position, depth, true);
    } else {
        CsTreeChildCursor cursor = {.parent = green, .position = position};
        CsTreePosition child;
        while (cs_tree_next_child(&cursor, &child)) dump_node(out, child.green, child.position, depth + 1);
    }
}

void cs_tree_dump(const CsGreenNode* root, const char* path, size_t path_length,
                   CsSyntaxTextSink sink, void* context) {
    sink(context, "=== ", 4);
    if (path_length) sink(context, path, path_length);
    sink(context, "\n", 1);
    dump_node((DumpWriter){sink, context}, root, 0, 0);
}

void cs_tree_dump_diagnostic(uint16_t code, int start, int end, const char* message, size_t length,
                              CsSyntaxTextSink sink, void* context) {
    const DumpWriter out = {sink, context};
    const CsSyntaxErrorEntry error = cs_syntax_error(code);
    char id[CS_SYNTAX_ERROR_ID_CAPACITY];
    cs_syntax_error_id(code, id);
    sink(context, "D ", 2);
    dump_text(out, id);
    dump_text(out, error.severity == CS_SYNTAX_Error ? " error" :
                   error.severity == CS_SYNTAX_Warning ? " warning" : " info");
    dump_span(out, start, end);
    sink(context, " ", 1);
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = (unsigned char)message[i];
        switch (c) {
        case '\\': sink(context, "\\\\", 2); break;
        case '\n': sink(context, "\\n", 2); break;
        case '\r': sink(context, "\\r", 2); break;
        case '\t': sink(context, "\\t", 2); break;
        default:
            if (c < 0x20 || c == 0x7f) {
                static const char hex[] = "0123456789abcdef";
                const char escaped[] = {'\\', 'x', hex[c >> 4], hex[c & 15]};
                sink(context, escaped, sizeof(escaped));
            } else {
                sink(context, message + i, 1);
            }
        }
    }
    sink(context, "\n", 1);
}


const void* cs_tree_edge_token_with_width(const CsTreeReadOps* ops, const void* node, bool last, bool include_empty) {
    if (!node) return NULL;
    const CsTreeNodeView view = ops->view(node);
    if (view.green->type == CS_GREEN_TOKEN) return include_empty || view.green->text.size ? node : NULL;
    for (size_t i = 0; i < view.child_count; ++i) {
        const size_t index = last ? view.child_count - i - 1 : i;
        const void* token = cs_tree_edge_token_with_width(ops, ops->child(node, index), last, include_empty);
        if (token) return token;
    }
    return NULL;
}

const void* cs_tree_step_token_with_width(const CsTreeReadOps* ops, const void* node, int direction, bool include_empty) {
    while (node) {
        const CsTreeNodeView view = ops->view(node);
        if (!view.parent) return NULL;
        const CsTreeNodeView parent = ops->view(view.parent);
        for (int i = view.index + direction; i >= 0 && (size_t)i < parent.child_count; i += direction) {
            const void* sibling = ops->child(view.parent, (size_t)i);
            const void* token = cs_tree_edge_token_with_width(ops, sibling, direction < 0, include_empty);
            if (token) return token;
        }
        node = view.parent;
    }
    return NULL;
}

const void* cs_tree_find_trivia(const void* context, size_t count, int position,
                               CsTreeTriviaView (*view)(const void*, size_t)) {
    for (size_t i = 0; i < count; ++i) {
        const CsTreeTriviaView trivia = view(context, i);
        if (position >= trivia.position && position < trivia.position + trivia.width) return trivia.item;
    }
    return NULL;
}
