// rust_lex.cpp -- mep's Rust lexer (see rust_lex.h).
//
// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR
// Apache-2.0) and rustc-literal-escaper 0.0.7 (MIT OR Apache-2.0).

#include "rust_lex.h"
#include "rust_lex_text.h"
#include "rust_lex_scan.h"
#include "rust_lex_stream.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace rust {

uint32_t decode_utf8(std::string_view s, size_t i, size_t& len) {
    return rust_lex_decode_utf8(s.data(), s.size(), i, &len);
}

bool is_whitespace(uint32_t c) { return rust_lex_is_whitespace(c); }
bool is_id_start(uint32_t c) { return rust_lex_is_id_start(c); }
bool is_id_continue(uint32_t c) { return rust_lex_is_id_continue(c); }

// ---------------------------------------------------------------------------
// Keywords.

const char* kw_str(Kw k) { return rust_lex_kw_str(static_cast<RustLexKeyword>(k)); }

Kw kw_lookup(std::string_view name) {
    return static_cast<Kw>(rust_lex_kw_lookup(name.data(), name.size()));
}

bool kw_is_special(Kw k) {
    return rust_lex_kw_is_special(static_cast<RustLexKeyword>(k));
}
bool kw_is_used_keyword(Kw k, Edition e) {
    return rust_lex_kw_is_used_keyword(static_cast<RustLexKeyword>(k), static_cast<RustLexEdition>(e));
}
bool kw_is_unused_keyword(Kw k, Edition e) {
    return rust_lex_kw_is_unused_keyword(static_cast<RustLexKeyword>(k), static_cast<RustLexEdition>(e));
}
bool kw_is_reserved(Kw k, Edition e) {
    return rust_lex_kw_is_reserved(static_cast<RustLexKeyword>(k), static_cast<RustLexEdition>(e));
}
bool kw_is_path_segment_keyword(Kw k) {
    return rust_lex_kw_is_path_segment_keyword(static_cast<RustLexKeyword>(k));
}

// ---------------------------------------------------------------------------
// Token spelling.

const char* tok_str(Tok k) { return rust_lex_token_spelling(static_cast<RustLexTokenKind>(k)); }
bool tok_is_punct(Tok k) { return rust_lex_token_is_punct(static_cast<RustLexTokenKind>(k)); }

std::string token_to_string(const Token& t, std::string_view src) {
    switch (t.kind) {
    case Tok::Literal:
    case Tok::Ident:
    case Tok::Lifetime:
    case Tok::DocComment:
        if (t.span.hi <= src.size()) {
            // pprust prints raw identifiers with their `r#` and doc comments
            // in full, which is exactly the source text.
            std::string s(src.substr(t.span.lo, t.span.hi - t.span.lo));
            if (t.kind == Tok::Ident && !t.raw) return std::string(t.sym);
            return s;
        }
        return std::string(t.sym);
    default:
        return tok_str(t.kind);
    }
}

// ---------------------------------------------------------------------------
// LineIndex.

LineIndex::LineIndex(std::string_view src) : src_(src) {
    starts_.resize(rust_lex_line_starts(src.data(), src.size(), false, nullptr));
    rust_lex_line_starts(src.data(), src.size(), false, starts_.data());
}

LineCol LineIndex::at(uint32_t offset) const {
    if (offset > src_.size()) offset = static_cast<uint32_t>(src_.size());
    size_t line = rust_lex_line_at(starts_.data(), starts_.size(), offset) + 1;
    uint32_t start = starts_[line - 1];
    if (line == 1 && src_.size() >= 3 && src_.substr(0, 3) == "\xEF\xBB\xBF" && offset >= 3) start = 3;
    uint32_t col = 1;
    for (uint32_t i = start; i < offset;) {
        size_t len = 1;
        decode_utf8(src_, i, len);
        bool cr_lf = src_[i] == '\r' && i + 1 < src_.size() && src_[i + 1] == '\n';
        if (!cr_lf) ++col;
        i += static_cast<uint32_t>(len);
    }
    LineCol lc;
    lc.line = static_cast<uint32_t>(line);
    lc.col = col;
    return lc;
}

// ---------------------------------------------------------------------------
// rustc_lexer: the raw cursor.

namespace {

static_assert(static_cast<uint8_t>(DocStyle::None) == RAW_DOC_NONE);
static_assert(static_cast<uint8_t>(DocStyle::Outer) == RAW_DOC_OUTER);
static_assert(static_cast<uint8_t>(DocStyle::Inner) == RAW_DOC_INNER);

Token project_token(const RustLexStreamToken& entry, std::string_view src, LexResult& out) {
    const RustLexCookedToken& cooked = entry.token;
    Token token;
    token.kind = static_cast<Tok>(cooked.kind);
    token.span = Span(cooked.lo, cooked.hi);
    token.kw = static_cast<Kw>(cooked.keyword);
    token.lit = static_cast<LitKind>(cooked.literal);
    token.raw = cooked.raw;
    token.synthetic = entry.synthetic;
    token.spacing = static_cast<Spacing>(entry.spacing);
    token.n_hashes = cooked.hashes;
    token.doc = static_cast<DocStyle>(cooked.doc);
    token.doc_kind = cooked.block ? CommentKind::Block : CommentKind::Line;
    if (cooked.underscore_symbol) {
        token.sym = "_";
    } else if (token.kind == Tok::Ident || token.kind == Tok::Lifetime ||
               token.kind == Tok::Literal || token.kind == Tok::DocComment) {
        token.sym = src.substr(cooked.symbol_start, cooked.symbol_end - cooked.symbol_start);
        if (cooked.intern_lifetime) {
            out.interned.push_back("'" + std::string(token.sym));
            token.sym = out.interned.back();
        }
    }
    if (cooked.suffix_start < cooked.hi)
        token.suffix = src.substr(cooked.suffix_start, cooked.hi - cooked.suffix_start);
    return token;
}

static_assert(static_cast<uint8_t>(Spacing::Alone) == RUST_LEX_ALONE);
static_assert(static_cast<uint8_t>(Spacing::Joint) == RUST_LEX_JOINT);
static_assert(static_cast<uint8_t>(Spacing::JointHidden) == RUST_LEX_JOINT_HIDDEN);

struct StreamOwner {
    RustLexStream stream{};
    ~StreamOwner() { rust_lex_stream_free(&stream); }
};

void project_diagnostics(std::vector<LexDiag>& target, const RustLexDiagnostic* source, size_t count) {
    target.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const RustLexDiagnostic& diag = source[i];
        target.push_back({std::string(diag.message, diag.message_size), Span(diag.span.lo, diag.span.hi)});
    }
}

}  // namespace

LexResult lex(std::string_view src, const LexOptions& opts) {
    StreamOwner owner;
    RustLexStream& stream = owner.stream;
    if (!rust_lex_stream(src.data(), src.size(), static_cast<RustLexEdition>(opts.edition),
                         opts.strip_shebang_frontmatter, &stream))
        throw std::bad_alloc();

    LexResult out;
    out.shebang = Span(stream.shebang.lo, stream.shebang.hi);
    out.frontmatter = Span(stream.frontmatter.lo, stream.frontmatter.hi);
    out.fatal = stream.fatal_index != SIZE_MAX;
    if (out.fatal) out.fatal_index = static_cast<int>(stream.fatal_index);
    project_diagnostics(out.errors, stream.errors, stream.error_count);
    project_diagnostics(out.late_errors, stream.late_errors, stream.late_error_count);
    out.comments.reserve(stream.comment_count);
    for (size_t i = 0; i < stream.comment_count; ++i) {
        const RustLexComment& comment = stream.comments[i];
        out.comments.push_back({comment.block ? CommentKind::Block : CommentKind::Line,
                                static_cast<DocStyle>(comment.doc), Span(comment.span.lo, comment.span.hi)});
    }
    out.tokens.reserve(stream.token_count);
    out.partner.reserve(stream.token_count);
    for (size_t i = 0; i < stream.token_count; ++i) {
        out.tokens.push_back(project_token(stream.tokens[i], src, out));
        out.partner.push_back(stream.tokens[i].partner);
    }
    return out;
}

}  // namespace rust
