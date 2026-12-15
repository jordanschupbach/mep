#include "fish_lsp_declaration.h"

#include "fish_lsp_source.h"

static FishCheckText source_slice(FishCheckText source, size_t start, size_t len) {
    if (start >= source.len) return (FishCheckText){U"", 0};
    size_t available = source.len - start;
    return (FishCheckText){source.data + start, len < available ? len : available};
}

FishLspWords fish_lsp_argument_words(const FishParseTree *tree, FishCheckText source, int list, size_t base) {
    FishLspWords words = ARRAY_INIT;
    if (list < 0) return words;
    const FishParseNode *nodes = tree->nodes.items;
    const FishParseNode *parent = &nodes[list];
    for (size_t i = 0; i < parent->kids.len; i++) {
        const FishParseNode *arg = &nodes[parent->kids.items[i]];
        if (arg->kind == FISH_KIND_ArgumentOrRedirection) {
            if (!arg->kids.len) continue;
            arg = &nodes[arg->kids.items[0]];
            if (arg->kind != FISH_KIND_Argument) continue;
        }
        if (!arg->sourced || !arg->len) continue;
        FishLspWord word = {.start = base + arg->start, .len = arg->len};
        word.raw = source_slice(source, word.start, word.len);
        word.plain = fish_lsp_plain_word(word.raw, &word.is_plain);
        array_push(&words, word);
    }
    return words;
}

void fish_lsp_words_free(FishLspWords *words) {
    for (size_t i = 0; i < words->len; i++) str_free(&words->items[i].plain);
    array_free(words);
}

static FishCheckRange function_range(const FishParseTree *tree, int block, int header) {
    FishCheckRange range;
    fish_parse_tree_range(tree, block, &range);
    if (range.len) return range;
    int keyword = fish_parse_tree_field(tree, header, FISH_ROLE_Kw);
    if (keyword >= 0) {
        const FishParseNode *node = &tree->nodes.items[keyword];
        range = (FishCheckRange){node->start, node->len};
    }
    const FishParseNode *node = &tree->nodes.items[block];
    for (size_t i = 0; i < node->kids.len; i++) {
        FishCheckRange child;
        if (fish_parse_tree_range(tree, node->kids.items[i], &child) && child.len &&
            child.start + child.len > range.start + range.len)
            range.len = child.start + child.len - range.start;
    }
    return range;
}

typedef enum HeaderOption {
    HEADER_NONE, HEADER_ARGS, HEADER_DESC, HEADER_INHERIT, HEADER_EVENT, HEADER_SKIP,
} HeaderOption;

static HeaderOption short_option(char letter) {
    switch (letter) {
    case 'a': return HEADER_ARGS;
    case 'd': return HEADER_DESC;
    case 'V': return HEADER_INHERIT;
    case 'v': return HEADER_EVENT;
    case 'w': case 'e': case 'j': case 'p': case 's': return HEADER_SKIP;
    default: return HEADER_NONE;
    }
}

static HeaderOption header_option(StrView name) {
    if (name.len >= 2 && name.ptr[1] != '-') return short_option(name.ptr[name.len - 1]);
    static const struct { const char *name; HeaderOption option; } options[] = {
        {"--argument-names", HEADER_ARGS}, {"--argument", HEADER_ARGS}, {"--description", HEADER_DESC},
        {"--inherit-variable", HEADER_INHERIT}, {"--on-variable", HEADER_EVENT}, {"--wraps", HEADER_SKIP},
        {"--on-event", HEADER_SKIP}, {"--on-job-exit", HEADER_SKIP}, {"--on-process-exit", HEADER_SKIP},
        {"--on-signal", HEADER_SKIP},
    };
    for (size_t i = 0; i < sizeof options / sizeof *options; i++)
        if (sv_eq_cstr(name, options[i].name)) return options[i].option;
    return HEADER_NONE;
}

static void set_description(FishLspFunction *function, StrView value) {
    str_free(&function->description);
    function->description = str_from(value);
}

FishLspFunction fish_lsp_function_declaration(const FishParseTree *tree, FishCheckText source, int block,
                                             int header, size_t base, FishLspEmitHeaderBinding emit, void *ctx) {
    FishLspFunction function = {.block = function_range(tree, block, header)};
    function.block.start += base;
    int first = fish_parse_tree_field(tree, header, FISH_ROLE_FirstArg);
    if (first >= 0) {
        const FishParseNode *node = &tree->nodes.items[first];
        if (node->sourced && node->len) {
            function.name_range = (FishCheckRange){base + node->start, node->len};
            bool plain;
            function.name = fish_lsp_plain_word(source_slice(source, base + node->start, node->len), &plain);
        }
    }

    int list = fish_parse_tree_field(tree, header, FISH_ROLE_Args);
    FishLspWords words = fish_lsp_argument_words(tree, source, list, base);
    HeaderOption want = HEADER_NONE;
    for (size_t i = 0; i < words.len; i++) {
        const FishLspWord *word = &words.items[i];
        StrView value = str_view(&word->plain);
        if (word->is_plain && value.len > 1 && value.ptr[0] == '-') {
            StrView name = value;
            StrView attached = {0};
            if (value.ptr[1] == '-') {
                const char *eq = memchr(value.ptr, '=', value.len);
                if (eq) {
                    name.len = (size_t)(eq - value.ptr);
                    attached = sv_sub(value, name.len + 1, value.len);
                }
            }
            want = header_option(name);
            if (attached.len) {
                if (want == HEADER_DESC) set_description(&function, attached);
                if (want != HEADER_ARGS) want = HEADER_NONE;
            }
            continue;
        }
        switch (want) {
        case HEADER_ARGS: {
            Str arg = str_from(value);
            array_push(&function.args, arg);
            emit(ctx, word->start, word->raw, FISH_HEADER_ARGUMENT);
            break;
        }
        case HEADER_DESC:
            set_description(&function, value);
            want = HEADER_NONE;
            break;
        case HEADER_INHERIT:
            emit(ctx, word->start, word->raw, FISH_HEADER_INHERITED);
            want = HEADER_NONE;
            break;
        case HEADER_EVENT:
            emit(ctx, word->start, word->raw, FISH_HEADER_EVENT);
            want = HEADER_NONE;
            break;
        case HEADER_SKIP:
            want = HEADER_NONE;
            break;
        case HEADER_NONE:
            break;
        }
    }
    fish_lsp_words_free(&words);
    return function;
}

void fish_lsp_function_free(FishLspFunction *function) {
    str_free(&function->name);
    str_free(&function->description);
    for (size_t i = 0; i < function->args.len; i++) str_free(&function->args.items[i]);
    array_free(&function->args);
}
