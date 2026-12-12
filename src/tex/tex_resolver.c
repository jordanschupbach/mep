#include "tex/tex_resolver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/sort.h"

static bool IsFile(const Str *p) { return fs_is_file(str_cstr(p)); }

static bool EndsWith(StrView s, const char *suffix) { return sv_ends_with(s, sv_from_cstr(suffix)); }

static bool StartsWith(StrView s, const char *prefix) { return sv_starts_with(s, sv_from_cstr(prefix)); }

// Ranks a path under a tree's tex/ for the order TeX Live's TEXINPUTS for
// LaTeX searches: tex/latex, tex/generic, tex/plain, then everything else.
static int TexRank(StrView rel) {
    if (StartsWith(rel, "tex/latex/")) return 0;
    if (StartsWith(rel, "tex/generic/")) return 1;
    if (StartsWith(rel, "tex/plain/")) return 2;
    return 3;
}

static void free_table(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) strlist_free((StrList *)strmap_value_at(m, i));
    strmap_free(m);
}

void tex_resolver_init(TexResolver *r) {
    memset(r, 0, sizeof *r);
    strmap_init(&r->tex, sizeof(StrList));
    strmap_init(&r->tfm, sizeof(StrList));
    strmap_init(&r->fmt, sizeof(StrList));
    strmap_init(&r->other, sizeof(StrList));
}

void tex_resolver_free(TexResolver *r) {
    strlist_free(&r->dirs);
    free_table(&r->tex);
    free_table(&r->tfm);
    free_table(&r->fmt);
    free_table(&r->other);
}

void tex_resolver_add_dir(TexResolver *r, StrView dir) { strlist_push(&r->dirs, dir); }

// One file of a tree: which table it goes in, under its basename, ranked.
typedef struct Hit {
    StrMap *table;
    int rank;
    Str base, rel, path;
} Hit;

typedef ARRAY(Hit) HitArray;

static void add_hit(TexResolver *r, HitArray *hits, StrView rel, StrView base, StrView path) {
    StrMap *table = NULL;
    int rank = 0;
    if (StartsWith(rel, "tex/")) {
        table = &r->tex;
        rank = TexRank(rel);
    } else if (StartsWith(rel, "fonts/tfm/")) {
        table = &r->tfm;
    } else if (EndsWith(base, ".fmt")) {
        table = &r->fmt;
    } else if (StartsWith(rel, "fonts/")) {
        table = &r->other;
    }
    if (!table) return;
    Hit h = {table, rank, str_from(base), str_from(rel), str_from(path)};
    array_push(hits, h);
}

static int hit_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const Hit *x = (const Hit *)a, *y = (const Hit *)b;
    if (x->rank != y->rank) return x->rank < y->rank ? -1 : 1;
    return sv_cmp(str_view(&x->rel), str_view(&y->rel));
}

// `dir` + "/" + name, as std::filesystem's operator/ joins them (no second
// separator after one already there).
static Str join_path(StrView dir, StrView name) {
    Str p = str_from(dir);
    if (p.len > 0 && p.ptr[p.len - 1] != '/') str_push(&p, '/');
    str_append(&p, name);
    return p;
}

// Every regular file under `dir` (symlinks followed), rel being its path
// from the tree's root. `depth` stops a directory symlink loop, as the
// error std::filesystem's walk met at one stopped it.
static void walk_tree(TexResolver *r, HitArray *hits, StrView dir, StrView rel_dir, int depth) {
    if (depth > 64) return;
    StrList names = STRLIST_INIT;
    Str dir_c = str_from(dir);
    const bool listed = fs_list_dir(str_cstr(&dir_c), &names);
    str_free(&dir_c);
    if (!listed) return;
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        Str path = join_path(dir, name);
        Str rel = rel_dir.len > 0 ? join_path(rel_dir, name) : str_from(name);
        const FsKind kind = fs_kind(str_cstr(&path), true);
        if (kind == FS_FILE) add_hit(r, hits, str_view(&rel), name, str_view(&path));
        else if (kind == FS_DIR) walk_tree(r, hits, str_view(&path), str_view(&rel), depth + 1);
        str_free(&path);
        str_free(&rel);
    }
    strlist_free(&names);
}

// Reads one line (without its '\n') as std::getline does; false at the end.
static bool read_line(FILE *f, Str *line) {
    str_clear(line);
    int c = getc(f);
    if (c == EOF) return false;
    while (c != EOF && c != '\n') {
        str_push(line, (char)c);
        c = getc(f);
    }
    return true;
}

void tex_resolver_add_tree(TexResolver *r, StrView root) {
    Str root_c = str_from(root);
    if (!fs_is_dir(str_cstr(&root_c))) {
        str_free(&root_c);
        return;
    }
    HitArray hits = ARRAY_INIT;
    // The tree's ls-R (kpathsea's file database) lists every file, so the
    // tree need not be walked: `./dir:` lines, then that directory's names.
    Str ls_path = str_from(root);
    str_append_cstr(&ls_path, "/ls-R");
    FILE *ls = fopen(str_cstr(&ls_path), "rb");
    str_free(&ls_path);
    Str line = STR_INIT;
    if (ls && read_line(ls, &line) && StartsWith(str_view(&line), "% ls-R")) {
        Str dir = STR_INIT;
        bool skip = true;
        while (read_line(ls, &line)) {
            if (line.len > 0 && line.ptr[line.len - 1] == '\r') str_truncate(&line, line.len - 1);
            if (line.len == 0) continue;
            if (line.ptr[line.len - 1] == ':') {
                str_set(&dir, sv_make(line.ptr, line.len - 1));
                if (StartsWith(str_view(&dir), "./")) {
                    str_erase(&dir, 0, 2);
                } else if (sv_eq_cstr(str_view(&dir), ".")) {
                    str_clear(&dir);
                } else if (sv_starts_with(str_view(&dir), root)) {
                    const size_t cut = root.len + 1 < dir.len ? root.len + 1 : dir.len;
                    str_erase(&dir, 0, cut);
                }
                // only the subtrees the engine reads from
                StrView d = str_view(&dir);
                skip = !(StartsWith(d, "tex/") || StartsWith(d, "fonts/") || StartsWith(d, "web2c"));
                continue;
            }
            if (skip || line.ptr[0] == '%') continue;
            Str rel = STR_INIT;
            if (dir.len == 0) {
                str_set(&rel, str_view(&line));
            } else {
                str_set(&rel, str_view(&dir));
                str_push(&rel, '/');
                str_append(&rel, str_view(&line));
            }
            if (sv_find_char(str_view(&line), '.', 0) == SV_NPOS) {  // a directory (TeX never looks up a name without one)
                str_free(&rel);
                continue;
            }
            Str path = str_from(root);
            str_push(&path, '/');
            str_append(&path, str_view(&rel));
            add_hit(r, &hits, str_view(&rel), str_view(&line), str_view(&path));
            str_free(&rel);
            str_free(&path);
        }
        str_free(&dir);
    } else {
        walk_tree(r, &hits, root, sv_make("", 0), 0);
    }
    str_free(&line);
    if (ls) fclose(ls);
    str_free(&root_c);
    // Each name's paths, best first: by rank, then by path in the tree.
    sort_stable(hits.items, hits.len, sizeof *hits.items, hit_cmp, NULL);
    for (size_t i = 0; i < hits.len; i++) {
        Hit *h = &hits.items[i];
        bool added = false;
        StrList *dst = (StrList *)strmap_put(h->table, str_view(&h->base), &added);
        if (added) memset(dst, 0, sizeof *dst);
        strlist_push(dst, str_view(&h->path));
        str_free(&h->base);
        str_free(&h->rel);
        str_free(&h->path);
    }
    array_free(&hits);
}

Str tex_resolver_find(const TexResolver *r, StrView name, int kind) {
    Str found = STR_INIT;
    if (name.len == 0) return found;
    StrList candidates = STRLIST_INIT;
    if (kind == TEX_RESOLVE_TEX && !EndsWith(name, ".tex")) {
        Str c = str_from(name);
        str_append_cstr(&c, ".tex");
        strlist_push(&candidates, str_view(&c));
        str_free(&c);
    }
    strlist_push(&candidates, name);
    const StrMap *table = kind == TEX_RESOLVE_TEX   ? &r->tex
                          : kind == TEX_RESOLVE_TFM ? &r->tfm
                          : kind == TEX_RESOLVE_FMT ? &r->fmt
                                                    : &r->other;
    for (size_t i = 0; i < candidates.len && found.len == 0; i++) {
        const Str *c = &candidates.items[i];
        if (sv_find_char(str_view(c), '/', 0) != SV_NPOS) {
            // A path: as given, relative to the working directory.
            if (IsFile(c)) str_set(&found, str_view(c));
            continue;
        }
        for (size_t k = 0; k < r->dirs.len && found.len == 0; k++) {
            const Str *d = &r->dirs.items[k];
            const bool here = d->len == 0 || sv_eq_cstr(str_view(d), ".");
            Str p = here ? str_from(str_view(c)) : str_from(str_view(d));
            if (!here) {
                str_push(&p, '/');
                str_append(&p, str_view(c));
            }
            if (IsFile(&p)) {
                if (here) {
                    str_set(&found, SV_LIT("./"));
                    str_append(&found, str_view(c));
                } else {
                    str_set(&found, str_view(&p));
                }
            }
            str_free(&p);
        }
        if (found.len > 0) break;
        const StrList *hit = (const StrList *)strmap_get(table, str_view(c));
        if (hit != NULL && hit->len > 0) {
            str_set(&found, str_view(&hit->items[0]));
            break;
        }
        if (kind == TEX_RESOLVE_OTHER) {
            const StrList *jt = (const StrList *)strmap_get(&r->tex, str_view(c));
            if (jt != NULL && jt->len > 0) {
                str_set(&found, str_view(&jt->items[0]));
                break;
            }
        }
    }
    strlist_free(&candidates);
    return found;
}
