#include "c_format.h"
#include "base/cxx_shim.h"

#include <stdexcept>

namespace cfmt {

Result Format(std::string_view src, const Options &opts) {
    CFmtResult result;
    if (!cfmt_format(mepc::sv(src), &opts, &result)) {
        throw std::out_of_range("formatter raw token begins past source");
    }
    return {result.ok, mepc::take_std(result.text), mepc::take_std(result.error), result.error_line};
}

}  // namespace cfmt
