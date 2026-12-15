#include "rust_lsp_cargo.h"

static bool manifest_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r';
}

static StrView trim(StrView text) {
    size_t start = 0, end = text.len;
    while (start < end && manifest_space(text.ptr[start])) ++start;
    while (end > start && manifest_space(text.ptr[end - 1])) --end;
    return sv_sub(text, start, end - start);
}

static StrView without_comment(StrView line) {
    char quote = 0;
    for (size_t i = 0; i < line.len; ++i) {
        char ch = line.ptr[i];
        if (quote) {
            if (ch == quote) quote = 0;
        } else if (ch == '"' || ch == '\'') {
            quote = ch;
        } else if (ch == '#') {
            return sv_sub(line, 0, i);
        }
    }
    return line;
}

static int bracket_depth(int depth, StrView value) {
    for (size_t i = 0; i < value.len; ++i) {
        char ch = value.ptr[i];
        if (ch == '[' || ch == '{') ++depth;
        else if (ch == ']' || ch == '}') --depth;
    }
    return depth;
}

RustCargoManifest rust_cargo_read_manifest(StrView text) {
    RustCargoManifest manifest = ARRAY_INIT;
    array_push(&manifest, ((RustCargoTable){0}));
    Str pending = STR_INIT;
    Str pending_key = STR_INIT;
    int depth = 0;
    for (size_t start = 0; start < text.len;) {
        size_t end = sv_find_char(text, '\n', start);
        if (end == SV_NPOS) end = text.len;
        StrView line = without_comment(sv_sub(text, start, end - start));
        start = end < text.len ? end + 1 : end;
        RustCargoTable* table = &array_last(&manifest);
        if (depth > 0) {
            str_push(&pending, ' ');
            str_append(&pending, line);
            depth = bracket_depth(depth, line);
            if (depth <= 0) {
                RustCargoEntry entry = {pending_key, str_from(trim(str_view(&pending)))};
                array_push(&table->entries, entry);
                pending_key = (Str)STR_INIT;
                str_clear(&pending);
                depth = 0;
            }
            continue;
        }
        line = trim(line);
        if (line.len == 0) continue;
        if (line.ptr[0] == '[') {
            size_t first = line.len > 1 && line.ptr[1] == '[' ? 2 : 1;
            size_t close = sv_find_char(line, ']', first);
            if (close == SV_NPOS) close = line.len;
            RustCargoTable next = {.name = str_from(trim(sv_sub(line, first, close - first)))};
            array_push(&manifest, next);
            continue;
        }
        size_t eq = sv_find_char(line, '=', 0);
        if (eq == SV_NPOS) continue;
        StrView key = trim(sv_sub(line, 0, eq));
        StrView value = trim(sv_sub(line, eq + 1, line.len - eq - 1));
        int value_depth = bracket_depth(0, value);
        if (value_depth > 0) {
            depth = value_depth;
            pending_key = str_from(key);
            str_append(&pending, value);
        } else {
            RustCargoEntry entry = {str_from(key), str_from(value)};
            array_push(&table->entries, entry);
        }
    }
    str_free(&pending);
    str_free(&pending_key);
    return manifest;
}

void rust_cargo_free_manifest(RustCargoManifest* manifest) {
    for (size_t i = 0; i < manifest->len; ++i) {
        RustCargoTable* table = &manifest->items[i];
        for (size_t j = 0; j < table->entries.len; ++j) {
            str_free(&table->entries.items[j].key);
            str_free(&table->entries.items[j].value);
        }
        array_free(&table->entries);
        str_free(&table->name);
    }
    array_free(manifest);
}

const RustCargoTable* rust_cargo_find_table(const RustCargoManifest* manifest, StrView name) {
    for (size_t i = 0; i < manifest->len; ++i)
        if (sv_eq(str_view(&manifest->items[i].name), name)) return &manifest->items[i];
    return NULL;
}

StrView rust_cargo_value(const RustCargoTable* table, StrView key) {
    for (size_t i = 0; i < table->entries.len; ++i) {
        const RustCargoEntry* entry = &table->entries.items[i];
        if (sv_eq(str_view(&entry->key), key)) return str_view(&entry->value);
    }
    return (StrView){0};
}

bool rust_cargo_next_string(StrView value, size_t* cursor, StrView* string) {
    for (size_t i = *cursor; i < value.len; ++i) {
        char quote = value.ptr[i];
        if (quote != '"' && quote != '\'') continue;
        size_t end = sv_find_char(value, quote, i + 1);
        if (end == SV_NPOS) break;
        *string = sv_sub(value, i + 1, end - i - 1);
        *cursor = end + 1;
        return true;
    }
    return false;
}

StrView rust_cargo_dependency_path(const RustCargoEntry* entry) {
    StrView value = str_view(&entry->value);
    size_t start = 0;
    if (!sv_eq_cstr(str_view(&entry->key), "path")) {
        size_t path = sv_find(value, SV_LIT("path"), 0);
        if (path == SV_NPOS || sv_find_char(value, '{', 0) == SV_NPOS) return (StrView){0};
        size_t eq = sv_find_char(value, '=', path);
        if (eq == SV_NPOS) return (StrView){0};
        start = eq + 1;
    }
    StrView result = {0};
    rust_cargo_next_string(value, &start, &result);
    return result;
}

static StrView first_string(StrView value) {
    size_t cursor = 0;
    StrView first = {0};
    rust_cargo_next_string(value, &cursor, &first);
    return first;
}

static Str crate_name(StrView name) {
    Str result = str_from(name);
    for (size_t i = 0; i < result.len; ++i)
        if (result.ptr[i] == '-') result.ptr[i] = '_';
    return result;
}

static Str package_name(const RustCargoManifest* manifest) {
    const RustCargoTable* table = rust_cargo_find_table(manifest, SV_LIT("lib"));
    if (table) {
        StrView name = first_string(rust_cargo_value(table, SV_LIT("name")));
        if (name.len) return str_from(name);
    }
    table = rust_cargo_find_table(manifest, SV_LIT("package"));
    return table ? crate_name(first_string(rust_cargo_value(table, SV_LIT("name")))) : (Str)STR_INIT;
}

typedef enum { TARGET_NONE, TARGET_EXAMPLE, TARGET_BIN, TARGET_TEST, TARGET_BENCH } TargetKind;
typedef struct { TargetKind kind; StrView name; } Target;

static Target declared_target(const RustCargoManifest* manifest, StrView relative, bool last) {
    static const char* const names[] = {"", "example", "bin", "test", "bench"};
    for (unsigned kind = TARGET_EXAMPLE; kind <= TARGET_BENCH; ++kind) {
        Target target = {0};
        for (size_t i = 0; i < manifest->len; ++i) {
            const RustCargoTable* table = &manifest->items[i];
            if (!sv_eq_cstr(str_view(&table->name), names[kind])) continue;
            if (!sv_eq(first_string(rust_cargo_value(table, SV_LIT("path"))), relative)) continue;
            target = (Target){(TargetKind)kind, first_string(rust_cargo_value(table, SV_LIT("name")))};
            if (!last) return target;
        }
        if (target.kind != TARGET_NONE) return target;
    }
    return (Target){0};
}

static Target inferred_target(const StrView* parts, size_t count, StrView stem) {
    if (count < 2) return (Target){0};
    StrView name = count == 2 ? stem : parts[1];
    if (sv_eq_cstr(parts[0], "examples")) return (Target){TARGET_EXAMPLE, name};
    if (sv_eq_cstr(parts[0], "tests")) return (Target){TARGET_TEST, name};
    if (sv_eq_cstr(parts[0], "benches")) return (Target){TARGET_BENCH, name};
    if (count >= 3 && sv_eq_cstr(parts[0], "src") && sv_eq_cstr(parts[1], "bin"))
        return (Target){TARGET_BIN, count == 3 ? stem : parts[2]};
    return (Target){0};
}

static RustCargoModule single_module(Str name) {
    return (RustCargoModule){name, str_from(str_view(&name))};
}

RustCargoModule rust_cargo_module(const RustCargoManifest* manifest, StrView relative, StrView stem,
                                  const StrView* parts, size_t count) {
    Target inferred = inferred_target(parts, count, stem);
    if (inferred.kind != TARGET_NONE) return single_module(str_from(inferred.name));
    Str name = package_name(manifest);
    if (count >= 2 && sv_eq_cstr(parts[0], "src") &&
        (count > 2 || (!sv_eq_cstr(stem, "main") && !sv_eq_cstr(stem, "lib")))) {
        Str module = str_from(str_view(&name));
        for (size_t i = 1; i + 1 < count; ++i) {
            str_append_cstr(&module, "::");
            str_append(&module, parts[i]);
        }
        if (!sv_eq_cstr(stem, "mod")) {
            str_append_cstr(&module, "::");
            str_append(&module, stem);
        }
        return (RustCargoModule){name, module};
    }
    Target declared = declared_target(manifest, relative, false);
    if (declared.kind != TARGET_NONE) {
        str_free(&name);
        name = crate_name(declared.name);
    } else if (name.len == 0) {
        str_append(&name, stem);
    }
    return single_module(name);
}

Str rust_cargo_command(const RustCargoManifest* manifest, StrView package, StrView verb,
                       StrView relative, StrView stem, const StrView* parts, size_t count,
                       bool under_examples) {
    Target target = declared_target(manifest, relative, true);
    if (target.kind == TARGET_NONE) target = inferred_target(parts, count, stem);
    if (target.kind == TARGET_NONE && under_examples) target = (Target){TARGET_EXAMPLE, stem};

    Str cmd = str_from_cstr("cd '");
    for (size_t i = 0; i < package.len; ++i) {
        if (package.ptr[i] == '\'') str_append_cstr(&cmd, "'\\''");
        else str_push(&cmd, package.ptr[i]);
    }
    str_append_cstr(&cmd, "' && cargo ");
    if (sv_eq_cstr(verb, "test")) {
        str_append_cstr(&cmd, "test");
        if (target.kind == TARGET_BENCH) target.kind = TARGET_NONE;
    } else if (sv_eq_cstr(verb, "build")) {
        str_append_cstr(&cmd, "build");
    } else if (target.kind == TARGET_TEST) {
        str_append_cstr(&cmd, "test");
    } else if (target.kind == TARGET_BENCH) {
        str_append_cstr(&cmd, "bench");
    } else {
        str_append_cstr(&cmd, "run");
    }
    if (target.kind != TARGET_NONE) {
        static const char* const flags[] = {"", " --example ", " --bin ", " --test ", " --bench "};
        str_append_cstr(&cmd, flags[target.kind]);
        str_append(&cmd, target.name);
    }
    return cmd;
}
