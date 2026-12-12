#include "sheet_view.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "formula.h"
#include "regex.h"

static int min_int(int a, int b) { return b < a ? b : a; }
static int max_int(int a, int b) { return a < b ? b : a; }

// ============================================================================
// The structs
// ============================================================================

void sheet_sort_init(SheetSort *s) {
    s->col = -1;
    s->kind = SHEET_SORT_AUTO;
    s->descending = false;
}

void sheet_filter_init(SheetFilter *f) {
    memset(f, 0, sizeof *f);
    f->col = 0;
    f->op = SHEET_FILTER_CONTAINS;
}

void sheet_filter_free(SheetFilter *f) {
    str_free(&f->value);
    strlist_free(&f->values);
}

void sheet_filter_assign(SheetFilter *dst, const SheetFilter *src) {
    if (dst == src) return;
    dst->col = src->col;
    dst->op = src->op;
    str_set(&dst->value, str_view(&src->value));
    StrList values = STRLIST_INIT;
    for (size_t i = 0; i < src->values.len; i++) strlist_push(&values, str_view(&src->values.items[i]));
    strlist_free(&dst->values);
    dst->values = values;
}

void sheet_view_init(SheetView *view) {
    memset(view, 0, sizeof *view);
    intmap_init(&view->col_w, sizeof(int));
    intmap_init(&view->row_h, sizeof(int));
    view->freeze_rows = view->freeze_cols = 0;
    sheet_sort_init(&view->sort);
    view->fitted = false;
    view->wrapped = false;
    view->font_line_height = 0.0f;
    view->font_char_w = 0.0f;
    view->row_label_digits = 1;
    view->order_dirty = true;
    view->total_rows = view->visible_rows = 0;
}

static void clear_filters(SheetFilterList *l) {
    for (size_t i = 0; i < l->len; i++) sheet_filter_free(&l->items[i]);
    l->len = 0;
}

void sheet_view_free(SheetView *view) {
    intmap_free(&view->col_w);
    intmap_free(&view->row_h);
    clear_filters(&view->filters);
    array_free(&view->filters);
    array_free(&view->order);
    array_free(&view->display_of);
}

static void copy_int_map(IntMap *dst, const IntMap *src) {
    intmap_clear(dst);
    for (size_t i = 0; i < intmap_len(src); i++)
        *(int *)intmap_put(dst, intmap_key_at(src, i), NULL) = *(const int *)intmap_value_at(src, i);
}

static void copy_int_list(SheetIntList *dst, const SheetIntList *src) {
    array_clear(dst);
    for (size_t i = 0; i < src->len; i++) array_push(dst, src->items[i]);
}

void sheet_view_assign(SheetView *dst, const SheetView *src) {
    if (dst == src) return;
    copy_int_map(&dst->col_w, &src->col_w);
    copy_int_map(&dst->row_h, &src->row_h);
    dst->freeze_rows = src->freeze_rows;
    dst->freeze_cols = src->freeze_cols;
    dst->sort = src->sort;
    clear_filters(&dst->filters);
    for (size_t i = 0; i < src->filters.len; i++) {
        SheetFilter f;
        sheet_filter_init(&f);
        sheet_filter_assign(&f, &src->filters.items[i]);
        array_push(&dst->filters, f);
    }
    dst->fitted = src->fitted;
    dst->wrapped = src->wrapped;
    dst->font_line_height = src->font_line_height;
    dst->font_char_w = src->font_char_w;
    dst->row_label_digits = src->row_label_digits;
    copy_int_list(&dst->order, &src->order);
    copy_int_list(&dst->display_of, &src->display_of);
    dst->order_dirty = src->order_dirty;
    dst->total_rows = src->total_rows;
    dst->visible_rows = src->visible_rows;
}

void sheet_value_tally_list_free(SheetValueTallyList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].value);
    array_free(l);
}

// ============================================================================
// Text helpers
// ============================================================================

/**
 * @brief Lowercases the ASCII letters in a string, leaving every other byte alone.
 * @param s Input text.
 * @return The folded copy (the caller frees it).
 *
 * ASCII-only on purpose: this is the same fold :set ignorecase applies to
 * buffer search (Editor::CiFind), so a sheet filter and a buffer search
 * agree about what "case-insensitive" means, and neither pretends to do
 * Unicode case folding it hasn't got the tables for.
 */
static Str lower_ascii(StrView s) {
    Str out = str_from(s);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

/**
 * @brief Returns a cell's displayed text -- what the grid shows and what filters/sorts compare.
 * @param wb Workbook holding the sheet.
 * @param sheet Index of the sheet in wb.
 * @param row Zero-based row.
 * @param col Zero-based column.
 * @return The formatted value, empty for a cell that was never given content (the caller frees it).
 *
 * Deliberately the *evaluated* value rather than Cell::raw, so a formula
 * sorts and filters by its result the way it reads on screen. Routing
 * through sheet_evaluate_cell also keeps the "every read goes through the
 * one choke point" rule sheet_doc.h sets out, and never inserts a cell,
 * so scanning a sparse sheet stays sparse.
 */
static Str cell_text(Workbook *wb, int sheet, int row, int col) {
    SheetValue v;
    sheet_evaluate_cell(wb, sheet, row, col, &v);
    Str s = sheet_format_value(&v);
    sheet_value_free(&v);
    return s;
}

static bool is_blank_tab(char c) { return c == ' ' || c == '\t'; }

/**
 * @brief Parses a whole string as a number.
 * @param text Text to parse.
 * @param out Receives the value on success.
 * @return True only if the entire (trimmed) string was consumed as a number.
 */
static bool parse_whole_number(StrView text, double *out) {
    size_t a = 0;
    while (a < text.len && is_blank_tab(text.ptr[a])) a++;
    if (a == text.len) return false;
    size_t z = text.len - 1;
    while (is_blank_tab(text.ptr[z])) z--;
    Str trimmed = str_from(sv_sub(text, a, z - a + 1));
    const char *begin = str_cstr(&trimmed);
    char *end = NULL;
    double v = strtod(begin, &end);
    const bool ok = !(end == begin || *end != '\0');
    str_free(&trimmed);
    if (!ok) return false;
    if (out) *out = v;
    return true;
}

// std::string::compare's sign: memcmp of the common prefix, then length.
static int compare_bytes(StrView a, StrView b) {
    const size_t n = a.len < b.len ? a.len : b.len;
    const int c = n ? memcmp(a.ptr, b.ptr, n) : 0;
    if (c != 0) return c;
    return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

static bool contains(StrView hay, StrView needle) { return sv_find(hay, needle, 0) != SV_NPOS; }

// A row's sort key, computed once per row rather than per comparison --
// a comparator that called sheet_evaluate_cell would evaluate the same
// cell O(log n) times, which on a sorted-by-formula column is the
// difference between instant and noticeable.
typedef struct SortKey {
    bool empty;
    bool numeric;
    double number;
    Str folded;  // lower-cased displayed text
} SortKey;

/**
 * @brief Orders two non-empty sort keys.
 * @param a First key.
 * @param b Second key.
 * @param numeric_mode Whether the column is being sorted as numbers.
 * @return Negative if a sorts first, positive if b does, 0 if they tie.
 *
 * In numeric mode a number always sorts ahead of text (Excel's own
 * convention for a mixed column) and text ties are broken lexically, so
 * a column of mostly-prices with a stray "n/a" still sorts usefully
 * instead of falling back to string order for everything.
 */
static int compare_sort_keys(const SortKey *a, const SortKey *b, bool numeric_mode) {
    if (numeric_mode) {
        if (a->numeric && b->numeric) {
            if (a->number < b->number) return -1;
            if (a->number > b->number) return 1;
            return 0;
        }
        if (a->numeric != b->numeric) return a->numeric ? -1 : 1;
    }
    return compare_bytes(str_view(&a->folded), str_view(&b->folded));
}

static bool regex_partial(const MepRegex *re, StrView text) {
    RegexMatch m;
    regex_search(re, text, 0, &m);
    const bool hit = m.start >= 0;
    regex_match_free(&m);
    return hit;
}

/**
 * @brief Tests one cell's text against one filter.
 * @param text The cell's displayed text.
 * @param f The filter to apply.
 * @param rx Pre-compiled pattern for SHEET_FILTER_REGEX, or NULL to compile on demand.
 * @return True if the cell passes.
 */
static bool text_passes(StrView text, const SheetFilter *f, const MepRegex *rx) {
    Str folded = lower_ascii(text);
    Str needle = lower_ascii(str_view(&f->value));
    const StrView fv = str_view(&folded), nv = str_view(&needle);
    bool r = true;
    switch (f->op) {
    case SHEET_FILTER_EMPTY: r = text.len == 0; break;
    case SHEET_FILTER_NON_EMPTY: r = text.len != 0; break;
    case SHEET_FILTER_EQUALS: r = sv_eq(fv, nv); break;
    case SHEET_FILTER_NOT_EQUALS: r = !sv_eq(fv, nv); break;
    case SHEET_FILTER_CONTAINS: r = contains(fv, nv); break;
    case SHEET_FILTER_NOT_CONTAINS: r = !contains(fv, nv); break;
    case SHEET_FILTER_GREATER:
    case SHEET_FILTER_LESS: {
        // The *filter value* decides which comparison is meant. A
        // numeric threshold (">5") is a numeric question, so a cell
        // that is not a number cannot satisfy it -- comparing "n/a"
        // to "5" as text would pass it, since 'n' > '5', and a
        // column of prices filtered to ">5" would come back with its
        // blanks and its "n/a"s in it. A non-numeric threshold
        // (">2024-03") is a lexical question and compares as text,
        // so a text date column still filters usefully.
        double want_num = 0;
        if (parse_whole_number(str_view(&f->value), &want_num)) {
            double cell_num = 0;
            if (!parse_whole_number(text, &cell_num)) r = false;
            else r = f->op == SHEET_FILTER_GREATER ? cell_num > want_num : cell_num < want_num;
        } else {
            const int c = compare_bytes(fv, nv);
            r = f->op == SHEET_FILTER_GREATER ? c > 0 : c < 0;
        }
        break;
    }
    case SHEET_FILTER_REGEX: {
        if (rx) {
            r = rx->ok && regex_partial(rx, text);
        } else {
            MepRegex local;
            regex_init(&local, str_view(&f->value), /*ignore_case=*/true);
            r = local.ok && regex_partial(&local, text);
            regex_free(&local);
        }
        break;
    }
    case SHEET_FILTER_ONE_OF: {
        r = false;
        for (size_t i = 0; i < f->values.len && !r; i++) {
            Str v = lower_ascii(str_view(&f->values.items[i]));
            r = sv_eq(str_view(&v), fv);
            str_free(&v);
        }
        break;
    }
    }
    str_free(&folded);
    str_free(&needle);
    return r;
}

SheetGeom sheet_make_geom(const SheetView *view, float zoom) {
    SheetGeom g;
    g.view = view;
    g.zoom = sheet_clamp_zoom(zoom);
    return g;
}

float sheet_clamp_zoom(float zoom) {
    // std::min(max_zoom, std::max(min_zoom, zoom)), argument order kept for NaN.
    const float lo = kSheetMinZoom < zoom ? zoom : kSheetMinZoom;
    return lo < kSheetMaxZoom ? lo : kSheetMaxZoom;
}

// ============================================================================
// Geometry
// ============================================================================

/**
 * @brief Scales an unzoomed pixel size by a zoom factor.
 * @param px Unzoomed size.
 * @param zoom Zoom factor.
 * @return The scaled size, never below 1 (a zero-size slot cannot be clicked or grabbed again).
 */
static int scaled(int px, float zoom) {
    const double v = (double)px * (double)zoom;
    return max_int(1, (int)lround(v));
}

static int map_or(const IntMap *m, int key, int def) {
    const int *v = (const int *)intmap_get(m, (uint64_t)(int64_t)key);
    return v ? *v : def;
}

int sheet_stored_col_width(const SheetView *view, int col) { return map_or(&view->col_w, col, kSheetColWidth); }

int sheet_stored_row_height(const SheetView *view, int row) {
    // The stored, unzoomed value only -- deliberately without the font
    // floor sheet_row_height applies, so round-tripping a height through
    // sheet_set_row_height(sheet_stored_row_height(...)) cannot creep
    // upwards every time the font happens to be large.
    return map_or(&view->row_h, row, kSheetRowHeight);
}

int sheet_col_width(const SheetGeom *g, int col) {
    const int base = g->view ? sheet_stored_col_width(g->view, col) : kSheetColWidth;
    return scaled(base, g->zoom);
}

int sheet_row_height(const SheetGeom *g, int row) {
    if (!g->view) return scaled(kSheetRowHeight, g->zoom);
    // The override/default is unzoomed and scales; the font floor does
    // not, because font_line_height is measured at the already-zoomed
    // font size the renderer is about to draw with. Scaling it here would
    // apply the zoom twice.
    const int base = map_or(&g->view->row_h, row, kSheetRowHeight);
    int px = scaled(base, g->zoom);
    if (g->view->font_line_height > 0.0f) {
        px = max_int(px, (int)ceil((double)g->view->font_line_height) + scaled(2 * kSheetCellPadY, g->zoom));
    }
    return px;
}

int sheet_display_row_height(const SheetGeom *g, int disp) {
    if (!g->view) return scaled(kSheetRowHeight, g->zoom);
    const int row = sheet_row_at_display(g->view, disp);
    return sheet_row_height(g, row < 0 ? 0 : row);
}

void sheet_set_col_width(SheetView *view, int col, int px) {
    if (col < 0) return;
    *(int *)intmap_put(&view->col_w, (uint64_t)(int64_t)col, NULL) = min_int(kSheetMaxColWidth, max_int(kSheetMinColWidth, px));
}

void sheet_set_row_height(SheetView *view, int row, int px) {
    if (row < 0) return;
    *(int *)intmap_put(&view->row_h, (uint64_t)(int64_t)row, NULL) = min_int(kSheetMaxRowHeight, max_int(kSheetMinRowHeight, px));
}

int sheet_row_header_width(const SheetGeom *g) {
    const int base = scaled(kSheetRowHeaderW, g->zoom);
    if (!g->view || g->view->font_char_w <= 0.0f) return base;
    // Every digit of the widest row number, plus the cell inset either
    // side. font_char_w is already at the zoomed size, like the line
    // height, so only the padding scales.
    const double digits = (double)max_int(1, g->view->row_label_digits);
    const int need = (int)ceil(digits * (double)g->view->font_char_w) + scaled(2 * kSheetCellPadX, g->zoom);
    return max_int(base, need);
}

int sheet_digit_count(int n) {
    int d = 1;
    for (n = max_int(0, n); n >= 10; n /= 10) d++;
    return d;
}

SheetPaneMetrics sheet_measure_pane(const SheetGeom *g, int pane_w, int grid_h) {
    SheetPaneMetrics m;
    memset(&m, 0, sizeof m);
    m.header_w = sheet_row_header_width(g);
    m.col_header_h = scaled(kSheetRowHeight, g->zoom);

    const int freeze_cols = g->view ? max_int(0, g->view->freeze_cols) : 0;
    const int freeze_rows = g->view ? max_int(0, g->view->freeze_rows) : 0;

    // The frozen bands are capped at roughly half the pane: a user who
    // freezes more columns than fit would otherwise leave no scrolling
    // area at all and no way to see the rest of the data -- and with
    // avail_w at 0 the scroll-follow arithmetic has nothing to work
    // with. Capping degrades gracefully instead (the band clips).
    const int body_w = max_int(0, pane_w - m.header_w);
    const int body_h = max_int(0, grid_h - m.col_header_h);
    for (int c = 0; c < freeze_cols; c++) {
        const int w = sheet_col_width(g, c);
        if (m.frozen_w + w > body_w / 2) break;
        m.frozen_w += w;
    }
    for (int d = 0; d < freeze_rows; d++) {
        const int h = sheet_display_row_height(g, d);
        if (m.frozen_h + h > body_h / 2) break;
        m.frozen_h += h;
    }

    m.avail_w = max_int(0, body_w - m.frozen_w);
    m.avail_h = max_int(0, body_h - m.frozen_h);
    return m;
}

int sheet_col_offset_x(const SheetGeom *g, int scroll_col, int col) {
    if (col == scroll_col) return 0;
    int x = 0;
    if (col > scroll_col) {
        for (int c = scroll_col; c < col; c++) x += sheet_col_width(g, c);
        return x;
    }
    for (int c = col; c < scroll_col; c++) x -= sheet_col_width(g, c);
    return x;
}

int sheet_row_offset_y(const SheetGeom *g, int scroll_disp, int disp) {
    if (disp == scroll_disp) return 0;
    int y = 0;
    if (disp > scroll_disp) {
        for (int d = scroll_disp; d < disp; d++) y += sheet_display_row_height(g, d);
        return y;
    }
    for (int d = disp; d < scroll_disp; d++) y -= sheet_display_row_height(g, d);
    return y;
}

int sheet_visible_cols(const SheetGeom *g, int avail_w, int scroll_col) {
    int n = 0, x = 0;
    // Counts the trailing partially-visible column too: the renderer
    // clips it and drawing half a column is how a grid shows there is
    // more to the right.
    while (x < avail_w) {
        x += sheet_col_width(g, scroll_col + n);
        n++;
        if (n > 4096) break;  // runaway guard; no pane is this wide
    }
    return max_int(1, n);
}

int sheet_visible_rows(const SheetGeom *g, int avail_h, int scroll_disp) {
    int n = 0, y = 0;
    while (y < avail_h) {
        y += sheet_display_row_height(g, scroll_disp + n);
        n++;
        if (n > 8192) break;  // runaway guard
    }
    return max_int(1, n);
}

int sheet_col_at_x(const SheetGeom *g, int scroll_col, int x_rel) {
    if (x_rel <= 0) return scroll_col;
    int x = 0;
    for (int c = scroll_col; c < scroll_col + 4096; c++) {
        x += sheet_col_width(g, c);
        if (x_rel < x) return c;
    }
    return scroll_col;
}

int sheet_display_at_y(const SheetGeom *g, int scroll_disp, int y_rel) {
    const int count = g->view ? sheet_display_count(g->view) : 0;
    if (y_rel <= 0) return scroll_disp;
    int y = 0;
    for (int d = scroll_disp; d < count; d++) {
        y += sheet_display_row_height(g, d);
        if (y_rel < y) return d;
    }
    return max_int(scroll_disp, count - 1);
}

int sheet_col_edge_at_x(const SheetGeom *g, int scroll_col, int x_rel, int tol, int avail_w) {
    int x = 0;
    for (int c = scroll_col; c < scroll_col + 4096; c++) {
        x += sheet_col_width(g, c);
        if (x > avail_w + tol) break;
        if (abs(x_rel - x) <= tol) return c;
    }
    return -1;
}

int sheet_display_edge_at_y(const SheetGeom *g, int scroll_disp, int y_rel, int tol, int avail_h) {
    const int count = g->view ? sheet_display_count(g->view) : 0;
    int y = 0;
    for (int d = scroll_disp; d < count; d++) {
        y += sheet_display_row_height(g, d);
        if (y > avail_h + tol) break;
        if (abs(y_rel - y) <= tol) return d;
    }
    return -1;
}

void sheet_follow_cursor(const SheetGeom *g, int *scroll_disp, int *scroll_col, int cursor_disp, int cursor_col,
                         int avail_w, int avail_h) {
    if (!scroll_disp || !scroll_col) return;
    const int freeze_cols = g->view ? max_int(0, g->view->freeze_cols) : 0;
    const int freeze_rows = g->view ? max_int(0, g->view->freeze_rows) : 0;

    // The scroll origin can never move into the frozen bands: those
    // rows/columns are drawn pinned, so scrolling them would show them
    // twice.
    *scroll_col = max_int(*scroll_col, freeze_cols);
    *scroll_disp = max_int(*scroll_disp, freeze_rows);

    // A cursor inside a frozen band is always on screen -- nothing to
    // follow on that axis.
    if (cursor_col >= freeze_cols) {
        if (cursor_col < *scroll_col) *scroll_col = cursor_col;
        // Walking *backwards* from the cursor to find the leftmost
        // column that still leaves it fully visible costs O(visible
        // columns). The obvious forward loop ("while it doesn't fit,
        // scroll one more") is O(distance) iterations of an O(distance)
        // offset sum -- quadratic, and a `$` or `G` jump on a wide/tall
        // sheet would stall a frame for it.
        int first = cursor_col;
        int acc = sheet_col_width(g, cursor_col);
        while (first > freeze_cols) {
            const int w = sheet_col_width(g, first - 1);
            if (acc + w > avail_w) break;
            acc += w;
            first--;
        }
        if (*scroll_col < first) *scroll_col = first;
    }

    if (cursor_disp >= freeze_rows) {
        if (cursor_disp < *scroll_disp) *scroll_disp = cursor_disp;
        int first = cursor_disp;
        int acc = sheet_display_row_height(g, cursor_disp);
        while (first > freeze_rows) {
            const int h = sheet_display_row_height(g, first - 1);
            if (acc + h > avail_h) break;
            acc += h;
            first--;
        }
        if (*scroll_disp < first) *scroll_disp = first;
    }
}

// ============================================================================
// Display order
// ============================================================================

void sheet_mark_order_dirty(SheetView *view) { view->order_dirty = true; }

void sheet_ensure_order(SheetView *view, Workbook *wb, int sheet) {
    if (view->order_dirty) sheet_rebuild_order(view, wb, sheet);
}

// libstdc++'s std::stable_sort (GCC 15, the buffered path: _S_chunk_size
// 7 insertion-sorted chunks, ping-pong merges through a buffer of
// (n+1)/2, then a final adaptive merge of the two halves), over an array
// of size_t indices. Spelled out rather than any stable sort because the
// comparator below is not a strict weak order once a NaN sort key is in
// play ("NaN" parses as a number), and then only the very same algorithm
// gives the very same order.
typedef struct PermSort {
    const SortKey *keys;
    bool numeric_mode, descending;
} PermSort;

static bool perm_less(const PermSort *ps, size_t a, size_t b) {
    const SortKey *ka = &ps->keys[a];
    const SortKey *kb = &ps->keys[b];
    // Blanks sink to the bottom in BOTH directions. Reversing them with
    // the sort would fill the first screen of a descending sort with
    // empty rows, which is never what the user wanted to look at.
    if (ka->empty != kb->empty) return !ka->empty;
    if (ka->empty) return false;
    const int c = compare_sort_keys(ka, kb, ps->numeric_mode);
    if (c == 0) return false;
    return ps->descending ? c > 0 : c < 0;
}

static void std_insertion_sort(size_t *first, size_t *last, const PermSort *ps) {
    if (first == last) return;
    for (size_t *i = first + 1; i != last; ++i) {
        if (perm_less(ps, *i, *first)) {
            const size_t val = *i;
            memmove(first + 1, first, (size_t)(i - first) * sizeof *first);
            *first = val;
        } else {
            const size_t val = *i;
            size_t *at = i, *next = i - 1;
            while (perm_less(ps, val, *next)) {
                *at = *next;
                at = next;
                --next;
            }
            *at = val;
        }
    }
}

static size_t *std_move_merge(size_t *f1, size_t *l1, size_t *f2, size_t *l2, size_t *out, const PermSort *ps) {
    while (f1 != l1 && f2 != l2) {
        if (perm_less(ps, *f2, *f1)) *out++ = *f2++;
        else *out++ = *f1++;
    }
    const size_t n1 = (size_t)(l1 - f1);
    memmove(out, f1, n1 * sizeof *out);
    out += n1;
    const size_t n2 = (size_t)(l2 - f2);
    memmove(out, f2, n2 * sizeof *out);
    return out + n2;
}

static void std_merge_sort_loop(size_t *first, size_t *last, size_t *result, ptrdiff_t step, const PermSort *ps) {
    const ptrdiff_t two_step = 2 * step;
    while (last - first >= two_step) {
        result = std_move_merge(first, first + step, first + step, first + two_step, result, ps);
        first += two_step;
    }
    if (last - first < step) step = last - first;
    std_move_merge(first, first + step, first + step, last, result, ps);
}

static void std_merge_sort_with_buffer(size_t *first, size_t *last, size_t *buffer, const PermSort *ps) {
    const ptrdiff_t len = last - first;
    size_t *buffer_last = buffer + len;
    ptrdiff_t step = 7;
    size_t *f = first;
    while (last - f >= step) {
        std_insertion_sort(f, f + step, ps);
        f += step;
    }
    std_insertion_sort(f, last, ps);
    while (step < len) {
        std_merge_sort_loop(first, last, buffer, step, ps);
        step *= 2;
        std_merge_sort_loop(buffer, buffer_last, first, step, ps);
        step *= 2;
    }
}

static void std_merge_adaptive(size_t *first, size_t *middle, size_t *last, size_t *buffer, const PermSort *ps) {
    if (middle - first <= last - middle) {
        const size_t n = (size_t)(middle - first);
        memmove(buffer, first, n * sizeof *buffer);
        size_t *f1 = buffer, *l1 = buffer + n, *f2 = middle, *out = first;
        while (f1 != l1 && f2 != last) {
            if (perm_less(ps, *f2, *f1)) *out++ = *f2++;
            else *out++ = *f1++;
        }
        if (f1 != l1) memmove(out, f1, (size_t)(l1 - f1) * sizeof *out);
    } else {
        const size_t n = (size_t)(last - middle);
        memmove(buffer, middle, n * sizeof *buffer);
        // __move_merge_adaptive_backward(first, middle, buffer, buffer + n, last)
        size_t *first1 = first, *last1 = middle, *first2 = buffer, *last2 = buffer + n, *result = last;
        if (first1 == last1) {
            memmove(result - n, first2, n * sizeof *result);
            return;
        }
        if (first2 == last2) return;
        --last1;
        --last2;
        for (;;) {
            if (perm_less(ps, *last2, *last1)) {
                *--result = *last1;
                if (first1 == last1) {
                    const size_t k = (size_t)(last2 + 1 - first2);
                    memmove(result - k, first2, k * sizeof *result);
                    return;
                }
                --last1;
            } else {
                *--result = *last2;
                if (first2 == last2) return;
                --last2;
            }
        }
    }
}

static void std_stable_sort(size_t *first, size_t n, const PermSort *ps) {
    if (n == 0) return;
    const size_t half = (n + 1) / 2;
    size_t *buffer = (size_t *)xmalloc(half * sizeof *buffer);
    size_t *middle = first + half, *last = first + n;
    std_merge_sort_with_buffer(first, middle, buffer, ps);
    std_merge_sort_with_buffer(middle, last, buffer, ps);
    std_merge_adaptive(first, middle, last, buffer, ps);
    free(buffer);
}

void sheet_rebuild_order(SheetView *view, Workbook *wb, int sheet) {
    array_clear(&view->order);
    array_clear(&view->display_of);
    view->total_rows = 0;
    view->visible_rows = 0;
    view->order_dirty = false;
    if (sheet < 0 || (size_t)sheet >= wb->sheets.len) return;

    const int rows = wb->sheets.items[sheet].max_row + 1;
    view->total_rows = rows;
    for (int r = 0; r < rows; r++) array_push(&view->display_of, -1);

    const int freeze = min_int(max_int(0, view->freeze_rows), rows);
    // The frozen band leads the display order unconditionally: it is
    // neither sorted nor filtered, which is what makes "freeze the
    // header row" also mean "the header row is not data".
    for (int r = 0; r < freeze; r++) array_push(&view->order, r);

    // Regexes are compiled once for the whole scan, not once per row --
    // compiling a pattern per row turns a filter on a 100k-row CSV into
    // 100k parser runs.
    const size_t nf = view->filters.len;
    MepRegex *compiled = (MepRegex *)xcalloc(nf ? nf : 1, sizeof(MepRegex));
    bool *have_rx = (bool *)xcalloc(nf ? nf : 1, sizeof(bool));
    for (size_t i = 0; i < nf; i++) {
        if (view->filters.items[i].op == SHEET_FILTER_REGEX) {
            regex_init(&compiled[i], str_view(&view->filters.items[i].value), /*ignore_case=*/true);
            have_rx[i] = true;
        }
    }

    SheetIntList candidates = ARRAY_INIT;
    if (rows - freeze > 0) array_reserve(&candidates, (size_t)(rows - freeze));
    for (int r = freeze; r < rows; r++) {
        bool keep = true;
        for (size_t i = 0; i < nf && keep; i++) {
            const SheetFilter *f = &view->filters.items[i];
            Str t = cell_text(wb, sheet, r, f->col);
            keep = text_passes(str_view(&t), f, have_rx[i] ? &compiled[i] : NULL);
            str_free(&t);
        }
        if (keep) array_push(&candidates, r);
    }
    for (size_t i = 0; i < nf; i++)
        if (have_rx[i]) regex_free(&compiled[i]);
    free(compiled);
    free(have_rx);

    if (view->sort.col >= 0 && view->sort.kind != SHEET_SORT_NONE && candidates.len) {
        SortKey *keys = (SortKey *)xcalloc(candidates.len, sizeof(SortKey));
        int numeric_count = 0, nonempty_count = 0;
        for (size_t i = 0; i < candidates.len; i++) {
            Str text = cell_text(wb, sheet, candidates.items[i], view->sort.col);
            SortKey *k = &keys[i];
            k->empty = text.len == 0;
            if (!k->empty) {
                nonempty_count++;
                k->numeric = parse_whole_number(str_view(&text), &k->number);
                if (k->numeric) numeric_count++;
                k->folded = lower_ascii(str_view(&text));
            }
            str_free(&text);
        }
        bool numeric_mode = view->sort.kind == SHEET_SORT_NUMBER;
        if (view->sort.kind == SHEET_SORT_AUTO) {
            // A simple majority, so one stray "n/a" in a price column
            // does not flip the whole column to string order.
            numeric_mode = nonempty_count > 0 && numeric_count * 2 >= nonempty_count;
        }

        size_t *perm = (size_t *)xmalloc(candidates.len * sizeof *perm);
        for (size_t i = 0; i < candidates.len; i++) perm[i] = i;
        // A stable sort, not just any sort: equal keys must keep their
        // original row order, so sorting by one column twice is
        // idempotent and sorting by column A then column B gives a
        // predictable A-within-B result instead of shuffling ties each
        // time.
        PermSort ps = {keys, numeric_mode, view->sort.descending};
        std_stable_sort(perm, candidates.len, &ps);
        for (size_t i = 0; i < candidates.len; i++) array_push(&view->order, candidates.items[perm[i]]);
        free(perm);
        for (size_t i = 0; i < candidates.len; i++) str_free(&keys[i].folded);
        free(keys);
    } else {
        for (size_t i = 0; i < candidates.len; i++) array_push(&view->order, candidates.items[i]);
    }
    array_free(&candidates);

    for (size_t d = 0; d < view->order.len; d++) {
        const int row = view->order.items[d];
        if (row >= 0 && (size_t)row < view->display_of.len) view->display_of.items[row] = (int)d;
    }
    view->visible_rows = (int)view->order.len;
}

int sheet_display_count(const SheetView *view) { return (int)view->order.len; }

int sheet_row_at_display(const SheetView *view, int disp) {
    if (disp < 0 || (size_t)disp >= view->order.len) return -1;
    return view->order.items[disp];
}

int sheet_display_of_row(const SheetView *view, int row) {
    if (row < 0 || (size_t)row >= view->display_of.len) return -1;
    return view->display_of.items[row];
}

int sheet_nearest_visible_display(const SheetView *view, int row) {
    const int count = sheet_display_count(view);
    if (count <= 0) return 0;
    const int direct = sheet_display_of_row(view, row);
    if (direct >= 0) return direct;
    // The row the cursor was on is hidden (a new filter) or gone. Land on
    // the next visible row *after* it so the cursor keeps moving the way
    // the user was already going, and only fall back to the last row when
    // there is nothing after it.
    for (int r = row + 1; r < (int)view->display_of.len; r++) {
        const int d = sheet_display_of_row(view, r);
        if (d >= 0) return d;
    }
    for (int r = min_int(row, (int)view->display_of.len) - 1; r >= 0; r--) {
        const int d = sheet_display_of_row(view, r);
        if (d >= 0) return d;
    }
    return count - 1;
}

bool sheet_display_range_contains(const SheetView *view, int anchor_row, int cursor_row, int row) {
    const int a = sheet_display_of_row(view, anchor_row);
    const int c = sheet_display_of_row(view, cursor_row);
    const int d = sheet_display_of_row(view, row);
    if (d < 0) return false;  // hidden rows are never part of a selection
    // An endpoint that is itself hidden (the filter changed under the
    // selection) falls back to its nearest visible neighbour rather than
    // collapsing the whole range to nothing.
    const int lo = a < 0 ? sheet_nearest_visible_display(view, anchor_row) : a;
    const int hi = c < 0 ? sheet_nearest_visible_display(view, cursor_row) : c;
    return d >= min_int(lo, hi) && d <= max_int(lo, hi);
}

bool sheet_row_passes(Workbook *wb, int sheet, int row, const SheetFilter *filters, size_t nfilters) {
    for (size_t i = 0; i < nfilters; i++) {
        Str t = cell_text(wb, sheet, row, filters[i].col);
        const bool ok = text_passes(str_view(&t), &filters[i], NULL);
        str_free(&t);
        if (!ok) return false;
    }
    return true;
}

// ============================================================================
// Analysis helpers
// ============================================================================

SheetColumnStats sheet_compute_stats(Workbook *wb, int sheet, const SheetView *view, int col, int disp0, int disp1) {
    SheetColumnStats st;
    memset(&st, 0, sizeof st);
    const int count = sheet_display_count(view);
    if (count <= 0 || col < 0) return st;
    const int lo = max_int(0, min_int(disp0, disp1));
    const int hi = min_int(count - 1, max_int(disp0, disp1));
    StrMap distinct;
    strmap_init(&distinct, 1);
    bool have_extremes = false;
    for (int d = lo; d <= hi; d++) {
        const int row = sheet_row_at_display(view, d);
        if (row < 0) continue;
        st.count++;
        Str text = cell_text(wb, sheet, row, col);
        if (text.len == 0) {
            str_free(&text);
            continue;
        }
        st.nonempty++;
        strmap_put(&distinct, str_view(&text), NULL);
        double num = 0;
        if (parse_whole_number(str_view(&text), &num)) {
            st.numeric++;
            st.sum += num;
            if (!have_extremes) {
                st.min = st.max = num;
                have_extremes = true;
            } else {
                // std::min(st.min, num) / std::max(st.max, num), argument order kept for NaN.
                st.min = num < st.min ? num : st.min;
                st.max = st.max < num ? num : st.max;
            }
        }
        str_free(&text);
    }
    st.distinct = (int)strmap_len(&distinct);
    strmap_free(&distinct);
    if (st.numeric > 0) st.mean = st.sum / (double)st.numeric;
    return st;
}

// Most frequent first, ties broken by value, so the checklist is
// deterministic across rebuilds (a hash-table walk is not).
static int tally_cmp(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const SheetValueTally *a = (const SheetValueTally *)x, *b = (const SheetValueTally *)y;
    if (a->count != b->count) return a->count > b->count ? -1 : 1;
    return compare_bytes(str_view(&a->value), str_view(&b->value));
}

void sheet_distinct_values(Workbook *wb, int sheet, const SheetView *view, int col, int value_cap, int row_cap,
                           bool *truncated, SheetValueTallyList *out) {
    if (truncated) *truncated = false;
    if (col < 0) return;
    const int count = sheet_display_count(view);
    const int freeze = max_int(0, view->freeze_rows);
    StrMap tally;
    strmap_init(&tally, sizeof(int));
    int scanned = 0;
    for (int d = freeze; d < count; d++) {
        if (row_cap > 0 && scanned >= row_cap) {
            if (truncated) *truncated = true;
            break;
        }
        const int row = sheet_row_at_display(view, d);
        if (row < 0) continue;
        scanned++;
        Str text = cell_text(wb, sheet, row, col);
        if (text.len) (*(int *)strmap_put(&tally, str_view(&text), NULL))++;
        str_free(&text);
    }
    const size_t base = out->len;
    for (size_t i = 0; i < strmap_len(&tally); i++) {
        SheetValueTally t;
        t.value = str_from(strmap_key_at(&tally, i));
        t.count = *(const int *)strmap_value_at(&tally, i);
        array_push(out, t);
    }
    strmap_free(&tally);
    // Keys are distinct, so the order is total and any sort gives the same result.
    sort_like_std(out->items + base, out->len - base, sizeof(SheetValueTally), tally_cmp, NULL);
    if (value_cap > 0 && (int)(out->len - base) > value_cap) {
        for (size_t i = base + (size_t)value_cap; i < out->len; i++) str_free(&out->items[i].value);
        out->len = base + (size_t)value_cap;
        if (truncated) *truncated = true;
    }
}

bool sheet_find_next(Workbook *wb, int sheet, const SheetView *view, StrView query, bool ignore_case, int from_disp,
                     int from_col, bool forward, int *out_disp, int *out_col) {
    if (query.len == 0) return false;
    if (sheet < 0 || (size_t)sheet >= wb->sheets.len) return false;
    const int count = sheet_display_count(view);
    const int cols = wb->sheets.items[sheet].max_col + 1;
    if (count <= 0 || cols <= 0) return false;
    Str needle = ignore_case ? lower_ascii(query) : str_from(query);

    // One flat index over the display grid, so "next match" wraps off the
    // end of a row into the next row and off the end of the sheet back to
    // the start -- the same shape as `n` in a text buffer.
    const long long total = (long long)count * (long long)cols;
    long long start = (long long)max_int(0, min_int(from_disp, count - 1)) * cols + max_int(0, min_int(from_col, cols - 1));
    bool found = false;
    for (long long step = 1; step <= total; step++) {
        long long at = forward ? start + step : start - step;
        at = ((at % total) + total) % total;
        const int d = (int)(at / cols);
        const int c = (int)(at % cols);
        const int row = sheet_row_at_display(view, d);
        if (row < 0) continue;
        Str text = cell_text(wb, sheet, row, c);
        if (ignore_case) {
            Str l = lower_ascii(str_view(&text));
            str_free(&text);
            text = l;
        }
        const bool hit = contains(str_view(&text), str_view(&needle));
        str_free(&text);
        if (hit) {
            if (out_disp) *out_disp = d;
            if (out_col) *out_col = c;
            found = true;
            break;
        }
    }
    str_free(&needle);
    return found;
}

/**
 * @brief Builds the row permutation sheet_apply_order_to_data would write: visible rows in display order, then hidden rows.
 * @param view View supplying the display order.
 * @param rows The sheet's row count (max_row + 1).
 * @param hidden_count Receives how many rows were appended because a filter hid them.
 * @param target Receives target[i] == the sheet row that ends up at row i.
 */
static void build_apply_target(const SheetView *view, int rows, int *hidden_count, SheetIntList *target) {
    const size_t nrows = (size_t)max_int(0, rows);
    if (nrows) array_reserve(target, nrows);
    char *taken = (char *)xcalloc(nrows ? nrows : 1, 1);
    for (int d = 0; d < sheet_display_count(view); d++) {
        const int row = sheet_row_at_display(view, d);
        if (row < 0 || row >= rows || taken[row]) continue;
        taken[row] = 1;
        array_push(target, row);
    }
    int hidden = 0;
    for (int r = 0; r < rows; r++) {
        if (!taken[r]) {
            array_push(target, r);
            hidden++;
        }
    }
    free(taken);
    if (hidden_count) *hidden_count = hidden;
}

bool sheet_apply_would_move_formula(const Workbook *wb, int sheet, const SheetView *view) {
    if (sheet < 0 || (size_t)sheet >= wb->sheets.len) return false;
    const Sheet *sh = &wb->sheets.items[sheet];
    const int rows = sh->max_row + 1;
    const int cols = sh->max_col + 1;
    SheetIntList target = ARRAY_INIT;
    build_apply_target(view, rows, NULL, &target);
    bool moves = false;
    for (size_t i = 0; i < target.len && !moves; i++) {
        // A row that is not moving cannot be broken by the move.
        if (target.items[i] == (int)i) continue;
        for (int c = 0; c < cols; c++) {
            const Cell *cell = sheet_find_cell(sh, target.items[i], c);
            if (cell && cell->kind == SHEET_CELL_FORMULA) {
                moves = true;
                break;
            }
        }
    }
    array_free(&target);
    return moves;
}

SheetApplyResult sheet_apply_order_to_data(Workbook *wb, int sheet, SheetView *view) {
    SheetApplyResult res;
    memset(&res, 0, sizeof res);
    if (sheet < 0 || (size_t)sheet >= wb->sheets.len) return res;
    const int rows = wb->sheets.items[sheet].max_row + 1;
    const int cols = wb->sheets.items[sheet].max_col + 1;
    if (rows <= 0 || cols <= 0) return res;

    // Visible rows in display order, then the rows a filter is hiding, in
    // their original relative order. Appending rather than dropping them
    // is the difference between "apply this view" and "delete the data I
    // filtered out" -- the second is never what a sort-and-save is asking
    // for, and this operation is otherwise reversible only through undo.
    SheetIntList target = ARRAY_INIT;
    build_apply_target(view, rows, &res.hidden_rows, &target);
    for (size_t i = 0; i < target.len; i++) {
        if (target.items[i] != (int)i) res.moved_rows++;
    }
    if (res.moved_rows == 0) {
        array_free(&target);
        return res;
    }
    res.moved_formula = sheet_apply_would_move_formula(wb, sheet, view);

    // Snapshot every raw first: writing row by row in place would
    // overwrite source rows that later target positions still need.
    StrList *snapshot = (StrList *)xcalloc(target.len, sizeof(StrList));
    for (size_t i = 0; i < target.len; i++) {
        const Sheet *sh = &wb->sheets.items[sheet];
        for (int c = 0; c < cols; c++) {
            const Cell *cell = sheet_find_cell(sh, target.items[i], c);
            strlist_push(&snapshot[i], cell ? str_view(&cell->raw) : SV_LIT(""));
        }
    }
    for (size_t i = 0; i < target.len; i++) {
        for (int c = 0; c < cols; c++) sheet_set_cell_raw(wb, sheet, (int)i, c, str_view(&snapshot[i].items[c]));
        strlist_free(&snapshot[i]);
    }
    free(snapshot);

    // Row heights are keyed by sheet row, so they have to travel with the
    // data they were set for -- otherwise a row the user made tall to
    // read a long value leaves its height behind on whatever sorts into
    // its old position.
    if (intmap_len(&view->row_h)) {
        IntMap moved;
        intmap_init(&moved, sizeof(int));
        for (size_t i = 0; i < target.len; i++) {
            const int *h = (const int *)intmap_get(&view->row_h, (uint64_t)(int64_t)target.items[i]);
            if (h) *(int *)intmap_put(&moved, (uint64_t)(int64_t)(int)i, NULL) = *h;
        }
        intmap_free(&view->row_h);
        view->row_h = moved;
    }
    array_free(&target);

    // The data now carries the order, so the view goes back to the
    // identity. Filters stay: the rows they hide are simply at the bottom
    // now, which is exactly what the user is still looking at.
    sheet_sort_init(&view->sort);
    sheet_mark_order_dirty(view);
    res.changed = true;
    return res;
}

bool sheet_parse_column_arg(StrView text, int *out) {
    size_t a = 0;
    while (a < text.len && is_blank_tab(text.ptr[a])) a++;
    if (a == text.len) return false;
    size_t z = text.len - 1;
    while (is_blank_tab(text.ptr[z])) z--;
    const StrView arg = sv_sub(text, a, z - a + 1);
    bool all_alpha = true, all_digit = true;
    for (size_t i = 0; i < arg.len; i++) {
        const unsigned char u = (unsigned char)arg.ptr[i];
        if (!isalpha(u)) all_alpha = false;
        if (!isdigit(u)) all_digit = false;
    }
    if (all_alpha) {
        // Reuses the formula parser's own A1-notation column mapping
        // (formula.h), so ":MepSheetSort AB" and "=SUM(AB1:AB9)" can
        // never disagree about which column AB is -- upper-cased first,
        // because that function only accepts 'A'..'Z' (it parses formula
        // text, which is canonicalized by the time it gets there) and a
        // command line is typed by hand.
        Str upper = str_from(arg);
        str_ascii_upper(&upper);
        const int col = formula_column_letters_to_index(str_view(&upper));
        str_free(&upper);
        if (col < 0) return false;
        if (out) *out = col;
        return true;
    }
    if (all_digit) {
        Str digits = str_from(arg);
        const long v = strtol(str_cstr(&digits), NULL, 10);
        str_free(&digits);
        if (v < 1) return false;
        if (out) *out = (int)(v - 1);
        return true;
    }
    return false;
}

bool sheet_parse_filter_op(StrView text, SheetFilterKind *out) {
    SheetFilterKind op = SHEET_FILTER_CONTAINS;
    if (sv_eq_cstr(text, "=") || sv_eq_cstr(text, "==")) {
        op = SHEET_FILTER_EQUALS;
    } else if (sv_eq_cstr(text, "!=") || sv_eq_cstr(text, "<>")) {
        op = SHEET_FILTER_NOT_EQUALS;
    } else if (sv_eq_cstr(text, "~")) {
        op = SHEET_FILTER_CONTAINS;
    } else if (sv_eq_cstr(text, "!~")) {
        op = SHEET_FILTER_NOT_CONTAINS;
    } else if (sv_eq_cstr(text, ">")) {
        op = SHEET_FILTER_GREATER;
    } else if (sv_eq_cstr(text, "<")) {
        op = SHEET_FILTER_LESS;
    } else if (sv_eq_cstr(text, "empty")) {
        op = SHEET_FILTER_EMPTY;
    } else if (sv_eq_cstr(text, "nonempty")) {
        op = SHEET_FILTER_NON_EMPTY;
    } else if (sv_eq_cstr(text, "re")) {
        op = SHEET_FILTER_REGEX;
    } else {
        return false;
    }
    if (out) *out = op;
    return true;
}

Str sheet_view_summary(const SheetView *view) {
    Str out = STR_INIT;
    if (view->sort.col >= 0 && view->sort.kind != SHEET_SORT_NONE) {
        Str letters = formula_column_index_to_letters(view->sort.col);
        str_append_cstr(&out, "sort ");
        str_append(&out, str_view(&letters));
        str_append_cstr(&out, view->sort.descending ? " desc" : " asc");
        str_free(&letters);
    }
    if (view->filters.len) {
        if (out.len) str_append_cstr(&out, ", ");
        str_appendf(&out, "%zu", view->filters.len);
        str_append_cstr(&out, view->filters.len == 1 ? " filter" : " filters");
    }
    return out;
}

bool sheet_looks_like_header(const Sheet *sh) {
    if (sh->max_row < 1) return false;
    StrList seen = STRLIST_INIT;
    bool header = true;
    for (int c = 0; c <= sh->max_col && header; c++) {
        const Cell *cell = sheet_find_cell(sh, 0, c);
        if (!cell || cell->kind != SHEET_CELL_TEXT || cell->raw.len == 0) {
            header = false;
            break;
        }
        Str lower = lower_ascii(str_view(&cell->raw));
        for (size_t i = 0; i < seen.len; i++) {
            if (sv_eq(str_view(&seen.items[i]), str_view(&lower))) {
                header = false;
                break;
            }
        }
        if (header) strlist_push(&seen, str_view(&lower));
        str_free(&lower);
    }
    strlist_free(&seen);
    return header;
}

// The byte length of the first `n` codepoints of `text`.
static size_t utf8_prefix_bytes(StrView text, int n) {
    size_t i = 0;
    for (int seen = 0; i < text.len && seen < n; seen++) {
        i++;
        while (i < text.len && ((unsigned char)text.ptr[i] & 0xC0) == 0x80) i++;
    }
    return i;
}

#define kEllipsis "\xE2\x80\xA6"    // U+2026
#define kReturnMark "\xE2\x8F\x8E"  // U+23CE -- JetBrains Mono has no U+21B5

// `line` cut to `max_cols` characters with an ellipsis in the last one.
static Str ellipsize(StrView line, int max_cols) {
    if (max_cols <= 1) return str_from_cstr(kEllipsis);
    Str s = str_from(sv_sub(line, 0, utf8_prefix_bytes(line, max_cols - 1)));
    str_append_cstr(&s, kEllipsis);
    return s;
}

// Greedy word wrap of one newline-free paragraph. A word longer than a
// whole line is broken mid-word rather than left to overflow.
static void wrap_paragraph(StrView para, int max_cols, StrList *out) {
    Str line = STR_INIT;
    int line_cols = 0;
    size_t i = 0;
    while (i <= para.len) {
        size_t sp = sv_find_char(para, ' ', i);
        if (sp == SV_NPOS) sp = para.len;
        Str word = str_from(sv_sub(para, i, sp - i));
        i = sp + 1;
        if (word.len == 0 && sp < para.len) {
            str_free(&word);
            continue;
        }
        int word_cols = sheet_text_columns(str_view(&word));
        if (line_cols > 0 && line_cols + 1 + word_cols <= max_cols) {
            str_push(&line, ' ');
            str_append(&line, str_view(&word));
            line_cols += 1 + word_cols;
            str_free(&word);
            continue;
        }
        if (line_cols > 0) {
            strlist_push(out, str_view(&line));
            str_clear(&line);
            line_cols = 0;
        }
        while (word_cols > max_cols) {
            const size_t cut = utf8_prefix_bytes(str_view(&word), max_cols);
            strlist_push(out, sv_sub(str_view(&word), 0, cut));
            str_erase(&word, 0, cut);
            word_cols -= max_cols;
        }
        str_free(&line);
        line = word;
        line_cols = word_cols;
    }
    strlist_push(out, str_view(&line));
    str_free(&line);
}

int sheet_text_columns(StrView text) {
    int n = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (((unsigned char)text.ptr[i] & 0xC0) != 0x80) n++;
    }
    return n;
}

// The paragraphs of `text` (split on '\n', a trailing '\r' dropped), each
// wrapped into `lines`; with `max_lines` >= 0 the walk stops once more
// than that many lines exist.
static void wrap_text(StrView text, int max_cols, int max_lines, StrList *lines) {
    size_t start = 0;
    while (start <= text.len) {
        size_t nl = sv_find_char(text, '\n', start);
        if (nl == SV_NPOS) nl = text.len;
        StrView para = sv_sub(text, start, nl - start);
        if (para.len && para.ptr[para.len - 1] == '\r') para.len--;
        wrap_paragraph(para, max_cols, lines);
        start = nl + 1;
        if (max_lines >= 0 && (int)lines->len > max_lines) break;
    }
}

void sheet_layout_cell_text(StrView text, int max_cols, int max_lines, StrList *out) {
    if (max_cols < 1 || max_lines < 1 || text.len == 0) return;
    if (max_lines == 1) {
        // One line: a newline cannot break the line, so it is shown as a
        // mark -- dropping it would run two lines' words together.
        Str flat = STR_INIT;
        for (size_t i = 0; i < text.len; i++) {
            if (text.ptr[i] == '\r') continue;
            if (text.ptr[i] == '\n') str_append_cstr(&flat, " " kReturnMark " ");
            else str_push(&flat, text.ptr[i]);
        }
        if (sheet_text_columns(str_view(&flat)) <= max_cols) {
            strlist_push(out, str_view(&flat));
        } else {
            Str e = ellipsize(str_view(&flat), max_cols);
            strlist_push(out, str_view(&e));
            str_free(&e);
        }
        str_free(&flat);
        return;
    }
    StrList lines = STRLIST_INIT;
    wrap_text(text, max_cols, max_lines, &lines);
    if ((int)lines.len > max_lines) {
        for (size_t i = (size_t)max_lines; i < lines.len; i++) str_free(&lines.items[i]);
        lines.len = (size_t)max_lines;
        Str *last = &lines.items[lines.len - 1];
        Str repl;
        if (sheet_text_columns(str_view(last)) < max_cols) {
            repl = str_from(str_view(last));
            str_append_cstr(&repl, kEllipsis);
        } else {
            repl = ellipsize(str_view(last), max_cols);
        }
        str_free(last);
        *last = repl;
    }
    for (size_t i = 0; i < lines.len; i++) strlist_push(out, str_view(&lines.items[i]));
    strlist_free(&lines);
}

int sheet_wrapped_line_count(StrView text, int max_cols) {
    if (text.len == 0 || max_cols < 1) return 1;
    StrList lines = STRLIST_INIT;
    wrap_text(text, max_cols, -1, &lines);
    const int n = max_int(1, (int)lines.len);
    strlist_free(&lines);
    return n;
}

void sheet_display_range_rows(const SheetView *view, int anchor_row, int cursor_row, SheetIntList *out) {
    const int a = sheet_display_of_row(view, anchor_row);
    const int c = sheet_display_of_row(view, cursor_row);
    if (a < 0 && c < 0) {
        // Both corners past the data (or both hidden): the rows themselves,
        // which hold nothing but are what the user selected.
        for (int r = min_int(anchor_row, cursor_row); r <= max_int(anchor_row, cursor_row); r++) array_push(out, r);
        return;
    }
    const int lo_d = a < 0 ? sheet_nearest_visible_display(view, anchor_row) : a;
    const int hi_d = c < 0 ? sheet_nearest_visible_display(view, cursor_row) : c;
    for (int d = min_int(lo_d, hi_d); d <= max_int(lo_d, hi_d); d++) {
        const int r = sheet_row_at_display(view, d);
        if (r >= 0) array_push(out, r);
    }
}

Str sheet_block_to_csv(Workbook *wb, int sheet, const int *rows, size_t nrows, int c0, int c1) {
    Str out = STR_INIT;
    for (size_t i = 0; i < nrows; i++) {
        for (int c = c0; c <= c1; c++) {
            if (c > c0) str_push(&out, ',');
            Str t = sheet_csv_cell_text(wb, sheet, rows[i], c);
            Str e = sheet_csv_escape_field(str_view(&t));
            str_append(&out, str_view(&e));
            str_free(&e);
            str_free(&t);
        }
        str_push(&out, '\n');
    }
    return out;
}
