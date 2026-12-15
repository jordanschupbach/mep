// C++ compatibility wrapper for the native Zig formatter.
#include "zig_format.h"
#include "zig_format_driver.h"

namespace zigfmt {

static_assert(static_cast<int>(Mode::auto_) == ZIG_FORMAT_AUTO);
static_assert(static_cast<int>(Mode::zig) == ZIG_FORMAT_ZIG);
static_assert(static_cast<int>(Mode::zon) == ZIG_FORMAT_ZON);

Result Format(std::string_view src, const Options &opts) {
    struct ResultStorage {
        ZigFormatResult result;
        ~ResultStorage() { zig_format_result_free(&result); }
    } storage{zig_format_source(sv_make(src.data(), src.size()), static_cast<ZigFormatMode>(opts.mode))};
    const auto &result = storage.result;
    return {result.ok, std::string(str_cstr(&result.text), result.text.len),
            std::string(str_cstr(&result.error), result.error.len), result.error_line};
}

}  // namespace zigfmt
