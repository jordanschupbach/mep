#ifndef MEP_FILE_DIALOG_H
#define MEP_FILE_DIALOG_H

// The platform's own "open file" dialog, called directly (NSOpenPanel on
// macOS, the common dialog on Windows) rather than through osascript or
// PowerShell (plans/DEPENDENCY_REMOVAL_PLAN.md). Linux and the web build
// have none mep can reach without a helper program; there
// mep.open_file_dialog uses mep's own directory picker instead.

#include <stdbool.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Whether this platform has a native dialog file_dialog_open can show. */
bool file_dialog_available(void);
/**
 * @brief Shows a modal "open file" dialog starting in `start_dir` (empty for the platform's default).
 * True with the chosen file's absolute path in `*out`; false when the user cancelled (or there is no
 * dialog), leaving `*out` empty.
 */
bool file_dialog_open(StrView start_dir, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

#include "base/cxx_shim.h"

namespace mep::file_dialog {
inline bool Available() { return file_dialog_available(); }
inline std::string Open(const std::string &start_dir) {
    Str out = STR_INIT;
    file_dialog_open(mepc::sv(start_dir), &out);
    return mepc::take_std(out);
}
}  // namespace mep::file_dialog
#endif

#endif  // MEP_FILE_DIALOG_H
