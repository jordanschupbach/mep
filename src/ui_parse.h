#ifndef MEP_UI_PARSE_H
#define MEP_UI_PARSE_H

// Checked number parses for the driver's prompt callbacks. Each accepts
// exactly what the std::stof / std::stoi / std::stol it replaces accepted
// (leading whitespace, a numeric prefix, anything after it ignored) and
// fails exactly where that one threw (no digits, or out of range), so a
// callback that used to `catch (...)` now tests the result instead.

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief strtof with std::stof's failure cases; `*out` is untouched on failure. */
bool ui_parse_float(const char *s, float *out);
/** @brief strtol (base 10) with std::stoi's failure cases, including values outside int. */
bool ui_parse_int(const char *s, int *out);
/** @brief strtol (base 10) with std::stol's failure cases. */
bool ui_parse_long(const char *s, long *out);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_PARSE_H
