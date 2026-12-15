// C++ compatibility wrappers over the Zig tokenizer.
#include "zig_ast.h"
#include "zig_tokenizer.h"

namespace zig {
namespace {

std::string_view view(StrView text) { return {text.ptr, text.len}; }

}  // namespace

std::string_view tokenTagName(TokenTag tag) {
    return view(zig_token_tag_name(static_cast<ZigTokenTag>(tag)));
}

std::string_view tokenLexeme(TokenTag tag) {
    return view(zig_token_lexeme(static_cast<ZigTokenTag>(tag)));
}

std::string_view tokenSymbol(TokenTag tag) {
    return view(zig_token_symbol(static_cast<ZigTokenTag>(tag)));
}

std::optional<TokenTag> getKeyword(std::string_view bytes) {
    ZigTokenTag tag;
    if (!zig_token_keyword(sv_make(bytes.data(), bytes.size()), &tag)) return std::nullopt;
    return static_cast<TokenTag>(tag);
}

Tokenizer Tokenizer::init(const char *buffer, std::size_t len) {
    ZigTokenizer scanner = zig_tokenizer_init(buffer, len);
    return {scanner.buffer, scanner.len, scanner.index};
}

Token Tokenizer::next() {
    ZigTokenizer scanner{buffer, len, index};
    ZigToken result = zig_tokenizer_next(&scanner);
    index = scanner.index;
    return {static_cast<TokenTag>(result.tag), result.start, result.end};
}

}  // namespace zig
