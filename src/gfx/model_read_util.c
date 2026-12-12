#include "gfx/model_read_util.h"

#include <stdio.h>
#include <string.h>

uint32_t model_read_u32(const void *buf, size_t offset) {
    uint32_t v = 0;
    memcpy(&v, (const char *)buf + offset, sizeof v);
    return v;
}

uint16_t model_read_u16(const void *buf, size_t offset) {
    uint16_t v = 0;
    memcpy(&v, (const char *)buf + offset, sizeof v);
    return v;
}

float model_read_f32(const void *buf, size_t offset) {
    float v = 0.0f;
    memcpy(&v, (const char *)buf + offset, sizeof v);
    return v;
}

size_t model_dir_len(const char *path, size_t len) {
    // std::string::find_last_of("/\\"): any byte, NULs included.
    for (size_t i = len; i-- > 0;) {
        if (path[i] == '/' || path[i] == '\\') return i + 1;
    }
    return 0;
}

bool model_read_file(const char *path, Str *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    str_clear(out);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(out, buf, n);
    fclose(f);
    return true;
}
