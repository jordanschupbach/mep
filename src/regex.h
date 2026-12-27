#ifndef MEP_REGEX_H
#define MEP_REGEX_H



#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

typedef struct RegexNode RegexNode;

/**
 * @brief A compiled pattern. Check `ok` before searching -- searching a
 * failed compile just reports "no match", but `error` has a human-readable
 * reason worth surfacing to whatever UI is showing the pattern (e.g. :s's
 * own status line).
 */
typedef struct MepRegex {
    RegexNode *root;
    int group_count;
    bool ignore_case;
    bool byte_mode;
    bool ok;
    Str error;
    // Prefilters read off the AST at compile time (plans/PERFORMANCE_PLAN.md
    // E7): ASCII literals (already case-folded when ignore_case) that let a
    // search skip the backtracker where it cannot match. `required`: every
    // match contains it, so a subject without it fails in one find.
    // `prefix`: every match starts with it, so only its occurrences are
    // tried as start positions. `literal_only`: the pattern *is* prefix (no
    // groups, nothing else), so a find is the whole search.
    Str required;
    Str prefix;
    bool literal_only;
    // has_first: a match cannot be empty, and starts with a byte whose
    // `first` entry is set, so other start positions are skipped untried.
    bool has_first;
    bool first[256];
} MepRegex;

/**
 * @brief A match: byte offsets [start, end) into the subject (-1 when none),
 * and `ngroups` (start, end) pairs in `groups` -- pair 0 the whole match,
 * -1/-1 for a group that did not participate (e.g. the untaken side of an
 * alternation). Free with regex_match_free.
 */
typedef struct RegexMatch {
    int start;
    int end;
    int *groups;
    size_t ngroups;
} RegexMatch;

/** @brief Compiles `pattern` (case-insensitively for ASCII when `ignore_case`). Free with regex_free. */
void regex_init(MepRegex *re, StrView pattern, bool ignore_case);
/** @brief Compiles a case-sensitive pattern over individual bytes. Dot excludes CR and LF. */
void regex_init_bytes(MepRegex *re, StrView pattern);
void regex_free(MepRegex *re);
void regex_match_free(RegexMatch *m);
/** @brief The first match starting at or after byte offset `from`; false (and an empty `*out`) if none. */
bool regex_search(const MepRegex *re, StrView text, int from, RegexMatch *out);
/**
 * @brief regex_search from offset 0 with a cap on backtracking work, for a caller matching untrusted
 * patterns against arbitrary text off the main thread (the builtin ripgrep, project_search.cpp) that
 * cannot afford a pathological pattern -- `(a+)+b` against a long run of a's -- spinning for minutes.
 * Past `max_steps` node visits it gives up and reports no match, setting *exhausted.
 */
bool regex_search_bounded(const MepRegex *re, StrView text, size_t max_steps, bool *exhausted, RegexMatch *out);
/**
 * @brief Whole-string match: the search's result must span all of `text` -- not the same as wrapping the
 * pattern in ^...$, since ^/$ inside the pattern already anchor to the subject's own start/end.
 */
bool regex_full_match(const MepRegex *re, StrView text);
/**
 * @brief Appends `repl` with \1-\9 / \0 / & expanded against `m` (a match over `text`). `repl` may
 * reference capture groups as \1-\9 (Perl-style) or Vim's own \0/& for the whole match -- both
 * accepted, since mep's own :s command has historically been documented against Vim's \0 convention.
 */
void regex_expand_replacement(Str *out, StrView text, const RegexMatch *m, StrView repl);
/** @brief `text` with its first match replaced (expanded as above); unchanged if none. */
Str regex_replace_first(const MepRegex *re, StrView text, StrView repl);
/** @brief `text` with every match replaced; an empty match copies one codepoint forward to make progress. */
Str regex_replace_all(const MepRegex *re, StrView text, StrView repl);

#endif  // MEP_REGEX_H
