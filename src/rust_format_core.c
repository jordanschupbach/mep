#include "rust_format_core.h"

#include "rust_format_comment_scan.h"
#include <stdlib.h>

size_t rust_format_normalize_source(char* source, size_t length) {
    size_t start = 0;
    if (sv_starts_with(sv_make(source, length), SV_LIT("\xef\xbb\xbf"))) start = 3;
    size_t written = 0;
    for (size_t i = start; i < length; ++i) {
        if (source[i] == '\r' && i + 1 < length && source[i + 1] == '\n') continue;
        source[written++] = source[i];
    }
    return written;
}

uint8_t rust_format_finish_lines(StrView text, bool error_on_unformatted,
                                 RustFormatSkippedLine skipped, const void* context,
                                 RustFormatLineResult* result) {
    RustFormatCommentScan scan = {0};
    scan.input = text;
    size_t line = 1;
    size_t newlines = 0;
    bool last_space = false;
    bool contains_string = false;
    bool unformatted = false;
    RustFormatScannedChar c;
    uint8_t status;
    while ((status = rust_format_comment_next(&scan, &c)) == RUST_SCAN_CHAR) {
        if (c.codepoint == '\r') continue;
        if (c.codepoint == '\n') {
            bool report = error_on_unformatted || (!contains_string && !rust_format_class_is_comment(c.kind));
            if (last_space && report && !skipped(context, line)) unformatted = true;
            ++line;
            ++newlines;
            last_space = false;
            contains_string = false;
        } else {
            newlines = 0;
            last_space = rust_format_unicode_whitespace(c.codepoint);
            contains_string |= c.kind == RUST_CODE_STRING || c.kind == RUST_CODE_STRING_START;
        }
    }
    *result = (RustFormatLineResult){newlines > 1 ? text.len - newlines + 1 : text.len, unformatted};
    return status;
}

uint32_t rust_format_line_of(StrView source, uint32_t pos) {
    uint32_t line = 1;
    for (size_t i = 0; i < pos && i < source.len; ++i) {
        if (source.ptr[i] == '\n') ++line;
    }
    return line;
}


RustFormatParseStatus rust_format_run_file(const RustFormatFileOps* ops, void* context) {
    RustFormatParseStatus status = ops->parse(context);
    if (status != RUST_FORMAT_PARSE_OK) return status;
    if (ops->skip(context)) {
        ops->echo(context);
    } else {
        ops->rewrite(context);
    }
    return RUST_FORMAT_PARSE_OK;
}

bool rust_format_reject_snippet(bool ok, bool empty_output, bool empty_input, bool macro_definition,
                                bool macro_failure, bool unformatted) {
    return !ok || macro_failure || (empty_output && !empty_input) || (macro_definition && unformatted);
}

uint64_t rust_format_work_budget(size_t source_length) {
    return 400 * (uint64_t)source_length + 2000000;
}

#define MAIN_PREFIX SV_LIT("fn main() {\n")

static bool indent_next(uint8_t kind, bool modern) {
    if (kind == RUST_CODE_STRING || kind == RUST_CODE_STRING_START) return false;
    return !modern || (kind != RUST_COMMENT_STRING && kind != RUST_COMMENT_STRING_START);
}

uint8_t rust_format_wrap_code_block(StrView source, StrView indent, bool modern,
                                    RustFormatTextSink emit, void* context) {
    emit(context, MAIN_PREFIX);
    RustFormatCommentScan scan = {.input = source};
    bool need_indent = true;
    StrView line;
    uint8_t kind, status;
    while ((status = rust_format_comment_line(&scan, &line, &kind)) == RUST_SCAN_CHAR) {
        if (need_indent) emit(context, indent);
        emit(context, line);
        emit(context, SV_LIT("\n"));
        need_indent = indent_next(kind, modern);
    }
    if (status == RUST_SCAN_DONE) emit(context, SV_LIT("}"));
    return status;
}

uint8_t rust_format_unwrap_code_block(StrView source, StrView indent, size_t tab_spaces,
                                      size_t max_width, bool modern, RustFormatTextSink emit,
                                      void* context, bool* fits) {
    size_t end = sv_rfind_char(source, '}');
    if (end == SV_NPOS) end = source.len;
    size_t start = MAIN_PREFIX.len < end ? MAIN_PREFIX.len : end;
    RustFormatCommentScan scan = {.input = sv_sub(source, start, end - start)};
    bool first = true;
    bool indented = true;
    *fits = true;
    StrView line;
    uint8_t kind, status;
    while ((status = rust_format_comment_line(&scan, &line, &kind)) == RUST_SCAN_CHAR) {
        if (indented && line.len > max_width) *fits = false;
        if (!*fits) continue;
        if (!first) emit(context, SV_LIT("\n"));
        first = false;
        if (indented && line.len > indent.len && sv_starts_with(line, indent))
            line = sv_sub(line, tab_spaces, line.len);
        emit(context, line);
        indented = indent_next(kind, modern);
    }
    return status;
}

static StrView skip_config_space(StrView text) {
    size_t index = 0;
    while (index < text.len) {
        char c = text.ptr[index];
        if (c != ' ' && (c < '\t' || c > '\r')) break;
        ++index;
    }
    return sv_sub(text, index, text.len);
}

static bool consume_config(StrView* text, StrView prefix) {
    if (!sv_starts_with(*text, prefix)) return false;
    *text = sv_sub(*text, prefix.len, text->len);
    return true;
}

static int edition_digits(StrView text) {
    if (text.len < 4) return -1;
    int year = 0;
    for (size_t i = 0; i < 4; ++i) {
        if (text.ptr[i] < '0' || text.ptr[i] > '9') return -1;
        year = 10 * year + text.ptr[i] - '0';
    }
    return year;
}

static bool next_config_line(StrView* text) {
    size_t newline = sv_find_char(*text, '\n', 0);
    if (newline == SV_NPOS) return false;
    *text = sv_sub(*text, newline + 1, text->len);
    return true;
}

static int compile_flags_edition(StrView text) {
    size_t end = 0;
    while (end < text.len && text.ptr[end] != '\r' && text.ptr[end] != '\n') ++end;
    const StrView flag = SV_LIT("--edition");
    int year = -1;
    for (size_t i = 0; i + flag.len + 5 <= end; ++i) {
        StrView suffix = sv_sub(text, i, end - i);
        if (!consume_config(&suffix, flag) || (suffix.ptr[0] != '=' && suffix.ptr[0] != ' ')) continue;
        int candidate = edition_digits(sv_sub(suffix, 1, suffix.len));
        if (candidate >= 0) year = candidate;
    }
    return year;
}

static int header_edition(StrView source) {
    source = sv_sub(source, 0, 4000);
    do {
        StrView rest = skip_config_space(source);
        if (!consume_config(&rest, SV_LIT("//@"))) continue;
        rest = skip_config_space(rest);
        int year = -1;
        if (consume_config(&rest, SV_LIT("edition:"))) {
            year = edition_digits(skip_config_space(rest));
        } else if (consume_config(&rest, SV_LIT("compile-flags:"))) {
            year = compile_flags_edition(rest);
        }
        if (year >= 0) return year;
    } while (next_config_line(&source));
    return -1;
}

static bool consume_config_token(StrView* text, StrView prefix) {
    *text = skip_config_space(*text);
    return consume_config(text, prefix);
}

static bool workspace_reference(StrView text) {
    if (!consume_config_token(&text, SV_LIT("."))) {
        if (!consume_config_token(&text, SV_LIT("=")) || !consume_config_token(&text, SV_LIT("{"))) return false;
    }
    return consume_config_token(&text, SV_LIT("workspace")) && consume_config_token(&text, SV_LIT("=")) &&
           consume_config_token(&text, SV_LIT("true"));
}

static int manifest_edition(StrView manifest, bool* workspace) {
    if (*workspace) {
        StrView section = SV_LIT("[workspace.package]");
        size_t start = sv_find(manifest, section, 0);
        if (start == SV_NPOS) return -1;
        manifest = sv_sub(manifest, start + section.len, manifest.len);
    }
    bool inherits = false;
    StrView line = manifest;
    do {
        StrView rest = skip_config_space(line);
        if (!consume_config(&rest, SV_LIT("edition"))) continue;
        StrView value = rest;
        if (consume_config_token(&value, SV_LIT("=")) && consume_config_token(&value, SV_LIT("\""))) {
            int year = edition_digits(value);
            if (year >= 0 && value.len > 4 && value.ptr[4] == '"') return year;
        }
        inherits |= !*workspace && workspace_reference(rest);
    } while (next_config_line(&line));
    if (*workspace) return -1;
    if (inherits) {
        *workspace = true;
    } else if (sv_find(manifest, SV_LIT("[package]"), 0) != SV_NPOS) {
        return 2015;
    }
    return -1;
}


static bool config_padding(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

static void config_line(char* line, size_t length, RustFormatConfigValues* values) {
    StrView text = sv_make(line, length);
    size_t comment = sv_find_char(text, '#', 0);
    if (comment != SV_NPOS) text.len = comment;
    size_t equal = sv_find_char(text, '=', 0);
    if (equal == SV_NPOS) return;

    size_t start = 0;
    while (start < equal && config_padding(line[start])) ++start;
    size_t end = equal;
    while (end > start && config_padding(line[end - 1])) --end;
    StrView key = sv_sub(text, start, end - start);
    size_t value = equal + 1;
    while (value < text.len && config_padding(line[value])) ++value;
    if (value < text.len && line[value] == '"') {
        size_t quote = sv_find_char(text, '"', ++value);
        if (quote != SV_NPOS) text.len = quote;
    }
    line[text.len] = '\0';
    int n = atoi(line + value);
    if (sv_eq(key, SV_LIT("max_width")) && n >= 20 && n <= 1000) values->width = n;
    if (sv_eq(key, SV_LIT("tab_spaces")) && n > 0 && n <= 16) values->indent = n;
    if (sv_eq(key, SV_LIT("edition")) && (n == 2015 || n == 2018 || n == 2021 || n == 2024))
        values->edition = n;
}


static StrView parent_directory(StrView path) {
    size_t slash = sv_rfind_char(path, '/');
    if (slash == SV_NPOS) return SV_LIT(".");
    return sv_sub(path, 0, slash == 0 ? 1 : slash);
}

static bool last_directory(StrView directory) {
    return directory.len == 0 || sv_eq(directory, SV_LIT("/")) || sv_eq(directory, SV_LIT("."));
}

static const char* lookup_path(Str* buffer, StrView directory, StrView name) {
    str_truncate(buffer, 0);
    str_append(buffer, directory);
    str_append(buffer, name);
    return buffer->ptr;
}

int rust_format_detect_edition(StrView path, StrView head, RustFormatReadFile read_file) {
    int year = header_edition(head);
    if (year >= 0) return year;

    bool workspace = false;
    Str lookup = {0};
    Str text = {0};
    StrView directory = parent_directory(path);
    for (;;) {
        str_truncate(&text, 0);
        if (read_file(lookup_path(&lookup, directory, SV_LIT("/Cargo.toml")), true, &text)) {
            year = manifest_edition(str_view(&text), &workspace);
            if (year >= 0) break;
        }
        if (last_directory(directory)) break;
        directory = parent_directory(directory);
    }
    str_free(&text);
    str_free(&lookup);
    return year > 0 ? year : 2021;
}

static void apply_config(Str* text, RustFormatConfigValues* values) {
    size_t start = 0;
    while (start < text->len) {
        size_t end = sv_find_char(str_view(text), '\n', start);
        if (end == SV_NPOS) end = text->len;
        config_line(text->ptr + start, end - start, values);
        start = end + 1;
    }
}

void rust_format_find_config(StrView path, RustFormatReadFile read_file, RustFormatPathExists exists,
                             RustFormatConfigValues* values) {
    Str lookup = {0};
    Str text = {0};
    StrView directory = parent_directory(path);
    for (size_t depth = 0; depth < 64; ++depth) {
        if (read_file(lookup_path(&lookup, directory, SV_LIT("/rustfmt.toml")), false, &text) ||
            read_file(lookup_path(&lookup, directory, SV_LIT("/.rustfmt.toml")), false, &text)) {
            apply_config(&text, values);
            break;
        }
        if (exists(lookup_path(&lookup, directory, SV_LIT("/.git"))) || last_directory(directory)) break;
        directory = parent_directory(directory);
    }
    str_free(&text);
    str_free(&lookup);
}
