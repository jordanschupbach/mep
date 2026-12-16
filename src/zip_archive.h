#ifndef MEP_ZIP_ARCHIVE_H
#define MEP_ZIP_ARCHIVE_H

// mep's own in-house ZIP container reader/writer -- see
// MINIZ_REMOVAL_PLAN.md for the full writeup. Used by office_doc.c's
// office_read_zip_entry/office_write_zip_replacing_entry(ies) (shared in turn by
// office_odt.c, sheet_xlsx.c, sheet_ods.c -- every DOCX/ODT/XLSX/
// ODS format is a ZIP of XML parts) and by doc_export.c's ODT export
// path. DEFLATE itself lives in deflate.h -- this module is purely the
// ZIP container framing (local file headers, central directory, end-of-
// central-directory record) on top of it.
//
// BuildZipArchive was originally doc_export.cpp's own hand-written ZIP
// writer (moved here unchanged in behavior, just relocated so
// office_doc.c's writer can reuse it too) -- see its own comment for
// why it always writes real sizes/CRC in the local header instead of a
// trailing data descriptor: a real LibreOffice round-trip rejected the
// data-descriptor form.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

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
// zip_build_archive" pattern office_doc.c's office_write_zip_replacing_entry(ies) use.
// `*out` is cleared only once the central directory parses; on a later
// failure it holds the entries read so far, and `*error` says which failed.
bool zip_list_all(const unsigned char *zip_bytes, size_t zip_len, ZipEntries *out, Str *error);

#endif  // MEP_ZIP_ARCHIVE_H
