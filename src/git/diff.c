// Tree/index/worktree pairing, rename detection (git's diffcore-delta
// similarity), an xdiff-style line diff (Myers + git's group compaction
// with the indent heuristic), and unified-patch / --stat output.

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "git/git.h"
#include "git/util.h"

static long min_l(long a, long b) { return a < b ? a : b; }
static long max_l(long a, long b) { return a > b ? a : b; }

// ------------------------------------------------------------ pairing

void git_diff_side_free(GitDiffSide *s) {
    str_free(&s->path);
    str_free(&s->abs);
    str_free(&s->data);
    memset(s, 0, sizeof *s);
}

void git_diff_pair_init(GitDiffPair *p) {
    memset(p, 0, sizeof *p);
    p->status = 'M';
}

void git_diff_pair_free(GitDiffPair *p) {
    git_diff_side_free(&p->a);
    git_diff_side_free(&p->b);
    str_free(&p->sub_state);
    git_diff_pair_init(p);
}

void git_diff_pairs_free(GitDiffPairs *p) {
    for (size_t i = 0; i < p->len; i++) git_diff_pair_free(&p->items[i]);
    array_free(p);
}

static void side_set(GitDiffSide *s, StrView path, const GitTreeEntry *e) {
    str_set(&s->path, path);
    s->mode = e->mode;
    s->oid = e->oid;
}

void git_diff_maps(const GitTreeEntries *a, const GitTreeEntries *b, GitDiffPairs *out) {
    size_t ia = 0, ib = 0;
    while (ia < a->len || ib < b->len) {
        int c;
        if (ia == a->len) c = 1;
        else if (ib == b->len) c = -1;
        else c = sv_cmp(str_view(&a->items[ia].name), str_view(&b->items[ib].name));
        GitDiffPair p;
        git_diff_pair_init(&p);
        if (c < 0) {
            const GitTreeEntry *ea = &a->items[ia];
            p.status = 'D';
            side_set(&p.a, str_view(&ea->name), ea);
            str_set(&p.b.path, str_view(&ea->name));
            array_push(out, p);
            ++ia;
        } else if (c > 0) {
            const GitTreeEntry *eb = &b->items[ib];
            p.status = 'A';
            str_set(&p.a.path, str_view(&eb->name));
            side_set(&p.b, str_view(&eb->name), eb);
            array_push(out, p);
            ++ib;
        } else {
            const GitTreeEntry *ea = &a->items[ia], *eb = &b->items[ib];
            if (!git_oid_eq(&ea->oid, &eb->oid) || ea->mode != eb->mode) {
                const bool type_change = (ea->mode & 0170000) != (eb->mode & 0170000);
                p.status = type_change ? 'T' : 'M';
                side_set(&p.a, str_view(&ea->name), ea);
                side_set(&p.b, str_view(&eb->name), eb);
                array_push(out, p);
            }
            ++ia;
            ++ib;
        }
    }
}

static void filter_map(GitTreeEntries *m, const StrList *pathspec) {
    size_t keep = 0;
    for (size_t i = 0; i < m->len; i++) {
        if (git_pathspec_match(pathspec, str_view(&m->items[i].name), false)) m->items[keep++] = m->items[i];
        else str_free(&m->items[i].name);
    }
    m->len = keep;
}

bool git_diff_trees(GitRepo *repo, const GitOid *a, const GitOid *b, const StrList *pathspec, GitDiffPairs *out) {
    GitTreeEntries ma = {NULL, 0, 0}, mb = {NULL, 0, 0};
    bool ok = true;
    if (!git_oid_is_null(a) && !git_repo_flatten_tree_map(repo, a, &ma)) ok = false;
    if (ok && !git_oid_is_null(b) && !git_repo_flatten_tree_map(repo, b, &mb)) ok = false;
    if (ok) {
        if (pathspec && pathspec->len) {
            filter_map(&ma, pathspec);
            filter_map(&mb, pathspec);
        }
        git_diff_pairs_free(out);
        git_diff_maps(&ma, &mb, out);
    }
    git_tree_entries_free(&ma);
    git_tree_entries_free(&mb);
    return ok;
}

bool git_load_side(GitRepo *repo, GitDiffSide *s) {
    if (s->loaded) return true;
    s->loaded = true;
    if (!s->mode) {
        str_clear(&s->data);
        return true;
    }
    if ((s->mode & 0170000) == 0160000) {
        str_set(&s->data, SV_LIT("Subproject commit "));
        git_oid_append_hex(&s->data, &s->oid);
        if (s->dirty) str_append(&s->data, SV_LIT("-dirty"));
        str_push(&s->data, '\n');
        return true;
    }
    if (s->abs.len) {
        GitFileStat st;
        if (!git_lstat(str_cstr(&s->abs), &st)) return false;
        if (!git_read_worktree_file(str_cstr(&s->abs), &st, &s->data)) return false;
        if (git_oid_is_null(&s->oid)) s->oid = git_hash_object(GIT_OBJ_BLOB, str_view(&s->data));
        return true;
    }
    return git_repo_read_blob(repo, &s->oid, &s->data);
}

// ------------------------------------------------------------ renames

enum { kMaxScore = 60000 };
#define HASH_BASE 107927u

static bool is_binary_data(StrView s) {
    const size_t n = s.len < 8000 ? s.len : 8000;
    return n && memchr(s.ptr, 0, n) != NULL;
}

// Each source is reused across destinations. Store only its nonempty
// buckets. One dense table for the current destination lets the inner
// loop look up matching byte counts directly by the bounded span hash.
typedef struct RenameSpan {
    unsigned hash, bytes;
} RenameSpan;

typedef struct RenameSpans {
    size_t total;  // hashed bytes, excluding CR in text CRLF pairs
    RenameSpan *items;
    size_t len, cap;
} RenameSpans;

static void add_span(RenameSpans *cache, unsigned *counts, unsigned hash, unsigned bytes) {
    if (!counts[hash]) {
        const RenameSpan span = {hash, 0};
        array_push(cache, span);
    }
    counts[hash] += bytes;
    cache->total += bytes;
}

// git's diffcore-delta hash_chars: (hash -> byte count) of each span.
static void span_hash(StrView s, RenameSpans *cache, unsigned *counts) {
    const bool is_text = !is_binary_data(s);
    unsigned accum1 = 0, accum2 = 0;
    unsigned n = 0;
    size_t sz = s.len;
    const unsigned char *buf = (const unsigned char *)s.ptr;
    while (sz) {
        const unsigned c = *buf++;
        const unsigned old_1 = accum1;
        sz--;
        if (is_text && c == '\r' && sz && *buf == '\n') continue;
        accum1 = (accum1 << 7) ^ (accum2 >> 25);
        accum2 = (accum2 << 7) ^ (old_1 >> 25);
        accum1 += c;
        if (++n < 64 && c != '\n') continue;
        const unsigned hashval = (accum1 + accum2 * 0x61) % HASH_BASE;
        add_span(cache, counts, hashval, n);
        n = 0;
        accum1 = accum2 = 0;
    }
    if (n > 0) {
        const unsigned hashval = (accum1 + accum2 * 0x61) % HASH_BASE;
        add_span(cache, counts, hashval, n);
    }
}

static int similarity(StrView src, StrView dst, int min_score, RenameSpans *src_cache, RenameSpans *dst_cache,
                      unsigned *counts, unsigned *scratch) {
    const size_t max_size = src.len > dst.len ? src.len : dst.len;
    const size_t base_size = src.len < dst.len ? src.len : dst.len;
    const size_t delta_size = max_size - base_size;
    if ((uint64_t)max_size * (uint64_t)(kMaxScore - min_score) < (uint64_t)delta_size * kMaxScore) return 0;
    if (dst.len == 0) return 0;
    if (!src_cache->items) {
        span_hash(src, src_cache, scratch);
        for (size_t i = 0; i < src_cache->len; i++) {
            RenameSpan *span = &src_cache->items[i];
            span->bytes = scratch[span->hash];
            scratch[span->hash] = 0;
        }
    }
    if (!src_cache->len) return 0;
    if (!dst_cache->items) span_hash(dst, dst_cache, counts);
    // Each unmatched byte permanently lowers the best possible score.
    // Stop as soon as even matching every remaining byte would fall short.
    const uint64_t required = ((uint64_t)min_score * max_size + kMaxScore - 1) / kMaxScore;
    if (src_cache->total < required) return 0;
    uint64_t lost = 0;
    const RenameSpan *end = src_cache->items + src_cache->len;
    for (const RenameSpan *span = src_cache->items; span != end; ++span) {
        const unsigned other = counts[span->hash];
        if (span->bytes > other) {
            lost += span->bytes - other;
            if (lost > src_cache->total - required) return 0;
        }
    }
    uint64_t copied = src_cache->total - lost;
    return (int)(copied * kMaxScore / max_size);
}

static StrView base_view(StrView p) {
    while (p.len > 1 && p.ptr[p.len - 1] == '/') p.len--;
    const size_t s = sv_rfind_char(p, '/');
    return s == SV_NPOS ? p : sv_tail(p, s + 1);
}

typedef struct RenameCand {
    int score;
    size_t d, s;
} RenameCand;
typedef struct RenameCands {
    RenameCand *items;
    size_t len, cap;
} RenameCands;

static int cand_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = ((const RenameCand *)a)->score, y = ((const RenameCand *)b)->score;
    return (x < y) - (x > y);  // descending
}

void git_detect_renames(GitRepo *repo, GitDiffPairs *pairs, int min_score_percent) {
    const size_t n = pairs->len;
    GitDiffPair *P = pairs->items;
    size_t nsrcs = 0, ndsts = 0;
    for (size_t i = 0; i < n; i++) {
        if (P[i].status == 'D') nsrcs++;
        else if (P[i].status == 'A') ndsts++;
    }
    if (!nsrcs || !ndsts) return;
    size_t *srcs = (size_t *)xmalloc(nsrcs * sizeof *srcs);
    size_t *dsts = (size_t *)xmalloc(ndsts * sizeof *dsts);
    nsrcs = ndsts = 0;
    for (size_t i = 0; i < n; i++) {
        if (P[i].status == 'D') srcs[nsrcs++] = i;
        else if (P[i].status == 'A') dsts[ndsts++] = i;
    }
    long *dst_src = (long *)xmalloc(n * sizeof *dst_src);
    int *dst_score = (int *)xcalloc(n, sizeof *dst_score);
    bool *src_used = (bool *)xcalloc(n, sizeof *src_used);
    for (size_t i = 0; i < n; i++) dst_src[i] = -1;
    // Exact renames first (same blob id), preferring a matching basename.
    for (size_t di = 0; di < ndsts; di++) {
        const size_t d = dsts[di];
        long best = -1;
        for (size_t si = 0; si < nsrcs; si++) {
            const size_t s = srcs[si];
            if (src_used[s] || !git_oid_eq(&P[s].a.oid, &P[d].b.oid)) continue;
            if ((P[s].a.mode & 0170000) != (P[d].b.mode & 0170000)) continue;
            const StrView db = base_view(str_view(&P[d].b.path));
            if (best < 0 || (sv_eq(base_view(str_view(&P[s].a.path)), db) &&
                             !sv_eq(base_view(str_view(&P[(size_t)best].a.path)), db)))
                best = (long)s;
        }
        if (best >= 0) {
            dst_src[d] = best;
            dst_score[d] = kMaxScore;
            src_used[(size_t)best] = true;
        }
    }
    // Inexact.
    const int min_score = min_score_percent * kMaxScore / 100;
    RenameCands cands = {NULL, 0, 0};
    size_t nsrc = 0, ndst = 0;
    for (size_t si = 0; si < nsrcs; si++)
        if (!src_used[srcs[si]]) nsrc++;
    for (size_t di = 0; di < ndsts; di++)
        if (dst_src[dsts[di]] < 0) ndst++;
    const int64_t limit = git_config_get_int(&repo->config, SV_LIT("diff.renamelimit"), 1000);
    if (nsrc && ndst && (int64_t)(nsrc * ndst) <= limit * limit) {
        unsigned *scratch = xcalloc(HASH_BASE, sizeof *scratch);
        unsigned *counts = xcalloc(HASH_BASE, sizeof *counts);
        RenameSpans *source_hashes = xcalloc(nsrcs, sizeof *source_hashes);
        for (size_t di = 0; di < ndsts; di++) {
            const size_t d = dsts[di];
            if (dst_src[d] >= 0) continue;
            if ((P[d].b.mode & 0170000) != 0100000) continue;
            if (!git_load_side(repo, &P[d].b)) continue;
            RenameSpans destination_hash = {0};
            for (size_t si = 0; si < nsrcs; si++) {
                const size_t s = srcs[si];
                if (src_used[s]) continue;
                if ((P[s].a.mode & 0170000) != 0100000) continue;
                if (!git_load_side(repo, &P[s].a)) continue;
                const int sc = similarity(str_view(&P[s].a.data), str_view(&P[d].b.data), min_score,
                                          &source_hashes[si], &destination_hash, counts, scratch);
                if (sc >= min_score) {
                    const RenameCand c = {sc, d, s};
                    array_push(&cands, c);
                }
            }
            for (size_t i = 0; i < destination_hash.len; i++) counts[destination_hash.items[i].hash] = 0;
            free(destination_hash.items);
        }
        free(scratch);
        free(counts);
        for (size_t si = 0; si < nsrcs; si++) free(source_hashes[si].items);
        free(source_hashes);
        sort_stable(cands.items, cands.len, sizeof *cands.items, cand_cmp, NULL);
        for (size_t k = 0; k < cands.len; k++) {
            const RenameCand *c = &cands.items[k];
            if (dst_src[c->d] >= 0 || src_used[c->s]) continue;
            dst_src[c->d] = (long)c->s;
            dst_score[c->d] = c->score;
            src_used[c->s] = true;
        }
    }
    GitDiffPairs out = {NULL, 0, 0};
    for (size_t i = 0; i < n; i++) {
        if (P[i].status == 'D' && src_used[i]) continue;
        if (P[i].status == 'A' && dst_src[i] >= 0) {
            GitDiffPair p;
            git_diff_pair_init(&p);
            p.status = 'R';
            // Each source pairs with one destination: move its side.
            GitDiffPair *src = &P[(size_t)dst_src[i]];
            p.a = src->a;
            memset(&src->a, 0, sizeof src->a);
            p.b = P[i].b;
            memset(&P[i].b, 0, sizeof P[i].b);
            p.score = dst_score[i] * 100 / kMaxScore;
            array_push(&out, p);
            continue;
        }
        array_push(&out, P[i]);
        git_diff_pair_init(&P[i]);
    }
    git_diff_pairs_free(pairs);
    *pairs = out;
    array_free(&cands);
    free(srcs);
    free(dsts);
    free(dst_src);
    free(dst_score);
    free(src_used);
}

// ------------------------------------------------------------ line diff

void git_split_lines(StrView s, GitLines *out) {
    out->len = 0;
    size_t pos = 0;
    while (pos < s.len) {
        const size_t nl = sv_find_char(s, '\n', pos);
        const size_t end = nl == SV_NPOS ? s.len : nl + 1;
        array_push(out, sv_make(s.ptr + pos, end - pos));
        pos = end;
    }
}

bool git_is_binary(StrView s) { return is_binary_data(s); }

// --- A port of git's xdiff (xprepare.c + xdiffi.c): record classification,
// trimming of common ends, discarding of lines with no match on the other
// side (and of "multimatch" lines amid them), then Myers' divide and
// conquer with xdiff's cost heuristics. Matching xdiff here, rather than
// any minimal diff, is what makes hunks line up with git's own output.
#define XDL_MAX_EQLIMIT 1024L
#define XDL_SIMSCAN_WINDOW 100L
#define XDL_KPDIS_RUN 4L
#define XDL_MAX_COST_MIN 256L
#define XDL_HEUR_MIN_COST 256L
#define XDL_SNAKE_CNT 20L
#define XDL_K_HEUR 4L
#define XDL_LINE_MAX LONG_MAX

static long bogo_sqrt(long n) {
    long i;
    for (i = 1; n > 0; n >>= 2) i <<= 1;
    return i;
}

typedef struct XdlSide {
    long nrec;
    long dstart, dend;
    long *rindex;  // reduced -> record index
    long *ha;      // reduced class ids
    long nreff;
    char *rchg;  // index i+1 is record i
} XdlSide;

static bool clean_mmatch(const char *dis, long i, long s, long e) {
    if (i - s > XDL_SIMSCAN_WINDOW) s = i - XDL_SIMSCAN_WINDOW;
    if (e - i > XDL_SIMSCAN_WINDOW) e = i + XDL_SIMSCAN_WINDOW;
    long r, rdis0, rpdis0, rdis1, rpdis1;
    for (r = 1, rdis0 = 0, rpdis0 = 1; (i - r) >= s; r++) {
        const char d = dis[i - r];
        if (!d) rdis0++;
        else if (d == 2) rpdis0++;
        else break;
    }
    if (rdis0 == 0) return false;
    for (r = 1, rdis1 = 0, rpdis1 = 1; (i + r) <= e; r++) {
        const char d = dis[i + r];
        if (!d) rdis1++;
        else if (d == 2) rpdis1++;
        else break;
    }
    if (rdis1 == 0) return false;
    rdis1 += rdis0;
    rpdis1 += rpdis0;
    return rpdis1 * XDL_KPDIS_RUN < (rpdis1 + rdis1);
}

typedef struct XdlEnv {
    long mxcost, snake_cnt, heur_min;
} XdlEnv;
typedef struct XdlSplit {
    long i1, i2;
    bool min_lo, min_hi;
} XdlSplit;

static void xdl_split(const long *ha1, long off1, long lim1, const long *ha2, long off2, long lim2, long *kvdf,
                      long *kvdb, bool need_min, XdlSplit *spl, const XdlEnv *xenv) {
    const long dmin = off1 - lim2, dmax = lim1 - off2;
    const long fmid = off1 - off2, bmid = lim1 - lim2;
    const long odd = (fmid - bmid) & 1;
    long fmin = fmid, fmax = fmid;
    long bmin = bmid, bmax = bmid;
    long ec, d, i1, i2, prev1, best, dd, v, k;
    kvdf[fmid] = off1;
    kvdb[bmid] = lim1;
    for (ec = 1;; ec++) {
        bool got_snake = false;
        if (fmin > dmin) kvdf[--fmin - 1] = -1;
        else ++fmin;
        if (fmax < dmax) kvdf[++fmax + 1] = -1;
        else --fmax;
        for (d = fmax; d >= fmin; d -= 2) {
            if (kvdf[d - 1] >= kvdf[d + 1]) i1 = kvdf[d - 1] + 1;
            else i1 = kvdf[d + 1];
            prev1 = i1;
            i2 = i1 - d;
            for (; i1 < lim1 && i2 < lim2 && ha1[i1] == ha2[i2]; i1++, i2++) {
            }
            if (i1 - prev1 > xenv->snake_cnt) got_snake = true;
            kvdf[d] = i1;
            if (odd && bmin <= d && d <= bmax && kvdb[d] <= i1) {
                spl->i1 = i1;
                spl->i2 = i2;
                spl->min_lo = spl->min_hi = true;
                return;
            }
        }
        if (bmin > dmin) kvdb[--bmin - 1] = XDL_LINE_MAX;
        else ++bmin;
        if (bmax < dmax) kvdb[++bmax + 1] = XDL_LINE_MAX;
        else --bmax;
        for (d = bmax; d >= bmin; d -= 2) {
            if (kvdb[d - 1] < kvdb[d + 1]) i1 = kvdb[d - 1];
            else i1 = kvdb[d + 1] - 1;
            prev1 = i1;
            i2 = i1 - d;
            for (; i1 > off1 && i2 > off2 && ha1[i1 - 1] == ha2[i2 - 1]; i1--, i2--) {
            }
            if (prev1 - i1 > xenv->snake_cnt) got_snake = true;
            kvdb[d] = i1;
            if (!odd && fmin <= d && d <= fmax && i1 <= kvdf[d]) {
                spl->i1 = i1;
                spl->i2 = i2;
                spl->min_lo = spl->min_hi = true;
                return;
            }
        }
        if (need_min) continue;
        if (got_snake && ec > xenv->heur_min) {
            for (best = 0, d = fmax; d >= fmin; d -= 2) {
                dd = d > fmid ? d - fmid : fmid - d;
                i1 = kvdf[d];
                i2 = i1 - d;
                v = (i1 - off1) + (i2 - off2) - dd;
                if (v > XDL_K_HEUR * ec && v > best && off1 + xenv->snake_cnt <= i1 && i1 < lim1 &&
                    off2 + xenv->snake_cnt <= i2 && i2 < lim2) {
                    for (k = 1; ha1[i1 - k] == ha2[i2 - k]; k++)
                        if (k == xenv->snake_cnt) {
                            best = v;
                            spl->i1 = i1;
                            spl->i2 = i2;
                            break;
                        }
                }
            }
            if (best > 0) {
                spl->min_lo = true;
                spl->min_hi = false;
                return;
            }
            for (best = 0, d = bmax; d >= bmin; d -= 2) {
                dd = d > bmid ? d - bmid : bmid - d;
                i1 = kvdb[d];
                i2 = i1 - d;
                v = (lim1 - i1) + (lim2 - i2) - dd;
                if (v > XDL_K_HEUR * ec && v > best && off1 < i1 && i1 <= lim1 - xenv->snake_cnt && off2 < i2 &&
                    i2 <= lim2 - xenv->snake_cnt) {
                    for (k = 0; ha1[i1 + k] == ha2[i2 + k]; k++)
                        if (k == xenv->snake_cnt - 1) {
                            best = v;
                            spl->i1 = i1;
                            spl->i2 = i2;
                            break;
                        }
                }
            }
            if (best > 0) {
                spl->min_lo = false;
                spl->min_hi = true;
                return;
            }
        }
        if (ec >= xenv->mxcost) {
            long fbest = -1, fbest1 = -1;
            for (d = fmax; d >= fmin; d -= 2) {
                i1 = min_l(kvdf[d], lim1);
                i2 = i1 - d;
                if (lim2 < i2) {
                    i1 = lim2 + d;
                    i2 = lim2;
                }
                if (fbest < i1 + i2) {
                    fbest = i1 + i2;
                    fbest1 = i1;
                }
            }
            long bbest = XDL_LINE_MAX, bbest1 = XDL_LINE_MAX;
            for (d = bmax; d >= bmin; d -= 2) {
                i1 = max_l(off1, kvdb[d]);
                i2 = i1 - d;
                if (i2 < off2) {
                    i1 = off2 + d;
                    i2 = off2;
                }
                if (i1 + i2 < bbest) {
                    bbest = i1 + i2;
                    bbest1 = i1;
                }
            }
            if ((lim1 + lim2) - bbest < fbest - (off1 + off2)) {
                spl->i1 = fbest1;
                spl->i2 = fbest - fbest1;
                spl->min_lo = true;
                spl->min_hi = false;
            } else {
                spl->i1 = bbest1;
                spl->i2 = bbest - bbest1;
                spl->min_lo = false;
                spl->min_hi = true;
            }
            return;
        }
    }
}

static void xdl_recs_cmp(XdlSide *d1, long off1, long lim1, XdlSide *d2, long off2, long lim2, long *kvdf, long *kvdb,
                         bool need_min, const XdlEnv *xenv) {
    const long *ha1 = d1->ha, *ha2 = d2->ha;
    for (; off1 < lim1 && off2 < lim2 && ha1[off1] == ha2[off2]; off1++, off2++) {
    }
    for (; off1 < lim1 && off2 < lim2 && ha1[lim1 - 1] == ha2[lim2 - 1]; lim1--, lim2--) {
    }
    if (off1 == lim1) {
        for (; off2 < lim2; off2++) d2->rchg[d2->rindex[off2] + 1] = 1;
    } else if (off2 == lim2) {
        for (; off1 < lim1; off1++) d1->rchg[d1->rindex[off1] + 1] = 1;
    } else {
        XdlSplit spl = {0, 0, false, false};
        xdl_split(ha1, off1, lim1, ha2, off2, lim2, kvdf, kvdb, need_min, &spl, xenv);
        xdl_recs_cmp(d1, off1, spl.i1, d2, off2, spl.i2, kvdf, kvdb, spl.min_lo, xenv);
        xdl_recs_cmp(d1, spl.i1, lim1, d2, spl.i2, lim2, kvdf, kvdb, spl.min_hi, xenv);
    }
}

static void classify(const XdlSide *x, const int *c, const long *len_other, char *dis) {
    long mlim = bogo_sqrt(x->nrec);
    if (mlim > XDL_MAX_EQLIMIT) mlim = XDL_MAX_EQLIMIT;
    for (long i = x->dstart; i <= x->dend; i++) {
        const long nm = len_other[c[i]];
        dis[i] = (char)(nm == 0 ? 0 : (nm >= mlim ? 2 : 1));
    }
}

static void reduce(XdlSide *x, const int *c, const char *dis) {
    x->rindex = (long *)xmalloc(((size_t)x->nrec + 1) * sizeof *x->rindex);
    x->ha = (long *)xmalloc(((size_t)x->nrec + 1) * sizeof *x->ha);
    x->nreff = 0;
    for (long i = x->dstart; i <= x->dend; i++) {
        const char d = dis[i];
        if (d == 1 || (d == 2 && !clean_mmatch(dis, i, x->dstart, x->dend))) {
            x->rindex[x->nreff] = i;
            x->ha[x->nreff] = c[i];
            x->nreff++;
        } else {
            x->rchg[i + 1] = 1;
        }
    }
}

// Fills rchg1/rchg2 (size n+2, offset by one) the way xdl_do_diff does.
static void xdl_do_diff(const int *c1, long n1, const int *c2, long n2, int nclasses, char *rchg1, char *rchg2) {
    XdlSide x1, x2;
    memset(&x1, 0, sizeof x1);
    memset(&x2, 0, sizeof x2);
    x1.nrec = n1;
    x2.nrec = n2;
    x1.rchg = rchg1;
    x2.rchg = rchg2;
    // Occurrence counts per class on each side.
    long *len1 = (long *)xcalloc((size_t)nclasses + 1, sizeof *len1);
    long *len2 = (long *)xcalloc((size_t)nclasses + 1, sizeof *len2);
    for (long i = 0; i < n1; i++) len1[c1[i]]++;
    for (long i = 0; i < n2; i++) len2[c2[i]]++;
    // xdl_trim_ends
    long i, lim = min_l(x1.nrec, x2.nrec);
    for (i = 0; i < lim; i++)
        if (c1[i] != c2[i]) break;
    x1.dstart = x2.dstart = i;
    long j;
    for (lim -= i, j = 0; j < lim; j++)
        if (c1[x1.nrec - 1 - j] != c2[x2.nrec - 1 - j]) break;
    x1.dend = x1.nrec - j - 1;
    x2.dend = x2.nrec - j - 1;
    // xdl_cleanup_records
    char *dis1 = (char *)xcalloc((size_t)x1.nrec + 1, 1), *dis2 = (char *)xcalloc((size_t)x2.nrec + 1, 1);
    classify(&x1, c1, len2, dis1);
    classify(&x2, c2, len1, dis2);
    reduce(&x1, c1, dis1);
    reduce(&x2, c2, dis2);
    const long ndiags = x1.nreff + x2.nreff + 3;
    long *kvd = (long *)xcalloc((size_t)(2 * ndiags + 2), sizeof *kvd);
    long *kvdf = kvd + x2.nreff + 1;
    long *kvdb = kvd + ndiags + x2.nreff + 1;
    XdlEnv xenv;
    xenv.mxcost = bogo_sqrt(ndiags);
    if (xenv.mxcost < XDL_MAX_COST_MIN) xenv.mxcost = XDL_MAX_COST_MIN;
    xenv.snake_cnt = XDL_SNAKE_CNT;
    xenv.heur_min = XDL_HEUR_MIN_COST;
    xdl_recs_cmp(&x1, 0, x1.nreff, &x2, 0, x2.nreff, kvdf, kvdb, false, &xenv);
    free(kvd);
    free(dis1);
    free(dis2);
    free(len1);
    free(len2);
    free(x1.rindex);
    free(x1.ha);
    free(x2.rindex);
    free(x2.ha);
}

// --- git's xdl_change_compact, with the indent heuristic.
typedef struct XFile {
    const StrView *recs;
    const int *ids;
    char *rchg;  // size nrec + 2, index i+1 is record i
    long nrec;
} XFile;
#define CHG(f, i) ((f)->rchg[(i) + 1])

typedef struct Group {
    long start, end;
} Group;
static void group_init(XFile *f, Group *g) {
    g->start = g->end = 0;
    while (CHG(f, g->end)) g->end++;
}
static bool group_next(XFile *f, Group *g) {
    if (g->end == f->nrec) return false;
    g->start = g->end + 1;
    for (g->end = g->start; CHG(f, g->end); g->end++) {
    }
    return true;
}
static bool group_previous(XFile *f, Group *g) {
    if (g->start == 0) return false;
    g->end = g->start - 1;
    for (g->start = g->end; CHG(f, g->start - 1); g->start--) {
    }
    return true;
}
static bool group_slide_down(XFile *f, Group *g) {
    if (g->end < f->nrec && f->ids[g->start] == f->ids[g->end]) {
        CHG(f, g->start++) = 0;
        CHG(f, g->end++) = 1;
        while (CHG(f, g->end)) g->end++;
        return true;
    }
    return false;
}
static bool group_slide_up(XFile *f, Group *g) {
    if (g->start > 0 && f->ids[g->start - 1] == f->ids[g->end - 1]) {
        CHG(f, --g->start) = 1;
        CHG(f, --g->end) = 0;
        while (CHG(f, g->start - 1)) g->start--;
        return true;
    }
    return false;
}

enum { kMaxIndent = 200, kMaxBlanks = 20 };
static int get_indent(StrView rec) {
    int ret = 0;
    for (size_t i = 0; i < rec.len; i++) {
        const unsigned char c = (unsigned char)rec.ptr[i];
        if (!isspace(c)) return ret;
        if (c == ' ') ret += 1;
        else if (c == '\t') ret += 8 - ret % 8;
        if (ret >= kMaxIndent) return kMaxIndent;
    }
    return -1;
}
typedef struct SplitMeasurement {
    int end_of_file, indent, pre_blank, pre_indent, post_blank, post_indent;
} SplitMeasurement;
static void measure_split(const XFile *f, long split, SplitMeasurement *m) {
    if (split >= f->nrec) {
        m->end_of_file = 1;
        m->indent = -1;
    } else {
        m->end_of_file = 0;
        m->indent = get_indent(f->recs[split]);
    }
    m->pre_blank = 0;
    m->pre_indent = -1;
    for (long i = split - 1; i >= 0; i--) {
        m->pre_indent = get_indent(f->recs[i]);
        if (m->pre_indent != -1) break;
        m->pre_blank += 1;
        if (m->pre_blank == kMaxBlanks) {
            m->pre_indent = 0;
            break;
        }
    }
    m->post_blank = 0;
    m->post_indent = -1;
    for (long i = split + 1; i < f->nrec; i++) {
        m->post_indent = get_indent(f->recs[i]);
        if (m->post_indent != -1) break;
        m->post_blank += 1;
        if (m->post_blank == kMaxBlanks) {
            m->post_indent = 0;
            break;
        }
    }
}
typedef struct SplitScore {
    int effective_indent, penalty;
} SplitScore;
static void score_add_split(const SplitMeasurement *m, SplitScore *s) {
    if (m->pre_indent == -1 && m->pre_blank == 0) s->penalty += 1;  // START_OF_FILE_PENALTY
    if (m->end_of_file) s->penalty += 21;                           // END_OF_FILE_PENALTY
    const int post_blank = (m->indent == -1) ? 1 + m->post_blank : 0;
    const int total_blank = m->pre_blank + post_blank;
    s->penalty += -30 * total_blank;  // TOTAL_BLANK_WEIGHT
    s->penalty += 6 * post_blank;     // POST_BLANK_WEIGHT
    const int indent = m->indent != -1 ? m->indent : m->post_indent;
    const bool any_blanks = total_blank != 0;
    s->effective_indent += indent;
    if (indent == -1 || m->pre_indent == -1) {
    } else if (indent > m->pre_indent) {
        s->penalty += any_blanks ? 10 : -4;
    } else if (indent == m->pre_indent) {
    } else if (m->post_indent != -1 && m->post_indent > indent) {
        s->penalty += any_blanks ? 17 : 24;
    } else {
        s->penalty += any_blanks ? 17 : 23;
    }
}
static int score_cmp(const SplitScore *s1, const SplitScore *s2) {
    const int cmp = (s1->effective_indent > s2->effective_indent) - (s1->effective_indent < s2->effective_indent);
    return 60 * cmp + (s1->penalty - s2->penalty);
}

static void change_compact(XFile *f, XFile *fo) {
    Group g, go;
    group_init(f, &g);
    group_init(fo, &go);
    for (;;) {
        if (g.end != g.start) {
            long groupsize, earliest_end, end_matching_other;
            do {
                groupsize = g.end - g.start;
                end_matching_other = -1;
                while (group_slide_up(f, &g)) group_previous(fo, &go);
                earliest_end = g.end;
                if (go.end > go.start) end_matching_other = g.end;
                for (;;) {
                    if (!group_slide_down(f, &g)) break;
                    group_next(fo, &go);
                    if (go.end > go.start) end_matching_other = g.end;
                }
            } while (groupsize != g.end - g.start);
            if (g.end == earliest_end) {
            } else if (end_matching_other != -1) {
                while (go.end == go.start) {
                    group_slide_up(f, &g);
                    group_previous(fo, &go);
                }
            } else {
                long shift = earliest_end;
                if (g.end - groupsize - 1 > shift) shift = g.end - groupsize - 1;
                if (g.end - 100 > shift) shift = g.end - 100;
                long best_shift = -1;
                SplitScore best = {0, 0};
                for (; shift <= g.end; shift++) {
                    SplitMeasurement m;
                    SplitScore score = {0, 0};
                    measure_split(f, shift, &m);
                    score_add_split(&m, &score);
                    measure_split(f, shift - groupsize, &m);
                    score_add_split(&m, &score);
                    if (best_shift == -1 || score_cmp(&score, &best) <= 0) {
                        best = score;
                        best_shift = shift;
                    }
                }
                while (g.end > best_shift) {
                    group_slide_up(f, &g);
                    group_previous(fo, &go);
                }
            }
        }
        if (!group_next(f, &g)) break;
        group_next(fo, &go);
    }
}

void git_diff_lines(const StrView *a, size_t na, const StrView *b, size_t nb, GitLineHunks *out) {
    out->len = 0;
    StrMap ids;
    strmap_init(&ids, sizeof(int));
    int *ia = (int *)xmalloc((na + 1) * sizeof *ia), *ib = (int *)xmalloc((nb + 1) * sizeof *ib);
    for (size_t i = 0; i < na; i++) {
        bool added = false;
        int *slot = (int *)strmap_put(&ids, a[i], &added);
        if (added) *slot = (int)strmap_len(&ids) - 1;
        ia[i] = *slot;
    }
    for (size_t i = 0; i < nb; i++) {
        bool added = false;
        int *slot = (int *)strmap_put(&ids, b[i], &added);
        if (added) *slot = (int)strmap_len(&ids) - 1;
        ib[i] = *slot;
    }
    XFile fa = {a, ia, (char *)xcalloc(na + 2, 1), (long)na};
    XFile fb = {b, ib, (char *)xcalloc(nb + 2, 1), (long)nb};
    xdl_do_diff(ia, (long)na, ib, (long)nb, (int)strmap_len(&ids), fa.rchg, fb.rchg);
    change_compact(&fa, &fb);
    change_compact(&fb, &fa);
    // Build the script: walk both in step.
    long i1 = 0, i2 = 0;
    const long n1 = fa.nrec, n2 = fb.nrec;
    while (i1 < n1 || i2 < n2) {
        if (i1 < n1 && i2 < n2 && !CHG(&fa, i1) && !CHG(&fb, i2)) {
            i1++;
            i2++;
            continue;
        }
        const long s1 = i1, s2 = i2;
        while (i1 < n1 && CHG(&fa, i1)) i1++;
        while (i2 < n2 && CHG(&fb, i2)) i2++;
        if (i1 == s1 && i2 == s2) {
            // Should not happen; avoid looping forever.
            if (i1 < n1) i1++;
            if (i2 < n2) i2++;
            continue;
        }
        const GitLineHunk h = {s1, i1 - s1, s2, i2 - s2};
        array_push(out, h);
    }
    free(fa.rchg);
    free(fb.rchg);
    free(ia);
    free(ib);
    strmap_free(&ids);
}

// ------------------------------------------------------------ output

static void abbrev_oid(GitRepo *repo, Str *out, const GitOid *o) {
    if (git_oid_is_null(o)) {
        for (int i = git_repo_default_abbrev(repo); i > 0; i--) str_push(out, '0');
        return;
    }
    git_repo_abbrev(repo, out, o, -1);
}

static void mode6(Str *out, uint32_t mode) { str_appendf(out, "%06o", mode); }

static long func_line(const GitLines *a, long start, long limit, Str *func) {
    const long step = start > limit ? -1 : 1;
    for (long l = start; l != limit && l >= 0 && l < (long)a->len; l += step) {
        const StrView rec = a->items[l];
        if (rec.len && (isalpha((unsigned char)rec.ptr[0]) || rec.ptr[0] == '_' || rec.ptr[0] == '$')) {
            size_t len = rec.len < 80 ? rec.len : 80;
            while (len > 0 && isspace((unsigned char)rec.ptr[len - 1])) len--;
            str_set(func, sv_make(rec.ptr, len));
            return l;
        }
    }
    return -1;
}

static void emit_line(Str *out, char sign, StrView line) {
    str_push(out, sign);
    str_append(out, line);
    if (!(line.len && line.ptr[line.len - 1] == '\n')) str_append(out, SV_LIT("\n\\ No newline at end of file\n"));
}

static void emit_hunks(Str *out, const GitLines *a, const GitLines *b, const GitLineHunks *hunks, int ctx) {
    Str func = STR_INIT;
    long funcprev = -1;
    size_t i = 0;
    const GitLineHunk *H = hunks->items;
    while (i < hunks->len) {
        size_t j = i;
        while (j + 1 < hunks->len && H[j + 1].a0 - (H[j].a0 + H[j].a_len) <= 2 * ctx) j++;
        long s1 = max_l(H[i].a0 - ctx, 0L);
        long s2 = max_l(H[i].b0 - ctx, 0L);
        long e1 = min_l(H[j].a0 + H[j].a_len + ctx, (long)a->len);
        long e2 = min_l(H[j].b0 + H[j].b_len + ctx, (long)b->len);
        // Context can't extend past what the other side has in common.
        const long lead = H[i].a0 - s1;
        const long lead2 = H[i].b0 - s2;
        const long l = min_l(lead, lead2);
        s1 = H[i].a0 - l;
        s2 = H[i].b0 - l;
        const long trail = e1 - (H[j].a0 + H[j].a_len);
        const long trail2 = e2 - (H[j].b0 + H[j].b_len);
        const long t = min_l(trail, trail2);
        e1 = H[j].a0 + H[j].a_len + t;
        e2 = H[j].b0 + H[j].b_len + t;
        func_line(a, s1 - 1, funcprev, &func);
        funcprev = s1 - 1;
        const long c1 = e1 - s1, c2 = e2 - s2;
        str_appendf(out, "@@ -%ld", c1 ? s1 + 1 : s1);
        if (c1 != 1) str_appendf(out, ",%ld", c1);
        str_appendf(out, " +%ld", c2 ? s2 + 1 : s2);
        if (c2 != 1) str_appendf(out, ",%ld", c2);
        str_append(out, SV_LIT(" @@"));
        if (func.len) {
            str_push(out, ' ');
            str_append(out, str_view(&func));
        }
        str_push(out, '\n');
        long pa = s1;
        for (size_t k = i; k <= j; k++) {
            const GitLineHunk *h = &H[k];
            while (pa < h->a0) {
                emit_line(out, ' ', a->items[pa]);
                pa++;
            }
            for (long x = h->a0; x < h->a0 + h->a_len; x++) emit_line(out, '-', a->items[x]);
            for (long y = h->b0; y < h->b0 + h->b_len; y++) emit_line(out, '+', b->items[y]);
            pa = h->a0 + h->a_len;
        }
        while (pa < e1) {
            emit_line(out, ' ', a->items[pa]);
            pa++;
        }
        i = j + 1;
    }
    str_free(&func);
}

static StrView path_b(const GitDiffPair *p) { return p->b.path.len ? str_view(&p->b.path) : str_view(&p->a.path); }

static void side_copy(GitDiffSide *dst, const GitDiffSide *src) {
    *dst = *src;
    dst->path = str_from(str_view(&src->path));
    dst->abs = str_from(str_view(&src->abs));
    dst->data = str_from(str_view(&src->data));
}

static void pair_copy(GitDiffPair *dst, const GitDiffPair *src) {
    dst->status = src->status;
    dst->score = src->score;
    side_copy(&dst->a, &src->a);
    side_copy(&dst->b, &src->b);
    dst->sub_state = str_from(str_view(&src->sub_state));
}

static void split_type_changes(GitDiffPairs *pairs) {
    bool any = false;
    for (size_t i = 0; i < pairs->len; i++)
        if (pairs->items[i].status == 'T') any = true;
    if (!any) return;
    GitDiffPairs out = {NULL, 0, 0};
    for (size_t i = 0; i < pairs->len; i++) {
        GitDiffPair *p = &pairs->items[i];
        if (p->status != 'T') {
            array_push(&out, *p);
            git_diff_pair_init(p);
            continue;
        }
        GitDiffPair d, a;
        pair_copy(&d, p);
        pair_copy(&a, p);
        d.status = 'D';
        d.b.mode = 0;
        memset(&d.b.oid, 0, sizeof d.b.oid);
        str_clear(&d.b.abs);
        d.b.loaded = false;
        str_clear(&d.b.data);
        a.status = 'A';
        a.a.mode = 0;
        memset(&a.a.oid, 0, sizeof a.a.oid);
        a.a.loaded = false;
        str_clear(&a.a.data);
        array_push(&out, d);
        array_push(&out, a);
    }
    git_diff_pairs_free(pairs);
    *pairs = out;
}

static void quote_prefixed(Str *out, const char *prefix, StrView path) {
    Str s = str_from_cstr(prefix);
    str_append(&s, path);
    git_quote_path(out, str_view(&s), true, false);
    str_free(&s);
}

void git_diff_options_init(GitDiffOptions *o) {
    o->context = 3;
    o->patch = true;
    o->stat = false;
    o->stat_width = 80;
}

void git_format_patch(GitRepo *repo, GitDiffPairs *pairs, const GitDiffOptions *opts, Str *out) {
    split_type_changes(pairs);
    GitLines a = {NULL, 0, 0}, b = {NULL, 0, 0};
    GitLineHunks hunks = {NULL, 0, 0};
    for (size_t pi = 0; pi < pairs->len; pi++) {
        GitDiffPair *p = &pairs->items[pi];
        const StrView na = str_view(&p->a.path), nb = path_b(p);
        str_append(out, SV_LIT("diff --git "));
        quote_prefixed(out, "a/", na);
        str_push(out, ' ');
        quote_prefixed(out, "b/", nb);
        str_push(out, '\n');
        const bool is_new = p->a.mode == 0, is_del = p->b.mode == 0;
        if (is_new) {
            str_append(out, SV_LIT("new file mode "));
            mode6(out, p->b.mode);
            str_push(out, '\n');
        } else if (is_del) {
            str_append(out, SV_LIT("deleted file mode "));
            mode6(out, p->a.mode);
            str_push(out, '\n');
        } else if (p->a.mode != p->b.mode) {
            str_append(out, SV_LIT("old mode "));
            mode6(out, p->a.mode);
            str_append(out, SV_LIT("\nnew mode "));
            mode6(out, p->b.mode);
            str_push(out, '\n');
        }
        if (p->status == 'R') {
            str_appendf(out, "similarity index %d%%\n", p->score);
            str_append(out, SV_LIT("rename from "));
            git_quote_path(out, na, true, false);
            str_append(out, SV_LIT("\nrename to "));
            git_quote_path(out, nb, true, false);
            str_push(out, '\n');
        }
        if (!git_load_side(repo, &p->a) || !git_load_side(repo, &p->b)) continue;
        if (p->b.mode && git_oid_is_null(&p->b.oid)) p->b.oid = git_hash_object(GIT_OBJ_BLOB, str_view(&p->b.data));
        if (!git_oid_eq(&p->a.oid, &p->b.oid)) {
            str_append(out, SV_LIT("index "));
            abbrev_oid(repo, out, &p->a.oid);
            str_append(out, SV_LIT(".."));
            abbrev_oid(repo, out, &p->b.oid);
            if (!is_new && !is_del && p->a.mode == p->b.mode) {
                str_push(out, ' ');
                mode6(out, p->a.mode);
            }
            str_push(out, '\n');
        } else if (!p->b.dirty) {
            continue;  // pure rename / mode change: no content to show
        }
        const bool binary = ((p->a.mode & 0170000) != 0160000 && is_binary_data(str_view(&p->a.data))) ||
                            ((p->b.mode & 0170000) != 0160000 && is_binary_data(str_view(&p->b.data)));
        if (binary) {
            str_append(out, SV_LIT("Binary files "));
            if (is_new) {
                str_append(out, SV_LIT("/dev/null"));
            } else {
                str_append(out, SV_LIT("a/"));
                str_append(out, na);
            }
            str_append(out, SV_LIT(" and "));
            if (is_del) {
                str_append(out, SV_LIT("/dev/null"));
            } else {
                str_append(out, SV_LIT("b/"));
                str_append(out, nb);
            }
            str_append(out, SV_LIT(" differ\n"));
            continue;
        }
        git_split_lines(str_view(&p->a.data), &a);
        git_split_lines(str_view(&p->b.data), &b);
        git_diff_lines(a.items, a.len, b.items, b.len, &hunks);
        // git prints the ---/+++ pair along with the first hunk: none at
        // all for, e.g., a new empty file.
        if (hunks.len == 0) continue;
        str_append(out, SV_LIT("--- "));
        if (is_new) str_append(out, SV_LIT("/dev/null"));
        else quote_prefixed(out, "a/", na);
        str_append(out, SV_LIT("\n+++ "));
        if (is_del) str_append(out, SV_LIT("/dev/null"));
        else quote_prefixed(out, "b/", nb);
        str_push(out, '\n');
        emit_hunks(out, &a, &b, &hunks, opts->context);
    }
    array_free(&a);
    array_free(&b);
    array_free(&hunks);
}

static bool quote_changes(StrView s) {
    Str q = STR_INIT;
    git_quote_path(&q, s, true, false);
    const bool changed = !sv_eq(str_view(&q), s);
    str_free(&q);
    return changed;
}

static void pprint_rename(Str *out, StrView a, StrView b) {
    if (quote_changes(a) || quote_changes(b)) {
        git_quote_path(out, a, true, false);
        str_append(out, SV_LIT(" => "));
        git_quote_path(out, b, true, false);
        return;
    }
    const long len_a = (long)a.len, len_b = (long)b.len;
    long pfx = 0;
    {
        long i = 0;
        while (i < len_a && i < len_b && a.ptr[i] == b.ptr[i]) {
            if (a.ptr[i] == '/') pfx = i + 1;
            i++;
        }
    }
    long sfx = 0;
    const long adjust = pfx ? 1 : 0;
    long oa = len_a, ob = len_b;  // positions (old_name = a + oa)
    // git compares *old_name == *new_name where old_name starts at the terminating NUL.
    while (pfx - adjust <= oa && pfx - adjust <= ob) {
        const char ca = oa < len_a ? a.ptr[oa] : '\0';
        const char cb = ob < len_b ? b.ptr[ob] : '\0';
        if (ca != cb) break;
        if (ca == '/') sfx = len_a - oa;
        oa--;
        ob--;
        if (oa < 0 || ob < 0) break;
    }
    const long amid = max_l(0L, len_a - pfx - sfx);
    const long bmid = max_l(0L, len_b - pfx - sfx);
    // (std::string::substr clamps its count to the string's end.)
    if (pfx + sfx) {
        str_append(out, sv_make(a.ptr, (size_t)pfx));
        str_push(out, '{');
    }
    str_append(out, sv_make(a.ptr + pfx, (size_t)min_l(amid, len_a - pfx)));
    str_append(out, SV_LIT(" => "));
    str_append(out, sv_make(b.ptr + pfx, (size_t)min_l(bmid, len_b - pfx)));
    if (pfx + sfx) {
        str_push(out, '}');
        str_append(out, sv_tail(a, (size_t)(len_a - sfx)));
    }
}

static int decimal_width(uint64_t n) {
    int w = 1;
    while (n >= 10) {
        n /= 10;
        w++;
    }
    return w;
}

static long scale_linear(long it, long width, long max_change) {
    if (!it) return 0;
    return 1 + (it * (width - 1) / max_change);
}

typedef struct StatFile {
    Str name;
    long added, deleted;
    bool binary, interesting;
} StatFile;
typedef struct StatFiles {
    StatFile *items;
    size_t len, cap;
} StatFiles;

static void rjust(Str *out, StrView s, int w) {
    for (long i = (long)s.len; i < w; i++) str_push(out, ' ');
    str_append(out, s);
}

static void spaces(Str *out, long n) {
    for (long i = 0; i < n; i++) str_push(out, ' ');
}

void git_format_stat(GitRepo *repo, GitDiffPairs *pairs, const GitDiffOptions *opts, Str *out) {
    StatFiles files = {NULL, 0, 0};
    GitLines la = {NULL, 0, 0}, lb = {NULL, 0, 0};
    GitLineHunks hunks = {NULL, 0, 0};
    for (size_t pi = 0; pi < pairs->len; pi++) {
        GitDiffPair *p = &pairs->items[pi];
        StatFile f;
        memset(&f, 0, sizeof f);
        if (p->status == 'R') pprint_rename(&f.name, str_view(&p->a.path), str_view(&p->b.path));
        else git_quote_path(&f.name, path_b(p), true, false);
        if (!git_load_side(repo, &p->a) || !git_load_side(repo, &p->b)) {
            str_free(&f.name);
            continue;
        }
        const bool sub = (p->a.mode & 0170000) == 0160000 || (p->b.mode & 0170000) == 0160000;
        f.binary = !sub && (is_binary_data(str_view(&p->a.data)) || is_binary_data(str_view(&p->b.data)));
        f.interesting = p->status != 'M' || p->a.mode != p->b.mode;
        if (f.binary) {
            f.added = (long)p->b.data.len;
            f.deleted = (long)p->a.data.len;
            if (sv_eq(str_view(&p->a.data), str_view(&p->b.data))) f.added = f.deleted = 0;
        } else {
            git_split_lines(str_view(&p->a.data), &la);
            git_split_lines(str_view(&p->b.data), &lb);
            git_diff_lines(la.items, la.len, lb.items, lb.len, &hunks);
            for (size_t k = 0; k < hunks.len; k++) {
                f.added += hunks.items[k].b_len;
                f.deleted += hunks.items[k].a_len;
            }
        }
        array_push(&files, f);
    }
    long max_change = 0, max_len = 0;
    int number_width = 0, bin_width = 0;
    for (size_t i = 0; i < files.len; i++) {
        const StatFile *f = &files.items[i];
        const long change = f->added + f->deleted;
        if (!f->interesting && change == 0 && !f->binary) continue;
        max_len = max_l(max_len, (long)f->name.len);
        if (f->binary) {
            const int w = 14 + decimal_width((uint64_t)f->added) + decimal_width((uint64_t)f->deleted);
            if (w > bin_width) bin_width = w;
            number_width = 3;
            continue;
        }
        max_change = max_l(max_change, change);
    }
    long width = opts->stat_width;
    {
        const int dw = decimal_width((uint64_t)max_change);
        if (dw > number_width) number_width = dw;
    }
    if (width < 16 + 6 + number_width) width = 16 + 6 + number_width;
    long graph_width = max_change + 4 > bin_width ? max_change : bin_width - 4;
    long name_width = max_len;
    if (name_width + number_width + 6 + graph_width > width) {
        if (graph_width > width * 3 / 8 - number_width - 6) {
            graph_width = width * 3 / 8 - number_width - 6;
            if (graph_width < 6) graph_width = 6;
        }
        if (name_width > width - number_width - 6 - graph_width) name_width = width - number_width - 6 - graph_width;
        else graph_width = width - number_width - 6 - name_width;
    }
    long total_files = 0, adds = 0, dels = 0;
    char num[32];
    for (size_t i = 0; i < files.len; i++) {
        const StatFile *f = &files.items[i];
        const long added = f->added, deleted = f->deleted;
        if (!f->interesting && added + deleted == 0 && !f->binary) continue;
        total_files++;
        StrView name = str_view(&f->name);
        const char *prefix = "";
        long len = name_width;
        if (name_width < (long)name.len) {
            prefix = "...";
            len -= 3;
            if (len < 0) len = 0;
            name = sv_tail(name, name.len - (size_t)len);
            const size_t slash = sv_find_char(name, '/', 0);
            if (slash != SV_NPOS) name = sv_tail(name, slash);
        }
        long padding = len - (long)name.len;
        if (padding < 0) padding = 0;
        if (f->binary) {
            str_push(out, ' ');
            str_append_cstr(out, prefix);
            str_append(out, name);
            spaces(out, padding);
            str_append(out, SV_LIT(" | "));
            rjust(out, SV_LIT("Bin"), number_width);
            if (!added && !deleted) {
                str_push(out, '\n');
                continue;
            }
            str_appendf(out, " %ld -> %ld bytes\n", deleted, added);
            continue;
        }
        adds += added;
        dels += deleted;
        long add = added, del = deleted;
        if (graph_width <= max_change) {
            long total = scale_linear(add + del, graph_width, max_change);
            if (total < 2 && add && del) total = 2;
            if (add < del) {
                add = scale_linear(add, graph_width, max_change);
                del = total - add;
            } else {
                del = scale_linear(del, graph_width, max_change);
                add = total - del;
            }
        }
        str_push(out, ' ');
        str_append_cstr(out, prefix);
        str_append(out, name);
        spaces(out, padding);
        str_append(out, SV_LIT(" | "));
        snprintf(num, sizeof num, "%ld", added + deleted);
        rjust(out, sv_from_cstr(num), number_width);
        if (added + deleted) str_push(out, ' ');
        for (long k = 0; k < add; k++) str_push(out, '+');
        for (long k = 0; k < del; k++) str_push(out, '-');
        str_push(out, '\n');
    }
    if (total_files == 0) {
        str_append(out, SV_LIT(" 0 files changed\n"));
    } else {
        str_appendf(out, " %ld%s", total_files, total_files == 1 ? " file changed" : " files changed");
        if (adds || dels == 0) str_appendf(out, ", %ld%s", adds, adds == 1 ? " insertion(+)" : " insertions(+)");
        if (dels || adds == 0) str_appendf(out, ", %ld%s", dels, dels == 1 ? " deletion(-)" : " deletions(-)");
        str_push(out, '\n');
    }
    for (size_t i = 0; i < files.len; i++) str_free(&files.items[i].name);
    array_free(&files);
    array_free(&la);
    array_free(&lb);
    array_free(&hunks);
}

// ------------------------------------------------------------ combined diff

// A port of git's combine-diff.c (dense mode, the `--cc` that `git show`
// uses for merges): per result line, which parents it is new to; per
// position, the lines lost from which parents (coalesced across parents by
// LCS); then git's hunk selection and its `@@@` output.
typedef struct LostLine {
    Str text;  // without the '\n'
    unsigned long parent_map;
} LostLine;
typedef struct LostLines {
    LostLine *items;
    size_t len, cap;
} LostLines;
typedef struct SLine {
    StrView text;  // the result line, without '\n'
    LostLines lost;
    LostLines plost;  // pending for the parent being processed
    unsigned long flag;
    unsigned long *p_lno;
} SLine;
#define COMBINED_CONTEXT 3UL

static void lost_free(LostLines *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].text);
    array_free(l);
}

static void coalesce_lines(LostLines *base, LostLines *newv, int parent) {
    if (newv->len == 0) return;
    if (base->len == 0) {
        lost_free(base);
        *base = *newv;
        memset(newv, 0, sizeof *newv);
        return;
    }
    enum { kMatch, kBase, kNew };
    const size_t lb = base->len, ln = newv->len;
    int *lcs = (int *)xcalloc((lb + 1) * (ln + 1), sizeof *lcs);
    char *dir = (char *)xmalloc((lb + 1) * (ln + 1));
    memset(dir, kBase, (lb + 1) * (ln + 1));
#define AT(m, i, j) (m)[(i) * (ln + 1) + (j)]
    for (size_t j = 1; j <= ln; j++) AT(dir, 0, j) = kNew;
    for (size_t i = 1; i <= lb; i++) {
        for (size_t j = 1; j <= ln; j++) {
            if (sv_eq(str_view(&base->items[i - 1].text), str_view(&newv->items[j - 1].text))) {
                AT(lcs, i, j) = AT(lcs, i - 1, j - 1) + 1;
                AT(dir, i, j) = kMatch;
            } else if (AT(lcs, i, j - 1) >= AT(lcs, i - 1, j)) {
                AT(lcs, i, j) = AT(lcs, i, j - 1);
                AT(dir, i, j) = kNew;
            } else {
                AT(lcs, i, j) = AT(lcs, i - 1, j);
                AT(dir, i, j) = kBase;
            }
        }
    }
    size_t i = lb, j = ln;
    while (i != 0 || j != 0) {
        if (AT(dir, i, j) == kMatch) {
            base->items[i - 1].parent_map |= 1UL << parent;
            i--;
            j--;
        } else if (AT(dir, i, j) == kNew) {
            LostLine ll = {str_from(str_view(&newv->items[j - 1].text)), newv->items[j - 1].parent_map};
            array_insert(base, i, ll);
            j--;
        } else {
            i--;
        }
    }
#undef AT
    free(lcs);
    free(dir);
    lost_free(newv);
}

static unsigned long find_next(const SLine *sl, unsigned long mark, unsigned long i, unsigned long cnt,
                               bool uninteresting) {
    while (i <= cnt) {
        const bool marked = (sl[i].flag & mark) != 0;
        if (uninteresting ? !marked : marked) return i;
        i++;
    }
    return i;
}

static unsigned long adjust_hunk_tail(const SLine *sl, unsigned long all_mask, unsigned long hunk_begin,
                                      unsigned long i) {
    if (hunk_begin + 1 <= i && !(sl[i - 1].flag & all_mask)) i--;
    return i;
}

static bool give_context(SLine *sl, unsigned long cnt, int num_parent) {
    const unsigned long all_mask = (1UL << num_parent) - 1;
    const unsigned long mark = 1UL << num_parent;
    const unsigned long no_pre_delete = 2UL << num_parent;
    unsigned long i = find_next(sl, mark, 0, cnt, false);
    if (cnt < i) return false;
    while (i <= cnt) {
        unsigned long j = COMBINED_CONTEXT < i ? i - COMBINED_CONTEXT : 0;
        while (j < i) {
            if (!(sl[j].flag & mark)) sl[j].flag |= no_pre_delete;
            sl[j++].flag |= mark;
        }
        for (;;) {
            j = find_next(sl, mark, i, cnt, true);
            if (cnt < j) return true;
            unsigned long k = find_next(sl, mark, j, cnt, false);
            j = adjust_hunk_tail(sl, all_mask, i, j);
            if (k < j + COMBINED_CONTEXT) {
                while (j < k) sl[j++].flag |= mark;
                i = k;
                continue;
            }
            i = k;
            k = (j + COMBINED_CONTEXT < cnt + 1) ? j + COMBINED_CONTEXT : cnt + 1;
            while (j < k) sl[j++].flag |= mark;
            break;
        }
    }
    return true;
}

static bool make_hunks(SLine *sl, unsigned long cnt, int num_parent) {
    const unsigned long all_mask = (1UL << num_parent) - 1;
    const unsigned long mark = 1UL << num_parent;
    for (unsigned long i = 0; i <= cnt; i++) {
        if ((sl[i].flag & all_mask) || sl[i].lost.len) sl[i].flag |= mark;
        else sl[i].flag &= ~mark;
    }
    unsigned long i = 0;
    while (i <= cnt) {
        while (i <= cnt && !(sl[i].flag & mark)) i++;
        if (cnt < i) break;
        const unsigned long hunk_begin = i;
        unsigned long j;
        for (j = i + 1; j <= cnt; j++) {
            if (!(sl[j].flag & mark)) {
                unsigned long la = adjust_hunk_tail(sl, all_mask, hunk_begin, j);
                la = (la + COMBINED_CONTEXT < cnt + 1) ? la + COMBINED_CONTEXT : cnt + 1;
                bool contin = false;
                while (la && j <= --la) {
                    if (sl[la].flag & mark) {
                        contin = true;
                        break;
                    }
                }
                if (!contin) break;
                j = la;
            }
        }
        const unsigned long hunk_end = j;
        unsigned long same_diff = 0;
        bool has_interesting = false;
        for (j = i; j < hunk_end && !has_interesting; j++) {
            unsigned long this_diff = sl[j].flag & all_mask;
            if (this_diff) {
                if (!same_diff) {
                    same_diff = this_diff;
                } else if (same_diff != this_diff) {
                    has_interesting = true;
                    break;
                }
            }
            for (size_t q = 0; q < sl[j].lost.len; q++) {
                if (has_interesting) break;
                this_diff = sl[j].lost.items[q].parent_map;
                if (!same_diff) same_diff = this_diff;
                else if (same_diff != this_diff) has_interesting = true;
            }
        }
        if (!has_interesting && same_diff != all_mask)
            for (j = hunk_begin; j < hunk_end; j++) sl[j].flag &= ~mark;
        i = hunk_end;
    }
    return give_context(sl, cnt, num_parent);
}

static void dump_sline(Str *out, const SLine *sl, unsigned long cnt, int num_parent) {
    const unsigned long mark = 1UL << num_parent;
    const unsigned long no_pre_delete = 2UL << num_parent;
    unsigned long lno = 0;
    for (;;) {
        StrView hunk_comment = SV_LIT("");
        bool have_comment = false;
        while (lno <= cnt && !(sl[lno].flag & mark)) {
            const StrView t = sl[lno].text;
            if (lno < cnt && t.len && (isalpha((unsigned char)t.ptr[0]) || t.ptr[0] == '_' || t.ptr[0] == '$')) {
                hunk_comment = t;
                have_comment = true;
            }
            lno++;
        }
        if (cnt < lno) break;
        unsigned long hunk_end;
        for (hunk_end = lno + 1; hunk_end <= cnt; hunk_end++)
            if (!(sl[hunk_end].flag & mark)) break;
        unsigned long rlines = hunk_end - lno;
        if (cnt < hunk_end) rlines--;
        for (int n = 0; n <= num_parent; n++) str_push(out, '@');
        for (int n = 0; n < num_parent; n++) {
            const unsigned long l0 = sl[lno].p_lno[n];
            const unsigned long l1 = sl[hunk_end].p_lno[n];
            str_appendf(out, " -%lu,%lu", l0, l1 - l0);
        }
        str_appendf(out, " +%lu,%lu ", lno + 1, rlines);
        for (int n = 0; n <= num_parent; n++) str_push(out, '@');
        if (have_comment) {
            size_t comment_end = 0;
            for (size_t k = 0; k < 40 && k < hunk_comment.len; k++) {
                const unsigned char ch = (unsigned char)hunk_comment.ptr[k];
                if (!ch || ch == '\n') break;
                if (!isspace(ch)) comment_end = k;
            }
            if (comment_end) str_push(out, ' ');
            str_append(out, sv_make(hunk_comment.ptr, comment_end));
        }
        str_push(out, '\n');
        while (lno < hunk_end) {
            const SLine *s = &sl[lno++];
            if (!(s->flag & no_pre_delete)) {
                for (size_t q = 0; q < s->lost.len; q++) {
                    const LostLine *ll = &s->lost.items[q];
                    for (int n = 0; n < num_parent; n++) str_push(out, (ll->parent_map & (1UL << n)) ? '-' : ' ');
                    str_append(out, str_view(&ll->text));
                    str_push(out, '\n');
                }
            }
            if (cnt < lno) break;
            unsigned long p_mask = 1;
            for (int n = 0; n < num_parent; n++) {
                str_push(out, (p_mask & s->flag) ? '+' : ' ');
                p_mask <<= 1;
            }
            str_append(out, s->text);
            str_push(out, '\n');
        }
    }
}

static StrView strip_nl(StrView l) {
    if (l.len && l.ptr[l.len - 1] == '\n') l.len--;
    return l;
}

static void append_abbrev_or_zeros(GitRepo *repo, Str *out, const GitOid *o) { abbrev_oid(repo, out, o); }

typedef struct CombinedFile {
    GitRepo *repo;
    StrView path;
    int num_parent;
    const uint32_t *pmode;
    const GitOid *poid;
    uint32_t rmode;
    const GitOid *roid;
    bool mode_differs;
} CombinedFile;

static void combined_header(Str *out, const CombinedFile *cf, bool file_header) {
    str_append(out, SV_LIT("diff --cc "));
    git_quote_path(out, cf->path, true, false);
    str_push(out, '\n');
    str_append(out, SV_LIT("index "));
    for (int i = 0; i < cf->num_parent; i++) {
        if (i) str_push(out, ',');
        append_abbrev_or_zeros(cf->repo, out, &cf->poid[i]);
    }
    str_append(out, SV_LIT(".."));
    append_abbrev_or_zeros(cf->repo, out, cf->roid);
    str_push(out, '\n');
    bool added = false, deleted = false;
    if (cf->mode_differs) {
        deleted = cf->rmode == 0;
        added = !deleted;
        for (int i = 0; added && i < cf->num_parent; i++)
            if (cf->pmode[i] != 0) added = false;
        if (added) {
            str_appendf(out, "new file mode %06o", cf->rmode);
        } else {
            if (deleted) str_append(out, SV_LIT("deleted file "));
            str_append(out, SV_LIT("mode "));
            for (int i = 0; i < cf->num_parent; i++) str_appendf(out, "%s%06o", i ? "," : "", cf->pmode[i]);
            if (cf->rmode) str_appendf(out, "..%06o", cf->rmode);
        }
        str_push(out, '\n');
    }
    if (!file_header) return;
    if (added) {
        str_append(out, SV_LIT("--- /dev/null\n"));
    } else {
        str_append(out, SV_LIT("--- "));
        quote_prefixed(out, "a/", cf->path);
        str_push(out, '\n');
    }
    if (deleted) {
        str_append(out, SV_LIT("+++ /dev/null\n"));
    } else {
        str_append(out, SV_LIT("+++ "));
        quote_prefixed(out, "b/", cf->path);
        str_push(out, '\n');
    }
}

static void subproject_data(Str *out, const GitOid *o) {
    str_set(out, SV_LIT("Subproject commit "));
    git_oid_append_hex(out, o);
    str_push(out, '\n');
}

void git_format_combined(GitRepo *repo, const GitCommit *merge, int *num_paths, Str *out) {
    *num_paths = 0;
    const int num_parent = (int)merge->parents.len;
    if (num_parent < 2) return;
    const size_t np = (size_t)num_parent;
    GitTreeEntries result = {NULL, 0, 0};
    git_repo_flatten_tree_map(repo, &merge->tree, &result);
    GitTreeEntries *parents = (GitTreeEntries *)xcalloc(np, sizeof *parents);
    for (size_t i = 0; i < np; i++) {
        GitCommit pc;
        git_commit_init(&pc);
        if (git_repo_read_commit(repo, &merge->parents.items[i], &pc)) git_repo_flatten_tree_map(repo, &pc.tree, &parents[i]);
        git_commit_free(&pc);
    }
    // Paths that differ from every parent.
    StrList paths = STRLIST_INIT;
    {
        GitDiffPairs first = {NULL, 0, 0};
        git_diff_maps(&parents[0], &result, &first);
        for (size_t k = 0; k < first.len; k++) {
            const GitDiffPair *p = &first.items[k];
            const StrView path = p->b.mode ? str_view(&p->b.path) : str_view(&p->a.path);
            bool all = true;
            for (size_t i = 1; i < np && all; i++) {
                const GitTreeEntry *pi = git_tree_map_find(&parents[i], path);
                const GitTreeEntry *ri = git_tree_map_find(&result, path);
                const bool pe = pi != NULL, re = ri != NULL;
                if (pe == re && (!pe || (git_oid_eq(&pi->oid, &ri->oid) && pi->mode == ri->mode))) all = false;
            }
            if (all) strlist_push(&paths, path);
        }
        git_diff_pairs_free(&first);
    }
    *num_paths = (int)paths.len;
    uint32_t *pmode = (uint32_t *)xcalloc(np, sizeof *pmode);
    GitOid *poid = (GitOid *)xcalloc(np, sizeof *poid);
    Str *pdata = (Str *)xcalloc(np, sizeof *pdata);
    Str rdata = STR_INIT;
    GitLines rlines = {NULL, 0, 0}, plines = {NULL, 0, 0};
    GitLineHunks hunks = {NULL, 0, 0};
    for (size_t pi_ = 0; pi_ < paths.len; pi_++) {
        const StrView path = str_view(&paths.items[pi_]);
        const GitTreeEntry *ri = git_tree_map_find(&result, path);
        const uint32_t rmode = ri ? ri->mode : 0;
        GitOid roid;
        memset(&roid, 0, sizeof roid);
        if (ri) roid = ri->oid;
        for (size_t i = 0; i < np; i++) {
            pmode[i] = 0;
            memset(&poid[i], 0, sizeof poid[i]);
            str_clear(&pdata[i]);
            const GitTreeEntry *e = git_tree_map_find(&parents[i], path);
            if (e) {
                pmode[i] = e->mode;
                poid[i] = e->oid;
            }
        }
        bool mode_differs = false;
        for (size_t i = 0; i < np; i++)
            if (pmode[i] != rmode) mode_differs = true;
        const bool result_deleted = rmode == 0;
        str_clear(&rdata);
        if (!result_deleted) {
            if ((rmode & 0170000) == 0160000) subproject_data(&rdata, &roid);
            else git_repo_read_blob(repo, &roid, &rdata);
        }
        bool binary = is_binary_data(str_view(&rdata));
        for (size_t i = 0; i < np; i++) {
            if (!pmode[i]) continue;
            if ((pmode[i] & 0170000) == 0160000) subproject_data(&pdata[i], &poid[i]);
            else git_repo_read_blob(repo, &poid[i], &pdata[i]);
            if (is_binary_data(str_view(&pdata[i]))) binary = true;
        }
        const CombinedFile cf = {repo, path, num_parent, pmode, poid, rmode, &roid, mode_differs};
        if (binary) {
            combined_header(out, &cf, false);
            str_append(out, SV_LIT("Binary files differ\n"));
            continue;
        }
        git_split_lines(str_view(&rdata), &rlines);
        const unsigned long cnt = (unsigned long)rlines.len;
        SLine *sl = (SLine *)xcalloc(cnt + 2, sizeof *sl);
        for (unsigned long k = 0; k < cnt; k++) sl[k].text = strip_nl(rlines.items[k]);
        for (unsigned long k = 0; k < cnt + 2; k++) sl[k].p_lno = (unsigned long *)xcalloc(np, sizeof *sl[k].p_lno);
        for (int n = 0; n < num_parent; n++) {
            const size_t un = (size_t)n;
            int same_as = -1;
            for (int j = 0; j < n; j++)
                if (git_oid_eq(&poid[j], &poid[un]) && pmode[j] == pmode[un]) {
                    same_as = j;
                    break;
                }
            const unsigned long nmask = 1UL << n;
            if (same_as >= 0) {
                const unsigned long jmask = 1UL << same_as;
                for (unsigned long lno = 0; lno <= cnt + 1; lno++) {
                    SLine *s = &sl[lno];
                    s->p_lno[un] = s->p_lno[same_as];
                    for (size_t q = 0; q < s->lost.len; q++)
                        if (s->lost.items[q].parent_map & jmask) s->lost.items[q].parent_map |= nmask;
                    if (s->flag & jmask) s->flag |= nmask;
                }
                continue;
            }
            if (!result_deleted) {
                git_split_lines(str_view(&pdata[un]), &plines);
                git_diff_lines(plines.items, plines.len, rlines.items, rlines.len, &hunks);
                for (size_t hi = 0; hi < hunks.len; hi++) {
                    const GitLineHunk *h = &hunks.items[hi];
                    const unsigned long nb = (unsigned long)(h->b_len ? h->b0 + 1 : h->b0);
                    const unsigned long nn = (unsigned long)h->b_len;
                    SLine *bucket = nn == 0 ? &sl[nb] : &sl[nb - 1];
                    for (long x = h->a0; x < h->a0 + h->a_len; x++) {
                        const LostLine ll = {str_from(strip_nl(plines.items[x])), nmask};
                        array_push(&bucket->plost, ll);
                    }
                    for (long y = 0; y < h->b_len; y++) sl[h->b0 + y].flag |= nmask;
                }
            }
            unsigned long p_lno = 1;
            unsigned long lno;
            for (lno = 0; lno <= cnt; lno++) {
                SLine *s = &sl[lno];
                s->p_lno[un] = p_lno;
                if (s->plost.len) coalesce_lines(&s->lost, &s->plost, n);
                for (size_t q = 0; q < s->lost.len; q++)
                    if (s->lost.items[q].parent_map & nmask) p_lno++;
                if (lno < cnt && !(s->flag & nmask)) p_lno++;
            }
            sl[lno].p_lno[un] = p_lno;
        }
        const bool show_hunks = make_hunks(sl, cnt, num_parent);
        if (show_hunks || mode_differs) {
            combined_header(out, &cf, true);
            if (!result_deleted) dump_sline(out, sl, cnt, num_parent);
        }
        for (unsigned long k = 0; k < cnt + 2; k++) {
            lost_free(&sl[k].lost);
            lost_free(&sl[k].plost);
            free(sl[k].p_lno);
        }
        free(sl);
    }
    for (size_t i = 0; i < np; i++) {
        git_tree_entries_free(&parents[i]);
        str_free(&pdata[i]);
    }
    free(parents);
    free(pmode);
    free(poid);
    free(pdata);
    str_free(&rdata);
    strlist_free(&paths);
    git_tree_entries_free(&result);
    array_free(&rlines);
    array_free(&plines);
    array_free(&hunks);
}
