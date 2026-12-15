#include "fish_lsp_source.h"

#include "fish_parse_lex.h"
#include "fish_parse_tree.h"
#include "fish_unescape.h"

size_t fish_lsp_source_offset(FishLspSourceView source, int line, int column) {
    if (line < 0) return 0;
    if ((size_t)line >= source.line_count) return source.len;
    size_t start = source.line_starts[line];
    size_t target = source.byte_offsets[start] + (column > 0 ? (size_t)column : 0);
    size_t offset = start;
    while (offset < source.len && source.text[offset] != U'\n' && source.byte_offsets[offset] < target) offset++;
    return offset;
}

void fish_lsp_source_position(FishLspSourceView source, size_t offset, int *line, int *column) {
    if (offset > source.len) offset = source.len;
    size_t low = 0, high = source.line_count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (source.line_starts[mid] <= offset) low = mid + 1;
        else high = mid;
    }
    size_t index = low - 1;
    *line = (int)index;
    *column = (int)(source.byte_offsets[offset] - source.byte_offsets[source.line_starts[index]]);
}

FishCheckRange fish_lsp_syntax_range(FishLspSourceView source, size_t start, size_t len) {
    if (start >= source.len) return (FishCheckRange){source.len, 0};
    size_t available = source.len - start;
    size_t limit = len < available ? len : available;
    size_t width = 0;
    while (width < limit && source.text[start + width] != U'\n') width++;
    return (FishCheckRange){start, width ? width : 1};
}

Str fish_lsp_plain_word(FishCheckText raw, bool *plain) {
    *plain = false;
    for (size_t i = 0; i < raw.len; i++) {
        char32_t c = raw.data[i];
        if (c == U'$' || c == U'(' || c == U'*' || c == U'{' || c == U'~') return (Str)STR_INIT;
    }
    FishUnescaped buffer = ARRAY_INIT;
    *plain = fish_unescape(raw.data, raw.len, false, false, false, &buffer);
    Str result = *plain ? fish_validation_encode(buffer.items, buffer.len) : (Str)STR_INIT;
    fish_unescaped_free(&buffer);
    return result;
}

static void append_decoded(void *ctx, char32_t codepoint, size_t byte) {
    (void)byte;
    FishUnescaped *source = ctx;
    array_push(source, codepoint);
}

typedef struct FishFirstError {
    Str message;
    size_t start;
    bool found;
} FishFirstError;

static void keep_first_error(void *ctx, size_t start, size_t len, StrView message) {
    (void)len;
    FishFirstError *first = ctx;
    if (first->found) return;
    first->message = str_from(message);
    first->start = start;
    first->found = true;
}

Str fish_lsp_fish_check(StrView input, StrView path) {
    if (input.len >= 3 && memcmp(input.ptr, "\xEF\xBB\xBF", 3) == 0) {
        input.ptr += 3;
        input.len -= 3;
    }
    FishUnescaped source = ARRAY_INIT;
    fish_decode_utf8(input, append_decoded, &source);
    FishFirstError error = {0};
    fish_detect_errors(source.items, source.len, keep_first_error, &error);

    Str result = STR_INIT;
    if (error.found) {
        str_append(&result, path);
        if (error.start <= source.len) {
            size_t line = 1;
            for (size_t i = 0; i < error.start; i++) if (source.items[i] == U'\n') line++;
            str_appendf(&result, " (line %zu)", line);
        }
        str_append_cstr(&result, ": ");
        str_append(&result, str_view(&error.message));
    }
    str_free(&error.message);
    fish_unescaped_free(&source);
    return result;
}

Str fish_lsp_render_diagnostic(StrView path, int line, int col, int severity, StrView message, StrView code) {
    const char *name = severity == 1 ? "error" : severity == 2 ? "warning" : severity == 3 ? "info" : "hint";
    Str result = str_from(path);
    str_appendf(&result, ":%d:%d: %s: ", line + 1, col + 1, name);
    str_append(&result, message);
    str_append_cstr(&result, " [");
    str_append(&result, code);
    str_push(&result, ']');
    return result;
}

bool fish_lsp_diagnostic_fails(int severity) {
    return severity == 1 || severity == 2;
}
