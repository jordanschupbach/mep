// Windowless test for sheet_view.c: the display-order model (filter +
// sort + frozen header rows), the geometry both Editor::ResizeSheetViewport
// and main.cpp's grid renderer read, the column stats, find-in-grid, and
// the apply-order-to-data rewrite. CHECK(), never assert(): the Release
// build strips assert() entirely.
//
// Also the first test of any kind for the spreadsheet model -- sheet_doc.c
// and formula.c had none -- so a few cases here pin behaviour this file
// depends on rather than behaviour it owns (CSV load, evaluated-value
// formatting, CSV save round trips).
#include "sheet_view.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static int max_int(int a, int b) { return a > b ? a : b; }

/**
 * @brief Loads CSV text into a single-sheet Workbook the way opening a .csv does.
 * @param wb Receives the parsed workbook (initialised here; the caller frees it).
 * @param csv The file contents.
 */
static void load_csv(Workbook *wb, const char *csv) {
    sheet_workbook_init(wb);
    Str error = STR_INIT;
    const bool ok = sheet_load_csv((const unsigned char *)csv, strlen(csv), wb, &error);
    str_free(&error);
    CHECK(ok);
    CHECK(wb->sheets.len == 1);
}

/**
 * @brief Returns a cell's displayed text, as the grid and the sort/filter code see it.
 * @param wb Workbook to read.
 * @param row Zero-based row.
 * @param col Zero-based column.
 * @return The formatted value (caller frees).
 */
static Str text(Workbook *wb, int row, int col) {
    SheetValue v;
    sheet_evaluate_cell(wb, 0, row, col, &v);
    Str s = sheet_format_value(&v);
    sheet_value_free(&v);
    return s;
}

/** @brief Whether the cell's displayed text is `want`. */
static bool text_is(Workbook *wb, int row, int col, const char *want) {
    Str s = text(wb, row, col);
    const bool eq = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return eq;
}

/**
 * @brief Collects a column's displayed values in display order.
 * @param wb Workbook to read.
 * @param view View supplying the order.
 * @param col Column to read.
 * @param out Receives one string per display row (freed and refilled).
 */
static void column_in_display_order(Workbook *wb, const SheetView *view, int col, StrList *out) {
    strlist_free(out);
    for (int d = 0; d < sheet_display_count(view); d++) {
        Str s = text(wb, sheet_row_at_display(view, d), col);
        strlist_push(out, str_view(&s));
        str_free(&s);
    }
}

/** @brief Whether item `i` of `l` is `want`. */
static bool at_is(const StrList *l, size_t i, const char *want) { return sv_eq_cstr(str_view(&l->items[i]), want); }

/** @brief Whether two string lists are equal element by element. */
static bool lists_equal(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

/** @brief Whether `l` holds exactly the `n` ints that follow. */
static bool ints_are(const SheetIntList *l, size_t n, ...) {
    bool eq = l->len == n;
    va_list ap;
    va_start(ap, n);
    for (size_t i = 0; i < n; i++) {
        const int want = va_arg(ap, int);
        if (eq && l->items[i] != want) eq = false;
    }
    va_end(ap);
    return eq;
}

/** @brief sheet_layout_cell_text's lines, compared against the `n` C strings that follow. */
static bool layout_is(const char *s, int max_cols, int max_lines, size_t n, ...) {
    StrList l = STRLIST_INIT;
    sheet_layout_cell_text(sv_from_cstr(s), max_cols, max_lines, &l);
    bool eq = l.len == n;
    va_list ap;
    va_start(ap, n);
    for (size_t i = 0; i < n; i++) {
        const char *want = va_arg(ap, const char *);
        if (eq && !at_is(&l, i, want)) eq = false;
    }
    va_end(ap);
    strlist_free(&l);
    return eq;
}

/** @brief Appends a copy of `f` to the view's filters (what push_back of a copy did). */
static void push_filter(SheetView *v, const SheetFilter *f) {
    SheetFilter copy;
    sheet_filter_init(&copy);
    sheet_filter_assign(&copy, f);
    array_push(&v->filters, copy);
}

/** @brief Removes every filter from the view. */
static void clear_filters(SheetView *v) {
    for (size_t i = 0; i < v->filters.len; i++) sheet_filter_free(&v->filters.items[i]);
    v->filters.len = 0;
}

/** @brief A filter on `col` with `op` and `value`, pushed onto the view. */
static void add_filter(SheetView *v, int col, SheetFilterKind op, const char *value) {
    SheetFilter f;
    sheet_filter_init(&f);
    f.col = col;
    f.op = op;
    str_set(&f.value, sv_from_cstr(value));
    push_filter(v, &f);
    sheet_filter_free(&f);
}

static SheetSort make_sort(int col, SheetSortMode kind, bool descending) {
    SheetSort s;
    s.col = col;
    s.kind = kind;
    s.descending = descending;
    return s;
}

/** @brief Whether the view's summary is `want`. */
static bool summary_is(const SheetView *v, const char *want) {
    Str s = sheet_view_summary(v);
    const bool eq = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return eq;
}

static bool find_next(Workbook *wb, const SheetView *v, const char *query, bool ignore_case, int from_disp, int from_col,
                      bool forward, int *out_disp, int *out_col) {
    return sheet_find_next(wb, 0, v, sv_from_cstr(query), ignore_case, from_disp, from_col, forward, out_disp, out_col);
}

static bool block_csv_is(Workbook *wb, const int *rows, size_t nrows, int c0, int c1, const char *want) {
    Str s = sheet_block_to_csv(wb, 0, rows, nrows, c0, c1);
    const bool eq = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return eq;
}

static bool looks_like_header(const char *csv) {
    Workbook wb;
    load_csv(&wb, csv);
    const bool r = sheet_looks_like_header(&wb.sheets.items[0]);
    sheet_workbook_free(&wb);
    return r;
}

static bool parse_col(const char *s, int *col) { return sheet_parse_column_arg(sv_from_cstr(s), col); }
static bool parse_op(const char *s, SheetFilterKind *op) { return sheet_parse_filter_op(sv_from_cstr(s), op); }

// name,qty,note -- deliberately mixed: repeated sort keys (for stability),
// a blank, text in a numeric column, and values to filter on.
static const char *kFruit =
    "name,qty,note\n"
    "cherry,10,red\n"
    "apple,2,green\n"
    "Banana,2,yellow\n"
    "date,,brown\n"
    "elderberry,n/a,purple\n"
    "fig,30,green\n";

// ============================================================================
// Fixture sanity -- what the rest of the file assumes about CSV loading
// ============================================================================

static void TestFixtureShape(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    const Sheet *sh = &wb.sheets.items[0];
    CHECK(sh->max_row == 6);  // header + 6 data rows, zero-based high-water mark
    CHECK(sh->max_col == 2);
    CHECK(text_is(&wb, 0, 0, "name"));
    CHECK(text_is(&wb, 1, 1, "10"));
    // sheet_load_csv never stores an empty field, so a blank cell is a
    // NULL rather than an empty Cell. Everything below has to treat
    // that as Empty, not as "skip this row".
    CHECK(sheet_find_cell(sh, 4, 1) == NULL);
    CHECK(text_is(&wb, 4, 1, ""));
    sheet_workbook_free(&wb);
}

// ============================================================================
// Sorting
// ============================================================================

static void TestSortTextAscDesc(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;  // the header row is not data
    v.sort = make_sort(0, SHEET_SORT_TEXT, false);
    sheet_rebuild_order(&v, &wb, 0);
    StrList names = STRLIST_INIT;
    column_in_display_order(&wb, &v, 0, &names);
    // Case-insensitive: "Banana" sorts between "apple" and "cherry", not
    // ahead of both the way a byte comparison would put it.
    CHECK(names.len == 7);
    CHECK(at_is(&names, 0, "name"));  // frozen, still first
    CHECK(at_is(&names, 1, "apple"));
    CHECK(at_is(&names, 2, "Banana"));
    CHECK(at_is(&names, 3, "cherry"));
    CHECK(at_is(&names, 4, "date"));
    CHECK(at_is(&names, 5, "elderberry"));
    CHECK(at_is(&names, 6, "fig"));

    v.sort.descending = true;
    sheet_rebuild_order(&v, &wb, 0);
    column_in_display_order(&wb, &v, 0, &names);
    CHECK(at_is(&names, 0, "name"));
    CHECK(at_is(&names, 1, "fig"));
    CHECK(at_is(&names, 6, "apple"));
    strlist_free(&names);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestSortNumericAndBlanksLast(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.sort = make_sort(1, SHEET_SORT_NUMBER, false);
    sheet_rebuild_order(&v, &wb, 0);
    StrList qty = STRLIST_INIT;
    column_in_display_order(&wb, &v, 1, &qty);
    CHECK(at_is(&qty, 0, "qty"));
    CHECK(at_is(&qty, 1, "2"));
    CHECK(at_is(&qty, 2, "2"));
    CHECK(at_is(&qty, 3, "10"));  // numeric, not the "10" < "2" a text sort gives
    CHECK(at_is(&qty, 4, "30"));
    CHECK(at_is(&qty, 5, "n/a"));  // non-numeric text sorts after every number
    CHECK(qty.items[6].len == 0);  // blanks last

    v.sort.descending = true;
    sheet_rebuild_order(&v, &wb, 0);
    column_in_display_order(&wb, &v, 1, &qty);
    CHECK(at_is(&qty, 1, "n/a"));
    CHECK(at_is(&qty, 2, "30"));
    CHECK(at_is(&qty, 3, "10"));
    // Blanks stay at the BOTTOM when the sort reverses. Reversing them
    // with everything else would fill the first screen of a descending
    // sort with empty rows, which is never what was being looked for.
    CHECK(qty.items[6].len == 0);
    strlist_free(&qty);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestSortTextVsNumericDiffer(void) {
    Workbook wb;
    load_csv(&wb, "a\n2\n10\n1\n");
    SheetView v;
    sheet_view_init(&v);
    v.sort = make_sort(0, SHEET_SORT_NUMBER, false);
    sheet_rebuild_order(&v, &wb, 0);
    StrList got = STRLIST_INIT;
    column_in_display_order(&wb, &v, 0, &got);
    CHECK(at_is(&got, 0, "1"));
    CHECK(at_is(&got, 1, "2"));
    CHECK(at_is(&got, 2, "10"));
    CHECK(at_is(&got, 3, "a"));

    v.sort.kind = SHEET_SORT_TEXT;
    sheet_rebuild_order(&v, &wb, 0);
    column_in_display_order(&wb, &v, 0, &got);
    CHECK(at_is(&got, 0, "1"));
    CHECK(at_is(&got, 1, "10"));  // lexical: "10" before "2"
    CHECK(at_is(&got, 2, "2"));
    CHECK(at_is(&got, 3, "a"));
    strlist_free(&got);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestSortAutoDetect(void) {
    // A majority-numeric column sorts numerically even with a stray
    // non-number in it -- a real price column has an "n/a" or two, and
    // falling back to string order for the whole column because of one
    // of them is worse than sorting it after the numbers.
    Workbook wb;
    load_csv(&wb, "v\n10\n9\nn/a\n2\n");
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.sort = make_sort(0, SHEET_SORT_AUTO, false);
    sheet_rebuild_order(&v, &wb, 0);
    StrList got = STRLIST_INIT;
    column_in_display_order(&wb, &v, 0, &got);
    CHECK(at_is(&got, 1, "2"));
    CHECK(at_is(&got, 2, "9"));
    CHECK(at_is(&got, 3, "10"));
    CHECK(at_is(&got, 4, "n/a"));

    // A majority-text column sorts as text.
    Workbook wb2;
    load_csv(&wb2, "v\npear\nplum\n7\nfig\n");
    SheetView v2;
    sheet_view_init(&v2);
    v2.freeze_rows = 1;
    v2.sort = make_sort(0, SHEET_SORT_AUTO, false);
    sheet_rebuild_order(&v2, &wb2, 0);
    StrList got2 = STRLIST_INIT;
    column_in_display_order(&wb2, &v2, 0, &got2);
    CHECK(at_is(&got2, 1, "7"));  // "7" < "fig" lexically
    CHECK(at_is(&got2, 2, "fig"));
    CHECK(at_is(&got2, 3, "pear"));
    CHECK(at_is(&got2, 4, "plum"));
    strlist_free(&got2);
    sheet_view_free(&v2);
    sheet_workbook_free(&wb2);
    strlist_free(&got);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestSortIsStable(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.sort = make_sort(1, SHEET_SORT_NUMBER, false);
    sheet_rebuild_order(&v, &wb, 0);
    // Two rows tie at qty 2: apple (sheet row 2) and Banana (row 3).
    // The stable sort must keep them in that order, so sorting is repeatable
    // and sorting by one column then another gives a predictable result.
    CHECK(sheet_row_at_display(&v, 1) == 2);
    CHECK(sheet_row_at_display(&v, 2) == 3);

    // Descending must not reverse ties either -- only the key order.
    v.sort.descending = true;
    sheet_rebuild_order(&v, &wb, 0);
    int d_apple = sheet_display_of_row(&v, 2);
    int d_banana = sheet_display_of_row(&v, 3);
    CHECK(d_apple + 1 == d_banana);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestSortByEvaluatedValue(void) {
    // A formula sorts by its result, which is what the grid shows.
    Workbook wb;
    load_csv(&wb, "v\n5\n1\n");
    sheet_set_cell_raw(&wb, 0, 3, 0, SV_LIT("=1+1"));
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.sort = make_sort(0, SHEET_SORT_NUMBER, false);
    sheet_rebuild_order(&v, &wb, 0);
    StrList got = STRLIST_INIT;
    column_in_display_order(&wb, &v, 0, &got);
    CHECK(at_is(&got, 1, "1"));
    CHECK(at_is(&got, 2, "2"));  // the formula, as its value -- not as "=1+1"
    CHECK(at_is(&got, 3, "5"));
    strlist_free(&got);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

// ============================================================================
// Filtering
// ============================================================================

/** @brief Replaces the view's filters with one (`op` on `col` against `arg`), rebuilds, and reads column 0. */
static void only(SheetView *v, Workbook *wb, SheetFilterKind op, int col, const char *arg, StrList *out) {
    clear_filters(v);
    add_filter(v, col, op, arg);
    sheet_rebuild_order(v, wb, 0);
    column_in_display_order(wb, v, 0, out);
}

static void TestFilterOps(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;

    // Case-insensitive throughout: a filter the user typed by hand should
    // not miss "Banana" because they typed "banana".
    StrList got = STRLIST_INIT;
    only(&v, &wb, SHEET_FILTER_EQUALS, 0, "banana", &got);
    CHECK(got.len == 2);  // the frozen header plus the match
    CHECK(at_is(&got, 1, "Banana"));

    only(&v, &wb, SHEET_FILTER_CONTAINS, 2, "green", &got);
    CHECK(got.len == 3);
    CHECK(at_is(&got, 1, "apple"));
    CHECK(at_is(&got, 2, "fig"));

    only(&v, &wb, SHEET_FILTER_NOT_CONTAINS, 2, "green", &got);
    CHECK(got.len == 5);

    only(&v, &wb, SHEET_FILTER_NOT_EQUALS, 0, "fig", &got);
    CHECK(got.len == 6);

    // Empty/NonEmpty against a cell sheet_load_csv never stored.
    only(&v, &wb, SHEET_FILTER_EMPTY, 1, "", &got);
    CHECK(got.len == 2);
    CHECK(at_is(&got, 1, "date"));

    only(&v, &wb, SHEET_FILTER_NON_EMPTY, 1, "", &got);
    CHECK(got.len == 6);

    // A numeric threshold is a numeric question: "n/a" and the blank do
    // NOT come back, even though "n/a" > "5" as text.
    only(&v, &wb, SHEET_FILTER_GREATER, 1, "5", &got);
    CHECK(got.len == 3);
    CHECK(at_is(&got, 1, "cherry"));  // 10
    CHECK(at_is(&got, 2, "fig"));     // 30

    only(&v, &wb, SHEET_FILTER_LESS, 1, "5", &got);
    CHECK(got.len == 3);  // the two 2s, and neither "n/a" nor the blank

    // A non-numeric threshold is a lexical question, so a text column
    // still filters instead of silently matching nothing.
    only(&v, &wb, SHEET_FILTER_GREATER, 0, "date", &got);
    CHECK(got.len == 3);
    CHECK(at_is(&got, 1, "elderberry"));
    CHECK(at_is(&got, 2, "fig"));

    only(&v, &wb, SHEET_FILTER_REGEX, 0, "^[ab]", &got);
    CHECK(got.len == 3);
    CHECK(at_is(&got, 1, "apple"));
    CHECK(at_is(&got, 2, "Banana"));

    // A pattern that cannot compile must reject everything rather than
    // crash or silently match everything.
    only(&v, &wb, SHEET_FILTER_REGEX, 0, "([unclosed", &got);
    CHECK(got.len == 1);  // header only

    clear_filters(&v);
    SheetFilter one_of;
    sheet_filter_init(&one_of);
    one_of.col = 0;
    one_of.op = SHEET_FILTER_ONE_OF;
    strlist_push_cstr(&one_of.values, "fig");
    strlist_push_cstr(&one_of.values, "DATE");
    push_filter(&v, &one_of);
    sheet_rebuild_order(&v, &wb, 0);
    column_in_display_order(&wb, &v, 0, &got);
    CHECK(got.len == 3);
    CHECK(at_is(&got, 1, "date"));
    CHECK(at_is(&got, 2, "fig"));
    sheet_filter_free(&one_of);
    strlist_free(&got);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestFiltersAndTogether(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "green");
    add_filter(&v, 1, SHEET_FILTER_GREATER, "5");
    sheet_rebuild_order(&v, &wb, 0);
    StrList got = STRLIST_INIT;
    column_in_display_order(&wb, &v, 0, &got);
    CHECK(got.len == 2);
    CHECK(at_is(&got, 1, "fig"));  // green AND qty > 5
    CHECK(v.visible_rows == 2);
    CHECK(v.total_rows == 7);
    strlist_free(&got);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestFilterComposedWithSort(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    add_filter(&v, 1, SHEET_FILTER_NON_EMPTY, "");
    v.sort = make_sort(1, SHEET_SORT_NUMBER, true);
    sheet_rebuild_order(&v, &wb, 0);
    StrList qty = STRLIST_INIT;
    column_in_display_order(&wb, &v, 1, &qty);
    CHECK(qty.len == 6);
    CHECK(at_is(&qty, 0, "qty"));
    CHECK(at_is(&qty, 1, "n/a"));
    CHECK(at_is(&qty, 2, "30"));
    CHECK(at_is(&qty, 5, "2"));
    strlist_free(&qty);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestFrozenRowsNeverFiltered(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    add_filter(&v, 0, SHEET_FILTER_EQUALS, "nothing matches this");
    sheet_rebuild_order(&v, &wb, 0);
    // The header row survives a filter that matches nothing: it is not
    // data, so it is not subject to the predicate.
    CHECK(sheet_display_count(&v) == 1);
    CHECK(sheet_row_at_display(&v, 0) == 0);
    CHECK(v.visible_rows == 1);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

// ============================================================================
// Display-order mapping
// ============================================================================

static void TestOrderMappingIsBijective(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "e");  // red, green, yellow, purple -- not brown
    v.sort = make_sort(0, SHEET_SORT_TEXT, false);
    sheet_rebuild_order(&v, &wb, 0);

    for (int d = 0; d < sheet_display_count(&v); d++) {
        const int row = sheet_row_at_display(&v, d);
        CHECK(row >= 0);
        CHECK(sheet_display_of_row(&v, row) == d);
    }
    // "date" (brown) is filtered out and must map to nothing.
    CHECK(sheet_display_of_row(&v, 4) == -1);
    CHECK(sheet_row_at_display(&v, sheet_display_count(&v)) == -1);
    CHECK(sheet_row_at_display(&v, -1) == -1);
    CHECK(sheet_display_of_row(&v, 999) == -1);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestIdentityOrderWhenUnsortedUnfiltered(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    CHECK(sheet_display_count(&v) == 7);
    for (int d = 0; d < 7; d++) CHECK(sheet_row_at_display(&v, d) == d);
    CHECK(v.visible_rows == v.total_rows);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestNearestVisibleDisplay(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "green");  // keeps rows 2 (apple) and 6 (fig)
    sheet_rebuild_order(&v, &wb, 0);
    CHECK(sheet_display_count(&v) == 3);

    // A visible row maps to itself.
    CHECK(sheet_nearest_visible_display(&v, 2) == sheet_display_of_row(&v, 2));
    // A hidden row lands on the next visible row *after* it, so the
    // cursor keeps moving the way the user was already going.
    CHECK(sheet_row_at_display(&v, sheet_nearest_visible_display(&v, 3)) == 6);
    // Nothing after it -- fall back to the previous visible row.
    CHECK(sheet_row_at_display(&v, sheet_nearest_visible_display(&v, 5)) == 6);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestVisualRangeUsesDisplayOrder(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "green");  // rows 2 and 6 only
    sheet_rebuild_order(&v, &wb, 0);

    // A selection from apple (row 2) to fig (row 6) covers exactly the
    // two visible rows -- NOT rows 3, 4 and 5, which are hidden. Sheet-row
    // arithmetic would sweep those in, and `x` would clear data that was
    // never on screen.
    CHECK(sheet_display_range_contains(&v, 2, 6, 2));
    CHECK(sheet_display_range_contains(&v, 2, 6, 6));
    CHECK(!sheet_display_range_contains(&v, 2, 6, 3));
    CHECK(!sheet_display_range_contains(&v, 2, 6, 4));
    CHECK(!sheet_display_range_contains(&v, 2, 6, 5));
    // Order of the endpoints must not matter.
    CHECK(sheet_display_range_contains(&v, 6, 2, 2));
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

// ============================================================================
// Geometry
// ============================================================================

static void TestWidthHeightClamps(void) {
    SheetView v;
    sheet_view_init(&v);
    CHECK(sheet_stored_col_width(&v, 0) == kSheetColWidth);
    sheet_set_col_width(&v, 0, 5);
    CHECK(sheet_stored_col_width(&v, 0) == kSheetMinColWidth);
    sheet_set_col_width(&v, 0, 99999);
    CHECK(sheet_stored_col_width(&v, 0) == kSheetMaxColWidth);
    sheet_set_col_width(&v, 0, 140);
    CHECK(sheet_stored_col_width(&v, 0) == 140);

    sheet_set_row_height(&v, 3, 1);
    CHECK(sheet_stored_row_height(&v, 3) == kSheetMinRowHeight);
    sheet_set_row_height(&v, 3, 60);
    CHECK(sheet_stored_row_height(&v, 3) == 60);
    // A negative index is ignored rather than stored and later read back
    // for a cell that cannot exist.
    sheet_set_col_width(&v, -1, 100);
    CHECK(intmap_get(&v.col_w, (uint64_t)(int64_t)-1) == NULL);
    sheet_view_free(&v);
}

static void TestZoomScalesGeometry(void) {
    SheetView v;
    sheet_view_init(&v);
    SheetGeom g1 = sheet_make_geom(&v, 1.0f);
    SheetGeom g2 = sheet_make_geom(&v, 2.0f);
    CHECK(sheet_col_width(&g1, 0) == kSheetColWidth);
    CHECK(sheet_col_width(&g2, 0) == kSheetColWidth * 2);
    CHECK(sheet_row_height(&g2, 0) == kSheetRowHeight * 2);
    // Overrides scale too, so zooming a resized column keeps its
    // proportion instead of snapping back to the default.
    sheet_set_col_width(&v, 0, 140);
    CHECK(sheet_col_width(&g2, 0) == 280);
    // Out-of-range zoom is clamped, never applied raw.
    CHECK(sheet_clamp_zoom(100.0f) == kSheetMaxZoom);
    CHECK(sheet_clamp_zoom(0.0f) == kSheetMinZoom);
    CHECK(sheet_make_geom(&v, 99.0f).zoom == kSheetMaxZoom);
    sheet_view_free(&v);
}

static void TestFontFloorRaisesRowHeight(void) {
    SheetView v;
    sheet_view_init(&v);
    // A large editor font with no sheet zoom: the geometric 22px row
    // would clip the glyphs, so the measured line height floors it.
    v.font_line_height = 40.0f;
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    CHECK(sheet_row_height(&g, 0) == 40 + 2 * kSheetCellPadY);
    // The floor is in rendered pixels, so it is not scaled a second time
    // by the zoom -- but a zoom big enough to exceed it still wins.
    SheetGeom g3 = sheet_make_geom(&v, 3.0f);
    CHECK(sheet_row_height(&g3, 0) == kSheetRowHeight * 3);
    // The stored (unzoomed) value stays free of the floor, so a
    // round trip through the setter cannot creep upwards.
    CHECK(sheet_stored_row_height(&v, 0) == kSheetRowHeight);
    sheet_view_free(&v);
}

static void TestOffsetsAndHitTestRoundTrip(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    sheet_set_col_width(&v, 1, 200);
    sheet_set_row_height(&v, 2, 60);
    SheetGeom g = sheet_make_geom(&v, 1.0f);

    CHECK(sheet_col_offset_x(&g, 0, 0) == 0);
    CHECK(sheet_col_offset_x(&g, 0, 1) == kSheetColWidth);
    CHECK(sheet_col_offset_x(&g, 0, 2) == kSheetColWidth + 200);
    // Left of the scroll origin reads back negative, which is what lets
    // the renderer draw a partially-scrolled column without a special case.
    CHECK(sheet_col_offset_x(&g, 1, 0) == -kSheetColWidth);

    for (int c = 0; c < 4; c++) {
        CHECK(sheet_col_at_x(&g, 0, sheet_col_offset_x(&g, 0, c)) == c);
        CHECK(sheet_col_at_x(&g, 0, sheet_col_offset_x(&g, 0, c) + 1) == c);
    }
    for (int d = 0; d < sheet_display_count(&v); d++) {
        CHECK(sheet_display_at_y(&g, 0, sheet_row_offset_y(&g, 0, d)) == d);
    }
    // Row heights follow the SHEET row, so display index 2 is the row
    // that was made 60px tall.
    CHECK(sheet_display_row_height(&g, 2) == 60);
    CHECK(sheet_row_offset_y(&g, 0, 3) == kSheetRowHeight * 2 + 60);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestVisibleCountsMatchOldArithmeticWhenUniform(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    // With no overrides and zoom 1 the counts must agree with the
    // integer division the fixed-slot renderer used, so the refactor is
    // provably behaviour-preserving for an untouched sheet.
    for (int avail = 1; avail < 400; avail += 7) {
        const int rows = sheet_visible_rows(&g, avail, 0);
        const int expect = max_int(1, (avail + kSheetRowHeight - 1) / kSheetRowHeight);
        CHECK(rows == expect);
        const int cols = sheet_visible_cols(&g, avail, 0);
        const int expect_c = max_int(1, (avail + kSheetColWidth - 1) / kSheetColWidth);
        CHECK(cols == expect_c);
    }
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestVisibleRowsWithTallRow(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    sheet_set_row_height(&v, 1, 200);
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    // 300px of viewport holds the 200px row plus five 22px rows, not the
    // 13 rows a count-based estimate would claim.
    CHECK(sheet_visible_rows(&g, 300, 1) == 6);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestEdgeHitTest(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    // The grab zone straddles the boundary, so the pointer finds the edge
    // from either side -- a zone only on the right would make a column's
    // left-hand neighbour unresizable at its own right edge.
    CHECK(sheet_col_edge_at_x(&g, 0, kSheetColWidth, 4, 500) == 0);
    CHECK(sheet_col_edge_at_x(&g, 0, kSheetColWidth - 3, 4, 500) == 0);
    CHECK(sheet_col_edge_at_x(&g, 0, kSheetColWidth + 3, 4, 500) == 0);
    CHECK(sheet_col_edge_at_x(&g, 0, kSheetColWidth / 2, 4, 500) == -1);
    CHECK(sheet_col_edge_at_x(&g, 0, kSheetColWidth * 2, 4, 500) == 1);
    // Beyond the visible area there is no edge to grab.
    CHECK(sheet_col_edge_at_x(&g, 0, 5000, 4, 500) == -1);
    CHECK(sheet_display_edge_at_y(&g, 0, kSheetRowHeight, 4, 300) == 0);
    CHECK(sheet_display_edge_at_y(&g, 0, kSheetRowHeight / 2, 4, 300) == -1);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestMeasurePane(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    SheetPaneMetrics m = sheet_measure_pane(&g, 800, 400);
    CHECK(m.header_w == kSheetRowHeaderW);
    CHECK(m.col_header_h == kSheetRowHeight);
    CHECK(m.frozen_w == 0);
    CHECK(m.frozen_h == 0);
    CHECK(m.avail_w == 800 - kSheetRowHeaderW);
    CHECK(m.avail_h == 400 - kSheetRowHeight);

    v.freeze_rows = 1;
    v.freeze_cols = 1;
    sheet_rebuild_order(&v, &wb, 0);
    m = sheet_measure_pane(&g, 800, 400);
    CHECK(m.frozen_w == kSheetColWidth);
    CHECK(m.frozen_h == kSheetRowHeight);
    CHECK(m.avail_w == 800 - kSheetRowHeaderW - kSheetColWidth);
    CHECK(m.avail_h == 400 - kSheetRowHeight - kSheetRowHeight);

    // A freeze bigger than the pane must still leave something to scroll
    // in, or scroll-follow has nothing to work with and the rest of the
    // data becomes unreachable.
    v.freeze_rows = 50;
    v.freeze_cols = 50;
    sheet_rebuild_order(&v, &wb, 0);
    m = sheet_measure_pane(&g, 300, 200);
    CHECK(m.avail_w > 0);
    CHECK(m.avail_h > 0);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestFollowCursor(void) {
    Workbook wb;
    load_csv(&wb, "a,b,c,d,e,f,g,h,i,j,k,l\n1,2,3,4,5,6,7,8,9,10,11,12\n");
    for (int r = 2; r < 200; r++) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d", r);
        sheet_set_cell_raw(&wb, 0, r, 0, sv_from_cstr(buf));
    }
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    const int avail_h = 10 * kSheetRowHeight;
    const int avail_w = 3 * kSheetColWidth;

    int sd = 0, sc = 0;
    // A cursor already on screen must not move the scroll at all.
    sheet_follow_cursor(&g, &sd, &sc, 3, 1, avail_w, avail_h);
    CHECK(sd == 0);
    CHECK(sc == 0);

    // Jumping to the bottom brings the cursor onto the last visible row,
    // scrolling the minimum needed.
    sheet_follow_cursor(&g, &sd, &sc, 50, 0, avail_w, avail_h);
    CHECK(sd == 41);
    const int settled = sd;
    // Idempotent: the renderer calls this every frame.
    sheet_follow_cursor(&g, &sd, &sc, 50, 0, avail_w, avail_h);
    CHECK(sd == settled);

    // Back up, and the window follows the other way.
    sheet_follow_cursor(&g, &sd, &sc, 5, 0, avail_w, avail_h);
    CHECK(sd == 5);

    // Columns behave the same way.
    sheet_follow_cursor(&g, &sd, &sc, 5, 11, avail_w, avail_h);
    CHECK(sc == 9);
    sheet_follow_cursor(&g, &sd, &sc, 5, 0, avail_w, avail_h);
    CHECK(sc == 0);

    // A row taller than the viewport still gets shown rather than
    // scrolling forever looking for a fit.
    sheet_set_row_height(&v, 60, 400);
    sheet_follow_cursor(&g, &sd, &sc, 60, 0, avail_w, avail_h);
    CHECK(sd == 60);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestFollowCursorRespectsFreeze(void) {
    Workbook wb;
    load_csv(&wb, "h1,h2,h3\n");
    for (int r = 1; r < 100; r++) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d", r);
        sheet_set_cell_raw(&wb, 0, r, 0, sv_from_cstr(buf));
    }
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.freeze_cols = 1;
    sheet_rebuild_order(&v, &wb, 0);
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    int sd = 0, sc = 0;
    sheet_follow_cursor(&g, &sd, &sc, 0, 0, 200, 200);
    // The scroll origin can never enter the frozen band: those rows and
    // columns are drawn pinned, so scrolling them would show them twice.
    CHECK(sd == 1);
    CHECK(sc == 1);
    // A cursor inside the frozen band is always on screen -- nothing to
    // follow, and in particular no scrolling back to the top.
    sheet_follow_cursor(&g, &sd, &sc, 40, 0, 200, 200);
    const int after = sd;
    sheet_follow_cursor(&g, &sd, &sc, 0, 0, 200, 200);
    CHECK(sd == after);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

// ============================================================================
// Stats, distinct values, find
// ============================================================================

static void TestStats(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    sheet_rebuild_order(&v, &wb, 0);
    SheetColumnStats st = sheet_compute_stats(&wb, 0, &v, 1, 1, sheet_display_count(&v) - 1);
    CHECK(st.count == 6);
    CHECK(st.nonempty == 5);       // one blank
    CHECK(st.numeric == 4);        // 10, 2, 2, 30 -- "n/a" is not
    CHECK(st.distinct == 4);       // 10, 2, n/a, 30
    CHECK(st.sum == 44.0);
    CHECK(st.mean == 11.0);        // mean of the NUMERIC cells only
    CHECK(st.min == 2.0);
    CHECK(st.max == 30.0);

    // A text column reports the counts and leaves the arithmetic alone
    // rather than inventing a number for it.
    SheetColumnStats text_st = sheet_compute_stats(&wb, 0, &v, 0, 1, sheet_display_count(&v) - 1);
    CHECK(text_st.nonempty == 6);
    CHECK(text_st.numeric == 0);
    CHECK(text_st.sum == 0.0);
    CHECK(text_st.mean == 0.0);  // no division by zero

    // Over a filtered view, the stats describe what is on screen.
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "green");
    sheet_rebuild_order(&v, &wb, 0);
    SheetColumnStats filtered = sheet_compute_stats(&wb, 0, &v, 1, 1, sheet_display_count(&v) - 1);
    CHECK(filtered.count == 2);
    CHECK(filtered.sum == 32.0);  // apple 2 + fig 30

    // A sub-range of the display order, as Visual mode selects.
    SheetColumnStats one = sheet_compute_stats(&wb, 0, &v, 1, 1, 1);
    CHECK(one.count == 1);
    CHECK(one.sum == 2.0);
    // An inverted or out-of-bounds range is normalized, not read out of
    // bounds.
    SheetColumnStats flipped = sheet_compute_stats(&wb, 0, &v, 1, 99, -5);
    CHECK(flipped.count == sheet_display_count(&v));
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestDistinctValues(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    sheet_rebuild_order(&v, &wb, 0);
    bool truncated = true;
    SheetValueTallyList vals = {NULL, 0, 0};
    sheet_distinct_values(&wb, 0, &v, 2, 200, 0, &truncated, &vals);
    CHECK(!truncated);
    CHECK(vals.len == 5);  // green twice, plus red/yellow/brown/purple
    CHECK(sv_eq_cstr(str_view(&vals.items[0].value), "green"));
    CHECK(vals.items[0].count == 2);
    // Ties are broken by value so the checklist is stable across rebuilds
    // (a hash map walk is not).
    CHECK(sv_eq_cstr(str_view(&vals.items[1].value), "brown"));

    // The value cap reports itself rather than implying the list is whole.
    sheet_value_tally_list_free(&vals);
    sheet_distinct_values(&wb, 0, &v, 2, 2, 0, &truncated, &vals);
    CHECK(truncated);
    CHECK(vals.len == 2);

    // So does the row cap.
    sheet_value_tally_list_free(&vals);
    sheet_distinct_values(&wb, 0, &v, 2, 200, 2, &truncated, &vals);
    CHECK(truncated);

    // The header row is not a value: the frozen band is skipped.
    sheet_value_tally_list_free(&vals);
    sheet_distinct_values(&wb, 0, &v, 0, 200, 0, &truncated, &vals);
    for (size_t i = 0; i < vals.len; i++) CHECK(!sv_eq_cstr(str_view(&vals.items[i].value), "name"));
    sheet_value_tally_list_free(&vals);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestFindInGrid(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    sheet_rebuild_order(&v, &wb, 0);
    int d = -1, c = -1;
    CHECK(find_next(&wb, &v, "green", true, 0, 0, true, &d, &c));
    CHECK(sheet_row_at_display(&v, d) == 2);
    CHECK(c == 2);
    // `n` continues from the previous match and finds the second one.
    CHECK(find_next(&wb, &v, "green", true, d, c, true, &d, &c));
    CHECK(sheet_row_at_display(&v, d) == 6);
    // And wraps back around to the first.
    CHECK(find_next(&wb, &v, "green", true, d, c, true, &d, &c));
    CHECK(sheet_row_at_display(&v, d) == 2);
    // Backwards.
    CHECK(find_next(&wb, &v, "green", true, d, c, false, &d, &c));
    CHECK(sheet_row_at_display(&v, d) == 6);

    // Case sensitivity is honoured in both directions.
    CHECK(find_next(&wb, &v, "BANANA", true, 0, 0, true, &d, &c));
    CHECK(!find_next(&wb, &v, "BANANA", false, 0, 0, true, &d, &c));
    CHECK(find_next(&wb, &v, "Banana", false, 0, 0, true, &d, &c));
    CHECK(!find_next(&wb, &v, "no such value", true, 0, 0, true, &d, &c));
    CHECK(!find_next(&wb, &v, "", true, 0, 0, true, &d, &c));

    // A hidden row's contents are not findable -- which is the point of
    // filtering, and avoids jumping the cursor to an invisible cell.
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "green");
    sheet_rebuild_order(&v, &wb, 0);
    CHECK(!find_next(&wb, &v, "cherry", true, 0, 0, true, &d, &c));
    CHECK(find_next(&wb, &v, "fig", true, 0, 0, true, &d, &c));
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

// ============================================================================
// Apply order to data
// ============================================================================

static void TestSortDoesNotTouchTheFile(void) {
    Workbook plain;
    load_csv(&plain, kFruit);
    Str before = STR_INIT, error = STR_INIT;
    CHECK(sheet_save_csv(&plain, &before, &error));

    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.sort = make_sort(0, SHEET_SORT_TEXT, true);
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "green");
    sheet_rebuild_order(&v, &wb, 0);
    CHECK(sheet_display_count(&v) == 3);

    Str after = STR_INIT;
    CHECK(sheet_save_csv(&wb, &after, &error));
    // The whole non-destructive guarantee, pinned: sorted six ways and
    // filtered down to three rows, the file still saves byte-identically.
    CHECK(sv_eq(str_view(&after), str_view(&before)));
    str_free(&after);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
    str_free(&before);
    str_free(&error);
    sheet_workbook_free(&plain);
}

static void TestApplyOrderToData(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.sort = make_sort(0, SHEET_SORT_TEXT, false);
    sheet_rebuild_order(&v, &wb, 0);
    StrList wanted = STRLIST_INIT;
    column_in_display_order(&wb, &v, 0, &wanted);

    SheetApplyResult res = sheet_apply_order_to_data(&wb, 0, &v);
    CHECK(res.changed);
    CHECK(res.hidden_rows == 0);
    CHECK(res.moved_rows > 0);
    CHECK(!res.moved_formula);
    // The sort is consumed: the data carries the order now, so a live
    // sort spec would be a claim about something that already happened.
    CHECK(v.sort.col == -1);

    sheet_rebuild_order(&v, &wb, 0);
    StrList got = STRLIST_INIT;
    column_in_display_order(&wb, &v, 0, &got);
    CHECK(lists_equal(&got, &wanted));
    // The header row stayed put.
    CHECK(text_is(&wb, 0, 0, "name"));
    // Whole rows moved together, not just the sorted column.
    CHECK(text_is(&wb, 1, 0, "apple"));
    CHECK(text_is(&wb, 1, 1, "2"));
    CHECK(text_is(&wb, 1, 2, "green"));

    // Applying again changes nothing.
    SheetApplyResult again = sheet_apply_order_to_data(&wb, 0, &v);
    CHECK(!again.changed);
    strlist_free(&got);
    strlist_free(&wanted);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestApplyKeepsFilteredRows(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    add_filter(&v, 2, SHEET_FILTER_CONTAINS, "green");
    v.sort = make_sort(0, SHEET_SORT_TEXT, false);
    sheet_rebuild_order(&v, &wb, 0);

    SheetApplyResult res = sheet_apply_order_to_data(&wb, 0, &v);
    CHECK(res.changed);
    CHECK(res.hidden_rows == 4);
    // Hidden rows are appended, never dropped: applying a view is not a
    // delete, and this is only reversible through undo.
    CHECK(text_is(&wb, 0, 0, "name"));
    CHECK(text_is(&wb, 1, 0, "apple"));
    CHECK(text_is(&wb, 2, 0, "fig"));
    StrList tail = STRLIST_INIT;
    for (int r = 3; r <= wb.sheets.items[0].max_row; r++) {
        Str s = text(&wb, r, 0);
        strlist_push(&tail, str_view(&s));
        str_free(&s);
    }
    CHECK(tail.len == 4);
    CHECK(at_is(&tail, 0, "cherry"));  // the hidden rows keep their own order
    CHECK(at_is(&tail, 1, "Banana"));
    CHECK(at_is(&tail, 2, "date"));
    CHECK(at_is(&tail, 3, "elderberry"));
    strlist_free(&tail);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestApplyMovesRowHeightsAndRefusesOnFormulas(void) {
    Workbook wb;
    load_csv(&wb, "v\n3\n1\n2\n");
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    sheet_set_row_height(&v, 1, 70);  // the row holding "3"
    v.sort = make_sort(0, SHEET_SORT_NUMBER, false);
    sheet_rebuild_order(&v, &wb, 0);
    CHECK(sheet_apply_order_to_data(&wb, 0, &v).changed);
    // "3" ended up last, and the height it was given went with it --
    // otherwise a row made tall to read a long value leaves its height
    // behind on whatever sorts into its old position.
    CHECK(text_is(&wb, 3, 0, "3"));
    CHECK(sheet_stored_row_height(&v, 3) == 70);
    CHECK(sheet_stored_row_height(&v, 1) == kSheetRowHeight);

    // A formula that would be relocated is detectable, so the caller can
    // refuse: moving a row does not rewrite the relative references in it.
    Workbook fwb;
    load_csv(&fwb, "v,calc\n3,x\n1,y\n");
    sheet_set_cell_raw(&fwb, 0, 1, 1, SV_LIT("=A2*2"));
    SheetView fv;
    sheet_view_init(&fv);
    fv.freeze_rows = 1;
    fv.sort = make_sort(0, SHEET_SORT_NUMBER, false);
    sheet_rebuild_order(&fv, &fwb, 0);
    CHECK(sheet_apply_would_move_formula(&fwb, 0, &fv));
    // Not sorting it means nothing moves, so there is nothing to break.
    SheetView plain;
    sheet_view_init(&plain);
    plain.freeze_rows = 1;
    sheet_rebuild_order(&plain, &fwb, 0);
    CHECK(!sheet_apply_would_move_formula(&fwb, 0, &plain));
    sheet_view_free(&plain);
    sheet_view_free(&fv);
    sheet_workbook_free(&fwb);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

// ============================================================================
// Argument parsing and the status summary
// ============================================================================

static void TestArgParsing(void) {
    int col = -1;
    CHECK(parse_col("A", &col) && col == 0);
    CHECK(parse_col("b", &col) && col == 1);
    CHECK(parse_col(" AB ", &col) && col == 27);
    // A 1-based number is accepted too, because a CSV's columns are as
    // often counted as lettered.
    CHECK(parse_col("1", &col) && col == 0);
    CHECK(parse_col("12", &col) && col == 11);
    CHECK(!parse_col("0", &col));
    CHECK(!parse_col("A1", &col));
    CHECK(!parse_col("", &col));
    CHECK(!parse_col("  ", &col));

    SheetFilterKind op = SHEET_FILTER_CONTAINS;
    CHECK(parse_op("=", &op) && op == SHEET_FILTER_EQUALS);
    CHECK(parse_op("!=", &op) && op == SHEET_FILTER_NOT_EQUALS);
    CHECK(parse_op("~", &op) && op == SHEET_FILTER_CONTAINS);
    CHECK(parse_op("!~", &op) && op == SHEET_FILTER_NOT_CONTAINS);
    CHECK(parse_op(">", &op) && op == SHEET_FILTER_GREATER);
    CHECK(parse_op("<", &op) && op == SHEET_FILTER_LESS);
    CHECK(parse_op("empty", &op) && op == SHEET_FILTER_EMPTY);
    CHECK(parse_op("nonempty", &op) && op == SHEET_FILTER_NON_EMPTY);
    CHECK(parse_op("re", &op) && op == SHEET_FILTER_REGEX);
    CHECK(!parse_op("nonsense", &op));
}

static void TestViewSummary(void) {
    SheetView v;
    sheet_view_init(&v);
    CHECK(summary_is(&v, ""));
    v.sort = make_sort(1, SHEET_SORT_AUTO, true);
    CHECK(summary_is(&v, "sort B desc"));
    SheetFilter f;
    sheet_filter_init(&f);
    f.col = 0;
    push_filter(&v, &f);
    CHECK(summary_is(&v, "sort B desc, 1 filter"));
    push_filter(&v, &f);
    CHECK(summary_is(&v, "sort B desc, 2 filters"));
    sheet_sort_init(&v.sort);
    CHECK(summary_is(&v, "2 filters"));
    sheet_filter_free(&f);
    sheet_view_free(&v);
}

// ============================================================================
// Degenerate input
// ============================================================================

static void TestEmptyAndOutOfRange(void) {
    Workbook wb;
    sheet_workbook_init(&wb);
    SheetView v;
    sheet_view_init(&v);
    // A workbook with no sheets at all must not be read out of bounds.
    sheet_rebuild_order(&v, &wb, 0);
    CHECK(sheet_display_count(&v) == 0);
    CHECK(sheet_row_at_display(&v, 0) == -1);
    CHECK(sheet_nearest_visible_display(&v, 5) == 0);
    SheetGeom g = sheet_make_geom(&v, 1.0f);
    int sd = 0, sc = 0;
    sheet_follow_cursor(&g, &sd, &sc, 0, 0, 100, 100);
    CHECK(sd == 0);
    SheetColumnStats st = sheet_compute_stats(&wb, 0, &v, 0, 0, 10);
    CHECK(st.count == 0);
    int d = 0, c = 0;
    CHECK(!find_next(&wb, &v, "x", true, 0, 0, true, &d, &c));
    CHECK(!sheet_apply_order_to_data(&wb, 0, &v).changed);
    CHECK(!sheet_apply_would_move_formula(&wb, 0, &v));

    // A null view is tolerated by the geometry functions so a renderer
    // that has not resolved a session yet cannot crash on them.
    SheetGeom empty = {NULL, 1.0f};
    CHECK(sheet_col_width(&empty, 0) == kSheetColWidth);
    CHECK(sheet_row_height(&empty, 0) == kSheetRowHeight);
    CHECK(sheet_visible_rows(&empty, 100, 0) >= 1);

    // An out-of-range sheet index is a no-op, not a crash.
    Workbook one;
    load_csv(&one, "a\n1\n");
    SheetView v2;
    sheet_view_init(&v2);
    sheet_rebuild_order(&v2, &one, 7);
    CHECK(sheet_display_count(&v2) == 0);
    sheet_rebuild_order(&v2, &one, -1);
    CHECK(sheet_display_count(&v2) == 0);
    sheet_view_free(&v2);
    sheet_workbook_free(&one);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestDirtyFlag(void) {
    Workbook wb;
    load_csv(&wb, kFruit);
    SheetView v;
    sheet_view_init(&v);
    // A fresh view starts stale, so a never-built order is never mistaken
    // for "this sheet has no rows".
    CHECK(v.order_dirty);
    sheet_ensure_order(&v, &wb, 0);
    CHECK(!v.order_dirty);
    CHECK(sheet_display_count(&v) == 7);
    // A second Ensure is free.
    sheet_ensure_order(&v, &wb, 0);
    CHECK(sheet_display_count(&v) == 7);
    sheet_mark_order_dirty(&v);
    CHECK(v.order_dirty);
    // Growth: typing into a brand-new row is picked up by a rebuild.
    sheet_set_cell_raw(&wb, 0, 20, 0, SV_LIT("new"));
    sheet_ensure_order(&v, &wb, 0);
    CHECK(sheet_display_count(&v) == 21);
    CHECK(sheet_row_at_display(&v, 20) == 20);
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

static void TestHeaderDetection(void) {
    // Labels: all text, no blanks, no repeats.
    CHECK(looks_like_header("name,city,spend\nAda,Paris,12\n"));
    // A number in the first row means it is data.
    CHECK(!looks_like_header("1,2,3\n4,5,6\n"));
    CHECK(!looks_like_header("name,2024\nAda,1\n"));
    // A blank or a repeated label is not a header row either.
    CHECK(!looks_like_header("name,,spend\nAda,x,1\n"));
    CHECK(!looks_like_header("yes,Yes\nno,no\n"));
    // A single row has nothing below it to be the header of.
    CHECK(!looks_like_header("name,city\n"));
}

static void TestCsvSaveKeepsTheFilesText(void) {
    // Numbers keep their spelling, and an LF file stays LF.
    const char *lf = "id,price,zip\n1,19.00,01234\n2,1249.50,99501\n";
    Workbook wb;
    load_csv(&wb, lf);
    Str out = STR_INIT, error = STR_INIT;
    CHECK(sheet_save_csv(&wb, &out, &error));
    CHECK(sv_eq_cstr(str_view(&out), lf));
    // CRLF stays CRLF.
    const char *crlf = "a,b\r\n1.0,x\r\n";
    Workbook wb2;
    load_csv(&wb2, crlf);
    str_clear(&out);
    CHECK(sheet_save_csv(&wb2, &out, &error));
    CHECK(sv_eq_cstr(str_view(&out), crlf));
    // A formula -- which CSV cannot hold -- is written as its result.
    sheet_set_cell_raw(&wb, 0, 1, 1, SV_LIT("=1+2"));
    str_clear(&out);
    CHECK(sheet_save_csv(&wb, &out, &error));
    CHECK(sv_find(str_view(&out), SV_LIT("1,3,01234\n"), 0) != SV_NPOS);
    str_free(&out);
    str_free(&error);
    sheet_workbook_free(&wb2);
    sheet_workbook_free(&wb);
}

static void TestCellTextLayout(void) {
#define ELL "\xE2\x80\xA6"
    // Fits: unchanged.
    CHECK(layout_is("Berlin", 10, 1, 1, "Berlin"));
    // Too long for one line: cut, and the cut is visible.
    CHECK(layout_is("Saint Petersburg", 8, 1, 1, "Saint P" ELL));
    // Counted in characters, not bytes.
    CHECK(layout_is("M\xC3\xBCnchen", 7, 1, 1, "M\xC3\xBCnchen"));
    CHECK(sheet_text_columns(SV_LIT("M\xC3\xBCnchen")) == 7);
    // A newline in a one-line box is a mark, not a run-together.
    CHECK(layout_is("a\nb", 20, 1, 1, "a \xE2\x8F\x8E b"));
    // Room for more lines: word wrap, and newlines break.
    CHECK(layout_is("needs invoice in EUR", 10, 3, 3, "needs", "invoice in", "EUR"));
    CHECK(layout_is("one\ntwo", 10, 3, 2, "one", "two"));
    // A word longer than the line is broken rather than overflowing.
    CHECK(layout_is("abcdefghij", 4, 5, 3, "abcd", "efgh", "ij"));
    // More than fits: the last line shown says there is more.
    CHECK(layout_is("aa bb cc dd ee", 5, 2, 2, "aa bb", "cc d" ELL));
    CHECK(sheet_wrapped_line_count(SV_LIT("aa bb cc dd ee"), 5) == 3);
    CHECK(sheet_wrapped_line_count(SV_LIT(""), 5) == 1);
    CHECK(layout_is("x", 0, 1, 0));
#undef ELL
}

static void TestRowHeaderFitsItsDigits(void) {
    SheetView v;
    sheet_view_init(&v);
    SheetGeom g;
    // Before the renderer has measured anything: the default width.
    g = sheet_make_geom(&v, 1.0f);
    CHECK(sheet_row_header_width(&g) == kSheetRowHeaderW);
    // A large font: three digits at 20px each do not fit in 50px, so the
    // gutter grows rather than clipping "174" to "74".
    v.font_char_w = 20.0f;
    v.row_label_digits = 3;
    g = sheet_make_geom(&v, 1.0f);
    CHECK(sheet_row_header_width(&g) == 60 + 2 * kSheetCellPadX);
    // A small font never shrinks it below the default.
    v.font_char_w = 5.0f;
    g = sheet_make_geom(&v, 1.0f);
    CHECK(sheet_row_header_width(&g) == kSheetRowHeaderW);
    // And the body is laid out after it.
    v.font_char_w = 20.0f;
    v.row_label_digits = 6;
    g = sheet_make_geom(&v, 1.0f);
    CHECK(sheet_measure_pane(&g, 800, 400).header_w == 120 + 2 * kSheetCellPadX);
    CHECK(sheet_digit_count(0) == 1 && sheet_digit_count(9) == 1 && sheet_digit_count(10) == 2 &&
          sheet_digit_count(174) == 3 && sheet_digit_count(100000) == 6);
    sheet_view_free(&v);
}

static bool range_rows_are_2_1_3(const SheetView *v, int anchor, int cursor) {
    SheetIntList l = {NULL, 0, 0};
    sheet_display_range_rows(v, anchor, cursor, &l);
    const bool eq = ints_are(&l, 3, 2, 1, 3);
    free(l.items);
    return eq;
}

static bool range_rows_are_40_41(const SheetView *v) {
    SheetIntList l = {NULL, 0, 0};
    sheet_display_range_rows(v, 40, 41, &l);
    const bool eq = ints_are(&l, 2, 40, 41);
    free(l.items);
    return eq;
}

static void TestYankRowsAndCsvBlock(void) {
    Workbook wb;
    load_csv(&wb, "name,qty,note\nb,2,\"x, y\"\na,1,plain\nc,3,\nd,4,\"say \"\"hi\"\"\"\n");
    SheetView v;
    sheet_view_init(&v);
    v.freeze_rows = 1;
    v.sort = make_sort(0, SHEET_SORT_TEXT, false);
    sheet_rebuild_order(&v, &wb, 0);
    // Shown: name, a(row 2), b(row 1), c(row 3), d(row 4). Selecting from
    // "a" down to "c" is rows 2, 1, 3 -- not the rows numbered 2..3.
    CHECK(range_rows_are_2_1_3(&v, 2, 3));
    CHECK(range_rows_are_2_1_3(&v, 3, 2));
    // A block comes out as CSV: quoted where it must be, empty cells kept
    // so it stays square, a formula as its value.
    const int r13[] = {1, 3};
    const int r4[] = {4};
    const int r2[] = {2};
    CHECK(block_csv_is(&wb, r13, 2, 0, 2, "b,2,\"x, y\"\nc,3,\n"));
    CHECK(block_csv_is(&wb, r4, 1, 2, 2, "\"say \"\"hi\"\"\"\n"));
    sheet_set_cell_raw(&wb, 0, 2, 1, SV_LIT("=1+1"));
    CHECK(block_csv_is(&wb, r2, 1, 0, 1, "a,2\n"));
    // Past the data, both corners: the rows themselves.
    CHECK(range_rows_are_40_41(&v));
    sheet_view_free(&v);
    sheet_workbook_free(&wb);
}

int main(void) {
    TestFixtureShape();

    TestSortTextAscDesc();
    TestSortNumericAndBlanksLast();
    TestSortTextVsNumericDiffer();
    TestSortAutoDetect();
    TestSortIsStable();
    TestSortByEvaluatedValue();

    TestFilterOps();
    TestFiltersAndTogether();
    TestFilterComposedWithSort();
    TestFrozenRowsNeverFiltered();

    TestOrderMappingIsBijective();
    TestIdentityOrderWhenUnsortedUnfiltered();
    TestNearestVisibleDisplay();
    TestVisualRangeUsesDisplayOrder();

    TestWidthHeightClamps();
    TestZoomScalesGeometry();
    TestFontFloorRaisesRowHeight();
    TestOffsetsAndHitTestRoundTrip();
    TestVisibleCountsMatchOldArithmeticWhenUniform();
    TestVisibleRowsWithTallRow();
    TestEdgeHitTest();
    TestMeasurePane();
    TestFollowCursor();
    TestFollowCursorRespectsFreeze();

    TestStats();
    TestDistinctValues();
    TestFindInGrid();

    TestSortDoesNotTouchTheFile();
    TestApplyOrderToData();
    TestApplyKeepsFilteredRows();
    TestApplyMovesRowHeightsAndRefusesOnFormulas();

    TestArgParsing();
    TestViewSummary();

    TestEmptyAndOutOfRange();
    TestDirtyFlag();

    TestHeaderDetection();
    TestCsvSaveKeepsTheFilesText();
    TestCellTextLayout();
    TestRowHeaderFitsItsDigits();
    TestYankRowsAndCsvBlock();

    printf("sheet_view_test: all checks passed\n");
    return 0;
}
