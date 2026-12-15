// Windowless test for vterm.c's Unicode width handling: vterm_char_width
// classification, zero-width (variation selector/combining mark) drops in
// PutChar, and double-width (CJK/emoji) lead+continuation pair integrity
// across overwrite, wrap, erase, insert/delete, and resize -- what keeps
// mep's :terminal grid column-aligned with the wcwidth arithmetic a child
// process (starship, TUIs) does on its own output.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "vterm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// UTF-8 literals used throughout: pinned as named constants so the test
// bodies read as intent rather than byte soup.
#define SNOWFLAKE "❄"     // U+2744, narrow
#define VS16 "️"          // U+FE0F variation selector-16, zero-width
#define SAUROPOD "\U0001F995"  // U+1F995, wide (emoji)
#define HAN "一"           // U+4E00, wide (CJK)
#define ACUTE "́"         // U+0301 combining acute, zero-width

static void feed(Vt *t, StrView text) {
    Str replies = STR_INIT;
    vt_feed(t, text.ptr, text.len, &replies);
    str_free(&replies);
}

static bool reply_equals(Vt *t, StrView text, const char *expected) {
    Str replies = STR_INIT;
    vt_feed(t, text.ptr, text.len, &replies);
    bool equal = sv_eq_cstr(str_view(&replies), expected);
    str_free(&replies);
    return equal;
}

static bool cell_equals(const Vt *t, int row, int col, const char *expected) {
    return strcmp(vt_at(t, row, col)->ch, expected) == 0;
}

static bool row_equals(const Vt *t, int row, const char *expected, bool scrollback) {
    Str text = STR_INIT;
    for (int col = 0; col < vt_cols(t); col++) {
        const VTermCell *cell = scrollback ? vt_scrollback_at(t, row, col) : vt_at(t, row, col);
        str_append_cstr(&text, cell->ch);
    }
    while (text.len && text.ptr[text.len - 1] == ' ') str_truncate(&text, text.len - 1);
    bool equal = sv_eq_cstr(str_view(&text), expected);
    str_free(&text);
    return equal;
}

static void feed_lines(Vt *t, int first, int last) {
    Str text = STR_INIT;
    for (int i = first; i <= last; i++) {
        if (i > first) str_append_cstr(&text, "\r\n");
        str_appendf(&text, "L%d", i);
    }
    feed(t, str_view(&text));
    str_free(&text);
}

int main(void) {
    // --- vterm_char_width classification, including range boundaries.
    {
        CHECK(vterm_char_width('a') == 1);
        CHECK(vterm_char_width(0x25B3) == 1);     // white up triangle (starship cmake)
        CHECK(vterm_char_width(0x2744) == 1);     // snowflake: narrow base (VS16 dropped separately)
        CHECK(vterm_char_width(0x276F) == 1);     // starship prompt char
        CHECK(vterm_char_width(0xE0A0) == 1);     // Powerline branch glyph (PUA)
        CHECK(vterm_char_width(0xFE0F) == 0);     // variation selector-16
        CHECK(vterm_char_width(0x200D) == 0);     // ZWJ
        CHECK(vterm_char_width(0x0301) == 0);     // combining acute
        CHECK(vterm_char_width(0x0300) == 0);     // combining range start boundary
        CHECK(vterm_char_width(0x036F) == 0);     // combining range end boundary
        CHECK(vterm_char_width(0x02FF) == 1);     // just below combining range
        CHECK(vterm_char_width(0x0370) == 1);     // just above combining range
        CHECK(vterm_char_width(0x4E00) == 2);     // CJK
        CHECK(vterm_char_width(0x1F995) == 2);    // sauropod emoji
        CHECK(vterm_char_width(0x26A1) == 2);     // high voltage: emoji-presentation
        CHECK(vterm_char_width(0xAC00) == 2);     // Hangul syllables start boundary
        CHECK(vterm_char_width(0xD7A3) == 2);     // Hangul syllables end boundary
        CHECK(vterm_char_width(0x1FAFF) == 2);    // extended-A pictographs end boundary
        CHECK(vterm_char_width(0x2028) == 1);     // between zero-width ranges
    }

    // --- Zero-width chars consume no cell: "❄️ x" lands as ❄, ' ', 'x'.
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT(SNOWFLAKE VS16 " x"));
        CHECK(cell_equals(t, 0, 0, SNOWFLAKE));
        CHECK(vt_at(t, 0, 0)->width == 1);
        CHECK(cell_equals(t, 0, 1, " "));
        CHECK(cell_equals(t, 0, 2, "x"));
        CHECK(vt_cursor_col(t) == 3);
        vt_free(t);
    }

    // --- Combining mark after a letter degrades to the bare base letter.
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT("e" ACUTE "f"));
        CHECK(cell_equals(t, 0, 0, "e"));
        CHECK(cell_equals(t, 0, 1, "f"));
        CHECK(vt_cursor_col(t) == 2);
        vt_free(t);
    }

    // --- Wide char writes a lead+continuation pair and advances 2.
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT(SAUROPOD));
        CHECK(cell_equals(t, 0, 0, SAUROPOD));
        CHECK(vt_at(t, 0, 0)->width == 2);
        CHECK(vt_at(t, 0, 1)->ch[0] == '\0');
        CHECK(vt_at(t, 0, 1)->width == 0);
        CHECK(vt_cursor_col(t) == 2);
        feed(t, SV_LIT("x"));
        CHECK(cell_equals(t, 0, 2, "x"));
        vt_free(t);
    }

    // --- Overwriting the lead blanks the orphaned continuation.
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT(HAN));
        feed(t, SV_LIT("\x1b[1;1H"));  // CUP to (0,0)
        feed(t, SV_LIT("x"));
        CHECK(cell_equals(t, 0, 0, "x"));
        CHECK(vt_at(t, 0, 0)->width == 1);
        CHECK(vt_at(t, 0, 1)->width == 1);  // continuation reset to a normal blank
        CHECK(cell_equals(t, 0, 1, " "));
        vt_free(t);
    }

    // --- Overwriting the continuation blanks the orphaned lead.
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT(HAN));
        feed(t, SV_LIT("\x1b[1;2H"));  // CUP to (0,1) -- the continuation cell
        feed(t, SV_LIT("y"));
        CHECK(cell_equals(t, 0, 0, " "));  // torn lead blanked
        CHECK(vt_at(t, 0, 0)->width == 1);
        CHECK(cell_equals(t, 0, 1, "y"));
        vt_free(t);
    }

    // --- A wide char in the last column wraps xterm-style: orphan column
    //     blanked, glyph written at the start of the next line.
    {
        Vt *t = vt_new(4, 10);
        feed(t, SV_LIT("\x1b[1;10H"));  // CUP to last column of row 0
        feed(t, SV_LIT(SAUROPOD));
        CHECK(cell_equals(t, 0, 9, " "));
        CHECK(vt_at(t, 0, 9)->width == 1);
        CHECK(cell_equals(t, 1, 0, SAUROPOD));
        CHECK(vt_at(t, 1, 0)->width == 2);
        CHECK(vt_at(t, 1, 1)->width == 0);
        CHECK(vt_cursor_row(t) == 1);
        CHECK(vt_cursor_col(t) == 2);
        vt_free(t);
    }

    // --- A wide char ending exactly at the last column defers wrap, and
    //     the next narrow char wraps to the following line.
    {
        Vt *t = vt_new(4, 10);
        feed(t, SV_LIT("\x1b[1;9H"));  // CUP to col 8 (0-indexed): pair fills cols 8-9
        feed(t, SV_LIT(HAN));
        CHECK(cell_equals(t, 0, 8, HAN));
        CHECK(vt_at(t, 0, 9)->width == 0);
        CHECK(vt_cursor_row(t) == 0);  // pending wrap, not yet taken
        feed(t, SV_LIT("z"));
        CHECK(vt_cursor_row(t) == 1);
        CHECK(cell_equals(t, 1, 0, "z"));
        vt_free(t);
    }

    // --- EL erasing from the cursor leaves no orphan when the range edge
    //     splits a pair (cursor on the continuation: lead is outside the
    //     erased range and must be blanked).
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT(HAN));
        feed(t, SV_LIT("abc"));
        feed(t, SV_LIT("\x1b[1;2H"));  // cursor onto the continuation cell
        feed(t, SV_LIT("\x1b[K"));     // EL 0: erase cursor..end
        CHECK(cell_equals(t, 0, 0, " "));  // torn lead blanked
        CHECK(vt_at(t, 0, 0)->width == 1);
        CHECK(cell_equals(t, 0, 2, " "));
        vt_free(t);
    }

    // --- ECH across a pair's lead blanks the continuation outside the range.
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT("ab" HAN "cd"));
        feed(t, SV_LIT("\x1b[1;3H"));  // cursor on the pair's lead (col 2)
        feed(t, SV_LIT("\x1b[1X"));    // ECH 1: blank just the lead
        CHECK(cell_equals(t, 0, 2, " "));
        CHECK(vt_at(t, 0, 3)->width == 1);  // continuation reset, no orphan
        CHECK(cell_equals(t, 0, 4, "c"));
        vt_free(t);
    }

    // --- DCH pulling a torn continuation to the cursor blanks it.
    {
        Vt *t = vt_new(4, 20);
        feed(t, SV_LIT("a" HAN "b"));
        feed(t, SV_LIT("\x1b[1;2H"));  // cursor on the pair's lead (col 1)
        feed(t, SV_LIT("\x1b[1P"));    // DCH 1: delete the lead; continuation shifts into its place
        CHECK(vt_at(t, 0, 1)->width != 0);  // no orphan continuation at the seam
        CHECK(cell_equals(t, 0, 2, "b") || cell_equals(t, 0, 1, "b"));  // row content shifted left
        vt_free(t);
    }

    // --- ICH shifting a pair's lead into the last column blanks it.
    {
        Vt *t = vt_new(4, 6);
        feed(t, SV_LIT("\x1b[1;5H"));  // CUP to col 4: pair fills cols 4-5
        feed(t, SV_LIT(HAN));
        feed(t, SV_LIT("\x1b[1;1H"));
        feed(t, SV_LIT("\x1b[1@"));    // ICH 1: lead shifts from col 4 to col 5, continuation falls off
        CHECK(vt_at(t, 0, 5)->width != 2);  // no lead stranded in the last column
        vt_free(t);
    }

    // --- Resize cutting a pair at the new right edge blanks the lead.
    {
        Vt *t = vt_new(4, 10);
        feed(t, SV_LIT("\x1b[1;9H"));  // pair at cols 8-9
        feed(t, SV_LIT(HAN));
        vt_resize(t, 4, 9);       // new last column is 8 -- the lead, now cut
        CHECK(vt_at(t, 0, 8)->width != 2);
        CHECK(cell_equals(t, 0, 8, " "));
        vt_free(t);
    }

    // --- UTF-8 sequence split across two Feed calls still classifies width.
    {
        Vt *t = vt_new(4, 20);
        StrView bytes = SV_LIT(SAUROPOD);  // 4 bytes
        feed(t, sv_sub(bytes, 0, 2));
        feed(t, sv_tail(bytes, 2));
        CHECK(cell_equals(t, 0, 0, SAUROPOD));
        CHECK(vt_at(t, 0, 0)->width == 2);
        CHECK(vt_cursor_col(t) == 2);
        vt_free(t);
    }

    // --- Zero-width split across Feed calls is still dropped.
    {
        Vt *t = vt_new(4, 20);
        StrView bytes = SV_LIT(VS16);  // 3 bytes
        feed(t, SV_LIT("a"));
        feed(t, sv_sub(bytes, 0, 1));
        feed(t, sv_tail(bytes, 1));
        feed(t, SV_LIT("b"));
        CHECK(cell_equals(t, 0, 1, "b"));
        CHECK(vt_cursor_col(t) == 2);
        vt_free(t);
    }

    // --- Mouse-tracking + bracketed-paste mode set/reset.
    {
        Vt *t = vt_new(10, 40);
        CHECK(vt_mouse_tracking(t) == VT_MOUSE_OFF);
        CHECK(!vt_mouse_sgr(t));
        CHECK(!vt_bracketed_paste(t));
        feed(t, SV_LIT("\x1b[?1000h"));
        CHECK(vt_mouse_tracking(t) == VT_MOUSE_NORMAL);
        feed(t, SV_LIT("\x1b[?1002h"));
        CHECK(vt_mouse_tracking(t) == VT_MOUSE_BUTTON_EVENT);
        feed(t, SV_LIT("\x1b[?1003h"));
        CHECK(vt_mouse_tracking(t) == VT_MOUSE_ANY_MOTION);
        feed(t, SV_LIT("\x1b[?1006h"));
        CHECK(vt_mouse_sgr(t));
        feed(t, SV_LIT("\x1b[?2004h"));
        CHECK(vt_bracketed_paste(t));
        feed(t, SV_LIT("\x1b[?1000l"));  // resetting any tracking level -> Off
        CHECK(vt_mouse_tracking(t) == VT_MOUSE_OFF);
        feed(t, SV_LIT("\x1b[?1006l"));
        CHECK(!vt_mouse_sgr(t));
        feed(t, SV_LIT("\x1b[?2004l"));
        CHECK(!vt_bracketed_paste(t));
        vt_free(t);
    }

    // --- Combined DECSET list ("?1002;1006h") sets tracking and encoding.
    {
        Vt *t = vt_new(10, 40);
        feed(t, SV_LIT("\x1b[?1002;1006h"));
        CHECK(vt_mouse_tracking(t) == VT_MOUSE_BUTTON_EVENT);
        CHECK(vt_mouse_sgr(t));
        vt_free(t);
    }

    // --- RIS (ESC c) clears mouse/paste state.
    {
        Vt *t = vt_new(10, 40);
        feed(t, SV_LIT("\x1b[?1003h\x1b[?1006h\x1b[?2004h"));
        feed(t, SV_LIT("\x1b" "c"));
        CHECK(vt_mouse_tracking(t) == VT_MOUSE_OFF);
        CHECK(!vt_mouse_sgr(t));
        CHECK(!vt_bracketed_paste(t));
        vt_free(t);
    }

    // OSC 10/11 describes this terminal's configured defaults to apps
    // such as Codex, so a light embedding theme does not induce a dark
    // prompt background.
    {
        Vt *t = vt_new(10, 40);
        vt_set_osc_default_colors(t, (VTermColor){VTERM_COLOR_RGB, 0, 12, 34, 56},
                             (VTermColor){VTERM_COLOR_RGB, 0, 250, 240, 230});
        CHECK(!vt_queries_osc_default_colors(t));
        CHECK(reply_equals(t, SV_LIT("\x1b]10;?\x07"), "\x1b]10;rgb:0c0c/2222/3838\x1b\\"));
        CHECK(!vt_queries_osc_default_colors(t));
        CHECK(reply_equals(t, SV_LIT("\x1b]11;?\x07"), "\x1b]11;rgb:fafa/f0f0/e6e6\x1b\\"));
        CHECK(vt_queries_osc_default_colors(t));
        vt_free(t);
    }

    // --- Scrolling, scrollback and the row map ----------------------------
    //
    // vterm.c stores the screen as one cell array per row behind a
    // logical-row -> stored-row map, so scrolling rotates that map and
    // moves whole rows into scrollback instead of copying every cell up a
    // line (the flood-lag fix; src/vterm_bench.c measures it). These
    // checks are about that indirection staying honest: the right text on
    // the right line, no two logical rows sharing one stored row, and
    // history that survives margins, the alt screen and a resize.
    {

        // More lines than rows: the screen holds the last of them, and
        // everything that scrolled off is in scrollback, in order.
        {
            Vt *t = vt_new(5, 20);
            feed_lines(t, 1, 12);
            CHECK(row_equals(t, 0, "L8", false));
            CHECK(row_equals(t, 4, "L12", false));
            CHECK(vt_scrollback_lines(t) == 7);
            CHECK(row_equals(t, 0, "L1", true));
            CHECK(row_equals(t, 6, "L7", true));
            vt_free(t);
        }

        // Each logical row is its own storage: writing one row must not
        // show up in another, however many times the map has rotated.
        {
            Vt *t = vt_new(5, 20);
            feed_lines(t, 1, 37);
            feed(t, SV_LIT("\x1b[H"));  // home
            // No newline after the last row: that one would scroll the
            // screen, which is not what this check is about.
            for (int r = 0; r < 5; r++) {
                char line[16];
                snprintf(line, sizeof line, "row%d%s", r, r < 4 ? "\r\n" : "");
                feed(t, sv_from_cstr(line));
            }
            for (int r = 0; r < 5; r++) {
                char line[16];
                snprintf(line, sizeof line, "row%d", r);
                CHECK(row_equals(t, r, line, false));
            }
            vt_free(t);
        }

        // Past the scrollback cap: the oldest lines are dropped, the rest
        // keep their order, and the storage recycled from the far end of
        // the history comes back blank rather than carrying old text.
        {
            Vt *t = vt_new(5, 20);
            feed_lines(t, 1, 5200);
            const int kept = vt_scrollback_lines(t);
            CHECK(kept == 5000);
            // The last five lines are on screen, so scrollback holds
            // L1..L5195 -- capped to its newest 5000, L196..L5195.
            CHECK(row_equals(t, 0, "L196", true));
            CHECK(row_equals(t, kept - 1, "L5195", true));
            CHECK(row_equals(t, 0, "L5196", false));
            CHECK(row_equals(t, 4, "L5200", false));
            // Scrolling again now recycles the storage of the oldest
            // history line into the bottom of the screen: it has to come
            // back blank, not carrying the text it held as history.
            feed(t, SV_LIT("\r\n"));
            CHECK(row_equals(t, 4, "", false));
            CHECK(row_equals(t, 3, "L5200", false));
            vt_free(t);
        }

        // Recycled history lines are as wide as the screen is *now*: a
        // pane widened after its history filled up must not end up with
        // short rows (a write past the end of one would be out of
        // bounds, not merely wrong).
        {
            Vt *t = vt_new(5, 20);
            feed_lines(t, 1, 5200);  // history at the cap, every line 20 wide
            vt_resize(t, 5, 40);
            feed_lines(t, 6000, 6010);  // recycles those 20-wide lines into a 40-wide screen
            CHECK(row_equals(t, 4, "L6010", false));
            char wide[41];
            memset(wide, 'z', sizeof wide - 1);
            wide[sizeof wide - 1] = '\0';
            Str line = str_from(SV_LIT("\r\n"));
            str_append_cstr(&line, wide);
            feed(t, str_view(&line));
            str_free(&line);
            CHECK(row_equals(t, 4, wide, false));
            vt_free(t);
        }

        // A scroll region (DECSTBM) moves only its own rows, and pushes
        // nothing into scrollback -- history is for lines leaving the top
        // of the *screen*, not the top of a margin.
        {
            Vt *t = vt_new(5, 20);
            feed_lines(t, 1, 5);
            CHECK(vt_scrollback_lines(t) == 0);
            feed(t, SV_LIT("\x1b[2;4r"));  // rows 2..4 (1-based) are the region
            feed(t, SV_LIT("\x1b[4;1H"));  // bottom row of the region
            feed(t, SV_LIT("\r\n"));        // scrolls the region up by one
            CHECK(row_equals(t, 0, "L1", false));  // above the region: untouched
            CHECK(row_equals(t, 1, "L3", false));
            CHECK(row_equals(t, 2, "L4", false));
            CHECK(row_equals(t, 3, "", false));  // vacated bottom of the region
            CHECK(row_equals(t, 4, "L5", false));  // below the region: untouched
            CHECK(vt_scrollback_lines(t) == 0);
            vt_free(t);
        }

        // Reverse index at the top of the screen scrolls down: rows move
        // the other way and the top line comes back blank.
        {
            Vt *t = vt_new(4, 20);
            feed_lines(t, 1, 3);
            feed(t, SV_LIT("\x1b[H\x1bM"));  // home, then RI
            CHECK(row_equals(t, 0, "", false));
            CHECK(row_equals(t, 1, "L1", false));
            CHECK(row_equals(t, 2, "L2", false));
            CHECK(row_equals(t, 3, "L3", false));
            vt_free(t);
        }

        // Insert/delete line (CSI L / CSI M) go through the same rotation.
        {
            Vt *t = vt_new(4, 20);
            feed_lines(t, 1, 4);
            feed(t, SV_LIT("\x1b[2;1H\x1b[L"));  // insert a blank line at row 2
            CHECK(row_equals(t, 0, "L1", false));
            CHECK(row_equals(t, 1, "", false));
            CHECK(row_equals(t, 2, "L2", false));
            CHECK(row_equals(t, 3, "L3", false));  // L4 fell off the bottom
            feed(t, SV_LIT("\x1b[2;1H\x1b[M"));  // delete it again
            CHECK(row_equals(t, 0, "L1", false));
            CHECK(row_equals(t, 1, "L2", false));
            CHECK(row_equals(t, 2, "L3", false));
            CHECK(row_equals(t, 3, "", false));
            vt_free(t);
        }

        // A resize reads the screen in logical order, so content survives
        // a rotated map.
        {
            Vt *t = vt_new(4, 20);
            feed_lines(t, 1, 9);
            CHECK(row_equals(t, 0, "L6", false));
            vt_resize(t, 6, 20);
            CHECK(row_equals(t, 0, "L6", false));
            CHECK(row_equals(t, 1, "L7", false));
            CHECK(row_equals(t, 2, "L8", false));
            CHECK(row_equals(t, 3, "L9", false));
            CHECK(row_equals(t, 4, "", false));
            vt_free(t);
        }

        // The alt screen scrolls independently and keeps the primary
        // screen (and its history) intact.
        {
            Vt *t = vt_new(4, 20);
            feed_lines(t, 1, 6);
            const int history = vt_scrollback_lines(t);
            CHECK(history == 2);
            feed(t, SV_LIT("\x1b[?1049h"));  // enter alt screen
            CHECK(row_equals(t, 0, "", false));
            feed_lines(t, 100, 108);
            CHECK(row_equals(t, 3, "L108", false));
            CHECK(vt_scrollback_lines(t) == history);  // alt scrolling writes no history
            feed(t, SV_LIT("\x1b[?1049l"));                  // back to the primary screen
            CHECK(row_equals(t, 0, "L3", false));
            CHECK(row_equals(t, 3, "L6", false));
            CHECK(vt_scrollback_lines(t) == history);
            vt_free(t);
        }
    }

    printf("vterm_test: all checks passed\n");
    return 0;
}
