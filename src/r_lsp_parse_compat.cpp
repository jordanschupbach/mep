// C++ compatibility adapters for the native R parser and lexer.
#include "r_lsp_parse.h"

#include "base/cxx_shim.h"
#include <memory>

#include <string>
#include <vector>

bool RRangeContains(const RRange &r, int line, int col) {
    return r_lsp_range_contains({r.line, r.col, r.end_line, r.end_col}, line, col);
}

const RNode &RParseResult::at(int index) const {
    static const RNode kEmpty;
    if (index < 0 || static_cast<size_t>(index) >= nodes.size()) return kEmpty;
    return nodes[static_cast<size_t>(index)];
}

std::vector<RToken> RLspTokenize(const std::vector<std::string> &lines, std::vector<RComment> *comments_out) {
    std::vector<StrView> source;
    source.reserve(lines.size());
    for (const auto &line : lines) source.push_back(mepc::sv(line));
    RLexResult lex = r_lsp_tokenize(source.data(), source.size(), comments_out != nullptr);
    const std::unique_ptr<RLexResult, decltype(&r_lsp_lex_free)> owner(&lex, r_lsp_lex_free);
    if (comments_out) {
        comments_out->reserve(comments_out->size() + lex.comments.len);
        for (size_t i = 0; i < lex.comments.len; ++i) {
            auto &comment = lex.comments.items[i];
            const auto &r = comment.range;
            comments_out->push_back({mepc::take_std(comment.text), {r.line, r.col, r.end_line, r.end_col},
                                     comment.roxygen});
        }
    }
    std::vector<RToken> tokens;
    tokens.reserve(lex.tokens.len);
    for (size_t i = 0; i < lex.tokens.len; ++i) {
        auto &token = lex.tokens.items[i];
        const auto &r = token.range;
        tokens.push_back({static_cast<RTokKind>(token.kind), mepc::take_std(token.text),
                          {r.line, r.col, r.end_line, r.end_col}, token.backticked, token.unterminated});
    }
    return tokens;
}

RParseResult RLspParse(const std::vector<std::string> &lines) {
    std::vector<StrView> source;
    source.reserve(lines.size());
    for (const auto &line : lines) source.push_back(mepc::sv(line));
    RAst ast = r_lsp_parse(source.data(), source.size());
    const std::unique_ptr<RAst, decltype(&r_lsp_parse_free)> owner(&ast, r_lsp_parse_free);
    return RLspCopyNativeAst(ast);
}

RParseResult RLspCopyNativeAst(const RAst &ast) {
    const auto range = [](RLexRange r) { return RRange{r.line, r.col, r.end_line, r.end_col}; };
    RParseResult result;
    result.nodes.reserve(ast.nodes.len);
    for (size_t i = 0; i < ast.nodes.len; ++i) {
        const auto &node = ast.nodes.items[i];
        RNode item;
        item.kind = static_cast<RNodeKind>(node.kind);
        item.range = range(node.range);
        item.text = mepc::to_std(node.text);
        if (node.kids.len) item.kids.assign(node.kids.items, node.kids.items + node.kids.len);
        item.args.reserve(node.args.len);
        for (size_t j = 0; j < node.args.len; ++j) {
            const auto &arg = node.args.items[j];
            item.args.push_back({mepc::to_std(arg.name), range(arg.name_range), arg.value});
        }
        result.nodes.push_back(std::move(item));
    }
    if (ast.roots.len) result.roots.assign(ast.roots.items, ast.roots.items + ast.roots.len);
    result.comments.reserve(ast.comments.len);
    for (size_t i = 0; i < ast.comments.len; ++i) {
        const auto &comment = ast.comments.items[i];
        result.comments.push_back({mepc::to_std(comment.text), range(comment.range), comment.roxygen});
    }
    result.errors.reserve(ast.errors.len);
    for (size_t i = 0; i < ast.errors.len; ++i) {
        const auto &error = ast.errors.items[i];
        result.errors.push_back({range(error.range), error.code, mepc::to_std(error.message)});
    }
    return result;
}
