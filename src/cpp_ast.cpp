// C++ compatibility adapters for the C front end used by the language server.

#include "cpp_ast.h"

#include "cpp_frontend.h"

#include "base/cxx_shim.h"
#include "cpp_ast_lex.h"
#include "cpp_ast_text.h"
#include "cpp_pp_driver.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

bool CppPosLess(const CppPos &a, const CppPos &b) {
    return cpp_lex_pos_less(a, b);
}

bool IsCppIdentStart(unsigned char c) { return cpp_lex_ident_start(c); }
bool IsCppIdentChar(unsigned char c) { return cpp_lex_ident_char(c); }
bool IsCppKeyword(const std::string &name) { return cpp_lex_keyword(mepc::sv(name)); }
bool IsCppFundamentalType(const std::string &name) { return cpp_lex_fundamental_type(mepc::sv(name)); }

namespace {

CppAstTypeView TypeView(const CppNode *type) {
    if (!type) return {};
    return {mepc::sv(type->type_text), mepc::sv(type->type_base), type->ptr_depth, type->is_ref};
}

struct LexOwner {
    CppLexResult result;
    ~LexOwner() { cpp_lex_free(&result); }
};

std::vector<CppToken> ProjectLex(const CppLexResult &lex, std::vector<CppSyntaxError> *out_errors,
                                 std::vector<CppComment> *out_comments) {
    if (out_errors) {
        for (size_t i = 0; i < lex.errors.len; i++) {
            const auto &error = lex.errors.items[i];
            out_errors->push_back({{error.start.line, error.start.col}, {error.end.line, error.end.col},
                                   error.code, mepc::to_std(error.message)});
        }
    }
    if (out_comments) {
        for (size_t i = 0; i < lex.comments.len; i++) {
            const auto &comment = lex.comments.items[i];
            out_comments->push_back({comment.start.line, comment.start.col, comment.end.line, comment.end.col,
                                     mepc::to_std(comment.text), comment.own_line, comment.block, comment.doc});
        }
    }
    std::vector<CppToken> tokens;
    tokens.reserve(lex.tokens.len);
    for (size_t i = 0; i < lex.tokens.len; i++) {
        const auto &token = lex.tokens.items[i];
        tokens.push_back({static_cast<CppTokKind>(token.kind), mepc::to_std(token.text),
                          {token.start.line, token.start.col}, {token.end.line, token.end.col},
                          token.bol, token.space_before, token.unterminated, false, token.directive_line});
    }
    return tokens;
}

CppToken ProjectToken(const CppPpExpandToken &token) {
    const auto &lex = token.lex;
    return {static_cast<CppTokKind>(lex.kind), mepc::to_std(lex.text),
            {lex.start.line, lex.start.col}, {lex.end.line, lex.end.col},
            lex.bol, lex.space_before, lex.unterminated, token.from_macro, lex.directive_line};
}

void ExportMacros(const CppPpMacros &macros, decltype(CppParseResult::macros) &out) {
    for (size_t i = 0; i < strmap_len(&macros.entries); i++) {
        const auto &macro = *static_cast<const CppPpMacro *>(strmap_value_at(&macros.entries, i));
        if (macro.predefined) continue;
        CppMacro projected;
        projected.name = mepc::to_std(strmap_key_at(&macros.entries, i));
        projected.function_like = macro.view.function_like;
        projected.variadic = macro.view.variadic;
        projected.pos = {macro.pos.line, macro.pos.col};
        projected.line = macro.line;
        for (size_t p = 0; p < macro.view.param_count; p++) {
            projected.params.push_back(mepc::to_std(macro.view.params[p]));
        }
        for (size_t t = 0; t < macro.view.body_count; t++) projected.body.push_back(ProjectToken(macro.view.body[t]));
        out[projected.name] = std::move(projected);
    }
}

const CppAstTreeNode *TreeNode(const CppNodeFields *node) {
    return reinterpret_cast<const CppAstTreeNode *>(node);  // fields is the first member
}

CppNodePtr ProjectTree(const CppAstTreeNode &root) {
    auto unit = std::make_unique<CppNode>();
    std::vector<std::pair<const CppAstTreeNode *, CppNode *>> pending{{&root, unit.get()}};
    while (!pending.empty()) {
        const auto [source, node] = pending.back();
        pending.pop_back();
        static_cast<CppNodeFields &>(*node) = source->fields;
        node->name = mepc::to_std(source->name);
        node->str_value = mepc::to_std(source->value);
        node->qualified = mepc::to_std(source->qualified);
        node->type_text = mepc::to_std(source->type_text);
        node->type_base = mepc::to_std(source->type_base);
        node->type_args = mepc::to_std(source->type_args);
        node->return_suffix = mepc::to_std(source->return_suffix);
        node->trailing_qualifiers = mepc::to_std(source->trailing_qualifiers);
        const auto project_children = [&](const CppParserNodes &children, std::vector<CppNodePtr> &out) {
            out.reserve(children.len);
            for (size_t i = 0; i < children.len; i++) {
                const auto *child = children.items[i];
                if (child) {
                    auto owned = std::make_unique<CppNode>();
                    pending.emplace_back(TreeNode(child), owned.get());
                    out.push_back(std::move(owned));
                } else {
                    out.push_back(nullptr);
                }
            }
        };
        project_children(source->kids, node->kids);
        project_children(source->params, node->params);
        project_children(source->template_params, node->template_params);
        project_children(source->body, node->body);
        project_children(source->orelse, node->orelse);
        project_children(source->handlers, node->handlers);
        project_children(source->bases, node->bases);
        project_children(source->decorators, node->decorators);
    }
    return unit;
}

}  // namespace

std::vector<CppToken> TokenizeCpp(const std::vector<std::string> &lines, std::vector<CppSyntaxError> *out_errors,
                                 std::vector<CppComment> *out_comments) {
    const auto views = mepc::views(lines);
    const LexOwner lex{cpp_lex(views.data(), views.size(), out_errors != nullptr, out_comments != nullptr)};
    return ProjectLex(lex.result, out_errors, out_comments);
}

CppParseResult ParseCpp(const std::vector<std::string> &lines, const CppParseOptions &opts) {
    const auto views = mepc::views(lines);
    const auto defines = mepc::views(opts.defines);
    const auto dirs = mepc::views(opts.include_dirs);
    const CppFrontendOptions options{mepc::sv(opts.doc_dir), dirs.data(), dirs.size(),
                                     defines.data(), defines.size(), opts.resolve_includes};
    struct FrontendOwner {
        CppFrontendResult value{};
        ~FrontendOwner() { cpp_frontend_free(&value); }
    } owner;
    auto &front = owner.value;
    cpp_frontend_parse(&front, views.data(), views.size(), &options);
    CppParseResult out;
    out.raw_tokens = ProjectLex(front.lex, &out.errors, &out.comments);
    const auto &raw = out.raw_tokens;
    const auto &parsed = front.preprocessed;

    for (size_t i = 0; i < parsed.tokens.len; i++) out.tokens.push_back(ProjectToken(parsed.tokens.items[i]));
    for (size_t i = 0; i < parsed.directives.len; i++) {
        const auto &source = parsed.directives.items[i];
        CppDirective directive;
        directive.kind = static_cast<CppDirectiveKind>(source.kind);
        directive.start = {source.start.line, source.start.col};
        directive.end = {source.end.line, source.end.col};
        directive.line = source.start.line;
        directive.end_line = source.end_line;
        directive.end_directive_line = source.end_directive_line;
        directive.depth = source.depth;
        directive.active = source.active;
        directive.certain = source.certain;
        directive.name = mepc::to_std(source.name);
        directive.header = mepc::to_std(str_view(&source.header));
        directive.angled = source.angled;
        directive.function_like = source.function_like;
        directive.variadic = source.variadic;
        for (size_t p = 0; p < source.params.len; p++) {
            directive.params.push_back(mepc::to_std(source.params.items[p]));
        }
        directive.body.assign(raw.data() + source.body_start, raw.data() + source.next);
        out.directives.push_back(std::move(directive));
    }
    for (size_t i = 0; i < parsed.errors.len; i++) {
        const auto &error = parsed.errors.items[i];
        out.errors.push_back({{error.start.line, error.start.col}, {error.end.line, error.end.col},
                              error.code, mepc::to_std(error.message)});
    }
    for (size_t i = 0; i < front.includes.len; i++) {
        const auto &include = front.includes.items[i];
        CppInclude projected;
        projected.line = include.line;
        projected.col = include.col;
        projected.path_col = include.path_col;
        projected.path_end = include.path_end;
        projected.header = mepc::to_std(include.header);
        projected.angled = include.angled;
        projected.resolved = mepc::to_std(include.resolved);
        out.includes.push_back(std::move(projected));
    }
    for (size_t i = 0; i < front.parsed.errors.len; i++) {
        const auto &error = front.parsed.errors.items[i];
        out.errors.push_back({error.start, error.end, error.code, mepc::to_std(error.message)});
    }
    ExportMacros(parsed.macros, out.macros);
    out.line_active.assign(parsed.line_active, parsed.line_active + front.line_count);
    out.depth_at_line.assign(front.brace_depth, front.brace_depth + front.line_count);
    out.truncated = front.truncated;
    out.unit = ProjectTree(*front.parsed.unit);
    std::stable_sort(out.errors.begin(), out.errors.end(),
                     [](const CppSyntaxError &a, const CppSyntaxError &b) { return CppPosLess(a.start, b.start); });
    return out;
}

CppParseResult ParseCpp(const std::vector<std::string> &lines) {
    return ParseCpp(lines, CppParseOptions{});
}

std::string CppTypeText(const CppNode *type) {
    auto text = cpp_ast_type_text(TypeView(type));
    return mepc::take_std(text);
}

std::string CppSignatureText(const CppNode *fn) {
    if (!fn) return {};
    std::vector<CppAstParamView> params;
    params.reserve(fn->params.size());
    for (const auto &param : fn->params) {
        CppAstParamView view{};
        if (param) {
            view.name = mepc::sv(param->name);
            if (!param->kids.empty()) view.type = TypeView(param->kids.front().get());
            view.has_default = param->kids.size() > 1;
            view.ellipsis = param->is_variadic && param->name.empty() && param->kids.empty();
        }
        params.push_back(view);
    }
    auto text = cpp_ast_signature_text(mepc::sv(fn->name), params.data(), params.size(),
                                       mepc::sv(fn->trailing_qualifiers));
    return mepc::take_std(text);
}
