#ifndef MEP_GO_PARSE_H
#define MEP_GO_PARSE_H

// mep's Go parser: a port of Go's go/scanner and go/parser (Go 1.26), so
// syntax errors carry go/parser's messages at its positions, and the tree
// is go/ast's (go_ast.h). gofmt -e is the oracle (`just go-parse-check`).
//
// One difference by design: go/parser stops at a nesting depth of 100,000
// (Go's stacks grow); this parser stops at Options::max_nest (default
// 10,000; 2,500 in sanitizer builds) with the same message, because it runs on a fixed stack
// inside the editor.

#include "go_ast_nodes.h"
#include "go_lines.h"
#include "go_scan.h"

// Sanitizers make every frame several times larger; keep the same 8 MB stack safe there.
#if defined(__SANITIZE_ADDRESS__)
#define GO_PARSE_DEFAULT_MAX_NEST 2500
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GO_PARSE_DEFAULT_MAX_NEST 2500
#else
#define GO_PARSE_DEFAULT_MAX_NEST 10000
#endif
#else
#define GO_PARSE_DEFAULT_MAX_NEST 10000
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoParseError {
    int offset, line, column;
    Str message;
} GoParseError;
typedef ARRAY(GoParseError) GoParseErrors;

typedef struct GoParseOptions {
    bool all_errors;
    bool parse_comments;
    int max_nest;
} GoParseOptions;

typedef struct GoParseResult {
    GoAstStorage *arena;
    GoAstFile *file;
    GoParseErrors errors;
    GoLineOffsets lines;
} GoParseResult;

typedef struct GoParseToken {
    GoAstPos pos, end;
    GoToken token;
    Str literal;
} GoParseToken;
typedef ARRAY(GoParseToken) GoParseTokens;

/** @brief Initializes an owned result. The file is always present, even on parse failure. */
void go_parse_file(StrView source, GoParseOptions options, GoParseResult *out);
void go_parse_result_free(GoParseResult *result);

/** @brief Initializes an owned token array, optionally collecting diagnostics in scan order. */
void go_parse_scan(StrView source, GoParseTokens *tokens, GoParseErrors *errors);
void go_parse_tokens_free(GoParseTokens *tokens);
void go_parse_errors_free(GoParseErrors *errors);

#ifdef __cplusplus
}

// --- C++ shim
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "go_ast.h"

namespace goparse {

struct Error {
    int offset = 0;  // byte offset of the position
    int line = 0;    // 1-based
    int col = 0;     // 1-based, in bytes (go/token's Column)
    std::string msg;
};

constexpr int kDefaultMaxNest = GO_PARSE_DEFAULT_MAX_NEST;

struct Options {
    bool all_errors = true;      // go/parser's AllErrors (gofmt -e); else at most 10, one per line
    bool parse_comments = true;  // ParseComments
    int max_nest = kDefaultMaxNest;
};

struct Result {
    std::unique_ptr<goast::Arena> arena;
    goast::File *file = nullptr;  // never null (an empty File when the package clause fails)
    std::vector<Error> errors;    // sorted by position, then message
    std::vector<int> lines;       // byte offset of each line start (go/token's line table)
    /** @brief go/token's Position: 1-based line and byte column of a Pos. */
    void LineCol(goast::Pos p, int *line, int *col) const {
        const auto position = go_line_position(lines.data(), lines.size(), p);
        *line = position.line;
        *col = position.column;
    }
    int Line(goast::Pos p) const { return go_line_position(lines.data(), lines.size(), p).line; }
};

namespace detail {
inline void AppendErrors(GoParseErrors &errors, std::vector<Error> &out) {
    out.reserve(out.size() + errors.len);
    for (size_t i = 0; i < errors.len; ++i) {
        auto &error = errors.items[i];
        out.push_back({error.offset, error.line, error.column, mepc::take_std(error.message)});
    }
}
}  // namespace detail

/** @brief Parses one Go source file. */
inline Result ParseFile(std::string_view src, const Options &opts = {}) {
    GoParseResult parsed{};
    const std::unique_ptr<GoParseResult, decltype(&go_parse_result_free)> owned(&parsed, go_parse_result_free);
    go_parse_file(mepc::sv(src), {opts.all_errors, opts.parse_comments, opts.max_nest}, &parsed);
    Result out;
    out.arena = std::make_unique<goast::Arena>();
    *out.arena = goast::Arena(std::exchange(parsed.arena, nullptr));
    out.file = parsed.file;
    detail::AppendErrors(parsed.errors, out.errors);
    out.lines.assign(parsed.lines.items, parsed.lines.items + parsed.lines.len);
    return out;
}

// --- the scanner, for tools that want tokens ---------------------------------

struct Token {
    goast::Pos pos = goast::NoPos;
    goast::Tok tok = goast::Tok::EOF_;
    std::string lit;
    goast::Pos end = goast::NoPos;  // just after the token's text in the source
};

/** @brief go/scanner over the whole file with ScanComments (semicolons inserted as Go does). */
inline std::vector<Token> Scan(std::string_view src, std::vector<Error> *errors = nullptr) {
    GoParseTokens tokens{};
    GoParseErrors diagnostics{};
    const std::unique_ptr<GoParseTokens, decltype(&go_parse_tokens_free)> owned(&tokens, go_parse_tokens_free);
    const std::unique_ptr<GoParseErrors, decltype(&go_parse_errors_free)> owned_errors(&diagnostics, go_parse_errors_free);
    go_parse_scan(mepc::sv(src), &tokens, errors ? &diagnostics : nullptr);
    std::vector<Token> out;
    out.reserve(tokens.len);
    for (size_t i = 0; i < tokens.len; ++i) {
        auto &token = tokens.items[i];
        out.push_back({token.pos, static_cast<goast::Tok>(token.token), mepc::take_std(token.literal), token.end});
    }
    if (errors) detail::AppendErrors(diagnostics, *errors);
    return out;
}

/** @brief strconv.QuoteRune. */
inline std::string QuoteRune(uint32_t r) {
    mepc::OwnedStr out;
    go_quote_rune(out.get(), r);
    return out.str();
}
/** @brief strconv.Unquote for a Go string, rune or raw string literal; false when it is not one. */
inline bool Unquote(std::string_view lit, std::string *out) {
    mepc::OwnedStr result;
    const bool ok = go_unquote(mepc::sv(lit), result.get());
    *out = result.str();
    return ok;
}

}  // namespace goparse
#endif  // __cplusplus

#endif
