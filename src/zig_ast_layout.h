#ifndef MEP_ZIG_AST_LAYOUT_H
#define MEP_ZIG_AST_LAYOUT_H

#include "zig_ast_core.h"

#ifdef __cplusplus
#include <cstdint>
#include <utility>

namespace zig {
enum class TokenTag : std::uint8_t {
#define ZIG_X(name) name,
    ZIG_TOKEN_TAGS(ZIG_X)
#undef ZIG_X
};

using ByteOffset = std::uint32_t;
using TokenIndex = std::uint32_t;
using NodeIndex = std::uint32_t;
using ExtraIndex = std::uint32_t;
constexpr std::uint32_t kNone = ZIG_INDEX_NONE;

/// Node.OptionalIndex / OptionalTokenIndex: an index, or none (maxInt(u32)).
struct OptionalIndex {
    std::uint32_t value = kNone;
    static constexpr OptionalIndex none() { return OptionalIndex{}; }
    static constexpr OptionalIndex from(std::uint32_t v) { return OptionalIndex{v}; }
    /// fromOptional(?Index): kNone stays none.
    static constexpr OptionalIndex fromOptional(std::uint32_t v) { return OptionalIndex{v}; }
    constexpr bool isNone() const { return value == kNone; }
    constexpr explicit operator bool() const { return value != kNone; }
    /// unwrap().? -- only when known to be present.
    constexpr std::uint32_t unwrap() const { return value; }
    constexpr bool operator==(const OptionalIndex& o) const { return value == o.value; }
};
using OptionalNodeIndex = OptionalIndex;
using OptionalTokenIndex = OptionalIndex;

enum class NodeTag : std::uint8_t {
#define ZIG_X(name, str) name,
    ZIG_NODE_TAGS(ZIG_X)
#undef ZIG_X
};

/// Node.For, packed into a u32: inputs in the low 31 bits, has_else on top.
struct ForData {
    std::uint32_t inputs;
    bool has_else;
    static ForData unpack(std::uint32_t v) { return ForData{v & 0x7FFFFFFFu, (v >> 31) != 0}; }
    std::uint32_t pack() const { return (inputs & 0x7FFFFFFFu) | (has_else ? 0x80000000u : 0u); }
};

enum class ErrorTag : std::uint8_t {
#define ZIG_X(name) name,
    ZIG_ERROR_TAGS(ZIG_X)
#undef ZIG_X
};

using SubRange = ZigSubRange;
using ZigAstNodeTag = NodeTag;
using ZigAstTokenTag = TokenTag;
#else
typedef ZigNodeTag ZigAstNodeTag;
typedef ZigTokenTag ZigAstTokenTag;
#endif

/// Node.Data: an untagged pair of u32s; the node's tag says which view
/// applies. Each accessor mirrors one of Zig's union fields.
typedef struct ZigAstData {
#ifdef __cplusplus
    std::uint32_t lhs = 0xAAAAAAAAu;
    std::uint32_t rhs = 0xAAAAAAAAu;

    static ZigAstData undef() { return ZigAstData{}; }
    static ZigAstData pair(std::uint32_t a, std::uint32_t b) { return ZigAstData{a, b}; }

    NodeIndex node() const { return lhs; }
    OptionalNodeIndex opt_node() const { return OptionalIndex::from(lhs); }
    TokenIndex token() const { return lhs; }
    std::pair<NodeIndex, NodeIndex> node_and_node() const { return {lhs, rhs}; }
    std::pair<OptionalNodeIndex, OptionalNodeIndex> opt_node_and_opt_node() const {
        return {OptionalIndex::from(lhs), OptionalIndex::from(rhs)};
    }
    std::pair<NodeIndex, OptionalNodeIndex> node_and_opt_node() const { return {lhs, OptionalIndex::from(rhs)}; }
    std::pair<OptionalNodeIndex, NodeIndex> opt_node_and_node() const { return {OptionalIndex::from(lhs), rhs}; }
    std::pair<NodeIndex, ExtraIndex> node_and_extra() const { return {lhs, rhs}; }
    std::pair<ExtraIndex, NodeIndex> extra_and_node() const { return {lhs, rhs}; }
    std::pair<ExtraIndex, OptionalNodeIndex> extra_and_opt_node() const { return {lhs, OptionalIndex::from(rhs)}; }
    std::pair<NodeIndex, TokenIndex> node_and_token() const { return {lhs, rhs}; }
    std::pair<TokenIndex, NodeIndex> token_and_node() const { return {lhs, rhs}; }
    std::pair<TokenIndex, TokenIndex> token_and_token() const { return {lhs, rhs}; }
    std::pair<OptionalNodeIndex, TokenIndex> opt_node_and_token() const { return {OptionalIndex::from(lhs), rhs}; }
    std::pair<OptionalTokenIndex, NodeIndex> opt_token_and_node() const { return {OptionalIndex::from(lhs), rhs}; }
    std::pair<OptionalTokenIndex, OptionalNodeIndex> opt_token_and_opt_node() const {
        return {OptionalIndex::from(lhs), OptionalIndex::from(rhs)};
    }
    std::pair<OptionalTokenIndex, OptionalTokenIndex> opt_token_and_opt_token() const {
        return {OptionalIndex::from(lhs), OptionalIndex::from(rhs)};
    }
    std::pair<ExtraIndex, ForData> for_() const { return {lhs, ForData::unpack(rhs)}; }
    SubRange extra_range() const { return SubRange{lhs, rhs}; }
#else
    uint32_t lhs, rhs;
#endif
} ZigAstData;

typedef struct ZigAstNode {
    ZigAstNodeTag tag;
    ZigTokenIndex main_token;
    ZigAstData data;
} ZigAstNode;

typedef struct ZigAstTokenEntry {
    ZigAstTokenTag tag;
    ZigByteOffset start;
} ZigAstTokenEntry;

typedef struct ZigAstError {
#ifdef __cplusplus
    ErrorTag tag;
    bool is_note = false;
    bool token_is_prev = false;
    ZigTokenIndex token = 0;
    TokenTag expected_tag = TokenTag::invalid;
    size_t offset = 0;
#else
    ZigErrorTag tag;
    bool is_note, token_is_prev;
    ZigTokenIndex token;
    ZigTokenTag expected_tag;
    size_t offset;
#endif
} ZigAstError;

#ifdef __cplusplus
using Error = ZigAstError;
using Data = ZigAstData;
using Node = ZigAstNode;
using TokenEntry = ZigAstTokenEntry;
}  // namespace zig

using ZigAstError = zig::ZigAstError;
using ZigAstNode = zig::ZigAstNode;
using ZigAstTokenEntry = zig::ZigAstTokenEntry;
extern "C" {
#endif

typedef struct ZigAstView {
    const ZigAstNode *nodes;
    const ZigAstTokenEntry *tokens;
    const uint32_t *extra;
    size_t token_count;
} ZigAstView;

ZigTokenIndex zig_ast_first_token(ZigAstView ast, ZigNodeIndex node);
ZigTokenIndex zig_ast_last_token(ZigAstView ast, ZigNodeIndex node);

#ifdef __cplusplus
}
#endif
#endif
