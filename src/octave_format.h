#ifndef MEP_OCTAVE_FORMAT_H
#define MEP_OCTAVE_FORMAT_H

// The formatter behind gf in an Octave buffer and textDocument/formatting.
// Its token layout follows MISS_HIT's mh_style --fix.

#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveFormatOptions {
    int width MEP_DEFAULT(100);  // Reserved. Layout leaves line wrapping alone.
    int indent MEP_DEFAULT(4);
    bool add_semicolons MEP_DEFAULT(false);
    bool converge MEP_DEFAULT(true);
} OctaveFormatOptions;

typedef struct OctaveFormatResult {
    bool ok;
    Str text, error;
    int error_line;  // 1-based, or 0 without a source line
} OctaveFormatResult;

void octave_format_options_init(OctaveFormatOptions *options);
/** Writes an owned result. On failure, text contains the original input. NULL options select defaults. */
void octave_format(StrView source, const OctaveFormatOptions *options, OctaveFormatResult *result);
void octave_format_result_free(OctaveFormatResult *result);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
// --- C++ shim
#include "base/cxx_shim.h"

#include <memory>

namespace octavefmt {

using Options = OctaveFormatOptions;

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;
};

inline Result Format(std::string_view src, const Options &opts = {}) {
    OctaveFormatResult result{};
    const std::unique_ptr<OctaveFormatResult, decltype(&octave_format_result_free)> owner(&result,
                                                                                        octave_format_result_free);
    octave_format(mepc::sv(src), &opts, &result);
    return {result.ok, mepc::take_std(result.text), mepc::take_std(result.error), result.error_line};
}

}  // namespace octavefmt
#endif

#endif
