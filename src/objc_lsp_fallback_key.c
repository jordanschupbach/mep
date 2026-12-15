#include "objc_lsp_cli.h"

uint64_t objc_run_cache_key(StrView source) {
    // Microsoft STL hashes string_view bytes with word-sized FNV-1a.
#if SIZE_MAX == UINT32_MAX
    uint32_t hash = UINT32_C(2166136261);
    const uint32_t prime = UINT32_C(16777619);
#else
    uint64_t hash = UINT64_C(14695981039346656037);
    const uint64_t prime = UINT64_C(1099511628211);
#endif
    for (size_t i = 0; i < source.len; ++i) {
        hash ^= (unsigned char)source.ptr[i];
        hash *= prime;
    }
    return hash;
}
