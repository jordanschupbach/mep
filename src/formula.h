#ifndef MEP_FORMULA_H
#define MEP_FORMULA_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Pure syntax: tokenizes and parses a spreadsheet formula string into an
// AST. Deliberately has no notion of a Workbook/Sheet/Cell -- evaluation
// (which does need those) lives in sheet_doc.h/.c, which includes this
// header and walks the AST it hands back. Kept separate so the grammar/
// parser is testable in isolation and so this header doesn't need to
// know about half of Workbook just to describe a formula's shape.
//
// Mirrors regex.h/regex.c's general shape (recursive-descent, a hand-
// rolled engine with no external dependency, heavy why-focused comments)
// but NOT its encapsulation style: Regex deliberately hides its AST
// (Node/Parser are private, never handed to callers). FormulaAst is
// genuinely public on purpose -- sheet_doc.h's Cell::ast caches and owns
// a parsed formula outside the parser itself (so it's only reparsed when
// a cell's raw text actually changes), unlike anything Regex needs to
// support.

// Deliberate v1 simplification vs. real Excel: unary minus binds LOWER
// than '^' here (standard math convention: "-2^2" parses as "-(2^2)" ==
// -4), whereas Excel's own operator precedence has unary minus bind
// TIGHTER than '^' ("-2^2" == 4 in real Excel). Formulas that rely on
// this specific interaction are rare and this is called out explicitly
// rather than silently diverging.

typedef enum FormulaAstOp {
    FORMULA_ADD, FORMULA_SUB, FORMULA_MUL, FORMULA_DIV, FORMULA_POW, FORMULA_CONCAT,
    FORMULA_EQ, FORMULA_NE, FORMULA_LT, FORMULA_GT, FORMULA_LE, FORMULA_GE,
    FORMULA_NEG,  // unary minus
} FormulaAstOp;

typedef enum FormulaAstKind {
    FORMULA_NUMBER, FORMULA_STRING, FORMULA_BOOL, FORMULA_CELL_REF, FORMULA_RANGE,
    FORMULA_BINARY_OP, FORMULA_UNARY_OP, FORMULA_FUNCTION_CALL,
} FormulaAstKind;

// A single cell coordinate, 0-indexed. `sheet_name` is set (non-empty)
// only for a sheet-qualified reference ("Sheet2!A1") -- resolving a name
// to a sheet index needs a Workbook, which this header doesn't have, so
// that resolution happens at evaluation time in sheet_doc.c. An
// unqualified reference always means "whatever sheet the enclosing
// formula itself lives on", also resolved at evaluation time (threaded
// through as a parameter, never baked into the AST -- see sheet_doc.h's
// EvaluateCell for why this matters for cross-sheet cycle detection).
typedef struct FormulaAstRef {
    Str sheet_name;
    int row, col;
    // $ prefix -- parsed and preserved but inert in v1 (nothing here
    // fills/copies a formula across cells, the one thing $ vs. relative
    // addressing would otherwise affect).
    bool row_abs, col_abs;
} FormulaAstRef;

typedef struct FormulaAst FormulaAst;
struct FormulaAst {
    FormulaAstKind kind;

    double number;  // Number
    Str text;       // String literal, or FunctionCall's function name (upper-cased)
    bool boolean;   // Bool

    FormulaAstRef cell;       // CellRef, and Range's start
    FormulaAstRef range_end;  // Range's end

    FormulaAstOp op;       // BinaryOp/UnaryOp
    FormulaAst *lhs, *rhs;  // BinaryOp; UnaryOp's operand is `lhs` (owned)

    FormulaAst **args;  // FunctionCall (owned)
    size_t nargs, args_cap;
};

/** @brief A zeroed node: a Number 0 (what a C++ FormulaNode defaulted to). */
FormulaAst *formula_ast_new(void);
/** @brief Frees `node` and its whole subtree; NULL is fine. */
void formula_ast_free(FormulaAst *node);

// Parses `text` (WITHOUT a leading '=' -- callers strip it, since some
// callers, e.g. xlsx's <f> element, never had one to begin with) into an
// AST. Returns NULL and sets `*error` on a syntax error; never fails
// otherwise. A successful parse is guaranteed to contain no NULL child
// nodes anywhere in the tree -- the evaluator can walk it without
// null-checking every node.
/**
 * @brief Tokenizes and parses a formula string (without leading '=') into an AST.
 * @param text the formula source text, with any leading '=' already stripped by the caller
 * @param error set to a description of the syntax error when parsing fails (may be NULL)
 * @return the parsed AST root (free with formula_ast_free), or NULL if `text` contains a syntax error
 */
FormulaAst *formula_parse(StrView text, Str *error);

// Column-letter <-> 0-indexed-column helpers ("A" <-> 0, "Z" <-> 25, "AA"
// <-> 26, ...) and a full "A1"-style ref <-> (row,col) pair, shared by
// every format's cell-address parsing (xlsx's r="B12" attribute, ods's
// [.B12] formula syntax, and the grid renderer's own column-letter
// header) so the base-26 arithmetic exists exactly once.
/**
 * @brief Converts a column-letter string ("A", "Z", "AA", ...) to a 0-indexed column number.
 * @param letters the column letters, expected upper-case A-Z
 * @return the 0-indexed column number, or -1 if `letters` contains a non-A-Z character
 */
int formula_column_letters_to_index(StrView letters);
/**
 * @brief Converts a 0-indexed column number to its column-letter string.
 * @param col the 0-indexed column number
 * @return the column letters ("A", "Z", "AA", ...) for `col`
 */
Str formula_column_index_to_letters(int col);
// Parses "B12" or "$B$12" -> row=11,col=1 (0-indexed) + the $ flags.
// Returns false if `text` isn't a syntactically valid cell reference.
/**
 * @brief Parses an "A1"-style (optionally "$"-anchored) cell address into row/column and absolute-reference flags.
 * @param text the cell address text, e.g. "B12" or "$B$12"
 * @param row set to the parsed 0-indexed row
 * @param col set to the parsed 0-indexed column
 * @param row_abs set to true if the row carries a '$' anchor
 * @param col_abs set to true if the column carries a '$' anchor
 * @return true if `text` is a syntactically valid cell reference, false otherwise
 */
bool formula_parse_cell_address(StrView text, int *row, int *col, bool *row_abs, bool *col_abs);
/**
 * @brief Formats a 0-indexed row/column pair back into "A1"-style cell address text.
 * @param row the 0-indexed row
 * @param col the 0-indexed column
 * @return the "A1"-style cell address text
 */
Str formula_cell_address_to_string(int row, int col);

// Serializes an AST back into formula text (no leading '='). `ods_style`
// selects ODF bracket-ref syntax ("[.A1]"/"[Sheet2.A1:.B2]") and ';'
// function-argument separators for ODS save-back (sheet_ods.c); false
// selects this engine's own native syntax ("A1"/"Sheet2!A1", ','
// separators), used both for XLSX save-back (whose <f> syntax already
// matches ours closely enough to reuse directly) and for
// formula_shift_refs's round-trip below. Always fully parenthesizes every
// nested BinaryOp/UnaryOp rather than computing minimal precedence-aware
// parens -- correctness (this only ever feeds back into formula_parse or a
// file format, never a human) over prettiness.
/**
 * @brief Serializes an AST back into formula text (no leading '='), always fully parenthesized.
 * @param node the AST root to serialize
 * @param ods_style true to emit ODF bracket-ref syntax and ';' argument separators, false for this engine's native syntax and ',' separators
 * @return the formula text, or "" if `node` is NULL
 */
Str formula_serialize(const FormulaAst *node, bool ods_style);

// Returns a deep copy of `node` with every non-absolute ($-less) CellRef/
// Range endpoint's row/col shifted by (dr,dc), absolute ($) endpoints left
// untouched -- used to expand an XLSX shared-formula group's one stored
// master formula into each member cell's own relative formula (see
// sheet_xlsx.c's shared-formula handling). (Row/column arithmetic wraps
// rather than overflowing.)
/**
 * @brief Returns a deep copy of `node` with every non-absolute CellRef/Range endpoint shifted by (dr,dc).
 * @param node the AST root to copy and shift
 * @param dr the row offset applied to every non-$-anchored row
 * @param dc the column offset applied to every non-$-anchored column
 * @return the shifted deep copy (free with formula_ast_free), or NULL if `node` is NULL
 */
FormulaAst *formula_shift_refs(const FormulaAst *node, int dr, int dc);

#endif
