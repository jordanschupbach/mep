// mep's own PHP formatter and the lexer it shares with mep-php-lsp: see
// php_format.h.
#include "php_format.h"

#include "base/cxx_shim.h"
#include "php_lex.h"

#include <cctype>
#include <memory>

namespace phpfmt {

namespace {

std::vector<Token> LexNative(std::string_view source, bool code) {
    auto native = php_lex(mepc::sv(source), code);
    const std::unique_ptr<PhpTokens, decltype(&php_tokens_free)> owner(&native, php_tokens_free);
    std::vector<Token> result;
    result.reserve(native.len);
    for (size_t i = 0; i < native.len; ++i) {
        const auto &t = native.items[i];
        result.push_back({static_cast<TokKind>(t.kind), mepc::view(t.text), t.offset, t.line, t.col, t.end_line});
    }
    return result;
}

}  // namespace

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool IsKeyword(std::string_view word) { return php_is_keyword(mepc::sv(word)); }
std::vector<Token> Lex(std::string_view src) { return LexNative(src, false); }
std::vector<Token> LexCode(std::string_view src) { return LexNative(src, true); }

Result Format(std::string_view src, const Options &opts) {
    PhpFormatResult native{};
    php_format(mepc::sv(src), &opts, &native);
    const std::unique_ptr<PhpFormatResult, decltype(&php_format_result_free)> owner(&native, php_format_result_free);
    return {native.ok, mepc::take_std(native.text), mepc::take_std(native.error), native.error_line};
}

}  // namespace phpfmt
