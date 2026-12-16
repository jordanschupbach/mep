#ifndef MEP_INDEXED_LSP_TEXT_H
#define MEP_INDEXED_LSP_TEXT_H
#include "indexed_lsp.h"

#include "base/arena_array.h"
StrView indexed_keep(Arena *arena, StrView value);
StrView indexed_take(Arena *arena, Str *value);
StrView indexed_join(Arena *arena, const StrView *parts, size_t count);
#define indexed_concat(arena, ...)                                                                                     \
    indexed_join((arena), (const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))
StrView indexed_lower(Arena *arena, StrView text);
StrView indexed_collapse(Arena *arena, StrView text);
IndexedStrings indexed_lines(Arena *arena, StrView source);
Str indexed_format_diagnostic(const char *file, IndexedDiagnostic d);
bool indexed_diagnostic_fails(IndexedDiagnostic d);
IndexedEdits indexed_format_edits(Arena *a, StrView source, StrView path, int indent, int first, int last, Str *error);
#ifndef _WIN32
int indexed_redirect(const char *dir, char *const argv[], Str *result, int input, int errors);
int indexed_capture(const char *dir, char *const argv[], Str *result);
#endif
#endif
