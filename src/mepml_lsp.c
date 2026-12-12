// The analysis half of mep's mepml language server -- see mepml_lsp.h.
// Every answer is read off mepml_parse / mepml_parse_with_imports
// (mepml_doc.h), never a second reading of the syntax.

#include "mepml_lsp.h"

#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "mepml_doc.h"
#include "mepml_style.h"
#include "org_lsp.h"

// --- Small helpers ----------------------------------------------------------

static StrView V(const Str *s) { return str_view(s); }
static StrView C(const char *s) { return sv_from_cstr(s); }
static bool Eq(StrView a, const char *b) { return sv_eq(a, sv_from_cstr(b)); }
static bool Starts(StrView s, const char *p) { return sv_starts_with(s, sv_from_cstr(p)); }
static int Len(StrView s) { return (int)s.len; }

static bool IsWordChar(char c) { return isalnum((unsigned char)c) != 0 || c == '_'; }

static void Lower(StrView s, Str *out) {
    for (size_t i = 0; i < s.len; i++) str_push(out, (char)tolower((unsigned char)s.ptr[i]));
}
static Str LowerOf(StrView s) {
    Str o = STR_INIT;
    Lower(s, &o);
    return o;
}
static bool LowerEq(StrView s, const char *lower) {
    const size_t n = strlen(lower);
    if (s.len != n) return false;
    for (size_t i = 0; i < n; i++)
        if ((char)tolower((unsigned char)s.ptr[i]) != lower[i]) return false;
    return true;
}
static bool LowerEqSv(StrView a, StrView b) {  // Lower(a) == Lower(b)
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++)
        if (tolower((unsigned char)a.ptr[i]) != tolower((unsigned char)b.ptr[i])) return false;
    return true;
}

// find_first_not_of(" \t") .. find_last_not_of(" \t"); "" when all blank.
static StrView Trim(StrView s) {
    size_t a = 0;
    while (a < s.len && (s.ptr[a] == ' ' || s.ptr[a] == '\t')) a++;
    if (a == s.len) return sv_make("", 0);
    size_t z = s.len;
    while (z > a && (s.ptr[z - 1] == ' ' || s.ptr[z - 1] == '\t')) z--;
    return sv_sub(s, a, z - a);
}
static size_t FirstNotBlank(StrView s, size_t from) {
    for (size_t i = from; i < s.len; i++)
        if (s.ptr[i] != ' ' && s.ptr[i] != '\t') return i;
    return SV_NPOS;
}
static size_t FindFirstOf(StrView s, const char *set, size_t from) {
    for (size_t i = from; i < s.len; i++)
        if (s.ptr[i] != '\0' && strchr(set, s.ptr[i])) return i;
    return SV_NPOS;
}
static size_t FindLastOf(StrView s, const char *set) {
    for (size_t i = s.len; i-- > 0;)
        if (s.ptr[i] != '\0' && strchr(set, s.ptr[i])) return i;
    return SV_NPOS;
}
// std::string::find(needle, from): an empty needle is found at `from` (<= size).
static size_t Find(StrView s, StrView needle, size_t from) {
    if (from > s.len) return SV_NPOS;
    if (needle.len == 0) return from;
    return sv_find(s, needle, from);
}
static size_t FindC(StrView s, const char *needle, size_t from) { return Find(s, C(needle), from); }
static size_t FindChar(StrView s, char c, size_t from) {
    for (size_t i = from; i < s.len; i++)
        if (s.ptr[i] == c) return i;
    return SV_NPOS;
}
static size_t RFindChar(StrView s, char c) {
    for (size_t i = s.len; i-- > 0;)
        if (s.ptr[i] == c) return i;
    return SV_NPOS;
}
// std::string::rfind(needle) over the whole string.
static size_t RFind(StrView s, const char *needle) {
    const size_t n = strlen(needle);
    if (n > s.len) return SV_NPOS;
    for (size_t i = s.len - n + 1; i-- > 0;)
        if (memcmp(s.ptr + i, needle, n) == 0) return i;
    return SV_NPOS;
}
// substr(pos) / substr(pos, n), clamped as std::string's (pos <= size).
static StrView Sub(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}
static StrView Tail(StrView s, size_t pos) { return Sub(s, pos, SV_NPOS); }

static bool StartsWithCI(StrView s, StrView prefix) {
    if (prefix.len > s.len) return false;
    for (size_t i = 0; i < prefix.len; ++i)
        if (tolower((unsigned char)s.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    return true;
}

static int Codepoints(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) ++n;
    return n;
}

static void AppInt(Str *s, long long v) { str_appendf(s, "%lld", v); }
static void App(Str *s, const char *c) { str_append_cstr(s, c); }
static void AppV(Str *s, StrView v) { str_append(s, v); }

static int MinI(int a, int b) { return a < b ? a : b; }
static int MaxI(int a, int b) { return a > b ? a : b; }
static int Clamp(int v, int lo, int hi) { return v < lo ? lo : hi < v ? hi : v; }

// Edit distance, for "did you mean" fixes; small inputs only.
static int Distance(StrView a, StrView b) {
    int *prev = (int *)xcalloc(b.len + 1, sizeof(int));
    int *cur = (int *)xcalloc(b.len + 1, sizeof(int));
    for (size_t j = 0; j <= b.len; ++j) prev[j] = (int)j;
    for (size_t i = 1; i <= a.len; ++i) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= b.len; ++j) {
            const int sub = prev[j - 1] + (a.ptr[i - 1] == b.ptr[j - 1] ? 0 : 1);
            int m = prev[j] + 1;
            if (cur[j - 1] + 1 < m) m = cur[j - 1] + 1;
            if (sub < m) m = sub;
            cur[j] = m;
        }
        int *t = prev;
        prev = cur;
        cur = t;
    }
    const int d = prev[b.len];
    free(prev);
    free(cur);
    return d;
}

// The closest candidate within a distance that still reads as a typo
// ("" for none).
static StrView Nearest(StrView word, const StrView *cands, size_t n) {
    StrView best = sv_make("", 0);
    int best_d = MaxI(1, MinI(3, Len(word) / 3 + 1)) + 1;
    Str lw = LowerOf(word);
    for (size_t k = 0; k < n; k++) {
        Str lc = LowerOf(cands[k]);
        const int d = Distance(V(&lw), V(&lc));
        str_free(&lc);
        if (d < best_d) {
            best_d = d;
            best = cands[k];
        }
    }
    str_free(&lw);
    return best;
}

// The whole of a file's bytes (std::ifstream + rdbuf: "" when it cannot be
// read); false when it cannot be opened.
static bool ReadAll(const char *path, Str *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[65536];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(out, buf, got);
    fclose(f);
    return true;
}

// std::getline over the file, each line's trailing '\r' dropped.
static bool ReadFileLines(StrView path, StrList *lines) {
    Str p = str_from(path);
    Str text = STR_INIT;
    const bool ok = ReadAll(str_cstr(&p), &text);
    str_free(&p);
    if (!ok) return false;
    size_t start = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] != '\n') continue;
        StrView l = sv_make(text.ptr + start, i - start);
        if (l.len && l.ptr[l.len - 1] == '\r') l.len--;
        strlist_push(lines, l);
        start = i + 1;
    }
    if (start < text.len) {  // a last line without its newline
        StrView l = sv_make(text.ptr + start, text.len - start);
        if (l.len && l.ptr[l.len - 1] == '\r') l.len--;
        strlist_push(lines, l);
    }
    str_free(&text);
    return true;
}

static bool FileExists(StrView path) {
    Str p = str_from(path);
    struct stat st;
    const bool ok = stat(str_cstr(&p), &st) == 0;
    str_free(&p);
    return ok;
}

// std::filesystem::path(p).parent_path(): the path up to the end of the
// element before its last (a trailing `/` adding one last, empty,
// element); a path with nothing past its root is its own parent.
static StrView ParentPath(StrView p) {
    size_t i = 0;
    while (i < p.len && p.ptr[i] == '/') i++;
    if (i == p.len) return p;
    if (p.ptr[p.len - 1] == '/') {
        size_t e = p.len;
        while (e > 0 && p.ptr[e - 1] == '/') e--;
        return sv_sub(p, 0, e);
    }
    size_t s = p.len;
    while (s > 0 && p.ptr[s - 1] != '/') s--;
    if (s == 0) return sv_make("", 0);  // a single relative element
    size_t e = s;
    while (e > 0 && p.ptr[e - 1] == '/') e--;
    if (e == 0) return sv_sub(p, 0, 1);  // the root
    return sv_sub(p, 0, e);
}

static StrView DocDir(const MepmlLspOpts *opts) {
    if (opts->doc_path.len == 0) return sv_make("", 0);
    return ParentPath(opts->doc_path);
}

// A path as a document names it, resolved against the document's directory.
static void Resolve(const MepmlLspOpts *opts, StrView path, Str *out) {
    if (path.len == 0 || path.ptr[0] == '/') {
        AppV(out, path);
        return;
    }
    if (path.ptr[0] == '~') {
        const char *home = getenv("HOME");
        if (home) {
            App(out, home);
            AppV(out, Tail(path, 1));
        } else {
            AppV(out, path);
        }
        return;
    }
    StrView p = path;
    if (Starts(p, "./")) p = Tail(p, 2);
    const StrView dir = DocDir(opts);
    if (dir.len == 0) {
        AppV(out, p);
        return;
    }
    AppV(out, dir);
    str_push(out, '/');
    AppV(out, p);
}

// What a link target is: a heading anchor, another file, or somewhere else.
static bool IsExternal(StrView url) {
    const size_t colon = FindChar(url, ':', 0);
    if (colon != SV_NPOS && colon > 1) {
        bool scheme = true;
        for (size_t i = 0; i < colon; ++i)
            scheme = scheme && (isalnum((unsigned char)url.ptr[i]) != 0 || url.ptr[i] == '+' || url.ptr[i] == '-' || url.ptr[i] == '.');
        if (scheme) return !Starts(url, "file:");
    }
    return Starts(url, "www.");
}
static StrView FilePart(StrView url) {
    if (Starts(url, "file:")) url = Tail(url, 5);
    const size_t hash = FindChar(url, '#', 0);
    if (hash != SV_NPOS) url = Sub(url, 0, hash);
    return url;
}

// --- The parsed document -------------------------------------------------------

// Every request used to parse the document again -- hover, completion,
// symbols and folds each cost a full parse (5.7 ms at 16k lines;
// plans/MEPML_PERFORMANCE_PLAN.md). The server answers one request at a
// time, so one cached parse per kind (plain, and with imports) keyed on
// the text itself does: an edit changes the text and so the key, and an
// imported file is re-read when its modification time moves.
static long long LspFileMtime(StrView path) {
    Str p = str_from(path);
    int64_t ns = 0;
    const bool ok = fs_mtime_ns(str_cstr(&p), &ns);
    str_free(&p);
    return ok ? (long long)ns : -1;
}

typedef struct LspRead {
    Str path;
    long long mtime;
} LspRead;

typedef struct CachedParse {
    bool valid;
    StrList lines;
    Str doc_path;
    struct {
        LspRead *items;
        size_t len;
        size_t cap;
    } reads;
    MepmlDocument doc;
} CachedParse;

static bool SameLines(const StrList *a, const StrView *lines, size_t n) {
    if (a->len != n) return false;
    for (size_t i = 0; i < n; i++)
        if (!sv_eq(V(&a->items[i]), lines[i])) return false;
    return true;
}
static void StoreLines(StrList *a, const StrView *lines, size_t n) {
    strlist_free(a);
    for (size_t i = 0; i < n; i++) strlist_push(a, lines[i]);
}

static CachedParse g_plain, g_imports;

static const MepmlDocument *ParsePlain(const StrView *lines, size_t n) {
    CachedParse *c = &g_plain;
    if (!(c->valid && SameLines(&c->lines, lines, n))) {
        if (c->valid) mepml_document_free(&c->doc);
        mepml_document_init(&c->doc);
        mepml_parse(lines, n, false, &c->doc);
        StoreLines(&c->lines, lines, n);
        c->valid = true;
    }
    return &c->doc;
}

static bool RecordingRead(void *ctx, StrView path, StrList *lines) {
    CachedParse *c = (CachedParse *)ctx;
    LspRead r;
    r.path = str_from(path);
    r.mtime = LspFileMtime(path);
    array_push(&c->reads, r);
    return ReadFileLines(path, lines);
}

static const MepmlDocument *Analyze(const StrView *lines, size_t n, const MepmlLspOpts *opts) {
    if (!(opts->check_files && opts->doc_path.len > 0)) return ParsePlain(lines, n);
    CachedParse *c = &g_imports;
    bool fresh = c->valid && sv_eq(V(&c->doc_path), opts->doc_path) && SameLines(&c->lines, lines, n);
    for (size_t k = 0; k < c->reads.len; k++) {
        if (!fresh) break;
        fresh = LspFileMtime(V(&c->reads.items[k].path)) == c->reads.items[k].mtime;
    }
    if (!fresh) {
        for (size_t k = 0; k < c->reads.len; k++) str_free(&c->reads.items[k].path);
        c->reads.len = 0;
        if (c->valid) mepml_document_free(&c->doc);
        mepml_document_init(&c->doc);
        const MepmlReader rd = {RecordingRead, c};
        MepmlDocument d;
        mepml_document_init(&d);
        mepml_parse_with_imports(opts->doc_path, lines, n, &rd, &d);
        mepml_document_free(&c->doc);
        c->doc = d;
        StoreLines(&c->lines, lines, n);
        str_set(&c->doc_path, opts->doc_path);
        c->valid = true;
    }
    return &c->doc;
}

typedef struct Pos {
    int line, col;
} Pos;
static Pos At(const MepmlBlock *b, int offset) {
    const MepmlPos p = mepml_block_offset_to_pos(b, offset);
    Pos r = {p.line, p.col};
    return r;
}

// Every inline of a block (paragraph, heading, callout, caption, list
// items, table cells), outermost first.
typedef void (*InlineFn)(void *ctx, const MepmlBlock *b, const MepmlInline *x);
static void WalkInlines(const MepmlBlock *b, const MepmlInlines *ins, InlineFn fn, void *ctx) {
    for (size_t k = 0; k < ins->len; k++) {
        fn(ctx, b, &ins->items[k]);
        WalkInlines(b, &ins->items[k].children, fn, ctx);
    }
}
static void ForEachInline(const MepmlBlock *b, InlineFn fn, void *ctx) {
    WalkInlines(b, &b->inlines, fn, ctx);
    WalkInlines(b, &b->caption_inlines, fn, ctx);
    for (size_t k = 0; k < b->items.len; k++) WalkInlines(b, &b->items.items[k].content, fn, ctx);
    for (size_t r = 0; r < b->rows.len; r++)
        for (size_t c = 0; c < b->rows.items[r].len; c++) WalkInlines(b, &b->rows.items[r].items[c].content, fn, ctx);
}
// Every inline of this document's own blocks (not those an \import brought in).
static void ForEachOwnInline(const MepmlDocument *doc, InlineFn fn, void *ctx) {
    for (size_t k = 0; k < doc->blocks.len; k++)
        if (doc->blocks.items[k].origin.len == 0) ForEachInline(&doc->blocks.items[k], fn, ctx);
}

static const MepmlBlock *OwnBlockAt(const MepmlDocument *doc, int line) {
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->origin.len == 0 && b->line_start <= line && line <= b->line_end) return b;
    }
    return NULL;
}

// The innermost inline under (line, col) in block b, or NULL.
typedef struct InlineAtCtx {
    int off;
    const MepmlInline *best;
} InlineAtCtx;
static void InlineAtVisit(void *ctx, const MepmlBlock *b, const MepmlInline *x) {
    (void)b;
    InlineAtCtx *c = (InlineAtCtx *)ctx;
    if (x->start <= c->off && c->off < x->end && (c->best == NULL || (x->end - x->start) <= (c->best->end - c->best->start))) c->best = x;
}
static const MepmlInline *InlineAt(const MepmlBlock *b, int line, int col) {
    const int rel = line - b->line_start;
    if (rel < 0 || rel >= (int)b->line_offsets.len) return NULL;
    InlineAtCtx c = {b->line_offsets.items[rel] + col, NULL};
    ForEachInline(b, InlineAtVisit, &c);
    return c.best;
}

// A heading, as the outline and anchors see it.
typedef struct Heading {
    int line;
    int level;
    Str title;  // plain text
    Str slug;
    int title_col;  // where the title's text starts on its line
    int title_end;
} Heading;
typedef struct Headings {
    Heading *items;
    size_t len;
    size_t cap;
} Headings;
static void HeadingsFree(Headings *hs) {
    for (size_t k = 0; k < hs->len; k++) {
        str_free(&hs->items[k].title);
        str_free(&hs->items[k].slug);
    }
    array_free(hs);
}
static void GetHeadings(const MepmlDocument *doc, const StrView *lines, size_t n, Headings *hs) {
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->origin.len != 0) continue;
        if (b->kind != MEPML_BLOCK_HEADING || b->line_start < 0 || b->line_start >= (int)n) continue;
        Heading h;
        memset(&h, 0, sizeof h);
        h.line = b->line_start;
        h.level = b->level;
        mepml_inline_plain_text(&b->inlines, &h.title);
        mepml_heading_slug(V(&h.title), &h.slug);
        const StrView l = lines[h.line];
        h.title_col = mepml_line_heading_markup_len(l);
        size_t end = l.len;
        while (end > 0 && (l.ptr[end - 1] == ' ' || l.ptr[end - 1] == '\t')) end--;
        h.title_end = end == 0 ? Len(l) : (int)end;
        array_push(hs, h);
    }
}
// The heading a `#anchor` names: its slug, or (as mep's link following
// allows) its title as written.
static const Heading *HeadingForAnchor(const Headings *hs, StrView anchor) {
    Str low = LowerOf(anchor);
    Str slug = STR_INIT;
    mepml_heading_slug(anchor, &slug);
    const Heading *found = NULL;
    for (size_t k = 0; k < hs->len && !found; k++) {
        const Heading *h = &hs->items[k];
        if (sv_eq(V(&h->slug), V(&low)) || sv_eq(V(&h->title), anchor) || sv_eq(V(&h->slug), V(&slug))) found = h;
    }
    str_free(&low);
    str_free(&slug);
    return found;
}

// Where a \citation / bibtex entry's key sits on its first line.
typedef struct CitationDef {
    StrView key;
    StrView origin;  // "" for this document
    int line;
    int col_start, col_end;
} CitationDef;
typedef struct CitationDefs {
    CitationDef *items;
    size_t len;
    size_t cap;
} CitationDefs;
static void GetCitationDefs(const MepmlDocument *doc, const StrView *lines, size_t n, CitationDefs *out) {
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->kind != MEPML_BLOCK_CITATION || b->value.len == 0) continue;
        CitationDef d;
        memset(&d, 0, sizeof d);
        d.key = V(&b->value);
        d.origin = V(&b->origin);
        d.line = b->line_start;
        if (b->origin.len == 0 && b->line_start >= 0 && b->line_start < (int)n) {
            const StrView l = lines[b->line_start];
            const size_t brace = FindFirstOf(l, "{(", 0);
            if (brace != SV_NPOS) {
                const size_t k2 = Find(l, V(&b->value), brace + 1);
                if (k2 != SV_NPOS) {
                    d.col_start = (int)k2;
                    d.col_end = (int)(k2 + b->value.len);
                }
            }
        }
        array_push(out, d);
    }
}

// A \cite's key range on its line (the braces' content, trimmed).
typedef struct KeyRange {
    int line, col_start, col_end;
} KeyRange;
static KeyRange CiteKeyRange(const MepmlBlock *b, const MepmlInline *x) {
    int s = x->inner_start, e = x->inner_end;
    while (s < e && isspace((unsigned char)b->text.ptr[s])) ++s;
    while (e > s && isspace((unsigned char)b->text.ptr[e - 1])) --e;
    const Pos p = At(b, s), q = At(b, e);
    KeyRange r = {p.line, p.col, q.line == p.line ? q.col : p.col};
    return r;
}

// A link's url range on its line.
static KeyRange LinkUrlRange(const MepmlBlock *b, const MepmlInline *x) {
    const bool has_bar = x->inner_end < x->end - 1 && b->text.ptr[x->inner_end] == '|';
    int s = has_bar ? x->inner_end + 1 : x->inner_start;
    int e = has_bar ? x->end - 1 : x->inner_end;
    while (s < e && b->text.ptr[s] == ' ') ++s;
    while (e > s && b->text.ptr[e - 1] == ' ') --e;
    const Pos p = At(b, s), q = At(b, e);
    KeyRange r = {p.line, p.col, q.line == p.line ? q.col : p.col};
    return r;
}

// \color(name, ...)'s (or \color{name}{...}'s) name range.
static KeyRange CommandArgRange(const MepmlBlock *b, const MepmlInline *x) {
    const StrView t = V(&b->text);
    const size_t open = FindFirstOf(t, "{(", (size_t)x->start);
    const size_t close = open == SV_NPOS ? open : FindChar(t, t.ptr[open] == '(' ? ',' : '}', open);
    if (close == SV_NPOS) {
        const Pos p = At(b, x->start);
        KeyRange r = {p.line, p.col, p.col};
        return r;
    }
    const Pos p = At(b, (int)open + 1), q = At(b, (int)close);
    KeyRange r = {p.line, p.col, q.line == p.line ? q.col : p.col};
    return r;
}

// The path inside `\name(path)` (or `@name{path}`) on a directive line.
static KeyRange DirectivePathRange(StrView line, int line_no) {
    const size_t open = FindFirstOf(line, "{(", 0);
    size_t close = SV_NPOS;
    if (open != SV_NPOS) {
        const char o = line.ptr[open], c = o == '(' ? ')' : '}';
        int depth = 0;
        for (size_t k = open; k < line.len && close == SV_NPOS; ++k) {
            if (line.ptr[k] == '\\') ++k;
            else if (line.ptr[k] == o) ++depth;
            else if (line.ptr[k] == c && --depth == 0) close = k;
        }
    }
    KeyRange r = {line_no, 0, 0};
    if (close == SV_NPOS) return r;
    r.col_start = (int)open + 1;
    r.col_end = (int)close;
    return r;
}

static void CitationSummary(const MepmlDocument *doc, StrView key, Str *out) {
    const MepmlCitation *c = mepml_document_citation(doc, key);
    if (!c) return;
    MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
    mepml_bib_entry(c, &e);
    AppV(out, V(&e.lead));
    AppV(out, V(&e.title));
    AppV(out, V(&e.rest));
    mepml_bib_entry_parts_free(&e);
}

// --- Diagnostic codes for the parser's own messages ----------------------------

typedef struct CodeRule {
    const char *prefix;
    const char *code;
} CodeRule;
static const char *CodeFor(StrView message) {
    static const CodeRule kRules[] = {
        {"unknown citation key", "unknown-citation"},
        {"unknown directive", "unknown-directive"},
        {"@printbibliography is now", "deprecated-directive"},
        {"@abstract{...} is now", "deprecated-directive"},
        {"unexpected text after directive", "trailing-text"},
        {"Option: expects", "bad-option"},
        {"code block is never closed", "unclosed-code"},
        {"results region has no", "unclosed-results"},
        {"results marker not attached", "orphan-results"},
        {"display math is never closed", "unclosed-math"},
        {"\\slide is never closed", "unclosed-slide"},
        {"unknown document type", "unknown-type"},
        {"a presentation with no", "empty-presentation"},
        {"unknown export format", "unknown-export"},
        {"a Beamer export with no", "empty-presentation"},
        {"not on any slide", "off-slide"},
        {"a slide's content goes on", "trailing-text"},
        {"citation has no key", "citation-no-key"},
        {"duplicate citation key", "duplicate-citation"},
        {"circular import", "import-cycle"},
        {"cannot read import", "import-missing"},
        {"already imported", "duplicate-import"},
    };
    for (size_t k = 0; k < sizeof kRules / sizeof kRules[0]; k++)
        if (Starts(message, kRules[k].prefix)) return kRules[k].code;
    // A failure inside an imported file, reported on the line importing it.
    if (FindC(message, "circular import", 0) != SV_NPOS) return "import-cycle";
    if (FindC(message, "cannot read import", 0) != SV_NPOS) return "import-missing";
    if (FindC(message, "must directly follow", 0) != SV_NPOS) return "orphan-caption";
    if (FindC(message, "needs a path", 0) != SV_NPOS) return "missing-path";
    if (Starts(message, "unterminated \\") || Starts(message, "unterminated @")) return "unterminated-directive";
    return "syntax";
}

// ===========================================================================
// Diagnostics
// ===========================================================================

void mepml_lsp_diags_free(MepmlLspDiags *l) {
    for (size_t k = 0; k < l->len; k++) {
        str_free(&l->items[k].code);
        str_free(&l->items[k].message);
    }
    array_free(l);
}

// Appends a diagnostic, taking `msg`.
static void AddDiag(MepmlLspDiags *out, int line, int cs, int ce, MepmlLspSev sev, const char *code, Str *msg) {
    MepmlLspDiag d;
    d.line = line;
    d.col_start = cs;
    d.col_end = MaxI(ce, cs);
    d.severity = sev;
    d.code = str_from_cstr(code);
    d.message = *msg;
    str_init(msg);
    array_push(out, d);
}
static void AddDiagC(MepmlLspDiags *out, int line, int cs, int ce, MepmlLspSev sev, const char *code, const char *msg) {
    Str m = str_from_cstr(msg);
    AddDiag(out, line, cs, ce, sev, code, &m);
}

static int CmpDiag(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const MepmlLspDiag *a = (const MepmlLspDiag *)pa, *b = (const MepmlLspDiag *)pb;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return a->col_start < b->col_start ? -1 : a->col_start > b->col_start ? 1 : 0;
}

typedef struct CitedCtx {
    StrMap *cited;
} CitedCtx;
static void CitedVisit(void *ctx, const MepmlBlock *b, const MepmlInline *x) {
    (void)b;
    CitedCtx *c = (CitedCtx *)ctx;
    if (x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) {
        bool added;
        strmap_put(c->cited, V(&x->text), &added);
    }
}

typedef struct XrefCtx {
    const Headings *heads;
    bool files;
    const MepmlLspOpts *opts;
    MepmlLspDiags *out;
} XrefCtx;
static void XrefVisit(void *ctx, const MepmlBlock *b, const MepmlInline *x) {
    XrefCtx *c = (XrefCtx *)ctx;
    if (x->kind == MEPML_INLINE_LINK) {
        const KeyRange r = LinkUrlRange(b, x);
        const StrView arg = V(&x->arg);
        if (arg.len && arg.ptr[0] == '#') {
            if (!HeadingForAnchor(c->heads, Tail(arg, 1))) {
                Str m = str_from_cstr("no heading has the anchor ");
                AppV(&m, arg);
                AddDiag(c->out, r.line, r.col_start, r.col_end, MEPML_LSP_WARNING, "unknown-anchor", &m);
            }
        } else if (c->files && !IsExternal(arg) && FilePart(arg).len > 0) {
            Str p = STR_INIT;
            Resolve(c->opts, FilePart(arg), &p);
            if (!FileExists(V(&p))) {
                Str m = str_from_cstr("link target ");
                AppV(&m, FilePart(arg));
                App(&m, " does not exist");
                AddDiag(c->out, r.line, r.col_start, r.col_end, MEPML_LSP_WARNING, "missing-file", &m);
            }
            str_free(&p);
        }
    } else if (x->kind == MEPML_INLINE_COLOR) {
        uint32_t rgb = 0;
        if (!mepml_parse_color(V(&x->arg), &rgb)) {
            const KeyRange r = CommandArgRange(b, x);
            Str m = str_from_cstr("unknown colour '");
            AppV(&m, V(&x->arg));
            App(&m, "' (a name such as red, or #rrggbb)");
            AddDiag(c->out, r.line, r.col_start, r.col_end, MEPML_LSP_WARNING, "unknown-color", &m);
        }
    } else if (x->kind == MEPML_INLINE_FOOTNOTE) {
        Str t = STR_INIT;
        mepml_inline_plain_text(&x->children, &t);
        if (Trim(V(&t)).len == 0) {
            const Pos p = At(b, x->start), q = At(b, x->end);
            AddDiagC(c->out, p.line, p.col, q.line == p.line ? q.col : p.col + 1, MEPML_LSP_WARNING, "empty-footnote", "empty footnote");
        }
        str_free(&t);
    }
}

void mepml_lsp_diagnostics(const StrView *lines, size_t n, const MepmlLspOpts *opts, MepmlLspDiags *out) {
    const MepmlDocument *doc = Analyze(lines, n, opts);
    const size_t from = out->len;

    for (size_t k = 0; k < doc->diagnostics.len; k++) {
        const MepmlDiagnostic *d = &doc->diagnostics.items[k];
        const MepmlLspSev sev = d->severity == MEPML_SEVERITY_ERROR     ? MEPML_LSP_ERROR
                                : d->severity == MEPML_SEVERITY_WARNING ? MEPML_LSP_WARNING
                                                                        : MEPML_LSP_INFORMATION;
        Str m = str_from(V(&d->message));
        AddDiag(out, d->line, d->col_start, d->col_end, sev, CodeFor(V(&d->message)), &m);
    }

    Headings heads = {NULL, 0, 0};
    GetHeadings(doc, lines, n, &heads);
    const bool files = opts->check_files && opts->doc_path.len > 0;

    // Accessibility: what a reader who cannot see the page is left without
    // (mepml_a11y.h has the whole check; these are the two an author fixes
    // on the spot). A figure with no \alttext says nothing to a screen
    // reader -- `\alttext()` marks one that only decorates -- and a table
    // with no header row reads as values of nothing.
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->origin.len != 0) continue;
#define LINE_LEN(ln) ((ln) >= 0 && (ln) < (int)n ? Len(lines[(ln)]) : 0)
        if ((b->kind == MEPML_BLOCK_IMAGE || b->kind == MEPML_BLOCK_VIDEO || b->kind == MEPML_BLOCK_SVG) && b->alt_line < 0)
            AddDiagC(out, b->line_start, 0, LINE_LEN(b->line_start), MEPML_LSP_HINT, "a11y-figure-alt",
                     "figure has no \\alttext(...) for readers who cannot see it (\\alttext() if it only decorates)");
        if (b->kind == MEPML_BLOCK_CODE && b->result_images.len > 0 && b->alt_line < 0)
            AddDiagC(out, b->result_images.items[0].line, 0, LINE_LEN(b->result_images.items[0].line), MEPML_LSP_HINT,
                     "a11y-figure-alt", "the figure this block draws has no \\alttext(...) for readers who cannot see it");
        if (b->kind == MEPML_BLOCK_TABLE && b->header_rows == 0 && b->rows.len > 1)
            AddDiagC(out, b->line_start, 0, LINE_LEN(b->line_start), MEPML_LSP_HINT, "a11y-table-header",
                     "table has no header row (a |---| line under its first row): a screen reader cannot say what its values are");
#undef LINE_LEN
    }

    // Headings that skip a level (> then >>>): the outline has a hole.
    int prev_level = 0;
    for (size_t k = 0; k < heads.len; k++) {
        const Heading *h = &heads.items[k];
        if (prev_level > 0 && h->level > prev_level + 1) {
            Str m = str_from_cstr("heading level ");
            AppInt(&m, h->level);
            App(&m, " directly under level ");
            AppInt(&m, prev_level);
            AddDiag(out, h->line, 0, h->title_col, MEPML_LSP_HINT, "heading-skip", &m);
        }
        prev_level = h->level;
    }

    // Citations this document defines and never cites.
    {
        StrMap cited;
        strmap_init(&cited, 1);
        CitedCtx cc = {&cited};
        ForEachOwnInline(doc, CitedVisit, &cc);
        CitationDefs defs = {NULL, 0, 0};
        GetCitationDefs(doc, lines, n, &defs);
        for (size_t k = 0; k < defs.len; k++) {
            const CitationDef *c = &defs.items[k];
            if (c->origin.len == 0 && !strmap_has(&cited, c->key)) {
                Str m = str_from_cstr("citation '");
                AppV(&m, c->key);
                App(&m, "' is never cited");
                AddDiag(out, c->line, c->col_start, c->col_end, MEPML_LSP_HINT, "unused-citation", &m);
            }
        }
        array_free(&defs);
        strmap_free(&cited);
    }

    // Document options set twice -- in this file (an import's options
    // are inherited only where this file does not set its own).
    {
        StrMap seen;  // name -> int line
        strmap_init(&seen, sizeof(int));
        for (size_t k = 0; k < doc->blocks.len; k++) {
            const MepmlBlock *b = &doc->blocks.items[k];
            if (b->origin.len != 0 || b->kind != MEPML_BLOCK_META) continue;
            for (size_t q = 0; q < b->options.len; q++) {
                const MepmlOption *o = &b->options.items[q];
                if (o->line < 0 || o->line >= (int)n) continue;
                const int *at = (const int *)strmap_get(&seen, V(&o->name));
                if (at) {
                    Str m = str_from_cstr("option '");
                    AppV(&m, V(&o->name));
                    App(&m, "' is already set on line ");
                    AppInt(&m, *at + 1);
                    AddDiag(out, o->line, 0, Len(lines[o->line]), MEPML_LSP_WARNING, "duplicate-option", &m);
                } else {
                    bool added;
                    *(int *)strmap_put(&seen, V(&o->name), &added) = o->line;
                }
            }
        }
        strmap_free(&seen);
    }

    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->origin.len != 0) continue;
        // Inline cross-references.
        XrefCtx xc = {&heads, files, opts, out};
        ForEachInline(b, XrefVisit, &xc);
        // A style sheet the header names: that it is there, and what in it
        // could not be understood (the sheet still applies without it).
        if (files && b->kind == MEPML_BLOCK_META && LowerEq(V(&b->keyword), "style") && Trim(V(&b->value)).len > 0) {
            const StrView text = lines[b->line_start];
            const size_t colon = FindChar(text, ':', 0);
            const size_t from_ = colon == SV_NPOS ? SV_NPOS : FirstNotBlank(text, colon + 1);
            const int cs = from_ == SV_NPOS ? 0 : (int)from_, ce = Len(text);
            const StrView value = Trim(V(&b->value));
            Str path = STR_INIT;
            Resolve(opts, value, &path);
            if (!FileExists(V(&path))) {
                Str m = str_from_cstr("style sheet ");
                AppV(&m, value);
                App(&m, " does not exist");
                AddDiag(out, b->line_start, cs, ce, MEPML_LSP_WARNING, "style-missing", &m);
            } else {
                Str body = STR_INIT;
                ReadAll(str_cstr(&path), &body);
                MepmlSheet *sheet = mepml_style_parse(V(&body), V(&path));
                const size_t shown = sheet->diagnostics.len < 5 ? sheet->diagnostics.len : 5;
                for (size_t i = 0; i < shown; ++i) {
                    Str m = str_from(value);
                    str_push(&m, ':');
                    AppInt(&m, sheet->diagnostics.items[i].line + 1);
                    App(&m, ": ");
                    AppV(&m, V(&sheet->diagnostics.items[i].message));
                    AddDiag(out, b->line_start, cs, ce, MEPML_LSP_WARNING, "style-error", &m);
                }
                if (sheet->diagnostics.len > shown) {
                    Str m = str_from(value);
                    App(&m, ": and ");
                    str_appendf(&m, "%zu", sheet->diagnostics.len - shown);
                    App(&m, " more");
                    AddDiag(out, b->line_start, cs, ce, MEPML_LSP_WARNING, "style-error", &m);
                }
                mepml_sheet_release(sheet);
                str_free(&body);
            }
            str_free(&path);
        }
        // A sheet written in the document (`\raw(style, ...)`): what in it
        // could not be understood, on its own lines.
        if (b->kind == MEPML_BLOCK_RAW && LowerEq(Trim(V(&b->lang)), "style")) {
            MepmlSheet *sheet = mepml_style_parse(V(&b->code), sv_make("", 0));
            // (The text starts after `\raw(style,`: on that line, or the next.)
            const StrView first = lines[b->line_start];
            const size_t comma = FindChar(first, ',', 0);
            const bool own_line = comma == SV_NPOS || FirstNotBlank(first, comma + 1) == SV_NPOS;
            for (size_t i = 0; i < sheet->diagnostics.len && i < 8; ++i) {
                const int line = Clamp(b->line_start + sheet->diagnostics.items[i].line + (own_line ? 1 : 0), b->line_start, b->line_end);
                Str m = str_from(V(&sheet->diagnostics.items[i].message));
                AddDiag(out, line, 0, Len(lines[line]), MEPML_LSP_WARNING, "style-error", &m);
            }
            mepml_sheet_release(sheet);
        }
        // Files a block names.
        if (files && (b->kind == MEPML_BLOCK_IMAGE || b->kind == MEPML_BLOCK_VIDEO) && b->value.len > 0) {
            Str p = STR_INIT;
            Resolve(opts, V(&b->value), &p);
            if (!FileExists(V(&p))) {
                const KeyRange r = DirectivePathRange(lines[b->line_start], b->line_start);
                const bool video = b->kind == MEPML_BLOCK_VIDEO;
                Str m = str_from_cstr(video ? "video " : "image ");
                AppV(&m, V(&b->value));
                App(&m, " does not exist");
                AddDiag(out, r.line, r.col_start, r.col_end, MEPML_LSP_WARNING, video ? "video-missing" : "image-missing", &m);
            }
            str_free(&p);
        }
        if (files && b->kind == MEPML_BLOCK_CODE) {
            for (size_t i = 0; i < b->result_images.len; i++) {
                const MepmlLineText *img = &b->result_images.items[i];
                Str p = STR_INIT;
                Resolve(opts, V(&img->text), &p);
                const bool exists = FileExists(V(&p));
                str_free(&p);
                if (exists) continue;
                const KeyRange r = DirectivePathRange(lines[img->line], img->line);
                const bool video = mepml_is_video_path(V(&img->text));
                Str m = str_from_cstr(video ? "video " : "figure ");
                AppV(&m, V(&img->text));
                App(&m, " does not exist (run the block again to ");
                App(&m, video ? "make" : "redraw");
                App(&m, " it)");
                AddDiag(out, r.line, r.col_start, r.col_end, MEPML_LSP_WARNING, video ? "video-missing" : "image-missing", &m);
            }
        }
        // Tables whose rows disagree about the column count.
        if (b->kind == MEPML_BLOCK_TABLE && b->rows.len > 0) {
            size_t cols = 0;
            for (size_t r = 0; r < b->rows.len; r++)
                if (b->rows.items[r].len > cols) cols = b->rows.items[r].len;
            for (size_t r = 0; r < b->rows.len; r++) {
                const MepmlTableRow *row = &b->rows.items[r];
                if (row->len == cols || row->len == 0) continue;
                const Pos p = At(b, row->items[0].start);
                Str m = str_from_cstr("row has ");
                str_appendf(&m, "%zu", row->len);
                App(&m, " cells; the table has ");
                str_appendf(&m, "%zu", cols);
                AddDiag(out, p.line, 0, Len(lines[p.line]), MEPML_LSP_WARNING, "table-columns", &m);
            }
        }
    }
    HeadingsFree(&heads);

    sort_like_std(out->items + from, out->len - from, sizeof(MepmlLspDiag), CmpDiag, NULL);
}

// ===========================================================================
// Completion
// ===========================================================================

typedef struct Cand {
    Str text;   // what the typed segment completes to
    Str label;  // shown ("" = text)
    MepmlLspItemKind kind;
    Str detail;
    Str doc;
    Str suffix;  // appended after the completed text ("{", ": ", "=")
} Cand;
typedef struct Cands {
    Cand *items;
    size_t len;
    size_t cap;
} Cands;
static void CandsFree(Cands *c) {
    for (size_t k = 0; k < c->len; k++) {
        str_free(&c->items[k].text);
        str_free(&c->items[k].label);
        str_free(&c->items[k].detail);
        str_free(&c->items[k].doc);
        str_free(&c->items[k].suffix);
    }
    array_free(c);
}
static Cand *Add(Cands *c, StrView text, StrView label, MepmlLspItemKind kind, StrView detail, StrView doc, StrView suffix) {
    Cand x;
    x.text = str_from(text);
    x.label = str_from(label);
    x.kind = kind;
    x.detail = str_from(detail);
    x.doc = str_from(doc);
    x.suffix = str_from(suffix);
    array_push(c, x);
    return &array_last(c);
}
static const StrView kNone = {"", 0};

void mepml_lsp_items_free(MepmlLspItems *l) {
    for (size_t k = 0; k < l->len; k++) {
        str_free(&l->items[k].label);
        str_free(&l->items[k].insert_text);
        str_free(&l->items[k].detail);
        str_free(&l->items[k].documentation);
    }
    array_free(l);
}

// Offers every candidate the typed segment is a prefix of. Only the word
// characters at the end of `typed` are replaced (see mepml_lsp.h), so the
// insertion is the candidate's remainder from where that word starts.
static void Offer(MepmlLspItems *out, StrView typed, int col, const Cands *cands) {
    int word = 0;
    while (word < Len(typed) && IsWordChar(typed.ptr[typed.len - 1 - (size_t)word])) ++word;
    const size_t keep = typed.len - (size_t)word;
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t k = 0; k < cands->len; k++) {
        const Cand *c = &cands->items[k];
        if (!StartsWithCI(V(&c->text), typed) || c->text.len < keep) continue;
        bool added = false;
        strmap_put(&seen, V(&c->text), &added);
        if (!added) continue;
        MepmlLspItem it;
        it.label = str_from(c->label.len == 0 ? V(&c->text) : V(&c->label));
        it.insert_text = str_from(Tail(V(&c->text), keep));
        AppV(&it.insert_text, V(&c->suffix));
        it.kind = c->kind;
        it.detail = str_from(V(&c->detail));
        it.documentation = str_from(V(&c->doc));
        it.replace_start = col - word;
        it.replace_end = col;
        array_push(out, it);
    }
    strmap_free(&seen);
}

typedef struct Vocab {
    const char *name;
    const char *detail;
    const char *doc;
} Vocab;

#define MEPML_BOX(name, Label, colour)                                                                                       \
    {name, "\\" name "(Title, ...)",                                                                                         \
     "A " name ", drawn as a titled box (" colour "): \\" name "(Title, on a line of its own, then its content -- prose, "  \
     "maths, lists, code, any blocks -- and a line holding just ) to close it; or \\" name "(Title, text) on one line. "     \
     "The title (before the first comma) may be left out. Exports as each format's own: a box in HTML and PDF, a "            \
     "heading in the others. Label: " Label "."}
static const Vocab kDirectiveVocab[] = {
    {"image", "\\image(path)", "A figure: the picture at path (relative to this file). Follow it with \\caption() and \\alttext()."},
    {"video", "\\video(path)", "A figure that plays: the video at path (relative to this file) -- an MP4 (H.264, AAC) or a Motion-JPEG .mov. The editor plays it in place, the HTML export writes a <video>. Follow it with \\caption() and \\alttext()."},
    {"caption", "\\caption(text)", "The caption of the image, table, code block or display maths right above. Numbered as Figure N / Table N."},
    {"alttext", "\\alttext(text)", "What stands for the figure, maths or table above for readers who cannot see it: a screen reader reads it in a figure's place, as how a formula is said, as what a table shows. An empty one -- \\alttext() -- under a figure says it only decorates."},
    {"import", "\\import(path)", "Includes another mepml (or .bib) file here: its blocks, citations and options join this document."},
    {"citation", "\\citation(key, fields)", "A bibliography entry: \\citation(key, author = ..., title = {...}, year = ...). Cite it with \\cite(key)."},
    {"bibliography", "\\bibliography", "The reference list: every cited entry, numbered in the order first cited."},
    {"toc", "\\toc", "The table of contents: every heading of this document, indented by depth."},
    {"abstract", "\\abstract(text)", "The document's abstract: prose over any number of lines, a blank line between paragraphs. Exports as each format's own abstract."},
    {"slide", "\\slide( ... )", "A slide: \\slide( on a line of its own, then the slide's content -- headings, lists, code, pictures, any blocks -- and a line holding just ) to end it. Its first heading is its title."},
    {"columns", "\\columns( ... )", "Columns side by side: \\columns( on a line of its own, then one \\column( ... ) per column, and a line holding just ) to end the row. The editor, its presentation view, the PDF and HTML exports (slides and documents) and LaTeX set them beside each other; the other formats write one after another."},
    {"column", "\\column( ... )", "One column of a \\columns( row: \\column( on a line of its own, its content -- lists, pictures, code, any blocks -- and a line holding just ) to end it. Columns share the width equally; \\column(40%, gives one its own."},
    {"tabs", "\\tabs( ... )", "Tabs: the same content shown one tab at a time (an example in several languages, say). \\tabs( on a line of its own, then one \\tab(Title, ... ) per tab, and a line holding just ) to end the set. The editor and HTML show a strip of tabs; the other formats write each tab under its title, one after another."},
    {"tab", "\\tab(Title, ... )", "One tab of a \\tabs( set: \\tab(Title, on a line of its own -- the title is what the tab reads -- its content, any blocks, and a line holding just ) to end it."},
    MEPML_BOX("definition", "Definition", "blue"),
    MEPML_BOX("theorem", "Theorem", "purple"),
    MEPML_BOX("lemma", "Lemma", "purple"),
    MEPML_BOX("proposition", "Proposition", "purple"),
    MEPML_BOX("corollary", "Corollary", "purple"),
    MEPML_BOX("fact", "Fact", "orange"),
    MEPML_BOX("example", "Example", "green"),
    MEPML_BOX("remark", "Remark", "teal"),
    MEPML_BOX("proof", "Proof", "grey, ending with a tombstone"),
    MEPML_BOX("note", "Note", "slate blue"),
    MEPML_BOX("tip", "Tip", "green"),
    MEPML_BOX("warning", "Warning", "amber"),
    MEPML_BOX("important", "Important", "red"),
    {"define", "\\define(name(params), template)", "A command of your own: \\name(a, b) becomes the template with #param (or #{param}, #1) replaced by the arguments -- the last parameter takes the rest of the call, commas and all. The template may choose by export with \\when(html, ...) \\otherwise(...) and write the export's own markup with \\raw(html, ...). Exports expand the calls; the editor shows them as written."},
};
#undef MEPML_BOX

static const Vocab kCommandVocab[] = {
    {"cite", "\\cite(key)", "A textual citation: Author (Year)."},
    {"citep", "\\citep(key)", "A parenthetical citation: (Author, Year)."},
    {"fn", "\\fn(text)", "A footnote, numbered in document order."},
    {"color", "\\color(name, text)", "Coloured text: a name (red, blue, ...) or #rrggbb."},
    {"f", "\\f(family, text)", "Text in another font family (serif, sans, mono, or a font name)."},
    {"fs", "\\fs(points, text)", "Text at a size in points (body text is 12)."},
    {"when", "\\when(formats, text)", "Text only in the exports named -- html, tex, pdf, beamer, slides, md, docx, office ... (spaces or | between them; !html for all but HTML; * for all). An \\otherwise(text) right after one or more \\when()s is used when none matched."},
    {"otherwise", "\\otherwise(text)", "After \\when(formats, ...): the text for every other export."},
    {"class", "\\class(name, text)", "Text a style sheet selects by name: `.name { color: ...; }` in the document's sheet styles it, here and in the exports. It has no look of its own."},
    {"boxed", "\\boxed(kind, Title,", "A box of a kind of your own (axiom, key-result ...), closed by a line holding just `)`. Its label and colours are the style sheet's: `box[kind=axiom]::label { content: \"Axiom\"; }`, `box[kind=axiom] { --accent: #e07a00; }`."},
    {"raw", "\\raw(formats, text)", "Text written as it is into the exports named -- HTML markup for html, LaTeX for tex/pdf/beamer, and so on -- and left out of the rest."},
};

static const Vocab kMetaVocab[] = {
    {"Title", "//? Title: text", "The document's title: drawn large in the header and used by every export."},
    {"Subtitle", "//? Subtitle: text", "A line under the title."},
    {"Lang", "//? Lang: en-GB", "The language the document is written in (a BCP 47 tag: en, en-GB, fr ...). Every export says so where it can -- a screen reader picks its voice by it."},
    {"Author", "//? Author: name", "The author, for the exports' metadata."},
    {"Date", "//? Date: text", "The date, for the exports' metadata."},
    {"Option", "//? Option: Name=value", "A document option: an integer, a decimal or a string (quote it to force a string)."},
    {"Export", "//? Export: pdf", "The format the Run button (the pane header's play button, <leader>rr, gr) exports to and opens: html (the default), pdf, beamer (the slides as a Beamer PDF), docx, odt, rtf, md, org, tex, txt, pptx or odp."},
    {"Type", "//? Type: presentation", "What the document is: document (the default) or presentation. A presentation's html, tex and pdf exports are a slideshow and a Beamer deck of its \\slide blocks, after a title slide from the header; pptx and odp decks work either way."},
    {"Exports", "//? Exports: results", "What the exports show of every code block: code, results, both (the default) or none. A block's own exports= (or echo=) wins. The editor always shows everything."},
    {"Style", "//? Style: file.mepss", "A style sheet for this document (docs/mepml-spec/style.md): rules such as `heading[level=1] { color: #0b5cad; }` that override mep's default look, here and in every export. Several Style lines apply in order."},
    {"Import", "//? Import: file.mepml", "Includes another mepml file: its options and other header keys are inherited (this file's own win) and its content is included here, in the order the header lists its imports."},
    {"Build", "//? Build: build", "The directory the exports are written into, relative to the document (`.` is the document's own directory; `build` when there is no Build line). The editor's exports and `mep-mepml build` both use it."},
    {"Post", "//? Post: cp ./build/README.org .", "A shell command run after every export, in the document's directory, with MEP_SOURCE (the .mepml), MEP_BUILD (the build directory) and MEP_OUT (the file just written; all of them for `mep-mepml build`) in its environment."},
    {"Notice", "//? Notice: no", "Turns off the comment at the top of the text exports (Org, Markdown, HTML, LaTeX) saying the file was generated from this document and is not the one to edit."},
};

static const Vocab kCodeOptionVocab[] = {
    {"file", "file=path.png", "The block draws a figure into this file; after a run it is shown under the block, numbered and captioned. R and Python plots go there by themselves; any other program can save its picture anywhere under the document's directory (the newest one with this extension is copied here) or write the path in $MEP_FILE."},
    {"eval", "eval=false", "eval=false (or no, never) stops the block from running."},
    {"id", "id=setup", "A document-local code block name that use= can reference. Cached blocks require a unique id."},
    {"use", "use=\"setup, helpers\"", "Prepend the source of these same-language code blocks, including their own dependencies, once each in dependency order."},
    {"cache", "cache=yes", "Reuse this batch block's successful results when its code, dependencies and options match the previous run. Requires id=."},
    {"cache-key", "cache-key=data-v2", "Change this value to invalidate cached results when an external input changes."},
    {"include", "include=\"src/fit.py\"", "The block's code is this file's text (the path relative to the document), the exports show it, running the block runs it. In mep the lines sit between the fences while the document is open and go back to the file when it is saved. lines= or region= picks part of the file."},
    {"lines", "lines=10-20", "With include=: the lines of the file the block takes, 1-based and inclusive -- 10-20, 10 (one line), 10- (to the end), -20 (from the start). Inside a region= they count within the region."},
    {"region", "region=fit", "With include=: the lines between a `region name` marker comment in the file and the `endregion` after it (`# region fit` ... `# endregion`, `// region fit`, `-- region fit`, `<!-- region fit -->` ...)."},
    {"dedent", "dedent", "With include=: strips the indentation the included lines share (a method's body out of its class)."},
    {"exports", "exports=results", "What the exports show of this block: code, results, both or none (the document's Exports: header by default)."},
    {"echo", "echo=false", "echo=false (knitr's name): the exports show the block's results but not its code."},
    {"results", "results=html | markdown | terminal | exec | exec-gui | web", "results=html: the block prints HTML, kept as markup and drawn rendered. results=markdown (or md, asis): it prints Markdown, read as part of the document -- a table it prints is a table. results=terminal (a shell block): it runs as a program in a terminal inside its results. results=exec (any language): the block is a program -- compiled first when the language is -- run in a terminal inside its results that you can type into and stop. results=exec-gui: the same, for a program that opens a window: the window is shown inside the results. results=web: a web page, live in a browser window inside the results -- an html block is the page (d3 and the like); any other block is a program serving one (a Shiny app ...), opened at the first http address it prints. Stopping it keeps its picture as the results; an HTML export embeds an html block's page itself."},
    {"rows", "rows=16", "The height of an exec block's terminal, or of an exec-gui block's window, in rows (16 and 20 by default)."},
    {"cols", "cols=80", "The width of an exec block's terminal, or of an exec-gui block's window, in columns (the text width by default)."},
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// A user command as it is called: \name(p1, p2).
static void CommandSignature(const MepmlUserCommand *c, Str *out) {
    App(out, "\\");
    AppV(out, V(&c->name));
    App(out, "(");
    for (size_t k = 0; k < c->params.len; k++) {
        if (k) App(out, ", ");
        AppV(out, V(&c->params.items[k]));
    }
    App(out, ")");
}
// Where it is defined and the start of its template.
static void CommandDoc(const MepmlUserCommand *c, Str *out) {
    App(out, "Your command, defined ");
    if (c->origin.len == 0) {
        App(out, "on line ");
    } else {
        App(out, "in ");
        AppV(out, V(&c->origin));
        App(out, ", line ");
    }
    AppInt(out, (long long)c->line + 1);
    App(out, ".\n\n");
    if (c->body.len > 400) {
        AppV(out, Sub(V(&c->body), 0, 400));
        App(out, " ...");
    } else {
        AppV(out, V(&c->body));
    }
}
static void AddVocab(Cands *c, const Vocab *v, size_t n, MepmlLspItemKind kind, const char *suffix) {
    for (size_t k = 0; k < n; k++) Add(c, C(v[k].name), kNone, kind, C(v[k].detail), C(v[k].doc), C(suffix));
}

static int CmpCandText(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    return sv_cmp(V(&((const Cand *)pa)->text), V(&((const Cand *)pb)->text));
}

// Files in (the document's directory)/`sub`, as completions of `typed`.
// `exts` (NULL-terminated; NULL for every file) are the extensions taken.
static void PathCands(const MepmlLspOpts *opts, StrView typed, const char *const *exts, Cands *out) {
    if (!opts->check_files || opts->doc_path.len == 0) return;
    const size_t slash = RFindChar(typed, '/');
    const StrView sub = slash == SV_NPOS ? sv_make("", 0) : Sub(typed, 0, slash + 1);
    Str dir = STR_INIT;
    if (sub.len == 0) AppV(&dir, DocDir(opts));
    else Resolve(opts, sub, &dir);
    const size_t from = out->len;
    DIR *d = dir.len ? opendir(str_cstr(&dir)) : NULL;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const StrView name = C(e->d_name);
            if (name.len == 0 || name.ptr[0] == '.') continue;
            Str full = str_from(V(&dir));
            if (full.len == 0 || full.ptr[full.len - 1] != '/') str_push(&full, '/');
            AppV(&full, name);
            struct stat st;
            const bool is_dir = stat(str_cstr(&full), &st) == 0 && S_ISDIR(st.st_mode);
            str_free(&full);
            // path::extension(): from the filename's last '.', unless that
            // is its first character.
            const size_t dot = RFindChar(name, '.');
            Str ext = STR_INIT;
            if (dot != SV_NPOS && dot > 0) Lower(Tail(name, dot), &ext);
            bool take = true;
            if (!is_dir && exts) {
                take = false;
                for (size_t k = 0; exts[k]; k++)
                    if (Eq(V(&ext), exts[k])) take = true;
            }
            str_free(&ext);
            if (!take) continue;
            Str text = str_from(sub), label = str_from(name);
            AppV(&text, name);
            if (is_dir) {
                str_push(&text, '/');
                str_push(&label, '/');
            }
            Add(out, V(&text), V(&label), is_dir ? MEPML_LSP_KIND_FOLDER : MEPML_LSP_KIND_FILE, kNone, kNone, kNone);
            str_free(&text);
            str_free(&label);
        }
        closedir(d);
    }
    str_free(&dir);
    sort_like_std(out->items + from, out->len - from, sizeof(Cand), CmpCandText, NULL);
}

static const char *const kImageExts[] = {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".svg", ".webp", NULL};
static const char *const kVideoExts[] = {".mp4", ".m4v", ".mov", ".webm", ".mkv", ".avi", ".ogv", NULL};
static const char *const kImportExts[] = {".mepml", ".bib", NULL};

// A directive's candidates: \image(, \toc, ...
static void Directives(Cands *c) {
    for (size_t k = 0; k < COUNT(kDirectiveVocab); k++) {
        const Vocab *v = &kDirectiveVocab[k];
        Str label = str_from_cstr("\\");
        App(&label, v->name);
        const bool bare = strcmp(v->name, "bibliography") == 0 || strcmp(v->name, "toc") == 0;
        Add(c, C(v->name), V(&label), MEPML_LSP_KIND_KEYWORD, C(v->detail), C(v->doc), C(bare ? "" : "("));
        str_free(&label);
    }
}

void mepml_lsp_completions(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspItems *out) {
    if (line < 0 || line >= (int)n) return;
    const StrView l = lines[line];
    col = Clamp(col, 0, Len(l));
    const StrView before = Sub(l, 0, (size_t)col);
    const size_t ind = FirstNotBlank(before, 0);
    const StrView lead = ind == SV_NPOS ? sv_make("", 0) : Tail(before, ind);

    // Inside a code block, only its fence line is mepml.
    const MepmlDocument *doc = Analyze(lines, n, opts);
    {
        const MepmlBlock *b = OwnBlockAt(doc, line);
        if (b && b->kind == MEPML_BLOCK_CODE && line >= b->code_line_start && line <= b->code_line_end) return;
    }

    Cands c = {NULL, 0, 0};
    // Code fence: ```lang or ```{lang, option=...
    if (Starts(lead, "```")) {
        StrView rest = Tail(lead, 3);
        const bool braced = rest.len > 0 && rest.ptr[0] == '{';
        if (braced) rest = Tail(rest, 1);
        const size_t comma = RFindChar(rest, ',');
        if (braced && comma != SV_NPOS) {
            const StrView typed = Trim(Tail(rest, comma + 1));
            if (FindChar(typed, '=', 0) != SV_NPOS) goto done;
            AddVocab(&c, kCodeOptionVocab, COUNT(kCodeOptionVocab), MEPML_LSP_KIND_PROPERTY, "=");
            size_t nv = 0;
            const OrgLspVocabEntry *e = org_lsp_header_arg_vocab(&nv);
            for (size_t k = 0; k < nv; k++) Add(&c, C(e[k].name), kNone, MEPML_LSP_KIND_PROPERTY, C(e[k].detail), C(e[k].doc), C("="));
            Offer(out, typed, col, &c);
            goto done;
        }
        size_t nv = 0;
        const OrgLspVocabEntry *e = org_lsp_babel_lang_vocab(&nv);
        for (size_t k = 0; k < nv; k++) Add(&c, C(e[k].name), kNone, MEPML_LSP_KIND_MODULE, C(e[k].detail), C(e[k].doc), kNone);
        Add(&c, C("mep-lua"), kNone, MEPML_LSP_KIND_MODULE, C("mep's own Lua"), C("Runs inside mep itself, with the mep.* API."), kNone);
        Add(&c, C("exec"), kNone, MEPML_LSP_KIND_MODULE, C("a program in a terminal"),
            C("The body is a command line; C-c C-c runs it in a terminal inside the block's results (Enter types into it, C-c C-k stops it)."),
            kNone);
        Add(&c, C("exec-gui"), kNone, MEPML_LSP_KIND_MODULE, C("a program's window"),
            C("The body is a command line starting a program that opens a window; C-c C-c shows that window inside the block's results "
              "(Enter or a click types into it, Ctrl-\\ comes back, C-c C-k stops it). Its last picture is kept as the results."),
            kNone);
        Offer(out, rest, col, &c);
        goto done;
    }

    // `//? Key:` metadata keys.
    if (Starts(lead, "//?")) {
        const StrView typed = Trim(Tail(lead, 3));
        const size_t colon = FindChar(typed, ':', 0);
        if (colon != SV_NPOS && LowerEq(Trim(Sub(typed, 0, colon)), "import")) {
            // The path after `//? Import:`, as typed so far.
            size_t v = FindChar(before, ':', FindC(before, "//?", 0)) + 1;
            while (v < before.len && (before.ptr[v] == ' ' || before.ptr[v] == '\t')) ++v;
            const StrView path = Tail(before, v < before.len ? v : before.len);
            PathCands(opts, path, kImportExts, &c);
            Offer(out, path, col, &c);
            goto done;
        }
        // The value after `//? Export:` / `//? Type:`: the formats and kinds there are.
        if (colon != SV_NPOS) {
            const StrView key = Trim(Sub(typed, 0, colon));
            const StrView value = Trim(Tail(typed, colon + 1));
            if (LowerEq(key, "export")) {
                size_t nf = 0;
                const MepmlExportFormat *f = mepml_export_formats(&nf);
                for (size_t k = 0; k < nf; k++) Add(&c, C(f[k].name), kNone, MEPML_LSP_KIND_VALUE, C("export format"), C(f[k].doc), kNone);
            } else if (LowerEq(key, "type")) {
                Add(&c, C("document"), kNone, MEPML_LSP_KIND_VALUE, C("document type"), C("An ordinary document (the default)."), kNone);
                Add(&c, C("presentation"), kNone, MEPML_LSP_KIND_VALUE, C("document type"),
                    C("A slide deck: its html is a slideshow and its tex and pdf a Beamer deck, of its \\slide blocks."), kNone);
            }
            if (c.len > 0) Offer(out, value, col, &c);
            goto done;
        }
        if (lead.len > 3) {
            AddVocab(&c, kMetaVocab, COUNT(kMetaVocab), MEPML_LSP_KIND_FIELD, ": ");
            Offer(out, typed, col, &c);
        }
        goto done;
    }

    // `// KEYWORD:` callouts (only once a capital has been typed: a
    // comment line's first word is usually just prose).
    if (Starts(lead, "//")) {
        const StrView typed = Trim(Tail(lead, 2));
        if (typed.len > 0 && isupper((unsigned char)typed.ptr[0]) != 0 && FindChar(typed, ' ', 0) == SV_NPOS &&
            FindChar(typed, ':', 0) == SV_NPOS) {
            size_t nk = 0;
            const char *const *keys = mepml_callout_keywords(&nk);
            for (size_t k = 0; k < nk; k++) {
                Str d = str_from_cstr("A // ");
                App(&d, keys[k]);
                App(&d, ": callout box.");
                Add(&c, C(keys[k]), kNone, MEPML_LSP_KIND_KEYWORD, C("callout"), V(&d), C(": "));
                str_free(&d);
            }
            Offer(out, typed, col, &c);
        }
        goto done;
    }

    // The innermost unclosed `(` (or the older `{`) before the cursor: a
    // command's or directive's argument being typed.
    {
        MepmlSizes groups = {NULL, 0, 0};
        for (size_t k = 0; k < before.len; ++k) {
            const char ch = before.ptr[k];
            if (ch == '\\' && k + 1 < before.len && isalpha((unsigned char)before.ptr[k + 1]) == 0) ++k;
            else if (ch == '(' || ch == '{') array_push(&groups, k);
            else if ((ch == ')' || ch == '}') && groups.len > 0 && before.ptr[array_last(&groups)] == (ch == ')' ? '(' : '{')) groups.len--;
        }
        if (groups.len > 0) {
            const size_t brace = array_last(&groups);
            free(groups.items);
            const bool paren = before.ptr[brace] == '(';
            size_t nn = brace;
            while (nn > 0 && isalpha((unsigned char)before.ptr[nn - 1]) != 0) --nn;
            const StrView name = Sub(before, nn, brace - nn);
            const char sigil = nn > 0 ? before.ptr[nn - 1] : 0;
            const StrView typed = Tail(before, brace + 1);
            const bool two_args = Eq(name, "color") || Eq(name, "f") || Eq(name, "fs");
            // The text of \color(name, text) / \f(...) / \fs(...), or the second
            // group of \color{}{}: nothing to offer.
            if (!paren && sigil == '}') goto done;
            if (paren && two_args && sigil == '\\' && FindChar(typed, ',', 0) != SV_NPOS) goto done;
            if (sigil == '\\' && (Eq(name, "cite") || Eq(name, "citep"))) {
                for (size_t k = 0; k < doc->citations.len; k++) {
                    const StrView key = V(&doc->citations.items[k].key);
                    Str label = STR_INIT, summary = STR_INIT;
                    mepml_cite_label(doc, key, false, &label);
                    CitationSummary(doc, key, &summary);
                    Add(&c, key, kNone, MEPML_LSP_KIND_REFERENCE, V(&label), V(&summary), kNone);
                    str_free(&label);
                    str_free(&summary);
                }
                Offer(out, typed, col, &c);
                goto done;
            }
            const char *next = paren ? ", " : "";  // after the argument: on to the text
            // \when(formats, ...) / \raw(formats, ...): the export names.
            if (paren && sigil == '\\' && (Eq(name, "when") || Eq(name, "raw"))) {
                if (FindChar(typed, ',', 0) != SV_NPOS) goto done;
                const size_t word = FindLastOf(typed, " |!");
                size_t nt = 0;
                const char *const *tags = mepml_known_format_tags(&nt);
                for (size_t k = 0; k < nt; k++) Add(&c, C(tags[k]), kNone, MEPML_LSP_KIND_VALUE, C("export"), kNone, kNone);
                Offer(out, word == SV_NPOS ? typed : Tail(typed, word + 1), col, &c);
                goto done;
            }
            if (sigil == '\\' && Eq(name, "color")) {
                size_t nc = 0;
                const char *const *names = mepml_color_names(&nc);
                for (size_t k = 0; k < nc; k++) {
                    uint32_t rgb = 0;
                    mepml_parse_color(C(names[k]), &rgb);
                    char hex[8];
                    snprintf(hex, sizeof hex, "#%06x", rgb);
                    Add(&c, C(names[k]), kNone, MEPML_LSP_KIND_COLOR, C(hex), kNone, C(next));
                }
                Offer(out, typed, col, &c);
                goto done;
            }
            if (sigil == '\\' && Eq(name, "f")) {
                static const char *const kFams[] = {"serif", "sans", "mono", "Helvetica", "Times", "Courier", "Georgia", "Palatino"};
                for (size_t k = 0; k < COUNT(kFams); k++) Add(&c, C(kFams[k]), kNone, MEPML_LSP_KIND_VALUE, C("font family"), kNone, C(next));
                Offer(out, typed, col, &c);
                goto done;
            }
            if (sigil == '\\' && Eq(name, "fs")) {
                static const char *const kSizes[] = {"8", "9", "10", "11", "12", "14", "16", "18", "20", "24", "28", "32"};
                for (size_t k = 0; k < COUNT(kSizes); k++) Add(&c, C(kSizes[k]), kNone, MEPML_LSP_KIND_VALUE, C("points"), kNone, C(next));
                Offer(out, typed, col, &c);
                goto done;
            }
            const bool directive = sigil == (paren ? '\\' : '@');
            if (directive && Eq(name, "image")) {
                PathCands(opts, typed, kImageExts, &c);
                Offer(out, typed, col, &c);
                goto done;
            }
            if (directive && Eq(name, "video")) {
                PathCands(opts, typed, kVideoExts, &c);
                Offer(out, typed, col, &c);
                goto done;
            }
            if (directive && Eq(name, "import")) {
                PathCands(opts, typed, kImportExts, &c);
                Offer(out, typed, col, &c);
                goto done;
            }
            if (!paren) goto done;
            // Any other parenthesis (prose, a footnote's text): what follows.
        } else {
            free(groups.items);
        }
    }

    // A link's target: `[text|` ...
    {
        const size_t open = RFindChar(before, '[');
        const size_t bar = open == SV_NPOS ? open : FindChar(before, '|', open);
        if (bar != SV_NPOS && FindChar(before, ']', bar) == SV_NPOS) {
            const StrView typed = Tail(before, bar + 1);
            Headings hs = {NULL, 0, 0};
            GetHeadings(doc, lines, n, &hs);
            for (size_t k = 0; k < hs.len; k++) {
                Str t = str_from_cstr("#");
                AppV(&t, V(&hs.items[k].slug));
                Add(&c, V(&t), kNone, MEPML_LSP_KIND_REFERENCE, V(&hs.items[k].title), kNone, kNone);
                str_free(&t);
            }
            HeadingsFree(&hs);
            if (typed.len == 0 || typed.ptr[0] != '#') PathCands(opts, typed, NULL, &c);
            Offer(out, typed, col, &c);
            goto done;
        }
    }

    // A backslash command being typed: \ci -> \cite(, and at the start of
    // a line a directive too: \im -> \image(
    {
        size_t nn = before.len;
        while (nn > 0 && isalpha((unsigned char)before.ptr[nn - 1]) != 0) --nn;
        if (nn > 0 && before.ptr[nn - 1] == '\\') {
            AddVocab(&c, kCommandVocab, COUNT(kCommandVocab), MEPML_LSP_KIND_FUNCTION, "(");
            for (size_t k = 0; k < doc->commands.len; k++) {
                const MepmlUserCommand *uc = &doc->commands.items[k];
                Str sig = STR_INIT, d = STR_INIT;
                CommandSignature(uc, &sig);
                CommandDoc(uc, &d);
                Add(&c, V(&uc->name), kNone, MEPML_LSP_KIND_FUNCTION, V(&sig), V(&d), C("("));
                str_free(&sig);
                str_free(&d);
            }
            for (size_t k = 0; k < c.len; k++) {
                str_clear(&c.items[k].label);
                App(&c.items[k].label, "\\");
                AppV(&c.items[k].label, V(&c.items[k].text));
            }
            if (ind != SV_NPOS && nn - 1 == ind) Directives(&c);
            Offer(out, Tail(before, nn), col, &c);
            goto done;
        }
    }

    // The older `@` spelling at the start of a line: @im -> \image(, the
    // `@` rewritten.
    if (lead.len > 0 && lead.ptr[0] == '@') {
        const StrView typed = Tail(lead, 1);
        bool letters = true;
        for (size_t k = 0; k < typed.len; k++) letters = letters && isalpha((unsigned char)typed.ptr[k]) != 0;
        if (letters) {
            const size_t from = out->len;
            Directives(&c);
            Offer(out, typed, col, &c);
            for (size_t k = from; k < out->len; ++k) {
                // `typed` is all letters, so the item replaces all of it.
                str_insert(&out->items[k].insert_text, 0, C("\\"));
                out->items[k].replace_start = (int)ind;
            }
        }
    }
done:
    CandsFree(&c);
}

// ===========================================================================
// Hover
// ===========================================================================

void mepml_lsp_hover_init(MepmlLspHoverResult *h) { memset(h, 0, sizeof *h); }
void mepml_lsp_hover_free(MepmlLspHoverResult *h) {
    str_free(&h->text);
    mepml_lsp_hover_init(h);
}

static const char *InlineName(MepmlInlineKind k) {
    switch (k) {
        case MEPML_INLINE_BOLD: return "Bold: *text*";
        case MEPML_INLINE_ITALIC: return "Italic: ~text~";
        case MEPML_INLINE_UNDERLINE: return "Underline: _text_";
        case MEPML_INLINE_SUPERSCRIPT: return "Superscript: ^text^";
        case MEPML_INLINE_SUBSCRIPT: return "Subscript: ,,text,,";
        case MEPML_INLINE_SMALL: return "Small text: <text>";
        case MEPML_INLINE_BIG: return "Big text: >text<";
        case MEPML_INLINE_MONO: return "Monospaced: |text| (formatting still works inside)";
        case MEPML_INLINE_HIGHLIGHT: return "Highlighted: =text=";
        case MEPML_INLINE_STRIKE: return "Struck through: -text-";
        case MEPML_INLINE_INSERT: return "Inserted: +text+";
        case MEPML_INLINE_DELETE: return "Deleted: !text!";
        case MEPML_INLINE_VERBATIM: return "Verbatim: `text` (no formatting inside)";
        case MEPML_INLINE_MATH: return "Maths (TeX): $...$ or \\(...\\)";
        case MEPML_INLINE_RAW: return "Raw text: written as it is into the exports named, left out of the rest";
        default: return NULL;
    }
}

static void VocabDoc(const Vocab *v, size_t n, StrView name, Str *out) {
    for (size_t k = 0; k < n; k++)
        if (LowerEqSv(C(v[k].name), name)) {
            App(out, v[k].detail);
            App(out, "\n\n");
            App(out, v[k].doc);
            return;
        }
}

// Hovering a call of `name`.
static void CommandHover(const MepmlDocument *doc, StrView name, Str *out) {
    if (Eq(name, "when") || Eq(name, "otherwise")) {
        VocabDoc(kCommandVocab, COUNT(kCommandVocab), name, out);
        return;
    }
    const MepmlUserCommand *uc = mepml_commands_get(&doc->commands, name);
    if (!uc) {
        App(out, "Unknown command \\");
        AppV(out, name);
        App(out, ": no \\define(");
        AppV(out, name);
        App(out, "(...), ...) for it");
        return;
    }
    CommandSignature(uc, out);
    App(out, "\n\n");
    CommandDoc(uc, out);
}

typedef struct CountCtx {
    StrView key;
    int n;
    int mode;  // 0: links to the slug `key`; 1: cites of `key`; 2: calls of command `key`
} CountCtx;
static void CountVisit(void *ctx, const MepmlBlock *b, const MepmlInline *x) {
    (void)b;
    CountCtx *c = (CountCtx *)ctx;
    if (c->mode == 0) {
        if (x->kind == MEPML_INLINE_LINK && x->arg.len && x->arg.ptr[0] == '#') {
            Str s = STR_INIT;
            mepml_heading_slug(Tail(V(&x->arg), 1), &s);
            if (sv_eq(V(&s), c->key)) ++c->n;
            str_free(&s);
        }
    } else if (c->mode == 1) {
        if ((x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) && sv_eq(V(&x->text), c->key)) ++c->n;
    } else {
        if (x->kind == MEPML_INLINE_COMMAND && sv_eq(V(&x->arg), c->key)) ++c->n;
    }
}

static void Found(MepmlLspHoverResult *h, int line, int cs, int ce, Str *text) {
    h->found = true;
    h->line = line;
    h->col_start = cs;
    h->col_end = ce;
    str_free(&h->text);
    h->text = *text;
    str_init(text);
}

void mepml_lsp_hover(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspHoverResult *h) {
    if (line < 0 || line >= (int)n) return;
    const StrView l = lines[line];
    const MepmlDocument *doc = Analyze(lines, n, opts);
    const MepmlBlock *b = OwnBlockAt(doc, line);
    if (!b) return;
    Str t = STR_INIT;

    const MepmlInline *x = InlineAt(b, line, col);
    if (x) {
        const Pos p = At(b, x->start), q = At(b, x->end);
        const int cs = p.line == line ? p.col : 0, ce = q.line == line ? q.col : Len(l);
        switch (x->kind) {
            case MEPML_INLINE_CITE:
            case MEPML_INLINE_CITEP: {
                const MepmlCitation *cit = mepml_document_citation(doc, V(&x->text));
                if (!cit) {
                    App(&t, "Unknown citation key '");
                    AppV(&t, V(&x->text));
                    App(&t, "'");
                    Found(h, line, cs, ce, &t);
                    return;
                }
                mepml_cite_label(doc, V(&x->text), x->kind == MEPML_INLINE_CITEP, &t);
                App(&t, "\n\n");
                CitationSummary(doc, V(&x->text), &t);
                App(&t, "\n");
                for (size_t k = 0; k < cit->field_order.len; k++) {
                    const StrView f = V(&cit->field_order.items[k]);
                    App(&t, "\n");
                    AppV(&t, f);
                    App(&t, " = ");
                    // (HEAD's fields.at(f): every ordered field has a value.)
                    const Str *v = mepml_fields_get(&cit->fields, f);
                    if (v) AppV(&t, V(v));
                }
                Found(h, line, cs, ce, &t);
                return;
            }
            case MEPML_INLINE_FOOTNOTE:
                App(&t, "Footnote ");
                AppInt(&t, x->number);
                App(&t, "\n\n");
                mepml_inline_plain_text(&x->children, &t);
                Found(h, line, cs, ce, &t);
                return;
            case MEPML_INLINE_LINK: {
                const StrView arg = V(&x->arg);
                App(&t, "Link to ");
                AppV(&t, arg);
                if (arg.len && arg.ptr[0] == '#') {
                    Headings hs = {NULL, 0, 0};
                    GetHeadings(doc, lines, n, &hs);
                    const Heading *hd = HeadingForAnchor(&hs, Tail(arg, 1));
                    if (hd) {
                        App(&t, "\n\nHeading \"");
                        AppV(&t, V(&hd->title));
                        App(&t, "\" (line ");
                        AppInt(&t, hd->line + 1);
                        App(&t, ")");
                    } else {
                        App(&t, "\n\nNo heading has this anchor.");
                    }
                    HeadingsFree(&hs);
                } else if (!IsExternal(arg)) {
                    Str path = STR_INIT;
                    Resolve(opts, FilePart(arg), &path);
                    App(&t, "\n\n");
                    AppV(&t, V(&path));
                    if (opts->check_files && !FileExists(V(&path))) App(&t, " (does not exist)");
                    str_free(&path);
                }
                Found(h, line, cs, ce, &t);
                return;
            }
            case MEPML_INLINE_COLOR: {
                uint32_t rgb = 0;
                if (!mepml_parse_color(V(&x->arg), &rgb)) {
                    App(&t, "Unknown colour '");
                    AppV(&t, V(&x->arg));
                    App(&t, "'");
                    Found(h, line, cs, ce, &t);
                    return;
                }
                char hex[8];
                snprintf(hex, sizeof hex, "#%06x", rgb);
                App(&t, "Colour ");
                AppV(&t, V(&x->arg));
                App(&t, " = ");
                App(&t, hex);
                Found(h, line, cs, ce, &t);
                return;
            }
            case MEPML_INLINE_FONT:
                App(&t, "Font family: ");
                AppV(&t, V(&x->arg));
                Found(h, line, cs, ce, &t);
                return;
            case MEPML_INLINE_FONT_SIZE:
                App(&t, "Font size: ");
                AppV(&t, V(&x->arg));
                App(&t, " pt (body text is 12)");
                Found(h, line, cs, ce, &t);
                return;
            case MEPML_INLINE_MATH:
                App(&t, "Maths (TeX)");
                if (x->alt.len) {
                    App(&t, "\n\nAlt text: ");
                    AppV(&t, V(&x->alt));
                }
                Found(h, line, cs, ce, &t);
                return;
            case MEPML_INLINE_COMMAND:
                CommandHover(doc, V(&x->arg), &t);
                Found(h, line, cs, ce, &t);
                return;
            case MEPML_INLINE_RAW:
                App(&t, "Raw text for: ");
                AppV(&t, V(&x->arg));
                App(&t, "\n\nWritten as it is into those exports, left out of the rest.");
                Found(h, line, cs, ce, &t);
                return;
            default: {
                const char *name = InlineName(x->kind);
                if (name) {
                    App(&t, name);
                    Found(h, line, cs, ce, &t);
                    return;
                }
            }
        }
    }

    const StrView lead = Trim(l);
    const size_t fnb = FirstNotBlank(l, 0);
    const int ind = (int)(fnb == SV_NPOS ? 0 : fnb);
    switch (b->kind) {
        case MEPML_BLOCK_HEADING: {
            if (line != b->line_start) break;
            Str title = STR_INIT, slug = STR_INIT;
            mepml_inline_plain_text(&b->inlines, &title);
            mepml_heading_slug(V(&title), &slug);
            CountCtx cc = {V(&slug), 0, 0};
            ForEachOwnInline(doc, CountVisit, &cc);
            App(&t, "Heading, level ");
            AppInt(&t, b->level);
            App(&t, "\n\nAnchor: #");
            AppV(&t, V(&slug));
            App(&t, "\nLinks to it: ");
            AppInt(&t, cc.n);
            str_free(&title);
            str_free(&slug);
            Found(h, line, 0, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_IMAGE:
        case MEPML_BLOCK_VIDEO:
        case MEPML_BLOCK_IMPORT: {
            if (line != b->line_start) break;
            Str path = STR_INIT;
            Resolve(opts, V(&b->value), &path);
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab),
                     C(b->kind == MEPML_BLOCK_IMAGE ? "image" : b->kind == MEPML_BLOCK_VIDEO ? "video" : "import"), &t);
            App(&t, "\n\n");
            AppV(&t, V(&path));
            if (opts->check_files && !FileExists(V(&path))) App(&t, " (does not exist)");
            str_free(&path);
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_CITATION: {
            if (line != b->line_start) break;
            CountCtx cc = {V(&b->value), 0, 1};
            ForEachOwnInline(doc, CountVisit, &cc);
            App(&t, "Citation '");
            AppV(&t, V(&b->value));
            App(&t, "'\n\n");
            CitationSummary(doc, V(&b->value), &t);
            App(&t, "\n\nCited ");
            AppInt(&t, cc.n);
            App(&t, cc.n == 1 ? " time" : " times");
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_DEFINE: {
            if (line != b->line_start) break;
            if (!mepml_commands_get(&doc->commands, V(&b->keyword))) {
                VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), C("define"), &t);
                Found(h, line, ind, Len(l), &t);
                return;
            }
            CountCtx cc = {V(&b->keyword), 0, 2};
            for (size_t k = 0; k < doc->blocks.len; k++) {
                const MepmlBlock *o = &doc->blocks.items[k];
                if (o->origin.len != 0) continue;
                if (o->kind == MEPML_BLOCK_COMMAND && sv_eq(V(&o->keyword), V(&b->keyword))) ++cc.n;
                ForEachInline(o, CountVisit, &cc);
            }
            CommandHover(doc, V(&b->keyword), &t);
            App(&t, "\n\nCalled ");
            AppInt(&t, cc.n);
            App(&t, cc.n == 1 ? " time" : " times");
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_COMMAND:
            if (line != b->line_start) break;
            CommandHover(doc, V(&b->keyword), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        case MEPML_BLOCK_RAW:
            if (line != b->line_start) break;
            App(&t, "Raw text for: ");
            AppV(&t, V(&b->lang));
            App(&t, "\n\n");
            VocabDoc(kCommandVocab, COUNT(kCommandVocab), C("raw"), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        case MEPML_BLOCK_BIBLIOGRAPHY:
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), C("bibliography"), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        case MEPML_BLOCK_TABLE_OF_CONTENTS:
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), C("toc"), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        case MEPML_BLOCK_ABSTRACT: {
            if (line != b->line_start) break;
            const size_t paras = b->paragraph_starts.len;
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), C("abstract"), &t);
            App(&t, "\n\n");
            str_appendf(&t, "%zu", paras);
            App(&t, paras == 1 ? " paragraph" : " paragraphs");
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_BOX_BEGIN:
        case MEPML_BLOCK_BOX_END: {
            // A box's heading and its extent, from either end.
            const MepmlBlock *begin = b;
            int end_line = b->box_closed ? b->line_end : -1;
            struct {
                const MepmlBlock **items;
                size_t len;
                size_t cap;
            } open = {NULL, 0, 0};
            for (size_t k = 0; k < doc->blocks.len; k++) {
                const MepmlBlock *o = &doc->blocks.items[k];
                if (o->origin.len != 0) continue;
                if (o->kind == MEPML_BLOCK_BOX_BEGIN && !o->box_closed) array_push(&open, o);
                if (o->kind == MEPML_BLOCK_BOX_END && open.len > 0) {
                    if (o == b) begin = array_last(&open);
                    if (array_last(&open) == b) end_line = o->line_end;
                    open.len--;
                }
            }
            array_free(&open);
            if (b->kind == MEPML_BLOCK_BOX_END) end_line = b->line_end;
            mepml_box_heading(begin, &t);
            if (end_line >= 0) {
                App(&t, "\n\nLines ");
                AppInt(&t, begin->line_start + 1);
                App(&t, "-");
                AppInt(&t, end_line + 1);
            } else {
                App(&t, "\n\nNot closed: end it with a line holding just )");
            }
            App(&t, "\n\n");
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), V(&begin->keyword), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_LAYOUT_BEGIN:
        case MEPML_BLOCK_LAYOUT_END:
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), V(&b->keyword), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        case MEPML_BLOCK_SLIDE_BEGIN:
        case MEPML_BLOCK_SLIDE_END: {
            App(&t, "Slide ");
            AppInt(&t, b->level);
            MepmlSlides sl = {NULL, 0, 0};
            mepml_slides(doc, (int)n, &sl);
            for (size_t k = 0; k < sl.len; k++)
                if (sl.items[k].number == b->level) {
                    if (sl.items[k].title.len) {
                        App(&t, ": ");
                        AppV(&t, V(&sl.items[k].title));
                    }
                    App(&t, "\n\nLines ");
                    AppInt(&t, sl.items[k].line_start + 1);
                    App(&t, "-");
                    AppInt(&t, sl.items[k].line_end + 1);
                }
            mepml_slides_free(&sl);
            App(&t, "\n\n");
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), C("slide"), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_META: {
            if (LowerEq(V(&b->keyword), "import")) {
                // As the expander resolves it, so it matches the blocks' origin.
                Str path = STR_INIT;
                if (opts->doc_path.len == 0) AppV(&path, Trim(V(&b->value)));
                else mepml_resolve_path(opts->doc_path, Trim(V(&b->value)), &path);
                VocabDoc(kMetaVocab, COUNT(kMetaVocab), C("import"), &t);
                App(&t, "\n\n");
                AppV(&t, V(&path));
                if (opts->check_files && !FileExists(V(&path))) {
                    App(&t, " (does not exist)");
                    str_free(&path);
                    Found(h, line, ind, Len(l), &t);
                    return;
                }
                // What it brings: its blocks follow this line in doc.blocks.
                int blocks = 0;
                StrMap cites;
                strmap_init(&cites, 1);
                for (size_t k = 0; k < doc->blocks.len; k++) {
                    const MepmlBlock *o = &doc->blocks.items[k];
                    if (!sv_eq(V(&o->origin), V(&path))) continue;
                    bool added;
                    if (o->kind == MEPML_BLOCK_CITATION) strmap_put(&cites, V(&o->value), &added);
                    else if (o->kind != MEPML_BLOCK_META && o->kind != MEPML_BLOCK_COMMENT) ++blocks;
                }
                StrList opts_here = STRLIST_INIT;
                StrList lines_of = STRLIST_INIT;
                if (opts->check_files && ReadFileLines(V(&path), &lines_of)) {
                    StrView *lv = (StrView *)xcalloc(lines_of.len ? lines_of.len : 1, sizeof *lv);
                    for (size_t k = 0; k < lines_of.len; k++) lv[k] = V(&lines_of.items[k]);
                    MepmlDocument idoc;
                    mepml_document_init(&idoc);
                    mepml_parse(lv, lines_of.len, false, &idoc);
                    for (size_t k = 0; k < idoc.options.len; k++) {
                        const MepmlOption *o = &idoc.options.items[k];
                        const MepmlOption *mine = mepml_document_find_option(doc, V(&o->name));
                        Str e = str_from(V(&o->name));
                        App(&e, " = ");
                        AppV(&e, V(&o->value.s));
                        if (mine && !sv_eq(V(&mine->value.s), V(&o->value.s))) App(&e, " (overridden here)");
                        strlist_push(&opts_here, V(&e));
                        str_free(&e);
                    }
                    mepml_document_free(&idoc);
                    free(lv);
                }
                strlist_free(&lines_of);
                if (opts_here.len > 0) {
                    App(&t, "\n\nOptions:");
                    for (size_t k = 0; k < opts_here.len; k++) {
                        App(&t, "\n  ");
                        AppV(&t, V(&opts_here.items[k]));
                    }
                }
                strlist_free(&opts_here);
                const size_t ncites = strmap_len(&cites);
                strmap_free(&cites);
                App(&t, "\n\nContent: ");
                AppInt(&t, blocks);
                App(&t, blocks == 1 ? " block" : " blocks");
                App(&t, ", ");
                str_appendf(&t, "%zu", ncites);
                App(&t, ncites == 1 ? " citation" : " citations");
                str_free(&path);
                Found(h, line, ind, Len(l), &t);
                return;
            }
            VocabDoc(kMetaVocab, COUNT(kMetaVocab), V(&b->keyword), &t);
            if (LowerEq(V(&b->keyword), "option") && b->options.len > 0) {
                const MepmlValue *v = &b->options.items[0].value;
                App(&t, "\n\n");
                AppV(&t, V(&b->options.items[0].name));
                App(&t, " is ");
                App(&t, v->kind == MEPML_VALUE_INT ? "an integer" : v->kind == MEPML_VALUE_DOUBLE ? "a decimal" : "a string");
            }
            if (t.len == 0) {
                App(&t, "Document metadata: ");
                AppV(&t, V(&b->keyword));
                App(&t, " = ");
                AppV(&t, V(&b->value));
            }
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_CODE: {
            if (line >= b->code_line_start && line <= b->code_line_end) break;  // the code is its own language's
            App(&t, "Code block");
            if (b->lang.len == 0) {
                App(&t, " (no language: it cannot run)");
            } else {
                App(&t, ": ");
                AppV(&t, V(&b->lang));
            }
            for (size_t k = 0; k < b->options.len; k++) {
                App(&t, "\n");
                AppV(&t, V(&b->options.items[k].name));
                App(&t, " = ");
                AppV(&t, V(&b->options.items[k].value.s));
            }
            const StrView lang = V(&b->lang);
            bool in_terminal = LowerEq(lang, "exec") || LowerEq(lang, "executable");
            bool in_window = LowerEq(lang, "exec-gui") || LowerEq(lang, "gui");
            bool on_web = false;
            for (size_t k = 0; k < b->options.len; k++) {
                const StrView nm = V(&b->options.items[k].name), v = V(&b->options.items[k].value.s);
                const bool res = LowerEq(nm, "results") || LowerEq(nm, "output");
                if (res && (LowerEq(v, "exec") || LowerEq(v, "terminal"))) in_terminal = true;
                if (res && LowerEq(v, "exec-gui")) in_window = true;
                if (res && (LowerEq(v, "web") || LowerEq(v, "app"))) on_web = true;
            }
            if (on_web)
                App(&t, LowerEq(lang, "html")
                            ? "\n\nA web page: C-c C-c opens it in a browser window inside its results (a click types into it, "
                              "C-c C-k stops it, keeping its picture). An HTML export embeds the page itself."
                            : "\n\nA web app: C-c C-c runs it and opens the first http address it prints in a browser window inside "
                              "its results (a click types into it, C-c C-k stops it and the server, keeping its picture).");
            else if (in_window)
                App(&t, "\n\nC-c C-c runs it and shows its window inside its results: Enter or a click types into it, Ctrl-\\ returns, "
                        "C-c C-k stops it. Its last picture (and what it printed) is kept as the results.");
            else if (in_terminal)
                App(&t, "\n\nC-c C-c runs it in a terminal inside its results: Enter types into it, Ctrl-\\ Ctrl-N returns, C-c C-k stops it. "
                        "Its final screen is kept as the results.");
            else
                App(&t, "\n\nRun it with C-c C-c; its output is written between // result_begin: and // result_end.");
            Found(h, line, ind, Len(l), &t);
            return;
        }
        case MEPML_BLOCK_CALLOUT:
            if (line == b->line_start) {
                App(&t, "Callout: ");
                AppV(&t, V(&b->keyword));
                Found(h, line, ind, Len(l), &t);
                return;
            }
            break;
        default: break;
    }
    static const char *const kNames[] = {"caption", "alttext"};
    for (size_t k = 0; k < 2; k++) {
        if ((lead.len >= 1 && lead.ptr[0] == '\\' && sv_starts_with(Tail(lead, 1), C(kNames[k]))) ||
            (lead.len >= 1 && lead.ptr[0] == '@' && sv_starts_with(Tail(lead, 1), C(kNames[k])))) {
            VocabDoc(kDirectiveVocab, COUNT(kDirectiveVocab), C(kNames[k]), &t);
            Found(h, line, ind, Len(l), &t);
            return;
        }
    }
    str_free(&t);
}

// ===========================================================================
// Definition, references, rename
// ===========================================================================

void mepml_lsp_loc_init(MepmlLspLoc *l) { memset(l, 0, sizeof *l); }
void mepml_lsp_loc_free(MepmlLspLoc *l) {
    str_free(&l->path);
    mepml_lsp_loc_init(l);
}
void mepml_lsp_ref_set_init(MepmlLspRefSet *s) { memset(s, 0, sizeof *s); }
void mepml_lsp_ref_set_free(MepmlLspRefSet *s) {
    array_free(&s->refs);
    str_free(&s->rename_blocked_reason);
    mepml_lsp_ref_set_init(s);
}
void mepml_lsp_edits_free(MepmlLspEdits *l) {
    for (size_t k = 0; k < l->len; k++) str_free(&l->items[k].new_text);
    array_free(l);
}

// What the cursor is on, for the reference machinery.
typedef enum TargetKind { TARGET_NONE, TARGET_CITATION, TARGET_HEADING } TargetKind;
typedef struct Target {
    TargetKind kind;
    Str key;  // citation key / heading slug
} Target;

static Target TargetAt(const MepmlDocument *doc, const StrView *lines, size_t n, int line, int col) {
    Target t = {TARGET_NONE, STR_INIT};
    const MepmlBlock *b = OwnBlockAt(doc, line);
    if (!b) return t;
    const MepmlInline *x = InlineAt(b, line, col);
    if (x) {
        if (x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) {
            t.kind = TARGET_CITATION;
            str_set(&t.key, V(&x->text));
            return t;
        }
        if (x->kind == MEPML_INLINE_LINK && x->arg.len && x->arg.ptr[0] == '#') {
            Headings hs = {NULL, 0, 0};
            GetHeadings(doc, lines, n, &hs);
            const Heading *h = HeadingForAnchor(&hs, Tail(V(&x->arg), 1));
            if (h) {
                t.kind = TARGET_HEADING;
                str_set(&t.key, V(&h->slug));
            }
            HeadingsFree(&hs);
            if (t.kind != TARGET_NONE) return t;
        }
    }
    if (b->kind == MEPML_BLOCK_CITATION && line == b->line_start) {
        t.kind = TARGET_CITATION;
        str_set(&t.key, V(&b->value));
        return t;
    }
    if (b->kind == MEPML_BLOCK_HEADING && line == b->line_start) {
        Str title = STR_INIT;
        mepml_inline_plain_text(&b->inlines, &title);
        t.kind = TARGET_HEADING;
        mepml_heading_slug(V(&title), &t.key);
        str_free(&title);
    }
    return t;
}

void mepml_lsp_definition(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspLoc *loc) {
    if (line < 0 || line >= (int)n) return;
    const MepmlDocument *doc = Analyze(lines, n, opts);
    const MepmlBlock *b = OwnBlockAt(doc, line);
    if (!b) return;
    const MepmlInline *x = InlineAt(b, line, col);
    if (x) {
        if (x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) {
            CitationDefs defs = {NULL, 0, 0};
            GetCitationDefs(doc, lines, n, &defs);
            for (size_t k = 0; k < defs.len; k++) {
                const CitationDef *c = &defs.items[k];
                if (!sv_eq(c->key, V(&x->text))) continue;
                loc->found = true;
                str_set(&loc->path, c->origin);
                loc->line = c->line;
                loc->col_start = c->col_start;
                loc->col_end = c->col_end;
                break;
            }
            array_free(&defs);
            return;
        }
        if (x->kind == MEPML_INLINE_LINK) {
            const StrView arg = V(&x->arg);
            if (arg.len && arg.ptr[0] == '#') {
                Headings hs = {NULL, 0, 0};
                GetHeadings(doc, lines, n, &hs);
                const Heading *h = HeadingForAnchor(&hs, Tail(arg, 1));
                if (h) {
                    loc->found = true;
                    loc->line = h->line;
                    loc->col_start = h->title_col;
                    loc->col_end = h->title_end;
                }
                HeadingsFree(&hs);
                return;
            }
            if (!IsExternal(arg) && FilePart(arg).len > 0) {
                loc->found = true;
                str_clear(&loc->path);
                Resolve(opts, FilePart(arg), &loc->path);
                return;
            }
            return;
        }
    }
    if (b->kind == MEPML_BLOCK_META && LowerEq(V(&b->keyword), "import") && Trim(V(&b->value)).len > 0) {
        loc->found = true;
        str_clear(&loc->path);
        Resolve(opts, Trim(V(&b->value)), &loc->path);
        return;
    }
    if ((b->kind == MEPML_BLOCK_IMAGE || b->kind == MEPML_BLOCK_VIDEO || b->kind == MEPML_BLOCK_IMPORT) && line == b->line_start &&
        b->value.len > 0) {
        loc->found = true;
        str_clear(&loc->path);
        Resolve(opts, V(&b->value), &loc->path);
        return;
    }
    if (b->kind == MEPML_BLOCK_CODE) {
        for (size_t k = 0; k < b->result_images.len; k++) {
            if (b->result_images.items[k].line != line) continue;
            loc->found = true;
            str_clear(&loc->path);
            Resolve(opts, V(&b->result_images.items[k].text), &loc->path);
            return;
        }
    }
}

static int CmpRef(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const MepmlLspRef *a = (const MepmlLspRef *)pa, *b = (const MepmlLspRef *)pb;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return a->col_start < b->col_start ? -1 : a->col_start > b->col_start ? 1 : 0;
}

typedef struct RefCtx {
    StrView key;
    MepmlLspRefSet *set;
    bool heading;
} RefCtx;
static void RefVisit(void *ctx, const MepmlBlock *b, const MepmlInline *x) {
    RefCtx *c = (RefCtx *)ctx;
    if (!c->heading) {
        if ((x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) && sv_eq(V(&x->text), c->key)) {
            const KeyRange r = CiteKeyRange(b, x);
            const MepmlLspRef ref = {r.line, r.col_start, r.col_end, false};
            array_push(&c->set->refs, ref);
        }
    } else if (x->kind == MEPML_INLINE_LINK && x->arg.len && x->arg.ptr[0] == '#') {
        Str s = STR_INIT;
        mepml_heading_slug(Tail(V(&x->arg), 1), &s);
        if (sv_eq(V(&s), c->key)) {
            const KeyRange r = LinkUrlRange(b, x);
            const MepmlLspRef ref = {r.line, r.col_start, r.col_end, false};
            array_push(&c->set->refs, ref);
        }
        str_free(&s);
    }
}

void mepml_lsp_references(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspRefSet *set) {
    if (line < 0 || line >= (int)n) return;
    const MepmlDocument *doc = Analyze(lines, n, opts);
    Target t = TargetAt(doc, lines, n, line, col);
    if (t.kind == TARGET_NONE) {
        str_free(&t.key);
        return;
    }
    set->found = true;
    if (t.kind == TARGET_CITATION) {
        CitationDefs defs = {NULL, 0, 0};
        GetCitationDefs(doc, lines, n, &defs);
        for (size_t k = 0; k < defs.len; k++) {
            const CitationDef *c = &defs.items[k];
            if (!sv_eq(c->key, V(&t.key))) continue;
            if (c->origin.len == 0) {
                const MepmlLspRef ref = {c->line, c->col_start, c->col_end, true};
                array_push(&set->refs, ref);
            } else {
                str_clear(&set->rename_blocked_reason);
                App(&set->rename_blocked_reason, "'");
                AppV(&set->rename_blocked_reason, V(&t.key));
                App(&set->rename_blocked_reason, "' is defined in ");
                AppV(&set->rename_blocked_reason, c->origin);
            }
        }
        array_free(&defs);
        RefCtx rc = {V(&t.key), set, false};
        ForEachOwnInline(doc, RefVisit, &rc);
    } else {
        set->is_heading = true;
        Headings hs = {NULL, 0, 0};
        GetHeadings(doc, lines, n, &hs);
        for (size_t k = 0; k < hs.len; k++)
            if (sv_eq(V(&hs.items[k].slug), V(&t.key))) {
                const MepmlLspRef ref = {hs.items[k].line, hs.items[k].title_col, hs.items[k].title_end, true};
                array_push(&set->refs, ref);
            }
        HeadingsFree(&hs);
        RefCtx rc = {V(&t.key), set, true};
        ForEachOwnInline(doc, RefVisit, &rc);
        size_t defs = 0;
        for (size_t k = 0; k < set->refs.len; k++)
            if (set->refs.items[k].is_definition) defs++;
        if (set->refs.len > 1 && defs > 1) {
            str_clear(&set->rename_blocked_reason);
            App(&set->rename_blocked_reason, "more than one heading has the anchor #");
            AppV(&set->rename_blocked_reason, V(&t.key));
        }
    }
    str_free(&t.key);
    sort_like_std(set->refs.items, set->refs.len, sizeof(MepmlLspRef), CmpRef, NULL);
}

void mepml_lsp_rename(const StrView *lines, size_t n, int line, int col, StrView new_name, const MepmlLspOpts *opts,
                      Str *error, MepmlLspEdits *out) {
    MepmlLspRefSet set;
    mepml_lsp_ref_set_init(&set);
    mepml_lsp_references(lines, n, line, col, opts, &set);
    const char *why = NULL;
    Str whys = STR_INIT;
    const StrView name = Trim(new_name);
    if (!set.found || set.refs.len == 0) {
        why = "Nothing to rename here";
    } else if (set.rename_blocked_reason.len > 0) {
        App(&whys, "Cannot rename: ");
        AppV(&whys, V(&set.rename_blocked_reason));
    } else if (name.len == 0) {
        why = "The new name is empty";
    } else if (!set.is_heading) {
        for (size_t k = 0; k < name.len; k++) {
            const char c = name.ptr[k];
            if (isspace((unsigned char)c) != 0 || c == '{' || c == '}' || c == ',') {
                why = "A citation key cannot contain spaces, braces or commas";
                break;
            }
        }
    }
    if (why || whys.len) {
        if (error) {
            str_clear(error);
            if (why) App(error, why);
            else AppV(error, V(&whys));
        }
        str_free(&whys);
        mepml_lsp_ref_set_free(&set);
        return;
    }
    Str slug = STR_INIT;
    if (set.is_heading) {
        App(&slug, "#");
        mepml_heading_slug(name, &slug);
    }
    for (size_t k = 0; k < set.refs.len; k++) {
        const MepmlLspRef *r = &set.refs.items[k];
        MepmlLspEdit e;
        e.start_line = e.end_line = r->line;
        e.start_col = r->col_start;
        e.end_col = r->col_end;
        // A heading's title takes the new name; each link to it, the new
        // name's anchor.
        e.new_text = str_from(set.is_heading && !r->is_definition ? V(&slug) : name);
        array_push(out, e);
    }
    str_free(&slug);
    mepml_lsp_ref_set_free(&set);
}

// ===========================================================================
// Symbols and folds
// ===========================================================================

void mepml_lsp_syms_free(MepmlLspSyms *l) {
    for (size_t k = 0; k < l->len; k++) {
        str_free(&l->items[k].name);
        str_free(&l->items[k].detail);
    }
    array_free(l);
}

typedef struct SymState {
    MepmlLspSyms *out;
    size_t from;
    MepmlInts open;  // indices (into out, from `from`) of the headings enclosing the current line, by depth
    const StrView *lines;
} SymState;
static void CloseTo(SymState *st, int level, int before_line) {
    while (st->open.len > 0 && st->out->items[st->from + (size_t)array_last(&st->open)].line_start >= 0) {
        MepmlLspSym *s = &st->out->items[st->from + (size_t)array_last(&st->open)];
        const int lvl = atoi(str_cstr(&s->detail) + 1);
        if (lvl < level) break;
        int end = before_line - 1;
        while (end > s->line_start && Trim(st->lines[end]).len == 0) --end;
        s->line_end = MaxI(s->line_start, end);
        st->open.len--;
    }
}

void mepml_lsp_symbols(const StrView *lines, size_t n, MepmlLspSyms *out) {
    const MepmlDocument *doc = ParsePlain(lines, n);
    StrList labels = STRLIST_INIT;
    mepml_block_labels(doc, &labels);
    MepmlSlides slides = {NULL, 0, 0};
    mepml_slides(doc, (int)n, &slides);
    // Each box's last line: its closing `)`, or its own for one closed there.
    int *box_end = (int *)xmalloc((doc->blocks.len ? doc->blocks.len : 1) * sizeof(int));
    bool *has_end = (bool *)xcalloc(doc->blocks.len ? doc->blocks.len : 1, sizeof(bool));
    {
        MepmlSizes open = {NULL, 0, 0};
        for (size_t k = 0; k < doc->blocks.len; k++) {
            const MepmlBlock *b = &doc->blocks.items[k];
            if (b->kind == MEPML_BLOCK_BOX_BEGIN && b->box_closed) {
                box_end[k] = b->line_end;
                has_end[k] = true;
            } else if (b->kind == MEPML_BLOCK_BOX_BEGIN) {
                array_push(&open, k);
            } else if (b->kind == MEPML_BLOCK_BOX_END && open.len > 0) {
                box_end[array_last(&open)] = b->line_end;
                has_end[array_last(&open)] = true;
                open.len--;
            }
        }
        free(open.items);
    }
    SymState st = {out, out->len, {NULL, 0, 0}, lines};
    const int nn = (int)n;
    for (size_t i = 0; i < doc->blocks.len; ++i) {
        const MepmlBlock *b = &doc->blocks.items[i];
        MepmlLspSym s;
        memset(&s, 0, sizeof s);
        s.kind = MEPML_LSP_SYM_STRUCT;
        s.parent = -1;
        if (b->kind == MEPML_BLOCK_HEADING) {
            CloseTo(&st, b->level, b->line_start);
            mepml_inline_plain_text(&b->inlines, &s.name);
            if (s.name.len == 0) App(&s.name, "(untitled)");
            App(&s.detail, "h");
            AppInt(&s.detail, b->level);
            s.kind = MEPML_LSP_SYM_STRUCT;
            s.line_start = b->line_start;
            s.line_end = nn - 1;
            s.sel_line = b->line_start;
            s.sel_col_start = mepml_line_heading_markup_len(lines[b->line_start]);
            s.sel_col_end = Len(lines[b->line_start]);
            s.parent = st.open.len == 0 ? -1 : array_last(&st.open);
            array_push(out, s);
            array_push(&st.open, (int)(out->len - st.from) - 1);
            continue;
        }
        s.line_start = b->line_start;
        s.line_end = b->line_end;
        s.sel_line = b->line_start;
        s.sel_col_start = 0;
        s.sel_col_end = Len(lines[b->line_start]);
        s.parent = st.open.len == 0 ? -1 : array_last(&st.open);
        const StrView label = i < labels.len ? V(&labels.items[i]) : sv_make("", 0);
        if (b->kind == MEPML_BLOCK_CODE) {
            s.kind = MEPML_LSP_SYM_FUNCTION;
            if (b->caption.len == 0) {
                AppV(&s.name, b->lang.len == 0 ? C("code") : V(&b->lang));
                App(&s.name, " block");
            } else {
                AppV(&s.name, V(&b->caption));
            }
            AppV(&s.detail, label.len == 0 ? V(&b->lang) : label);
            if (b->code_line_start > 0) s.sel_line = b->code_line_start - 1;  // the fence
            s.sel_col_end = Len(lines[s.sel_line]);
        } else if (b->kind == MEPML_BLOCK_IMAGE || b->kind == MEPML_BLOCK_VIDEO) {
            s.kind = MEPML_LSP_SYM_OBJECT;
            AppV(&s.name, b->caption.len == 0 ? V(&b->value) : V(&b->caption));
            AppV(&s.detail, label.len == 0 ? C(b->kind == MEPML_BLOCK_VIDEO ? "video" : "figure") : label);
        } else if (b->kind == MEPML_BLOCK_SVG || b->kind == MEPML_BLOCK_HTML) {
            s.kind = MEPML_LSP_SYM_OBJECT;
            if (b->caption.len == 0) {
                App(&s.name, "<");
                AppV(&s.name, V(&b->keyword));
                App(&s.name, ">");
            } else {
                AppV(&s.name, V(&b->caption));
            }
            AppV(&s.detail, label.len == 0 ? C(b->kind == MEPML_BLOCK_SVG ? "svg" : "html") : label);
        } else if (b->kind == MEPML_BLOCK_TABLE) {
            s.kind = MEPML_LSP_SYM_ARRAY;
            AppV(&s.name, b->caption.len == 0 ? C("table") : V(&b->caption));
            AppV(&s.detail, label.len == 0 ? C("table") : label);
        } else if (b->kind == MEPML_BLOCK_CITATION) {
            s.kind = MEPML_LSP_SYM_KEY;
            AppV(&s.name, V(&b->value));
            App(&s.detail, "citation");
        } else if (b->kind == MEPML_BLOCK_ABSTRACT) {
            s.kind = MEPML_LSP_SYM_NAMESPACE;
            App(&s.name, "Abstract");
            App(&s.detail, "abstract");
        } else if (b->kind == MEPML_BLOCK_BOX_BEGIN) {
            s.kind = MEPML_LSP_SYM_OBJECT;
            mepml_box_heading(b, &s.name);
            AppV(&s.detail, V(&b->keyword));
            if (has_end[i]) s.line_end = box_end[i];
        } else if (b->kind == MEPML_BLOCK_SLIDE_BEGIN) {
            s.kind = MEPML_LSP_SYM_NAMESPACE;
            App(&s.name, "Slide ");
            AppInt(&s.name, b->level);
            App(&s.detail, "slide");
            for (size_t k = 0; k < slides.len; k++)
                if (slides.items[k].number == b->level) {
                    if (slides.items[k].title.len) {
                        App(&s.name, ": ");
                        AppV(&s.name, V(&slides.items[k].title));
                    }
                    s.line_end = slides.items[k].line_end;
                }
        } else {
            str_free(&s.name);
            str_free(&s.detail);
            continue;
        }
        array_push(out, s);
    }
    CloseTo(&st, 1, nn);
    free(st.open.items);
    free(box_end);
    free(has_end);
    mepml_slides_free(&slides);
    strlist_free(&labels);
}

static void AddFold(MepmlLspFoldList *out, int a, int b, const char *kind) {
    if (b > a) {
        const MepmlLspFoldRange f = {a, b, kind};
        array_push(out, f);
    }
}
static int CmpFold(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const MepmlLspFoldRange *a = (const MepmlLspFoldRange *)pa, *b = (const MepmlLspFoldRange *)pb;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return a->end_line > b->end_line ? -1 : a->end_line < b->end_line ? 1 : 0;
}

void mepml_lsp_folds(const StrView *lines, size_t n, MepmlLspFoldList *out) {
    const MepmlDocument *doc = ParsePlain(lines, n);
    const int nn = (int)n;
    const size_t from = out->len;
    MepmlSizes heads = {NULL, 0, 0};
    for (size_t k = 0; k < doc->blocks.len; k++)
        if (doc->blocks.items[k].kind == MEPML_BLOCK_HEADING) array_push(&heads, k);
    for (size_t k = 0; k < heads.len; ++k) {
        const MepmlBlock *hk = &doc->blocks.items[heads.items[k]];
        int end = nn - 1;
        for (size_t j = k + 1; j < heads.len; ++j) {
            const MepmlBlock *hj = &doc->blocks.items[heads.items[j]];
            if (hj->level <= hk->level) {
                end = hj->line_start - 1;
                break;
            }
        }
        while (end > hk->line_start && Trim(lines[end]).len == 0) --end;
        AddFold(out, hk->line_start, end, "");
    }
    free(heads.items);
    // Document headers: runs of `//?` lines on consecutive rows.
    int run_start = -1, run_end = -1;
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->kind != MEPML_BLOCK_META) continue;
        if (run_end >= 0 && b->line_start == run_end + 1) {
            run_end = b->line_end;
        } else {
            if (run_start >= 0) AddFold(out, run_start, run_end, "");
            run_start = b->line_start;
            run_end = b->line_end;
        }
    }
    if (run_start >= 0) AddFold(out, run_start, run_end, "");
    {
        MepmlSlides sl = {NULL, 0, 0};
        mepml_slides(doc, nn, &sl);
        for (size_t k = 0; k < sl.len; k++) AddFold(out, sl.items[k].line_start, sl.items[k].line_end, "");
        mepml_slides_free(&sl);
    }
    {
        struct {
            const MepmlBlock **items;
            size_t len;
            size_t cap;
        } open = {NULL, 0, 0};  // boxes and columns
        for (size_t k = 0; k < doc->blocks.len; k++) {
            const MepmlBlock *b = &doc->blocks.items[k];
            if (b->kind == MEPML_BLOCK_BOX_BEGIN && b->box_closed) AddFold(out, b->line_start, b->line_end, "");
            else if (b->kind == MEPML_BLOCK_BOX_BEGIN || b->kind == MEPML_BLOCK_LAYOUT_BEGIN) array_push(&open, b);
            else if ((b->kind == MEPML_BLOCK_BOX_END || b->kind == MEPML_BLOCK_LAYOUT_END) && open.len > 0) {
                AddFold(out, array_last(&open)->line_start, b->line_end, "");
                open.len--;
            }
        }
        array_free(&open);
    }
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->kind == MEPML_BLOCK_COMMENT) AddFold(out, b->line_start, b->line_end, "comment");
        else if (b->kind == MEPML_BLOCK_CODE && b->result_line_start >= 0) {
            // The code and its results fold separately, as in the editor.
            AddFold(out, b->line_start, b->result_line_start - 1, "");
            AddFold(out, b->result_line_start, b->result_line_end, "");
        } else if (b->kind == MEPML_BLOCK_CODE || b->kind == MEPML_BLOCK_CITATION || b->kind == MEPML_BLOCK_MATH_BLOCK ||
                   b->kind == MEPML_BLOCK_TABLE || b->kind == MEPML_BLOCK_LIST || b->kind == MEPML_BLOCK_ABSTRACT ||
                   b->kind == MEPML_BLOCK_SVG || b->kind == MEPML_BLOCK_HTML)
            AddFold(out, b->line_start, b->line_end, "");
    }
    sort_like_std(out->items + from, out->len - from, sizeof(MepmlLspFoldRange), CmpFold, NULL);
}

// ===========================================================================
// Formatting and code actions
// ===========================================================================

// A table laid out with its pipes lined up, one string per source line
// (the separator row included), plus the lines it replaces.
typedef struct TableLayout {
    int first_line, last_line;
    StrList lines;
} TableLayout;

// (line, text), sorted by line: std::map<int, std::string>.
typedef struct LineText {
    int line;
    Str text;
} LineText;
typedef struct ByLine {
    LineText *items;
    size_t len;
    size_t cap;
} ByLine;
static void ByLineSet(ByLine *m, int line, Str *text) {
    size_t lo = 0, hi = m->len;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (m->items[mid].line < line) lo = mid + 1;
        else hi = mid;
    }
    if (lo < m->len && m->items[lo].line == line) {
        str_free(&m->items[lo].text);
        m->items[lo].text = *text;
    } else {
        const LineText lt = {line, *text};
        array_insert(m, lo, lt);
    }
    str_init(text);
}
static void ByLineFree(ByLine *m) {
    for (size_t k = 0; k < m->len; k++) str_free(&m->items[k].text);
    array_free(m);
}

static MepmlAlign AlignOf(const MepmlBlock *b, size_t c) { return c < b->aligns.len ? b->aligns.items[c] : MEPML_ALIGN_DEFAULT; }
static void Spaces(Str *s, int n) {
    for (int k = 0; k < n; k++) str_push(s, ' ');
}

static TableLayout LayOutTable(const MepmlBlock *b, const StrView *src) {
    TableLayout t = {-1, -1, STRLIST_INIT};
    size_t cols = 0;
    for (size_t r = 0; r < b->rows.len; r++)
        if (b->rows.items[r].len > cols) cols = b->rows.items[r].len;
    if (cols == 0) return t;
    // Cell text by row, and which source line each row is.
    const size_t nrows = b->rows.len;
    StrView *cells = (StrView *)xcalloc(nrows * cols, sizeof(StrView));
    int *row_lines = (int *)xcalloc(nrows ? nrows : 1, sizeof(int));
    for (size_t r = 0; r < nrows; r++) {
        const MepmlTableRow *row = &b->rows.items[r];
        for (size_t c = 0; c < row->len; c++)
            cells[r * cols + c] = Trim(Sub(V(&b->text), (size_t)row->items[c].start, (size_t)(row->items[c].end - row->items[c].start)));
        row_lines[r] = row->len == 0 ? -1 : At(b, row->items[0].start).line;
    }
    int *width = (int *)xmalloc(cols * sizeof(int));
    for (size_t c = 0; c < cols; c++) width[c] = 3;
    for (size_t r = 0; r < nrows; r++)
        for (size_t c = 0; c < cols; ++c) width[c] = MaxI(width[c], Codepoints(cells[r * cols + c]));
    Str sep = str_from_cstr("|");
    for (size_t c = 0; c < cols; ++c) {
        const MepmlAlign a = AlignOf(b, c);
        const int w = width[c];
        App(&sep, " ");
        if (a == MEPML_ALIGN_LEFT || a == MEPML_ALIGN_CENTER) App(&sep, ":");
        const int dashes = w - ((a == MEPML_ALIGN_LEFT || a == MEPML_ALIGN_RIGHT) ? 1 : a == MEPML_ALIGN_CENTER ? 2 : 0);
        for (int k = 0; k < dashes; k++) str_push(&sep, '-');
        if (a == MEPML_ALIGN_RIGHT || a == MEPML_ALIGN_CENTER) App(&sep, ":");
        App(&sep, " |");
    }
    // Rows in source order, the separator at its own line.
    ByLine by_line = {NULL, 0, 0};
    bool bad = false;
    for (size_t r = 0; r < nrows && !bad; ++r) {
        if (row_lines[r] < 0) {
            bad = true;
            break;
        }
        const StrView orig = src[row_lines[r]];
        const size_t fnb = FirstNotBlank(orig, 0);
        Str o = str_from(fnb == SV_NPOS ? orig : Sub(orig, 0, fnb));
        App(&o, "|");
        for (size_t c = 0; c < cols; ++c) {
            const StrView s = cells[r * cols + c];
            const int room = width[c] - Codepoints(s);
            App(&o, " ");
            switch (AlignOf(b, c)) {
                case MEPML_ALIGN_RIGHT:
                    Spaces(&o, room);
                    AppV(&o, s);
                    break;
                case MEPML_ALIGN_CENTER:
                    Spaces(&o, room / 2);
                    AppV(&o, s);
                    Spaces(&o, room - room / 2);
                    break;
                default:
                    AppV(&o, s);
                    Spaces(&o, room);
                    break;
            }
            App(&o, " |");
        }
        ByLineSet(&by_line, row_lines[r], &o);
    }
    if (!bad && b->separator_line >= 0) {
        const StrView orig = src[b->separator_line];
        const size_t fnb = FirstNotBlank(orig, 0);
        Str o = str_from(fnb == SV_NPOS ? orig : Sub(orig, 0, fnb));
        AppV(&o, V(&sep));
        ByLineSet(&by_line, b->separator_line, &o);
    }
    if (!bad) {
        t.first_line = by_line.items[0].line;
        t.last_line = by_line.items[by_line.len - 1].line;
        size_t k = 0;
        for (int ln = t.first_line; ln <= t.last_line; ++ln) {
            if (k >= by_line.len || by_line.items[k].line != ln) {  // a gap inside the table: leave it alone
                bad = true;
                break;
            }
            strlist_push(&t.lines, V(&by_line.items[k].text));
            k++;
        }
    }
    if (bad) {
        strlist_free(&t.lines);
        t.first_line = t.last_line = -1;
    }
    ByLineFree(&by_line);
    str_free(&sep);
    free(width);
    free(row_lines);
    free(cells);
    return t;
}

// The edit that replaces a table's lines with its laid-out form, or none.
static bool TableEdit(const MepmlBlock *b, const StrView *lines, MepmlLspEdit *edit) {
    TableLayout t = LayOutTable(b, lines);
    if (t.first_line < 0) return false;
    bool same = true;
    for (int ln = t.first_line; ln <= t.last_line; ++ln) same = same && sv_eq(lines[ln], V(&t.lines.items[ln - t.first_line]));
    if (same) {
        strlist_free(&t.lines);
        return false;
    }
    edit->start_line = t.first_line;
    edit->start_col = 0;
    edit->end_line = t.last_line;
    edit->end_col = Len(lines[t.last_line]);
    str_clear(&edit->new_text);
    for (size_t i = 0; i < t.lines.len; ++i) {
        if (i) App(&edit->new_text, "\n");
        AppV(&edit->new_text, V(&t.lines.items[i]));
    }
    strlist_free(&t.lines);
    return true;
}

void mepml_lsp_format(const StrView *lines, size_t n, MepmlLspEdits *out) {
    const MepmlDocument *doc = ParsePlain(lines, n);
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->kind != MEPML_BLOCK_TABLE) continue;
        MepmlLspEdit e;
        memset(&e, 0, sizeof e);
        if (TableEdit(b, lines, &e)) array_push(out, e);
        else str_free(&e.new_text);
    }
}

void mepml_lsp_actions_free(MepmlLspActions *l) {
    for (size_t k = 0; k < l->len; k++) {
        str_free(&l->items[k].title);
        mepml_lsp_edits_free(&l->items[k].edits);
        str_free(&l->items[k].fixes);
    }
    array_free(l);
}

static MepmlLspAction *NewAction(MepmlLspActions *out, Str *title, const char *fixes) {
    MepmlLspAction a;
    memset(&a, 0, sizeof a);
    a.title = *title;
    str_init(title);
    a.kind = "quickfix";
    a.fixes = str_from_cstr(fixes);
    array_push(out, a);
    return &array_last(out);
}
static void PushEdit(MepmlLspEdits *e, int sl, int sc, int el, int ec, StrView text) {
    const MepmlLspEdit x = {sl, sc, el, ec, str_from(text)};
    array_push(e, x);
}

void mepml_lsp_code_actions(const StrView *lines, size_t n, int line, const MepmlLspOpts *opts, MepmlLspActions *out) {
    if (line < 0 || line >= (int)n) return;
    const MepmlDocument *doc = Analyze(lines, n, opts);
    const StrView l = lines[line];

    StrMap offered_keys;
    strmap_init(&offered_keys, 1);
    MepmlLspDiags diags = {NULL, 0, 0};
    mepml_lsp_diagnostics(lines, n, opts, &diags);
    // (A diagnostic analysis may re-read the document; the parse it
    // returns is this one, as before.)
    doc = Analyze(lines, n, opts);
    for (size_t di = 0; di < diags.len; di++) {
        const MepmlLspDiag *d = &diags.items[di];
        if (d->line != line) continue;
        // HEAD: l.substr(min(col_start, len), max(0, min(col_end, len) - col_start)).
        const StrView span = Sub(l, (size_t)MinI(d->col_start, Len(l)), (size_t)MaxI(0, MinI(d->col_end, Len(l)) - d->col_start));
        const StrView code = V(&d->code);
        if (Eq(code, "unknown-citation")) {
            // The key: inside the \cite( parentheses (or braces) of the flagged span.
            const size_t open = FindFirstOf(span, "{(", 0), close = FindLastOf(span, ")}");
            const StrView key = open != SV_NPOS && close != SV_NPOS && close > open ? Trim(Sub(span, open + 1, close - open - 1)) : sv_make("", 0);
            if (key.len == 0) continue;
            bool added = false;
            strmap_put(&offered_keys, key, &added);
            if (!added) continue;
            Str title = str_from_cstr("Add a \\citation(");
            AppV(&title, key);
            App(&title, ") entry");
            MepmlLspAction *a = NewAction(out, &title, "unknown-citation");
            const int last = (int)n - 1;
            Str text = str_from_cstr(Trim(lines[n - 1]).len == 0 ? "" : "\n");
            App(&text, "\n\\citation(");
            AppV(&text, key);
            App(&text, ",\n  author = {},\n  title = {},\n  year = \n)");
            PushEdit(&a->edits, last, Len(lines[n - 1]), last, Len(lines[n - 1]), V(&text));
            str_free(&text);
            StrView *keys = (StrView *)xcalloc(doc->citations.len ? doc->citations.len : 1, sizeof(StrView));
            for (size_t k = 0; k < doc->citations.len; k++) keys[k] = V(&doc->citations.items[k].key);
            const StrView near = Nearest(key, keys, doc->citations.len);
            if (near.len > 0) {
                const size_t k = Find(l, key, (size_t)d->col_start);
                if (k != SV_NPOS) {
                    Str t2 = str_from_cstr("Change to \\cite(");
                    AppV(&t2, near);
                    App(&t2, ")");
                    MepmlLspAction *r = NewAction(out, &t2, "unknown-citation");
                    PushEdit(&r->edits, line, (int)k, line, (int)(k + key.len), near);
                }
            }
            free(keys);
        } else if (Eq(code, "unclosed-slide")) {
            // Its closing bracket under its last line of content.
            const size_t name = FindC(l, "slide", 0);
            const char close = name != SV_NPOS && name + 5 < l.len && l.ptr[name + 5] == '(' ? ')' : '}';
            MepmlSlides sl = {NULL, 0, 0};
            mepml_slides(doc, (int)n, &sl);
            for (size_t k = 0; k < sl.len; k++) {
                if (sl.items[k].line_start != line) continue;
                int end = sl.items[k].line_end;
                while (end > sl.items[k].line_start && Trim(lines[end]).len == 0) --end;
                Str title = str_from_cstr("Close the slide with ");
                str_push(&title, close);
                MepmlLspAction *a = NewAction(out, &title, "unclosed-slide");
                const char text[3] = {'\n', close, '\0'};
                PushEdit(&a->edits, end, Len(lines[end]), end, Len(lines[end]), C(text));
            }
            mepml_slides_free(&sl);
        } else if (Eq(code, "deprecated-directive")) {
            const size_t k = FindC(l, "@printbibliography", 0);
            if (k != SV_NPOS) {
                Str title = str_from_cstr("Rename to \\bibliography");
                MepmlLspAction *a = NewAction(out, &title, "deprecated-directive");
                PushEdit(&a->edits, line, (int)k, line, (int)k + 18, C("\\bibliography"));
            }
            const size_t ab = FindC(l, "@abstract{", 0);
            if (ab != SV_NPOS) {
                // `\abstract(` -> `\abstract(`, and its closing brace, on
                // whichever line it is, -> `)`.
                int depth = 0, cl = -1, cc = -1;
                for (int ln = line; ln < (int)n && cl < 0; ++ln) {
                    const StrView t = lines[ln];
                    for (size_t k2 = ln == line ? ab + 9 : 0; k2 < t.len; ++k2) {
                        if (t.ptr[k2] == '\\') ++k2;
                        else if (t.ptr[k2] == '{') ++depth;
                        else if (t.ptr[k2] == '}' && --depth == 0) {
                            cl = ln;
                            cc = (int)k2;
                            break;
                        }
                    }
                }
                Str title = str_from_cstr("Change to \\abstract(...)");
                MepmlLspAction *fix = NewAction(out, &title, "deprecated-directive");
                PushEdit(&fix->edits, line, (int)ab, line, (int)ab + 10, C("\\abstract("));
                if (cl >= 0) PushEdit(&fix->edits, cl, cc, cl, cc + 1, C(")"));
            }
        } else if (Eq(code, "unknown-directive")) {
            const StrView name = span.len > 1 ? Tail(span, 1) : sv_make("", 0);
            StrView names[COUNT(kDirectiveVocab)];
            for (size_t k = 0; k < COUNT(kDirectiveVocab); k++) names[k] = C(kDirectiveVocab[k].name);
            const StrView near = Nearest(name, names, COUNT(kDirectiveVocab));
            if (near.len > 0) {
                Str title = str_from_cstr("Change to @");
                AppV(&title, near);
                MepmlLspAction *a = NewAction(out, &title, "unknown-directive");
                PushEdit(&a->edits, line, d->col_start + 1, line, d->col_end, near);
            }
        } else if (Eq(code, "unknown-anchor")) {
            Headings hs = {NULL, 0, 0};
            GetHeadings(doc, lines, n, &hs);
            StrList slugs = STRLIST_INIT;
            for (size_t k = 0; k < hs.len; k++) {
                Str s = str_from_cstr("#");
                AppV(&s, V(&hs.items[k].slug));
                strlist_push(&slugs, V(&s));
                str_free(&s);
            }
            HeadingsFree(&hs);
            StrView *sv = (StrView *)xcalloc(slugs.len ? slugs.len : 1, sizeof(StrView));
            for (size_t k = 0; k < slugs.len; k++) sv[k] = V(&slugs.items[k]);
            const StrView near = Nearest(span, sv, slugs.len);
            if (near.len > 0) {
                Str title = str_from_cstr("Change to ");
                AppV(&title, near);
                MepmlLspAction *a = NewAction(out, &title, "unknown-anchor");
                PushEdit(&a->edits, line, d->col_start, line, d->col_end, near);
            }
            free(sv);
            strlist_free(&slugs);
        } else if (Eq(code, "unknown-color")) {
            size_t nc = 0;
            const char *const *names = mepml_color_names(&nc);
            StrView *sv = (StrView *)xcalloc(nc ? nc : 1, sizeof(StrView));
            for (size_t k = 0; k < nc; k++) sv[k] = C(names[k]);
            const StrView near = Nearest(span, sv, nc);
            if (near.len > 0) {
                Str title = str_from_cstr("Change to ");
                AppV(&title, near);
                MepmlLspAction *a = NewAction(out, &title, "unknown-color");
                PushEdit(&a->edits, line, d->col_start, line, d->col_end, near);
            }
            free(sv);
        }
    }
    mepml_lsp_diags_free(&diags);
    strmap_free(&offered_keys);

    // A table under the cursor: line it up (and pad ragged rows).
    const MepmlBlock *b = OwnBlockAt(doc, line);
    if (b) {
        MepmlLspEdit e;
        memset(&e, 0, sizeof e);
        if (b->kind == MEPML_BLOCK_TABLE && TableEdit(b, lines, &e)) {
            bool ragged = false;
            size_t cols = 0;
            for (size_t r = 0; r < b->rows.len; r++)
                if (b->rows.items[r].len > cols) cols = b->rows.items[r].len;
            for (size_t r = 0; r < b->rows.len; r++) ragged = ragged || (b->rows.items[r].len > 0 && b->rows.items[r].len != cols);
            Str title = STR_INIT;
            if (ragged) {
                App(&title, "Pad every row to ");
                str_appendf(&title, "%zu", cols);
                App(&title, " cells and align the table");
            } else {
                App(&title, "Align the table");
            }
            MepmlLspAction *a = NewAction(out, &title, ragged ? "table-columns" : "");
            a->kind = ragged ? "quickfix" : "source";
            array_push(&a->edits, e);
        } else {
            str_free(&e.new_text);
        }
    }
}

// ---------------------------------------------------------------------------
// Style sheets (.mepss)

static bool SheetNameChar(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_'; }

typedef struct SheetVocab {
    const char *name;
    const char *doc;
} SheetVocab;

static const SheetVocab kSheetParts[] = {
    {"markup", "An element's syntax characters, on a line shown as its source."},
    {"label", "Generated text naming the element: a box's \"Definition\", a callout's badge, \"Slide 3\", a caption's \"Figure 1\"; a code block's language chip."},
    {"title", "Its title: a box's, the \"Contents\" of a \\toc, a code block's caption in its title bar."},
    {"marker", "A list item's bullet, number or checkbox."},
    {"button", "A code block's title-bar controls: run, stop, fold."},
    {"end", "What closes it: a proof's tombstone."},
    {"key", "The Key of a `//? Key: value` header line."},
    {"value", "The value of a header line."},
    {"name", "An option's name, before its `=`."},
    {"rule", "A table's grid lines."},
    {"header", "The band a code block's, a result's or a slide's title sits in."},
    {"option", "A code block's option chips."},
};

static const char *const kSheetThemeGroups[] = {"Normal", "NormalBg", "Comment", "MutedFg", "Accent", "Border", "Blue", "Cyan", "Green",
                                                "Yellow", "Orange", "Red", "Purple", "OrgHeadlineLevel1", "OrgHeadlineLevel2",
                                                "OrgHeadlineLevel3"};

// The media tags: mep's own, then every export tag but `style`.
static void SheetMediaTags(StrList *out) {
    static const char *const kOwn[] = {"editor", "source", "present", "screen", "print"};
    for (size_t k = 0; k < COUNT(kOwn); k++) strlist_push_cstr(out, kOwn[k]);
    size_t nt = 0;
    const char *const *tags = mepml_known_format_tags(&nt);
    for (size_t k = 0; k < nt; k++) {
        if (strcmp(tags[k], "style") == 0) continue;
        bool have = false;
        for (size_t q = 0; q < out->len; q++) have = have || Eq(V(&out->items[q]), tags[k]);
        if (!have) strlist_push_cstr(out, tags[k]);
    }
}

// The attributes a selector can test on an element, and (after `=`) the
// values each can have; none for an attribute that is only present or not.
typedef struct SheetAttr {
    const char *name;
    StrList values;
} SheetAttr;
typedef struct SheetAttrs {
    SheetAttr items[2];
    size_t len;
} SheetAttrs;
static void AttrAdd(SheetAttrs *a, const char *name, const char *const *values) {
    SheetAttr *s = &a->items[a->len++];
    s->name = name;
    memset(&s->values, 0, sizeof s->values);
    for (size_t k = 0; values && values[k]; k++) strlist_push_cstr(&s->values, values[k]);
}
static void SheetAttrsFree(SheetAttrs *a) {
    for (size_t k = 0; k < a->len; k++) strlist_free(&a->items[k].values);
    a->len = 0;
}
static void GetSheetAttrs(StrView element, SheetAttrs *out) {
    out->len = 0;
    if (Eq(element, "heading")) {
        static const char *const v[] = {"1", "2", "3", "4", "5", "6", NULL};
        AttrAdd(out, "level", v);
    } else if (Eq(element, "box")) {
        AttrAdd(out, "kind", NULL);
        size_t nb = 0;
        const MepmlBoxKind *kinds = mepml_box_kinds(&nb);
        for (size_t k = 0; k < nb; k++) strlist_push_cstr(&out->items[0].values, kinds[k].name);
    } else if (Eq(element, "callout")) {
        AttrAdd(out, "kind", NULL);
        size_t nk = 0;
        const char *const *keys = mepml_callout_keywords(&nk);
        for (size_t k = 0; k < nk; k++) {
            Str low = LowerOf(C(keys[k]));
            strlist_push(&out->items[0].values, V(&low));
            str_free(&low);
        }
    } else if (Eq(element, "list-item")) {
        static const char *const v[] = {"true", "false", NULL};
        AttrAdd(out, "ordered", NULL);
        AttrAdd(out, "checked", v);
    } else if (Eq(element, "table-cell")) {
        AttrAdd(out, "header", NULL);
    } else if (Eq(element, "code")) {
        AttrAdd(out, "lang", NULL);
    } else if (Eq(element, "results")) {
        static const char *const v[] = {"text", "html", "markdown", "terminal", "gui", NULL};
        AttrAdd(out, "format", v);
    } else if (Eq(element, "meta")) {
        static const char *const k1[] = {"title", "subtitle", "author", "date", "option", "import", "style", NULL};
        static const char *const k2[] = {"int", "double", "string", NULL};
        AttrAdd(out, "key", k1);
        AttrAdd(out, "type", k2);
    } else if (Eq(element, "slide")) {
        AttrAdd(out, "number", NULL);
        AttrAdd(out, "title", NULL);
    } else if (Eq(element, "column")) {
        AttrAdd(out, "width", NULL);
    } else if (Eq(element, "tab")) {
        AttrAdd(out, "title", NULL);
    } else if (Eq(element, "cite")) {
        AttrAdd(out, "missing", NULL);
        AttrAdd(out, "parenthetical", NULL);
    } else if (Eq(element, "caption")) {
        static const char *const v[] = {"figure", "table", "math", "code", NULL};
        AttrAdd(out, "of", v);
    } else if (Eq(element, "span")) {
        AttrAdd(out, "class", NULL);
    } else if (Eq(element, "math")) {
        AttrAdd(out, "display", NULL);
    } else if (Eq(element, "document")) {
        static const char *const v[] = {"document", "presentation", NULL};
        AttrAdd(out, "type", v);
    }
}

// Where the cursor is in a sheet.
typedef enum SheetCtxKind { SHEET_SELECTOR, SHEET_MEDIA, SHEET_PROPERTY, SHEET_VALUE, SHEET_NONE } SheetCtxKind;
typedef struct SheetContext {
    SheetCtxKind kind;
    Str property;  // Value: the property being given one
    Str segment;   // the text of the selector / declaration so far
} SheetContext;

static SheetContext SheetContextAt(const StrView *lines, size_t n, int line, int col) {
    Str text = STR_INIT;
    for (int l = 0; l <= line && l < (int)n; ++l) {
        if (l == line) AppV(&text, Sub(lines[l], 0, (size_t)Clamp(col, 0, Len(lines[l]))));
        else AppV(&text, lines[l]);
        if (l != line) str_push(&text, '\n');
    }
    SheetContext ctx = {SHEET_NONE, STR_INIT, STR_INIT};
    const StrView tv = V(&text);
    // The innermost open block: a rule's, an @media's, or none.
    MepmlBools open = {NULL, 0, 0};  // true: a rule's declarations
    size_t seg = 0;                  // where the current selector / declaration starts
    for (size_t i = 0; i < tv.len; ++i) {
        const char c = tv.ptr[i];
        if (c == '/' && i + 1 < tv.len && tv.ptr[i + 1] == '*') {
            const size_t end = FindC(tv, "*/", i + 2);
            if (end == SV_NPOS) goto out;  // in a comment
            i = end + 1;
            continue;
        }
        if (c == '"' || c == '\'') {
            size_t j = i + 1;
            while (j < tv.len && tv.ptr[j] != c && tv.ptr[j] != '\n') j += tv.ptr[j] == '\\' ? 2 : 1;
            if (j >= tv.len) goto out;  // in a string
            i = j;
            continue;
        }
        if (c == '{') {
            const StrView prelude = Trim(Sub(tv, seg, i - seg));
            const bool rule = prelude.len == 0 || prelude.ptr[0] != '@';
            array_push(&open, rule);
            seg = i + 1;
        } else if (c == '}') {
            if (open.len > 0) open.len--;
            seg = i + 1;
        } else if (c == ';') {
            seg = i + 1;
        }
    }
    {
        str_set(&ctx.segment, Tail(tv, seg < tv.len ? seg : tv.len));
        const StrView segment = V(&ctx.segment);
        const StrView trimmed = Trim(segment);
        if (open.len > 0 && array_last(&open)) {
            const size_t colon = FindChar(segment, ':', 0);
            if (colon == SV_NPOS) {
                ctx.kind = SHEET_PROPERTY;
            } else {
                ctx.kind = SHEET_VALUE;
                Lower(Trim(Sub(segment, 0, colon)), &ctx.property);
            }
        } else if (trimmed.len > 0 && trimmed.ptr[0] == '@') {
            ctx.kind = SHEET_MEDIA;
        } else {
            ctx.kind = SHEET_SELECTOR;
        }
    }
out:
    free(open.items);
    str_free(&text);
    return ctx;
}
static void SheetContextFree(SheetContext *c) {
    str_free(&c->property);
    str_free(&c->segment);
}

static void AddSheetDiag(MepmlLspDiags *out, const StrView *lines, size_t n, int line, int cs, int ce, const char *code, Str *msg) {
    if (line < 0 || line >= (int)n) {
        str_free(msg);
        return;
    }
    MepmlLspDiag d;
    d.line = line;
    d.col_start = Clamp(cs, 0, Len(lines[line]));
    d.col_end = MaxI(d.col_start, MinI(ce, Len(lines[line])));
    d.severity = MEPML_LSP_WARNING;
    d.code = str_from_cstr(code);
    d.message = *msg;
    str_init(msg);
    array_push(out, d);
}

void mepss_lsp_diagnostics(const StrView *lines, size_t n, MepmlLspDiags *out) {
    Str text = STR_INIT;
    for (size_t k = 0; k < n; k++) {
        AppV(&text, lines[k]);
        str_push(&text, '\n');
    }
    MepmlSheet *sheet = mepml_style_parse(V(&text), sv_make("", 0));
    str_free(&text);
    const size_t from = out->len;
    for (size_t k = 0; k < sheet->diagnostics.len; k++) {
        const MepmlStyleDiagnostic *d = &sheet->diagnostics.items[k];
        // To the end of the declaration (or of the line).
        const int len = d->line < (int)n ? Len(lines[d->line]) : 0;
        const size_t end = d->line < (int)n ? FindFirstOf(lines[d->line], ";{}", (size_t)MinI(d->col, len)) : SV_NPOS;
        Str m = str_from(V(&d->message));
        AddSheetDiag(out, lines, n, d->line, d->col, end == SV_NPOS ? len : (int)end, "style-error", &m);
    }
    // Selectors that can select nothing: an element or a part mepml has none of.
    size_t ne = 0;
    const char *const *elements = mepml_element_names(&ne);
    StrView *ev = (StrView *)xcalloc(ne ? ne : 1, sizeof(StrView));
    for (size_t k = 0; k < ne; k++) ev[k] = C(elements[k]);
    StrView pv[COUNT(kSheetParts)];
    for (size_t k = 0; k < COUNT(kSheetParts); k++) pv[k] = C(kSheetParts[k].name);
    for (size_t r = 0; r < sheet->rules.len; r++) {
        const MepmlRule *rule = &sheet->rules.items[r];
        for (size_t s = 0; s < rule->selectors.len; s++) {
            const MepmlSelector *sel = &rule->selectors.items[s];
            StrView unknown = sv_make("", 0);
            const char *what = "";
            for (size_t c = 0; c < sel->compounds.len; c++) {
                const StrView name = V(&sel->compounds.items[c].name);
                if (name.len == 0) continue;
                bool known = false;
                for (size_t k = 0; k < ne && !known; k++) known = sv_eq(name, ev[k]);
                if (!known) {
                    unknown = name;
                    what = "element";
                }
            }
            if (unknown.len == 0 && sel->part.len > 0) {
                bool known = false;
                for (size_t k = 0; k < COUNT(kSheetParts) && !known; k++) known = sv_eq(V(&sel->part), pv[k]);
                if (!known) {
                    unknown = V(&sel->part);
                    what = "part";
                }
            }
            if (unknown.len == 0 || rule->line >= (int)n) continue;
            const StrView l = lines[rule->line];
            const size_t at = Find(l, unknown, 0);
            const bool element = strcmp(what, "element") == 0;
            const StrView near = element ? Nearest(unknown, ev, ne) : Nearest(unknown, pv, COUNT(kSheetParts));
            Str m = str_from_cstr("mepml has no ");
            App(&m, what);
            App(&m, " `");
            AppV(&m, unknown);
            App(&m, "`");
            if (near.len) {
                App(&m, " (did you mean `");
                AppV(&m, near);
                App(&m, "`?)");
            }
            char code[32];
            snprintf(code, sizeof code, "unknown-%s", what);
            AddSheetDiag(out, lines, n, rule->line, at == SV_NPOS ? 0 : (int)at, at == SV_NPOS ? Len(l) : (int)(at + unknown.len), code, &m);
        }
    }
    free(ev);
    mepml_sheet_release(sheet);
    sort_stable(out->items + from, out->len - from, sizeof(MepmlLspDiag), CmpDiag, NULL);
}

typedef struct SheetOffer {
    MepmlLspItems *out;
    StrView prefix;
    size_t done;
    int word_start;
    int col;
} SheetOffer;
static void SOffer(const SheetOffer *o, StrView label, MepmlLspItemKind kind, StrView detail, StrView doc, const char *tail) {
    if (label.len < o->prefix.len || memcmp(label.ptr, o->prefix.ptr, o->prefix.len) != 0) return;
    MepmlLspItem it;
    it.label = str_from(label);
    it.insert_text = str_from(Tail(label, o->done < label.len ? o->done : label.len));
    App(&it.insert_text, tail);
    it.kind = kind;
    it.detail = str_from(detail);
    it.documentation = str_from(doc);
    it.replace_start = o->word_start;
    it.replace_end = o->col;
    array_push(o->out, it);
}
static void SOfferC(const SheetOffer *o, const char *label, MepmlLspItemKind kind, const char *detail, const char *doc, const char *tail) {
    SOffer(o, C(label), kind, C(detail), C(doc), tail);
}

void mepss_lsp_completions(const StrView *lines, size_t n, int line, int col, MepmlLspItems *out) {
    if (line < 0 || line >= (int)n) return;
    const StrView text = lines[line];
    col = Clamp(col, 0, Len(text));
    // The name being typed (hyphens and all), and the part of it mep's
    // client replaces: the letters, digits and underscores at its end.
    int name_start = col;
    while (name_start > 0 && SheetNameChar(text.ptr[name_start - 1])) --name_start;
    int word_start = col;
    while (word_start > name_start && text.ptr[word_start - 1] != '-') --word_start;
    const SheetOffer o = {out, Sub(text, (size_t)name_start, (size_t)(col - name_start)), (size_t)(word_start - name_start), word_start, col};
    const char before = name_start > 0 ? text.ptr[name_start - 1] : '\0';
    const char before2 = name_start > 1 ? text.ptr[name_start - 2] : '\0';
    SheetContext ctx = SheetContextAt(lines, n, line, col);

    if (ctx.kind == SHEET_PROPERTY) {
        size_t np = 0;
        const MepmlPropertyInfo *props = mepml_style_properties(&np);
        for (size_t k = 0; k < np; k++) SOfferC(&o, props[k].name, MEPML_LSP_KIND_PROPERTY, props[k].values, props[k].doc, ": ");
        goto done;
    }
    if (ctx.kind == SHEET_VALUE) {
        // Inside theme( ... : a group of the editor's colour scheme.
        const StrView seg = V(&ctx.segment);
        const size_t theme = RFind(seg, "theme(");
        if (theme != SV_NPOS && FindFirstOf(seg, ",)", theme) == SV_NPOS) {
            for (size_t k = 0; k < COUNT(kSheetThemeGroups); k++) SOfferC(&o, kSheetThemeGroups[k], MEPML_LSP_KIND_COLOR, "theme group", "", "");
            goto done;
        }
        const StrView p = V(&ctx.property);
        const bool colour = Eq(p, "color") || Eq(p, "background") || Eq(p, "text-decoration-color") || Eq(p, "border-color") ||
                            Eq(p, "border-left-color") || Starts(p, "--");
        if (colour) {
            SOfferC(&o, "theme(", MEPML_LSP_KIND_FUNCTION, "theme(Group, #fallback)",
                    "The colour the editor's theme gives Group; the fallback wherever there is no theme (an export).", "");
            SOfferC(&o, "fade(", MEPML_LSP_KIND_FUNCTION, "fade(colour, 0.2)", "The colour at that opacity over what is behind it.", "");
            SOfferC(&o, "var(", MEPML_LSP_KIND_FUNCTION, "var(--name)", "The value of a custom property.", "");
            SOfferC(&o, "none", MEPML_LSP_KIND_VALUE, "", "", "");
            size_t nc = 0;
            const char *const *names = mepml_color_names(&nc);
            for (size_t k = 0; k < nc; k++) SOfferC(&o, names[k], MEPML_LSP_KIND_COLOR, "colour", "", "");
        } else {
            static const char *const kWeight[] = {"normal", "bold", NULL};
            static const char *const kStyle[] = {"normal", "italic", NULL};
            static const char *const kDeco[] = {"none", "underline", "line-through", "no-underline", "no-line-through", NULL};
            static const char *const kFamily[] = {"serif", "sans", "mono", "body", NULL};
            static const char *const kValign[] = {"baseline", "super", "sub", NULL};
            static const char *const kTalign[] = {"left", "center", "right", NULL};
            const char *const *vals = NULL;
            if (Eq(p, "font-weight")) vals = kWeight;
            else if (Eq(p, "font-style")) vals = kStyle;
            else if (Eq(p, "text-decoration")) vals = kDeco;
            else if (Eq(p, "font-family")) vals = kFamily;
            else if (Eq(p, "vertical-align")) vals = kValign;
            else if (Eq(p, "text-align")) vals = kTalign;
            else if (Eq(p, "content")) SOfferC(&o, "none", MEPML_LSP_KIND_VALUE, "", "The renderer's own text for the part.", "");
            for (size_t k = 0; vals && vals[k]; k++) SOfferC(&o, vals[k], MEPML_LSP_KIND_VALUE, "", "", "");
        }
        SOfferC(&o, "inherit", MEPML_LSP_KIND_KEYWORD, "", "The parent's value.", "");
        SOfferC(&o, "initial", MEPML_LSP_KIND_KEYWORD, "", "The property's initial value.", "");
        goto done;
    }
    if (ctx.kind == SHEET_MEDIA) {
        if (before == '@') {
            SOfferC(&o, "media", MEPML_LSP_KIND_KEYWORD, "@media tags { rules }", "Rules for some renderers only.", " ");
        } else {
            StrList tags = STRLIST_INIT;
            SheetMediaTags(&tags);
            for (size_t k = 0; k < tags.len; k++) SOffer(&o, V(&tags.items[k]), MEPML_LSP_KIND_VALUE, C("medium"), kNone, "");
            strlist_free(&tags);
        }
        goto done;
    }
    if (ctx.kind != SHEET_SELECTOR) goto done;
    if (before == '@') {
        SOfferC(&o, "media", MEPML_LSP_KIND_KEYWORD, "@media tags { rules }", "Rules for some renderers only.", " ");
    } else if (before == ':' && before2 == ':') {
        for (size_t k = 0; k < COUNT(kSheetParts); k++) SOfferC(&o, kSheetParts[k].name, MEPML_LSP_KIND_FIELD, "part", kSheetParts[k].doc, "");
    } else if (before == ':') {
        SOfferC(&o, "active", MEPML_LSP_KIND_KEYWORD, "state", "The block the cursor is in.", "");
    } else if (before == '[' || before == '=') {
        // The element the bracket belongs to: the name right before it.
        int open = name_start - 1;
        while (open >= 0 && text.ptr[open] != '[') --open;
        int e = open;
        while (e > 0 && SheetNameChar(text.ptr[e - 1])) --e;
        const StrView element = open >= 0 ? Sub(text, (size_t)e, (size_t)(open - e)) : sv_make("", 0);
        SheetAttrs attrs;
        GetSheetAttrs(element, &attrs);
        if (before == '[') {
            Str detail = str_from_cstr("attribute of ");
            AppV(&detail, element);
            for (size_t k = 0; k < attrs.len; k++)
                SOffer(&o, C(attrs.items[k].name), MEPML_LSP_KIND_PROPERTY, V(&detail), kNone, attrs.items[k].values.len == 0 ? "" : "=");
            str_free(&detail);
        } else {
            const StrView attr = Trim(Sub(text, (size_t)(open + 1), (size_t)(name_start - 1 - (open + 1))));
            for (size_t k = 0; k < attrs.len; k++)
                if (Eq(attr, attrs.items[k].name))
                    for (size_t q = 0; q < attrs.items[k].values.len; q++)
                        SOffer(&o, V(&attrs.items[k].values.items[q]), MEPML_LSP_KIND_VALUE, attr, kNone, "");
        }
        SheetAttrsFree(&attrs);
    } else {
        size_t ne = 0;
        const char *const *names = mepml_element_names(&ne);
        for (size_t k = 0; k < ne; k++) SOfferC(&o, names[k], MEPML_LSP_KIND_MODULE, "element", "", "");
    }
done:
    SheetContextFree(&ctx);
}

void mepss_lsp_hover(const StrView *lines, size_t n, int line, int col, MepmlLspHoverResult *info) {
    if (line < 0 || line >= (int)n) return;
    const StrView text = lines[line];
    col = Clamp(col, 0, Len(text));
    int a = col, b = col;
    while (a > 0 && SheetNameChar(text.ptr[a - 1])) --a;
    while (b < Len(text) && SheetNameChar(text.ptr[b])) ++b;
    if (b <= a) return;
    const StrView word = Sub(text, (size_t)a, (size_t)(b - a));
    Str t = STR_INIT;
    const bool part = a >= 2 && text.ptr[a - 1] == ':' && text.ptr[a - 2] == ':';
    if (part) {
        for (size_t k = 0; k < COUNT(kSheetParts); k++)
            if (Eq(word, kSheetParts[k].name)) {
                App(&t, "::");
                AppV(&t, word);
                App(&t, " -- ");
                App(&t, kSheetParts[k].doc);
                Found(info, line, a, b, &t);
                return;
            }
        return;
    }
    const bool call = b < Len(text) && text.ptr[b] == '(';
    const char *fn = NULL;
    if (call && Eq(word, "theme"))
        fn = "theme(Group, #fallback): the colour the editor's theme gives Group, and the fallback wherever there is no theme (every export).";
    else if (call && Eq(word, "fade"))
        fn = "fade(colour, alpha): the colour at that opacity (0-1) over what is behind it.";
    else if (call && Eq(word, "var"))
        fn = "var(--name, fallback): the value of a custom property; custom properties are inherited.";
    if (fn) {
        App(&t, fn);
        Found(info, line, a, b, &t);
        return;
    }
    SheetContext ctx = SheetContextAt(lines, n, line, b);
    Str lw = LowerOf(word);
    if (ctx.kind == SHEET_PROPERTY || (ctx.kind == SHEET_VALUE && sv_eq(V(&ctx.property), V(&lw)))) {
        size_t np = 0;
        const MepmlPropertyInfo *props = mepml_style_properties(&np);
        for (size_t k = 0; k < np; k++)
            if (Eq(V(&lw), props[k].name)) {
                App(&t, props[k].name);
                App(&t, ": ");
                App(&t, props[k].values);
                App(&t, "\n");
                App(&t, props[k].doc);
                if (props[k].inherited) App(&t, "\nInherited.");
                Found(info, line, a, b, &t);
                goto done;
            }
    }
    if (ctx.kind == SHEET_SELECTOR) {
        size_t ne = 0;
        const char *const *names = mepml_element_names(&ne);
        bool known = false;
        for (size_t k = 0; k < ne && !known; k++) known = Eq(word, names[k]);
        if (known) {
            SheetAttrs attrs;
            GetSheetAttrs(word, &attrs);
            App(&t, "The mepml element `");
            AppV(&t, word);
            App(&t, "`");
            if (attrs.len == 0) {
                App(&t, ".");
            } else {
                App(&t, "; attributes: ");
                for (size_t k = 0; k < attrs.len; k++) {
                    if (k) App(&t, ", ");
                    App(&t, attrs.items[k].name);
                }
                App(&t, ".");
            }
            App(&t, "\n(docs/mepml-spec/structure.md)");
            SheetAttrsFree(&attrs);
            Found(info, line, a, b, &t);
        }
    }
done:
    str_free(&lw);
    str_free(&t);
    SheetContextFree(&ctx);
}
