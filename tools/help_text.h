#ifndef MEP_TOOLS_HELP_TEXT_H
#define MEP_TOOLS_HELP_TEXT_H

#include "base/fs.h"

static inline bool unicode_space(uint32_t cp) {
    return cp == ' ' || (cp >= 9 && cp <= 13) || (cp >= 0x1c && cp <= 0x1f) ||
           cp == 0x85 || cp == 0xa0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200a) ||
           cp == 0x2028 || cp == 0x2029 || cp == 0x202f || cp == 0x205f || cp == 0x3000;
}

static inline size_t skip_space(StrView text, size_t pos) {
    while (pos < text.len) {
        uint32_t cp;
        const size_t size = utf8_decode(text.ptr + pos, text.len - pos, &cp);
        if (!unicode_space(cp)) break;
        pos += size;
    }
    return pos;
}

// Universal newlines and replacement for invalid UTF-8, as in the old
// Python reader. Raw byte comparisons use fs_read_file directly.
static inline bool read_tool_text(const char *path, Str *out) {
    Str bytes = STR_INIT, text = STR_INIT;
    const bool ok = fs_read_file(path, &bytes);
    if (ok) {
        str_reserve(&text, bytes.len);
        for (size_t i = 0; i < bytes.len;) {
            if (bytes.ptr[i] == '\r') {
                ++i;
                if (i < bytes.len && bytes.ptr[i] == '\n') ++i;
                str_push(&text, '\n');
            } else {
                uint32_t cp;
                i += utf8_decode(bytes.ptr + i, bytes.len - i, &cp);
                str_push_codepoint(&text, cp);
            }
        }
    }
    str_free(&bytes);
    str_free(out);
    *out = text;
    return ok;
}

static inline StrView trim_text(StrView text) {
    const size_t start = skip_space(text, 0);
    size_t end = start;
    for (size_t i = start; i < text.len;) {
        uint32_t cp;
        i += utf8_decode(text.ptr + i, text.len - i, &cp);
        if (!unicode_space(cp)) end = i;
    }
    return sv_sub(text, start, end - start);
}

static inline bool at(StrView text, size_t pos, StrView token) {
    return sv_starts_with(sv_tail(text, pos), token);
}

#endif
