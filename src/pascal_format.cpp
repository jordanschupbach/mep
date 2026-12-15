// C++ callers of the native Pascal formatter and lexer.
#include "pascal_format.h"

#include "base/cxx_shim.h"
#include "pascal_lexer.h"

#include <memory>

namespace pasfmt {

std::string Lower(std::string_view s) {
    Str lower{};
    pascal_lower(mepc::sv(s), &lower);
    return mepc::take_std(lower);
}

bool IsReserved(std::string_view word) { return pascal_is_reserved(mepc::sv(word)); }

LexResult LexChecked(std::string_view src) {
    PascalLexResult native{};
    const std::unique_ptr<PascalLexResult, decltype(&pascal_lex_free)> owner(&native, pascal_lex_free);
    pascal_lex(mepc::sv(src), &native);
    LexResult result;
    result.toks.reserve(native.tokens.len);
    for (size_t i = 0; i < native.tokens.len; ++i) {
        const PascalToken &t = native.tokens.items[i];
        result.toks.push_back({static_cast<TokKind>(t.kind), mepc::view(t.text),
                               t.offset, t.line, t.col, t.end_line});
    }
    result.error = mepc::take_std(native.error);
    result.error_line = native.error_line;
    return result;
}

std::vector<Token> Lex(std::string_view src) { return LexChecked(src).toks; }

Result Format(std::string_view src, const Options &opts) {
    PascalFormatResult native{};
    const std::unique_ptr<PascalFormatResult, decltype(&pascal_format_result_free)> owner(&native,
                                                                                        pascal_format_result_free);
    pascal_format(mepc::sv(src), &opts, &native);
    return {native.ok, mepc::take_std(native.text), mepc::take_std(native.error), native.error_line};
}

}  // namespace pasfmt
