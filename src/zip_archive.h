#ifndef MEP_ZIP_ARCHIVE_H
#define MEP_ZIP_ARCHIVE_H

// mep's own in-house ZIP container reader/writer -- see
// MINIZ_REMOVAL_PLAN.md for the full writeup. Used by office_doc.cpp's
// ReadZipEntry/WriteZipReplacingEntry(ies) (shared in turn by
// office_odt.cpp, sheet_xlsx.cpp, sheet_ods.cpp -- every DOCX/ODT/XLSX/
// ODS format is a ZIP of XML parts) and by doc_export.cpp's ODT export
// path. DEFLATE itself lives in deflate.h -- this module is purely the
// ZIP container framing (local file headers, central directory, end-of-
// central-directory record) on top of it.
//
// BuildZipArchive was originally doc_export.cpp's own hand-written ZIP
// writer (moved here unchanged in behavior, just relocated so
// office_doc.cpp's writer can reuse it too) -- see its own comment for
// why it always writes real sizes/CRC in the local header instead of a
// trailing data descriptor: a real LibreOffice round-trip rejected the
// data-descriptor form.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZipEntry {
    Str name;
    Str data;
    bool store;  // force STORED (no compression) rather than DEFLATE
} ZipEntry;

/** @brief A list of entries (same layout as ARRAY(ZipEntry)); zip_entries_free frees names and data too. */
typedef struct ZipEntries {
    ZipEntry *items;
    size_t len, cap;
} ZipEntries;

void zip_entries_free(ZipEntries *l);
/** @brief Appends an entry (copying name and data). */
void zip_entries_push(ZipEntries *l, StrView name, StrView data, bool store);

// Appends a complete ZIP archive from `entries`, deflating each unless
// marked `store` or DEFLATE fails to shrink it (falls back to STORED).
void zip_build_archive(const ZipEntry *entries, size_t n, Str *out);

// Extracts one entry by exact name match. Returns false if the archive
// is malformed or the entry isn't found.
// `*out` is replaced once the entry is found and read (and may hold a
// partial result when its data then fails its size or CRC check).
bool zip_extract(const unsigned char *zip_bytes, size_t zip_len, const char *entry_name, Str *out);

// Lists every entry's name + decompressed content, in central-directory
// order -- the "read everything, splice in a replacement, rebuild via
// zip_build_archive" pattern office_doc.cpp's WriteZipReplacingEntry(ies) use.
// `*out` is cleared only once the central directory parses; on a later
// failure it holds the entries read so far, and `*error` says which failed.
bool zip_list_all(const unsigned char *zip_bytes, size_t zip_len, ZipEntries *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace zip {
struct EntryToWrite {
    std::string name;
    std::string data;
    bool store = false;
};
inline std::string BuildArchive(const std::vector<EntryToWrite> &entries) {
    ZipEntries l = {nullptr, 0, 0};
    for (const EntryToWrite &e : entries) zip_entries_push(&l, mepc::sv(e.name), mepc::sv(e.data), e.store);
    Str out = STR_INIT;
    zip_build_archive(l.items, l.len, &out);
    zip_entries_free(&l);
    return mepc::take_std(out);
}
inline bool Extract(const unsigned char *zip_bytes, size_t zip_len, const char *entry_name, std::string &out) {
    Str s = str_from(mepc::sv(out));  // left as it was unless the C writes it
    const bool ok = zip_extract(zip_bytes, zip_len, entry_name, &s);
    out = mepc::take_std(s);
    return ok;
}
inline bool ListAll(const unsigned char *zip_bytes, size_t zip_len, std::vector<EntryToWrite> &out, std::string &error) {
    ZipEntries l = {nullptr, 0, 0};
    for (const EntryToWrite &e : out) zip_entries_push(&l, mepc::sv(e.name), mepc::sv(e.data), e.store);
    Str err = str_from(mepc::sv(error));
    const bool ok = zip_list_all(zip_bytes, zip_len, &l, &err);
    out.clear();
    for (size_t i = 0; i < l.len; i++)
        out.push_back(EntryToWrite{mepc::to_std(l.items[i].name), mepc::to_std(l.items[i].data), l.items[i].store});
    zip_entries_free(&l);
    error = mepc::take_std(err);
    return ok;
}
}  // namespace zip
#endif

#endif  // MEP_ZIP_ARCHIVE_H
