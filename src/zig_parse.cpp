// C++ ownership adapter for the native Zig and ZON parser.
#include "zig_ast.h"
#include "zig_parse_expr.h"

namespace zig {

Ast parse(std::string_view source_in, Mode mode) {
    Ast tree;
    tree.source.assign(source_in.data(), source_in.size());
    tree.mode = mode;

    struct TokenStorage {
        ZigParseTokens tokens;
        ~TokenStorage() { array_free(&tokens); }
    } input{zig_parse_collect_tokens(sv_make(tree.source.data(), tree.source.size()))};
    tree.tokens.assign(input.tokens.items, input.tokens.items + input.tokens.len);

    struct ParseStorage {
        ZigParseState state;
        ~ParseStorage() { zig_parse_state_free(&state); }
    } parser{zig_parse_state(sv_make(tree.source.data(), tree.source.size()), tree.tokens.data(), tree.tokens.size())};
    zig_parse_root(&parser.state, mode == Mode::zon);

    const auto& state = parser.state;
    if (state.nodes.len) tree.nodes.assign(state.nodes.items, state.nodes.items + state.nodes.len);
    if (state.extra.len) tree.extra_data.assign(state.extra.items, state.extra.items + state.extra.len);
    if (state.errors.len) tree.errors.assign(state.errors.items, state.errors.items + state.errors.len);
    return tree;
}

}  // namespace zig
