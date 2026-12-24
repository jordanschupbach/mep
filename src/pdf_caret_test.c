// mep-pdf-caret-test: how smoothly annotate mode's keyboard caret moves
// over a real PDF, measured on the editor's own caret code.
//
// Usage: mep-pdf-caret-test [file.pdf ...]
//   With no arguments it runs on test/pdf_fixtures/twocolumn_header.pdf
//   (generated locally by `just pdf-fixtures`; skipped when absent, like
//   the other fixture-driven PDF tests). Point it at any PDF -- a
//   two-column paper is the interesting case -- to judge that file.
//
// The caret is driven exactly as typing drives it (ed_pdf_caret_key,
// the same editor_pdf_caret_move the keyboard reaches) in a fixed 900x700
// viewport with the page fit to its width, so a page is taller than the
// screen and the caret has to scroll the view to stay on it.
//
// Hard checks (a failure means the caret is broken, not merely rough):
//   * entering annotate mode puts the caret on screen, wherever the view
//     was scrolled to, and does not move the view to do it;
//   * after every keystroke the caret is on screen;
//   * `j` visits every row of every page exactly once, in order, and `k`
//     retraces that walk exactly;
//   * `l` never steps backwards along a line;
//   * after scrolling the view away from the caret, the next motion
//     carries on from what is on screen rather than yanking the view back.
//
// Smoothness report (printed per document; judged, not just counted):
//   line steps  -- `j` to the next line down the same column (what most
//                  steps should be);
//   up jumps    -- `j` moving UP the page: the top of the next column or
//                  block. A two-column page needs about one per column
//                  break; many more means rows are out of reading order;
//   gap steps   -- `j` moving down by more than 2.5 line pitches (past a
//                  heading, figure or display equation);
//   view jumps  -- keystrokes that scrolled the view by more than half a
//                  screen (unavoidable at a column break or page turn;
//                  anything else is the caret dragging the view around);
//   x jitter    -- line steps that moved sideways by more than a quarter
//                  of the page's text width (a caret that should go
//                  straight down a column lurching across it);
//   latency     -- wall time per keystroke, mean and worst.
//
// Driven windowlessly through the shared editor-test fixture
// (src/pure_c/tests/fixture.c), like mep-editor-fold-test.

#include "pure_c/tests/fixture.h"
#include "base/array.h"
#include "base/thread.h"
#include "pdf_doc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;
static int g_checks = 0;

static void report(bool ok, const char *what, const char *detail) {
    g_checks++;
    if (ok) {
        printf("  ok   %s\n", what);
        return;
    }
    g_failures++;
    printf("  FAIL %s\n       %s\n", what, detail);
}

#define kViewW 900
#define kViewH 700

static double dmax2(double a, double b) { return a < b ? b : a; }
static double dmin2(double a, double b) { return b < a ? b : a; }

// The page fit to the viewport's width -- the usual way to read a paper,
// and the one where a page is taller than the screen.
static void fit_width(PdfSession *s) {
    const double pw = pdf_file_page_width_pt(s->doc->file, s->page);
    if (pw > 0 && s->rendered_scale > 0) s->zoom = (float)(kViewW / (pw * (double)s->rendered_scale));
    s->pan_x = 0;
}

static double page_screen_h(const PdfSession *s, int page) {
    return pdf_file_page_height_pt(s->doc->file, page) * (double)s->rendered_scale * (double)s->zoom;
}

// The view's absolute position down the whole document, px -- so a
// scroll across a page boundary measures as the distance it really is.
static double abs_scroll(const PdfSession *s) {
    double y = 0;
    for (int p = 0; p < s->page; ++p) y += page_screen_h(s, p) + (double)EDITOR_PDF_PAGE_GAP_PX;
    return y + (double)s->scroll_y;
}

static bool in_view(const PdfCaretReport *c) {
    return c->screen_top >= -0.5 && c->screen_bottom <= (double)c->viewport_h + 0.5;
}

typedef struct {
    char s[400];
} WhereBuf;

static WhereBuf where(const PdfCaretReport *c) {
    WhereBuf b;
    snprintf(b.s, sizeof b.s, "page %d row %d/%d col %d '%s' screen %.0f..%.0f of %d", c->page + 1, c->row + 1, c->rows,
             c->col + 1, str_cstr(&c->text), c->screen_top, c->screen_bottom, c->viewport_h);
    return b;
}

typedef struct {
    EditorState *ed;
    PdfSession *s;
    bool ok;
} Fixture;

static void fixture_open(Fixture *f, const char *path) {
    f->ed = editor_new();
    f->s = NULL;
    f->ok = false;
    ed_load_file(f->ed, sv_from_cstr(path), false);
    f->s = ed_ensure_pdf_session(f->ed, ed_active_pane_id(f->ed), ed_current_buffer_id(f->ed));
    if (!f->s || !f->s->doc || pdf_file_page_count(f->s->doc->file) <= 0) return;
    ed_resize_pdf_viewport(f->ed, ed_active_pane_id(f->ed), kViewW, kViewH);
    fit_width(f->s);
    f->ok = true;
}
static void fixture_close(Fixture *f) { editor_free(f->ed); }
static void fixture_view(Fixture *f, int page, double scroll_y) {
    f->s->page = page;
    f->s->scroll_y = (float)scroll_y;
}
static void fixture_annotate(Fixture *f) { ed_run_command(f->ed, SV_LIT("pdfannotate")); }
static bool fixture_caret(Fixture *f, PdfCaretReport *c) { return ed_pdf_caret_state(f->ed, c); }
static int page_count(const Fixture *f) { return pdf_file_page_count(f->s->doc->file); }

// --- spawning ---

static void check_spawn_in_view(const char *path) {
    Fixture f;
    fixture_open(&f, path);
    if (!f.ok) {
        fixture_close(&f);
        return;
    }
    const int pages = page_count(&f);
    int tried = 0, inview = 0, view_kept = 0;
    char first_bad[600] = "";
    static const double fracs[] = {0.0, 0.2, 0.45, 0.7};
    for (int p = 0; p < pages; ++p) {
        const double h = page_screen_h(f.s, p);
        for (size_t fi = 0; fi < sizeof fracs / sizeof fracs[0]; ++fi) {
            const double sy = dmax2(0.0, dmin2(fracs[fi] * h, h - kViewH * 0.5));
            fixture_view(&f, p, sy);
            const double before = abs_scroll(f.s);
            fixture_annotate(&f);
            PdfCaretReport c = PDF_CARET_REPORT_INIT;
            if (!fixture_caret(&f, &c)) {  // a page with no text: nothing to place
                str_free(&c.text);
                continue;
            }
            ++tried;
            if (in_view(&c))
                ++inview;
            else if (!first_bad[0])
                snprintf(first_bad, sizeof first_bad, "view at page %d +%.0fpx: %s", p + 1, sy, where(&c).s);
            if (fabs(abs_scroll(f.s) - before) < 1.0) ++view_kept;
            str_free(&c.text);
        }
    }
    char what[160];
    snprintf(what, sizeof what, "entering annotate mode puts the caret on screen (%d/%d view positions)", inview, tried);
    report(tried > 0 && inview == tried, what, first_bad);
    snprintf(what, sizeof what, "...without scrolling the view to do it (%d/%d)", view_kept, tried);
    report(tried > 0 && view_kept == tried, what, "the view moved when annotate mode was entered");
    fixture_close(&f);
}

// After the view has been scrolled away from the caret (mouse wheel,
// PageDown), the next motion should start from what is on screen.
static void check_scrolled_away_then_move(const char *path) {
    Fixture f;
    fixture_open(&f, path);
    if (!f.ok) {
        fixture_close(&f);
        return;
    }
    fixture_view(&f, 0, 0);
    fixture_annotate(&f);
    const int pages = page_count(&f);
    // Scroll somewhere well away: the middle of the last page (or of the
    // only one), keeping the caret where it was.
    const int p = pages - 1;
    const double sy = dmax2(0.0, page_screen_h(f.s, p) * 0.4);
    fixture_view(&f, p, sy);
    const double before = abs_scroll(f.s);
    ed_pdf_caret_key(f.ed, 'j');
    PdfCaretReport c = PDF_CARET_REPORT_INIT;
    const bool have = fixture_caret(&f, &c);
    report(have && in_view(&c), "a motion after scrolling away lands on screen", have ? where(&c).s : "no caret");
    char detail[80];
    snprintf(detail, sizeof detail, "view moved %dpx", (int)(abs_scroll(f.s) - before));
    report(fabs(abs_scroll(f.s) - before) < kViewH * 0.5, "...and does not drag the view back to where the caret was",
           detail);
    str_free(&c.text);
    fixture_close(&f);
}

// --- walks ---

typedef struct {
    PdfCaretReport c;
    double abs_scroll;
    double scroll_y;  // the anchor page's own offset: < 0 shows the page above it
    double ms;
} Step;

typedef ARRAY(Step) StepList;

static void steps_free(StepList *l) {
    for (size_t i = 0; i < l->len; ++i) str_free(&l->items[i].c.text);
    array_free(l);
}

static StepList walk(Fixture *f, int key, size_t max_steps, Step *start) {
    StepList out = ARRAY_INIT;
    PdfCaretReport c = PDF_CARET_REPORT_INIT;
    fixture_caret(f, &c);
    start->c = c;
    start->abs_scroll = abs_scroll(f->s);
    start->scroll_y = (double)f->s->scroll_y;
    start->ms = 0;
    for (size_t i = 0; i < max_steps; ++i) {
        const int64_t t0 = time_monotonic_ns();
        ed_pdf_caret_key(f->ed, key);
        const int64_t t1 = time_monotonic_ns();
        PdfCaretReport n = PDF_CARET_REPORT_INIT;
        if (!fixture_caret(f, &n)) {
            str_free(&n.text);
            break;
        }
        const Step *prev = out.len == 0 ? start : &array_last(&out);
        if (n.page == prev->c.page && n.row == prev->c.row && n.col == prev->c.col) {  // the end: nowhere further to go
            str_free(&n.text);
            break;
        }
        Step st = {n, abs_scroll(f->s), (double)f->s->scroll_y, (double)(t1 - t0) / 1e6};
        array_push(&out, st);
    }
    return out;
}

static int cmp_double(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

typedef struct {
    int rows, lines, up, gaps, view_jumps, jitter, steps;
    double ms, ms_max, text_w;
} PageStats;

static void check_j_walk(const char *path) {
    Fixture f;
    fixture_open(&f, path);
    if (!f.ok) {
        fixture_close(&f);
        return;
    }
    fixture_view(&f, 0, 0);
    fixture_annotate(&f);
    ed_pdf_caret_key(f.ed, 'g');
    Step start;
    StepList steps = walk(&f, 'j', 200000, &start);

    // Every row of every page once, in order.
    int skipped = 0, invisible = 0;
    char first_skip[900] = "", first_invisible[450] = "";
    ARRAY(double) pitches = ARRAY_INIT;
    const Step *prev = &start;
    for (size_t i = 0; i < steps.len; ++i) {
        const Step *s = &steps.items[i];
        const bool next_row = s->c.page == prev->c.page && s->c.row == prev->c.row + 1;
        const bool next_page = s->c.page == prev->c.page + 1 && s->c.row == 0 && prev->c.row == prev->c.rows - 1;
        if (!next_row && !next_page) {
            ++skipped;
            if (!first_skip[0]) snprintf(first_skip, sizeof first_skip, "%s  ->  %s", where(&prev->c).s, where(&s->c).s);
        }
        if (!in_view(&s->c)) {
            ++invisible;
            if (!first_invisible[0]) snprintf(first_invisible, sizeof first_invisible, "%s", where(&s->c).s);
        }
        if (next_row) {
            const double dy = prev->c.top - s->c.top;
            if (dy > 0) array_push(&pitches, dy);
        }
        prev = s;
    }
    const PdfCaretReport *last = steps.len == 0 ? &start.c : &array_last(&steps).c;
    const int pages = page_count(&f);
    char what[200];
    snprintf(what, sizeof what, "j visits every row in order, none skipped or repeated (%zu steps)", steps.len);
    report(skipped == 0, what, first_skip);
    report(last->page == pages - 1 && last->row == last->rows - 1, "j reaches the last row of the last page",
           where(last).s);
    snprintf(what, sizeof what, "the caret stays on screen through the whole j walk (%d off)", invisible);
    report(invisible == 0, what, first_invisible);

    // A page turn scrolls only as far as the caret needs: the end of the
    // page just left is still on screen above the new page's first row,
    // rather than the new page jumping to the top of the view.
    int turns = 0, snapped = 0;
    char first_snap[450] = "";
    for (size_t i = 0; i < steps.len; ++i) {
        const Step *s = &steps.items[i];
        const Step *p = i == 0 ? &start : &steps.items[i - 1];
        if (s->c.page != p->c.page + 1) continue;
        ++turns;
        if (s->scroll_y >= 0) {
            ++snapped;
            if (!first_snap[0])
                snprintf(first_snap, sizeof first_snap, "%s  (anchor scroll %.0f)", where(&s->c).s, s->scroll_y);
        }
    }
    snprintf(what, sizeof what, "a j page turn keeps the end of the previous page on screen (%d/%d turns)",
             turns - snapped, turns);
    report(snapped == 0, what, first_snap);

    // The reverse walk retraces it exactly.
    Step kstart;
    StepList back = walk(&f, 'k', steps.len + 10, &kstart);
    bool retraced = back.len == steps.len;
    char first_diff[600] = "";
    for (size_t i = 0; retraced && i < back.len; ++i) {
        // back[i] should sit where the forward walk was one step earlier.
        const size_t fi = steps.len - 1 - i;
        const PdfCaretReport *want = fi == 0 ? &start.c : &steps.items[fi - 1].c;
        if (back.items[i].c.page != want->page || back.items[i].c.row != want->row) {
            retraced = false;
            snprintf(first_diff, sizeof first_diff, "%s  expected page %d row %d", where(&back.items[i].c).s,
                     want->page + 1, want->row + 1);
        }
    }
    int k_invisible = 0;
    for (size_t i = 0; i < back.len; ++i) k_invisible += in_view(&back.items[i].c) ? 0 : 1;
    report(retraced, "k retraces the j walk exactly", !first_diff[0] ? "different number of steps" : first_diff);
    // ...and back up across a page: the top of the page just left stays
    // on screen below the previous page's last row.
    int kturns = 0, ksnapped = 0;
    char first_ksnap[450] = "";
    for (size_t i = 0; i < back.len; ++i) {
        const Step *s = &back.items[i];
        const Step *p = i == 0 ? &kstart : &back.items[i - 1];
        if (s->c.page != p->c.page - 1) continue;
        ++kturns;
        if (s->scroll_y + kViewH <= page_screen_h(f.s, s->c.page) + (double)EDITOR_PDF_PAGE_GAP_PX) {
            ++ksnapped;
            if (!first_ksnap[0])
                snprintf(first_ksnap, sizeof first_ksnap, "%s  (anchor scroll %.0f)", where(&s->c).s, s->scroll_y);
        }
    }
    snprintf(what, sizeof what, "a k page turn keeps the top of the next page on screen (%d/%d turns)",
             kturns - ksnapped, kturns);
    report(ksnapped == 0, what, first_ksnap);
    snprintf(what, sizeof what, "the caret stays on screen through the whole k walk (%d off)", k_invisible);
    report(k_invisible == 0, what, "");

    // --- the smoothness report ---
    if (pitches.len) qsort(pitches.items, pitches.len, sizeof pitches.items[0], cmp_double);
    const double pitch = pitches.len == 0 ? 12.0 : pitches.items[pitches.len / 2];
    const StrView base = path_basename(sv_from_cstr(path));
    printf("\n  smoothness, j over %.*s (line pitch %.1fpt):\n", (int)base.len, base.ptr, pitch);
    printf("    %-5s %5s %6s %5s %5s %6s %7s %9s\n", "page", "rows", "lines", "up", "gaps", "viewJ", "xJitter",
           "ms avg/max");
    PageStats *ps = calloc((size_t)pages, sizeof *ps);
    // A page's text width, for judging sideways motion.
    {
        double *lo = malloc((size_t)pages * sizeof *lo), *hi = malloc((size_t)pages * sizeof *hi);
        for (int p = 0; p < pages; ++p) {
            lo[p] = 1e9;
            hi[p] = -1e9;
        }
        for (size_t i = 0; i <= steps.len; ++i) {
            const PdfCaretReport *c = i == 0 ? &start.c : &steps.items[i - 1].c;
            // No caret at all (a page with no text): page -1, nothing to
            // note. (Upstream's C++ indexed [-1] here and corrupted the heap.)
            if (c->page < 0 || c->page >= pages) continue;
            lo[c->page] = dmin2(lo[c->page], c->left);
            hi[c->page] = dmax2(hi[c->page], c->right);
            ps[c->page].rows = c->rows;
        }
        for (int p = 0; p < pages; ++p) ps[p].text_w = dmax2(1.0, hi[p] - lo[p]);
        free(lo);
        free(hi);
    }
    int total_up = 0, total_view = 0, total_jitter = 0, total_lines = 0, total_gaps = 0;
    double total_ms = 0, worst_ms = 0;
    prev = &start;
    for (size_t i = 0; i < steps.len; ++i) {
        const Step *s = &steps.items[i];
        PageStats *st = &ps[s->c.page];
        st->steps++;
        st->ms += s->ms;
        st->ms_max = dmax2(st->ms_max, s->ms);
        total_ms += s->ms;
        worst_ms = dmax2(worst_ms, s->ms);
        if (fabs(s->abs_scroll - prev->abs_scroll) > kViewH * 0.5) {
            st->view_jumps++;
            total_view++;
        }
        if (s->c.page == prev->c.page) {
            const double dy = prev->c.top - s->c.top;
            if (dy < -0.5 * pitch) {
                st->up++;
                total_up++;
            } else if (dy > 2.5 * pitch) {
                st->gaps++;
                total_gaps++;
            } else {
                st->lines++;
                total_lines++;
                const double dx = fabs((s->c.left + s->c.right) / 2 - (prev->c.left + prev->c.right) / 2);
                if (dx > 0.25 * st->text_w) {
                    st->jitter++;
                    total_jitter++;
                }
            }
        }
        prev = s;
    }
    for (int p = 0; p < pages; ++p) {
        const PageStats *st = &ps[p];
        printf("    %-5zu %5d %6d %5d %5d %6d %7d %5.2f/%-5.1f\n", (size_t)p + 1, st->rows, st->lines, st->up, st->gaps,
               st->view_jumps, st->jitter, st->steps ? st->ms / st->steps : 0.0, st->ms_max);
    }
    const double n = dmax2(1, (double)steps.len);
    printf("    all   %5zu %6d %5d %5d %6d %7d %5.2f/%-5.1f\n", steps.len + 1, total_lines, total_up, total_gaps,
           total_view, total_jitter, total_ms / n, worst_ms);
    printf("    %.1f%% of steps are plain line steps; %.1f%% jitter sideways; %.1f%% jump the view\n\n",
           100.0 * total_lines / n, 100.0 * total_jitter / n, 100.0 * total_view / n);
    // Judged: most motion is a plain line step, the view rarely jumps,
    // and a step never takes long enough to feel.
    char detail[120];
    report(total_lines >= 0.8 * n, "at least 80% of j steps are plain line steps", "");
    snprintf(detail, sizeof detail, "%d jumps over %d pages", total_view, pages);
    report(total_view <= 3 * pages, "the view jumps at most ~3 times a page (column break, block, page turn)", detail);
    snprintf(detail, sizeof detail, "%d lurches", total_jitter);
    report(total_jitter <= dmax2(2.0, 0.02 * n), "j rarely lurches sideways (<= 2% of steps)", detail);
    snprintf(detail, sizeof detail, "%fms", worst_ms);
    report(worst_ms < 250.0, "no keystroke takes a quarter of a second", detail);

    free(ps);
    array_free(&pitches);
    steps_free(&back);
    str_free(&kstart.c.text);
    steps_free(&steps);
    str_free(&start.c.text);
    fixture_close(&f);
}

static void check_l_walk(const char *path) {
    Fixture f;
    fixture_open(&f, path);
    if (!f.ok) {
        fixture_close(&f);
        return;
    }
    const int pc = page_count(&f);
    const int pages = pc < 3 ? pc : 3;  // characters are many; a few pages is plenty
    int backwards = 0, invisible = 0;
    size_t total = 0;
    double worst_ms = 0;
    char first_back[900] = "", first_invisible[450] = "";
    for (int p = 0; p < pages; ++p) {
        fixture_view(&f, p, 0);
        fixture_annotate(&f);
        ed_pdf_caret_key(f.ed, 'g');
        Step start;
        StepList steps = walk(&f, 'l', 100000, &start);
        const Step *prev = &start;
        for (size_t i = 0; i < steps.len; ++i) {
            const Step *s = &steps.items[i];
            if (s->c.page != p) break;  // l stops at the page's end; just in case
            ++total;
            worst_ms = dmax2(worst_ms, s->ms);
            if (s->c.row == prev->c.row && s->c.left < prev->c.left - 0.5) {
                // Sub/superscripts legitimately follow their base, and a
                // display equation's operator limits sit under it, so a
                // small step back within the glyph's own width is fine;
                // a real reversal is a whole glyph or more.
                if (prev->c.left - s->c.left > (prev->c.right - prev->c.left) + 1.0) {
                    ++backwards;
                    if (!first_back[0])
                        snprintf(first_back, sizeof first_back, "%s  ->  %s", where(&prev->c).s, where(&s->c).s);
                }
            }
            if (!in_view(&s->c)) {
                ++invisible;
                if (!first_invisible[0]) snprintf(first_invisible, sizeof first_invisible, "%s", where(&s->c).s);
            }
            prev = s;
        }
        steps_free(&steps);
        str_free(&start.c.text);
    }
    char what[200], detail[80];
    snprintf(what, sizeof what, "l never steps backwards along a line (%zu steps over %d pages, %d back)", total, pages,
             backwards);
    report(backwards == 0, what, first_back);
    report(invisible == 0, "the caret stays on screen through the l walk", first_invisible);
    snprintf(detail, sizeof detail, "%fms", worst_ms);
    report(worst_ms < 100.0, "no l keystroke takes a tenth of a second", detail);
    fixture_close(&f);
}

int main(int argc, char **argv) {
    const char *def = "test/pdf_fixtures/twocolumn_header.pdf";
    if (argc < 2 && !fs_exists(def)) {
        printf("pdf_caret_test: %s not found (run `just pdf-fixtures`); skipped\n", def);
        return 0;
    }
    test_setup();
    const char *const *files = argc < 2 ? &def : (const char *const *)argv + 1;
    const int nfiles = argc < 2 ? 1 : argc - 1;
    for (int i = 0; i < nfiles; ++i) {
        const char *path = files[i];
        printf("\n== %s\n", path);
        {
            Fixture probe;
            fixture_open(&probe, path);
            const bool ok = probe.ok;
            fixture_close(&probe);
            if (!ok) {
                report(false, "the PDF opens", path);
                continue;
            }
        }
        check_spawn_in_view(path);
        check_scrolled_away_then_move(path);
        check_j_walk(path);
        check_l_walk(path);
    }
    printf("\npdf_caret_test: %d/%d checks passed\n", g_checks - g_failures, g_checks);
    const int rc = test_finish();
    return g_failures == 0 && rc == 0 ? 0 : 1;
}
