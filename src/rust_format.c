// rust_format.c -- mep's Rust formatter entry point: rustfmt's lib.rs /
// formatting.rs (format_project / format_file / format_lines /
// format_snippet / format_code_block) over the module ports declared in
// rust_format_internal.h, then the token self-check (rust_format_check.c).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
#include "rust_format.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rust_format_comment_scan.h"
#include "rust_format_core.h"
#include "rust_format_internal.h"

static Edition edition_of(int year) {
    switch (year) {
    case 2015: return RUST_EDITION_E2015;
    case 2018: return RUST_EDITION_E2018;
    case 2024: return RUST_EDITION_E2024;
    default: return RUST_EDITION_E2021;
    }
}

static RfConfig make_config(const RustFormatOptions *opts) {
    RfConfig c = RF_CONFIG_INIT;
    c.max_width_ = opts->width > 0 ? (size_t)opts->width : 100;
    c.tab_spaces_ = opts->indent > 0 ? (size_t)opts->indent : 4;
    c.edition_ = edition_of(opts->edition);
    c.style_edition_ = c.edition_ == RUST_EDITION_E2024 ? RF_STYLE_2024 : RF_STYLE_2015;
    return c;
}

/// rustc's normalize_src: drop a BOM, turn "\r\n" into "\n" (an arena copy).
static StrView normalize_source(StrView src) {
    char *out = arena_alloc(rf_arena(), src.len + 1);
    if (src.len) memcpy(out, src.ptr, src.len);
    size_t len = rust_format_normalize_source(out, src.len);
    out[len] = '\0';
    return sv_make(out, len);
}

static void check_comment_scan(uint8_t status) {
    switch (status) {
    case RUST_SCAN_DONE: break;
    case RUST_SCAN_BAD_DEPTH: rf_panic("comment.rs: CharClasses BlockComment(0)", 0);
    case RUST_SCAN_BAD_OPEN: rf_panic("comment.rs: CharClasses BlockCommentOpening", 0);
    default: rf_panic("comment.rs: CharClasses BlockCommentClosing", 0);
    }
}

static void append_text(void *context, StrView text) { rf_buf_push(context, text); }

static bool line_skipped(const void *context, size_t line) {
    const RfRangeVec *ranges = context;
    for (size_t i = 0; i < ranges->len; i++) {
        if (ranges->items[i].first <= line && line <= ranges->items[i].second) return true;
    }
    return false;
}

/// formatting.rs FormatLines: strips nothing, but reports trailing
/// whitespace and truncates the trailing newlines to one.
static void format_lines(RfBuf *text, const RfRangeVec *skipped_range, const RfConfig *config,
                         RfFormatState *state) {
    RustFormatLineResult result;
    uint8_t status = rust_format_finish_lines(rf_buf_view(text), rf_config_error_on_unformatted(config), line_skipped,
                                              skipped_range, &result);
    check_comment_scan(status);
    rf_buf_truncate(text, result.length);
    if (result.has_unformatted_code) state->has_unformatted_code = true;
}

/// format_project + format_file for one in-memory file (Input::Text). Lives
/// in the arena so the catch sites can read it after a panic.
typedef struct RfFile {
    // in
    StrView source;
    const RfConfig *config;
    bool is_macro_def;
    RfFormatState *state;
    // out
    ParseResult *parse;  // freed by the caller
    bool ok;
    StrView text;
    StrView error;
    uint32_t error_pos;
    RfSizeVec non_formatted_ranges;
} RfFile;

static RustFormatParseStatus file_parse(void *context) {
    RfFile *f = context;
    ParseOptions options = INIT_ParseOptions;
    options.edition = rf_config_edition(f->config);
    f->parse = rust_parse_file(f->source, options);
    if (!f->parse) return RUST_FORMAT_PARSE_UNAVAILABLE;
    if (f->parse->diagnostics.len != 0) return RUST_FORMAT_PARSE_INVALID;
    return RUST_FORMAT_PARSE_OK;
}

static bool file_skip(void *context) {
    RfFile *f = context;
    RfSnippetProvider sp = rf_sp_new(f->parse->source);
    RfCtx probe;
    rf_ctx_init(&probe, f->parse, f->config, &sp, f->state);
    return rf_contains_skip(&probe, &f->parse->crate->attrs);
}

static void file_echo(void *context) {
    RfFile *f = context;
    f->text = rf_keep(f->parse->source);  // a copy: the parse is freed before the text is used
}

static void file_rewrite(void *context) {
    RfFile *f = context;
    RfSnippetProvider sp = rf_sp_new(f->parse->source);
    RfVisitor visitor = rf_visitor_from_parse(f->parse, f->config, &sp, f->state);
    rf_skip_ctx_update_with_attrs(&visitor.skip_context, f->parse, &f->parse->crate->attrs);
    visitor.is_macro_def = f->is_macro_def;
    visitor.last_pos = rf_sp_start_pos(&sp);
    rf_visitor_skip_empty_lines(&visitor, rf_sp_end_pos(&sp));
    rf_visitor_format_separate_mod(&visitor, f->parse->crate, rf_sp_end_pos(&sp));
    rf_buf_push_char(&visitor.buffer, '\n');
    format_lines(&visitor.buffer, visitor.skipped_range, f->config, f->state);
    if (visitor.macro_rewrite_failure) f->state->has_macro_format_failure = true;
    for (size_t i = 0; i < visitor.skipped_range->len; i++) {
        rf_push(&f->non_formatted_ranges, visitor.skipped_range->items[i].first);
        rf_push(&f->non_formatted_ranges, visitor.skipped_range->items[i].second);
    }
    f->text = rf_buf_view(&visitor.buffer);
    rf_visitor_drop(&visitor);
}

static const RustFormatFileOps FILE_OPS = {file_parse, file_skip, file_echo, file_rewrite};

static void format_file(RfFile *f) {
    switch (rust_format_run_file(&FILE_OPS, f)) {
    case RUST_FORMAT_PARSE_OK:
        f->ok = true;
        break;
    case RUST_FORMAT_PARSE_UNAVAILABLE:
        f->error = SV_LIT("the Rust parser is not available");
        break;
    case RUST_FORMAT_PARSE_INVALID:
        if (f->parse->diagnostics.len == 0) {
            f->error = SV_LIT("parse error");
        } else {
            f->error = rf_keep(f->parse->diagnostics.items[0].message);
            f->error_pos = f->parse->diagnostics.items[0].span.lo;
        }
        break;
    }
}

static RfFile *new_file(StrView source, const RfConfig *config, bool is_macro_def, RfFormatState *state) {
    RfFile *f = RF_NEW(RfFile);
    f->source = source;
    f->config = config;
    f->is_macro_def = is_macro_def;
    f->state = state;
    return f;
}

static void free_file_parse(RfFile *f) {
    if (f->parse) rust_parse_free(f->parse);
    f->parse = NULL;
}

RfOptFormattedSnippet rf_format_snippet(StrView snippet, const RfConfig *config_in, bool is_macro_def,
                                        RfFormatState *outer) {
    RfOptFormattedSnippet none;
    memset(&none, 0, sizeof none);

    RfConfig *config = RF_NEW(RfConfig);
    *config = *config_in;
    if (is_macro_def) config->error_on_unformatted_ = true;
    RfFormatState *state = RF_NEW(RfFormatState);
    state->work = outer->work;
    state->work_budget = outer->work_budget;
    state->depth = outer->depth;
    state->max_depth = outer->max_depth;
    RfFile *f = new_file(snippet, config, is_macro_def, state);

    RfCatch c;
    rf_catch_enter(&c);
    if (setjmp(c.jb)) {
        // catch_unwind: a panic while formatting the snippet discards it -- but
        // the depth cap and the work budget must still stop the outer format.
        outer->work = state->work;
        free_file_parse(f);
        if (strcmp(rf_panic_message(), RF_PANIC_WORK_BUDGET) == 0) rf_repanic();
        return none;
    }
    format_file(f);
    rf_catch_leave(&c);

    outer->work = state->work;
    bool reject = rust_format_reject_snippet(f->ok, f->text.len == 0, snippet.len == 0, is_macro_def,
                                             state->has_macro_format_failure, state->has_unformatted_code);
    free_file_parse(f);
    if (reject) return none;
    RfOptFormattedSnippet fs;
    fs.has = true;
    fs.v.snippet = f->text;
    fs.v.non_formatted_ranges = f->non_formatted_ranges;
    return fs;
}

RfOptFormattedSnippet rf_format_code_block(StrView code_snippet, const RfConfig *config, bool is_macro_def,
                                           RfFormatState *state) {
    RfOptFormattedSnippet none;
    memset(&none, 0, sizeof none);
    StrView indent = rf_indent_to_string(rf_indent_from_width(config, rf_config_tab_spaces(config)), config);
    bool modern = rf_config_style_edition(config) >= RF_STYLE_2024;
    RfBuf snippet = RF_BUF_INIT;
    check_comment_scan(rust_format_wrap_code_block(code_snippet, indent, modern, append_text, &snippet));

    RfOptFormattedSnippet formatted = rf_format_snippet(rf_buf_view(&snippet), config, is_macro_def, state);
    if (!formatted.has) return none;
    for (size_t i = 0; i < formatted.v.non_formatted_ranges.len; i++) formatted.v.non_formatted_ranges.items[i] -= 1;

    RfBuf result = RF_BUF_INIT;
    bool fits;
    check_comment_scan(rust_format_unwrap_code_block(formatted.v.snippet, indent, rf_config_tab_spaces(config),
                                                     rf_config_max_width(config), modern, append_text, &result,
                                                     &fits));
    if (!fits) return none;
    RfOptFormattedSnippet fs;
    fs.has = true;
    fs.v.snippet = rf_buf_view(&result);
    fs.v.non_formatted_ranges = formatted.v.non_formatted_ranges;
    return fs;
}

static void end_session(RfSession *session) {
    rf_session_end(session);
    free(session);
}

static int line_of(StrView text, uint32_t pos) { return (int)rust_format_line_of(text, pos); }

RustFormatResult rust_format(StrView src, const RustFormatOptions *opts_in) {
    const RustFormatOptions opts = opts_in ? *opts_in : RUST_FORMAT_OPTIONS_DEFAULT;
    RustFormatResult res;
    memset(&res, 0, sizeof res);
    res.text = str_from(src);

    // On the heap: it changes between the setjmp and a longjmp, and is read after.
    RfSession *session = xmalloc(sizeof *session);
    rf_session_begin(session);
    RfConfig *config = RF_NEW(RfConfig);
    *config = make_config(&opts);
    StrView normalized = normalize_source(src);
    RfFormatState *state = RF_NEW(RfFormatState);
    *state = (RfFormatState)RF_FORMAT_STATE_INIT;
    state->work_budget = rust_format_work_budget(normalized.len);
    RfFile *f = new_file(normalized, config, false, state);

    RfCatch c;
    rf_catch_enter(&c);
    if (setjmp(c.jb)) {
        res.error = str_printf("formatter: %s", rf_panic_message());
        uint32_t pos = rf_panic_pos();
        res.error_line = pos ? line_of(normalized, pos) : 0;
        free_file_parse(f);
        end_session(session);
        return res;
    }
    format_file(f);
    rf_catch_leave(&c);

    if (!f->ok) {
        res.error = str_from(f->error);
        res.error_line = f->error_pos ? line_of(normalized, f->error_pos) : 0;
        free_file_parse(f);
        end_session(session);
        return res;
    }
    if (!opts.no_check) {
        RfCheckFailure bad = rf_check_tokens(f->parse, f->text, rf_config_edition(config));
        if (bad.has) {
            res.error = str_printf("self-check: " RF_SV_FMT, RF_SV_ARG(bad.msg));
            res.error_line = line_of(normalized, bad.pos);
            free_file_parse(f);
            end_session(session);
            return res;
        }
    }
    res.ok = true;
    str_set(&res.text, f->text);
    free_file_parse(f);
    end_session(session);
    return res;
}

void rust_format_result_free(RustFormatResult *r) {
    str_free(&r->text);
    str_free(&r->error);
}

// ---------------------------------------------------------------------------
// Edition detection (tools/ts_grammar_diff/rust_check.py's edition()).

static bool read_config_file(const char *path, bool binary, Str *text) {
    FILE *in = fopen(path, binary ? "rb" : "r");
    if (!in) return false;
    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, in)) > 0) str_append_n(text, buffer, n);
    fclose(in);
    return true;
}

static bool config_path_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/// `path` made absolute against the current directory (a heap Str).
static Str absolute_path(StrView path) {
    if (path.len && path.ptr[0] == '/') return str_from(path);
    char *cwd = getcwd(NULL, 0);
    if (!cwd) return str_from(path);
    Str out = str_from_cstr(cwd);
    free(cwd);
    str_push(&out, '/');
    str_append(&out, path);
    return out;
}

int rust_format_edition_for(StrView path, StrView head) {
    Str absolute = absolute_path(path);
    int edition = rust_format_detect_edition(str_view(&absolute), head, read_config_file);
    str_free(&absolute);
    return edition;
}

RustFormatOptions rust_format_options_for(StrView path_in, StrView head, RustFormatOptions o) {
    if (path_in.len == 0) return o;
    Str path = absolute_path(path_in);
    StrView view = str_view(&path);
    RustFormatConfigValues values;
    values.width = o.width;
    values.indent = o.indent;
    values.edition = rust_format_detect_edition(view, head, read_config_file);
    rust_format_find_config(view, read_config_file, config_path_exists, &values);
    str_free(&path);
    o.width = values.width;
    o.indent = values.indent;
    o.edition = values.edition;
    return o;
}
