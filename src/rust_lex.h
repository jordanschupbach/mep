// rust_lex.h -- mep's Rust lexer: raw tokens, literal "cooking", token
// gluing and the delimiter (token-tree) check, with byte spans.
//
// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR
// Apache-2.0): rustc_lexer/src/lib.rs (the raw cursor),
// rustc_parse/src/lexer/mod.rs (cooking: keywords, literal validation,
// unescape errors, unknown prefixes, guarded strings), lexer/tokentrees.rs +
// lexer/diagnostics.rs (gluing `<` `=` into `<=`, the delimiter errors) and
// rustc-literal-escaper 0.0.7 (escape checks). Every comment is kept (kind
// and span) for the formatter.
//
// Positions are byte offsets into the caller's text. Unlike rustc the text
// is not normalised first: a leading BOM is skipped and "\r\n" counts as a
// newline everywhere rustc's CRLF->LF normalisation would make it one.
#pragma once

#include "rust_lex_keyword.h"
#include "rust_lex_token.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace rust {

/// Half-open byte range [lo, hi) into the source text.
struct Span {
    uint32_t lo = 0;
    uint32_t hi = 0;
    constexpr Span() = default;
    constexpr Span(uint32_t l, uint32_t h) : lo(l), hi(h) {}
    /// rustc's `Span::to`: from the start of the earlier to the end of the later.
    Span to(Span o) const { return Span(lo < o.lo ? lo : o.lo, hi > o.hi ? hi : o.hi); }
    Span shrink_to_lo() const { return Span(lo, lo); }
    Span shrink_to_hi() const { return Span(hi, hi); }
    /// rustc's `Span::until`: from our start to the start of `o`.
    Span until(Span o) const { return Span(lo, o.lo > lo ? o.lo : lo); }
    /// rustc's `Span::between`: from our end to the start of `o`.
    Span between(Span o) const { return Span(hi, o.lo > hi ? o.lo : hi); }
    Span with_lo(uint32_t l) const { return Span(l, hi); }
    Span with_hi(uint32_t h) const { return Span(lo, h); }
    bool is_empty() const { return lo == hi; }
    bool contains(Span o) const { return lo <= o.lo && o.hi <= hi; }
    bool operator==(const Span& o) const { return lo == o.lo && hi == o.hi; }
    bool operator!=(const Span& o) const { return !(*this == o); }
};

enum class Edition : uint8_t { E2015 = RUST_EDITION_E2015, E2018 = RUST_EDITION_E2018,
                               E2021 = RUST_EDITION_E2021, E2024 = RUST_EDITION_E2024 };

/// Token kinds: rustc_ast::token::TokenKind without the macro-expansion-only
/// kinds (NtIdent, NtLifetime, invisible delimiters).
enum class Tok : uint8_t {
    // Expression-operator symbols.
    Eq = RUST_TOK_Eq, Lt = RUST_TOK_Lt, Le = RUST_TOK_Le, EqEq = RUST_TOK_EqEq, Ne = RUST_TOK_Ne, Ge =
    RUST_TOK_Ge, Gt = RUST_TOK_Gt, AndAnd = RUST_TOK_AndAnd, OrOr = RUST_TOK_OrOr, Bang = RUST_TOK_Bang, Tilde
    = RUST_TOK_Tilde, Plus = RUST_TOK_Plus, Minus = RUST_TOK_Minus, Star = RUST_TOK_Star, Slash =
    RUST_TOK_Slash, Percent = RUST_TOK_Percent, Caret = RUST_TOK_Caret,
    And = RUST_TOK_And, Or = RUST_TOK_Or, Shl = RUST_TOK_Shl, Shr = RUST_TOK_Shr, PlusEq = RUST_TOK_PlusEq,
    MinusEq = RUST_TOK_MinusEq, StarEq = RUST_TOK_StarEq, SlashEq = RUST_TOK_SlashEq, PercentEq =
    RUST_TOK_PercentEq, CaretEq = RUST_TOK_CaretEq, AndEq = RUST_TOK_AndEq, OrEq = RUST_TOK_OrEq, ShlEq =
    RUST_TOK_ShlEq, ShrEq = RUST_TOK_ShrEq,
    // Structural symbols.
    At = RUST_TOK_At, Dot = RUST_TOK_Dot, DotDot = RUST_TOK_DotDot, DotDotDot = RUST_TOK_DotDotDot, DotDotEq =
    RUST_TOK_DotDotEq, Comma = RUST_TOK_Comma, Semi = RUST_TOK_Semi, Colon = RUST_TOK_Colon, PathSep =
    RUST_TOK_PathSep, RArrow = RUST_TOK_RArrow, LArrow = RUST_TOK_LArrow, FatArrow = RUST_TOK_FatArrow, Pound
    = RUST_TOK_Pound,
    Dollar = RUST_TOK_Dollar, Question = RUST_TOK_Question, SingleQuote = RUST_TOK_SingleQuote,
    OpenParen = RUST_TOK_OpenParen, CloseParen = RUST_TOK_CloseParen, OpenBrace = RUST_TOK_OpenBrace,
    CloseBrace = RUST_TOK_CloseBrace, OpenBracket = RUST_TOK_OpenBracket, CloseBracket =
    RUST_TOK_CloseBracket,
    // Literals and names.
    Literal = RUST_TOK_Literal, Ident = RUST_TOK_Ident, Lifetime = RUST_TOK_Lifetime, DocComment =
    RUST_TOK_DocComment,
    Eof = RUST_TOK_Eof,
};

enum class LitKind : uint8_t {
    Bool = RUST_LIT_Bool,
    Byte = RUST_LIT_Byte,
    Char = RUST_LIT_Char,
    Integer = RUST_LIT_Integer,
    Float = RUST_LIT_Float,
    Str = RUST_LIT_Str,
    StrRaw = RUST_LIT_StrRaw,
    ByteStr = RUST_LIT_ByteStr,
    ByteStrRaw = RUST_LIT_ByteStrRaw,
    CStr = RUST_LIT_CStr,
    CStrRaw = RUST_LIT_CStrRaw,
    Err = RUST_LIT_Err
};

/// rustc_ast::tokenstream::Spacing of a token relative to the next one.
enum class Spacing : uint8_t { Alone, Joint, JointHidden };

enum class Delim : uint8_t { Paren, Brace, Bracket };

/// Identifiers with a meaning to the parser, in rustc_span's `kw` order so the
/// range predicates (`is_used_keyword` ...) carry over. `None` is any other name.
enum class Kw : uint8_t {
    None = RUST_KW_None,
    // Special reserved identifiers.
    Underscore = RUST_KW_Underscore,
    // Used keywords (always).
    As = RUST_KW_As, Break = RUST_KW_Break, Const = RUST_KW_Const, Continue = RUST_KW_Continue, Crate =
    RUST_KW_Crate, Else = RUST_KW_Else, Enum = RUST_KW_Enum, Extern = RUST_KW_Extern, False = RUST_KW_False, Fn
    = RUST_KW_Fn, For = RUST_KW_For, If = RUST_KW_If, Impl = RUST_KW_Impl, In = RUST_KW_In, Let = RUST_KW_Let,
    Loop = RUST_KW_Loop, Match = RUST_KW_Match, Mod = RUST_KW_Mod,
    Move = RUST_KW_Move, Mut = RUST_KW_Mut, Pub = RUST_KW_Pub, Ref = RUST_KW_Ref, Return = RUST_KW_Return,
    SelfLower = RUST_KW_SelfLower, SelfUpper = RUST_KW_SelfUpper, Static = RUST_KW_Static, Struct =
    RUST_KW_Struct, Super = RUST_KW_Super, Trait = RUST_KW_Trait, True = RUST_KW_True, Type = RUST_KW_Type,
    Unsafe = RUST_KW_Unsafe, Use = RUST_KW_Use,
    Where = RUST_KW_Where, While = RUST_KW_While,
    // Unused keywords (always).
    Abstract = RUST_KW_Abstract, Become = RUST_KW_Become, Box = RUST_KW_Box, Do = RUST_KW_Do, Final =
    RUST_KW_Final, Macro = RUST_KW_Macro, Override = RUST_KW_Override, Priv = RUST_KW_Priv, Typeof =
    RUST_KW_Typeof, Unsized = RUST_KW_Unsized, Virtual = RUST_KW_Virtual, Yield = RUST_KW_Yield,
    // Edition-dependent used keywords (2018+).
    Async = RUST_KW_Async, Await = RUST_KW_Await, Dyn = RUST_KW_Dyn,
    // Edition-dependent unused keywords: gen (2024+), try (2018+).
    Gen = RUST_KW_Gen, Try = RUST_KW_Try,
    // Weak keywords.
    Auto = RUST_KW_Auto, Builtin = RUST_KW_Builtin, Catch = RUST_KW_Catch, ContractEnsures =
    RUST_KW_ContractEnsures, ContractRequires = RUST_KW_ContractRequires, Default = RUST_KW_Default, MacroRules
    = RUST_KW_MacroRules, Raw = RUST_KW_Raw, Reuse = RUST_KW_Reuse, Safe = RUST_KW_Safe, Union = RUST_KW_Union,
    Yeet = RUST_KW_Yeet,
    // Other symbols the parser compares names against (`sym::...`), not keywords.
    SymIs = RUST_KW_SymIs, SymPin = RUST_KW_SymPin, SymOffsetOf = RUST_KW_SymOffsetOf, SymFieldOf =
    RUST_KW_SymFieldOf, SymNull = RUST_KW_SymNull, SymCfgSelect = RUST_KW_SymCfgSelect, SymUnsafeBinderCast =
    RUST_KW_SymUnsafeBinderCast, SymWrapBinder = RUST_KW_SymWrapBinder,
    SymUnwrapBinder = RUST_KW_SymUnwrapBinder, SymBikeshed = RUST_KW_SymBikeshed,
};

const char* kw_str(Kw k);
/// The keyword id of `name` (raw-ness ignored), or Kw::None.
Kw kw_lookup(std::string_view name);

/// rustc's Symbol predicates on a keyword id, edition-aware.
bool kw_is_special(Kw k);
bool kw_is_used_keyword(Kw k, Edition e);
bool kw_is_unused_keyword(Kw k, Edition e);
bool kw_is_reserved(Kw k, Edition e);
bool kw_is_path_segment_keyword(Kw k);

enum class CommentKind : uint8_t { Line, Block };
enum class DocStyle : uint8_t { None, Outer, Inner };

struct Token {
    Tok kind = Tok::Question;
    /// Ident: the keyword id of the name (also set for raw idents; the
    /// keyword predicates check `raw` themselves). Lifetime: the id of the
    /// name after the `'` (`'static` -> Static, `'_` -> Underscore).
    Kw kw = Kw::None;
    bool raw = false;              // Ident `r#x`, Lifetime `'r#x`
    LitKind lit = LitKind::Err;    // Literal
    uint8_t n_hashes = 0;          // raw string literals
    DocStyle doc = DocStyle::None; // DocComment: Outer or Inner
    CommentKind doc_kind = CommentKind::Line;
    Spacing spacing = Spacing::Alone;
    bool synthetic = false;        // a close delimiter inserted by delimiter recovery
    Span span;
    /// Ident: the name (without `r#`). Lifetime: the name with its `'`.
    /// Literal: rustc's symbol (the contents between the quotes, or the
    /// whole text for numbers / errors). DocComment: the text after `//!`,
    /// `/**` ... Points into the source, or into LexResult::interned.
    std::string_view sym;
    /// Literal suffix (`u8` in `1u8`), empty if none.
    std::string_view suffix;

    bool is(Tok k) const { return kind == k; }
};

struct Comment {
    CommentKind kind = CommentKind::Line;
    DocStyle doc = DocStyle::None;
    Span span;        // the whole comment, `//` to end of line (exclusive of the newline) or `/*` to `*/`
};

struct LexDiag {
    std::string message;
    Span span;
};

struct LexOptions {
    Edition edition = Edition::E2021;
    /// Strip `#!...` and a `---` frontmatter block, as rustc does for a crate root.
    bool strip_shebang_frontmatter = true;
};

struct LexResult {
    /// Glued tokens, ending in Eof. With delimiter recovery on (the default),
    /// unmatched closing delimiters are dropped and missing ones inserted as
    /// zero-width `synthetic` tokens, so delimiters always balance.
    std::vector<Token> tokens;
    /// For each delimiter token, the index of its partner; UINT32_MAX otherwise.
    std::vector<uint32_t> partner;
    std::vector<Comment> comments;
    /// Errors in rustc's emission order: lexer errors, then the delimiter
    /// errors (which in rustc stop compilation before parsing).
    std::vector<LexDiag> errors;
    /// Errors rustc stashes or reports after parsing ("lifetimes cannot start
    /// with a number", emoji identifiers).
    std::vector<LexDiag> late_errors;
    /// A lexer error rustc treats as fatal (unterminated literal / comment) or
    /// a delimiter error: rustc never parses such a file.
    bool fatal = false;
    /// Index into `errors` of the first error that was fatal, or -1.
    int fatal_index = -1;
    Span shebang;      // empty if none
    Span frontmatter;  // empty if none
    /// Backing store for token symbols that are not substrings of the source
    /// (raw lifetimes `'r#a` -> `'a`).
    std::deque<std::string> interned;
};

/// Lex `src`. The returned views point into `src`, which must outlive the result.
LexResult lex(std::string_view src, const LexOptions& opts);

/// rustc_lexer predicates.
bool is_whitespace(uint32_t c);
bool is_id_start(uint32_t c);
bool is_id_continue(uint32_t c);
/// Decode one UTF-8 code point at `s[i]`; sets `len` (1 for invalid bytes).
uint32_t decode_utf8(std::string_view s, size_t i, size_t& len);

/// pprust::token_to_string for one token: the source text for names and
/// literals, the spelling for punctuation, "<eof>" for Eof.
std::string token_to_string(const Token& t, std::string_view src);
/// The spelling of a punctuation kind ("::", "=>", ...).
const char* tok_str(Tok k);
bool tok_is_punct(Tok k);

/// Line / column (1-based, columns in characters as rustc prints them).
struct LineCol {
    uint32_t line = 1;
    uint32_t col = 1;
};
class LineIndex {
public:
    explicit LineIndex(std::string_view src);
    LineCol at(uint32_t offset) const;

private:
    std::string_view src_;
    std::vector<uint32_t> starts_;
};

}  // namespace rust
