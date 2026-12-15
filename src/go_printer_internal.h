#ifndef MEP_GO_PRINTER_INTERNAL_H
#define MEP_GO_PRINTER_INTERNAL_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool go_is_build_line(StrView line);
bool go_is_plus_build_line(StrView line);
/** @brief Moves and synchronizes the build-tag lines in tabwriter input. */
void go_fix_build_lines(Str *output, const int *go_build, size_t go_count,
                        const int *plus_build, size_t plus_count);

#ifdef __cplusplus
}

// --- C++ shim
#include <string_view>

#include "base/cxx_shim.h"

namespace goprint {

inline bool IsGoBuild(std::string_view line) { return go_is_build_line(mepc::sv(line)); }
inline bool IsPlusBuild(std::string_view line) { return go_is_plus_build_line(mepc::sv(line)); }

}  // namespace goprint
#endif

#endif
