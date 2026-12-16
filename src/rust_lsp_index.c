// mep-rust-lsp's declarations and workspace index: see rust_lsp_index.h.
#include "rust_lsp_index.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"
#include "rust_lsp_cargo.h"

const char *rust_lsp_item_kind_name(unsigned kind) { return rust_index_kind_name(kind); }

static void out_of_memory(void) {
    fputs("mep-rust-lsp: out of memory\n", stderr);
    abort();
}

void rust_lsp_extract_file(StrView text, StrView path, StrView crate, StrView module, RustIndexedFile *file) {
    if (!rust_index_extract_file(text, path, crate, module, file)) out_of_memory();
}

// --- Cargo -----------------------------------------------------------------------------------------

static RustCargoManifest read_manifest(StrView path) {
    Str name = str_from(path);
    Str content = STR_INIT;
    if (!fs_read_file(str_cstr(&name), &content)) str_clear(&content);
    RustCargoManifest manifest = rust_cargo_read_manifest(str_view(&content));
    str_free(&content);
    str_free(&name);
    return manifest;
}

// std::filesystem::path::parent_path of an absolute, lexically normal path.
static StrView parent_of(StrView path) {
    StrView parent, name;
    path_split_parent(path, &parent, &name);
    return parent;
}

// std::filesystem::path::stem.
static StrView stem_of(StrView path) {
    StrView parent, name;
    path_split_parent(path, &parent, &name);
    if (sv_eq_cstr(name, ".") || sv_eq_cstr(name, "..")) return name;
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == 0) return name;
    return sv_sub(name, 0, dot);
}

static void split_components(StrView path, StrList *out) {
    StrView rest = path, field;
    while (sv_split_next(&rest, '/', &field))
        if (field.len) strlist_push(out, field);
}

// `file`.lexically_relative(`package`) for two absolute, lexically normal paths: its generic
// string and its components.
typedef struct {
    Str relative;
    StrList parts;
    StrView *views;
} CargoPath;

static CargoPath cargo_path(StrView file, StrView package) {
    CargoPath target = {STR_INIT, STRLIST_INIT, NULL};
    StrList fe = STRLIST_INIT, pe = STRLIST_INIT;
    split_components(file, &fe);
    split_components(package, &pe);
    size_t a = 0;
    while (a < fe.len && a < pe.len && sv_eq(str_view(&fe.items[a]), str_view(&pe.items[a]))) a++;
    if (a == fe.len && a == pe.len) {
        strlist_push(&target.parts, SV_LIT("."));
    } else {
        for (size_t k = a; k < pe.len; k++) strlist_push(&target.parts, SV_LIT(".."));
        for (size_t k = a; k < fe.len; k++) strlist_push(&target.parts, str_view(&fe.items[k]));
    }
    target.views = malloc((target.parts.len ? target.parts.len : 1) * sizeof *target.views);
    if (!target.views) out_of_memory();
    for (size_t k = 0; k < target.parts.len; k++) {
        if (k) str_push(&target.relative, '/');
        str_append(&target.relative, str_view(&target.parts.items[k]));
        target.views[k] = str_view(&target.parts.items[k]);
    }
    strlist_free(&fe);
    strlist_free(&pe);
    return target;
}

static void cargo_path_free(CargoPath *target) {
    str_free(&target->relative);
    strlist_free(&target->parts);
    free(target->views);
}

Str rust_lsp_canonical(StrView path) { return rust_workspace_absolute(path); }

Str rust_lsp_find_manifest(StrView directory) { return rust_workspace_find_manifest(directory); }

void rust_lsp_crate_and_module(StrView path, Str *crate, Str *module) {
    str_clear(crate);
    str_clear(module);
    Str file = rust_lsp_canonical(path);
    Str manifest = rust_lsp_find_manifest(parent_of(str_view(&file)));
    const StrView stem = stem_of(str_view(&file));
    if (manifest.len == 0) {
        str_append(crate, stem);
        str_append(module, str_view(crate));
    } else {
        const StrView package = parent_of(str_view(&manifest));
        RustCargoManifest toml = read_manifest(str_view(&manifest));
        CargoPath target = cargo_path(str_view(&file), package);
        RustCargoModule names =
            rust_cargo_module(&toml, str_view(&target.relative), stem, target.views, target.parts.len);
        str_append(crate, str_view(&names.crate));
        str_append(module, str_view(&names.module));
        str_free(&names.crate);
        str_free(&names.module);
        cargo_path_free(&target);
        rust_cargo_free_manifest(&toml);
    }
    str_free(&manifest);
    str_free(&file);
}

Str rust_lsp_index_cargo_command(StrView file, StrView verb) {
    Str abs = rust_lsp_canonical(file);
    Str manifest = rust_lsp_find_manifest(parent_of(str_view(&abs)));
    Str cmd = STR_INIT;
    if (manifest.len) {
        const StrView package = parent_of(str_view(&manifest));
        RustCargoManifest toml = read_manifest(str_view(&manifest));
        CargoPath target = cargo_path(str_view(&abs), package);
        bool under_examples = false;
        for (StrView d = parent_of(str_view(&abs));; d = parent_of(d)) {
            const StrView up = parent_of(d);
            // d != pkg && d.has_parent_path() && d != d.parent_path()
            if (sv_eq(d, package) || up.len == 0 || sv_eq(d, up)) break;
            StrView parent, name;
            path_split_parent(d, &parent, &name);
            if (sv_eq_cstr(name, "examples")) {
                under_examples = true;
                break;
            }
        }
        cmd = rust_cargo_command(&toml, package, verb, str_view(&target.relative), stem_of(str_view(&abs)),
                                 target.views, target.parts.len, under_examples);
        cargo_path_free(&target);
        rust_cargo_free_manifest(&toml);
    }
    str_free(&manifest);
    str_free(&abs);
    return cmd;
}

// --- The workspace index ---------------------------------------------------------------------------

static RustWorkspaceIndex *g_workspace;

static RustWorkspaceIndex *workspace(void) {
    if (!g_workspace) {
        g_workspace = rust_workspace_index_create();
        if (!g_workspace) out_of_memory();
    }
    return g_workspace;
}

static void load_file(StrView path) {
    Str crate = STR_INIT, module = STR_INIT;
    rust_lsp_crate_and_module(path, &crate, &module);
    if (!rust_workspace_index_file(workspace(), path, str_view(&crate), str_view(&module))) out_of_memory();
    str_free(&crate);
    str_free(&module);
}

static bool add_workspace_file(void *context, StrView path) {
    (void)context;
    Str canonical = rust_lsp_canonical(path);
    if (!rust_workspace_has_file(workspace(), str_view(&canonical))) load_file(str_view(&canonical));
    str_free(&canonical);
    return true;
}

void rust_lsp_index_set_workspace(const StrView *roots, size_t count) {
    if (!rust_workspace_index_reset(workspace(), roots, count, add_workspace_file, NULL)) out_of_memory();
}

void rust_lsp_index_ensure_for(StrView file) {
    if (!rust_workspace_index_ensure(workspace(), file, add_workspace_file, NULL)) out_of_memory();
}

void rust_lsp_index_add_file(StrView path) {
    Str canonical = rust_lsp_canonical(path);
    load_file(str_view(&canonical));
    str_free(&canonical);
    rust_workspace_index_changed(workspace());
}

RustWorkspaceIndexedFiles rust_lsp_indexed_files(void) { return rust_workspace_indexed_files(workspace()); }

unsigned rust_lsp_index_generation(void) { return rust_workspace_index_generation(workspace()); }
