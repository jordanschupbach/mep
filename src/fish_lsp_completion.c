#include "fish_lsp_completion.h"

#include "base/map.h"
#include "fish_lsp_help.h"
#include "fish_lsp_lint.h"
#include "fish_lsp_navigation.h"

enum { METHOD = 2, FUNCTION = 3, VARIABLE = 6, PROPERTY = 10, KEYWORD = 14 };

typedef struct FishCompletion {
    const FishLspIndex *index;
    StrView line;
    size_t col;
    FishLspEmitCompletion emit;
    void *ctx;
    StrMap seen;
} FishCompletion;

static void add(FishCompletion *completion, StrView label, int kind, StrView detail, StrView docs, size_t start) {
    size_t len = completion->col - start;
    if (label.len < len || (len && memcmp(label.ptr, completion->line.ptr + start, len) != 0)) return;
    bool added;
    strmap_put(&completion->seen, label, &added);
    if (added) completion->emit(completion->ctx, (FishLspNativeCompletion){
        label, detail, docs, start, completion->col, kind,
    });
}

static int innermost_function(const FishLspIndex *index, size_t offset) {
    int best = -1;
    size_t best_start = 0;
    for (size_t i = 0; i < index->functions.len; i++) {
        FishCheckRange block = index->functions.items[i].declaration.block;
        if (offset > block.start && offset - block.start <= block.len && (best < 0 || block.start >= best_start)) {
            best = (int)i;
            best_start = block.start;
        }
    }
    return best;
}

static void variables(FishCompletion *completion, size_t start, int function, bool dollar) {
    for (size_t i = 0; i < completion->index->variables.len; i++) {
        const FishLspIndexedVariable *var = &completion->index->variables.items[i];
        if (var->definition && (var->scope == -1 || var->scope == function)) {
            StrView detail = dollar && var->scope >= 0 ? SV_LIT("local variable") : SV_LIT("variable");
            add(completion, str_view(&var->name), VARIABLE, detail, SV_LIT(""), start);
        }
    }
    if (!dollar) return;
    if (function >= 0)
        add(completion, SV_LIT("argv"), VARIABLE, SV_LIT("the function's arguments"), SV_LIT(""), start);
    size_t count;
    const char *const *known = fish_lsp_known_variables(&count);
    for (size_t i = 0; i < count; i++)
        add(completion, sv_from_cstr(known[i]), VARIABLE, SV_LIT("fish variable"), SV_LIT(""), start);
}

static void functions(FishCompletion *completion, size_t start) {
    for (size_t i = 0; i < completion->index->functions.len; i++) {
        const FishLspFunction *function = &completion->index->functions.items[i].declaration;
        if (!function->name.len) continue;
        Str signature = fish_lsp_function_signature(function);
        add(completion, str_view(&function->name), FUNCTION, str_view(&signature), str_view(&function->description), start);
        str_free(&signature);
    }
}

static void commands(FishCompletion *completion, size_t start) {
    size_t count;
    const char *const *keywords = fish_lsp_keywords(&count);
    for (size_t i = 0; i < count; i++)
        add(completion, sv_from_cstr(keywords[i]), KEYWORD, SV_LIT("keyword"), SV_LIT(""), start);
    functions(completion, start);
    const FishVocabEntry *vocab = fish_vocab_entries(&count);
    for (size_t i = 0; i < count; i++) {
        const FishVocabEntry *entry = &vocab[i];
        add(completion, sv_from_cstr(entry->name), entry->builtin ? KEYWORD : FUNCTION,
            entry->builtin ? SV_LIT("builtin") : SV_LIT("function"), sv_from_cstr(entry->synopsis), start);
    }
}

static void options(FishCompletion *completion, StrView command, size_t start) {
    const FishVocabEntry *entry = fish_vocab_find(command.ptr, command.len);
    if (!entry) return;
    Str detail = str_from(command);
    str_append_cstr(&detail, " option");
    StrView words = sv_from_cstr(entry->options);
    while (words.len) {
        const char *space = memchr(words.ptr, ' ', words.len);
        size_t len = space ? (size_t)(space - words.ptr) : words.len;
        add(completion, sv_sub(words, 0, len), PROPERTY, str_view(&detail), SV_LIT(""), start);
        if (!space) break;
        words = sv_tail(words, len + 1);
    }
    str_free(&detail);
}

static void arguments(FishCompletion *completion, const FishLspLineWords *words, size_t start, size_t offset) {
    StrView command = words->items[0];
    if (start < completion->col && completion->line.ptr[start] == '-') {
        options(completion, command, start);
        return;
    }
    if (sv_eq_cstr(command, "set") || sv_eq_cstr(command, "read"))
        variables(completion, start, innermost_function(completion->index, offset), false);
    else if (sv_eq_cstr(command, "functions") || sv_eq_cstr(command, "type"))
        functions(completion, start);

    if (words->len != 1) return;
    size_t count;
    const char *const *subs = fish_lsp_subcommands(command, &count);
    if (!count) return;
    Str detail = str_from(command);
    str_append_cstr(&detail, " subcommand");
    for (size_t i = 0; i < count; i++)
        add(completion, sv_from_cstr(subs[i]), METHOD, str_view(&detail), SV_LIT(""), start);
    str_free(&detail);
}

void fish_lsp_complete(const FishLspIndex *index, StrView line, size_t col, size_t offset,
                       FishLspEmitCompletion emit, void *ctx) {
    if (col > line.len) col = line.len;
    FishCompletion completion = {.index = index, .line = line, .col = col, .emit = emit, .ctx = ctx};
    strmap_init(&completion.seen, sizeof(char));
    size_t variable_start = col;
    while (variable_start && fish_lsp_name_byte(line.ptr[variable_start - 1])) variable_start--;
    if (variable_start && line.ptr[variable_start - 1] == '$') {
        variables(&completion, variable_start, innermost_function(index, offset), true);
    } else {
        size_t start = col;
        while (start) {
            char c = line.ptr[start - 1];
            if (!fish_lsp_name_byte(c) && c != '-' && c != '.' && (unsigned char)c < 0x80) break;
            start--;
        }
        bool at_command;
        FishLspLineWords words = fish_lsp_words_before(line, start, &at_command);
        if (!words.len || !sv_eq_cstr(words.items[0], "#")) {
            if (at_command) commands(&completion, start);
            else arguments(&completion, &words, start, offset);
        }
        array_free(&words);
    }
    strmap_free(&completion.seen);
}
