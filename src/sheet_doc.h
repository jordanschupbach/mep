#ifndef MEP_SHEET_DOC_H
#define MEP_SHEET_DOC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "zip_archive.h"

// Deliberately raylib-free (same reasoning as office_doc.h/pdf_doc.h): the
// spreadsheet model, formula engine, and file parsing are pure CPU-side
// data structures, usable/testable without a GL context. The UI
// (src/pure_c/ui_pane_sheet.c) is the only place that turns a Sheet's
// cells into a rendered grid.
//
// A hand-rolled, intentionally partial spreadsheet model for .xlsx/.ods/
// .csv -- not a general-purpose spreadsheet library. No array formulas,
// named ranges, pivot tables/charts, conditional formatting, cell
// formatting/styles beyond plain numeric display, merged cells, frozen
// panes, iterative circular-calculation modes, volatile functions,
// external-workbook references, dates/date arithmetic, or adding/
// removing sheets/rows/columns. Legacy binary .xls is out of scope
// entirely. See NVIM_PARITY_PLAN.md's spreadsheet-pane phase for the
// full exclusion list and rationale.
//
// The editor holds a Workbook by value, copies it for undo, and reads it
// every frame. Fields are Str / StrList / {items,len,cap} arrays / C enums.



typedef enum SheetCellKind {
    SHEET_CELL_EMPTY,
    SHEET_CELL_NUMBER,
    SHEET_CELL_TEXT,
    SHEET_CELL_BOOL,
    SHEET_CELL_FORMULA,
    SHEET_CELL_ERROR,
} SheetCellKind;

typedef enum SheetErrorCode {
    SHEET_ERR_NONE,
    SHEET_ERR_DIV_ZERO,
    SHEET_ERR_REF,
    SHEET_ERR_NAME,
    SHEET_ERR_VALUE,
    SHEET_ERR_NA,
    SHEET_ERR_CIRCULAR,
    SHEET_ERR_NUM,
} SheetErrorCode;

// A formula's (or a literal's) resolved value -- what a cell actually
// displays/participates in arithmetic as, independent of the raw text
// that produced it.
typedef struct SheetValue {
    SheetCellKind kind;
    double number;
    Str text;
    bool boolean;
    SheetErrorCode error;
} SheetValue;

/** @brief An Empty value. */
void sheet_value_init(SheetValue *v);
void sheet_value_free(SheetValue *v);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void sheet_value_copy(SheetValue *dst, const SheetValue *src);

// A parsed formula, shared (reference-counted) between the copies of a
// Cell that undo snapshots make: it is immutable after parsing, so
// sharing it across a snapshot copy is safe and cheap (no deep copy).
typedef struct SheetFormula SheetFormula;

typedef struct Cell {
    // Exactly what the user typed or the file stored: "42", "hello",
    // "=SUM(A1:A10)". The single source of truth -- `kind`/`ast`/`cached`
    // below are all derived from this and never edited independently of
    // it (see sheet_set_cell_raw).
    Str raw;
    SheetCellKind kind;  // parsed from `raw` (Formula if raw[0] == '=')
    SheetValue cached;  // last-evaluated result; only meaningful if computed_generation is current
    // Only set if kind == Formula.
    SheetFormula *ast;
    // Freshness stamp against Workbook::recalc_generation -- see
    // sheet_evaluate_cell's own comment for the memoization/invalidation model.
    int computed_generation;
    // Cycle-detection flag, set/cleared during sheet_evaluate_cell(); a
    // reference to a cell already `evaluating` resolves to
    // SheetError::Circular instead of infinite-recursing.
    bool evaluating;
} Cell;

typedef struct Sheet Sheet;
typedef struct SheetList {
    Sheet *items;
    size_t len, cap;
} SheetList;

struct Sheet {
    Str name;

    // High-water marks for rendering/navigation bounds (scrollbar extent,
    // gg/G-equivalent grid-corner jumps) -- NOT a dense allocation size.
    // Updated ONLY when a cell is given real content (on file parse, or
    // on sheet_set_cell_raw), never as a side effect of a formula/range
    // evaluation merely reading a cell (a SUM(A1:A1048576) must not
    // inflate max_row to over a million). Only ever grow, never shrink on
    // a cell being cleared -- matches Excel/Calc's own "used range"
    // behavior.
    int max_row, max_col;

    // Sparse: key packs (row,col), see sheet_doc.c; values are Cells. A
    // Cell pointer is valid until the next cell is created in this sheet.
    IntMap cells;

};

typedef struct Workbook {
    SheetList sheets;
    Str source_format;  // "xlsx" | "ods" | "csv"
    // A CSV's own line ending, so `:w` after editing one cell does not
    // also rewrite every line of an LF file as CRLF. Set by
    // sheet_load_csv from the file's first newline. "\r\n" by default.
    Str csv_eol;
    // Bumped once per edit commit (any cell's raw changing) -- see
    // sheet_evaluate_cell's own comment for how this drives cache
    // invalidation without a dependency graph.
    int recalc_generation;

    // xlsx-only: sheets[i]'s zip entry path ("xl/worksheets/sheet1.xml"),
    // parallel to `sheets`, populated by sheet_load_xlsx and consumed
    // by sheet_save_xlsx to know which zip entry to rewrite for each
    // sheet -- v1 never adds/removes sheets, so this 1:1 parallel index
    // relationship is preserved for the Workbook's whole lifetime. Empty
    // for ods/csv workbooks (ODS keeps every sheet in one content.xml;
    // CSV is always single-sheet with no container to speak of).
    StrList xlsx_sheet_paths;

} Workbook;

/** @brief An empty workbook (no sheets, csv_eol "\r\n"). */
void sheet_workbook_init(Workbook *wb);
void sheet_workbook_free(Workbook *wb);
/** @brief Replaces `dst`'s contents (dst already initialised) with a deep copy of `src`; formulas are shared. */
void sheet_workbook_assign(Workbook *dst, const Workbook *src);
/** @brief Removes every sheet (nothing else changes). */
void sheet_workbook_clear_sheets(Workbook *wb);
/** @brief Appends an empty sheet called `name`; returns it (valid until the next append). */
Sheet *sheet_workbook_add_sheet(Workbook *wb, StrView name);

// Read-only lookup -- NULL if the cell has never been given content.
// Deliberately does NOT insert on a miss -- range-consuming formula
// functions (SUM/VLOOKUP/etc.) rely on this to stay sparse even when
// iterating a million-row range; see sheet_evaluate_cell's own comment.
/**
 * @brief Looks up a cell without creating one, so sparse iteration never inflates the map.
 * @param sh The sheet.
 * @param row Zero-based row index to look up.
 * @param col Zero-based column index to look up.
 * @return Pointer to the existing Cell, or NULL if (row,col) has never been given content.
 */
const Cell *sheet_find_cell(const Sheet *sh, int row, int col);
// Inserts an empty Cell if absent (bumping max_row/max_col to cover
// it) and returns it -- the only way `cells` should ever grow. Used by
// sheet_set_cell_raw and by file loaders, never by formula evaluation.
/**
 * @brief Fetches the cell at (row,col), creating an empty one and growing max_row/max_col if needed.
 * @param sh The sheet.
 * @param row Zero-based row index to fetch or create.
 * @param col Zero-based column index to fetch or create.
 * @return The (possibly newly-inserted) Cell.
 */
Cell *sheet_get_or_create_cell(Sheet *sh, int row, int col);

// Sets `raw` on the cell at (sheet,row,col), reparsing it into
// kind/ast (a literal number/text/bool, or a Formula if raw starts with
// '='), and bumps wb->recalc_generation so every formula cell in the
// workbook recomputes on its next sheet_evaluate_cell call. The one
// mutation entry point every editor action and file-format loader goes
// through -- never poke a Cell's raw/kind/ast fields directly.
/**
 * @brief Sets a cell's raw text, reparsing it into kind/ast and bumping the workbook's recalc generation.
 * @param wb Workbook containing the target cell.
 * @param sheet Index of the sheet containing the target cell.
 * @param row Zero-based row index of the target cell.
 * @param col Zero-based column index of the target cell.
 * @param raw New raw text for the cell (a literal, or a formula if it starts with '=').
 */
void sheet_set_cell_raw(Workbook *wb, int sheet, int row, int col, StrView raw);

// The single mandatory evaluation choke point -- every reference of any
// kind (same-sheet CellRef, Range iteration, Sheet2!A1 cross-sheet refs,
// and lookups inside VLOOKUP/INDEX/MATCH) MUST route through this
// function and never read Cell::cached directly. An unqualified CellRef
// inside a formula resolves against *that formula's own sheet* -- the
// `sheet` parameter here, threaded through the evaluator recursively, not
// whatever sheet the top-level caller started from. This discipline is
// what makes cross-sheet cycle detection (A on Sheet1 -> B on Sheet2 ->
// A on Sheet1) correctly caught by the same per-cell `evaluating` flag as
// a same-sheet cycle, with no separate global dependency graph needed.
//
// Freshness uses Workbook::recalc_generation, not a dependency graph:
// returns cell.cached immediately if cell.computed_generation matches;
// otherwise recomputes (marking `evaluating` during the walk, so a
// circular reference resolves to SheetError::Circular instead of
// infinite recursion), stamps computed_generation, and returns the fresh
// value. This recomputes every cell actually touched by an edit, not
// just the edited cell, without maintaining a dependency graph -- a
// cell's cached value is only provably fresh relative to the whole
// workbook's last edit, not that specific cell's real dependencies,
// which is an accepted v1 simplification for realistic sheet sizes.
/**
 * @brief Returns a cell's current value, recomputing it from its formula AST if its cached result is stale.
 * @param wb Workbook containing the target cell.
 * @param sheet Index of the sheet containing the target cell.
 * @param row Zero-based row index of the target cell.
 * @param col Zero-based column index of the target cell.
 * @param out Receives (initialised here; the caller frees it) the cell's value: a literal's stored value, a
 * formula's (fresh or memoized) computed value, an Empty value for a never-touched cell, or a Circular error if
 * evaluation re-enters a cell already being evaluated.
 */
void sheet_evaluate_cell(Workbook *wb, int sheet, int row, int col, SheetValue *out);

// Formats a SheetValue for display (the grid renderer) and for CSV save
// (which has no separate "formula vs. value" representation) -- trimmed
// general-format numeric text (no trailing zeros), "TRUE"/"FALSE" for
// booleans, the raw text for Text, and a canonical "#DIV/0!"-style token
// for each SheetError.
/**
 * @brief Renders a SheetValue as display/CSV text (trimmed numbers, TRUE/FALSE, raw text, or a canonical error token).
 * @param v Value to format.
 * @return The formatted text (the caller frees it).
 */
Str sheet_format_value(const SheetValue *v);

/** @brief Reports whether a path's extension (case-insensitive) is "csv". */
bool sheet_is_csv_path(StrView path);
/** @brief Reports whether a path's extension (case-insensitive) is "xlsx". */
bool sheet_is_xlsx_path(StrView path);
/** @brief Reports whether a path's extension (case-insensitive) is "ods". */
bool sheet_is_ods_path(StrView path);

// ============================================================================
// File I/O -- one pair of functions per format. Load* is tolerant the
// same way office_load_docx is: a malformed row/cell is skipped, not
// fatal, and only a fully unreadable container/missing required part
// fails the whole load. Save* takes a non-const Workbook because it
// must call sheet_evaluate_cell to get each formula cell's current value
// to write out.
// ============================================================================

/**
 * @brief Parses CSV bytes into a single-sheet Workbook, one cell per comma/newline-delimited field.
 * @param bytes Pointer to the raw CSV file contents.
 * @param len Length in bytes of the buffer pointed to by bytes.
 * @param out Workbook to populate; replaced with a single "Sheet1".
 * @param error Unused (CSV parsing cannot structurally fail).
 * @return Always true.
 */
bool sheet_load_csv(const unsigned char *bytes, size_t len, Workbook *out, Str *error);
/**
 * @brief Serializes a workbook's first sheet to CSV text, evaluating formulas to their current values.
 * @param wb Workbook to save; its first sheet is written.
 * @param out Receives (replaced) the generated CSV text on success.
 * @param error Receives a message if the workbook has no sheets.
 * @return True on success, false if wb has no sheets.
 */
bool sheet_save_csv(Workbook *wb, Str *out, Str *error);

/**
 * @brief Quotes a field for CSV if it holds a comma, quote or newline, doubling any quotes inside.
 * @param s The field's text.
 * @return `s` unchanged when it needs no quoting, else its quoted form (the caller frees it).
 */
Str sheet_csv_escape_field(StrView s);

/**
 * @brief The text a cell is written to CSV as: a literal exactly as read, a formula as its result.
 * @param wb The workbook.
 * @param sheet Sheet index.
 * @param row Zero-based row.
 * @param col Zero-based column.
 * @return The unescaped field text ("" for an empty cell; the caller frees it).
 */
Str sheet_csv_cell_text(Workbook *wb, int sheet, int row, int col);

/**
 * @brief Loads an .xlsx workbook from an in-memory zip, parsing every worksheet part into `out`.
 * @param bytes Pointer to the raw .xlsx (zip) file contents.
 * @param len Length in bytes of the buffer pointed to by bytes.
 * @param out Workbook to populate, including xlsx_sheet_paths for later saving.
 * @param error Receives a message describing why loading failed.
 * @return True on success, false if the workbook part or sheet list can't be read.
 */
bool sheet_load_xlsx(const unsigned char *bytes, size_t len, Workbook *out, Str *error);
/**
 * @brief Saves a workbook back into an .xlsx zip, rewriting each worksheet part's <sheetData> in place.
 * @param wb Workbook to save; must have one xlsx_sheet_paths entry per sheet.
 * @param original_bytes The originally-loaded .xlsx bytes, used as the base to rewrite entries in.
 * @param original_len Length of original_bytes.
 * @param out Receives (replaced) the resulting .xlsx (zip) bytes on success.
 * @param error Receives a message describing why saving failed.
 * @return True on success, false on a sheet-count mismatch or missing/malformed worksheet part.
 */
bool sheet_save_xlsx(Workbook *wb, const unsigned char *original_bytes, size_t original_len, Str *out, Str *error);

/**
 * @brief Loads an .ods workbook from an in-memory zip, parsing every <table:table> in content.xml into `out`.
 * @param bytes Pointer to the raw .ods (zip) file contents.
 * @param len Length in bytes of the buffer pointed to by bytes.
 * @param out Workbook to populate.
 * @param error Receives a message describing why loading failed.
 * @return True on success, false if content.xml is missing, malformed, or has no tables.
 */
bool sheet_load_ods(const unsigned char *bytes, size_t len, Workbook *out, Str *error);
/**
 * @brief Saves a workbook back into an .ods zip, rewriting each <table:table>'s rows in content.xml.
 * @param wb Workbook to save.
 * @param original_bytes The originally-loaded .ods bytes, used as the base to rewrite content.xml in.
 * @param original_len Length of original_bytes.
 * @param out Receives (replaced) the resulting .ods (zip) bytes on success.
 * @param error Receives a message describing why saving failed.
 * @return True on success, false on a sheet-count mismatch or missing/malformed content.xml.
 */
bool sheet_save_ods(Workbook *wb, const unsigned char *original_bytes, size_t original_len, Str *out, Str *error);

// -- Internal to the sheet_* units (sheet_doc.c, sheet_xlsx.c, sheet_ods.c) --

/** @brief The parsed formula of a Formula cell (NULL otherwise). */
const struct FormulaAst *sheet_cell_formula(const Cell *cell);

#endif  // MEP_SHEET_DOC_H
