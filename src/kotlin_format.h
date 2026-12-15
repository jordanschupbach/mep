#ifndef MEP_KOTLIN_FORMAT_H
#define MEP_KOTLIN_FORMAT_H

// Formatter entry point for Kotlin buffers and the language server.
// The current implementation returns the input unchanged.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KotlinFormatOptions {
    int width;
    int indent;
} KotlinFormatOptions;

typedef struct KotlinFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;
} KotlinFormatResult;

/** @brief Returns the formatted source and any error; free with kotlin_format_free. */
KotlinFormatResult kotlin_format(StrView source, const KotlinFormatOptions *options);
void kotlin_format_free(KotlinFormatResult *result);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace kotlinfmt {

struct Options {
    int width = 100;
    int indent = 4;
};

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;
};

inline Result Format(std::string_view source, const Options &options = {}) {
    const KotlinFormatOptions format_options{options.width, options.indent};
    struct OwnedResult {
        KotlinFormatResult value;
        ~OwnedResult() { kotlin_format_free(&value); }
    } result{kotlin_format(mepc::sv(source), &format_options)};
    return {result.value.ok, mepc::to_std(result.value.text), mepc::to_std(result.value.error), result.value.error_line};
}

}  // namespace kotlinfmt
#endif

#endif
