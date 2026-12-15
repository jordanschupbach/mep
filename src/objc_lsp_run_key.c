#include "objc_lsp_cli.h"

#include "base/umap.h"

uint64_t objc_run_cache_key(StrView source) {
    return umap_hash_bytes(source.ptr, source.len);
}
