// Filter a compile database to mep's own top-level src/*.{c,cpp}
// entries. The lint recipe passes the result to cppcheck --project.
#include "base/fs.h"
#include "json.h"

#include <math.h>
#include <stdio.h>

#ifndef MEP_SOURCE_DIR
#define MEP_SOURCE_DIR ""
#endif

// Keep the spacing and ASCII escapes used by the original Python tool.
static void dump_string(Str *out, StrView text) {
    str_push(out, '"');
    for (size_t i = 0; i < text.len;) {
        uint32_t cp;
        i += utf8_decode(text.ptr + i, text.len - i, &cp);
        switch (cp) {
            case '"': str_append_cstr(out, "\\\""); break;
            case '\\': str_append_cstr(out, "\\\\"); break;
            case '\n': str_append_cstr(out, "\\n"); break;
            case '\r': str_append_cstr(out, "\\r"); break;
            case '\t': str_append_cstr(out, "\\t"); break;
            case '\b': str_append_cstr(out, "\\b"); break;
            case '\f': str_append_cstr(out, "\\f"); break;
            default:
                if (cp >= 0x20u && cp < 0x7fu) {
                    str_push(out, (char)cp);
                } else if (cp < 0x10000u) {
                    str_appendf(out, "\\u%04x", (unsigned)cp);
                } else {
                    const uint32_t offset = cp - 0x10000u;
                    str_appendf(out, "\\u%04x\\u%04x",
                                (unsigned)(0xd800u + (offset >> 10)),
                                (unsigned)(0xdc00u + (offset & 0x3ffu)));
                }
        }
    }
    str_push(out, '"');
}

static void dump_value(Str *out, const JsonValue *value) {
    switch (value->type) {
        case JSON_NULL: str_append_cstr(out, "null"); break;
        case JSON_BOOL: str_append_cstr(out, value->boolean ? "true" : "false"); break;
        case JSON_NUMBER: {
            const double number = value->number;
            if (isfinite(number) && number == floor(number) && fabs(number) < 1e15)
                str_appendf(out, "%lld", (long long)number);
            else
                str_appendf(out, "%.17g", number);
            break;
        }
        case JSON_STRING: dump_string(out, str_view(&value->string)); break;
        case JSON_ARRAY:
            str_push(out, '[');
            for (size_t i = 0; i < value->len; ++i) {
                if (i != 0) str_append_cstr(out, ", ");
                dump_value(out, &value->items[i]);
            }
            str_push(out, ']');
            break;
        case JSON_OBJECT:
            str_push(out, '{');
            for (size_t i = 0; i < value->nmembers; ++i) {
                if (i != 0) str_append_cstr(out, ", ");
                const JsonMember *member = &value->members[i];
                dump_string(out, str_view(&member->key));
                str_append_cstr(out, ": ");
                dump_value(out, &member->value);
            }
            str_push(out, '}');
            break;
    }
}

static bool is_source_filename(StrView name) {
    return sv_find_char(name, '/', 0) == SV_NPOS &&
           ((name.len > 2 && sv_ends_with(name, SV_LIT(".c"))) ||
            (name.len > 4 && sv_ends_with(name, SV_LIT(".cpp"))));
}

static bool is_own_source(StrView file) {
    const StrView legacy_root = SV_LIT("/mep/src/");
    for (size_t pos = sv_find(file, legacy_root, 0); pos != SV_NPOS; pos = sv_find(file, legacy_root, pos + 1)) {
        if (is_source_filename(sv_tail(file, pos + legacy_root.len))) return true;
    }
    const StrView root = SV_LIT(MEP_SOURCE_DIR "/src/");
    return root.len > 5 && sv_starts_with(file, root) && is_source_filename(sv_tail(file, root.len));
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: mep-filter-compile-commands <compile_commands.json> <output.json>\n");
        return 2;
    }

    Str text = STR_INIT;
    if (!fs_read_file(argv[1], &text)) {
        fprintf(stderr, "filter_compile_commands: cannot read %s\n", argv[1]);
        str_free(&text);
        return 1;
    }

    JsonValue entries;
    json_init(&entries);
    const bool parsed = json_parse(str_view(&text), &entries);
    str_free(&text);
    if (!parsed || entries.type != JSON_ARRAY) {
        fprintf(stderr, "filter_compile_commands: %s is not a JSON array\n", argv[1]);
        json_free(&entries);
        return 1;
    }

    size_t count = 0;
    Str out = STR_INIT;
    str_push(&out, '[');
    for (size_t i = 0; i < entries.len; ++i) {
        const JsonValue *entry = &entries.items[i];
        const JsonValue *file = json_object_get(entry, SV_LIT("file"));
        if (!file || file->type != JSON_STRING || !is_own_source(str_view(&file->string))) continue;
        if (count++ != 0) str_append_cstr(&out, ", ");
        dump_value(&out, entry);
    }
    str_push(&out, ']');

    const bool written = fs_write_file(argv[2], str_view(&out));
    str_free(&out);
    if (!written) {
        fprintf(stderr, "filter_compile_commands: cannot write %s\n", argv[2]);
    } else {
        fprintf(stderr, "%zu of %zu compile-db entries are mep's own src/\n", count, entries.len);
    }
    json_free(&entries);
    return written ? 0 : 1;
}
