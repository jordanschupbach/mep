#ifndef MEP_SPELL_H
#define MEP_SPELL_H

// mep's own dependency-free spell checker -- there is no libhunspell/aspell
// linkage and no compiled .spl format anywhere in the build (a deliberate
// "keep dependencies to an absolute minimum" choice, same ethos as the
// in-house fzf-style FuzzyScore in editor.h). Instead this loads a plaintext
// one-word-per-line wordlist bundled as an asset (assets/spell/en_US.words,
// SCOWL-derived) and does its own membership check + edit-distance/phonetic
// suggestion ranking. This is Neovim's own approach minus the binary .spl
// container: a word list plus a hand-rolled suggester.
//
// Checking (spell_is_misspelled) is case-insensitive set membership, cheap enough to
// run over every visible word each frame for the SpellBad squiggle. Suggestion
// (spell_suggest) is on-demand only -- it scans the length-bucketed candidate pool
// and ranks by Levenshtein distance, tie-broken by a Soundex phonetic key and
// by wordlist order (a frequency proxy). A user-owned personal dictionary
// (nvim's spellfile model) lives in plaintext files the caller supplies, so a
// word the user "adds" passes immediately and persists across sessions.

#include <stdbool.h>

#include "base/map.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SpellIndexList {
    int *items;
    size_t len, cap;
} SpellIndexList;

typedef struct SpellDict {
    // Original-case words in file order (order = frequency proxy for ranking).
    StrList words;
    // Per word, computed once at load for Suggest (plans/PERFORMANCE_PLAN.md
    // S7): its lowercase form, and its a-z letter counts -- a substitution
    // moves the counts' L1 distance by at most 2, an insertion or deletion
    // by 1, a transposition not at all, so a candidate more than 2 x
    // max_dist away in counts cannot be within max_dist edits and is
    // skipped without running the edit-distance DP.
    StrList words_lower;
    unsigned char (*letter_counts)[26];
    size_t letter_counts_cap;
    // Lowercased membership set over words + personal good, for O(1) checking (no values).
    StrMap lower_set;
    // Lowercased personal overrides (no values).
    StrMap personal_good;
    StrMap personal_wrong;
    // word length -> SpellIndexList of indices into words, for banding the suggestion search.
    IntMap by_len;
    // Lowercased common English word -> frequency rank (0 = most common). The
    // wordlist is only alphabetical, so with no other signal a distance tie
    // between e.g. "the"/"tea"/"tee" for the typo "teh" would resolve
    // alphabetically ("tea"). This built-in high-frequency tier is the primary
    // tie-break after edit distance so the genuinely-likeliest word wins.
    StrMap common_rank;  // int values
    Str good_path;
    Str wrong_path;
    bool ignore_uppercase;
} SpellDict;

void spell_init(SpellDict *d);
void spell_free(SpellDict *d);
// Loads the main wordlist (one word per line; blank lines and lines
// starting with '#' ignored). Replaces any previously loaded dictionary.
// Returns false if the file could not be opened (checker then treats every
// word as correct, i.e. spell-checking is effectively off, rather than
// flagging the whole buffer). The caller resolves the asset path -- e.g.
// via main.cpp's DashboardAssetPath("spell/en_US.words") -- so this module
// stays free of any asset-location logic.
bool spell_load_dictionary(SpellDict *d, const char *path);
// Points the checker at the user's personal spellfiles and loads their
// current contents: `good_path` holds words to treat as correct (nvim `zg`),
// `wrong_path` holds words to always flag even if in the main dictionary
// (nvim `zw`). Either path may be empty to disable that half (e.g. in
// tests); a missing file is fine (treated as empty, created on first add).
// Remembers the paths so spell_add_good/spell_add_wrong can append to them.
void spell_set_personal_files(SpellDict *d, StrView good_path, StrView wrong_path);
// True once a dictionary with at least one word has been loaded. When
// false, spell_is_misspelled always returns false so nothing is flagged.
bool spell_ready(const SpellDict *d);
// Whether `word` (a single token, no surrounding whitespace) should be
// flagged as misspelled. Case-insensitive. Tokens with no ASCII letter,
// tokens containing a digit, and (by default) all-uppercase acronyms are
// never flagged. A word in the personal "wrong" list is always flagged; a
// word in the personal "good" list is never flagged.
bool spell_is_misspelled(const SpellDict *d, StrView word);
// Up to `max` correction candidates for `word`, best first. Ranked by
// edit distance, then Soundex match, then wordlist order. Each suggestion
// is re-cased to match `word`'s pattern (Titlecase / ALLCAPS / lower).
// Returns empty if the checker is not ready or nothing is close enough.
void spell_suggest(const SpellDict *d, StrView word, int max, StrList *out);
// Adds `word` to the personal "good" list: it passes spell_is_misspelled
// immediately and is appended to the good spellfile (dirs created as
// needed). A no-op for the file write if no good path was set.
void spell_add_good(SpellDict *d, StrView word);
// Adds `word` to the personal "wrong" list: it now fails spell_is_misspelled even
// if the main dictionary contains it, and is appended to the wrong
// spellfile. A no-op for the file write if no wrong path was set.
void spell_add_wrong(SpellDict *d, StrView word);
// Whether to skip all-uppercase tokens of length >= 2 (acronyms like NASA,
// JSON). Defaults true, matching vim's default of not flagging them.
void spell_set_ignore_uppercase(SpellDict *d, bool v);

// --- small pure helpers, exposed for unit testing -------------------------

// ASCII-lowercased copy (non-ASCII bytes pass through unchanged).
Str spell_to_lower_ascii(StrView s);
// Levenshtein edit distance, early-exiting once the running minimum exceeds
// `max_dist` (returns max_dist + 1 in that case) so callers can cheaply reject
// far-apart candidates.
int spell_edit_distance(StrView a, StrView b, int max_dist);
// Classic 4-character Soundex key (e.g. "Robert" -> "R163"). Empty for a
// token with no leading ASCII letter. Used only as a suggestion tie-breaker.
Str spell_soundex(StrView word);
// Re-cases `suggestion` to follow `pattern`'s shape: ALLCAPS if pattern is all
// uppercase (len >= 2), Titlecase if pattern starts uppercase, else unchanged.
Str spell_match_case(StrView suggestion, StrView pattern);
// Default personal spellfile paths under $XDG_CONFIG_HOME/mep/spell (falling
// back to ~/.config/mep/spell), mirroring mep's init.lua/parsers convention.
// Leaves both empty if neither env var is usable.
void spell_default_personal_paths(Str *good_out, Str *wrong_out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <string_view>
#include <vector>

#include "base/cxx_shim.h"

namespace spell {

class SpellChecker {
   public:
    SpellChecker() { spell_init(&d_); }
    ~SpellChecker() { spell_free(&d_); }
    SpellChecker(const SpellChecker &) = delete;
    SpellChecker &operator=(const SpellChecker &) = delete;
    bool LoadDictionary(const std::string &path) { return spell_load_dictionary(&d_, path.c_str()); }
    void SetPersonalFiles(const std::string &good_path, const std::string &wrong_path) {
        spell_set_personal_files(&d_, mepc::sv(good_path), mepc::sv(wrong_path));
    }
    bool ready() const { return spell_ready(&d_); }
    bool IsMisspelled(std::string_view word) const { return spell_is_misspelled(&d_, mepc::sv(word)); }
    std::vector<std::string> Suggest(std::string_view word, int max = 9) const {
        StrList l = STRLIST_INIT;
        spell_suggest(&d_, mepc::sv(word), max, &l);
        std::vector<std::string> out = mepc::to_std(l);
        strlist_free(&l);
        return out;
    }
    void AddGood(std::string_view word) { spell_add_good(&d_, mepc::sv(word)); }
    void AddWrong(std::string_view word) { spell_add_wrong(&d_, mepc::sv(word)); }
    void set_ignore_uppercase(bool v) { spell_set_ignore_uppercase(&d_, v); }

   private:
    SpellDict d_;
};

inline std::string ToLowerAscii(std::string_view s) {
    Str r = spell_to_lower_ascii(mepc::sv(s));
    return mepc::take_std(r);
}
inline int EditDistance(std::string_view a, std::string_view b, int max_dist) {
    return spell_edit_distance(mepc::sv(a), mepc::sv(b), max_dist);
}
inline std::string Soundex(std::string_view word) {
    Str r = spell_soundex(mepc::sv(word));
    return mepc::take_std(r);
}
inline std::string MatchCase(std::string_view suggestion, std::string_view pattern) {
    Str r = spell_match_case(mepc::sv(suggestion), mepc::sv(pattern));
    return mepc::take_std(r);
}
inline void DefaultPersonalPaths(std::string *good_out, std::string *wrong_out) {
    Str g = STR_INIT, w = STR_INIT;
    spell_default_personal_paths(&g, &w);
    if (good_out) *good_out = mepc::to_std(g);
    if (wrong_out) *wrong_out = mepc::to_std(w);
    str_free(&g);
    str_free(&w);
}

}  // namespace spell
#endif

#endif  // MEP_SPELL_H
