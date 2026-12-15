// rust_format.cpp -- mep's Rust formatter entry point: rustfmt's lib.rs /
// formatting.rs (format_project / format_file / format_lines /
// format_snippet / format_code_block) over the module ports declared in
// rust_format_internal.h, then the token self-check (rust_format_check.cpp).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
#include "rust_format.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "rust_format_internal.h"
#include "rust_format_comment_scan.h"
#include "rust_format_core.h"

namespace rustfmt {

// rust_format_check.cpp
std::optional<std::pair<std::string, uint32_t>> CheckTokens(const rust::ParseResult& in, std::string_view out_text,
                                                            rust::Edition edition);

namespace {

rust::Edition EditionOf(int year) {
    switch (year) {
    case 2015: return rust::Edition::E2015;
    case 2018: return rust::Edition::E2018;
    case 2024: return rust::Edition::E2024;
    default: return rust::Edition::E2021;
    }
}

Config MakeConfig(const Options& opts) {
    Config c;
    c.max_width_ = opts.width > 0 ? static_cast<size_t>(opts.width) : 100;
    c.tab_spaces_ = opts.indent > 0 ? static_cast<size_t>(opts.indent) : 4;
    c.edition_ = EditionOf(opts.edition);
    c.style_edition_ = c.edition_ == rust::Edition::E2024 ? StyleEdition::E2024 : StyleEdition::E2015;
    return c;
}

/// rustc's normalize_src: drop a BOM, turn "\r\n" into "\n".
std::string NormalizeSource(std::string_view src) {
    std::string out(src);
    out.resize(rust_format_normalize_source(out.data(), out.size()));
    return out;
}

void CheckCommentScan(uint8_t status) {
    switch (status) {
    case RUST_SCAN_DONE: break;
    case RUST_SCAN_BAD_DEPTH: panic("comment.rs: CharClasses BlockComment(0)");
    case RUST_SCAN_BAD_OPEN: panic("comment.rs: CharClasses BlockCommentOpening");
    default: panic("comment.rs: CharClasses BlockCommentClosing");
    }
}

void AppendText(void* context, StrView text) {
    static_cast<std::string*>(context)->append(text.ptr ? text.ptr : "", text.len);
}

/// formatting.rs FormatLines: strips nothing, but reports trailing
/// whitespace and truncates the trailing newlines to one.
void FormatLines(std::string& text, const std::vector<std::pair<size_t, size_t>>& skipped_range, const Config& config,
                 FormatState& state) {
    using Ranges = std::vector<std::pair<size_t, size_t>>;
    RustFormatLineResult result;
    uint8_t status = rust_format_finish_lines(sv_make(text.data(), text.size()), config.error_on_unformatted(),
        [](const void* context, size_t line) {
            for (const auto& range : *static_cast<const Ranges*>(context)) {
                if (range.first <= line && line <= range.second) return true;
            }
            return false;
        }, &skipped_range, &result);
    CheckCommentScan(status);
    text.resize(result.length);
    state.has_unformatted_code |= result.has_unformatted_code;
}

struct FileResult {
    bool ok = false;
    std::string text;
    std::string error;
    uint32_t error_pos = 0;
    std::vector<size_t> non_formatted_ranges;
};

/// format_project + format_file for one in-memory file (Input::Text).
FileResult FormatFile(std::unique_ptr<rust::ParseResult>& pr_out, const std::string& normalized, const Config& config,
                      bool is_macro_def, FormatState& state) {
    struct File {
        std::unique_ptr<rust::ParseResult>& parse;
        const std::string& source;
        const Config& config;
        bool is_macro_def;
        FormatState& state;
        FileResult result;
    };
    File file{pr_out, normalized, config, is_macro_def, state, {}};
    static constexpr RustFormatFileOps ops{
        [](void* context) {
            auto& f = *static_cast<File*>(context);
            rust::ParseOptions options;
            options.edition = f.config.edition();
            f.parse = rust::parse_file(f.source, options);
            if (!f.parse) return RUST_FORMAT_PARSE_UNAVAILABLE;
            if (!f.parse->ok()) return RUST_FORMAT_PARSE_INVALID;
            return RUST_FORMAT_PARSE_OK;
        },
        [](void* context) {
            auto& f = *static_cast<File*>(context);
            SnippetProvider sp(*f.parse->source);
            RewriteContext probe;
            probe.pr = f.parse.get();
            probe.config = &f.config;
            probe.snippet_provider = &sp;
            probe.state = &f.state;
            return contains_skip(probe, f.parse->crate->attrs);
        },
        [](void* context) {
            auto& f = *static_cast<File*>(context);
            f.result.text = *f.parse->source;
        },
        [](void* context) {
            auto& f = *static_cast<File*>(context);
            SnippetProvider sp(*f.parse->source);
            FmtVisitor visitor = FmtVisitor::from_parse(f.parse.get(), f.config, sp, f.state);
            visitor.skip_context.update_with_attrs(*f.parse, f.parse->crate->attrs);
            visitor.is_macro_def = f.is_macro_def;
            visitor.last_pos = sp.start_pos();
            visitor.skip_empty_lines(sp.end_pos());
            visitor.format_separate_mod(f.parse->crate, sp.end_pos());
            visitor.buffer += '\n';
            FormatLines(visitor.buffer, *visitor.skipped_range, f.config, f.state);
            f.state.has_macro_format_failure |= visitor.macro_rewrite_failure;
            for (const auto& range : *visitor.skipped_range) {
                f.result.non_formatted_ranges.push_back(range.first);
                f.result.non_formatted_ranges.push_back(range.second);
            }
            f.result.text = std::move(visitor.buffer);
        },
    };
    switch (rust_format_run_file(&ops, &file)) {
    case RUST_FORMAT_PARSE_OK: file.result.ok = true; break;
    case RUST_FORMAT_PARSE_UNAVAILABLE: file.result.error = "the Rust parser is not available"; break;
    case RUST_FORMAT_PARSE_INVALID:
        file.result.error = pr_out->diagnostics.empty() ? "parse error" : pr_out->diagnostics.front().message;
        if (!pr_out->diagnostics.empty()) file.result.error_pos = pr_out->diagnostics.front().span.lo;
        break;
    }
    return std::move(file.result);
}

uint32_t LineOf(std::string_view text, uint32_t pos) {
    return rust_format_line_of(sv_make(text.data(), text.size()), pos);
}

}  // namespace

std::optional<FormattedSnippet> format_snippet(std::string_view snippet, const Config& config_in, bool is_macro_def,
                                               FormatState& outer) {
    Config config = config_in;
    if (is_macro_def) config.error_on_unformatted_ = true;
    FormatState state;
    state.work = outer.work;
    state.work_budget = outer.work_budget;
    state.depth = outer.depth;
    state.max_depth = outer.max_depth;
    std::unique_ptr<rust::ParseResult> pr;
    FileResult r;
    try {
        r = FormatFile(pr, std::string(snippet), config, is_macro_def, state);
    } catch (const FormatPanic& p) {
        // catch_unwind: a panic while formatting the snippet discards it -- but
        // the depth cap and the work budget must still stop the outer format.
        outer.work = state.work;
        if (std::string_view(p.what()) == "formatter work budget exceeded") throw;
        return std::nullopt;
    }
    outer.work = state.work;
    if (rust_format_reject_snippet(r.ok, r.text.empty(), snippet.empty(), is_macro_def,
                                   state.has_macro_format_failure, state.has_unformatted_code)) {
        return std::nullopt;
    }
    FormattedSnippet fs;
    fs.snippet = std::move(r.text);
    fs.non_formatted_ranges = std::move(r.non_formatted_ranges);
    return fs;
}

std::optional<FormattedSnippet> format_code_block(std::string_view code_snippet, const Config& config,
                                                  bool is_macro_def, FormatState& state) {
    const std::string indent = Indent::from_width(config, config.tab_spaces()).to_string(config);
    StrView indent_text = sv_make(indent.data(), indent.size());
    bool modern = config.style_edition() >= StyleEdition::E2024;
    std::string snippet;
    CheckCommentScan(rust_format_wrap_code_block(sv_make(code_snippet.data(), code_snippet.size()),
                                                indent_text, modern, AppendText, &snippet));

    auto formatted = format_snippet(snippet, config, is_macro_def, state);
    if (!formatted) return std::nullopt;
    for (size_t& n : formatted->non_formatted_ranges) n -= 1;

    std::string result;
    bool fits;
    CheckCommentScan(rust_format_unwrap_code_block(
        sv_make(formatted->snippet.data(), formatted->snippet.size()), indent_text, config.tab_spaces(),
        config.max_width(), modern, AppendText, &result, &fits));
    if (!fits) return std::nullopt;
    FormattedSnippet fs;
    fs.snippet = std::move(result);
    fs.non_formatted_ranges = std::move(formatted->non_formatted_ranges);
    return fs;
}

Result Format(std::string_view src, const Options& opts) {
    Result res;
    res.text = std::string(src);
    const Config config = MakeConfig(opts);
    const std::string normalized = NormalizeSource(src);
    FormatState state;
    state.work_budget = rust_format_work_budget(normalized.size());
    std::unique_ptr<rust::ParseResult> pr;
    FileResult fr;
    try {
        fr = FormatFile(pr, normalized, config, false, state);
    } catch (const FormatPanic& p) {
        res.error = std::string("formatter: ") + p.what();
        res.error_line = p.pos ? static_cast<int>(LineOf(normalized, p.pos)) : 0;
        return res;
    } catch (const std::exception& e) {
        res.error = std::string("formatter: internal error: ") + e.what();
        return res;
    }
    if (!fr.ok) {
        res.error = fr.error;
        res.error_line = fr.error_pos ? static_cast<int>(LineOf(normalized, fr.error_pos)) : 0;
        return res;
    }
    if (!opts.no_check) {
        if (auto bad = CheckTokens(*pr, fr.text, config.edition())) {
            res.error = "self-check: " + bad->first;
            res.error_line = static_cast<int>(LineOf(normalized, bad->second));
            return res;
        }
    }
    res.ok = true;
    res.text = std::move(fr.text);
    return res;
}

// ---------------------------------------------------------------------------
// Edition detection (tools/ts_grammar_diff/rust_check.py's edition()).

namespace {
bool ReadConfigFile(const char* path, bool binary, Str* text) {
    std::ifstream in(path, binary ? std::ios::binary : std::ios::in);
    if (!in) return false;
    char buffer[4096];
    while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0)
        str_append_n(text, buffer, static_cast<size_t>(in.gcount()));
    return true;
}

bool ConfigPathExists(const char* path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

std::string AbsolutePath(std::string_view path) {
    if (!path.empty() && path.front() == '/') return std::string(path);
    std::error_code ec;
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (ec) return std::string(path);
    return cwd.generic_string() + "/" + std::string(path);
}
}  // namespace

int DetectEdition(std::string_view path, std::string_view head) {
    std::string absolute = AbsolutePath(path);
    return rust_format_detect_edition(sv_make(absolute.data(), absolute.size()), sv_make(head.data(), head.size()),
                                      ReadConfigFile);
}

Options OptionsFor(std::string_view path_in, std::string_view head, Options o) {
    if (path_in.empty()) return o;
    std::string path = AbsolutePath(path_in);
    StrView view = sv_make(path.data(), path.size());
    RustFormatConfigValues values{o.width, o.indent,
        rust_format_detect_edition(view, sv_make(head.data(), head.size()), ReadConfigFile)};
    rust_format_find_config(view, ReadConfigFile, ConfigPathExists, &values);
    o.width = values.width;
    o.indent = values.indent;
    o.edition = values.edition;
    return o;
}

}  // namespace rustfmt
