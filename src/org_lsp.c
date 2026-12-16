// mep's own org-mode language server, analysis half (see org_lsp.h for
// the scope statement and position conventions; org_lsp_server.c is the
// JSON-RPC wire half that turns these functions into the `mep-org-lsp`
// binary).
//
// Everything here is one of three shapes:
//   1. a small matcher over a single line (MatchBlock, MatchKeyword,
//      ScanTimestampSpans, ...),
//   2. ScanStructure, the one stateful pass that walks the document
//      keeping an open-block stack and an open-drawer marker -- both the
//      linter and the completer need to know "is this line inside a
//      #+begin_src" and neither should re-derive it, and
//   3. the public entry points, which compose 1 and 2.
//
// Nothing here parses org into an element tree. That is deliberate: the
// checks worth having are all local ("this end doesn't match that begin",
// "this date has a month 13", "this link never closes"), and a real
// parser would have to take a position on every ambiguity org resolves by
// context, turning a linter that is quiet when unsure into one that is
// confidently wrong.

#include "org_lsp.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/sort.h"
#include "org_doc.h"

// --- Tiny string helpers ----------------------------------------------

static StrView V(const Str *s) { return str_view(s); }
static bool eq_lit(StrView s, const char *lit) { return sv_eq(s, sv_from_cstr(lit)); }
static StrView EMPTY(void) { return sv_make("", 0); }

/** @brief Lowercases an ASCII string (org keyword/block names are ASCII by construction). */
static void LowerInto(StrView s, Str *out) {
    str_set(out, s);
    for (size_t i = 0; i < out->len; i++) out->ptr[i] = (char)tolower((unsigned char)out->ptr[i]);
}

/** @brief Uppercases an ASCII string. */
static void UpperInto(StrView s, Str *out) {
    str_set(out, s);
    for (size_t i = 0; i < out->len; i++) out->ptr[i] = (char)toupper((unsigned char)out->ptr[i]);
}

/** @brief Returns the byte offset of the first non-space/tab character, or the string length. */
static size_t IndentEnd(StrView s) {
    size_t i = 0;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) i++;
    return i;
}

/** @brief Reports whether a string is entirely spaces and tabs (or empty) from `from` on. */
static bool AllBlank(StrView s, size_t from) {
    for (size_t i = from; i < s.len; i++) {
        if (s.ptr[i] != ' ' && s.ptr[i] != '\t') return false;
    }
    return true;
}

/** @brief Trims leading and trailing spaces/tabs. */
static StrView Trim(StrView s) {
    size_t b = IndentEnd(s);
    size_t e = s.len;
    while (e > b && (s.ptr[e - 1] == ' ' || s.ptr[e - 1] == '\t')) e--;
    return sv_sub(s, b, e - b);
}

/** @brief Case-insensitive equality for ASCII strings (both sides tolower'd, as Lower(a) == Lower(b) was). */
static bool IEq(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++) {
        if ((char)tolower((unsigned char)a.ptr[i]) != (char)tolower((unsigned char)b.ptr[i])) return false;
    }
    return true;
}
static bool IEqc(StrView a, const char *b) { return IEq(a, sv_from_cstr(b)); }

/** @brief Reports whether `s` starts with `p`, case-insensitively. */
static bool IStartsWith(StrView s, const char *p) {
    const StrView pv = sv_from_cstr(p);
    return s.len >= pv.len && IEq(sv_make(s.ptr, pv.len), pv);
}

/** @brief Word characters for the alnum/underscore prefix scan mep's completion client uses. */
static bool IsWordChar(char c) { return isalnum((unsigned char)c) != 0 || c == '_'; }

static bool KeyChar(char c) { return isalnum((unsigned char)c) != 0 || c == '_' || c == '-'; }

/** @brief Appends decimal digits as std::to_string(std::stoi(digits)) wrote them: leading zeros dropped. */
static void AppendDigits(Str *out, StrView digits) {
    size_t i = 0;
    while (i + 1 < digits.len && digits.ptr[i] == '0') i++;
    str_append(out, sv_tail(digits, i));
}

/** @brief The value of an all-digit string, saturating past INT_MAX (std::stoi threw there). */
static long long DigitsValue(StrView digits) {
    long long v = 0;
    for (size_t i = 0; i < digits.len; i++) {
        v = v * 10 + (digits.ptr[i] - '0');
        if (v > INT_MAX) return (long long)INT_MAX + 1;
    }
    return v;
}

// Levenshtein distance, capped: only ever used to decide "is this
// unknown keyword within typo distance of a real one", so anything past
// `limit` is indistinguishable from "not close" and the early-out keeps
// a document full of custom keywords from paying for a full matrix
// against the whole vocabulary.
/** @brief Edit distance between two strings, saturating at `limit + 1`. */
static int EditDistance(StrView a, StrView b, int limit) {
    const size_t n = a.len, m = b.len;
    if (sv_eq(a, b)) return 0;
    if (n > m + (size_t)limit || m > n + (size_t)limit) return limit + 1;
    int *prev = (int *)malloc((m + 1) * sizeof *prev);
    int *cur = (int *)malloc((m + 1) * sizeof *cur);
    for (size_t j = 0; j <= m; j++) prev[j] = (int)j;
    int result = -1;
    for (size_t i = 1; i <= n && result < 0; i++) {
        cur[0] = (int)i;
        int row_best = cur[0];
        for (size_t j = 1; j <= m; j++) {
            int cost = a.ptr[i - 1] == b.ptr[j - 1] ? 0 : 1;
            int v = prev[j] + 1;
            if (cur[j - 1] + 1 < v) v = cur[j - 1] + 1;
            if (prev[j - 1] + cost < v) v = prev[j - 1] + cost;
            cur[j] = v;
            if (cur[j] < row_best) row_best = cur[j];
        }
        if (row_best > limit) {
            result = limit + 1;
            break;
        }
        int *t = prev;
        prev = cur;
        cur = t;
    }
    if (result < 0) result = prev[m];
    free(prev);
    free(cur);
    return result;
}

// A set of strings, iterated in key order (std::set<std::string>).
typedef struct StrSet {
    StrMap m;
} StrSet;

static void set_init(StrSet *s) { strmap_init(&s->m, 1); }
static void set_free(StrSet *s) { strmap_free(&s->m); }
static void set_add(StrSet *s, StrView v) { (void)strmap_put(&s->m, v, NULL); }
static bool set_has(const StrSet *s, StrView v) { return strmap_has(&s->m, v); }
/** @brief The members in key order (views into the set); free() the result. */
static StrView *set_sorted(const StrSet *s, size_t *n) {
    *n = strmap_len(&s->m);
    StrView *out = (StrView *)malloc((*n ? *n : 1) * sizeof *out);
    size_t *order = strmap_sorted_order(&s->m);
    for (size_t i = 0; i < *n; i++) out[i] = strmap_key_at(&s->m, order[i]);
    free(order);
    return out;
}

// --- Vocabulary -------------------------------------------------------
//
// Every table below is {name, detail, doc}: `detail` is the short
// right-hand annotation a completion list shows, `doc` the sentence hover
// and the completion side panel show. Kept as plain data (and exposed
// through org_lsp.h) so the linter's "did you mean" suggestions, the
// completer's candidate list and hover all answer from one source rather
// than three lists that drift apart.
static const OrgLspVocabEntry kKeywords[] = {
    {"TITLE", "document title", "The exported document's title."},
    {"SUBTITLE", "document subtitle", "A subtitle, rendered under the title by exporters that support one."},
    {"AUTHOR", "author name", "The author line of the exported document."},
    {"EMAIL", "author email", "The author's email address, exported alongside AUTHOR."},
    {"DATE", "document date", "The document's date; may be a timestamp or free text."},
    {"DESCRIPTION", "export description", "Long description, exported as HTML meta description / LaTeX abstract material."},
    {"KEYWORDS", "export keywords", "Comma-separated keywords, exported as an HTML meta keywords tag."},
    {"LANGUAGE", "export language", "Language code (e.g. `en`) selecting the exporter's own fixed strings."},
    {"OPTIONS", "export switches", "Space-separated `key:value` export switches, e.g. `toc:nil num:2`."},
    {"STARTUP", "visibility/behavior", "Space-separated words applied when the file is opened, e.g. `overview indent`."},
    {"FILETAGS", "inherited tags", "Tags inherited by every headline in the file, written `:tag1:tag2:`."},
    {"TAGS", "tag completion set", "Declares the file's tag vocabulary (and optional mutually exclusive groups)."},
    {"TODO", "workflow keywords", "The file's TODO keyword sequence, e.g. `TODO NEXT | DONE CANCELED`."},
    {"SEQ_TODO", "sequential workflow", "Like TODO, explicitly declaring a sequential workflow."},
    {"TYP_TODO", "type workflow", "Like TODO, but the keywords are types rather than a sequence."},
    {"PRIORITIES", "highest/lowest/default", "Three letters: the highest, lowest and default priority cookie."},
    {"CATEGORY", "agenda category", "Category shown for this file's entries in the agenda."},
    {"COLUMNS", "column view format", "The default column-view format string for this file."},
    {"CONSTANTS", "table constants", "`name=value` pairs usable as `$name` inside table formulas."},
    {"DRAWERS", "extra drawer names", "Additional drawer names this file uses beyond the built-in ones."},
    {"LINK", "link abbreviation", "Defines a link abbreviation, e.g. `#+LINK: gh https://github.com/%s`."},
    {"MACRO", "macro definition", "Defines a `{{{name}}}` macro expanded at export time."},
    {"NAME", "element name", "Names the element that follows, so `[[name]]` and `#+CALL:` can refer to it."},
    {"CAPTION", "element caption", "Caption for the following table, figure or block."},
    {"HEADER", "block header args", "Header arguments applied to the single block that follows."},
    {"PROPERTY", "file-wide property", "Sets a file-wide property, e.g. `#+PROPERTY: header-args:python :results output`."},
    {"RESULTS", "babel results marker", "Marks the output of the preceding named source block."},
    {"CALL", "call a named block", "Evaluates a named source block, e.g. `#+CALL: build(target=\"all\")`."},
    {"SETUPFILE", "shared settings file", "Path or URL of another org file whose keywords are read in here."},
    {"INCLUDE", "include a file", "Splices another file into the export, e.g. `#+INCLUDE: \"part.org\" :lines \"5-10\"`."},
    {"BIND", "export-time variable", "Binds an Emacs variable during export (only honored when org-export-allow-bind-keywords is on)."},
    {"ARCHIVE", "archive location", "Default target location for archived subtrees in this file."},
    {"SELECT_TAGS", "export selection", "Tags whose subtrees are exported when any of them is present."},
    {"EXCLUDE_TAGS", "export exclusion", "Tags whose subtrees are never exported."},
    {"CREATOR", "creator line", "Overrides the \"created with\" line exporters emit."},
    {"TBLFM", "table formula", "Column/field formulas for the table immediately above."},
    {"PLOT", "table plot options", "Plotting parameters for the table immediately above."},
    {"TOC", "inline table of contents", "Inserts a table of contents at this point, e.g. `#+TOC: headlines 2`."},
    {"BIBLIOGRAPHY", "citation sources", "Bibliography file(s) for org-cite."},
    {"CITE_EXPORT", "citation style", "Citation processor and style for org-cite."},
    {"PRINT_BIBLIOGRAPHY", "render bibliography", "Renders the bibliography at this point."},
    {"MATHJAX", "MathJax options", "MathJax configuration for the HTML exporter."},
    {"INFOJS_OPT", "org-info.js options", "Options for the HTML exporter's org-info.js viewer."},
    {"LATEX_HEADER", "LaTeX preamble line", "A line added to the LaTeX preamble."},
    {"LATEX_HEADER_EXTRA", "extra LaTeX preamble", "Like LATEX_HEADER, but excluded from the `beamer`/`latex` class defaults."},
    {"LATEX_CLASS", "LaTeX document class", "Selects a class from org-latex-classes, e.g. `article`."},
    {"LATEX_CLASS_OPTIONS", "class options", "Options appended to `\\documentclass`, e.g. `[11pt,a4paper]`."},
    {"LATEX_COMPILER", "pdflatex/xelatex/lualatex", "Which LaTeX compiler the exporter should invoke."},
    {"HTML_HEAD", "HTML <head> line", "A line inserted into the exported HTML `<head>`."},
    {"HTML_HEAD_EXTRA", "extra HTML <head>", "Like HTML_HEAD, appended after it."},
    {"HTML_DOCTYPE", "HTML doctype", "The doctype the HTML exporter emits, e.g. `html5`."},
    {"HTML_CONTAINER", "HTML section element", "The element wrapping each exported section, e.g. `div`."},
    {"HTML_LINK_UP", "\"up\" link", "URL for the exported page's \"up\" navigation link."},
    {"HTML_LINK_HOME", "\"home\" link", "URL for the exported page's \"home\" navigation link."},
    {"BEAMER_HEADER", "Beamer preamble line", "A line added to the Beamer preamble."},
    {"BEAMER_THEME", "Beamer theme", "The Beamer outer theme, e.g. `Madrid`."},
    {"BEAMER_FONT_THEME", "Beamer font theme", "The Beamer font theme."},
    {"BEAMER_COLOR_THEME", "Beamer color theme", "The Beamer color theme."},
    {"BEAMER_INNER_THEME", "Beamer inner theme", "The Beamer inner theme."},
    {"BEAMER_OUTER_THEME", "Beamer outer theme", "The Beamer outer theme."},
    {"ODT_STYLES_FILE", "ODT styles", "Styles file used by the ODT exporter."},
    {"TEXINFO_CLASS", "Texinfo class", "Selects a class from org-texinfo-classes."},
    {"TEXINFO_FILENAME", "Texinfo output name", "Output file name for the Texinfo exporter."},
    {"TEXINFO_HEADER", "Texinfo preamble line", "A line added to the Texinfo preamble."},
    // Raw backend lines: everything after the colon is passed straight
    // through to that one exporter and ignored by every other.
    {"LATEX", "raw LaTeX", "A line of raw LaTeX, emitted only by the LaTeX exporter."},
    {"HTML", "raw HTML", "A line of raw HTML, emitted only by the HTML exporter."},
    {"ASCII", "raw ASCII", "A line of raw text, emitted only by the ASCII exporter."},
    {"BEAMER", "raw Beamer", "A line of raw LaTeX, emitted only by the Beamer exporter."},
    {"TEXINFO", "raw Texinfo", "A line of raw Texinfo, emitted only by the Texinfo exporter."},
    {"ODT", "raw ODT", "A line of raw ODT XML, emitted only by the ODT exporter."},
    {"MAN", "raw man", "A line of raw roff, emitted only by the man exporter."},
    {"MD", "raw Markdown", "A line of raw Markdown, emitted only by the Markdown exporter."},
    // Dynamic blocks: `#+BEGIN: clocktable :maxlevel 2` ... `#+END:`,
    // whose body is regenerated by a named writer function. Note the
    // colon directly after BEGIN/END -- unlike `#+begin_src` these are
    // keyword lines, which is why they live in this table.
    {"BEGIN", "dynamic block", "Opens a dynamic block: `#+BEGIN: name :args` ... `#+END:`."},
    {"END", "dynamic block end", "Closes the dynamic block opened by the nearest `#+BEGIN:`."},
};

// Keyword *prefixes* that are open-ended by design: any `#+ATTR_<backend>:`
// or `#+<BACKEND>_...:` is legitimate, so an unknown-keyword warning must
// not fire on one. Checked before the did-you-mean pass.
static const char *const kKeywordPrefixes[] = {"ATTR_",  "EXPORT_", "LATEX_", "HTML_",  "BEAMER_", "TEXINFO_",
                                        "ODT_",   "ASCII_",  "MD_",    "MAN_",   "KINDLE_", "EPUB_",
                                        "KOMA_",  "ORG_",    "RSS_",   "HUGO_",  "JEKYLL_", "DOCBOOK_"};

static const OrgLspVocabEntry kBlocks[] = {
    {"src", "source code", "A source block: `#+begin_src LANG :args` ... `#+end_src`. Babel evaluates it."},
    {"example", "literal example", "Literal text, exported verbatim and never parsed as org markup."},
    {"quote", "block quote", "A quotation, exported as a block quote."},
    {"verse", "poetry/verse", "Line breaks and leading whitespace are preserved."},
    {"center", "centered text", "Contents are centered by exporters that support it."},
    {"comment", "not exported", "Contents are dropped entirely at export time."},
    {"export", "raw backend text", "Raw text passed straight to one backend: `#+begin_export html`."},
    {"verbatim", "verbatim text", "Literal text, like `example`, kept for compatibility."},
    {"abstract", "abstract", "A special block exporters may render as the document abstract."},
    {"proof", "special block", "A special block; exporters wrap it in an environment of the same name."},
    {"theorem", "special block", "A special block; exporters wrap it in an environment of the same name."},
    {"definition", "special block", "A special block; exporters wrap it in an environment of the same name."},
    {"remark", "special block", "A special block; exporters wrap it in an environment of the same name."},
    {"note", "special block", "A special block; exporters wrap it in an environment of the same name."},
    {"warning", "special block", "A special block; exporters wrap it in an environment of the same name."},
    {"aside", "special block", "A special block; exporters wrap it in an environment of the same name."},
};

// Blocks whose contents org never parses as org markup. Everything the
// linter does inside a document (links, timestamps, footnotes, nested
// blocks, drawers) is suppressed within these.
static bool IsLiteralBlock(StrView lower_name) {
    return eq_lit(lower_name, "src") || eq_lit(lower_name, "example") || eq_lit(lower_name, "export") ||
           eq_lit(lower_name, "comment") || eq_lit(lower_name, "verbatim");
}

static const OrgLspVocabEntry kHeaderArgs[] = {
    {"results", "value|output + format", "How to collect and format the block's output, e.g. `:results output verbatim`."},
    {"exports", "code|results|both|none", "What export includes for this block."},
    {"session", "named session", "Run in a persistent named session rather than a one-shot process."},
    {"var", "name=value", "Binds a variable inside the block; repeatable."},
    {"file", "output path", "Write the result to this file and link to it."},
    {"file-desc", "link description", "Description used for the `:file` link."},
    {"output-dir", "directory", "Directory the `:file` result is written into."},
    {"dir", "working directory", "Directory the block runs in."},
    {"tangle", "no|yes|path", "Whether (and where) `org-babel-tangle` writes this block."},
    {"mkdirp", "yes|no", "Create missing parent directories when tangling."},
    {"comments", "no|link|yes|org|both|noweb", "Comment style inserted around tangled code."},
    {"padline", "yes|no", "Insert a blank line around tangled blocks."},
    {"shebang", "#!/bin/sh", "Shebang line prepended to the tangled file (which is then made executable)."},
    {"noweb", "no|yes|tangle|no-export|strip-export|eval", "When `<<name>>` noweb references are expanded."},
    {"noweb-ref", "reference name", "Name this block answers to when referenced by noweb syntax."},
    {"noweb-sep", "separator", "String joining multiple blocks sharing one noweb-ref."},
    {"cache", "no|yes", "Skip re-evaluation while the block and its inputs are unchanged."},
    {"eval", "never|query|no-export|never-export|query-export", "Restricts when the block may be evaluated."},
    {"hlines", "no|yes", "Whether horizontal table rules are passed through to the block."},
    {"colnames", "no|yes|nil", "Whether the first table row is treated as column names."},
    {"rownames", "no|yes", "Whether the first table column is treated as row names."},
    {"sep", "field separator", "Field separator used when reading a table result."},
    {"wrap", "block name", "Wraps the result in `#+begin_<name>` ... `#+end_<name>`."},
    {"post", "post-processing", "A babel call applied to this block's result before insertion."},
    {"prologue", "code prefix", "Raw code prepended to the block body before evaluation."},
    {"epilogue", "code suffix", "Raw code appended to the block body before evaluation."},
    {"main", "yes|no", "mep extension: whether to wrap the body in a generated `main` for compiled languages."},
    {"flags", "compiler flags", "Extra flags passed to the compiler for a compiled-language block."},
    {"includes", "#include lines", "Extra include directives for a C/C++ block."},
    {"cmdline", "program arguments", "Arguments appended to the program invocation."},
    {"cmd", "shell command", "mep extension: the shell command that runs the block; {file} is its source, {bin} a temp program path, {dir} the run directory, {exe} the interpreter."},
    {"nix-shell", "packages|file.nix|yes|flake#shell", "mep extension: run the block (and its compile) inside nix-shell -p <packages>, the named shell.nix, or a flake dev shell (nix develop .#name)."},
    {"stdin", "stdin text", "Text fed to the block's standard input."},
    {"screen-width", "columns", "Width GAP displays values at before wrapping them (mep's `gap` backend)."},
    {"memory", "workspace limit", "Size a `gap` block's workspace will not grow past, e.g. `2g` (mep's `gap` backend)."},
    {"packages", "yes|no", "Whether a `gap` block autoloads GAP's packages (mep's `gap` backend)."},
};

// Enumerated header-argument values, for both completion and the
// "unknown value" warning. A key absent here takes free-form values and
// is never value-checked.
typedef struct HeaderArgValueSet {
    const char *key;
    const char *const *values;  // NULL-terminated
} HeaderArgValueSet;

static const char *const kValues_results[] = {"value", "output", "table", "vector", "list", "scalar", "verbatim", "file", "link", "graphics", "raw", "html", "latex", "code", "pp", "drawer", "org", "replace", "silent", "none", "append", "prepend", NULL};
static const char *const kValues_exports[] = {"code", "results", "both", "none", NULL};
static const char *const kValues_cache[] = {"no", "yes", NULL};
static const char *const kValues_hlines[] = {"no", "yes", NULL};
static const char *const kValues_colnames[] = {"no", "yes", "nil", NULL};
static const char *const kValues_rownames[] = {"no", "yes", NULL};
static const char *const kValues_padline[] = {"yes", "no", NULL};
static const char *const kValues_mkdirp[] = {"yes", "no", NULL};
static const char *const kValues_main[] = {"yes", "no", NULL};
static const char *const kValues_packages[] = {"yes", "no", NULL};
static const char *const kValues_noweb[] = {"no", "yes", "tangle", "no-export", "strip-export", "eval", NULL};
static const char *const kValues_eval[] = {"never", "query", "no-export", "never-export", "query-export", "yes", "no", NULL};
static const char *const kValues_comments[] = {"no", "link", "yes", "org", "both", "noweb", NULL};

// Sorted by key, as the std::map it replaces iterated (lookups only).
static const HeaderArgValueSet kHeaderArgValues[] = {
    {"cache", kValues_cache},
    {"colnames", kValues_colnames},
    {"comments", kValues_comments},
    {"eval", kValues_eval},
    {"exports", kValues_exports},
    {"hlines", kValues_hlines},
    {"main", kValues_main},
    {"mkdirp", kValues_mkdirp},
    {"noweb", kValues_noweb},
    {"packages", kValues_packages},
    {"padline", kValues_padline},
    {"results", kValues_results},
    {"rownames", kValues_rownames},
};

static const OrgLspVocabEntry kOptions[] = {
    {"toc:", "nil | N | t", "Table of contents: `nil` for none, a number for a depth limit."},
    {"num:", "nil | N | t", "Section numbering, optionally limited to a depth."},
    {"H:", "N", "Headline levels exported as sections rather than list items."},
    {"author:", "t | nil", "Include the author line."},
    {"email:", "t | nil", "Include the email address."},
    {"date:", "t | nil", "Include the date line."},
    {"creator:", "t | nil", "Include the \"created with\" line."},
    {"timestamp:", "t | nil", "Include the export timestamp."},
    {"title:", "t | nil", "Include the title."},
    {"todo:", "t | nil", "Export TODO keywords."},
    {"tags:", "t | nil | not-in-toc", "Export headline tags."},
    {"pri:", "t | nil", "Export priority cookies."},
    {"tasks:", "t | nil | todo | done | LIST", "Which TODO entries to export."},
    {"stat:", "t | nil", "Export `[1/3]` statistics cookies."},
    {"prop:", "t | nil | LIST", "Export property drawers."},
    {"d:", "t | nil | LIST", "Export drawers."},
    {"f:", "t | nil", "Export footnotes."},
    {"*:", "t | nil", "Honor `*bold*` emphasis markers."},
    {"/:", "t | nil", "Honor `/italic/` emphasis markers."},
    {"-:", "t | nil", "Convert `--` and `---` to en/em dashes."},
    {"::", "t | nil", "Honor fixed-width `:` lines."},
    {"<:", "t | nil", "Export timestamps."},
    {"\\n:", "t | nil", "Preserve line breaks."},
    {"^:", "t | nil | {}", "Interpret `a^b` as superscript (`{}` requires braces)."},
    {"_:", "t | nil | {}", "Interpret `a_b` as subscript (`{}` requires braces)."},
    {"|:", "t | nil", "Export tables."},
    {"e:", "t | nil", "Export org entities such as `\\alpha`."},
    {"tex:", "t | nil | verbatim", "How LaTeX fragments are exported."},
    {"p:", "t | nil", "Export planning (SCHEDULED/DEADLINE/CLOSED) lines."},
    {"inline:", "t | nil", "Export inline tasks."},
    {"arch:", "headline | t | nil", "How archived subtrees are exported."},
    {"c:", "t | nil", "Export clock entries."},
    {"broken-links:", "t | nil | mark", "What to do with links that do not resolve."},
};

static const OrgLspVocabEntry kStartup[] = {
    {"overview", "visibility", "Open the file folded to top-level headlines."},
    {"content", "visibility", "Open the file showing all headlines, no body text."},
    {"showall", "visibility", "Open the file fully unfolded."},
    {"showeverything", "visibility", "Open fully unfolded, drawers included."},
    {"show2levels", "visibility", "Open showing two headline levels."},
    {"show3levels", "visibility", "Open showing three headline levels."},
    {"show4levels", "visibility", "Open showing four headline levels."},
    {"show5levels", "visibility", "Open showing five headline levels."},
    {"indent", "indentation", "Turn on virtual indentation (org-indent-mode)."},
    {"noindent", "indentation", "Turn off virtual indentation."},
    {"hidestars", "indentation", "Hide all but the last headline star."},
    {"showstars", "indentation", "Show every headline star."},
    {"odd", "headline levels", "Use only odd headline levels (`*`, `***`, ...)."},
    {"oddeven", "headline levels", "Use consecutive headline levels."},
    {"align", "tables", "Align all tables when the file is opened."},
    {"noalign", "tables", "Do not align tables on open."},
    {"inlineimages", "images", "Display inline images when the file is opened."},
    {"noinlineimages", "images", "Do not display inline images on open."},
    {"logdone", "logging", "Record a timestamp when an entry is marked DONE."},
    {"lognotedone", "logging", "Record a timestamped note when an entry is marked DONE."},
    {"nologdone", "logging", "Do not log DONE transitions."},
    {"logrepeat", "logging", "Record a note when a repeating task is reset."},
    {"nologrepeat", "logging", "Do not log repeat resets."},
    {"logreschedule", "logging", "Log rescheduling of an entry."},
    {"logredeadline", "logging", "Log deadline changes."},
    {"logdrawer", "logging", "Store log notes in the LOGBOOK drawer."},
    {"nologdrawer", "logging", "Store log notes directly under the headline."},
    {"logstatesreversed", "logging", "Add new log entries at the end of the drawer."},
    {"hideblocks", "visibility", "Fold `#+begin_...` blocks when the file is opened."},
    {"nohideblocks", "visibility", "Do not fold blocks on open."},
    {"hidedrawers", "visibility", "Fold drawers when the file is opened."},
    {"entitiespretty", "display", "Display `\\alpha` and friends as their UTF-8 characters."},
    {"fninline", "footnotes", "Define footnotes inline, at the reference."},
    {"fnlocal", "footnotes", "Define footnotes in the current outline section."},
    {"fnauto", "footnotes", "Automatically number new footnotes `[fn:N]`."},
    {"fnprompt", "footnotes", "Prompt for a footnote label."},
    {"fnadjust", "footnotes", "Renumber footnotes automatically."},
    {"constcgs", "tables", "Use CGS units for table constants."},
    {"constSI", "tables", "Use SI units for table constants."},
};

static const OrgLspVocabEntry kProperties[] = {
    {"ID", "globally unique id", "A unique id other files link to with `[[id:...]]`."},
    {"CUSTOM_ID", "document-local id", "A human-readable id linked to with `[[#custom-id]]`."},
    {"CATEGORY", "agenda category", "Agenda category for this subtree."},
    {"EFFORT", "H:MM", "Estimated effort, used by the agenda's clock report and mep's Gantt view."},
    {"ARCHIVE", "archive location", "Where this subtree is archived to."},
    {"COLUMNS", "column format", "Column-view format for this subtree."},
    {"ORDERED", "t", "Child tasks must be completed in order."},
    {"NOBLOCKING", "t", "This entry never blocks its parent from being marked DONE."},
    {"TRIGGER", "state trigger", "org-depend action taken when this entry changes state."},
    {"BLOCKER", "predecessor ids", "Entries that must be DONE first; mep's Gantt view draws these as arrows."},
    {"LOGGING", "logging overrides", "Per-subtree overrides of the file's logging settings."},
    {"EXPORT_FILE_NAME", "output path", "Output file name when exporting this subtree."},
    {"EXPORT_TITLE", "subtree title", "Title used when exporting this subtree on its own."},
    {"EXPORT_OPTIONS", "subtree options", "Export options applied when exporting this subtree."},
    {"VISIBILITY", "folded|children|content|all", "How this subtree is folded when the file is opened."},
    {"header-args", "babel defaults", "Default header arguments for source blocks in this subtree."},
    {"ASSIGNEE", "person", "mep extension: the person a task is assigned to, shown on Kanban cards."},
    {"TEAM", "team", "mep extension: the team a task belongs to, shown on Kanban cards."},
    {"PROGRESS", "0-100", "mep extension: percentage complete, drawn on the Gantt bar."},
};

// The babel languages mep itself can execute -- mep.org_babel_langs'
// exact key set (kBuiltinOrgBabel, builtin_lua.c), including its aliases. A
// `#+begin_src` naming anything else is legal org, so the linter only
// reports it at Information severity.
static const OrgLspVocabEntry kBabelLangs[] = {
    {"bash", "shell", "Runs with bash."},        {"c", "compiled", "Compiled and run with a C compiler."},
    {"clojure", "JVM", "Runs with clojure."},    {"cpp", "compiled", "Compiled and run with a C++ compiler."},
    {"crystal", "compiled", "Runs with crystal."}, {"cs", "alias of csharp", "Runs with dotnet."},
    {"csharp", "compiled", "Runs with dotnet."}, {"d", "compiled", "Runs with dmd/ldc."},
    {"elixir", "BEAM", "Runs with elixir."},     {"fortran", "compiled", "Compiled and run with gfortran."},
    {"gap", "computer algebra", "Runs with gap."},
    {"go", "compiled", "Runs with go."},         {"guile", "alias of scheme", "Runs with guile."},
    {"haskell", "compiled", "Runs with runghc/ghc."},
    {"java", "compiled", "Compiled and run with javac/java."},
    {"javascript", "Node", "Runs with node."},   {"js", "alias of javascript", "Runs with node."},
    {"julia", "Julia", "Runs with julia."},      {"kotlin", "JVM", "Runs with kotlinc."},
    {"lisp", "Common Lisp", "Runs with sbcl --script."},
    {"common-lisp", "alias of lisp", "Runs with sbcl --script."},
    {"lua", "Lua", "Runs with lua."},
    {"matlab", "alias of octave", "Runs with octave-cli/octave."},
    {"maxima", "computer algebra", "Runs with maxima."},
    {"nim", "compiled", "Runs with nim."},
    {"ocaml", "OCaml", "Runs with ocaml."},      {"octave", "Octave", "Runs with octave-cli/octave."},
    {"perl", "Perl", "Runs with perl."},
    {"php", "PHP", "Runs with php."},            {"python", "Python", "Runs with python3."},
    {"r", "R", "Runs with Rscript."},            {"ruby", "Ruby", "Runs with ruby."},
    {"rust", "compiled", "Compiled and run with rustc."},
    {"scala", "JVM", "Runs with scala."},        {"scheme", "Scheme", "Runs with guile."},
    {"sh", "shell", "Runs with bash/sh."},       {"tcl", "Tcl", "Runs with tclsh."},
    {"ts", "alias of typescript", "Runs with a TypeScript runner."},
    {"typescript", "TypeScript", "Runs with a TypeScript runner."},
    {"zig", "compiled", "Runs with zig."},
};

// Other languages org-babel commonly sees that mep cannot execute. Listed
// so the "unknown language" check stays quiet on them -- being unable to
// *run* a block is not a reason to call its language a typo.
static const char *const kOtherKnownLangs[] = {"emacs-lisp", "elisp",     "dot",     "ditaa",
                                        "plantuml",   "gnuplot",   "latex",  "org",     "sql",    "sqlite",
                                        "awk",        "sed",       "make",
                                        "asymptote",  "css",       "html",   "json",    "yaml",   "toml",
                                        "xml",        "text",      "conf",   "ini",     "diff",   "vim",
                                        "abc",        "calc",      "groovy", "screen",  "shell",  "eshell",
                                        "fsharp",     "forth",     "io",     "mscgen",  "picolisp", "processing",
                                        "sass",       "scss",      "stan",   "vala",    "hledger", "ledger"};

static const OrgLspVocabEntry kEntities[] = {
    {"alpha", "α", "Greek small letter alpha."},      {"beta", "β", "Greek small letter beta."},
    {"gamma", "γ", "Greek small letter gamma."},      {"delta", "δ", "Greek small letter delta."},
    {"epsilon", "ε", "Greek small letter epsilon."},  {"zeta", "ζ", "Greek small letter zeta."},
    {"eta", "η", "Greek small letter eta."},          {"theta", "θ", "Greek small letter theta."},
    {"iota", "ι", "Greek small letter iota."},        {"kappa", "κ", "Greek small letter kappa."},
    {"lambda", "λ", "Greek small letter lambda."},    {"mu", "μ", "Greek small letter mu."},
    {"nu", "ν", "Greek small letter nu."},            {"xi", "ξ", "Greek small letter xi."},
    {"pi", "π", "Greek small letter pi."},            {"rho", "ρ", "Greek small letter rho."},
    {"sigma", "σ", "Greek small letter sigma."},      {"tau", "τ", "Greek small letter tau."},
    {"upsilon", "υ", "Greek small letter upsilon."},  {"phi", "φ", "Greek small letter phi."},
    {"chi", "χ", "Greek small letter chi."},          {"psi", "ψ", "Greek small letter psi."},
    {"omega", "ω", "Greek small letter omega."},      {"Alpha", "Α", "Greek capital letter alpha."},
    {"Beta", "Β", "Greek capital letter beta."},      {"Gamma", "Γ", "Greek capital letter gamma."},
    {"Delta", "Δ", "Greek capital letter delta."},    {"Theta", "Θ", "Greek capital letter theta."},
    {"Lambda", "Λ", "Greek capital letter lambda."},  {"Xi", "Ξ", "Greek capital letter xi."},
    {"Pi", "Π", "Greek capital letter pi."},          {"Sigma", "Σ", "Greek capital letter sigma."},
    {"Phi", "Φ", "Greek capital letter phi."},        {"Psi", "Ψ", "Greek capital letter psi."},
    {"Omega", "Ω", "Greek capital letter omega."},    {"rarr", "→", "Rightwards arrow."},
    {"larr", "←", "Leftwards arrow."},                {"uarr", "↑", "Upwards arrow."},
    {"darr", "↓", "Downwards arrow."},                {"harr", "↔", "Left right arrow."},
    {"rArr", "⇒", "Rightwards double arrow."},        {"lArr", "⇐", "Leftwards double arrow."},
    {"hArr", "⇔", "Left right double arrow."},        {"to", "→", "Rightwards arrow."},
    {"times", "×", "Multiplication sign."},           {"div", "÷", "Division sign."},
    {"plusmn", "±", "Plus-minus sign."},              {"le", "≤", "Less-than or equal to."},
    {"ge", "≥", "Greater-than or equal to."},         {"ne", "≠", "Not equal to."},
    {"approx", "≈", "Almost equal to."},              {"equiv", "≡", "Identical to."},
    {"propto", "∝", "Proportional to."},              {"infin", "∞", "Infinity."},
    {"partial", "∂", "Partial differential."},        {"nabla", "∇", "Nabla."},
    {"int", "∫", "Integral."},                        {"sum", "∑", "N-ary summation."},
    {"prod", "∏", "N-ary product."},                  {"radic", "√", "Square root."},
    {"forall", "∀", "For all."},                      {"exist", "∃", "There exists."},
    {"isin", "∈", "Element of."},                     {"notin", "∉", "Not an element of."},
    {"sub", "⊂", "Subset of."},                       {"sup", "⊃", "Superset of."},
    {"cap", "∩", "Intersection."},                    {"cup", "∪", "Union."},
    {"empty", "∅", "Empty set."},                     {"deg", "°", "Degree sign."},
    {"copy", "©", "Copyright sign."},                 {"reg", "®", "Registered sign."},
    {"trade", "™", "Trade mark sign."},               {"hellip", "…", "Horizontal ellipsis."},
    {"mdash", "—", "Em dash."},                       {"ndash", "–", "En dash."},
    {"nbsp", " ", "No-break space."},                 {"laquo", "«", "Left double angle quote."},
    {"raquo", "»", "Right double angle quote."},      {"ldquo", "“", "Left double quote."},
    {"rdquo", "”", "Right double quote."},            {"lsquo", "‘", "Left single quote."},
    {"rsquo", "’", "Right single quote."},            {"dagger", "†", "Dagger."},
    {"Dagger", "‡", "Double dagger."},                {"bull", "•", "Bullet."},
    {"middot", "·", "Middle dot."},                   {"euro", "€", "Euro sign."},
    {"pound", "£", "Pound sign."},                    {"yen", "¥", "Yen sign."},
    {"sect", "§", "Section sign."},                   {"para", "¶", "Pilcrow sign."},
    {"checkmark", "✓", "Check mark."},                {"star", "⋆", "Star operator."},
    {"space", " ", "A space (useful before a `\\` line break)."},
    {"under", "_", "A literal underscore."},          {"ast", "*", "A literal asterisk."},
    {"slash", "/", "A literal slash."},               {"tilde", "~", "A literal tilde."},
};



#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

const OrgLspVocabEntry *org_lsp_keyword_vocab(size_t *n) {
    *n = COUNT(kKeywords);
    return kKeywords;
}
const OrgLspVocabEntry *org_lsp_block_vocab(size_t *n) {
    *n = COUNT(kBlocks);
    return kBlocks;
}
const OrgLspVocabEntry *org_lsp_header_arg_vocab(size_t *n) {
    *n = COUNT(kHeaderArgs);
    return kHeaderArgs;
}
const OrgLspVocabEntry *org_lsp_option_vocab(size_t *n) {
    *n = COUNT(kOptions);
    return kOptions;
}
const OrgLspVocabEntry *org_lsp_startup_vocab(size_t *n) {
    *n = COUNT(kStartup);
    return kStartup;
}
const OrgLspVocabEntry *org_lsp_property_vocab(size_t *n) {
    *n = COUNT(kProperties);
    return kProperties;
}
const OrgLspVocabEntry *org_lsp_babel_lang_vocab(size_t *n) {
    *n = COUNT(kBabelLangs);
    return kBabelLangs;
}
const OrgLspVocabEntry *org_lsp_entity_vocab(size_t *n) {
    *n = COUNT(kEntities);
    return kEntities;
}

// A vocabulary table as one value.
typedef struct Vocab {
    const OrgLspVocabEntry *items;
    size_t len;
} Vocab;
#define VOCAB(t) ((Vocab){(t), COUNT(t)})

// --- Line matchers ----------------------------------------------------

// A `#+KEY:` / `#+KEY[attr]:` keyword line. `has_prefix` is true for any
// line whose first non-blank characters are `#+`, even a malformed one --
// that is what lets the linter say "this keyword is missing its colon"
// instead of silently treating the line as a paragraph the way org does.
// The views point into the matched line.
typedef struct KeywordMatch {
    bool has_prefix;
    bool ok;        // a well-formed "#+KEY:" (or "#+KEY[attr]:")
    StrView key;    // exactly as written, no attr, no colon
    StrView attr;   // the "[...]" affix's contents, e.g. CAPTION[short]
    size_t key_start, key_end;
    size_t value_start;  // first byte after the colon (whitespace included)
    StrView value;       // trimmed
} KeywordMatch;

/** @brief Matches a `#+KEYWORD:` line, reporting the key, its optional `[attr]` affix and the value. */
static KeywordMatch MatchKeyword(StrView line) {
    KeywordMatch m;
    memset(&m, 0, sizeof m);
    m.key = m.attr = m.value = EMPTY();
    size_t i = IndentEnd(line);
    if (i + 1 >= line.len || line.ptr[i] != '#' || line.ptr[i + 1] != '+') return m;
    m.has_prefix = true;
    m.key_start = i + 2;
    size_t j = m.key_start;
    while (j < line.len && KeyChar(line.ptr[j])) j++;
    m.key_end = j;
    if (j == m.key_start) return m;  // "#+" followed by punctuation: not a keyword at all
    m.key = sv_sub(line, m.key_start, j - m.key_start);
    if (j < line.len && line.ptr[j] == '[') {
        size_t close = sv_find_char(line, ']', j);
        if (close == SV_NPOS) return m;  // unterminated affix: not well-formed
        m.attr = sv_sub(line, j + 1, close - j - 1);
        j = close + 1;
    }
    if (j >= line.len || line.ptr[j] != ':') return m;  // has_prefix, but no colon
    m.ok = true;
    m.value_start = j + 1;
    m.value = Trim(sv_tail(line, m.value_start));
    return m;
}

// A `#+begin_NAME args` / `#+end_NAME` line (views into the line).
typedef struct BlockMatch {
    bool ok;
    bool is_end;
    StrView name;  // as written, after `begin_`/`end_`
    size_t hash_start;
    size_t name_start, name_end;
    StrView args;       // everything after the name, trimmed
    size_t args_start;  // byte offset of `args` in the line (== name_end when args is empty)
} BlockMatch;

/** @brief Matches a `#+begin_NAME`/`#+end_NAME` line, reporting which it is, the block name and any trailing arguments. */
static BlockMatch MatchBlock(StrView line) {
    BlockMatch m;
    memset(&m, 0, sizeof m);
    m.name = m.args = EMPTY();
    size_t i = IndentEnd(line);
    if (i + 1 >= line.len || line.ptr[i] != '#' || line.ptr[i + 1] != '+') return m;
    m.hash_start = i;
    size_t after = i + 2;
    StrView rest = sv_tail(line, after);
    size_t skip = 0;
    if (IStartsWith(rest, "begin_")) {
        skip = 6;
    } else if (IStartsWith(rest, "end_")) {
        skip = 4;
        m.is_end = true;
    } else {
        return m;
    }
    m.name_start = after + skip;
    size_t j = m.name_start;
    while (j < line.len && KeyChar(line.ptr[j])) j++;
    if (j == m.name_start) return m;  // "#+begin_" with no name
    m.name_end = j;
    m.name = sv_sub(line, m.name_start, j - m.name_start);
    m.ok = true;
    size_t a = j;
    while (a < line.len && (line.ptr[a] == ' ' || line.ptr[a] == '\t')) a++;
    m.args_start = a;
    m.args = Trim(sv_tail(line, a));
    return m;
}

/** @brief Matches a standalone drawer marker line (`:PROPERTIES:`, `:LOGBOOK:`, `:END:`), reporting its name and span. */
static bool MatchDrawer(StrView line, StrView *name, size_t *start, size_t *end) {
    size_t i = IndentEnd(line);
    if (i >= line.len || line.ptr[i] != ':') return false;
    size_t j = i + 1;
    while (j < line.len && (KeyChar(line.ptr[j]) || line.ptr[j] == '@' || line.ptr[j] == '#' || line.ptr[j] == '%')) j++;
    if (j == i + 1 || j >= line.len || line.ptr[j] != ':') return false;
    if (!AllBlank(line, j + 1)) return false;
    if (name) *name = sv_sub(line, i + 1, j - i - 1);
    if (start) *start = i;
    if (end) *end = j + 1;
    return true;
}

/** @brief Matches a `SCHEDULED:`/`DEADLINE:`/`CLOSED:` planning line. */
static bool IsPlanningLine(StrView line) {
    StrView t = Trim(line);
    return IStartsWith(t, "SCHEDULED:") || IStartsWith(t, "DEADLINE:") || IStartsWith(t, "CLOSED:");
}

/** @brief Matches a `#` comment line (`#` followed by a space or end of line, never `#+`). */
static bool IsCommentLine(StrView line) {
    size_t i = IndentEnd(line);
    if (i >= line.len || line.ptr[i] != '#') return false;
    return i + 1 >= line.len || line.ptr[i + 1] == ' ' || line.ptr[i + 1] == '\t';
}

// --- Structural scan --------------------------------------------------

// What the linter and the completer both need to know about one line
// without re-walking the document: which block/drawer encloses it, and
// which headline it belongs to.
typedef struct LineState {
    bool in_block;     // this line is *content* of some block
    bool in_literal;   // ... and org does not parse that content as org
    bool is_block_begin;
    bool is_block_end;
    Str block_name;    // lowercased; the enclosing block, or the one this line opens/closes
    bool in_drawer;    // this line is *content* of a drawer
    bool is_drawer_begin;
    bool is_drawer_end;
    Str drawer_name;   // uppercased
    int headline_line; // nearest preceding headline, -1 before the first one
} LineState;

typedef struct BlockFrame {
    Str name;  // lowercased
    int line;
    bool literal;
    size_t hash_start;  // the `#` of this line's `#+begin_`
    size_t name_end;
    // A dynamic block (`#+BEGIN: clocktable` ... `#+END:`) rather than a
    // `#+begin_NAME` one. Closed by a bare `#+END:` whatever its writer
    // name, so the name-matching the ordinary case does cannot apply.
    bool dynamic;
} BlockFrame;

typedef struct StructureResult {
    LineState *states;
    size_t n;
    OrgLspDiagArray diags;
} StructureResult;

static void structure_free(StructureResult *s) {
    for (size_t i = 0; i < s->n; i++) {
        str_free(&s->states[i].block_name);
        str_free(&s->states[i].drawer_name);
    }
    free(s->states);
    org_lsp_diags_free(&s->diags);
}

void org_lsp_diags_free(OrgLspDiagArray *diags) {
    for (size_t i = 0; i < diags->len; i++) str_free(&diags->items[i].message);
    array_free(diags);
}

/** @brief Appends a diagnostic covering `[col_start, col_end)` on `line`, taking ownership of `message`. */
static void Diag(OrgLspDiagArray *out, int line, size_t col_start, size_t col_end, OrgLspSev sev, const char *code,
                 Str *message) {
    OrgLspDiag d;
    d.line = line;
    d.col_start = (int)col_start;
    d.col_end = (int)col_end;
    d.severity = sev;
    d.code = code;
    d.message = *message;
    str_init(message);
    array_push(out, d);
}

/** @brief Diag with a literal message. */
static void DiagC(OrgLspDiagArray *out, int line, size_t col_start, size_t col_end, OrgLspSev sev, const char *code,
                  const char *message) {
    Str m = str_from_cstr(message);
    Diag(out, line, col_start, col_end, sev, code, &m);
}

/** @brief Appends a diagnostic covering a whole line (its indent through its last non-blank character). */
static void DiagLine(OrgLspDiagArray *out, int line, StrView text, OrgLspSev sev, const char *code, const char *message) {
    size_t b = IndentEnd(text);
    size_t e = text.len;
    while (e > b && (text.ptr[e - 1] == ' ' || text.ptr[e - 1] == '\t')) e--;
    if (e == b) e = b + 1;
    DiagC(out, line, b, e, sev, code, message);
}

typedef ARRAY(BlockFrame) BlockFrameArray;

static void frames_truncate(BlockFrameArray *stack, size_t len) {
    while (stack->len > len) str_free(&stack->items[--stack->len].name);
}

// The one stateful pass: an open-block stack plus an open-drawer marker,
// walked top to bottom. Produces a LineState for every line and the
// structural diagnostics (mismatched/orphan/unclosed block and drawer
// markers, malformed property drawers) that only this walk can see.
/** @brief Walks the document once, producing per-line block/drawer/headline state and every structural diagnostic. */
static void ScanStructure(const StrView *lines, size_t nlines, StructureResult *out) {
    out->n = nlines;
    out->states = (LineState *)calloc(nlines ? nlines : 1, sizeof *out->states);
    memset(&out->diags, 0, sizeof out->diags);
    BlockFrameArray stack = ARRAY_INIT;
    int cur_headline = -1;
    int prev_significant = -1;  // last line that was a headline or a planning line
    bool drawer_open = false;
    StrView drawer_name = EMPTY();
    int drawer_line = 0;
    size_t drawer_col_start = 0, drawer_col_end = 0;
    bool drawer_is_properties = false;
    Str msg = STR_INIT, lower = STR_INIT;

    for (size_t idx = 0; idx < nlines; idx++) {
        const StrView line = lines[idx];
        const int i = (int)idx;
        LineState *st = &out->states[idx];
        st->headline_line = cur_headline;

        // Inside a literal block nothing but its own `#+end_` counts.
        if (stack.len > 0 && array_last(&stack).literal) {
            BlockMatch bm = MatchBlock(line);
            if (bm.ok && bm.is_end && IEq(bm.name, V(&array_last(&stack).name))) {
                st->is_block_end = true;
                LowerInto(bm.name, &st->block_name);
                frames_truncate(&stack, stack.len - 1);
            } else {
                st->in_block = true;
                st->in_literal = true;
                str_set(&st->block_name, V(&array_last(&stack).name));
            }
            continue;
        }

        if (stack.len > 0) {
            st->in_block = true;
            str_set(&st->block_name, V(&array_last(&stack).name));
        }

        BlockMatch bm = MatchBlock(line);
        if (bm.ok && !bm.is_end) {
            st->is_block_begin = true;
            st->in_block = false;  // the marker line is structure, not content
            LowerInto(bm.name, &st->block_name);
            BlockFrame f;
            f.name = str_from(V(&st->block_name));
            f.line = i;
            f.literal = IsLiteralBlock(V(&f.name));
            f.hash_start = bm.hash_start;
            f.name_end = bm.name_end;
            f.dynamic = false;
            array_push(&stack, f);
            if (drawer_open) {
                str_set(&msg, SV_LIT("Drawer :"));
                str_append(&msg, drawer_name);
                str_append_cstr(&msg, ": is never closed with `:END:`.");
                Diag(&out->diags, drawer_line, drawer_col_start, drawer_col_end, ORG_LSP_SEV_ERROR, "unclosed-drawer", &msg);
                drawer_open = false;
            }
            continue;
        }
        if (bm.ok && bm.is_end) {
            st->is_block_end = true;
            st->in_block = false;
            LowerInto(bm.name, &st->block_name);
            LowerInto(bm.name, &lower);
            size_t found = stack.len;
            for (size_t k = stack.len; k-- > 0;) {
                if (sv_eq(V(&stack.items[k].name), V(&lower))) {
                    found = k;
                    break;
                }
            }
            // Recovery, in the order that produces one diagnostic per
            // mistake rather than two:
            //   - nothing open at all: this closer is simply orphaned;
            //   - a closer naming no open block: almost always a typo in
            //     the name, so it closes the innermost block anyway and
            //     the report names the closer that was expected (letting
            //     it stand would also report that block as unclosed);
            //   - a closer naming an *outer* block: the inner ones were
            //     left open, so they are unwound to it.
            if (stack.len == 0) {
                str_set(&msg, SV_LIT("`#+end_"));
                str_append(&msg, bm.name);
                str_append_cstr(&msg, "` closes no open block.");
                Diag(&out->diags, i, bm.hash_start, bm.name_end, ORG_LSP_SEV_ERROR, "unmatched-end", &msg);
            } else if (found == stack.len || found + 1 != stack.len) {
                str_set(&msg, SV_LIT("Expected `#+end_"));
                str_append(&msg, V(&array_last(&stack).name));
                str_appendf(&msg, "` (opened on line %d), found `#+end_", array_last(&stack).line + 1);
                str_append(&msg, bm.name);
                str_append_cstr(&msg, "`.");
                Diag(&out->diags, i, bm.hash_start, bm.name_end, ORG_LSP_SEV_ERROR, "mismatched-end", &msg);
                frames_truncate(&stack, found == stack.len ? stack.len - 1 : found);
            } else {
                frames_truncate(&stack, found);
            }
            continue;
        }

        // Dynamic blocks. `#+BEGIN:`/`#+END:` are keyword lines (note the
        // colon straight after the name), so MatchBlock never sees them,
        // but an unclosed one is the same class of error as an unclosed
        // `#+begin_src` and belongs on the same stack.
        const KeywordMatch dyn = MatchKeyword(line);
        if (dyn.ok && IEqc(dyn.key, "BEGIN")) {
            StrView writer = dyn.value;
            for (size_t k = 0; k < writer.len; k++) {
                if (writer.ptr[k] == ' ' || writer.ptr[k] == '\t') {
                    writer.len = k;
                    break;
                }
            }
            st->is_block_begin = true;
            st->in_block = false;
            LowerInto(writer, &st->block_name);
            BlockFrame f;
            f.name = str_from(V(&st->block_name));
            f.line = i;
            f.literal = false;
            f.hash_start = dyn.key_start - 2;
            f.name_end = dyn.key_end + 1;
            f.dynamic = true;
            array_push(&stack, f);
            continue;
        }
        if (dyn.ok && IEqc(dyn.key, "END") && dyn.attr.len == 0) {
            st->is_block_end = true;
            st->in_block = false;
            size_t found = stack.len;
            for (size_t k = stack.len; k-- > 0;) {
                if (stack.items[k].dynamic) {
                    found = k;
                    break;
                }
            }
            if (found == stack.len) {
                DiagC(&out->diags, i, dyn.key_start - 2, dyn.key_end + 1, ORG_LSP_SEV_ERROR, "unmatched-end",
                      "`#+END:` closes no open `#+BEGIN:` dynamic block.");
            } else {
                str_set(&st->block_name, V(&stack.items[found].name));
                frames_truncate(&stack, found);
            }
            continue;
        }

        const int level = org_headline_level(line);
        if (level > 0) {
            if (drawer_open) {
                str_set(&msg, SV_LIT("Drawer :"));
                str_append(&msg, drawer_name);
                str_append_cstr(&msg, ": is never closed with `:END:` before the next headline.");
                Diag(&out->diags, drawer_line, drawer_col_start, drawer_col_end, ORG_LSP_SEV_ERROR, "unclosed-drawer", &msg);
                drawer_open = false;
            }
            cur_headline = i;
            st->headline_line = i;
            prev_significant = i;
            continue;
        }

        StrView dname = EMPTY();
        size_t dstart = 0, dend = 0;
        const bool drawer_marker = MatchDrawer(line, &dname, &dstart, &dend);
        if (drawer_open) {
            if (drawer_marker && IEqc(dname, "END")) {
                st->is_drawer_end = true;
                UpperInto(drawer_name, &st->drawer_name);
                drawer_open = false;
                continue;
            }
            st->in_drawer = true;
            UpperInto(drawer_name, &st->drawer_name);
            // A PROPERTIES drawer may hold nothing but `:KEY: value` lines
            // (`:KEY+:` appends). Other drawers hold arbitrary text, and a
            // LOGBOOK holds CLOCK lines and state notes, so neither is
            // checked here.
            if (drawer_is_properties && !AllBlank(line, 0)) {
                size_t p = IndentEnd(line);
                bool well_formed = false;
                if (p < line.len && line.ptr[p] == ':') {
                    size_t q = sv_find_char(line, ':', p + 1);
                    if (q != SV_NPOS && q > p + 1) well_formed = true;
                }
                if (!well_formed) {
                    DiagLine(&out->diags, i, line, ORG_LSP_SEV_ERROR, "bad-property",
                             "A :PROPERTIES: drawer holds only `:NAME: value` lines (or `:END:`).");
                }
            }
            continue;
        }
        if (drawer_marker) {
            if (IEqc(dname, "END")) {
                DiagC(&out->diags, i, dstart, dend, ORG_LSP_SEV_ERROR, "unmatched-drawer-end",
                      "`:END:` here closes no open drawer.");
                continue;
            }
            st->is_drawer_begin = true;
            UpperInto(dname, &st->drawer_name);
            drawer_open = true;
            drawer_name = dname;
            drawer_line = i;
            drawer_col_start = dstart;
            drawer_col_end = dend;
            drawer_is_properties = IEqc(dname, "PROPERTIES");
            // Org only recognizes a property drawer directly under its
            // headline, optionally after the planning line. Anywhere else
            // it is inert text that silently stops being a property set --
            // exactly the kind of thing that looks right and does nothing.
            if (drawer_is_properties && prev_significant != i - 1) {
                DiagC(&out->diags, i, dstart, dend, ORG_LSP_SEV_WARNING, "misplaced-properties",
                      "A :PROPERTIES: drawer is only recognized directly under its headline "
                      "(or right after that headline's planning line).");
            }
            continue;
        }

        if (IsPlanningLine(line) && prev_significant == i - 1) prev_significant = i;
    }

    for (size_t k = 0; k < stack.len; k++) {
        const BlockFrame *f = &stack.items[k];
        if (f->dynamic) {
            str_set(&msg, SV_LIT("`#+BEGIN: "));
            str_append(&msg, V(&f->name));
            str_append_cstr(&msg, "` is never closed with `#+END:`.");
        } else {
            str_set(&msg, SV_LIT("`#+begin_"));
            str_append(&msg, V(&f->name));
            str_append_cstr(&msg, "` is never closed with `#+end_");
            str_append(&msg, V(&f->name));
            str_append_cstr(&msg, "`.");
        }
        Diag(&out->diags, f->line, f->hash_start, f->name_end, ORG_LSP_SEV_ERROR, "unclosed-block", &msg);
    }
    if (drawer_open) {
        str_set(&msg, SV_LIT("Drawer :"));
        str_append(&msg, drawer_name);
        str_append_cstr(&msg, ": is never closed with `:END:`.");
        Diag(&out->diags, drawer_line, drawer_col_start, drawer_col_end, ORG_LSP_SEV_ERROR, "unclosed-drawer", &msg);
    }
    frames_truncate(&stack, 0);
    array_free(&stack);
    str_free(&msg);
    str_free(&lower);
}

// --- Inline scanning --------------------------------------------------

// Bytes covered by a `=verbatim=` or `~code~` run (markers included). Org
// treats those literally, so nothing inside one is a link, a timestamp or
// a footnote -- without this mask, a help page writing `=<2026-13-01>=`
// to *show* a malformed timestamp gets told its timestamp is malformed.
// The PRE/POST/border rules are org's own (org-emphasis-regexp-components,
// already reproduced in org_doc.h for the renderer's sake).
/** @brief Marks every byte of `line` that sits inside a `=verbatim=` or `~code~` run; free() the result. */
static bool *InlineLiteralMask(StrView line) {
    bool *mask = (bool *)calloc(line.len ? line.len : 1, sizeof *mask);
    for (size_t i = 0; i < line.len; i++) {
        const char c = line.ptr[i];
        if (c != '=' && c != '~') continue;
        if (!org_emphasis_pre_ok(i == 0 ? '\0' : line.ptr[i - 1])) continue;
        if (i + 1 >= line.len || org_emphasis_border_blank(line.ptr[i + 1])) continue;
        for (size_t j = i + 1; j < line.len; j++) {
            if (line.ptr[j] != c) continue;
            if (org_emphasis_border_blank(line.ptr[j - 1])) continue;
            if (!org_emphasis_post_ok(j + 1 < line.len ? line.ptr[j + 1] : '\0')) continue;
            for (size_t k = i; k <= j; k++) mask[k] = true;
            i = j;
            break;
        }
    }
    return mask;
}

/** @brief Reports whether `s[at]` begins `count` ASCII digits. */
static bool DigitsAt(StrView s, size_t at, size_t count) {
    if (at + count > s.len) return false;
    for (size_t k = 0; k < count; k++) {
        if (isdigit((unsigned char)s.ptr[at + k]) == 0) return false;
    }
    return true;
}

/** @brief Number of days in a month, honoring the proleptic-Gregorian leap rule. */
static int DaysInMonth(int year, long long month) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        return leap ? 29 : 28;
    }
    return kDays[month - 1];
}

// English weekday names only. Org writes whatever the user's locale
// produces, so a name this doesn't recognize is skipped rather than
// reported -- flagging "Mi" (German Wednesday) as a wrong weekday would
// be worse than not checking at all.
/** @brief Maps an English weekday name/abbreviation to 0=Monday..6=Sunday, or -1 when unrecognized. */
static int WeekdayIndex(StrView name) {
    static const char *const kAbbrev[] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};
    static const char *const kFull[] = {"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};
    Str lower = STR_INIT;
    LowerInto(name, &lower);
    int found = -1;
    for (int k = 0; k < 7 && found < 0; k++) {
        if (eq_lit(V(&lower), kAbbrev[k]) || eq_lit(V(&lower), kFull[k])) found = k;
    }
    str_free(&lower);
    return found;
}

/** @brief Weekday of a proleptic-Gregorian date, 0=Monday..6=Sunday. */
static int WeekdayOf(int year, int month, int day) {
    // Day 0 of org_day_number's epoch (1970-01-01) was a Thursday = index 3.
    long long n = org_day_number(year, month, day) + 3;
    long long w = n % 7;
    if (w < 0) w += 7;
    return (int)w;
}

// One `<...>`/`[...]` run whose contents open with something shaped like
// a date. Anything else (a checkbox, a `[1/3]` cookie, a `<<target>>`, a
// `<%%(diary-sexp)>`, a stray `a < b`) is not a timestamp and is never
// reported on.
typedef struct TimestampSpan {
    size_t start, end;  // half-open, markers included
    StrView body;       // between the markers
} TimestampSpan;

typedef ARRAY(TimestampSpan) TimestampSpanArray;

/** @brief Finds every `<...>`/`[...]` run on a line whose contents begin with a date-shaped token. */
static void ScanTimestampSpans(StrView line, const bool *mask, TimestampSpanArray *out) {
    for (size_t i = 0; i < line.len; i++) {
        if (mask[i]) continue;
        const char open = line.ptr[i];
        if (open != '<' && open != '[') continue;
        const char close = open == '<' ? '>' : ']';
        // "YYYY-" is the cheapest unambiguous signal that this is a
        // timestamp rather than one of the many other bracket uses.
        if (!DigitsAt(line, i + 1, 4) || i + 5 >= line.len || line.ptr[i + 5] != '-') continue;
        const size_t end = sv_find_char(line, close, i + 1);
        if (end == SV_NPOS) continue;
        TimestampSpan ts;
        ts.start = i;
        ts.end = end + 1;
        ts.body = sv_sub(line, i + 1, end - i - 1);
        array_push(out, ts);
        i = end;
    }
}

// --- Document-wide index ----------------------------------------------

// Everything an internal link can resolve to, plus the bookkeeping the
// duplicate-name check needs. Built once per lint/completion request.
typedef struct DocIndex {
    StrSet headline_titles;
    StrSet custom_ids;
    StrSet names;
    StrSet radio_targets;
    StrSet tags;
    StrList todo_keywords, done_keywords;
} DocIndex;

static void index_free(DocIndex *ix) {
    set_free(&ix->headline_titles);
    set_free(&ix->custom_ids);
    set_free(&ix->names);
    set_free(&ix->radio_targets);
    set_free(&ix->tags);
    strlist_free(&ix->todo_keywords);
    strlist_free(&ix->done_keywords);
}

/** @brief Extracts a `<<target>>` radio/internal target's label, if `line` holds one starting at `at`. */
static bool RadioTargetAt(StrView line, size_t at, StrView *label, size_t *end) {
    if (at + 1 >= line.len || line.ptr[at] != '<' || line.ptr[at + 1] != '<') return false;
    size_t p = at + 2;
    if (p < line.len && line.ptr[p] == '<') p++;  // <<<radio>>>
    const size_t close = sv_find(line, SV_LIT(">>"), p);
    if (close == SV_NPOS || close == p) return false;
    StrView text = sv_sub(line, p, close - p);
    while (text.len && text.ptr[text.len - 1] == '>') text.len--;
    if (text.len == 0) return false;
    if (label) *label = text;
    if (end) *end = close + 2;
    return true;
}

/** @brief Collects every internal link target, tag and TODO keyword the document defines. */
static void BuildDocIndex(const StrView *lines, size_t n, const LineState *states, DocIndex *ix) {
    set_init(&ix->headline_titles);
    set_init(&ix->custom_ids);
    set_init(&ix->names);
    set_init(&ix->radio_targets);
    set_init(&ix->tags);
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    ix->todo_keywords = outline.todo_keywords;
    ix->done_keywords = outline.done_keywords;
    memset(&outline.todo_keywords, 0, sizeof outline.todo_keywords);
    memset(&outline.done_keywords, 0, sizeof outline.done_keywords);
    for (size_t k = 0; k < outline.headlines.len; k++) {
        const OrgDocHeadline *h = &outline.headlines.items[k];
        if (h->title.len) set_add(&ix->headline_titles, Trim(V(&h->title)));
        for (size_t t = 0; t < h->tags.len; t++) set_add(&ix->tags, V(&h->tags.items[t]));
    }
    org_outline_free(&outline);
    for (size_t i = 0; i < n; i++) {
        const StrView line = lines[i];
        if (states[i].in_literal) continue;
        if (states[i].in_drawer) {
            // `:CUSTOM_ID: value` inside a PROPERTIES drawer.
            const size_t p = IndentEnd(line);
            if (p < line.len && line.ptr[p] == ':') {
                const size_t q = sv_find_char(line, ':', p + 1);
                if (q != SV_NPOS && IEqc(sv_sub(line, p + 1, q - p - 1), "CUSTOM_ID")) {
                    const StrView v = Trim(sv_tail(line, q + 1));
                    if (v.len) set_add(&ix->custom_ids, v);
                }
            }
            continue;
        }
        const KeywordMatch km = MatchKeyword(line);
        if (km.ok && IEqc(km.key, "NAME") && km.value.len) set_add(&ix->names, km.value);
        if (km.ok && (IEqc(km.key, "FILETAGS") || IEqc(km.key, "TAGS"))) {
            // km.value + ":" split on ':', ' ' and '\t'.
            size_t tok_start = 0;
            for (size_t k = 0; k <= km.value.len; k++) {
                const char c = k < km.value.len ? km.value.ptr[k] : ':';
                if (c == ':' || c == ' ' || c == '\t') {
                    if (k > tok_start) set_add(&ix->tags, sv_sub(km.value, tok_start, k - tok_start));
                    tok_start = k + 1;
                }
            }
        }
        bool *mask = InlineLiteralMask(line);
        for (size_t c = 0; c + 1 < line.len; c++) {
            if (mask[c]) continue;
            StrView label;
            size_t end = 0;
            if (RadioTargetAt(line, c, &label, &end)) {
                set_add(&ix->radio_targets, label);
                c = end - 1;
            }
        }
        free(mask);
    }
}

// --- Did-you-mean -----------------------------------------------------

/** @brief The pool entry within `limit` edits of `word` (case-insensitively), or an empty view when none is close. */
static StrView ClosestOfViews(StrView word, const StrView *pool, size_t npool, int limit) {
    Str needle = STR_INIT, cand = STR_INIT;
    LowerInto(word, &needle);
    StrView best = EMPTY();
    int best_dist = limit + 1;
    for (size_t k = 0; k < npool; k++) {
        LowerInto(pool[k], &cand);
        const int d = EditDistance(V(&needle), V(&cand), limit);
        if (d < best_dist) {
            best_dist = d;
            best = pool[k];
        }
    }
    str_free(&needle);
    str_free(&cand);
    return best_dist <= limit ? best : EMPTY();
}

/** @brief The vocabulary entry within `limit` edits of `word` (case-insensitively), or an empty view when none is close. */
static StrView ClosestName(StrView word, Vocab vocab, int limit) {
    StrView *pool = (StrView *)malloc((vocab.len ? vocab.len : 1) * sizeof *pool);
    for (size_t k = 0; k < vocab.len; k++) pool[k] = sv_from_cstr(vocab.items[k].name);
    const StrView best = ClosestOfViews(word, pool, vocab.len, limit);
    free(pool);
    return best;
}

/** @brief Appends a " Did you mean `X`?" clause when `suggestion` is non-empty. */
static void WithSuggestion(Str *message, StrView suggestion, const char *prefix) {
    if (suggestion.len == 0) return;
    str_append_cstr(message, " Did you mean `");
    str_append_cstr(message, prefix);
    str_append(message, suggestion);
    str_append_cstr(message, "`?");
}

// --- Per-construct checks ---------------------------------------------

/** @brief Appends "`word`" quoting for messages. */
static void AppendTicked(Str *m, StrView word) {
    str_push(m, '`');
    str_append(m, word);
    str_push(m, '`');
}

/** @brief Validates one `<...>`/`[...]` timestamp's date, weekday, time-of-day and repeater/warning cookies. */
static void CheckTimestamp(int row, const TimestampSpan *ts, OrgLspDiagArray *diags) {
    const StrView b = ts->body;
    Str msg = STR_INIT;
    // Shape: YYYY-MM-DD [Day] [HH:MM[-HH:MM]] [repeater] [warning]
    // ScanTimestampSpans already guaranteed four digits followed by '-'.
    const int year = (int)DigitsValue(sv_sub(b, 0, 4));
    size_t p = 5;
    const size_t mstart = p;
    while (p < b.len && isdigit((unsigned char)b.ptr[p]) != 0) p++;
    const size_t mlen = p - mstart;
    if (mlen == 0 || p >= b.len || b.ptr[p] != '-') {
        DiagC(diags, row, ts->start, ts->end, ORG_LSP_SEV_ERROR, "bad-date",
              "Malformed timestamp: expected `<YYYY-MM-DD Day>`.");
        return;
    }
    const StrView month_digits = sv_sub(b, mstart, mlen);
    const long long month = DigitsValue(month_digits);
    p++;
    const size_t dstart = p;
    while (p < b.len && isdigit((unsigned char)b.ptr[p]) != 0) p++;
    const size_t dlen = p - dstart;
    if (dlen == 0) {
        DiagC(diags, row, ts->start, ts->end, ORG_LSP_SEV_ERROR, "bad-date",
              "Malformed timestamp: expected `<YYYY-MM-DD Day>`.");
        return;
    }
    const StrView day_digits = sv_sub(b, dstart, dlen);
    const long long day = DigitsValue(day_digits);
    if (mlen != 2 || dlen != 2) {
        DiagC(diags, row, ts->start, ts->end, ORG_LSP_SEV_WARNING, "unpadded-date",
              "Org writes timestamps zero-padded (`<YYYY-MM-DD>`); agenda sorting compares them as text.");
    }
    if (month < 1 || month > 12) {
        str_set(&msg, SV_LIT("Month "));
        AppendDigits(&msg, month_digits);
        str_append_cstr(&msg, " is out of range (1-12).");
        Diag(diags, row, ts->start, ts->end, ORG_LSP_SEV_ERROR, "bad-date", &msg);
        return;
    }
    if (day < 1 || day > DaysInMonth(year, month)) {
        static const char *const kMonths[] = {"January", "February", "March",     "April",   "May",      "June",
                                              "July",    "August",   "September", "October", "November", "December"};
        str_set(&msg, sv_from_cstr(kMonths[month - 1]));
        str_appendf(&msg, " %d has no day ", year);
        AppendDigits(&msg, day_digits);
        str_push(&msg, '.');
        Diag(diags, row, ts->start, ts->end, ORG_LSP_SEV_ERROR, "bad-date", &msg);
        return;
    }
    // Remaining tokens: an optional weekday name, an optional time (or
    // time range), then any number of repeater/warning cookies.
    ARRAY(StrView) tokens = ARRAY_INIT;
    size_t tok_start = p;
    for (size_t k = p; k <= b.len; k++) {
        const char c = k < b.len ? b.ptr[k] : ' ';
        if (c == ' ' || c == '\t') {
            if (k > tok_start) {
                StrView t = sv_sub(b, tok_start, k - tok_start);
                array_push(&tokens, t);
            }
            tok_start = k + 1;
        }
    }
    for (size_t t = 0; t < tokens.len; t++) {
        const StrView word = tokens.items[t];
        if (t == 0) {
            const int want = WeekdayIndex(word);
            if (want >= 0) {
                const int have = WeekdayOf(year, (int)month, (int)day);
                if (want != have) {
                    static const char *const kNames[] = {"Monday", "Tuesday",  "Wednesday", "Thursday",
                                                         "Friday", "Saturday", "Sunday"};
                    str_set(&msg, SV_LIT("That date is a "));
                    str_append_cstr(&msg, kNames[have]);
                    str_append_cstr(&msg, ", not a ");
                    str_append(&msg, word);
                    str_push(&msg, '.');
                    Diag(diags, row, ts->start, ts->end, ORG_LSP_SEV_WARNING, "wrong-weekday", &msg);
                }
                continue;
            }
            // An all-letters first token that this does not recognize is a
            // weekday name in some other locale -- org writes whatever the
            // user's locale produces ("Mo", "lun.", "月"). Accepted without
            // comment: it cannot be checked, and falling through to the
            // repeater classification below would report every non-English
            // org file's every timestamp as malformed.
            bool alpha_only = true;
            for (size_t k = 0; k < word.len; k++) {
                if (isalpha((unsigned char)word.ptr[k]) == 0 && word.ptr[k] != '.') alpha_only = false;
            }
            if (alpha_only) continue;
            // Otherwise it is a time or a repeater that simply came before
            // any weekday name; classify it below.
        }
        // Time of day, optionally a range: HH:MM or HH:MM-HH:MM.
        if (isdigit((unsigned char)word.ptr[0]) != 0 && sv_find_char(word, ':', 0) != SV_NPOS) {
            bool bad = false;
            bool reported = false;  // the out-of-range report below is its own diagnostic
            size_t q = 0;
            while (q < word.len && !bad) {
                const size_t hs = q;
                while (q < word.len && isdigit((unsigned char)word.ptr[q]) != 0) q++;
                if (q == hs || q >= word.len || word.ptr[q] != ':') {
                    bad = true;
                    break;
                }
                const long long hour = DigitsValue(sv_sub(word, hs, q - hs));
                q++;
                const size_t ms2 = q;
                while (q < word.len && isdigit((unsigned char)word.ptr[q]) != 0) q++;
                if (q == ms2) {
                    bad = true;
                    break;
                }
                const long long minute = DigitsValue(sv_sub(word, ms2, q - ms2));
                if (hour > 24 || minute > 59) {
                    str_clear(&msg);
                    AppendTicked(&msg, word);
                    str_append_cstr(&msg, " is not a valid time of day.");
                    Diag(diags, row, ts->start, ts->end, ORG_LSP_SEV_ERROR, "bad-time", &msg);
                    bad = true;
                    reported = true;
                    break;
                }
                if (q < word.len && (word.ptr[q] == '-' || word.ptr[q] == '+')) q++;
                else break;
            }
            // Trailing junk after a time that otherwise parsed (`9:0x`) is
            // just as malformed as one that never parsed at all.
            if (!bad && q != word.len) bad = true;
            if (bad && !reported) {
                str_clear(&msg);
                AppendTicked(&msg, word);
                str_append_cstr(&msg, " is not a valid time of day.");
                Diag(diags, row, ts->start, ts->end, ORG_LSP_SEV_ERROR, "bad-time", &msg);
            }
            continue;
        }
        // Repeater (`+1w`, `++2d`, `.+1m`) or warning period (`-3d`).
        size_t q = 0;
        if (q < word.len && (word.ptr[q] == '.' || word.ptr[q] == '+')) q++;
        if (q < word.len && (word.ptr[q] == '+' || word.ptr[q] == '-')) q++;
        const size_t nstart = q;
        while (q < word.len && isdigit((unsigned char)word.ptr[q]) != 0) q++;
        const bool has_digits = q > nstart;
        const bool has_unit = q + 1 == word.len && (word.ptr[q] == 'h' || word.ptr[q] == 'd' || word.ptr[q] == 'w' ||
                                                    word.ptr[q] == 'm' || word.ptr[q] == 'y');
        if (nstart > 0 && has_digits && has_unit) continue;
        // `=> 1:30` effort totals on CLOCK lines live outside the
        // brackets, so anything left here really is unexpected.
        str_clear(&msg);
        AppendTicked(&msg, word);
        str_append_cstr(&msg, " is not a weekday, a time of day or a repeater/warning cookie.");
        Diag(diags, row, ts->start, ts->end, ORG_LSP_SEV_WARNING, "bad-timestamp-part", &msg);
    }
    array_free(&tokens);
    str_free(&msg);
}

// Where a link target points. Kept separate from the check itself so
// org_lsp_definition can reuse the same classification.
typedef enum LinkKind { LINK_EXTERNAL, LINK_FILE_PATH, LINK_HEADLINE_SEARCH, LINK_CUSTOM_ID, LINK_FUZZY } LinkKind;

/** @brief Classifies a link target and strips a `::search` suffix / `file:` scheme from it (views into `raw`). */
static LinkKind ClassifyLink(StrView raw, StrView *payload, StrView *search) {
    StrView t = raw;
    if (search) *search = EMPTY();
    static const char *const kExternalSchemes[] = {"http:",  "https:", "mailto:", "news:",   "ftp:",  "doi:",
                                                   "elisp:", "shell:", "id:",     "info:",   "help:", "man:",
                                                   "irc:",   "rmail:", "gnus:",   "bbdb:",   "bibtex:", "cite:",
                                                   "attachment:", "docview:", "eww:", "w3m:"};
    for (size_t k = 0; k < COUNT(kExternalSchemes); k++) {
        if (IStartsWith(t, kExternalSchemes[k])) {
            if (payload) *payload = t;
            return LINK_EXTERNAL;
        }
    }
    bool explicit_file = false;
    if (IStartsWith(t, "file:")) {
        t = sv_tail(t, 5);
        explicit_file = true;
    }
    if (t.len && t.ptr[0] == '*') {
        if (payload) *payload = Trim(sv_tail(t, 1));
        return LINK_HEADLINE_SEARCH;
    }
    if (t.len && t.ptr[0] == '#') {
        if (payload) *payload = Trim(sv_tail(t, 1));
        return LINK_CUSTOM_ID;
    }
    const size_t sep = sv_find(t, SV_LIT("::"), 0);
    if (sep != SV_NPOS) {
        if (search) *search = sv_tail(t, sep + 2);
        t = sv_sub(t, 0, sep);
    }
    if (explicit_file || sv_find_char(t, '/', 0) != SV_NPOS || IStartsWith(t, "./") || IStartsWith(t, "../")) {
        if (payload) *payload = t;
        return LINK_FILE_PATH;
    }
    // A bare `name.ext` is a file too (org resolves it relative to the
    // document), but a bare word with no dot is a fuzzy internal search.
    if (sv_find_char(t, '.', 0) != SV_NPOS && sv_find_char(t, ' ', 0) == SV_NPOS) {
        if (payload) *payload = t;
        return LINK_FILE_PATH;
    }
    if (payload) *payload = t;
    return LINK_FUZZY;
}

/** @brief Resolves a link's file path against the document's directory into `out`, or "" when it cannot be resolved locally. */
static void ResolveLinkPath(StrView path, const OrgLspOpts *opts, Str *out) {
    str_clear(out);
    if (path.len == 0 || path.ptr[0] == '~') return;  // no shell expansion here
    if (path.ptr[0] == '/') {
        str_append(out, path);
        return;
    }
    if (opts->doc_dir.len == 0) return;
    str_append(out, opts->doc_dir);
    str_push(out, '/');
    str_append(out, path);
}

/** @brief Reports whether a path exists on disk, swallowing every filesystem error as "cannot tell". */
static bool PathExists(const Str *path) {
    if (path->len == 0) return true;  // "cannot tell" must never produce a diagnostic
    return fs_exists(str_cstr(path));
}

/** @brief Validates every bracket link on a line: closure, empty targets, and whether the target resolves. */
static void CheckLinks(int row, StrView line, const bool *mask, const DocIndex *ix, const OrgLspOpts *opts,
                       OrgLspDiagArray *diags) {
    Str msg = STR_INIT, resolved = STR_INIT;
    for (size_t i = 0; i + 1 < line.len; i++) {
        if (mask[i] || line.ptr[i] != '[' || line.ptr[i + 1] != '[') continue;
        const size_t start = i;
        const size_t close = sv_find(line, SV_LIT("]]"), i + 2);
        if (close == SV_NPOS) {
            DiagC(diags, row, start, line.len, ORG_LSP_SEV_ERROR, "unclosed-link", "This link is never closed with `]]`.");
            break;
        }
        const size_t end = close + 2;
        i = close + 1;  // resume scanning after this link
        const StrView body = sv_sub(line, start + 2, close - start - 2);
        // `[[target][description]]`: a description may itself contain a
        // `]`, so the split is on the first `][` only.
        const size_t desc = sv_find(body, SV_LIT("]["), 0);
        const StrView target = Trim(desc == SV_NPOS ? body : sv_sub(body, 0, desc));
        if (target.len == 0) {
            DiagC(diags, row, start, end, ORG_LSP_SEV_ERROR, "empty-link", "This link has an empty target.");
            continue;
        }
        // A `{{{macro}}}` expands at export time to something this cannot
        // know, so such a target is never resolved.
        if (sv_find(target, SV_LIT("{{{"), 0) != SV_NPOS) continue;
        StrView payload, search;
        const LinkKind kind = ClassifyLink(target, &payload, &search);
        switch (kind) {
            case LINK_EXTERNAL:
                break;
            case LINK_FILE_PATH: {
                if (!opts->check_files) break;
                ResolveLinkPath(payload, opts, &resolved);
                if (resolved.len && !PathExists(&resolved)) {
                    str_set(&msg, SV_LIT("Link target "));
                    AppendTicked(&msg, payload);
                    str_append_cstr(&msg, " does not exist.");
                    Diag(diags, row, start, end, ORG_LSP_SEV_WARNING, "missing-file", &msg);
                }
                break;
            }
            case LINK_HEADLINE_SEARCH: {
                if (!set_has(&ix->headline_titles, payload)) {
                    size_t npool = 0;
                    StrView *pool = set_sorted(&ix->headline_titles, &npool);
                    str_set(&msg, SV_LIT("No headline titled "));
                    AppendTicked(&msg, payload);
                    str_append_cstr(&msg, " in this file.");
                    WithSuggestion(&msg, ClosestOfViews(payload, pool, npool, 2), "*");
                    free(pool);
                    Diag(diags, row, start, end, ORG_LSP_SEV_WARNING, "unresolved-link", &msg);
                }
                break;
            }
            case LINK_CUSTOM_ID:
                if (!set_has(&ix->custom_ids, payload)) {
                    str_set(&msg, SV_LIT("No `:CUSTOM_ID: "));
                    str_append(&msg, payload);
                    str_append_cstr(&msg, "` property in this file.");
                    Diag(diags, row, start, end, ORG_LSP_SEV_WARNING, "unresolved-link", &msg);
                }
                break;
            case LINK_FUZZY:
            default:
                if (!set_has(&ix->names, payload) && !set_has(&ix->radio_targets, payload) &&
                    !set_has(&ix->headline_titles, payload) && !set_has(&ix->custom_ids, payload)) {
                    str_set(&msg, SV_LIT("Nothing in this file is named "));
                    AppendTicked(&msg, payload);
                    str_append_cstr(&msg, " (no `#+NAME:`, `<<target>>`, `:CUSTOM_ID:` or headline).");
                    Diag(diags, row, start, end, ORG_LSP_SEV_WARNING, "unresolved-link", &msg);
                }
                break;
        }
    }
    str_free(&msg);
    str_free(&resolved);
}

// --- Babel header arguments -------------------------------------------

// One `:key value` pair off a `#+begin_src`/`#+HEADER:`/`#+PROPERTY:`
// line. Values run to the next ` :key` at quote depth zero, so
// `:file "a :b.png"` and `:var x="1 2"` survive intact.
typedef struct HeaderArg {
    StrView key;
    size_t key_start, key_end;  // spans the `:key`, colon included
    StrView value;              // trimmed
    size_t value_start, value_end;
} HeaderArg;

typedef ARRAY(HeaderArg) HeaderArgArray;

/** @brief Splits the `:key value` pairs out of a babel header-argument string starting at `from`. */
static void ParseHeaderArgs(StrView line, size_t from, HeaderArgArray *out) {
    size_t i = from;
    while (i < line.len) {
        while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
        if (i >= line.len) break;
        if (line.ptr[i] != ':' || i + 1 >= line.len || isalpha((unsigned char)line.ptr[i + 1]) == 0) {
            // A positional token (the language, or a `-n`/`+r` switch).
            while (i < line.len && line.ptr[i] != ' ' && line.ptr[i] != '\t') i++;
            continue;
        }
        HeaderArg arg;
        arg.key_start = i;
        size_t j = i + 1;
        while (j < line.len && KeyChar(line.ptr[j])) j++;
        arg.key_end = j;
        arg.key = sv_sub(line, i + 1, j - i - 1);
        while (j < line.len && (line.ptr[j] == ' ' || line.ptr[j] == '\t')) j++;
        arg.value_start = j;
        char quote = '\0';
        size_t k = j;
        while (k < line.len) {
            const char c = line.ptr[k];
            if (quote != '\0') {
                if (c == '\\' && k + 1 < line.len) k++;
                else if (c == quote) quote = '\0';
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if ((c == ' ' || c == '\t') && k + 2 < line.len && line.ptr[k + 1] == ':' &&
                       isalpha((unsigned char)line.ptr[k + 2]) != 0) {
                break;
            }
            k++;
        }
        arg.value_end = k;
        arg.value = Trim(sv_sub(line, j, k - j));
        array_push(out, arg);
        i = k;
    }
}

/** @brief Looks up an enumerated header argument's allowed values (NULL-terminated), or NULL when the key takes free-form text. */
static const char *const *HeaderArgValues(StrView key) {
    Str lower = STR_INIT;
    LowerInto(key, &lower);
    const char *const *found = NULL;
    for (size_t k = 0; k < COUNT(kHeaderArgValues) && !found; k++) {
        if (eq_lit(V(&lower), kHeaderArgValues[k].key)) found = kHeaderArgValues[k].values;
    }
    str_free(&lower);
    return found;
}

/** @brief Reports whether a header-argument name is one this server knows. */
static bool KnownHeaderArg(StrView key) {
    for (size_t k = 0; k < COUNT(kHeaderArgs); k++) {
        if (IEqc(key, kHeaderArgs[k].name)) return true;
    }
    return false;
}

/** @brief Reports whether a `#+begin_src` language tag names something babel commonly handles. */
static bool KnownBabelLang(StrView lang) {
    for (size_t k = 0; k < COUNT(kBabelLangs); k++) {
        if (IEqc(lang, kBabelLangs[k].name)) return true;
    }
    for (size_t k = 0; k < COUNT(kOtherKnownLangs); k++) {
        if (IEqc(lang, kOtherKnownLangs[k])) return true;
    }
    return false;
}

/** @brief Validates a babel header-argument list: unknown names, and unknown values for the enumerated ones. */
static void CheckHeaderArgs(int row, StrView line, size_t from, OrgLspDiagArray *diags) {
    HeaderArgArray args = ARRAY_INIT;
    ParseHeaderArgs(line, from, &args);
    Str msg = STR_INIT;
    for (size_t a = 0; a < args.len; a++) {
        const HeaderArg *arg = &args.items[a];
        if (!KnownHeaderArg(arg->key)) {
            str_set(&msg, SV_LIT("`:"));
            str_append(&msg, arg->key);
            str_append_cstr(&msg, "` is not a header argument org or mep defines.");
            WithSuggestion(&msg, ClosestName(arg->key, VOCAB(kHeaderArgs), 2), ":");
            Diag(diags, row, arg->key_start, arg->key_end, ORG_LSP_SEV_HINT, "unknown-header-arg", &msg);
            continue;
        }
        if (IEqc(arg->key, "var") && sv_find_char(arg->value, '=', 0) == SV_NPOS && arg->value.len) {
            DiagC(diags, row, arg->value_start, arg->value_end, ORG_LSP_SEV_WARNING, "bad-var",
                  "`:var` binds a variable: write `:var name=value`.");
            continue;
        }
        const char *const *allowed = HeaderArgValues(arg->key);
        if (allowed == NULL || arg->value.len == 0) continue;
        size_t nallowed = 0;
        while (allowed[nallowed]) nallowed++;
        StrView *pool = (StrView *)malloc(nallowed * sizeof *pool);
        for (size_t k = 0; k < nallowed; k++) pool[k] = sv_from_cstr(allowed[k]);
        // `:results` takes several words at once (`output verbatim
        // replace`); every other enumerated key takes exactly one, but
        // checking word by word is correct for both.
        const StrView value = arg->value;
        size_t w = 0;
        while (w < value.len) {
            while (w < value.len && (value.ptr[w] == ' ' || value.ptr[w] == '\t')) w++;
            const size_t ws = w;
            while (w < value.len && value.ptr[w] != ' ' && value.ptr[w] != '\t') w++;
            if (w == ws) break;
            const StrView word = sv_sub(value, ws, w - ws);
            bool ok = false;
            for (size_t k = 0; k < nallowed; k++) {
                if (IEq(word, pool[k])) ok = true;
            }
            if (!ok) {
                str_clear(&msg);
                AppendTicked(&msg, word);
                str_append_cstr(&msg, " is not a value `:");
                str_append(&msg, arg->key);
                str_append_cstr(&msg, "` accepts.");
                WithSuggestion(&msg, ClosestOfViews(word, pool, nallowed, 2), "");
                Diag(diags, row, arg->value_start + ws, arg->value_start + w, ORG_LSP_SEV_WARNING,
                     "unknown-header-value", &msg);
            }
        }
        free(pool);
    }
    str_free(&msg);
    array_free(&args);
}

/** @brief Validates a `#+begin_src`/special-block opening line: its language and its header arguments. */
static void CheckBlockBegin(int row, StrView line, const BlockMatch *bm, OrgLspDiagArray *diags) {
    Str name = STR_INIT, msg = STR_INIT;
    LowerInto(bm->name, &name);
    if (eq_lit(V(&name), "src")) {
        if (bm->args.len == 0) {
            DiagC(diags, row, bm->name_start, bm->name_end, ORG_LSP_SEV_WARNING, "src-no-language",
                  "This source block names no language, so babel cannot evaluate or highlight it.");
        } else {
            size_t lang_end = bm->args_start;
            while (lang_end < line.len && line.ptr[lang_end] != ' ' && line.ptr[lang_end] != '\t') lang_end++;
            const StrView lang = sv_sub(line, bm->args_start, lang_end - bm->args_start);
            if (lang.len && lang.ptr[0] == ':') {
                DiagC(diags, row, bm->name_start, bm->name_end, ORG_LSP_SEV_WARNING, "src-no-language",
                      "This source block names no language (the first token is a header argument).");
            } else if (!KnownBabelLang(lang)) {
                str_set(&msg, SV_LIT("mep's babel has no "));
                AppendTicked(&msg, lang);
                str_append_cstr(&msg, " language; this block cannot be evaluated.");
                WithSuggestion(&msg, ClosestName(lang, VOCAB(kBabelLangs), 2), "");
                Diag(diags, row, bm->args_start, lang_end, ORG_LSP_SEV_INFORMATION, "unknown-src-language", &msg);
            }
            CheckHeaderArgs(row, line, lang_end, diags);
        }
    } else if (eq_lit(V(&name), "export")) {
        if (bm->args.len == 0) {
            DiagC(diags, row, bm->name_start, bm->name_end, ORG_LSP_SEV_WARNING, "export-no-backend",
                  "An export block names its backend: `#+begin_export html`.");
        }
    } else {
        // Any other name is a legal "special block" (org wraps it in an
        // environment of the same name), so this only fires when the name is
        // within typo distance of a block org gives real meaning to.
        bool known = false;
        for (size_t k = 0; k < COUNT(kBlocks); k++) {
            if (eq_lit(V(&name), kBlocks[k].name)) known = true;
        }
        if (!known) {
            const StrView near = ClosestName(V(&name), VOCAB(kBlocks), 1);
            if (near.len) {
                str_clear(&msg);
                AppendTicked(&msg, bm->name);
                str_append_cstr(&msg, " is exported as a plain special block.");
                WithSuggestion(&msg, near, "begin_");
                Diag(diags, row, bm->name_start, bm->name_end, ORG_LSP_SEV_HINT, "unknown-block", &msg);
            }
        }
    }
    str_free(&name);
    str_free(&msg);
}

static bool tag_char(char c) { return isalnum((unsigned char)c) != 0 || c == '_' || c == '@' || c == '#' || c == '%'; }

/** @brief Validates a headline's priority cookie and trailing tag group, and reports a skipped outline level. */
static void CheckHeadline(int row, StrView line, int level, int prev_level, const DocIndex *ix, OrgLspDiagArray *diags) {
    if (prev_level > 0 && level > prev_level + 1) {
        Str msg = STR_INIT;
        str_appendf(&msg,
                    "Outline level jumps from %d to %d; org treats this as a child, but folding and export numbering "
                    "both skip a level.",
                    prev_level, level);
        Diag(diags, row, 0, (size_t)level, ORG_LSP_SEV_HINT, "level-skip", &msg);
    }
    // Priority cookie: only ever valid directly after the stars, or
    // directly after the TODO keyword.
    size_t p = (size_t)level;
    while (p < line.len && line.ptr[p] == ' ') p++;
    size_t word_end = p;
    while (word_end < line.len && line.ptr[word_end] != ' ') word_end++;
    const StrView first = sv_sub(line, p, word_end - p);
    const StrList *lists[2] = {&ix->todo_keywords, &ix->done_keywords};
    for (int l = 0; l < 2; l++) {
        for (size_t k = 0; k < lists[l]->len; k++) {
            if (sv_eq(first, V(&lists[l]->items[k]))) {
                p = word_end;
                while (p < line.len && line.ptr[p] == ' ') p++;
            }
        }
    }
    if (p + 1 < line.len && line.ptr[p] == '[' && line.ptr[p + 1] == '#') {
        const size_t close = sv_find_char(line, ']', p);
        const size_t len = close == SV_NPOS ? 0 : close - p - 2;
        if (close == SV_NPOS || len != 1) {
            DiagC(diags, row, p, close == SV_NPOS ? line.len : close + 1, ORG_LSP_SEV_WARNING, "bad-priority",
                  "A priority cookie is one character: `[#A]`.");
        }
    }
    // Trailing `:tag1:tag2:` group. Only a group that is already
    // tag-shaped (or tag-shaped apart from spaces) is reported on --
    // otherwise an ordinary headline ending in a colon gets called a
    // malformed tag list.
    size_t e = line.len;
    while (e > 0 && (line.ptr[e - 1] == ' ' || line.ptr[e - 1] == '\t')) e--;
    if (e == 0 || line.ptr[e - 1] != ':') return;
    size_t s = e - 1;
    bool found_start = false;
    while (s > 0) {
        s--;
        if (line.ptr[s] == ':' && (line.ptr[s - 1] == ' ' || line.ptr[s - 1] == '\t')) {
            found_start = true;
            break;
        }
    }
    if (!found_start || s + 1 >= e) return;
    const StrView group = sv_sub(line, s + 1, e - s - 2);  // between the outer colons
    bool tag_chars = true, has_space = false, empty_segment = group.len == 0;
    size_t segment = 0;
    for (size_t k = 0; k <= group.len; k++) {
        const char c = k < group.len ? group.ptr[k] : ':';
        if (c == ':') {
            if (segment == 0) empty_segment = true;
            segment = 0;
            continue;
        }
        if (c == ' ' || c == '\t') {
            has_space = true;
            continue;
        }
        if (!tag_char(c)) tag_chars = false;
        segment++;
    }
    if (!tag_chars) return;  // not a tag group at all, just prose
    if (has_space) {
        DiagC(diags, row, s, e, ORG_LSP_SEV_WARNING, "bad-tags",
              "Tags may not contain spaces; org will not recognize this as a tag list.");
    } else if (empty_segment) {
        DiagC(diags, row, s, e, ORG_LSP_SEV_WARNING, "bad-tags",
              "Empty tag in this tag list (`::` has nothing between the colons).");
    }
}

/** @brief Validates a `#+TODO:`/`#+SEQ_TODO:`/`#+TYP_TODO:` keyword sequence. */
static void CheckTodoLine(int row, const KeywordMatch *km, OrgLspDiagArray *diags) {
    Str msg = STR_INIT;
    const StrView v = km->value;
    if (v.len == 0) {
        str_set(&msg, SV_LIT("`#+"));
        str_append(&msg, km->key);
        str_append_cstr(&msg, ":` needs at least one keyword, e.g. `TODO | DONE`.");
        Diag(diags, row, km->key_start, km->key_end, ORG_LSP_SEV_WARNING, "bad-todo-line", &msg);
        return;
    }
    int bars = 0;
    size_t i = 0;
    while (i < v.len) {
        while (i < v.len && (v.ptr[i] == ' ' || v.ptr[i] == '\t')) i++;
        const size_t start = i;
        while (i < v.len && v.ptr[i] != ' ' && v.ptr[i] != '\t') i++;
        if (i == start) break;
        const StrView tok = sv_sub(v, start, i - start);
        if (eq_lit(tok, "|")) {
            bars++;
            continue;
        }
        // `NEXT(n)` / `WAIT(w@/!)`: the fast-select/logging suffix.
        StrView bare = tok;
        const size_t paren = sv_find_char(bare, '(', 0);
        if (paren != SV_NPOS) {
            if (bare.ptr[bare.len - 1] != ')') {
                str_set(&msg, SV_LIT("Unclosed `(` in TODO keyword "));
                AppendTicked(&msg, tok);
                str_push(&msg, '.');
                Diag(diags, row, km->value_start + start, km->value_start + i, ORG_LSP_SEV_WARNING, "bad-todo-line", &msg);
                continue;
            }
            bare = sv_sub(bare, 0, paren);
        }
        if (bare.len == 0) {
            DiagC(diags, row, km->value_start + start, km->value_start + i, ORG_LSP_SEV_WARNING, "bad-todo-line",
                  "A TODO keyword needs a name before its `(...)` fast-select key.");
            continue;
        }
        for (size_t k = 0; k < bare.len; k++) {
            const char c = bare.ptr[k];
            if (isalnum((unsigned char)c) == 0 && c != '_' && c != '-') {
                str_set(&msg, SV_LIT("TODO keyword "));
                AppendTicked(&msg, bare);
                str_append_cstr(&msg, " contains characters org does not allow in one.");
                Diag(diags, row, km->value_start + start, km->value_start + i, ORG_LSP_SEV_WARNING, "bad-todo-line", &msg);
                break;
            }
        }
    }
    if (bars > 1) {
        DiagC(diags, row, km->value_start, km->value_start + v.len, ORG_LSP_SEV_WARNING, "bad-todo-line",
              "A TODO sequence has at most one `|` separating the not-done from the done keywords.");
    }
    str_free(&msg);
}

/** @brief Validates a `#+OPTIONS:` line's `key:value` switches. */
static void CheckOptionsLine(int row, const KeywordMatch *km, OrgLspDiagArray *diags) {
    const StrView v = km->value;
    Str msg = STR_INIT;
    StrView pool[COUNT(kOptions)];
    for (size_t k = 0; k < COUNT(kOptions); k++) pool[k] = sv_from_cstr(kOptions[k].name);
    size_t i = 0;
    while (i < v.len) {
        while (i < v.len && (v.ptr[i] == ' ' || v.ptr[i] == '\t')) i++;
        const size_t start = i;
        while (i < v.len && v.ptr[i] != ' ' && v.ptr[i] != '\t') i++;
        if (i == start) break;
        const StrView tok = sv_sub(v, start, i - start);
        const size_t colon = sv_find_char(tok, ':', 0);
        if (colon == SV_NPOS) {
            DiagC(diags, row, km->value_start + start, km->value_start + i, ORG_LSP_SEV_WARNING, "bad-option",
                  "`#+OPTIONS:` switches are written `key:value`, e.g. `toc:nil`.");
            continue;
        }
        const StrView key = sv_sub(tok, 0, colon + 1);
        bool known = false;
        for (size_t k = 0; k < COUNT(kOptions); k++) {
            if (sv_eq(key, pool[k])) known = true;
        }
        if (!known) {
            str_clear(&msg);
            AppendTicked(&msg, key);
            str_append_cstr(&msg, " is not an export option org defines.");
            WithSuggestion(&msg, ClosestOfViews(key, pool, COUNT(kOptions), 1), "");
            Diag(diags, row, km->value_start + start, km->value_start + start + colon + 1, ORG_LSP_SEV_HINT,
                 "unknown-option", &msg);
        }
    }
    str_free(&msg);
}

/** @brief Validates a `#+STARTUP:` line's words. */
static void CheckStartupLine(int row, const KeywordMatch *km, OrgLspDiagArray *diags) {
    const StrView v = km->value;
    Str msg = STR_INIT;
    size_t i = 0;
    while (i < v.len) {
        while (i < v.len && (v.ptr[i] == ' ' || v.ptr[i] == '\t')) i++;
        const size_t start = i;
        while (i < v.len && v.ptr[i] != ' ' && v.ptr[i] != '\t') i++;
        if (i == start) break;
        const StrView tok = sv_sub(v, start, i - start);
        bool known = false;
        for (size_t k = 0; k < COUNT(kStartup); k++) {
            if (IEqc(tok, kStartup[k].name)) known = true;
        }
        if (!known) {
            str_clear(&msg);
            AppendTicked(&msg, tok);
            str_append_cstr(&msg, " is not a `#+STARTUP:` word org defines.");
            WithSuggestion(&msg, ClosestName(tok, VOCAB(kStartup), 2), "");
            Diag(diags, row, km->value_start + start, km->value_start + i, ORG_LSP_SEV_HINT, "unknown-startup", &msg);
        }
    }
    str_free(&msg);
}

/** @brief Reports whether a keyword name is one of the open-ended backend-prefixed families (`ATTR_*`, `LATEX_*`, ...). */
static bool HasOpenEndedKeywordPrefix(StrView key) {
    Str upper = STR_INIT;
    UpperInto(key, &upper);
    bool found = false;
    for (size_t k = 0; k < COUNT(kKeywordPrefixes) && !found; k++) {
        found = sv_starts_with(V(&upper), sv_from_cstr(kKeywordPrefixes[k]));
    }
    str_free(&upper);
    return found;
}

// Footnote positions under one label (std::map<std::string, std::vector<std::pair<int, size_t>>>).
typedef struct FnPos {
    int row;
    size_t col;
} FnPos;
typedef ARRAY(FnPos) FnPosArray;

static void fn_add(StrMap *m, StrView label, int row, size_t col) {
    bool added = false;
    FnPosArray *a = (FnPosArray *)strmap_put(m, label, &added);
    if (added) memset(a, 0, sizeof *a);
    FnPos p = {row, col};
    array_push(a, p);
}

static void fn_map_free(StrMap *m) {
    for (size_t k = 0; k < strmap_len(m); k++) array_free((FnPosArray *)strmap_value_at(m, k));
    strmap_free(m);
}

static int cmp_diag(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OrgLspDiag *x = (const OrgLspDiag *)a, *y = (const OrgLspDiag *)b;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    return x->col_start < y->col_start ? -1 : (x->col_start > y->col_start ? 1 : 0);
}

void org_lsp_diagnostics(const StrView *lines, size_t n, const OrgLspOpts *opts, OrgLspDiagArray *diags) {
    StructureResult structure;
    ScanStructure(lines, n, &structure);
    for (size_t k = 0; k < structure.diags.len; k++) array_push(diags, structure.diags.items[k]);
    array_free(&structure.diags);
    DocIndex ix;
    BuildDocIndex(lines, n, structure.states, &ix);

    // Footnotes are the one check that cannot be decided line by line:
    // a reference is only dangling once the *whole* document has been
    // read, so both sides are collected here and reconciled at the end.
    StrMap fn_defs, fn_refs, name_first_line;
    strmap_init(&fn_defs, sizeof(FnPosArray));
    strmap_init(&fn_refs, sizeof(FnPosArray));
    strmap_init(&name_first_line, sizeof(int));
    int prev_level = 0;
    bool planning_ok = false;  // the previous line was a headline or a planning line
    Str msg = STR_INIT, key = STR_INIT, resolved = STR_INIT;
    TimestampSpanArray spans = ARRAY_INIT;

    for (size_t idx = 0; idx < n; idx++) {
        const StrView line = lines[idx];
        const int row = (int)idx;
        const LineState *st = &structure.states[idx];
        if (st->in_literal) {
            planning_ok = false;
            continue;
        }

        const int level = org_headline_level(line);
        if (level > 0) {
            CheckHeadline(row, line, level, prev_level, &ix, diags);
            prev_level = level;
        } else if (st->is_block_begin) {
            const BlockMatch bm = MatchBlock(line);
            if (bm.ok) CheckBlockBegin(row, line, &bm, diags);
        } else if (!st->is_block_end && !st->in_drawer && !st->is_drawer_begin && !st->is_drawer_end) {
            // `#+end_src` and `#+END:` are block markers ScanStructure
            // already accounted for; running the keyword checks over them
            // would call every closer a keyword missing its colon.
            const KeywordMatch km = MatchKeyword(line);
            if (km.ok) {
                UpperInto(km.key, &key);
                const StrView k = V(&key);
                if (eq_lit(k, "TODO") || eq_lit(k, "SEQ_TODO") || eq_lit(k, "TYP_TODO")) {
                    CheckTodoLine(row, &km, diags);
                } else if (eq_lit(k, "OPTIONS")) {
                    CheckOptionsLine(row, &km, diags);
                } else if (eq_lit(k, "STARTUP")) {
                    CheckStartupLine(row, &km, diags);
                } else if (eq_lit(k, "HEADER") || eq_lit(k, "PROPERTY")) {
                    // `#+PROPERTY: header-args :results output` -- the
                    // header arguments start after the property name.
                    size_t from = km.value_start;
                    if (eq_lit(k, "PROPERTY")) {
                        while (from < line.len && (line.ptr[from] == ' ' || line.ptr[from] == '\t')) from++;
                        while (from < line.len && line.ptr[from] != ' ' && line.ptr[from] != '\t') from++;
                    }
                    CheckHeaderArgs(row, line, from, diags);
                } else if (eq_lit(k, "NAME")) {
                    if (km.value.len) {
                        const int *first = (const int *)strmap_get(&name_first_line, km.value);
                        if (first) {
                            str_set(&msg, SV_LIT("`#+NAME: "));
                            str_append(&msg, km.value);
                            str_appendf(&msg, "` is already used on line %d; `[[", *first + 1);
                            str_append(&msg, km.value);
                            str_append_cstr(&msg, "]]` and `#+CALL:` resolve to the first one.");
                            Diag(diags, row, km.value_start, line.len, ORG_LSP_SEV_WARNING, "duplicate-name", &msg);
                        } else {
                            *(int *)strmap_put(&name_first_line, km.value, NULL) = row;
                        }
                    }
                } else if (eq_lit(k, "INCLUDE")) {
                    if (opts->check_files && km.value.len) {
                        StrView path = km.value;
                        if (path.ptr[0] == '"') {
                            const size_t close = sv_find_char(path, '"', 1);
                            path = close == SV_NPOS ? sv_tail(path, 1) : sv_sub(path, 1, close - 1);
                        } else {
                            for (size_t q = 0; q < path.len; q++) {
                                if (path.ptr[q] == ' ' || path.ptr[q] == '\t') {
                                    path.len = q;
                                    break;
                                }
                            }
                        }
                        const size_t sep = sv_find(path, SV_LIT("::"), 0);
                        if (sep != SV_NPOS) path = sv_sub(path, 0, sep);
                        ResolveLinkPath(path, opts, &resolved);
                        if (resolved.len && !PathExists(&resolved)) {
                            str_set(&msg, SV_LIT("`#+INCLUDE:` target "));
                            AppendTicked(&msg, path);
                            str_append_cstr(&msg, " does not exist.");
                            Diag(diags, row, km.value_start, line.len, ORG_LSP_SEV_WARNING, "missing-file", &msg);
                        }
                    }
                } else if (!HasOpenEndedKeywordPrefix(km.key)) {
                    bool known = false;
                    for (size_t q = 0; q < COUNT(kKeywords); q++) {
                        if (eq_lit(k, kKeywords[q].name)) known = true;
                    }
                    if (!known) {
                        const StrView near = ClosestName(km.key, VOCAB(kKeywords), 2);
                        str_set(&msg, SV_LIT("`#+"));
                        str_append(&msg, km.key);
                        str_append_cstr(&msg, ":` is not a keyword org defines; it is ignored on export.");
                        WithSuggestion(&msg, near, "#+");
                        Diag(diags, row, km.key_start - 2, km.key_end,
                             near.len == 0 ? ORG_LSP_SEV_HINT : ORG_LSP_SEV_WARNING, "unknown-keyword", &msg);
                    }
                }
            } else if (km.has_prefix && km.key.len && !IsCommentLine(line)) {
                str_set(&msg, SV_LIT("`#+"));
                str_append(&msg, km.key);
                str_append_cstr(&msg, "` is missing its `:`; org reads this line as ordinary text.");
                Diag(diags, row, km.key_start - 2, km.key_end, ORG_LSP_SEV_WARNING, "keyword-no-colon", &msg);
            }
        }

        // A planning line only counts where org looks for one. Written
        // anywhere else it silently does nothing, which is exactly the
        // kind of quiet no-op worth a diagnostic -- but only when it
        // carries a timestamp, so prose like "DEADLINE: next Friday" in a
        // paragraph is left alone.
        if (level == 0 && IsPlanningLine(line) && !planning_ok && !st->in_drawer && !st->in_block &&
            sv_find_char(line, '<', 0) != SV_NPOS) {
            DiagLine(diags, row, line, ORG_LSP_SEV_WARNING, "misplaced-planning",
                     "A SCHEDULED/DEADLINE/CLOSED line is only recognized directly under its headline.");
        }

        bool *mask = InlineLiteralMask(line);
        array_clear(&spans);
        ScanTimestampSpans(line, mask, &spans);
        for (size_t s = 0; s < spans.len; s++) CheckTimestamp(row, &spans.items[s], diags);
        if (!st->in_drawer) CheckLinks(row, line, mask, &ix, opts, diags);

        // Footnotes. A definition is `[fn:label]` starting in column 0;
        // the same syntax anywhere else is a reference. `[fn:label:text]`
        // and `[fn::text]` are inline definitions, which also count as a
        // reference at that spot.
        for (size_t i = 0; i + 3 < line.len; i++) {
            if (mask[i] || line.ptr[i] != '[' || memcmp(line.ptr + i, "[fn:", 4) != 0) continue;
            size_t j = i + 4;
            while (j < line.len && line.ptr[j] != ']' && line.ptr[j] != ':') j++;
            if (j >= line.len) break;
            const StrView label = sv_sub(line, i + 4, j - i - 4);
            const bool inline_def = line.ptr[j] == ':';
            const bool is_def = i == 0 || inline_def;
            if (label.len) {
                if (is_def) fn_add(&fn_defs, label, row, i);
                if (!inline_def && i != 0) fn_add(&fn_refs, label, row, i);
                if (inline_def) fn_add(&fn_refs, label, row, i);
            }
            i = j;
        }
        free(mask);

        planning_ok = level > 0 || (planning_ok && IsPlanningLine(line));
    }

    {
        size_t *order = strmap_sorted_order(&fn_defs);
        for (size_t o = 0; o < strmap_len(&fn_defs); o++) {
            const StrView label = strmap_key_at(&fn_defs, order[o]);
            const FnPosArray *defs = (const FnPosArray *)strmap_value_at(&fn_defs, order[o]);
            if (defs->len > 1) {
                for (size_t k = 1; k < defs->len; k++) {
                    str_set(&msg, SV_LIT("Footnote "));
                    AppendTicked(&msg, label);
                    str_appendf(&msg, " is already defined on line %d.", defs->items[0].row + 1);
                    Diag(diags, defs->items[k].row, defs->items[k].col, defs->items[k].col + label.len + 5,
                         ORG_LSP_SEV_ERROR, "duplicate-footnote", &msg);
                }
            }
            if (!strmap_has(&fn_refs, label)) {
                str_set(&msg, SV_LIT("Footnote "));
                AppendTicked(&msg, label);
                str_append_cstr(&msg, " is defined but never referenced.");
                Diag(diags, defs->items[0].row, defs->items[0].col, defs->items[0].col + label.len + 5, ORG_LSP_SEV_HINT,
                     "unused-footnote", &msg);
            }
        }
        free(order);
    }
    {
        size_t *order = strmap_sorted_order(&fn_refs);
        for (size_t o = 0; o < strmap_len(&fn_refs); o++) {
            const StrView label = strmap_key_at(&fn_refs, order[o]);
            if (strmap_has(&fn_defs, label)) continue;
            const FnPosArray *refs = (const FnPosArray *)strmap_value_at(&fn_refs, order[o]);
            for (size_t k = 0; k < refs->len; k++) {
                str_set(&msg, SV_LIT("Footnote "));
                AppendTicked(&msg, label);
                str_append_cstr(&msg, " is never defined.");
                Diag(diags, refs->items[k].row, refs->items[k].col, refs->items[k].col + label.len + 5,
                     ORG_LSP_SEV_WARNING, "undefined-footnote", &msg);
            }
        }
        free(order);
    }

    sort_stable(diags->items, diags->len, sizeof *diags->items, cmp_diag, NULL);
    fn_map_free(&fn_defs);
    fn_map_free(&fn_refs);
    strmap_free(&name_first_line);
    array_free(&spans);
    str_free(&msg);
    str_free(&key);
    str_free(&resolved);
    index_free(&ix);
    structure.diags.len = 0;
    structure_free(&structure);
}

// --- Completion plumbing ----------------------------------------------

// The cursor's own word, as mep's completion client computes it: the
// alnum/underscore run ending at the cursor. Every candidate this server
// returns replaces exactly that run and nothing wider, because
// ed_accept_completion ignores `textEdit` and splices over precisely
// this span (see org_lsp.h's note on insert_text).
typedef struct CompletionCtx {
    StrView line;
    size_t col;
    size_t word_start;
    StrView word;
    StrView before;  // line[0, word_start)
} CompletionCtx;

/** @brief Builds the cursor's completion context (its alnum/underscore word and the text before it). */
static CompletionCtx MakeCtx(StrView line, size_t col) {
    CompletionCtx ctx;
    ctx.line = line;
    ctx.col = col < line.len ? col : line.len;
    size_t start = ctx.col;
    while (start > 0 && IsWordChar(line.ptr[start - 1])) start--;
    ctx.word_start = start;
    ctx.word = sv_sub(line, start, ctx.col - start);
    ctx.before = sv_sub(line, 0, start);
    return ctx;
}

// Org accepts `#+TITLE:` and `#+title:` alike, so a candidate is offered
// in whichever case the user has already started typing -- and its first
// bytes are then overwritten with the literal typed prefix, so a client
// that filters candidates by exact prefix (mep's does) can never drop its
// own suggestion on a case mismatch.
/** @brief Adjusts a candidate's case to the typed prefix and splices that literal prefix onto its front. */
static void CaseAdjust(StrView canonical, StrView word, bool fold, Str *out) {
    str_set(out, canonical);
    if (!fold || word.len == 0) return;
    bool has_lower = false, has_upper = false;
    for (size_t k = 0; k < word.len; k++) {
        if (islower((unsigned char)word.ptr[k]) != 0) has_lower = true;
        if (isupper((unsigned char)word.ptr[k]) != 0) has_upper = true;
    }
    if (has_lower) {
        for (size_t k = 0; k < out->len; k++) out->ptr[k] = (char)tolower((unsigned char)out->ptr[k]);
    } else if (has_upper) {
        for (size_t k = 0; k < out->len; k++) out->ptr[k] = (char)toupper((unsigned char)out->ptr[k]);
    }
    if (word.len <= out->len) memcpy(out->ptr, word.ptr, word.len);
}

void org_lsp_items_free(OrgLspItemArray *items) {
    for (size_t i = 0; i < items->len; i++) {
        str_free(&items->items[i].label);
        str_free(&items->items[i].insert_text);
        str_free(&items->items[i].detail);
        str_free(&items->items[i].documentation);
    }
    array_free(items);
}

/** @brief Adds one candidate if it matches the typed word, with `fold` selecting case-insensitive org-keyword matching. */
static void Emit(OrgLspItemArray *out, const CompletionCtx *ctx, StrView canonical, OrgLspItemKind kind, StrView detail,
                 StrView doc, bool fold) {
    if (canonical.len < ctx->word.len) return;
    const StrView head = sv_make(canonical.ptr, ctx->word.len);
    const bool matches = fold ? IEq(head, ctx->word) : sv_eq(head, ctx->word);
    if (!matches) return;
    OrgLspItem item;
    memset(&item, 0, sizeof item);
    CaseAdjust(canonical, ctx->word, fold, &item.insert_text);
    item.label = str_from(V(&item.insert_text));
    item.kind = kind;
    item.detail = str_from(detail);
    item.documentation = str_from(doc);
    item.replace_start = (int)ctx->word_start;
    item.replace_end = (int)ctx->col;
    array_push(out, item);
}

static void EmitC(OrgLspItemArray *out, const CompletionCtx *ctx, const char *canonical, OrgLspItemKind kind,
                  const char *detail, const char *doc, bool fold) {
    Emit(out, ctx, sv_from_cstr(canonical), kind, sv_from_cstr(detail), sv_from_cstr(doc), fold);
}

/** @brief Adds every entry of a vocabulary table as a candidate, with a fixed prefix/suffix around the name. */
static void EmitVocab(OrgLspItemArray *out, const CompletionCtx *ctx, Vocab vocab, OrgLspItemKind kind, bool fold,
                      const char *prefix, const char *suffix) {
    Str cand = STR_INIT;
    for (size_t k = 0; k < vocab.len; k++) {
        str_set(&cand, sv_from_cstr(prefix));
        str_append_cstr(&cand, vocab.items[k].name);
        str_append_cstr(&cand, suffix);
        Emit(out, ctx, V(&cand), kind, sv_from_cstr(vocab.items[k].detail), sv_from_cstr(vocab.items[k].doc), fold);
    }
    str_free(&cand);
}

/** @brief Adds every string of a set (in key order) as a candidate with a shared detail annotation. */
static void EmitSet(OrgLspItemArray *out, const CompletionCtx *ctx, const StrSet *values, OrgLspItemKind kind,
                    const char *detail, const char *suffix) {
    size_t n = 0;
    StrView *sorted = set_sorted(values, &n);
    Str cand = STR_INIT;
    for (size_t k = 0; k < n; k++) {
        str_set(&cand, sorted[k]);
        str_append_cstr(&cand, suffix);
        Emit(out, ctx, V(&cand), kind, sv_from_cstr(detail), EMPTY(), false);
    }
    str_free(&cand);
    free(sorted);
}

// An unclosed `[[` before the cursor: the target being typed, and where
// it starts. `in_description` is true once a `][` has been passed, where
// org expects free text and this server has nothing to offer.
typedef struct LinkCtx {
    bool active;
    bool in_description;
    size_t target_start;
} LinkCtx;

/** @brief Detects whether the cursor sits inside an unclosed `[[...]]` link, and where that link's target begins. */
static LinkCtx FindLinkCtx(StrView line, size_t col) {
    LinkCtx ctx = {false, false, 0};
    size_t open = SV_NPOS;
    for (size_t i = 0; i + 1 < col; i++) {
        if (line.ptr[i] == '[' && line.ptr[i + 1] == '[') {
            open = i;
            i++;
        } else if (line.ptr[i] == ']' && line.ptr[i + 1] == ']') {
            open = SV_NPOS;
            i++;
        }
    }
    if (open == SV_NPOS) return ctx;
    ctx.active = true;
    ctx.target_start = open + 2;
    const StrView inner = sv_sub(line, ctx.target_start, col - ctx.target_start);
    ctx.in_description = sv_find(inner, SV_LIT("]["), 0) != SV_NPOS;
    return ctx;
}

/**
 * @brief Offers every entry of a directory as a file/folder candidate (subdirectory names get a `/`).
 *
 * The entries come in name order (fs_list_dir); std::filesystem's
 * directory_iterator, which this replaces, gave readdir's unspecified one.
 */
static void EmitDir(OrgLspItemArray *out, const CompletionCtx *ctx, const Str *dir) {
    StrList names = STRLIST_INIT;
    if (!fs_list_dir(str_cstr(dir), &names)) return;
    Str full = STR_INIT, cand = STR_INIT;
    for (size_t k = 0; k < names.len; k++) {
        str_set(&full, V(dir));
        str_push(&full, '/');
        str_append(&full, V(&names.items[k]));
        const bool is_dir = fs_is_dir(str_cstr(&full));
        str_set(&cand, V(&names.items[k]));
        if (is_dir) str_push(&cand, '/');
        Emit(out, ctx, V(&cand), is_dir ? ORG_LSP_KIND_FOLDER : ORG_LSP_KIND_FILE,
             sv_from_cstr(is_dir ? "directory" : "file"), EMPTY(), false);
    }
    str_free(&full);
    str_free(&cand);
    strlist_free(&names);
}

/** @brief Offers link targets: schemes, on-disk paths, headline titles, `#+NAME:`s, radio targets and custom ids. */
static void CompleteLinkTarget(OrgLspItemArray *out, const CompletionCtx *ctx, const LinkCtx *link, const DocIndex *ix,
                               const OrgLspOpts *opts) {
    const StrView typed = sv_sub(ctx->line, link->target_start, ctx->word_start - link->target_start);
    if (typed.len && typed.ptr[0] == '*') {
        EmitSet(out, ctx, &ix->headline_titles, ORG_LSP_KIND_REFERENCE, "headline", "");
        return;
    }
    if (typed.len && typed.ptr[0] == '#') {
        EmitSet(out, ctx, &ix->custom_ids, ORG_LSP_KIND_REFERENCE, ":CUSTOM_ID:", "");
        return;
    }
    Str dir = STR_INIT;
    const bool path_context = sv_find_char(typed, '/', 0) != SV_NPOS || IStartsWith(typed, "file:") ||
                              IStartsWith(typed, "./") || IStartsWith(typed, "../");
    if (path_context) {
        if (opts->check_files) {
            StrView rel = typed;
            if (IStartsWith(rel, "file:")) rel = sv_tail(rel, 5);
            const size_t slash = sv_rfind_char(rel, '/');
            const StrView sub = slash == SV_NPOS ? EMPTY() : sv_sub(rel, 0, slash + 1);
            ResolveLinkPath(sub.len == 0 ? SV_LIT(".") : sub, opts, &dir);
            if (dir.len) EmitDir(out, ctx, &dir);
        }
        str_free(&dir);
        return;
    }
    // A bare target: everything an internal link can name, plus the
    // scheme prefixes that start an external one.
    static const char *const kSchemes[] = {"file:", "https://", "http://", "id:", "mailto:", "attachment:", "elisp:", "shell:"};
    for (size_t k = 0; k < COUNT(kSchemes); k++) EmitC(out, ctx, kSchemes[k], ORG_LSP_KIND_MODULE, "link scheme", "", false);
    EmitSet(out, ctx, &ix->names, ORG_LSP_KIND_REFERENCE, "#+NAME:", "");
    EmitSet(out, ctx, &ix->radio_targets, ORG_LSP_KIND_REFERENCE, "<<target>>", "");
    EmitSet(out, ctx, &ix->custom_ids, ORG_LSP_KIND_REFERENCE, ":CUSTOM_ID:", "");
    EmitSet(out, ctx, &ix->headline_titles, ORG_LSP_KIND_REFERENCE, "headline", "");
    if (opts->check_files) {
        ResolveLinkPath(SV_LIT("."), opts, &dir);
        if (dir.len) EmitDir(out, ctx, &dir);
    }
    str_free(&dir);
}

/** @brief The completion candidates for a cursor position (see org_lsp_completions). */
static void Completions(const StrView *lines, size_t n, int line, const CompletionCtx *ctx, const StructureResult *structure,
                        const DocIndex *ix, const OrgLspOpts *opts, OrgLspItemArray *out) {
    const StrView text = lines[line];
    const LineState *st = &structure->states[line];

    // 1. Inside `[[...]]`.
    const LinkCtx link = FindLinkCtx(text, ctx->col);
    if (link.active) {
        if (!link.in_description) CompleteLinkTarget(out, ctx, &link, ix, opts);
        return;
    }

    // 2. Inside `[fn:`.
    {
        size_t fn = SV_NPOS;
        for (size_t k = ctx->before.len; k >= 4; k--) {
            if (memcmp(ctx->before.ptr + k - 4, "[fn:", 4) == 0) {
                fn = k - 4;
                break;
            }
        }
        if (fn != SV_NPOS && sv_find_char(ctx->line, ']', fn) >= ctx->col) {
            StrSet labels;
            set_init(&labels);
            for (size_t i = 0; i < n; i++) {
                if (structure->states[i].in_literal) continue;
                const StrView l = lines[i];
                if (l.len < 4 || memcmp(l.ptr, "[fn:", 4) != 0) continue;
                const size_t close = sv_find_any(l, "]:", 4);
                if (close != SV_NPOS && close > 4) set_add(&labels, sv_sub(l, 4, close - 4));
            }
            EmitSet(out, ctx, &labels, ORG_LSP_KIND_REFERENCE, "footnote", "");
            set_free(&labels);
            return;
        }
    }

    // 3. `\entity`.
    if (ctx->before.len && ctx->before.ptr[ctx->before.len - 1] == '\\') {
        EmitVocab(out, ctx, VOCAB(kEntities), ORG_LSP_KIND_CONSTANT, false, "", "");
        return;
    }

    // 4. Headline line: TODO keywords, the priority cookie, tags.
    const int level = org_headline_level(text);
    if (level > 0) {
        size_t after_stars = (size_t)level;
        while (after_stars < text.len && text.ptr[after_stars] == ' ') after_stars++;
        if (ctx->word_start == after_stars) {
            for (size_t k = 0; k < ix->todo_keywords.len; k++)
                Emit(out, ctx, V(&ix->todo_keywords.items[k]), ORG_LSP_KIND_KEYWORD, SV_LIT("TODO keyword"), EMPTY(), false);
            for (size_t k = 0; k < ix->done_keywords.len; k++)
                Emit(out, ctx, V(&ix->done_keywords.items[k]), ORG_LSP_KIND_KEYWORD, SV_LIT("DONE keyword"), EMPTY(), false);
            return;
        }
        if (sv_ends_with(ctx->before, SV_LIT("[#"))) {
            EmitC(out, ctx, "A", ORG_LSP_KIND_ENUM_MEMBER, "priority", "", false);
            EmitC(out, ctx, "B", ORG_LSP_KIND_ENUM_MEMBER, "priority", "", false);
            EmitC(out, ctx, "C", ORG_LSP_KIND_ENUM_MEMBER, "priority", "", false);
            return;
        }
        if (ctx->before.len && ctx->before.ptr[ctx->before.len - 1] == ':') {
            EmitSet(out, ctx, &ix->tags, ORG_LSP_KIND_ENUM_MEMBER, "tag", ":");
            return;
        }
    }

    // 5. Inside a `:PROPERTIES:` drawer.
    if (st->in_drawer && eq_lit(V(&st->drawer_name), "PROPERTIES") && eq_lit(Trim(ctx->before), ":")) {
        EmitVocab(out, ctx, VOCAB(kProperties), ORG_LSP_KIND_PROPERTY, false, "", ":");
        return;
    }

    // 6. A `#+begin_...` opening line: language, header-argument names,
    //    header-argument values.
    const BlockMatch bm = MatchBlock(text);
    if (bm.ok && !bm.is_end && ctx->word_start >= bm.args_start) {
        const bool src = IEqc(bm.name, "src");
        if (ctx->word_start == bm.args_start) {
            if (src) {
                EmitVocab(out, ctx, VOCAB(kBabelLangs), ORG_LSP_KIND_MODULE, false, "", "");
            } else if (IEqc(bm.name, "export")) {
                static const char *const kBackends[] = {"html", "latex", "ascii", "beamer", "texinfo", "odt", "md"};
                for (size_t k = 0; k < COUNT(kBackends); k++)
                    EmitC(out, ctx, kBackends[k], ORG_LSP_KIND_MODULE, "export backend", "", false);
            }
            return;
        }
        if (ctx->before.len && ctx->before.ptr[ctx->before.len - 1] == ':') {
            EmitVocab(out, ctx, VOCAB(kHeaderArgs), ORG_LSP_KIND_PROPERTY, false, "", "");
            return;
        }
        HeaderArgArray args = ARRAY_INIT;
        ParseHeaderArgs(text, bm.args_start, &args);
        for (size_t a = 0; a < args.len; a++) {
            const HeaderArg *arg = &args.items[a];
            if (ctx->word_start < arg->value_start || ctx->word_start > arg->value_end) continue;
            const char *const *allowed = HeaderArgValues(arg->key);
            if (allowed != NULL) {
                Str detail = str_from(SV_LIT(":"));
                str_append(&detail, arg->key);
                str_append_cstr(&detail, " value");
                for (size_t k = 0; allowed[k]; k++)
                    Emit(out, ctx, sv_from_cstr(allowed[k]), ORG_LSP_KIND_ENUM_MEMBER, V(&detail), EMPTY(), false);
                str_free(&detail);
            }
            break;
        }
        array_free(&args);
        return;
    }

    // 7. Keyword-line values (`#+OPTIONS:`, `#+STARTUP:`, ...).
    const KeywordMatch km = MatchKeyword(text);
    if (km.ok && ctx->word_start >= km.value_start) {
        Str key = STR_INIT;
        UpperInto(km.key, &key);
        const StrView k = V(&key);
        if (eq_lit(k, "OPTIONS")) {
            EmitVocab(out, ctx, VOCAB(kOptions), ORG_LSP_KIND_PROPERTY, false, "", "");
        } else if (eq_lit(k, "STARTUP")) {
            EmitVocab(out, ctx, VOCAB(kStartup), ORG_LSP_KIND_ENUM_MEMBER, false, "", "");
        } else if (eq_lit(k, "FILETAGS") || eq_lit(k, "TAGS")) {
            EmitSet(out, ctx, &ix->tags, ORG_LSP_KIND_ENUM_MEMBER, "tag", ":");
        } else if (eq_lit(k, "CALL")) {
            EmitSet(out, ctx, &ix->names, ORG_LSP_KIND_FUNCTION, "#+NAME:", "");
        } else if (eq_lit(k, "TODO") || eq_lit(k, "SEQ_TODO") || eq_lit(k, "TYP_TODO")) {
            static const char *const kWorkflow[] = {"TODO", "NEXT", "WAITING", "HOLD", "DONE", "CANCELED"};
            for (size_t q = 0; q < COUNT(kWorkflow); q++)
                EmitC(out, ctx, kWorkflow[q], ORG_LSP_KIND_KEYWORD, "workflow keyword", "", false);
        } else if (eq_lit(k, "PROPERTY") || eq_lit(k, "HEADER")) {
            if (ctx->before.len && ctx->before.ptr[ctx->before.len - 1] == ':') {
                EmitVocab(out, ctx, VOCAB(kHeaderArgs), ORG_LSP_KIND_PROPERTY, false, "", "");
            } else if (eq_lit(k, "PROPERTY")) {
                EmitC(out, ctx, "header-args", ORG_LSP_KIND_PROPERTY, "babel defaults",
                      "Default header arguments for every source block in this file.", false);
                Str cand = STR_INIT, doc = STR_INIT;
                for (size_t q = 0; q < COUNT(kBabelLangs); q++) {
                    str_set(&cand, SV_LIT("header-args:"));
                    str_append_cstr(&cand, kBabelLangs[q].name);
                    str_set(&doc, SV_LIT("Default header arguments for "));
                    str_append_cstr(&doc, kBabelLangs[q].name);
                    str_append_cstr(&doc, " source blocks in this file.");
                    Emit(out, ctx, V(&cand), ORG_LSP_KIND_PROPERTY, SV_LIT("babel defaults"), V(&doc), false);
                }
                str_free(&cand);
                str_free(&doc);
                EmitVocab(out, ctx, VOCAB(kProperties), ORG_LSP_KIND_PROPERTY, false, "", "");
            }
        } else if (eq_lit(k, "INCLUDE") && opts->check_files) {
            Str dir = STR_INIT;
            ResolveLinkPath(SV_LIT("."), opts, &dir);
            // An empty dir lists nothing (std::filesystem's iterator failed on "").
            if (dir.len) EmitDir(out, ctx, &dir);
            str_free(&dir);
        }
        str_free(&key);
        return;
    }

    // 8. Right after `#+` at the start of a line: every keyword, every
    //    block opener, and -- when a block is still open here -- the
    //    `#+end_` that would close it, offered first.
    const size_t indent = IndentEnd(text);
    if (ctx->word_start == indent + 2 && indent + 1 < text.len && text.ptr[indent] == '#' && text.ptr[indent + 1] == '+') {
        if (st->block_name.len && (st->in_block || st->is_block_begin)) {
            Str cand = str_from(SV_LIT("end_")), doc = str_from(SV_LIT("Closes the `#+begin_"));
            str_append(&cand, V(&st->block_name));
            str_append(&doc, V(&st->block_name));
            str_append_cstr(&doc, "` this line sits inside.");
            Emit(out, ctx, V(&cand), ORG_LSP_KIND_SNIPPET, SV_LIT("closes the open block"), V(&doc), true);
            str_free(&cand);
            str_free(&doc);
        }
        EmitVocab(out, ctx, VOCAB(kKeywords), ORG_LSP_KIND_KEYWORD, true, "", ":");
        EmitVocab(out, ctx, VOCAB(kBlocks), ORG_LSP_KIND_SNIPPET, true, "begin_", "");
        EmitVocab(out, ctx, VOCAB(kBlocks), ORG_LSP_KIND_SNIPPET, true, "end_", "");
        return;
    }

    // 9. A planning line, directly under its headline.
    if (line > 0 && org_headline_level(lines[line - 1]) > 0 && AllBlank(ctx->before, 0)) {
        static const char *const kPlanning[] = {"SCHEDULED:", "DEADLINE:", "CLOSED:"};
        for (size_t q = 0; q < COUNT(kPlanning); q++) {
            EmitC(out, ctx, kPlanning[q], ORG_LSP_KIND_KEYWORD, "planning",
                  "Planning information org reads only on the line directly under a headline.", true);
        }
    }
}

void org_lsp_completions(const StrView *lines, size_t n, int line, int col, const OrgLspOpts *opts, OrgLspItemArray *out) {
    if (line < 0 || (size_t)line >= n || col < 0) return;
    StructureResult structure;
    ScanStructure(lines, n, &structure);
    // Inside a src/example/export block the contents are not org at all.
    // mep bridges those to a real language server of their own
    // (kBuiltinOrgPolyglot), so offering org keywords there would be both
    // wrong and in the way.
    if (!structure.states[line].in_literal) {
        const CompletionCtx ctx = MakeCtx(lines[line], (size_t)col);
        DocIndex ix;
        BuildDocIndex(lines, n, structure.states, &ix);
        Completions(lines, n, line, &ctx, &structure, &ix, opts, out);
        index_free(&ix);
    }
    structure_free(&structure);
}

// --- Hover ------------------------------------------------------------

/** @brief Looks a name up in a vocabulary table, returning its entry or NULL. */
static const OrgLspVocabEntry *FindVocab(Vocab vocab, StrView name) {
    for (size_t k = 0; k < vocab.len; k++) {
        if (IEqc(name, vocab.items[k].name)) return &vocab.items[k];
    }
    return NULL;
}

/** @brief Fills a hover result covering `[col_start, col_end)` on `row`, taking ownership of `text`. */
static void Hover(OrgLspHoverResult *h, int row, size_t col_start, size_t col_end, Str *text) {
    h->found = true;
    h->line = row;
    h->col_start = (int)col_start;
    h->col_end = (int)col_end;
    str_free(&h->text);
    h->text = *text;
    str_init(text);
}

/** @brief Expands the alnum/underscore/hyphen word around a column. */
static void WordAround(StrView line, size_t col, size_t *start, size_t *end) {
    size_t b = col < line.len ? col : line.len;
    while (b > 0 && (IsWordChar(line.ptr[b - 1]) || line.ptr[b - 1] == '-')) b--;
    size_t e = col < line.len ? col : line.len;
    while (e < line.len && (IsWordChar(line.ptr[e]) || line.ptr[e] == '-')) e++;
    *start = b;
    *end = e;
}

void org_lsp_hover_init(OrgLspHoverResult *h) { memset(h, 0, sizeof *h); }
void org_lsp_hover_free(OrgLspHoverResult *h) { str_free(&h->text); }

/** @brief "`#+NAME:` -- detail\ndoc"-style text: prefix, name, mid, detail, "\n", doc. */
static void VocabText(Str *out, const char *prefix, const OrgLspVocabEntry *e, const char *mid, const char *after_detail) {
    str_append_cstr(out, prefix);
    str_append_cstr(out, e->name);
    str_append_cstr(out, mid);
    str_append_cstr(out, e->detail);
    str_append_cstr(out, after_detail);
    str_push(out, '\n');
    str_append_cstr(out, e->doc);
}

/** @brief The hover for a cursor position (see org_lsp_hover); `h` is left not-found when there is none. */
static void HoverAt(const StrView *lines, size_t n, int line, size_t c, const StructureResult *structure,
                    OrgLspHoverResult *h) {
    const StrView text = lines[line];
    const LineState *st = &structure->states[line];
    Str out = STR_INIT;
    bool *mask = InlineLiteralMask(text);

    // A timestamp under the cursor: spell the date out, including the
    // weekday it actually falls on (the single most common thing to get
    // wrong when a timestamp is edited by hand).
    TimestampSpanArray spans = ARRAY_INIT;
    ScanTimestampSpans(text, mask, &spans);
    for (size_t s = 0; s < spans.len; s++) {
        const TimestampSpan *ts = &spans.items[s];
        if (c < ts->start || c >= ts->end) continue;
        static const char *const kNames[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
        const bool active = text.ptr[ts->start] == '<';
        const StrView body = ts->body;
        str_set(&out, sv_from_cstr(active ? "Active timestamp (appears in the agenda)"
                                          : "Inactive timestamp (agenda ignores it)"));
        if (DigitsAt(body, 0, 4) && body.len > 9) {
            const int year = (int)DigitsValue(sv_sub(body, 0, 4));
            const size_t d1 = sv_find_char(body, '-', 0);
            const size_t d2 = d1 == SV_NPOS ? SV_NPOS : sv_find_char(body, '-', d1 + 1);
            if (d1 != SV_NPOS && d2 != SV_NPOS) {
                Str ms = str_from(sv_sub(body, d1 + 1, d2 - d1 - 1)), ds = str_from(sv_sub(body, d2 + 1, 2));
                const int month = atoi(str_cstr(&ms));
                const int day = atoi(str_cstr(&ds));
                str_free(&ms);
                str_free(&ds);
                if (month >= 1 && month <= 12 && day >= 1 && day <= DaysInMonth(year, month)) {
                    str_push(&out, '\n');
                    str_append_cstr(&out, kNames[WeekdayOf(year, month, day)]);
                    str_append_cstr(&out, ", ");
                    str_append(&out, sv_sub(body, 0, 10));
                }
            }
        }
        Hover(h, line, ts->start, ts->end, &out);
        goto done;
    }

    // A link under the cursor: what it points at, and how org will
    // resolve it.
    for (size_t i = 0; i + 1 < text.len; i++) {
        if (mask[i] || text.ptr[i] != '[' || text.ptr[i + 1] != '[') continue;
        const size_t close = sv_find(text, SV_LIT("]]"), i + 2);
        if (close == SV_NPOS) break;
        if (c >= i && c < close + 2) {
            const StrView body = sv_sub(text, i + 2, close - i - 2);
            const size_t desc = sv_find(body, SV_LIT("]["), 0);
            const StrView target = Trim(desc == SV_NPOS ? body : sv_sub(body, 0, desc));
            StrView payload, search;
            const LinkKind kind = ClassifyLink(target, &payload, &search);
            switch (kind) {
                case LINK_EXTERNAL: str_set(&out, SV_LIT("External link")); break;
                case LINK_FILE_PATH: str_set(&out, SV_LIT("File link")); break;
                case LINK_HEADLINE_SEARCH:
                    str_set(&out, SV_LIT("Link to the headline titled "));
                    AppendTicked(&out, payload);
                    break;
                case LINK_CUSTOM_ID:
                    str_set(&out, SV_LIT("Link to `:CUSTOM_ID: "));
                    str_append(&out, payload);
                    str_push(&out, '`');
                    break;
                case LINK_FUZZY:
                default:
                    str_set(&out, SV_LIT("Internal link to "));
                    AppendTicked(&out, payload);
                    break;
            }
            str_push(&out, '\n');
            str_append(&out, target);
            if (search.len) {
                str_append_cstr(&out, "\nsearch: ");
                str_append(&out, search);
            }
            if (desc != SV_NPOS) {
                str_append_cstr(&out, "\nshown as: ");
                str_append(&out, sv_tail(body, desc + 2));
            }
            Hover(h, line, i, close + 2, &out);
            goto done;
        }
        i = close + 1;
    }

    // `\alpha` and friends.
    {
        size_t b = 0, e = 0;
        WordAround(text, c, &b, &e);
        if (b > 0 && text.ptr[b - 1] == '\\' && e > b) {
            const OrgLspVocabEntry *entry = FindVocab(VOCAB(kEntities), sv_sub(text, b, e - b));
            if (entry != NULL) {
                str_set(&out, SV_LIT("Org entity `\\"));
                VocabText(&out, "", entry, "` -> ", "");
                Hover(h, line, b - 1, e, &out);
                goto done;
            }
        }
    }

    {
        const int level = org_headline_level(text);
        if (level > 0) {
            OrgDocOutline outline;
            org_outline_init(&outline);
            org_parse_outline(lines, n, &outline);
            for (size_t k = 0; k < outline.headlines.len; k++) {
                const OrgDocHeadline *hl = &outline.headlines.items[k];
                if (hl->line_start != line) continue;
                str_clear(&out);
                str_appendf(&out, "Headline, level %d", hl->level);
                if (hl->todo_keyword.len) {
                    str_append_cstr(&out, "\nState: ");
                    str_append(&out, V(&hl->todo_keyword));
                    str_append_cstr(&out, hl->is_done_keyword ? " (done)" : " (not done)");
                }
                if (hl->priority != 0) {
                    str_append_cstr(&out, "\nPriority: ");
                    str_push(&out, hl->priority);
                }
                if (hl->tags.len) {
                    str_append_cstr(&out, "\nTags:");
                    for (size_t t = 0; t < hl->tags.len; t++) {
                        str_push(&out, ' ');
                        str_append(&out, V(&hl->tags.items[t]));
                    }
                }
                if (hl->scheduled.present) {
                    str_append_cstr(&out, "\nSCHEDULED: ");
                    str_append(&out, V(&hl->scheduled.raw));
                }
                if (hl->deadline.present) {
                    str_append_cstr(&out, "\nDEADLINE: ");
                    str_append(&out, V(&hl->deadline.raw));
                }
                str_appendf(&out, "\nSubtree: lines %d-%d", hl->line_start + 1, hl->line_end + 1);
                Hover(h, line, 0, text.len, &out);
                break;
            }
            org_outline_free(&outline);
            goto done;
        }
    }

    // Block markers and their language / header arguments.
    {
        const BlockMatch bm = MatchBlock(text);
        if (bm.ok) {
            if (c >= bm.name_start && c < bm.name_end) {
                const OrgLspVocabEntry *entry = FindVocab(VOCAB(kBlocks), bm.name);
                Str lower = STR_INIT;
                LowerInto(bm.name, &lower);
                str_set(&out, sv_from_cstr(bm.is_end ? "Closes" : "Opens"));
                str_append_cstr(&out, " a `");
                str_append(&out, V(&lower));
                str_append_cstr(&out, "` block");
                str_free(&lower);
                if (entry != NULL) {
                    str_push(&out, '\n');
                    str_append_cstr(&out, entry->doc);
                }
                Hover(h, line, bm.name_start, bm.name_end, &out);
                goto done;
            }
            if (!bm.is_end && c >= bm.args_start) {
                size_t lang_end = bm.args_start;
                while (lang_end < text.len && text.ptr[lang_end] != ' ' && text.ptr[lang_end] != '\t') lang_end++;
                if (IEqc(bm.name, "src") && c < lang_end) {
                    const StrView lang = sv_sub(text, bm.args_start, lang_end - bm.args_start);
                    const OrgLspVocabEntry *entry = FindVocab(VOCAB(kBabelLangs), lang);
                    str_set(&out, SV_LIT("Source language "));
                    AppendTicked(&out, lang);
                    if (entry != NULL) {
                        str_append_cstr(&out, " -- ");
                        str_append_cstr(&out, entry->doc);
                    } else {
                        str_append_cstr(&out, " (mep's babel cannot evaluate it)");
                    }
                    Hover(h, line, bm.args_start, lang_end, &out);
                    goto done;
                }
                HeaderArgArray args = ARRAY_INIT;
                ParseHeaderArgs(text, bm.args_start, &args);
                for (size_t a = 0; a < args.len; a++) {
                    const HeaderArg *arg = &args.items[a];
                    if (c < arg->key_start || c >= arg->key_end) continue;
                    const OrgLspVocabEntry *entry = FindVocab(VOCAB(kHeaderArgs), arg->key);
                    if (entry == NULL) {
                        str_set(&out, SV_LIT("Unknown header argument `:"));
                        str_append(&out, arg->key);
                        str_push(&out, '`');
                    } else {
                        str_clear(&out);
                        VocabText(&out, "`:", entry, "` -- ", "");
                    }
                    Hover(h, line, arg->key_start, arg->key_end, &out);
                    break;
                }
                array_free(&args);
            }
            goto done;
        }
    }

    // A node property inside a drawer.
    if (st->in_drawer) {
        const size_t p = IndentEnd(text);
        if (p < text.len && text.ptr[p] == ':') {
            const size_t q = sv_find_char(text, ':', p + 1);
            if (q != SV_NPOS && c >= p && c <= q) {
                const StrView name = sv_sub(text, p + 1, q - p - 1);
                const OrgLspVocabEntry *entry = FindVocab(VOCAB(kProperties), name);
                str_clear(&out);
                if (entry != NULL) {
                    VocabText(&out, "Property `", entry, "` -- ", "");
                } else {
                    str_append_cstr(&out, "Node property ");
                    AppendTicked(&out, name);
                }
                Hover(h, line, p, q + 1, &out);
            }
        }
        goto done;
    }

    {
        const KeywordMatch km = MatchKeyword(text);
        if (km.ok) {
            if (c >= km.key_start - 2 && c <= km.key_end) {
                const OrgLspVocabEntry *entry = FindVocab(VOCAB(kKeywords), km.key);
                str_clear(&out);
                if (entry != NULL) {
                    VocabText(&out, "`#+", entry, ":` -- ", "");
                } else {
                    str_append_cstr(&out, "`#+");
                    str_append(&out, km.key);
                    str_append_cstr(&out, ":` is not a keyword org defines.");
                }
                Hover(h, line, km.key_start - 2, km.key_end + 1, &out);
                goto done;
            }
            if (IEqc(km.key, "OPTIONS")) {
                size_t b = c < text.len ? c : text.len, e = b;
                while (b > km.value_start && text.ptr[b - 1] != ' ' && text.ptr[b - 1] != '\t') b--;
                while (e < text.len && text.ptr[e] != ' ' && text.ptr[e] != '\t') e++;
                const StrView tok = sv_sub(text, b, e - b);
                const size_t colon = sv_find_char(tok, ':', 0);
                if (colon != SV_NPOS) {
                    const OrgLspVocabEntry *entry = FindVocab(VOCAB(kOptions), sv_sub(tok, 0, colon + 1));
                    if (entry != NULL) {
                        str_clear(&out);
                        VocabText(&out, "`", entry, "` (", ")");
                        Hover(h, line, b, e, &out);
                        goto done;
                    }
                }
            }
            if (IEqc(km.key, "STARTUP")) {
                size_t b = c < text.len ? c : text.len, e = b;
                while (b > km.value_start && text.ptr[b - 1] != ' ' && text.ptr[b - 1] != '\t') b--;
                while (e < text.len && text.ptr[e] != ' ' && text.ptr[e] != '\t') e++;
                const OrgLspVocabEntry *entry = FindVocab(VOCAB(kStartup), sv_sub(text, b, e - b));
                if (entry != NULL) {
                    str_clear(&out);
                    VocabText(&out, "`#+STARTUP: ", entry, "` (", ")");
                    Hover(h, line, b, e, &out);
                    goto done;
                }
            }
            if (IEqc(km.key, "PROPERTY") || IEqc(km.key, "HEADER")) {
                HeaderArgArray args = ARRAY_INIT;
                ParseHeaderArgs(text, km.value_start, &args);
                for (size_t a = 0; a < args.len; a++) {
                    const HeaderArg *arg = &args.items[a];
                    if (c < arg->key_start || c >= arg->key_end) continue;
                    const OrgLspVocabEntry *entry = FindVocab(VOCAB(kHeaderArgs), arg->key);
                    if (entry != NULL) {
                        str_clear(&out);
                        VocabText(&out, "`:", entry, "` -- ", "");
                        Hover(h, line, arg->key_start, arg->key_end, &out);
                        break;
                    }
                }
                array_free(&args);
            }
        }
    }

done:
    array_free(&spans);
    free(mask);
    str_free(&out);
}

void org_lsp_hover(const StrView *lines, size_t n, int line, int col, OrgLspHoverResult *h) {
    if (line < 0 || (size_t)line >= n || col < 0) return;
    const size_t c = (size_t)col < lines[line].len ? (size_t)col : lines[line].len;
    StructureResult structure;
    ScanStructure(lines, n, &structure);
    if (!structure.states[line].in_literal) HoverAt(lines, n, line, c, &structure, h);
    structure_free(&structure);
}

// --- Document symbols -------------------------------------------------

void org_lsp_symbols_free(OrgLspSymArray *syms) {
    for (size_t i = 0; i < syms->len; i++) {
        str_free(&syms->items[i].name);
        str_free(&syms->items[i].detail);
    }
    array_free(syms);
}

void org_lsp_symbols(const StrView *lines, size_t n, OrgLspSymArray *out) {
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    for (size_t k = 0; k < outline.headlines.len; k++) {
        const OrgDocHeadline *h = &outline.headlines.items[k];
        OrgLspSym sym;
        memset(&sym, 0, sizeof sym);
        sym.name = str_from(h->title.len == 0 ? SV_LIT("(untitled)") : V(&h->title));
        if (h->todo_keyword.len) str_set(&sym.detail, V(&h->todo_keyword));
        if (h->priority != 0) {
            if (sym.detail.len) str_push(&sym.detail, ' ');
            str_append_cstr(&sym.detail, "[#");
            str_push(&sym.detail, h->priority);
            str_push(&sym.detail, ']');
        }
        for (size_t t = 0; t < h->tags.len; t++) {
            str_append_cstr(&sym.detail, sym.detail.len == 0 ? ":" : " :");
            str_append(&sym.detail, V(&h->tags.items[t]));
            str_push(&sym.detail, ':');
        }
        sym.line_start = h->line_start;
        sym.line_end = h->line_end;
        // The title's own columns, for `selectionRange`: everything after
        // the stars, the keyword and the priority cookie.
        const StrView text = lines[h->line_start];
        const size_t at = sv_find(text, V(&h->title), 0);
        sym.sel_col_start = (int)(at == SV_NPOS ? 0 : at);
        sym.sel_col_end = sym.sel_col_start + (int)h->title.len;
        sym.parent = h->parent_index;
        array_push(out, sym);
    }
    org_outline_free(&outline);
}

// --- Folding ----------------------------------------------------------

static int cmp_fold(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OrgLspFoldRange *x = (const OrgLspFoldRange *)a, *y = (const OrgLspFoldRange *)b;
    return x->start_line < y->start_line ? -1 : (x->start_line > y->start_line ? 1 : 0);
}

static void fold_push(OrgLspFoldRangeArray *out, int start, int end, const char *kind) {
    OrgLspFoldRange f = {start, end, kind};
    array_push(out, f);
}

void org_lsp_folds(const StrView *lines, size_t n, OrgLspFoldRangeArray *out) {
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    for (size_t k = 0; k < outline.headlines.len; k++) {
        const OrgDocHeadline *h = &outline.headlines.items[k];
        if (h->line_end > h->line_start) fold_push(out, h->line_start, h->line_end, "");
    }
    org_outline_free(&outline);
    StructureResult structure;
    ScanStructure(lines, n, &structure);
    ARRAY(int) block_stack = ARRAY_INIT;
    ARRAY(int) drawer_stack = ARRAY_INIT;
    for (size_t i = 0; i < n; i++) {
        const LineState *st = &structure.states[i];
        const int row = (int)i;
        if (st->is_block_begin) array_push(&block_stack, row);
        if (st->is_block_end && block_stack.len) {
            const int start = array_pop(&block_stack);
            if (row > start) fold_push(out, start, row, eq_lit(V(&st->block_name), "comment") ? "comment" : "");
        }
        if (st->is_drawer_begin) array_push(&drawer_stack, row);
        if (st->is_drawer_end && drawer_stack.len) {
            const int start = array_pop(&drawer_stack);
            if (row > start) fold_push(out, start, row, "");
        }
    }
    array_free(&block_stack);
    array_free(&drawer_stack);
    structure_free(&structure);
    sort_stable(out->items, out->len, sizeof *out->items, cmp_fold, NULL);
}

// --- Definition -------------------------------------------------------

void org_lsp_location_init(OrgLspLoc *loc) { memset(loc, 0, sizeof *loc); }
void org_lsp_location_free(OrgLspLoc *loc) { str_free(&loc->path); }

/** @brief The location a link target resolves to (see org_lsp_definition). */
static void DefinitionOf(const StrView *lines, size_t n, StrView target, const OrgLspOpts *opts, OrgLspLoc *loc) {
    StrView payload, search;
    const LinkKind kind = ClassifyLink(target, &payload, &search);
    if (kind == LINK_EXTERNAL) return;
    if (kind == LINK_FILE_PATH) {
        Str resolved = STR_INIT;
        ResolveLinkPath(payload, opts, &resolved);
        if (resolved.len == 0 || (opts->check_files && !PathExists(&resolved))) {
            str_free(&resolved);
            return;
        }
        loc->found = true;
        str_free(&loc->path);
        loc->path = resolved;
        // `file.org::42` jumps to that line; `::*Headline` / `::text`
        // would need the target file parsed, which this deliberately does
        // not do (the file is about to be opened anyway).
        bool all_digits = true;
        for (size_t k = 0; k < search.len; k++) {
            if (search.ptr[k] < '0' || search.ptr[k] > '9') all_digits = false;
        }
        if (search.len && all_digits) {
            Str s = str_from(search);
            // In 64 bits: HEAD's `atoi(...) - 1` overflowed for a line
            // number atoi reads as INT_MIN (undefined behaviour).
            const long long l = (long long)atoi(str_cstr(&s)) - 1;
            loc->line = l > 0 ? (int)l : 0;
            str_free(&s);
        }
        return;
    }

    StructureResult structure;
    ScanStructure(lines, n, &structure);
    if (kind == LINK_CUSTOM_ID) {
        for (size_t i = 0; i < n; i++) {
            if (!structure.states[i].in_drawer) continue;
            const StrView l = lines[i];
            const size_t p = IndentEnd(l);
            if (p >= l.len || l.ptr[p] != ':') continue;
            const size_t q = sv_find_char(l, ':', p + 1);
            if (q == SV_NPOS || !IEqc(sv_sub(l, p + 1, q - p - 1), "CUSTOM_ID")) continue;
            if (!sv_eq(Trim(sv_tail(l, q + 1)), payload)) continue;
            loc->found = true;
            loc->line = structure.states[i].headline_line >= 0 ? structure.states[i].headline_line : (int)i;
            break;
        }
        structure_free(&structure);
        return;
    }
    // A headline search or a fuzzy target: headlines first (org's own
    // precedence), then `#+NAME:`, then `<<radio targets>>`.
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    for (size_t k = 0; k < outline.headlines.len && !loc->found; k++) {
        if (!sv_eq(Trim(V(&outline.headlines.items[k].title)), payload)) continue;
        loc->found = true;
        loc->line = outline.headlines.items[k].line_start;
    }
    org_outline_free(&outline);
    if (!loc->found && kind != LINK_HEADLINE_SEARCH) {
        for (size_t i = 0; i < n && !loc->found; i++) {
            if (structure.states[i].in_literal) continue;
            const KeywordMatch km = MatchKeyword(lines[i]);
            if (km.ok && IEqc(km.key, "NAME") && sv_eq(km.value, payload)) {
                loc->found = true;
                loc->line = (int)i;
            }
        }
        for (size_t i = 0; i < n && !loc->found; i++) {
            if (structure.states[i].in_literal) continue;
            const StrView l = lines[i];
            bool *m = InlineLiteralMask(l);
            for (size_t j = 0; j + 1 < l.len; j++) {
                if (m[j]) continue;
                StrView label;
                size_t end = 0;
                if (RadioTargetAt(l, j, &label, &end) && sv_eq(label, payload)) {
                    loc->found = true;
                    loc->line = (int)i;
                    loc->col = (int)j;
                    break;
                }
            }
            free(m);
        }
    }
    structure_free(&structure);
}

void org_lsp_definition(const StrView *lines, size_t n, int line, int col, const OrgLspOpts *opts, OrgLspLoc *loc) {
    if (line < 0 || (size_t)line >= n || col < 0) return;
    const StrView text = lines[line];
    const size_t c = (size_t)col < text.len ? (size_t)col : text.len;
    bool *mask = InlineLiteralMask(text);
    StrView target = EMPTY();
    for (size_t i = 0; i + 1 < text.len; i++) {
        if (mask[i] || text.ptr[i] != '[' || text.ptr[i + 1] != '[') continue;
        const size_t close = sv_find(text, SV_LIT("]]"), i + 2);
        if (close == SV_NPOS) break;
        if (c >= i && c < close + 2) {
            const StrView body = sv_sub(text, i + 2, close - i - 2);
            const size_t desc = sv_find(body, SV_LIT("]["), 0);
            target = Trim(desc == SV_NPOS ? body : sv_sub(body, 0, desc));
            break;
        }
        i = close + 1;
    }
    free(mask);
    if (target.len) DefinitionOf(lines, n, target, opts, loc);
}
