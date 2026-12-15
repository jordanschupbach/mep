#include "fish_lsp_help.h"

#include <ctype.h>

#include "fish_lsp_navigation.h"

static const char *const keywords[] = {
    "and", "begin", "break", "builtin", "case", "command", "continue", "else", "end", "exec",
    "for", "function", "if", "in", "not", "or", "return", "switch", "time", "while",
};

const char *const *fish_lsp_keywords(size_t *count) {
    *count = sizeof keywords / sizeof *keywords;
    return keywords;
}

bool fish_lsp_name_byte(char c) { return isalnum((unsigned char)c) || c == '_'; }

static bool command_prefix(StrView word) {
    static const char *const prefix[] = {
        "and", "or", "not", "!", "if", "while", "else", "begin", "command", "builtin", "exec", "time",
    };
    for (size_t i = 0; i < sizeof prefix / sizeof *prefix; i++) if (sv_eq_cstr(word, prefix[i])) return true;
    return memchr(word.ptr, '=', word.len) != NULL;
}

FishLspLineWords fish_lsp_words_before(StrView line, size_t col, bool *at_command) {
    FishLspLineWords words = ARRAY_INIT;
    size_t first = 0;
    char quote = 0;
    *at_command = true;
    for (size_t i = 0; i < col && i < line.len; i++) {
        char c = line.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') quote = c;
        if (c == ' ' || c == '\t') {
            if (i > first) array_push(&words, sv_sub(line, first, i - first));
            first = i + 1;
        } else if (c && strchr(";|&(){}", c)) {
            array_clear(&words);
            first = i + 1;
        } else if (c == '#' && i == first) {
            array_clear(&words);
            array_push(&words, SV_LIT("#"));
            return words;
        }
    }
    size_t prefix = 0;
    while (prefix < words.len && command_prefix(words.items[prefix])) prefix++;
    if (prefix) array_remove_n(&words, 0, prefix);
    *at_command = !words.len;
    return words;
}

Str fish_lsp_function_signature(const FishLspFunction *function) {
    Str signature = str_from(str_view(&function->name));
    for (size_t i = 0; i < function->args.len; i++) {
        str_push(&signature, ' ');
        str_append(&signature, str_view(&function->args.items[i]));
    }
    return signature;
}

static const char *vocab_description(const FishVocabEntry *entry) {
    return entry->builtin ? "fish builtin" : "function shipped with fish";
}

static Str vocab_markdown(const FishVocabEntry *entry) {
    Str text = STR_INIT;
    str_append_cstr(&text, "```fish\n");
    str_append_cstr(&text, *entry->synopsis ? entry->synopsis : entry->name);
    str_append_cstr(&text, "\n```\n");
    str_append_cstr(&text, vocab_description(entry));
    str_append_cstr(&text, " \xC2\xB7 `help ");
    str_append_cstr(&text, entry->name);
    str_push(&text, '`');
    return text;
}

static FishLspNativeHover hover_variable(const FishLspIndex *index, FishLspSourceView source,
                                         const StrView *lines, size_t line_count, const FishLspIndexedVariable *var) {
    StrView name = str_view(&var->name);
    Str text = str_from_cstr("```fish\n$");
    str_append(&text, name);
    str_append_cstr(&text, "\n```\n");
    for (size_t i = 0; i < index->variables.len; i++) {
        const FishLspIndexedVariable *def = &index->variables.items[i];
        if (!def->definition || def->scope != var->scope || !sv_eq(str_view(&def->name), name)) continue;
        int line, col;
        fish_lsp_source_position(source, def->range.start, &line, &col);
        StrView body = (size_t)line < line_count ? lines[line] : SV_LIT("");
        size_t first = 0;
        while (first < body.len && (body.ptr[first] == ' ' || body.ptr[first] == '\t')) first++;
        if (first < body.len) body = sv_tail(body, first);
        if (var->scope >= 0) {
            str_append_cstr(&text, "local to `");
            str_append(&text, str_view(&index->functions.items[var->scope].declaration.name));
            str_push(&text, '`');
        } else {
            str_append_cstr(&text, "global");
        }
        str_appendf(&text, ", set on line %d:\n```fish\n", line + 1);
        str_append(&text, body);
        str_append_cstr(&text, "\n```");
        return (FishLspNativeHover){true, var->range, text};
    }
    str_append_cstr(&text, fish_lsp_known_variable(name) ? "a variable fish sets" : "not set in this file");
    return (FishLspNativeHover){true, var->range, text};
}

FishLspNativeHover fish_lsp_hover(const FishLspIndex *index, FishLspSourceView source,
                                  const StrView *lines, size_t line_count, size_t offset) {
    if (offset > source.len) offset = source.len;
    const FishLspIndexedVariable *var = fish_lsp_variable_at(index, offset);
    if (var) return hover_variable(index, source, lines, line_count, var);
    FishLspNativeTarget target = fish_lsp_function_at(index, offset);
    if (target.found) {
        int id = fish_lsp_function_by_name(index, target.name);
        const FishLspFunction *function = &index->functions.items[id].declaration;
        int line, col;
        fish_lsp_source_position(source, function->name_range.start, &line, &col);
        Str text = str_from_cstr("```fish\nfunction ");
        Str signature = fish_lsp_function_signature(function);
        str_append(&text, str_view(&signature));
        str_free(&signature);
        str_append_cstr(&text, "\n```\n");
        if (function->description.len) {
            str_append(&text, str_view(&function->description));
            str_append_cstr(&text, "\n\n");
        }
        str_appendf(&text, "defined on line %d", line + 1);
        return (FishLspNativeHover){true, target.range, text};
    }

    for (size_t i = 0; i < index->statements.len; i++) {
        const FishLspStatement *stmt = &index->statements.items[i].statement;
        FishCheckRange range = stmt->command_range;
        if (!stmt->plain || offset < range.start || offset - range.start > range.len) continue;
        const FishVocabEntry *entry = fish_vocab_find(str_cstr(&stmt->command), stmt->command.len);
        if (entry) return (FishLspNativeHover){true, range, vocab_markdown(entry)};
        break;
    }
    size_t first = offset, end = offset;
    while (first && source.text[first - 1] < 0x80 && fish_lsp_name_byte((char)source.text[first - 1])) first--;
    while (end < source.len && source.text[end] < 0x80 && fish_lsp_name_byte((char)source.text[end])) end++;
    if (end > first) {
        Str word = fish_validation_encode(source.text + first, end - first);
        for (size_t i = 0; i < sizeof keywords / sizeof *keywords; i++) {
            if (!sv_eq_cstr(str_view(&word), keywords[i])) continue;
            const FishVocabEntry *entry = fish_vocab_find(str_cstr(&word), word.len);
            str_free(&word);
            if (entry) return (FishLspNativeHover){true, {first, end - first}, vocab_markdown(entry)};
            return (FishLspNativeHover){0};
        }
        str_free(&word);
    }
    return (FishLspNativeHover){0};
}

static StrView synopsis_label(const FishVocabEntry *entry, const FishLspLineWords *words) {
    StrView synopsis = sv_from_cstr(entry->synopsis);
    const char *newline = memchr(synopsis.ptr, '\n', synopsis.len);
    StrView label = newline ? sv_sub(synopsis, 0, (size_t)(newline - synopsis.ptr)) : synopsis;
    if (words->len < 2) return label;
    Str prefix = str_from(words->items[0]);
    str_push(&prefix, ' ');
    str_append(&prefix, words->items[1]);
    str_push(&prefix, ' ');
    while (synopsis.len) {
        newline = memchr(synopsis.ptr, '\n', synopsis.len);
        StrView candidate = newline ? sv_sub(synopsis, 0, (size_t)(newline - synopsis.ptr)) : synopsis;
        if (candidate.len >= prefix.len && memcmp(candidate.ptr, prefix.ptr, prefix.len) == 0) {
            label = candidate;
            break;
        }
        if (!newline) break;
        synopsis = sv_tail(synopsis, candidate.len + 1);
    }
    str_free(&prefix);
    return label;
}

static void synopsis_params(FishLspNativeSignature *signature, StrView label) {
    const char *space = memchr(label.ptr, ' ', label.len);
    size_t i = space ? (size_t)(space - label.ptr) + 1 : label.len;
    int depth = 0;
    Str item = STR_INIT;
    for (; i <= label.len; i++) {
        char c = i < label.len ? label.ptr[i] : ' ';
        if (c == '[' || c == '(') depth++;
        if (c == ']' || c == ')') depth--;
        if (c == ' ' && !depth) {
            if (item.len) {
                array_push(&signature->params, item);
                item = (Str)STR_INIT;
            }
        } else {
            str_push(&item, c);
        }
    }
    str_free(&item);
}

FishLspNativeSignature fish_lsp_signature(const FishLspIndex *index, StrView line, size_t col) {
    FishLspNativeSignature signature = {0};
    if (col > line.len) col = line.len;
    bool at_command;
    FishLspLineWords words = fish_lsp_words_before(line, col, &at_command);
    if (words.len && !sv_eq_cstr(words.items[0], "#")) {
        StrView cmd = words.items[0];
        int function = fish_lsp_function_by_name(index, cmd);
        if (function >= 0) {
            const FishLspFunction *decl = &index->functions.items[function].declaration;
            signature.found = true;
            signature.label = fish_lsp_function_signature(decl);
            signature.documentation = str_from(str_view(&decl->description));
            for (size_t i = 0; i < decl->args.len; i++) {
                Str param = str_from(str_view(&decl->args.items[i]));
                array_push(&signature.params, param);
            }
        } else {
            const FishVocabEntry *entry = fish_vocab_find(cmd.ptr, cmd.len);
            if (entry && *entry->synopsis) {
                signature.found = true;
                StrView label = synopsis_label(entry, &words);
                signature.label = str_from(label);
                synopsis_params(&signature, label);
                signature.documentation = str_from_cstr(vocab_description(entry));
            }
        }
        bool typing = col && line.ptr[col - 1] != ' ' && line.ptr[col - 1] != '\t';
        int active = (int)words.len - 1 - (typing ? 1 : 0);
        if (active > 0 && signature.params.len)
            signature.active_param = active < (int)signature.params.len ? active : (int)signature.params.len - 1;
    }
    array_free(&words);
    return signature;
}

void fish_lsp_signature_free(FishLspNativeSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    for (size_t i = 0; i < signature->params.len; i++) str_free(&signature->params.items[i]);
    array_free(&signature->params);
}
