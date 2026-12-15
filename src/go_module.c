// Metadata and cache naming for Go module import resolution.
#include "go_module.h"

#include <ctype.h>

typedef ARRAY(StrView) WordList;

static bool field_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
}

static bool next_word(StrView *text, StrView *word) {
    while (text->len && field_space(text->ptr[0])) *text = sv_tail(*text, 1);
    if (!text->len) return false;
    size_t length = 1;
    while (length < text->len && !field_space(text->ptr[length])) ++length;
    *word = sv_sub(*text, 0, length);
    *text = sv_tail(*text, length);
    return true;
}

static StrView unquote(StrView word) {
    if (word.len >= 2 && (word.ptr[0] == '"' || word.ptr[0] == '`') && word.ptr[word.len - 1] == word.ptr[0]) {
        return sv_sub(word, 1, word.len - 2);
    }
    return word;
}

static bool is_block_directive(StrView directive) {
    return sv_eq_cstr(directive, "require") || sv_eq_cstr(directive, "replace") ||
           sv_eq_cstr(directive, "exclude") || sv_eq_cstr(directive, "retract") ||
           sv_eq_cstr(directive, "tool") || sv_eq_cstr(directive, "godebug");
}

static void parse_replacement(GoModule *module, const WordList *words) {
    size_t arrow = 1;
    while (arrow < words->len && !sv_eq_cstr(words->items[arrow], "=>")) ++arrow;
    if (arrow < 2 || arrow + 1 >= words->len) return;
    const GoModuleReplacement replace = {
        .old_path = words->items[1],
        .old_version = arrow == 3 ? words->items[2] : SV_LIT(""),
        .new_path = words->items[arrow + 1],
        .new_version = arrow + 2 < words->len ? words->items[arrow + 2] : SV_LIT(""),
    };
    array_push(&module->replacements, replace);
}

GoModule go_module_parse(StrView source) {
    GoModule module = {0};
    WordList words = ARRAY_INIT;
    StrView block = SV_LIT("");
    StrView line;
    while (sv_split_next(&source, '\n', &line)) {
        const size_t comment = sv_find(line, SV_LIT("//"), 0);
        if (comment != SV_NPOS) line.len = comment;
        while (line.len && isspace((unsigned char)line.ptr[0])) line = sv_tail(line, 1);
        while (line.len && isspace((unsigned char)line.ptr[line.len - 1])) --line.len;
        if (!line.len) continue;
        if (block.len && sv_eq_cstr(line, ")")) {
            block = SV_LIT("");
            continue;
        }
        array_clear(&words);
        if (block.len) array_push(&words, block);
        StrView word;
        while (next_word(&line, &word)) array_push(&words, word);
        if (!words.len) continue;
        if (words.len == 2 && sv_eq_cstr(words.items[1], "(") && is_block_directive(words.items[0])) {
            block = words.items[0];
            continue;
        }
        for (size_t i = 0; i < words.len; ++i) words.items[i] = unquote(words.items[i]);
        if (sv_eq_cstr(words.items[0], "module") && words.len >= 2) {
            module.path = words.items[1];
            module.ok = true;
        } else if (sv_eq_cstr(words.items[0], "require") && words.len >= 3) {
            const GoModuleRequirement require = {words.items[1], words.items[2]};
            array_push(&module.requirements, require);
        } else if (sv_eq_cstr(words.items[0], "replace")) {
            parse_replacement(&module, &words);
        }
    }
    array_free(&words);
    return module;
}

void go_module_free(GoModule *module) {
    array_free(&module->requirements);
    array_free(&module->replacements);
    *module = (GoModule){0};
}

StrView go_module_flag(StrView flags, StrView name) {
    StrView word;
    while (next_word(&flags, &word)) {
        if (!sv_starts_with(word, SV_LIT("-"))) continue;
        for (size_t dash = 1; dash <= 2; ++dash) {
            if (dash == 2 && !sv_starts_with(word, SV_LIT("--"))) break;
            const StrView option = sv_tail(word, dash);
            if (option.len > name.len && option.ptr[name.len] == '=' && sv_starts_with(option, name)) {
                return sv_tail(option, name.len + 1);
            }
        }
    }
    return SV_LIT("");
}

void go_module_escape_path(StrView path, Str *out) {
    str_clear(out);
    for (size_t i = 0; i < path.len; ++i) {
        const unsigned char ch = (unsigned char)path.ptr[i];
        if (isupper(ch)) {
            str_push(out, '!');
            str_push(out, (char)tolower(ch));
        } else {
            str_push(out, (char)ch);
        }
    }
}

bool go_module_import_suffix(StrView path, StrView prefix, StrView *suffix) {
    if (sv_eq(path, prefix)) {
        *suffix = SV_LIT("");
        return true;
    }
    if (path.len > prefix.len && path.ptr[prefix.len] == '/' && sv_starts_with(path, prefix)) {
        *suffix = sv_tail(path, prefix.len);
        return true;
    }
    return false;
}
