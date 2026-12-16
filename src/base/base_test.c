// Tests for src/base (C_MIGRATION_PLAN.md Stage 1): everything the rest of
// the C conversion stands on, so the edge cases here are the ones the C++
// it replaces relied on -- self-aliasing appends, empty fields in splits,
// overflow at the edges of int64, malformed UTF-8, removal order in maps,
// stability in sorts.

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/closure.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort_typed.h"
#include "base/sort.h"
#include "base/str.h"
#include "base/thread.h"
#include "base/tls.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static int g_checks;

static void check(int ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(e) check((e) ? 1 : 0, #e, __LINE__)
#define CHECK_SV(v, lit) CHECK(sv_eq((v), SV_LIT(lit)))

// --- mem ----------------------------------------------------------------------

static void test_mem(void) {
    char *p = xstrndup("ab\0cd", 5);
    CHECK(memcmp(p, "ab\0cd", 5) == 0 && p[5] == '\0');
    free(p);
    p = (char *)xmalloc(0);
    CHECK(p != NULL);
    free(p);
    int *z = (int *)xcalloc(10, sizeof(int));
    for (int i = 0; i < 10; i++) CHECK(z[i] == 0);
    free(z);

    Arena a;
    arena_init(&a);
    // Many small allocations, a huge one, then small again: all distinct,
    // all aligned, all writable.
    char *prev = NULL;
    for (int i = 0; i < 10000; i++) {
        char *q = (char *)arena_alloc(&a, (size_t)(i % 37) + 1);
        CHECK(((uintptr_t)q % sizeof(void *)) == 0);
        memset(q, 'x', (size_t)(i % 37) + 1);
        CHECK(q != prev);
        prev = q;
    }
    char *big = (char *)arena_alloc(&a, 5u << 20);
    memset(big, 1, 5u << 20);
    char *s = arena_strndup(&a, "hello", 3);
    CHECK(strcmp(s, "hel") == 0);
    int *zz = (int *)arena_calloc(&a, 100, sizeof(int));
    for (int i = 0; i < 100; i++) CHECK(zz[i] == 0);
    arena_free(&a);
    CHECK(a.head == NULL);
    arena_free(&a);  // twice is fine
}

// --- str ----------------------------------------------------------------------

static void test_views(void) {
    StrView v = SV_LIT("  hello, world \n");
    CHECK_SV(sv_trim(v), "hello, world");
    CHECK_SV(sv_trim_left(v), "hello, world \n");
    CHECK_SV(sv_trim_right(v), "  hello, world");
    CHECK_SV(sv_trim(SV_LIT("   ")), "");
    CHECK(sv_eq(sv_from_cstr(NULL), SV_LIT("")));

    StrView h = SV_LIT("abcabcab");
    CHECK(sv_find(h, SV_LIT("cab"), 0) == 2);
    CHECK(sv_find(h, SV_LIT("cab"), 3) == 5);
    CHECK(sv_find(h, SV_LIT("cab"), 6) == SV_NPOS);
    CHECK(sv_find(h, SV_LIT(""), 4) == 4);
    CHECK(sv_find(h, SV_LIT(""), 8) == 8);
    CHECK(sv_find(h, SV_LIT(""), 9) == SV_NPOS);
    CHECK(sv_find(h, SV_LIT("abcabcabX"), 0) == SV_NPOS);
    CHECK(sv_find(SV_LIT("aaab"), SV_LIT("aab"), 0) == 1);
    CHECK(sv_find_char(h, 'c', 3) == 5);
    CHECK(sv_rfind_char(h, 'c') == 5);
    CHECK(sv_rfind_char(h, 'z') == SV_NPOS);
    CHECK(sv_find_any(h, "cz", 0) == 2);
    CHECK_SV(sv_sub(h, 2, 3), "cab");
    CHECK_SV(sv_sub(h, 6, 100), "ab");
    CHECK_SV(sv_sub(h, 100, 1), "");
    CHECK_SV(sv_tail(h, 5), "cab");

    CHECK(sv_starts_with(h, SV_LIT("abc")) && !sv_starts_with(h, SV_LIT("abd")));
    CHECK(sv_ends_with(h, SV_LIT("cab")) && sv_ends_with(h, SV_LIT("")));
    CHECK(!sv_ends_with(SV_LIT("b"), SV_LIT("ab")));
    CHECK(sv_cmp(SV_LIT("ab"), SV_LIT("abc")) < 0);
    CHECK(sv_cmp(SV_LIT("b"), SV_LIT("abc")) > 0);
    CHECK(sv_cmp(SV_LIT("\xff"), SV_LIT("a")) > 0);  // unsigned bytes, as std::string compared
    CHECK(sv_cmp(SV_LIT(""), SV_LIT("")) == 0);
    CHECK(sv_eq_ignore_ascii_case(SV_LIT("HeLLo"), SV_LIT("hello")));
    CHECK(sv_eq_cstr(SV_LIT("x"), "x"));
    CHECK(sv_hash(SV_LIT("a")) != sv_hash(SV_LIT("b")));
}

static void expect_split(const char *in, const char *const *want, size_t n) {
    StrView rest = sv_from_cstr(in), f;
    size_t i = 0;
    while (sv_split_next(&rest, ',', &f)) {
        CHECK(i < n);
        CHECK(sv_eq_cstr(f, want[i]));
        i++;
    }
    CHECK(i == n);
}

static void test_split_parse(void) {
    const char *a[] = {"a", "", "b"};
    expect_split("a,,b", a, 3);
    const char *b[] = {"a", ""};
    expect_split("a,", b, 2);
    const char *c[] = {""};
    expect_split("", c, 1);
    const char *d[] = {"", ""};
    expect_split(",", d, 2);

    int64_t i;
    CHECK(sv_parse_i64(SV_LIT("-42"), &i) && i == -42);
    CHECK(sv_parse_i64(SV_LIT("+7"), &i) && i == 7);
    CHECK(sv_parse_i64(SV_LIT("9223372036854775807"), &i) && i == INT64_MAX);
    CHECK(sv_parse_i64(SV_LIT("-9223372036854775808"), &i) && i == INT64_MIN);
    CHECK(!sv_parse_i64(SV_LIT("9223372036854775808"), &i));
    CHECK(!sv_parse_i64(SV_LIT("-9223372036854775809"), &i));
    CHECK(!sv_parse_i64(SV_LIT(""), &i) && !sv_parse_i64(SV_LIT("-"), &i));
    CHECK(!sv_parse_i64(SV_LIT("12a"), &i) && !sv_parse_i64(SV_LIT(" 1"), &i));
    double d1;
    CHECK(sv_parse_double(SV_LIT("1.5e3"), &d1) && d1 == 1500.0);
    CHECK(sv_parse_double(SV_LIT("-0.25"), &d1) && d1 == -0.25);
    CHECK(!sv_parse_double(SV_LIT("1.5x"), &d1) && !sv_parse_double(SV_LIT(""), &d1));
    CHECK(!sv_parse_double(SV_LIT(" 1"), &d1));
    // Longer than the on-stack buffer.
    char longnum[300];
    memset(longnum, '0', sizeof longnum);
    longnum[0] = '1';
    longnum[1] = '.';
    CHECK(sv_parse_double(sv_make(longnum, sizeof longnum), &d1) && d1 == 1.0);
}

static void test_str(void) {
    Str s = STR_INIT;
    CHECK(strcmp(str_cstr(&s), "") == 0 && s.len == 0);
    str_append_cstr(&s, "hello");
    str_push(&s, ' ');
    str_appendf(&s, "%d-%s", 42, "x");
    CHECK(strcmp(str_cstr(&s), "hello 42-x") == 0 && s.len == 10);
    // Appending a view of itself, across a reallocation.
    for (int k = 0; k < 6; k++) str_append(&s, str_view(&s));
    CHECK(s.len == 640 && memcmp(s.ptr + 630, "hello 42-x", 10) == 0);
    str_set(&s, sv_sub(str_view(&s), 6, 4));  // a view into itself
    CHECK(strcmp(str_cstr(&s), "42-x") == 0);
    str_insert(&s, 0, SV_LIT(">>"));
    str_insert(&s, 100, SV_LIT("<"));
    str_insert(&s, 3, sv_sub(str_view(&s), 0, 2));  // self view
    CHECK(strcmp(str_cstr(&s), ">>4>>2-x<") == 0);
    str_erase(&s, 2, 3);
    CHECK(strcmp(str_cstr(&s), ">>2-x<") == 0);
    str_erase(&s, 4, 100);
    CHECK(strcmp(str_cstr(&s), ">>2-") == 0);
    str_truncate(&s, 2);
    CHECK(strcmp(str_cstr(&s), ">>") == 0);
    str_free(&s);
    CHECK(s.ptr == NULL && s.len == 0);

    Str big = str_printf("%0300d", 7);  // past the 256-byte fast path
    CHECK(big.len == 300 && big.ptr[299] == '7' && big.ptr[300] == '\0');
    str_free(&big);

    Str r = str_from_cstr("a.b.c..");
    CHECK(str_replace_all(&r, SV_LIT("."), SV_LIT("::")) == 4);
    CHECK(strcmp(str_cstr(&r), "a::b::c::::") == 0);
    CHECK(str_replace_all(&r, SV_LIT("zz"), SV_LIT("y")) == 0);
    str_ascii_upper(&r);
    CHECK(strcmp(str_cstr(&r), "A::B::C::::") == 0);
    str_ascii_lower(&r);
    char *taken = str_take(&r);
    CHECK(strcmp(taken, "a::b::c::::") == 0 && r.ptr == NULL);
    free(taken);
    taken = str_take(&r);  // empty Str still hands back a real string
    CHECK(strcmp(taken, "") == 0);
    free(taken);

    StrList l = STRLIST_INIT;
    strlist_split(&l, SV_LIT("c,a,,b"), ',');
    CHECK(l.len == 4);
    strlist_sort(&l);
    Str j = strlist_join(&l, SV_LIT("|"));
    CHECK(strcmp(str_cstr(&j), "|a|b|c") == 0);
    str_free(&j);
    strlist_free(&l);
    CHECK(l.items == NULL && l.len == 0);
}

static void test_utf8(void) {
    uint32_t cp;
    CHECK(utf8_decode("A", 1, &cp) == 1 && cp == 'A');
    CHECK(utf8_decode("\xc3\xa9", 2, &cp) == 2 && cp == 0xE9);
    CHECK(utf8_decode("\xe2\x82\xac", 3, &cp) == 3 && cp == 0x20AC);
    CHECK(utf8_decode("\xf0\x9f\x98\x80", 4, &cp) == 4 && cp == 0x1F600);
    CHECK(utf8_decode("\xf0\x9f\x98", 3, &cp) == 1 && cp == UTF8_REPLACEMENT);  // truncated
    CHECK(utf8_decode("\xc0\xaf", 2, &cp) == 1 && cp == UTF8_REPLACEMENT);      // overlong '/'
    CHECK(utf8_decode("\xed\xa0\x80", 3, &cp) == 1 && cp == UTF8_REPLACEMENT);  // surrogate
    CHECK(utf8_decode("\xf4\x90\x80\x80", 4, &cp) == 1 && cp == UTF8_REPLACEMENT);  // > U+10FFFF
    CHECK(utf8_decode("\x80", 1, &cp) == 1 && cp == UTF8_REPLACEMENT);
    CHECK(utf8_decode("", 0, &cp) == 0);
    char buf[4];
    CHECK(utf8_encode(0x1F600, buf) == 4 && memcmp(buf, "\xf0\x9f\x98\x80", 4) == 0);
    CHECK(utf8_encode(0xD800, buf) == 3 && memcmp(buf, "\xef\xbf\xbd", 3) == 0);
    // Round trip every boundary.
    const uint32_t cps[] = {0, 0x7F, 0x80, 0x7FF, 0x800, 0xFFFF, 0x10000, 0x10FFFF};
    for (size_t i = 0; i < sizeof cps / sizeof cps[0]; i++) {
        size_t n = utf8_encode(cps[i], buf);
        CHECK(utf8_decode(buf, n, &cp) == n && cp == cps[i]);
    }
    CHECK(utf8_valid(SV_LIT("h\xc3\xa9llo \xef\xbf\xbd")));
    CHECK(!utf8_valid(SV_LIT("h\xc3llo")));
    CHECK(utf8_count(SV_LIT("h\xc3\xa9\xf0\x9f\x98\x80")) == 3);
    Str s = STR_INIT;
    str_push_codepoint(&s, 0xE9);
    str_push_codepoint(&s, 'x');
    CHECK(strcmp(str_cstr(&s), "\xc3\xa9x") == 0);
    str_free(&s);
}

// --- array ----------------------------------------------------------------------

typedef ARRAY(int) IntArray;

static void test_array(void) {
    IntArray a = ARRAY_INIT;
    for (int i = 0; i < 1000; i++) array_push(&a, i);
    CHECK(a.len == 1000 && a.items[999] == 999 && array_last(&a) == 999);
    CHECK(array_pop(&a) == 999 && a.len == 999);
    array_insert(&a, 0, -1);
    CHECK(a.items[0] == -1 && a.items[1] == 0 && a.len == 1000);
    array_remove(&a, 0);
    CHECK(a.items[0] == 0 && a.len == 999);
    array_remove_n(&a, 10, 5);
    CHECK(a.items[10] == 15 && a.len == 994);
    array_swap_remove(&a, 0);
    CHECK(a.items[0] == 998 && a.len == 993);
    array_resize(&a, 2000);
    CHECK(a.len == 2000 && a.items[1999] == 0 && a.items[992] != 0);
    array_resize(&a, 3);
    CHECK(a.len == 3);
    int *z = array_push_zeroed(&a, 4);
    CHECK(z == a.items + 3 && a.len == 7 && z[0] == 0 && z[3] == 0);
    array_clear(&a);
    CHECK(a.len == 0 && a.cap >= 2000);
    array_free(&a);
    CHECK(a.items == NULL && a.cap == 0);
}

// --- map ------------------------------------------------------------------------

static void test_strmap(void) {
    StrMap m;
    strmap_init(&m, sizeof(int));
    char key[32];
    for (int i = 0; i < 5000; i++) {
        snprintf(key, sizeof key, "k%d", i);
        bool added = false;
        *(int *)strmap_put(&m, sv_from_cstr(key), &added) = i;
        CHECK(added);
    }
    CHECK(strmap_len(&m) == 5000);
    bool added = true;
    CHECK(*(int *)strmap_put(&m, SV_LIT("k17"), &added) == 17 && !added);
    CHECK(strmap_get(&m, SV_LIT("nope")) == NULL && !strmap_has(&m, SV_LIT("k")));
    // Insertion order is the iteration order.
    CHECK(sv_eq(strmap_key_at(&m, 0), SV_LIT("k0")) && *(int *)strmap_value_at(&m, 4999) == 4999);
    // Remove every other key; the rest must all still be found.
    for (int i = 0; i < 5000; i += 2) {
        snprintf(key, sizeof key, "k%d", i);
        int out = -1;
        CHECK(strmap_remove(&m, sv_from_cstr(key), &out) && out == i);
    }
    CHECK(!strmap_remove(&m, SV_LIT("k0"), NULL));
    CHECK(strmap_len(&m) == 2500);
    for (int i = 0; i < 5000; i++) {
        snprintf(key, sizeof key, "k%d", i);
        int *v = (int *)strmap_get(&m, sv_from_cstr(key));
        CHECK((i % 2 == 0) ? v == NULL : (v && *v == i));
    }
    // Re-add removed keys (tombstones get reused or rehashed away).
    for (int i = 0; i < 5000; i += 2) {
        snprintf(key, sizeof key, "k%d", i);
        *(int *)strmap_put(&m, sv_from_cstr(key), NULL) = -i;
    }
    CHECK(strmap_len(&m) == 5000 && *(int *)strmap_get(&m, SV_LIT("k4")) == -4);
    // An empty key is a key.
    *(int *)strmap_put(&m, SV_LIT(""), NULL) = 99;
    CHECK(*(int *)strmap_get(&m, SV_LIT("")) == 99);
    size_t *order = strmap_sorted_order(&m);
    for (size_t i = 1; i < strmap_len(&m); i++)
        CHECK(sv_cmp(strmap_key_at(&m, order[i - 1]), strmap_key_at(&m, order[i])) < 0);
    CHECK(strmap_key_at(&m, order[0]).len == 0);
    free(order);
    strmap_clear(&m);
    CHECK(strmap_len(&m) == 0 && strmap_get(&m, SV_LIT("k1")) == NULL);
    *(int *)strmap_put(&m, SV_LIT("again"), NULL) = 1;
    CHECK(*(int *)strmap_get(&m, SV_LIT("again")) == 1);
    strmap_free(&m);
}

static void test_intmap(void) {
    IntMap m;
    intmap_init(&m, sizeof(double));
    for (uint64_t i = 0; i < 3000; i++) *(double *)intmap_put(&m, i * 7919u, NULL) = (double)i;
    CHECK(intmap_len(&m) == 3000);
    CHECK(*(double *)intmap_get(&m, 7919u * 5u) == 5.0 && !intmap_has(&m, 1));
    *(double *)intmap_put(&m, UINT64_MAX, NULL) = -1.0;
    CHECK(*(double *)intmap_get(&m, UINT64_MAX) == -1.0);
    for (uint64_t i = 0; i < 3000; i += 3) CHECK(intmap_remove(&m, i * 7919u, NULL));
    CHECK(intmap_len(&m) == 2001);
    size_t *order = intmap_sorted_order(&m);
    for (size_t i = 1; i < intmap_len(&m); i++) CHECK(intmap_key_at(&m, order[i - 1]) < intmap_key_at(&m, order[i]));
    CHECK(intmap_key_at(&m, order[intmap_len(&m) - 1]) == UINT64_MAX);
    free(order);
    intmap_free(&m);
}

// --- sort -------------------------------------------------------------------------

typedef struct Pair {
    int key, seq;
} Pair;

static int cmp_pair(const void *a, const void *b, void *ctx) {
    (void)ctx;
    int x = ((const Pair *)a)->key, y = ((const Pair *)b)->key;
    return x < y ? -1 : x > y;
}

static int cmp_int_key(const void *elem, const void *key, void *ctx) {
    (void)ctx;
    int x = *(const int *)elem, y = *(const int *)key;
    return x < y ? -1 : x > y;
}

static void test_sort(void) {
    // Sizes around the insertion-run and merge boundaries.
    const size_t sizes[] = {0, 1, 2, 15, 16, 17, 31, 32, 33, 1000, 4097};
    unsigned seed = 12345;
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        size_t n = sizes[s];
        Pair *p = (Pair *)xmalloc(xmul(n ? n : 1, sizeof *p));
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            p[i].key = (int)((seed >> 16) % 50u);
            p[i].seq = (int)i;
        }
        sort_stable(p, n, sizeof *p, cmp_pair, NULL);
        for (size_t i = 1; i < n; i++) {
            CHECK(p[i - 1].key <= p[i].key);
            if (p[i - 1].key == p[i].key) CHECK(p[i - 1].seq < p[i].seq);  // stable
        }
        free(p);
    }
    int v[] = {1, 3, 3, 3, 7, 9};
    int k = 3;
    CHECK(sort_lower_bound(v, 6, sizeof(int), &k, cmp_int_key, NULL) == 1);
    CHECK(sort_upper_bound(v, 6, sizeof(int), &k, cmp_int_key, NULL) == 4);
    k = 0;
    CHECK(sort_lower_bound(v, 6, sizeof(int), &k, cmp_int_key, NULL) == 0);
    k = 10;
    CHECK(sort_lower_bound(v, 6, sizeof(int), &k, cmp_int_key, NULL) == 6);
}

#define PAIR_LESS(a, b) ((a)->key < (b)->key)
SORT_LIKE_STD_DEFINE(sort_pairs_typed, Pair, PAIR_LESS)

// SORT_LIKE_STD_DEFINE leaves equal keys exactly where sort_like_std does.
static void test_sort_typed(void) {
    unsigned seed = 777;
    for (int trial = 0; trial < 3000; trial++) {
        seed = seed * 1103515245u + 12345u;
        const size_t n = (size_t)((seed >> 16) % (trial < 2000 ? 64u : 3000u));
        seed = seed * 1103515245u + 12345u;
        const unsigned distinct = 1u + (seed >> 16) % 40u;
        const int pattern = trial % 5;  // random, ascending, descending, organ pipe, sawtooth
        Pair *a = (Pair *)xmalloc(xmul(n ? n : 1, sizeof *a));
        Pair *b = (Pair *)xmalloc(xmul(n ? n : 1, sizeof *b));
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            int key = (int)((seed >> 16) % distinct);
            if (pattern == 1) key = (int)i / 3;
            if (pattern == 2) key = (int)(n - i) / 3;
            if (pattern == 3) key = (int)(i < n / 2 ? i : n - i);
            if (pattern == 4) key = (int)(i % 7);
            a[i].key = b[i].key = key;
            a[i].seq = b[i].seq = (int)i;
        }
        sort_like_std(a, n, sizeof *a, cmp_pair, NULL);
        sort_pairs_typed(b, n);
        bool same = true;
        for (size_t i = 0; i < n; i++) same = same && a[i].key == b[i].key && a[i].seq == b[i].seq;
        CHECK(same);
        free(a);
        free(b);
    }
}

// --- fs ---------------------------------------------------------------------------

static void test_paths(void) {
    CHECK_SV(path_basename(SV_LIT("a/b/c.txt")), "c.txt");
    CHECK_SV(path_basename(SV_LIT("a/b/")), "");
    CHECK_SV(path_basename(SV_LIT("c")), "c");
    CHECK_SV(path_dirname(SV_LIT("a/b/c")), "a/b");
    CHECK_SV(path_dirname(SV_LIT("c")), "");
    CHECK_SV(path_dirname(SV_LIT("/c")), "/");
    CHECK_SV(path_extension(SV_LIT("x/y.tar.Gz")), "Gz");
    CHECK_SV(path_extension(SV_LIT("x.d/README")), "");
    CHECK_SV(path_extension(SV_LIT(".bashrc")), "");
    Str e = path_extension_lower(SV_LIT("Notes.ORG"));
    CHECK(strcmp(str_cstr(&e), "org") == 0);
    str_free(&e);
    Str j = path_join(SV_LIT("a"), SV_LIT("b"));
    CHECK(strcmp(str_cstr(&j), "a/b") == 0);
    str_free(&j);
    j = path_join(SV_LIT("a/"), SV_LIT("b"));
    CHECK(strcmp(str_cstr(&j), "a/b") == 0);
    str_free(&j);
    j = path_join(SV_LIT("a"), SV_LIT("/abs"));
    CHECK(strcmp(str_cstr(&j), "/abs") == 0);
    str_free(&j);
    CHECK(path_is_absolute(SV_LIT("/x")) && !path_is_absolute(SV_LIT("x/y")));
}

static void test_fs(void) {
    Str tmp = STR_INIT;
    fs_temp_dir(&tmp);
#ifdef _WIN32
    str_appendf(&tmp, "/mep-base-test-%lu", (unsigned long)GetCurrentProcessId());
#else
    str_appendf(&tmp, "/mep-base-test-%ld", (long)getpid());
#endif
    const char *root = str_cstr(&tmp);
    fs_remove_all(root);
    Str nested = path_join(str_view(&tmp), SV_LIT("x/y/z"));
    CHECK(fs_mkdir_p(str_cstr(&nested)) && fs_is_dir(str_cstr(&nested)));
    CHECK(fs_mkdir_p(str_cstr(&nested)));  // already there

    Str file = path_join(str_view(&tmp), SV_LIT("x/f.txt"));
    const char data[] = "line1\nline2\0binary";
    CHECK(fs_write_file(str_cstr(&file), sv_make(data, sizeof data - 1)));
    CHECK(fs_append_file(str_cstr(&file), SV_LIT("+")));
    Str back = STR_INIT;
    CHECK(fs_read_file(str_cstr(&file), &back));
    CHECK(back.len == sizeof data && memcmp(back.ptr, data, sizeof data - 1) == 0 && back.ptr[back.len - 1] == '+');
    uint64_t size = 0;
    CHECK(fs_file_size(str_cstr(&file), &size) && size == sizeof data);
    int64_t mtime = 0;
    CHECK(fs_mtime_ns(str_cstr(&file), &mtime) && mtime > 0);
    CHECK(fs_is_file(str_cstr(&file)) && !fs_is_dir(str_cstr(&file)) && fs_exists(str_cstr(&file)));
    CHECK(!fs_file_size(str_cstr(&nested), &size));  // a directory has no file size

    Str copy = path_join(str_view(&tmp), SV_LIT("x/copy.txt"));
    CHECK(fs_copy_file(str_cstr(&file), str_cstr(&copy)));
    Str moved = path_join(str_view(&tmp), SV_LIT("x/a-moved.txt"));
    CHECK(fs_rename(str_cstr(&copy), str_cstr(&moved)) && !fs_exists(str_cstr(&copy)));

    StrList names = STRLIST_INIT;
    Str xdir = path_join(str_view(&tmp), SV_LIT("x"));
    CHECK(fs_list_dir(str_cstr(&xdir), &names));
    CHECK(names.len == 3);
    CHECK(strcmp(str_cstr(&names.items[0]), "a-moved.txt") == 0);
    CHECK(strcmp(str_cstr(&names.items[1]), "f.txt") == 0);
    CHECK(strcmp(str_cstr(&names.items[2]), "y") == 0);
    strlist_free(&names);

    Str real = STR_INIT;
    CHECK(fs_realpath(str_cstr(&xdir), &real) && path_is_absolute(str_view(&real)));
    Str cwd = STR_INIT;
    CHECK(fs_cwd(&cwd) && cwd.len > 0);

    CHECK(!fs_read_file("/definitely/not/here", &back));
    CHECK(!fs_remove(str_cstr(&xdir)));  // not empty
    CHECK(fs_remove_all(root) && !fs_exists(root));

    str_free(&real);
    str_free(&cwd);
    str_free(&xdir);
    str_free(&moved);
    str_free(&copy);
    str_free(&back);
    str_free(&file);
    str_free(&nested);
    str_free(&tmp);
}

// --- thread -----------------------------------------------------------------------

typedef struct Shared {
    Mutex m;
    Cond c;
    AtomicInt counter;
    long plain;  // guarded by m
    int ready;
} Shared;

MEP_TLS_DEFINE(static, int, worker_count)
#ifdef __TINYC__
#define worker_count (*worker_count_slot())
#endif

static void worker(void *ctx) {
    Shared *s = (Shared *)ctx;
    for (int i = 0; i < 10000; i++) {
        ++worker_count;
        atomic_int_add(&s->counter, 1);
        mutex_lock(&s->m);
        s->plain++;
        mutex_unlock(&s->m);
    }
    mutex_lock(&s->m);
    if (worker_count != 10000) abort();
    s->ready++;
    cond_broadcast(&s->c);
    mutex_unlock(&s->m);
}

static void test_threads(void) {
    Shared s;
    memset(&s, 0, sizeof s);
    mutex_init(&s.m);
    cond_init(&s.c);
    Thread t[4];
    for (int i = 0; i < 4; i++) CHECK(thread_start(&t[i], worker, &s));
    mutex_lock(&s.m);
    while (s.ready < 4) cond_wait(&s.c, &s.m);
    mutex_unlock(&s.m);
    for (int i = 0; i < 4; i++) thread_join(&t[i]);
    CHECK(worker_count == 0);
    CHECK(atomic_int_load(&s.counter) == 40000 && s.plain == 40000);
    int64_t expected = 40000;
    CHECK(atomic_int_cas(&s.counter, &expected, 1));
    expected = 5;
    CHECK(!atomic_int_cas(&s.counter, &expected, 2) && expected == 1);
    atomic_int_store(&s.counter, 9);
    CHECK(atomic_int_add(&s.counter, 1) == 9 && atomic_int_load(&s.counter) == 10);
    mutex_lock(&s.m);
    CHECK(!cond_wait_ms(&s.c, &s.m, 20));  // nobody signals: times out
    mutex_unlock(&s.m);
    cond_destroy(&s.c);
    mutex_destroy(&s.m);
}

static int g_once_count;
static void once_body(void) { g_once_count++; }
static Once g_once = ONCE_INIT;
static void once_worker(void *ctx) {
    (void)ctx;
    once_run(&g_once, once_body);
}

static void test_once(void) {
    Thread t[8];
    for (int i = 0; i < 8; i++) CHECK(thread_start(&t[i], once_worker, NULL));
    for (int i = 0; i < 8; i++) thread_join(&t[i]);
    once_run(&g_once, once_body);
    CHECK(g_once_count == 1);
}

// --- closure ----------------------------------------------------------------------

static void bump(void *ctx) { (*(int *)ctx)++; }

static void test_closure(void) {
    int n = 0;
    Closure c = {bump, &n};
    closure_call(c);
    closure_call(c);
    Closure none = {NULL, NULL};
    closure_call(none);
    CHECK(n == 2);
}

int main(void) {
    test_mem();
    test_views();
    test_split_parse();
    test_str();
    test_utf8();
    test_array();
    test_strmap();
    test_intmap();
    test_sort();
    test_sort_typed();
    test_paths();
    test_fs();
    test_threads();
    test_once();
    test_closure();
    printf("mep-base-test: %d checks passed\n", g_checks);
    return 0;
}
