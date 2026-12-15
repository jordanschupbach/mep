#ifndef MEP_FORTRAN_LSP_TEST_SUPPORT_H
#define MEP_FORTRAN_LSP_TEST_SUPPORT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const char *const fortran_test_sample;
extern int fortran_test_checks;
void fortran_test_check(bool ok, const char *expr, const char *file, int line);
void fortran_test_reader_and_lints(void);
void fortran_test_format_and_module_scan(void);
void fortran_test_editor_queries(void);
void fortran_test_search_path(void);
void fortran_test_large_module(void);

#ifdef __cplusplus
}
#endif

#define CHECK(c) fortran_test_check((c), #c, __FILE__, __LINE__)

#endif
