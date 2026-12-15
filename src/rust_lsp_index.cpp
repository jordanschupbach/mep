// mep-rust-lsp's declarations and workspace index: see rust_lsp_index.h.
#include "rust_lsp_index.h"

#include <algorithm>
#include <exception>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <new>

#include "rust_lsp_cargo.h"
#include "rust_lsp_workspace.h"
#include "base/fs.h"

namespace fs = std::filesystem;

namespace rustlsp {

const char *ItemKindName(ItemKind kind) {
    return rust_index_kind_name(static_cast<unsigned>(kind));
}

std::string Collapse(const std::string &s) {
    std::string out(s.size(), '\0');
    out.resize(rust_index_collapse(s.data(), s.size(), out.data()));
    return out;
}

namespace {

std::string FromView(StrView view) {
    return view.len ? std::string(view.ptr, view.len) : std::string();
}

StrView View(std::string_view value) { return sv_make(value.data(), value.size()); }

Item ProjectItem(const RustIndexedItem &record) {
    Item item;
    item.kind = static_cast<ItemKind>(record.kind);
    item.name = FromView(str_view(&record.name));
    item.owner = FromView(str_view(&record.owner));
    item.trait = FromView(str_view(&record.trait));
    item.module = FromView(str_view(&record.module));
    item.signature = FromView(str_view(&record.signature));
    item.doc = FromView(str_view(&record.doc));
    item.type = FromView(str_view(&record.type));
    item.has_self = record.params.has_self;
    item.is_pub = record.is_pub;
    item.line = record.line;
    item.col = record.col;
    item.start_line = record.start_line;
    item.end_line = record.end_line;
    item.depth = record.depth;
    item.params.reserve(record.params.entries.len);
    for (size_t i = 0; i < record.params.entries.len; ++i) {
        const RustIndexParameter &param = record.params.entries.items[i];
        item.params.push_back({FromView(str_view(&param.name)), FromView(str_view(&param.type)),
                               FromView(str_view(&param.text))});
    }
    item.generics.reserve(record.generics.len);
    for (size_t i = 0; i < record.generics.len; ++i)
        item.generics.push_back(FromView(str_view(&record.generics.items[i])));
    return item;
}

std::shared_ptr<FileIndex> ProjectFile(const RustIndexedFile &record) {
    auto file = std::make_shared<FileIndex>();
    file->path = FromView(str_view(&record.path));
    file->crate = FromView(str_view(&record.crate));
    file->module = FromView(str_view(&record.module));
    file->module_doc = FromView(str_view(&record.module_doc));
    file->items.reserve(record.items.len);
    for (size_t i = 0; i < record.items.len; ++i) file->items.push_back(ProjectItem(record.items.items[i]));
    for (size_t i = 0; i < strmap_len(&record.imports.aliases); ++i) {
        StrView alias = strmap_key_at(&record.imports.aliases, i);
        const auto *target = static_cast<const Str *>(strmap_value_at(&record.imports.aliases, i));
        file->uses.emplace(FromView(alias), FromView(str_view(target)));
    }
    file->globs.reserve(record.imports.globs.len);
    for (size_t i = 0; i < record.imports.globs.len; ++i)
        file->globs.push_back(FromView(str_view(&record.imports.globs.items[i])));
    return file;
}

}  // namespace

std::shared_ptr<FileIndex> ExtractFile(const std::string &text, const std::string &path, const std::string &crate,
                                       const std::string &module) {
    struct IndexOwner {
        RustIndexedFile file{};
        ~IndexOwner() { rust_index_file_free(&file); }
    } owner;
    if (!rust_index_extract_file(View(text), View(path), View(crate), View(module), &owner.file))
        throw std::bad_alloc();
    return ProjectFile(owner.file);
}

// --- Cargo -----------------------------------------------------------------------------------------

namespace {

struct OwnedCargoString {
    Str text;
    ~OwnedCargoString() { str_free(&text); }
};

std::string ReadText(const std::string &path) {
    OwnedCargoString content{};
    if (!fs_read_file(path.c_str(), &content.text)) return {};
    return FromView(str_view(&content.text));
}

struct Toml {
    RustCargoManifest manifest;

    explicit Toml(const std::string &text) : manifest(rust_cargo_read_manifest(sv_make(text.data(), text.size()))) {}
    Toml(const Toml &) = delete;
    Toml &operator=(const Toml &) = delete;
    ~Toml() { rust_cargo_free_manifest(&manifest); }
};

struct CargoPath {
    std::string relative;
    std::string stem;
    std::vector<std::string> parts;
    std::vector<StrView> views;

    CargoPath(const fs::path &file, const fs::path &package) : stem(file.stem().string()) {
        const fs::path rel = file.lexically_relative(package);
        relative = rel.generic_string();
        for (const auto &part : rel) parts.push_back(part.string());
        views.reserve(parts.size());
        for (const auto &part : parts) views.push_back(View(part));
    }
};

}  // namespace

std::string Canonical(const std::string &path) {
#ifdef _WIN32
    std::error_code ec;
    const fs::path abs = fs::absolute(path, ec);
    if (ec) return path;
    std::string normalized = abs.lexically_normal().string();
    while (normalized.size() > 1 && normalized.back() == '/') normalized.pop_back();
    return normalized;
#else
    OwnedCargoString normalized{rust_workspace_absolute(View(path))};
    return FromView(str_view(&normalized.text));
#endif
}

std::string FindManifest(const std::string &directory) {
    OwnedCargoString manifest{rust_workspace_find_manifest(View(directory))};
    return FromView(str_view(&manifest.text));
}

void CrateAndModule(const std::string &path, std::string *crate, std::string *module) {
    crate->clear();
    module->clear();
    const fs::path file = Canonical(path);
    const std::string manifest = FindManifest(file.parent_path().string());
    const fs::path stem = file.stem();
    if (manifest.empty()) {
        *crate = stem.string();
        *module = *crate;
        return;
    }
    const fs::path pkg = fs::path(manifest).parent_path();
    const Toml toml(ReadText(manifest));
    const CargoPath target(file, pkg);
    RustCargoModule names = rust_cargo_module(&toml.manifest, View(target.relative), View(target.stem),
                                               target.views.data(), target.views.size());
    OwnedCargoString crate_name{names.crate};
    OwnedCargoString module_name{names.module};
    *crate = FromView(str_view(&crate_name.text));
    *module = FromView(str_view(&module_name.text));
}

std::string CargoCommand(const std::string &file, const std::string &verb) {
    const fs::path abs = Canonical(file);
    const std::string manifest = FindManifest(abs.parent_path().string());
    if (manifest.empty()) return std::string();
    const fs::path pkg = fs::path(manifest).parent_path();
    const Toml toml(ReadText(manifest));
    const CargoPath target(abs, pkg);
    bool under_examples = false;
    for (fs::path d = abs.parent_path(); d != pkg && d.has_parent_path() && d != d.parent_path(); d = d.parent_path()) {
        if (d.filename() == "examples") {
            under_examples = true;
            break;
        }
    }
    const std::string pkg_name = pkg.string();
    OwnedCargoString cmd{rust_cargo_command(&toml.manifest, View(pkg_name), View(verb),
                                           View(target.relative), View(target.stem), target.views.data(),
                                           target.views.size(), under_examples)};
    return FromView(str_view(&cmd.text));
}

// --- The workspace index ---------------------------------------------------------------------------

namespace {

RustWorkspaceIndex* Workspace() {
    struct WorkspaceOwner {
        RustWorkspaceIndex* index = rust_workspace_index_create();
        ~WorkspaceOwner() { rust_workspace_index_free(index); }
    };
    static WorkspaceOwner owner;
    return owner.index;
}

void LoadFile(const std::string &path) {
    std::string crate, module;
    CrateAndModule(path, &crate, &module);
    if (!rust_workspace_index_file(Workspace(), View(path), View(crate), View(module))) throw std::bad_alloc();
}

bool AddWorkspaceFile(void* context, StrView path) {
    try {
        const std::string canonical = Canonical(FromView(path));
        if (!rust_workspace_has_file(Workspace(), View(canonical))) LoadFile(canonical);
        return true;
    } catch (...) {
        *static_cast<std::exception_ptr*>(context) = std::current_exception();
        return false;
    }
}

}  // namespace

void SetWorkspace(const std::vector<std::string> &roots) {
    std::vector<StrView> views;
    views.reserve(roots.size());
    for (const std::string &root : roots) views.push_back(View(root));
    std::exception_ptr failure;
    if (!rust_workspace_index_reset(Workspace(), views.data(), views.size(), AddWorkspaceFile, &failure))
        std::rethrow_exception(failure);
}

void EnsureIndexedFor(const std::string &file) {
    std::exception_ptr failure;
    if (!rust_workspace_index_ensure(Workspace(), View(file), AddWorkspaceFile, &failure))
        std::rethrow_exception(failure);
}

void IndexFile(const std::string &path) {
    LoadFile(Canonical(path));
    rust_workspace_index_changed(Workspace());
}

std::vector<std::shared_ptr<FileIndex>> IndexedFiles() {
    struct Records {
        RustWorkspaceIndexedFiles files;
        ~Records() { std::free(files.items); }
    } records{rust_workspace_indexed_files(Workspace())};
    std::vector<std::shared_ptr<FileIndex>> files;
    files.reserve(records.files.len);
    for (size_t i = 0; i < records.files.len; ++i) files.push_back(ProjectFile(*records.files.items[i]));
    return files;
}

unsigned IndexGeneration() { return rust_workspace_index_generation(Workspace()); }

}  // namespace rustlsp
