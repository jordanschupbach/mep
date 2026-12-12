#ifndef MEP_TEST_RUNNER_H
#define MEP_TEST_RUNNER_H

// The parsing side of the Tests sidebar (kBuiltinActivityBar's
// mep.activity_test_panel, main.cpp): what tests a CMake build directory
// registers and what happened when ctest ran them, plus the one line
// protocol every other test provider's driver speaks (assets/test_drivers).
//
//   ctest_parse_list   -- `ctest --show-only=json-v1` -> one CtestTest per test.
//   ctest_parse_line   -- one line of a live `ctest` run -> "test N started" /
//                       "test N finished with status S", for updating the
//                         sidebar's per-test marks while the run is going.
//   ctest_parse_output -- the whole run's lines -> every test's result, with
//                         the lines ctest printed under it (its own output,
//                         under --output-on-failure) attached.
//
// Pure string functions with no editor, buffer or Lua dependency (same ethos
// as indent.h), so they're unit-tested on their own in test_runner_test.cpp
// against verbatim ctest and driver output.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CtestEntry {
    Str name;
    // The test's argv. ctest leaves it out entirely when the executable
    // doesn't exist yet (an EXCLUDE_FROM_ALL target nobody has built), so
    // this is empty for those.
    StrList command;
    Str working_dir;  // WORKING_DIRECTORY property, "" if unset
    StrList labels;
} CtestEntry;

typedef struct CtestEntries {
    CtestEntry *items;
    size_t len, cap;
} CtestEntries;

void ctest_entries_free(CtestEntries *e);

// Parses `ctest --show-only=json-v1` output. Returns false (and leaves *out
// empty) when `json` isn't a ctestInfo document -- e.g. ctest printed an error
// instead because the directory isn't a configured build tree.
bool ctest_parse_list(StrView json, CtestEntries *out);

// "passed", "failed", "notrun" (ctest's own "Not Run": typically a missing
// executable), "skipped" or "timeout".
typedef struct CtestOutcome {
    Str name;
    Str status;
    Str detail;  // ctest's status text verbatim, e.g. "Subprocess aborted***Exception:"
    double seconds;
    StrList output;  // lines ctest printed under this test's result line
} CtestOutcome;

typedef struct CtestOutcomes {
    CtestOutcome *items;
    size_t len, cap;
} CtestOutcomes;

void ctest_outcome_free(CtestOutcome *o);
void ctest_outcomes_free(CtestOutcomes *o);

typedef enum CtestLineKind { CTEST_LINE_OTHER, CTEST_LINE_START, CTEST_LINE_RESULT } CtestLineKind;

// Classifies one line of ctest's console output: "    Start 3: foo" is a
// Start, "3/9 Test #3: foo ......   Passed    0.01 sec" is a Result.
// `*out` is replaced: its name is set for a Start or Result, the rest only
// for a Result; all empty for Other.
CtestLineKind ctest_parse_line(StrView line, CtestOutcome *out);
// Every Result line in a run, in order, each with the lines that followed it
// up to the next Start/Result line or ctest's closing summary.
void ctest_parse_output(const StrView *lines, size_t n, CtestOutcomes *out);
// An anchored ctest -R regex matching exactly `name` (regex metacharacters
// escaped), so running "foo" doesn't also run "foo-bar".
void ctest_exact_name_regex(StrView name, Str *out);
// The CMake target to build before running `test`: the basename of its
// executable when ctest knows it, else the test's own name (what an unbuilt
// target's test is conventionally called -- ctest can't say otherwise, see
// CtestEntry.command).
void ctest_build_target(const CtestEntry *test, Str *out);

// --- mep's test driver protocol --------------------------------------------
//
// The pytest/unittest, testthat, Jest, Vitest and node:test drivers in
// assets/test_drivers all report through these lines, so one parser serves
// every provider but ctest:
//
//   @@mep-test runner NAME                  which runner the driver picked
//   @@mep-test case NAME                    a test exists (listing)
//   @@mep-test start NAME                   it began
//   @@mep-test result STATUS SECONDS NAME   it ended: passed/failed/skipped
//
// A marker may follow other text on its line (a runner's unterminated
// progress dots); that text is ignored. NAME runs to the end of the line
// and may contain spaces.

typedef enum TestProtoKind { TEST_PROTO_OTHER, TEST_PROTO_RUNNER, TEST_PROTO_CASE, TEST_PROTO_START, TEST_PROTO_RESULT } TestProtoKind;

// `*result` (replaced) gets the name for Case/Start/Result, status and
// seconds only for Result, and the status as a word ("Failed") in its
// detail, for the sidebar; `*runner` (replaced) the runner for Runner.
TestProtoKind test_protocol_parse_line(StrView line, CtestOutcome *result, Str *runner);
// Every Case name in a listing, in order, each once.
void test_protocol_cases(const StrView *lines, size_t n, StrList *out);
// Every Result in a run, in order. A result's output is the lines between
// the marker before it (of any test) and itself: drivers print what a test
// produced right before its result line, which keeps that right even when a
// runner works on several files at once and their start lines interleave.
void test_protocol_output(const StrView *lines, size_t n, CtestOutcomes *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace meptest {

struct CtestTest {
    std::string name;
    std::vector<std::string> command;
    std::string working_dir;
    std::vector<std::string> labels;
};

struct CtestResult {
    std::string name;
    std::string status;
    std::string detail;
    double seconds = 0.0;
    std::vector<std::string> output;
};

struct CtestLine {
    enum class Kind { Other, Start, Result };
    Kind kind = Kind::Other;
    CtestResult result;
};

struct ProtocolLine {
    enum class Kind { Other, Runner, Case, Start, Result };
    Kind kind = Kind::Other;
    CtestResult result;
    std::string runner;
};

namespace shim_detail {
inline CtestResult FromC(const CtestOutcome &o) {
    return CtestResult{mepc::to_std(o.name), mepc::to_std(o.status), mepc::to_std(o.detail), o.seconds, mepc::to_std(o.output)};
}
inline std::vector<CtestResult> Take(CtestOutcomes &o) {
    std::vector<CtestResult> out;
    for (size_t i = 0; i < o.len; i++) out.push_back(FromC(o.items[i]));
    ctest_outcomes_free(&o);
    return out;
}
}  // namespace shim_detail

inline bool ParseCtestList(const std::string &json, std::vector<CtestTest> *out) {
    CtestEntries e = {nullptr, 0, 0};
    const bool ok = ctest_parse_list(mepc::sv(json), &e);
    out->clear();
    for (size_t i = 0; i < e.len; i++)
        out->push_back(CtestTest{mepc::to_std(e.items[i].name), mepc::to_std(e.items[i].command),
                                 mepc::to_std(e.items[i].working_dir), mepc::to_std(e.items[i].labels)});
    ctest_entries_free(&e);
    return ok;
}

inline CtestLine ParseCtestLine(const std::string &line) {
    CtestOutcome o = {STR_INIT, STR_INIT, STR_INIT, 0.0, STRLIST_INIT};
    const CtestLineKind k = ctest_parse_line(mepc::sv(line), &o);
    CtestLine out;
    out.kind = k == CTEST_LINE_START ? CtestLine::Kind::Start : k == CTEST_LINE_RESULT ? CtestLine::Kind::Result : CtestLine::Kind::Other;
    out.result = shim_detail::FromC(o);
    ctest_outcome_free(&o);
    return out;
}

inline std::vector<CtestResult> ParseCtestOutput(const std::vector<std::string> &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    CtestOutcomes o = {nullptr, 0, 0};
    ctest_parse_output(v.data(), v.size(), &o);
    return shim_detail::Take(o);
}

inline std::string CtestExactNameRegex(const std::string &name) {
    Str s = STR_INIT;
    ctest_exact_name_regex(mepc::sv(name), &s);
    return mepc::take_std(s);
}

inline std::string CtestBuildTarget(const CtestTest &test) {
    CtestEntry e;
    e.name = str_from(mepc::sv(test.name));
    e.command = mepc::to_strlist(test.command);
    e.working_dir = Str STR_INIT;
    e.labels = StrList STRLIST_INIT;
    Str s = STR_INIT;
    ctest_build_target(&e, &s);
    str_free(&e.name);
    strlist_free(&e.command);
    return mepc::take_std(s);
}

inline ProtocolLine ParseProtocolLine(const std::string &line) {
    CtestOutcome o = {STR_INIT, STR_INIT, STR_INIT, 0.0, STRLIST_INIT};
    Str runner = STR_INIT;
    const TestProtoKind k = test_protocol_parse_line(mepc::sv(line), &o, &runner);
    ProtocolLine out;
    out.kind = k == TEST_PROTO_RUNNER   ? ProtocolLine::Kind::Runner
               : k == TEST_PROTO_CASE   ? ProtocolLine::Kind::Case
               : k == TEST_PROTO_START  ? ProtocolLine::Kind::Start
               : k == TEST_PROTO_RESULT ? ProtocolLine::Kind::Result
                                        : ProtocolLine::Kind::Other;
    out.result = shim_detail::FromC(o);
    out.runner = mepc::take_std(runner);
    ctest_outcome_free(&o);
    return out;
}

inline std::vector<std::string> ParseProtocolCases(const std::vector<std::string> &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList l = STRLIST_INIT;
    test_protocol_cases(v.data(), v.size(), &l);
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}

inline std::vector<CtestResult> ParseProtocolOutput(const std::vector<std::string> &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    CtestOutcomes o = {nullptr, 0, 0};
    test_protocol_output(v.data(), v.size(), &o);
    return shim_detail::Take(o);
}

}  // namespace meptest
#endif

#endif  // MEP_TEST_RUNNER_H
