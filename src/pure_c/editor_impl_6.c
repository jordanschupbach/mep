// Pure-C core, slice E6a: src/editor.cpp lines 9758-10964 -- the `:`
// command line (ex addresses/ranges, :s :g :v :m :t, the ExecuteCommandLine
// dispatcher, :normal) and the Lua-facing API (lines, TODO scan, DAP
// breakpoints, termsend, path <-> buffer lookups).
// Translated from the former C++; see
// plans/pure_c_translation_brief.md. Order of the dispatcher's branches and
// every message are kept exactly.
//
// Not translated: the __EMSCRIPTEN__ branch of `:source` (the pure-C build
// is native-only; the wasm bridge's mep_js_* imports have no C declaration
// here).

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include "agent_rpc.h"
#include "base/fs.h"
#include "editor_buffer_core.h"
#include "editor_decoration.h"
#include "editor_syntax.h"
#include "formula.h"
#include "gfx/platform.h"
#include "lua_env.h"
#include "pres_doc.h"
#include "regex.h"
#include "sheet_view.h"

// ---------------------------------------------------------------------------
// Small local helpers
// ---------------------------------------------------------------------------

static void set_status_cstr(EditorState *e, const char *c) { str_set(&e->status_message_, sv_from_cstr(c)); }
// Takes ownership of `s` as the new status message.
static void set_status_take(EditorState *e, Str s) {
    str_free(&e->status_message_);
    e->status_message_ = s;
}

static int line_count(const BufferCore *b) { return (int)b->lines.len; }

static int max_int(int a, int b) { return a > b ? a : b; }
static int min_int(int a, int b) { return a < b ? a : b; }

static bool is_digit_c(char c) { return isdigit((unsigned char)c) != 0; }
static bool is_alnum_c(char c) { return isalnum((unsigned char)c) != 0; }

static char last_char(StrView v) { return v.len ? v.ptr[v.len - 1] : '\0'; }

// std::stoi over a run of ASCII digits. stoi throws std::out_of_range
// ("stoi") past INT_MAX; the C++ frame loop's catch-all turned that into
// "Internal error (recovered): stoi" (main.cpp) after unwinding the whole
// command. Here: false, and the caller unwinds (see s_cmd_aborted).
static bool stoi_digits(StrView digits, int *out) {
    long long v = 0;
    for (size_t i = 0; i < digits.len; i++) {
        v = v * 10 + (digits.ptr[i] - '0');
        if (v > INT_MAX) return false;
    }
    *out = (int)v;
    return true;
}

// Set when a std::stoi in the ex parser would have thrown: the C++
// exception unwound ExecuteCommandLine (and an enclosing :g) to the frame
// loop's catch-all, which reported it. The C code reports it at the throw
// site and every caller returns as soon as it sees the flag.
static bool s_cmd_aborted = false;

static void report_stoi_overflow(EditorState *e) {
    s_cmd_aborted = true;
    ed_notify(e, SV_LIT("Internal error (recovered): stoi"), EDITOR_NOTIFY_ERROR);
}

// --- Command line ------------------------------------------------------

// Parses a single ex-command address at `pos`: `.` (current line), `$`
// (last line), a bare line number (1-indexed, converted to 0-indexed here),
// or `'{a-z}` (a mark's line) -- optionally followed by a `+N`/`-N` offset
// (bare `+`/`-` meaning 1, same as Vim). Returns false, leaving `pos`
// untouched, if nothing address-shaped starts at `pos` (including an
// unknown mark).
bool ed_parse_ex_address(EditorState *e, StrView cmd, size_t *pos_io, int *row) {
    size_t pos = *pos_io;
    size_t n = cmd.len;
    if (pos >= n) return false;
    int base;
    if (cmd.ptr[pos] == '.') {
        base = ed_cur_pane(e)->cursor.row;
        pos++;
    } else if (cmd.ptr[pos] == '$') {
        base = line_count(ed_buf(e)) - 1;
        pos++;
    } else if (cmd.ptr[pos] == '\'' && pos + 1 < n && cmd.ptr[pos + 1] >= 'a' && cmd.ptr[pos + 1] <= 'z') {
        CursorPos mark;
        if (!editor_buffer_mark_get(ed_buf(e), cmd.ptr[pos + 1], &mark)) return false;
        base = mark.row;
        pos += 2;
    } else if (is_digit_c(cmd.ptr[pos])) {
        size_t start = pos;
        while (pos < n && is_digit_c(cmd.ptr[pos])) pos++;
        int v;
        if (!stoi_digits(sv_sub(cmd, start, pos - start), &v)) {
            *pos_io = pos;
            report_stoi_overflow(e);
            return false;
        }
        base = v - 1;
    } else {
        return false;
    }
    while (pos < n && (cmd.ptr[pos] == '+' || cmd.ptr[pos] == '-')) {
        int sign = (cmd.ptr[pos] == '+') ? 1 : -1;
        pos++;
        size_t start = pos;
        while (pos < n && is_digit_c(cmd.ptr[pos])) pos++;
        int delta = 1;
        if (pos > start && !stoi_digits(sv_sub(cmd, start, pos - start), &delta)) {
            *pos_io = pos;
            report_stoi_overflow(e);
            return false;
        }
        base += sign * delta;
    }
    *pos_io = pos;
    *row = base;
    return true;
}

// Parses an optional range prefix (`%`, `addr`, or `addr,addr`) at `pos`.
// Returns false, leaving `pos` untouched, when there's no range at all --
// callers should fall back to their own default range in that case, not
// treat it as an error.
bool ed_parse_ex_range(EditorState *e, StrView cmd, size_t *pos, int *start_row, int *end_row) {
    if (*pos < cmd.len && cmd.ptr[*pos] == '%') {
        *start_row = 0;
        *end_row = line_count(ed_buf(e)) - 1;
        (*pos)++;
        return true;
    }
    size_t save = *pos;
    int a;
    if (!ed_parse_ex_address(e, cmd, pos, &a)) {
        *pos = save;
        return false;
    }
    *start_row = *end_row = a;
    if (*pos < cmd.len && cmd.ptr[*pos] == ',') {
        size_t after_comma = *pos + 1;
        int b;
        if (ed_parse_ex_address(e, cmd, &after_comma, &b)) {
            *end_row = b;
            *pos = after_comma;
        }
        if (s_cmd_aborted) return false;
    }
    return true;
}

void ed_ex_substitute(EditorState *e, int start_row, int end_row, StrView pattern, StrView replacement,
                      bool global_flag) {
    if (pattern.len == 0) {
        set_status_cstr(e, "E35: No previous regular expression");
        return;
    }
    start_row = max_int(0, start_row);
    end_row = min_int(end_row, line_count(ed_buf(e)) - 1);
    if (start_row > end_row) return;
    // Regex by default, same reasoning and same literal-pattern fallback
    // as SearchOnce above (see its own comment) -- :s's pattern is the
    // same "last search pattern" search itself uses (see last_search_
    // assignment below), so the two had better agree on what counts as a
    // match. `replacement` may reference \1-\9/\0/& (Regex::
    // ExpandReplacement, shared with normal Search()-based :s/normal
    // substring replace both use the *plain* pattern.size()-based splice
    // below when regex compilation fails, so \-group references in
    // `replacement` are only meaningful when the pattern actually
    // compiled as regex -- matches real Vim, where backreferences in a
    // replacement only make sense once the search side is regex too).
    MepRegex re;
    regex_init(&re, pattern, e->ignore_case_);
    bool use_regex = re.ok;
    int replacements = 0, lines_changed = 0;
    int last_row = start_row;
    bool pushed_undo = false;
    for (int r = start_row; r <= end_row; r++) {
        size_t pos = 0;
        bool changed_this_line = false;
        while (true) {
            Str *line = &ed_buf(e)->lines.items[(size_t)r];
            size_t found;
            size_t match_len;
            Str this_replacement = STR_INIT;
            if (use_regex) {
                RegexMatch m;
                regex_search(&re, str_view(line), (int)pos, &m);
                if (m.start < 0) {
                    regex_match_free(&m);
                    break;
                }
                found = (size_t)m.start;
                match_len = (size_t)(m.end - m.start);
                regex_expand_replacement(&this_replacement, str_view(line), &m, replacement);
                regex_match_free(&m);
            } else {
                found = ed_ci_find(e, str_view(line), pattern, pos);
                if (found == SV_NPOS) break;
                match_len = pattern.len;
                str_set(&this_replacement, replacement);
            }
            // Deferred until the first real match, not called unconditionally
            // up front -- otherwise a :s with zero matches (which returns
            // "E486: Pattern not found" below and touches nothing) would
            // still push a wasted, do-nothing undo snapshot.
            if (!pushed_undo) {
                ed_push_undo(e);
                pushed_undo = true;
            }
            line = &ed_buf(e)->lines.items[(size_t)r];
            str_erase(line, found, match_len);
            str_insert(line, found, str_view(&this_replacement));
            replacements++;
            changed_this_line = true;
            pos = found + this_replacement.len;
            str_free(&this_replacement);
            if (match_len == 0) pos = found + 1;  // guard against an infinite loop on a zero-width match
            if (!global_flag) break;
            if (pattern.len == 0) break;
        }
        if (changed_this_line) {
            lines_changed++;
            last_row = r;
        }
    }
    regex_free(&re);
    if (replacements == 0) {
        Str msg = str_from(SV_LIT("E486: Pattern not found: "));
        str_append(&msg, pattern);
        set_status_take(e, msg);
        return;
    }
    ed_buf(e)->modified = true;
    str_set(&e->last_search_, pattern);  // matches Vim: :s's pattern becomes the search pattern too
    ed_cur_pane(e)->cursor = ed_first_non_blank(e, last_row);
    ed_clamp_cursor(e);
    if (lines_changed == 1 && replacements == 1) {
        str_clear(&e->status_message_);
    } else {
        set_status_take(e, str_printf("%d substitution(s) on %d line(s)", replacements, lines_changed));
    }
}

void ed_ex_global(EditorState *e, int start_row, int end_row, bool invert, StrView pattern, StrView subcmd) {
    if (pattern.len == 0) {
        set_status_cstr(e, "E35: No previous regular expression");
        return;
    }
    start_row = max_int(0, start_row);
    end_row = min_int(end_row, line_count(ed_buf(e)) - 1);
    if (start_row > end_row || subcmd.len == 0) return;
    EdIntList matches = ARRAY_INIT;
    for (int r = start_row; r <= end_row; r++) {
        bool found = ed_ci_find(e, str_view(&ed_buf(e)->lines.items[(size_t)r]), pattern, 0) != SV_NPOS;
        if (found != invert) array_push(&matches, r);
    }
    ed_push_undo(e);
    int delta = 0;
    for (size_t i = 0; i < matches.len; i++) {
        int adjusted = matches.items[i] + delta;
        if (adjusted < 0 || adjusted >= line_count(ed_buf(e))) continue;
        ed_cur_pane(e)->cursor = (CursorPos){adjusted, 0};
        int before = line_count(ed_buf(e));
        ed_execute_command_line(e, subcmd);
        if (s_cmd_aborted) {
            // The C++ exception unwound this loop too (see s_cmd_aborted).
            array_free(&matches);
            return;
        }
        delta += line_count(ed_buf(e)) - before;
    }
    array_free(&matches);
    ed_clamp_cursor(e);
}

void ed_ex_move_or_copy(EditorState *e, int start_row, int end_row, int dest_row, bool is_copy) {
    start_row = max_int(0, start_row);
    end_row = min_int(end_row, line_count(ed_buf(e)) - 1);
    if (start_row > end_row) return;
    if (!is_copy && dest_row >= start_row && dest_row <= end_row) {
        set_status_cstr(e, "E134: Move lines into themselves");
        return;
    }
    ed_push_undo(e);
    BufferCore *buf = ed_buf(e);
    StrList chunk = STRLIST_INIT;
    for (int r = start_row; r <= end_row; r++) strlist_push(&chunk, str_view(&buf->lines.items[(size_t)r]));
    const int chunk_n = (int)chunk.len;
    int insert_after = dest_row;
    if (!is_copy) {
        for (int r = start_row; r <= end_row; r++) str_free(&buf->lines.items[(size_t)r]);
        array_remove_n(&buf->lines, (size_t)start_row, (size_t)(end_row - start_row + 1));
        // One shift per mutation, in the order the mutations happen: a
        // move is a delete and an insert at two different rows, and
        // collapsing them into one net count would move every fold
        // between the two by the wrong amount.
        ed_shift_folds_for_line_edit(e, start_row, -chunk_n);
        ed_shift_marks_for_line_edit(e, start_row, -chunk_n);
        if (dest_row >= start_row) insert_after -= chunk_n;
    }
    buf = ed_buf(e);
    int insert_at = max_int(0, min_int(insert_after + 1, (int)buf->lines.len));
    for (size_t i = 0; i < chunk.len; i++) {
        Str moved = chunk.items[i];
        array_insert(&buf->lines, (size_t)insert_at + i, moved);
    }
    // The strings now belong to the buffer's lines.
    array_free(&chunk);
    ed_shift_folds_for_line_edit(e, insert_at, chunk_n);
    ed_shift_marks_for_line_edit(e, insert_at, chunk_n);
    ed_cur_pane(e)->cursor = (CursorPos){insert_at + chunk_n - 1, 0};
    ed_buf(e)->modified = true;
    ed_clamp_cursor(e);
}

// ---------------------------------------------------------------------------
// ExecuteCommandLine
// ---------------------------------------------------------------------------

static size_t find_first_not_of_ws(StrView s, size_t from) {
    for (size_t i = from; i < s.len; i++) {
        if (s.ptr[i] != ' ' && s.ptr[i] != '\t') return i;
    }
    return SV_NPOS;
}

static size_t find_last_not_of_ws(StrView s) {
    for (size_t i = s.len; i > 0; i--) {
        if (s.ptr[i - 1] != ' ' && s.ptr[i - 1] != '\t') return i - 1;
    }
    return SV_NPOS;
}

// `cmd.compare(pos, lit.size(), lit) == 0`
static bool sv_has_at(StrView s, size_t pos, const char *lit) {
    return pos <= s.len && sv_starts_with(sv_tail(s, pos), sv_from_cstr(lit));
}

// Runs `code` through the Lua env (lua_->DoString), which wants a C string.
static void lua_do_string_sv(EditorState *e, StrView code) {
    Str c = str_from(code);
    lua_env_do_string(e->lua_, str_cstr(&c));
    str_free(&c);
}

// The ex parser's range-taking commands (:s :g :v :d :y :m :t/:co). True
// when one of them consumed the line (or the parser aborted, see
// s_cmd_aborted).
static bool ecl_range_commands(EditorState *e, StrView cmd) {
    size_t pos = 0;
    int rstart = 0, rend = 0;
    bool has_range = ed_parse_ex_range(e, cmd, &pos, &rstart, &rend);
    if (s_cmd_aborted) return true;
    size_t cmd_pos = pos;
    while (cmd_pos < cmd.len && cmd.ptr[cmd_pos] == ' ') cmd_pos++;
    int default_row = ed_cur_pane(e)->cursor.row;

    if (cmd_pos < cmd.len && cmd.ptr[cmd_pos] == 's' &&
        (cmd_pos + 1 >= cmd.len || !is_alnum_c(cmd.ptr[cmd_pos + 1]))) {
        size_t p = cmd_pos + 1;
        if (p < cmd.len) {
            char delim = cmd.ptr[p++];
            size_t pat_end = sv_find_char(cmd, delim, p);
            StrView pattern = (pat_end == SV_NPOS) ? sv_tail(cmd, p) : sv_sub(cmd, p, pat_end - p);
            StrView replacement = SV_LIT("");
            StrView flags = SV_LIT("");
            if (pat_end != SV_NPOS) {
                size_t r_start = pat_end + 1;
                size_t r_end = sv_find_char(cmd, delim, r_start);
                replacement = (r_end == SV_NPOS) ? sv_tail(cmd, r_start) : sv_sub(cmd, r_start, r_end - r_start);
                if (r_end != SV_NPOS) flags = sv_tail(cmd, r_end + 1);
            }
            int s = has_range ? rstart : default_row;
            int en = has_range ? rend : default_row;
            ed_ex_substitute(e, s, en, pattern, replacement, sv_find_char(flags, 'g', 0) != SV_NPOS);
            return true;
        }
    }

    if (cmd_pos < cmd.len && (cmd.ptr[cmd_pos] == 'g' || cmd.ptr[cmd_pos] == 'v')) {
        bool invert = (cmd.ptr[cmd_pos] == 'v');
        size_t p = cmd_pos + 1;
        if (sv_has_at(cmd, cmd_pos, "global")) p = cmd_pos + 6;
        if (!invert && p < cmd.len && cmd.ptr[p] == '!') {
            invert = true;
            p++;
        }
        if (p < cmd.len && !is_alnum_c(cmd.ptr[p])) {
            char delim = cmd.ptr[p++];
            size_t pat_end = sv_find_char(cmd, delim, p);
            StrView pattern = (pat_end == SV_NPOS) ? sv_tail(cmd, p) : sv_sub(cmd, p, pat_end - p);
            StrView subcmd = (pat_end == SV_NPOS) ? SV_LIT("") : sv_tail(cmd, pat_end + 1);
            int s = has_range ? rstart : 0;
            int en = has_range ? rend : line_count(ed_buf(e)) - 1;
            ed_ex_global(e, s, en, invert, pattern, subcmd);
            return true;
        }
    }

    // :d/:delete and :y/:yank take no inline args of their own (no
    // pattern, no destination address) -- require the rest of the line
    // to be exactly one of these spellings, rather than the
    // next-char-isn't-alnum heuristic used above, so unexpected
    // trailing text (a register/count mep doesn't support, or a typo)
    // falls through to "E492: Not an editor command" instead of being
    // silently ignored.
    StrView command_rest = sv_tail(cmd, cmd_pos);
    if (sv_eq_cstr(command_rest, "d") || sv_eq_cstr(command_rest, "delete")) {
        int s = has_range ? rstart : default_row;
        int en = has_range ? rend : default_row;
        ed_apply_operator(e, 'd', (CursorPos){s, 0}, (CursorPos){en, 0}, true);
        return true;
    }
    if (sv_eq_cstr(command_rest, "y") || sv_eq_cstr(command_rest, "yank")) {
        int s = has_range ? rstart : default_row;
        int en = has_range ? rend : default_row;
        ed_apply_operator(e, 'y', (CursorPos){s, 0}, (CursorPos){en, 0}, true);
        return true;
    }

    if (cmd_pos < cmd.len && cmd.ptr[cmd_pos] == 'm') {
        size_t p = cmd_pos + 1;
        while (p < cmd.len && cmd.ptr[p] == ' ') p++;
        int dest;
        bool ok = ed_parse_ex_address(e, cmd, &p, &dest);
        if (s_cmd_aborted) return true;
        if (ok && p == cmd.len) {
            int s = has_range ? rstart : default_row;
            int en = has_range ? rend : default_row;
            ed_ex_move_or_copy(e, s, en, dest, false);
            return true;
        }
    }

    if (cmd_pos < cmd.len && (cmd.ptr[cmd_pos] == 't' || sv_has_at(cmd, cmd_pos, "co"))) {
        size_t p = cmd_pos + (sv_has_at(cmd, cmd_pos, "co") ? 2 : 1);
        while (p < cmd.len && cmd.ptr[p] == ' ') p++;
        int dest;
        bool ok = ed_parse_ex_address(e, cmd, &p, &dest);
        if (s_cmd_aborted) return true;
        if (ok && p == cmd.len) {
            int s = has_range ? rstart : default_row;
            int en = has_range ? rend : default_row;
            ed_ex_move_or_copy(e, s, en, dest, true);
            return true;
        }
    }
    return false;
}

// `strtol(val, &end, 10)` taking the whole of `val` (a NUL-terminated copy).
static bool parse_long_whole(StrView val, long *out) {
    Str c = str_from(val);
    char *end = NULL;
    long v = strtol(str_cstr(&c), &end, 10);
    bool ok = end != str_cstr(&c) && *end == '\0';
    str_free(&c);
    *out = v;
    return ok;
}

static bool parse_double_whole(StrView val, double *out) {
    Str c = str_from(val);
    char *end = NULL;
    double v = strtod(str_cstr(&c), &end);
    bool ok = end != str_cstr(&c) && *end == '\0';
    str_free(&c);
    *out = v;
    return ok;
}

static void status_e521(EditorState *e, StrView opt) {
    Str msg = str_from(SV_LIT("E521: Number required after =: "));
    str_append(&msg, opt);
    set_status_take(e, msg);
}

static void ecl_set(EditorState *e, StrView args) {
    size_t pos = 0;
    while (pos < args.len) {
        size_t end = sv_find_char(args, ' ', pos);
        if (end == SV_NPOS) end = args.len;
        StrView opt = sv_sub(args, pos, end - pos);
        pos = end + 1;
        if (opt.len == 0) continue;
        // Numeric "key=value" options -- checked before the boolean
        // "no{key}" negation below since '=' never appears in one of
        // those. Currently just textwidth/tw; any other numeric-style
        // option added later belongs here too rather than growing a
        // second table.
        size_t eq = sv_find_char(opt, '=', 0);
        if (eq != SV_NPOS) {
            StrView key = sv_sub(opt, 0, eq);
            StrView val = sv_tail(opt, eq + 1);
            if (sv_eq_cstr(key, "textwidth") || sv_eq_cstr(key, "tw")) {
                long w;
                // 0 = follow the window (editor_text_width_effective).
                if (parse_long_whole(val, &w) && w >= 0 && w <= 10000) {
                    e->text_width_ = (int)w;
                    // textwidth is the budget an over-wide org table
                    // is rendered into, and nothing else re-plans on
                    // an option change (the wrap scan rides the org
                    // hook's cursor-row/edit triggers) -- so re-plan
                    // here, or the table keeps the old width until
                    // the next time the cursor happens to move.
                    ed_org_table_wrap_scan(e, true);
                } else {
                    status_e521(e, opt);
                }
            } else if (sv_eq_cstr(key, "maxfps")) {
                // A ceiling on rendered frames per second; 0 = none,
                // the default, leaving vsync to pace the loop at the
                // display's refresh rate. Applied immediately so the
                // effect is visible without a restart, and read back
                // at startup by main() for an init.lua that sets it.
                long v;
                if (parse_long_whole(val, &v) && v >= 0 && v <= 10000) {
                    e->max_fps_ = (int)v;
                    gfx_set_target_fps(e->max_fps_);
                } else {
                    status_e521(e, opt);
                }
            } else if (sv_eq_cstr(key, "idlefps")) {
                // How often an idle mep redraws (0 = every frame, as
                // busy as when in use) -- see ed_idle_fps.
                long v;
                if (parse_long_whole(val, &v) && v >= 0 && v <= 1000) {
                    e->idle_fps_ = (int)v;
                } else {
                    status_e521(e, opt);
                }
            } else if (sv_eq_cstr(key, "caretdelay") || sv_eq_cstr(key, "caretrate")) {
                // How long a held motion key waits before the caret
                // starts repeating (ms) and how fast it repeats once
                // it does (steps per second) -- see caret_delay_sec_/
                // caret_rate_ and ResolveCaretRepeat. 0 restores the
                // default of inheriting the OS's own repeat settings;
                // any other value overrides them outright, including
                // upward past what the OS itself would repeat at.
                // Fractional values are accepted (caretrate=12.5).
                double v;
                if (parse_double_whole(val, &v) && v >= 0.0 && isfinite(v)) {
                    if (sv_eq_cstr(key, "caretdelay")) {
                        e->caret_delay_sec_ = v / 1000.0;
                    } else {
                        e->caret_rate_ = v;
                    }
                } else {
                    status_e521(e, opt);
                }
            } else {
                Str msg = str_from(SV_LIT("E518: Unknown option: "));
                str_append(&msg, key);
                set_status_take(e, msg);
            }
            continue;
        }
        bool negate = sv_starts_with(opt, SV_LIT("no")) && opt.len > 2;
        StrView key = negate ? sv_tail(opt, 2) : opt;
        bool value = !negate;
        if (sv_eq_cstr(key, "number") || sv_eq_cstr(key, "nu")) {
            e->show_line_numbers_ = value;
        } else if (sv_eq_cstr(key, "relativenumber") || sv_eq_cstr(key, "rnu")) {
            e->show_relative_numbers_ = value;
        } else if (sv_eq_cstr(key, "cursorline") || sv_eq_cstr(key, "cul")) {
            e->show_cursorline_ = value;
        } else if (sv_eq_cstr(key, "wrap")) {
            e->wrap_ = value;
        } else if (sv_eq_cstr(key, "ignorecase") || sv_eq_cstr(key, "ic")) {
            e->ignore_case_ = value;
        } else if (sv_eq_cstr(key, "wrapscan") || sv_eq_cstr(key, "ws")) {
            e->wrapscan_ = value;
        } else if (sv_eq_cstr(key, "pasteindent") || sv_eq_cstr(key, "pi")) {
            e->paste_indent_ = value;
        } else if (sv_eq_cstr(key, "pyindent")) {
            e->py_indent_ = value;
        } else if (sv_eq_cstr(key, "smarttab") || sv_eq_cstr(key, "sta")) {
            e->smart_tab_ = value;
        } else if (sv_eq_cstr(key, "pdfautoreload") || sv_eq_cstr(key, "par")) {
            e->pdf_auto_reload_ = value;
        } else {
            Str msg = str_from(SV_LIT("E518: Unknown option: "));
            str_append(&msg, opt);
            set_status_take(e, msg);
        }
    }
}

// The `take_col` lambda of the :MepSheet* branch.
typedef struct SheetCmdCtx {
    EditorState *e;
    const StrList *words;
    int sheet_buf;
} SheetCmdCtx;

/**
 * @brief Reads an optional leading column argument, defaulting to the cursor's column.
 * @param at Index into `words` to try; incremented if a column was consumed.
 * @return The zero-based column index.
 */
static int sheet_take_col(const SheetCmdCtx *c, size_t *at) {
    int col = -1;
    if (at && *at < c->words->len && sheet_parse_column_arg(str_view(&c->words->items[*at]), &col)) {
        (*at)++;
        return col;
    }
    const SheetSession *cs = ed_get_sheet(c->e, c->sheet_buf);
    return cs ? cs->cursor_col : 0;
}

static void ecl_mep_sheet(EditorState *e, StrView name, StrView args) {
    // The spreadsheet view commands. All of them work on the active
    // pane's sheet, take an optional leading column (letters or a
    // 1-based number, defaulting to the cursor's), and change only how
    // the grid is shown -- except :MepSheetApply, which says so.
    const bool bang = name.len != 0 && last_char(name) == '!';
    const StrView base = bang ? sv_sub(name, 0, name.len - 1) : name;
    const int sheet_buf = ed_cur_pane(e)->buffer_id;
    if (!ed_is_sheet_buffer(e, sheet_buf)) {
        Str msg = str_from(SV_LIT("E: :"));
        str_append(&msg, name);
        str_append(&msg, SV_LIT(" works in a spreadsheet (.csv/.xlsx/.ods) buffer"));
        set_status_take(e, msg);
        return;
    }
    // Split the argument string into whitespace-separated words
    // once, here, rather than in each command's own branch.
    StrList words = STRLIST_INIT;
    for (size_t i = 0; i < args.len;) {
        while (i < args.len && (args.ptr[i] == ' ' || args.ptr[i] == '\t')) i++;
        const size_t start = i;
        while (i < args.len && args.ptr[i] != ' ' && args.ptr[i] != '\t') i++;
        if (i > start) strlist_push(&words, sv_sub(args, start, i - start));
    }
    const SheetCmdCtx ctx = {e, &words, sheet_buf};
#define W(i) str_view(&words.items[(i)])
    if (sv_eq_cstr(base, "MepSheetSort")) {
        size_t at = 0;
        const int col = sheet_take_col(&ctx, &at);
        SheetSortMode kind = SHEET_SORT_AUTO;
        bool desc = false;
        for (; at < words.len; at++) {
            if (sv_eq_cstr(W(at), "desc") || sv_eq_cstr(W(at), "descending")) desc = true;
            else if (sv_eq_cstr(W(at), "asc") || sv_eq_cstr(W(at), "ascending")) desc = false;
            else if (sv_eq_cstr(W(at), "num") || sv_eq_cstr(W(at), "numeric")) kind = SHEET_SORT_NUMBER;
            else if (sv_eq_cstr(W(at), "text") || sv_eq_cstr(W(at), "alpha")) kind = SHEET_SORT_TEXT;
            else if (sv_eq_cstr(W(at), "auto")) kind = SHEET_SORT_AUTO;
            else {
                Str msg = str_from(SV_LIT("E: :MepSheetSort: unknown option \""));
                str_append(&msg, W(at));
                str_push(&msg, '"');
                set_status_take(e, msg);
            }
        }
        ed_sheet_sort_column(e, sheet_buf, col, kind, desc);
    } else if (sv_eq_cstr(base, "MepSheetSortClear")) {
        ed_sheet_sort_clear(e, sheet_buf);
    } else if (sv_eq_cstr(base, "MepSheetFilter")) {
        size_t at = 0;
        const int col = sheet_take_col(&ctx, &at);
        SheetFilter f;
        sheet_filter_init(&f);
        f.col = col;
        SheetFilterKind k = SHEET_FILTER_CONTAINS;
        if (at >= words.len || !sheet_parse_filter_op(W(at), &k)) {
            set_status_cstr(e, "E: :MepSheetFilter [col] = | != | ~ | !~ | > | < | empty | nonempty | re  [value]");
        } else {
            f.op = k;
            at++;
            // The rest of the line is the value, spaces and all --
            // a filter value is data, not a word list, and
            // "contains new york" has to mean what it says.
            for (size_t i = at; i < words.len; i++) {
                if (i > at) str_append(&f.value, SV_LIT(" "));
                str_append(&f.value, W(i));
            }
            ed_sheet_add_filter(e, sheet_buf, &f);
        }
        sheet_filter_free(&f);
    } else if (sv_eq_cstr(base, "MepSheetFilterClear")) {
        // No argument clears every filter; a column clears just
        // that one.
        int col = -1;
        if (words.len != 0 && !sheet_parse_column_arg(W(0), &col)) {
            set_status_cstr(e, "E: :MepSheetFilterClear [column]");
        } else {
            ed_sheet_clear_filters(e, sheet_buf, words.len == 0 ? -1 : col);
        }
    } else if (sv_eq_cstr(base, "MepSheetFreeze")) {
        // No arguments freezes everything above and left of the
        // cursor, which is how a header gets frozen without having
        // to count rows.
        int rows = -1, cols = -1;
        if (words.len != 0) rows = atoi(str_cstr(&words.items[0]));
        if (words.len > 1) cols = atoi(str_cstr(&words.items[1]));
        if (words.len == 1) cols = 0;
        ed_sheet_freeze(e, sheet_buf, rows, cols);
    } else if (sv_eq_cstr(base, "MepSheetUnfreeze")) {
        ed_sheet_freeze(e, sheet_buf, 0, 0);
    } else if (sv_eq_cstr(base, "MepSheetZoom")) {
        const char *arg = words.len == 0 ? "reset" : str_cstr(&words.items[0]);
        if (strcmp(arg, "in") == 0) {
            ed_sheet_zoom_by(e, sheet_buf, kSheetZoomStep);
        } else if (strcmp(arg, "out") == 0) {
            ed_sheet_zoom_by(e, sheet_buf, 1.0f / kSheetZoomStep);
        } else if (strcmp(arg, "reset") == 0) {
            ed_sheet_zoom_reset(e, sheet_buf);
        } else {
            const int pct = atoi(arg);
            SheetSession *zs = NULL;
            if (pct <= 0) {
                set_status_cstr(e, "E: :MepSheetZoom in | out | reset | <percent>");
            } else if ((zs = ed_get_sheet_mutable(e, sheet_buf)) != NULL) {
                zs->zoom = sheet_clamp_zoom((float)pct / 100.0f);
                set_status_take(e, str_printf("sheet zoom %d%%", (int)lroundf(zs->zoom * 100.0f)));
            }
        }
    } else if (sv_eq_cstr(base, "MepSheetWidth") || sv_eq_cstr(base, "MepSheetHeight")) {
        const bool is_width = sv_eq_cstr(base, "MepSheetWidth");
        size_t at = 0;
        int index = 0;
        if (is_width) {
            index = sheet_take_col(&ctx, &at);
        } else {
            const SheetSession *cs = ed_get_sheet(e, sheet_buf);
            index = cs ? cs->cursor_row : 0;
            int parsed = 0;
            if (words.len != 0 && sheet_parse_column_arg(W(0), &parsed) && words.items[0].len != 0 &&
                is_digit_c(words.items[0].ptr[0])) {
                index = parsed;  // a 1-based row number
                at++;
            }
        }
        if (at >= words.len) {
            Str msg = str_from(SV_LIT("E: :"));
            str_append(&msg, base);
            str_append(&msg, SV_LIT(" [index] <pixels> | +<n> | -<n> | auto"));
            set_status_take(e, msg);
        } else if (sv_eq_cstr(W(at), "auto")) {
            // A column fits its widest value; a row fits its
            // tallest wrapped value at the current widths.
            if (is_width) ed_sheet_request_autofit(e, sheet_buf, index);
            else ed_sheet_request_row_fit(e, sheet_buf, index);
        } else {
            const SheetView *v = ed_sheet_view_for(e, sheet_buf);
            const int current = !v ? 0 : is_width ? sheet_stored_col_width(v, index) : sheet_stored_row_height(v, index);
            const char lead = words.items[at].ptr[0];
            const int n = atoi(str_cstr(&words.items[at]));
            const int want = (lead == '+' || lead == '-') ? current + n : n;
            if (is_width) {
                ed_sheet_set_column_width(e, sheet_buf, index, want);
                const SheetView *after = ed_sheet_view_for(e, sheet_buf);
                Str letters = formula_column_index_to_letters(index);
                Str msg = str_printf("column %s: %dpx", str_cstr(&letters),
                                     after ? sheet_stored_col_width(after, index) : want);
                str_free(&letters);
                set_status_take(e, msg);
            } else {
                ed_sheet_set_row_height_px(e, sheet_buf, index, want);
                const SheetView *after = ed_sheet_view_for(e, sheet_buf);
                set_status_take(e, str_printf("row %d: %dpx", index + 1,
                                              after ? sheet_stored_row_height(after, index) : want));
            }
        }
    } else if (sv_eq_cstr(base, "MepSheetWrap")) {
        ed_sheet_toggle_wrap(e, sheet_buf);
    } else if (sv_eq_cstr(base, "MepSheetAutofit")) {
        int col = -1;
        if (words.len != 0 && !sv_eq_cstr(W(0), "all")) {
            if (!sheet_parse_column_arg(W(0), &col)) {
                set_status_cstr(e, "E: :MepSheetAutofit [column | all]");
                col = -2;
            }
        } else if (words.len == 0) {
            const SheetSession *cs = ed_get_sheet(e, sheet_buf);
            col = cs ? cs->cursor_col : 0;
        }
        if (col != -2) ed_sheet_request_autofit(e, sheet_buf, col);
    } else if (sv_eq_cstr(base, "MepSheetStats")) {
        size_t at = 0;
        ed_sheet_report_stats(e, sheet_buf, words.len == 0 ? -1 : sheet_take_col(&ctx, &at));
    } else if (sv_eq_cstr(base, "MepSheetFind")) {
        ed_sheet_find(e, sheet_buf, args, /*forward=*/true);
    } else if (sv_eq_cstr(base, "MepSheetApply")) {
        ed_sheet_apply_view_order(e, sheet_buf, bang);
    } else {
        Str msg = str_from(SV_LIT("E492: Not an editor command: "));
        str_append(&msg, name);
        set_status_take(e, msg);
    }
#undef W
    strlist_free(&words);
}

static void ecl_pres(EditorState *e, StrView name, StrView args) {
    const size_t arg_a = find_first_not_of_ws(args, 0), arg_z = find_last_not_of_ws(args);
    const StrView arg = arg_a == SV_NPOS ? SV_LIT("") : sv_sub(args, arg_a, arg_z - arg_a + 1);
    PresSession *sess = ed_get_pres_mutable(e, ed_cur_pane(e)->buffer_id);
    if (sv_eq_cstr(name, "PresNew")) {
        // :PresNew [path] -- a new slide deck, to be saved as `path`.
        ed_new_presentation_buffer(e, arg);
    } else if (!sess) {
        Str msg = str_from(SV_LIT("E: :"));
        str_append(&msg, name);
        str_append(&msg, SV_LIT(" works in a presentation (.pptx/.odp) buffer"));
        set_status_take(e, msg);
    } else if (sv_eq_cstr(name, "PresImage")) {
        // :PresImage <path> -- a picture on the current slide.
        if (!ed_pres_insert_image(e, sess, arg)) {
            Str msg = str_from(SV_LIT("E: cannot insert picture \""));
            str_append(&msg, arg);
            str_push(&msg, '"');
            set_status_take(e, msg);
        }
    } else if (sv_eq_cstr(name, "PresExport")) {
        // :PresExport <path> -- a copy in the format the path names; the
        // buffer keeps its own file.
        Str err = STR_INIT;
        Str msg = STR_INIT;
        if (ed_pres_export(e, sess, arg, &err)) {
            str_append(&msg, SV_LIT("exported "));
            str_append(&msg, arg);
        } else {
            str_append(&msg, SV_LIT("E: "));
            str_append(&msg, str_view(&err));
        }
        set_status_take(e, msg);
        str_free(&err);
    } else if (sv_eq_cstr(name, "PresPresent")) {
        ed_pres_toggle_presenting(e, sess);
    } else if (sv_eq_cstr(name, "PresMath")) {
        // :PresMath <tex> -- maths: inline while typing, else an equation.
        ed_pres_math(e, sess, arg);
    } else {
        // :PresBackground <#rrggbb|none>
        if (sv_eq_cstr(arg, "none")) {
            ed_pres_set_background(e, sess, SV_LIT(""));
        } else {
            Str color = pres_normalize_color(arg);
            ed_pres_set_background(e, sess, str_view(&color));
            str_free(&color);
        }
    }
}

// "<prefix><a><suffix>" as the new status message.
static void status3(EditorState *e, const char *prefix, StrView a, const char *suffix) {
    Str msg = str_from_cstr(prefix);
    str_append(&msg, a);
    str_append_cstr(&msg, suffix);
    set_status_take(e, msg);
}

// The name/args dispatch of ExecuteCommandLine (after the range commands).
static void ecl_dispatch(EditorState *e, StrView name, StrView args) {
#define IS(lit) sv_eq_cstr(name, lit)
    if (IS("w") || IS("write") || IS("w!") || IS("write!")) {
        // The bang is SaveBuffer's staleness override: "yes, I know the file
        // changed on disk, mine wins". Nothing else about `:w` reads it --
        // mep has no readonly flag for it to force past.
        const bool bang = last_char(name) == '!';
        Str target = str_from(args.len == 0 ? str_view(&ed_buf(e)->filename) : args);
        ed_save_file(e, str_view(&target), bang);
        str_free(&target);
    } else if (IS("pdfsearch")) {
        ed_pdf_search_command(e, args);
    } else if (IS("pdfcolor")) {
        ed_set_pdf_highlight_color_by_name(e, args);
    } else if (IS("pdfannotate")) {
        ed_enter_pdf_annotate_mode(e);
    } else if (IS("pdfdelete")) {
        ed_pdf_delete_target(e);
    } else if (IS("pdfhighlight") || IS("pdfhl")) {
        ed_pdf_highlight_current_match(e);
    } else if (IS("pdfnote")) {
        PdfSession *s = NULL;
        if (args.len == 0) {
            ed_pdf_note_prompt(e);
        } else if ((s = ed_get_pdf_mutable(e, ed_cur_pane(e)->id)) != NULL && s->hover_annot.valid) {
            ed_apply_pdf_note_to_target(e, s, &s->hover_annot, args);  // attach/edit the note on the hovered annotation
        } else {
            ed_pdf_add_note(e, args);  // standalone sticky note
        }
    } else if (IS("wa") || IS("wall")) {
        ed_write_all_modified(e);
    } else if (IS("q") || IS("quit")) {
        ed_quit_current(e, false);
    } else if (IS("q!") || IS("quit!")) {
        ed_quit_current(e, true);
    } else if (IS("qa") || IS("qall")) {
        ed_quit_all(e, false);
    } else if (IS("qa!") || IS("qall!")) {
        ed_quit_all(e, true);
    } else if (IS("wq") || IS("x") || IS("wq!") || IS("x!")) {
        Str target = str_from(args.len == 0 ? str_view(&ed_buf(e)->filename) : args);
        if (ed_save_file(e, str_view(&target), last_char(name) == '!')) ed_quit_current(e, true);
        str_free(&target);
    } else if (IS("wqa") || IS("xa") || IS("wqall") || IS("xall")) {
        if (ed_write_all_modified(e)) ed_quit_all(e, true);
    } else if (IS("e") || IS("edit") || IS("e!") || IS("edit!")) {
        // Bare `:e`/`:e!` (no path argument) reloads the *current*
        // buffer's own file from disk instead of erroring with "no file
        // name" (LoadFile's own behavior for an empty path, correct for
        // every other caller but not this one) -- ReloadCurrentBuffer's
        // own comment has the full reasoning (force/E37, cursor
        // preserved not reset). `:e path`/`:e! path` are unaffected:
        // force_text=true, same escape-hatch reasoning as before -- the
        // bang there only ever meant "no path given" routing, LoadFile
        // itself has no unsaved-changes guard to override when opening a
        // *different* file (mep's buffers persist independently, so
        // switching away from a modified one never loses it).
        bool bang = name.len != 0 && last_char(name) == '!';
        if (args.len == 0) {
            ed_reload_current_buffer(e, bang);
        } else {
            ed_load_file(e, args, true);
        }
    } else if (IS("split") || IS("sp")) {
        ed_split_current_pane(e, SPLIT_HORIZONTAL, args, true);
    } else if (IS("vsplit") || IS("vs")) {
        ed_split_current_pane(e, SPLIT_VERTICAL, args, true);
    } else if (IS("terminal") || IS("term")) {
        // In the current pane, not a split below it: :split/:vsplit are
        // right there for a reader who wants the terminal beside what they
        // were editing, and making the terminal itself split means anyone
        // who wanted it in place had no way to say so.
        ed_open_terminal_in_place(e, args);
    } else if (IS("music")) {
        ed_open_music_in_place(e, args);
        ed_sync_mode_to_active_pane_buffer(e);
    } else if (IS("exec")) {
        // Another program's window as this pane (editor_exec_impl.c).
        ed_open_exec_in_place(e, args);
        ed_sync_mode_to_active_pane_buffer(e);
    } else if (IS("youtube") || IS("yt")) {
        ed_open_youtube_in_place(e, args);
        ed_sync_mode_to_active_pane_buffer(e);
    } else if (IS("MepYoutube")) {
        ed_toggle_youtube(e);
    } else if (ed_run_mail_command(e, name, args)) {
        // The mail pane and draft commands share the native command table.
    } else if (IS("close")) {
        ed_close_pane(e);
    } else if (IS("tabnew")) {
        ed_tab_new(e, args);
    } else if (IS("tabdelete") || IS("tabclose")) {
        ed_tab_delete(e);
    } else if (IS("tabnext") || IS("tabn")) {
        ed_tab_next(e);
    } else if (IS("tabprevious") || IS("tabp") || IS("tabN")) {
        ed_tab_previous(e);
    } else if (IS("wsnew") || IS("wsnew!")) {
        if (args.len == 0) {
            set_status_cstr(e, "Usage: :wsnew[!] <name>");
        } else {
            ed_workspace_create(e, args, last_char(name) == '!');
        }
    } else if (IS("wsdelete") || IS("wsdelete!") || IS("wsclose") || IS("wsclose!")) {
        ed_workspace_remove(e, args, last_char(name) == '!');
    } else if (IS("wsnext") || IS("wsn")) {
        ed_workspace_next(e);
    } else if (IS("wsprevious") || IS("wsp") || IS("wsN")) {
        ed_workspace_previous(e);
    } else if (IS("wsrename")) {
        if (args.len == 0) {
            set_status_cstr(e, "Usage: :wsrename <name>");
        } else if (ed_workspace_rename(e, ed_active_workspace(e)->id, args)) {
            status3(e, "workspace renamed to ", args, "");
        }
    } else if (IS("ws") || IS("workspace")) {
        if (args.len == 0) {
            const Workspace *ws = ed_active_workspace(e);
            Str msg = str_from(SV_LIT("workspace "));
            str_append(&msg, str_view(&ws->name));
            str_append(&msg, SV_LIT(" ("));
            str_append(&msg, str_view(&ws->root));
            str_append(&msg, SV_LIT(")"));
            if (ws->branch.len != 0) {
                str_append(&msg, SV_LIT(" on branch "));
                str_append(&msg, str_view(&ws->branch));
            }
            set_status_take(e, msg);
        } else {
            int id = ed_resolve_workspace_arg(e, args);
            if (id < 0) {
                status3(e, "No such workspace: ", args, "");
            } else {
                ed_workspace_switch(e, id);
            }
        }
    } else if (IS("wslist") || IS("workspaces")) {
        if (e->lua_) lua_env_do_string(e->lua_, "mep.workspaces()");
    } else if (IS("wsadopt")) {
        ed_workspace_adopt(e, args);
    } else if (IS("wsprune")) {
        ed_workspace_prune(e);
    } else if (IS("wssave")) {
        if (ed_save_workspace_state(e, ed_active_project(e)->id)) {
            Str file = ed_workspace_state_file(e, ed_active_project(e));
            status3(e, "Saved workspace state to ", str_view(&file), "");
            str_free(&file);
        } else {
            set_status_cstr(e, "Could not save workspace state");
        }
    } else if (IS("wsrestore")) {
        if (!ed_restore_workspace_state(e, ed_active_project(e)->id, /*keep_primary_tabs=*/false, true)) {
            status3(e, "No saved workspace state for ", str_view(&ed_active_project(e)->root), "");
        }
    } else if (IS("project")) {
        if (args.len == 0) {
            const Project *p = ed_active_project(e);
            Str msg = str_from(SV_LIT("project "));
            str_append(&msg, str_view(&p->name));
            str_append(&msg, SV_LIT(" ("));
            str_append(&msg, str_view(&p->root));
            str_append(&msg, SV_LIT(")"));
            if (p->is_git) str_append(&msg, SV_LIT(" [git]"));
            str_appendf(&msg, ", %zu workspace(s)", p->workspaces.len);
            set_status_take(e, msg);
        } else if (e->lua_) {
            // Through Lua so the readme/terminal default layout for a
            // never-seen project is applied too (mep.project_open).
            Str quoted = edh_lua_quote(args);
            Str code = str_from(SV_LIT("mep.project_open("));
            str_append(&code, str_view(&quoted));
            str_append(&code, SV_LIT(")"));
            lua_env_do_string(e->lua_, str_cstr(&code));
            str_free(&code);
            str_free(&quoted);
        } else {
            ed_project_load(e, args, NULL);
        }
    } else if (IS("projectclose") || IS("projectclose!")) {
        int id = ed_resolve_project_arg(e, args);
        if (id < 0) {
            status3(e, "No such project: ", args, "");
        } else {
            ed_project_close(e, id, last_char(name) == '!');
        }
    } else if (IS("projectclear") || IS("projectclear!")) {
        // Through Lua (mep.project_clear) so the legacy readme/tree/
        // terminal layout is rebuilt on the emptied workspace too.
        const bool force = last_char(name) == '!';
        if (e->lua_) {
            lua_env_do_string(e->lua_, force ? "mep.project_clear(true)" : "mep.project_clear(false)");
        } else {
            ed_workspace_reset(e, ed_active_workspace(e)->id, force);
        }
    } else if (IS("projectnext") || IS("projectn")) {
        ed_project_next(e);
    } else if (IS("projectprevious") || IS("projectprev") || IS("projectp")) {
        ed_project_previous(e);
    } else if (IS("projects")) {
        if (e->lua_) lua_env_do_string(e->lua_, "mep.projects_open()");
    } else if (IS("bnext") || IS("bn")) {
        ed_buffer_next(e);
    } else if (IS("bprevious") || IS("bprev") || IS("bp") || IS("bNext") || IS("bN")) {
        ed_buffer_previous(e);
    } else if (IS("bd") || IS("bdelete") || IS("bd!") || IS("bdelete!")) {
        ed_buffer_delete(e, name.len != 0 && last_char(name) == '!');
    } else if (IS("set")) {
        ecl_set(e, args);
    } else if (IS("normal") || IS("norm") || IS("normal!") || IS("norm!")) {
        ed_run_normal_keys(e, args);
    } else if (IS("MepNotifyClear")) {
        ed_clear_notify_history(e);
    } else if (IS("MepNotifyDismiss")) {
        ed_dismiss_all_toasts(e);
    } else if (IS("MepLayout")) {
        ed_apply_layout(e, args);
    } else if (IS("MepScratch")) {
        ed_open_scratch_buffer(e);
    } else if (IS("MepDraw")) {
        ed_new_image_editor_buffer(e, 640, 480, (RgbaColor){255, 255, 255, 255});
    } else if (IS("MepZen")) {
        ed_toggle_zen_mode(e);
    } else if (IS("MepPaneZoom")) {
        ed_toggle_pane_zoom(e);
    } else if (IS("MepNextSheet")) {
        ed_next_sheet(e);
    } else if (IS("MepPrevSheet")) {
        ed_prev_sheet(e);
    } else if (IS("MepSheetText")) {
        ed_sheet_show_as_text(e, ed_cur_pane(e)->buffer_id);
    } else if (IS("MepSheetGrid")) {
        ed_sheet_show_as_grid(e, ed_cur_pane(e)->buffer_id);
    } else if (IS("MepSheetToggle")) {
        ed_sheet_toggle_text(e, ed_cur_pane(e)->buffer_id);
    } else if (sv_starts_with(name, SV_LIT("MepSheet"))) {
        ecl_mep_sheet(e, name, args);
    } else if (IS("PresNew") || IS("PresImage") || IS("PresExport") || IS("PresPresent") || IS("PresBackground") ||
               IS("PresMath")) {
        ecl_pres(e, name, args);
    } else if (IS("Model3DNew")) {
        ed_new_model3_d_scene(e);
    } else if (IS("CadNew")) {
        ed_new_cad(e);
        set_status_cstr(e, "new CAD part");
    } else if (IS("CadExport")) {
        // :CadExport <format> <path>
        const size_t space = sv_find_char(args, ' ', 0);
        if (space == SV_NPOS) {
            set_status_cstr(e, "E: usage: :CadExport <step|stl|obj|gltf|svg|mepcad> <path>");
        } else {
            ed_cad_export(e, ed_cur_pane(e)->buffer_id, sv_sub(args, 0, space), sv_tail(args, space + 1));
        }
    } else if (IS("Viewer")) {
        // :Viewer [script.lua] -- a new viewer, optionally bound to a
        // script straight away, which is the common case: a viewer with
        // nothing in it is only ever a step on the way to one with
        // something in it.
        // THE ARGUMENT IS RESOLVED BEFORE THE VIEWER EXISTS. NewViewer
        // switches the current pane to its own fresh buffer, so a `%`
        // expanded after that call means the viewer's empty buffer and
        // comes back blank -- which is what it did.
        Str script = ed_viewer_script_argument(e, args);
        const int buffer_id = ed_new_viewer(e);
        if (script.len != 0) {
            ed_viewer_bind_script(e, buffer_id, str_view(&script));
            ed_viewer_run_script(e, buffer_id);
        }
        set_status_take(e, ed_viewer_summary(e, buffer_id));
        str_free(&script);
    } else if (IS("ViewerBind")) {
        Str script = ed_viewer_script_argument(e, args);
        if (ed_get_viewer(e, ed_cur_pane(e)->buffer_id) == NULL) {
            set_status_cstr(e, "E: this pane is not a viewer; :Viewer opens one");
        } else if (script.len == 0) {
            set_status_cstr(e, "E: usage: :ViewerBind <script.lua>");
        } else {
            ed_viewer_bind_script(e, ed_cur_pane(e)->buffer_id, str_view(&script));
            ed_viewer_run_script(e, ed_cur_pane(e)->buffer_id);
            set_status_take(e, ed_viewer_summary(e, ed_cur_pane(e)->buffer_id));
        }
        str_free(&script);
    } else if (IS("ViewerRun")) {
        if (ed_get_viewer(e, ed_cur_pane(e)->buffer_id) == NULL) {
            set_status_cstr(e, "E: this pane is not a viewer");
        } else {
            ed_viewer_run_script(e, ed_cur_pane(e)->buffer_id);
            set_status_take(e, ed_viewer_summary(e, ed_cur_pane(e)->buffer_id));
        }
    } else if (IS("SketchNew")) {
        ed_new_cad_sketch(e);
    } else if (IS("Kanban")) {
        ed_open_kanban_view(e);
    } else if (IS("Gantt")) {
        ed_open_gantt_view(e);
    } else if (IS("Text") && ed_is_sheet_buffer(e, ed_cur_pane(e)->buffer_id)) {
        ed_sheet_show_as_text(e, ed_cur_pane(e)->buffer_id);
    } else if (IS("Org") || IS("Text")) {
        ed_close_org_view(e);
    } else if (IS("CollabJoin")) {
        const size_t split = sv_find_char(args, ' ', 0);
        const StrView url = split == SV_NPOS ? args : sv_sub(args, 0, split);
        const StrView participant = split == SV_NPOS ? SV_LIT("") : sv_tail(args, split + 1);
        ed_join_collaboration(e, url, participant);
    } else if (IS("CollabLeave")) {
        ed_leave_collaboration(e);
    } else if (IS("CollabStatus")) {
        if (!ed_collaboration_active(e)) {
            set_status_cstr(e, "Collaboration: disconnected");
        } else {
            CollaborationPeerInfoList peers = ed_collaboration_peers(e);
            set_status_take(e, str_printf("Collaboration: %zu collaborator(s)", peers.len));
            collaboration_peer_info_list_free(&peers);
        }
    } else if (IS("AgentSocket")) {
        // mep::agent::SocketPath(): "" on the wasm and Windows builds.
        Str path = STR_INIT;
#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
        agent_rpc_socket_path(&path);
#endif
        if (path.len == 0) {
            set_status_cstr(e, "Agent socket: unavailable");
        } else {
            status3(e, "Agent socket: ", str_view(&path), "");
        }
        str_free(&path);
    } else if (IS("colorscheme") || IS("colo")) {
        if (args.len == 0) {
            set_status_cstr(e, e->current_theme_name_ ? e->current_theme_name_ : "");
        } else if (!ed_apply_theme(e, args)) {
            status3(e, "E185: Cannot find color scheme '", args, "'");
        }
    } else if (IS("lua")) {
        if (e->lua_) lua_do_string_sv(e, args);
    } else if (IS("source")) {
        // (The __EMSCRIPTEN__ branch -- read through mep_js_read_file, then
        // DoString, or "E484: Can't open file <args>" -- is not translated:
        // the pure-C build is native-only.)
        if (e->lua_) {
            Str path = str_from(args);
            lua_env_do_file(e->lua_, str_cstr(&path));
            str_free(&path);
        }
    } else {
        const int *ref = (const int *)strmap_get(&e->lua_commands_, name);
        if (ref != NULL && e->lua_) {
            // `args` is whatever followed the command name verbatim (""
            // if nothing did) -- e.g. lets `:MepGitGutter base <ref>`
            // (Phase 17 gap) be one mep.command('MepGitGutter', fn)
            // registration that switches on its first word, rather than
            // needing a second ex-command. Existing zero-arg handlers
            // (declared `function() ... end`) are unaffected: Lua
            // silently discards an argument nothing accepts.
            lua_env_call_ref_with_string(e->lua_, *ref, args);
        } else {
            status3(e, "E492: Not an editor command: ", name, "");
        }
    }
#undef IS
}

void ed_execute_command_line(EditorState *e, StrView raw) {
    s_cmd_aborted = false;
    size_t b = find_first_not_of_ws(raw, 0);
    if (b == SV_NPOS) return;
    size_t en = find_last_not_of_ws(raw);
    // A copy: `raw` may be a view of state the command changes
    // (command_line_, a buffer line), as the C++ copied it too.
    Str cmd_s = str_from(sv_sub(raw, b, en - b + 1));
    StrView cmd = str_view(&cmd_s);

    // Checks whether every character of the trimmed command is a digit (a bare ":N" line-jump).
    bool all_digits = true;
    for (size_t i = 0; i < cmd.len; i++) {
        if (!is_digit_c(cmd.ptr[i])) {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        int n;
        if (!stoi_digits(cmd, &n)) {
            report_stoi_overflow(e);
            str_free(&cmd_s);
            return;
        }
        // Over a PDF pane a buffer row means nothing (Buffer::lines is a
        // dummy single empty line), so ":N" jumps to page N instead --
        // vim's ":<line>" spelled for a paginated document, 1-indexed to
        // match the pane header's "page N/M" and the nav-mode 'g' prompt.
        // HandleCommandInput ran EnterNormal() before dispatching here, so
        // re-sync the mode back to Mode::Pdf for the PDF buffer we're on.
        if (ed_is_pdf_buffer(e, ed_cur_pane(e)->buffer_id)) {
            ed_goto_pdf_page_pane(e, ed_cur_pane(e)->id, n - 1);
            ed_sync_mode_to_active_pane_buffer(e);
            str_free(&cmd_s);
            return;
        }
        CursorPos *cursor = &ed_cur_pane(e)->cursor;
        cursor->row = max_int(0, min_int(n - 1, line_count(ed_buf(e)) - 1));
        cursor->col = 0;
        ed_clamp_cursor(e);
        str_free(&cmd_s);
        return;
    }

    // Range-taking ex commands (:s :g :v :d :y :m :t/:co) have their own
    // inline syntax rather than the generic "name<space>args" shape below,
    // so they're recognized up front, ahead of the space-based split. Each
    // one only commits to being that command once its syntax actually
    // checks out (e.g. a delimiter right after "s", a valid address right
    // after "m") -- otherwise nothing is consumed and execution falls
    // through to the ordinary dispatch below, so ":sp"/":split" and
    // ":tabnew" (which also start with a range-command's letter) aren't
    // shadowed by it.
    if (ecl_range_commands(e, cmd)) {
        str_free(&cmd_s);
        return;
    }

    size_t sp = sv_find_char(cmd, ' ', 0);
    StrView name = (sp == SV_NPOS) ? cmd : sv_sub(cmd, 0, sp);
    Str args = str_from(sp == SV_NPOS ? SV_LIT("") : sv_tail(cmd, sp + 1));
    // `:e ~/notes.org` means the home dir, not a literal "~" directory.
    if (edh_command_takes_file_arg(name)) {
        Str expanded = edh_expand_cmdline_tilde(str_view(&args));
        str_free(&args);
        args = expanded;
    }
    ecl_dispatch(e, name, str_view(&args));
    str_free(&args);
    str_free(&cmd_s);
}

void ed_run_normal_keys(EditorState *e, StrView keys) {
    for (size_t i = 0; i < keys.len; i++) {
        unsigned char c = (unsigned char)keys.ptr[i];
        if (e->mode_ == EDITOR_MODE_INSERT) {
            ed_process_insert_key(e, c == 27 ? (int)kReplayEscape : (int)c);
        } else if (e->mode_ == EDITOR_MODE_NORMAL) {
            // Buffer-scoped key hooks (SetBufferOnKey) see :normal's keys
            // too, so e.g. the file tree's read-only guard can't be
            // sidestepped with `:normal dd`.
            if (!ed_try_buffer_key_hook(e, (int)c)) ed_process_normal_key(e, (int)c);
        } else if (e->mode_ == EDITOR_MODE_HTML && ed_is_mail_buffer(e, ed_cur_pane(e)->buffer_id)) {
            ed_mail_html_key(e, (int)c);  // a mail message shown as HTML: its keys (q, J/K, v, i...)
        } else {
            break;  // Visual/Command/Search mid-:normal: not supported, bail (see header comment)
        }
    }
    if (e->mode_ == EDITOR_MODE_INSERT) {
        ed_process_insert_key(e, kReplayEscape);
    } else if (e->mode_ != EDITOR_MODE_NORMAL) {
        ed_enter_normal(e);
    }
}

// --- Lua-facing API --------------------------------------------------------

Str ed_get_line_for_lua(EditorState *e, int row) {
    if (row < 0 || row >= line_count(ed_buf(e))) return str_from(SV_LIT(""));
    return str_from(str_view(&ed_buf(e)->lines.items[(size_t)row]));
}

void ed_set_line_for_lua(EditorState *e, int row, StrView text) {
    if (row < 0 || row >= line_count(ed_buf(e))) return;
    // A copy first: `text` may view the very line being replaced (or
    // anything PushUndo touches), where the C++ held its own std::string.
    Str copy = str_from(text);
    ed_push_undo(e);
    BufferCore *buf = ed_buf(e);
    str_free(&buf->lines.items[(size_t)row]);
    buf->lines.items[(size_t)row] = copy;
    buf->modified = true;
}

int ed_line_count_for_lua(EditorState *e) { return line_count(ed_buf(e)); }

TodoMatchList ed_todo_scan_matches(EditorState *e) {
    EditorTodoMatches matches = ARRAY_INIT;
    editor_syntax_todo_matches(ed_buf(e), &matches);
    TodoMatchList out = ARRAY_INIT;
    array_reserve(&out, matches.len);
    for (size_t i = 0; i < matches.len; ++i) {
        const EditorTodoMatch *match = &matches.items[i];
        TodoMatch t = {match->row, match->col_start, match->col_end, str_from_cstr(match->keyword)};
        array_push(&out, t);
    }
    array_free(&matches);
    return out;
}

// A breakpoint sign (the add path and the remove path's rebuild alike).
static void dap_add_sign(EditorState *e, int ns, int row) {
    Decoration d;
    editor_decoration_init(&d);
    d.row = row;
    str_set(&d.sign, SV_LIT("\xef\x84\x91"));  // U+F111 (nerd-font dot), as in the C++ literal
    str_set(&d.sign_hl, SV_LIT("Red"));
    ed_add_decoration(e, ns, d);  // takes `d` over
}

void ed_dap_toggle_breakpoint(EditorState *e) {
    int ns = ed_create_namespace(e, SV_LIT("dap"));
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    int line = row + 1;  // 1-indexed, matching mep.cursor()/DAP's own convention
    bool added = false;
    EdIntList **slot = (EdIntList **)strmap_put(&e->dap_breakpoints_, str_view(&ed_buf(e)->filename), &added);
    if (added || *slot == NULL) *slot = (EdIntList *)calloc(1, sizeof(EdIntList));
    EdIntList *bps = *slot;
    size_t found = bps->len;
    for (size_t i = 0; i < bps->len; i++) {
        if (bps->items[i] == line) {
            found = i;
            break;
        }
    }
    if (found != bps->len) {
        array_remove(bps, found);
        // Only the remove path needs a full rebuild -- decorations have no
        // per-item removal, only ClearNamespace (a whole-namespace wipe),
        // so the surviving breakpoints' signs must be re-added. The add
        // path below doesn't touch existing decorations at all, matching
        // the original Lua's own asymmetric behavior exactly.
        ed_clear_namespace(e, ns);
        for (size_t i = 0; i < bps->len; i++) dap_add_sign(e, ns, bps->items[i] - 1);
        return;
    }
    array_push(bps, line);
    dap_add_sign(e, ns, line - 1);
}

EdIntList ed_dap_breakpoint_lines(EditorState *e, StrView filename) {
    EdIntList out = ARRAY_INIT;
    EdIntList *const *slot = (EdIntList *const *)strmap_get(&e->dap_breakpoints_, filename);
    if (slot == NULL || *slot == NULL) return out;
    for (size_t i = 0; i < (*slot)->len; i++) array_push(&out, (*slot)->items[i]);
    return out;
}

bool ed_termsend_register(EditorState *e, int source, int target) {
    if (!ed_is_terminal_buffer(e, target)) {
        Str msg = str_printf("mep.termsend: buffer %d is not a terminal buffer", target);
        ed_notify(e, str_view(&msg), EDITOR_NOTIFY_ERROR);
        str_free(&msg);
        return false;
    }
    *(int *)intmap_put(&e->termsend_targets_, (uint64_t)(int64_t)source, NULL) = target;
    return true;
}

int ed_termsend_target(EditorState *e, int source) {
    const int *it = (const int *)intmap_get(&e->termsend_targets_, (uint64_t)(int64_t)source);
    if (it == NULL) return 0;
    const int t = *it;
    const bool gone = t < 0 || t >= (int)e->buffers_.len || ed_buffer_at(e, (size_t)t)->deleted;
    return (!gone && ed_is_terminal_buffer(e, t)) ? t : 0;
}

void ed_termsend_unregister(EditorState *e, int source) {
    intmap_remove(&e->termsend_targets_, (uint64_t)(int64_t)source, NULL);
}

EdIntList ed_termsend_candidates(EditorState *e) {
    EdIntList out = ARRAY_INIT;
    EdIntList ids = ed_pane_buffers_in_active_tab(e);
    for (size_t i = 0; i < ids.len; i++) {
        if (ed_is_terminal_buffer(e, ids.items[i])) array_push(&out, ids.items[i]);
    }
    array_free(&ids);
    return out;
}

// Absolute, lexically normalized form of `path` for FindOpenBufferForPath's
// equality test -- no realpath(3): a symlinked TODO.org opened under two
// spellings is an accepted miss, not worth a filesystem round trip per
// buffer per panel refresh.
Str edh_normalized_absolute_path(StrView path) {
    Str p = STR_INIT;
    if (!path_is_absolute(path)) {
        Str cwd = STR_INIT;
        if (!fs_cwd(&cwd)) {
            str_free(&cwd);
            return str_from(path);
        }
        p = path_join(str_view(&cwd), path);
        str_free(&cwd);
    } else {
        p = str_from(path);
    }
    // PathSuffixUnder compares directory boundaries using '/'. Keep the
    // comparison spelling independent of the platform's native separator.
    path_lexically_normal(&p);
#if defined(_WIN32)
    for (size_t i = 0; i < p.len; i++) {
        if (p.ptr[i] == '\\') p.ptr[i] = '/';
    }
#endif
    return p;
}

bool ed_read_lines_for_path(EditorState *e, StrView path, int max_lines, StrList *out) {
    if (!out) return false;
    strlist_free(out);
    StrList lines = STRLIST_INIT;
    int buffer_id = ed_find_open_buffer_for_path(e, path);
    if (buffer_id >= 0) {
        const StrList *live = &ed_buffer_at(e, (size_t)buffer_id)->lines;
        const size_t limit = max_lines > 0 ? (live->len < (size_t)max_lines ? live->len : (size_t)max_lines) : live->len;
        array_reserve(out, limit);
        for (size_t i = 0; i < limit; ++i) strlist_push(out, str_view(&live->items[i]));
        if (limit < live->len) strlist_push(out, SV_LIT("..."));
        return true;
    } else if (!ed_internal_read_file_lines(path, &lines)) {
        return false;
    }
    if (max_lines > 0 && (int)lines.len > max_lines) {
        for (size_t i = (size_t)max_lines; i < lines.len; i++) str_free(&lines.items[i]);
        lines.len = (size_t)max_lines;
        strlist_push(&lines, SV_LIT("..."));
    }
    *out = lines;
    return true;
}

int ed_find_open_buffer_for_path(EditorState *e, StrView path) {
    if (path.len == 0) return -1;
    Str want = edh_normalized_absolute_path(path);
    int result = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        const BufferCore *buf = ed_buffer_at(e, i);
        if (buf->deleted || buf->filename.len == 0 || ed_get_terminal(e, (int)i)) continue;
        Str resolved = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
        Str abs = edh_normalized_absolute_path(str_view(&resolved));
        const bool same = sv_eq(str_view(&abs), str_view(&want));
        str_free(&abs);
        str_free(&resolved);
        if (same) {
            result = (int)i;
            break;
        }
    }
    str_free(&want);
    return result;
}

// The part of `candidate` below `root` ("" for root itself, "/rest" for a
// descendant), or nullopt (false) if it's neither -- both already normalized.
bool edh_path_suffix_under(StrView candidate, StrView root, Str *out) {
    if (sv_eq(candidate, root)) {
        if (out) str_clear(out);
        return true;
    }
    if (candidate.len > root.len && memcmp(candidate.ptr, root.ptr, root.len) == 0 && candidate.ptr[root.len] == '/') {
        if (out) str_set(out, sv_tail(candidate, root.len));
        return true;
    }
    return false;
}

// The normalized absolute path of `buf`'s own file (as the C++ spelled
// NormalizedAbsolutePath(ResolveBufferPath(buf, name))).
static Str normalized_buffer_path(EditorState *e, const BufferCore *buf, StrView name) {
    Str resolved = ed_resolve_buffer_path(e, buf, name);
    Str abs = edh_normalized_absolute_path(str_view(&resolved));
    str_free(&resolved);
    return abs;
}

void ed_close_buffers_for_removed_path(EditorState *e, StrView path) {
    if (path.len == 0) return;
    Str root = edh_normalized_absolute_path(path);
    for (size_t i = 0; i < e->buffers_.len; i++) {
        const BufferCore *buf = ed_buffer_at(e, i);
        if (buf->deleted || buf->filename.len == 0 || ed_get_terminal(e, (int)i)) continue;
        if (ed_buffer_hook_ref(e, EDITOR_HOOK_WRITE, (int)i)) continue;  // an oil directory view -- Lua owns its lifetime
        Str abs = normalized_buffer_path(e, buf, str_view(&buf->filename));
        const bool under = edh_path_suffix_under(str_view(&abs), str_view(&root), NULL);
        str_free(&abs);
        if (!under) continue;
        ed_buffer_delete_by_id(e, (int)i, true);
    }
    str_free(&root);
}

// std::filesystem::path's elements of a '/'-separated path: "/" for the
// root, then each name; a trailing separator adds an empty name.
static void path_elements(StrView p, StrList *out) {
    size_t i = 0;
    if (p.len && p.ptr[0] == '/') {
        strlist_push(out, SV_LIT("/"));
        while (i < p.len && p.ptr[i] == '/') i++;
    }
    while (i < p.len) {
        size_t start = i;
        while (i < p.len && p.ptr[i] != '/') i++;
        strlist_push(out, sv_sub(p, start, i - start));
        if (i < p.len) {
            while (i < p.len && p.ptr[i] == '/') i++;
            if (i == p.len) strlist_push(out, SV_LIT(""));
        }
    }
}

// std::filesystem::path::lexically_relative (POSIX spelling): "" when the
// two cannot be related.
static Str path_lexically_relative(StrView p, StrView base) {
    Str ret = STR_INIT;
    const bool p_abs = p.len && p.ptr[0] == '/';
    const bool b_abs = base.len && base.ptr[0] == '/';
    if (p_abs != b_abs) return ret;
    StrList pe = STRLIST_INIT, be = STRLIST_INIT;
    path_elements(p, &pe);
    path_elements(base, &be);
    size_t a = 0, b = 0;
    while (a < pe.len && b < be.len && sv_eq(str_view(&pe.items[a]), str_view(&be.items[b]))) {
        a++;
        b++;
    }
    if (a == pe.len && b == be.len) {
        str_set(&ret, SV_LIT("."));
    } else {
        long n = 0;
        for (size_t k = b; k < be.len; k++) {
            StrView el = str_view(&be.items[k]);
            if (sv_eq_cstr(el, "..")) n--;
            else if (sv_eq_cstr(el, ".") || el.len == 0) continue;
            else n++;
        }
        if (n == 0 && (a == pe.len || pe.items[a].len == 0)) {
            str_set(&ret, SV_LIT("."));
        } else if (n >= 0) {
            for (long k = 0; k < n; k++) {
                if (ret.len) str_push(&ret, '/');
                str_append(&ret, SV_LIT(".."));
            }
            for (size_t k = a; k < pe.len; k++) {
                if (ret.len) str_push(&ret, '/');
                str_append(&ret, str_view(&pe.items[k]));
            }
        }
    }
    strlist_free(&pe);
    strlist_free(&be);
    return ret;
}

void ed_retarget_buffers_for_renamed_path(EditorState *e, StrView from, StrView to) {
    if (from.len == 0 || to.len == 0) return;
    Str root = edh_normalized_absolute_path(from);
    Str dest = edh_normalized_absolute_path(to);
    EdSizeList moved = ARRAY_INIT;
    EdIntList stale = ARRAY_INIT;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        const BufferCore *buf = ed_buffer_at(e, i);
        if (buf->deleted || buf->filename.len == 0 || ed_get_terminal(e, (int)i)) continue;
        if (ed_buffer_hook_ref(e, EDITOR_HOOK_WRITE, (int)i)) continue;  // an oil directory view, keyed by its dir in Lua
        Str abs = normalized_buffer_path(e, buf, str_view(&buf->filename));
        if (edh_path_suffix_under(str_view(&abs), str_view(&root), NULL)) {
            array_push(&moved, i);
        } else if (edh_path_suffix_under(str_view(&abs), str_view(&dest), NULL) && !buf->modified) {
            // Already named after the destination but not backed by it (the
            // rename only succeeded because nothing was there on disk) --
            // e.g. an unsaved `:e new.txt`. Left alone it would shadow the
            // renamed buffer in FindOrCreateBuffer's dedup-by-filename.
            array_push(&stale, (int)i);
        }
        str_free(&abs);
    }
    for (size_t k = 0; k < stale.len; k++) ed_buffer_delete_by_id(e, stale.items[k], false);
    for (size_t k = 0; k < moved.len; k++) {
        BufferCore *buf = ed_buffer_at(e, moved.items[k]);
        const bool relative = buf->filename.ptr[0] != '/';
        Str abs = normalized_buffer_path(e, buf, str_view(&buf->filename));
        Str suffix = STR_INIT;
        edh_path_suffix_under(str_view(&abs), str_view(&root), &suffix);
        Str renamed = str_from(str_view(&dest));
        str_append(&renamed, str_view(&suffix));
        if (relative) {
            // Keep a relatively-opened buffer's name relative (to the same
            // base it resolved against) so its tab/buffer-list label keeps
            // its short form -- unless the new location left that base.
            Str x = normalized_buffer_path(e, buf, SV_LIT("x"));
            const StrView base = path_dirname(str_view(&x));  // parent_path()
            Str rel = path_lexically_relative(str_view(&renamed), base);
            StrList rel_elems = STRLIST_INIT;
            path_elements(str_view(&rel), &rel_elems);
            if (rel.len != 0 && !(rel_elems.len && sv_eq_cstr(str_view(&rel_elems.items[0]), ".."))) {
                str_free(&renamed);
                renamed = rel;
                rel = (Str)STR_INIT;
            }
            strlist_free(&rel_elems);
            str_free(&rel);
            str_free(&x);
        }
        str_free(&buf->filename);
        buf->filename = renamed;
        str_free(&suffix);
        str_free(&abs);
    }
    array_free(&moved);
    array_free(&stale);
    str_free(&dest);
    str_free(&root);
}
