// mep's own Visual Basic (VB.NET) formatter: see vb_format.h for what it does.
//
// The source is lexed once (Lex, shared with mep-vb-lsp) and re-emitted line
// by line: line breaks are never added or removed, so line N of the output is
// line N of the input. Each physical line is either the start of a statement
// (indented by the block structure) or the continuation of one (explicit ` _`,
// an implicit continuation after `,` `(` `{` an operator..., or an unclosed
// bracket), indented one level per earlier line that opened a bracket still
// open, at least one. A multi-line lambda (`Function(x)` / `Sub()` ending a
// line inside a statement) is a block of its own whose `End Function` /
// `End Sub` line resumes the statement around it.

#include "vb_format.h"
#include "base/cxx_shim.h"

#include <string>
#include <vector>

namespace vbfmt {

bool IEquals(std::string_view a, std::string_view b) {
    return vb_lex_iequals(mepc::sv(a), mepc::sv(b));
}

const char *ReservedKeyword(std::string_view word) { return vb_lex_reserved(mepc::sv(word)); }
const char *AnyKeyword(std::string_view word) { return vb_lex_keyword(mepc::sv(word)); }

namespace {

struct LexStorage {
    VbLexTokens tokens{};
    explicit LexStorage(std::string_view source) { vb_lex(mepc::sv(source), &tokens); }
    ~LexStorage() { free(tokens.items); }
};

std::vector<Token> Project(const VbLexTokens &tokens) {
    std::vector<Token> out;
    out.reserve(tokens.len);
    for (size_t i = 0; i < tokens.len; ++i) {
        const VbLexToken &t = tokens.items[i];
        out.push_back({static_cast<TokKind>(t.kind), mepc::view(t.text), t.line, t.col, t.end_line, t.canon});
    }
    return out;
}

}  // namespace

std::vector<Token> Lex(std::string_view source) {
    const LexStorage parsed(source);
    return Project(parsed.tokens);
}

Result Format(std::string_view source, const Options &options) {
    struct Formatted {
        VbFormatResult result;
        ~Formatted() { vb_format_result_free(&result); }
    } formatted{vb_format_source(mepc::sv(source), &options)};
    const auto &r = formatted.result;
    return {r.ok, mepc::to_std(r.text), mepc::to_std(r.error), r.error_line};
}

}  // namespace vbfmt
