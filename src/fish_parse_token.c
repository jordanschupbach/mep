#include "fish_parse_token.h"

#include "fish_unescape.h"

#define KEYWORD(word, kw, prefix) {U##word, sizeof(word) - 1, word, FISH_KW_##kw, prefix}
static const struct {
    const char32_t *text;
    size_t len;
    const char *name;
    FishCheckKw kw;
    bool prefix;
} keywords[] = {
    KEYWORD("!", Exclam, true),
    KEYWORD("and", And, true),
    KEYWORD("begin", Begin, true),
    KEYWORD("builtin", Builtin, true),
    KEYWORD("case", Case, false),
    KEYWORD("command", Command, true),
    KEYWORD("else", Else, true),
    KEYWORD("end", End, false),
    KEYWORD("exec", Exec, true),
    KEYWORD("for", For, false),
    KEYWORD("function", Function, false),
    KEYWORD("if", If, true),
    KEYWORD("in", In, false),
    KEYWORD("not", Not, true),
    KEYWORD("or", Or, true),
    KEYWORD("switch", Switch, false),
    KEYWORD("time", Time, true),
    KEYWORD("while", While, true),
};
#undef KEYWORD

static size_t keyword_index(const char32_t *text, size_t len) {
    const size_t count = sizeof keywords / sizeof *keywords;
    bool needs_unescape = false;
    for (size_t i = 0; i < len; i++) {
        char32_t c = text[i];
        if (!fish_keyword_char(c)) return count;
        if (c == U'"' || c == U'\'' || c == U'\\') needs_unescape = true;
    }
    FishUnescaped buffer = ARRAY_INIT;
    if (needs_unescape) {
        if (!fish_unescape(text, len, false, false, false, &buffer)) {
            fish_unescaped_free(&buffer);
            return count;
        }
        text = buffer.items;
        len = buffer.len;
    }
    size_t index = 0;
    for (; index < count; index++) {
        if (keywords[index].len == len && memcmp(text, keywords[index].text, len * sizeof *text) == 0)
            break;
    }
    fish_unescaped_free(&buffer);
    return index;
}

bool fish_command_prefix(const char32_t *text, size_t len) {
    size_t index = keyword_index(text, len);
    return (index < sizeof keywords / sizeof *keywords && keywords[index].prefix) ||
           fish_assignment_equals(text, len, fish_valid_var_name_char) != SIZE_MAX;
}

const char *fish_keyword_name(FishCheckKw keyword) {
    for (size_t i = 0; i < sizeof keywords / sizeof *keywords; i++) {
        if (keywords[i].kw == keyword) return keywords[i].name;
    }
    return "unknown_keyword";
}

FishParseToken fish_parse_token_next(FishTokenizer *tokenizer) {
    static const FishCheckPTok types[] = {
        [FISH_TOKEN_String] = FISH_PTOK_String,
        [FISH_TOKEN_Pipe] = FISH_PTOK_Pipe,
        [FISH_TOKEN_Redirect] = FISH_PTOK_Redirection,
        [FISH_TOKEN_Background] = FISH_PTOK_Background,
        [FISH_TOKEN_End] = FISH_PTOK_End,
        [FISH_TOKEN_LeftBrace] = FISH_PTOK_LeftBrace,
        [FISH_TOKEN_RightBrace] = FISH_PTOK_RightBrace,
        [FISH_TOKEN_AndAnd] = FISH_PTOK_AndAnd,
        [FISH_TOKEN_OrOr] = FISH_PTOK_OrOr,
        [FISH_TOKEN_Error] = FISH_PTOK_TokenizerError,
        [FISH_TOKEN_Comment] = FISH_PTOK_Invalid,
    };
    const FishTokenizerOps ops = {0};
    FishToken token;
    if (!fish_tokenizer_next(tokenizer, &ops, &token))
        return (FishParseToken){.type = FISH_PTOK_Terminate, .start = SIZE_MAX};
    FishParseToken result = {.type = types[token.type], .start = token.offset, .len = token.length};
    if (token.type == FISH_TOKEN_Comment) return result;

    const char32_t *text = tokenizer->text + token.offset;
    size_t available = tokenizer->len - token.offset;
    size_t len = token.length < available ? token.length : available;
    if (token.type == FISH_TOKEN_String) {
        size_t index = keyword_index(text, len);
        if (index < sizeof keywords / sizeof *keywords) result.kw = keywords[index].kw;
    }
    result.dash = len && text[0] == U'-';
    result.help = (len == 2 && memcmp(text, U"-h", 2 * sizeof *text) == 0) ||
                  (len == 6 && memcmp(text, U"--help", 6 * sizeof *text) == 0);
    result.newline = token.type == FISH_TOKEN_End && len == 1 && text[0] == U'\n';
    result.may_assign = fish_assignment_equals(text, len, fish_valid_var_name_char) != SIZE_MAX;
    result.error = token.error;
    if (token.error != FISH_TOKERR_None && token.error_offset < token.length) {
        result.start += token.error_offset;
        result.len = token.error_length;
    }
    return result;
}
