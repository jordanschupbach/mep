#ifndef MEP_TEX_RUNTIME_H
#define MEP_TEX_RUNTIME_H

// The hand-written ground the generated engine (src/tex/gen/, made from
// tex.web by tools/web2c) stands on: what tex.web's Pascal took from its
// compiler and operating system. The memory word and its parts, arrays
// with Pascal bounds, Pascal's three kinds of file, and the handful of
// Pascal built-ins the translation maps to functions.
//
// Everything here is shaped by what the translated code does with it, so
// each piece keeps Pascal's meaning rather than C's: a file's buffer
// variable (`f^`, the field `cur`) holds the element at the current
// position, `round` rounds halves away from zero, an array is indexed
// from its own lower bound.

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "base/array.h"
#include "base/str.h"
#include "tex/tex_pdf_state.h"

#ifdef __cplusplus
extern "C" {
#endif

// --- The memory word ---------------------------------------------------------------
//
// tex.web's variant records, laid out as web2c lays them out: eight bytes,
// a halfword `rh` sharing its word with either another halfword `lh` or two
// quarterwords `b0`/`b1`; four quarterwords; one integer; one glue ratio
// (a double, as in TeX Live, so glue is set to the same rounding).

// The anonymous struct is C11; in C++ (a header check compiling this as
// C++) it is an extension.
#if defined(__cplusplus) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
typedef struct TexTwoHalves {
    int32_t rh;
    union {
        int32_t lh;
        struct {
            uint16_t b0;
            uint16_t b1;
        };
    };
} TexTwoHalves;
#if defined(__cplusplus) && (defined(__GNUC__) || defined(__clang__))
#pragma GCC diagnostic pop
#endif

typedef struct TexFourQuarters {
    uint16_t b0;
    uint16_t b1;
    uint16_t b2;
    uint16_t b3;
} TexFourQuarters;

typedef union TexMemoryWord {
    int32_t int_;  // Pascal's `int` field (also `sc`, a scaled value)
    double gr;
    TexTwoHalves hh;
    TexFourQuarters qqqq;
} TexMemoryWord;

#ifndef __cplusplus
_Static_assert(sizeof(TexMemoryWord) == 8, "a memory word is eight bytes");
#endif

// --- Arrays ----------------------------------------------------------------------------
//
// A Pascal array is a pointer to its first element; `a[lo..hi]` is
// a[(i) - lo]. The generated code spells that out; hand-written code
// writes TEX_AT(E, mem, p), which finds the array's lower bound in the
// TEX_LO_<name> macro tex_gen.h defines for each.

#define TEX_AT(E, a, i) ((E)->a[(i) - TEX_LO_##a(E)])

/** @brief Room for the index range lo..hi (inclusive) of `elem`-byte elements, zero-filled. */
void *tex_array_alloc(int64_t lo, int64_t hi, size_t elem);

/** @brief Pascal's assignment of a string constant to a `packed array of char` of `n` elements. */
void tex_pset(uint8_t *a, int64_t n, const char *s);

// --- Files -------------------------------------------------------------------------------

/**
 * @brief A Pascal text file: the terminal, the log, \input and \openin files, \write streams.
 * A zeroed one is closed.
 */
typedef struct TexAlphaFile {
    FILE *f;
    bool owns;
    bool from_lines;  // a \scantokens pseudo-file: `lines`, each exactly as given
    StrList lines;
    size_t line;
    size_t pos;
} TexAlphaFile;

bool tex_alpha_open_read(TexAlphaFile *f, const char *path);
bool tex_alpha_open_write(TexAlphaFile *f, const char *path);
/** @brief Reads the given lines (taken over: `lines` is left empty). */
void tex_alpha_open_lines(TexAlphaFile *f, StrList *lines);
void tex_alpha_open_stdin(TexAlphaFile *f);
void tex_alpha_open_stdout(TexAlphaFile *f);
void tex_alpha_close(TexAlphaFile *f);
bool tex_alpha_is_open(const TexAlphaFile *f);
/** @brief Whether nothing at all is left to read. */
bool tex_alpha_at_eof(TexAlphaFile *f);
/**
 * @brief The next character of the current line, or -1 at its end (the line
 * terminator -- LF, CR LF or CR -- is consumed; end of file also ends a line).
 */
int tex_alpha_next_char(TexAlphaFile *f);
void tex_alpha_write_str(TexAlphaFile *f, const char *s);
void tex_alpha_write_char(TexAlphaFile *f, uint8_t c);
void tex_alpha_write_int(TexAlphaFile *f, int32_t n);
void tex_alpha_write_real(TexAlphaFile *f, double d);
void tex_alpha_write_ln(TexAlphaFile *f);
void tex_alpha_flush(TexAlphaFile *f);

/**
 * @brief A Pascal file of bytes: font metric files (read) and the DVI file (written).
 */
typedef struct TexByteFile {
    uint8_t *data;
    size_t len;
    size_t pos;
    uint8_t cur;  // Pascal's `f^`: the byte at the current position (0 at the end)
    FILE *out;
} TexByteFile;

bool tex_byte_open_read(TexByteFile *f, const char *path);
bool tex_byte_open_write(TexByteFile *f, const char *path);
void tex_byte_close(TexByteFile *f);
void tex_byte_get(TexByteFile *f);
bool tex_byte_eof(const TexByteFile *f);
void tex_byte_write(TexByteFile *f, int32_t byte);

typedef ARRAY(TexMemoryWord) TexWordArray;

/**
 * @brief A Pascal file of memory words: the format file, dumped and undumped.
 */
typedef struct TexWordFile {
    TexMemoryWord *words;
    size_t len;
    size_t pos;
    TexMemoryWord cur;  // Pascal's `f^`: on input the current word, on output the word `put` writes next
    TexWordArray pending;
    FILE *out;
} TexWordFile;

bool tex_word_open_read(TexWordFile *f, const char *path);
bool tex_word_open_write(TexWordFile *f, const char *path);
void tex_word_close(TexWordFile *f);
void tex_word_get(TexWordFile *f);
void tex_word_put(TexWordFile *f);
bool tex_word_eof(const TexWordFile *f);

// --- Pascal built-ins ------------------------------------------------------------------

int32_t tex_iabs(int32_t x);
/** @brief Pascal's abs: an integer's or a real's, as the argument is. */
#define tex_pabs(x) _Generic((x), double: fabs, default: tex_iabs)(x)
bool tex_podd(int32_t x);
/** @brief Pascal's round: halves away from zero. */
int32_t tex_pround(double x);

// The pool strings the translation collected (tex_pool.c), numbered from 256.
extern const int tex_pool_string_count;
extern const char *const tex_pool_strings[];

typedef struct TexResolver TexResolver;

/**
 * @brief What the engine is asked to do: set by the caller before tex_run.
 * tex_engine_options_init gives the defaults; tex_engine_options_free frees.
 */
typedef struct TexEngineOptions {
    bool ini;                 // INITEX: build tables (and \dump a format) from scratch
    Str first_line;           // the command line: TeX's first line of input
    Str output_dir;           // where the log, DVI/PDF and \openout files go ("" = cwd)
    StrList format_dirs;      // where .fmt files are looked for and dumped
    Str format;               // the format to load (as `&name` on the first line would), "" = none
    bool printable_8bit;      // cp227.tcx: 128-255 and HT/LF/VT print as themselves (default true)
    bool quiet;               // print nothing on the terminal (the log still has it all)
    int interaction;          // -1: as the format says; else batch(0)..errorstop(3)
    // Capacities (0 = default).
    int64_t main_memory;
    int64_t pool_size;
    int64_t max_strings;
    int64_t font_mem_size;
    int64_t buf_size;
    int64_t save_size;
    int64_t stack_size;
    int64_t trie_size;
    int64_t error_line, half_error_line, max_print_line;
    int64_t source_date_epoch;  // fixed date and time, as SOURCE_DATE_EPOCH (-1 = now)
} TexEngineOptions;

void tex_engine_options_init(TexEngineOptions *o);
void tex_engine_options_free(TexEngineOptions *o);

/** @brief The engine: tex.web's globals (tex/gen/tex_gen.h) and the hand-written state beside them. */
typedef struct TexEngine TexEngine;

/** @brief A new engine with default options, its resolver unset. */
TexEngine *tex_engine_new(void);
void tex_engine_free(TexEngine *E);
TexEngineOptions *tex_engine_options(TexEngine *E);
/** @brief The resolver the engine finds files with (not owned; NULL: names are paths). */
void tex_engine_set_resolver(TexEngine *E, TexResolver *r);
/** @brief Runs the job: capacities, arrays, then tex.web's main program. Returns an exit status. */
int tex_run(TexEngine *E);

#ifdef __cplusplus
}
#endif

#endif
