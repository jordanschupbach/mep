#ifndef MEP_LUA_FORMAT_WALK_H
#define MEP_LUA_FORMAT_WALK_H

// Token walks over the Lua formatter's CST (lua_format_cst.h).
//
// lf_walk(kind, node, f, ud, node_order) calls f(ud, token) for every token
// of the node and stops early when f returns true. Display order
// (node_order false) is the order the tokens print in. Node order is
// full-moon's Node::tokens() order, which StyLua's width tests
// (test_over_budget) see: a bracketed span's two tokens come before its
// contents, and a `local` statement's names come before their attributes.
//
// lf_first_tok / lf_last_tok give the token a node's leading / trailing
// trivia belongs to (StyLua's update_leading_trivia / update_trailing_trivia
// targets): the first and last tokens, except that a Punctuated list's
// trailing trivia is its last value's (never a trailing separator).

#include "lua_format_cst.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*LfTokFn)(void *ud, const LfTokenRef *t);

/** @brief Walks every token of `node` (of `kind`); true when `f` stopped it. */
bool lf_walk(LfNodeKind kind, const void *node, LfTokFn f, void *ud, bool node_order);

/** @brief The node's first token, or NULL (an empty list). */
const LfTokenRef *lf_first_tok(LfNodeKind kind, const void *node);
/** @brief The node's last token, or NULL (an empty list). */
const LfTokenRef *lf_last_tok(LfNodeKind kind, const void *node);

/**
 * @brief The first token of `node`, made writable: `node` must be a private
 * copy; every child on the way to the token is copied into `arena` first.
 */
LfTokenRef *lf_first_tok_mut(Arena *arena, LfNodeKind kind, void *node);
/** @brief As lf_first_tok_mut, for the last token. */
LfTokenRef *lf_last_tok_mut(Arena *arena, LfNodeKind kind, void *node);

/** @brief sizeof the node type of `kind` (for shallow copies). */
size_t lf_node_size(LfNodeKind kind);

#ifdef __cplusplus
}
#endif

#endif  // MEP_LUA_FORMAT_WALK_H
