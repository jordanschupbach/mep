#ifndef MEP_A11Y_TEST_CONVERT_H
#define MEP_A11Y_TEST_CONVERT_H

#include "a11y_file.h"

#ifdef __cplusplus
extern "C" {
#endif

void a11y_test_export_text(MepmlConvertFormat format, const char *const *lines, size_t count, const char *dir, Str *out);
void a11y_test_import_text(MepmlConvertFormat format, StrView text, Str *out);
bool a11y_test_export_file(const char *const *lines, size_t count, const char *path, const char *dir, Str *error);
bool a11y_test_import_file(void *context, const char *path, const char *output_path, Str *text, Str *error);
void a11y_test_export_org_latex(StrView html, const char *dir, Str *out);

#ifdef __cplusplus
}
#endif

#endif
