// Coverage for spell.h/.c: the dependency-free spell checker's edit-distance
// and Soundex helpers, case-insensitive spell_is_misspelled with its skip rules
// (digits, punctuation, acronyms) and personal good/wrong overrides, spell_suggest
// ranking + capitalization matching, and that spell_add_good/spell_add_wrong both
// take effect immediately and persist to the personal spellfiles. Builds a tiny
// in-memory wordlist written to a temp file rather than depending on the bundled asset.

#include "spell.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static Str temp_path(const char *name) {
    Str dir = STR_INIT;
    fs_temp_dir(&dir);
    Str p = path_join(str_view(&dir), sv_from_cstr(name));
    str_free(&dir);
    return p;
}

static Str write_temp(const char *name, const char *contents) {
    Str p = temp_path(name);
    fs_write_file(str_cstr(&p), sv_from_cstr(contents));
    return p;
}

static bool has(const StrList *v, const char *s) {
    for (size_t i = 0; i < v->len; ++i)
        if (sv_eq_cstr(str_view(&v->items[i]), s)) return true;
    return false;
}

// The Str-returning helpers compared against an expected value (and freed).
static bool str_is(Str s, const char *want) {
    const bool ok = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return ok;
}

static bool first_is(const StrList *v, const char *want) { return sv_eq_cstr(str_view(&v->items[0]), want); }

static void test_helpers(void) {
    CHECK(str_is(spell_to_lower_ascii(SV_LIT("TeH")), "teh"));
    CHECK(spell_edit_distance(SV_LIT("teh"), SV_LIT("the"), 2) == 1);  // adjacent transposition = 1 (Damerau/OSA)
    CHECK(spell_edit_distance(SV_LIT("recieve"), SV_LIT("receive"), 2) == 1);
    CHECK(spell_edit_distance(SV_LIT("kitten"), SV_LIT("sitting"), 3) == 3);  // 2 subs + 1 insert
    CHECK(spell_edit_distance(SV_LIT("the"), SV_LIT("the"), 2) == 0);
    CHECK(spell_edit_distance(SV_LIT("cat"), SV_LIT("elephant"), 2) == 3);  // pruned to max_dist+1
    // Soundex: classic reference values.
    CHECK(str_is(spell_soundex(SV_LIT("Robert")), "R163"));
    CHECK(str_is(spell_soundex(SV_LIT("Rupert")), "R163"));
    CHECK(str_is(spell_soundex(SV_LIT("Tymczak")), "T522"));
    CHECK(str_is(spell_soundex(SV_LIT("")), ""));
    // Case matching.
    CHECK(str_is(spell_match_case(SV_LIT("the"), SV_LIT("Teh")), "The"));
    CHECK(str_is(spell_match_case(SV_LIT("the"), SV_LIT("TEH")), "THE"));
    CHECK(str_is(spell_match_case(SV_LIT("the"), SV_LIT("teh")), "the"));
}

static void test_checking(void) {
    SpellDict sp;
    spell_init(&sp);
    CHECK(!spell_ready(&sp));
    CHECK(!spell_is_misspelled(&sp, SV_LIT("anything")));  // not ready -> nothing flagged

    Str dict = write_temp("mep_spell_dict.txt", "the\nquick\nbrown\nfox\nreceive\nunknown\ncolour\nParis\n");
    CHECK(spell_load_dictionary(&sp, str_cstr(&dict)));
    CHECK(spell_ready(&sp));

    CHECK(!spell_is_misspelled(&sp, SV_LIT("the")));
    CHECK(!spell_is_misspelled(&sp, SV_LIT("The")));  // case-insensitive
    CHECK(!spell_is_misspelled(&sp, SV_LIT("THE")));
    CHECK(spell_is_misspelled(&sp, SV_LIT("teh")));
    CHECK(spell_is_misspelled(&sp, SV_LIT("recieve")));
    CHECK(!spell_is_misspelled(&sp, SV_LIT("receive")));
    CHECK(!spell_is_misspelled(&sp, SV_LIT("paris")));  // dict entry "Paris" matches lowercased
    // Skip rules: digits, punctuation-only, acronyms.
    CHECK(!spell_is_misspelled(&sp, SV_LIT("h4x")));   // contains a digit
    CHECK(!spell_is_misspelled(&sp, SV_LIT("!!!")));   // no letters
    CHECK(!spell_is_misspelled(&sp, SV_LIT("NASA")));  // all-caps acronym ignored by default
    spell_set_ignore_uppercase(&sp, false);
    CHECK(spell_is_misspelled(&sp, SV_LIT("NASA")));  // ...unless disabled
    spell_set_ignore_uppercase(&sp, true);

    fs_remove(str_cstr(&dict));
    str_free(&dict);
    spell_free(&sp);
}

static void test_suggest(void) {
    SpellDict sp;
    spell_init(&sp);
    // Includes decoys that would win on a naive alphabetical/length tie-break:
    // "Te"/"tea"/"tee" for "teh", "Born"/"born" for "borwn". The common-word
    // frequency tier + same-length + case-compat ranking must still pick the
    // genuinely-likeliest word.
    Str dict = write_temp("mep_spell_dict2.txt",
                          "Te\ntea\ntee\nthe\nthen\nthee\nquick\nreceive\nreceiver\n"
                          "Born\nborn\nbrown\nphone\n");
    CHECK(spell_load_dictionary(&sp, str_cstr(&dict)));

    StrList s1 = STRLIST_INIT;
    spell_suggest(&sp, SV_LIT("teh"), 9, &s1);
    CHECK(s1.len != 0);
    CHECK(first_is(&s1, "the"));  // common-word tier beats "Te"/"tea"/"tee"

    StrList s2 = STRLIST_INIT;
    spell_suggest(&sp, SV_LIT("recieve"), 9, &s2);
    CHECK(s2.len != 0);
    CHECK(first_is(&s2, "receive"));

    StrList sb = STRLIST_INIT;
    spell_suggest(&sp, SV_LIT("borwn"), 9, &sb);
    CHECK(sb.len != 0);
    CHECK(first_is(&sb, "brown"));  // same-length + lowercase beats "Born"

    // Capitalization of the input carries to the suggestion.
    StrList s3 = STRLIST_INIT;
    spell_suggest(&sp, SV_LIT("Teh"), 9, &s3);
    CHECK(s3.len != 0);
    CHECK(first_is(&s3, "The"));

    // A correct word yields itself only via others, never itself.
    StrList s4 = STRLIST_INIT;
    spell_suggest(&sp, SV_LIT("the"), 9, &s4);
    CHECK(!has(&s4, "the"));

    fs_remove(str_cstr(&dict));
    strlist_free(&s1);
    strlist_free(&s2);
    strlist_free(&sb);
    strlist_free(&s3);
    strlist_free(&s4);
    str_free(&dict);
    spell_free(&sp);
}

static void test_personal_dictionary(void) {
    Str dir = temp_path("mep_spell_personal");
    fs_remove_all(str_cstr(&dir));
    Str good = path_join(str_view(&dir), SV_LIT("en.add"));
    Str wrong = path_join(str_view(&dir), SV_LIT("en.wrong"));

    Str dict = write_temp("mep_spell_dict3.txt", "the\ncolour\nfoobar\n");

    {
        SpellDict sp;
        spell_init(&sp);
        CHECK(spell_load_dictionary(&sp, str_cstr(&dict)));
        spell_set_personal_files(&sp, str_view(&good), str_view(&wrong));

        CHECK(spell_is_misspelled(&sp, SV_LIT("mepml")));  // unknown word
        spell_add_good(&sp, SV_LIT("mepml"));
        CHECK(!spell_is_misspelled(&sp, SV_LIT("mepml")));  // now accepted immediately
        CHECK(fs_exists(str_cstr(&good)));                  // ...and persisted

        CHECK(!spell_is_misspelled(&sp, SV_LIT("foobar")));  // in main dict
        spell_add_wrong(&sp, SV_LIT("foobar"));
        CHECK(spell_is_misspelled(&sp, SV_LIT("foobar")));  // user override wins
        CHECK(fs_exists(str_cstr(&wrong)));
        spell_free(&sp);
    }
    {
        // A fresh checker loading the same personal files sees the changes.
        SpellDict sp;
        spell_init(&sp);
        CHECK(spell_load_dictionary(&sp, str_cstr(&dict)));
        spell_set_personal_files(&sp, str_view(&good), str_view(&wrong));
        CHECK(!spell_is_misspelled(&sp, SV_LIT("mepml")));
        CHECK(spell_is_misspelled(&sp, SV_LIT("foobar")));
        spell_free(&sp);
    }

    fs_remove(str_cstr(&dict));
    fs_remove_all(str_cstr(&dir));
    str_free(&dict);
    str_free(&good);
    str_free(&wrong);
    str_free(&dir);
}

int main(void) {
    test_helpers();
    test_checking();
    test_suggest();
    test_personal_dictionary();
    printf("spell_test: all checks passed\n");
    return 0;
}
