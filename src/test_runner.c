#include "test_runner.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "json.h"

static StrView trim(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && isspace((unsigned char)s.ptr[b])) b++;
    while (e > b && isspace((unsigned char)s.ptr[e - 1])) e--;
    return sv_make(s.ptr + b, e - b);
}

static bool starts_with_at(StrView s, size_t pos, const char *prefix) {
    const size_t n = strlen(prefix);
    return pos <= s.len && s.len - pos >= n && memcmp(s.ptr + pos, prefix, n) == 0;
}

// Reads a run of digits at *pos, advancing past it. False if there are none.
static bool read_digits(StrView s, size_t *pos) {
    const size_t start = *pos;
    while (*pos < s.len && isdigit((unsigned char)s.ptr[*pos])) (*pos)++;
    return *pos > start;
}

static const char *status_from_detail(StrView detail) {
    if (sv_eq_cstr(detail, "Passed")) return "passed";
    if (sv_find(detail, SV_LIT("Not Run"), 0) != SV_NPOS) return "notrun";
    if (sv_find(detail, SV_LIT("Skipped"), 0) != SV_NPOS) return "skipped";
    if (sv_find(detail, SV_LIT("Timeout"), 0) != SV_NPOS) return "timeout";
    return "failed";
}

// "    Start 3: name" -> name.
static bool parse_start(StrView line, StrView *name) {
    size_t pos = 0;
    while (pos < line.len && line.ptr[pos] == ' ') pos++;
    if (!starts_with_at(line, pos, "Start ")) return false;
    pos += 6;
    while (pos < line.len && line.ptr[pos] == ' ') pos++;
    if (!read_digits(line, &pos) || !starts_with_at(line, pos, ": ")) return false;
    *name = sv_tail(line, pos + 2);
    return name->len > 0;
}

// "3/9 Test #3: name ..........***Failed    0.20 sec". The dot leader always
// follows the name after one space (ctest pads with " ." even when a long
// name leaves room for only one dot), the status text runs up to the time,
// and the time is the last field before " sec".
static bool parse_result(StrView line, CtestOutcome *out) {
    size_t pos = 0;
    while (pos < line.len && line.ptr[pos] == ' ') pos++;
    // "N/M " is present in a plain run but absent when ctest re-prints
    // results without a total; tolerate both.
    const size_t save = pos;
    if (read_digits(line, &pos) && pos < line.len && line.ptr[pos] == '/' && (pos++, read_digits(line, &pos)) &&
        pos < line.len && line.ptr[pos] == ' ') {
        while (pos < line.len && line.ptr[pos] == ' ') pos++;
    } else {
        pos = save;
    }
    if (!starts_with_at(line, pos, "Test")) return false;
    pos += 4;
    while (pos < line.len && line.ptr[pos] == ' ') pos++;
    if (pos >= line.len || line.ptr[pos] != '#') return false;
    pos++;
    if (!read_digits(line, &pos) || !starts_with_at(line, pos, ": ")) return false;
    pos += 2;
    const size_t leader = sv_find(line, SV_LIT(" ."), pos);
    if (leader == SV_NPOS) return false;
    const StrView name = sv_make(line.ptr + pos, leader - pos);
    size_t after = leader + 1;
    while (after < line.len && line.ptr[after] == '.') after++;
    StrView rest = trim(sv_tail(line, after));
    if (rest.len < 4 || memcmp(rest.ptr + rest.len - 4, " sec", 4) != 0) return false;
    rest = trim(sv_make(rest.ptr, rest.len - 4));
    size_t sp = SV_NPOS;
    for (size_t i = rest.len; i-- > 0;)
        if (rest.ptr[i] == ' ') {
            sp = i;
            break;
        }
    const StrView secs = sp == SV_NPOS ? rest : sv_tail(rest, sp + 1);
    StrView detail = sp == SV_NPOS ? SV_LIT("") : trim(sv_make(rest.ptr, sp));
    // ctest marks every non-pass with "***" ("***Failed", "Subprocess
    // aborted***Exception:"); a leading one carries no information.
    if (starts_with_at(detail, 0, "***")) detail = sv_tail(detail, 3);
    Str secs_text = str_from(secs);
    char *end = NULL;
    const double seconds = strtod(str_cstr(&secs_text), &end);
    const bool parsed = end != str_cstr(&secs_text);
    str_free(&secs_text);
    if (secs.len == 0 || !parsed || name.len == 0 || detail.len == 0) return false;
    str_set(&out->name, name);
    str_set(&out->detail, detail);
    str_set(&out->status, sv_from_cstr(status_from_detail(detail)));
    out->seconds = seconds;
    return true;
}

// The lines that end a run's per-test section: the "N% tests passed"
// summary and everything after it.
static bool is_summary(StrView line) { return sv_find(line, SV_LIT("% tests passed"), 0) != SV_NPOS; }

static void outcome_clear(CtestOutcome *o) {
    str_clear(&o->name);
    str_clear(&o->status);
    str_clear(&o->detail);
    o->seconds = 0.0;
    for (size_t i = 0; i < o->output.len; i++) str_free(&o->output.items[i]);
    o->output.len = 0;
}

void ctest_outcome_free(CtestOutcome *o) {
    str_free(&o->name);
    str_free(&o->status);
    str_free(&o->detail);
    strlist_free(&o->output);
}

void ctest_outcomes_free(CtestOutcomes *o) {
    for (size_t i = 0; i < o->len; i++) ctest_outcome_free(&o->items[i]);
    array_free(o);
}

void ctest_entries_free(CtestEntries *e) {
    for (size_t i = 0; i < e->len; i++) {
        str_free(&e->items[i].name);
        strlist_free(&e->items[i].command);
        str_free(&e->items[i].working_dir);
        strlist_free(&e->items[i].labels);
    }
    array_free(e);
}

static StrView json_str(const JsonValue *v) { return v && v->type == JSON_STRING ? str_view(&v->string) : SV_LIT(""); }
static const JsonValue *member(const JsonValue *v, const char *k) {
    return v && v->type == JSON_OBJECT ? json_object_get(v, sv_from_cstr(k)) : NULL;
}
static size_t array_len(const JsonValue *v) { return v && v->type == JSON_ARRAY ? v->len : 0; }

bool ctest_parse_list(StrView json, CtestEntries *out) {
    ctest_entries_free(out);
    JsonValue doc;
    json_init(&doc);
    if (!json_parse(json, &doc) || doc.type != JSON_OBJECT || !sv_eq_cstr(json_str(member(&doc, "kind")), "ctestInfo")) {
        json_free(&doc);
        return false;
    }
    const JsonValue *tests = member(&doc, "tests");
    for (size_t i = 0; i < array_len(tests); i++) {
        const JsonValue *t = &tests->items[i];
        const StrView name = json_str(member(t, "name"));
        if (name.len == 0) continue;
        CtestEntry test;
        memset(&test, 0, sizeof test);
        test.name = str_from(name);
        const JsonValue *command = member(t, "command");
        for (size_t k = 0; k < array_len(command); k++) strlist_push(&test.command, json_str(&command->items[k]));
        const JsonValue *props = member(t, "properties");
        for (size_t k = 0; k < array_len(props); k++) {
            const JsonValue *prop = &props->items[k];
            const StrView pname = json_str(member(prop, "name"));
            if (sv_eq_cstr(pname, "WORKING_DIRECTORY")) {
                str_set(&test.working_dir, json_str(member(prop, "value")));
            } else if (sv_eq_cstr(pname, "LABELS")) {
                const JsonValue *labels = member(prop, "value");
                for (size_t l = 0; l < array_len(labels); l++) strlist_push(&test.labels, json_str(&labels->items[l]));
            }
        }
        array_push(out, test);
    }
    json_free(&doc);
    return true;
}

CtestLineKind ctest_parse_line(StrView line, CtestOutcome *out) {
    outcome_clear(out);
    StrView name;
    if (parse_start(line, &name)) {
        str_set(&out->name, name);
        return CTEST_LINE_START;
    }
    if (parse_result(line, out)) return CTEST_LINE_RESULT;
    outcome_clear(out);
    return CTEST_LINE_OTHER;
}

static void trim_tail(StrList *o) {
    while (o->len && trim(str_view(&o->items[o->len - 1])).len == 0) str_free(&o->items[--o->len]);
}

void ctest_parse_output(const StrView *lines, size_t n, CtestOutcomes *out) {
    // Output can land on either side of a test's Result line: its own
    // stdout/stderr (--output-on-failure) comes after, but ctest's reason
    // for a "Not Run" ("Could not find executable ...") comes between its
    // Start and Result lines. So lines after a Start are held until that
    // test's Result claims them; lines after a Result belong to it.
    StrList pending = STRLIST_INIT;
    bool after_result = false;
    CtestOutcome parsed;
    memset(&parsed, 0, sizeof parsed);
    for (size_t i = 0; i < n; i++) {
        const StrView line = lines[i];
        if (is_summary(line)) break;
        const CtestLineKind kind = ctest_parse_line(line, &parsed);
        if (kind == CTEST_LINE_RESULT) {
            if (after_result) trim_tail(&out->items[out->len - 1].output);
            trim_tail(&pending);
            strlist_free(&parsed.output);
            parsed.output = pending;
            pending = (StrList)STRLIST_INIT;
            array_push(out, parsed);
            memset(&parsed, 0, sizeof parsed);
            after_result = true;
        } else if (kind == CTEST_LINE_START) {
            if (after_result) trim_tail(&out->items[out->len - 1].output);
            strlist_free(&pending);
            after_result = false;
        } else if (after_result) {
            strlist_push(&out->items[out->len - 1].output, line);
        } else if (pending.len || trim(line).len) {
            strlist_push(&pending, line);
        }
    }
    if (after_result) trim_tail(&out->items[out->len - 1].output);
    strlist_free(&pending);
    ctest_outcome_free(&parsed);
}

void ctest_exact_name_regex(StrView name, Str *out) {
    str_set(out, SV_LIT("^"));
    for (size_t i = 0; i < name.len; i++) {
        const char c = name.ptr[i];
        if (c && strchr("\\^$.|?*+()[]{}", c)) str_push(out, '\\');
        str_push(out, c);
    }
    str_push(out, '$');
}

TestProtoKind test_protocol_parse_line(StrView line, CtestOutcome *result, Str *runner) {
    outcome_clear(result);
    str_clear(runner);
    static const char kMark[] = "@@mep-test ";
    const size_t found = sv_find(line, sv_from_cstr(kMark), 0);
    if (found == SV_NPOS) return TEST_PROTO_OTHER;
    StrView rest = sv_tail(line, found + sizeof kMark - 1);
    while (rest.len && (rest.ptr[rest.len - 1] == '\r' || rest.ptr[rest.len - 1] == '\n')) rest.len--;
    const size_t sp = sv_find_char(rest, ' ', 0);
    if (sp == SV_NPOS) return TEST_PROTO_OTHER;
    const StrView word = sv_make(rest.ptr, sp);
    const StrView arg = sv_tail(rest, sp + 1);
    if (arg.len == 0) return TEST_PROTO_OTHER;
    if (sv_eq_cstr(word, "runner")) {
        str_set(runner, trim(arg));
        return TEST_PROTO_RUNNER;
    }
    if (sv_eq_cstr(word, "case") || sv_eq_cstr(word, "start")) {
        str_set(&result->name, arg);
        return sv_eq_cstr(word, "case") ? TEST_PROTO_CASE : TEST_PROTO_START;
    }
    if (!sv_eq_cstr(word, "result")) return TEST_PROTO_OTHER;
    // STATUS SECONDS NAME
    const size_t a = sv_find_char(arg, ' ', 0);
    const size_t b = a == SV_NPOS ? a : sv_find_char(arg, ' ', a + 1);
    if (b == SV_NPOS || b + 1 >= arg.len) return TEST_PROTO_OTHER;
    StrView status = sv_make(arg.ptr, a);
    Str secs = str_from(sv_make(arg.ptr + a + 1, b - a - 1));
    char *end = NULL;
    const double seconds = strtod(str_cstr(&secs), &end);
    const bool whole = secs.len && end == str_cstr(&secs) + secs.len;
    str_free(&secs);
    if (!whole) return TEST_PROTO_OTHER;
    if (!sv_eq_cstr(status, "passed") && !sv_eq_cstr(status, "skipped") && !sv_eq_cstr(status, "timeout")) status = SV_LIT("failed");
    str_set(&result->name, sv_tail(arg, b + 1));
    str_set(&result->status, status);
    str_set(&result->detail, status);
    result->detail.ptr[0] = (char)toupper((unsigned char)result->detail.ptr[0]);
    result->seconds = seconds;
    return TEST_PROTO_RESULT;
}

void test_protocol_cases(const StrView *lines, size_t n, StrList *out) {
    StrMap seen;
    strmap_init(&seen, 1);
    CtestOutcome o;
    memset(&o, 0, sizeof o);
    Str runner = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        if (test_protocol_parse_line(lines[i], &o, &runner) != TEST_PROTO_CASE) continue;
        bool added = false;
        strmap_put(&seen, str_view(&o.name), &added);
        if (added) strlist_push(out, str_view(&o.name));
    }
    ctest_outcome_free(&o);
    str_free(&runner);
    strmap_free(&seen);
}

void test_protocol_output(const StrView *lines, size_t n, CtestOutcomes *out) {
    size_t since = 0;  // first line since the last marker
    CtestOutcome o;
    memset(&o, 0, sizeof o);
    Str runner = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        const TestProtoKind kind = test_protocol_parse_line(lines[i], &o, &runner);
        if (kind == TEST_PROTO_OTHER) continue;
        if (kind == TEST_PROTO_RESULT) {
            size_t b = since, e = i;
            while (b < e && trim(lines[b]).len == 0) b++;
            while (e > b && trim(lines[e - 1]).len == 0) e--;
            for (size_t k = b; k < e; k++) strlist_push(&o.output, lines[k]);
            array_push(out, o);
            memset(&o, 0, sizeof o);
        }
        since = i + 1;
    }
    ctest_outcome_free(&o);
    str_free(&runner);
}

void ctest_build_target(const CtestEntry *test, Str *out) {
    if (test->command.len == 0 || test->command.items[0].len == 0) {
        str_set(out, str_view(&test->name));
        return;
    }
    const StrView exe = str_view(&test->command.items[0]);
    size_t slash = SV_NPOS;
    for (size_t i = exe.len; i-- > 0;)
        if (exe.ptr[i] == '/' || exe.ptr[i] == '\\') {
            slash = i;
            break;
        }
    StrView base = slash == SV_NPOS ? exe : sv_tail(exe, slash + 1);
    if (base.len > 4 && memcmp(base.ptr + base.len - 4, ".exe", 4) == 0) base.len -= 4;
    str_set(out, base.len ? base : str_view(&test->name));
}
