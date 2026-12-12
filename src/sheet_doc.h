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
// data structures, usable/testable without a GL context. main.cpp is the
// only place that turns a Sheet's cells into a rendered grid.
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
// One struct for both languages (C_MIGRATION_PLAN.md): the editor holds a
// Workbook by value, copies it for undo, and reads it every frame, so the
// C++ callers use these very structs rather than a converted copy. What
// differs per language is only how a field's type is *spelled*: C sees
// Str / StrList / an {items,len,cap} array / a C enum, C++ sees a type
// with the same layout and a std::string/std::vector-shaped interface
// (sheet_cxx:: below, MEP_SHEET_FIELD) and the old enum classes, so
// `wb.sheets[i].name`, `cell->raw` and `view.filters.push_back(f)` still
// read as they did. Structs C++ creates or copies on its own (Workbook,
// SheetView, SheetFilter) get C++ constructors/destructors declared under
// __cplusplus that call the C init/copy/free functions, so the C side
// owns every allocation either way.

#ifdef __cplusplus
#include <cstring>
#include <initializer_list>
#include <new>
#include <string>
#include <string_view>

enum class CellKind : int { Empty, Number, Text, Bool, Formula, Error };
enum class SheetError : int { None, DivZero, Ref, Name, Value, NA, Circular, Num };

namespace sheet_cxx {

// A C Str field (same layout: ptr, len, cap -- always malloc'd by the C
// side), read like a std::string. Never copied implicitly: two fields
// sharing one buffer would be freed twice.
struct StrField {
    char *ptr;
    size_t len;
    size_t cap;

    StrField() = default;
    StrField(const StrField &) = delete;
    StrField &operator=(const StrField &o) {
        if (this != &o) str_set(c(), sv_make(o.c_str(), o.len));
        return *this;
    }
    StrField &operator=(const char *s) {
        str_set(c(), sv_from_cstr(s));
        return *this;
    }
    StrField &operator=(const std::string &s) {
        str_set(c(), sv_make(s.data(), s.size()));
        return *this;
    }
    StrField &operator+=(const char *s) {
        str_append_cstr(c(), s);
        return *this;
    }
    StrField &operator+=(const std::string &s) {
        str_append(c(), sv_make(s.data(), s.size()));
        return *this;
    }
    const char *c_str() const { return ptr ? ptr : ""; }
    const char *data() const { return c_str(); }
    size_t size() const { return len; }
    size_t length() const { return len; }
    bool empty() const { return len == 0; }
    char operator[](size_t i) const { return ptr[i]; }
    std::string str() const { return std::string(c_str(), len); }
    std::string_view view() const { return std::string_view(c_str(), len); }
    operator std::string() const { return str(); }
    Str *c() { return reinterpret_cast<Str *>(this); }
    const Str *c() const { return reinterpret_cast<const Str *>(this); }
};
inline bool operator==(const StrField &a, std::string_view b) { return a.view() == b; }
inline bool operator==(std::string_view a, const StrField &b) { return a == b.view(); }
inline bool operator==(const StrField &a, const StrField &b) { return a.view() == b.view(); }
inline bool operator!=(const StrField &a, std::string_view b) { return a.view() != b; }
inline bool operator!=(std::string_view a, const StrField &b) { return a != b.view(); }
inline std::string operator+(const StrField &a, std::string_view b) { return a.str().append(b); }
inline std::string operator+(std::string_view a, const StrField &b) { return std::string(a).append(b.view()); }
inline std::string operator+(const StrField &a, const char *b) { return a.str().append(b); }
inline std::string operator+(const char *a, const StrField &b) { return std::string(a).append(b.view()); }
inline std::string operator+(const StrField &a, const std::string &b) { return a.str().append(b); }
inline std::string operator+(const std::string &a, const StrField &b) { return std::string(a).append(b.view()); }

// A C StrList field, read like a std::vector<std::string>.
struct StrListField {
    StrField *items;
    size_t len;
    size_t cap;

    StrListField() = default;
    StrListField(const StrListField &) = delete;
    StrListField &operator=(const StrListField &) = delete;
    StrListField &operator=(std::initializer_list<std::string_view> l) {
        clear();
        for (std::string_view v : l) push_back(v);
        return *this;
    }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const StrField &operator[](size_t i) const { return items[i]; }
    StrField &operator[](size_t i) { return items[i]; }
    const StrField *begin() const { return items; }
    const StrField *end() const { return items + len; }
    void push_back(std::string_view s) { strlist_push(c(), sv_make(s.data(), s.size())); }
    void push_back(const char *s) { strlist_push_cstr(c(), s); }
    void clear() {
        for (size_t i = 0; i < len; i++) str_free(items[i].c());
        len = 0;
    }
    StrList *c() { return reinterpret_cast<StrList *>(this); }
};

// A C {items, len, cap} array field, read like a std::vector<T>. push_back
// copies with T's copy constructor and erase/clear run T's destructor, so
// an element type that owns memory (SheetFilter) must give itself C++
// special members that call its C init/copy/free functions.
template <class T> struct ListField {
    T *items;
    size_t len;
    size_t cap;

    ListField() = default;
    ListField(const ListField &) = delete;
    ListField &operator=(const ListField &) = delete;
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const T &operator[](size_t i) const { return items[i]; }
    T &operator[](size_t i) { return items[i]; }
    T *data() { return items; }
    const T *data() const { return items; }
    T *begin() { return items; }
    T *end() { return items + len; }
    const T *begin() const { return items; }
    const T *end() const { return items + len; }
    const T &back() const { return items[len - 1]; }
    void push_back(const T &v) {
        if (len == cap) {
            const size_t ncap = cap ? cap * 2 : 4;
            items = static_cast<T *>(xrealloc(static_cast<void *>(items), ncap * sizeof(T)));
            cap = ncap;
        }
        new (static_cast<void *>(items + len)) T(v);
        len++;
    }
    T *erase(T *pos) {
        pos->~T();
        const size_t i = static_cast<size_t>(pos - items);
        std::memmove(static_cast<void *>(items + i), static_cast<const void *>(items + i + 1), (len - i - 1) * sizeof(T));
        len--;
        return items + i;
    }
    void clear() {
        for (size_t i = 0; i < len; i++) items[i].~T();
        len = 0;
    }
};

// A C IntMap (int -> int) field, looked up like a std::unordered_map<int,int>:
// find() gives a pointer to the value, end() is nullptr.
struct IntIntMapField {
    HashCore core;

    IntIntMapField() = default;
    IntIntMapField(const IntIntMapField &) = delete;
    IntIntMapField &operator=(const IntIntMapField &) = delete;
    const int *find(int key) const {
        return static_cast<const int *>(intmap_get(c(), static_cast<uint64_t>(static_cast<int64_t>(key))));
    }
    const int *end() const { return nullptr; }
    size_t size() const { return core.len; }
    bool empty() const { return core.len == 0; }
    void clear() { intmap_clear(c()); }
    IntMap *c() { return reinterpret_cast<IntMap *>(this); }
    const IntMap *c() const { return reinterpret_cast<const IntMap *>(this); }
};

}  // namespace sheet_cxx

#define MEP_SHEET_FIELD(cxx, c) cxx
#else
#define MEP_SHEET_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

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
// that produced it. (C++ code sees it converted into the CellValue value
// type, below.)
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
    MEP_SHEET_FIELD(sheet_cxx::StrField, Str) raw;
    MEP_SHEET_FIELD(CellKind, SheetCellKind) kind;  // parsed from `raw` (Formula if raw[0] == '=')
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
    MEP_SHEET_FIELD(sheet_cxx::StrField, Str) name;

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

#ifdef __cplusplus
    // Read-only lookup -- nullptr if the cell has never been given
    // content (sheet_find_cell).
    const Cell *FindCell(int row, int col) const;
#endif
};

typedef struct Workbook {
    MEP_SHEET_FIELD(sheet_cxx::ListField<Sheet>, SheetList) sheets;
    MEP_SHEET_FIELD(sheet_cxx::StrField, Str) source_format;  // "xlsx" | "ods" | "csv"
    // A CSV's own line ending, so `:w` after editing one cell does not
    // also rewrite every line of an LF file as CRLF. Set by
    // sheet_load_csv from the file's first newline. "\r\n" by default.
    MEP_SHEET_FIELD(sheet_cxx::StrField, Str) csv_eol;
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
    MEP_SHEET_FIELD(sheet_cxx::StrListField, StrList) xlsx_sheet_paths;

#ifdef __cplusplus
    // A held-by-value, copyable workbook (SheetSession's undo/redo keeps
    // full-snapshot copies): sheet_workbook_init/copy/free underneath.
    Workbook();
    Workbook(const Workbook &o);
    Workbook(Workbook &&o) noexcept;
    Workbook &operator=(const Workbook &o);
    Workbook &operator=(Workbook &&o) noexcept;
    ~Workbook();
#endif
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// Workbook/Sheet/Cell are the C structs above (C++ member functions
// defined here); CellValue stays a C++ value type, converted from the C
// SheetValue at each call.
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

static_assert(sizeof(CellKind) == sizeof(SheetCellKind), "CellKind must match SheetCellKind");
static_assert(static_cast<int>(CellKind::Error) == SHEET_CELL_ERROR, "CellKind must match SheetCellKind");
static_assert(static_cast<int>(SheetError::Num) == SHEET_ERR_NUM, "SheetError must match SheetErrorCode");
static_assert(sizeof(sheet_cxx::StrField) == sizeof(Str), "StrField must match Str");
static_assert(sizeof(sheet_cxx::StrListField) == sizeof(StrList), "StrListField must match StrList");
static_assert(sizeof(sheet_cxx::ListField<Sheet>) == sizeof(SheetList), "ListField must match SheetList");
static_assert(sizeof(sheet_cxx::IntIntMapField) == sizeof(IntMap), "IntIntMapField must match IntMap");

struct CellValue {
    CellKind kind = CellKind::Empty;
    double number = 0;
    std::string text;
    bool boolean = false;
    SheetError error = SheetError::None;
};

namespace sheet_shim {
inline CellValue ValueFromC(const SheetValue &v) {
    CellValue o;
    o.kind = static_cast<CellKind>(v.kind);
    o.number = v.number;
    o.text = mepc::to_std(v.text);
    o.boolean = v.boolean;
    o.error = static_cast<SheetError>(v.error);
    return o;
}
/** @brief A SheetValue copy of `v` (the caller frees it with sheet_value_free). */
inline SheetValue ValueToC(const CellValue &v) {
    SheetValue o;
    sheet_value_init(&o);
    o.kind = static_cast<SheetCellKind>(v.kind);
    o.number = v.number;
    str_set(&o.text, mepc::sv(v.text));
    o.boolean = v.boolean;
    o.error = static_cast<SheetErrorCode>(v.error);
    return o;
}
inline void AssignBytes(const Str &s, std::vector<unsigned char> &out) {
    const unsigned char *p = reinterpret_cast<const unsigned char *>(str_cstr(&s));
    out.assign(p, p + s.len);
}
template <class Fn> inline bool WithError(std::string &error, Fn fn) {
    Str err = str_from(mepc::sv(error));
    const bool ok = fn(&err);
    error = mepc::take_std(err);
    return ok;
}
template <class Fn> inline bool SaveBytes(std::vector<unsigned char> &out, std::string &error, Fn fn) {
    Str o = STR_INIT;
    const bool ok = WithError(error, [&](Str *err) { return fn(&o, err); });
    if (ok) AssignBytes(o, out);
    str_free(&o);
    return ok;
}
}  // namespace sheet_shim

inline const Cell *Sheet::FindCell(int row, int col) const { return sheet_find_cell(this, row, col); }

inline Workbook::Workbook() { sheet_workbook_init(this); }
inline Workbook::Workbook(const Workbook &o) {
    sheet_workbook_init(this);
    sheet_workbook_assign(this, &o);
}
inline Workbook::Workbook(Workbook &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(Workbook));
    sheet_workbook_init(&o);
}
inline Workbook &Workbook::operator=(const Workbook &o) {
    if (this != &o) sheet_workbook_assign(this, &o);
    return *this;
}
inline Workbook &Workbook::operator=(Workbook &&o) noexcept {
    if (this != &o) {
        sheet_workbook_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(Workbook));
        sheet_workbook_init(&o);
    }
    return *this;
}
inline Workbook::~Workbook() { sheet_workbook_free(this); }

inline void SetCellRaw(Workbook &wb, int sheet, int row, int col, const std::string &raw) {
    sheet_set_cell_raw(&wb, sheet, row, col, mepc::sv(raw));
}
inline CellValue EvaluateCell(Workbook &wb, int sheet, int row, int col) {
    SheetValue v;
    sheet_evaluate_cell(&wb, sheet, row, col, &v);
    CellValue o = sheet_shim::ValueFromC(v);
    sheet_value_free(&v);
    return o;
}
inline std::string FormatCellValue(const CellValue &v) {
    SheetValue c = sheet_shim::ValueToC(v);
    Str s = sheet_format_value(&c);
    sheet_value_free(&c);
    return mepc::take_std(s);
}
inline bool IsCsvPath(const std::string &path) { return sheet_is_csv_path(mepc::sv(path)); }
inline bool IsXlsxPath(const std::string &path) { return sheet_is_xlsx_path(mepc::sv(path)); }
inline bool IsOdsPath(const std::string &path) { return sheet_is_ods_path(mepc::sv(path)); }

inline bool LoadCsvFromMemory(const unsigned char *bytes, size_t len, Workbook &out, std::string &error) {
    return sheet_shim::WithError(error, [&](Str *err) { return sheet_load_csv(bytes, len, &out, err); });
}
inline bool SaveCsvToMemory(Workbook &wb, std::string &out, std::string &error) {
    Str o = STR_INIT;
    const bool ok = sheet_shim::WithError(error, [&](Str *err) { return sheet_save_csv(&wb, &o, err); });
    if (ok) out = mepc::to_std(o);
    str_free(&o);
    return ok;
}
inline std::string CsvEscapeField(const std::string &s) {
    Str o = sheet_csv_escape_field(mepc::sv(s));
    return mepc::take_std(o);
}
inline std::string CsvCellText(Workbook &wb, int sheet, int row, int col) {
    Str o = sheet_csv_cell_text(&wb, sheet, row, col);
    return mepc::take_std(o);
}
inline bool LoadXlsxFromMemory(const unsigned char *bytes, size_t len, Workbook &out, std::string &error) {
    return sheet_shim::WithError(error, [&](Str *err) { return sheet_load_xlsx(bytes, len, &out, err); });
}
inline bool SaveXlsxToMemory(Workbook &wb, const std::vector<unsigned char> &original_bytes, std::vector<unsigned char> &out,
                             std::string &error) {
    return sheet_shim::SaveBytes(out, error, [&](Str *o, Str *err) {
        return sheet_save_xlsx(&wb, original_bytes.data(), original_bytes.size(), o, err);
    });
}
inline bool LoadOdsFromMemory(const unsigned char *bytes, size_t len, Workbook &out, std::string &error) {
    return sheet_shim::WithError(error, [&](Str *err) { return sheet_load_ods(bytes, len, &out, err); });
}
inline bool SaveOdsToMemory(Workbook &wb, const std::vector<unsigned char> &original_bytes, std::vector<unsigned char> &out,
                            std::string &error) {
    return sheet_shim::SaveBytes(out, error, [&](Str *o, Str *err) {
        return sheet_save_ods(&wb, original_bytes.data(), original_bytes.size(), o, err);
    });
}
#endif

#endif  // MEP_SHEET_DOC_H
