#ifndef MEP_FILE_DIALOG_H
#define MEP_FILE_DIALOG_H

// The platform's own "open file" dialog, called directly (NSOpenPanel on
// macOS, the common dialog on Windows) rather than through osascript or
// PowerShell (plans/DEPENDENCY_REMOVAL_PLAN.md). Linux and the web build
// have none mep can reach without a helper program; there
// mep.open_file_dialog uses mep's own directory picker instead.

#include <stdbool.h>

#include "base/str.h"

/** @brief Whether this platform has a native dialog file_dialog_open can show. */
bool file_dialog_available(void);
/**
 * @brief Shows a modal "open file" dialog starting in `start_dir` (empty for the platform's default).
 * True with the chosen file's absolute path in `*out`; false when the user cancelled (or there is no
 * dialog), leaving `*out` empty.
 */
bool file_dialog_open(StrView start_dir, Str *out);

#endif  // MEP_FILE_DIALOG_H
