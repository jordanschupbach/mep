// Windowless test for rust_lsp.cpp -- the analysis half of mep's own
// Rust language server (`mep-rust-lsp`). Drives the pure functions
// directly: no process, no JSON-RPC client. CHECK(), never assert(): the
// Release build strips assert(). The workspace checks build a small Cargo
// workspace shaped like datamunge's (a generated library crate with ///
// docs, an examples package depending on it by path, a build/ tree, a
// target/ directory and a symlink that must not be walked) in a temp dir.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "rust_lsp.h"

namespace fs = std::filesystem;

namespace {
int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

std::vector<std::string> L(const std::string &text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

void Write(const fs::path &p, const std::string &text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

bool Has(const std::vector<RustLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items)
        if (it.label == label) return true;
    return false;
}

bool Contains(const std::string &s, const std::string &sub) { return s.find(sub) != std::string::npos; }

// Line/col of the `nth` occurrence of `needle` in `text`, plus `off` columns.
void Pos(const std::string &text, const std::string &needle, int off, int *line, int *col, int nth = 0) {
    const std::vector<std::string> lines = L(text);
    int k = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        size_t j = lines[i].find(needle);
        while (j != std::string::npos) {
            if (k++ == nth) {
                *line = static_cast<int>(i);
                *col = static_cast<int>(j) + off;
                return;
            }
            j = lines[i].find(needle, j + 1);
        }
    }
    std::fprintf(stderr, "needle not found: %s\n", needle.c_str());
    std::abort();
}

const char *kLib = R"RS(//! The dm crate: frames of named columns.

/// The result of a call into the library.
pub type Result<T> = std::result::Result<T, Error>;

/// What went wrong.
#[derive(Debug)]
pub struct Error {
    pub message: String,
}

/// A table of named columns.
///
/// Cloning shares the table.
#[derive(Clone)]
pub struct Frame {
    h: u64,
    /// The column names.
    pub names: Vec<String>,
}

impl Frame {
    /// Creates an empty frame.
    pub fn new() -> Result<Frame> {
        Ok(Frame { h: 0, names: Vec::new() })
    }

    /// Keeps the named columns.
    ///
    /// # Arguments
    ///
    /// - `columns`: the names to keep.
    pub fn select(
        &self,
        columns: &[impl AsRef<str>],
    ) -> Result<Option<Frame>> {
        let _ = columns;
        Ok(Some(self.clone()))
    }

    /// The number of rows.
    pub fn nrows(&self) -> usize {
        0
    }

    /// Joins on a key.
    pub fn join_on(&self, right: &Frame, key: &str, how: &str) -> Result<Frame> {
        let _ = (right, key, how);
        Frame::new()
    }

    fn hidden(&self) {}
}

/// Something with an area.
pub trait Shape {
    /// The area.
    fn area(&self) -> f64;
    /// A description, provided.
    fn describe(&self) -> String {
        String::new()
    }
}

impl Shape for Frame {
    fn area(&self) -> f64 {
        0.0
    }
}

/// A frame with extras; derefs to Frame.
pub struct Grouped {
    inner: Frame,
}

impl std::ops::Deref for Grouped {
    type Target = Frame;
    fn deref(&self) -> &Frame {
        &self.inner
    }
}

impl Grouped {
    /// The group keys.
    pub fn keys(&self) -> Vec<String> {
        Vec::new()
    }
}

pub mod stats {
    /// The mean of `xs`.
    pub fn mean(xs: &[f64]) -> f64 {
        xs.iter().sum::<f64>() / xs.len() as f64
    }
}

/// A pair of things.
pub struct Pair<T> {
    pub first: T,
    pub second: T,
}

impl<T: Clone> Pair<T> {
    /// The first one, cloned.
    pub fn left(&self) -> T {
        self.first.clone()
    }
}

/// Makes a grouped frame.
pub fn group(f: &Frame) -> Grouped {
    Grouped { inner: f.clone() }
}
)RS";

const char *kExample = R"RS(// CMD: just TARGET=lm_ex run-rust
use dm::*;

fn main() -> dm::Result<()> {
    let df = Frame::new()?;
    let kept = df.select(&["a", "b"])?.expect("selected");
    let n = kept.nrows();
    let g = group(&kept);
    let frames: Vec<Frame> = vec![kept.clone()];
    for f in &frames {
        println!("{}", f.nrows());
    }
    if let Some(s) = df.select(&["a"])? {
        println!("{}", s.nrows());
    }
    let p = Pair { first: 1.5, second: 2.0 };
    let total = n + g.keys().len();
    println!("{total} {}", p.left());
    Ok(())
}
)RS";

struct Workspace {
    fs::path root;
    fs::path lib, example;
};

Workspace MakeWorkspace() {
    Workspace w;
    w.root = fs::temp_directory_path() / ("mep-rust-lsp-test-" + std::to_string(std::rand()));
    fs::remove_all(w.root);
    Write(w.root / "Cargo.toml", "[workspace]\nmembers = [\n  \"lib/dm\",\n  \"examples\", # the examples\n]\n");
    Write(w.root / "lib/dm/Cargo.toml", "[package]\nname = \"dm-core\"\nedition = \"2021\"\n\n[lib]\nname = \"dm\"\n");
    w.lib = w.root / "lib/dm/src/lib.rs";
    Write(w.lib, kLib);
    Write(w.root / "examples/Cargo.toml",
          "[package]\nname = \"dm-examples\"\nedition = \"2021\"\nautoexamples = false\n\n"
          "[dependencies]\ndm-core = { path = \"../lib/dm\" }\n\n[[example]]\nname = \"lm_ex\"\npath = \"lm_ex.rs\"\n");
    w.example = w.root / "examples/lm_ex.rs";
    Write(w.example, kExample);
    // Not walked: a build tree, Cargo's target/, a dot directory, a symlink out of the tree.
    Write(w.root / "build/gen/Cargo.toml", "[package]\nname = \"gen\"\n");
    Write(w.root / "build/gen/src/lib.rs", "pub fn in_build_dir() {}\n");
    Write(w.root / "target/debug/build/x.rs", "pub fn in_target_dir() {}\n");
    Write(w.root / "lib/dm/target/y.rs", "pub fn in_crate_target_dir() {}\n");
    Write(w.root / ".hidden/z.rs", "pub fn in_dot_dir() {}\n");
    Write(w.root.parent_path() / (w.root.filename().string() + "-outside/w.rs"), "pub fn through_symlink() {}\n");
    std::error_code ec;
    fs::create_directory_symlink(w.root.parent_path() / (w.root.filename().string() + "-outside"),
                                 w.root / "lib/dm/src/linked", ec);
    return w;
}

void TestWorkspace() {
    const Workspace w = MakeWorkspace();
    RustLspSetWorkspace({w.root.string()});
    CHECK(RustLspIndexSize() > 20);
    CHECK(RustLspDocFor("in_build_dir", nullptr).empty());
    CHECK(RustLspDocFor("in_target_dir", nullptr).empty());
    CHECK(RustLspDocFor("in_crate_target_dir", nullptr).empty());
    CHECK(RustLspDocFor("in_dot_dir", nullptr).empty());
    CHECK(RustLspDocFor("through_symlink", nullptr).empty());

    const std::string ex = kExample;
    const auto doc = RustLspAnalyze(L(ex), w.example.string());
    CHECK(RustLspDiagnostics(*doc).empty());
    int line = 0, col = 0;

    // Hover: a method through `?` and the crate's Result alias, with its docs.
    Pos(ex, ".select(", 2, &line, &col);
    RustLspHoverInfo h = RustLspHover(*doc, line, col);
    CHECK(h.found);
    CHECK(Contains(h.text, "dm::Frame\npub fn select(&self, columns: &[impl AsRef<str>]) -> Result<Option<Frame>>"));
    CHECK(Contains(h.text, "Keeps the named columns."));
    // A local's inferred type: select(..)? -> Option<Frame>, .expect -> Frame.
    Pos(ex, "kept.nrows", 1, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "let kept: Frame"));
    Pos(ex, "let n", 4, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "let n: usize"));
    // A type, a free fn, std.
    Pos(ex, "Frame::new", 1, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "pub struct Frame") && Contains(h.text, "A table of named columns."));
    Pos(ex, "group(&kept)", 1, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "pub fn group(f: &Frame) -> Grouped"));
    Pos(ex, ".expect(", 2, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "std::option::Option") && Contains(h.text, "fn expect(self, msg: &str) -> T"));
    Pos(ex, "println!", 2, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "macro_rules! println"));
    Pos(ex, "for f", 1, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "for"));  // the keyword's docs

    // Definition: into lib.rs, at the name.
    Pos(ex, ".select(", 2, &line, &col);
    std::vector<RustLspLocation> defs = RustLspDefinition(*doc, line, col);
    CHECK(defs.size() == 1 && defs[0].path == w.lib.string());
    CHECK(L(kLib)[static_cast<size_t>(defs[0].range.line)].find("pub fn select(") != std::string::npos);
    CHECK(defs[0].range.col == 11);
    Pos(ex, "kept.nrows", 1, &line, &col);  // a local: its let
    defs = RustLspDefinition(*doc, line, col);
    CHECK(defs.size() == 1 && defs[0].path.empty() && defs[0].range.line == 5);
    Pos(ex, "g.keys", 3, &line, &col);
    defs = RustLspDefinition(*doc, line, col);
    CHECK(defs.size() == 1 && L(kLib)[static_cast<size_t>(defs[0].range.line)].find("fn keys") != std::string::npos);

    // Completion after `.`: inherent methods and public fields, trait methods (provided too),
    // a Deref target's, never another crate's private items.
    auto complete = [&](const std::string &line_text) {
        std::string text = ex;
        const size_t at = text.find("    Ok(())");
        text.insert(at, line_text + "\n");
        const auto d = RustLspAnalyze(L(text), w.example.string());
        int ln = 0, c = 0;
        Pos(text, line_text, static_cast<int>(line_text.size()), &ln, &c);
        return RustLspCompletions(*d, ln, c);
    };
    std::vector<RustLspCompletionItem> items = complete("    df.");
    CHECK(Has(items, "select") && Has(items, "nrows") && Has(items, "names") && Has(items, "join_on"));
    CHECK(Has(items, "area") && Has(items, "describe"));
    CHECK(!Has(items, "hidden") && !Has(items, "h") && !Has(items, "new"));
    CHECK(items[0].label == "names" || items[0].label == "select" || items[0].label == "nrows" ||
          items[0].label == "join_on");  // the type's own members first
    for (const auto &it : items)
        if (it.label == "select")
            CHECK(Contains(it.documentation, "Keeps the named columns.") && Contains(it.detail, "pub fn select"));
    items = complete("    df.sel");
    CHECK(items.size() == 1 && items[0].label == "select" && items[0].replace_end - items[0].replace_start == 3);
    items = complete("    df.select(&[\"a\"])?.expect(\"x\").");  // a chain
    CHECK(Has(items, "nrows") && !Has(items, "unwrap"));
    items = complete("    df.select(&[\"a\"])?.");  // Option<Frame>: std's members
    CHECK(Has(items, "unwrap") && Has(items, "expect") && Has(items, "is_some"));
    items = complete("    g.");  // Grouped derefs to Frame
    CHECK(Has(items, "keys") && Has(items, "select") && Has(items, "nrows"));
    items = complete("    f.");  // outside the for loop: no f (only the file's words)
    CHECK(!Has(items, "join_on"));
    items = complete("    frames.");  // Vec<Frame>: Vec's and slice's
    CHECK(Has(items, "push") && Has(items, "len") && Has(items, "iter"));
    items = complete("    frames[0].");
    CHECK(Has(items, "select"));
    items = complete("    p.");  // Pair<f64>
    CHECK(Has(items, "first") && Has(items, "left"));
    items = complete("    let w = String::new(); w.");
    CHECK(Has(items, "push_str") && Has(items, "len"));
    items = complete("    Frame::");  // associated items, no fields
    CHECK(Has(items, "new") && Has(items, "select") && !Has(items, "names"));
    items = complete("    dm::stats::");
    CHECK(Has(items, "mean"));
    items = complete("    std::collections::Hash");
    CHECK(Has(items, "HashMap") && Has(items, "HashSet"));
    items = complete("    let q = Fra");  // a glob-imported item
    CHECK(Has(items, "Frame"));
    items = complete("    let q = to");  // a local in scope
    CHECK(Has(items, "total"));
    items = complete("    let q = Opt");
    CHECK(Has(items, "Option"));
    items = complete("    ma");
    CHECK(Has(items, "match"));

    // A local in a for loop and an if-let are typed.
    Pos(ex, "f.nrows", 0, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "let f: Frame"));
    Pos(ex, "s.nrows", 0, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "let s: Frame"));
    Pos(ex, "p.left", 2, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "pub fn left(&self) -> T"));

    // Signature help: the parameter under the cursor (self not counted).
    {
        std::string text = ex;
        text.insert(text.find("    Ok(())"), "    df.join_on(&kept, \"k\", \n");
        const auto d = RustLspAnalyze(L(text), w.example.string());
        Pos(text, "df.join_on(&kept, \"k\", ", 23, &line, &col);
        const RustLspSignatureHelp sh = RustLspSignatureAt(*d, line, col);
        CHECK(sh.found && sh.active_param == 2 && sh.params.size() == 3);
        CHECK(Contains(sh.label, "pub fn join_on(&self, right: &Frame, key: &str, how: &str) -> Result<Frame>"));
        CHECK(sh.params.size() == 3 && sh.params[2] == "how: &str" && Contains(sh.label, sh.params[2]));
    }

    // --doc: by path, by name, and at a line (the receiver's type decides).
    std::string d = RustLspDocFor("Frame::select", nullptr);
    CHECK(Contains(d, "### dm::Frame::select") && Contains(d, "- `columns`: the names to keep."));
    d = RustLspDocFor("Frame", nullptr);
    CHECK(Contains(d, "### dm::Frame") && Contains(d, "**Members**") &&
          Contains(d, "- `pub fn nrows(&self) -> usize` -- The number of rows."));
    CHECK(Contains(d, "`Shape`"));
    d = RustLspDocFor("dm::stats::mean", nullptr);
    CHECK(Contains(d, "The mean of `xs`."));
    d = RustLspDocFor("keys", nullptr);
    CHECK(Contains(d, "### dm::Grouped::keys"));
    d = RustLspDocFor("df.select", nullptr);
    CHECK(Contains(d, "Keeps the named columns."));
    d = RustLspDocFor("Vec::push", nullptr);
    CHECK(Contains(d, "std::vec::Vec::push"));
    d = RustLspDocFor("println", nullptr);
    CHECK(Contains(d, "println"));
    Pos(ex, "kept.nrows", 0, &line, &col);
    d = RustLspDocFor("nrows", doc.get(), line);
    CHECK(Contains(d, "### dm::Frame::nrows"));
    d = RustLspDocFor("kept", doc.get(), line);
    CHECK(Contains(d, "let kept: Frame") && Contains(d, "A table of named columns."));
    CHECK(RustLspDocFor("NothingLikeThis", nullptr).empty());

    // A saved file is re-indexed.
    Write(w.root / "lib/dm/src/extra.rs", "/// Added later.\npub fn added_later() {}\n");
    CHECK(RustLspDocFor("added_later", nullptr).empty());
    RustLspIndexFile((w.root / "lib/dm/src/extra.rs").string());
    CHECK(Contains(RustLspDocFor("added_later", nullptr), "Added later."));

    // A file of another Cargo workspace indexes that one when opened.
    const fs::path other = w.root.parent_path() / (w.root.filename().string() + "-other");
    Write(other / "Cargo.toml", "[package]\nname = \"other\"\n");
    Write(other / "src/lib.rs", "/// From the other workspace.\npub fn other_fn() {}\n");
    Write(other / "src/main.rs", "fn main() { other::other_fn(); }\n");
    CHECK(RustLspDocFor("other_fn", nullptr).empty());
    RustLspEnsureIndexed((other / "src/main.rs").string());
    CHECK(Contains(RustLspDocFor("other_fn", nullptr), "From the other workspace."));

    // The cargo command for each kind of file.
    CHECK(RustLspCargoCommand(w.example.string(), "run") ==
          "cd '" + (w.root / "examples").string() + "' && cargo run --example lm_ex");
    CHECK(RustLspCargoCommand(w.example.string(), "build") ==
          "cd '" + (w.root / "examples").string() + "' && cargo build --example lm_ex");
    CHECK(RustLspCargoCommand(w.lib.string(), "run") == "cd '" + (w.root / "lib/dm").string() + "' && cargo run");
    CHECK(RustLspCargoCommand(w.lib.string(), "test") == "cd '" + (w.root / "lib/dm").string() + "' && cargo test");
    Write(other / "src/bin/tool.rs", "fn main() {}\n");
    Write(other / "examples/demo.rs", "fn main() {}\n");
    Write(other / "tests/it.rs", "#[test] fn t() {}\n");
    CHECK(RustLspCargoCommand((other / "src/bin/tool.rs").string(), "run") ==
          "cd '" + other.string() + "' && cargo run --bin tool");
    CHECK(RustLspCargoCommand((other / "examples/demo.rs").string(), "run") ==
          "cd '" + other.string() + "' && cargo run --example demo");
    CHECK(RustLspCargoCommand((other / "tests/it.rs").string(), "run") ==
          "cd '" + other.string() + "' && cargo test --test it");
    if (!fs::exists(fs::temp_directory_path() / "Cargo.toml") && !fs::exists("/Cargo.toml"))
        CHECK(RustLspCargoCommand((fs::temp_directory_path() / "no-cargo-here-xyz/a.rs").string(), "run").empty());

    // Formatting reads the crate's rustfmt.toml.
    Write(other / "rustfmt.toml", "max_width = 120 # wider\n");
    const std::string wide =
        "fn main() {\n    let total = first_value_of_the_thing + second_value_of_the_thing + third_value_of_the_other_one_here;\n}\n";
    std::string error;
    CHECK(RustLspFormat(L(wide), 100, &error, (other / "src/main.rs").string()).empty() && error.empty());
    CHECK(RustLspFormat(L(wide), 100, &error).size() == 1);

    fs::remove_all(w.root);
    fs::remove_all(other);
    fs::remove_all(w.root.parent_path() / (w.root.filename().string() + "-outside"));
    RustLspSetWorkspace({});
}

void TestDocumentFeatures() {
    const std::string src =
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
        "}\n";
    const auto doc = RustLspAnalyze(L(src));
    CHECK(RustLspDiagnostics(*doc).empty());
    int line = 0, col = 0;
    // self's fields; a struct literal's type.
    Pos(src, "self.counts.entry", 6, &line, &col);
    RustLspHoverInfo h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "counts: HashMap<String, usize>"));
    Pos(src, "c.add(\"a\")", 3, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "Adds one."));
    Pos(src, "word);", 1, &line, &col);
    h = RustLspHover(*doc, line, col);
    CHECK(h.found && Contains(h.text, "let word: String"));
    // References and rename of a local stay in its fn.
    Pos(src, "let word", 4, &line, &col);
    const std::vector<RustLspReference> refs = RustLspReferences(*doc, line, col);
    CHECK(refs.size() == 2 && refs[0].is_definition);
    std::string error;
    const std::vector<RustLspTextEdit> edits = RustLspRename(*doc, line, col, "text", &error);
    CHECK(error.empty() && edits.size() == 2);
    RustLspRename(*doc, line, col, "fn", &error);
    CHECK(!error.empty());
    // Outline and symbols: the struct, its field, the impl and its methods, main.
    const std::vector<RustLspOutlineRow> rows = RustLspOutline(*doc);
    CHECK(rows.size() == 6);
    CHECK(rows[0].kind == "struct" && rows[0].name == "Counter" && rows[0].summary == "A counter." && rows[0].line == 3);
    CHECK(rows[1].kind == "field" && rows[1].depth == 1);
    CHECK(rows[2].kind == "impl" && rows[2].name == "Counter" && rows[2].signature == "impl Counter");
    CHECK(rows[3].kind == "method" && rows[3].name == "add" && rows[3].depth == 1 && rows[3].summary == "Adds one.");
    CHECK(rows[5].kind == "fn" && rows[5].name == "main" && rows[5].depth == 0);
    const std::vector<RustLspSymbol> syms = RustLspSymbols(*doc);
    CHECK(syms.size() == 6 && syms[3].parent == 2 && syms[2].name == "impl Counter");
    const std::vector<RustLspFold> folds = RustLspFolds(*doc);
    CHECK(folds.size() >= 5);
    // Multi-line signatures are collapsed.
    const auto d2 = RustLspAnalyze(
        L("pub fn f<T>(\n    a: Vec<Vec<T>>,\n    b: &str,\n) -> Option<T>\nwhere\n    T: Clone,\n{\n    None\n}\n"));
    const std::vector<RustLspOutlineRow> r2 = RustLspOutline(*d2);
    CHECK(r2.size() == 1 && r2[0].signature == "pub fn f<T>(a: Vec<Vec<T>>, b: &str) -> Option<T> where T: Clone");
    // Diagnostics: the parser's message at the right place.
    const auto bad = RustLspAnalyze(L("fn main() {\n    let x = ;\n}\n"));
    const std::vector<RustLspDiagnostic> diags = RustLspDiagnostics(*bad);
    CHECK(!diags.empty() && diags[0].range.line == 1 && diags[0].code == "syntax-error");
}

void TestFormat() {
    std::string error;
    // Only the changed lines are replaced.
    const std::vector<RustLspTextEdit> edits = RustLspFormat(L("// a\nfn main(){let x=1;}\n// b\n"), 100, &error);
    CHECK(error.empty() && edits.size() == 1);
    CHECK(edits[0].range.line == 1 && edits[0].range.end_line == 1 && edits[0].range.col == 0);
    CHECK(edits[0].new_text == "fn main() {\n    let x = 1;\n}");
    CHECK(RustLspFormat(L("fn main() {\n    let x = 1;\n}\n"), 100, &error).empty());
    // Deleted blank lines.
    const std::vector<RustLspTextEdit> del = RustLspFormat(L("fn a() {}\n\n\n\nfn b() {}\n"), 100, &error);
    CHECK(del.size() == 1 && del[0].new_text.empty() && del[0].range.line == 2 && del[0].range.end_line == 4);
    // Trailing blank lines at the end.
    const std::vector<RustLspTextEdit> tail = RustLspFormat(L("fn a() {}\n\n\n"), 100, &error);
    CHECK(tail.size() == 1 && tail[0].new_text.empty());
    // A syntax error is refused.
    CHECK(RustLspFormat(L("fn main( {\n"), 100, &error).empty() && !error.empty());
}

void TestCompletionWords() {
    // An unknown receiver falls back to the document's words.
    const auto doc = RustLspAnalyze(L("fn main() {\n    let alpha = 1;\n    mystery().al\n}\n"));
    CHECK(Has(RustLspCompletions(*doc, 2, 16), "alpha"));
}

void TestRobustness() {
    // Every query on every prefix of a file must not crash.
    const std::string src = std::string(kLib) + kExample;
    for (size_t n = 0; n <= src.size(); n += 7) {
        const auto lines = L(src.substr(0, n));
        const auto doc = RustLspAnalyze(lines);
        const int last = static_cast<int>(lines.size()) - 1;
        const int col = static_cast<int>(lines.back().size());
        RustLspDiagnostics(*doc);
        RustLspCompletions(*doc, last, col);
        RustLspHover(*doc, last, col);
        RustLspSignatureAt(*doc, last, col);
        RustLspDefinition(*doc, last, col);
        RustLspReferences(*doc, last, col);
        RustLspSymbols(*doc);
        RustLspFolds(*doc);
        RustLspOutline(*doc);
    }
}

}  // namespace

int main() {
    TestWorkspace();
    TestDocumentFeatures();
    TestFormat();
    TestCompletionWords();
    TestRobustness();
    std::printf("rust_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
