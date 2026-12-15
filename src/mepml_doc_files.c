// mepml_doc.h, part: files (\import, code from a file and keeping a block
// and its file together), user commands and export conditions, code-block
// results, what the exports show of a code block, and table cells.

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_doc_internal.h"

// ---------------------------------------------------------------------------
// Small helpers.

static StrView view_of(const Str *s) { return str_view(s); }

// std::string::substr(pos, count) for a pos within the string: count past
// the end (std::string::npos, or a wrapped-around size_t) takes the rest.
static StrView substr(StrView s, size_t pos, size_t count) { return sv_sub(s, pos, count); }

// Whether s starts with `lit`.
static bool starts_with(StrView s, const char *lit) { return sv_starts_with(s, sv_from_cstr(lit)); }

static bool sv_eq_lit(StrView s, const char *lit) { return sv_eq(s, sv_from_cstr(lit)); }

// The first byte of s from `from` on that is (`any`) / is not (`!any`) one of
// set[0, set_len): std::string::find_first_of / find_first_not_of with a
// set given as a C string (whose NUL is not in it).
static size_t find_in_set(StrView s, const char *set, size_t from, bool any) {
    const size_t set_len = strlen(set);
    for (size_t i = from; i < s.len; i++) {
        const bool in = memchr(set, s.ptr[i], set_len) != NULL;
        if (in == any) return i;
    }
    return SV_NPOS;
}

// std::string::rfind(needle) (needle non-empty).
static size_t rfind_sv(StrView s, const char *needle) {
    const size_t n = strlen(needle);
    if (n > s.len) return SV_NPOS;
    for (size_t i = s.len - n + 1; i-- > 0;)
        if (memcmp(s.ptr + i, needle, n) == 0) return i;
    return SV_NPOS;
}

static size_t find_lit(StrView s, const char *needle, size_t from) { return sv_find(s, sv_from_cstr(needle), from); }

// Trim(s) as a fresh string.
static void set_trimmed(Str *dst, StrView s) { str_set(dst, mepml__trim(s)); }

static bool strlist_equal(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

static void strlist_copy_into(StrList *dst, const StrList *src) {
    for (size_t i = 0; i < src->len; i++) strlist_push(dst, str_view(&src->items[i]));
}

// std::string::resize(n): truncates, or pads with NULs.
static void str_resize(Str *s, size_t n) {
    if (n <= s->len) {
        str_truncate(s, n);
        return;
    }
    while (s->len < n) str_push(s, '\0');
}

static void push_diagnostic(MepmlDiagnostics *l, MepmlSeverity severity, int line, int col_start, int col_end, Str message) {
    MepmlDiagnostic d;
    d.severity = severity;
    d.line = line;
    d.col_start = col_start;
    d.col_end = col_end;
    d.message = message;
    array_push(l, d);
}

// ---------------------------------------------------------------------------
// \import resolution

void mepml_resolve_path(StrView base_file, StrView path, Str *out) {
    if (path.len == 0 || path.ptr[0] == '/') {
        str_append(out, path);
        return;
    }
    StrView p = path;
    if (starts_with(p, "~/")) {
        const char *home = getenv("HOME");
        str_append_cstr(out, home ? home : "");
        str_append(out, sv_tail(p, 1));
        return;
    }
    const size_t slash = sv_rfind_char(base_file, '/');
    StrView dir = slash == SV_NPOS ? sv_make("", 0) : sv_sub(base_file, 0, slash + 1);
    while (starts_with(p, "./")) p = sv_tail(p, 2);
    str_append(out, dir);
    str_append(out, p);
}

// ---------------------------------------------------------------------------
// Code from a file (MepmlIncludeSpec)

void mepml_include_of(const MepmlBlock *b, MepmlIncludeSpec *out) {
    if (b->kind != MEPML_BLOCK_CODE) return;
    for (size_t k = 0; k < b->options.len; k++) {
        const MepmlOption *o = &b->options.items[k];
        const StrView name = view_of(&o->name);
        const StrView v = view_of(&o->value.s);
        if (mepml__lower_eq(name, "include")) set_trimmed(&out->path, v);
        else if (mepml__lower_eq(name, "lines")) set_trimmed(&out->lines, v);
        else if (mepml__lower_eq(name, "region")) set_trimmed(&out->region, v);
        else if (mepml__lower_eq(name, "dedent"))
            out->dedent = !mepml__lower_eq(mepml__trim(v), "false") && !mepml__lower_eq(mepml__trim(v), "no");
    }
    if (out->path.len == 0) {
        str_clear(&out->path);
        str_clear(&out->lines);
        str_clear(&out->region);
        out->dedent = false;
    }
}

static bool include_path_empty(const MepmlBlock *b) {
    MepmlIncludeSpec s = {STR_INIT, STR_INIT, STR_INIT, false};
    mepml_include_of(b, &s);
    const bool empty = s.path.len == 0;
    mepml_include_spec_free(&s);
    return empty;
}

bool mepml_uses_files(const MepmlDocument *doc) {
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->kind == MEPML_BLOCK_IMPORT) return true;
        if (b->kind == MEPML_BLOCK_META && mepml__lower_eq(view_of(&b->keyword), "import")) return true;
        if (b->kind == MEPML_BLOCK_CODE && !include_path_empty(b)) return true;
    }
    return false;
}

// A region marker in a line of source: `region name` or `endregion`
// (`end region` too) after whatever opens a comment in the file's
// language -- `#`, `//`, `--`, `;`, `%`, `/*`, `*`, `<!--` -- with a
// closing `*/` or `-->` ignored. *name is the region's name (an
// endregion's, if it repeats it) and *end whether it closes one.
static bool region_word(StrView rest, const char *w) {
    if (!starts_with(rest, w)) return false;
    const size_t n = strlen(w);
    return rest.len == n || !isalnum((unsigned char)rest.ptr[n]);
}

static bool region_marker(StrView line, StrView *name, bool *end) {
    size_t i = find_in_set(line, " \t", 0, false);
    if (i == SV_NPOS) return false;
    while (i < line.len && (line.ptr[i] == '#' || line.ptr[i] == '/' || line.ptr[i] == '-' || line.ptr[i] == ';' ||
                            line.ptr[i] == '%' || line.ptr[i] == '*' || line.ptr[i] == '<' || line.ptr[i] == '!' ||
                            line.ptr[i] == ' ' || line.ptr[i] == '\t'))
        ++i;
    Str rest_s = STR_INIT;
    mepml__lower(sv_tail(line, i), &rest_s);
    const StrView rest = view_of(&rest_s);
    size_t skip = 0;
    bool ok = true;
    if (region_word(rest, "endregion")) {
        *end = true;
        skip = 9;
    } else if (region_word(rest, "end region")) {
        *end = true;
        skip = 10;
    } else if (region_word(rest, "region")) {
        *end = false;
        skip = 6;
    } else {
        ok = false;
    }
    str_free(&rest_s);
    if (!ok) return false;
    StrView n = sv_tail(line, i + skip);
    static const char *const closes[] = {"*/", "-->"};
    for (size_t c = 0; c < 2; c++) {
        const size_t at = rfind_sv(n, closes[c]);
        if (at != SV_NPOS && mepml__trim(sv_tail(n, at + strlen(closes[c]))).len == 0) n = sv_sub(n, 0, at);
    }
    *name = mepml__trim(n);
    return true;
}

// A string of digits (at most 9) as a number >= 1.
static bool range_number(StrView t, int *out) {
    if (t.len == 0 || find_in_set(t, "0123456789", 0, false) != SV_NPOS || t.len > 9) return false;
    char buf[16];
    memcpy(buf, t.ptr, t.len);
    buf[t.len] = '\0';
    *out = atoi(buf);
    return *out >= 1;
}

// `10`, `10-20`, `10:20`, `10-`, `-20` as a 1-based inclusive range of
// `n` lines (0 / n + 1 standing in for an open end); false when it is
// none of those.
static bool parse_line_range(StrView spec, int *from, int *to) {
    const StrView s = mepml__trim(spec);
    if (s.len == 0) return false;
    const size_t sep = find_in_set(s, "-:", 0, true);
    if (sep == SV_NPOS) {
        if (!range_number(s, from)) return false;
        *to = *from;
        return true;
    }
    const StrView a = mepml__trim(sv_sub(s, 0, sep)), b = mepml__trim(sv_tail(s, sep + 1));
    if (a.len == 0 && b.len == 0) return false;
    *from = 1;
    *to = 0;  // "to the end", resolved by the caller
    if (a.len != 0 && !range_number(a, from)) return false;
    if (b.len != 0 && !range_number(b, to)) return false;
    return true;
}

bool mepml_select_include_lines(const StrView *lines, size_t n_lines, const MepmlIncludeSpec *spec, int *first, int *last,
                                Str *error) {
    int lo = 0, hi = (int)n_lines - 1;
    if (spec->region.len != 0) {
        int depth = 0;
        int open = -1;
        for (int k = 0; k <= hi; ++k) {
            StrView name = {NULL, 0};
            bool end = false;
            if (!region_marker(lines[k], &name, &end)) continue;
            if (open < 0) {
                if (!end && sv_eq(name, view_of(&spec->region))) open = k;
                continue;
            }
            if (!end) {
                ++depth;
            } else if (depth > 0) {
                --depth;
            } else {
                hi = k - 1;
                break;
            }
        }
        if (open < 0) {
            str_append_cstr(error, "has no region ");
            str_append(error, view_of(&spec->region));
            return false;
        }
        lo = open + 1;  // (an unclosed region runs to the end of the file)
        // The region's text, without the blank lines that set its markers off.
        while (lo <= hi && mepml__trim(lines[lo]).len == 0) ++lo;
        while (hi >= lo && mepml__trim(lines[hi]).len == 0) --hi;
    }
    if (spec->lines.len != 0) {
        int from = 0, to = 0;
        if (!parse_line_range(view_of(&spec->lines), &from, &to)) {
            str_append_cstr(error, "lines=");
            str_append(error, view_of(&spec->lines));
            str_append_cstr(error, " is not a line or a range of lines (10, 10-20, 10-, -20)");
            return false;
        }
        const int n = hi - lo + 1;
        if (to == 0) to = n;
        if (from > n || to > n || from > to) {
            if (spec->region.len == 0) {
                str_append_cstr(error, "has ");
            } else {
                str_append_cstr(error, "region ");
                str_append(error, view_of(&spec->region));
                str_append_cstr(error, " has ");
            }
            str_appendf(error, "%d", n);
            str_append_cstr(error, n == 1 ? " line" : " lines");
            str_append_cstr(error, "; lines=");
            str_append(error, view_of(&spec->lines));
            str_append_cstr(error, " is beyond it");
            return false;
        }
        hi = lo + to - 1;
        lo = lo + from - 1;
    }
    *first = lo;
    *last = hi;
    return true;
}

// The code block's own fence line within its text: its byte length, for a
// diagnostic that underlines the fence.
static int fence_length(const MepmlBlock *b) {
    const int idx = b->code_line_start - 1 - b->line_start;
    if (idx < 0 || (size_t)idx >= b->line_offsets.len) return (int)b->text.len;
    const size_t from = (size_t)b->line_offsets.items[idx];
    const size_t to = sv_find_char(view_of(&b->text), '\n', from);
    return (int)((to == SV_NPOS ? b->text.len : to) - from);
}

static bool read_file(const MepmlReader *read, StrView path, StrList *lines) {
    if (!read || !read->fn) return false;
    return read->fn(read->ctx, path, lines);
}

static StrView *views_of(const StrList *l) {
    StrView *v = xmalloc((l->len ? l->len : 1) * sizeof *v);
    for (size_t i = 0; i < l->len; i++) v[i] = str_view(&l->items[i]);
    return v;
}

// A code block's `include=`: its code becomes the file's lines (those the
// spec picks), or a diagnostic on the fence says why not.
static void resolve_include(StrView file, MepmlBlock *b, const MepmlReader *read, MepmlDiagnostics *diagnostics) {
    MepmlIncludeSpec spec = {STR_INIT, STR_INIT, STR_INIT, false};
    mepml_include_of(b, &spec);
    if (spec.path.len == 0) {
        mepml_include_spec_free(&spec);
        return;
    }
    Str path = STR_INIT;
    mepml_resolve_path(file, view_of(&spec.path), &path);
    StrList lines = STRLIST_INIT;
    if (!read_file(read, view_of(&path), &lines)) {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "cannot read include ");
        str_append(&msg, view_of(&spec.path));
        push_diagnostic(diagnostics, MEPML_SEVERITY_ERROR, b->code_line_start - 1, 0, fence_length(b), msg);
        goto done;
    }
    {
        StrView *lv = views_of(&lines);
        int first = 0, last = -1;
        Str error = STR_INIT;
        const bool ok = mepml_select_include_lines(lv, lines.len, &spec, &first, &last, &error);
        free(lv);
        if (!ok) {
            Str msg = STR_INIT;
            if (starts_with(view_of(&error), "lines=")) {
                str_append_cstr(&msg, "include: ");
                str_append(&msg, view_of(&error));
            } else {
                str_append_cstr(&msg, "include ");
                str_append(&msg, view_of(&spec.path));
                str_append_cstr(&msg, " ");
                str_append(&msg, view_of(&error));
            }
            str_free(&error);
            push_diagnostic(diagnostics, MEPML_SEVERITY_ERROR, b->code_line_start - 1, 0, fence_length(b), msg);
            goto done;
        }
        str_free(&error);
        size_t indent = SV_NPOS;
        if (spec.dedent) {
            for (int k = first; k <= last; ++k) {
                const StrView l = str_view(&lines.items[k]);
                const size_t lead = find_in_set(l, " \t", 0, false);
                if (lead == SV_NPOS) continue;  // (a blank line shares any indentation)
                if (lead < indent) indent = lead;
                if (b->include_indent.len == 0 && lead > 0) str_set(&b->include_indent, sv_sub(l, 0, lead));
            }
        }
        if (indent == SV_NPOS || indent == 0) str_clear(&b->include_indent);
        else str_resize(&b->include_indent, indent);
        Str from_file = STR_INIT;
        for (int k = first; k <= last; ++k) {
            const StrView l = str_view(&lines.items[k]);
            if (k > first) str_push(&from_file, '\n');
            if (indent == SV_NPOS || indent == 0) str_append(&from_file, l);
            else if (l.len > indent) str_append(&from_file, sv_tail(l, indent));
        }
        str_set(&b->include, view_of(&path));
        b->include_first = first + 1;
        b->include_last = last + 1;
        str_set(&b->include_code, view_of(&from_file));
        // The block's own lines, when it has any, are its code: in mep they
        // are the file's lines, being edited (saving the document writes
        // them back); anywhere else they are what the author wrote.
        if (mepml__trim(view_of(&b->code)).len == 0) {
            str_set(&b->code, view_of(&from_file));
        } else if (!sv_eq(view_of(&b->code), view_of(&from_file))) {
            Str msg = STR_INIT;
            str_append_cstr(&msg, "the block's lines differ from ");
            str_append(&msg, view_of(&spec.path));
            str_appendf(&msg, " (lines %d-%d): they are its code, and mep writes them there when the document is saved",
                        first + 1, last + 1);
            push_diagnostic(diagnostics, MEPML_SEVERITY_INFO, b->code_line_start - 1, 0, fence_length(b), msg);
        }
        str_free(&from_file);
    }
done:
    strlist_free(&lines);
    str_free(&path);
    mepml_include_spec_free(&spec);
}

static bool strlist_contains(const StrList *l, StrView s) {
    for (size_t i = 0; i < l->len; i++)
        if (sv_eq(str_view(&l->items[i]), s)) return true;
    return false;
}

typedef ARRAY(MepmlBlock) BlockList;

// `included` holds every file already expanded into this document: a
// file imported twice (by the header and again in the body, say) is
// included once, where it is first named.
static void expand(StrView file, MepmlDocument *doc, const MepmlReader *read, StrList *stack, StrMap *included, bool top) {
    BlockList out = ARRAY_INIT;
    size_t imported_styles = 0;  // sheets that imports named, ahead of this document's own
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        MepmlBlock *b = &doc->blocks.items[bi];
        // `\import(path)` in the body, or `//? Import: path` in the header:
        // either way the file's blocks follow the line that names it, so
        // header imports land in the order the header lists them.
        const bool header = b->kind == MEPML_BLOCK_META && mepml__lower_eq(view_of(&b->keyword), "import");
        if (b->kind != MEPML_BLOCK_IMPORT && !header) {
            array_push(&out, *b);
            continue;
        }
        const StrView target = mepml__trim(view_of(&b->value));
        if (target.len == 0) {  // reported by the parser
            array_push(&out, *b);
            continue;
        }
        Str path = STR_INIT;
        mepml_resolve_path(file, target, &path);
        const StrView pathv = view_of(&path);
        // An imported file's own import failures are recorded too, and
        // surface on the line of this document that led to them.
        const int line_start = b->line_start;
        const int text_len = (int)b->text.len;
        if (strlist_contains(stack, pathv)) {
            Str msg = STR_INIT;
            str_append_cstr(&msg, "circular import of ");
            str_append(&msg, target);
            push_diagnostic(&doc->diagnostics, MEPML_SEVERITY_ERROR, line_start, 0, text_len, msg);
            array_push(&out, *b);
            str_free(&path);
            continue;
        }
        if (strmap_has(included, pathv)) {
            if (top) {
                Str msg = STR_INIT;
                str_append_cstr(&msg, "already imported ");
                str_append(&msg, target);
                str_append_cstr(&msg, " above; it is included only once");
                push_diagnostic(&doc->diagnostics, MEPML_SEVERITY_INFO, line_start, 0, text_len, msg);
            }
            array_push(&out, *b);
            str_free(&path);
            continue;
        }
        bool added = false;
        strmap_put(included, pathv, &added);
        StrList sub_lines = STRLIST_INIT;
        if (!read_file(read, pathv, &sub_lines)) {
            Str msg = STR_INIT;
            str_append_cstr(&msg, "cannot read import ");
            str_append(&msg, target);
            push_diagnostic(&doc->diagnostics, MEPML_SEVERITY_ERROR, line_start, 0, text_len, msg);
            array_push(&out, *b);
            strlist_free(&sub_lines);
            str_free(&path);
            continue;
        }
        MepmlDocument sub;
        mepml_document_init(&sub);
        {
            StrView *sv = views_of(&sub_lines);
            mepml__parse_raw(sv, sub_lines.len, false, &sub);
            free(sv);
        }
        strlist_free(&sub_lines);
        strlist_push(stack, pathv);
        expand(pathv, &sub, read, stack, included, false);
        str_free(&stack->items[--stack->len]);
        for (size_t k = 0; k < sub.diagnostics.len; k++) {
            const MepmlDiagnostic *sd = &sub.diagnostics.items[k];
            const StrView m = view_of(&sd->message);
            if (!starts_with(m, "circular import") && !starts_with(m, "cannot read import") && !starts_with(m, "in ") &&
                !starts_with(m, "include") && !starts_with(m, "cannot read include"))
                continue;
            Str msg = STR_INIT;
            str_append_cstr(&msg, "in ");
            str_append(&msg, target);
            str_append_cstr(&msg, ": ");
            str_append(&msg, m);
            push_diagnostic(&doc->diagnostics, sd->severity, line_start, 0, text_len, msg);
        }
        array_push(&out, *b);  // keep the directive itself (renders as nothing)
        for (size_t k = 0; k < sub.blocks.len; k++) {
            MepmlBlock *sb = &sub.blocks.items[k];
            if (sb->origin.len == 0) str_set(&sb->origin, pathv);
            array_push(&out, *sb);
        }
        sub.blocks.len = 0;  // (moved)
        for (size_t k = 0; k < sub.citations.len; k++) {
            const MepmlCitation *c = &sub.citations.items[k];
            if (mepml_document_citation(doc, view_of(&c->key))) continue;
            MepmlCitation *dst = mepml_document_citation_put(doc, view_of(&c->key));
            mepml_citation_copy(dst, c);
        }
        // Its header is inherited, and the importing document's own wins:
        // an option this document sets stays as it is, the title only
        // arrives if this document has none, and any other key (Author,
        // Date, ...) only if this document does not have it. `Import`
        // lines are not inherited -- they have already been expanded.
        StrMap own_keys;
        strmap_init(&own_keys, 1);
        for (size_t k = 0; k < doc->meta.len; k++) {
            Str key = STR_INIT;
            mepml__lower(view_of(&doc->meta.items[k].name), &key);
            bool a = false;
            strmap_put(&own_keys, view_of(&key), &a);
            str_free(&key);
        }
        // The sheets it names apply too, before this document's own (which
        // then override them), each resolved against the file that named it.
        for (size_t k = 0; k < sub.styles.len; k++) {
            const MepmlStyleRef *src = &sub.styles.items[k];
            MepmlStyleRef ref;
            ref.path = str_from(view_of(&src->path));
            ref.base = src->base.len == 0 ? str_from(pathv) : str_from(view_of(&src->base));
            ref.line = line_start;
            array_insert(&doc->styles, imported_styles, ref);
            imported_styles++;
        }
        for (size_t k = 0; k < sub.meta.len; k++) {
            const MepmlAttr *kv = &sub.meta.items[k];
            Str key = STR_INIT;
            mepml__lower(view_of(&kv->name), &key);
            const StrView kk = view_of(&key);
            bool push = true;
            if (sv_eq_lit(kk, "import") || sv_eq_lit(kk, "style")) {
                push = false;
            } else if (sv_eq_lit(kk, "option")) {
                MepmlOption o;
                mepml_option_init(&o);
                if (!mepml__parse_assignment(view_of(&kv->value), &o) ||
                    mepml_document_find_option(doc, view_of(&o.name)))
                    push = false;
                mepml_option_free(&o);
            } else if (sv_eq_lit(kk, "title")) {
                if (doc->title.len != 0) push = false;
                else str_set(&doc->title, view_of(&kv->value));
            } else if (strmap_has(&own_keys, kk)) {
                push = false;
            }
            if (push) mepml_attrs_push(&doc->meta, view_of(&kv->name), view_of(&kv->value));
            str_free(&key);
        }
        strmap_free(&own_keys);
        for (size_t k = 0; k < sub.options.len; k++) {
            const MepmlOption *o = &sub.options.items[k];
            if (mepml_document_find_option(doc, view_of(&o->name))) continue;
            MepmlOption copy;
            mepml_option_init(&copy);
            mepml_option_copy(&copy, o);
            array_push(&doc->options, copy);
        }
        mepml_document_free(&sub);
        str_free(&path);
    }
    // (Every block was moved into `out`.)
    free(doc->blocks.items);
    doc->blocks.items = out.items;
    doc->blocks.len = out.len;
    doc->blocks.cap = out.cap;
    // This file's own code blocks that include a file: their code is read
    // now (an imported file's were, in its own expand).
    for (size_t k = 0; k < doc->blocks.len; k++) {
        MepmlBlock *b = &doc->blocks.items[k];
        if (b->kind == MEPML_BLOCK_CODE && b->origin.len == 0) resolve_include(file, b, read, &doc->diagnostics);
    }
}

void mepml_parse_with_imports(StrView file, const StrView *lines, size_t n, const MepmlReader *read, MepmlDocument *out) {
    mepml__parse_raw(lines, n, false, out);
    StrList stack = STRLIST_INIT;
    strlist_push(&stack, file);
    StrMap included;
    strmap_init(&included, 1);
    expand(file, out, read, &stack, &included, true);
    strmap_free(&included);
    strlist_free(&stack);
    mepml__finish(out);
}

// ---------------------------------------------------------------------------
// A block and its file, kept together (see mepml_doc.h)

void mepml_block_lines(const MepmlBlock *b, const StrView *lines, size_t n, StrList *out) {
    for (int r = b->code_line_start; r <= b->code_line_end && r >= 0 && r < (int)n; ++r) strlist_push(out, lines[r]);
}

void mepml_include_key(const MepmlBlock *b, Str *out) {
    MepmlIncludeSpec spec = {STR_INIT, STR_INIT, STR_INIT, false};
    mepml_include_of(b, &spec);
    str_append(out, view_of(&b->include));
    str_push(out, '\n');
    str_append(out, view_of(&spec.lines));
    str_push(out, '\n');
    str_append(out, view_of(&spec.region));
    str_push(out, '\n');
    str_append_cstr(out, spec.dedent ? "1" : "0");
    mepml_include_spec_free(&spec);
}

void mepml_include_key_at(const MepmlDocument *doc, size_t block, Str *out) {
    if (block >= doc->blocks.len) return;
    Str key = STR_INIT;
    mepml_include_key(&doc->blocks.items[block], &key);
    int same = 0;
    for (size_t i = 0; i < block; ++i) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->kind == MEPML_BLOCK_CODE && b->origin.len == 0 && b->include.len != 0) {
            Str k = STR_INIT;
            mepml_include_key(b, &k);
            if (sv_eq(view_of(&k), view_of(&key))) ++same;
            str_free(&k);
        }
    }
    str_append(out, view_of(&key));
    if (same != 0) str_appendf(out, "\n%d", same);
    str_free(&key);
}

void mepml_include_own_lines(const MepmlBlock *b, const StrView *lines, size_t n, StrList *out) {
    StrList own = STRLIST_INIT;
    mepml_block_lines(b, lines, n, &own);
    MepmlIncludeSpec spec = {STR_INIT, STR_INIT, STR_INIT, false};
    mepml_include_of(b, &spec);
    const bool dedent = spec.dedent;
    mepml_include_spec_free(&spec);
    size_t indent = SV_NPOS;
    if (dedent) {
        for (size_t i = 0; i < own.len; i++) {
            const size_t lead = find_in_set(str_view(&own.items[i]), " \t", 0, false);
            if (lead != SV_NPOS && lead < indent) indent = lead;
        }
    }
    for (size_t i = 0; i < own.len; i++) {
        const StrView l = str_view(&own.items[i]);
        if (!dedent || indent == SV_NPOS || indent == 0) strlist_push(out, l);
        else strlist_push(out, l.len <= indent ? sv_make("", 0) : sv_tail(l, indent));
    }
    strlist_free(&own);
}

static void split_code(StrView code, StrList *out) {
    size_t from = 0;
    for (;;) {
        const size_t nl = sv_find_char(code, '\n', from);
        strlist_push(out, nl == SV_NPOS ? sv_tail(code, from) : sv_sub(code, from, nl - from));
        if (nl == SV_NPOS) break;
        from = nl + 1;
    }
}

static bool all_blank(const StrList *lines) {
    for (size_t i = 0; i < lines->len; i++)
        if (mepml__trim(str_view(&lines->items[i])).len != 0) return false;
    return true;
}

// The synced entry for `key`: its index, or where it would go (*found false).
static size_t synced_find(const MepmlSynced *s, StrView key, bool *found) {
    size_t lo = 0, hi = s->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(str_view(&s->items[mid].key), key) < 0) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < s->len && sv_eq(str_view(&s->items[lo].key), key);
    return lo;
}

static void push_edit(MepmlLineEdits *edits, const MepmlBlock *b, const StrList *file) {
    MepmlLineEdit e;
    e.row = b->code_line_start;
    e.row_end = b->code_line_end + 1 > b->code_line_start ? b->code_line_end + 1 : b->code_line_start;
    e.lines = (StrList)STRLIST_INIT;
    strlist_copy_into(&e.lines, file);
    array_push(edits, e);
}

void mepml_include_sync_edits(const MepmlDocument *doc, const StrView *lines, size_t n, MepmlSynced *synced,
                              StrList *notes, MepmlLineEdits *out) {
    for (size_t i = doc->blocks.len; i-- > 0;) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->kind != MEPML_BLOCK_CODE || b->origin.len != 0 || b->include.len == 0) continue;
        StrList file = STRLIST_INIT, own = STRLIST_INIT;
        split_code(view_of(&b->include_code), &file);
        mepml_include_own_lines(b, lines, n, &own);
        Str key = STR_INIT;
        mepml_include_key_at(doc, i, &key);
        MepmlIncludeSpec spec = {STR_INIT, STR_INIT, STR_INIT, false};
        mepml_include_of(b, &spec);
        const StrView shown = view_of(&spec.path);
        if (all_blank(&own)) {
            if (!strlist_equal(&own, &file)) push_edit(out, b, &file);
        } else if (!strlist_equal(&own, &file)) {
            bool found = false;
            const size_t at = synced ? synced_find(synced, view_of(&key), &found) : 0;
            if (found && strlist_equal(&synced->items[at].lines, &own)) {
                push_edit(out, b, &file);
                if (notes) {
                    Str note = STR_INIT;
                    str_append_cstr(&note, "block updated from ");
                    str_append(&note, shown);
                    strlist_push(notes, view_of(&note));
                    str_free(&note);
                }
            } else if (found && !strlist_equal(&synced->items[at].lines, &file)) {
                if (notes) {
                    Str note = STR_INIT;
                    str_append(&note, shown);
                    str_append_cstr(&note, " changed on disk and so did the block that includes it; the block keeps its lines");
                    strlist_push(notes, view_of(&note));
                    str_free(&note);
                }
            }
        }
        if (synced) {
            bool found = false;
            const size_t at = synced_find(synced, view_of(&key), &found);
            if (found) {
                strlist_free(&synced->items[at].lines);
                strlist_copy_into(&synced->items[at].lines, &file);
            } else {
                MepmlSyncedFile f;
                f.key = str_from(view_of(&key));
                f.lines = (StrList)STRLIST_INIT;
                strlist_copy_into(&f.lines, &file);
                array_insert(synced, at, f);
            }
        }
        mepml_include_spec_free(&spec);
        str_free(&key);
        strlist_free(&own);
        strlist_free(&file);
    }
}

void mepml_include_write_back(const MepmlBlock *b, const StrView *code, size_t n, StrList *file_lines) {
    if (b->include_first < 1 || b->include_last < b->include_first || b->include_last > (int)file_lines->len) return;
    StrList result = STRLIST_INIT;
    const size_t first = (size_t)(b->include_first - 1), last = (size_t)b->include_last;
    for (size_t i = 0; i < first; i++) strlist_push(&result, str_view(&file_lines->items[i]));
    for (size_t i = 0; i < n; i++) {
        if (mepml__trim(code[i]).len == 0) {
            strlist_push(&result, code[i]);
        } else {
            Str l = STR_INIT;
            str_append(&l, view_of(&b->include_indent));
            str_append(&l, code[i]);
            strlist_push(&result, view_of(&l));
            str_free(&l);
        }
    }
    for (size_t i = last; i < file_lines->len; i++) strlist_push(&result, str_view(&file_lines->items[i]));
    strlist_free(file_lines);
    *file_lines = result;
}

void mepml_include_lines_option(StrView spec, int count, Str *out) {
    const StrView s = mepml__trim(spec);
    int from = 0, to = 0;
    if (s.len == 0 || count < 1 || !parse_line_range(s, &from, &to)) return;
    const size_t sep_at = find_in_set(s, "-:", 0, true);
    const StrView sep = sep_at == SV_NPOS ? sv_make("-", 1) : sv_sub(s, sep_at, 1);
    if (sep_at != SV_NPOS && mepml__trim(sv_tail(s, sep_at + 1)).len == 0) return;  // `12-`: open, still fits
    if (sep_at != SV_NPOS && mepml__trim(sv_sub(s, 0, sep_at)).len == 0) {        // `-30`: from the start
        if (to == count) return;
        str_append(out, sep);
        str_appendf(out, "%d", count);
        return;
    }
    if (to - from + 1 == count) return;
    if (count == 1) {
        str_appendf(out, "%d", from);
        return;
    }
    str_appendf(out, "%d", from);
    str_append(out, sep);
    str_appendf(out, "%d", from + count - 1);
}

void mepml_fence_with_option(StrView fence, StrView name, StrView value, Str *out) {
    Str low_s = STR_INIT, want_s = STR_INIT;
    mepml__lower(fence, &low_s);
    mepml__lower(name, &want_s);
    const StrView low = view_of(&low_s), want = view_of(&want_s);
    // (HEAD looped forever on an empty name: the empty string is found
    // where the search starts, every time. There is no such option.)
    if (want.len == 0) {
        str_append(out, fence);
        goto done;
    }
    size_t at = 0;
    for (;;) {
        at = sv_find(low, want, at);
        if (at == SV_NPOS) {
            str_append(out, fence);
            goto done;
        }
        const bool starts = at == 0 || !(isalnum((unsigned char)low.ptr[at - 1]) || low.ptr[at - 1] == '_');
        size_t eq = at + want.len;
        while (eq < low.len && (low.ptr[eq] == ' ' || low.ptr[eq] == '\t')) ++eq;
        if (starts && eq < low.len && low.ptr[eq] == '=') {
            size_t v = eq + 1;
            while (v < fence.len && (fence.ptr[v] == ' ' || fence.ptr[v] == '\t')) ++v;
            size_t end = v;
            if (v < fence.len && (fence.ptr[v] == '"' || fence.ptr[v] == '\'')) {
                end = sv_find_char(fence, fence.ptr[v], v + 1);
                end = end == SV_NPOS ? fence.len : end + 1;
                str_append(out, sv_sub(fence, 0, v));
                str_push(out, fence.ptr[v]);
                str_append(out, value);
                str_push(out, fence.ptr[v]);
                str_append(out, sv_tail(fence, end));
                goto done;
            }
            while (end < fence.len && fence.ptr[end] != ',' && fence.ptr[end] != '}' && fence.ptr[end] != ')' &&
                   fence.ptr[end] != ' ' && fence.ptr[end] != '\t')
                ++end;
            str_append(out, sv_sub(fence, 0, v));
            str_append(out, value);
            str_append(out, sv_tail(fence, end));
            goto done;
        }
        at += want.len;
    }
done:
    str_free(&low_s);
    str_free(&want_s);
}

void mepml_set_code_option_on_line(StrView line, StrView name, StrView value, Str *out) {
    if (name.len == 0) {
        str_append(out, line);
        return;
    }
    const size_t indent = find_in_set(line, " \t", 0, false);
    if (indent == SV_NPOS) {
        str_append(out, line);
        return;
    }
    const StrView text = mepml__trim(sv_tail(line, indent));
    Str want_s = STR_INIT, encoded = STR_INIT;
    mepml__lower(name, &want_s);
    const StrView want = view_of(&want_s);
    if (find_in_set(value, " \t\n,{}\"'\\", 0, true) != SV_NPOS) {
        str_push(&encoded, '"');
        for (size_t k = 0; k < value.len; k++) {
            const char c = value.ptr[k];
            if (c == '\n') str_append_cstr(&encoded, "\\n");
            else if (c == '\t') str_append_cstr(&encoded, "\\t");
            else {
                if (c == '\\' || c == '"') str_push(&encoded, '\\');
                str_push(&encoded, c);
            }
        }
        str_push(&encoded, '"');
    } else {
        str_append(&encoded, value);
    }
    StrList options = STRLIST_INIT, updated = STRLIST_INIT;
    Str lang = STR_INIT;
    if (starts_with(text, "//?")) {
        const size_t colon = sv_find_char(text, ':', 3);
        if (colon == SV_NPOS) {
            str_append(out, line);
            goto done;
        }
        const StrView key = mepml__trim(sv_sub(text, 3, colon - 3));
        if (mepml__lower_eq(key, "option")) {
            MepmlOption option;
            mepml_option_init(&option);
            Str oname = STR_INIT;
            const bool ok = mepml__parse_assignment(sv_tail(text, colon + 1), &option);
            if (ok) mepml__lower(view_of(&option.name), &oname);
            if (!ok || !sv_eq(view_of(&oname), want)) {
                str_append(out, line);
            } else if (value.len != 0) {
                str_append(out, sv_sub(line, 0, indent));
                str_append_cstr(out, "//? ");
                str_append(out, key);
                str_append_cstr(out, ": ");
                str_append(out, view_of(&option.name));
                str_push(out, '=');
                str_append(out, view_of(&encoded));
            }
            str_free(&oname);
            mepml_option_free(&option);
            goto done;
        }
        {
            Str lk = STR_INIT;
            mepml__lower(key, &lk);
            const bool same = sv_eq(view_of(&lk), want);
            str_free(&lk);
            if (!same) {
                str_append(out, line);
                goto done;
            }
        }
        if (value.len != 0) {
            str_append(out, sv_sub(line, 0, indent));
            str_append_cstr(out, "//? ");
            str_append(out, key);
            str_append_cstr(out, ": ");
            str_append(out, view_of(&encoded));
        }
        goto done;
    }
    if (!starts_with(text, "```")) {
        str_append(out, line);
        goto done;
    }
    {
        const StrView head = mepml__trim(sv_tail(text, 3));
        const size_t brace = sv_find_char(head, '{', 0);
        str_set(&lang, brace == SV_NPOS ? head : mepml__trim(sv_sub(head, 0, brace)));
        if (brace != SV_NPOS) {
            const size_t close = sv_rfind_char(head, '}');
            mepml__split_options(substr(head, brace + 1, close == SV_NPOS ? SV_NPOS : close - brace - 1), &options);
            if (brace == 0 && options.len != 0 && sv_find_char(str_view(&options.items[0]), '=', 0) == SV_NPOS) {
                str_set(&lang, str_view(&options.items[0]));
                str_free(&options.items[0]);
                memmove(options.items, options.items + 1, (options.len - 1) * sizeof *options.items);
                options.len--;
            }
        }
        bool found = false;
        for (size_t k = 0; k < options.len; k++) {
            const StrView option = str_view(&options.items[k]);
            const size_t eq = sv_find_char(option, '=', 0);
            const StrView key = mepml__trim(eq == SV_NPOS ? option : sv_sub(option, 0, eq));
            Str lk = STR_INIT;
            mepml__lower(key, &lk);
            const bool same = sv_eq(view_of(&lk), want);
            str_free(&lk);
            if (!same) {
                strlist_push(&updated, option);
                continue;
            }
            if (!found && value.len != 0) {
                Str o = STR_INIT;
                str_append(&o, key);
                str_push(&o, '=');
                str_append(&o, view_of(&encoded));
                strlist_push(&updated, view_of(&o));
                str_free(&o);
            }
            found = true;
        }
        if (!found && value.len == 0) {
            str_append(out, line);
            goto done;
        }
        if (!found) {
            Str o = STR_INIT;
            str_append(&o, name);
            str_push(&o, '=');
            str_append(&o, view_of(&encoded));
            strlist_push(&updated, view_of(&o));
            str_free(&o);
        }
        str_append(out, sv_sub(line, 0, indent));
        str_append_cstr(out, "```");
        if (updated.len == 0) {
            str_append(out, view_of(&lang));
            goto done;
        }
        str_push(out, '{');
        str_append(out, view_of(&lang));
        for (size_t k = 0; k < updated.len; k++) {
            if (out->ptr[out->len - 1] != '{') str_append_cstr(out, ", ");
            str_append(out, str_view(&updated.items[k]));
        }
        str_push(out, '}');
    }
done:
    str_free(&lang);
    strlist_free(&options);
    strlist_free(&updated);
    str_free(&want_s);
    str_free(&encoded);
}

// ---------------------------------------------------------------------------
// User commands and export conditions

static const char *const kKnownFormatTags[] = {"html",  "slides", "tex",  "latex", "pdf",  "beamer",     "md",
                                               "markdown", "org",  "txt",  "text",  "rtf",  "docx",       "word",
                                               "odt",   "office", "pptx", "powerpoint", "odp", "impress",
                                               "present",
                                               // (not an export: `\raw(style, ...)` is a style sheet in the document)
                                               "style"};

const char *const *mepml_known_format_tags(size_t *count) {
    *count = sizeof kKnownFormatTags / sizeof kKnownFormatTags[0];
    return kKnownFormatTags;
}

typedef struct FormatsState {
    const StrView *tags;
    size_t ntags;
    bool any_positive, positive, negative;
} FormatsState;

static void formats_flush(FormatsState *st, Str *w) {
    Str t_s = STR_INIT;
    mepml__lower(view_of(w), &t_s);
    str_clear(w);
    StrView t = view_of(&t_s);
    if (t.len == 0) {
        str_free(&t_s);
        return;
    }
    const bool neg = t.ptr[0] == '!';
    if (neg) t = sv_tail(t, 1);
    bool hit = sv_eq_lit(t, "*");
    for (size_t i = 0; i < st->ntags; i++) {
        if (hit) break;
        Str g = STR_INIT;
        mepml__lower(st->tags[i], &g);
        hit = sv_eq(view_of(&g), t);
        str_free(&g);
    }
    if (neg) {
        st->negative = st->negative || hit;
    } else {
        st->any_positive = true;
        st->positive = st->positive || hit;
    }
    str_free(&t_s);
}

bool mepml_formats_match(StrView formats, const StrView *tags, size_t ntags) {
    FormatsState st = {tags, ntags, false, false, false};
    Str w = STR_INIT;
    for (size_t k = 0; k < formats.len; k++) {
        const char c = formats.ptr[k];
        if (mepml__is_space(c) || c == '|') formats_flush(&st, &w);
        else str_push(&w, c);
    }
    formats_flush(&st, &w);
    str_free(&w);
    return (st.positive || !st.any_positive) && !st.negative && (st.any_positive || mepml__trim(formats).len != 0);
}

// Text-level expansion of commands, \when/\otherwise and \raw for one
// export (see mepml_expand_commands).
typedef struct CommandExpander {
    const MepmlCommands *commands;
    const StrView *tags;
    size_t ntags;
    StrList *errors;
    int line;  // the block being expanded, for messages
} CommandExpander;

static void ex_error(CommandExpander *ex, StrView msg) {
    if (!ex->errors) return;
    Str e = STR_INIT;
    str_appendf(&e, "line %d: ", ex->line + 1);
    str_append(&e, msg);
    strlist_push(ex->errors, view_of(&e));
    str_free(&e);
}

// `body` with #param, #{param} and #1..#9 replaced by `args`; ## is #.
// A # before anything else -- a colour's #2c7fb8, a #word that names
// no parameter -- stays as written. Appended to *out.
static void ex_substitute(StrView body, const StrList *params, const StrList *args, Str *out) {
    const int n = mepml__len(body);
    for (int i = 0; i < n; ++i) {
        const char c = body.ptr[i];
        if (c != '#') {
            str_push(out, c);
            continue;
        }
        const char d = mepml__at(body, i + 1);
        if (d == '#') {
            str_push(out, '#');
            ++i;
        } else if (d >= '1' && d <= '9' && !mepml__is_alpha(mepml__at(body, i + 2)) && !mepml__is_digit(mepml__at(body, i + 2))) {
            // #1..#9 -- but not the start of a longer word: #2c7fb8 is a colour
            const size_t k = (size_t)(d - '1');
            if (k < args->len) str_append(out, str_view(&args->items[k]));
            ++i;
        } else if (d == '{' || mepml__is_alpha(d) || d == '_') {
            const bool braced = d == '{';
            int j = i + (braced ? 2 : 1);
            const int from = j;
            while (j < n && (mepml__is_alpha(body.ptr[j]) || mepml__is_digit(body.ptr[j]) || body.ptr[j] == '_')) ++j;
            const StrView name = mepml__sub(body, from, j);
            size_t idx = params->len;
            for (size_t p = 0; p < params->len; p++)
                if (sv_eq(str_view(&params->items[p]), name)) {
                    idx = p;
                    break;
                }
            if (idx == params->len || (braced && mepml__at(body, j) != '}')) {
                str_push(out, '#');  // not a parameter: as written
                continue;
            }
            str_append(out, str_view(&args->items[idx]));
            i = braced ? j : j - 1;
        } else {
            str_push(out, '#');
        }
    }
}

// Whether s[i..] starts a `\when(` or `\otherwise(`; sets *name.
static bool ex_chain_start(StrView s, int i, const char **name) {
    static const char *const words[] = {"when", "otherwise"};
    for (size_t w = 0; w < 2; w++) {
        char lit[16];
        snprintf(lit, sizeof lit, "\\%s(", words[w]);
        if (starts_with(sv_tail(s, (size_t)i), lit)) {
            *name = words[w];
            return true;
        }
    }
    return false;
}

static bool ex_formats_match(const CommandExpander *ex, StrView formats) { return mepml_formats_match(formats, ex->tags, ex->ntags); }

// A \when(...) chain starting at s[i]: the text of its first branch that
// matches (an \otherwise matches when nothing before it did), with
// *end just past the chain. Appended to *out.
static void ex_chain(CommandExpander *ex, StrView s, int i, int *end, Str *out) {
    bool chosen = false;
    StrView pick = {"", 0};
    const char *name = NULL;
    int k = i;
    *end = i;
    while (ex_chain_start(s, k, &name)) {
        const int open = k + 1 + (int)strlen(name);
        const int g = mepml__read_group(s, open, mepml__len(s), false);
        if (g < 0) break;
        if (strcmp(name, "when") == 0) {
            MepmlInts comma = {NULL, 0, 0};
            mepml__arg_commas(s, open + 1, g - 1, 1, &comma);
            if (comma.len == 0) {
                ex_error(ex, SV_LIT("\\when needs formats and text: \\when(html, text)"));
            } else if (!chosen && ex_formats_match(ex, mepml__sub(s, open + 1, comma.items[0]))) {
                pick = mepml__sub(s, comma.items[0] + 1, g - 1);
                chosen = true;
            }
            free(comma.items);
        } else if (!chosen) {
            pick = mepml__sub(s, open + 1, g - 1);
            chosen = true;
        }
        *end = g;
        if (strcmp(name, "otherwise") == 0) break;
        int m = g;
        while (m < mepml__len(s) && mepml__is_space(s.ptr[m])) ++m;
        const char *next = NULL;
        if (!ex_chain_start(s, m, &next)) break;
        k = m;
    }
    str_append(out, mepml__trim(pick));
}

// Appended to *out (which the caller gives empty: what is already in it is
// this expansion's own output so far).
static void ex_run(CommandExpander *ex, StrView s, int depth, Str *out) {
    if (depth > 64) {
        ex_error(ex, SV_LIT("commands nest more than 64 deep (does one call itself?)"));
        str_append(out, s);
        return;
    }
    const int n = mepml__len(s);
    int i = 0;
#define COPY_TO(to)                                     \
    do {                                                \
        const int to_ = (to);                           \
        str_append(out, mepml__sub(s, i, to_));         \
        i = to_;                                        \
    } while (0)
    while (i < n) {
        const char c = s.ptr[i];
        if (c == '`') {  // verbatim: as written
            const size_t close = sv_find_char(s, '`', (size_t)i + 1);
            COPY_TO(close == SV_NPOS ? i + 1 : (int)close + 1);
            continue;
        }
        if (c == '$') {  // maths: as written
            const bool dbl = mepml__at(s, i + 1) == '$';
            const size_t close = find_lit(s, dbl ? "$$" : "$", (size_t)(i + (dbl ? 2 : 1)));
            COPY_TO(close == SV_NPOS ? i + 1 : (int)close + (dbl ? 2 : 1));
            continue;
        }
        if (c != '\\') {
            COPY_TO(i + 1);
            continue;
        }
        if (mepml__at(s, i + 1) == '(') {  // \( maths \)
            const size_t close = find_lit(s, "\\)", (size_t)i + 2);
            COPY_TO(close == SV_NPOS ? i + 2 : (int)close + 2);
            continue;
        }
        int j = i + 1;
        while (j < n && mepml__is_alpha(s.ptr[j])) ++j;
        const StrView name = mepml__sub(s, i + 1, j);
        const MepmlUserCommand *cmd = mepml_commands_get(ex->commands, name);
        const bool ours = sv_eq_lit(name, "when") || sv_eq_lit(name, "otherwise") || sv_eq_lit(name, "raw") || cmd != NULL;
        const int g = ours && mepml__at(s, j) == '(' ? mepml__read_group(s, j, n, false) : -1;
        if (g < 0) {
            COPY_TO(j > i + 1 ? j : (n < i + 2 ? n : i + 2));  // `\name` or an escape, as written
            continue;
        }
        Str repl = STR_INIT;
        int end = g;
        if (sv_eq_lit(name, "raw")) {
            MepmlInts comma = {NULL, 0, 0};
            mepml__arg_commas(s, j + 1, g - 1, 1, &comma);
            if (comma.len == 0 || ex_formats_match(ex, mepml__sub(s, j + 1, comma.items[0]))) str_append(&repl, mepml__sub(s, i, g));
            free(comma.items);
        } else if (sv_eq_lit(name, "when") || sv_eq_lit(name, "otherwise")) {
            Str chain = STR_INIT;
            ex_chain(ex, s, i, &end, &chain);
            ex_run(ex, view_of(&chain), depth + 1, &repl);
            str_free(&chain);
        } else {
            StrList args = STRLIST_INIT;
            const size_t max = cmd->params.len == 0 ? 0 : cmd->params.len - 1;
            int from = j + 1;
            MepmlInts commas = {NULL, 0, 0};
            mepml__arg_commas(s, j + 1, g - 1, max, &commas);
            for (size_t k = 0; k < commas.len; k++) {
                strlist_push(&args, mepml__trim(mepml__sub(s, from, commas.items[k])));
                from = commas.items[k] + 1;
            }
            free(commas.items);
            if (cmd->params.len != 0) strlist_push(&args, mepml__trim(mepml__sub(s, from, g - 1)));
            if (args.len == 1 && args.items[0].len == 0 && cmd->params.len > 1) {
                strlist_free(&args);
                args = (StrList)STRLIST_INIT;
            }
            while (args.len < cmd->params.len) {
                Str msg = STR_INIT;
                str_push(&msg, '\\');
                str_append(&msg, name);
                str_append_cstr(&msg, " is missing its argument '");
                str_append(&msg, str_view(&cmd->params.items[args.len]));
                str_push(&msg, '\'');
                ex_error(ex, view_of(&msg));
                str_free(&msg);
                strlist_push(&args, sv_make("", 0));
            }
            Str body = STR_INIT;
            ex_substitute(view_of(&cmd->body), &cmd->params, &args, &body);
            ex_run(ex, view_of(&body), depth + 1, &repl);
            str_free(&body);
            strlist_free(&args);
        }
        // Something that expanded to nothing, alone on its line, takes
        // the line with it (so no stray blank line splits a paragraph).
        if (repl.len == 0) {
            size_t back = out->len;
            while (back > 0 && (out->ptr[back - 1] == ' ' || out->ptr[back - 1] == '\t')) --back;
            int fwd = end;
            while (fwd < n && (s.ptr[fwd] == ' ' || s.ptr[fwd] == '\t')) ++fwd;
            if ((back == 0 || out->ptr[back - 1] == '\n') && (fwd >= n || s.ptr[fwd] == '\n')) {
                str_truncate(out, back);
                if (fwd < n) ++fwd;
                else if (out->len != 0) str_truncate(out, out->len - 1);  // the text ends here: drop the break before
                end = fwd;
            } else if (back < out->len && (end >= n || memchr(" \t\n.,;:!?)", s.ptr[end], 10) != NULL)) {
                str_truncate(out, back);  // and in a line, no doubled space (or one before a full stop)
            }
        }
        str_append(out, view_of(&repl));
        str_free(&repl);
        i = end;
    }
#undef COPY_TO
}

static void push_text(StrList *out, StrView text) {
    size_t k = 0;
    while (true) {
        const size_t e = sv_find_char(text, '\n', k);
        strlist_push(out, e == SV_NPOS ? sv_tail(text, k) : sv_sub(text, k, e - k));
        if (e == SV_NPOS) break;
        k = e + 1;
    }
}

void mepml_expand_commands(const StrView *lines, size_t n_lines, const MepmlCommands *commands, const StrView *tags,
                           size_t ntags, StrList *errors, StrList *out) {
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse(lines, n_lines, false, &doc);
    CommandExpander ex = {commands, tags, ntags, errors, 0};
    int next = 0;  // the next line of `lines` not yet written
    for (size_t bi = 0; bi < doc.blocks.len; bi++) {
        const MepmlBlock *b = &doc.blocks.items[bi];
        if (b->line_start < next) continue;
        for (; next < b->line_start; ++next) strlist_push(out, lines[next]);
        next = b->line_end + 1;
        switch (b->kind) {
            case MEPML_BLOCK_DEFINE:
                break;  // gone from the export
            case MEPML_BLOCK_CODE:
            case MEPML_BLOCK_MATH_BLOCK:
            case MEPML_BLOCK_SVG:  // (markup, not mepml text)
            case MEPML_BLOCK_HTML:
            case MEPML_BLOCK_META:
            case MEPML_BLOCK_COMMENT:
            case MEPML_BLOCK_CALLOUT:
            case MEPML_BLOCK_CITATION:
            case MEPML_BLOCK_IMPORT:
            case MEPML_BLOCK_BIBLIOGRAPHY:
            case MEPML_BLOCK_TABLE_OF_CONTENTS:
            case MEPML_BLOCK_SLIDE_BEGIN:
            case MEPML_BLOCK_SLIDE_END:
            case MEPML_BLOCK_BOX_END:
            case MEPML_BLOCK_LAYOUT_BEGIN:
            case MEPML_BLOCK_LAYOUT_END:
            case MEPML_BLOCK_RULE:
                for (int k = b->line_start; k <= b->line_end; ++k) strlist_push(out, lines[k]);
                break;
            case MEPML_BLOCK_PARAGRAPH:
            case MEPML_BLOCK_HEADING:
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
            case MEPML_BLOCK_TABLE:
            case MEPML_BLOCK_LIST:
            case MEPML_BLOCK_ABSTRACT:
            case MEPML_BLOCK_BOX_BEGIN:  // its title and first paragraph
            case MEPML_BLOCK_RAW:
            case MEPML_BLOCK_COMMAND: {
                ex.line = b->line_start;
                Str text = STR_INIT;
                ex_run(&ex, view_of(&b->text), 0, &text);
                // A block that expanded to nothing leaves no line behind.
                if (mepml__trim(view_of(&text)).len != 0) push_text(out, view_of(&text));
                str_free(&text);
                break;
            }
        }
    }
    for (; next < (int)n_lines; ++next) strlist_push(out, lines[next]);
    mepml_document_free(&doc);
}

// The reader an export's imports are read through: each file as read,
// with the document's commands expanded in it.
typedef struct ExpandedReader {
    const MepmlReader *read;
    const MepmlCommands *commands;
    const StrView *tags;
    size_t ntags;
} ExpandedReader;

static bool expanded_read(void *ctx, StrView path, StrList *lines) {
    const ExpandedReader *r = ctx;
    StrList raw = STRLIST_INIT;
    if (!read_file(r->read, path, &raw)) {
        // (What a failed read left in the list is ignored, as before.)
        strlist_copy_into(lines, &raw);
        strlist_free(&raw);
        return false;
    }
    StrView *v = views_of(&raw);
    StrList expanded = STRLIST_INIT;
    mepml_expand_commands(v, raw.len, r->commands, r->tags, r->ntags, NULL, &expanded);
    free(v);
    strlist_free(&raw);
    strlist_free(lines);
    *lines = expanded;
    return true;
}

void mepml_parse_for_export(StrView file, const StrView *lines, size_t n, const MepmlReader *read, const StrView *tags,
                            size_t ntags, MepmlDocument *out) {
    // The commands come from the document as written, imports included;
    // then every file is expanded as it is read.
    MepmlDocument written;
    mepml_document_init(&written);
    mepml_parse_with_imports(file, lines, n, read, &written);
    const MepmlCommands *commands = &written.commands;
    ExpandedReader er = {read, commands, tags, ntags};
    const MepmlReader expanded = {expanded_read, &er};
    StrList errors = STRLIST_INIT, ex_lines = STRLIST_INIT;
    mepml_expand_commands(lines, n, commands, tags, ntags, &errors, &ex_lines);
    {
        StrView *v = views_of(&ex_lines);
        mepml_parse_with_imports(file, v, ex_lines.len, &expanded, out);
        free(v);
    }
    for (size_t k = 0; k < errors.len; k++) {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "expanding commands: ");
        str_append(&msg, str_view(&errors.items[k]));
        push_diagnostic(&out->diagnostics, MEPML_SEVERITY_WARNING, 0, 0, 0, msg);
    }
    mepml_commands_copy(&out->commands, commands);
    strlist_free(&out->export_tags);
    out->export_tags = (StrList)STRLIST_INIT;
    for (size_t k = 0; k < ntags; k++) strlist_push(&out->export_tags, tags[k]);
    // The sheets the export is styled with (the files as they are, not
    // expanded: a sheet has no commands).
    mepml_load_style_sheets(out, file, read);
    // ... and the ones written in the document (`\raw(style, ...)`, which
    // the expansion above took out with every other export's \raw).
    StrList inline_sheets = STRLIST_INIT;
    mepml_inline_style_sheets(&written, &inline_sheets);
    for (size_t k = 0; k < inline_sheets.len; k++) {
        const MepmlSheet *sheet = mepml_style_parse(str_view(&inline_sheets.items[k]), file);
        array_push(&out->sheets, sheet);
    }
    strlist_free(&inline_sheets);
    strlist_free(&ex_lines);
    strlist_free(&errors);
    mepml_document_free(&written);
}

// ---------------------------------------------------------------------------
// Results

// The first place from `from` on where `s` lowercased holds `low` (which
// is lowercase): Lower(s).find(low, from).
static size_t lower_find(StrView s, const char *low, size_t from) {
    const size_t n = strlen(low);
    if (from > s.len || n > s.len - from) return SV_NPOS;
    for (size_t i = from; i + n <= s.len; i++) {
        size_t k = 0;
        while (k < n && (char)tolower((unsigned char)s.ptr[i + k]) == low[k]) k++;
        if (k == n) return i;
    }
    return SV_NPOS;
}

// Lower(s).rfind(low).
static size_t lower_rfind(StrView s, const char *low) {
    const size_t n = strlen(low);
    if (n > s.len) return SV_NPOS;
    for (size_t i = s.len - n + 1; i-- > 0;) {
        size_t k = 0;
        while (k < n && (char)tolower((unsigned char)s.ptr[i + k]) == low[k]) k++;
        if (k == n) return i;
    }
    return SV_NPOS;
}

void mepml_html_result_fragment(StrView raw, Str *out) {
    // An XML prolog (`<?xml ...?>`, which an SVG file starts with) is no
    // part of the page.
    Str html_s = str_from(raw);
    for (size_t at = lower_find(view_of(&html_s), "<?xml", 0); at != SV_NPOS; at = lower_find(view_of(&html_s), "<?xml", at)) {
        const size_t end = find_lit(view_of(&html_s), "?>", at);
        str_erase(&html_s, at, end == SV_NPOS ? html_s.len - at : end + 2 - at);
    }
    const StrView html = view_of(&html_s);
    const size_t body = lower_find(html, "<body", 0);
    if (body == SV_NPOS) {
        // A fragment -- but drop a stray doctype.
        const size_t dt = lower_find(html, "<!doctype", 0);
        if (dt == SV_NPOS) {
            str_append(out, html);
        } else {
            const size_t gt = sv_find_char(html, '>', dt);
            if (gt == SV_NPOS) {
                str_append(out, html);
            } else {
                str_append(out, sv_sub(html, 0, dt));
                str_append(out, sv_tail(html, gt + 1));
            }
        }
        str_free(&html_s);
        return;
    }
    Str res = STR_INIT;
    for (size_t at = lower_find(html, "<style", 0); at != SV_NPOS && at < body; at = lower_find(html, "<style", at + 1)) {
        const size_t end = lower_find(html, "</style>", at);
        if (end == SV_NPOS) break;
        str_append(&res, sv_sub(html, at, end + 8 - at));
        str_push(&res, '\n');
    }
    const size_t open_end = sv_find_char(html, '>', body);
    if (open_end == SV_NPOS) {
        str_append(out, html);
        str_free(&res);
        str_free(&html_s);
        return;
    }
    const size_t close = lower_rfind(html, "</body>");
    str_append(&res, substr(html, open_end + 1, close == SV_NPOS || close < open_end ? SV_NPOS : close - open_end - 1));
    str_append(out, view_of(&res));
    str_free(&res);
    str_free(&html_s);
}

void mepml_result_format_for(const MepmlBlock *b, Str *out) {
    for (size_t k = 0; k < b->options.len; k++) {
        const MepmlOption *o = &b->options.items[k];
        if (!mepml__lower_eq(view_of(&o->name), "results") && !mepml__lower_eq(view_of(&o->name), "output")) continue;
        Str v_s = STR_INIT;
        mepml__lower(mepml__trim(view_of(&o->value.s)), &v_s);
        const StrView v = view_of(&v_s);
        // SVG is drawn as HTML is: an <svg> element is a page fragment.
        if (find_lit(v, "html", 0) != SV_NPOS || find_lit(v, "svg", 0) != SV_NPOS) {
            str_append_cstr(out, "html");
            str_free(&v_s);
            return;
        }
        // knitr's `results='asis'` and org's `:results raw` mean the same.
        static const char *const words[] = {"markdown", "md", "asis", "raw"};
        for (size_t w = 0; w < 4; w++) {
            const size_t at = find_lit(v, words[w], 0);
            const size_t end = at + strlen(words[w]);
            if (at != SV_NPOS && (at == 0 || !mepml__is_alpha(v.ptr[at - 1])) && (end >= v.len || !mepml__is_alpha(v.ptr[end]))) {
                str_append_cstr(out, "markdown");
                str_free(&v_s);
                return;
            }
        }
        str_free(&v_s);
    }
}

void mepml_result_format_for_output(const MepmlBlock *b, StrView output, Str *out) {
    Str f = STR_INIT;
    mepml_result_format_for(b, &f);
    if (f.len != 0) {
        str_append(out, view_of(&f));
        str_free(&f);
        return;
    }
    str_free(&f);
    // Text asked for by name (org's `:results verbatim`) stays text.
    for (size_t k = 0; k < b->options.len; k++) {
        const MepmlOption *o = &b->options.items[k];
        if (!mepml__lower_eq(view_of(&o->name), "results") && !mepml__lower_eq(view_of(&o->name), "output")) continue;
        Str v_s = STR_INIT;
        mepml__lower(mepml__trim(view_of(&o->value.s)), &v_s);
        const bool text = find_lit(view_of(&v_s), "verbatim", 0) != SV_NPOS || find_lit(view_of(&v_s), "text", 0) != SV_NPOS;
        str_free(&v_s);
        if (text) return;
    }
    // Output that is one SVG image (an optional <?xml?> prolog, then
    // <svg ...> ... </svg>) is a picture, drawn as one.
    Str t_s = STR_INIT;
    mepml__lower(mepml__trim(output), &t_s);
    const StrView t = view_of(&t_s);
    size_t at = 0;
    bool ok = true;
    if (starts_with(t, "<?xml")) {
        const size_t gt = find_lit(t, "?>", 0);
        if (gt == SV_NPOS) ok = false;
        else {
            at = find_in_set(t, " \t\r\n", gt + 2, false);
            if (at == SV_NPOS) ok = false;
        }
    }
    if (ok && (!starts_with(sv_tail(t, at), "<svg") || t.len < at + 5 || mepml__is_alpha(t.ptr[at + 4]))) ok = false;
    if (ok && (t.len < 6 || memcmp(t.ptr + t.len - 6, "</svg>", 6) != 0)) ok = false;
    if (ok) str_append_cstr(out, "html");
    str_free(&t_s);
}

void mepml_format_results(StrView output, StrView format, StrList *out) {
    if (format.len == 0) {
        strlist_push_cstr(out, "// result_begin:");
    } else {
        Str h = STR_INIT;
        str_append_cstr(&h, "// result_begin: ");
        str_append(&h, format);
        strlist_push(out, view_of(&h));
        str_free(&h);
    }
    StrView o = output;
    while (o.len != 0 && (o.ptr[o.len - 1] == '\n' || o.ptr[o.len - 1] == '\r')) o.len--;
    const bool raw = sv_eq_lit(format, "markdown");
    // Markdown is written as it is, to be read as the document's own; the
    // blank lines a printer puts before and after a table go.
    if (raw) {
        size_t lead = 0;
        while (lead < o.len && (o.ptr[lead] == '\n' || o.ptr[lead] == '\r')) ++lead;
        o = sv_tail(o, lead);
    }
    size_t k = 0;
    if (o.len != 0) {
        while (true) {
            const size_t e = sv_find_char(o, '\n', k);
            StrView ln = e == SV_NPOS ? sv_tail(o, k) : sv_sub(o, k, e - k);
            if (ln.len != 0 && ln.ptr[ln.len - 1] == '\r') ln.len--;
            if (raw) {
                strlist_push(out, ln);
            } else if (ln.len == 0) {
                strlist_push_cstr(out, "//");
            } else {
                Str l = STR_INIT;
                str_append_cstr(&l, "// ");
                str_append(&l, ln);
                strlist_push(out, view_of(&l));
                str_free(&l);
            }
            if (e == SV_NPOS) break;
            k = e + 1;
        }
    }
    strlist_push_cstr(out, "// result_end");
}

void mepml_results_replace_range(const MepmlBlock *b, int *first, int *last) {
    if (b->result_line_start >= 0) {
        *first = b->result_line_start;
        *last = b->result_line_end + 1;
    } else {
        int close = b->code_line_end + 1;
        *first = *last = close + 1;
    }
}

// ---------------------------------------------------------------------------
// What the exports show of a code block

void mepml_code_exports(const MepmlDocument *doc, const MepmlBlock *b, bool *code, bool *results, StrView fallback) {
    // org-babel's :exports, from the document's header (`//? Exports:` or an
    // `exports` option), then the block's own `exports=` or knitr's `echo=`.
    Str mode = str_from(fallback);
    for (size_t k = 0; k < doc->meta.len; k++) {
        if (mepml__lower_eq(mepml__trim(view_of(&doc->meta.items[k].name)), "exports")) {
            str_clear(&mode);
            mepml__lower(mepml__trim(view_of(&doc->meta.items[k].value)), &mode);
        }
    }
    const MepmlOption *opt = mepml_document_find_option(doc, SV_LIT("exports"));
    if (opt) {
        str_clear(&mode);
        mepml__lower(mepml__trim(view_of(&opt->value.s)), &mode);
    }
    for (size_t k = 0; k < b->options.len; k++) {
        const MepmlOption *o = &b->options.items[k];
        Str v = STR_INIT;
        mepml__lower(mepml__trim(view_of(&o->value.s)), &v);
        if (mepml__lower_eq(view_of(&o->name), "exports")) str_set(&mode, view_of(&v));
        if (mepml__lower_eq(view_of(&o->name), "echo")) {
            const StrView vv = view_of(&v);
            str_set(&mode, sv_from_cstr(sv_eq_lit(vv, "false") || sv_eq_lit(vv, "no") || sv_eq_lit(vv, "0") || sv_eq_lit(vv, "nil")
                                            ? "results"
                                            : "both"));
        }
        str_free(&v);
    }
    const StrView m = view_of(&mode);
    *code = !sv_eq_lit(m, "results") && !sv_eq_lit(m, "none");
    *results = !sv_eq_lit(m, "code") && !sv_eq_lit(m, "none");
    str_free(&mode);
}

void mepml_export_hidden(const MepmlDocument *doc, MepmlBools *out) {
    const size_t base = out->len;
    for (size_t i = 0; i < doc->blocks.len; ++i) array_push(out, false);
    for (size_t i = 0; i < doc->blocks.len; ++i) {
        const MepmlBlock *c = &doc->blocks.items[i];
        if (c->kind != MEPML_BLOCK_CODE || !sv_eq_lit(view_of(&c->result_format), "markdown") || c->result_line_start < 0) continue;
        bool code = true, results = true;
        mepml_code_exports(doc, c, &code, &results, SV_LIT("both"));
        if (results) continue;
        for (size_t j = i + 1; j < doc->blocks.len && sv_eq(view_of(&doc->blocks.items[j].origin), view_of(&c->origin)) &&
                               doc->blocks.items[j].line_start < c->result_line_end;
             ++j)
            out->items[base + j] = true;
    }
}

// ---------------------------------------------------------------------------
// Tables

// Small int lists on the stack (heap past `small`): the block parser asks
// for the cells of most table-looking lines, twice.
typedef struct CellInts {
    int *p;
    size_t n, cap;
    int small[64];
} CellInts;
static void cell_ints_init(CellInts *l) {
    l->p = l->small;
    l->n = 0;
    l->cap = sizeof l->small / sizeof l->small[0];
}
static void cell_ints_push(CellInts *l, int v) {
    if (l->n == l->cap) {
        int *grown = (int *)xmalloc(xmul(l->cap * 2, sizeof *grown));
        memcpy(grown, l->p, l->n * sizeof *grown);
        if (l->p != l->small) free(l->p);
        l->p = grown;
        l->cap *= 2;
    }
    l->p[l->n++] = v;
}
static void cell_ints_free(CellInts *l) {
    if (l->p != l->small) free(l->p);
}

// The cell pipes of a table line into *pipes; *first and *last bound the
// line less its indent and trailing blanks.
static void table_pipes(StrView s, CellInts *pipes, int *first, int *last) {
    // A `|` inside `verbatim`, or inside a bracket pair that closes on the
    // line -- a link's `[text|url]` -- is the cell's own.
    CellInts open, brackets;  // brackets: open, close, open, close ...
    cell_ints_init(&open);
    cell_ints_init(&brackets);
    const int len = mepml__len(s);
    for (int c = 0; c < len; ++c) {
        const char ch = s.ptr[c];
        if (ch == '\\') ++c;
        else if (ch == '[') cell_ints_push(&open, c);
        else if (ch == ']' && open.n != 0) {
            cell_ints_push(&brackets, open.p[open.n - 1]);
            cell_ints_push(&brackets, c);
            open.n--;
        }
    }
    bool tick = false;
    for (int c = 0; c < len; ++c) {
        const char ch = s.ptr[c];
        if (ch == '\\') {
            ++c;
            continue;
        }
        if (ch == '`') tick = !tick;
        if (ch != '|' || tick) continue;
        bool linked = false;
        for (size_t k = 0; k + 1 < brackets.n; k += 2) linked = linked || (brackets.p[k] < c && c < brackets.p[k + 1]);
        if (!linked) cell_ints_push(pipes, c);
    }
    cell_ints_free(&open);
    cell_ints_free(&brackets);
    *first = mepml__indent(s);
    *last = len;
    while (*last > *first && mepml__is_space(s.ptr[*last - 1])) --*last;
}

void mepml_table_cells(StrView s, MepmlIntPairs *cells) {
    // (No pipe at all, no cells: most lines, as the block parser asks.)
    if (s.len == 0 || !memchr(s.ptr, '|', s.len)) return;
    CellInts pipes;
    cell_ints_init(&pipes);
    int first, last;
    table_pipes(s, &pipes, &first, &last);
    if (pipes.n != 0) {
        const bool lead = pipes.p[0] == first, trail = pipes.p[pipes.n - 1] == last - 1;
        int cb = lead ? pipes.p[0] + 1 : first;
        for (size_t k = lead ? 1 : 0; k < pipes.n; ++k) {
            const MepmlIntPair p = {cb, pipes.p[k]};
            array_push(cells, p);
            cb = pipes.p[k] + 1;
        }
        if (!trail) {
            const MepmlIntPair p = {cb, last};
            array_push(cells, p);
        }
    }
    cell_ints_free(&pipes);
}

size_t mepml__table_cell_count(StrView s) {
    if (s.len == 0 || !memchr(s.ptr, '|', s.len)) return 0;
    CellInts pipes;
    cell_ints_init(&pipes);
    int first, last;
    table_pipes(s, &pipes, &first, &last);
    size_t n = 0;
    if (pipes.n != 0) {
        const bool lead = pipes.p[0] == first, trail = pipes.p[pipes.n - 1] == last - 1;
        n = pipes.n - (lead ? 1 : 0) + (trail ? 0 : 1);
    }
    cell_ints_free(&pipes);
    return n;
}
