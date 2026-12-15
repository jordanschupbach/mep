// Tests for src/mepml_style.c against docs/mepml-spec/style.md: the
// .mepss parser, selector matching and the cascade.
//
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "mepml_style.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/mt19937.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_element.h"

// The build passes these in; run from the repository root without them.
#ifndef MEPML_REFERENCE_FILE
#define MEPML_REFERENCE_FILE "test.mepml"
#endif
#ifndef MEPML_SPEC_DIR
#define MEPML_SPEC_DIR "docs/mepml-spec"
#endif

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static bool eq(const Str *s, const char *c) { return sv_eq_cstr(str_view(s), c); }
static bool has(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS; }
static size_t find(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0); }
// std::string::rfind: the last occurrence, SV_NPOS for none.
static size_t rfind(const Str *s, const char *needle) {
    size_t last = SV_NPOS;
    for (size_t at = find(s, needle); at != SV_NPOS; at = sv_find(str_view(s), sv_from_cstr(needle), at + 1)) last = at;
    return last;
}

// --- Elements made for a test, freed together at its end.
typedef ARRAY(MepmlElement *) ElementPool;
static ElementPool g_pool = ARRAY_INIT;

static MepmlElement *keep(MepmlElement *e) {
    array_push(&g_pool, e);
    return e;
}
static MepmlElement *el(const char *name) {
    MepmlElement *e = (MepmlElement *)xmalloc(sizeof *e);
    mepml_element_make(e, sv_from_cstr(name));
    return keep(e);
}
static MepmlElement *ela(const char *name, const char *attr, const char *value) {
    MepmlElement *e = (MepmlElement *)xmalloc(sizeof *e);
    mepml_element_make_attr(e, sv_from_cstr(name), sv_from_cstr(attr), sv_from_cstr(value));
    return keep(e);
}
static MepmlElement *part(const MepmlElement *of, const char *p) {
    MepmlElement *e = (MepmlElement *)xmalloc(sizeof *e);
    mepml_element_part(of, sv_from_cstr(p), e);
    return keep(e);
}
static void pool_free(void) {
    for (size_t i = 0; i < g_pool.len; i++) {
        mepml_element_free(g_pool.items[i]);
        free(g_pool.items[i]);
    }
    array_free(&g_pool);
}

static MepmlSheet *SheetOf(const char *text) { return mepml_style_parse(sv_from_cstr(text), SV_LIT("test")); }

// The style of the last of `els`, each computed under the one before it.
static MepmlComputed style_of(const MepmlCascade *cascade, const MepmlElement *const *els, size_t n) {
    MepmlComputed c;
    mepml_computed_init(&c);
    for (size_t i = 0; i < n; i++) {
        MepmlComputed next;
        mepml_cascade_compute(cascade, els, i + 1, &c, &next);
        mepml_computed_free(&c);
        c = next;
    }
    return c;
}
#define ELS(...) ((const MepmlElement *const[]){__VA_ARGS__})
#define Style(c, ...) style_of((c), ELS(__VA_ARGS__), sizeof(ELS(__VA_ARGS__)) / sizeof(const MepmlElement *))

static void set_media(MepmlCascade *c, const char *const *media, size_t n) {
    strlist_free(&c->media);
    for (size_t i = 0; i < n; i++) strlist_push_cstr(&c->media, media[i]);
}
static void One(MepmlCascade *c, const char *text, const char *const *media, size_t n) {
    mepml_cascade_init(c);
    MepmlSheet *s = SheetOf(text);
    mepml_cascade_add_sheet(c, s);
    mepml_sheet_release(s);
    set_media(c, media, n);
}
static void add_sheet(MepmlCascade *c, const MepmlSheet *s) { mepml_cascade_add_sheet(c, s); }
static void add_parsed(MepmlCascade *c, const char *text) {
    MepmlSheet *s = SheetOf(text);
    mepml_cascade_add_sheet(c, s);
    mepml_sheet_release(s);
}

static MepmlSheet *Parse(const char *text) { return mepml_style_parse(sv_from_cstr(text), SV_LIT("")); }

// A document from lines of text.
static void parse_doc(const char *const *lines, size_t n, MepmlDocument *d) {
    StrView *v = (StrView *)xmalloc((n ? n : 1) * sizeof *v);
    for (size_t i = 0; i < n; i++) v[i] = sv_from_cstr(lines[i]);
    mepml_document_init(d);
    mepml_parse(v, n, false, d);
    free(v);
}
static StrView *views_of(const StrList *l) {
    StrView *v = (StrView *)xmalloc((l->len ? l->len : 1) * sizeof *v);
    for (size_t i = 0; i < l->len; i++) v[i] = str_view(&l->items[i]);
    return v;
}
static void parse_doc_list(const StrList *l, MepmlDocument *d) {
    StrView *v = views_of(l);
    mepml_document_init(d);
    mepml_parse(v, l->len, false, d);
    free(v);
}

static void TestParsing(void) {
    MepmlSheet *s = Parse("/* c */ bold { font-weight: bold; color: #f00 }\n"
                          "box[kind=proof]::end, a > b c { content: \"x\"; }\n"
                          "@media present, not html { big { font-size: 2 } }\n");
    CHECK(s->diagnostics.len == 0);
    CHECK(s->rules.len == 3);
    CHECK(s->rules.items[0].declarations.len == 2);
    CHECK(s->rules.items[1].selectors.len == 2);
    const MepmlSelector *a = &s->rules.items[1].selectors.items[0];
    CHECK(a->compounds.len == 1 && eq(&a->compounds.items[0].name, "box") && eq(&a->part, "end"));
    CHECK(a->compounds.items[0].attrs.len == 1 && eq(&a->compounds.items[0].attrs.items[0].value, "proof"));
    CHECK(a->spec_attrs == 1 && a->spec_names == 2);
    const MepmlSelector *b = &s->rules.items[1].selectors.items[1];
    CHECK(b->compounds.len == 3 && b->compounds.items[1].child && !b->compounds.items[2].child);
    CHECK(s->rules.items[2].media.len == 2 && s->rules.items[2].media.items[1].negate &&
          eq(&s->rules.items[2].media.items[1].tag, "html"));
    mepml_sheet_release(s);
}

static bool parse_rules_empty(const char *text) {
    MepmlSheet *s = Parse(text);
    const bool empty = s->rules.len == 0;
    mepml_sheet_release(s);
    return empty;
}

static void TestErrorsNeverStopASheet(void) {
    MepmlSheet *s = Parse("bold { colour: red; font-weight: heavy; font-style: italic }\n"
                          "a[ { color: red }\n"
                          "@font-face { x: y }\n"
                          "@import \"x\";\n"
                          "italic { color: nope; ; color: blue }\n"
                          "}\n"
                          "big { font-size: 2\n");
    // Unknown property, bad value, bad selector, two unknown @rules, bad
    // colour, stray brace, unclosed block.
    CHECK(s->diagnostics.len == 8);
    CHECK(s->diagnostics.items[0].line == 0 && has(&s->diagnostics.items[0].message, "colour"));
    CHECK(s->rules.len == 3);
    CHECK(s->rules.items[0].declarations.len == 1 && eq(&s->rules.items[0].declarations.items[0].property, "font-style"));
    CHECK(s->rules.items[1].declarations.len == 1 && eq(&s->rules.items[1].declarations.items[0].value, "blue"));
    CHECK(s->rules.items[2].declarations.len == 1);
    mepml_sheet_release(s);
    // Text that is not a sheet at all.
    CHECK(parse_rules_empty(""));
    CHECK(parse_rules_empty("{{{{"));
    CHECK(parse_rules_empty("/* never closed"));
    MepmlSheet *u = Parse("a { content: \"never closed }");
    CHECK(u->rules.len <= 1);
    mepml_sheet_release(u);
}

static void TestSelectors(void) {
    MepmlCascade c;
    One(&c,
        "heading { color: #111 }\n"
        "heading[level=2] { color: #222 }\n"
        "slide heading { font-weight: bold }\n"
        "slide > heading { font-style: italic }\n"
        "box[kind=definition]::label { content: \"Def\" }\n"
        "box::title bold { color: #333 }\n"
        "box bold { text-decoration: underline }\n"
        "list-item[ordered] { color: #444 }\n"
        "* { text-align: center }\n",
        NULL, 0);
    const MepmlElement *doc = el("document"), *slide = ela("slide", "number", "1"), *box = ela("box", "kind", "definition");
    MepmlComputed h1 = Style(&c, doc, ela("heading", "level", "1"));
    CHECK(h1.color.rgb == 0x111111 && !h1.bold && !h1.italic);
    CHECK(h1.text_align == MEPML_TALIGN_CENTER);
    MepmlComputed h2 = Style(&c, doc, ela("heading", "level", "2"));
    CHECK(h2.color.rgb == 0x222222);
    MepmlComputed sh = Style(&c, doc, slide, ela("heading", "level", "2"));
    CHECK(sh.bold && sh.italic);
    // `>` is a child, not any descendant.
    MepmlComputed bh = Style(&c, doc, slide, box, ela("heading", "level", "2"));
    CHECK(bh.bold && !bh.italic);
    // A part: selected only by `::part`, and not an element of the tree.
    MepmlComputed label = Style(&c, doc, box, part(box, "label"));
    CHECK(label.has_content && eq(&label.content, "Def"));
    CHECK(label.text_align == MEPML_TALIGN_CENTER);  // inherited; `*` is not a part
    MepmlComputed plain = Style(&c, doc, box);
    CHECK(!plain.has_content);
    // What a title holds is the box's descendant.
    MepmlComputed tb = Style(&c, doc, box, part(box, "title"), el("bold"));
    CHECK(tb.underline);
    CHECK(!tb.has_color);  // `box::title bold` is not a selector that can match: a part ends one
    // Attribute presence.
    MepmlElement *item = el("list-item");
    MepmlComputed i1 = Style(&c, doc, item);
    CHECK(!i1.has_color);
    mepml_element_with(item, SV_LIT("ordered"), SV_LIT(""));
    MepmlComputed i2 = Style(&c, doc, item);
    CHECK(i2.color.rgb == 0x444444);
    MepmlComputed *all[] = {&h1, &h2, &sh, &bh, &label, &plain, &tb, &i1, &i2};
    for (size_t i = 0; i < COUNT(all); i++) mepml_computed_free(all[i]);
    mepml_cascade_free(&c);
    pool_free();
}

static void TestCascadeOrder(void) {
    // Specificity beats order; order breaks ties.
    MepmlCascade c;
    One(&c,
        "heading[level=1] { color: #111 }\n"
        "heading { color: #222; font-weight: bold }\n"
        "heading { font-weight: normal }\n",
        NULL, 0);
    const MepmlElement *h = ela("heading", "level", "1");
    MepmlComputed s = Style(&c, h);
    CHECK(s.color.rgb == 0x111111 && !s.bold);
    // A later sheet beats an earlier one whatever the specificity.
    add_parsed(&c, "* { color: #333 }");
    MepmlComputed s2 = Style(&c, h);
    CHECK(s2.color.rgb == 0x333333);
    // A selector list counts as its most specific matching selector.
    MepmlCascade l;
    One(&l, "heading, heading[level=1] { color: #111 }\nheading { color: #222 }", NULL, 0);
    MepmlComputed s3 = Style(&l, h);
    CHECK(s3.color.rgb == 0x111111);
    mepml_computed_free(&s);
    mepml_computed_free(&s2);
    mepml_computed_free(&s3);
    mepml_cascade_free(&c);
    mepml_cascade_free(&l);
    pool_free();
}

static void TestInheritance(void) {
    MepmlCascade c;
    One(&c,
        "box { color: #123456; background: #eee; border-left-color: red; font-size: 1.5 }\n"
        "bold { font-weight: bold; font-size: 2 }\n"
        "italic { background: inherit; color: initial; font-size: 12pt }\n"
        "underline { text-decoration: underline }\n"
        "strike { text-decoration: line-through }\n"
        "mono { text-decoration: no-underline }\n"
        "verbatim { text-decoration: none }\n",
        NULL, 0);
    const MepmlElement *box = el("box"), *p = el("paragraph"), *bold = el("bold"), *italic = el("italic");
    MepmlComputed para = Style(&c, box, p);
    CHECK(para.has_color && para.color.rgb == 0x123456);
    CHECK(para.background.kind == MEPML_COLOR_NONE);  // not inherited
    CHECK(para.border_left_color.kind == MEPML_COLOR_NONE);
    MepmlComputed b = Style(&c, box, p, bold);
    CHECK(b.bold && b.font_size > 2.99f && b.font_size < 3.01f);  // 1.5 x 2
    MepmlComputed i = Style(&c, box, p, bold, italic);
    CHECK(i.bold && !i.has_color);
    CHECK(i.font_size == 1.0f);  // pt is of body text, not of the parent
    MepmlComputed bi = Style(&c, box, italic);
    CHECK(bi.background.kind == MEPML_COLOR_RGB && bi.background.rgb == 0xeeeeee);
    // Decorations add up down the tree, and can be taken away.
    MepmlComputed us = Style(&c, el("underline"), el("strike"));
    CHECK(us.underline && us.strike);
    MepmlComputed usm = Style(&c, el("underline"), el("strike"), el("mono"));
    CHECK(!usm.underline && usm.strike);
    MepmlComputed usv = Style(&c, el("underline"), el("strike"), el("verbatim"));
    CHECK(!usv.underline && !usv.strike);
    MepmlComputed *all[] = {&para, &b, &i, &bi, &us, &usm, &usv};
    for (size_t k = 0; k < COUNT(all); k++) mepml_computed_free(all[k]);
    mepml_cascade_free(&c);
    pool_free();
}

static void TestMedia(void) {
    const char *text = "big { font-size: 1.3 }\n"
                       "@media present { big { font-size: 2 } }\n"
                       "@media not editor { big { color: red } }\n"
                       "@media html, source { big { font-weight: bold } }\n";
    const MepmlElement *big = el("big");
    static const char *const m1[] = {"editor", "screen"}, *const m2[] = {"present", "slides"},
                             *const m3[] = {"editor", "source"};
    MepmlCascade c1, c2, c3;
    One(&c1, text, m1, 2);
    MepmlComputed e = Style(&c1, big);
    CHECK(e.font_size > 1.29f && e.font_size < 1.31f && !e.has_color && !e.bold);
    One(&c2, text, m2, 2);
    MepmlComputed p = Style(&c2, big);
    CHECK(p.font_size == 2.0f && p.has_color && !p.bold);
    One(&c3, text, m3, 2);
    MepmlComputed s = Style(&c3, big);
    CHECK(s.bold && !s.has_color);
    mepml_computed_free(&e);
    mepml_computed_free(&p);
    mepml_computed_free(&s);
    mepml_cascade_free(&c1);
    mepml_cascade_free(&c2);
    mepml_cascade_free(&c3);
    pool_free();
}

static bool color_value(const char *text, MepmlColor *c) { return mepml_style_parse_color_value(sv_from_cstr(text), c); }

static bool expand_is(const char *content, const char *number, const char *kind, const char *title, const char *want) {
    Str out = STR_INIT;
    mepml_style_expand_content(sv_from_cstr(content), sv_from_cstr(number), sv_from_cstr(kind), sv_from_cstr(title), &out);
    const bool ok = eq(&out, want);
    str_free(&out);
    return ok;
}

static void TestValues(void) {
    MepmlColor c;
    mepml_color_init(&c);
    CHECK(color_value("#abc", &c) && c.kind == MEPML_COLOR_RGB && c.rgb == 0xaabbcc && c.alpha == 1.0f);
    CHECK(color_value("#11223380", &c) && c.rgb == 0x112233 && c.alpha > 0.49f && c.alpha < 0.51f);
    CHECK(color_value("Red", &c) && c.kind == MEPML_COLOR_RGB);
    CHECK(color_value("theme(Blue)", &c) && c.kind == MEPML_COLOR_THEME && eq(&c.group, "Blue") && !c.has_fallback);
    CHECK(color_value("theme( Blue , #2c7fb8 )", &c) && c.has_fallback && c.rgb == 0x2c7fb8);
    CHECK(color_value("fade(theme(Blue, #000), 0.25)", &c) && c.kind == MEPML_COLOR_THEME && c.alpha == 0.25f);
    CHECK(color_value("fade(fade(#fff, 0.5), 0.5)", &c) && c.alpha == 0.25f);
    CHECK(color_value("none", &c) && c.kind == MEPML_COLOR_NONE);
    CHECK(!color_value("theme()", &c));
    CHECK(!color_value("theme(Blue, theme(Red))", &c));
    CHECK(!color_value("fade(#fff)", &c));
    CHECK(!color_value("notacolour", &c));
    CHECK(!color_value("", &c));
    mepml_color_free(&c);

    MepmlCascade s;
    One(&s,
        "a { content: \"a\\\"b\" 'c' \"\\220E \" }\n"
        "b { font-family: \"Fira Sans\", Georgia, serif }\n"
        "c { font-family: mono }\n"
        "d { vertical-align: super; text-align: right; border-color: fade(#000, 0.3) }\n",
        NULL, 0);
    MepmlComputed a = Style(&s, el("a"));
    CHECK(a.has_content && eq(&a.content, "a\"bc\xE2\x88\x8E"));
    MepmlComputed b = Style(&s, el("b"));
    CHECK(eq(&b.font_family, "serif") && b.font_names.len == 2 && eq(&b.font_names.items[0], "Fira Sans") &&
          eq(&b.font_names.items[1], "Georgia"));
    MepmlComputed cc = Style(&s, el("c"));
    CHECK(eq(&cc.font_family, "mono"));
    MepmlComputed d = Style(&s, el("d"));
    CHECK(d.vertical_align == MEPML_VALIGN_SUPER && d.text_align == MEPML_TALIGN_RIGHT);
    CHECK(d.border_color.kind == MEPML_COLOR_RGB && d.border_color.alpha > 0.29f && d.border_color.alpha < 0.31f);

    CHECK(expand_is("Slide %n: %t (%k) 100%%", "3", "x", "Intro", "Slide 3: Intro (x) 100%"));
    CHECK(expand_is("50% %z", "", "", "", "50% %z"));
    mepml_computed_free(&a);
    mepml_computed_free(&b);
    mepml_computed_free(&cc);
    mepml_computed_free(&d);
    mepml_cascade_free(&s);
    pool_free();
}

static void TestCustomProperties(void) {
    MepmlCascade c;
    One(&c,
        "box { --accent: #2c7fb8; background: fade(var(--accent), 0.1); }\n"
        "box[kind=fact] { --accent: #d95f0e }\n"
        "box::label { color: var(--accent) }\n"
        "bold { color: var(--missing, #010203); background: var(--missing) }\n"
        "italic { --loop: var(--loop); color: var(--loop, red) }\n",
        NULL, 0);
    const MepmlElement *def = ela("box", "kind", "definition"), *fact = ela("box", "kind", "fact");
    MepmlComputed d = Style(&c, def);
    CHECK(d.background.rgb == 0x2c7fb8 && d.background.alpha > 0.09f && d.background.alpha < 0.11f);
    // A later, more specific rule's custom property reaches the earlier rule's var().
    MepmlComputed f = Style(&c, fact);
    CHECK(f.background.rgb == 0xd95f0e);
    // Custom properties inherit.
    MepmlComputed fl = Style(&c, fact, part(fact, "label"));
    CHECK(fl.color.rgb == 0xd95f0e);
    MepmlComputed nl = Style(&c, fact, el("paragraph"), ela("box", "kind", "x"), part(el("box"), "label"));
    CHECK(nl.color.rgb == 0x2c7fb8);
    // A fallback; with none, the declaration is dropped.
    MepmlComputed b = Style(&c, el("bold"));
    CHECK(b.color.rgb == 0x010203 && b.background.kind == MEPML_COLOR_NONE);
    MepmlComputed i = Style(&c, el("italic"));
    CHECK(i.has_color);
    MepmlComputed *all[] = {&d, &f, &fl, &nl, &b, &i};
    for (size_t k = 0; k < COUNT(all); k++) mepml_computed_free(all[k]);
    mepml_cascade_free(&c);
    pool_free();
}

static void TestPresentationalMarkup(void) {
    MepmlCascade c;
    One(&c, "color { color: #000 } font-size { font-size: 3 } font { font-family: mono } bold { color: #111 }", NULL, 0);
    MepmlComputed col = Style(&c, ela("color", "value", "red"));
    uint32_t red = 0;
    CHECK(mepml_parse_color(SV_LIT("red"), &red));
    CHECK(col.has_color && col.color.rgb == red);
    MepmlComputed cb = Style(&c, ela("color", "value", "red"), el("bold"));
    CHECK(cb.color.rgb == 0x111111);
    MepmlComputed fs = Style(&c, ela("font-size", "pt", "24"));
    CHECK(fs.font_size == 2.0f);
    MepmlComputed f = Style(&c, ela("font", "family", "Helvetica"));
    CHECK(eq(&f.font_family, "sans") && f.font_names.len == 1 && eq(&f.font_names.items[0], "Helvetica"));
    CHECK(strcmp(mepml_style_generic_family(SV_LIT("Courier New")), "mono") == 0 &&
          strcmp(mepml_style_generic_family(SV_LIT("Times")), "serif") == 0);
    mepml_computed_free(&col);
    mepml_computed_free(&cb);
    mepml_computed_free(&fs);
    mepml_computed_free(&f);
    mepml_cascade_free(&c);
    pool_free();
}

static size_t path_len(const MepmlElementPaths *paths, int node) {
    MepmlElementPtrs p = ARRAY_INIT;
    mepml_element_paths_path(paths, node, &p);
    const size_t n = p.len;
    array_free(&p);
    return n;
}

static void TestComputeAll(void) {
    MepmlElementPaths paths;
    mepml_element_paths_init(&paths);
    const int doc = mepml_element_paths_intern(&paths, -1, el("document"));
    const int box = mepml_element_paths_intern(&paths, doc, ela("box", "kind", "fact"));
    const int para = mepml_element_paths_intern(&paths, box, el("paragraph"));
    const int bold = mepml_element_paths_intern(&paths, para, el("bold"));
    CHECK(mepml_element_paths_intern(&paths, para, el("bold")) == bold);
    CHECK(mepml_element_paths_intern(&paths, doc, el("bold")) != bold);
    CHECK(path_len(&paths, bold) == 4);
    MepmlCascade c;
    One(&c, "box { color: #123 } bold { font-weight: bold }", NULL, 0);
    MepmlComputedList all = ARRAY_INIT;
    mepml_cascade_compute_all(&c, &paths, &all);
    CHECK(all.len == 5);
    CHECK(!all.items[(size_t)doc].has_color);
    CHECK(all.items[(size_t)bold].bold && all.items[(size_t)bold].color.rgb == 0x112233);
    mepml_computed_list_free(&all);
    mepml_cascade_free(&c);
    mepml_element_paths_free(&paths);
    pool_free();
}

static void TestDefaultSheet(void) {
    const MepmlSheet *d = mepml_style_default_sheet();
    for (size_t i = 0; i < d->diagnostics.len; i++) {
        const MepmlStyleDiagnostic *dg = &d->diagnostics.items[i];
        fprintf(stderr, "default.mepss:%d:%d: %s\n", dg->line + 1, dg->col + 1, str_cstr(&dg->message));
    }
    CHECK(d->diagnostics.len == 0);
    CHECK(d->rules.len > 40);
    MepmlCascade c;
    mepml_cascade_init(&c);
    add_sheet(&c, d);
    static const char *const media[] = {"editor", "screen"};
    set_media(&c, media, 2);
    const MepmlElement *doc = el("document"), *para = el("paragraph");
    MepmlComputed link = Style(&c, doc, para, el("link"));
    CHECK(link.underline && link.color.kind == MEPML_COLOR_THEME && eq(&link.color.group, "Blue") && link.color.has_fallback);
    // A link stays a link's colour through what it holds.
    MepmlComputed lv = Style(&c, doc, para, el("link"), el("verbatim"));
    CHECK(eq(&lv.color.group, "Blue"));
    const MepmlElement *warn = ela("callout", "kind", "warning");
    MepmlComputed w = Style(&c, doc, warn);
    CHECK(eq(&w.color.group, "Yellow"));
    MepmlComputed wv = Style(&c, doc, warn, el("verbatim"));
    CHECK(eq(&wv.color.group, "Yellow"));
    MepmlComputed badge = Style(&c, doc, warn, part(warn, "label"));
    Str expanded = STR_INIT;
    mepml_style_expand_content(str_view(&badge.content), SV_LIT(""), SV_LIT("WARNING"), SV_LIT(""), &expanded);
    CHECK(badge.bold && eq(&expanded, " WARNING "));
    str_free(&expanded);
    const MepmlElement *proof = ela("box", "kind", "proof");
    MepmlComputed pe = Style(&c, doc, proof, part(proof, "end"));
    CHECK(eq(&pe.content, "\xE2\x88\x8E"));
    MepmlComputed pl = Style(&c, doc, proof, part(proof, "label"));
    CHECK(eq(&pl.color.group, "Comment"));
    // Markup is muted and plain whatever it belongs to.
    const MepmlElement *bold = el("bold");
    MepmlComputed mk = Style(&c, doc, para, bold, part(bold, "markup"));
    CHECK(!mk.bold && eq(&mk.color.group, "Comment"));
    // Size shows as colour only where the source is shown.
    MepmlComputed bg1 = Style(&c, doc, para, el("big"));
    CHECK(!bg1.has_color);
    strlist_push_cstr(&c.media, "source");
    MepmlComputed bg2 = Style(&c, doc, para, el("big"));
    CHECK(eq(&bg2.color.group, "Yellow"));
    // Every property the engine knows is in the spec's table order.
    size_t nprops = 0;
    mepml_style_properties(&nprops);
    CHECK(nprops == 13);
    MepmlComputed *all[] = {&link, &lv, &w, &wv, &badge, &pe, &pl, &mk, &bg1, &bg2};
    for (size_t k = 0; k < COUNT(all); k++) mepml_computed_free(all[k]);
    mepml_cascade_free(&c);
    pool_free();
}

// Appended to *out.
static void PathText(const MepmlElementPaths *paths, int node, Str *out) {
    MepmlElementPtrs p = ARRAY_INIT;
    mepml_element_paths_path(paths, node, &p);
    for (size_t i = 0; i < p.len; i++) {
        const MepmlElement *e = p.items[i];
        if (e->part.len) {
            str_append_cstr(out, "::");
            str_append(out, str_view(&e->part));
            continue;
        }
        if (out->len) str_append_cstr(out, " > ");
        str_append(out, str_view(&e->name));
        for (size_t k = 0; k < e->attrs.len; k++) {
            str_push(out, '[');
            str_append(out, str_view(&e->attrs.items[k].name));
            if (e->attrs.items[k].value.len) {
                str_push(out, '=');
                str_append(out, str_view(&e->attrs.items[k].value));
            }
            str_push(out, ']');
        }
    }
    array_free(&p);
}
static bool path_is(const MepmlElementPaths *paths, int node, const char *want) {
    Str s = STR_INIT;
    PathText(paths, node, &s);
    const bool ok = eq(&s, want);
    str_free(&s);
    return ok;
}

// The first span over (line, col).
static const MepmlSpan *span_at(const MepmlSpans *spans, int line, int col) {
    for (size_t i = 0; i < spans->len; i++) {
        const MepmlSpan *sp = &spans->items[i];
        if (sp->line == line && col >= sp->col_start && col < sp->col_end) return sp;
    }
    return NULL;
}
static bool at_is(const MepmlSpans *spans, const MepmlElementPaths *paths, int line, int col, bool source, const char *want) {
    const MepmlSpan *sp = span_at(spans, line, col);
    if (!sp) return strcmp(want, "(none)") == 0;
    return path_is(paths, source ? sp->source_path : sp->path, want);
}

// The highlighter names an element for every span (structure.md).
static void TestElementPaths(void) {
    static const char *const lines[] = {
        "> Title with *bold*",                                     // 0
        "",
        "Some *bold ~both~* and [a link|u] \\cite(nokey) text.",  // 2
        "",
        "\\slide(",                                                // 4
        "\\definition(A group,",                                   // 5
        "- [x] done `v`",                                          // 6
        ")",                                                       // 7
        ")",                                                       // 8
        "// WARNING: careful",                                     // 9
        "| h |",                                                   // 10
        "| - |",                                                   // 11
        "| c |",                                                   // 12
    };
    MepmlDocument doc;
    parse_doc(lines, COUNT(lines), &doc);
    MepmlElementPaths paths;
    mepml_element_paths_init(&paths);
    MepmlSpans spans = ARRAY_INIT;
    mepml_highlight(&doc, &paths, NULL, NULL, &spans);
    CHECK(spans.len != 0);
    for (size_t i = 0; i < spans.len; i++) CHECK(spans.items[i].path >= 0 && spans.items[i].source_path >= 0);
    CHECK(at_is(&spans, &paths, 0, 0, false, "document[type=document] > heading[level=1]::markup"));
    CHECK(at_is(&spans, &paths, 0, 3, false, "document[type=document] > heading[level=1]"));
    CHECK(at_is(&spans, &paths, 0, 14, false, "document[type=document] > heading[level=1] > bold"));
    CHECK(at_is(&spans, &paths, 2, 5, false, "document[type=document] > paragraph > bold::markup"));
    CHECK(at_is(&spans, &paths, 2, 13, false, "document[type=document] > paragraph > bold > italic"));
    CHECK(at_is(&spans, &paths, 2, 25, false, "document[type=document] > paragraph > link"));
    CHECK(at_is(&spans, &paths, 2, 36, false, "document[type=document] > paragraph > cite[missing]"));
    CHECK(at_is(&spans, &paths, 4, 0, false, "document[type=document] > slide[number=1]::label"));
    CHECK(at_is(&spans, &paths, 4, 0, true, "document[type=document] > slide[number=1]::markup"));
    CHECK(at_is(&spans, &paths, 5, 0, false, "document[type=document] > slide[number=1] > box[kind=definition]::label"));
    CHECK(at_is(&spans, &paths, 5, 14, false, "document[type=document] > slide[number=1] > box[kind=definition]::title"));
    CHECK(at_is(&spans, &paths, 6, 0, false,
                "document[type=document] > slide[number=1] > box[kind=definition] > list > list-item[checked=true]::marker"));
    CHECK(at_is(&spans, &paths, 6, 12, false,
                "document[type=document] > slide[number=1] > box[kind=definition] > list > list-item[checked=true] > verbatim"));
    CHECK(at_is(&spans, &paths, 7, 0, false, "document[type=document] > slide[number=1] > box[kind=definition]::end"));
    CHECK(at_is(&spans, &paths, 8, 0, false, "document[type=document] > slide[number=1]::end"));
    CHECK(at_is(&spans, &paths, 9, 0, false, "document[type=document] > callout[kind=warning]::label"));
    CHECK(at_is(&spans, &paths, 9, 12, false, "document[type=document] > callout[kind=warning]"));
    CHECK(at_is(&spans, &paths, 10, 0, false, "document[type=document] > table::rule"));
    CHECK(at_is(&spans, &paths, 10, 2, false, "document[type=document] > table > table-cell[header]"));
    CHECK(at_is(&spans, &paths, 12, 2, false, "document[type=document] > table > table-cell"));
    // The default sheet gives the pieces their look.
    MepmlCascade c;
    mepml_cascade_init(&c);
    add_sheet(&c, mepml_style_default_sheet());
    static const char *const media[] = {"editor", "screen"};
    set_media(&c, media, 2);
    MepmlComputedList styles = ARRAY_INIT;
    mepml_cascade_compute_all(&c, &paths, &styles);
    MepmlComputed none;
    mepml_computed_init(&none);
#define style_at(line, col)                                                                                    \
    (span_at(&spans, (line), (col)) ? &styles.items[(size_t)span_at(&spans, (line), (col))->path] : &none)
    CHECK(eq(&style_at(0, 3)->color.group, "Purple"));
    CHECK(style_at(2, 13)->bold && style_at(2, 13)->italic);
    CHECK(eq(&style_at(2, 36)->color.group, "Red"));
    CHECK(eq(&style_at(5, 0)->content, "Definition") && eq(&style_at(5, 0)->color.group, "Blue") && style_at(5, 0)->bold);
    CHECK(style_at(5, 14)->bold);
    CHECK(eq(&style_at(6, 0)->content, "\xE2\x9C\x93") && style_at(6, 8)->strike);
    CHECK(style_at(6, 12)->strike && eq(&style_at(6, 12)->color.group, "Green"));
    CHECK(eq(&style_at(9, 12)->color.group, "Yellow"));
    CHECK(style_at(10, 2)->bold && !style_at(12, 2)->bold);
#undef style_at
    mepml_computed_free(&none);
    mepml_computed_list_free(&styles);
    mepml_cascade_free(&c);
    mepml_spans_free(&spans);
    mepml_element_paths_free(&paths);
    mepml_document_free(&doc);
}

// The file's lines, each ended by a '\n' (text after the last one is not a line).
static void split_lines(StrView text, StrList *out) {
    size_t from = 0;
    for (size_t nl = sv_find_char(text, '\n', 0); nl != SV_NPOS; from = nl + 1, nl = sv_find_char(text, '\n', from))
        strlist_push(out, sv_sub(text, from, nl - from));
}

static void ReadAll(const char *path, Str *out) {
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    for (int ch = fgetc(f); ch != EOF; ch = fgetc(f)) str_push(out, (char)ch);
    fclose(f);
}

// The spec's own reference document: every span is some element.
static void TestReferenceFile(void) {
    StrList lines = STRLIST_INIT;
    {
        FILE *f = fopen(MEPML_REFERENCE_FILE, "r");
        CHECK(f != NULL);
        Str text = STR_INIT;
        for (int ch = fgetc(f); ch != EOF; ch = fgetc(f)) str_push(&text, (char)ch);
        fclose(f);
        split_lines(str_view(&text), &lines);
        str_free(&text);
    }
    MepmlDocument doc;
    parse_doc_list(&lines, &doc);
    MepmlElementPaths paths;
    mepml_element_paths_init(&paths);
    MepmlSpans spans = ARRAY_INIT;
    mepml_highlight(&doc, &paths, NULL, NULL, &spans);
    CHECK(spans.len > 200);
    for (size_t i = 0; i < spans.len; i++) {
        const MepmlSpan *sp = &spans.items[i];
        CHECK(sp->path >= 0 && (size_t)sp->path < paths.nodes.len);
        CHECK(sp->source_path >= 0 && (size_t)sp->source_path < paths.nodes.len);
        // Every path starts at the document.
        MepmlElementPtrs p = ARRAY_INIT;
        mepml_element_paths_path(&paths, sp->path, &p);
        CHECK(eq(&p.items[0]->name, "document"));
        array_free(&p);
    }
    // One node per distinct path, however many spans share it.
    CHECK(paths.nodes.len < spans.len);
    // Spans without a tree are the same spans.
    MepmlSpans plain = ARRAY_INIT;
    mepml_highlight(&doc, NULL, NULL, NULL, &plain);
    CHECK(plain.len == spans.len);
    mepml_spans_free(&plain);
    mepml_spans_free(&spans);
    mepml_element_paths_free(&paths);
    mepml_document_free(&doc);
    strlist_free(&lines);
}

// `:active` and the other states are the renderer's: an element carries
// one only where the renderer says so.
static void TestStates(void) {
    MepmlSheet *parsed = Parse("box:active { border-color: #111 } box: { color: red } box:active::label { color: #222 }");
    CHECK(parsed->rules.len == 2 && parsed->diagnostics.len == 1);
    CHECK(parsed->rules.items[0].selectors.items[0].spec_attrs == 1);
    mepml_sheet_release(parsed);
    MepmlCascade c;
    One(&c, "box { border-color: #000 } box:active { border-color: #111 }", NULL, 0);
    MepmlElement *box = ela("box", "kind", "fact");
    MepmlComputed s1 = Style(&c, box);
    CHECK(s1.border_color.rgb == 0x000000);
    mepml_element_with(box, SV_LIT(":active"), SV_LIT(""));
    MepmlComputed s2 = Style(&c, box);
    CHECK(s2.border_color.rgb == 0x111111);
    mepml_computed_free(&s1);
    mepml_computed_free(&s2);
    mepml_cascade_free(&c);
    pool_free();
}

// A reader over fixed files: each a path and its lines.
typedef struct FixedFile {
    const char *path;
    const char *const *lines;
    size_t n;
} FixedFile;
static bool read_fixed(void *ctx, StrView path, StrList *lines) {
    const FixedFile *f = (const FixedFile *)ctx;
    if (!f || !sv_eq_cstr(path, f->path)) return false;
    for (size_t i = 0; i < f->n; i++) strlist_push_cstr(lines, f->lines[i]);
    return true;
}

// `//? Style:` lines name the document's sheets, an import's before its own.
static void TestStyleRefs(void) {
    static const char *const main_lines[] = {"//? Style: a.mepss", "//? Import: sub/part.mepml", "//? Style: b.mepss", "", "text"};
    static const char *const part_lines[] = {"//? Style: part.mepss", "", "more"};
    MepmlDocument plain;
    parse_doc(main_lines, COUNT(main_lines), &plain);
    CHECK(plain.styles.len == 2 && eq(&plain.styles.items[0].path, "a.mepss") && plain.styles.items[1].line == 2);
    FixedFile part_file = {"/d/sub/part.mepml", part_lines, COUNT(part_lines)};
    const MepmlReader read = {read_fixed, &part_file};
    StrView v[COUNT(main_lines)];
    for (size_t i = 0; i < COUNT(main_lines); i++) v[i] = sv_from_cstr(main_lines[i]);
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse_with_imports(SV_LIT("/d/main.mepml"), v, COUNT(main_lines), &read, &doc);
    CHECK(doc.styles.len == 3);
    CHECK(eq(&doc.styles.items[0].path, "part.mepss") && eq(&doc.styles.items[0].base, "/d/sub/part.mepml") &&
          doc.styles.items[0].line == 1);
    CHECK(eq(&doc.styles.items[1].path, "a.mepss") && doc.styles.items[1].base.len == 0);
    CHECK(eq(&doc.styles.items[2].path, "b.mepss"));
    Str resolved = STR_INIT;
    mepml_resolve_path(str_view(&doc.styles.items[0].base), str_view(&doc.styles.items[0].path), &resolved);
    CHECK(eq(&resolved, "/d/sub/part.mepss"));
    str_free(&resolved);
    mepml_document_free(&doc);
    mepml_document_free(&plain);
}

static void tree_json(const char *const *lines, size_t n, Str *out) {
    MepmlDocument d;
    parse_doc(lines, n, &d);
    mepml_element_tree_json(&d, out);
    mepml_document_free(&d);
}

// The tree as JSON: containers nest, results follow their block.
static void TestElementTreeJson(void) {
    static const char *const lines[] = {
        "//? Option: n=3",
        "",
        "\\slide(",
        "> T",
        "\\definition(A \"q\",",
        "body *b*",
        ")",
        ")",
        "```{r}",
        "1",
        "```",
        "// result_begin:",
        "// [1] 1",
        "// result_end",
    };
    Str json = STR_INIT;
    tree_json(lines, COUNT(lines), &json);
    CHECK(has(&json, "{\"name\":\"meta\",\"attrs\":{\"key\":\"option\",\"type\":\"int\"}"));
    const size_t slide = find(&json, "{\"name\":\"slide\"");
    const size_t heading = find(&json, "{\"name\":\"heading\"");
    const size_t box = find(&json, "{\"name\":\"box\",\"attrs\":{\"kind\":\"definition\"}");
    const size_t bold = find(&json, "{\"name\":\"bold\"");
    const size_t code = find(&json, "{\"name\":\"code\",\"attrs\":{\"lang\":\"r\"}");
    const size_t results = find(&json, "{\"name\":\"results\",\"attrs\":{\"format\":\"text\"}");
    CHECK(slide != SV_NPOS && heading > slide && box > heading && bold > box && code > bold && results > code);
    CHECK(has(&json, "A \\\"q\\\""));  // escaped
    str_free(&json);
    // Balanced, whatever was left open.
    static const char *const open[] = {"\\slide(", "\\proof(", "x"};
    static const char *const closers[] = {")", ")"};
    const struct {
        const char *const *lines;
        size_t n;
    } docs[] = {{lines, COUNT(lines)}, {open, COUNT(open)}, {closers, COUNT(closers)}};
    for (size_t k = 0; k < COUNT(docs); k++) {
        Str j = STR_INIT;
        tree_json(docs[k].lines, docs[k].n, &j);
        int depth = 0;
        bool in_string = false;
        for (size_t i = 0; i < j.len; ++i) {
            if (in_string) {
                if (j.ptr[i] == '\\') ++i;
                else if (j.ptr[i] == '"') in_string = false;
            } else if (j.ptr[i] == '"') {
                in_string = true;
            } else if (j.ptr[i] == '{' || j.ptr[i] == '[') {
                ++depth;
            } else if (j.ptr[i] == '}' || j.ptr[i] == ']') {
                --depth;
                CHECK(depth >= 0);
            }
        }
        CHECK(depth == 0 && !in_string);
        str_free(&j);
    }
}

static void box_look(const MepmlDocument *doc, const char *kind, MepmlBoxLook *out) {
    MepmlBoxLook l = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
    *out = l;
    mepml_export_box_look(doc, sv_from_cstr(kind), out);
}
static bool box_end_is(const MepmlDocument *doc, const char *kind, const char *want) {
    MepmlBoxLook l;
    box_look(doc, kind, &l);
    const bool ok = eq(&l.end, want);
    mepml_box_look_free(&l);
    return ok;
}
static bool box_label_is(const MepmlDocument *doc, const char *kind, const char *want) {
    MepmlBoxLook l;
    box_look(doc, kind, &l);
    const bool ok = eq(&l.label, want);
    mepml_box_look_free(&l);
    return ok;
}

static void parse_for_export(const char *file, const char *const *lines, size_t n, const MepmlReader *read,
                             const char *const *tags, size_t ntags, MepmlDocument *out) {
    StrView *v = (StrView *)xmalloc((n ? n : 1) * sizeof *v);
    for (size_t i = 0; i < n; i++) v[i] = sv_from_cstr(lines[i]);
    StrView t[8];
    for (size_t i = 0; i < ntags; i++) t[i] = sv_from_cstr(tags[i]);
    mepml_document_init(out);
    mepml_parse_for_export(sv_from_cstr(file), v, n, read, t, ntags, out);
    free(v);
}
static void to_html(const MepmlDocument *doc, Str *out) {
    const MepmlHtmlOptions o = mepml_html_options_default();
    mepml_to_html(doc, &o, out);
}

// A reader of one sheet's text, split at its newlines.
typedef struct SheetFile {
    const char *path;
    const char *text;
} SheetFile;
static bool read_sheet(void *ctx, StrView path, StrList *out) {
    const SheetFile *f = (const SheetFile *)ctx;
    if (!sv_eq_cstr(path, f->path)) return false;
    const StrView sheet = sv_from_cstr(f->text);
    size_t at = 0;
    while (at < sheet.len) {
        const size_t nl = sv_find_char(sheet, '\n', at);
        strlist_push(out, sv_sub(sheet, at, nl == SV_NPOS ? SV_NPOS : nl - at));
        if (nl == SV_NPOS) break;
        at = nl + 1;
    }
    return true;
}
static bool read_none(void *ctx, StrView path, StrList *out) {
    (void)ctx;
    (void)path;
    (void)out;
    return false;
}

// Exports: the document's sheets change an export's built-in look where
// they say something the default sheet does not, and nothing otherwise.
static void TestExports(void) {
    static const char *const lines[] = {
        "//? Style: s.mepss",
        "",
        "> Title",
        "",
        "Some *bold* and `code` and [a link|https://x.y].",
        "",
        "- item",
        "1. one",
        "",
        "\\definition(Group,",
        "A set.",
        ")",
        "\\proof(",
        "Trivial.",
        ")",
    };
    const char *sheet = "heading[level=1] { color: #112233; font-size: 2; }\n"
                        "bold { color: theme(Red, #aa0000); font-style: italic; }\n"
                        "verbatim { color: theme(Green); }\n"  // no fallback: nothing an export can use
                        "link { text-decoration: none; }\n"
                        "list-item::marker { content: \"*\"; }\n"
                        "box[kind=definition] { --accent: #00aa00; }\n"
                        "box[kind=definition]::label { content: \"Def.\"; }\n"
                        "box[kind=proof]::end { content: \"QED\"; }\n"
                        "box:active { border-color: red; }\n"  // a state: the editor's only
                        "bold::markup { color: red; }\n"       // source text: the editor's only
                        "@media editor { italic { color: red; } }\n"
                        "@media html { italic { color: #010203; } }\n"
                        "@media print { italic { color: #040506; } }\n";
    SheetFile sheet_file = {"/d/s.mepss", sheet};
    const MepmlReader read = {read_sheet, &sheet_file};
    // Without sheets of its own a document exports in the built-in look --
    // which, for HTML, is the default sheet written as CSS (headings,
    // markers, cards and tables as the editor draws them), so the page and
    // the editor's view of it agree.
    MepmlDocument plain;
    parse_doc(lines, COUNT(lines), &plain);
    CHECK(plain.sheets.len == 0);
    Str plain_css = STR_INIT;
    mepml_export_sheet_css(&plain, &plain_css);
    CHECK(has(&plain_css, ":root :is(h1:not(.title), h2.slide-title):not(.title-slide > h1) { color: var(--fg); font-size: 1.6em; }"));
    CHECK(has(&plain_css, ":root ul > li::marker { color: #9a6700; content: \"\xE2\x80\xA2 \"; text-decoration-line: none; }"));
    CHECK(has(&plain_css, ":root .mono { color: #1b7f86; }"));
    CHECK(has(&plain_css, ":root table th { background: rgba(11, 92, 173, 0.12); }"));  // the table's hue, as tints
    CHECK(!has(&plain_css, "color-mix") || has(&plain_css, "var(--accent)"));          // literal fades are rgba()
    CHECK(!has(&plain_css, "markup"));  // the editor's own: `::markup`, `@media source`
    MepmlBoxLook builtin;
    box_look(&plain, "definition", &builtin);
    CHECK(eq(&builtin.label, "Definition") && eq(&builtin.color, "#2c7fb8") && eq(&builtin.tint, "#eef5fb") && builtin.end.len == 0);
    mepml_box_look_free(&builtin);
    CHECK(box_end_is(&plain, "proof", "\xE2\x88\x8E"));

    // HTML: the sheet as CSS over the page's own.
    static const char *const html_tags[] = {"html"};
    MepmlDocument html_doc;
    parse_for_export("/d/doc.mepml", lines, COUNT(lines), &read, html_tags, COUNT(html_tags), &html_doc);
    CHECK(html_doc.sheets.len == 1 && html_doc.sheets.items[0]->diagnostics.len == 0);
    Str css = STR_INIT;
    mepml_export_sheet_css(&html_doc, &css);
    CHECK(has(&css, ":root :is(h1:not(.title), h2.slide-title):not(.title-slide > h1) { color: #112233; font-size: 2em; }"));
    CHECK(has(&css, ":root strong { color: #aa0000; font-style: italic; }"));
    // (`theme(Green)` with no fallback: the default sheet's colour stands, nothing of the document's is written.)
    CHECK(!has(&css, "code { color: #2f7d32") && has(&css, ":root :not(pre) > code { color: var(--ins); }"));
    CHECK(rfind(&css, ":root :not(pre) > code {") == find(&css, ":root :not(pre) > code {"));
    CHECK(has(&css, ":root a:not(.cite) { text-decoration-line: none; }"));
    CHECK(has(&css, ":root ul > li::marker { content: \"* \"; }"));
    CHECK(has(&css, ":root .mbox-definition { --accent: #00aa00; --c: #00aa00; }"));
    CHECK(has(&css, ":root .mbox-proof::after { content: \"QED\"; }"));
    CHECK(!has(&css, "active") && !has(&css, "red"));
    CHECK(has(&css, ":root em { color: #010203; }") && !has(&css, "#040506"));
    Str page = STR_INIT;
    to_html(&html_doc, &page);
    CHECK(sv_find(str_view(&page), str_view(&css), 0) != SV_NPOS);
    CHECK(has(&page, "<span class=\"mbox-label\">Def.</span>"));
    CHECK(!has(&page, "mep-style"));  // CSS does it

    // What the other exports draw a box with.
    MepmlBoxLook def;
    box_look(&html_doc, "definition", &def);
    CHECK(eq(&def.label, "Def.") && eq(&def.color, "#00aa00"));
    CHECK(!eq(&def.tint, "#eef5fb") && !eq(&def.tint, "#ffffff") && def.tint.len == 7);  // the accent, faded onto paper
    mepml_box_look_free(&def);
    CHECK(box_end_is(&html_doc, "proof", "QED"));
    MepmlBoxLook thm;
    box_look(&html_doc, "theorem", &thm);
    CHECK(eq(&thm.label, "Theorem") && eq(&thm.color, "#6a51a3") && eq(&thm.tint, "#f4f1fa"));  // untouched: the built-in one
    mepml_box_look_free(&thm);

    // LaTeX reads the markup: the changes are on the runs themselves.
    static const char *const tex_tags[] = {"pdf", "tex", "latex"};
    MepmlDocument tex_doc;
    parse_for_export("/d/doc.mepml", lines, COUNT(lines), &read, tex_tags, COUNT(tex_tags), &tex_doc);
    Str tex_html = STR_INIT;
    to_html(&tex_doc, &tex_html);
    CHECK(has(&tex_html, "<h1 id=\"title\"><span class=\"mep-style\" data-color=\"112233\">Title</span></h1>"));
    CHECK(has(&tex_html, "<strong><span class=\"mep-style\" data-color=\"aa0000\" data-italic=\"1\">bold</span></strong>"));
    CHECK(has(&tex_html, "<code>code</code>"));
    CHECK(has(&tex_html, "data-kind=\"definition\" data-color=\"00aa00\""));
    CHECK(has(&tex_html, "data-end=\"QED\""));
    // The same document with no sheet to read: exactly the plain export.
    const MepmlReader none = {read_none, NULL};
    MepmlDocument bare;
    parse_for_export("/d/doc.mepml", lines, COUNT(lines), &none, tex_tags, COUNT(tex_tags), &bare);
    CHECK(bare.sheets.len == 0);
    Str bare_html = STR_INIT, bare_html2 = STR_INIT;
    to_html(&bare, &bare_html);
    to_html(&bare, &bare_html2);
    CHECK(!has(&bare_html, "mep-style") && !has(&bare_html2, "data-color"));

    str_free(&bare_html);
    str_free(&bare_html2);
    mepml_document_free(&bare);
    str_free(&tex_html);
    mepml_document_free(&tex_doc);
    str_free(&page);
    str_free(&css);
    mepml_document_free(&html_doc);
    str_free(&plain_css);
    mepml_document_free(&plain);
}

// A page of the presentation view is a piece of its document: inside its
// slide, and the title page's lines the header's.
static void TestPresentationContext(void) {
    MepmlHighlightContext slide;
    mepml_element_make_attr(&slide.container, SV_LIT("slide"), SV_LIT("number"), SV_LIT("3"));
    slide.title_page = false;
    static const char *const page_lines[] = {"> A title", "", "Some *bold* text."};
    MepmlDocument page;
    parse_doc(page_lines, COUNT(page_lines), &page);
    MepmlElementPaths paths;
    mepml_element_paths_init(&paths);
    MepmlInts nodes = ARRAY_INIT;
    MepmlSpans spans = ARRAY_INIT;
    mepml_highlight(&page, &paths, &nodes, &slide, &spans);
    mepml_spans_free(&spans);
    CHECK(path_is(&paths, nodes.items[0], "document[type=document] > slide[number=3] > heading[level=1]"));
    CHECK(path_is(&paths, nodes.items[1], "document[type=document] > slide[number=3] > paragraph"));
    // So `slide heading` selects there, and only under `present` if it says so.
    static const char *const present[] = {"present", "slides", "screen"};
    MepmlCascade c;
    One(&c, "slide heading { color: #010203 } @media present { slide bold { color: #040506 } }", present, 3);
    MepmlComputedList st = ARRAY_INIT;
    mepml_cascade_compute_all(&c, &paths, &st);
    CHECK(st.items[(size_t)nodes.items[0]].color.rgb == 0x010203);
    bool bold_seen = false;
    for (size_t n = 0; n < paths.nodes.len; ++n)
        if (eq(&paths.nodes.items[n].element.name, "bold") && paths.nodes.items[n].element.part.len == 0) {
            bold_seen = true;
            CHECK(st.items[n].color.rgb == 0x040506);
        }
    CHECK(bold_seen);

    // The title page, as mepml_presentation_pages writes it.
    MepmlHighlightContext title;
    mepml_element_make_attr(&title.container, SV_LIT("slide"), SV_LIT("number"), SV_LIT("0"));
    mepml_element_with(&title.container, SV_LIT("title"), SV_LIT(""));
    title.title_page = true;
    static const char *const tp_lines[] = {"> The Title", "", ">A subtitle<", "", "An Author  ", "~2026~"};
    MepmlDocument tp;
    parse_doc(tp_lines, COUNT(tp_lines), &tp);
    MepmlElementPaths tpaths;
    mepml_element_paths_init(&tpaths);
    MepmlInts tnodes = ARRAY_INIT;
    MepmlSpans tspans = ARRAY_INIT;
    mepml_highlight(&tp, &tpaths, &tnodes, &title, &tspans);
    mepml_spans_free(&tspans);
    CHECK(path_is(&tpaths, tnodes.items[0], "document[type=document] > slide[number=0][title] > meta[key=title]"));
    CHECK(path_is(&tpaths, tnodes.items[1], "document[type=document] > slide[number=0][title] > meta[key=subtitle]"));
    CHECK(path_is(&tpaths, tnodes.items[2], "document[type=document] > slide[number=0][title] > meta[key=author]"));
    // The default sheet keeps the title page as it always was while
    // presenting: the title at a heading's size, the subtitle plain.
    MepmlCascade d;
    mepml_cascade_init(&d);
    add_sheet(&d, mepml_style_default_sheet());
    set_media(&d, present, 3);
    MepmlComputedList ts = ARRAY_INIT;
    mepml_cascade_compute_all(&d, &tpaths, &ts);
    const MepmlComputed *t = &ts.items[(size_t)tnodes.items[0]], *sub = &ts.items[(size_t)tnodes.items[1]];
    CHECK(t->font_size > 1.59f && t->font_size < 1.61f && !t->bold && eq(&t->color.group, "Purple"));
    CHECK(sub->font_size == 1.0f && !sub->italic && !sub->has_color);
    // And a slide has no paper of its own there (it has, as a card, in the editor).
    MepmlComputed s1 = Style(&d, el("document"), &title.container);
    CHECK(s1.background.kind == MEPML_COLOR_NONE);
    static const char *const editor[] = {"editor", "screen"};
    set_media(&d, editor, 2);
    MepmlComputed s2 = Style(&d, el("document"), &slide.container);
    CHECK(s2.background.kind != MEPML_COLOR_NONE);

    mepml_computed_free(&s1);
    mepml_computed_free(&s2);
    mepml_computed_list_free(&ts);
    mepml_cascade_free(&d);
    free(tnodes.items);
    mepml_element_paths_free(&tpaths);
    mepml_document_free(&tp);
    mepml_element_free(&title.container);
    mepml_computed_list_free(&st);
    mepml_cascade_free(&c);
    free(nodes.items);
    mepml_element_paths_free(&paths);
    mepml_document_free(&page);
    mepml_element_free(&slide.container);
    pool_free();
}

static bool name_known(const char *const *names, size_t n, StrView name) {
    for (size_t i = 0; i < n; i++)
        if (sv_eq_cstr(name, names[i])) return true;
    return false;
}
// "| `name` |" in `md`.
static bool row_of(const Str *md, const char *name) {
    Str needle = STR_INIT;
    str_appendf(&needle, "| `%s` |", name);
    const bool ok = sv_find(str_view(md), str_view(&needle), 0) != SV_NPOS;
    str_free(&needle);
    return ok;
}

// The specification and the code name the same things (docs/mepml-spec):
// every property, every element, and the default sheet's own selectors.
static void TestSpecification(void) {
    Str style_md = STR_INIT, structure_md = STR_INIT;
    ReadAll(MEPML_SPEC_DIR "/style.md", &style_md);
    ReadAll(MEPML_SPEC_DIR "/structure.md", &structure_md);
    size_t nprops = 0;
    const MepmlPropertyInfo *props = mepml_style_properties(&nprops);
    for (size_t i = 0; i < nprops; i++) {
        if (!row_of(&style_md, props[i].name)) fprintf(stderr, "style.md lacks property %s\n", props[i].name);
        CHECK(row_of(&style_md, props[i].name));
    }
    size_t nnames = 0;
    const char *const *names = mepml_element_names(&nnames);
    for (size_t i = 0; i < nnames; i++) {
        if (!row_of(&structure_md, names[i])) fprintf(stderr, "structure.md lacks element %s\n", names[i]);
        CHECK(row_of(&structure_md, names[i]));
    }
    // Every element row of structure.md's two tables is an element the code knows.
    const size_t blocks = find(&structure_md, "## 1. Block elements"), parts = find(&structure_md, "## 3. Parts");
    CHECK(blocks != SV_NPOS && parts != SV_NPOS);
    const StrView md = str_view(&structure_md);
    for (size_t at = sv_find(md, SV_LIT("\n| `"), blocks); at != SV_NPOS && at < parts; at = sv_find(md, SV_LIT("\n| `"), at + 1)) {
        const size_t end = sv_find_char(md, '`', at + 4);
        const StrView name = sv_sub(md, at + 4, end == SV_NPOS ? SV_NPOS : end - at - 4);
        if (!name_known(names, nnames, name)) fprintf(stderr, "structure.md names unknown element %.*s\n", (int)name.len, name.ptr);
        CHECK(name_known(names, nnames, name));
    }
    // What a real document's tree holds, and what the default sheet selects.
    StrList lines = STRLIST_INIT;
    {
        Str text = STR_INIT;
        ReadAll(MEPML_REFERENCE_FILE, &text);
        split_lines(str_view(&text), &lines);
        str_free(&text);
    }
    MepmlDocument doc;
    parse_doc_list(&lines, &doc);
    MepmlElementPaths paths;
    mepml_element_paths_init(&paths);
    MepmlSpans spans = ARRAY_INIT;
    mepml_highlight(&doc, &paths, NULL, NULL, &spans);
    for (size_t n = 0; n < paths.nodes.len; n++) CHECK(name_known(names, nnames, str_view(&paths.nodes.items[n].element.name)));
    const MepmlSheet *def = mepml_style_default_sheet();
    for (size_t r = 0; r < def->rules.len; r++) {
        const MepmlRule *rule = &def->rules.items[r];
        for (size_t s = 0; s < rule->selectors.len; s++) {
            const MepmlSelector *sel = &rule->selectors.items[s];
            for (size_t k = 0; k < sel->compounds.len; k++) {
                const MepmlCompound *c = &sel->compounds.items[k];
                if (c->name.len && !name_known(names, nnames, str_view(&c->name)))
                    fprintf(stderr, "default.mepss selects unknown element %s\n", str_cstr(&c->name));
                CHECK(c->name.len == 0 || name_known(names, nnames, str_view(&c->name)));
            }
        }
    }
    mepml_spans_free(&spans);
    mepml_element_paths_free(&paths);
    mepml_document_free(&doc);
    strlist_free(&lines);
    str_free(&style_md);
    str_free(&structure_md);
}

static bool str_fn_is(void (*fn)(StrView, Str *), const char *arg, const char *want) {
    Str out = STR_INIT;
    fn(sv_from_cstr(arg), &out);
    const bool ok = eq(&out, want);
    str_free(&out);
    return ok;
}

// Kinds, names and sheets of the document's own: `\boxed(kind, ...)`,
// `\class(name, ...)` with the `.name` selector, `\raw(style, ...)`.
static void TestDocumentsOwn(void) {
    static const char *const lines[] = {
        "\\raw(style,",                                          // 0
        "box[kind=axiom]::label { content: \"Ax.\"; }",          // 1
        ".term { color: #010203; }",                             // 2
        "paragraph .warn, heading.warn { font-weight: bold; }",  // 3
        ")",                                                     // 4
        "",
        "A \\class(term, group) and *a \\class(warn, flag)*.",  // 6
        "",
        "\\boxed(axiom, Choice,",  // 8
        "Text.",                   // 9
        ")",                       // 10
        "\\boxed(key-result, Up 12%.)",  // 11
        "\\boxed(not a kind, x)",        // 12: a paragraph
    };
    MepmlDocument doc;
    parse_doc(lines, COUNT(lines), &doc);
    int box_begin = 0, box_end = 0, raw = 0;
    for (size_t i = 0; i < doc.blocks.len; i++) {
        const MepmlBlockKind k = doc.blocks.items[i].kind;
        if (k == MEPML_BLOCK_BOX_BEGIN) ++box_begin;
        if (k == MEPML_BLOCK_BOX_END) ++box_end;
        if (k == MEPML_BLOCK_RAW) ++raw;
    }
    CHECK(box_begin == 2 && box_end == 1 && raw == 1);
    const MepmlBlock *axiom = NULL, *key = NULL;
    for (size_t i = 0; i < doc.blocks.len; i++) {
        const MepmlBlock *b = &doc.blocks.items[i];
        if (b->kind == MEPML_BLOCK_BOX_BEGIN && eq(&b->keyword, "axiom")) axiom = b;
        if (b->kind == MEPML_BLOCK_BOX_BEGIN && eq(&b->keyword, "key-result")) key = b;
    }
    CHECK(axiom && eq(&axiom->caption, "Choice") && !axiom->box_closed);
    Str key_text = STR_INIT;
    if (key) mepml_inline_plain_text(&key->inlines, &key_text);
    CHECK(key && key->box_closed && key->caption.len == 0 && eq(&key_text, "Up 12%."));
    str_free(&key_text);
    CHECK(str_fn_is(mepml_box_label, "axiom", "Axiom") && str_fn_is(mepml_box_label, "key-result", "Key result") &&
          str_fn_is(mepml_box_label, "proof", "Proof"));
    CHECK(str_fn_is(mepml_box_opener_text, "axiom", "\\boxed(axiom, ") && str_fn_is(mepml_box_opener_text, "lemma", "\\lemma("));
    CHECK(mepml_is_box_kind_name(SV_LIT("key-result")) && !mepml_is_box_kind_name(SV_LIT("2x")) &&
          !mepml_is_box_kind_name(SV_LIT("a b")) && !mepml_is_box_kind_name(SV_LIT("")));

    // The sheet in the document, and what it selects.
    StrList sheets = STRLIST_INIT;
    mepml_inline_style_sheets(&doc, &sheets);
    CHECK(sheets.len == 1);
    MepmlSheet *sheet = mepml_style_parse(str_view(&sheets.items[0]), SV_LIT(""));
    CHECK(sheet->diagnostics.len == 0 && sheet->rules.len == 3);
    CHECK(sheet->rules.items[1].selectors.items[0].compounds.items[0].name.len == 0 &&
          eq(&sheet->rules.items[1].selectors.items[0].compounds.items[0].attrs.items[0].name, "class"));
    MepmlCascade c;
    mepml_cascade_init(&c);
    add_sheet(&c, mepml_style_default_sheet());
    add_sheet(&c, sheet);
    static const char *const media[] = {"editor", "screen"};
    set_media(&c, media, 2);
    MepmlElementPaths paths;
    mepml_element_paths_init(&paths);
    MepmlSpans spans = ARRAY_INIT;
    mepml_highlight(&doc, &paths, NULL, NULL, &spans);
    MepmlComputedList st = ARRAY_INIT;
    mepml_cascade_compute_all(&c, &paths, &st);
    int term = -1, warn = -1, label = -1;
    for (size_t n = 0; n < paths.nodes.len; ++n)
        if (term < 0 && path_is(&paths, (int)n, "document[type=document] > paragraph > span[class=term]")) term = (int)n;
    for (size_t n = 0; n < paths.nodes.len; ++n)
        if (warn < 0 && path_is(&paths, (int)n, "document[type=document] > paragraph > bold > span[class=warn]")) warn = (int)n;
    for (size_t n = 0; n < paths.nodes.len; ++n)
        if (label < 0 && path_is(&paths, (int)n, "document[type=document] > box[kind=axiom]::label")) label = (int)n;
    CHECK(term >= 0 && warn >= 0 && label >= 0);
    CHECK(st.items[(size_t)term].color.rgb == 0x010203 && !st.items[(size_t)term].bold);
    CHECK(st.items[(size_t)warn].bold);
    CHECK(eq(&st.items[(size_t)label].content, "Ax."));
    // The opener is all of `\boxed(axiom, `: the title starts after it.
    bool opener = false;
    for (size_t i = 0; i < spans.len; i++) {
        const MepmlSpan *sp = &spans.items[i];
        if (sp->line == 8 && sp->col_start == 0 && sp->markup) {
            opener = true;
            CHECK(sp->col_end == 14 && eq(&sp->replace, "Axiom: "));
        }
    }
    CHECK(opener);
    CHECK(parse_rules_empty(". { color: red }"));

    // Exports: the kind's own label and class, the sheet's rules, no \raw.
    const MepmlReader none = {read_none, NULL};
    static const char *const html_tags[] = {"html"};
    MepmlDocument html;
    parse_for_export("/d/x.mepml", lines, COUNT(lines), &none, html_tags, COUNT(html_tags), &html);
    CHECK(html.sheets.len == 1);
    Str page = STR_INIT;
    to_html(&html, &page);
    CHECK(has(&page, "<div class=\"mbox mbox-axiom\" data-kind=\"axiom\">"));
    CHECK(has(&page, "<span class=\"mbox-label\">Ax.</span>"));
    CHECK(has(&page, "<span class=\"mbox-label\">Key result</span>"));
    CHECK(has(&page, "<span class=\"mep-term\">group</span>"));
    CHECK(has(&page, ":root .mep-term { color: #010203; }"));
    CHECK(has(&page, ":root p .mep-warn { font-weight: bold; }"));
    CHECK(!has(&page, "content: \"Ax.\""));  // (a label is text on the page, not CSS)
    CHECK(!has(&page, "box[kind"));          // the \raw(style, ...) itself is in no export
    CHECK(box_label_is(&html, "axiom", "Ax.") && box_label_is(&html, "key-result", "Key result"));

    str_free(&page);
    mepml_document_free(&html);
    mepml_computed_list_free(&st);
    mepml_spans_free(&spans);
    mepml_element_paths_free(&paths);
    mepml_cascade_free(&c);
    mepml_sheet_release(sheet);
    strlist_free(&sheets);
    mepml_document_free(&doc);
}

// Random edits of a real sheet: the parser and the cascade must not crash,
// hang or read out of bounds (run under the sanitize build).
static void TestFuzz(void) {
    const StrView base = sv_from_cstr(mepml_style_default_sheet_text());
    Mt19937 rng;
    mt19937_seed(&rng, 20261002u);
    static const char alphabet[] = "{}[]():;,\"'*>@/\\ \n-_=#%abv0123456789";
    const size_t alphabet_len = sizeof alphabet - 1;
    const MepmlElement *doc = el("document"), *box = ela("box", "kind", "definition"), *bold = el("bold");
    const MepmlElement *label = part(box, "label"), *para = el("paragraph"), *markup = part(bold, "markup");
    static const char *const media[] = {"editor", "source"};
    for (int round = 0; round < 3000; ++round) {
        Str text = str_from(sv_sub(base, 0, (size_t)mt19937_next(&rng) % (base.len + 1)));
        if (round % 3 == 0) str_set(&text, base);
        const int edits = 1 + (int)(mt19937_next(&rng) % 8);
        for (int e = 0; e < edits && text.len != 0; ++e) {
            const size_t at = (size_t)mt19937_next(&rng) % text.len;
            switch (mt19937_next(&rng) % 3) {
                case 0: str_erase(&text, at, 1 + (size_t)(mt19937_next(&rng) % 5)); break;
                case 1: {
                    const char ch = alphabet[(size_t)mt19937_next(&rng) % alphabet_len];
                    str_insert(&text, at, sv_make(&ch, 1));
                    break;
                }
                default: text.ptr[at] = alphabet[(size_t)mt19937_next(&rng) % alphabet_len]; break;
            }
        }
        MepmlCascade c;
        One(&c, str_cstr(&text), media, 2);
        MepmlComputed a = Style(&c, doc, box, label);
        MepmlComputed b = Style(&c, doc, box, para, bold, markup);
        mepml_computed_free(&a);
        mepml_computed_free(&b);
        mepml_cascade_free(&c);
        str_free(&text);
    }
    pool_free();
}

int main(void) {
    TestParsing();
    TestErrorsNeverStopASheet();
    TestSelectors();
    TestCascadeOrder();
    TestInheritance();
    TestMedia();
    TestValues();
    TestCustomProperties();
    TestPresentationalMarkup();
    TestComputeAll();
    TestDefaultSheet();
    TestStates();
    TestStyleRefs();
    TestElementPaths();
    TestElementTreeJson();
    TestReferenceFile();
    TestExports();
    TestPresentationContext();
    TestDocumentsOwn();
    TestSpecification();
    TestFuzz();
    printf("mepml_style_test: all checks passed\n");
    return 0;
}
