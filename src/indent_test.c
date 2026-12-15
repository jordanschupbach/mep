// Coverage for indent.h/.c: mep's auto-indent policy. Pure string->string
// helpers, so every case is an exact input->output assertion with no editor,
// buffer or display in the loop. The helpers are:
//   indent_newline        -- the leading whitespace a new line (Enter / o / O)
//   (ComputeNewlineIndent)   gets, inheriting the current line and, in Python,
//                            reacting to a block-opening ':' or a flow keyword.
//   indent_reindent_dedent_keyword (ReindentDedentKeyword)
//                         -- the re-alignment of a Python else/elif/except/
//                            finally/case clause the moment its ':' is typed,
//                            onto the column of the statement it actually pairs
//                            with (found in the lines above it).
//   indent_reindent_pasted_text (ReindentPastedText)
//                         -- a pasted block re-aligned onto the indent of
//                            wherever it lands, its own shape kept.
//   indent_paste_splice_col (PasteSpliceCol)
//                         -- where a multi-line paste is actually spliced in,
//                            which is never inside the line's own indent.
//   indent_backspace_width -- how much whitespace one Backspace press eats when
//   indent_delete_width       the cursor is in an indent (a whole soft tab).
// The failure messages keep the old C++ names (ComputeNewlineIndent, ...).

#include "indent.h"

#include <stdio.h>
#include <stdlib.h>

// A line list literal: the array and its length, as two arguments.
#define LINES(...) \
    (const char *const[]){__VA_ARGS__}, sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *)

// Asserts indent_newline(line, ft) == want, printing all three on a
// mismatch so a failure reads like a diff rather than a bare boolean.
static void expect_newline(const char *line, const char *ft, const char *want) {
    Str got = indent_newline(sv_from_cstr(line), sv_from_cstr(ft));
    if (!sv_eq_cstr(str_view(&got), want)) {
        fprintf(stderr, "ComputeNewlineIndent(\"%s\", \"%s\") = \"%s\", want \"%s\"\n", line, ft, str_cstr(&got),
                want);
        abort();
    }
    str_free(&got);
}

static void test_inherit_all_filetypes(void) {
    // The base behaviour for every filetype: copy the current line's indent.
    expect_newline("    foo", "py", "    ");
    expect_newline("    foo", "cpp", "    ");
    expect_newline("    foo", "txt", "    ");
    expect_newline("foo", "py", "");
    expect_newline("", "py", "");
    expect_newline("        x = 1", "rs", "        ");
    // Tabs are preserved verbatim, not normalised to spaces.
    expect_newline("\t\tfoo", "go", "\t\t");
    expect_newline("\tif (x) {", "c", "\t");  // no ':' logic outside Python
    // A C/JS line ending in ':' (label, ternary, object key) gets NO bonus --
    // colon logic is Python-only.
    expect_newline("  case 1:", "cpp", "  ");
    expect_newline("  default:", "js", "  ");
}

static void test_python_colon_opens_block(void) {
    expect_newline("def f():", "py", "    ");
    expect_newline("    if x:", "py", "        ");
    expect_newline("        for i in xs:", "py", "            ");
    expect_newline("class A:", "pyi", "    ");
    // Trailing whitespace after the ':' still counts as a block opener.
    expect_newline("def f():   ", "py", "    ");
    // A trailing comment is stripped before looking for the ':'.
    expect_newline("def f():  # ctor", "py", "    ");
    // A ':' that is only inside a comment does NOT open a block.
    expect_newline("x = 1  # note:", "py", "");
    expect_newline("    y = 2  # a: b", "py", "    ");
    // A ':' inside a string literal is not a block opener either.
    expect_newline("s = \"a:\"", "py", "");
    // Mid-line split (cursor after '('): last code char is '(', not ':'.
    expect_newline("def f(", "py", "");
    // Dict/annotation colon mid-line, cursor past it, line ends on ':' -> this
    // is the honest limitation: a line ending in ':' is treated as an opener.
    // Assert the common true-positive rather than pretend we disambiguate it.
    expect_newline("d = {", "py", "");
}

static void test_python_flow_keyword_dedents(void) {
    expect_newline("    return 1", "py", "");
    expect_newline("        return", "py", "    ");
    expect_newline("        pass", "py", "    ");
    expect_newline("        break", "py", "    ");
    expect_newline("        continue", "py", "    ");
    expect_newline("        raise ValueError()", "py", "    ");
    // Floor at column 0.
    expect_newline("return", "py", "");
    // Whole-word only: `returns`/`passing` are ordinary names, no dedent.
    expect_newline("    returns = 1", "py", "    ");
    expect_newline("    passing = True", "py", "    ");
    // Not Python: flow keywords are just words, inherit only.
    expect_newline("    return 1;", "cpp", "    ");
}

// ---- indent_reindent_dedent_keyword (ReindentDedentKeyword) ----

// The clause being typed is the last line of `lines`; everything before it is
// the context it is matched against.
static void expect_reindent(const char *const *lines, size_t nlines, const char *ft, const char *want) {
    const int row = (int)nlines - 1;
    StrView views[16];
    if (nlines > sizeof views / sizeof views[0]) abort();
    for (size_t i = 0; i < nlines; ++i) views[i] = sv_from_cstr(lines[i]);
    Str got = STR_INIT;
    const bool has = indent_reindent_dedent_keyword(views, nlines, row, sv_from_cstr(ft), &got);
    bool ok = (has == (want != NULL)) && (!has || sv_eq_cstr(str_view(&got), want));
    if (!ok) {
        Str ctx = STR_INIT;
        for (size_t i = 0; i < nlines; ++i) str_appendf(&ctx, "  |%s\n", lines[i]);
        Str got_text = STR_INIT, want_text = STR_INIT;
        if (has)
            str_appendf(&got_text, "\"%s\"", str_cstr(&got));
        else
            str_append_cstr(&got_text, "nullopt");
        if (want)
            str_appendf(&want_text, "\"%s\"", want);
        else
            str_append_cstr(&want_text, "nullopt");
        fprintf(stderr, "ReindentDedentKeyword(..., \"%s\") = %s, want %s\n%s", ft, str_cstr(&got_text),
                str_cstr(&want_text), str_cstr(&ctx));
        abort();
    }
    str_free(&got);
}

// A clause with no context above it at all -- the fallback path, one level out.
static void expect_reindent_bare(const char *line, const char *ft, const char *want) {
    expect_reindent(LINES(line), ft, want);
}

static void test_dedent_clause_realign(void) {
    expect_reindent_bare("        else:", "py", "    ");
    expect_reindent_bare("    elif x:", "py", "");
    expect_reindent_bare("    except Foo:", "py", "");
    expect_reindent_bare("    except* Foo:", "py", "");
    expect_reindent_bare("    finally:", "py", "");
    expect_reindent_bare("            else:", "pyi", "        ");
    // Tab-indented clause: one tab is one level.
    expect_reindent_bare("\t\telse:", "py", "\t");
    // Already at column 0: nothing to dedent.
    expect_reindent_bare("else:", "py", NULL);
    // Not a dedent clause.
    expect_reindent_bare("    return", "py", NULL);
    expect_reindent_bare("    if x:", "py", NULL);
    // Whole-word only: `elsewhere`/`elifetime` are names, not clauses.
    expect_reindent_bare("    elsewhere = 1", "py", NULL);
    expect_reindent_bare("    exceptional = 1", "py", NULL);
    // Not Python.
    expect_reindent_bare("    else:", "cpp", NULL);
    expect_reindent_bare("    default:", "cpp", NULL);
}

static void test_dedent_clause_matches_its_opener(void) {
    // The regression: a nested `if` whose body ends in a flow keyword. Enter
    // after `return 1` already dedents to the inner `if`'s own column, so the
    // `else:` typed there is *already* right -- dedenting it again (which is all
    // this used to do) paired it with the outer `if` instead.
    expect_reindent(LINES("if a:", "    if b:", "        return 1", "    else:"), "py", NULL);
    // Typed from the body's own column instead, it dedents to the inner `if`.
    expect_reindent(LINES("if a:", "    if b:", "        x = 1", "        else:"), "py",
                    "    ");
    // Three deep, same story.
    expect_reindent(LINES("if a:", "    if b:", "        if c:", "            return 1", "        else:"),
                    "py", NULL);
    expect_reindent(LINES("if a:", "    if b:", "        if c:", "            x = 1", "            else:"), "py",
                    "        ");
    // The single-level case every editor gets right, still right.
    expect_reindent(LINES("if b:", "    x = 1", "    else:"), "py", "");

    // Blank lines and comments between the body and the clause decide nothing.
    expect_reindent(LINES("if a:", "    if b:", "        x = 1", "", "        # why", "        else:"),
                    "py", "    ");

    // Each clause matches only what can own it. A `for`/`while`/`try` can own an
    // `else`; an `elif` can not be owned by a `for`.
    expect_reindent(LINES("for i in xs:", "    if b:", "        break", "    else:"), "py", NULL);
    expect_reindent(LINES("if a:", "    for i in xs:", "        x = 1", "        else:"), "py",
                    "    ");
    expect_reindent(LINES("if a:", "    while b:", "        x = 1", "        else:"), "py",
                    "    ");
    expect_reindent(LINES("if a:", "    try:", "        return 1", "    except E:"), "py", NULL);
    expect_reindent(LINES("if a:", "    try:", "        x = 1", "    except E:", "        y = 2",
                          "        finally:"),
                    "py", "    ");
    // `elif` skips past a `for` that cannot own it and finds the `if`.
    expect_reindent(LINES("if a:", "    for i in xs:", "        x = 1", "        elif b:"), "py",
                    "");

    // A clause already sitting on its opener's column is left alone, however
    // deep the nesting goes.
    expect_reindent(LINES("def f():", "    if a:", "        if b:", "            x = 1", "        else:"),
                    "py", NULL);
    // An opener deeper than the clause is inside the block being closed, so it
    // cannot own it: here both inner `if`s are skipped and the `else` lands on
    // the one at 4. (Column 5 only because a clause that already sits on a real
    // opener's column needs no change -- this is the mid-edit shape.)
    expect_reindent(LINES("if a:", "    if b:", "        if c:", "            x = 1", "     else:"), "py",
                    "    ");

    // Only ever dedents: a clause already shallower than its own opener (a
    // deliberate manual dedent, or code still being moved around) is left where
    // it is rather than pushed back in.
    expect_reindent(LINES("def f():", "    if b:", "        x = 1", "    else:"), "py", NULL);

    // Tabs: the opener's own indentation is what the clause takes, so a
    // tab-indented file stays tab-indented.
    expect_reindent(LINES("if a:", "\tif b:", "\t\tx = 1", "\t\telse:"), "py", "\t");
}

static void test_dedent_case_clause(void) {
    // A later `case` aligns with the one above it, not with a level count: the
    // body it closes is one level in, and typing `case` from there dedents.
    expect_reindent(LINES("match x:", "    case 1:", "        pass", "        case 2:"), "py",
                    "    ");
    // Typed from the `case` column already (Enter after a flow keyword in the
    // body, say), it is left alone.
    expect_reindent(LINES("match x:", "    case 1:", "        return 1", "    case 2:"), "py",
                    NULL);
    // The *first* case sits one level inside its `match`, so a case typed there
    // is already right -- this is the rule that keeps `match x:` Enter `case 1:`
    // from being dedented straight back out onto the `match`.
    expect_reindent(LINES("match x:", "    case 1:"), "py", NULL);
    expect_reindent(LINES("def f():", "    match x:", "        case 1:"), "py", NULL);
    // Over-indented with no sibling yet: back onto the match's own body column.
    expect_reindent(LINES("match x:", "        case 1:"), "py", "    ");
    expect_reindent(LINES("def f():", "    match x:", "            case 1:"), "py",
                    "        ");
    // A nested match: the inner one's cases belong to it, not to the outer.
    expect_reindent(LINES("match x:", "    case 1:", "        match y:", "            case 2:",
                          "                pass", "                case 3:"),
                    "py", "            ");
    // Guards and patterns are just more of the line -- `case` is still the word
    // that decides.
    expect_reindent(LINES("match x:", "    case Point(y=0):", "        pass", "        case _ if z:"),
                    "py", "    ");
    // Tabs: the sibling's own indentation, and the match's own plus one tab.
    expect_reindent(LINES("match x:", "\tcase 1:", "\t\tpass", "\t\tcase 2:"), "py", "\t");
    expect_reindent(LINES("match x:", "\t\tcase 1:"), "py", "\t");

    // `case` is a soft keyword. With no match statement open above it, a line
    // that merely starts with the word `case` is an ordinary statement -- and
    // its ':' must not dedent it. (`case = {1: 2}` and `case: int = 1` both
    // reach here, since the ':' is what fires this.)
    expect_reindent(LINES("def f():", "    case = {1: 2}"), "py", NULL);
    expect_reindent(LINES("def f():", "    case: int = 1"), "py", NULL);
    expect_reindent_bare("    case 1:", "py", NULL);
    // Even inside an `if`, with no match in sight.
    expect_reindent(LINES("if a:", "    x = 1", "    case = {1: 2}"), "py", NULL);
    // A `match` used as a name opens nothing, so the case below it is left alone
    // rather than pulled onto a column derived from an assignment.
    expect_reindent(LINES("def f():", "    match = 1", "    case = {2: 3}"), "py", NULL);
    // Not Python.
    expect_reindent(LINES("match x:", "    case 1:", "        pass", "        case 2:"), "cpp",
                    NULL);
}

// ---- indent_reindent_pasted_text (ReindentPastedText) ----

static void expect_paste(const char *text, const char *target, bool indent_first, const char *want) {
    Str got = indent_reindent_pasted_text(sv_from_cstr(text), sv_from_cstr(target), indent_first);
    if (!sv_eq_cstr(str_view(&got), want)) {
        fprintf(stderr, "ReindentPastedText(\"%s\", \"%s\", %s) = \"%s\", want \"%s\"\n", text, target,
                indent_first ? "true" : "false", str_cstr(&got), want);
        abort();
    }
    str_free(&got);
}

static void test_paste_keeps_shape(void) {
    // The everyday case: a block copied at column 0 pasted into a function body.
    // Every line gains the target indent, the nesting inside it is untouched.
    expect_paste("if x:\n    y = 1\n", "    ", true,
                 "    if x:\n        y = 1\n");
    // The same block copied *with* its own indentation: the baseline is the
    // first non-blank line's, so the result is identical -- this is the whole
    // point, pasting is insensitive to how deep the source happened to be.
    expect_paste("        if x:\n            y = 1\n", "    ", true,
                 "    if x:\n        y = 1\n");
    // Pasting at column 0 strips the source indent rather than keeping it.
    expect_paste("        if x:\n            y = 1\n", "", true,
                 "if x:\n    y = 1\n");
    // A line shallower than the first is floored at the target, never pulled
    // left of it (a copy that starts mid-block).
    expect_paste("    y = 1\nz = 2\n", "        ", true,
                 "        y = 1\n        z = 2\n");
    // Single line: nothing to re-align, returned byte for byte.
    expect_paste("    y = 1", "        ", true, "    y = 1");
    expect_paste("", "    ", true, "");
    // Nothing but blank lines: no indentation to measure, so left alone.
    expect_paste("\n\n", "    ", true, "\n\n");
}

static void test_paste_first_line_splice(void) {
    // indent_first=false: the first line is spliced onto what is already on the
    // line (an Insert-mode paste at the cursor, or a charwise p), so it is
    // stripped but not re-prefixed -- the text before the cursor is its indent.
    expect_paste("def f():\n    return 1\n", "    ", false,
                 "def f():\n        return 1\n");
    expect_paste("    def f():\n        return 1\n", "    ", false,
                 "def f():\n        return 1\n");
}

static void test_paste_blank_lines(void) {
    // Interior blank lines stay empty instead of collecting the target indent.
    expect_paste("a = 1\n\nb = 2\n", "    ", true, "    a = 1\n\n    b = 2\n");
    expect_paste("a = 1\n   \nb = 2\n", "    ", true, "    a = 1\n\n    b = 2\n");
    // A trailing partial line of whitespace is where the cursor lands and
    // typing continues, so it keeps the indent it is due.
    expect_paste("if x:\n    ", "    ", true, "    if x:\n        ");
    // ... but a trailing *newline* is preserved as one, not padded.
    expect_paste("if x:\n    \n", "    ", true, "    if x:\n\n");
}

static void test_paste_tabs(void) {
    // Tab-indented source, space-indented target: tabs are measured as four
    // columns each and re-emitted as the target's spaces.
    expect_paste("if x:\n\ty = 1\n", "    ", true, "    if x:\n        y = 1\n");
    expect_paste("\tif x:\n\t\ty = 1\n", "", true, "if x:\n    y = 1\n");
    // Space-indented source, tab-indented target: the relative levels come out
    // as tabs, so the pasted block matches the file it lands in.
    expect_paste("if x:\n    y = 1\n", "\t", true, "\tif x:\n\t\ty = 1\n");
    // A target that mixes the two counts as spaces -- only an all-tab indent
    // means "this file uses tabs".
    expect_paste("if x:\n    y = 1\n", "\t ", true, "\t if x:\n\t     y = 1\n");
    // Interior tabs (alignment inside the line) are not touched, only leading.
    expect_paste("a\t= 1\n    b\t= 2\n", "", true, "a\t= 1\n    b\t= 2\n");
}

// ---- indent_backspace_width / indent_delete_width ----

static void expect_backspace(const char *line, int col, int want) {
    int got = indent_backspace_width(sv_from_cstr(line), col);
    if (got != want) {
        fprintf(stderr, "IndentBackspaceWidth(\"%s\", %d) = %d, want %d\n", line, col, got, want);
        abort();
    }
}

static void expect_delete(const char *line, int col, int want) {
    int got = indent_delete_width(sv_from_cstr(line), col);
    if (got != want) {
        fprintf(stderr, "IndentDeleteWidth(\"%s\", %d) = %d, want %d\n", line, col, got, want);
        abort();
    }
}

static void test_backspace_eats_whole_indent(void) {
    // One press per indent level, at every depth.
    expect_backspace("    x", 4, 4);
    expect_backspace("        x", 8, 4);
    expect_backspace("        ", 8, 4);
    // Mid-level: back to the previous tab stop, not a whole level past it.
    expect_backspace("      x", 6, 2);
    expect_backspace("     x", 5, 1);
    // Fewer spaces than a level: all of them (there is no stop to stop at).
    expect_backspace("  x", 2, 2);
    expect_backspace(" x", 1, 1);
    // A literal tab is already a single press -- left to the ordinary path.
    expect_backspace("\tx", 1, 0);
    expect_backspace("\t    x", 5, 4);  // spaces after a tab: still one level
    // Text before the cursor means ordinary Backspace: the spaces between
    // words are not indentation.
    expect_backspace("x    y", 5, 0);
    expect_backspace("    x ", 6, 0);
    expect_backspace("    xy", 6, 0);
    // Start of line, and a column past the end: nothing special.
    expect_backspace("    x", 0, 0);
    expect_backspace("    x", 99, 0);
    expect_backspace("", 0, 0);
}

static void test_delete_eats_whole_indent(void) {
    // Forward Delete from column 0 takes the whole first level.
    expect_delete("    x", 0, 4);
    expect_delete("        x", 0, 4);
    expect_delete("        x", 4, 4);
    // Up to the next stop only.
    expect_delete("        x", 2, 2);
    expect_delete("      x", 4, 2);
    // A short indent: the spaces that are there, stopping at the text.
    expect_delete("  x", 0, 2);
    // On a tab, or on text: ordinary Delete.
    expect_delete("\tx", 0, 0);
    expect_delete("    x", 4, 0);
    // Past the indent (text before the cursor): ordinary Delete, so a space
    // between words still goes one at a time.
    expect_delete("x    y", 1, 0);
    expect_delete("", 0, 0);
}

// ---- indent_paste_splice_col (PasteSpliceCol) ----

static void expect_splice(const char *line, int col, int want) {
    int got = indent_paste_splice_col(sv_from_cstr(line), col);
    if (got != want) {
        fprintf(stderr, "PasteSpliceCol(\"%s\", %d) = %d, want %d\n", line, col, got, want);
        abort();
    }
}

static void test_paste_splice_col_leaves_the_indent(void) {
    // The regression this exists for: a cursor inside a line's indent -- column
    // 0 of an indented line above all, which is where a mouse click, `0`, or
    // arrowing down a column leaves it. `p` splices after the cursor's own
    // character, i.e. at column 1, and the block used to arrive one space in
    // from the margin with every line under it at the line's real indent.
    expect_splice("    x = 1", 1, 4);
    expect_splice("    x = 1", 0, 4);
    expect_splice("    x = 1", 2, 4);
    expect_splice("    x = 1", 3, 4);
    // At the end of the indent, or anywhere in the text, the caller's own
    // column is already right and is returned untouched.
    expect_splice("    x = 1", 4, 4);
    expect_splice("    x = 1", 5, 5);
    expect_splice("    x = 1", 9, 9);
    // A blank-but-indented line -- the other everyday paste target -- lands at
    // its own indent rather than one space into it.
    expect_splice("        ", 1, 8);
    expect_splice("        ", 8, 8);
    // Nothing to leave: an unindented line, an empty one, a tab indent.
    expect_splice("x = 1", 0, 0);
    expect_splice("x = 1", 3, 3);
    expect_splice("", 0, 0);
    expect_splice("\t\tx", 1, 2);
    // A negative column (nothing should ever pass one) clamps rather than
    // indexing backwards.
    expect_splice("    x", -1, 0);
}

int main(void) {
    test_inherit_all_filetypes();
    test_python_colon_opens_block();
    test_python_flow_keyword_dedents();
    test_dedent_clause_realign();
    test_dedent_clause_matches_its_opener();
    test_dedent_case_clause();
    test_paste_keeps_shape();
    test_paste_first_line_splice();
    test_paste_blank_lines();
    test_paste_tabs();
    test_paste_splice_col_leaves_the_indent();
    test_backspace_eats_whole_indent();
    test_delete_eats_whole_indent();
    printf("indent tests passed\n");
    return 0;
}
