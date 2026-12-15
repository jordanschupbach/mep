// rust_parse_attr.cpp -- outer / inner attributes and doc comments.
//
// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR
// Apache-2.0): rustc_parse/src/parser/attr.rs. Only the parser path is
// ported (meta-item parsing is for later compiler passes); diagnostics keep
// their primary message and span.
#include "rust_parse_internal.h"

namespace rust {
namespace detail {

const RustParseAttrOps Parser::attr_ops_{
    [](void* parser, RustLexTokenKind kind) {
        auto* p = static_cast<Parser*>(parser);
        return kind == RUST_TOK_Pound ? p->eat(EXP(Pound)) : p->eat(EXP(Bang));
    },
    [](void* parser, RustLexTokenKind kind) {
        auto* p = static_cast<Parser*>(parser);
        switch (kind) {
        case RUST_TOK_OpenBracket: p->expect(EXP(OpenBracket)); break;
        case RUST_TOK_CloseBracket: p->expect(EXP(CloseBracket)); break;
        case RUST_TOK_OpenParen: p->expect(EXP(OpenParen)); break;
        case RUST_TOK_CloseParen: p->expect(EXP(CloseParen)); break;
        }
    },
    [](void* parser, RustLexKeyword) { return static_cast<Parser*>(parser)->eat_keyword(KW(Unsafe)); },
    [](void* parser) {
        Span span = static_cast<Parser*>(parser)->prev_token.span;
        return RustParseAttrSpan{span.lo, span.hi};
    },
    [](void* parser, void* attr) { static_cast<Parser*>(parser)->parse_attr_item(*static_cast<Attribute*>(attr)); },
    [](void* parser, void* attr) {
        static_cast<Attribute*>(attr)->path = static_cast<Parser*>(parser)->parse_path(PathStyle::Mod);
    },
    [](void* parser, void* attr) {
        static_cast<Attribute*>(attr)->args = static_cast<Parser*>(parser)->parse_attr_args();
    },
};

const RustParseAttrListOps Parser::attr_list_ops_{
    [](void* parser) { return static_cast<Parser*>(parser)->check(EXP(Pound)); },
    [](void* parser) { return static_cast<Parser*>(parser)->look_ahead_tok(1).kind == Tok::Bang; },
    [](void* parser) -> uint8_t {
        const Token& token = static_cast<Parser*>(parser)->token;
        return token.kind == Tok::DocComment ? static_cast<uint8_t>(token.doc) : 0;
    },
    [](void* parser, void* list, RustParseInnerPolicy mode) {
        auto* p = static_cast<Parser*>(parser);
        auto& attrs = *static_cast<AttrVec*>(list);
        auto policy = mode == RUST_ATTR_PERMITTED ? InnerAttrPolicy::Permitted() : InnerAttrPolicy::Forbidden();
        if (mode == RUST_ATTR_AFTER_OUTER_DOC || mode == RUST_ATTR_AFTER_OUTER_ATTRIBUTE) {
            auto reason = mode == RUST_ATTR_AFTER_OUTER_DOC ? InnerAttrForbiddenReasonKind::AfterOuterDocComment
                                                           : InnerAttrForbiddenReasonKind::AfterOuterAttribute;
            policy = InnerAttrPolicy::Forbidden(reason, attrs.back().span);
        }
        Attribute attr = p->parse_attribute(policy);
        if (mode != RUST_ATTR_PERMITTED && attr.style != AttrStyle::Outer) return false;
        attrs.push_back(std::move(attr));
        return true;
    },
    [](void* parser, void* list, bool inner, const char* diagnostic) {
        auto* p = static_cast<Parser*>(parser);
        Token doc = p->token;
        if (diagnostic) p->emit(diagnostic, doc.span);
        p->bump();
        static_cast<AttrVec*>(list)->push_back(p->mk_doc_comment_attr(doc, inner ? AttrStyle::Inner : AttrStyle::Outer));
    },
};

// attr::mk_doc_comment for the doc comment token just bumped.
Attribute Parser::mk_doc_comment_attr(const Token& doc_tok, AttrStyle style) {
    Attribute a;
    a.style = style;
    a.span = prev_token.span;
    a.is_doc_comment = true;
    a.comment_kind = doc_tok.doc_kind;
    a.doc = doc_tok.sym;
    return a;
}

/// Parses attributes that appear before an item.
AttrWrapper Parser::parse_outer_attributes() {
    AttrWrapper w;
    w.start_pos = st_.cursor.bumps;
    w.has_start_pos = true;
    rust_parse_attribute_list(&attr_list_ops_, this, &w.attrs, false);
    return w;
}

/// Matches `attribute = # ! [ meta_item ]`.
/// `inner_parse_policy` prescribes how to handle inner attributes.
Attribute Parser::parse_attribute(InnerAttrPolicy inner_parse_policy) {
    Span lo = token.span;
    Attribute attr;
    AttrStyle style = rust_parse_attribute(&attr_ops_, this, &attr) ? AttrStyle::Inner : AttrStyle::Outer;
    Span attr_sp = lo.to(prev_token.span);
    if (style == AttrStyle::Inner) error_on_forbidden_inner_attr(attr_sp, inner_parse_policy, true);
    attr.style = style;
    attr.span = attr_sp;
    return attr;
}

void Parser::error_on_forbidden_inner_attr(Span attr_sp, InnerAttrPolicy policy, bool suggest_to_outer) {
    (void)suggest_to_outer;  // suggestion only
    if (policy.permitted) return;
    bool after_doc = policy.has_reason && policy.reason == InnerAttrForbiddenReasonKind::AfterOuterDocComment;
    bool after_attribute = policy.has_reason && policy.reason == InnerAttrForbiddenReasonKind::AfterOuterAttribute;
    emit(rust_parse_forbidden_inner_attribute(after_doc, after_attribute), attr_sp);
    // annotate_following_item_if_applicable: notes and suggestions only.
}

/// Parses an inner part of an attribute (the path and following tokens).
///     PATH `[` TOKEN_STREAM `]`
///     PATH `{` TOKEN_STREAM `}`
///     PATH
///     PATH `=` UNSUFFIXED_LIT
/// The delimiters or `=` are still put into the resulting token stream.
void Parser::parse_attr_item(Attribute& out) {
    RustParseAttrSpan safety_span{};
    if (rust_parse_attribute_item(&attr_ops_, this, &out, &safety_span)) {
        out.unsafety.kind = Safety::Unsafe;
        out.unsafety.span = Span(safety_span.lo, safety_span.hi);
    } else {
        out.unsafety = Safety{};
    }
}

/// Parses attributes that appear after the opening of an item. These should
/// be preceded by an exclamation mark, but we accept and warn about one
/// terminated by a semicolon.
///
/// Matches `inner_attrs*`.
AttrVec Parser::parse_inner_attributes() {
    AttrVec attrs;
    rust_parse_attribute_list(&attr_list_ops_, this, &attrs, true);
    return attrs;
}

}  // namespace detail
}  // namespace rust
