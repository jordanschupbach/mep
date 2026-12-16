#ifndef MEP_LISP_LSP_LIBRARY_ASD_H
#define MEP_LISP_LSP_LIBRARY_ASD_H

#include "base/array.h"
#include "base/str.h"

typedef struct LispAsdSystem {
    Str name;
    StrList files;
    StrList depends_on;
} LispAsdSystem;

typedef ARRAY(LispAsdSystem) LispAsdSystems;

LispAsdSystems lisp_lib_parse_asd(const StrView *lines, size_t count, StrView asd_path);
void lisp_lib_asd_free(LispAsdSystems *systems);

#endif
