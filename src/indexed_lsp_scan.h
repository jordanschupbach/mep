#ifndef MEP_INDEXED_LSP_SCAN_H
#define MEP_INDEXED_LSP_SCAN_H
#include "indexed_lsp.h"

typedef struct {
    size_t remaining;
    int64_t deadline;
} IndexedScan;
IndexedScan indexed_scan_start(void);
void indexed_scan_dir(IndexedScan *scan, StrView dir, StrList *files);
Str indexed_absolute(StrView path);
Str indexed_real(const char *path);
StrList indexed_sources(const StrList *roots, const char *env);
#endif
