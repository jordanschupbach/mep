// rust_format_stmt.cpp -- rustfmt's stmt.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_stmt.h"

namespace rustfmt {

// impl Spanned for Stmt
Span spanned(const StmtW& s) { return spanned(s.inner); }

const rust::Item* StmtW::to_item() const {
    if (inner->kind == rust::StmtKind::Item) return inner->item;
    return nullptr;
}

std::optional<StmtW> StmtW::from_simple_block(const RewriteContext& ctx, const rust::Block* block,
                                              const rust::AttrVec* attrs) {
    if (is_simple_block(ctx, block, attrs)) {
        const rust::Stmt* inner = block->stmts[0];
        // Simple blocks only contain one expr and no stmts
        bool is_last = true;
        return StmtW{inner, is_last};
    }
    return std::nullopt;
}

std::vector<StmtW> StmtW::from_ast_nodes(const std::vector<rust::Stmt*>& stmts) {
    std::vector<StmtW> result;
    result.reserve(stmts.size());
    for (size_t i = 0; i < stmts.size(); i++) result.push_back(StmtW{stmts[i], i + 1 == stmts.size()});
    return result;
}

bool StmtW::is_empty() const { return inner->kind == rust::StmtKind::Empty; }

bool StmtW::is_last_expr() const {
    const auto* stmt = as_ast_node();
    auto expression = stmt->kind == rust::StmtKind::Expr ? stmt->expr->kind : rust::ExprKind::Dummy;
    return rust_format_last_expression(static_cast<RustAstStmtKind>(stmt->kind),
                                       static_cast<RustAstExprKind>(expression), is_last);
}

RewriteResult rewrite_result(const RewriteContext& ctx, const StmtW& s, Shape shape) {
    const rust::Stmt* stmt = s.as_ast_node();
    const auto expression = stmt->kind == rust::StmtKind::Expr || stmt->kind == rust::StmtKind::Semi
        ? stmt->expr->kind : rust::ExprKind::Dummy;
    struct Context {
        const RewriteContext& ctx;
        const rust::Stmt* stmt;
        Shape shape;
        RewriteResult result;
    } context{ctx, stmt, shape, RewriteResult(RewriteError::unknown())};
    static const RustFormatStatementOps ops{
        [](void* opaque) {
            auto& c = *static_cast<Context*>(opaque);
            c.result = rewrite_result(c.ctx, c.stmt->local, c.shape);
            return static_cast<bool>(c.result);
        },
        [](void* opaque, size_t width, bool subexpression) {
            auto& c = *static_cast<Context*>(opaque);
            Shape shape = c.shape;
            shape.width = width;
            ExprType type = subexpression ? ExprType::SubExpression : ExprType::Statement;
            c.result = format_expr(c.stmt->expr, type, c.ctx, shape);
            return static_cast<bool>(c.result);
        },
        [](void* opaque) { *static_cast<Context*>(opaque)->result += ';'; },
        [](void* opaque) {
            auto& c = *static_cast<Context*>(opaque);
            c.result = Err(RewriteError::exceeds(c.shape.width, spanned(c.stmt->expr)));
        },
        [](void* opaque) {
            auto& c = *static_cast<Context*>(opaque);
            c.result = recover_comment_removed(std::move(*c.result), spanned(c.stmt), c.ctx);
        },
    };
    rust_format_statement(static_cast<RustAstStmtKind>(stmt->kind), static_cast<RustAstExprKind>(expression), s.is_last,
                          ctx.config->style_edition() >= StyleEdition::E2024,
                          ctx.config->trailing_semicolon(), shape.width, &ops, &context);
    return std::move(context.result);
}

}  // namespace rustfmt
