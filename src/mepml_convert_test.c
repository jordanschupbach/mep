// Windowless test for mepml's converters (mepml_export.c,
// mepml_import.c): the repo's test.mepml is exported to every format and
// imported back, and the result must have the same structure -- the same
// headings, paragraphs (as plain text), code, tables, lists, figures and
// maths -- with each format keeping what it is able to keep. Plus property
// tests of the escaping every importer relies on.
// CHECK(), never assert(): the Release build strips assert() entirely.
#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "base/fs.h"
#include "base/mt19937.h"
#include "base/str.h"
#include "math_markup.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_export.h"
#include "mepml_import.h"
#include "mepml_import_text.h"
#include "mepml_slides.h"
#include "zip_archive.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// --- Small string helpers ----------------------------------------------------

static bool has(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS; }
static size_t find(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0); }
static bool starts(const Str *s, const char *prefix) { return sv_starts_with(str_view(s), sv_from_cstr(prefix)); }
static bool eq(const Str *s, const char *t) { return sv_eq_cstr(str_view(s), t); }

// Lines as std::getline reads them: split at '\n', no empty last line for
// a trailing newline.
static void split_into(StrView s, StrList *out) {
    size_t i = 0;
    while (i < s.len) {
        size_t nl = sv_find_char(s, '\n', i);
        if (nl == SV_NPOS) nl = s.len;
        strlist_push(out, sv_sub(s, i, nl - i));
        i = nl + 1;
    }
}

static bool read_lines(const char *path, StrList *out) {
    Str text = STR_INIT;
    const bool ok = fs_read_file(path, &text);
    if (ok) split_into(str_view(&text), out);
    str_free(&text);
    return ok;
}

// The whole file, "" when it cannot be read.
static void read_all(const char *path, Str *out) {
    str_clear(out);
    if (!fs_read_file(path, out)) str_clear(out);
}

static StrView *views_of(const StrList *l) {
    StrView *v = malloc((l->len ? l->len : 1) * sizeof *v);
    for (size_t i = 0; i < l->len; i++) v[i] = str_view(&l->items[i]);
    return v;
}

static void parse_list(const StrList *lines, MepmlDocument *out) {
    StrView *v = views_of(lines);
    mepml_document_init(out);
    mepml_parse(v, lines->len, false, out);
    free(v);
}
static void parse_lits(const char *const *lines, size_t n, MepmlDocument *out) {
    StrList l = STRLIST_INIT;
    for (size_t i = 0; i < n; i++) strlist_push_cstr(&l, lines[i]);
    parse_list(&l, out);
    strlist_free(&l);
}
#define PARSE(arr, out) parse_lits((arr), COUNT(arr), (out))
static void parse_text(StrView text, MepmlDocument *out) {
    StrList l = STRLIST_INIT;
    split_into(text, &l);
    parse_list(&l, out);
    strlist_free(&l);
}

static bool reader_lines(void *ctx, StrView path, StrList *lines) {
    (void)ctx;
    Str p = str_from(path);
    const bool ok = read_lines(str_cstr(&p), lines);
    str_free(&p);
    return ok;
}
static bool reader_none(void *ctx, StrView path, StrList *lines) {
    (void)ctx;
    (void)path;
    (void)lines;
    return false;
}

static Str squash(StrView s) {
    Str o = STR_INIT;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        const bool sp = c == ' ' || c == '\t' || c == '\n' || c == '\r';
        if (sp && (o.len == 0 || o.ptr[o.len - 1] == ' ')) continue;
        str_push(&o, sp ? ' ' : c);
    }
    while (o.len && o.ptr[o.len - 1] == ' ') str_truncate(&o, o.len - 1);
    return o;
}

static Str plain(const MepmlInlines *ins) {
    Str t = STR_INIT;
    mepml_inline_plain_text(ins, &t);
    Str o = squash(str_view(&t));
    str_free(&t);
    return o;
}
static void append_plain(Str *s, const MepmlInlines *ins) {
    Str p = plain(ins);
    str_append(s, str_view(&p));
    str_free(&p);
}

// How much of the document a format is expected to carry back.
typedef struct Keeps {
    bool code_options;   // ```{lang, Name=value} (not just ```lang)
    bool captions;       // table/figure captions
    bool code_captions;  // a caption on a code block that has not been run
    bool list_kinds;     // bullets vs numbers per item
    bool boxes;          // \definition(...) boxes (else a heading paragraph)
    // A result's pictures in their place among its text. HTML and the
    // office formats set a block's plots in one figure after the text, so
    // there the two are compared as separate lists, each still in order.
    bool result_order;
} Keeps;
static Keeps keeps_default(void) {
    Keeps k = {false, true, false, true, true, true};
    return k;
}

static void sig_pop(StrList *sig) {
    str_free(&sig->items[sig->len - 1]);
    sig->len--;
}
static void sig_push(StrList *sig, Str *s) {  // takes *s
    strlist_push(sig, str_view(s));
    str_free(s);
}

// One line per block that matters, in order.
static void signature(const MepmlDocument *doc, const Keeps *k, StrList *sig) {
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        Str s = STR_INIT;
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH:
                str_append_cstr(&s, "P ");
                append_plain(&s, &b->inlines);
                break;
            case MEPML_BLOCK_HEADING:
                str_appendf(&s, "H%d ", b->level);
                append_plain(&s, &b->inlines);
                break;
            case MEPML_BLOCK_MATH_BLOCK: {
                str_append_cstr(&s, "M ");
                Str q = squash(str_view(&b->code));
                str_append(&s, str_view(&q));
                str_free(&q);
                break;
            }
            case MEPML_BLOCK_CODE: {
                // A block the exports leave out entirely has nothing to come back.
                bool shown_code = true, shown_results = true;
                mepml_code_exports(doc, b, &shown_code, &shown_results, SV_LIT("both"));
                if (!shown_code && (!shown_results || b->result_line_start < 0)) continue;
                StrView code = str_view(&b->code);
                while (code.len && code.ptr[code.len - 1] == '\n') code.len--;
                str_append_cstr(&s, "K ");
                str_append(&s, str_view(&b->lang));
                if (k->code_options)
                    for (size_t i = 0; i < b->options.len; i++) {
                        str_push(&s, ' ');
                        str_append(&s, str_view(&b->options.items[i].name));
                        str_push(&s, '=');
                        str_append(&s, str_view(&b->options.items[i].value.s));
                    }
                str_push(&s, '\n');
                str_append(&s, code);
                // Markdown results are the blocks after this one, compared
                // as themselves; the exports keep them as those blocks.
                if (!eq(&b->result_format, "markdown")) {
                    Str pictures = STR_INIT;
                    for (size_t i = 0; i < b->result_lines.len; i++) {
                        const Str *r = &b->result_lines.items[i];
                        Str img = STR_INIT;
                        if (!k->result_order && b->result_format.len == 0 &&
                            mepml_result_image_path(str_view(r), &img, NULL)) {
                            str_append_cstr(&pictures, "\n> ");
                            str_append(&pictures, str_view(r));
                        } else {
                            str_append_cstr(&s, "\n> ");
                            str_append(&s, str_view(r));
                        }
                        str_free(&img);
                    }
                    str_append(&s, str_view(&pictures));
                    str_free(&pictures);
                }
                if (k->code_captions) {
                    str_append_cstr(&s, "\ncaption ");
                    append_plain(&s, &b->caption_inlines);
                }
                break;
            }
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_HTML: {
                str_append_cstr(&s, b->kind == MEPML_BLOCK_SVG ? "S " : "X ");
                Str q = squash(str_view(&b->code));
                str_append(&s, str_view(&q));
                str_free(&q);
                break;
            }
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
                str_append_cstr(&s, b->kind == MEPML_BLOCK_VIDEO ? "V" : "I");
                if (k->captions) {
                    str_append_cstr(&s, " caption=");
                    append_plain(&s, &b->caption_inlines);
                }
                break;
            case MEPML_BLOCK_TABLE:
                str_appendf(&s, "T%d", b->header_rows);
                for (size_t r = 0; r < b->rows.len; r++) {
                    str_push(&s, '\n');
                    for (size_t c = 0; c < b->rows.items[r].len; c++) {
                        str_push(&s, '|');
                        append_plain(&s, &b->rows.items[r].items[c].content);
                    }
                }
                if (k->captions) {
                    str_append_cstr(&s, "\ncaption ");
                    append_plain(&s, &b->caption_inlines);
                }
                break;
            case MEPML_BLOCK_LIST: {
                // Bullets then numbers are one mepml list but two HTML ones:
                // adjacent lists count as one.
                const bool merge = sig->len > 0 && starts(&sig->items[sig->len - 1], "L\n");
                if (merge) {
                    str_append(&s, str_view(&sig->items[sig->len - 1]));
                    sig_pop(sig);
                } else {
                    str_append_cstr(&s, "L");
                }
                for (size_t i = 0; i < b->items.len; i++) {
                    const MepmlListItem *it = &b->items.items[i];
                    str_push(&s, '\n');
                    for (int j = 0; j < it->indent; j++) str_push(&s, ' ');
                    str_append_cstr(&s, k->list_kinds ? (it->ordered ? "1. " : "- ") : "* ");
                    str_append_cstr(&s, it->checkbox < 0 ? "" : it->checkbox ? "[x] " : "[ ] ");
                    append_plain(&s, &it->content);
                }
                break;
            }
            case MEPML_BLOCK_RULE: str_append_cstr(&s, "R"); break;
            case MEPML_BLOCK_TABLE_OF_CONTENTS: str_append_cstr(&s, "TOC"); break;
            case MEPML_BLOCK_BIBLIOGRAPHY: str_append_cstr(&s, "BIB"); break;
            // A box opened by its heading and closed by `)` the same in any
            // form (its text on its opening line or the next); the formats
            // without boxes keep the heading as a paragraph.
            case MEPML_BLOCK_BOX_BEGIN: {
                Str h = STR_INIT;
                if (k->boxes) {
                    str_append_cstr(&h, "B ");
                    str_append(&h, str_view(&b->keyword));
                    str_push(&h, ' ');
                    append_plain(&h, &b->caption_inlines);
                } else {
                    Str heading = STR_INIT;
                    mepml_box_heading(b, &heading);
                    Str q = squash(str_view(&heading));
                    str_append_cstr(&h, "P ");
                    str_append(&h, str_view(&q));
                    str_free(&q);
                    str_free(&heading);
                }
                sig_push(sig, &h);
                if (b->inlines.len) {
                    Str p = STR_INIT;
                    str_append_cstr(&p, "P ");
                    append_plain(&p, &b->inlines);
                    sig_push(sig, &p);
                }
                if (b->box_closed && k->boxes) strlist_push_cstr(sig, "E");
                continue;
            }
            case MEPML_BLOCK_BOX_END:
                if (!k->boxes) continue;
                str_append_cstr(&s, "E");
                break;
            // (Layout: most formats have none, and write the content in order.)
            case MEPML_BLOCK_LAYOUT_BEGIN:
            case MEPML_BLOCK_LAYOUT_END: continue;
            case MEPML_BLOCK_ABSTRACT: {
                str_append_cstr(&s, "A");
                MepmlInlinesList paras = {NULL, 0, 0};
                mepml_abstract_paragraphs(b, &paras);
                for (size_t i = 0; i < paras.len; i++) {
                    str_push(&s, '\n');
                    append_plain(&s, &paras.items[i]);
                }
                mepml_inlines_list_free(&paras);
                break;
            }
            case MEPML_BLOCK_CALLOUT:  // (a comment with a keyword: in no export)
            case MEPML_BLOCK_COMMENT:
            case MEPML_BLOCK_META:
            case MEPML_BLOCK_IMPORT:
            case MEPML_BLOCK_CITATION:
            // The document formats keep a slide's content, not the slide.
            case MEPML_BLOCK_SLIDE_BEGIN:
            case MEPML_BLOCK_SLIDE_END:
            // An export's own markup, which no import reads back as \raw.
            case MEPML_BLOCK_RAW:
            case MEPML_BLOCK_DEFINE: continue;  // exports expand the calls
            case MEPML_BLOCK_COMMAND:
                str_append_cstr(&s, "X ");
                str_append(&s, str_view(&b->text));
                break;
        }
        sig_push(sig, &s);
    }
}

// First difference, printed, so a failure says what was lost.
static bool same(const StrList *want, const StrList *got, const char *what) {
    const size_t n = want->len > got->len ? want->len : got->len;
    for (size_t i = 0; i < n; ++i) {
        const char *w = i < want->len ? str_cstr(&want->items[i]) : "<none>";
        const char *g = i < got->len ? str_cstr(&got->items[i]) : "<none>";
        if (strcmp(w, g) != 0) {
            fprintf(stderr, "%s: block %zu differs\n  want: %s\n  got:  %s\n", what, i, w, g);
            return false;
        }
    }
    return true;
}

static int count_kind_ins(const MepmlInlines *ins, MepmlInlineKind k) {
    int n = 0;
    for (size_t i = 0; i < ins->len; i++) n += (ins->items[i].kind == k) + count_kind_ins(&ins->items[i].children, k);
    return n;
}
static int count_kind(const MepmlDocument *doc, MepmlInlineKind k) {
    int n = 0;
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->kind == MEPML_BLOCK_CALLOUT) continue;  // (a comment: no export carries it)
        n += count_kind_ins(&b->inlines, k) + count_kind_ins(&b->caption_inlines, k);
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++) n += count_kind_ins(&b->rows.items[r].items[c].content, k);
        for (size_t i = 0; i < b->items.len; i++) n += count_kind_ins(&b->items.items[i].content, k);
    }
    return n;
}

static Str g_temp_dir = STR_INIT;
// A path in this run's own temporary directory (made on first use).
static Str temp(const char *name) {
    if (g_temp_dir.len == 0) {
        Str base = STR_INIT;
        fs_temp_dir(&base);
        unsigned int r = 0;
        os_random_bytes(&r, sizeof r);
        Str leaf = str_printf("mep-mepml-convert-%u", r);
        g_temp_dir = path_join(str_view(&base), str_view(&leaf));
        fs_mkdir_p(str_cstr(&g_temp_dir));
        str_free(&leaf);
        str_free(&base);
    }
    return path_join(str_view(&g_temp_dir), sv_from_cstr(name));
}

// The tags an export of `doc` to the format named `ext` carries.
typedef struct Tags {
    StrView v[5];
    size_t n;
} Tags;
static Tags export_tags(MepmlConvertFormat f, const MepmlDocument *doc) {
    const MepmlExportTags t = mepml_convert_export_tags(f, mepml_is_presentation(doc), false);
    Tags out;
    out.n = t.count;
    for (size_t i = 0; i < t.count; i++) out.v[i] = sv_from_cstr(t.items[i]);
    return out;
}

static bool export_file(const MepmlDocument *doc, const char *path, const char *base_dir, Str *err) {
    return mepml_export_file(doc, sv_from_cstr(path), sv_from_cstr(base_dir), err, true, SV_LIT(""));
}
// ImportFile: *mepml starts empty, as the test's strings do.
static bool import_file(const char *in, const char *out, Str *mepml, Str *err) {
    return mepml_import_file(in, sv_from_cstr(out), mepml, err);
}

// test.mepml -> FORMAT -> mepml, through the files a user would get.
static void round_trip(const MepmlDocument *doc, const char *base_dir, const char *ext, Str *text_out, MepmlDocument *back) {
    Str n1 = str_printf("rt.%s", ext), n2 = str_printf("rt_%s.mepml", ext);
    Str out = temp(str_cstr(&n1)), bk = temp(str_cstr(&n2));
    Str err = STR_INIT;
    CHECK(export_file(doc, str_cstr(&out), base_dir, &err));
    Str mepml = STR_INIT;
    CHECK(import_file(str_cstr(&out), str_cstr(&bk), &mepml, &err));
    CHECK(mepml.len != 0);
    if (text_out) str_set(text_out, str_view(&mepml));
    parse_text(str_view(&mepml), back);
    str_free(&mepml);
    str_free(&err);
    str_free(&out);
    str_free(&bk);
    str_free(&n1);
    str_free(&n2);
}

static void test_escaping(void) {
    // Random prose made of the characters mepml gives meaning to: escaped,
    // it must parse back to exactly itself as plain text.
    Mt19937 rng;
    mt19937_seed(&rng, 1234);
    const char *alphabet = "ab *~_^<>|=-+!,.\\`{}[]()$@/#:";
    const size_t alen = strlen(alphabet);
    for (int round = 0; round < 20000; ++round) {
        Str t = STR_INIT;
        const int len = 1 + (int)(mt19937_next(&rng) % 24);
        for (int i = 0; i < len; ++i) str_push(&t, alphabet[mt19937_next(&rng) % alen]);
        Str esc = STR_INIT;
        mepml_import_escape_inline(str_view(&t), &esc);
        // (Whitespace is prose's own business: paragraphs trim and fold it.)
        MepmlInlines ins = {NULL, 0, 0};
        mepml_parse_inlines(str_view(&esc), NULL, &ins);
        Str got = plain(&ins);
        mepml_inlines_free(&ins);
        Str sq = squash(str_view(&t));
        if (!sv_eq(str_view(&got), str_view(&sq))) {
            fprintf(stderr, "EscapeInline: [%s] -> [%s] -> [%s]\n", str_cstr(&sq), str_cstr(&esc), str_cstr(&got));
            CHECK(sv_eq(str_view(&got), str_view(&sq)));
        }
        str_free(&sq);
        str_free(&got);
        str_free(&esc);
        str_free(&t);
    }
    // A line of prose never becomes a block.
    const char *line_starts[] = {"> not a heading", "// not a comment", "- not a list", "1. not a list", "| not | a table |",
                                 "@image{x.png}", "```", "$$", "---", "//? Key: value", "\\[ x \\]", "@toc",
                                 "<div class=x>not markup</div>", "<svg is a word here"};
    for (size_t i = 0; i < COUNT(line_starts); i++) {
        const char *s = line_starts[i];
        Str e1 = STR_INIT, e2 = STR_INIT;
        mepml_import_escape_inline(sv_from_cstr(s), &e1);
        mepml_import_escape_line_start(str_view(&e1), &e2);
        MepmlDocument d;
        const StrView one = str_view(&e2);
        mepml_document_init(&d);
        mepml_parse(&one, 1, false, &d);
        CHECK(d.blocks.len == 1);
        CHECK(d.blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH);
        Str p = plain(&d.blocks.items[0].inlines);
        if (!eq(&p, s)) fprintf(stderr, "EscapeLineStart: [%s] -> [%s]\n", s, str_cstr(&p));
        CHECK(eq(&p, s));
        str_free(&p);
        mepml_document_free(&d);
        str_free(&e1);
        str_free(&e2);
    }
}

static MepmlConvertFormat from_path(const char *p) { return mepml_convert_format_from_path(sv_from_cstr(p)); }

static void test_formats(void) {
    CHECK(from_path("a/b.MD") == MEPML_CONVERT_MARKDOWN);
    CHECK(from_path("x.htm") == MEPML_CONVERT_HTML);
    CHECK(from_path("x.docx") == MEPML_CONVERT_DOCX);
    CHECK(from_path("x.odt") == MEPML_CONVERT_ODT);
    CHECK(from_path("x.mepml") == MEPML_CONVERT_MEPML);
    CHECK(from_path("x.zzz") == MEPML_CONVERT_UNKNOWN);
    CHECK(mepml_convert_format_from_name(SV_LIT("markdown")) == MEPML_CONVERT_MARKDOWN);
    CHECK(mepml_convert_format_from_name(SV_LIT("org")) == MEPML_CONVERT_ORG);
    CHECK(from_path("x.pptx") == MEPML_CONVERT_PPTX && from_path("x.odp") == MEPML_CONVERT_ODP);
    const MepmlConvertFormat all[] = {MEPML_CONVERT_HTML, MEPML_CONVERT_MARKDOWN, MEPML_CONVERT_ORG, MEPML_CONVERT_RTF,
                                      MEPML_CONVERT_DOCX, MEPML_CONVERT_ODT,      MEPML_CONVERT_LATEX, MEPML_CONVERT_TEXT,
                                      MEPML_CONVERT_PPTX, MEPML_CONVERT_ODP};
    for (size_t i = 0; i < COUNT(all); i++) {
        const MepmlConvertFormat f = all[i];
        CHECK(mepml_convert_can_export(f));
        Str p = str_printf("x.%s", mepml_convert_format_extension(f));
        CHECK(from_path(str_cstr(&p)) == f);
        str_free(&p);
    }
    CHECK(!mepml_convert_can_import(MEPML_CONVERT_LATEX));
    CHECK(!mepml_convert_can_import(MEPML_CONVERT_PDF));
}

// What an export to `ext` holds: the document with its commands, \when
// and \raw expanded for that format -- the reference a round trip
// through it is compared with.
typedef struct Reference {
    const StrList *lines;
    const MepmlDocument *written;
} Reference;
static void as_exported(const Reference *ref, const char *ext, MepmlDocument *out) {
    const MepmlReader read = {reader_lines, NULL};
    const Tags t = export_tags(mepml_convert_format_from_name(sv_from_cstr(ext)), ref->written);
    StrView *v = views_of(ref->lines);
    mepml_document_init(out);
    mepml_parse_for_export(SV_LIT(MEPML_REFERENCE_FILE), v, ref->lines->len, &read, t.v, t.n, out);
    free(v);
}

static size_t meta_keys(const MepmlDocument *d) {
    // Every header key but Import (an export has its imports inlined).
    size_t n = 0;
    for (size_t i = 0; i < d->meta.len; i++) n += !eq(&d->meta.items[i].name, "Import");
    return n;
}

static void test_reference(void) {
    StrList lines = STRLIST_INIT;
    CHECK(read_lines(MEPML_REFERENCE_FILE, &lines));
    const StrView base_view = path_dirname(SV_LIT(MEPML_REFERENCE_FILE));
    Str base_dir_s = str_from(base_view);
    const char *base_dir = str_cstr(&base_dir_s);
    const MepmlReader read = {reader_lines, NULL};
    MepmlDocument written;
    {
        StrView *v = views_of(&lines);
        mepml_document_init(&written);
        mepml_parse_with_imports(SV_LIT(MEPML_REFERENCE_FILE), v, lines.len, &read, &written);
        free(v);
    }
    const Reference ref = {&lines, &written};

    typedef struct Case {
        const char *ext;
        Keeps keeps;
    } Case;
    Keeps office = keeps_default();
    office.code_options = true;
    office.code_captions = true;
    office.boxes = false;
    office.result_order = false;
    Keeps html = keeps_default();
    html.result_order = false;
    Keeps md = keeps_default();
    md.code_captions = true;
    const Case cases[] = {{"md", md}, {"org", keeps_default()}, {"html", html}, {"rtf", office}, {"docx", office}, {"odt", office}};
    for (size_t ci = 0; ci < COUNT(cases); ci++) {
        const Case *c = &cases[ci];
        MepmlDocument doc, back;
        as_exported(&ref, c->ext, &doc);
        Str text = STR_INIT;
        round_trip(&doc, base_dir, c->ext, &text, &back);
        Str what = str_printf("round trip through .%s", c->ext);
        StrList want = STRLIST_INIT, got = STRLIST_INIT;
        signature(&doc, &c->keeps, &want);
        signature(&back, &c->keeps, &got);
        if (!same(&want, &got, str_cstr(&what))) {
            fprintf(stderr, "---- imported mepml ----\n%s\n", str_cstr(&text));
            CHECK(false);
        }
        strlist_free(&want);
        strlist_free(&got);
        // The inline constructs every format can carry.
        const MepmlInlineKind kinds[] = {MEPML_INLINE_BOLD,     MEPML_INLINE_ITALIC,      MEPML_INLINE_LINK,
                                         MEPML_INLINE_FOOTNOTE, MEPML_INLINE_MATH,        MEPML_INLINE_SUPERSCRIPT,
                                         MEPML_INLINE_SUBSCRIPT};
        for (size_t ki = 0; ki < COUNT(kinds); ki++) {
            const MepmlInlineKind k = kinds[ki];
            if (count_kind(&doc, k) != count_kind(&back, k))
                fprintf(stderr, "%s: inline kind %d: %d -> %d\n", str_cstr(&what), (int)k, count_kind(&doc, k), count_kind(&back, k));
            CHECK(count_kind(&doc, k) == count_kind(&back, k));
        }
        // Deleted text may come back as struck-through (Org has only the one).
        CHECK(count_kind(&doc, MEPML_INLINE_STRIKE) + count_kind(&doc, MEPML_INLINE_DELETE) ==
              count_kind(&back, MEPML_INLINE_STRIKE) + count_kind(&back, MEPML_INLINE_DELETE));
        CHECK(sv_eq(str_view(&back.title), str_view(&doc.title)));
        // The bibliography's entries travel along (as data attributes, in a
        // comment, or as custom properties).
        CHECK(back.citations.len == doc.citations.len);
        for (size_t i = 0; i < doc.citations.len; i++) {
            const MepmlCitation *dc = &doc.citations.items[i];
            const MepmlCitation *bc = mepml_document_citation(&back, str_view(&dc->key));
            CHECK(bc != NULL);
            CHECK(mepml_attrs_equal(&bc->fields, &dc->fields));
        }
        str_free(&what);
        str_free(&text);
        mepml_document_free(&doc);
        mepml_document_free(&back);
    }

    // The word-processor formats carry what they have no element for as
    // custom properties: metadata and options, and every inline construct.
    const char *packages[] = {"docx", "odt", "rtf"};
    for (size_t pi = 0; pi < COUNT(packages); pi++) {
        const char *ext = packages[pi];
        MepmlDocument doc, back;
        as_exported(&ref, ext, &doc);
        round_trip(&doc, base_dir, ext, NULL, &back);
        CHECK(meta_keys(&back) == meta_keys(&doc));
        CHECK(back.options.len == doc.options.len);
        for (int k = 0; k <= (int)MEPML_INLINE_COMMENT; ++k) {
            const MepmlInlineKind kind = (MepmlInlineKind)k;
            if (kind == MEPML_INLINE_COMMENT || kind == MEPML_INLINE_TEXT) continue;
            if (count_kind(&doc, kind) != count_kind(&back, kind))
                fprintf(stderr, "%s: inline kind %d: %d -> %d\n", ext, k, count_kind(&doc, kind), count_kind(&back, kind));
            CHECK(count_kind(&doc, kind) == count_kind(&back, kind));
        }
        mepml_document_free(&doc);
        mepml_document_free(&back);
    }

    // Plain text and LaTeX are export-only; they must at least produce the
    // words.
    {
        MepmlDocument d;
        as_exported(&ref, "txt", &d);
        Str txt = STR_INIT;
        mepml_to_plain_text(&d, &txt);
        CHECK(has(&txt, "Heading level 1"));
        CHECK(has(&txt, "echo \"Hello, world\""));
        str_free(&txt);
        mepml_document_free(&d);
        as_exported(&ref, "tex", &d);
        Str tex = STR_INIT;
        mepml_to_latex(&d, sv_from_cstr(base_dir), &tex);
        CHECK(has(&tex, "\\section"));
        str_free(&tex);
        mepml_document_free(&d);
    }
    mepml_document_free(&written);
    str_free(&base_dir_s);
    strlist_free(&lines);
}

static const char *const kCommandsSrc[] = {
    "//? Title: Commands",
    "",
    "\\define(glossary(term, body),",
    "\\when(html,",
    "\\raw(html, <div class=\"definition\" style=\"border-left:4px solid #2c7fb8\"><b>#term</b>)",
    "",
    "#body",
    "",
    "\\raw(html, </div>)",
    ")",
    "\\when(tex,",
    "\\raw(tex, \\begin{quote}\\textbf{#term})",
    "",
    "#body",
    "",
    "\\raw(tex, \\end{quote})",
    ")",
    "\\otherwise(*Definition (#term).* #body)",
    ")",
    "",
    "\\glossary(Projection, The closest point, $\\hat{y}$, in a subspace.)",
    "",
    "Inline: \\raw(md, <kbd>md</kbd>)\\when(!md, plain) end.",
};

static void parse_for_export_lits(const char *file, const char *const *lines, size_t n, const StrView *tags, size_t ntags,
                                  MepmlDocument *out) {
    const MepmlReader none = {reader_none, NULL};
    StrView *v = malloc(n * sizeof *v);
    for (size_t i = 0; i < n; i++) v[i] = sv_from_cstr(lines[i]);
    mepml_document_init(out);
    mepml_parse_for_export(sv_from_cstr(file), v, n, &none, tags, ntags, out);
    free(v);
}

static void commands_exported(const char *ext, MepmlDocument *out) {
    const MepmlConvertFormat f = mepml_convert_format_from_name(sv_from_cstr(ext));
    MepmlDocument parsed;
    PARSE(kCommandsSrc, &parsed);
    const Tags t = export_tags(f, &parsed);
    parse_for_export_lits("/tmp/commands.mepml", kCommandsSrc, COUNT(kCommandsSrc), t.v, t.n, out);
    mepml_document_free(&parsed);
}

// User commands, \when and \raw, through each export: every format gets
// its own branch, raw markup lands only where it is meant to, and the
// definition itself never shows.
static void test_commands(void) {
    MepmlDocument d;
    commands_exported("html", &d);
    Str html = STR_INIT;
    const MepmlHtmlOptions hopts = mepml_html_options_default();
    mepml_to_html(&d, &hopts, &html);
    mepml_document_free(&d);
    CHECK(has(&html, "<div class=\"definition\" style=\"border-left:4px solid #2c7fb8\"><b>Projection</b>"));
    CHECK(has(&html, "<p>The closest point, \\(\\hat{y}\\), in a subspace.</p>\n</div>"));
    CHECK(!has(&html, "Definition (") && !has(&html, "\\define("));
    CHECK(has(&html, "Inline: plain end."));
    commands_exported("tex", &d);
    Str tex = STR_INIT;
    mepml_to_latex(&d, SV_LIT("."), &tex);
    mepml_document_free(&d);
    CHECK(has(&tex, "\\begin{quote}\\textbf{Projection}"));
    CHECK(has(&tex, "\\end{quote}") && !has(&tex, "<div"));
    commands_exported("md", &d);
    Str md = STR_INIT;
    mepml_to_markdown(&d, &md);
    mepml_document_free(&d);
    CHECK(has(&md, "**Definition (Projection).** The closest point, $\\hat{y}$, in a subspace."));
    CHECK(has(&md, "Inline: <kbd>md</kbd> end."));
    // A `file:` link is written as the plain relative path everywhere but
    // Org, whose own link syntax it is.
    {
        static const char *const linked[] = {"See [the docs|file:docs/web.org#top] and [home|https://example.com]."};
        const StrView md_tag = SV_LIT("md");
        parse_for_export_lits("/tmp/l.mepml", linked, COUNT(linked), &md_tag, 1, &d);
        Str a = STR_INIT, b = STR_INIT, c = STR_INIT, e = STR_INIT;
        mepml_to_markdown(&d, &a);
        CHECK(has(&a, "[the docs](docs/web.org#top) and [home](https://example.com)"));
        mepml_to_org(&d, &b);
        CHECK(has(&b, "[[file:docs/web.org#top][the docs]]"));
        mepml_to_plain_text(&d, &c);
        CHECK(has(&c, "the docs <docs/web.org#top>"));
        mepml_to_rtf(&d, SV_LIT("."), &e);
        CHECK(has(&e, "HYPERLINK \"docs/web.org#top\""));
        str_free(&a);
        str_free(&b);
        str_free(&c);
        str_free(&e);
        mepml_document_free(&d);
    }
    commands_exported("org", &d);
    Str org = STR_INIT;
    mepml_to_org(&d, &org);
    mepml_document_free(&d);
    CHECK(has(&org, "*Definition (Projection).*") && !has(&org, "kbd"));
    // A command no \define names is written as it is.
    {
        static const char *const unknown[] = {"Text \\nosuch(a, b)."};
        const StrView md_tag = SV_LIT("md");
        parse_for_export_lits("/tmp/u.mepml", unknown, COUNT(unknown), &md_tag, 1, &d);
        Str u = STR_INIT;
        mepml_to_markdown(&d, &u);
        CHECK(has(&u, "\\nosuch(a, b)"));
        str_free(&u);
        mepml_document_free(&d);
    }
    str_free(&html);
    str_free(&tex);
    str_free(&md);
    str_free(&org);
}

// Whether the file at `path` starts with / holds `text`.
static bool file_starts(const char *path, const char *text) {
    Str f = STR_INIT;
    read_all(path, &f);
    const bool r = starts(&f, text);
    str_free(&f);
    return r;
}
static bool file_has(const char *path, const char *text) {
    Str f = STR_INIT;
    read_all(path, &f);
    const bool r = has(&f, text);
    str_free(&f);
    return r;
}
static bool file_is(const char *path, const char *text) {
    Str f = STR_INIT;
    read_all(path, &f);
    const bool r = eq(&f, text);
    str_free(&f);
    return r;
}

// The packages must be readable ZIPs with the parts other programs look
// for first.
// The text exports open with a comment saying the file is generated and
// which .mepml to edit instead; the importers drop it again.
static void test_notice(void) {
    static const char *const doc_src[] = {"//? Title: T", "", "> H", "", "Some *text*."};
    static const char *const quiet_src[] = {"//? Title: T", "//? Notice: no", "", "> H", "", "Some *text*."};
    MepmlDocument doc, quiet;
    PARSE(doc_src, &doc);
    PARSE(quiet_src, &quiet);
    const StrView named = SV_LIT("notes.mepml");
    Str err = STR_INIT;
    // Org: the first line. Markdown: after the front matter. HTML: after
    // the doctype. LaTeX: the first line. Plain text: nowhere to say it.
    Str org = temp("n.org"), md = temp("n.md"), html = temp("n.html"), tex = temp("n.tex"), txt = temp("n.txt");
    CHECK(mepml_export_file(&doc, str_view(&org), SV_LIT("."), &err, true, named));
    CHECK(file_starts(str_cstr(&org), "# Generated from notes.mepml by mep's mepml export. Do not edit this file: edit notes.mepml and export it again.\n\n#+TITLE: T"));
    CHECK(mepml_export_file(&doc, str_view(&md), SV_LIT("."), &err, true, named));
    CHECK(file_starts(str_cstr(&md), "---\ntitle: \"T\"\n---\n\n<!-- Generated from notes.mepml by mep's mepml export."));
    CHECK(mepml_export_file(&doc, str_view(&html), SV_LIT("."), &err, true, named));
    CHECK(file_starts(str_cstr(&html), "<!DOCTYPE html>\n<!-- Generated from notes.mepml by mep's mepml export."));
    CHECK(mepml_export_file(&doc, str_view(&tex), SV_LIT("."), &err, true, named));
    CHECK(file_starts(str_cstr(&tex), "% Generated from notes.mepml by mep's mepml export."));
    CHECK(mepml_export_file(&doc, str_view(&txt), SV_LIT("."), &err, true, named));
    CHECK(!file_has(str_cstr(&txt), "Generated from"));
    // Without a source name; off by option; off by the document's header.
    CHECK(mepml_export_file(&doc, str_view(&org), SV_LIT("."), &err, true, SV_LIT("")));
    CHECK(file_starts(str_cstr(&org), "# Generated from a mepml document by mep's mepml export. Do not edit this file: edit the .mepml source and export it again.\n"));
    CHECK(mepml_export_file(&doc, str_view(&org), SV_LIT("."), &err, false, SV_LIT("")));
    CHECK(file_starts(str_cstr(&org), "#+TITLE: T"));
    CHECK(mepml_export_file(&quiet, str_view(&org), SV_LIT("."), &err, true, named));
    CHECK(file_starts(str_cstr(&org), "#+TITLE: T"));
    CHECK(mepml_export_file(&quiet, str_view(&html), SV_LIT("."), &err, true, named));
    CHECK(!file_has(str_cstr(&html), "Generated from"));
    // The importers drop the notice, and only the notice.
    const char *exts[] = {"org", "md", "html"};
    for (size_t i = 0; i < COUNT(exts); i++) {
        Str n1 = str_printf("n.%s", exts[i]), n2 = str_printf("n_%s.mepml", exts[i]);
        Str path = temp(str_cstr(&n1)), out = temp(str_cstr(&n2));
        CHECK(mepml_export_file(&doc, str_view(&path), SV_LIT("."), &err, true, named));
        Str back = STR_INIT;
        CHECK(import_file(str_cstr(&path), str_cstr(&out), &back, &err));
        CHECK(!has(&back, "Generated from"));
        CHECK(has(&back, "> H") && has(&back, "*text*"));
        str_free(&back);
        str_free(&path);
        str_free(&out);
        str_free(&n1);
        str_free(&n2);
    }
    CHECK(mepml_convert_is_notice(SV_LIT("<!-- Generated from a.mepml by mep's mepml export. Do not edit this file: edit a.mepml and export it again. -->")));
    CHECK(!mepml_convert_is_notice(SV_LIT("# Generated from a template")));
    Str stripped = STR_INIT;
    mepml_convert_strip_notice(SV_LIT("x\n# Generated from a.mepml by mep's mepml export. Do not edit this file: edit a.mepml and export it again.\n\ny\n"), &stripped);
    CHECK(eq(&stripped, "x\ny\n"));
    str_free(&stripped);
    str_free(&org);
    str_free(&md);
    str_free(&html);
    str_free(&tex);
    str_free(&txt);
    str_free(&err);
    mepml_document_free(&doc);
    mepml_document_free(&quiet);
}

// Joins with '/', as std::filesystem's operator/ does for these paths.
static Str join(const Str *a, const char *b) { return path_join(str_view(a), sv_from_cstr(b)); }

// The file's modification time set `secs` seconds from now.
static void touch_ahead(const char *path, int secs) {
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    struct timespec times[2];
    times[0].tv_sec = 0;
    times[0].tv_nsec = UTIME_OMIT;
    times[1] = now;
    times[1].tv_sec += secs;
    utimensat(AT_FDCWD, path, times, 0);
}

// EnsureExportDir: *err set only when it fails.
static bool ensure_dir(const char *path, Str *err) {
    Str e = STR_INIT;
    const bool ok = mepml_ensure_export_dir(sv_from_cstr(path), &e);
    if (!ok && err) str_set(err, str_view(&e));
    str_free(&e);
    return ok;
}
static bool copy_pictures(const MepmlDocument *doc, const char *base, const char *out, Str *err) {
    Str e = STR_INIT;
    const bool ok = mepml_copy_pictures(doc, sv_from_cstr(base), sv_from_cstr(out), &e);
    if (!ok) str_set(err, str_view(&e));
    str_free(&e);
    return ok;
}

// The pictures an export names go along into its build directory
// (mepml_export.h, mepml_document_pictures / mepml_copy_pictures), so
// build/doc.md finds assets/a.png as the document writes it.
static void test_pictures(void) {
    Str root = temp("pics");
    Str src = join(&root, "doc"), build = join(&src, "build"), elsewhere = join(&root, "out");
    Str t1 = join(&src, "assets"), t2 = join(&src, "figs"), t3 = join(&root, "shared");
    fs_mkdir_p(str_cstr(&t1));
    fs_mkdir_p(str_cstr(&t2));
    fs_mkdir_p(str_cstr(&t3));
    Str src_a = join(&src, "assets/a.png"), src_plot = join(&src, "figs/plot.png"), up = join(&root, "shared/up.png");
    fs_write_file(str_cstr(&src_a), SV_LIT("A"));
    fs_write_file(str_cstr(&src_plot), SV_LIT("P"));
    fs_write_file(str_cstr(&up), SV_LIT("U"));
    static const char *const doc_src[] = {"//? Title: T", "", "\\image(assets/a.png)", "", "```r", "plot(1)", "```", "// result_begin:",
                                          "// \\image(figs/plot.png)", "// result_end", "", "| @image{assets/a.png} | x |", "",
                                          "\\image(../shared/up.png)", "", "\\image(missing.png)", "", "\\image(/abs/p.png)", "",
                                          "\\image(https://x.y/r.png)", "", "\\video(figs/orbit.mp4)", "\\alttext(An orbit)"};
    MepmlDocument doc;
    PARSE(doc_src, &doc);
    // (A video is mirrored into the build directory like a picture.)
    StrList pics = STRLIST_INIT;
    mepml_document_pictures(&doc, &pics);
    CHECK(pics.len == 4);
    CHECK(eq(&pics.items[0], "assets/a.png") && eq(&pics.items[1], "figs/plot.png") && eq(&pics.items[2], "missing.png") &&
          eq(&pics.items[3], "figs/orbit.mp4"));
    strlist_free(&pics);
    Str err = STR_INIT;
    const char *s = str_cstr(&src);
    Str build_md = join(&build, "doc.md"), else_org = join(&elsewhere, "doc.org"), build_html = join(&build, "doc.html");
    Str b_a = join(&build, "assets/a.png"), b_plot = join(&build, "figs/plot.png"), b_missing = join(&build, "missing.png");
    Str shared_build = join(&root, "shared/build"), e_a = join(&elsewhere, "assets/a.png");
    // Markdown into build/: the pictures are mirrored, named as written.
    CHECK(ensure_dir(str_cstr(&build_md), &err) && ensure_dir(str_cstr(&else_org), &err));
    CHECK(export_file(&doc, str_cstr(&build_md), s, &err));
    CHECK(file_is(str_cstr(&b_a), "A") && file_is(str_cstr(&b_plot), "P"));
    CHECK(!fs_exists(str_cstr(&b_missing)) && !fs_exists(str_cstr(&shared_build)));
    CHECK(file_has(str_cstr(&build_md), "![](assets/a.png)"));
    CHECK(file_has(str_cstr(&build_md), "![](../shared/up.png)"));
    // Markdown has no video of its own: the HTML element, which it lets through.
    CHECK(file_has(str_cstr(&build_md), "<video controls src=\"figs/orbit.mp4\" aria-label=\"An orbit\"></video>"));
    // HTML: the same paths; the one that climbs out is named from build/.
    CHECK(export_file(&doc, str_cstr(&build_html), s, &err));
    Str html = STR_INIT;
    read_all(str_cstr(&build_html), &html);
    CHECK(has(&html, "<img src=\"assets/a.png\""));
    CHECK(has(&html, "<img src=\"figs/plot.png\""));
    CHECK(has(&html, "<img src=\"../../shared/up.png\""));
    CHECK(has(&html, "<img src=\"missing.png\""));
    CHECK(has(&html, "<img src=\"/abs/p.png\""));
    CHECK(has(&html, "<video controls preload=\"metadata\" src=\"figs/orbit.mp4\" aria-label=\"An orbit\"></video>"));
    str_free(&html);
    // Org into another directory altogether (an absolute Build:).
    CHECK(export_file(&doc, str_cstr(&else_org), s, &err));
    CHECK(file_is(str_cstr(&e_a), "A"));
    CHECK(file_has(str_cstr(&else_org), "[[file:assets/a.png]]"));
    // A newer source replaces the copy; an older one leaves it alone.
    fs_write_file(str_cstr(&src_a), SV_LIT("A2"));
    touch_ahead(str_cstr(&src_a), 5);
    CHECK(export_file(&doc, str_cstr(&build_md), s, &err));
    CHECK(file_is(str_cstr(&b_a), "A2"));
    fs_write_file(str_cstr(&b_a), SV_LIT("KEPT"));
    touch_ahead(str_cstr(&b_a), 10);
    CHECK(export_file(&doc, str_cstr(&build_md), s, &err));
    CHECK(file_is(str_cstr(&b_a), "KEPT"));
    // Beside the source (`//? Build: .`): nothing to copy, nothing copied.
    Str src_md = join(&src, "doc.md"), aa = join(&src, "assets/assets");
    CHECK(export_file(&doc, str_cstr(&src_md), s, &err));
    CHECK(!fs_exists(str_cstr(&aa)));
    CHECK(copy_pictures(&doc, s, s, &err));
    // Relative base and out directories resolve against the working directory.
    Str rel = join(&root, "rel"), rel_plot = join(&root, "rel/figs/plot.png");
    CHECK(copy_pictures(&doc, s, str_cstr(&rel), &err) && file_is(str_cstr(&rel_plot), "P"));
    Str *all[] = {&root, &src, &build, &elsewhere, &t1, &t2, &t3, &src_a, &src_plot, &up, &err, &build_md, &else_org,
                  &build_html, &b_a, &b_plot, &b_missing, &shared_build, &e_a, &src_md, &aa, &rel, &rel_plot};
    for (size_t i = 0; i < COUNT(all); i++) str_free(all[i]);
    mepml_document_free(&doc);
}

// The build directory and the Post command (mepml_export.h): where an
// export goes, and the shell script that runs after it.
static bool str_is(void (*fn)(const MepmlDocument *, Str *), const MepmlDocument *d, const char *want) {
    Str o = STR_INIT;
    fn(d, &o);
    const bool r = eq(&o, want);
    str_free(&o);
    return r;
}
static bool export_path_is(const MepmlDocument *d, const char *source, const char *ext, StrView want) {
    Str o = STR_INIT;
    mepml_export_path(d, sv_from_cstr(source), sv_from_cstr(ext), &o);
    const bool r = sv_eq(str_view(&o), want);
    str_free(&o);
    return r;
}
static void post_script(const MepmlDocument *d, const char *source, const char *const *outs, size_t n, Str *out) {
    StrList o = STRLIST_INIT;
    for (size_t i = 0; i < n; i++) strlist_push_cstr(&o, outs[i]);
    str_clear(out);
    mepml_post_shell_script(d, sv_from_cstr(source), &o, out);
    strlist_free(&o);
}
// RunPostCommand: *err set only when it fails.
static bool run_post(const MepmlDocument *d, const char *source, const char *out, Str *err) {
    StrList o = STRLIST_INIT;
    strlist_push_cstr(&o, out);
    Str e = STR_INIT;
    const bool ok = mepml_run_post_command(d, sv_from_cstr(source), &o, &e);
    if (!ok) str_set(err, str_view(&e));
    str_free(&e);
    strlist_free(&o);
    return ok;
}

static void test_build(void) {
    static const char *const plain_src[] = {"//? Title: T", "", "> H"};
    static const char *const custom_src[] = {"//? Title: T", "//? Build: out/docs/", "//? Post: cp ./build/README.org .", "", "> H"};
    static const char *const here_src[] = {"//? Build: .", "", "> H"};
    static const char *const absolute_src[] = {"//? Build: /tmp/mep-exports", "", "> H"};
    MepmlDocument plain_doc, custom, here, absolute;
    PARSE(plain_src, &plain_doc);
    PARSE(custom_src, &custom);
    PARSE(here_src, &here);
    PARSE(absolute_src, &absolute);
    CHECK(str_is(mepml_build_dir, &plain_doc, "build"));
    CHECK(str_is(mepml_build_dir, &custom, "out/docs"));
    CHECK(str_is(mepml_build_dir, &here, "."));
    CHECK(str_is(mepml_post_command, &plain_doc, ""));
    CHECK(str_is(mepml_post_command, &custom, "cp ./build/README.org ."));
    // Paths: the document's directory, its build directory, its stem.
    CHECK(export_path_is(&plain_doc, "/a/b/README.mepml", "org", SV_LIT("/a/b/build/README.org")));
    CHECK(export_path_is(&plain_doc, "/a/b/README.mepml", ".html", SV_LIT("/a/b/build/README.html")));
    CHECK(export_path_is(&custom, "/a/b/README.mepml", "md", SV_LIT("/a/b/out/docs/README.md")));
    CHECK(export_path_is(&here, "/a/b/notes.mepml", "docx", SV_LIT("/a/b/notes.docx")));
    CHECK(export_path_is(&absolute, "/a/b/notes.mepml", "pdf", SV_LIT("/tmp/mep-exports/notes.pdf")));
    Str cwd = STR_INIT;
    fs_cwd(&cwd);
    Str want = STR_INIT;
    str_set(&want, str_view(&cwd));
    str_append_cstr(&want, "/build/untitled.html");
    CHECK(export_path_is(&plain_doc, "", "html", str_view(&want)));
    str_set(&want, str_view(&cwd));
    str_append_cstr(&want, "/build/README.org");
    CHECK(export_path_is(&plain_doc, "README.mepml", "org", str_view(&want)));
    // The environment and the script around the command.
    {
        StrList outs = STRLIST_INIT;
        strlist_push_cstr(&outs, "/a/b/out/docs/README.org");
        strlist_push_cstr(&outs, "/a/b/out/docs/README.md");
        MepmlAttrs env = {NULL, 0, 0};
        mepml_post_environment(&custom, SV_LIT("/a/b/README.mepml"), &outs, &env);
        CHECK(env.len == 3);
        CHECK(eq(&env.items[0].name, "MEP_SOURCE") && eq(&env.items[0].value, "/a/b/README.mepml"));
        CHECK(eq(&env.items[1].name, "MEP_BUILD") && eq(&env.items[1].value, "/a/b/out/docs"));
        CHECK(eq(&env.items[2].name, "MEP_OUT") && eq(&env.items[2].value, "/a/b/out/docs/README.org /a/b/out/docs/README.md"));
        mepml_attrs_free(&env);
        strlist_free(&outs);
    }
    Str script = STR_INIT;
    {
        static const char *const o1[] = {"/a/b/build/README.org"};
        post_script(&plain_doc, "/a/b/README.mepml", o1, 1, &script);
        CHECK(script.len == 0);
        static const char *const o2[] = {"/a/b/out/docs/README.org"};
        post_script(&custom, "/a/b/README.mepml", o2, 1, &script);
        CHECK(eq(&script, "MEP_SOURCE='/a/b/README.mepml'; export MEP_SOURCE; MEP_BUILD='/a/b/out/docs'; export MEP_BUILD; "
                          "MEP_OUT='/a/b/out/docs/README.org'; export MEP_OUT; cp ./build/README.org ."));
    }
    // A value with a quote in it survives the shell.
    static const char *const quoted_src[] = {"//? Build: it's", "//? Post: true", "", "> H"};
    MepmlDocument quoted;
    PARSE(quoted_src, &quoted);
    post_script(&quoted, "/a/x.mepml", NULL, 0, &script);
    CHECK(has(&script, "MEP_BUILD='/a/it'\\''s'"));
    // EnsureExportDir makes the directory; RunPostCommand runs the command
    // in the document's directory with the environment set.
    Str dir = temp("build-test");
    fs_remove_all(str_cstr(&dir));
    Str src = str_printf("%s/doc/notes.mepml", str_cstr(&dir));
    CHECK(ensure_dir(str_cstr(&src), NULL));
    fs_write_file(str_cstr(&src), SV_LIT("//? Post: printf '%s|%s|%s|%s' \"$PWD\" \"$MEP_SOURCE\" \"$MEP_BUILD\" \"$MEP_OUT\" > post.txt\n\n> H\n"));
    static const char *const posted_src[] = {"//? Post: printf '%s|%s|%s|%s' \"$PWD\" \"$MEP_SOURCE\" \"$MEP_BUILD\" \"$MEP_OUT\" > post.txt", "",
                                             "> H"};
    MepmlDocument posted;
    PARSE(posted_src, &posted);
    Str out = STR_INIT;
    mepml_export_path(&posted, str_view(&src), SV_LIT("org"), &out);
    str_set(&want, str_view(&dir));
    str_append_cstr(&want, "/doc/build/notes.org");
    CHECK(sv_eq(str_view(&out), str_view(&want)));
    CHECK(ensure_dir(str_cstr(&out), NULL));
    Str err = STR_INIT;
    Str doc_dir_path = str_printf("%s/doc", str_cstr(&dir));
    CHECK(export_file(&posted, str_cstr(&out), str_cstr(&doc_dir_path), &err));
    CHECK(run_post(&posted, str_cstr(&src), str_cstr(&out), &err));
    Str post_txt = str_printf("%s/doc/post.txt", str_cstr(&dir));
    Str got = STR_INIT;
    read_all(str_cstr(&post_txt), &got);
    Str doc_dir = STR_INIT;
    if (!fs_realpath(str_cstr(&doc_dir_path), &doc_dir)) str_clear(&doc_dir);
    str_set(&want, str_view(&doc_dir));
    str_push(&want, '|');
    CHECK(sv_starts_with(str_view(&got), str_view(&want)));
    str_clear(&want);
    str_appendf(&want, "|%s|%s/doc/build|%s", str_cstr(&src), str_cstr(&dir), str_cstr(&out));
    CHECK(sv_find(str_view(&got), str_view(&want), 0) != SV_NPOS);
    Str cwd2 = STR_INIT;
    fs_cwd(&cwd2);
    CHECK(sv_eq(str_view(&cwd2), str_view(&cwd)));  // restored
    static const char *const failing_src[] = {"//? Post: exit 3", "", "> H"};
    MepmlDocument failing;
    PARSE(failing_src, &failing);
    CHECK(!run_post(&failing, str_cstr(&src), str_cstr(&out), &err));
    CHECK(has(&err, "exit 3"));
    CHECK(run_post(&plain_doc, str_cstr(&src), str_cstr(&out), &err));  // nothing to run
    // How the document is built is not part of it: the exports leave the
    // Build and Post lines out (the office formats' properties too).
    const char *exts[] = {"org", "md", "html", "docx", "odt", "rtf"};
    for (size_t i = 0; i < COUNT(exts); i++) {
        Str path = str_printf("%s/doc/build/c.%s", str_cstr(&dir), exts[i]);
        CHECK(export_file(&custom, str_cstr(&path), str_cstr(&doc_dir_path), &err));
        Str back = STR_INIT;
        Str bpath = str_printf("%s/doc/build/c_back.%s.mepml", str_cstr(&dir), exts[i]);
        CHECK(import_file(str_cstr(&path), str_cstr(&bpath), &back, &err));
        CHECK(!has(&back, "//? Post") && !has(&back, "//? Build"));
        CHECK(has(&back, "//? Title: T"));
        str_free(&back);
        str_free(&bpath);
        str_free(&path);
    }
    Str c_org = str_printf("%s/doc/build/c.org", str_cstr(&dir)), c_md = str_printf("%s/doc/build/c.md", str_cstr(&dir));
    CHECK(!file_has(str_cstr(&c_org), "POST"));
    CHECK(!file_has(str_cstr(&c_md), "post:"));
    fs_remove_all(str_cstr(&dir));
    Str *all[] = {&cwd, &want, &script, &dir, &src, &out, &err, &doc_dir_path, &post_txt, &got, &doc_dir, &cwd2, &c_org, &c_md};
    for (size_t i = 0; i < COUNT(all); i++) str_free(all[i]);
    MepmlDocument *docs[] = {&plain_doc, &custom, &here, &absolute, &quoted, &posted, &failing};
    for (size_t i = 0; i < COUNT(docs); i++) mepml_document_free(docs[i]);
}

static void test_packages(void) {
    static const char *const src[] = {"//? Title: T", "", "> H", "", "Some *text*.", "", "| a | b |", "| - | - |", "| 1 | 2 |"};
    MepmlDocument doc;
    PARSE(src, &doc);
    Str err = STR_INIT;
    const char *exts[] = {"docx", "odt"};
    for (size_t i = 0; i < COUNT(exts); i++) {
        const char *ext = exts[i];
        Str n1 = str_printf("pkg.%s", ext), n2 = str_printf("pkg_%s.mepml", ext);
        Str path = temp(str_cstr(&n1)), bpath = temp(str_cstr(&n2));
        CHECK(export_file(&doc, str_cstr(&path), ".", &err));
        Str bytes = STR_INIT;
        read_all(str_cstr(&path), &bytes);
        CHECK(bytes.len > 100);
        CHECK(starts(&bytes, "PK"));
        if (strcmp(ext, "odt") == 0) CHECK(find(&bytes, "mimetypeapplication/vnd.oasis.opendocument.text") == 30);
        Str back = STR_INIT;
        CHECK(import_file(str_cstr(&path), str_cstr(&bpath), &back, &err));
        CHECK(has(&back, "> H"));
        CHECK(has(&back, "*text*"));
        Str *all[] = {&n1, &n2, &path, &bpath, &bytes, &back};
        for (size_t j = 0; j < COUNT(all); j++) str_free(all[j]);
    }
    // Not a package at all: an error, not a crash.
    Str junk = temp("junk.docx"), jm = temp("junk.mepml");
    fs_write_file(str_cstr(&junk), SV_LIT("not a zip"));
    Str out = STR_INIT;
    CHECK(!import_file(str_cstr(&junk), str_cstr(&jm), &out, &err));
    str_free(&out);
    str_free(&junk);
    str_free(&jm);
    str_free(&err);
    mepml_document_free(&doc);
}

static bool entry(const Str *zip_bytes, const char *name, Str *out) {
    return zip_extract((const unsigned char *)zip_bytes->ptr, zip_bytes->len, name, out);
}
static size_t count_of(const Str *hay, const char *needle) {
    size_t n = 0;
    const StrView h = str_view(hay), nd = sv_from_cstr(needle);
    for (size_t k = sv_find(h, nd, 0); k != SV_NPOS; k = sv_find(h, nd, k + 1)) ++n;
    return n;
}

// ToBeamer: *err set only when it fails.
static void to_beamer(const MepmlDocument *doc, Str *out, Str *err) {
    Str e = STR_INIT;
    if (!mepml_to_beamer(doc, SV_LIT("."), out, &e)) str_set(err, str_view(&e));
    str_free(&e);
}

// //? Type: presentation: html/tex are the slideshow and Beamer; pptx and
// odp are decks of the slides, after a title slide.
static void test_presentation(void) {
    // A picture the decks can size (a PNG header is all they read).
    Str png_path = temp("pic.png");
    {
        static const unsigned char png[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 'I', 'H', 'D', 'R',
                                            0,    0,   0,   40,  0,    0,    0,    20,   8, 2, 0, 0,  0,   0,   0,   0, 0};
        fs_write_file(str_cstr(&png_path), sv_make((const char *)png, sizeof png));
    }
    Str image_line = str_printf("\\image(%s)", str_cstr(&png_path));
    const char *src_lines[] = {
        "//? Title: The deck", "//? Subtitle: Sub", "//? Author: A. Person", "//? Type: presentation", "",
        "Prose on no slide.", "",
        "\\slide(", "> Results", "- one [link|https://example.com]", "- two\\fn(a note)", "",
        "| a | b |", "|---|---|", "| 1 | 2 |", "\\caption(Numbers)", ")", "",
        "\\slide(", "Untitled, with a picture:", str_cstr(&image_line), "\\caption(Pic)", "",
        "```python", "print(1)", "```", "// result_begin:", "// 1", "// result_end", ")",
    };
    MepmlDocument doc;
    PARSE(src_lines, &doc);
    CHECK(mepml_is_presentation(&doc));
    Str err = STR_INIT;

    Str tex = STR_INIT;
    mepml_to_latex(&doc, SV_LIT("."), &tex);
    CHECK(has(&tex, "{beamer}"));
    CHECK(has(&tex, "\\titlepage") && has(&tex, "\\subtitle[{Sub}]{"));
    // (The frame's title is tagged as its heading.)
    CHECK(has(&tex, "\\begin{frame}[fragile]{\\mepS") && has(&tex, "{H1}Results\\mepEb{}}"));
    CHECK(count_of(&tex, "\\begin{frame}") == 3);
    CHECK(has(&tex, "\\begin{tabular}") && !has(&tex, "longtable"));
    CHECK(!has(&tex, "Prose on no slide"));
    CHECK(!has(&tex, "\\section"));
    // ToBeamer (//? Export: beamer): the deck whatever the Type, and an
    // error rather than an empty deck when there are no slides.
    const char *as_document[COUNT(src_lines)];
    memcpy(as_document, src_lines, sizeof src_lines);
    as_document[3] = "//? Type: document";
    MepmlDocument as_doc;
    PARSE(as_document, &as_doc);
    {
        Str t = STR_INIT;
        mepml_to_latex(&as_doc, SV_LIT("."), &t);
        CHECK(!mepml_is_presentation(&as_doc) && !has(&t, "{beamer}"));
        str_free(&t);
        Str b = STR_INIT;
        to_beamer(&as_doc, &b, &err);
        CHECK(sv_eq(str_view(&b), str_view(&tex)));
        str_free(&b);
        static const char *const no_slides[] = {"//? Title: No slides", "", "Text."};
        MepmlDocument ns;
        PARSE(no_slides, &ns);
        to_beamer(&ns, &b, &err);
        CHECK(b.len == 0 && has(&err, "no \\slide"));
        str_free(&b);
        mepml_document_free(&ns);
    }

    Str html_path = temp("deck.html");
    CHECK(export_file(&doc, str_cstr(&html_path), ".", &err));
    Str html = STR_INIT;
    read_all(str_cstr(&html_path), &html);
    CHECK(count_of(&html, "<section class=\"slide") == 3);
    CHECK(has(&html, "<h2 class=\"slide-title\">Results</h2>"));
    CHECK(!has(&html, "Prose on no slide"));
    CHECK(!has(&html, "kSlides") && has(&html, "function show("));

    Str pptx_path = temp("deck.pptx");
    CHECK(export_file(&doc, str_cstr(&pptx_path), ".", &err));
    Str pptx = STR_INIT;
    read_all(str_cstr(&pptx_path), &pptx);
    Str part = STR_INIT;
    CHECK(entry(&pptx, "ppt/slides/slide3.xml", &part));
    CHECK(!entry(&pptx, "ppt/slides/slide4.xml", &part));
    CHECK(entry(&pptx, "ppt/slides/slide1.xml", &part) && has(&part, "The deck"));
    CHECK(entry(&pptx, "ppt/slides/slide2.xml", &part));
    CHECK(has(&part, ">Results<") && has(&part, "<a:tbl>"));
    CHECK(has(&part, "<a:buChar") && has(&part, "Numbers"));
    CHECK(has(&part, "a note"));  // the footnote, under the slide's content
    CHECK(entry(&pptx, "ppt/slides/_rels/slide2.xml.rels", &part));
    CHECK(has(&part, "Target=\"https://example.com\" TargetMode=\"External\""));
    CHECK(entry(&pptx, "ppt/slides/slide3.xml", &part) && has(&part, "<p:pic>") && has(&part, "print(1)"));
    // The code's results are a box of their own, marked by a bar.
    CHECK(has(&part, "name=\"Code ") && has(&part, "name=\"Output bar "));
    CHECK(find(&part, "name=\"Output ") > find(&part, "name=\"Code "));
    CHECK(entry(&pptx, "ppt/media/image1.png", &part));
    CHECK(entry(&pptx, "[Content_Types].xml", &part) && has(&part, "/ppt/slides/slide3.xml"));
    CHECK(entry(&pptx, "ppt/presentation.xml", &part) && count_of(&part, "<p:sldId ") == 3);

    Str odp_path = temp("deck.odp");
    CHECK(export_file(&doc, str_cstr(&odp_path), ".", &err));
    Str odp = STR_INIT;
    read_all(str_cstr(&odp_path), &odp);
    CHECK(find(&odp, "mimetypeapplication/vnd.oasis.opendocument.presentation") == 30);
    CHECK(entry(&odp, "content.xml", &part));
    CHECK(count_of(&part, "<draw:page ") == 3 && has(&part, "<table:table>"));
    CHECK(has(&part, "xlink:href=\"https://example.com\""));
    CHECK(has(&part, "Pictures/image1.png") && !has(&part, "Prose on no slide"));
    CHECK(find(&part, "draw:style-name=\"grCode\"") < find(&part, "draw:style-name=\"grOutputBar\""));
    CHECK(has(&part, "draw:style-name=\"grOutput\""));
    CHECK(entry(&odp, "Pictures/image1.png", &part));
    CHECK(entry(&odp, "META-INF/manifest.xml", &part) && has(&part, "Pictures/image1.png"));

    // No slides: nothing to put in a deck.
    static const char *const plain_src[] = {"//? Title: T", "", "Text."};
    MepmlDocument plain_doc;
    PARSE(plain_src, &plain_doc);
    CHECK(!mepml_is_presentation(&plain_doc));
    Str none_pptx = temp("none.pptx"), none_odp = temp("none.odp"), article_pptx = temp("article.pptx");
    CHECK(!export_file(&plain_doc, str_cstr(&none_pptx), ".", &err) && has(&err, "slide"));
    CHECK(!export_file(&plain_doc, str_cstr(&none_odp), ".", &err));
    // A document (no Type) keeps its article, slides and all.
    static const char *const article_src[] = {"//? Title: T", "", "\\slide(", "> S", "Text.", ")"};
    MepmlDocument article;
    PARSE(article_src, &article);
    {
        Str t = STR_INIT;
        mepml_to_latex(&article, SV_LIT("."), &t);
        CHECK(has(&t, "{article}"));
        str_free(&t);
    }
    CHECK(export_file(&article, str_cstr(&article_pptx), ".", &err));  // its slides still make a deck
    Str *all[] = {&png_path, &image_line, &err, &tex, &html_path, &html, &pptx_path, &pptx, &part, &odp_path, &odp,
                  &none_pptx, &none_odp, &article_pptx};
    for (size_t i = 0; i < COUNT(all); i++) str_free(all[i]);
    MepmlDocument *docs[] = {&doc, &as_doc, &plain_doc, &article};
    for (size_t i = 0; i < COUNT(docs); i++) mepml_document_free(docs[i]);
}

// The math picture renderer the test installs: counts its calls in *ctx.
static bool fake_renderer(void *ctx, StrView tex, bool display, double pt, MepmlMathPicture *out) {
    CHECK(sv_find(tex, SV_LIT("\\frac{a}{b}"), 0) != SV_NPOS && display && pt > 10);
    ++*(int *)ctx;
    str_set(&out->png, SV_LIT("\x89PNG"));
    out->width_pt = 30;
    out->height_pt = 40;
    return true;
}

// A Str from a C function returning one, checked and freed.
static bool str_has_free(Str s, const char *needle) {
    const bool r = has(&s, needle);
    str_free(&s);
    return r;
}
static bool str_is_free(Str s, const char *want) {
    const bool r = eq(&s, want);
    str_free(&s);
    return r;
}
static bool needs_layout(const char *tex) { return tex_needs_layout(sv_from_cstr(tex)); }
static Str starmath(const char *tex, bool display) { return tex_to_starmath(sv_from_cstr(tex), display); }

// Maths in the decks: each format's own equations, never TeX source. A
// .pptx carries Office Math behind a fallback -- a picture when there is
// a renderer (the editor's typesetter), else typeset text -- and a .odp a
// formula object (MathML) per display equation and typeset text inline.
static void test_presentation_math(void) {
    static const char *const src[] = {"//? Type: presentation", "", "\\slide(", "> Maths", "Inline $\\alpha^2$ here.", "",
                                      "$$", "\\frac{a}{b}", "$$", "", "Half $\\frac{1}{2}$ *and* more.", "", "- An item with $\\sqrt{x+y}$", ")"};
    MepmlDocument doc;
    PARSE(src, &doc);
    Str err = STR_INIT, part = STR_INIT;

    mepml_set_math_picture_renderer(NULL, NULL);
    Str pptx_path = temp("math.pptx");
    CHECK(export_file(&doc, str_cstr(&pptx_path), ".", &err));
    Str pptx = STR_INIT;
    read_all(str_cstr(&pptx_path), &pptx);
    CHECK(entry(&pptx, "ppt/slides/slide1.xml", &part));
    CHECK(!has(&part, "\\frac") && !has(&part, "\\alpha"));
    CHECK(count_of(&part, "<mc:AlternateContent>") == 3);  // the two text boxes with inline maths, and the equation
    CHECK(has(&part, "<a14:m><m:oMathPara>") && has(&part, "<m:f><m:num>"));
    CHECK(has(&part, "<a14:m><m:oMath>"));
    CHECK(has(&part, ">α</a:t>") && has(&part, "baseline=\"30000\"><a:latin"));
    CHECK(has(&part, ">/</a:t>"));  // no renderer: the equation's fallback is text (a/b)
    CHECK(!has(&part, "<p:pic>"));

    int rendered = 0;
    mepml_set_math_picture_renderer(fake_renderer, &rendered);
    CHECK(export_file(&doc, str_cstr(&pptx_path), ".", &err));
    mepml_set_math_picture_renderer(NULL, NULL);
    read_all(str_cstr(&pptx_path), &pptx);
    CHECK(rendered == 1);
    CHECK(entry(&pptx, "ppt/slides/slide1.xml", &part));
    const size_t fallback = find(&part, "<mc:Fallback><p:pic>");
    CHECK(fallback != SV_NPOS);
    CHECK(sv_find(str_view(&part), SV_LIT("<a:ext cx=\"381000\" cy=\"508000\"/>"), fallback) != SV_NPOS);  // 30 x 40 pt
    CHECK(entry(&pptx, "ppt/media/image1.png", &part) && eq(&part, "\x89PNG"));

    Str odp_path = temp("math.odp");
    CHECK(export_file(&doc, str_cstr(&odp_path), ".", &err));
    Str odp = STR_INIT;
    read_all(str_cstr(&odp_path), &odp);
    CHECK(entry(&odp, "content.xml", &part));
    CHECK(!has(&part, "\\frac") && !has(&part, "\\alpha"));
    CHECK(has(&part, "<draw:object xlink:href=\"./Object 1\""));
    CHECK(has(&part, ">α</text:span>") && has(&part, "style:text-position=\"super 58%\""));
    CHECK(entry(&odp, "Object 1/content.xml", &part));
    CHECK(has(&part, "<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"block\">"));
    CHECK(has(&part, "<mfrac><mi>a</mi><mi>b</mi></mfrac>"));
    CHECK(entry(&odp, "Object 1/settings.xml", &part) && has(&part, "BaseFontHeight"));
    CHECK(entry(&odp, "META-INF/manifest.xml", &part));
    CHECK(has(&part, "manifest:full-path=\"Object 1/\" manifest:version=\"1.3\" manifest:media-type=\"application/vnd.oasis.opendocument.formula\""));
    // Inline maths that needs two dimensions takes its paragraph with it:
    // one formula, laid out by LibreOffice from StarMath, the words in the
    // body's face. Maths that reads as a line stays text, in a serif.
    CHECK(entry(&odp, "content.xml", &part));
    CHECK(!has(&part, ">Half") && has(&part, ">Inline"));
    CHECK(has(&part, "fo:font-family=\"'Liberation Serif'\""));
    CHECK(has(&part, ">•</text:span>"));  // the item's label, beside its formula
    CHECK(entry(&odp, "Object 2/content.xml", &part));
    CHECK(has(&part, "<annotation encoding=\"StarMath 5.0\">alignl font sans &quot;Half &quot; {"));
    CHECK(has(&part, " over ") && has(&part, "} font sans &quot; &quot; font sans bold &quot;and&quot; font sans &quot; more.&quot;<"));
    CHECK(has(&part, "<mtext mathvariant=\"sans-serif\">Half\xc2\xa0</mtext><mfrac>"));
    CHECK(entry(&odp, "Object 3/content.xml", &part) && has(&part, "sqrt{"));
    // (A .pptx keeps its paragraphs: PowerPoint sets equations inline.)
    CHECK(entry(&pptx, "ppt/slides/slide1.xml", &part) && has(&part, ">Half </a:t>"));

    CHECK(!needs_layout("\\alpha^2 + x_i") && !needs_layout("\\sqrt{x}") && !needs_layout("a \\le b"));
    CHECK(needs_layout("x_i^2") && needs_layout("\\frac{a}{b}") && needs_layout("\\sqrt{x+1}") && needs_layout("\\sum_i x_i") &&
          needs_layout("\\hat{\\beta}"));
    // StarMath: operators bare, prose quoted, delimiters escaped, faces explicit.
    CHECK(str_is_free(starmath("a + b", false), "{ital a + ital b}"));
    CHECK(str_is_free(starmath("(a, b]", false), "{\\( ital a , ital b \\]}"));
    CHECK(str_is_free(starmath("\\text{if and}", false), "{\"if and\"}"));
    CHECK(str_is_free(starmath("\\Lambda", false), "{nitalic Λ}"));
    // Braces and stacked notes, which LibreOffice's MathML import drops.
    CHECK(str_has_free(starmath("\\underbrace{a}_{n}", false), "underbrace {{ital n}}"));
    CHECK(str_has_free(starmath("\\overset{a}{=}", false), "csup {{ital a}}"));
    CHECK(str_has_free(starmath("\\underbrace{x}_{> 0}", false), "{{} > 0}"));  // a relation needs a left side
    // Display style: a big operator's limits over and under it, the next
    // atom its body; inside a fraction, text style again.
    CHECK(str_has_free(starmath("\\sum_{i=1}^{n} x_i", true), "sum from{"));
    CHECK(!str_has_free(starmath("\\sum_{i} x_i", false), "sum"));
    CHECK(!str_has_free(starmath("\\frac{\\sum_i x_i}{n}", true), "sum from"));
    Str lo = tex_to_libreoffice_mathml(SV_LIT("\\hat{x}"), true);
    CHECK(has(&lo, "encoding=\"StarMath 5.0\">{{hat") && has(&lo, "encoding=\"application/x-tex\">\\hat{x}<"));
    str_free(&lo);
    CHECK(str_has_free(tex_to_mathml(SV_LIT("\\underbrace{a}_{n}"), false), "<munder><munder><mrow>"));
    CHECK(str_has_free(tex_to_omml(SV_LIT("\\underbrace{a}_{n}"), SV_LIT("")), "<m:limLow><m:e><m:groupChr>"));
    Str *all[] = {&err, &part, &pptx_path, &pptx, &odp_path, &odp};
    for (size_t i = 0; i < COUNT(all); i++) str_free(all[i]);
    mepml_document_free(&doc);
}

static void org_doc(const char *org, MepmlDocument *out) {
    Str m = STR_INIT;
    mepml_from_org(sv_from_cstr(org), &m);
    parse_text(str_view(&m), out);
    str_free(&m);
}

// Org's own blocks and markers, read as Org reads them.
static void test_org_import(void) {
    // `#+begin_example` is Org's literal example block, not the example box
    // (which the Org export writes as `#+begin_box_example`): its lines
    // come back as a code block, `>` and all.
    {
        MepmlDocument d;
        org_doc("* H\n\n#+begin_example\n> Heading level 1\n>> Heading level 2\n#+end_example\n", &d);
        CHECK(d.blocks.len == 2);
        CHECK(d.blocks.items[1].kind == MEPML_BLOCK_CODE);
        CHECK(has(&d.blocks.items[1].code, "> Heading level 1\n>> Heading level 2"));
        Str md = STR_INIT;
        mepml_to_markdown(&d, &md);
        CHECK(has(&md, "```\n> Heading level 1\n>> Heading level 2\n```"));
        CHECK(!has(&md, "Example"));
        str_free(&md);
        mepml_document_free(&d);
    }
    {
        MepmlDocument d;
        org_doc("#+begin_box_example Two\nThe box.\n#+end_box_example\n", &d);
        CHECK(d.blocks.len != 0 && d.blocks.items[0].kind == MEPML_BLOCK_BOX_BEGIN && eq(&d.blocks.items[0].keyword, "example"));
        Str org = STR_INIT;
        mepml_to_org(&d, &org);
        CHECK(has(&org, "#+begin_box_example Two") && has(&org, "#+end_box_example"));
        CHECK(!has(&org, "#+begin_example"));
        str_free(&org);
        mepml_document_free(&d);
    }
    // `==verbatim==` is the verbatim `=verbatim=` (Org's rule: the body may
    // start with the marker), `~~x~~` likewise; `a == b` is prose.
    {
        MepmlDocument d;
        org_doc("Markers: =*bold*=, ==verbatim== and ~~code~~.\n", &d);
        CHECK(d.blocks.len == 1);
        int codes = 0;
        const MepmlInlines *ins = &d.blocks.items[0].inlines;
        for (size_t i = 0; i < ins->len; i++) {
            const MepmlInline *x = &ins->items[i];
            if (x->kind == MEPML_INLINE_VERBATIM) {
                ++codes;
                CHECK(eq(&x->text, "*bold*") || eq(&x->text, "=verbatim=") || eq(&x->text, "~code~"));
            }
        }
        CHECK(codes == 3);
        Str md = STR_INIT;
        mepml_to_markdown(&d, &md);
        CHECK(has(&md, "`=verbatim=`"));
        str_free(&md);
        MepmlDocument p;
        org_doc("if a == b and c == d then\n", &p);
        CHECK(p.blocks.len == 1 && count_kind(&p, MEPML_INLINE_VERBATIM) == 0);
        mepml_document_free(&p);
        mepml_document_free(&d);
    }
}

int main(void) {
    test_formats();
    test_escaping();
    test_org_import();
    test_notice();
    test_build();
    test_pictures();
    test_packages();
    test_presentation();
    test_presentation_math();
    test_reference();
    test_commands();
    Str x = temp("x");
    const StrView parent = path_dirname(str_view(&x));
    Str p = str_from(parent);
    fs_remove_all(str_cstr(&p));
    str_free(&p);
    str_free(&x);
    str_free(&g_temp_dir);
    printf("mepml convert tests passed\n");
    return 0;
}
