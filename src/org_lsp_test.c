// Windowless test for org_lsp.c -- the analysis half of mep's own
// org-mode language server (`mep-org-lsp`, src/org_lsp_server.c).
// Drives the pure functions directly: no process, no JSON-RPC client, no
// GL context. CHECK(), never assert(): the Release build strips assert()
// entirely.
//
// The diagnostic assertions are written against OrgLspDiag::code,
// never against message wording, so the messages stay free to improve
// without a test churn. Every case also asserts the *absence* of
// diagnostics where org is legal but looks suspicious -- false positives
// are what makes a linter get switched off, so they are tested as
// deliberately as the true ones.
#include "org_lsp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// A document's lines, written inline: `LINES("a", "b")` expands to the
// (array, count) pair every helper below takes.
#define LINES(...) (const char *const[]){__VA_ARGS__}, (sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))
#define NO_LINES NULL, 0

// Every result a helper returns lives until free_results() at the end of
// main, as the C++ temporaries lived until the end of their full
// expression -- so a check can call several helpers on the same line.
typedef struct Owned {
    void *p;
    void (*free_fn)(void *);
} Owned;
typedef ARRAY(Owned) OwnedArray;
static OwnedArray g_owned = ARRAY_INIT;

static void *keep(void *p, void (*free_fn)(void *)) {
    Owned o = {p, free_fn};
    array_push(&g_owned, o);
    return p;
}

static void free_results(void) {
    for (size_t k = g_owned.len; k-- > 0;) {
        g_owned.items[k].free_fn(g_owned.items[k].p);
        free(g_owned.items[k].p);
    }
    array_free(&g_owned);
}

static void *xcalloc1(size_t size) {
    void *p = calloc(1, size);
    if (!p) abort();
    return p;
}

static void free_diags(void *p) { org_lsp_diags_free(p); }
static void free_items(void *p) { org_lsp_items_free(p); }
static void free_hover(void *p) { org_lsp_hover_free(p); }
static void free_syms(void *p) { org_lsp_symbols_free(p); }
static void free_folds(void *p) { array_free((OrgLspFoldRangeArray *)p); }
static void free_loc(void *p) { org_lsp_location_free(p); }
typedef ARRAY(StrView) ViewArray;
static void free_views(void *p) { array_free((ViewArray *)p); }

static const StrView *views(const char *const *lines, size_t n) {
    ViewArray *v = keep(xcalloc1(sizeof *v), free_views);
    for (size_t k = 0; k < n; k++) array_push(v, sv_from_cstr(lines[k]));
    return v->items;
}

// Never touches the filesystem: every path-existence check is off, so the
// suite gives the same answers in any working directory.
static OrgLspOpts no_files(void) {
    OrgLspOpts opts;
    opts.doc_dir = sv_make("", 0);
    opts.check_files = false;
    return opts;
}

static const OrgLspDiagArray *lint(const char *const *lines, size_t n) {
    OrgLspDiagArray *d = keep(xcalloc1(sizeof *d), free_diags);
    const OrgLspOpts opts = no_files();
    org_lsp_diagnostics(views(lines, n), n, &opts, d);
    return d;
}

/** @brief Counts diagnostics carrying a given code. */
static size_t count_code(const OrgLspDiagArray *diags, const char *code) {
    size_t n = 0;
    for (size_t k = 0; k < diags->len; k++) {
        if (strcmp(diags->items[k].code, code) == 0) n++;
    }
    return n;
}

/** @brief Reports whether any diagnostic carries a given code. */
static bool has_code(const OrgLspDiagArray *diags, const char *code) { return count_code(diags, code) > 0; }

/** @brief Returns the first diagnostic carrying a given code, aborting the test if there is none. */
static const OrgLspDiag *find_code(const OrgLspDiagArray *diags, const char *code) {
    for (size_t k = 0; k < diags->len; k++) {
        if (strcmp(diags->items[k].code, code) == 0) return &diags->items[k];
    }
    check(false, code, __LINE__);
    return &diags->items[0];  // unreachable: check aborts
}

static bool msg_has(const OrgLspDiag *d, const char *needle) { return sv_find(str_view(&d->message), sv_from_cstr(needle), 0) != SV_NPOS; }

static const OrgLspItemArray *completions(const char *const *lines, size_t n, int line, int col) {
    OrgLspItemArray *items = keep(xcalloc1(sizeof *items), free_items);
    const OrgLspOpts opts = no_files();
    org_lsp_completions(views(lines, n), n, line, col, &opts, items);
    return items;
}

/** @brief Reports whether a completion list offers an item with exactly this insert text. */
static bool offers(const OrgLspItemArray *items, const char *insert_text) {
    for (size_t k = 0; k < items->len; k++) {
        if (sv_eq_cstr(str_view(&items->items[k].insert_text), insert_text)) return true;
    }
    return false;
}

/** @brief Completes at the end of the last line of `lines`. */
static const OrgLspItemArray *complete_at_end(const char *const *lines, size_t n) {
    const int row = (int)n - 1;
    return completions(lines, n, row, (int)strlen(lines[(size_t)row]));
}

static const OrgLspHoverResult *hover(const char *const *lines, size_t n, int line, int col) {
    OrgLspHoverResult *h = keep(xcalloc1(sizeof *h), free_hover);
    org_lsp_hover_init(h);
    org_lsp_hover(views(lines, n), n, line, col, h);
    return h;
}

static bool text_has(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS; }

static const OrgLspSymArray *symbols(const char *const *lines, size_t n) {
    OrgLspSymArray *s = keep(xcalloc1(sizeof *s), free_syms);
    org_lsp_symbols(views(lines, n), n, s);
    return s;
}

static const OrgLspFoldRangeArray *folds_of(const char *const *lines, size_t n) {
    OrgLspFoldRangeArray *f = keep(xcalloc1(sizeof *f), free_folds);
    org_lsp_folds(views(lines, n), n, f);
    return f;
}

static const OrgLspLoc *definition(const char *const *lines, size_t n, int line, int col) {
    OrgLspLoc *loc = keep(xcalloc1(sizeof *loc), free_loc);
    org_lsp_location_init(loc);
    const OrgLspOpts opts = no_files();
    org_lsp_definition(views(lines, n), n, line, col, &opts, loc);
    return loc;
}

static bool str_is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }

int main(void) {
    // ================= Diagnostics: block structure ===================

    // --- An unclosed block is reported at the line that opened it, not
    //     at the end of the file where it was discovered.
    {
        const OrgLspDiagArray *d = lint(LINES("#+begin_src python", "print(1)", "", "* Next headline"));
        CHECK(count_code(d, "unclosed-block") == 1);
        CHECK(find_code(d, "unclosed-block")->line == 0);
        CHECK(find_code(d, "unclosed-block")->severity == ORG_LSP_SEV_ERROR);
    }

    // --- A matched pair is silent, and the block's body is not linted as
    //     org (the `[[unclosed` and the impossible date inside it would
    //     both fire outside a literal block).
    {
        CHECK(lint(LINES("#+begin_src python", "x = '[[nope'  # <2026-13-45 Xyz>", "#+end_src"))->len == 0);
    }

    // --- Case is irrelevant to org and so to the matcher.
    {
        CHECK(lint(LINES("#+BEGIN_SRC sh", "ls", "#+end_src"))->len == 0);
    }

    // --- A mismatched closer, and an orphan closer.
    {
        const OrgLspDiagArray *d = lint(LINES("#+begin_quote", "hello", "#+end_example"));
        CHECK(has_code(d, "mismatched-end"));
        CHECK(find_code(d, "mismatched-end")->line == 2);
    }
    {
        CHECK(has_code(lint(LINES("text", "#+end_src")), "unmatched-end"));
        CHECK(find_code(lint(LINES("text", "#+end_src")), "unmatched-end")->line == 1);
    }

    // --- Nesting a source block inside a quote block is legal org.
    {
        CHECK(lint(LINES("#+begin_quote", "#+begin_src sh", "ls", "#+end_src", "#+end_quote"))->len == 0);
    }

    // --- A `#+end_src` *inside* an example block is literal text, not a
    //     closer -- so the example block is still the one that must end.
    {
        CHECK(lint(LINES("#+begin_example", "#+end_src", "#+end_example"))->len == 0);
    }

    // --- Dynamic blocks (`#+BEGIN:` ... `#+END:`) use their own syntax
    //     and get the same unclosed/orphan treatment.
    {
        CHECK(has_code(lint(LINES("#+BEGIN: clocktable :maxlevel 2", "| a |")), "unclosed-block"));
        CHECK(lint(LINES("#+BEGIN: clocktable :maxlevel 2", "| a |", "#+END:"))->len == 0);
        CHECK(has_code(lint(LINES("text", "#+END:")), "unmatched-end"));
    }

    // ================= Diagnostics: drawers ===========================

    {
        const OrgLspDiagArray *d = lint(LINES("* Task", ":PROPERTIES:", ":ID: abc", "* Other"));
        CHECK(count_code(d, "unclosed-drawer") == 1);
        CHECK(find_code(d, "unclosed-drawer")->line == 1);
    }
    {
        CHECK(lint(LINES("* Task", ":PROPERTIES:", ":ID: abc", ":END:"))->len == 0);
    }
    // A planning line may sit between the headline and its drawer.
    {
        CHECK(lint(LINES("* Task", "SCHEDULED: <2026-09-21 Mon>", ":PROPERTIES:", ":ID: abc", ":END:"))->len == 0);
    }
    // A property drawer that is not directly under its headline is inert.
    {
        CHECK(has_code(lint(LINES("* Task", "some body text", ":PROPERTIES:", ":ID: abc", ":END:")), "misplaced-properties"));
    }
    // Only `:NAME: value` lines belong in a property drawer.
    {
        const OrgLspDiagArray *d = lint(LINES("* Task", ":PROPERTIES:", "just prose", ":END:"));
        CHECK(has_code(d, "bad-property"));
        CHECK(find_code(d, "bad-property")->line == 2);
    }
    // A LOGBOOK drawer holds free text and is never shape-checked.
    {
        CHECK(lint(LINES("* Task", ":LOGBOOK:", "CLOCK: [2026-09-21 Mon 09:00]--[2026-09-21 Mon 10:30] =>  1:30", ":END:"))->len == 0);
    }
    {
        CHECK(has_code(lint(LINES("* Task", ":END:")), "unmatched-drawer-end"));
    }

    // ================= Diagnostics: timestamps ========================

    CHECK(lint(LINES("* Task", "SCHEDULED: <2026-09-21 Mon>"))->len == 0);
    CHECK(has_code(lint(LINES("<2026-13-01 Mon>")), "bad-date"));
    CHECK(has_code(lint(LINES("<2026-02-30 Mon>")), "bad-date"));
    // 2024 is a leap year, 2026 is not.
    CHECK(!has_code(lint(LINES("<2024-02-29 Thu>")), "bad-date"));
    CHECK(has_code(lint(LINES("<2026-02-29 Sun>")), "bad-date"));
    // 2026-09-21 really is a Monday.
    CHECK(!has_code(lint(LINES("<2026-09-21 Mon>")), "wrong-weekday"));
    CHECK(has_code(lint(LINES("<2026-09-21 Fri>")), "wrong-weekday"));
    // A localized weekday name is left alone rather than guessed at --
    // and not reported as a malformed repeater cookie either, which is
    // how it would otherwise reach the end of the token classifier.
    CHECK(lint(LINES("<2026-09-21 Mo>"))->len == 0);
    CHECK(lint(LINES("<2026-09-21 lun.>"))->len == 0);
    CHECK(lint(LINES("<2026-09-21 Mo 09:00 +1w>"))->len == 0);
    CHECK(has_code(lint(LINES("<2026-9-21 Mon>")), "unpadded-date"));
    CHECK(has_code(lint(LINES("<2026-09-21 Mon 25:00>")), "bad-time"));
    CHECK(has_code(lint(LINES("<2026-09-21 Mon 09:0x>")), "bad-time"));
    // One malformed time is one diagnostic, not two.
    CHECK(count_code(lint(LINES("<2026-09-21 Mon 25:00>")), "bad-time") == 1);
    CHECK(lint(LINES("<2026-09-21 Mon 09:00-10:30>"))->len == 0);
    CHECK(lint(LINES("<2026-09-21 Mon 09:00 +1w -2d>"))->len == 0);
    CHECK(lint(LINES("<2026-09-21 Mon .+1m>"))->len == 0);
    CHECK(has_code(lint(LINES("<2026-09-21 Mon frobnicate>")), "bad-timestamp-part"));
    // Inactive timestamps are checked the same way.
    CHECK(has_code(lint(LINES("[2026-02-30 Mon]")), "bad-date"));
    // The many other uses of brackets and angle brackets are not
    // timestamps and must never be reported on.
    CHECK(lint(LINES("- [ ] a checkbox", "- [X] done [1/2] [50%]", "<<a radio target>>", "a < b and c > d"))->len == 0);
    // ... nor is a timestamp shown inside verbatim markup, which org
    // treats as literal text.
    CHECK(lint(LINES("Write it as =<2026-13-45 Xyz>= in the file."))->len == 0);

    // ================= Diagnostics: links =============================

    {
        CHECK(lint(LINES("* Target headline", "", "See [[*Target headline]] and [[https://example.com][docs]]."))->len == 0);
    }
    CHECK(has_code(lint(LINES("broken [[*No such headline]]")), "unresolved-link"));
    CHECK(has_code(lint(LINES("broken [[#no-such-id]]")), "unresolved-link"));
    CHECK(has_code(lint(LINES("broken [[nothing-named-this]]")), "unresolved-link"));
    CHECK(has_code(lint(LINES("broken [[target")), "unclosed-link"));
    CHECK(has_code(lint(LINES("empty [[]]")), "empty-link"));
    // `#+NAME:`, `<<targets>>` and `:CUSTOM_ID:` all resolve a fuzzy link.
    {
        CHECK(lint(LINES("#+NAME: fig-one", "| a |", "", "<<anchor>>", "", "* H", ":PROPERTIES:", ":CUSTOM_ID: cid", ":END:",
                         "[[fig-one]] [[anchor]] [[#cid]]"))->len == 0);
    }
    // A macro target expands at export time, so it is never resolved.
    CHECK(!has_code(lint(LINES("[[{{{url}}}]]")), "unresolved-link"));
    // A duplicated `#+NAME:` silently shadows the second element.
    {
        CHECK(has_code(lint(LINES("#+NAME: t", "| a |", "", "#+NAME: t", "| b |")), "duplicate-name"));
    }

    // ================= Diagnostics: footnotes =========================

    CHECK(lint(LINES("Body text[fn:1].", "", "[fn:1] The note."))->len == 0);
    CHECK(has_code(lint(LINES("Body text[fn:missing].")), "undefined-footnote"));
    CHECK(has_code(lint(LINES("[fn:1] A note nobody cites.")), "unused-footnote"));
    CHECK(has_code(lint(LINES("x[fn:1]", "[fn:1] one", "[fn:1] two")), "duplicate-footnote"));
    // An inline definition both defines and references its label.
    CHECK(lint(LINES("Body[fn:label:the definition inline]."))->len == 0);

    // ================= Diagnostics: keywords ==========================

    CHECK(lint(LINES("#+TITLE: A document", "#+AUTHOR: Someone", "#+OPTIONS: toc:nil num:2"))->len == 0);
    {
        const OrgLspDiagArray *d = lint(LINES("#+TITEL: typo"));
        CHECK(has_code(d, "unknown-keyword"));
        // A near miss is a warning carrying the suggestion; something
        // unrecognizable is only a hint.
        CHECK(find_code(d, "unknown-keyword")->severity == ORG_LSP_SEV_WARNING);
        CHECK(msg_has(find_code(d, "unknown-keyword"), "TITLE"));
        CHECK(find_code(lint(LINES("#+ZZQQXX: whatever")), "unknown-keyword")->severity == ORG_LSP_SEV_HINT);
    }
    // Open-ended backend families are never called unknown.
    CHECK(lint(LINES("#+ATTR_HTML: :width 400", "#+LATEX_HEADER: \\usepackage{tikz}", "#+HTML: <hr>"))->len == 0);
    CHECK(has_code(lint(LINES("#+TITLE A document")), "keyword-no-colon"));
    // A plain `#` comment is not a malformed keyword.
    CHECK(lint(LINES("# just a comment"))->len == 0);

    // --- `#+TODO:` sequences.
    CHECK(lint(LINES("#+TODO: TODO NEXT(n) | DONE CANCELED(c@)"))->len == 0);
    CHECK(has_code(lint(LINES("#+TODO:")), "bad-todo-line"));
    CHECK(has_code(lint(LINES("#+TODO: TODO | DONE | EXTRA")), "bad-todo-line"));
    CHECK(has_code(lint(LINES("#+TODO: TO DO(x")), "bad-todo-line"));

    // --- `#+OPTIONS:` and `#+STARTUP:`.
    CHECK(lint(LINES("#+OPTIONS: ^:{} \\n:t |:t -:t"))->len == 0);
    CHECK(has_code(lint(LINES("#+OPTIONS: tocnil")), "bad-option"));
    CHECK(has_code(lint(LINES("#+OPTIONS: tock:nil")), "unknown-option"));
    CHECK(lint(LINES("#+STARTUP: overview indent inlineimages"))->len == 0);
    CHECK(has_code(lint(LINES("#+STARTUP: overvew")), "unknown-startup"));

    // ================= Diagnostics: source blocks =====================

    CHECK(lint(LINES("#+begin_src python :results output", "print(1)", "#+end_src"))->len == 0);
    CHECK(has_code(lint(LINES("#+begin_src", "x", "#+end_src")), "src-no-language"));
    {
        const OrgLspDiagArray *d = lint(LINES("#+begin_src pythn", "x", "#+end_src"));
        CHECK(has_code(d, "unknown-src-language"));
        CHECK(msg_has(find_code(d, "unknown-src-language"), "python"));
    }
    // A language babel cannot run but org still knows is not a typo.
    CHECK(!has_code(lint(LINES("#+begin_src emacs-lisp", "(+ 1 1)", "#+end_src")), "unknown-src-language"));
    // maxima moved the other way: it used to be one of those, and now
    // has a real backend of its own.
    CHECK(!has_code(lint(LINES("#+begin_src maxima", "integrate(x^2, x);", "#+end_src")), "unknown-src-language"));
    CHECK(!has_code(lint(LINES("#+begin_src gap", "Size(SymmetricGroup(4));", "#+end_src")), "unknown-src-language"));
    // gap's own header arguments are header arguments -- the linter's list
    // is language-agnostic, so they are accepted the way `:includes` and
    // `:main` already are.
    CHECK(lint(LINES("#+begin_src gap :screen-width 80 :packages no :memory 2g", "1+1;", "#+end_src"))->len == 0);
    CHECK(has_code(lint(LINES("#+begin_src gap :packages maybe", "1+1;", "#+end_src")), "unknown-header-value"));
    CHECK(has_code(lint(LINES("#+begin_src python :reslts output", "x", "#+end_src")), "unknown-header-arg"));
    CHECK(has_code(lint(LINES("#+begin_src python :results ouput", "x", "#+end_src")), "unknown-header-value"));
    CHECK(has_code(lint(LINES("#+begin_src python :var x", "x", "#+end_src")), "bad-var"));
    CHECK(lint(LINES("#+begin_src python :var x=1 :var y=\"a :b\" :exports both", "x", "#+end_src"))->len == 0);
    CHECK(has_code(lint(LINES("#+begin_export", "<hr>", "#+end_export")), "export-no-backend"));
    // `#+PROPERTY:` and `#+HEADER:` carry the same header arguments.
    CHECK(lint(LINES("#+PROPERTY: header-args:python :results output"))->len == 0);
    CHECK(has_code(lint(LINES("#+HEADER: :reslts output")), "unknown-header-arg"));

    // ================= Diagnostics: headlines =========================

    CHECK(lint(LINES("* One", "** Two", "*** Three"))->len == 0);
    CHECK(has_code(lint(LINES("* One", "*** Three")), "level-skip"));
    CHECK(has_code(lint(LINES("* TODO [#AB] Task")), "bad-priority"));
    CHECK(lint(LINES("* TODO [#A] Task :work:urgent:"))->len == 0);
    CHECK(has_code(lint(LINES("* Task :two words:")), "bad-tags"));
    CHECK(has_code(lint(LINES("* Task :work::urgent:")), "bad-tags"));
    // An ordinary headline that merely ends in a colon is not a tag list.
    CHECK(lint(LINES("* Consider the following:"))->len == 0);

    // ================= Diagnostics: planning lines ====================

    CHECK(lint(LINES("* Task", "DEADLINE: <2026-09-21 Mon>"))->len == 0);
    CHECK(has_code(lint(LINES("* Task", "", "DEADLINE: <2026-09-21 Mon>")), "misplaced-planning"));
    // Prose that merely starts with the word is left alone.
    CHECK(!has_code(lint(LINES("* Task", "", "DEADLINE: sometime next week")), "misplaced-planning"));

    // ================= Completion =====================================

    // --- `#+` opens the keyword and block vocabulary, matched
    //     case-insensitively and offered back in the case being typed.
    {
        const OrgLspItemArray *items = complete_at_end(LINES("#+TI"));
        CHECK(offers(items, "TITLE:"));
        CHECK(!offers(items, "title:"));
        CHECK(items->items[0].replace_start == 2 && items->items[0].replace_end == 4);
    }
    CHECK(offers(complete_at_end(LINES("#+ti")), "title:"));
    CHECK(offers(complete_at_end(LINES("#+beg")), "begin_src"));
    CHECK(offers(complete_at_end(LINES("#+BEG")), "BEGIN_SRC"));

    // --- Inside an open block, the closer that matches it is offered.
    {
        const OrgLspItemArray *items = complete_at_end(LINES("#+begin_quote", "text", "#+en"));
        CHECK(offers(items, "end_quote"));
        CHECK(str_is(&items->items[0].insert_text, "end_quote"));  // ranked first
    }

    // --- Source-block languages, header-argument names and values.
    CHECK(offers(complete_at_end(LINES("#+begin_src py")), "python"));
    CHECK(offers(complete_at_end(LINES("#+begin_src python :res")), "results"));
    CHECK(offers(complete_at_end(LINES("#+begin_src python :results ou")), "output"));
    CHECK(offers(complete_at_end(LINES("#+begin_src python :exports bo")), "both"));
    CHECK(offers(complete_at_end(LINES("#+begin_export ht")), "html"));

    // --- Export options and startup words.
    CHECK(offers(complete_at_end(LINES("#+OPTIONS: to")), "toc:"));
    CHECK(offers(complete_at_end(LINES("#+STARTUP: ind")), "indent"));

    // --- Inside a source block nothing org-shaped is offered: mep bridges
    //     that text to a real server for the block's own language.
    CHECK(completions(LINES("#+begin_src python", "#+ti", "#+end_src"), 1, 4)->len == 0);

    // --- Link targets: headlines, names, radio targets, custom ids and
    //     the scheme prefixes.
    {
        CHECK(offers(complete_at_end(LINES("* Target headline", "#+NAME: fig-one", "| a |", "", "[[fig")), "fig-one"));
    }
    {
        CHECK(offers(complete_at_end(LINES("* Target headline", "", "[[*Tar")), "Target headline"));
    }
    CHECK(offers(complete_at_end(LINES("[[fi")), "file:"));

    // --- TODO keywords, priorities and tags on a headline.
    {
        CHECK(offers(complete_at_end(LINES("#+TODO: TODO NEXT | DONE", "", "* NE")), "NEXT"));
    }
    {
        CHECK(offers(complete_at_end(LINES("* Task :work:", "", "* Other :wo")), "work:"));
    }

    // --- Property names inside a `:PROPERTIES:` drawer.
    {
        CHECK(offers(complete_at_end(LINES("* Task", ":PROPERTIES:", ":CUST")), "CUSTOM_ID:"));
    }

    // --- Planning keywords directly under a headline.
    CHECK(offers(complete_at_end(LINES("* Task", "SCHED")), "SCHEDULED:"));

    // --- Org entities after a backslash.
    CHECK(offers(complete_at_end(LINES("An \\alph")), "alpha"));

    // --- Footnote labels after `[fn:`.
    CHECK(offers(complete_at_end(LINES("[fn:note] A note.", "", "Referenced[fn:no")), "note"));

    // --- Every candidate replaces exactly the typed word and nothing
    //     wider: mep's client splices over that span and ignores
    //     textEdit, so a range reaching back over the `#+` would
    //     duplicate it.
    {
        const OrgLspItemArray *items = complete_at_end(LINES("  #+begin_sr"));
        CHECK(items->len != 0);
        for (size_t k = 0; k < items->len; k++) {
            const OrgLspItem *it = &items->items[k];
            CHECK(it->replace_start == 4 && it->replace_end == 12);
            CHECK(sv_find_char(str_view(&it->insert_text), '\n', 0) == SV_NPOS);
            CHECK(sv_starts_with(str_view(&it->insert_text), SV_LIT("begin_sr")));
        }
    }

    // ================= Hover ==========================================

    {
        const OrgLspHoverResult *h = hover(LINES("#+TITLE: A document"), 0, 4);
        CHECK(h->found && text_has(&h->text, "title"));
    }
    {
        const OrgLspHoverResult *h = hover(LINES("* Task", "SCHEDULED: <2026-09-21 Mon>"), 1, 15);
        CHECK(h->found && text_has(&h->text, "Monday"));
    }
    {
        const OrgLspHoverResult *h = hover(LINES("#+begin_src python :results output", "x", "#+end_src"), 0, 21);
        CHECK(h->found && text_has(&h->text, "results"));
    }
    {
        // A language tag hovers as what mep will actually run it with.
        const OrgLspHoverResult *h = hover(LINES("#+begin_src maxima", "1+1;", "#+end_src"), 0, 14);
        CHECK(h->found && text_has(&h->text, "Runs with maxima"));
    }
    {
        const OrgLspHoverResult *h = hover(LINES("#+begin_src gap", "1+1;", "#+end_src"), 0, 13);
        CHECK(h->found && text_has(&h->text, "Runs with gap"));
    }
    {
        const OrgLspHoverResult *h = hover(LINES("An \\alpha particle"), 0, 5);
        CHECK(h->found && text_has(&h->text, "alpha"));
    }
    {
        const OrgLspHoverResult *h = hover(LINES("* TODO [#A] Task :work:"), 0, 14);
        CHECK(h->found && text_has(&h->text, "TODO") && text_has(&h->text, "work"));
    }
    // Nothing under the cursor means no hover, not an empty one.
    CHECK(!hover(LINES("plain prose"), 0, 3)->found);

    // ================= Document symbols ===============================

    {
        static const char *const src[] = {"* One", "body", "** Two", "*** Three", "* Four"};
        const OrgLspSymArray *syms = symbols(src, sizeof src / sizeof src[0]);
        const OrgLspSym *s = syms->items;
        CHECK(syms->len == 4);
        CHECK(str_is(&s[0].name, "One") && s[0].parent == -1);
        CHECK(str_is(&s[1].name, "Two") && s[1].parent == 0);
        CHECK(str_is(&s[2].name, "Three") && s[2].parent == 1);
        CHECK(str_is(&s[3].name, "Four") && s[3].parent == -1);
        CHECK(s[0].line_start == 0 && s[0].line_end == 3);
        // selectionRange points at the title text itself.
        CHECK(sv_eq_cstr(sv_sub(sv_from_cstr(src[0]), (size_t)s[0].sel_col_start, (size_t)(s[0].sel_col_end - s[0].sel_col_start)), "One"));
    }
    {
        const OrgLspSymArray *syms = symbols(LINES("* TODO [#A] Task :work:"));
        CHECK(syms->len == 1 && str_is(&syms->items[0].name, "Task"));
        CHECK(text_has(&syms->items[0].detail, "TODO"));
    }

    // ================= Folding ========================================

    {
        const OrgLspFoldRangeArray *folds = folds_of(LINES("* One", "#+begin_src sh", "ls", "#+end_src", "* Two"));
        bool headline = false, block = false;
        for (size_t k = 0; k < folds->len; k++) {
            const OrgLspFoldRange *f = &folds->items[k];
            if (f->start_line == 0 && f->end_line == 3) headline = true;
            if (f->start_line == 1 && f->end_line == 3) block = true;
        }
        CHECK(headline && block);
    }

    // ================= Definition =====================================

    {
        const OrgLspLoc *loc = definition(LINES("* Target headline", "", "[[*Target headline]]"), 2, 5);
        CHECK(loc->found && loc->path.len == 0 && loc->line == 0);
    }
    {
        const OrgLspLoc *loc = definition(LINES("#+NAME: fig", "| a |", "", "[[fig]]"), 3, 3);
        CHECK(loc->found && loc->line == 0);
    }
    {
        const OrgLspLoc *loc = definition(LINES("* H", ":PROPERTIES:", ":CUSTOM_ID: cid", ":END:", "[[#cid]]"), 4, 4);
        CHECK(loc->found && loc->line == 0);
    }
    {
        const OrgLspLoc *loc = definition(LINES("see <<anchor>> here", "[[anchor]]"), 1, 4);
        CHECK(loc->found && loc->line == 0 && loc->col == 4);
    }
    // An external link has no definition to jump to.
    CHECK(!definition(LINES("[[https://example.com]]"), 0, 5)->found);

    // ================= Robustness =====================================

    // Empty and degenerate documents must not crash or invent findings.
    CHECK(lint(NO_LINES)->len == 0);
    CHECK(lint(LINES(""))->len == 0);
    CHECK(completions(NO_LINES, 0, 0)->len == 0);
    CHECK(completions(LINES("abc"), 5, 99)->len == 0);
    CHECK(!hover(LINES("abc"), -1, 0)->found);
    CHECK(!definition(LINES("abc"), 0, 99)->found);
    // A column past the end of the line clamps rather than reading past it.
    CHECK(completions(LINES("#+TI"), 0, 99)->len > 0);
    // Truncated markup of every kind on one page: the assertion is
    // simply that this returns (each scanner stops at end of line rather
    // than reading past it) -- what it finds there is not interesting.
    lint(LINES("#+", "#+begin_", "#+end_", "[[", "[[a][", "[fn:", "<2026-", "<2026-09-", ":", ":X", "*", "**", "\\",
               "#+begin_src", "#+OPTIONS:", "#+TODO: |", "=unclosed", "<<"));
    for (int c = 0; c <= 12; c++) {
        completions(LINES("#+begin_src py :results"), 0, c);
        hover(LINES("#+begin_src py :results"), 0, c);
    }

    free_results();
    printf("org-lsp tests passed\n");
    return 0;
}
