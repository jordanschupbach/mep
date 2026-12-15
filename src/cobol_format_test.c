// mep's COBOL formatter, driven directly.
//
// mep-cobol-format-test runs the checks below.
// mep-cobol-format-test --format [--indent N] [--no-align] FILE... prints
// each file formatted ('-' reads stdin; a refusal goes to stderr, exit 1).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "cobol_format.h"

static int g_checks;
static Arena test_strings;

static void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

static int FormatFiles(int argc, char **argv) {
    CobolFormatOptions opts = COBOL_FORMAT_OPTIONS_DEFAULT;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if (strcmp(arg, "--indent") == 0 && k + 1 < argc) {
            opts.indent = atoi(argv[++k]);
            continue;
        }
        if (strcmp(arg, "--no-align") == 0) {
            opts.align_pic = false;
            continue;
        }
        FILE *input = strcmp(arg, "-") == 0 ? stdin : fopen(arg, "rb");
        Str source = STR_INIT;
        if (input) {
            char buffer[4096];
            size_t n;
            while ((n = fread(buffer, 1, sizeof(buffer), input)) > 0) str_append_n(&source, buffer, n);
            if (input != stdin) fclose(input);
        }
        CobolFormatResult result = cobol_format(str_view(&source), opts);
        if (!result.ok) {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, result.error);
            status = 1;
        }
        if (result.text.len) fwrite(result.text.ptr, 1, result.text.len, stdout);
        str_free(&result.text);
        str_free(&source);
    }
    return status;
}

static const char *keep_string(Str text) {
    const char *saved = arena_strndup(&test_strings, str_cstr(&text), text.len);
    str_free(&text);
    return saved;
}

static const char *Join(const char *const *parts, const char *separator) {
    Str text = STR_INIT;
    for (size_t i = 0; parts[i]; i++) {
        str_append_cstr(&text, parts[i]);
        str_append_cstr(&text, separator);
    }
    return keep_string(text);
}

#define Lines(...) Join((const char *const[]){__VA_ARGS__, NULL}, "\n")
#define Concat(...) Join((const char *const[]){__VA_ARGS__, NULL}, "")

// Pad head to the given zero-based column, then append tail.
static const char *At(const char *head, int column, const char *tail) {
    Str text = str_from_cstr(head);
    while (text.len < (size_t)column) str_push(&text, ' ');
    str_append_cstr(&text, tail);
    return keep_string(text);
}

// Fixed Area A or Area B, then free format.
static const char *A(const char *code) { return At("", 7, code); }
static const char *B(int depth, const char *code) { return At("", 11 + depth * 4, code); }
static const char *F(int depth, const char *code) { return At("", depth * 4, code); }

static void ExpectFmt(const char *source, const char *want, int line, CobolFormatOptions opts) {
    CobolFormatResult result = cobol_format(sv_from_cstr(source), opts);
    if (!result.ok) fprintf(stderr, "refused: %s (line %d)\n", result.error, result.error_line);
    CHECK(result.ok);
    CobolFormatResult again = cobol_format(str_view(&result.text), opts);
    CHECK(again.ok);
    const char *got = str_cstr(&result.text);
    const bool idempotent = sv_eq(str_view(&again.text), str_view(&result.text));
    if (!idempotent) fprintf(stderr, "not idempotent:\n%s---\n%s", got, str_cstr(&again.text));
    CHECK(idempotent);
    const bool matches = sv_eq_cstr(str_view(&result.text), want);
    if (!matches) fprintf(stderr, "line %d: got:\n%s---\nwant:\n%s---\n", line, got, want);
    Check(matches, "formatted text", line);
    str_free(&again.text);
    str_free(&result.text);
}

static const CobolFormatOptions default_options = COBOL_FORMAT_OPTIONS_DEFAULT;
#define EXPECT_FMT(src, want) ExpectFmt((src), (want), __LINE__, default_options)
#define EXPECT_FMT_OPTS(src, want, opts) ExpectFmt((src), (want), __LINE__, (opts))

static void TestDivisions(void) {
    EXPECT_FMT(Lines("         IDENTIFICATION DIVISION.", "          PROGRAM-ID. HELLO.",
                      "        PROCEDURE DIVISION.", "        MAIN-PARA.", "               DISPLAY \"HI\".",
                      "         STOP RUN.", "         END PROGRAM HELLO."),
               Lines(A("IDENTIFICATION DIVISION."), A("PROGRAM-ID. HELLO."), A("PROCEDURE DIVISION."),
                      A("MAIN-PARA."), B(0, "DISPLAY \"HI\"."), B(0, "STOP RUN."), A("END PROGRAM HELLO.")));
    // Already formatted: unchanged.
    const char *done = Lines(A("IDENTIFICATION DIVISION."), A("PROGRAM-ID. X."), A("ENVIRONMENT DIVISION."),
                                    A("CONFIGURATION SECTION."), A("SOURCE-COMPUTER. GNUCOBOL."),
                                    A("INPUT-OUTPUT SECTION."), A("FILE-CONTROL."),
                                    B(0, "SELECT IN-FILE ASSIGN TO \"in.dat\""),
                                    B(1, "ORGANIZATION IS LINE SEQUENTIAL."), A("DATA DIVISION."),
                                    A("WORKING-STORAGE SECTION."), A("PROCEDURE DIVISION."), B(0, "GOBACK."));
    EXPECT_FMT(done, done);
    // Environment entries move to Area B; their continuation lines keep their offset.
    EXPECT_FMT(Lines(A("ENVIRONMENT DIVISION."), A("INPUT-OUTPUT SECTION."), A(" FILE-CONTROL."),
                      A("SELECT F ASSIGN TO \"f\""), A("  ORGANIZATION LINE SEQUENTIAL.")),
               Lines(A("ENVIRONMENT DIVISION."), A("INPUT-OUTPUT SECTION."), A("FILE-CONTROL."),
                      B(0, "SELECT F ASSIGN TO \"f\""), B(0, "  ORGANIZATION LINE SEQUENTIAL.")));
    // A division header split over two lines.
    EXPECT_FMT_OPTS(Lines(A("   DATA"), A("    DIVISION."), A("WORKING-STORAGE SECTION."), A("  01 X PIC 9."),
                      A("   PROCEDURE"), A("     DIVISION."), A("DISPLAY X.")),
               Lines(A("DATA"), A(" DIVISION."), A("WORKING-STORAGE SECTION."), A("01 X PIC 9."), A("PROCEDURE"),
                      B(0, "DIVISION."), B(0, "DISPLAY X.")),
               ((CobolFormatOptions){4, false}));
    // A division header in Area B inside the procedure division (no END PROGRAM): left where it is.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("STOP RUN."), B(0, "IDENTIFICATION DIVISION."), A("PROGRAM-ID. Y.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "STOP RUN."), B(0, "IDENTIFICATION DIVISION."), A("PROGRAM-ID. Y.")));
    // Sections and paragraphs in the procedure division.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), B(0, "MAIN SECTION."), B(0, "P1."), A("MOVE 1 TO X."),
                      B(2, "0100-START."), A("EXIT.")),
               Lines(A("PROCEDURE DIVISION."), A("MAIN SECTION."), A("P1."), B(0, "MOVE 1 TO X."),
                      A("0100-START."), B(0, "EXIT.")));
}

static void TestIf(void) {
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("IF A > 1"), A("DISPLAY \"A\""), A("IF B > 2"),
                      A("DISPLAY \"B\""), A("ELSE"), A("DISPLAY \"C\""), A("END-IF"), A("ELSE"),
                      A("MOVE 0 TO A"), A("END-IF"), A("DISPLAY \"D\".")),
               Lines(A("PROCEDURE DIVISION."), B(0, "IF A > 1"), B(1, "DISPLAY \"A\""), B(1, "IF B > 2"),
                      B(2, "DISPLAY \"B\""), B(1, "ELSE"), B(2, "DISPLAY \"C\""), B(1, "END-IF"), B(0, "ELSE"),
                      B(1, "MOVE 0 TO A"), B(0, "END-IF"), B(0, "DISPLAY \"D\".")));
    // A period ends the IF (sentence style).
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("IF A = 1"), A("MOVE 2 TO B."), A("MOVE 3 TO C.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "IF A = 1"), B(1, "MOVE 2 TO B."), B(0, "MOVE 3 TO C.")));
    // ELSE IF chains stay at one depth.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("IF A = 1"), A("MOVE 1 TO B"), A("ELSE IF A = 2"),
                      A("MOVE 2 TO B"), A("ELSE"), A("MOVE 3 TO B"), A("END-IF"), A("END-IF.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "IF A = 1"), B(1, "MOVE 1 TO B"), B(0, "ELSE IF A = 2"),
                      B(1, "MOVE 2 TO B"), B(0, "ELSE"), B(1, "MOVE 3 TO B"), B(0, "END-IF"), B(0, "END-IF.")));
    // A whole IF on one line opens nothing.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("IF A = 1 MOVE 1 TO B END-IF"), A("DISPLAY B.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "IF A = 1 MOVE 1 TO B END-IF"), B(0, "DISPLAY B.")));
    // A condition continued on the next line.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("IF A = 1"), A("  AND B = 2"), A("DISPLAY A"), A("END-IF.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "IF A = 1"), B(1, "AND B = 2"), B(1, "DISPLAY A"),
                      B(0, "END-IF.")));
}

static void TestEvaluate(void) {
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("EVALUATE TRUE"), A("WHEN A = 1"), A("DISPLAY \"ONE\""),
                      A("WHEN A = 2"), A("WHEN A = 3"), A("DISPLAY \"TWO\""), A("IF B = 1"),
                      A("DISPLAY \"B\""), A("END-IF"), A("WHEN OTHER"), A("CONTINUE"), A("END-EVALUATE"),
                      A("GOBACK.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "EVALUATE TRUE"), B(1, "WHEN A = 1"), B(2, "DISPLAY \"ONE\""),
                      B(1, "WHEN A = 2"), B(1, "WHEN A = 3"), B(2, "DISPLAY \"TWO\""), B(2, "IF B = 1"),
                      B(3, "DISPLAY \"B\""), B(2, "END-IF"), B(1, "WHEN OTHER"), B(2, "CONTINUE"),
                      B(0, "END-EVALUATE"), B(0, "GOBACK.")));
    // Nested EVALUATE inside IF.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("IF X"), A("EVALUATE Y"), A("WHEN 1 DISPLAY 1"),
                      A("END-EVALUATE"), A("END-IF.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "IF X"), B(1, "EVALUATE Y"), B(2, "WHEN 1 DISPLAY 1"),
                      B(1, "END-EVALUATE"), B(0, "END-IF.")));
}

static void TestPerform(void) {
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("PERFORM VARYING I FROM 1 BY 1 UNTIL I > 10"),
                      A("DISPLAY I"), A("END-PERFORM"), A("PERFORM 5 TIMES"), A("ADD 1 TO N"), A("END-PERFORM"),
                      A("PERFORM UNTIL EOF"), A("PERFORM READ-ONE"), A("END-PERFORM"), A("PERFORM"),
                      A("CONTINUE"), A("END-PERFORM"), A("PERFORM P1 THRU P2"), A("STOP RUN.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "PERFORM VARYING I FROM 1 BY 1 UNTIL I > 10"),
                      B(1, "DISPLAY I"), B(0, "END-PERFORM"), B(0, "PERFORM 5 TIMES"), B(1, "ADD 1 TO N"),
                      B(0, "END-PERFORM"), B(0, "PERFORM UNTIL EOF"), B(1, "PERFORM READ-ONE"),
                      B(0, "END-PERFORM"), B(0, "PERFORM"), B(1, "CONTINUE"), B(0, "END-PERFORM"),
                      B(0, "PERFORM P1 THRU P2"), B(0, "STOP RUN.")));
    // PERFORM P UNTIL X: a procedure call (not inline) -- its UNTIL is on the same line, the word after PERFORM is a name.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("PERFORM P1 UNTIL X > 1"), A("DISPLAY X.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "PERFORM P1 UNTIL X > 1"), B(0, "DISPLAY X.")));
    // EXIT PERFORM opens nothing.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("PERFORM FOREVER"), A("IF X"), A("EXIT PERFORM"), A("END-IF"),
                      A("END-PERFORM.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "PERFORM FOREVER"), B(1, "IF X"), B(2, "EXIT PERFORM"),
                      B(1, "END-IF"), B(0, "END-PERFORM.")));
}

static void TestPhrases(void) {
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("READ IN-FILE"), A("AT END"), A("SET EOF TO TRUE"),
                      A("NOT AT END"), A("ADD 1 TO N"), A("END-READ"), A("COMPUTE X = Y / Z"),
                      A("ON SIZE ERROR"), A("MOVE 0 TO X"), A("END-COMPUTE"), A("WRITE R"), A("INVALID KEY"),
                      A("DISPLAY \"BAD\""), A("NOT INVALID KEY"), A("CONTINUE"), A("END-WRITE"),
                      A("CALL \"SUB\" USING X"), A("ON EXCEPTION"), A("DISPLAY \"NO SUB\""), A("END-CALL.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "READ IN-FILE"), B(1, "AT END"), B(2, "SET EOF TO TRUE"),
                      B(1, "NOT AT END"), B(2, "ADD 1 TO N"), B(0, "END-READ"), B(0, "COMPUTE X = Y / Z"),
                      B(1, "ON SIZE ERROR"), B(2, "MOVE 0 TO X"), B(0, "END-COMPUTE"), B(0, "WRITE R"),
                      B(1, "INVALID KEY"), B(2, "DISPLAY \"BAD\""), B(1, "NOT INVALID KEY"), B(2, "CONTINUE"),
                      B(0, "END-WRITE"), B(0, "CALL \"SUB\" USING X"), B(1, "ON EXCEPTION"),
                      B(2, "DISPLAY \"NO SUB\""), B(0, "END-CALL.")));
    // Phrase on the statement's own line; then a plain statement after END-READ.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("READ F AT END"), A("MOVE 1 TO E"), A("END-READ"),
                      A("DISPLAY E.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "READ F AT END"), B(2, "MOVE 1 TO E"), B(0, "END-READ"),
                      B(0, "DISPLAY E.")));
    // A statement with an END- form but no phrase closes when the next verb comes.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("IF X"), A("DISPLAY \"A\""), A("DISPLAY \"B\""), A("END-IF.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "IF X"), B(1, "DISPLAY \"A\""), B(1, "DISPLAY \"B\""),
                      B(0, "END-IF.")));
    // SEARCH ... AT END ... WHEN.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("SEARCH T"), A("AT END"), A("DISPLAY \"NONE\""),
                      A("WHEN T-KEY (IX) = K"), A("DISPLAY \"FOUND\""), A("END-SEARCH.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "SEARCH T"), B(1, "AT END"), B(2, "DISPLAY \"NONE\""),
                      B(1, "WHEN T-KEY (IX) = K"), B(2, "DISPLAY \"FOUND\""), B(0, "END-SEARCH.")));
    // MOVE continued over lines, in the procedure division at least one indent in.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("MOVE A"), A("TO B.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "MOVE A"), B(1, "TO B.")));
    // FUNCTION's name is no verb.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("COMPUTE X ="), A("FUNCTION RANDOM"), A("DISPLAY X.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "COMPUTE X ="), B(1, "FUNCTION RANDOM"), B(0, "DISPLAY X.")));
}

static void TestData(void) {
    CobolFormatOptions plain = COBOL_FORMAT_OPTIONS_DEFAULT;
    plain.align_pic = false;
    EXPECT_FMT_OPTS(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), B(0, "01 WS-REC."), A("05 WS-A PIC X."),
                      A("05 WS-B."), A("10 WS-C PIC 9."), A("88 C-ON VALUE 1."), A("10 WS-D PIC 9."),
                      A("05 WS-E PIC X."), A("77 WS-K PIC 9."), A("78 MAX-N VALUE 10.")),
               Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 WS-REC."), B(0, "05 WS-A PIC X."),
                      B(0, "05 WS-B."), B(1, "10 WS-C PIC 9."), B(2, "88 C-ON VALUE 1."), B(1, "10 WS-D PIC 9."),
                      B(0, "05 WS-E PIC X."), A("77 WS-K PIC 9."), A("78 MAX-N VALUE 10.")),
               plain);
    // Level numbers need not be in steps: depth follows the hierarchy.
    EXPECT_FMT_OPTS(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), A("03 A."), A("07 B PIC X."),
                      A("03 C PIC X."), A("01 S PIC X.")),
               Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), B(0, "03 A."),
                      B(1, "07 B PIC X."), B(0, "03 C PIC X."), A("01 S PIC X.")),
               plain);
    // FD in Area A, its clauses continued; an 88 under an 01.
    EXPECT_FMT_OPTS(Lines(A("DATA DIVISION."), A("FILE SECTION."), B(0, "FD IN-FILE"), B(0, "    RECORD CONTAINS 80."),
                      B(0, "01 IN-REC PIC X(80)."), A("88 IN-EMPTY VALUE SPACES.")),
               Lines(A("DATA DIVISION."), A("FILE SECTION."), A("FD IN-FILE"), A("    RECORD CONTAINS 80."),
                      A("01 IN-REC PIC X(80)."), B(0, "88 IN-EMPTY VALUE SPACES.")),
               plain);
    // An entry continued over lines: the rest keeps its offset.
    EXPECT_FMT_OPTS(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), A("05 X PIC X(10)"),
                      A("   VALUE \"ABC\".")),
               Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), B(0, "05 X PIC X(10)"),
                      B(0, "   VALUE \"ABC\".")),
               plain);
    // PICTURE alignment at column 40 (0-based 39).
    EXPECT_FMT(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), A("05 WS-A PIC X."),
                      A("05 WS-LONGER-NAME   PICTURE 9(4) VALUE 0."), A("05 FILLER PIC X(3) VALUE \"A  B\"."),
                      A("01 WS-NO-PIC VALUE 1 PIC 9.")),
               Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), At(B(0, "05 WS-A"), 39, "PIC X."),
                      At(B(0, "05 WS-LONGER-NAME"), 39, "PICTURE 9(4) VALUE 0."),
                      At(B(0, "05 FILLER"), 39, "PIC X(3) VALUE \"A  B\"."), A("01 WS-NO-PIC VALUE 1 PIC 9.")));
    // A name reaching past column 40: the original gap is kept.
    {
        const char *name = "05 A-VERY-LONG-DATA-NAME-THAT-GOES-ON-AND-ON";
        EXPECT_FMT(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), A(Concat(name, "  PIC X."))),
                   Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), B(0, Concat(name, "  PIC X."))));
    }
    // Alignment that would push past column 72: the gap is kept instead.
    {
        const char *pic = "PIC X(10) VALUE \"0123456789012345678901\".";
        const char *src = Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), A(Concat("05 A ", pic)));
        EXPECT_FMT(src, Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), B(0, Concat("05 A ", pic))));
    }
    // Invalid level number: left alone.
    EXPECT_FMT_OPTS(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("  99 X PIC 9.")),
               Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("  99 X PIC 9.")), plain);
    // Several entries on one line; the level stack sees them all.
    EXPECT_FMT_OPTS(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R. 05 A PIC X."), A("05 B PIC X.")),
               Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R. 05 A PIC X."), B(0, "05 B PIC X.")),
               plain);
    // A copybook of fields (no division header): depth by the hierarchy.
    EXPECT_FMT_OPTS(Lines("       01 CUST-REC.", "       05 CUST-ID PIC 9(5).", "       05 CUST-NAME PIC X(20)."),
               Lines(A("01 CUST-REC."), B(0, "05 CUST-ID PIC 9(5)."), B(0, "05 CUST-NAME PIC X(20).")), plain);
    EXPECT_FMT_OPTS(Lines("           05 CUST-ID PIC 9(5).", "         05 CUST-NAME PIC X(20)."),
               Lines(B(0, "05 CUST-ID PIC 9(5)."), B(0, "05 CUST-NAME PIC X(20).")), plain);
}

static void TestUntouched(void) {
    // Comment lines, sequence numbers and identification areas stay as they are.
    const char *seq = "000100";
    EXPECT_FMT(Lines(Concat(seq, " PROCEDURE DIVISION."), "000200*  A COMMENT   ", "000300 IF X", "000400 DISPLAY X",
                      At("000500 END-IF.", 72, "PROG0001")),
               Lines(Concat(seq, " PROCEDURE DIVISION."), "000200*  A COMMENT   ", "000300     IF X",
                      "000400         DISPLAY X", At("000500     END-IF.", 72, "PROG0001")));
    // A line that would pass column 72 is left as it was.
    {
        const char *longcode = "DISPLAY \"01234567890123456789012345678901234567890123456789012\"";
        const char *src = Lines(A("PROCEDURE DIVISION."), A("IF Y"), A(longcode), A("END-IF."));
        EXPECT_FMT(src, Lines(A("PROCEDURE DIVISION."), B(0, "IF Y"), A(longcode), B(0, "END-IF.")));
    }
    // A line too long to move stays, and so do its continuation lines (relative to it).
    {
        const char *l1 = A("   05 DM-EXPR-VARIABLE-NAME-LENGTH USAGE BINARY-LONG SIGNED VALUE");
        const char *l2 = A("       -1.");
        const char *src = Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("01 R."), l1, l2);
        EXPECT_FMT(src, src);
    }
    // A word running into the identification area: unchanged.
    {
        const char *l = At(A("    DISPLAY \"X\" ABC"), 70, "DEFGHIJ");
        EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), l), Lines(A("PROCEDURE DIVISION."), l));
    }
    // Continued literals: the continued line and the continuation stay put.
    {
        const char *l1 = At(A("  DISPLAY \"ABCDEFGHIJ"), 72, "");
        const char *l2 = "      -    \"KLMNOP\".";
        const char *src = Lines(A("PROCEDURE DIVISION."), A("  MOVE 1 TO X"), l1, l2, A("  DISPLAY Y."));
        EXPECT_FMT(src, Lines(A("PROCEDURE DIVISION."), B(0, "MOVE 1 TO X"), l1, l2, B(0, "DISPLAY Y.")));
    }
    // COPY and REPLACE lines stay; the statements around them are indented.
    EXPECT_FMT_OPTS(Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("    COPY CUSTREC."),
                      A("  REPLACE ==:P:== BY ==WS==."), A("01 :P:-X PIC 9."), A("PROCEDURE DIVISION."),
                      A("IF X"), A("  COPY STMTS."), A("END-IF.")),
               Lines(A("DATA DIVISION."), A("WORKING-STORAGE SECTION."), A("    COPY CUSTREC."),
                      A("  REPLACE ==:P:== BY ==WS==."), A("01 :P:-X PIC 9."), A("PROCEDURE DIVISION."),
                      B(0, "IF X"), A("  COPY STMTS."), B(0, "END-IF.")),
               ((CobolFormatOptions){4, false}));
    // Debugging lines and directives.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), "      D  DISPLAY \"DBG\".", "       >>IF X DEFINED",
                      A("DISPLAY 1."), "       >>END-IF"),
               Lines(A("PROCEDURE DIVISION."), "      D  DISPLAY \"DBG\".", "       >>IF X DEFINED",
                      B(0, "DISPLAY 1."), "       >>END-IF"));
    // Comment entries (AUTHOR. ...) are left alone.
    EXPECT_FMT(Lines(A("IDENTIFICATION DIVISION."), A("PROGRAM-ID. X."), A("AUTHOR."), A("    SOMEBODY."),
                      A("      ELSE.")),
               Lines(A("IDENTIFICATION DIVISION."), A("PROGRAM-ID. X."), A("AUTHOR."), A("    SOMEBODY."),
                      A("      ELSE.")));
    // EXEC SQL blocks.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("EXEC SQL"), A("  SELECT 1"), A("END-EXEC."), A("DISPLAY 1.")),
               Lines(A("PROCEDURE DIVISION."), A("EXEC SQL"), A("  SELECT 1"), A("END-EXEC."), B(0, "DISPLAY 1.")));
    // A tab before the code: left alone.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), "\tDISPLAY 1."), Lines(A("PROCEDURE DIVISION."), "\tDISPLAY 1."));
    // Case is kept, whitespace inside literals too, `*>` comments ride along.
    EXPECT_FMT(Lines(A("procedure division."), A("if x  *> check"), A("display \"a   b\""), A("end-if.")),
               Lines(A("procedure division."), B(0, "if x  *> check"), B(1, "display \"a   b\""), B(0, "end-if.")));
    // Blank lines and trailing whitespace on unchanged lines stay; CRLF and no final newline are kept.
    EXPECT_FMT(Concat(A("PROCEDURE DIVISION."), "\r\n\r\n", A("DISPLAY 1."), "\r\n", A("STOP RUN.")),
               Concat(A("PROCEDURE DIVISION."), "\r\n\r\n", B(0, "DISPLAY 1."), "\r\n", B(0, "STOP RUN.")));
    EXPECT_FMT("", "");
}

static void TestFree(void) {
    EXPECT_FMT(Lines(">>SOURCE FORMAT FREE", "  IDENTIFICATION DIVISION.", " PROGRAM-ID. F.",
                      "      DATA DIVISION.", "WORKING-STORAGE SECTION.", "  01 R.", "05 A PIC X.",
                      "*> a comment", "  PROCEDURE DIVISION.", " MAIN.", "IF A = \"Y\"", "DISPLAY \"YES\"",
                      "ELSE", "DISPLAY \"NO\" *> trailing", "END-IF", "STOP RUN."),
               Lines(">>SOURCE FORMAT FREE", "IDENTIFICATION DIVISION.", "PROGRAM-ID. F.", "DATA DIVISION.",
                      "WORKING-STORAGE SECTION.", "01 R.", At(F(1, "05 A"), 32, "PIC X."), "*> a comment",
                      "PROCEDURE DIVISION.", "MAIN.", F(1, "IF A = \"Y\""), F(2, "DISPLAY \"YES\""), F(1, "ELSE"),
                      F(2, "DISPLAY \"NO\" *> trailing"), F(1, "END-IF"), F(1, "STOP RUN.")));
    // Indent width.
    CobolFormatOptions two = COBOL_FORMAT_OPTIONS_DEFAULT;
    two.indent = 2;
    two.align_pic = false;
    EXPECT_FMT_OPTS(Lines(">>SOURCE FREE", "PROCEDURE DIVISION.", "IF X", "DISPLAY X", "END-IF."),
               Lines(">>SOURCE FREE", "PROCEDURE DIVISION.", "  IF X", "    DISPLAY X", "  END-IF."), two);
    // Free format without a directive (guessed from code in the sequence area).
    EXPECT_FMT(Lines("IDENTIFICATION DIVISION.", "PROGRAM-ID. G.", "PROCEDURE DIVISION.", "DISPLAY \"G\".",
                      "GOBACK."),
               Lines("IDENTIFICATION DIVISION.", "PROGRAM-ID. G.", "PROCEDURE DIVISION.", F(1, "DISPLAY \"G\"."),
                      F(1, "GOBACK.")));
    // Switching format mid-file.
    EXPECT_FMT(Lines(A("PROCEDURE DIVISION."), A("DISPLAY 1"), "       >>SOURCE FORMAT FREE", "DISPLAY 2",
                      ">>SOURCE FORMAT FIXED", A("STOP RUN.")),
               Lines(A("PROCEDURE DIVISION."), B(0, "DISPLAY 1"), "       >>SOURCE FORMAT FREE", F(1, "DISPLAY 2"),
                      ">>SOURCE FORMAT FIXED", B(0, "STOP RUN.")));
    // Free-format continued literal (`-` continuation): kept.
    {
        const char *src = Lines(">>SOURCE FREE", "PROCEDURE DIVISION.", "DISPLAY \"ABC", "-\"DEF\".",
                                       "STOP RUN.");
        EXPECT_FMT(src, Lines(">>SOURCE FREE", "PROCEDURE DIVISION.", "DISPLAY \"ABC", "-\"DEF\".",
                               F(1, "STOP RUN.")));
    }
}

static void TestRefusals(void) {
    // Guessed free but with fixed sequence numbers: unclear, so refused.
    const char *src = Lines("000100 PROCEDURE DIVISION.", "DISPLAY-IT. DISPLAY 1.");
    CobolFormatResult r = cobol_format(sv_from_cstr(src), default_options);
    if (r.ok) {
        // Not refused only when the format is decided as fixed; then nothing may move into the sequence area.
        CHECK(sv_starts_with(str_view(&r.text), SV_LIT("000100")));
    } else {
        CHECK(sv_eq_cstr(str_view(&r.text), src));
        CHECK(r.error_line >= 1);
    }
    str_free(&r.text);
    // Garbage in, no crash, idempotent.
    const char *const inputs[] = {
        "\"", "==", "  END-IF END-IF END-PERFORM.", "IF", "      -", "01",
        "PROCEDURE DIVISION.\nELSE\nWHEN\n.", "       01 X PIC X VALUE \"",
        "\t\t\n\r\n", "*>\n>>",
    };
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); i++) {
        const StrView junk = sv_from_cstr(inputs[i]);
        CobolFormatResult a = cobol_format(junk, default_options);
        if (a.ok) {
            CobolFormatResult b = cobol_format(str_view(&a.text), default_options);
            CHECK(b.ok && sv_eq(str_view(&b.text), str_view(&a.text)));
            str_free(&b.text);
        } else {
            CHECK(sv_eq(str_view(&a.text), junk));
        }
        str_free(&a.text);
    }
}

// The datamunge-style program from the docs: a full round trip through every construct.
static void TestProgram(void) {
    const char *src = Lines(
        "      *> Example", "       IDENTIFICATION DIVISION.", "       PROGRAM-ID. KMDEMO.",
        "       DATA DIVISION.", "       WORKING-STORAGE SECTION.", "       01 WS-K PIC 9(4) VALUE 0.",
        "       01 WS-REC.", "         05 WS-A PIC X(10).", "           88 WS-A-EMPTY VALUE SPACES.",
        "       PROCEDURE DIVISION.", "       MAIN-PARA.", "           PERFORM VARYING WS-K FROM 1 BY 1",
        "               UNTIL WS-K > 3", "             IF WS-K = 2", "           DISPLAY \"TWO\"",
        "             END-IF", "           END-PERFORM", "           STOP RUN.", "       CLEANUP.",
        "           EXIT.", "       END PROGRAM KMDEMO.");
    const char *want = Lines(
        "      *> Example", A("IDENTIFICATION DIVISION."), A("PROGRAM-ID. KMDEMO."), A("DATA DIVISION."),
        A("WORKING-STORAGE SECTION."), At(A("01 WS-K"), 39, "PIC 9(4) VALUE 0."), A("01 WS-REC."),
        At(B(0, "05 WS-A"), 39, "PIC X(10)."), B(1, "88 WS-A-EMPTY VALUE SPACES."), A("PROCEDURE DIVISION."),
        A("MAIN-PARA."), B(0, "PERFORM VARYING WS-K FROM 1 BY 1"), B(0, "    UNTIL WS-K > 3"), B(1, "IF WS-K = 2"),
        B(2, "DISPLAY \"TWO\""), B(1, "END-IF"), B(0, "END-PERFORM"), B(0, "STOP RUN."), A("CLEANUP."),
        B(0, "EXIT."), A("END PROGRAM KMDEMO."));
    EXPECT_FMT(src, want);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--format") == 0) return FormatFiles(argc, argv);
    arena_init(&test_strings);
    TestDivisions();
    TestIf();
    TestEvaluate();
    TestPerform();
    TestPhrases();
    TestData();
    TestUntouched();
    TestFree();
    TestRefusals();
    TestProgram();
    arena_free(&test_strings);
    printf("mep-cobol-format-test: %d checks passed\n", g_checks);
    return 0;
}
