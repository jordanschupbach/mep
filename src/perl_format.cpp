// Compatibility wrappers for C++ callers of the Perl formatter.
#include "perl_format.h"

#include <memory>

#include "base/cxx_shim.h"

namespace perlfmt {

Result Format(std::string_view source, const Options &options) {
    PerlFormatResult result{};
    const std::unique_ptr<PerlFormatResult, decltype(&perl_format_result_free)> owner(&result, perl_format_result_free);
    perl_format(mepc::sv(source), &options, &result);
    return {result.ok, mepc::take_std(result.text), mepc::take_std(result.error), result.error_line};
}

int DetectIndent(std::string_view source) { return perl_detect_indent(mepc::sv(source)); }

}  // namespace perlfmt
