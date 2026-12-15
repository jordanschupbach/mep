#include "bench/fixtures.h"

#include "base/array.h"
#include "base/fs.h"

Str bench_repo_path(StrView relative) {
    Str path = str_from(SV_LIT(MEP_SOURCE_DIR "/"));
    str_append(&path, relative);
    return path;
}

Str bench_read_file_or_empty(const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) str_free(&text);
    return text;
}

StrList bench_split_lines(StrView text) {
    StrList lines = STRLIST_INIT;
    size_t start = 0;
    while (start < text.len) {
        size_t end = sv_find_char(text, '\n', start);
        if (end == SV_NPOS) end = text.len;
        strlist_push(&lines, sv_sub(text, start, end - start));
        start = end + 1;
    }
    return lines;
}

Str bench_join_lines(const StrView *lines, size_t count) {
    Str text = STR_INIT;
    size_t bytes = 0;
    for (size_t i = 0; i < count; i++) bytes += lines[i].len + 1;
    str_reserve(&text, bytes);
    for (size_t i = 0; i < count; i++) {
        str_append(&text, lines[i]);
        str_push(&text, '\n');
    }
    return text;
}

StrList bench_grow_lines(const StrView *lines, size_t count, size_t target) {
    StrList out = STRLIST_INIT;
    if (!count) return out;
    array_reserve(&out, target);
    for (size_t i = 0; i < target; i++) strlist_push(&out, lines[i % count]);
    return out;
}

StrList bench_prose_lines(size_t count) {
    static const char *const words[] = {
        "the", "editor", "buffer", "renders", "every", "frame", "while", "typing",
        "quickly", "through", "large", "documents", "with", "syntax", "highlighting",
        "and", "folds", "search", "results", "appear", "instantly", "under", "cursor",
        "performance", "matters", "because", "latency", "is", "felt", "by", "people",
        "who", "write", "code", "notes", "papers", "a", "of", "in", "on", "speling",
        "mistakes", "occasionaly", "creep", "into", "text",
    };
    BenchRng rng = BENCH_RNG_INIT;
    StrList out = STRLIST_INIT;
    array_reserve(&out, count);
    for (size_t i = 0; i < count; i++) {
        Str line = STR_INIT;
        if (i % 8 != 7) {
            while (line.len < 68) {
                if (line.len) str_push(&line, ' ');
                str_append_cstr(&line, words[bench_rng_below(&rng, sizeof words / sizeof words[0])]);
            }
        }
        array_push(&out, line);
    }
    return out;
}
