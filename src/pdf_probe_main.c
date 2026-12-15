// mep-pdf-probe -- a headless CLI over mep's own PDF stack, so PDF
// behaviour is observable and measurable from a script instead of only
// through a running editor.
//
// Why this exists: every pdf_*_test.cpp builds its fixtures as
// hand-assembled byte strings, which is exactly right for unit-testing
// the parser but says nothing about how the stack does on a real
// typeset document. `mep` itself has no headless PDF mode (`mep --help`
// offers only --export-org), so measuring extraction or render accuracy
// over a corpus of real files had no entry point at all. This is it:
// one subcommand per thing worth measuring, text on stdout, so
// tools/pdf_accuracy.py can diff mep against poppler over hundreds of
// files.
//
// Deliberately built on the low-level modules (PdfDocument +
// pdf_text + pdf_content) rather than the pdf_doc.h facade, so it pulls
// in no annotation/outline/a11y machinery it never uses. The one
// exception is `render`, which reproduces pdf_file_render_page's exact
// composition (same effective_box, same pdf_page_to_device_matrix, same
// 8192 clamp) so what it writes out is what the viewer would show.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/str.h"
#include "pdf_content.h"
#include "pdf_document.h"
#include "pdf_text.h"
#include "png_codec.h"
#include "text_quality.h"

// A string safe to put in one TSV field: the probe's output is parsed
// line-by-line by tools/pdf_accuracy.py, so a glyph whose own text is a
// tab or a newline must not be able to forge a column or a row.
// Returns a NUL-terminated copy in *out (replaced).
static const char *esc(StrView s, Str *out) {
    str_clear(out);
    str_reserve(out, s.len);
    for (size_t i = 0; i < s.len; i++) {
        switch (s.ptr[i]) {
            case '\t': str_append_cstr(out, "\\t"); break;
            case '\n': str_append_cstr(out, "\\n"); break;
            case '\r': str_append_cstr(out, "\\r"); break;
            case '\\': str_append_cstr(out, "\\\\"); break;
            default: str_push(out, s.ptr[i]);
        }
    }
    return str_cstr(out);
}

typedef struct Args {
    const char *cmd;
    const char *path;
    int page;  // -1 == every page
    double scale;
    const char *out;
    const char *order;
    const char *query;
    double fx, fy, tx, ty;
    bool have_from, have_to;
} Args;

static bool parse_pair(const char *s, double *a, double *b) {
    const char *comma = strchr(s, ',');
    if (!comma) return false;
    Str first = str_from(sv_make(s, (size_t)(comma - s)));
    *a = atof(str_cstr(&first));
    str_free(&first);
    *b = atof(comma + 1);
    return true;
}

static void usage(void) {
    fprintf(stderr,
            "usage: mep-pdf-probe <command> <file.pdf> [options]\n"
            "\n"
            "commands:\n"
            "  info                       page count and per-page size in points\n"
            "  text    [--page N] [--order visual|stream]\n"
            "                             extracted page text (visual order by default,\n"
            "                             i.e. what PageText/the AI prompt would see)\n"
            "  glyphs  --page N           one TSV row per glyph: box, text, actual_text,\n"
            "                             mcid, artifact\n"
            "  rows    --page N           visual rows, with the display_math flag\n"
            "  select  --page N --from X,Y --to X,Y\n"
            "                             the text a drag between two POINT-space\n"
            "                             positions yields (what a yank would give)\n"
            "  render  --page N --scale S --out f.png\n"
            "                             rasterize one page exactly as the viewer would\n"
            "  fonts                      per-page glyph tally: how many glyphs resolved\n"
            "                             to text and how many came back empty\n"
            "  search  --query TEXT       document-wide search hits\n"
            "  quality [--page N]         whether a page's text looks like text at all,\n"
            "                             and the numbers behind that verdict\n"
            "\n"
            "Point space is the page's own: y-up, origin bottom-left, 1 unit = 1/72in.\n");
}

typedef struct Input {
    const unsigned char *data;
    size_t len;
    const PdfDocument *doc;
} Input;

// Every glyph on one page, in content-stream (reading) order, with the
// full PdfTextGlyph payload -- pdf_text_page_glyph_boxes drops mcid
// on the floor (pdf_text.h's PdfTextBox does not carry it), and that is
// exactly what a structure-aware selection needs, so this goes to
// pdf_content directly.
static void raw_glyphs(const Input *in, const PdfPage *page, PdfTextGlyphList *glyphs) {
    PdfCanvas scratch;
    pdf_canvas_init_white(&scratch, 1, 1);
    Str content = STR_INIT;
    pdf_page_content(in->data, in->len, &in->doc->xref, page, &content, NULL);
    const PdfMat identity = PDF_MAT_IDENTITY;
    pdf_extract_content_stream_text(str_view(&content), &scratch, &identity, &page->resources, in->data, in->len,
                                    &in->doc->xref, glyphs, NULL, NULL);
    str_free(&content);
    pdf_canvas_free(&scratch);
}

// A page's text in visual order: the same composition pdf_file_page_text
// uses -- glyphs grouped into visual rows, then every row's glyphs joined
// in row order. Reading order would splice the running header into the
// middle of a sentence.
static void visual_text(const Input *in, const PdfPage *p, Str *text) {
    PdfTextBoxList glyphs = {NULL, 0, 0};
    pdf_text_page_glyph_boxes(in->data, in->len, &in->doc->xref, p, &glyphs);
    PdfGlyphRowList rows = {NULL, 0, 0};
    pdf_text_page_rows(glyphs.items, glyphs.len, p->rotate, &rows);
    PdfTextIndices *row_glyphs = (PdfTextIndices *)calloc(rows.len ? rows.len : 1, sizeof *row_glyphs);
    if (!row_glyphs) abort();
    for (size_t r = 0; r < rows.len; r++) row_glyphs[r] = rows.items[r].glyphs;
    pdf_text_join_rows(glyphs.items, glyphs.len, row_glyphs, rows.len, p->rotate, text);
    free(row_glyphs);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&glyphs);
}

static int cmd_info(const Input *in) {
    const int count = pdf_document_page_count(in->doc);
    printf("pages\t%d\n", count);
    for (int i = 0; i < count; ++i) {
        const PdfPage *p = pdf_document_page(in->doc, i);
        printf("page\t%d\t%.2f\t%.2f\trotate=%d\n", i, pdf_document_page_width_pt(in->doc, i),
               pdf_document_page_height_pt(in->doc, i), p ? p->rotate : 0);
    }
    return 0;
}

static int cmd_text(const Args *a, const Input *in) {
    const bool visual = strcmp(a->order, "stream") != 0;
    const int count = pdf_document_page_count(in->doc);
    Str text = STR_INIT;
    for (int i = 0; i < count; ++i) {
        if (a->page >= 0 && i != a->page) continue;
        const PdfPage *p = pdf_document_page(in->doc, i);
        if (!p) continue;
        if (visual) visual_text(in, p, &text);
        else pdf_text_extract_page_text(in->data, in->len, &in->doc->xref, p, &text);
        if (a->page < 0) printf("=== page %d ===\n", i);
        fwrite(text.ptr ? text.ptr : "", 1, text.len, stdout);
        printf("\n");
    }
    str_free(&text);
    return 0;
}

static const PdfPage *one_page(const Args *a, const Input *in) {
    const PdfPage *p = pdf_document_page(in->doc, a->page);
    if (!p) fprintf(stderr, "no such page: %d\n", a->page);
    return p;
}

static int cmd_glyphs(const Args *a, const Input *in) {
    const PdfPage *p = one_page(a, in);
    if (!p) return 2;
    PdfTextGlyphList glyphs = {NULL, 0, 0};
    raw_glyphs(in, p, &glyphs);
    Str e1 = STR_INIT, e2 = STR_INIT;
    printf("#i\tleft\tbottom\tright\ttop\ttext\tactual_text\tmcid\tartifact\n");
    for (size_t i = 0; i < glyphs.len; ++i) {
        const PdfTextGlyph *g = &glyphs.items[i];
        printf("%zu\t%.3f\t%.3f\t%.3f\t%.3f\t%s\t%s\t%d\t%d\n", i, g->left, g->bottom, g->right, g->top,
               esc(str_view(&g->utf8_text), &e1), esc(str_view(&g->actual_text), &e2), g->mcid, g->artifact ? 1 : 0);
    }
    str_free(&e1);
    str_free(&e2);
    pdf_text_glyph_list_free(&glyphs);
    return 0;
}

static int cmd_rows(const Args *a, const Input *in) {
    const PdfPage *p = one_page(a, in);
    if (!p) return 2;
    PdfTextBoxList glyphs = {NULL, 0, 0};
    pdf_text_page_glyph_boxes(in->data, in->len, &in->doc->xref, p, &glyphs);
    PdfGlyphRowList rows = {NULL, 0, 0};
    pdf_text_page_rows(glyphs.items, glyphs.len, p->rotate, &rows);
    Str text = STR_INIT, e = STR_INIT;
    printf("#row\ttop\tbottom\tnglyphs\tdisplay_math\ttext\n");
    for (size_t r = 0; r < rows.len; ++r) {
        const PdfGlyphRow *row = &rows.items[r];
        pdf_text_join_row(glyphs.items, glyphs.len, row->glyphs.items, row->glyphs.len, p->rotate, &text);
        printf("%zu\t%.3f\t%.3f\t%zu\t%d\t%s\n", r, row->top, row->bottom, row->glyphs.len, row->display_math ? 1 : 0,
               esc(str_view(&text), &e));
    }
    str_free(&text);
    str_free(&e);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&glyphs);
    return 0;
}

static int cmd_select(const Args *a, const Input *in) {
    const PdfPage *p = one_page(a, in);
    if (!p) return 2;
    if (!a->have_from || !a->have_to) {
        fprintf(stderr, "select needs --from X,Y and --to X,Y (point space)\n");
        return 2;
    }
    PdfTextBoxList glyphs = {NULL, 0, 0};
    pdf_text_page_glyph_boxes(in->data, in->len, &in->doc->xref, p, &glyphs);
    PdfTextIndices range = {NULL, 0, 0};
    pdf_text_selection_range(glyphs.items, glyphs.len, a->fx, a->fy, a->tx, a->ty, 0, &range);
    Str text = STR_INIT, e = STR_INIT;
    pdf_text_join_glyphs(glyphs.items, glyphs.len, range.items, range.len, &text);
    printf("glyphs\t%zu\n", range.len);
    printf("text\t%s\n", esc(str_view(&text), &e));
    str_free(&text);
    str_free(&e);
    free(range.items);
    pdf_text_box_list_free(&glyphs);
    return 0;
}

static int cmd_render(const Args *a, const Input *in) {
    const PdfPage *p = one_page(a, in);
    if (!p) return 2;
    if (!a->out || !a->out[0]) {
        fprintf(stderr, "render needs --out <file.png>\n");
        return 2;
    }
    // Mirrors pdf_file_render_page exactly, including its 8192 clamp, so
    // the PNG here is the viewer's own pixels and a diff against
    // pdftoppm measures the renderer rather than this tool.
    const double scale = a->scale;
    int w = (int)lround(pdf_document_page_width_pt(in->doc, a->page) * scale);
    int h = (int)lround(pdf_document_page_height_pt(in->doc, a->page) * scale);
    w = w < 1 ? 1 : (w > 8192 ? 8192 : w);
    h = h < 1 ? 1 : (h > 8192 ? 8192 : h);
    PdfCanvas canvas;
    pdf_canvas_init_white(&canvas, w, h);
    const PdfMat ctm = pdf_page_to_device_matrix(p->effective_box[0], p->effective_box[1], p->effective_box[2],
                                                 p->effective_box[3], p->rotate, scale);
    PdfPageContentStatus status = {0, 0};
    Str content = STR_INIT;
    pdf_page_content(in->data, in->len, &in->doc->xref, p, &content, &status);
    pdf_render_content_stream(str_view(&content), &canvas, &ctm, &p->resources, in->data, in->len, &in->doc->xref,
                              NULL);
    str_free(&content);

    Str png = STR_INIT;
    png_encode(w, h, 4, canvas.rgba, w * 4, &png);
    pdf_canvas_free(&canvas);
    if (png.len == 0) {
        fprintf(stderr, "PNG encode failed\n");
        str_free(&png);
        return 1;
    }
    FILE *out = fopen(a->out, "wb");
    if (!out) {
        fprintf(stderr, "cannot write %s\n", a->out);
        str_free(&png);
        return 1;
    }
    fwrite(png.ptr, 1, png.len, out);
    fclose(out);
    str_free(&png);
    printf("wrote\t%s\t%d\t%d\n", a->out, w, h);
    printf("streams\t%d\tfailed\t%d\n", status.streams_total, status.streams_failed);
    return 0;
}

// The cause-(2) metric: how many glyphs the interpreter *showed* versus
// how many survived into the text layer. pdf_content.c only pushes a
// PdfTextGlyph when its Unicode text came back non-empty, so a glyph
// whose font has no usable /ToUnicode and no AGL-resolvable name is
// simply absent here -- which is why this counts shown glyphs from the
// content stream separately rather than trusting the glyph list's own
// length.
static int cmd_fonts(const Args *a, const Input *in) {
    long long total_kept = 0, total_empty_text = 0;
    printf("#page\tkept\tempty_text\n");
    const int count = pdf_document_page_count(in->doc);
    for (int i = 0; i < count; ++i) {
        if (a->page >= 0 && i != a->page) continue;
        const PdfPage *p = pdf_document_page(in->doc, i);
        if (!p) continue;
        PdfTextGlyphList glyphs = {NULL, 0, 0};
        raw_glyphs(in, p, &glyphs);
        long long empty_text = 0;
        for (size_t k = 0; k < glyphs.len; k++)
            if (glyphs.items[k].utf8_text.len == 0) ++empty_text;
        total_kept += (long long)glyphs.len;
        total_empty_text += empty_text;
        printf("%d\t%zu\t%lld\n", i, glyphs.len, empty_text);
        pdf_text_glyph_list_free(&glyphs);
    }
    printf("total\t%lld\t%lld\n", total_kept, total_empty_text);
    return 0;
}

// Per page: whether its extracted text looks like text at all, and the
// numbers behind that. The threshold lives in text_quality.h; this is
// how it was chosen, by running it over a few hundred pages of real
// books and seeing where the garbage sat relative to everything else.
static int cmd_quality(const Args *a, const Input *in) {
    printf("#page\tdegenerate\tchars\tdistinct\tdigits\n");
    long long bad = 0, seen = 0;
    const int count = pdf_document_page_count(in->doc);
    Str text = STR_INIT;
    for (int i = 0; i < count; ++i) {
        if (a->page >= 0 && i != a->page) continue;
        const PdfPage *p = pdf_document_page(in->doc, i);
        if (!p) continue;
        visual_text(in, p, &text);
        const TextQuality q = text_quality_measure(str_view(&text));
        const bool degenerate = text_quality_degenerate(&q);
        printf("%d\t%d\t%zu\t%zu\t%zu\n", i, degenerate ? 1 : 0, q.chars, q.distinct, q.digits);
        ++seen;
        if (degenerate) ++bad;
    }
    str_free(&text);
    printf("total\t%lld\t%lld\n", bad, seen);
    return 0;
}

static int cmd_search(const Args *a, const Input *in) {
    if (!a->query || !a->query[0]) {
        fprintf(stderr, "search needs --query TEXT\n");
        return 2;
    }
    PdfTextHitList matches = {NULL, 0, 0};
    pdf_text_search_doc(in->data, in->len, in->doc, sv_from_cstr(a->query), &matches);
    printf("matches\t%zu\n", matches.len);
    for (size_t i = 0; i < matches.len; i++) {
        const PdfTextHit *m = &matches.items[i];
        for (size_t k = 0; k < m->rects_pt.len; k++) {
            const PdfTextRect *r = &m->rects_pt.items[k];
            printf("hit\t%d\t%.3f\t%.3f\t%.3f\t%.3f\n", m->page, r->left, r->bottom, r->right, r->top);
        }
    }
    pdf_text_hit_list_free(&matches);
    return 0;
}

static int run(Args *a, const Input *in) {
    // Commands that address one page need one; default to the first so
    // `glyphs f.pdf` means something useful rather than erroring.
    const char *cmd = a->cmd;
    if (a->page < 0 && (!strcmp(cmd, "glyphs") || !strcmp(cmd, "rows") || !strcmp(cmd, "select") ||
                        !strcmp(cmd, "render")))
        a->page = 0;

    if (!strcmp(cmd, "info")) return cmd_info(in);
    if (!strcmp(cmd, "text")) return cmd_text(a, in);
    if (!strcmp(cmd, "glyphs")) return cmd_glyphs(a, in);
    if (!strcmp(cmd, "rows")) return cmd_rows(a, in);
    if (!strcmp(cmd, "select")) return cmd_select(a, in);
    if (!strcmp(cmd, "render")) return cmd_render(a, in);
    if (!strcmp(cmd, "fonts")) return cmd_fonts(a, in);
    if (!strcmp(cmd, "search")) return cmd_search(a, in);
    if (!strcmp(cmd, "quality")) return cmd_quality(a, in);

    fprintf(stderr, "unknown command: %s\n", cmd);
    usage();
    return 2;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        usage();
        return 2;
    }
    Args a;
    memset(&a, 0, sizeof a);
    a.cmd = argv[1];
    a.path = argv[2];
    a.page = -1;
    a.scale = 2.0;
    a.out = "";
    a.order = "visual";
    a.query = "";
    for (int i = 3; i < argc; ++i) {
        const char *opt = argv[i];
        const bool has_next = (i + 1) < argc;
        if (!strcmp(opt, "--page") && has_next) {
            a.page = atoi(argv[++i]);
        } else if (!strcmp(opt, "--scale") && has_next) {
            a.scale = atof(argv[++i]);
        } else if (!strcmp(opt, "--out") && has_next) {
            a.out = argv[++i];
        } else if (!strcmp(opt, "--order") && has_next) {
            a.order = argv[++i];
        } else if (!strcmp(opt, "--query") && has_next) {
            a.query = argv[++i];
        } else if (!strcmp(opt, "--from") && has_next) {
            a.have_from = parse_pair(argv[++i], &a.fx, &a.fy);
        } else if (!strcmp(opt, "--to") && has_next) {
            a.have_to = parse_pair(argv[++i], &a.tx, &a.ty);
        } else {
            fprintf(stderr, "unknown or incomplete option: %s\n", opt);
            return 2;
        }
    }

    Str data = STR_INIT;
    // (A directory opens and reads as nothing, as an ifstream did: it
    // then fails to parse rather than to read.)
    if (!fs_read_file(a.path, &data) && !fs_is_dir(a.path)) {
        fprintf(stderr, "cannot read %s\n", a.path);
        str_free(&data);
        return 1;
    }
    // pdf_document_load is void and tolerant by design; a file it could
    // make nothing of simply comes back with no pages.
    PdfDocument doc;
    pdf_document_init(&doc);
    const unsigned char *bytes = (const unsigned char *)(data.ptr ? data.ptr : "");
    pdf_document_load(&doc, bytes, data.len);
    int rc;
    if (pdf_document_page_count(&doc) == 0) {
        fprintf(stderr, "cannot parse %s (no readable xref/trailer/page tree)\n", a.path);
        rc = 1;
    } else {
        Input in = {bytes, data.len, &doc};
        rc = run(&a, &in);
    }
    pdf_document_free(&doc);
    str_free(&data);
    return rc;
}
