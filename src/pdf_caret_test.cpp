// mep-pdf-caret-test: how smoothly annotate mode's keyboard caret moves
// over a real PDF, measured on the editor's own caret code.
//
// Usage: mep-pdf-caret-test [file.pdf ...]
//   With no arguments it runs on test/pdf_fixtures/twocolumn_header.pdf
//   (generated locally by `just pdf-fixtures`; skipped when absent, like
//   the other fixture-driven PDF tests). Point it at any PDF -- a
//   two-column paper is the interesting case -- to judge that file.
//
// The caret is driven exactly as typing drives it (Editor::PdfCaretKey,
// the same PdfCaretMove the keyboard reaches) in a fixed 900x700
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

#include "editor.h"

#include "gfx/backend.h"
#include "gfx/backend_native.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

float GetFontSizePx();
float GetFontSizePx() { return 16.0f; }
float GetCharWidthPx();
float GetCharWidthPx() { return 8.0f; }
void InvalidateOrgInlineImageTexture(const std::string &path);
void InvalidateOrgInlineImageTexture(const std::string &) {}
void SetFontSizePx(float px);
void SetFontSizePx(float) {}
bool MathRenderFastPng(const std::string &tex, float size_px, const std::string &out_path);
bool MathRenderFastPng(const std::string &, float, const std::string &) { return false; }

namespace {

int g_failures = 0;
int g_checks = 0;

void Report(bool ok, const std::string &what, const std::string &detail) {
    g_checks++;
    if (ok) {
        std::printf("  ok   %s\n", what.c_str());
        return;
    }
    g_failures++;
    std::printf("  FAIL %s\n       %s\n", what.c_str(), detail.c_str());
}

constexpr int kViewW = 900, kViewH = 700;

// The page fit to the viewport's width -- the usual way to read a paper,
// and the one where a page is taller than the screen.
void FitWidth(PdfSession &s) {
    const double pw = s.doc->PageWidthPt(s.page);
    if (pw > 0 && s.rendered_scale > 0) s.zoom = static_cast<float>(kViewW / (pw * static_cast<double>(s.rendered_scale)));
    s.pan_x = 0;
}

double PageScreenH(const PdfSession &s, int page) {
    return s.doc->PageHeightPt(page) * static_cast<double>(s.rendered_scale) * static_cast<double>(s.zoom);
}

// The view's absolute position down the whole document, px -- so a
// scroll across a page boundary measures as the distance it really is.
double AbsScroll(const PdfSession &s) {
    double y = 0;
    for (int p = 0; p < s.page; ++p) y += PageScreenH(s, p) + static_cast<double>(kPdfPageGapPx);
    return y + static_cast<double>(s.scroll_y);
}

bool InView(const Editor::PdfCaretReport &c) {
    return c.screen_top >= -0.5 && c.screen_bottom <= static_cast<double>(c.viewport_h) + 0.5;
}

std::string Where(const Editor::PdfCaretReport &c) {
    char buf[200];
    std::snprintf(buf, sizeof buf, "page %d row %d/%d col %d '%s' screen %.0f..%.0f of %d", c.page + 1, c.row + 1,
                  c.rows, c.col + 1, c.text.c_str(), c.screen_top, c.screen_bottom, c.viewport_h);
    return buf;
}

struct Fixture {
    Editor ed;
    PdfSession *s = nullptr;
    bool ok = false;

    explicit Fixture(const std::string &path) {
        ed.LoadFile(path);
        s = ed.EnsurePdfSession(ed.ActivePaneId(), ed.CurrentBufferId());
        if (!s || !s->doc || s->doc->PageCount() <= 0) return;
        ed.ResizePdfViewport(ed.ActivePaneId(), kViewW, kViewH);
        FitWidth(*s);
        ok = true;
    }
    void View(int page, double scroll_y) {
        s->page = page;
        s->scroll_y = static_cast<float>(scroll_y);
    }
    void Annotate() { ed.RunCommand("pdfannotate"); }
    bool Caret(Editor::PdfCaretReport *c) { return ed.PdfCaretState(c); }
};

// --- spawning ---

void CheckSpawnInView(const std::string &path) {
    Fixture f(path);
    if (!f.ok) return;
    const int pages = f.s->doc->PageCount();
    int tried = 0, in_view = 0, view_kept = 0;
    std::string first_bad;
    for (int p = 0; p < pages; ++p) {
        const double h = PageScreenH(*f.s, p);
        for (double frac : {0.0, 0.2, 0.45, 0.7}) {
            const double sy = std::max(0.0, std::min(frac * h, h - kViewH * 0.5));
            f.View(p, sy);
            const double before = AbsScroll(*f.s);
            f.Annotate();
            Editor::PdfCaretReport c;
            if (!f.Caret(&c)) continue;  // a page with no text: nothing to place
            ++tried;
            if (InView(c)) ++in_view;
            else if (first_bad.empty()) {
                char buf[64];
                std::snprintf(buf, sizeof buf, "view at page %d +%.0fpx: ", p + 1, sy);
                first_bad = buf + Where(c);
            }
            if (std::fabs(AbsScroll(*f.s) - before) < 1.0) ++view_kept;
        }
    }
    char what[160];
    std::snprintf(what, sizeof what, "entering annotate mode puts the caret on screen (%d/%d view positions)", in_view,
                  tried);
    Report(tried > 0 && in_view == tried, what, first_bad);
    std::snprintf(what, sizeof what, "...without scrolling the view to do it (%d/%d)", view_kept, tried);
    Report(tried > 0 && view_kept == tried, what, "the view moved when annotate mode was entered");
}

// After the view has been scrolled away from the caret (mouse wheel,
// PageDown), the next motion should start from what is on screen.
void CheckScrolledAwayThenMove(const std::string &path) {
    Fixture f(path);
    if (!f.ok) return;
    f.View(0, 0);
    f.Annotate();
    const int pages = f.s->doc->PageCount();
    // Scroll somewhere well away: the middle of the last page (or of the
    // only one), keeping the caret where it was.
    const int p = pages - 1;
    const double sy = std::max(0.0, PageScreenH(*f.s, p) * 0.4);
    f.View(p, sy);
    const double before = AbsScroll(*f.s);
    f.ed.PdfCaretKey('j');
    Editor::PdfCaretReport c;
    const bool have = f.Caret(&c);
    Report(have && InView(c), "a motion after scrolling away lands on screen", have ? Where(c) : "no caret");
    Report(std::fabs(AbsScroll(*f.s) - before) < kViewH * 0.5,
           "...and does not drag the view back to where the caret was",
           "view moved " + std::to_string(static_cast<int>(AbsScroll(*f.s) - before)) + "px");
}

// --- walks ---

struct Step {
    Editor::PdfCaretReport c;
    double abs_scroll = 0;
    double ms = 0;
};

std::vector<Step> Walk(Fixture &f, int key, size_t max_steps, Step *start) {
    std::vector<Step> out;
    Editor::PdfCaretReport c;
    f.Caret(&c);
    *start = Step{c, AbsScroll(*f.s), 0};
    for (size_t i = 0; i < max_steps; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        f.ed.PdfCaretKey(key);
        const auto t1 = std::chrono::steady_clock::now();
        Editor::PdfCaretReport n;
        if (!f.Caret(&n)) break;
        const Step &prev = out.empty() ? *start : out.back();
        if (n.page == prev.c.page && n.row == prev.c.row && n.col == prev.c.col) break;  // the end: nowhere further to go
        out.push_back(Step{n, AbsScroll(*f.s), std::chrono::duration<double, std::milli>(t1 - t0).count()});
    }
    return out;
}

void CheckJWalk(const std::string &path) {
    Fixture f(path);
    if (!f.ok) return;
    f.View(0, 0);
    f.Annotate();
    f.ed.PdfCaretKey('g');
    Step start;
    const std::vector<Step> steps = Walk(f, 'j', 200000, &start);

    // Every row of every page once, in order.
    int skipped = 0, invisible = 0;
    std::string first_skip, first_invisible;
    std::vector<double> pitches;
    const Step *prev = &start;
    for (const Step &s : steps) {
        const bool next_row = s.c.page == prev->c.page && s.c.row == prev->c.row + 1;
        const bool next_page = s.c.page == prev->c.page + 1 && s.c.row == 0 && prev->c.row == prev->c.rows - 1;
        if (!next_row && !next_page) {
            ++skipped;
            if (first_skip.empty()) first_skip = Where(prev->c) + "  ->  " + Where(s.c);
        }
        if (!InView(s.c)) {
            ++invisible;
            if (first_invisible.empty()) first_invisible = Where(s.c);
        }
        if (next_row) {
            const double dy = prev->c.top - s.c.top;
            if (dy > 0) pitches.push_back(dy);
        }
        prev = &s;
    }
    const Editor::PdfCaretReport &last = steps.empty() ? start.c : steps.back().c;
    const int pages = f.s->doc->PageCount();
    Report(skipped == 0, "j visits every row in order, none skipped or repeated (" + std::to_string(steps.size()) + " steps)",
           first_skip);
    Report(last.page == pages - 1 && last.row == last.rows - 1, "j reaches the last row of the last page", Where(last));
    Report(invisible == 0, "the caret stays on screen through the whole j walk (" + std::to_string(invisible) + " off)",
           first_invisible);

    // The reverse walk retraces it exactly.
    Step kstart;
    const std::vector<Step> back = Walk(f, 'k', steps.size() + 10, &kstart);
    bool retraced = back.size() == steps.size();
    std::string first_diff;
    for (size_t i = 0; retraced && i < back.size(); ++i) {
        // back[i] should sit where the forward walk was one step earlier.
        const size_t fi = steps.size() - 1 - i;
        const Editor::PdfCaretReport &want = fi == 0 ? start.c : steps[fi - 1].c;
        if (back[i].c.page != want.page || back[i].c.row != want.row) {
            retraced = false;
            first_diff = Where(back[i].c) + "  expected page " + std::to_string(want.page + 1) + " row " +
                         std::to_string(want.row + 1);
        }
    }
    int k_invisible = 0;
    for (const Step &s : back) k_invisible += InView(s.c) ? 0 : 1;
    Report(retraced, "k retraces the j walk exactly", first_diff.empty() ? "different number of steps" : first_diff);
    Report(k_invisible == 0, "the caret stays on screen through the whole k walk (" + std::to_string(k_invisible) + " off)",
           "");

    // --- the smoothness report ---
    std::sort(pitches.begin(), pitches.end());
    const double pitch = pitches.empty() ? 12.0 : pitches[pitches.size() / 2];
    std::printf("\n  smoothness, j over %s (line pitch %.1fpt):\n", std::filesystem::path(path).filename().string().c_str(),
                pitch);
    std::printf("    %-5s %5s %6s %5s %5s %6s %7s %9s\n", "page", "rows", "lines", "up", "gaps", "viewJ", "xJitter",
                "ms avg/max");
    struct PageStats {
        int rows = 0, lines = 0, up = 0, gaps = 0, view_jumps = 0, jitter = 0, steps = 0;
        double ms = 0, ms_max = 0, text_w = 0;
    };
    std::vector<PageStats> ps(static_cast<size_t>(pages));
    // A page's text width, for judging sideways motion.
    {
        std::vector<double> lo(static_cast<size_t>(pages), 1e9), hi(static_cast<size_t>(pages), -1e9);
        auto note = [&](const Editor::PdfCaretReport &c) {
            lo[static_cast<size_t>(c.page)] = std::min(lo[static_cast<size_t>(c.page)], c.left);
            hi[static_cast<size_t>(c.page)] = std::max(hi[static_cast<size_t>(c.page)], c.right);
            ps[static_cast<size_t>(c.page)].rows = c.rows;
        };
        note(start.c);
        for (const Step &s : steps) note(s.c);
        for (size_t p = 0; p < ps.size(); ++p) ps[p].text_w = std::max(1.0, hi[p] - lo[p]);
    }
    int total_up = 0, total_view = 0, total_jitter = 0, total_lines = 0, total_gaps = 0;
    double total_ms = 0, worst_ms = 0;
    prev = &start;
    for (const Step &s : steps) {
        PageStats &st = ps[static_cast<size_t>(s.c.page)];
        st.steps++;
        st.ms += s.ms;
        st.ms_max = std::max(st.ms_max, s.ms);
        total_ms += s.ms;
        worst_ms = std::max(worst_ms, s.ms);
        if (std::fabs(s.abs_scroll - prev->abs_scroll) > kViewH * 0.5) {
            st.view_jumps++;
            total_view++;
        }
        if (s.c.page == prev->c.page) {
            const double dy = prev->c.top - s.c.top;
            if (dy < -0.5 * pitch) {
                st.up++;
                total_up++;
            } else if (dy > 2.5 * pitch) {
                st.gaps++;
                total_gaps++;
            } else {
                st.lines++;
                total_lines++;
                const double dx = std::fabs((s.c.left + s.c.right) / 2 - (prev->c.left + prev->c.right) / 2);
                if (dx > 0.25 * st.text_w) {
                    st.jitter++;
                    total_jitter++;
                }
            }
        }
        prev = &s;
    }
    for (size_t p = 0; p < ps.size(); ++p) {
        const PageStats &st = ps[p];
        std::printf("    %-5zu %5d %6d %5d %5d %6d %7d %5.2f/%-5.1f\n", p + 1, st.rows, st.lines, st.up, st.gaps,
                    st.view_jumps, st.jitter, st.steps ? st.ms / st.steps : 0.0, st.ms_max);
    }
    const double n = std::max<double>(1, static_cast<double>(steps.size()));
    std::printf("    all   %5zu %6d %5d %5d %6d %7d %5.2f/%-5.1f\n", steps.size() + 1, total_lines, total_up, total_gaps,
                total_view, total_jitter, total_ms / n, worst_ms);
    std::printf("    %.1f%% of steps are plain line steps; %.1f%% jitter sideways; %.1f%% jump the view\n\n",
                100.0 * total_lines / n, 100.0 * total_jitter / n, 100.0 * total_view / n);
    // Judged: most motion is a plain line step, the view rarely jumps,
    // and a step never takes long enough to feel.
    Report(total_lines >= 0.8 * n, "at least 80% of j steps are plain line steps", "");
    Report(total_view <= 3 * pages, "the view jumps at most ~3 times a page (column break, block, page turn)",
           std::to_string(total_view) + " jumps over " + std::to_string(pages) + " pages");
    Report(total_jitter <= std::max(2.0, 0.02 * n), "j rarely lurches sideways (<= 2% of steps)",
           std::to_string(total_jitter) + " lurches");
    Report(worst_ms < 250.0, "no keystroke takes a quarter of a second", std::to_string(worst_ms) + "ms");
}

void CheckLWalk(const std::string &path) {
    Fixture f(path);
    if (!f.ok) return;
    const int pages = std::min(f.s->doc->PageCount(), 3);  // characters are many; a few pages is plenty
    int backwards = 0, invisible = 0;
    size_t total = 0;
    double worst_ms = 0;
    std::string first_back, first_invisible;
    for (int p = 0; p < pages; ++p) {
        f.View(p, 0);
        f.Annotate();
        f.ed.PdfCaretKey('g');
        Step start;
        const std::vector<Step> steps = Walk(f, 'l', 100000, &start);
        const Step *prev = &start;
        for (const Step &s : steps) {
            if (s.c.page != p) break;  // l stops at the page's end; just in case
            ++total;
            worst_ms = std::max(worst_ms, s.ms);
            if (s.c.row == prev->c.row && s.c.left < prev->c.left - 0.5) {
                // Sub/superscripts legitimately follow their base, and a
                // display equation's operator limits sit under it, so a
                // small step back within the glyph's own width is fine;
                // a real reversal is a whole glyph or more.
                if (prev->c.left - s.c.left > (prev->c.right - prev->c.left) + 1.0) {
                    ++backwards;
                    if (first_back.empty()) first_back = Where(prev->c) + "  ->  " + Where(s.c);
                }
            }
            if (!InView(s.c)) {
                ++invisible;
                if (first_invisible.empty()) first_invisible = Where(s.c);
            }
            prev = &s;
        }
    }
    Report(backwards == 0,
           "l never steps backwards along a line (" + std::to_string(total) + " steps over " + std::to_string(pages) +
               " pages, " + std::to_string(backwards) + " back)",
           first_back);
    Report(invisible == 0, "the caret stays on screen through the l walk", first_invisible);
    Report(worst_ms < 100.0, "no l keystroke takes a tenth of a second", std::to_string(worst_ms) + "ms");
}

}  // namespace

int main(int argc, char **argv) {
    gfx::SetBackends(gfx::ToBackends(gfx::CreateNativeBackendSet()));
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) files.emplace_back(argv[i]);
    if (files.empty()) {
        const std::string def = "test/pdf_fixtures/twocolumn_header.pdf";
        if (!std::filesystem::exists(def)) {
            std::printf("pdf_caret_test: %s not found (run `just pdf-fixtures`); skipped\n", def.c_str());
            return 0;
        }
        files.push_back(def);
    }
    for (const std::string &path : files) {
        std::printf("\n== %s\n", path.c_str());
        {
            Fixture probe(path);
            if (!probe.ok) {
                Report(false, "the PDF opens", path);
                continue;
            }
        }
        CheckSpawnInView(path);
        CheckScrolledAwayThenMove(path);
        CheckJWalk(path);
        CheckLWalk(path);
    }
    std::printf("\npdf_caret_test: %d/%d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
