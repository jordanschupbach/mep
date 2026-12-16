#ifndef MEP_TEST_RUNNER_H
#define MEP_TEST_RUNNER_H

// The parsing side of the Tests sidebar (kBuiltinActivityBar's
// mep.activity_test_panel, builtin_lua.c): what tests a CMake build directory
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
// as indent.h), so they're unit-tested on their own in test_runner_test.c
// against verbatim ctest and driver output.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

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

#endif  // MEP_TEST_RUNNER_H
