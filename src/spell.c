#include "spell.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/sort.h"

static bool has_ascii_letter(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (isalpha((unsigned char)s.ptr[i])) return true;
    return false;
}

static bool has_digit(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (isdigit((unsigned char)s.ptr[i])) return true;
    return false;
}

static bool is_all_upper(StrView s) {
    bool any = false;
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char u = (unsigned char)s.ptr[i];
        if (islower(u)) return false;
        if (isupper(u)) any = true;
    }
    return any;
}

Str spell_to_lower_ascii(StrView s) {
    Str out = str_from(s);
    for (size_t i = 0; i < out.len; i++) {
        const unsigned char u = (unsigned char)out.ptr[i];
        if (u < 128) out.ptr[i] = (char)tolower(u);
    }
    return out;
}

static int min3(int a, int b, int c) {
    const int m = a < b ? a : b;
    return m < c ? m : c;
}

int spell_edit_distance(StrView a, StrView b, int max_dist) {
    const size_t n = a.len;
    const size_t m = b.len;
    if (abs((int)n - (int)m) > max_dist) return max_dist + 1;
    // Optimal String Alignment (restricted Damerau-Levenshtein): like plain
    // Levenshtein but an adjacent transposition (the single most common typo,
    // e.g. "teh"->"the", "recieve"->"receive") costs 1 rather than 2. Needs
    // three rolling rows so cur[j] can reach two back via prevprev[j-2].
    // Three rolling rows; on the stack for any ordinary word (called once
    // per suggestion candidate, so a heap allocation each added up).
    // Three rolling rows; on the stack for any ordinary word (called once
    // per suggestion candidate, so a heap allocation each added up).
    enum { kStackCols = 64 };
    int stack_rows[kStackCols * 3];
    int *rows = stack_rows;
    const size_t stride = m + 1 > kStackCols ? m + 1 : kStackCols;
    if (m + 1 > kStackCols) rows = (int *)xcalloc(stride * 3, sizeof *rows);
    int *prevprev = rows, *prev = rows + stride, *cur = rows + 2 * stride;
    for (size_t j = 0; j <= m; ++j) prevprev[j] = 0;
    for (size_t j = 0; j <= m; ++j) prev[j] = (int)j;
    int result = -1;
    for (size_t i = 1; i <= n && result < 0; ++i) {
        cur[0] = (int)i;
        int row_min = cur[0];
        for (size_t j = 1; j <= m; ++j) {
            const int cost = (a.ptr[i - 1] == b.ptr[j - 1]) ? 0 : 1;
            int v = min3(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost);
            if (i >= 2 && j >= 2 && a.ptr[i - 1] == b.ptr[j - 2] && a.ptr[i - 2] == b.ptr[j - 1] && prevprev[j - 2] + 1 < v)
                v = prevprev[j - 2] + 1;
            cur[j] = v;
            if (v < row_min) row_min = v;
        }
        if (row_min > max_dist) result = max_dist + 1;  // whole row too far -> prune
        int *t = prevprev;
        prevprev = prev;
        prev = cur;
        cur = t;
    }
    if (result < 0) result = prev[m];
    if (rows != stack_rows) free(rows);
    return result;
}

// A letter's Soundex digit ('0' = vowel/ignored group).
static char soundex_code(char c) {
    switch (toupper((unsigned char)c)) {
    case 'B': case 'F': case 'P': case 'V': return '1';
    case 'C': case 'G': case 'J': case 'K':
    case 'Q': case 'S': case 'X': case 'Z': return '2';
    case 'D': case 'T': return '3';
    case 'L': return '4';
    case 'M': case 'N': return '5';
    case 'R': return '6';
    default: return '0';  // A E I O U H W Y and non-letters
    }
}

Str spell_soundex(StrView word) {
    Str out = STR_INIT;
    size_t i = 0;
    while (i < word.len && !isalpha((unsigned char)word.ptr[i])) ++i;  // first ASCII letter
    if (i >= word.len) return out;
    str_push(&out, (char)toupper((unsigned char)word.ptr[i]));
    char last = soundex_code(word.ptr[i]);
    for (size_t k = i + 1; k < word.len && out.len < 4; ++k) {
        if (!isalpha((unsigned char)word.ptr[k])) continue;
        const char d = soundex_code(word.ptr[k]);
        // Same code as previous consonant collapses; a vowel resets so a later
        // repeat is kept (standard Soundex behaviour). H and W do not reset.
        const char skipped = (char)toupper((unsigned char)word.ptr[k - 1]);
        if (d != '0' && d != last) str_push(&out, d);
        if (skipped != 'H' && skipped != 'W') last = d;
    }
    while (out.len < 4) str_push(&out, '0');
    return out;
}

Str spell_match_case(StrView suggestion, StrView pattern) {
    Str out = str_from(suggestion);
    if (is_all_upper(pattern)) {
        for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)toupper((unsigned char)out.ptr[i]);
        return out;
    }
    if (pattern.len > 0 && isupper((unsigned char)pattern.ptr[0]) && out.len > 0)
        out.ptr[0] = (char)toupper((unsigned char)out.ptr[0]);
    return out;
}

void spell_default_personal_paths(Str *good_out, Str *wrong_out) {
    Str base = STR_INIT;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) {
        str_append_cstr(&base, xdg);
        str_append(&base, SV_LIT("/mep/spell"));
    } else if (home && *home) {
        str_append_cstr(&base, home);
        str_append(&base, SV_LIT("/.config/mep/spell"));
    }
    if (base.len == 0) {
        if (good_out) str_clear(good_out);
        if (wrong_out) str_clear(wrong_out);
        return;
    }
    if (good_out) {
        str_set(good_out, str_view(&base));
        str_append(good_out, SV_LIT("/en.add"));
    }
    if (wrong_out) {
        str_set(wrong_out, str_view(&base));
        str_append(wrong_out, SV_LIT("/en.wrong"));
    }
    str_free(&base);
}

// The ~200 most frequent English words (roughly descending frequency). Used
// only as the primary suggestion tie-break after edit distance, so that a
// typo of a common function word ("teh"->"the", "adn"->"and", "fro"->"for")
// resolves to the likeliest word rather than an alphabetically-earlier rare
// one. Not a dictionary (the bundled wordlist is), just a frequency hint.
static const char *const kCommonWords[] = {
    "the", "be", "to", "of", "and", "a", "in", "that", "have", "I", "it", "for", "not", "on", "with",
    "he", "as", "you", "do", "at", "this", "but", "his", "by", "from", "they", "we", "say", "her", "she",
    "or", "an", "will", "my", "one", "all", "would", "there", "their", "what", "so", "up", "out", "if",
    "about", "who", "get", "which", "go", "me", "when", "make", "can", "like", "time", "no", "just", "him",
    "know", "take", "people", "into", "year", "your", "good", "some", "could", "them", "see", "other",
    "than", "then", "now", "look", "only", "come", "its", "over", "think", "also", "back", "after", "use",
    "two", "how", "our", "work", "first", "well", "way", "even", "new", "want", "because", "any", "these",
    "give", "day", "most", "us", "is", "are", "was", "were", "been", "has", "had", "said", "did", "made",
    "many", "such", "where", "much", "before", "here", "through", "same", "too", "very", "should", "each",
    "those", "both", "between", "under", "while", "might", "great", "little", "own", "more", "must", "being",
    "off", "down", "still", "world", "life", "become", "around", "another", "part", "every", "found", "thing",
    "always", "something", "without", "however", "again", "against", "never", "during", "really", "although",
    "receive", "believe", "friend", "because", "beautiful", "different", "necessary", "separate", "definitely",
    "brown", "quick", "sentence", "misspelled",
};


static void letter_counts(StrView lower, unsigned char counts[26]) {
    memset(counts, 0, 26);
    for (size_t i = 0; i < lower.len; i++) {
        const char c = lower.ptr[i];
        if (c >= 'a' && c <= 'z' && counts[c - 'a'] < 255) counts[c - 'a']++;
    }
}

static int letter_count_distance(const unsigned char *a, const unsigned char *b) {
    int d = 0;
    for (size_t i = 0; i < 26; i++) d += abs((int)a[i] - (int)b[i]);
    return d;
}

static void set_add(StrMap *set, StrView key) { strmap_put(set, key, NULL); }

static void clear_by_len(SpellDict *d) {
    for (size_t i = 0; i < intmap_len(&d->by_len); i++) free(((SpellIndexList *)intmap_value_at(&d->by_len, i))->items);
    intmap_clear(&d->by_len);
}

void spell_init(SpellDict *d) {
    memset(d, 0, sizeof *d);
    strmap_init(&d->lower_set, 0);
    strmap_init(&d->personal_good, 0);
    strmap_init(&d->personal_wrong, 0);
    intmap_init(&d->by_len, sizeof(SpellIndexList));
    strmap_init(&d->common_rank, sizeof(int));
    d->ignore_uppercase = true;
}

void spell_free(SpellDict *d) {
    strlist_free(&d->words);
    strlist_free(&d->words_lower);
    free(d->letter_counts);
    strmap_free(&d->lower_set);
    strmap_free(&d->personal_good);
    strmap_free(&d->personal_wrong);
    clear_by_len(d);
    intmap_free(&d->by_len);
    strmap_free(&d->common_rank);
    str_free(&d->good_path);
    str_free(&d->wrong_path);
    memset(d, 0, sizeof *d);
}

static void index_word(SpellDict *d, StrView word) {
    if (word.len == 0) return;
    const int idx = (int)d->words.len;
    strlist_push(&d->words, word);
    Str lower = spell_to_lower_ascii(word);
    d->letter_counts = (unsigned char (*)[26])array_grow_(d->letter_counts, &d->letter_counts_cap, d->words.len,
                                                          sizeof *d->letter_counts);
    letter_counts(str_view(&lower), d->letter_counts[idx]);
    set_add(&d->lower_set, str_view(&lower));
    strlist_push(&d->words_lower, str_view(&lower));
    str_free(&lower);
    SpellIndexList *bucket = (SpellIndexList *)intmap_put(&d->by_len, (uint64_t)word.len, NULL);
    bucket->items = (int *)array_grow_(bucket->items, &bucket->cap, bucket->len + 1, sizeof *bucket->items);
    bucket->items[bucket->len++] = idx;
}

// Each non-comment line of `text`, trailing CR/space/tab trimmed (CRLF
// wordlists are tolerated), handed to fn.
typedef void (*SpellLineFn)(void *ctx, StrView line);
static void each_word_line(StrView text, SpellLineFn fn, void *ctx) {
    StrView rest = text, line;
    while (sv_split_next(&rest, '\n', &line)) {
        while (line.len > 0 && (line.ptr[line.len - 1] == '\r' || line.ptr[line.len - 1] == ' ' ||
                                line.ptr[line.len - 1] == '\t'))
            line.len--;
        if (line.len == 0 || line.ptr[0] == '#') continue;
        fn(ctx, line);
    }
}

static void index_line(void *ctx, StrView line) { index_word((SpellDict *)ctx, line); }

static void readd_personal_good(SpellDict *d) {
    for (size_t i = 0; i < strmap_len(&d->personal_good); i++) set_add(&d->lower_set, strmap_key_at(&d->personal_good, i));
}

bool spell_load_dictionary(SpellDict *d, const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        str_free(&text);
        return false;
    }
    strlist_free(&d->words);
    strlist_free(&d->words_lower);
    strmap_clear(&d->lower_set);
    clear_by_len(d);
    strmap_clear(&d->common_rank);
    for (int i = 0; i < (int)(sizeof kCommonWords / sizeof kCommonWords[0]); i++) {
        Str lower = spell_to_lower_ascii(sv_from_cstr(kCommonWords[i]));
        bool added = false;
        int *rank = (int *)strmap_put(&d->common_rank, str_view(&lower), &added);
        if (added) *rank = i;  // emplace: the first occurrence keeps its rank
        str_free(&lower);
    }
    each_word_line(str_view(&text), index_line, d);
    str_free(&text);
    // Re-apply personal-good words to the membership set (a reload must not drop them).
    readd_personal_good(d);
    return d->words.len > 0;
}

static void load_lower_line(void *ctx, StrView line) {
    Str lower = spell_to_lower_ascii(line);
    set_add((StrMap *)ctx, str_view(&lower));
    str_free(&lower);
}

static void load_into(StrView path, StrMap *set) {
    if (path.len == 0) return;
    Str p = str_from(path), text = STR_INIT;
    if (fs_read_file(str_cstr(&p), &text)) each_word_line(str_view(&text), load_lower_line, set);
    str_free(&text);
    str_free(&p);
}

void spell_set_personal_files(SpellDict *d, StrView good_path, StrView wrong_path) {
    str_set(&d->good_path, good_path);
    str_set(&d->wrong_path, wrong_path);
    strmap_clear(&d->personal_good);
    strmap_clear(&d->personal_wrong);
    load_into(str_view(&d->good_path), &d->personal_good);
    load_into(str_view(&d->wrong_path), &d->personal_wrong);
    readd_personal_good(d);
}

bool spell_ready(const SpellDict *d) { return d->words.len > 0; }

void spell_set_ignore_uppercase(SpellDict *d, bool v) { d->ignore_uppercase = v; }

bool spell_is_misspelled(const SpellDict *d, StrView word) {
    if (!spell_ready(d)) return false;
    if (word.len == 0) return false;
    if (!has_ascii_letter(word)) return false;                       // pure punctuation/symbols
    if (has_digit(word)) return false;                               // identifiers, versions, etc.
    if (d->ignore_uppercase && is_all_upper(word)) return false;     // acronyms
    Str lower = spell_to_lower_ascii(word);
    bool result;
    if (strmap_has(&d->personal_wrong, str_view(&lower))) result = true;        // user marked it wrong
    else if (strmap_has(&d->personal_good, str_view(&lower))) result = false;   // user marked it good
    else result = !strmap_has(&d->lower_set, str_view(&lower));
    str_free(&lower);
    return result;
}

typedef struct Cand {
    int dist;      // edit distance (lower better)
    int common;    // high-frequency rank, 1e6 if not a common word (lower better)
    int lenpen;    // 0 if same length as input (transposition/substitution), else 1
    int casepen;   // 0 if candidate case fits the input, else 1
    int phonetic;  // 0 if Soundex matches, 1 otherwise
    int order;     // wordlist index, final alphabetical tie-break
} Cand;

static int cmp_cand(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const Cand *a = (const Cand *)pa, *b = (const Cand *)pb;
    if (a->dist != b->dist) return a->dist < b->dist ? -1 : 1;
    if (a->common != b->common) return a->common < b->common ? -1 : 1;
    if (a->lenpen != b->lenpen) return a->lenpen < b->lenpen ? -1 : 1;
    if (a->casepen != b->casepen) return a->casepen < b->casepen ? -1 : 1;
    if (a->phonetic != b->phonetic) return a->phonetic < b->phonetic ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order ? 1 : 0;
}

void spell_suggest(const SpellDict *d, StrView word, int max, StrList *out) {
    if (!spell_ready(d) || word.len == 0 || max <= 0) return;
    Str lower = spell_to_lower_ascii(word);
    const int wlen = (int)lower.len;
    // A word longer than 4 chars can tolerate distance 2; short words only 1,
    // so a two-letter typo doesn't turn into a random unrelated word.
    const int max_dist = wlen <= 4 ? 1 : 2;
    Str wkey = spell_soundex(str_view(&lower));
    unsigned char wcounts[26];
    letter_counts(str_view(&lower), wcounts);
    const bool input_has_upper = !sv_eq(str_view(&lower), word);  // input carried a capital
    Cand *cands = NULL;
    size_t ncands = 0, cap = 0;
    for (int len = wlen - max_dist; len <= wlen + max_dist; ++len) {
        if (len < 0) continue;
        const SpellIndexList *bucket = (const SpellIndexList *)intmap_get(&d->by_len, (uint64_t)len);
        if (!bucket) continue;
        for (size_t b = 0; b < bucket->len; b++) {
            const int idx = bucket->items[b];
            if (letter_count_distance(d->letter_counts[idx], wcounts) > 2 * max_dist) continue;
            const StrView cand = str_view(&d->words.items[idx]);
            const StrView cand_lower = str_view(&d->words_lower.items[idx]);
            if (sv_eq(cand_lower, str_view(&lower))) continue;  // same word, not a suggestion
            const int dist = spell_edit_distance(str_view(&lower), cand_lower, max_dist);
            if (dist > max_dist) continue;
            const int *rank = (const int *)strmap_get(&d->common_rank, cand_lower);
            // A lowercase input shouldn't be "corrected" to a proper noun /
            // abbreviation (borwn -> Born, teh -> Te): penalize a candidate
            // that carries a capital the input didn't.
            const bool cand_has_upper = !sv_eq(cand_lower, cand);
            Str ckey = spell_soundex(cand_lower);
            Cand c = {dist, rank ? *rank : 1000000, (int)cand_lower.len == wlen ? 0 : 1,
                      (cand_has_upper && !input_has_upper) ? 1 : 0,
                      (wkey.len > 0 && sv_eq(str_view(&ckey), str_view(&wkey))) ? 0 : 1, idx};
            str_free(&ckey);
            cands = (Cand *)array_grow_(cands, &cap, ncands + 1, sizeof *cands);
            cands[ncands++] = c;
        }
    }
    sort_stable(cands, ncands, sizeof *cands, cmp_cand, NULL);
    for (size_t i = 0; i < ncands && (int)out->len < max; i++) {
        Str cased = spell_match_case(str_view(&d->words.items[cands[i].order]), word);
        strlist_push(out, str_view(&cased));
        str_free(&cased);
    }
    free(cands);
    str_free(&wkey);
    str_free(&lower);
}

// Appends `word` and a newline to `path`, creating its directory if needed.
static void append_word(const Str *path, StrView word) {
    if (path->len == 0) return;
    Str dir = str_from(path_dirname(str_view(path)));
    if (dir.len > 0) fs_mkdir_p(str_cstr(&dir));
    str_free(&dir);
    Str line = str_from(word);
    str_push(&line, '\n');
    fs_append_file(str_cstr(path), str_view(&line));
    str_free(&line);
}

void spell_add_good(SpellDict *d, StrView word) {
    Str lower = spell_to_lower_ascii(word);
    if (lower.len == 0) {
        str_free(&lower);
        return;
    }
    set_add(&d->personal_good, str_view(&lower));
    strmap_remove(&d->personal_wrong, str_view(&lower), NULL);  // adding as good clears a prior "wrong"
    set_add(&d->lower_set, str_view(&lower));
    str_free(&lower);
    append_word(&d->good_path, word);
}

void spell_add_wrong(SpellDict *d, StrView word) {
    Str lower = spell_to_lower_ascii(word);
    if (lower.len == 0) {
        str_free(&lower);
        return;
    }
    set_add(&d->personal_wrong, str_view(&lower));
    strmap_remove(&d->personal_good, str_view(&lower), NULL);
    str_free(&lower);
    append_word(&d->wrong_path, word);
}
