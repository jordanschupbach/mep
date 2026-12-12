#include "sheet_doc.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "formula.h"
#include "path_util.h"

struct SheetFormula {
    long refs;
    FormulaAst *root;
};

static SheetFormula *formula_ref(SheetFormula *f) {
    if (f) f->refs++;
    return f;
}

static void formula_unref(SheetFormula *f) {
    if (!f || --f->refs > 0) return;
    formula_ast_free(f->root);
    free(f);
}

const FormulaAst *sheet_cell_formula(const Cell *cell) { return cell->ast ? cell->ast->root : NULL; }

// ============================================================================
// Values
// ============================================================================

void sheet_value_init(SheetValue *v) {
    memset(v, 0, sizeof *v);
    v->kind = SHEET_CELL_EMPTY;
    v->error = SHEET_ERR_NONE;
}

void sheet_value_free(SheetValue *v) { str_free(&v->text); }

void sheet_value_copy(SheetValue *dst, const SheetValue *src) {
    *dst = *src;
    dst->text = str_from(str_view(&src->text));
}

// ============================================================================
// Cells, sheets, workbooks
// ============================================================================

/**
 * @brief Packs a (row,col) pair into a single 64-bit key for the sparse cell map.
 * @param row Zero-based row index.
 * @param col Zero-based column index.
 * @return The packed key: row in the high 32 bits, col in the low 32 bits.
 */
static uint64_t cell_key(int row, int col) { return ((uint64_t)(uint32_t)row << 32) | (uint32_t)col; }

static void cell_init(Cell *c) {
    memset(c, 0, sizeof *c);
    c->kind = SHEET_CELL_EMPTY;
    sheet_value_init(&c->cached);
    c->ast = NULL;
    c->computed_generation = -1;
    c->evaluating = false;
}

static void cell_free(Cell *c) {
    str_free(&c->raw);
    sheet_value_free(&c->cached);
    formula_unref(c->ast);
    c->ast = NULL;
}

static void sheet_init(Sheet *sh, StrView name) {
    memset(sh, 0, sizeof *sh);
    sh->name = str_from(name);
    sh->max_row = 0;
    sh->max_col = 0;
    intmap_init(&sh->cells, sizeof(Cell));
}

static void sheet_free(Sheet *sh) {
    str_free(&sh->name);
    for (size_t i = 0; i < intmap_len(&sh->cells); i++) cell_free((Cell *)intmap_value_at(&sh->cells, i));
    intmap_free(&sh->cells);
}

static void sheet_copy(Sheet *dst, const Sheet *src) {
    sheet_init(dst, str_view(&src->name));
    dst->max_row = src->max_row;
    dst->max_col = src->max_col;
    for (size_t i = 0; i < intmap_len(&src->cells); i++) {
        const Cell *from = (const Cell *)intmap_value_at(&src->cells, i);
        Cell *to = (Cell *)intmap_put(&dst->cells, intmap_key_at(&src->cells, i), NULL);
        *to = *from;
        to->raw = str_from(str_view(&from->raw));
        sheet_value_copy(&to->cached, &from->cached);
        to->ast = formula_ref(from->ast);
    }
}

void sheet_workbook_init(Workbook *wb) {
    memset(wb, 0, sizeof *wb);
    wb->csv_eol = str_from_cstr("\r\n");
    wb->recalc_generation = 0;
}

void sheet_workbook_clear_sheets(Workbook *wb) {
    for (size_t i = 0; i < wb->sheets.len; i++) sheet_free(&wb->sheets.items[i]);
    wb->sheets.len = 0;
}

void sheet_workbook_free(Workbook *wb) {
    sheet_workbook_clear_sheets(wb);
    free(wb->sheets.items);
    wb->sheets.items = NULL;
    wb->sheets.cap = 0;
    str_free(&wb->source_format);
    str_free(&wb->csv_eol);
    strlist_free(&wb->xlsx_sheet_paths);
}

void sheet_workbook_assign(Workbook *dst, const Workbook *src) {
    if (dst == src) return;
    sheet_workbook_free(dst);
    sheet_workbook_init(dst);
    for (size_t i = 0; i < src->sheets.len; i++) {
        Sheet sh;
        sheet_copy(&sh, &src->sheets.items[i]);
        array_push(&dst->sheets, sh);
    }
    str_set(&dst->source_format, str_view(&src->source_format));
    str_set(&dst->csv_eol, str_view(&src->csv_eol));
    dst->recalc_generation = src->recalc_generation;
    for (size_t i = 0; i < src->xlsx_sheet_paths.len; i++)
        strlist_push(&dst->xlsx_sheet_paths, str_view(&src->xlsx_sheet_paths.items[i]));
}

Sheet *sheet_workbook_add_sheet(Workbook *wb, StrView name) {
    Sheet sh;
    sheet_init(&sh, name);
    array_push(&wb->sheets, sh);
    return &array_last(&wb->sheets);
}

const Cell *sheet_find_cell(const Sheet *sh, int row, int col) {
    return (const Cell *)intmap_get(&sh->cells, cell_key(row, col));
}

Cell *sheet_get_or_create_cell(Sheet *sh, int row, int col) {
    if (row > sh->max_row) sh->max_row = row;
    if (col > sh->max_col) sh->max_col = col;
    bool added = false;
    Cell *c = (Cell *)intmap_put(&sh->cells, cell_key(row, col), &added);
    if (added) cell_init(c);
    return c;
}

static bool ext_is(StrView path, const char *ext) {
    Str e = path_util_lower_ext(path);
    const bool r = sv_eq_cstr(str_view(&e), ext);
    str_free(&e);
    return r;
}

bool sheet_is_csv_path(StrView path) { return ext_is(path, "csv"); }
bool sheet_is_xlsx_path(StrView path) { return ext_is(path, "xlsx"); }
bool sheet_is_ods_path(StrView path) { return ext_is(path, "ods"); }

// ============================================================================
// Value helpers -- shared by the evaluator and by sheet_set_cell_raw's
// literal parsing.
// ============================================================================

/**
 * @brief Formats a double as general-format numeric text, with special tokens for NaN/Infinity.
 * @param n Number to format.
 * @return "NaN", "Inf"/"-Inf", or n rendered with up to 10 significant digits.
 */
static Str format_number(double n) {
    if (isnan(n)) return str_from_cstr("NaN");
    if (isinf(n)) return str_from_cstr(n < 0 ? "-Inf" : "Inf");
    char buf[64];
    snprintf(buf, sizeof(buf), "%.10g", n);
    return str_from_cstr(buf);
}

// What `static_cast<int>(double)` gave on x86 (cvttsd2si) for a value int
// cannot hold -- INT_MIN -- spelled out, since the cast itself is
// undefined behaviour in C (and was in the C++ original).
static int dbl_to_int(double d) {
    if (!(d >= -2147483648.0 && d < 2147483648.0)) return INT_MIN;
    return (int)d;
}
// Two's-complement int arithmetic (what the C++ original's overflowing
// `int` sums produced on every target mep builds for), without the
// undefined behaviour.
static int wrap_add(int a, int b) { return (int)(unsigned)((unsigned)a + (unsigned)b); }
static int wrap_sub(int a, int b) { return (int)(unsigned)((unsigned)a - (unsigned)b); }

static int min_int(int a, int b) { return b < a ? b : a; }
static int max_int(int a, int b) { return a < b ? b : a; }

/**
 * @brief Reports whether a SheetValue represents an evaluation error.
 * @param v Value to check.
 * @return True if v->kind is Error.
 */
static bool is_error_value(const SheetValue *v) { return v->kind == SHEET_CELL_ERROR; }

/**
 * @brief Builds an Error-kind SheetValue.
 * @param e The specific error to carry.
 * @return A SheetValue with kind Error and error set to e.
 */
static SheetValue make_error_value(SheetErrorCode e) {
    SheetValue v;
    sheet_value_init(&v);
    v.kind = SHEET_CELL_ERROR;
    v.error = e;
    return v;
}
/**
 * @brief Builds a Number-kind SheetValue.
 * @param n The numeric value to carry.
 * @return A SheetValue with kind Number and number set to n.
 */
static SheetValue make_number_value(double n) {
    SheetValue v;
    sheet_value_init(&v);
    v.kind = SHEET_CELL_NUMBER;
    v.number = n;
    return v;
}
/**
 * @brief Builds a Text-kind SheetValue, taking ownership of `s`.
 * @param s The text to carry.
 * @return A SheetValue with kind Text and text set to s.
 */
static SheetValue make_text_value_take(Str s) {
    SheetValue v;
    sheet_value_init(&v);
    v.kind = SHEET_CELL_TEXT;
    v.text = s;
    return v;
}
static SheetValue make_text_value(StrView s) { return make_text_value_take(str_from(s)); }
/**
 * @brief Builds a Bool-kind SheetValue.
 * @param b The boolean value to carry.
 * @return A SheetValue with kind Bool and boolean set to b.
 */
static SheetValue make_bool_value(bool b) {
    SheetValue v;
    sheet_value_init(&v);
    v.kind = SHEET_CELL_BOOL;
    v.boolean = b;
    return v;
}

// `text` parsed by strtod as a whole: true (with *out) only when every
// byte was consumed and there was at least one.
static bool parse_whole_strtod(const Str *text, double *out) {
    const char *start = str_cstr(text);
    char *end = NULL;
    double n = strtod(start, &end);
    *out = n;
    return end == start + text->len && end != start;
}

/**
 * @brief Coerces a SheetValue to a number for arithmetic (numbers pass through, booleans become 0/1, text is parsed).
 * @param v Value to coerce.
 * @return The numeric interpretation of v; 0.0 for empty/error/unparsable text.
 */
static double to_number(const SheetValue *v) {
    switch (v->kind) {
    case SHEET_CELL_NUMBER: return v->number;
    case SHEET_CELL_BOOL: return v->boolean ? 1.0 : 0.0;
    case SHEET_CELL_TEXT: {
        if (v->text.len == 0) return 0.0;
        double n = 0;
        return parse_whole_strtod(&v->text, &n) ? n : 0.0;
    }
    default: return 0.0;
    }
}

/**
 * @brief Coerces a SheetValue to display text (numbers formatted, booleans as TRUE/FALSE).
 * @param v Value to coerce.
 * @return The text interpretation of v; "" for empty/error/formula kinds (the caller frees it).
 */
static Str to_text(const SheetValue *v) {
    switch (v->kind) {
    case SHEET_CELL_TEXT: return str_from(str_view(&v->text));
    case SHEET_CELL_NUMBER: return format_number(v->number);
    case SHEET_CELL_BOOL: return str_from_cstr(v->boolean ? "TRUE" : "FALSE");
    default: return (Str)STR_INIT;
    }
}

static void upper_ascii_inplace(Str *s) {
    for (size_t i = 0; i < s->len; i++) s->ptr[i] = (char)toupper((unsigned char)s->ptr[i]);
}

/**
 * @brief Coerces a SheetValue to a boolean (booleans pass through, numbers are nonzero-test, text matches "TRUE" case-insensitively).
 * @param v Value to coerce.
 * @return The boolean interpretation of v; false for empty/error/unparsable text.
 */
static bool to_bool_value(const SheetValue *v) {
    switch (v->kind) {
    case SHEET_CELL_BOOL: return v->boolean;
    case SHEET_CELL_NUMBER: return v->number != 0.0;
    case SHEET_CELL_TEXT: {
        Str u = str_from(str_view(&v->text));
        // Uppercases u in place so the TRUE comparison below is case-insensitive.
        upper_ascii_inplace(&u);
        const bool r = sv_eq_cstr(str_view(&u), "TRUE");
        str_free(&u);
        return r;
    }
    default: return false;
    }
}

// std::string::compare's sign: memcmp of the common prefix, then length.
static int compare_bytes(StrView a, StrView b) {
    const size_t n = a.len < b.len ? a.len : b.len;
    const int c = n ? memcmp(a.ptr, b.ptr, n) : 0;
    if (c != 0) return c;
    return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

// Case-insensitive text compare (matches Excel's own default lookup
// behavior), numeric compare for numbers, exact for booleans; anything
// else (mixed kinds not covered below) is simply unequal.
/**
 * @brief Compares two SheetValues for equality, treating text comparison as case-insensitive.
 * @param a First value to compare.
 * @param b Second value to compare.
 * @return True if a and b are equal by the rule appropriate to their kinds.
 */
static bool values_equal(const SheetValue *a, const SheetValue *b) {
    if (a->kind == SHEET_CELL_NUMBER && b->kind == SHEET_CELL_NUMBER) return a->number == b->number;
    if (a->kind == SHEET_CELL_BOOL && b->kind == SHEET_CELL_BOOL) return a->boolean == b->boolean;
    if ((a->kind == SHEET_CELL_TEXT || a->kind == SHEET_CELL_NUMBER) &&
        (b->kind == SHEET_CELL_TEXT || b->kind == SHEET_CELL_NUMBER)) {
        Str ta = to_text(a), tb = to_text(b);
        // Uppercases both in place for the case-insensitive comparison below.
        upper_ascii_inplace(&ta);
        upper_ascii_inplace(&tb);
        const bool r = sv_eq(str_view(&ta), str_view(&tb));
        str_free(&ta);
        str_free(&tb);
        return r;
    }
    return false;
}

/**
 * @brief Orders two SheetValues: text-aware (lexical) if either side is Text, numeric otherwise.
 * @param a First value to compare.
 * @param b Second value to compare.
 * @return Negative if a < b, positive if a > b, 0 if equal.
 */
static int compare_values(const SheetValue *a, const SheetValue *b) {
    if (a->kind == SHEET_CELL_TEXT || b->kind == SHEET_CELL_TEXT) {
        Str ta = to_text(a), tb = to_text(b);
        const int c = compare_bytes(str_view(&ta), str_view(&tb));
        str_free(&ta);
        str_free(&tb);
        return c;
    }
    double an = to_number(a), bn = to_number(b);
    if (an < bn) return -1;
    if (an > bn) return 1;
    return 0;
}

Str sheet_format_value(const SheetValue *v) {
    switch (v->kind) {
    case SHEET_CELL_EMPTY: return (Str)STR_INIT;
    case SHEET_CELL_NUMBER: return format_number(v->number);
    case SHEET_CELL_TEXT: return str_from(str_view(&v->text));
    case SHEET_CELL_BOOL: return str_from_cstr(v->boolean ? "TRUE" : "FALSE");
    case SHEET_CELL_FORMULA: return (Str)STR_INIT;
    case SHEET_CELL_ERROR:
        switch (v->error) {
        case SHEET_ERR_DIV_ZERO: return str_from_cstr("#DIV/0!");
        case SHEET_ERR_REF: return str_from_cstr("#REF!");
        case SHEET_ERR_NAME: return str_from_cstr("#NAME?");
        case SHEET_ERR_VALUE: return str_from_cstr("#VALUE!");
        case SHEET_ERR_NA: return str_from_cstr("#N/A");
        case SHEET_ERR_CIRCULAR: return str_from_cstr("#CIRCULAR!");
        case SHEET_ERR_NUM: return str_from_cstr("#NUM!");
        default: return str_from_cstr("#ERROR!");
        }
    }
    return (Str)STR_INIT;
}

// ============================================================================
// sheet_set_cell_raw
// ============================================================================

// A literal's Kind/SheetValue from its raw text (no '=' prefix -- that's
// Formula, handled by the caller before this is reached). A literal that
// parses cleanly as a number (the WHOLE string, via strtod + checking
// every byte was consumed) is Number; everything else is Text -- no
// literal booleans, "TRUE"/"FALSE" typed directly into a cell is Text in
// v1 (only a formula's TRUE()/FALSE() literal produces an actual Bool).
/**
 * @brief Parses a non-formula cell's raw text into its literal SheetValue (Number if the whole string parses as one, Text otherwise).
 * @param text Raw literal text (no leading '=').
 * @return An Empty value for "", a Number value if text parses fully as a number, otherwise a Text value.
 */
static SheetValue literal_value_from_text(const Str *text) {
    SheetValue v;
    sheet_value_init(&v);
    if (text->len == 0) return v;  // Empty
    double num = 0;
    if (parse_whole_strtod(text, &num)) return make_number_value(num);
    return make_text_value(str_view(text));
}

void sheet_set_cell_raw(Workbook *wb, int sheet, int row, int col, StrView raw) {
    if (sheet < 0 || sheet >= (int)wb->sheets.len) return;
    Cell *cell = sheet_get_or_create_cell(&wb->sheets.items[sheet], row, col);
    str_set(&cell->raw, raw);
    formula_unref(cell->ast);
    cell->ast = NULL;
    if (raw.len && raw.ptr[0] == '=' && raw.len > 1) {
        Str err = STR_INIT;
        FormulaAst *ast = formula_parse(sv_tail(raw, 1), &err);
        str_free(&err);
        if (ast) {
            cell->kind = SHEET_CELL_FORMULA;
            cell->ast = (SheetFormula *)xmalloc(sizeof(SheetFormula));
            cell->ast->refs = 1;
            cell->ast->root = ast;
            cell->computed_generation = -1;  // forces sheet_evaluate_cell to actually compute it next read
        } else {
            // Unparsable formula text -- stored as a literal Error value,
            // same tolerance convention as a malformed file cell: never
            // crash or refuse the edit, just surface it visibly.
            cell->kind = SHEET_CELL_ERROR;
            sheet_value_free(&cell->cached);
            cell->cached = make_error_value(SHEET_ERR_NAME);
        }
    } else {
        cell->kind = SHEET_CELL_EMPTY;
        sheet_value_free(&cell->cached);
        cell->cached = literal_value_from_text(&cell->raw);
        cell->kind = cell->cached.kind;
    }
    wb->recalc_generation++;
}

// ============================================================================
// Evaluator
// ============================================================================

typedef struct ValueList {
    SheetValue *items;
    size_t len, cap;
} ValueList;

static void value_list_free(ValueList *l) {
    for (size_t i = 0; i < l->len; i++) sheet_value_free(&l->items[i]);
    array_free(l);
}

static SheetValue eval_node(Workbook *wb, int sheet, const FormulaAst *node);

static SheetValue evaluate(Workbook *wb, int sheet, int row, int col) {
    SheetValue v;
    sheet_evaluate_cell(wb, sheet, row, col, &v);
    return v;
}

/**
 * @brief Resolves a formula reference's sheet name to a sheet index, defaulting to the referring formula's own sheet.
 * @param wb Workbook to search.
 * @param sheet_name Sheet name from the reference; "" means "use default_sheet".
 * @param default_sheet Index of the sheet the referring formula lives on.
 * @return The matching sheet's index, default_sheet if sheet_name is empty, or -1 if no sheet matches.
 */
static int resolve_sheet_index(const Workbook *wb, const Str *sheet_name, int default_sheet) {
    if (sheet_name->len == 0) return default_sheet;
    for (size_t i = 0; i < wb->sheets.len; i++) {
        if (sv_eq(str_view(&wb->sheets.items[i].name), str_view(sheet_name))) return (int)i;
    }
    return -1;
}

/**
 * @brief Evaluates a single cell reference within a formula, resolving its (possibly cross-sheet) target first.
 * @param wb Workbook to evaluate against.
 * @param sheet Index of the sheet the referencing formula lives on.
 * @param ref The cell reference to evaluate.
 * @return The referenced cell's value, or a Ref error if its sheet name doesn't resolve.
 */
static SheetValue eval_cell_ref(Workbook *wb, int sheet, const FormulaAstRef *ref) {
    int target = resolve_sheet_index(wb, &ref->sheet_name, sheet);
    if (target < 0) return make_error_value(SHEET_ERR_REF);
    return evaluate(wb, target, ref->row, ref->col);
}

// Collects every non-empty value in a range (clamped to the target
// sheet's own max_row/max_col), skipping untouched cells entirely --
// used by aggregate functions (SUM/AVERAGE/...) where position within
// the range doesn't matter. `ordered` is the position-preserving variant
// MATCH needs: every logical position in the (clamped) range gets an
// entry -- an Empty placeholder for an untouched cell, not skipped -- so
// the returned index still means "Nth cell in the range" the way
// INDEX/MATCH's row-offset arithmetic expects. Single-column or
// single-row ranges only for that (v1 scope -- a 2D range's "position"
// for MATCH is otherwise ambiguous); iterates row-major.
/**
 * @brief Appends every (non-empty, or with `ordered` every positional) cell value within a range to out.
 * @param wb Workbook to evaluate against.
 * @param sheet Index of the sheet the referencing formula lives on (used if the range has no explicit sheet).
 * @param node Range node whose cell/range_end define the range's corners.
 * @param ordered Whether untouched cells get an Empty placeholder instead of being skipped.
 * @param out List to append each collected value to.
 */
static void collect_range_values(Workbook *wb, int sheet, const FormulaAst *node, bool ordered, ValueList *out) {
    int target = resolve_sheet_index(wb, &node->cell.sheet_name, sheet);
    if (target < 0) return;
    const Sheet *sh = &wb->sheets.items[target];
    int r0 = min_int(node->cell.row, node->range_end.row), r1 = max_int(node->cell.row, node->range_end.row);
    int c0 = min_int(node->cell.col, node->range_end.col), c1 = max_int(node->cell.col, node->range_end.col);
    r1 = min_int(r1, sh->max_row);
    c1 = min_int(c1, sh->max_col);
    for (int r = r0; r <= r1; r++) {
        for (int c = c0; c <= c1; c++) {
            if (!sheet_find_cell(&wb->sheets.items[target], r, c)) {  // sparse -- never insert on a read
                if (ordered) {
                    SheetValue e;
                    sheet_value_init(&e);
                    array_push(out, e);
                }
                continue;
            }
            SheetValue v = evaluate(wb, target, r, c);
            array_push(out, v);
        }
    }
}

// A single argument, expanded to every value it denotes: a Range expands
// to collect_range_values (aggregate, order-agnostic); anything else
// evaluates to exactly one value.
/**
 * @brief Expands one function-call argument into every value it denotes, appending to out.
 * @param wb Workbook to evaluate against.
 * @param sheet Index of the sheet the calling formula lives on.
 * @param arg Argument node to expand.
 * @param out List to append the resulting value(s) to: every cell in a Range, or the single evaluated value otherwise.
 */
static void collect_arg_values(Workbook *wb, int sheet, const FormulaAst *arg, ValueList *out) {
    if (arg->kind == FORMULA_RANGE) {
        collect_range_values(wb, sheet, arg, false, out);
    } else {
        SheetValue v = eval_node(wb, sheet, arg);
        array_push(out, v);
    }
}

static bool name_is(const FormulaAst *node, const char *name) { return sv_eq_cstr(str_view(&node->text), name); }

// Returns a copy of `v` after freeing the list it came from.
static SheetValue take_from(ValueList *l, size_t i) {
    SheetValue v;
    sheet_value_copy(&v, &l->items[i]);
    value_list_free(l);
    return v;
}

/**
 * @brief Dispatches a formula function call by name and evaluates it against its already-parsed arguments.
 * @param wb Workbook to evaluate against.
 * @param sheet Index of the sheet the calling formula lives on.
 * @param node FunctionCall node holding the function name (node->text) and argument nodes (node->args).
 * @return The function's result, or a Name error if the function name is unrecognized (or a Value/NA/Ref error for malformed arguments to a recognized function).
 */
static SheetValue call_function(Workbook *wb, int sheet, const FormulaAst *node) {
    const size_t nargs = node->nargs;
    FormulaAst *const *args = node->args;
#define ARG_VALUE(i) eval_node(wb, sheet, args[(i)])

    if (name_is(node, "SUM") || name_is(node, "AVERAGE") || name_is(node, "COUNT") || name_is(node, "COUNTA") ||
        name_is(node, "MIN") || name_is(node, "MAX")) {
        const bool is_min = name_is(node, "MIN");
        double total = 0, best = 0;
        int count = 0, counta = 0;
        bool has_best = false;
        for (size_t a = 0; a < nargs; a++) {
            ValueList vals = ARRAY_INIT;
            collect_arg_values(wb, sheet, args[a], &vals);
            for (size_t i = 0; i < vals.len; i++) {
                const SheetValue *v = &vals.items[i];
                if (is_error_value(v)) return take_from(&vals, i);
                if (v->kind != SHEET_CELL_EMPTY) counta++;
                if (v->kind != SHEET_CELL_NUMBER) continue;
                total += v->number;
                count++;
                if (!has_best || (is_min ? v->number < best : v->number > best)) {
                    best = v->number;
                    has_best = true;
                }
            }
            value_list_free(&vals);
        }
        if (name_is(node, "SUM")) return make_number_value(total);
        if (name_is(node, "COUNT")) return make_number_value(count);
        if (name_is(node, "COUNTA")) return make_number_value(counta);
        if (name_is(node, "AVERAGE")) return count == 0 ? make_error_value(SHEET_ERR_DIV_ZERO) : make_number_value(total / count);
        return make_number_value(has_best ? best : 0.0);  // MIN/MAX of nothing -- 0, not an error
    }
    if (name_is(node, "IF")) {
        if (nargs < 2) return make_error_value(SHEET_ERR_VALUE);
        SheetValue cond = ARG_VALUE(0);
        if (is_error_value(&cond)) return cond;
        const bool b = to_bool_value(&cond);
        sheet_value_free(&cond);
        if (b) return ARG_VALUE(1);
        return nargs >= 3 ? ARG_VALUE(2) : make_bool_value(false);
    }
    if (name_is(node, "AND") || name_is(node, "OR")) {
        const bool is_and = name_is(node, "AND");
        bool result = is_and;
        for (size_t a = 0; a < nargs; a++) {
            ValueList vals = ARRAY_INIT;
            collect_arg_values(wb, sheet, args[a], &vals);
            for (size_t i = 0; i < vals.len; i++) {
                const SheetValue *v = &vals.items[i];
                if (is_error_value(v)) return take_from(&vals, i);
                result = is_and ? (result && to_bool_value(v)) : (result || to_bool_value(v));
            }
            value_list_free(&vals);
        }
        return make_bool_value(result);
    }
    if (name_is(node, "NOT")) {
        if (nargs == 0) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        const bool b = to_bool_value(&v);
        sheet_value_free(&v);
        return make_bool_value(!b);
    }
    if (name_is(node, "CONCAT") || name_is(node, "CONCATENATE")) {
        Str out = STR_INIT;
        for (size_t a = 0; a < nargs; a++) {
            ValueList vals = ARRAY_INIT;
            collect_arg_values(wb, sheet, args[a], &vals);
            for (size_t i = 0; i < vals.len; i++) {
                const SheetValue *v = &vals.items[i];
                if (is_error_value(v)) {
                    str_free(&out);
                    return take_from(&vals, i);
                }
                Str t = to_text(v);
                str_append(&out, str_view(&t));
                str_free(&t);
            }
            value_list_free(&vals);
        }
        return make_text_value_take(out);
    }
    if (name_is(node, "LEN")) {
        if (nargs == 0) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        Str t = to_text(&v);
        sheet_value_free(&v);
        const double n = (double)t.len;
        str_free(&t);
        return make_number_value(n);
    }
    if (name_is(node, "LEFT") || name_is(node, "RIGHT")) {
        if (nargs == 0) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        Str s = to_text(&v);
        sheet_value_free(&v);
        int n = 1;
        if (nargs > 1) {
            SheetValue nv = ARG_VALUE(1);
            n = dbl_to_int(to_number(&nv));
            sheet_value_free(&nv);
        }
        n = max_int(0, min_int(n, (int)s.len));
        SheetValue r = make_text_value(name_is(node, "LEFT") ? sv_sub(str_view(&s), 0, (size_t)n)
                                                             : sv_tail(str_view(&s), s.len - (size_t)n));
        str_free(&s);
        return r;
    }
    if (name_is(node, "MID")) {
        if (nargs < 3) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        Str s = to_text(&v);
        sheet_value_free(&v);
        SheetValue a1 = ARG_VALUE(1);
        int start = wrap_sub(dbl_to_int(to_number(&a1)), 1);
        sheet_value_free(&a1);
        SheetValue a2 = ARG_VALUE(2);
        int count = dbl_to_int(to_number(&a2));
        sheet_value_free(&a2);
        if (start < 0 || start >= (int)s.len || count <= 0) {
            str_free(&s);
            return make_text_value(SV_LIT(""));
        }
        count = min_int(count, (int)s.len - start);
        SheetValue r = make_text_value(sv_sub(str_view(&s), (size_t)start, (size_t)count));
        str_free(&s);
        return r;
    }
    if (name_is(node, "UPPER") || name_is(node, "LOWER")) {
        if (nargs == 0) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        Str s = to_text(&v);
        sheet_value_free(&v);
        // Upper- or lower-cases s in place, depending on which of UPPER/LOWER was called.
        const bool up = name_is(node, "UPPER");
        for (size_t i = 0; i < s.len; i++) {
            const unsigned char c = (unsigned char)s.ptr[i];
            s.ptr[i] = (char)(up ? toupper(c) : tolower(c));
        }
        return make_text_value_take(s);
    }
    if (name_is(node, "TRIM")) {
        if (nargs == 0) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        Str s = to_text(&v);
        sheet_value_free(&v);
        size_t a = 0;
        while (a < s.len && s.ptr[a] == ' ') a++;
        if (a == s.len) {
            str_free(&s);
            return make_text_value(SV_LIT(""));
        }
        size_t b = s.len - 1;
        while (s.ptr[b] == ' ') b--;
        SheetValue r = make_text_value(sv_sub(str_view(&s), a, b - a + 1));
        str_free(&s);
        return r;
    }
    if (name_is(node, "ROUND")) {
        if (nargs == 0) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        int digits = 0;
        if (nargs > 1) {
            SheetValue dv = ARG_VALUE(1);
            digits = dbl_to_int(to_number(&dv));
            sheet_value_free(&dv);
        }
        double mult = pow(10.0, digits);
        const double x = to_number(&v);
        sheet_value_free(&v);
        return make_number_value(round(x * mult) / mult);
    }
    if (name_is(node, "ABS")) {
        if (nargs == 0) return make_error_value(SHEET_ERR_VALUE);
        SheetValue v = ARG_VALUE(0);
        if (is_error_value(&v)) return v;
        const double x = to_number(&v);
        sheet_value_free(&v);
        return make_number_value(fabs(x));
    }
    if (name_is(node, "INDEX")) {
        if (nargs == 0 || args[0]->kind != FORMULA_RANGE) return make_error_value(SHEET_ERR_REF);
        const FormulaAst *range = args[0];
        int row_n = 1, col_n = 1;
        if (nargs > 1) {
            SheetValue a1 = ARG_VALUE(1);
            row_n = dbl_to_int(to_number(&a1));
            sheet_value_free(&a1);
        }
        if (nargs > 2) {
            SheetValue a2 = ARG_VALUE(2);
            col_n = dbl_to_int(to_number(&a2));
            sheet_value_free(&a2);
        }
        int target = resolve_sheet_index(wb, &range->cell.sheet_name, sheet);
        if (target < 0) return make_error_value(SHEET_ERR_REF);
        int r0 = min_int(range->cell.row, range->range_end.row), r1 = max_int(range->cell.row, range->range_end.row);
        int c0 = min_int(range->cell.col, range->range_end.col), c1 = max_int(range->cell.col, range->range_end.col);
        int row = wrap_sub(wrap_add(r0, row_n), 1), col = wrap_sub(wrap_add(c0, col_n), 1);
        if (row < r0 || row > r1 || col < c0 || col > c1) return make_error_value(SHEET_ERR_REF);
        return evaluate(wb, target, row, col);
    }
    if (name_is(node, "MATCH")) {
        if (nargs < 2 || args[1]->kind != FORMULA_RANGE) return make_error_value(SHEET_ERR_NA);
        SheetValue lookup = ARG_VALUE(0);
        if (is_error_value(&lookup)) return lookup;
        ValueList vals = ARRAY_INIT;
        collect_range_values(wb, sheet, args[1], true, &vals);
        // v1 simplification: always an exact match (Excel's match_type
        // 0), no 1/-1 approximate-match modes -- the 3rd MATCH argument,
        // if present, is accepted syntactically but ignored.
        SheetValue result = make_error_value(SHEET_ERR_NA);
        for (size_t i = 0; i < vals.len; i++) {
            if (values_equal(&vals.items[i], &lookup)) {
                result = make_number_value((double)(i + 1));
                break;
            }
        }
        value_list_free(&vals);
        sheet_value_free(&lookup);
        return result;
    }
    if (name_is(node, "VLOOKUP")) {
        if (nargs < 3 || args[1]->kind != FORMULA_RANGE) return make_error_value(SHEET_ERR_NA);
        SheetValue lookup = ARG_VALUE(0);
        if (is_error_value(&lookup)) return lookup;
        const FormulaAst *range = args[1];
        SheetValue a2 = ARG_VALUE(2);
        int col_index = dbl_to_int(to_number(&a2));
        sheet_value_free(&a2);
        int target = resolve_sheet_index(wb, &range->cell.sheet_name, sheet);
        if (target < 0) {
            sheet_value_free(&lookup);
            return make_error_value(SHEET_ERR_REF);
        }
        int r0 = min_int(range->cell.row, range->range_end.row);
        int r1 = min_int(max_int(range->cell.row, range->range_end.row), wb->sheets.items[target].max_row);
        int c0 = min_int(range->cell.col, range->range_end.col);
        for (int r = r0; r <= r1; r++) {
            SheetValue key = evaluate(wb, target, r, c0);
            const bool eq = values_equal(&key, &lookup);
            sheet_value_free(&key);
            if (eq) {
                sheet_value_free(&lookup);
                return evaluate(wb, target, r, wrap_sub(wrap_add(c0, col_index), 1));
            }
        }
        sheet_value_free(&lookup);
        return make_error_value(SHEET_ERR_NA);
    }
#undef ARG_VALUE
    return make_error_value(SHEET_ERR_NAME);  // unknown function
}

/**
 * @brief Recursively evaluates one formula AST node to its value (literals, cell/range refs, unary/binary ops, function calls).
 * @param wb Workbook to evaluate against.
 * @param sheet Index of the sheet the containing formula lives on.
 * @param node AST node to evaluate.
 * @return The node's computed value, or an error value if a subexpression failed or the node kind is unhandled.
 */
static SheetValue eval_node(Workbook *wb, int sheet, const FormulaAst *node) {
    switch (node->kind) {
    case FORMULA_NUMBER: return make_number_value(node->number);
    case FORMULA_STRING: return make_text_value(str_view(&node->text));
    case FORMULA_BOOL: return make_bool_value(node->boolean);
    case FORMULA_CELL_REF: return eval_cell_ref(wb, sheet, &node->cell);
    case FORMULA_RANGE:
        // A bare range where a single value is expected (e.g. "=A1:A5"
        // typed directly, or passed to a function with no special
        // Range handling) resolves to its top-left cell -- close
        // enough to Excel's own "implicit intersection" fallback for
        // v1 without real intersect-with-the-current-row logic.
        return eval_cell_ref(wb, sheet, &node->cell);
    case FORMULA_UNARY_OP: {
        SheetValue v = eval_node(wb, sheet, node->lhs);
        if (is_error_value(&v)) return v;
        const double x = to_number(&v);
        sheet_value_free(&v);
        return node->op == FORMULA_NEG ? make_number_value(-x) : make_error_value(SHEET_ERR_VALUE);
    }
    case FORMULA_BINARY_OP: {
        SheetValue l = eval_node(wb, sheet, node->lhs);
        if (is_error_value(&l)) return l;
        SheetValue r = eval_node(wb, sheet, node->rhs);
        if (is_error_value(&r)) {
            sheet_value_free(&l);
            return r;
        }
        SheetValue out;
        switch (node->op) {
        case FORMULA_ADD: out = make_number_value(to_number(&l) + to_number(&r)); break;
        case FORMULA_SUB: out = make_number_value(to_number(&l) - to_number(&r)); break;
        case FORMULA_MUL: out = make_number_value(to_number(&l) * to_number(&r)); break;
        case FORMULA_DIV: {
            double rn = to_number(&r);
            out = rn == 0.0 ? make_error_value(SHEET_ERR_DIV_ZERO) : make_number_value(to_number(&l) / rn);
            break;
        }
        case FORMULA_POW: out = make_number_value(pow(to_number(&l), to_number(&r))); break;
        case FORMULA_CONCAT: {
            Str t = to_text(&l), u = to_text(&r);
            str_append(&t, str_view(&u));
            str_free(&u);
            out = make_text_value_take(t);
            break;
        }
        case FORMULA_EQ: out = make_bool_value(values_equal(&l, &r)); break;
        case FORMULA_NE: out = make_bool_value(!values_equal(&l, &r)); break;
        case FORMULA_LT: out = make_bool_value(compare_values(&l, &r) < 0); break;
        case FORMULA_GT: out = make_bool_value(compare_values(&l, &r) > 0); break;
        case FORMULA_LE: out = make_bool_value(compare_values(&l, &r) <= 0); break;
        case FORMULA_GE: out = make_bool_value(compare_values(&l, &r) >= 0); break;
        default: out = make_error_value(SHEET_ERR_VALUE); break;
        }
        sheet_value_free(&l);
        sheet_value_free(&r);
        return out;
    }
    case FORMULA_FUNCTION_CALL: return call_function(wb, sheet, node);
    }
    return make_error_value(SHEET_ERR_VALUE);
}

void sheet_evaluate_cell(Workbook *wb, int sheet, int row, int col, SheetValue *out) {
    if (sheet < 0 || sheet >= (int)wb->sheets.len) {
        *out = make_error_value(SHEET_ERR_REF);
        return;
    }
    // Looked up (never inserted): sheet_evaluate_cell is the one place in
    // this file that needs write access to an *existing* cell's cache
    // without ever inserting one that isn't there (a truly untouched cell
    // short-circuits to Empty below, no map mutation at all) -- see
    // sheet_find_cell's own comment on why range-consuming functions
    // depend on that guarantee.
    Cell *cell = (Cell *)sheet_find_cell(&wb->sheets.items[sheet], row, col);
    if (!cell) {  // never touched -- nothing to compute or cache
        sheet_value_init(out);
        return;
    }
    if (cell->kind != SHEET_CELL_FORMULA || cell->computed_generation == wb->recalc_generation) {
        // A literal is always fresh, no eval needed; a formula may be memoized.
        sheet_value_copy(out, &cell->cached);
        return;
    }
    if (cell->evaluating) {
        // Does NOT stamp computed_generation -- a circular ref shouldn't
        // get permanently cached as circular; the edit that eventually
        // breaks the cycle already bumps recalc_generation on its own.
        *out = make_error_value(SHEET_ERR_CIRCULAR);
        return;
    }
    cell->evaluating = true;
    SheetValue result = eval_node(wb, sheet, cell->ast->root);
    cell->evaluating = false;
    sheet_value_free(&cell->cached);
    sheet_value_copy(&cell->cached, &result);
    cell->computed_generation = wb->recalc_generation;
    *out = result;
}

// ============================================================================
// CSV
// ============================================================================

typedef struct CsvState {
    Workbook *out;
    int row, col;
    Str field;
} CsvState;

/**
 * @brief Writes the current field buffer into cell (row,col) if non-empty, then advances to the next column.
 */
static void csv_commit_field(CsvState *st) {
    if (st->field.len) sheet_set_cell_raw(st->out, 0, st->row, st->col, str_view(&st->field));
    st->col++;
    str_clear(&st->field);
}

/**
 * @brief Commits the current field, then advances to the next row and resets the column to 0.
 */
static void csv_commit_row(CsvState *st) {
    csv_commit_field(st);
    st->row++;
    st->col = 0;
}

bool sheet_load_csv(const unsigned char *bytes, size_t len, Workbook *out, Str *error) {
    (void)error;  // CSV parsing can't structurally fail -- any byte sequence is a valid (if odd) CSV
    sheet_workbook_clear_sheets(out);
    str_set(&out->source_format, SV_LIT("csv"));
    sheet_workbook_add_sheet(out, SV_LIT("Sheet1"));

    const char *text = (const char *)bytes;
    {
        const char *nl = len ? (const char *)memchr(text, '\n', len) : NULL;
        str_set(&out->csv_eol, (nl && nl > text && nl[-1] == '\r') ? SV_LIT("\r\n") : SV_LIT("\n"));
    }
    size_t i = 0, n = len;
    CsvState st = {out, 0, 0, STR_INIT};
    bool in_quotes = false;

    while (i < n) {
        char c = text[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < n && text[i + 1] == '"') {
                    str_push(&st.field, '"');
                    i += 2;
                    continue;
                }
                in_quotes = false;
                i++;
                continue;
            }
            str_push(&st.field, c);
            i++;
            continue;
        }
        if (c == '"' && st.field.len == 0) {
            in_quotes = true;
            i++;
            continue;
        }
        if (c == ',') {
            csv_commit_field(&st);
            i++;
            continue;
        }
        if (c == '\r') {
            i++;
            continue;
        }
        if (c == '\n') {
            csv_commit_row(&st);
            i++;
            continue;
        }
        str_push(&st.field, c);
        i++;
    }
    if (st.field.len || st.col > 0) csv_commit_row(&st);  // trailing row with no final newline
    str_free(&st.field);
    return true;
}

Str sheet_csv_escape_field(StrView s) {
    bool needs = false;
    for (size_t i = 0; i < s.len && !needs; i++) needs = s.ptr[i] == ',' || s.ptr[i] == '"' || s.ptr[i] == '\n' || s.ptr[i] == '\r';
    if (!needs) return str_from(s);
    Str q = str_from_cstr("\"");
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '"') str_append_cstr(&q, "\"\"");
        else str_push(&q, s.ptr[i]);
    }
    str_push(&q, '"');
    return q;
}

Str sheet_csv_cell_text(Workbook *wb, int sheet, int row, int col) {
    if (sheet < 0 || (size_t)sheet >= wb->sheets.len) return (Str)STR_INIT;
    const Cell *cell = sheet_find_cell(&wb->sheets.items[sheet], row, col);
    if (!cell) return (Str)STR_INIT;
    // A literal is written back as the text it was read as: its formatted
    // value would turn "19.00" into "19" and a zip code "01234" into
    // "1234". Only a formula -- which CSV cannot hold -- becomes its result.
    if (cell->kind != SHEET_CELL_FORMULA) return str_from(str_view(&cell->raw));
    SheetValue v;
    sheet_evaluate_cell(wb, sheet, row, col, &v);
    Str s = sheet_format_value(&v);
    sheet_value_free(&v);
    return s;
}

bool sheet_save_csv(Workbook *wb, Str *out, Str *error) {
    if (wb->sheets.len == 0) {
        str_set(error, SV_LIT("workbook has no sheets"));
        return false;
    }
    Str ss = STR_INIT;
    // CSV is single-sheet by construction.
    for (int r = 0; r <= wb->sheets.items[0].max_row; r++) {
        for (int c = 0; c <= wb->sheets.items[0].max_col; c++) {
            if (c > 0) str_push(&ss, ',');
            if (sheet_find_cell(&wb->sheets.items[0], r, c)) {
                Str t = sheet_csv_cell_text(wb, 0, r, c);
                Str e = sheet_csv_escape_field(str_view(&t));
                str_append(&ss, str_view(&e));
                str_free(&e);
                str_free(&t);
            }
        }
        str_append(&ss, str_view(&wb->csv_eol));
    }
    str_free(out);
    *out = ss;
    return true;
}

// XLSX (src/sheet_xlsx.c) and ODS (src/sheet_ods.c) load/save live in
// their own files -- same reasoning as office_doc.c/office_odt.c
// staying separate -- declared in sheet_doc.h, implemented there.
