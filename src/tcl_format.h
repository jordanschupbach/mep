#ifndef MEP_TCL_FORMAT_H
#define MEP_TCL_FORMAT_H

// mep's own Tcl formatter: the builtin behind `gf` in a Tcl buffer
// (mep.format_tcl), and textDocument/formatting in mep-tcl-lsp.
// A port of tclfmt (tclint 0.6.2, MIT), checked byte for byte against it
// with `just format-compare tcl`; see tcl_format.c and tcl_format_print.c.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TclFormatOptions {
#ifdef __cplusplus
    int width = 100, indent = 4;
    bool tabs = false;
    int max_blank_lines = 2;
    bool spaces_in_braces = false, indent_namespace_eval = true;
#else
    int width, indent;
    bool tabs;
    int max_blank_lines;
    bool spaces_in_braces, indent_namespace_eval;
#endif
} TclFormatOptions;

#define TCL_FORMAT_OPTIONS_INIT {100, 4, false, 2, false, true}

typedef struct TclFormatResult {
    Str text, error;
    int error_line;
    bool ok;
} TclFormatResult;

/* A null options pointer uses defaults. The caller frees the owned result. */
TclFormatResult tcl_format_source(StrView source, const TclFormatOptions *options);
void tcl_format_result_free(TclFormatResult *result);

#ifdef __cplusplus
}

// --- C++ shim ---
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace tclfmt {

using Options = TclFormatOptions;

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

/** @brief Formats Tcl source; on failure `ok` is false and `text` is the input unchanged. */
inline Result Format(std::string_view src, const Options &opts = {}) {
    struct OwnedResult {
        TclFormatResult value;
        ~OwnedResult() { tcl_format_result_free(&value); }
    } result{tcl_format_source(mepc::sv(src), &opts)};
    const auto &value = result.value;
    return {value.ok, mepc::to_std(value.text), mepc::to_std(value.error), value.error_line};
}

}  // namespace tclfmt

#endif  // __cplusplus
#endif  // MEP_TCL_FORMAT_H
