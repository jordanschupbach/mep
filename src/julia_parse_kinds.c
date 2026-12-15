// Ported from JuliaSyntax.jl 0.4.10 (MIT "Expat" licence, Copyright (c) 2021
// Julia Computing and contributors).

#include "julia_parse_kinds.h"

#include <string.h>

static const char *const kind_names[] = {
#include "julia_kind_names.inc"
};

typedef struct KindMarker {
    const char *name;
    uint16_t value;
} KindMarker;

static const KindMarker markers[] = {
#include "julia_kind_markers.inc"
};

const char *julia_kind_name(uint16_t kind) {
    return kind < sizeof(kind_names) / sizeof(kind_names[0]) ? kind_names[kind] : "?";
}

uint16_t julia_kind_from_name(StrView name) {
    for (size_t i = 0; i < sizeof(kind_names) / sizeof(kind_names[0]); ++i)
        if (sv_eq_cstr(name, kind_names[i])) return (uint16_t)i;
    for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); ++i)
        if (sv_eq_cstr(name, markers[i].name)) return markers[i].value;
    return 0;
}

Str julia_head_string(uint16_t kind, uint16_t flags, bool include_flag_suffixes) {
    const char *name = julia_kind_name(kind);
    Str result = {0};
    if (flags & 2u) str_push(&result, '.');
    str_append_cstr(&result, name);
    if (!include_flag_suffixes) return result;

    if (flags & 1u) str_append_cstr(&result, "-t");
    static const char *const call_suffixes[] = {"", "-i", "-pre", "-post"};
    str_append_cstr(&result, call_suffixes[(flags >> 3) & 3u]);
    if (strcmp(name, "string") == 0 || strcmp(name, "cmdstring") == 0 || strcmp(name, "Identifier") == 0) {
        if (flags & (1u << 5)) str_append_cstr(&result, "-s");
        if (flags & (1u << 6)) str_append_cstr(&result, "-r");
    } else if (flags & (1u << 5)) {
        if (strcmp(name, "tuple") == 0 || strcmp(name, "block") == 0 || strcmp(name, "macrocall") == 0)
            str_append_cstr(&result, "-p");
        else if (strcmp(name, "quote") == 0)
            str_append_cstr(&result, "-:");
        else if (strcmp(name, "toplevel") == 0)
            str_append_cstr(&result, "-;");
        else if (strcmp(name, "struct") == 0)
            str_append_cstr(&result, "-mut");
        else if (strcmp(name, "module") == 0)
            str_append_cstr(&result, "-bare");
    }
    if (flags & 4u) str_append_cstr(&result, "-suf");
    unsigned numeric = flags >> 8;
    if (numeric != 0) str_appendf(&result, "-%u", numeric);
    return result;
}

uint32_t julia_read_char_str(StrView text, size_t pos, size_t *length) {
    unsigned char lead = (unsigned char)text.ptr[pos];
    uint32_t packed = (uint32_t)lead << 24;
    size_t expected = lead < 0xc0 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    size_t n = 1;
    for (; n < expected && n < text.len - pos; ++n) {
        unsigned char next = (unsigned char)text.ptr[pos + n];
        if ((next & 0xc0) != 0x80) break;
        packed |= (uint32_t)next << (24 - n * 8);
    }
    *length = n;
    return packed;
}

void julia_source_init(JuliaSourceIndex *index, StrView text) {
    *index = (JuliaSourceIndex){.text = text};
    array_push(&index->starts, 1);
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] == '\n') array_push(&index->starts, (int64_t)i + 2);
    if (!text.len || text.ptr[text.len - 1] != '\n') array_push(&index->starts, (int64_t)text.len + 1);
}

JuliaLineCol julia_source_location(const JuliaSourceIndex *index, int64_t byte) {
    size_t lo = 0, hi = index->starts.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (byte < index->starts.items[mid]) hi = mid;
        else lo = mid + 1;
    }
    if (lo >= index->starts.len) lo = index->starts.len - 1;
    if (lo == 0) lo = 1;
    int column = 1;
    for (int64_t i = index->starts.items[lo - 1]; i < byte; ++column) {
        size_t length = 1;
        if ((uint64_t)(i - 1) < index->text.len)
            julia_read_char_str(index->text, (size_t)(i - 1), &length);
        i += (int64_t)length;
    }
    return (JuliaLineCol){(int)lo, column};
}

void julia_source_free(JuliaSourceIndex *index) { array_free(&index->starts); }
