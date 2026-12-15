#include "rust_lex_stream.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    const char* src;
    RustLexStream* result;
    size_t token_cap, comment_cap, error_cap, late_cap;
    bool failed;
} StreamBuilder;

static void* reserve(void* data, size_t count, size_t* cap, size_t width) {
    if (count <= *cap) return data;
    if (count > SIZE_MAX / width) return NULL;
    size_t capacity = *cap > SIZE_MAX / width / 2 ? count : *cap * 2;
    if (capacity < count) capacity = count;
    void* next = realloc(data, capacity * width);
    if (next) *cap = capacity;
    return next;
}

static void add_diagnostic(StreamBuilder* b, const char* prefix, uint32_t name_start,
                           uint32_t name_end, const char* suffix, RustLexRange span, bool late) {
    if (b->failed) return;
    RustLexStream* r = b->result;
    RustLexDiagnostic** list = late ? &r->late_errors : &r->errors;
    size_t* count = late ? &r->late_error_count : &r->error_count;
    size_t* cap = late ? &b->late_cap : &b->error_cap;
    RustLexDiagnostic* next = reserve(*list, *count + 1, cap, sizeof(*next));
    if (!next) {
        b->failed = true;
        return;
    }
    *list = next;
    size_t prefix_len = strlen(prefix);
    size_t suffix_len = strlen(suffix);
    size_t name_len = name_end - name_start;
    char* message = name_len > SIZE_MAX - prefix_len - suffix_len - 1 ? NULL
        : malloc(prefix_len + name_len + suffix_len + 1);
    if (!message) {
        b->failed = true;
        return;
    }
    memcpy(message, prefix, prefix_len);
    if (name_len) memcpy(message + prefix_len, b->src + name_start, name_len);
    memcpy(message + prefix_len + name_len, suffix, suffix_len + 1);
    next[(*count)++] = (RustLexDiagnostic){span, message, prefix_len + name_len + suffix_len};
}

static void error(void* context, const char* message, uint32_t lo, uint32_t hi) {
    add_diagnostic(context, message, 0, 0, "", (RustLexRange){lo, hi}, false);
}

static void fatal(void* context, const char* message, uint32_t lo, uint32_t hi) {
    StreamBuilder* b = context;
    if (b->result->fatal_index == SIZE_MAX) b->result->fatal_index = b->result->error_count;
    error(context, message, lo, hi);
}

static void late_error(void* context, const char* message, uint32_t lo, uint32_t hi) {
    add_diagnostic(context, message, 0, 0, "", (RustLexRange){lo, hi}, true);
}

static void name_error(void* context, const char* prefix, uint32_t name_start, uint32_t name_end,
                       const char* suffix, uint32_t lo, uint32_t hi, bool late) {
    add_diagnostic(context, prefix, name_start, name_end, suffix, (RustLexRange){lo, hi}, late);
}

static void comment(void* context, uint32_t lo, uint32_t hi, uint8_t doc, bool block) {
    StreamBuilder* b = context;
    if (b->failed) return;
    RustLexStream* r = b->result;
    RustLexComment* next = reserve(r->comments, r->comment_count + 1, &b->comment_cap, sizeof(*next));
    if (!next) {
        b->failed = true;
        return;
    }
    r->comments = next;
    next[r->comment_count++] = (RustLexComment){{lo, hi}, doc, block};
}

static void frontmatter(void* context, uint32_t lo, uint32_t hi) {
    RustLexStream* r = ((StreamBuilder*)context)->result;
    if (r->frontmatter.lo == r->frontmatter.hi) r->frontmatter = (RustLexRange){lo, hi};
}

static const RustLexCookSinks sinks = {error, fatal, late_error, name_error, comment, frontmatter};

static bool append_token(StreamBuilder* b, RustLexCookedToken token) {
    RustLexStream* r = b->result;
    RustLexStreamToken* next = reserve(r->tokens, r->token_count + 1, &b->token_cap, sizeof(*next));
    if (!next) return false;
    r->tokens = next;
    next[r->token_count++] = (RustLexStreamToken){.token = token, .partner = UINT32_MAX};
    return true;
}

static bool assemble(StreamBuilder* b, RustLexCooker* cooker) {
    RustLexCookedToken token;
    bool ok = rust_lex_cook_next(cooker, &sinks, b, &token);
    if (!ok) {
        uint32_t end = (uint32_t)cooker->scan.size;
        token = (RustLexCookedToken){.lo = end, .hi = end, .kind = RUST_TOK_Eof,
                                    .literal = RUST_LIT_Err, .suffix_start = end};
    }
    while (!b->failed && token.kind != RUST_TOK_Eof) {
        RustLexCookedToken next;
        if (!rust_lex_cook_next(cooker, &sinks, b, &next)) {
            uint32_t end = (uint32_t)cooker->scan.size;
            next = (RustLexCookedToken){.lo = end, .hi = end, .kind = RUST_TOK_Eof,
                                       .literal = RUST_LIT_Err, .suffix_start = end, .whitespace = true};
        }
        RustLexTokenKind joined;
        if (!next.whitespace && rust_lex_token_glue(token.kind, next.kind, &joined)) {
            token.kind = joined;
            if (next.lo < token.lo) token.lo = next.lo;
            if (token.hi < next.hi) token.hi = next.hi;
            token.suffix_start = token.hi;
            continue;
        }
        if (!append_token(b, token)) return false;
        RustLexStreamToken* current = &b->result->tokens[b->result->token_count - 1];
        if (!next.whitespace && next.kind != RUST_TOK_Eof)
            current->spacing = rust_lex_token_is_punct(next.kind) ? RUST_LEX_JOINT : RUST_LEX_JOINT_HIDDEN;
        token = next;
    }
    return !b->failed && append_token(b, token);
}

static bool order_diagnostics(StreamBuilder* b, const RustLexDelimiterError* errors, size_t count) {
    if (count == 0) return true;
    RustLexStream* r = b->result;
    size_t previous_count = r->error_count;
    size_t previous_fatal = r->fatal_index;
    const RustLexDelimiterError* last = &errors[count - 1];
    bool unexpected = strncmp(last->message, "unexpected closing delimiter", sizeof("unexpected closing delimiter") - 1) == 0;
    uint32_t stop = last->lo;
    if (previous_fatal != SIZE_MAX && (!unexpected || stop >= r->errors[previous_fatal].span.lo))
        return true;

    r->fatal_index = previous_count;
    for (size_t i = 0; i < count; ++i) error(b, errors[i].message, errors[i].lo, errors[i].hi);
    if (b->failed) return false;
    if (!unexpected || previous_count == 0) return true;

    RustLexDiagnostic* ordered = malloc(r->error_count * sizeof(*ordered));
    if (!ordered) return false;
    size_t used = 0;
    size_t before_limit = previous_fatal == SIZE_MAX ? previous_count : previous_fatal;
    for (size_t i = 0; i < before_limit; ++i)
        if (r->errors[i].span.lo < stop) ordered[used++] = r->errors[i];
    r->fatal_index = used;
    for (size_t i = previous_count; i < r->error_count; ++i) ordered[used++] = r->errors[i];
    for (size_t i = 0; i < previous_count; ++i) {
        if (r->errors[i].span.lo >= stop) ordered[used++] = r->errors[i];
        else if (i >= before_limit) free(r->errors[i].message);
    }
    free(r->errors);
    r->errors = ordered;
    r->error_count = used;
    return true;
}

static bool finish_delimiters(StreamBuilder* b) {
    RustLexStream* r = b->result;
    size_t count = r->token_count;
    if (count > SIZE_MAX / sizeof(RustLexStreamToken) / 2) return false;
    RustLexDelimiterToken* input = malloc(count * sizeof(*input));
    size_t* stack = malloc(count * sizeof(*stack));
    RustLexDelimiterError* errors = malloc(count * sizeof(*errors));
    RustLexTokenKind* kinds = malloc(count * sizeof(*kinds));
    RustLexBalancedToken* balanced = malloc(2 * count * sizeof(*balanced));
    RustLexStreamToken* tokens = malloc(2 * count * sizeof(*tokens));
    bool ok = input && stack && errors && kinds && balanced && tokens;
    if (ok) {
        for (size_t i = 0; i < count; ++i) {
            RustLexCookedToken t = r->tokens[i].token;
            kinds[i] = t.kind;
            input[i] = (RustLexDelimiterToken){t.kind, t.lo, t.hi};
        }
        size_t error_count = rust_lex_check_delimiters(input, count, stack, errors);
        ok = order_diagnostics(b, errors, error_count);
    }
    if (ok) {
        size_t used = rust_lex_balance_delimiters(kinds, count, stack, balanced);
        for (size_t i = 0; i < used; ++i) {
            RustLexBalancedToken item = balanced[i];
            RustLexStreamToken source = r->tokens[item.source_index];
            if (item.synthetic_close != RUST_TOK_Eof) {
                uint32_t pos = source.token.lo;
                source = (RustLexStreamToken){
                    .token = {.lo = pos, .hi = pos, .kind = item.synthetic_close,
                              .literal = RUST_LIT_Err, .suffix_start = pos},
                    .synthetic = true,
                };
            }
            source.partner = item.partner;
            tokens[i] = source;
        }
        free(r->tokens);
        r->tokens = tokens;
        r->token_count = used;
        tokens = NULL;
    }
    free(tokens);
    free(balanced);
    free(kinds);
    free(errors);
    free(stack);
    free(input);
    return ok;
}

bool rust_lex_stream(const char* src, size_t size, RustLexEdition edition, bool strip,
                     RustLexStream* result) {
    *result = (RustLexStream){.fatal_index = SIZE_MAX};
    size_t start = size >= 3 && memcmp(src, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    if (strip && start < size) {
        size_t shebang = rust_lex_scan_strip_shebang(src + start, size - start);
        if (shebang != 0) {
            result->shebang = (RustLexRange){(uint32_t)start, (uint32_t)(start + shebang)};
            start += shebang;
        }
    }
    RustLexCooker cooker = {.scan = {src, size, start}, .edition = edition, .frontmatter_allowed = strip};
    StreamBuilder builder = {.src = src, .result = result};
    if (assemble(&builder, &cooker) && finish_delimiters(&builder)) return true;
    rust_lex_stream_free(result);
    return false;
}

void rust_lex_stream_free(RustLexStream* result) {
    for (size_t i = 0; i < result->error_count; ++i) free(result->errors[i].message);
    for (size_t i = 0; i < result->late_error_count; ++i) free(result->late_errors[i].message);
    free(result->tokens);
    free(result->comments);
    free(result->errors);
    free(result->late_errors);
    *result = (RustLexStream){.fatal_index = SIZE_MAX};
}
