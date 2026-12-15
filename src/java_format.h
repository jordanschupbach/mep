#ifndef MEP_JAVA_FORMAT_H
#define MEP_JAVA_FORMAT_H

// Formatter entry point for Java buffers and the language server.
// The current implementation returns the input unchanged.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JavaFormatOptions {
    int width;
    int indent;
} JavaFormatOptions;

typedef struct JavaFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;
} JavaFormatResult;

/** @brief Returns the formatted source and any error; free with java_format_free. */
JavaFormatResult java_format(StrView source, const JavaFormatOptions *options);
void java_format_free(JavaFormatResult *result);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace javafmt {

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
    const JavaFormatOptions format_options{options.width, options.indent};
    struct OwnedResult {
        JavaFormatResult value;
        ~OwnedResult() { java_format_free(&value); }
    } result{java_format(mepc::sv(source), &format_options)};
    return {result.value.ok, mepc::to_std(result.value.text), mepc::to_std(result.value.error), result.value.error_line};
}

}  // namespace javafmt
#endif

#endif
