// Windowless test for rust_lsp.c -- the analysis half of mep's own
// Rust language server (`mep-rust-lsp`). Drives the pure functions
// directly: no process, no JSON-RPC client. CHECK(), never assert(): the
// Release build strips assert(). The workspace checks build a small Cargo
// workspace shaped like datamunge's (a generated library crate with ///
// docs, an examples package depending on it by path, a build/ tree, a
// target/ directory and a symlink that must not be walked) in a temp dir.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "base/fs.h"
#include "base/mem.h"
#include "rust_lsp.h"

static int g_checks = 0;

static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

// One arena for every query's results; freed at exit.
static Arena g_arena;

static StrList split(StrView text) {
    StrList out = STRLIST_INIT;
    StrView rest = text, field;
    while (sv_split_next(&rest, '\n', &field)) strlist_push(&out, field);
    return out;
}

// Line `n` of `text` (a view into it).
static StrView line_at(StrView text, size_t n) {
    StrView rest = text, field;
    size_t i = 0;
    while (sv_split_next(&rest, '\n', &field))
        if (i++ == n) return field;
    return SV_LIT("");
}

static RustLspDocument *analyze(StrView text, StrView path) {
    StrList lines = split(text);
    RustLspDocument *doc = rust_lsp_analyze(&lines, path);
    strlist_free(&lines);
    return doc;
}

static RustLspTextEdits format_text(StrView text, int width, Str *error, StrView path) {
    StrList lines = split(text);
    const RustLspTextEdits edits = rust_lsp_format(&g_arena, &lines, width, error, path);
    strlist_free(&lines);
    return edits;
}

static void write_file(StrView path, const char *text) {
    StrView parent, name;
    path_split_parent(path, &parent, &name);
    Str dir = str_from(parent);
    fs_mkdir_p(str_cstr(&dir));
    str_free(&dir);
    Str file = str_from(path);
    fs_write_file(str_cstr(&file), sv_from_cstr(text));
    str_free(&file);
}

// `base`/`rel` in the test's arena.
static StrView join(StrView base, const char *rel) {
    Str joined = path_join(base, sv_from_cstr(rel));
    const StrView out = sv_make(arena_strndup(&g_arena, joined.ptr, joined.len), joined.len);
    str_free(&joined);
    return out;
}

static StrView cat(StrView a, StrView b) {
    char *p = arena_alloc(&g_arena, a.len + b.len + 1);
    memcpy(p, a.ptr, a.len);
    memcpy(p + a.len, b.ptr, b.len);
    p[a.len + b.len] = '\0';
    return sv_make(p, a.len + b.len);
}

static bool has(const RustLspCompletionItems *items, const char *label) {
    for (size_t i = 0; i < items->len; i++)
        if (sv_eq_cstr(items->items[i].label, label)) return true;
    return false;
}

static bool contains(StrView s, const char *sub) { return sv_find(s, sv_from_cstr(sub), 0) != SV_NPOS; }

// Line/col of the `nth` occurrence of `needle` in `text`, plus `off` columns.
static void pos_nth(StrView text, const char *needle, int off, int *line, int *col, int nth) {
    StrList lines = split(text);
    int k = 0;
    for (size_t i = 0; i < lines.len; i++) {
        const StrView l = str_view(&lines.items[i]);
        size_t j = sv_find(l, sv_from_cstr(needle), 0);
        while (j != SV_NPOS) {
            if (k++ == nth) {
                *line = (int)i;
                *col = (int)j + off;
                strlist_free(&lines);
                return;
            }
            j = sv_find(l, sv_from_cstr(needle), j + 1);
        }
    }
    fprintf(stderr, "needle not found: %s\n", needle);
    abort();
}

static void pos(StrView text, const char *needle, int off, int *line, int *col) {
    pos_nth(text, needle, off, line, col, 0);
}

static const char *kLib =
    "//! The dm crate: frames of named columns.\n"
    "\n"
    "/// The result of a call into the library.\n"
    "pub type Result<T> = std::result::Result<T, Error>;\n"
    "\n"
    "/// What went wrong.\n"
    "#[derive(Debug)]\n"
    "pub struct Error {\n"
    "    pub message: String,\n"
    "}\n"
    "\n"
    "/// A table of named columns.\n"
    "///\n"
    "/// Cloning shares the table.\n"
    "#[derive(Clone)]\n"
    "pub struct Frame {\n"
    "    h: u64,\n"
    "    /// The column names.\n"
    "    pub names: Vec<String>,\n"
    "}\n"
    "\n"
    "impl Frame {\n"
    "    /// Creates an empty frame.\n"
    "    pub fn new() -> Result<Frame> {\n"
    "        Ok(Frame { h: 0, names: Vec::new() })\n"
    "    }\n"
    "\n"
    "    /// Keeps the named columns.\n"
    "    ///\n"
    "    /// # Arguments\n"
    "    ///\n"
    "    /// - `columns`: the names to keep.\n"
    "    pub fn select(\n"
    "        &self,\n"
    "        columns: &[impl AsRef<str>],\n"
    "    ) -> Result<Option<Frame>> {\n"
    "        let _ = columns;\n"
    "        Ok(Some(self.clone()))\n"
    "    }\n"
    "\n"
    "    /// The number of rows.\n"
    "    pub fn nrows(&self) -> usize {\n"
    "        0\n"
    "    }\n"
    "\n"
    "    /// Joins on a key.\n"
    "    pub fn join_on(&self, right: &Frame, key: &str, how: &str) -> Result<Frame> {\n"
    "        let _ = (right, key, how);\n"
    "        Frame::new()\n"
    "    }\n"
    "\n"
    "    fn hidden(&self) {}\n"
    "}\n"
    "\n"
    "/// Something with an area.\n"
    "pub trait Shape {\n"
    "    /// The area.\n"
    "    fn area(&self) -> f64;\n"
    "    /// A description, provided.\n"
    "    fn describe(&self) -> String {\n"
    "        String::new()\n"
    "    }\n"
    "}\n"
    "\n"
    "impl Shape for Frame {\n"
    "    fn area(&self) -> f64 {\n"
    "        0.0\n"
    "    }\n"
    "}\n"
    "\n"
    "/// A frame with extras; derefs to Frame.\n"
    "pub struct Grouped {\n"
    "    inner: Frame,\n"
    "}\n"
    "\n"
    "impl std::ops::Deref for Grouped {\n"
    "    type Target = Frame;\n"
    "    fn deref(&self) -> &Frame {\n"
    "        &self.inner\n"
    "    }\n"
    "}\n"
    "\n"
    "impl Grouped {\n"
    "    /// The group keys.\n"
    "    pub fn keys(&self) -> Vec<String> {\n"
    "        Vec::new()\n"
    "    }\n"
    "}\n"
    "\n"
    "pub mod stats {\n"
    "    /// The mean of `xs`.\n"
    "    pub fn mean(xs: &[f64]) -> f64 {\n"
    "        xs.iter().sum::<f64>() / xs.len() as f64\n"
    "    }\n"
    "}\n"
    "\n"
    "/// A pair of things.\n"
    "pub struct Pair<T> {\n"
    "    pub first: T,\n"
    "    pub second: T,\n"
    "}\n"
    "\n"
    "impl<T: Clone> Pair<T> {\n"
    "    /// The first one, cloned.\n"
    "    pub fn left(&self) -> T {\n"
    "        self.first.clone()\n"
    "    }\n"
    "}\n"
    "\n"
    "/// Makes a grouped frame.\n"
    "pub fn group(f: &Frame) -> Grouped {\n"
    "    Grouped { inner: f.clone() }\n"
    "}\n";

static const char *kExample =
    "// CMD: just TARGET=lm_ex run-rust\n"
    "use dm::*;\n"
    "\n"
    "fn main() -> dm::Result<()> {\n"
    "    let df = Frame::new()?;\n"
    "    let kept = df.select(&[\"a\", \"b\"])?.expect(\"selected\");\n"
    "    let n = kept.nrows();\n"
    "    let g = group(&kept);\n"
    "    let frames: Vec<Frame> = vec![kept.clone()];\n"
    "    for f in &frames {\n"
    "        println!(\"{}\", f.nrows());\n"
    "    }\n"
    "    if let Some(s) = df.select(&[\"a\"])? {\n"
    "        println!(\"{}\", s.nrows());\n"
    "    }\n"
    "    let p = Pair { first: 1.5, second: 2.0 };\n"
    "    let total = n + g.keys().len();\n"
    "    println!(\"{total} {}\", p.left());\n"
    "    Ok(())\n"
    "}\n";

typedef struct {
    StrView root, lib, example;
} Workspace;

static Workspace make_workspace(void) {
    Workspace w;
    Str tmp = STR_INIT;
    fs_temp_dir(&tmp);
    char name[64];
    snprintf(name, sizeof name, "mep-rust-lsp-test-%d", rand());
    w.root = join(str_view(&tmp), name);
    str_free(&tmp);
    fs_remove_all(w.root.ptr);
    write_file(join(w.root, "Cargo.toml"), "[workspace]\nmembers = [\n  \"lib/dm\",\n  \"examples\", # the examples\n]\n");
    write_file(join(w.root, "lib/dm/Cargo.toml"), "[package]\nname = \"dm-core\"\nedition = \"2021\"\n\n[lib]\nname = \"dm\"\n");
    w.lib = join(w.root, "lib/dm/src/lib.rs");
    write_file(w.lib, kLib);
    write_file(join(w.root, "examples/Cargo.toml"),
               "[package]\nname = \"dm-examples\"\nedition = \"2021\"\nautoexamples = false\n\n"
               "[dependencies]\ndm-core = { path = \"../lib/dm\" }\n\n[[example]]\nname = \"lm_ex\"\npath = \"lm_ex.rs\"\n");
    w.example = join(w.root, "examples/lm_ex.rs");
    write_file(w.example, kExample);
    // Not walked: a build tree, Cargo's target/, a dot directory, a symlink out of the tree.
    write_file(join(w.root, "build/gen/Cargo.toml"), "[package]\nname = \"gen\"\n");
    write_file(join(w.root, "build/gen/src/lib.rs"), "pub fn in_build_dir() {}\n");
    write_file(join(w.root, "target/debug/build/x.rs"), "pub fn in_target_dir() {}\n");
    write_file(join(w.root, "lib/dm/target/y.rs"), "pub fn in_crate_target_dir() {}\n");
    write_file(join(w.root, ".hidden/z.rs"), "pub fn in_dot_dir() {}\n");
    const StrView outside = cat(w.root, SV_LIT("-outside"));
    write_file(join(outside, "w.rs"), "pub fn through_symlink() {}\n");
#ifndef _WIN32
    if (symlink(outside.ptr, join(w.root, "lib/dm/src/linked").ptr) != 0) {
        // As std::filesystem::create_directory_symlink with an error_code: ignored.
    }
#endif
    return w;
}

static StrView doc_for(const char *name, const RustLspDocument *doc, int line) {
    return rust_lsp_doc_for(&g_arena, sv_from_cstr(name), doc, line);
}

// The example with `line_text` inserted before its `Ok(())`, completed at the inserted line's end.
static RustLspCompletionItems complete(const Workspace *w, const char *line_text) {
    const StrView ex = sv_from_cstr(kExample);
    const size_t at = sv_find(ex, SV_LIT("    Ok(())"), 0);
    const StrView text = cat(cat(sv_sub(ex, 0, at), cat(sv_from_cstr(line_text), SV_LIT("\n"))), sv_tail(ex, at));
    RustLspDocument *d = analyze(text, w->example);
    int ln = 0, c = 0;
    pos(text, line_text, (int)strlen(line_text), &ln, &c);
    const RustLspCompletionItems items = rust_lsp_completions(&g_arena, d, ln, c);
    rust_lsp_document_free(d);
    return items;
}

static bool cargo_is(StrView file, const char *verb, StrView expected) {
    Str cmd = rust_lsp_cargo_command(file, sv_from_cstr(verb));
    const bool ok = sv_eq(str_view(&cmd), expected);
    str_free(&cmd);
    return ok;
}

static StrView cd_cmd(StrView dir, const char *tail) {
    return cat(cat(SV_LIT("cd '"), dir), sv_from_cstr(tail));
}

static void test_workspace(void) {
    const Workspace w = make_workspace();
    rust_lsp_set_workspace(&w.root, 1);
    CHECK(rust_lsp_index_size() > 20);
    CHECK(doc_for("in_build_dir", NULL, -1).len == 0);
    CHECK(doc_for("in_target_dir", NULL, -1).len == 0);
    CHECK(doc_for("in_crate_target_dir", NULL, -1).len == 0);
    CHECK(doc_for("in_dot_dir", NULL, -1).len == 0);
    CHECK(doc_for("through_symlink", NULL, -1).len == 0);

    const StrView ex = sv_from_cstr(kExample);
    RustLspDocument *doc = analyze(ex, w.example);
    size_t ndiag = 0;
    rust_lsp_diagnostics(doc, &ndiag);
    CHECK(ndiag == 0);
    int line = 0, col = 0;

    // Hover: a method through `?` and the crate's Result alias, with its docs.
    pos(ex, ".select(", 2, &line, &col);
    RustLspHoverInfo h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found);
    CHECK(contains(h.text, "dm::Frame\npub fn select(&self, columns: &[impl AsRef<str>]) -> Result<Option<Frame>>"));
    CHECK(contains(h.text, "Keeps the named columns."));
    // A local's inferred type: select(..)? -> Option<Frame>, .expect -> Frame.
    pos(ex, "kept.nrows", 1, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "let kept: Frame"));
    pos(ex, "let n", 4, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "let n: usize"));
    // A type, a free fn, std.
    pos(ex, "Frame::new", 1, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "pub struct Frame") && contains(h.text, "A table of named columns."));
    pos(ex, "group(&kept)", 1, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "pub fn group(f: &Frame) -> Grouped"));
    pos(ex, ".expect(", 2, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "std::option::Option") && contains(h.text, "fn expect(self, msg: &str) -> T"));
    pos(ex, "println!", 2, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "macro_rules! println"));
    pos(ex, "for f", 1, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "for"));  // the keyword's docs

    // Definition: into lib.rs, at the name.
    pos(ex, ".select(", 2, &line, &col);
    RustLspLocations defs = rust_lsp_definition(&g_arena, doc, line, col);
    CHECK(defs.len == 1 && sv_eq(defs.items[0].path, w.lib));
    CHECK(contains(line_at(sv_from_cstr(kLib), (size_t)defs.items[0].range.line), "pub fn select("));
    CHECK(defs.items[0].range.col == 11);
    pos(ex, "kept.nrows", 1, &line, &col);  // a local: its let
    defs = rust_lsp_definition(&g_arena, doc, line, col);
    CHECK(defs.len == 1 && defs.items[0].path.len == 0 && defs.items[0].range.line == 5);
    pos(ex, "g.keys", 3, &line, &col);
    defs = rust_lsp_definition(&g_arena, doc, line, col);
    CHECK(defs.len == 1 && contains(line_at(sv_from_cstr(kLib), (size_t)defs.items[0].range.line), "fn keys"));

    // Completion after `.`: inherent methods and public fields, trait methods (provided too),
    // a Deref target's, never another crate's private items.
    RustLspCompletionItems items = complete(&w, "    df.");
    CHECK(has(&items, "select") && has(&items, "nrows") && has(&items, "names") && has(&items, "join_on"));
    CHECK(has(&items, "area") && has(&items, "describe"));
    CHECK(!has(&items, "hidden") && !has(&items, "h") && !has(&items, "new"));
    CHECK(sv_eq_cstr(items.items[0].label, "names") || sv_eq_cstr(items.items[0].label, "select") ||
          sv_eq_cstr(items.items[0].label, "nrows") ||
          sv_eq_cstr(items.items[0].label, "join_on"));  // the type's own members first
    for (size_t i = 0; i < items.len; i++)
        if (sv_eq_cstr(items.items[i].label, "select"))
            CHECK(contains(items.items[i].documentation, "Keeps the named columns.") &&
                  contains(items.items[i].detail, "pub fn select"));
    items = complete(&w, "    df.sel");
    CHECK(items.len == 1 && sv_eq_cstr(items.items[0].label, "select") &&
          items.items[0].replace_end - items.items[0].replace_start == 3);
    items = complete(&w, "    df.select(&[\"a\"])?.expect(\"x\").");  // a chain
    CHECK(has(&items, "nrows") && !has(&items, "unwrap"));
    items = complete(&w, "    df.select(&[\"a\"])?.");  // Option<Frame>: std's members
    CHECK(has(&items, "unwrap") && has(&items, "expect") && has(&items, "is_some"));
    items = complete(&w, "    g.");  // Grouped derefs to Frame
    CHECK(has(&items, "keys") && has(&items, "select") && has(&items, "nrows"));
    items = complete(&w, "    f.");  // outside the for loop: no f (only the file's words)
    CHECK(!has(&items, "join_on"));
    items = complete(&w, "    frames.");  // Vec<Frame>: Vec's and slice's
    CHECK(has(&items, "push") && has(&items, "len") && has(&items, "iter"));
    items = complete(&w, "    frames[0].");
    CHECK(has(&items, "select"));
    items = complete(&w, "    p.");  // Pair<f64>
    CHECK(has(&items, "first") && has(&items, "left"));
    items = complete(&w, "    let w = String::new(); w.");
    CHECK(has(&items, "push_str") && has(&items, "len"));
    items = complete(&w, "    Frame::");  // associated items, no fields
    CHECK(has(&items, "new") && has(&items, "select") && !has(&items, "names"));
    items = complete(&w, "    dm::stats::");
    CHECK(has(&items, "mean"));
    items = complete(&w, "    std::collections::Hash");
    CHECK(has(&items, "HashMap") && has(&items, "HashSet"));
    items = complete(&w, "    let q = Fra");  // a glob-imported item
    CHECK(has(&items, "Frame"));
    items = complete(&w, "    let q = to");  // a local in scope
    CHECK(has(&items, "total"));
    items = complete(&w, "    let q = Opt");
    CHECK(has(&items, "Option"));
    items = complete(&w, "    ma");
    CHECK(has(&items, "match"));

    // A local in a for loop and an if-let are typed.
    pos(ex, "f.nrows", 0, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "let f: Frame"));
    pos(ex, "s.nrows", 0, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "let s: Frame"));
    pos(ex, "p.left", 2, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "pub fn left(&self) -> T"));

    // Signature help: the parameter under the cursor (self not counted).
    {
        const size_t at = sv_find(ex, SV_LIT("    Ok(())"), 0);
        const StrView text = cat(cat(sv_sub(ex, 0, at), SV_LIT("    df.join_on(&kept, \"k\", \n")), sv_tail(ex, at));
        RustLspDocument *d = analyze(text, w.example);
        pos(text, "df.join_on(&kept, \"k\", ", 23, &line, &col);
        const RustLspSignatureHelp sh = rust_lsp_signature_at(&g_arena, d, line, col);
        CHECK(sh.found && sh.active_param == 2 && sh.params.len == 3);
        CHECK(contains(sh.label, "pub fn join_on(&self, right: &Frame, key: &str, how: &str) -> Result<Frame>"));
        CHECK(sh.params.len == 3 && sv_eq_cstr(sh.params.items[2], "how: &str") &&
              sv_find(sh.label, sh.params.items[2], 0) != SV_NPOS);
        rust_lsp_document_free(d);
    }

    // --doc: by path, by name, and at a line (the receiver's type decides).
    StrView d = doc_for("Frame::select", NULL, -1);
    CHECK(contains(d, "### dm::Frame::select") && contains(d, "- `columns`: the names to keep."));
    d = doc_for("Frame", NULL, -1);
    CHECK(contains(d, "### dm::Frame") && contains(d, "**Members**") &&
          contains(d, "- `pub fn nrows(&self) -> usize` -- The number of rows."));
    CHECK(contains(d, "`Shape`"));
    d = doc_for("dm::stats::mean", NULL, -1);
    CHECK(contains(d, "The mean of `xs`."));
    d = doc_for("keys", NULL, -1);
    CHECK(contains(d, "### dm::Grouped::keys"));
    d = doc_for("df.select", NULL, -1);
    CHECK(contains(d, "Keeps the named columns."));
    d = doc_for("Vec::push", NULL, -1);
    CHECK(contains(d, "std::vec::Vec::push"));
    d = doc_for("println", NULL, -1);
    CHECK(contains(d, "println"));
    pos(ex, "kept.nrows", 0, &line, &col);
    d = doc_for("nrows", doc, line);
    CHECK(contains(d, "### dm::Frame::nrows"));
    d = doc_for("kept", doc, line);
    CHECK(contains(d, "let kept: Frame") && contains(d, "A table of named columns."));
    CHECK(doc_for("NothingLikeThis", NULL, -1).len == 0);

    // A saved file is re-indexed.
    write_file(join(w.root, "lib/dm/src/extra.rs"), "/// Added later.\npub fn added_later() {}\n");
    CHECK(doc_for("added_later", NULL, -1).len == 0);
    rust_lsp_index_file(join(w.root, "lib/dm/src/extra.rs"));
    CHECK(contains(doc_for("added_later", NULL, -1), "Added later."));

    // A file of another Cargo workspace indexes that one when opened.
    const StrView other = cat(w.root, SV_LIT("-other"));
    write_file(join(other, "Cargo.toml"), "[package]\nname = \"other\"\n");
    write_file(join(other, "src/lib.rs"), "/// From the other workspace.\npub fn other_fn() {}\n");
    write_file(join(other, "src/main.rs"), "fn main() { other::other_fn(); }\n");
    CHECK(doc_for("other_fn", NULL, -1).len == 0);
    rust_lsp_ensure_indexed(join(other, "src/main.rs"));
    CHECK(contains(doc_for("other_fn", NULL, -1), "From the other workspace."));

    // The cargo command for each kind of file.
    CHECK(cargo_is(w.example, "run", cd_cmd(join(w.root, "examples"), "' && cargo run --example lm_ex")));
    CHECK(cargo_is(w.example, "build", cd_cmd(join(w.root, "examples"), "' && cargo build --example lm_ex")));
    CHECK(cargo_is(w.lib, "run", cd_cmd(join(w.root, "lib/dm"), "' && cargo run")));
    CHECK(cargo_is(w.lib, "test", cd_cmd(join(w.root, "lib/dm"), "' && cargo test")));
    write_file(join(other, "src/bin/tool.rs"), "fn main() {}\n");
    write_file(join(other, "examples/demo.rs"), "fn main() {}\n");
    write_file(join(other, "tests/it.rs"), "#[test] fn t() {}\n");
    CHECK(cargo_is(join(other, "src/bin/tool.rs"), "run", cd_cmd(other, "' && cargo run --bin tool")));
    CHECK(cargo_is(join(other, "examples/demo.rs"), "run", cd_cmd(other, "' && cargo run --example demo")));
    CHECK(cargo_is(join(other, "tests/it.rs"), "run", cd_cmd(other, "' && cargo test --test it")));
    {
        Str tmp = STR_INIT;
        fs_temp_dir(&tmp);
        const StrView tmp_dir = sv_make(arena_strndup(&g_arena, tmp.ptr, tmp.len), tmp.len);
        str_free(&tmp);
        if (!fs_exists(join(tmp_dir, "Cargo.toml").ptr) && !fs_exists("/Cargo.toml"))
            CHECK(cargo_is(join(tmp_dir, "no-cargo-here-xyz/a.rs"), "run", SV_LIT("")));
    }

    // Formatting reads the crate's rustfmt.toml.
    write_file(join(other, "rustfmt.toml"), "max_width = 120 # wider\n");
    const StrView wide = SV_LIT(
        "fn main() {\n    let total = first_value_of_the_thing + second_value_of_the_thing + "
        "third_value_of_the_other_one_here;\n}\n");
    Str error = STR_INIT;
    CHECK(format_text(wide, 100, &error, join(other, "src/main.rs")).len == 0 && error.len == 0);
    CHECK(format_text(wide, 100, &error, SV_LIT("")).len == 1);
    str_free(&error);

    rust_lsp_document_free(doc);
    fs_remove_all(w.root.ptr);
    fs_remove_all(other.ptr);
    fs_remove_all(cat(w.root, SV_LIT("-outside")).ptr);
    rust_lsp_set_workspace(NULL, 0);
}

static void test_document_features(void) {
    const StrView src = SV_LIT(
        "use std::collections::HashMap;\n"
        "\n"
        "/// A counter.\n"
        "pub struct Counter {\n"
        "    counts: HashMap<String, usize>,\n"
        "}\n"
        "\n"
        "impl Counter {\n"
        "    /// Adds one.\n"
        "    pub fn add(&mut self, word: &str) {\n"
        "        let entry = self.counts.entry(word.to_string()).or_insert(0);\n"
        "        *entry += 1;\n"
        "    }\n"
        "\n"
        "    pub fn total(&self) -> usize {\n"
        "        let mut sum = 0;\n"
        "        for (_, n) in &self.counts {\n"
        "            sum += n;\n"
        "        }\n"
        "        sum\n"
        "    }\n"
        "}\n"
        "\n"
        "fn main() {\n"
        "    let mut c = Counter { counts: HashMap::new() };\n"
        "    c.add(\"a\");\n"
        "    let word = String::from(\"b\");\n"
        "    c.add(&word);\n"
        "    println!(\"{}\", c.total());\n"
        "}\n");
    RustLspDocument *doc = analyze(src, SV_LIT(""));
    size_t ndiag = 0;
    rust_lsp_diagnostics(doc, &ndiag);
    CHECK(ndiag == 0);
    int line = 0, col = 0;
    // self's fields; a struct literal's type.
    pos(src, "self.counts.entry", 6, &line, &col);
    RustLspHoverInfo h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "counts: HashMap<String, usize>"));
    pos(src, "c.add(\"a\")", 3, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "Adds one."));
    pos(src, "word);", 1, &line, &col);
    h = rust_lsp_hover(&g_arena, doc, line, col);
    CHECK(h.found && contains(h.text, "let word: String"));
    // References and rename of a local stay in its fn.
    pos(src, "let word", 4, &line, &col);
    const RustLspReferences refs = rust_lsp_references(&g_arena, doc, line, col);
    CHECK(refs.len == 2 && refs.items[0].is_definition);
    Str error = STR_INIT;
    const RustLspTextEdits edits = rust_lsp_rename(&g_arena, doc, line, col, SV_LIT("text"), &error);
    CHECK(error.len == 0 && edits.len == 2);
    rust_lsp_rename(&g_arena, doc, line, col, SV_LIT("fn"), &error);
    CHECK(error.len != 0);
    str_free(&error);
    // Outline and symbols: the struct, its field, the impl and its methods, main.
    const RustLspOutlineRows rows = rust_lsp_outline(&g_arena, doc);
    CHECK(rows.len == 6);
    CHECK(sv_eq_cstr(rows.items[0].kind, "struct") && sv_eq_cstr(rows.items[0].name, "Counter") &&
          sv_eq_cstr(rows.items[0].summary, "A counter.") && rows.items[0].line == 3);
    CHECK(sv_eq_cstr(rows.items[1].kind, "field") && rows.items[1].depth == 1);
    CHECK(sv_eq_cstr(rows.items[2].kind, "impl") && sv_eq_cstr(rows.items[2].name, "Counter") &&
          sv_eq_cstr(rows.items[2].signature, "impl Counter"));
    CHECK(sv_eq_cstr(rows.items[3].kind, "method") && sv_eq_cstr(rows.items[3].name, "add") &&
          rows.items[3].depth == 1 && sv_eq_cstr(rows.items[3].summary, "Adds one."));
    CHECK(sv_eq_cstr(rows.items[5].kind, "fn") && sv_eq_cstr(rows.items[5].name, "main") && rows.items[5].depth == 0);
    const RustLspSymbols syms = rust_lsp_symbols(&g_arena, doc);
    CHECK(syms.len == 6 && syms.items[3].parent == 2 && sv_eq_cstr(syms.items[2].name, "impl Counter"));
    const RustLspFolds folds = rust_lsp_folds(&g_arena, doc);
    CHECK(folds.len >= 5);
    // Multi-line signatures are collapsed.
    RustLspDocument *d2 = analyze(
        SV_LIT("pub fn f<T>(\n    a: Vec<Vec<T>>,\n    b: &str,\n) -> Option<T>\nwhere\n    T: Clone,\n{\n    None\n}\n"),
        SV_LIT(""));
    const RustLspOutlineRows r2 = rust_lsp_outline(&g_arena, d2);
    CHECK(r2.len == 1 &&
          sv_eq_cstr(r2.items[0].signature, "pub fn f<T>(a: Vec<Vec<T>>, b: &str) -> Option<T> where T: Clone"));
    // Diagnostics: the parser's message at the right place.
    RustLspDocument *bad = analyze(SV_LIT("fn main() {\n    let x = ;\n}\n"), SV_LIT(""));
    size_t nbad = 0;
    const RustLspDiagnostic *diags = rust_lsp_diagnostics(bad, &nbad);
    CHECK(nbad != 0 && diags[0].range.line == 1 && sv_eq_cstr(diags[0].code, "syntax-error"));
    rust_lsp_document_free(bad);
    rust_lsp_document_free(d2);
    rust_lsp_document_free(doc);
}

static void test_format(void) {
    Str error = STR_INIT;
    // Only the changed lines are replaced.
    const RustLspTextEdits edits = format_text(SV_LIT("// a\nfn main(){let x=1;}\n// b\n"), 100, &error, SV_LIT(""));
    CHECK(error.len == 0 && edits.len == 1);
    CHECK(edits.items[0].range.line == 1 && edits.items[0].range.end_line == 1 && edits.items[0].range.col == 0);
    CHECK(sv_eq_cstr(edits.items[0].new_text, "fn main() {\n    let x = 1;\n}"));
    CHECK(format_text(SV_LIT("fn main() {\n    let x = 1;\n}\n"), 100, &error, SV_LIT("")).len == 0);
    // Deleted blank lines.
    const RustLspTextEdits del = format_text(SV_LIT("fn a() {}\n\n\n\nfn b() {}\n"), 100, &error, SV_LIT(""));
    CHECK(del.len == 1 && del.items[0].new_text.len == 0 && del.items[0].range.line == 2 &&
          del.items[0].range.end_line == 4);
    // Trailing blank lines at the end.
    const RustLspTextEdits tail = format_text(SV_LIT("fn a() {}\n\n\n"), 100, &error, SV_LIT(""));
    CHECK(tail.len == 1 && tail.items[0].new_text.len == 0);
    // A syntax error is refused.
    CHECK(format_text(SV_LIT("fn main( {\n"), 100, &error, SV_LIT("")).len == 0 && error.len != 0);
    str_free(&error);
}

static void test_completion_words(void) {
    // An unknown receiver falls back to the document's words.
    RustLspDocument *doc = analyze(SV_LIT("fn main() {\n    let alpha = 1;\n    mystery().al\n}\n"), SV_LIT(""));
    const RustLspCompletionItems items = rust_lsp_completions(&g_arena, doc, 2, 16);
    CHECK(has(&items, "alpha"));
    rust_lsp_document_free(doc);
}

static void test_robustness(void) {
    // Every query on every prefix of a file must not crash.
    Str src = str_from(sv_from_cstr(kLib));
    str_append_cstr(&src, kExample);
    for (size_t n = 0; n <= src.len; n += 7) {
        StrList lines = split(sv_sub(str_view(&src), 0, n));
        RustLspDocument *doc = rust_lsp_analyze(&lines, SV_LIT(""));
        const int last = (int)lines.len - 1;
        const int col = (int)lines.items[lines.len - 1].len;
        Arena arena;
        arena_init(&arena);
        size_t count = 0;
        rust_lsp_diagnostics(doc, &count);
        rust_lsp_completions(&arena, doc, last, col);
        rust_lsp_hover(&arena, doc, last, col);
        rust_lsp_signature_at(&arena, doc, last, col);
        rust_lsp_definition(&arena, doc, last, col);
        rust_lsp_references(&arena, doc, last, col);
        rust_lsp_symbols(&arena, doc);
        rust_lsp_folds(&arena, doc);
        rust_lsp_outline(&arena, doc);
        arena_free(&arena);
        rust_lsp_document_free(doc);
        strlist_free(&lines);
    }
    str_free(&src);
}

int main(void) {
    arena_init(&g_arena);
    test_workspace();
    test_document_features();
    test_format();
    test_completion_words();
    test_robustness();
    arena_free(&g_arena);
    printf("rust_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
