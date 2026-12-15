// Windowless test for pres_doc.h: a deck using every part of the model
// survives .pptx and .odp (and each through the other), and a PowerPoint
// file that leans on its master and layout -- placeholders with no
// position of their own, text sizes and bullets from the master's styles,
// theme colours -- reads as PowerPoint draws it.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"
#include "math_markup.h"
#include "pres_doc.h"
#include "zip_archive.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static bool str_is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }

// Everything the formats carry, as one string per shape (positions to the
// nearest 0.01 cm: .odp stores centimetres to three places). Appended to
// `o`, which starts empty.
static void signature(const PresDeck *p, Str *o) {
    str_appendf(o, "size %ldx%ld\n", p->width / 3600, p->height / 3600);
    for (size_t i = 0; i < p->slides.len; ++i) {
        const PresSlide *s = &p->slides.items[i];
        str_appendf(o, "slide %zu bg=%s\n", i, str_cstr(&s->background));
        for (size_t k = 0; k < s->shapes.len; k++) {
            const PresShape *sh = &s->shapes.items[k];
            str_appendf(o, "  shape kind=%d %ld,%ld %ldx%ld fill=%s line=%s title=%d valign=%d", (int)sh->kind, sh->x / 3600,
                        sh->y / 3600, sh->w / 3600, sh->h / 3600, str_cstr(&sh->fill), str_cstr(&sh->line), (int)sh->is_title,
                        (int)sh->valign);
            if (sh->kind == PRES_SHAPE_IMAGE)
                str_appendf(o, " image=%zu/%s alt=%s", sh->image ? sh->image->bytes.len : (size_t)0, str_cstr(&sh->image_ext),
                            str_cstr(&sh->alt));
            str_append_cstr(o, "\n");
            if (!pres_shape_has_text(sh)) continue;
            for (size_t m = 0; m < sh->paras.len; m++) {
                const PresPara *para = &sh->paras.items[m];
                str_appendf(o, "    p align=%d lvl=%d bullet=%d num=%d:", (int)para->align, para->level, (int)para->bullet,
                            (int)para->numbered);
                for (size_t q = 0; q < para->runs.len; q++) {
                    const PresRun *r = &para->runs.items[q];
                    if (pres_run_is_math(r)) {
                        // Its structure (the MathML it typesets as), not its spelling:
                        // Office equations keep maths, not the TeX it was typed as.
                        Str body = tex_to_mathml_body(str_view(&r->tex), r->display);
                        str_appendf(o, " [$%s%s", str_cstr(&body), r->display ? "$ display]" : "$]");
                        str_free(&body);
                        continue;
                    }
                    char pt[16];
                    snprintf(pt, sizeof pt, "%.0f", r->size_pt > 0 ? r->size_pt : sh->font_pt);
                    str_appendf(o, " [%s|%s%s%s%s%s%s|%s|%s]", str_cstr(&r->text), pt, r->bold ? "b" : "", r->italic ? "i" : "",
                                r->underline ? "u" : "", r->strike ? "s" : "",
                                r->baseline > 0 ? "^" : r->baseline < 0 ? "_" : "",
                                str_cstr(r->color.len == 0 ? &sh->text_color : &r->color), str_cstr(&r->link));
                }
                str_append_cstr(o, "\n");
            }
        }
    }
}

static PresRun run(const char *text) {
    PresRun r;
    pres_run_init(&r);
    str_set(&r.text, sv_from_cstr(text));
    return r;
}

static PresPara new_para(void) {
    PresPara p;
    pres_para_init(&p);
    return p;
}

static PresShape new_shape(const PresDeck *p, PresShapeKind kind) {
    PresShape s;
    pres_new_shape(p, kind, &s);
    return s;
}

static void paras_clear(PresParaList *l) {
    for (size_t k = 0; k < l->len; k++) pres_para_free(&l->items[k]);
    l->len = 0;
}

static void sample(PresDeck *p) {
    pres_new_presentation(p);
    str_set(&p->title, SV_LIT("Sample deck"));
    str_set(&p->author, SV_LIT("A. Person"));
    PresSlide s;
    pres_new_slide(p, true, &s);
    // A body with every kind of paragraph and run.
    PresShape *body = &s.shapes.items[1];
    paras_clear(&body->paras);
    PresPara a = new_para();
    a.bullet = true;
    array_push(&a.runs, run("plain "));
    array_push(&a.runs, run("bold"));
    array_push(&a.runs, run(" and "));
    array_push(&a.runs, run("big red link"));
    a.runs.items[1].bold = true;
    a.runs.items[3].size_pt = 32;
    str_set(&a.runs.items[3].color, SV_LIT("C62828"));
    str_set(&a.runs.items[3].link, SV_LIT("https://example.com/"));
    a.runs.items[3].underline = true;
    array_push(&body->paras, a);
    PresPara b = new_para();
    b.bullet = true;
    b.level = 1;
    array_push(&b.runs, run("nested, "));
    array_push(&b.runs, run("italic"));
    array_push(&b.runs, run(" struck"));
    b.runs.items[1].italic = true;
    b.runs.items[2].strike = true;
    array_push(&b.runs, run("2"));
    array_last(&b.runs).baseline = 1;
    array_push(&body->paras, b);
    PresPara c = new_para();
    c.numbered = true;
    array_push(&c.runs, run("first"));
    array_push(&body->paras, c);
    PresPara d = new_para();
    d.align = PRES_ALIGN_RIGHT;
    array_push(&d.runs, run("right  aligned\twith tab"));
    array_push(&body->paras, d);
    // Shapes.
    PresShape rect = new_shape(p, PRES_SHAPE_RECT);
    rect.x = 1000000;
    {
        PresPara *rp = &rect.paras.items[0];
        for (size_t k = 0; k < rp->runs.len; k++) pres_run_free(&rp->runs.items[k]);
        rp->runs.len = 0;
        array_push(&rp->runs, run("in a box"));
    }
    array_push(&s.shapes, rect);
    PresShape ell = new_shape(p, PRES_SHAPE_ELLIPSE);
    ell.x = 6000000;
    str_set(&ell.fill, SV_LIT("2F7D32"));
    array_push(&s.shapes, ell);
    PresShape rr = new_shape(p, PRES_SHAPE_ROUND_RECT);
    rr.y = 5000000;
    array_push(&s.shapes, rr);
    PresShape line = new_shape(p, PRES_SHAPE_LINE);
    line.y = 6000000;
    line.w = -2000000;  // drawn right to left
    line.h = 400000;
    array_push(&s.shapes, line);
    PresShape img;
    pres_shape_init(&img);
    img.kind = PRES_SHAPE_IMAGE;
    img.x = 8000000;
    img.y = 3000000;
    img.w = 2000000;
    img.h = 1000000;
    {
        Str bytes = STR_INIT;
        str_append_cstr(&bytes, "\x89PNG\r\n\x1a\n");
        for (int k = 0; k < 40; k++) str_push(&bytes, 'x');
        img.image = pres_blob_new(str_view(&bytes));
        str_free(&bytes);
    }
    str_set(&img.image_ext, SV_LIT("png"));
    str_set(&img.alt, SV_LIT("a picture"));
    array_push(&s.shapes, img);
    str_set(&s.background, SV_LIT("F6F8FA"));
    array_push(&p->slides, s);
    PresSlide second;
    pres_new_slide(p, false, &second);
    array_push(&p->slides, second);
}

static bool same(const Str *want, const Str *got, const char *what) {
    if (sv_eq(str_view(want), str_view(got))) return true;
    fprintf(stderr, "%s differs\n---- want ----\n%s---- got ----\n%s", what, str_cstr(want), str_cstr(got));
    return false;
}

// same(want, signature(deck), what).
static bool same_sig(const Str *want, const PresDeck *deck, const char *what) {
    Str got = STR_INIT;
    signature(deck, &got);
    const bool ok = same(want, &got, what);
    str_free(&got);
    return ok;
}

// The old LoadPptx/LoadOdp: `out` is replaced only on success; `err`
// carries over between calls (set on failure).
static bool load_pptx(StrView bytes, PresDeck *out, Str *err) {
    PresDeck d;
    pres_deck_init(&d);
    const bool ok = pres_load_pptx(bytes, &d, err);
    if (ok) {
        pres_deck_free(out);
        *out = d;
    } else {
        pres_deck_free(&d);
    }
    return ok;
}

static bool load_odp(StrView bytes, PresDeck *out, Str *err) {
    PresDeck d;
    pres_deck_init(&d);
    const bool ok = pres_load_odp(bytes, &d, err);
    if (ok) {
        pres_deck_free(out);
        *out = d;
    } else {
        pres_deck_free(&d);
    }
    return ok;
}

// load_pptx(save_pptx(p)).
static bool load_saved_pptx(const PresDeck *p, PresDeck *out, Str *err) {
    Str bytes = STR_INIT;
    pres_save_pptx(p, &bytes);
    const bool ok = load_pptx(str_view(&bytes), out, err);
    str_free(&bytes);
    return ok;
}

static bool load_saved_odp(const PresDeck *p, PresDeck *out, Str *err) {
    Str bytes = STR_INIT;
    pres_save_odp(p, &bytes);
    const bool ok = load_odp(str_view(&bytes), out, err);
    str_free(&bytes);
    return ok;
}

static void test_round_trips(void) {
    PresDeck p;
    sample(&p);
    Str want = STR_INIT;
    signature(&p, &want);
    Str err = STR_INIT;
    PresDeck a, b, c, d;
    pres_deck_init(&a);
    pres_deck_init(&b);
    pres_deck_init(&c);
    pres_deck_init(&d);
    CHECK(load_saved_pptx(&p, &a, &err));
    CHECK(same_sig(&want, &a, "pptx round trip"));
    CHECK(str_is(&a.title, "Sample deck") && str_is(&a.author, "A. Person"));
    CHECK(load_saved_odp(&p, &b, &err));
    CHECK(same_sig(&want, &b, "odp round trip"));
    CHECK(str_is(&b.title, "Sample deck") && str_is(&b.author, "A. Person"));
    CHECK(load_saved_odp(&a, &c, &err));
    CHECK(same_sig(&want, &c, "pptx -> odp"));
    CHECK(load_saved_pptx(&b, &d, &err));
    CHECK(same_sig(&want, &d, "odp -> pptx"));
    // Not a deck.
    CHECK(!load_pptx(SV_LIT("not a zip"), &a, &err) && err.len != 0);
    {
        ZipEntries entries = {NULL, 0, 0};
        zip_entries_push(&entries, SV_LIT("x.txt"), SV_LIT("hi"), false);
        Str zip = STR_INIT;
        zip_build_archive(entries.items, entries.len, &zip);
        CHECK(!load_odp(str_view(&zip), &a, &err));
        str_free(&zip);
        zip_entries_free(&entries);
    }
    pres_deck_free(&d);
    pres_deck_free(&c);
    pres_deck_free(&b);
    pres_deck_free(&a);
    str_free(&err);
    str_free(&want);
    pres_deck_free(&p);
}

// One placeholder <p:sp> of the master or layout.
static void ph(Str *o, const char *type, const char *xfrm, const char *lst) {
    str_appendf(o, "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"%s\"/><p:cNvSpPr/><p:nvPr><p:ph", type);
    if (type[0] != '\0') str_appendf(o, " type=\"%s\"", type);
    str_appendf(o, " idx=\"%s\"/></p:nvPr></p:nvSpPr><p:spPr>%s</p:spPr><p:txBody><a:bodyPr/><a:lstStyle>%s"
                   "</a:lstStyle><a:p><a:r><a:t>prompt</a:t></a:r></a:p></p:txBody></p:sp>",
                strcmp(type, "title") == 0 ? "0" : "1", xfrm, lst);
}

// An <a:xfrm> (in a fixed buffer of `buf`).
static const char *xfrm(char *buf, size_t size, long x, long y, long w, long h) {
    snprintf(buf, size, "<a:xfrm><a:off x=\"%ld\" y=\"%ld\"/><a:ext cx=\"%ld\" cy=\"%ld\"/></a:xfrm>", x, y, w, h);
    return buf;
}

// A .rels part around `body`.
static void rels(Str *o, const char *head, const char *body) {
    str_appendf(o, "%s<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">%s</Relationships>", head, body);
}

// A PowerPoint package the way PowerPoint writes one: the slide's title and
// body are placeholders positioned only by the layout, sized by the
// master's text styles, and coloured from the theme.
static void inheriting_pptx(Str *out) {
    const char *head = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
    const char *ns = "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
                     "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
                     "xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";
    const char *rel = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";
    char x1[160], x2[160];
    Str master = STR_INIT;
    str_appendf(&master, "%s<p:sldMaster %s><p:cSld><p:bg><p:bgRef idx=\"1001\"><a:schemeClr val=\"bg2\"/></p:bgRef></p:bg><p:spTree>", head, ns);
    ph(&master, "title", xfrm(x1, sizeof x1, 100, 200, 300, 400), "");
    ph(&master, "", xfrm(x2, sizeof x2, 500, 600, 700, 800), "");
    str_append_cstr(&master,
        "</p:spTree></p:cSld><p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" accent3=\"accent3\" "
        "accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>"
        "<p:txStyles><p:titleStyle><a:lvl1pPr algn=\"ctr\"><a:defRPr sz=\"4400\"><a:solidFill><a:schemeClr val=\"tx2\"/></a:solidFill></a:defRPr></a:lvl1pPr></p:titleStyle>"
        "<p:bodyStyle><a:lvl1pPr><a:buChar char=\"•\"/><a:defRPr sz=\"2800\"/></a:lvl1pPr><a:lvl2pPr><a:buChar char=\"–\"/><a:defRPr sz=\"2400\"/></a:lvl2pPr></p:bodyStyle>"
        "<p:otherStyle/></p:txStyles></p:sldMaster>");
    // The layout moves the body; the title stays where the master has it.
    Str layout = STR_INIT;
    str_appendf(&layout, "%s<p:sldLayout %s><p:cSld><p:spTree>", head, ns);
    ph(&layout, "", xfrm(x1, sizeof x1, 1500, 1600, 1700, 1800), "");
    str_append_cstr(&layout, "</p:spTree></p:cSld></p:sldLayout>");
    Str theme = STR_INIT;
    str_appendf(&theme, "%s%s", head,
        "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\"><a:themeElements><a:clrScheme name=\"t\">"
        "<a:dk1><a:sysClr val=\"windowText\" lastClr=\"000000\"/></a:dk1><a:lt1><a:srgbClr val=\"FFFFFF\"/></a:lt1>"
        "<a:dk2><a:srgbClr val=\"44546A\"/></a:dk2><a:lt2><a:srgbClr val=\"E7E6E6\"/></a:lt2><a:accent1><a:srgbClr val=\"4472C4\"/></a:accent1>"
        "</a:clrScheme><a:fontScheme name=\"f\"><a:majorFont><a:latin typeface=\"Calibri Light\"/></a:majorFont><a:minorFont><a:latin typeface=\"Calibri\"/></a:minorFont></a:fontScheme>"
        "</a:themeElements></a:theme>");
    Str slide = STR_INIT;
    str_appendf(&slide, "%s<p:sld %s><p:cSld><p:spTree>", head, ns);
    str_append_cstr(&slide,
        "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Title 1\"/><p:cNvSpPr/><p:nvPr><p:ph type=\"title\"/></p:nvPr></p:nvSpPr><p:spPr/>"
        "<p:txBody><a:bodyPr/><a:p><a:r><a:rPr lang=\"en-US\"/><a:t>Hello</a:t></a:r></a:p></p:txBody></p:sp>"
        "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Content 2\"/><p:cNvSpPr/><p:nvPr><p:ph idx=\"1\"/></p:nvPr></p:nvSpPr><p:spPr/>"
        "<p:txBody><a:bodyPr/><a:p><a:r><a:t>one</a:t></a:r></a:p><a:p><a:pPr lvl=\"1\"/><a:r><a:t>two</a:t></a:r></a:p>"
        "<a:p><a:pPr><a:buNone/></a:pPr><a:r><a:rPr sz=\"1200\"><a:solidFill><a:schemeClr val=\"accent1\"><a:lumMod val=\"50000\"/></a:schemeClr></a:solidFill></a:rPr><a:t>three</a:t></a:r></a:p></p:txBody></p:sp>"
        "<p:sp><p:nvSpPr><p:cNvPr id=\"4\" name=\"Empty\"/><p:cNvSpPr/><p:nvPr><p:ph type=\"subTitle\" idx=\"2\"/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:p/></p:txBody></p:sp>"
        "<p:grpSp><p:nvGrpSpPr><p:cNvPr id=\"5\" name=\"G\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm><a:off x=\"1000\" y=\"1000\"/><a:ext cx=\"2000\" cy=\"2000\"/>"
        "<a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"1000\" cy=\"1000\"/></a:xfrm></p:grpSpPr>"
        "<p:sp><p:nvSpPr><p:cNvPr id=\"6\" name=\"Box\"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr>");
    str_append_cstr(&slide, xfrm(x1, sizeof x1, 100, 100, 200, 300));
    str_append_cstr(&slide,
        "<a:prstGeom prst=\"ellipse\"><a:avLst/></a:prstGeom></p:spPr><p:style><a:lnRef idx=\"1\"><a:schemeClr val=\"accent1\"/></a:lnRef>"
        "<a:fillRef idx=\"1\"><a:schemeClr val=\"accent1\"/></a:fillRef><a:effectRef idx=\"0\"><a:schemeClr val=\"accent1\"/></a:effectRef>"
        "<a:fontRef idx=\"minor\"><a:schemeClr val=\"lt1\"/></a:fontRef></p:style><p:txBody><a:bodyPr/><a:p><a:r><a:t>g</a:t></a:r></a:p></p:txBody></p:sp></p:grpSp>"
        "</p:spTree></p:cSld></p:sld>");
    Str presentation = STR_INIT;
    str_appendf(&presentation, "%s<p:presentation %s><p:sldIdLst><p:sldId id=\"256\" r:id=\"rId7\"/></p:sldIdLst><p:sldSz cx=\"9144000\" cy=\"6858000\"/></p:presentation>", head, ns);
    Str body = STR_INIT;
    Str pres_rels = STR_INIT;
    str_appendf(&body, "<Relationship Id=\"rId7\" Type=\"%sslide\" Target=\"slides/slide1.xml\"/>"
                       "<Relationship Id=\"rId2\" Type=\"%stheme\" Target=\"theme/theme1.xml\"/>", rel, rel);
    rels(&pres_rels, head, str_cstr(&body));
    Str slide_rels = STR_INIT;
    str_clear(&body);
    str_appendf(&body, "<Relationship Id=\"rId1\" Type=\"%sslideLayout\" Target=\"../slideLayouts/slideLayout2.xml\"/>", rel);
    rels(&slide_rels, head, str_cstr(&body));
    Str layout_rels = STR_INIT;
    str_clear(&body);
    str_appendf(&body, "<Relationship Id=\"rId1\" Type=\"%sslideMaster\" Target=\"../slideMasters/slideMaster1.xml\"/>", rel);
    rels(&layout_rels, head, str_cstr(&body));
    ZipEntries entries = {NULL, 0, 0};
    zip_entries_push(&entries, SV_LIT("ppt/presentation.xml"), str_view(&presentation), false);
    zip_entries_push(&entries, SV_LIT("ppt/_rels/presentation.xml.rels"), str_view(&pres_rels), false);
    zip_entries_push(&entries, SV_LIT("ppt/slides/slide1.xml"), str_view(&slide), false);
    zip_entries_push(&entries, SV_LIT("ppt/slides/_rels/slide1.xml.rels"), str_view(&slide_rels), false);
    zip_entries_push(&entries, SV_LIT("ppt/slideLayouts/slideLayout2.xml"), str_view(&layout), false);
    zip_entries_push(&entries, SV_LIT("ppt/slideLayouts/_rels/slideLayout2.xml.rels"), str_view(&layout_rels), false);
    zip_entries_push(&entries, SV_LIT("ppt/slideMasters/slideMaster1.xml"), str_view(&master), false);
    zip_entries_push(&entries, SV_LIT("ppt/theme/theme1.xml"), str_view(&theme), false);
    zip_build_archive(entries.items, entries.len, out);
    zip_entries_free(&entries);
    str_free(&layout_rels);
    str_free(&slide_rels);
    str_free(&pres_rels);
    str_free(&body);
    str_free(&presentation);
    str_free(&slide);
    str_free(&theme);
    str_free(&layout);
    str_free(&master);
}

static void test_inheritance(void) {
    PresDeck p;
    pres_deck_init(&p);
    Str err = STR_INIT;
    Str pptx = STR_INIT;
    inheriting_pptx(&pptx);
    CHECK(load_pptx(str_view(&pptx), &p, &err));
    CHECK(p.width == 9144000 && p.height == 6858000);
    CHECK(p.slides.len == 1);
    const PresSlide *s = &p.slides.items[0];
    CHECK(str_is(&s->background, "E7E6E6"));  // the master's bgRef: bg2 -> lt2
    CHECK(s->shapes.len == 3);                // the empty subtitle is a prompt, not content
    const PresShape *title = &s->shapes.items[0];
    CHECK(title->is_title && title->x == 100 && title->y == 200 && title->w == 300 && title->h == 400);  // the master's position
    CHECK(title->font_pt == 44 && str_is(&title->text_color, "44546A") && title->paras.items[0].align == PRES_ALIGN_CENTER);
    const PresShape *body = &s->shapes.items[1];
    CHECK(body->x == 1500 && body->y == 1600 && body->w == 1700 && body->h == 1800);  // the layout's, over the master's
    CHECK(body->paras.len == 3);
    CHECK(body->paras.items[0].bullet && body->font_pt == 28);
    CHECK(body->paras.items[1].bullet && body->paras.items[1].level == 1 && body->paras.items[1].runs.items[0].size_pt == 24);
    CHECK(!body->paras.items[2].bullet && body->paras.items[2].runs.items[0].size_pt == 12 && str_is(&body->paras.items[2].runs.items[0].color, "203864"));  // accent1 at 50% (PowerPoint: 1F3864)
    const PresShape *g = &s->shapes.items[2];
    CHECK(g->kind == PRES_SHAPE_ELLIPSE);
    CHECK(g->x == 1200 && g->y == 1200 && g->w == 400 && g->h == 600);  // the group's child space, doubled and moved
    CHECK(str_is(&g->fill, "4472C4") && str_is(&g->line, "4472C4") && str_is(&g->text_color, "FFFFFF"));
    str_free(&pptx);
    str_free(&err);
    pres_deck_free(&p);
}

// pres_normalize_color(c) == want.
static bool color_is(const char *c, const char *want) {
    Str s = pres_normalize_color(sv_from_cstr(c));
    const bool ok = str_is(&s, want);
    str_free(&s);
    return ok;
}

static void test_helpers(void) {
    CHECK(color_is("#abc", "AABBCC") && color_is("1f2328", "1F2328") && color_is("red", ""));
    CHECK(pres_odf_length_to_emu("2.54cm") == 914400 && pres_odf_length_to_emu("1in") == 914400 && pres_odf_length_to_emu("72pt") == 914400 &&
          pres_odf_length_to_emu("25.4mm") == 914400);
    CHECK(pres_is_presentation_path(SV_LIT("a/b.PPTX")) && pres_is_presentation_path(SV_LIT("x.odp")) && !pres_is_presentation_path(SV_LIT("x.docx")));
    // A new deck and its slides are shaped for the page.
    PresDeck p;
    pres_new_presentation(&p);
    CHECK(p.slides.len == 1 && p.slides.items[0].shapes.len == 2 && p.slides.items[0].shapes.items[0].is_title);
    PresSlide slide;
    pres_new_slide(&p, true, &slide);
    for (size_t k = 0; k < slide.shapes.len; k++) {
        const PresShape *s = &slide.shapes.items[k];
        CHECK(s->x >= 0 && s->y >= 0 && s->x + s->w <= p.width && s->y + s->h <= p.height);
    }
    pres_slide_free(&slide);
    pres_deck_free(&p);
}

// pres_para_plain_text(p) == want.
static bool para_text_is(const PresPara *p, const char *want) {
    Str s = STR_INIT;
    pres_para_plain_text(p, &s);
    const bool ok = str_is(&s, want);
    str_free(&s);
    return ok;
}

// Typing: text lands in the run it is typed into and takes its style;
// Enter splits a paragraph (the new one keeping its list); Backspace at a
// paragraph's start joins it to the one before; a character is UTF-8.
static void test_text_editing(void) {
    PresShape s;
    pres_shape_init(&s);
    PresPara p = new_para();
    p.bullet = true;
    array_push(&p.runs, run("ab"));
    array_push(&p.runs, run("cd"));
    p.runs.items[1].bold = true;
    array_push(&s.paras, p);
    int para = 0, off = 2;
    pres_insert_text(&s, &para, &off, SV_LIT("X"));  // at the boundary: the earlier run's style
    CHECK(str_is(&s.paras.items[0].runs.items[0].text, "abX") && str_is(&s.paras.items[0].runs.items[1].text, "cd") && off == 3);
    off = 5;
    pres_insert_text(&s, &para, &off, SV_LIT("é"));
    CHECK(str_is(&s.paras.items[0].runs.items[1].text, "cdé") && off == 7);
    CHECK(pres_delete_char(&s, &para, &off, false) && para_text_is(&s.paras.items[0], "abXcd") && off == 5);  // the whole two-byte é
    off = 4;
    pres_split_paragraph(&s, &para, &off);  // between c and d, inside the bold run
    CHECK(s.paras.len == 2 && para == 1 && off == 0);
    CHECK(para_text_is(&s.paras.items[0], "abXc") && para_text_is(&s.paras.items[1], "d"));
    CHECK(s.paras.items[1].bullet && s.paras.items[1].runs.items[0].bold && array_last(&s.paras.items[0].runs).bold);
    CHECK(pres_delete_char(&s, &para, &off, false));  // joins
    CHECK(s.paras.len == 1 && para == 0 && off == 4 && para_text_is(&s.paras.items[0], "abXcd"));
    off = 5;
    CHECK(!pres_delete_char(&s, &para, &off, true));  // nothing after the end of the last paragraph
    off = 0;
    CHECK(pres_delete_char(&s, &para, &off, true) && para_text_is(&s.paras.items[0], "bXcd"));
    // An empty paragraph after bold text types in bold.
    off = 4;
    pres_split_paragraph(&s, &para, &off);
    CHECK(s.paras.items[1].runs.len == 1 && s.paras.items[1].runs.items[0].text.len == 0);
    pres_insert_text(&s, &para, &off, SV_LIT("new"));
    CHECK(para_text_is(&s.paras.items[1], "new") && s.paras.items[1].runs.items[0].bold);
    // Deleting a run empty keeps the paragraph's last run for its style.
    PresShape t;
    pres_shape_init(&t);
    array_push(&t.paras, new_para());
    array_push(&t.paras.items[0].runs, run("a"));
    t.paras.items[0].runs.items[0].italic = true;
    para = 0;
    off = 1;
    CHECK(pres_delete_char(&t, &para, &off, false) && t.paras.items[0].runs.len == 1 && t.paras.items[0].runs.items[0].italic);
    pres_insert_text(&t, &para, &off, SV_LIT("b"));
    CHECK(str_is(&t.paras.items[0].runs.items[0].text, "b") && t.paras.items[0].runs.items[0].italic);
    pres_shape_free(&t);
    pres_shape_free(&s);
}

// The equation picture renderer the editor's typesetter would be; `ctx`
// counts the calls.
static bool fake_renderer(void *ctx, StrView tex, double pt, Str *png, double *w, double *h) {
    CHECK(sv_find(tex, SV_LIT("\\sum"), 0) != SV_NPOS && pt > 20);
    ++*(int *)ctx;
    str_set(png, SV_LIT("\x89PNG"));
    *w = 50;
    *h = 20;
    return true;
}

// Maths: a .pptx carries it as Office equations (read back to the same
// TeX), a .odp an equation as a formula object (its TeX kept) and inline
// maths as text; a paragraph formula (mep's mepml export) reads back as a
// paragraph of words and inline maths.
static void test_math(void) {
    PresDeck p;
    pres_new_presentation(&p);
    PresShape *sub = &p.slides.items[0].shapes.items[1];
    array_push(&sub->paras.items[0].runs, run(" with "));
    PresRun m;
    pres_math_run(&m, SV_LIT("\\alpha^2 + \\frac{1}{2}"), false);
    array_push(&sub->paras.items[0].runs, m);
    array_push(&sub->paras.items[0].runs, run(" inline"));
    PresShape eqn;
    pres_new_equation(&p, SV_LIT("\\sum_{i=1}^{n} x_i = \\sqrt{y}"), 32, &eqn);
    array_push(&p.slides.items[0].shapes, eqn);
    // (The push may move the shapes: take the subtitle again.)
    sub = &p.slides.items[0].shapes.items[1];
    CHECK(pres_is_equation_shape(&p.slides.items[0].shapes.items[2]) && !pres_is_equation_shape(sub));
    Str err = STR_INIT;
    Str want = STR_INIT;
    signature(&p, &want);
    PresDeck a;
    pres_deck_init(&a);
    CHECK(load_saved_pptx(&p, &a, &err));
    CHECK(same_sig(&want, &a, "pptx maths round trip"));
    // With a renderer (the editor's typesetter), an equation's fallback is
    // its picture; readers of Office equations still get the maths.
    int drawn = 0;
    pres_set_math_picture_renderer(fake_renderer, &drawn);
    Str with_pictures = STR_INIT;
    pres_save_pptx(&p, &with_pictures);
    pres_set_math_picture_renderer(NULL, NULL);
    CHECK(drawn == 1);
    Str slide1 = STR_INIT;
    CHECK(zip_extract((const unsigned char *)with_pictures.ptr, with_pictures.len, "ppt/slides/slide1.xml", &slide1));
    CHECK(sv_find(str_view(&slide1), SV_LIT("<mc:Fallback><p:pic>"), 0) != SV_NPOS);
    PresDeck a2;
    pres_deck_init(&a2);
    CHECK(load_pptx(str_view(&with_pictures), &a2, &err) && same_sig(&want, &a2, "pptx maths round trip, pictures"));
    PresDeck b;
    pres_deck_init(&b);
    CHECK(load_saved_odp(&p, &b, &err));
    CHECK(b.slides.items[0].shapes.len == 3);
    const PresShape *eq = &b.slides.items[0].shapes.items[2];
    CHECK(pres_is_equation_shape(eq) && str_is(&eq->paras.items[0].runs.items[0].tex, "\\sum_{i=1}^{n} x_i = \\sqrt{y}"));  // (the TeX annotation: exact)
    CHECK(fabs(eq->font_pt - 32) < 3);  // the size the frame was made for
    // (Inline maths in an Impress text box is text.)
    {
        Str plain = STR_INIT;
        pres_shape_plain_text(&b.slides.items[0].shapes.items[1], &plain);
        CHECK(sv_find(str_view(&plain), SV_LIT("α"), 0) != SV_NPOS);
        str_free(&plain);
    }

    // A paragraph formula, as mep's mepml export writes one.
    const char *mml =
        "<?xml version=\"1.0\"?><math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"inline\"><semantics><mtable columnalign=\"left\">"
        "<mtr><mtd><mrow><mtext mathvariant=\"sans-serif\">Half\xc2\xa0</mtext><mfrac><mn>1</mn><mn>2</mn></mfrac>"
        "<mtext mathvariant=\"bold-sans-serif\">\xc2\xa0" "and</mtext></mrow></mtd></mtr>"
        "<mtr><mtd><mrow><mtext mathvariant=\"sans-serif\">more</mtext></mrow></mtd></mtr></mtable>"
        "<annotation encoding=\"StarMath 5.0\">alignl font sans \"Half \"</annotation></semantics></math>";
    const char *ns = "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" "
                     "xmlns:xlink=\"http://www.w3.org/1999/xlink\" xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\"";
    Str content = STR_INIT;
    str_appendf(&content, "<?xml version=\"1.0\"?><office:document-content %s%s", ns,
                "><office:body><office:presentation><draw:page><draw:frame svg:x=\"1cm\" svg:y=\"1cm\" svg:width=\"10cm\" svg:height=\"2cm\">"
                "<draw:object xlink:href=\"./Object 1\"/></draw:frame></draw:page></office:presentation></office:body></office:document-content>");
    PresDeck c;
    pres_deck_init(&c);
    {
        ZipEntries entries = {NULL, 0, 0};
        zip_entries_push(&entries, SV_LIT("mimetype"), SV_LIT("application/vnd.oasis.opendocument.presentation"), true);
        zip_entries_push(&entries, SV_LIT("content.xml"), str_view(&content), false);
        zip_entries_push(&entries, SV_LIT("Object 1/content.xml"), sv_from_cstr(mml), false);
        Str zip = STR_INIT;
        zip_build_archive(entries.items, entries.len, &zip);
        CHECK(load_odp(str_view(&zip), &c, &err));
        str_free(&zip);
        zip_entries_free(&entries);
    }
    CHECK(c.slides.len == 1 && c.slides.items[0].shapes.len == 1);
    const PresShape *pf = &c.slides.items[0].shapes.items[0];
    CHECK(pf->paras.len == 1 && pf->paras.items[0].runs.len == 4);
    CHECK(str_is(&pf->paras.items[0].runs.items[0].text, "Half ") && str_is(&pf->paras.items[0].runs.items[1].tex, "\\frac{1}{2}") && !pf->paras.items[0].runs.items[1].display);
    CHECK(str_is(&pf->paras.items[0].runs.items[2].text, " and ") && pf->paras.items[0].runs.items[2].bold && str_is(&pf->paras.items[0].runs.items[3].text, "more"));

    // Editing around maths: an equation is one character; typing beside it
    // does not go into it; deleting it takes its TeX too.
    PresShape t;
    pres_shape_init(&t);
    array_push(&t.paras, new_para());
    int para = 0, off = 0;
    pres_insert_text(&t, &para, &off, SV_LIT("ab"));
    off = 1;
    pres_insert_math(&t, &para, &off, SV_LIT("x^2"));
    CHECK(t.paras.items[0].runs.len == 3 && pres_run_is_math(&t.paras.items[0].runs.items[1]) && para_text_is(&t.paras.items[0], "a" PRES_MATH_CHAR "b"));
    CHECK(off == 4);
    pres_insert_text(&t, &para, &off, SV_LIT("c"));  // right after the equation: into the text after it
    CHECK(str_is(&t.paras.items[0].runs.items[1].tex, "x^2") && str_is(&t.paras.items[0].runs.items[1].text, PRES_MATH_CHAR) && str_is(&t.paras.items[0].runs.items[2].text, "cb"));
    off = 4;
    CHECK(pres_delete_char(&t, &para, &off, false) && off == 1 && t.paras.items[0].runs.len == 2 && !pres_run_is_math(&t.paras.items[0].runs.items[0]) && !pres_run_is_math(&t.paras.items[0].runs.items[1]));
    CHECK(para_text_is(&t.paras.items[0], "acb"));
    // An equation alone in its paragraph, typed after.
    PresShape u;
    pres_shape_init(&u);
    array_push(&u.paras, new_para());
    PresRun y;
    pres_math_run(&y, SV_LIT("y"), false);
    array_push(&u.paras.items[0].runs, y);
    para = 0;
    off = 3;
    pres_insert_text(&u, &para, &off, SV_LIT("!"));
    CHECK(u.paras.items[0].runs.len == 2 && str_is(&u.paras.items[0].runs.items[0].tex, "y") && str_is(&u.paras.items[0].runs.items[1].text, "!") && !pres_run_is_math(&u.paras.items[0].runs.items[1]));
    pres_shape_free(&u);
    pres_shape_free(&t);
    pres_deck_free(&c);
    str_free(&content);
    pres_deck_free(&b);
    pres_deck_free(&a2);
    str_free(&slide1);
    str_free(&with_pictures);
    pres_deck_free(&a);
    str_free(&want);
    str_free(&err);
    pres_deck_free(&p);
}

int main(void) {
    test_helpers();
    test_round_trips();
    test_inheritance();
    test_text_editing();
    test_math();
    printf("pres_doc tests passed\n");
    return 0;
}
