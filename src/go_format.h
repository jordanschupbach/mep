#ifndef MEP_GO_FORMAT_H
#define MEP_GO_FORMAT_H

// Go formatting for mep.format_go and the Go language server. Like gofmt
// reading stdin, it also formats declaration and statement fragments.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;
} GoFormatResult;

/** @brief Formats source into an initialized result. Failure returns the original text. */
void go_format(StrView source, GoFormatResult *result);
/** @brief Frees the result's strings and resets it. */
void go_format_result_free(GoFormatResult *result);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace gofmt {

struct Options {
    int width = 100;  // gofmt does not wrap at a configured width
    int indent = 4;   // gofmt indents with tabs
};

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;
};

inline Result Format(std::string_view source, const Options & = {}) {
    struct OwnedResult {
        GoFormatResult value{};
        ~OwnedResult() { go_format_result_free(&value); }
    } result;
    go_format(mepc::sv(source), &result.value);
    return {result.value.ok, mepc::to_std(result.value.text),
            mepc::to_std(result.value.error), result.value.error_line};
}

}  // namespace gofmt
#endif

#endif
