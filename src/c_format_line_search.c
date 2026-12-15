#include "c_format_line_search.h"

#include "base/array.h"

#include <stdint.h>

typedef struct SearchNode {
    void *state;
    size_t previous;
    unsigned penalty;
    bool newline;
} SearchNode;

typedef ARRAY(SearchNode) SearchNodes;
typedef ARRAY(size_t) SearchIndices;

static bool earlier(const SearchNodes *nodes, size_t a, size_t b)
{
    unsigned left = nodes->items[a].penalty;
    unsigned right = nodes->items[b].penalty;
    return left < right || (left == right && a < b);
}

static void enqueue(SearchIndices *queue, const SearchNodes *nodes, size_t item)
{
    size_t hole = queue->len;
    array_push(queue, item);
    while (hole) {
        size_t parent = (hole - 1) / 2;
        if (!earlier(nodes, item, queue->items[parent])) break;
        queue->items[hole] = queue->items[parent];
        hole = parent;
    }
    queue->items[hole] = item;
}

static void dequeue(SearchIndices *queue, const SearchNodes *nodes)
{
    size_t last = array_pop(queue);
    if (queue->len == 0) return;
    size_t hole = 0;
    for (size_t left = 1; left < queue->len; left = hole * 2 + 1) {
        size_t child = left;
        if (left + 1 < queue->len && earlier(nodes, queue->items[left + 1], queue->items[left]))
            ++child;
        if (!earlier(nodes, queue->items[child], last)) break;
        queue->items[hole] = queue->items[child];
        hole = child;
    }
    queue->items[hole] = last;
}

static void try_move(const CFmtLineSearch *search, SearchNodes *nodes, SearchIndices *queue,
                     size_t previous, bool newline)
{
    SearchNode parent = nodes->items[previous];
    if (!search->can_move(search->context, parent.state, newline)) return;
    void *child = search->clone(search->context, parent.state);
    unsigned penalty = parent.penalty;
    if (!search->advance(search->context, child, newline, true, &penalty)) return;
    size_t index = nodes->len;
    array_push(nodes, ((SearchNode){child, previous, penalty, newline}));
    enqueue(queue, nodes, index);
}

static void replay(const CFmtLineSearch *search, const SearchNodes *nodes, size_t best, void *initial)
{
    SearchIndices path = ARRAY_INIT;
    for (size_t at = best; nodes->items[at].previous != SIZE_MAX; at = nodes->items[at].previous)
        array_push(&path, at);
    while (path.len) {
        unsigned ignored = 0;
        const SearchNode *next = &nodes->items[array_pop(&path)];
        search->advance(search->context, initial, next->newline, false, &ignored);
    }
    array_free(&path);
}

unsigned cfmt_search_line(const CFmtLineSearch *search, void *initial, bool dry_run)
{
    SearchNodes nodes = ARRAY_INIT;
    SearchIndices queue = ARRAY_INIT;
    void *root = search->clone(search->context, initial);
    array_push(&nodes, ((SearchNode){root, SIZE_MAX, 0, false}));
    enqueue(&queue, &nodes, 0);
    unsigned result = 0;
    while (queue.len && nodes.len <= 25000000) {
        size_t index = queue.items[0];
        SearchNode node = nodes.items[index];
        CFmtSearchDecision decision = search->decision(node.state);
        if (decision == CFMT_SEARCH_DONE) {
            result = node.penalty;
            if (!dry_run) replay(search, &nodes, index, initial);
            break;
        }
        dequeue(&queue, &nodes);
        if (!search->visit(search->context, node.state, nodes.len > 50000)) continue;
        if (decision == CFMT_SEARCH_EITHER || decision == CFMT_SEARCH_CONTINUE)
            try_move(search, &nodes, &queue, index, false);
        if (decision == CFMT_SEARCH_EITHER || decision == CFMT_SEARCH_BREAK)
            try_move(search, &nodes, &queue, index, true);
    }
    array_free(&queue);
    array_free(&nodes);
    return result;
}
