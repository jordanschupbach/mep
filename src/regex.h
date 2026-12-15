#ifndef MEP_REGEX_H
#define MEP_REGEX_H



#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace mep_regex {

struct Match {
    int start = -1;
    int end = -1;
    std::vector<std::pair<int, int>> groups;
    bool ok() const { return start >= 0; }
};

class Regex {
public:
    explicit Regex(const std::string &pattern, bool ignore_case = false) {
        regex_init(&re_, mepc::sv(pattern), ignore_case);
        error_ = mepc::to_std(re_.error);
    }
    ~Regex() { regex_free(&re_); }
    Regex(Regex &&o) noexcept : re_(o.re_), error_(std::move(o.error_)) { o.re_ = MepRegex{}; }
    Regex &operator=(Regex &&o) noexcept {
        if (this != &o) {
            regex_free(&re_);
            re_ = o.re_;
            o.re_ = MepRegex{};
            error_ = std::move(o.error_);
        }
        return *this;
    }
    Regex(const Regex &) = delete;
    Regex &operator=(const Regex &) = delete;

    bool ok() const { return re_.ok; }
    const std::string &error() const { return error_; }
    Match Search(std::string_view text, int from = 0) const {
        RegexMatch m;
        regex_search(&re_, mepc::sv(text), from, &m);
        return Take(m);
    }
    bool FullMatch(const std::string &text) const { return regex_full_match(&re_, mepc::sv(text)); }
    bool PartialMatch(const std::string &text) const { return Search(text).ok(); }
    Match SearchBounded(const std::string &text, size_t max_steps, bool *exhausted = nullptr) const {
        RegexMatch m;
        regex_search_bounded(&re_, mepc::sv(text), max_steps, exhausted, &m);
        return Take(m);
    }
    std::string ReplaceFirst(const std::string &text, const std::string &repl) const {
        Str s = regex_replace_first(&re_, mepc::sv(text), mepc::sv(repl));
        return mepc::take_std(s);
    }
    std::string ReplaceAll(const std::string &text, const std::string &repl) const {
        Str s = regex_replace_all(&re_, mepc::sv(text), mepc::sv(repl));
        return mepc::take_std(s);
    }
    static std::string ExpandReplacement(const std::string &text, const Match &m, const std::string &repl) {
        std::vector<int> flat;
        flat.reserve(m.groups.size() * 2);
        for (const auto &g : m.groups) {
            flat.push_back(g.first);
            flat.push_back(g.second);
        }
        const RegexMatch c = {m.start, m.end, flat.data(), m.groups.size()};
        Str out = STR_INIT;
        regex_expand_replacement(&out, mepc::sv(text), &c, mepc::sv(repl));
        return mepc::take_std(out);
    }

private:
    static Match Take(RegexMatch &c) {
        Match m;
        m.start = c.start;
        m.end = c.end;
        m.groups.reserve(c.ngroups);
        for (size_t i = 0; i < c.ngroups; i++) m.groups.emplace_back(c.groups[2 * i], c.groups[2 * i + 1]);
        regex_match_free(&c);
        return m;
    }
    MepRegex re_{};
    std::string error_;
};

}  // namespace mep_regex
#endif

#endif  // MEP_REGEX_H
