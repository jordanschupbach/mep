#ifndef RUST_FORMAT_CORE_H
#define RUST_FORMAT_CORE_H

#include "rust_format_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Normalizes the source in place and returns its new length. */
size_t rust_format_normalize_source(char* source, size_t length);

typedef bool (*RustFormatSkippedLine)(const void* context, size_t line);
typedef struct {
    size_t length;
    bool has_unformatted_code;
} RustFormatLineResult;
uint8_t rust_format_finish_lines(StrView text, bool error_on_unformatted,
                                 RustFormatSkippedLine skipped, const void* context,
                                 RustFormatLineResult* result);
uint32_t rust_format_line_of(StrView source, uint32_t pos);

uint8_t rust_format_wrap_code_block(StrView source, StrView indent, bool modern,
                                    RustFormatTextSink emit, void* context);
uint8_t rust_format_unwrap_code_block(StrView source, StrView indent, size_t tab_spaces,
                                      size_t max_width, bool modern, RustFormatTextSink emit,
                                      void* context, bool* fits);

typedef enum {
    RUST_FORMAT_PARSE_OK,
    RUST_FORMAT_PARSE_INVALID,
    RUST_FORMAT_PARSE_UNAVAILABLE
} RustFormatParseStatus;

typedef struct {
    RustFormatParseStatus (*parse)(void* context);
    bool (*skip)(void* context);
    void (*echo)(void* context);
    void (*rewrite)(void* context);
} RustFormatFileOps;
RustFormatParseStatus rust_format_run_file(const RustFormatFileOps* ops, void* context);
bool rust_format_reject_snippet(bool ok, bool empty_output, bool empty_input, bool macro_definition,
                                bool macro_failure, bool unformatted);
uint64_t rust_format_work_budget(size_t source_length);

typedef struct { int width, indent, edition; } RustFormatConfigValues;

typedef bool (*RustFormatReadFile)(const char* path, bool binary, Str* text);
typedef bool (*RustFormatPathExists)(const char* path);
int rust_format_detect_edition(StrView path, StrView head, RustFormatReadFile read_file);
void rust_format_find_config(StrView path, RustFormatReadFile read_file, RustFormatPathExists exists,
                             RustFormatConfigValues* values);

#ifdef __cplusplus
}
#endif

#endif
