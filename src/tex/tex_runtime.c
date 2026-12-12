#include "tex/tex_runtime.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

// --- Arrays ------------------------------------------------------------------------------

void *tex_array_alloc(int64_t lo, int64_t hi, size_t elem) {
    const size_t n = hi >= lo ? (size_t)(hi - lo + 1) : 0;
    return xcalloc(n > 0 ? n : 1, elem);
}

void tex_pset(uint8_t *a, int64_t n, const char *s) {
    for (int64_t i = 0; s[i] != 0 && i < n; i++) a[i] = (uint8_t)s[i];
}

// --- TexAlphaFile ------------------------------------------------------------------------

bool tex_alpha_open_read(TexAlphaFile *f, const char *path) {
    tex_alpha_close(f);
    f->f = fopen(path, "rb");
    f->owns = f->f != NULL;
    return f->f != NULL;
}

bool tex_alpha_open_write(TexAlphaFile *f, const char *path) {
    tex_alpha_close(f);
    f->f = fopen(path, "wb");
    f->owns = f->f != NULL;
    return f->f != NULL;
}

void tex_alpha_open_lines(TexAlphaFile *f, StrList *lines) {
    tex_alpha_close(f);
    f->lines = *lines;
    lines->items = NULL;
    lines->len = lines->cap = 0;
    f->line = 0;
    f->pos = 0;
    f->from_lines = true;
}

void tex_alpha_open_stdin(TexAlphaFile *f) {
    tex_alpha_close(f);
    f->f = stdin;
    f->owns = false;
}

void tex_alpha_open_stdout(TexAlphaFile *f) {
    tex_alpha_close(f);
    f->f = stdout;
    f->owns = false;
}

void tex_alpha_close(TexAlphaFile *f) {
    if (f->f && f->owns) fclose(f->f);
    f->f = NULL;
    f->owns = false;
    f->pos = 0;
    f->from_lines = false;
    strlist_free(&f->lines);
    f->line = 0;
}

bool tex_alpha_is_open(const TexAlphaFile *f) { return f->f != NULL || f->from_lines; }

static int alpha_getc(TexAlphaFile *f) { return f->f ? getc(f->f) : EOF; }

static void alpha_ungetc(TexAlphaFile *f, int c) {
    if (c == EOF) return;
    if (f->f) ungetc(c, f->f);
}

bool tex_alpha_at_eof(TexAlphaFile *f) {
    if (f->from_lines) return f->line >= f->lines.len;
    const int c = alpha_getc(f);
    if (c == EOF) return true;
    alpha_ungetc(f, c);
    return false;
}

int tex_alpha_next_char(TexAlphaFile *f) {
    if (f->from_lines) {
        if (f->line >= f->lines.len) return -1;
        const Str *l = &f->lines.items[f->line];
        if (f->pos < l->len) return (unsigned char)l->ptr[f->pos++];
        ++f->line;
        f->pos = 0;
        return -1;
    }
    const int c = alpha_getc(f);
    if (c == EOF || c == '\n') return -1;
    if (c == '\r') {
        const int d = alpha_getc(f);
        if (d != '\n') alpha_ungetc(f, d);
        return -1;
    }
    return c;
}

void tex_alpha_write_str(TexAlphaFile *f, const char *s) {
    if (f->f) fputs(s, f->f);
}

void tex_alpha_write_char(TexAlphaFile *f, uint8_t c) {
    if (f->f) fputc(c, f->f);
}

void tex_alpha_write_int(TexAlphaFile *f, int32_t n) {
    char buf[16];
    snprintf(buf, sizeof buf, "%" PRId32, n);
    tex_alpha_write_str(f, buf);
}

void tex_alpha_write_real(TexAlphaFile *f, double d) {
    char buf[64];
    snprintf(buf, sizeof buf, "%g", d);
    tex_alpha_write_str(f, buf);
}

void tex_alpha_write_ln(TexAlphaFile *f) {
    if (f->f) fputc('\n', f->f);
}

void tex_alpha_flush(TexAlphaFile *f) {
    if (f->f) fflush(f->f);
}

// --- TexByteFile -------------------------------------------------------------------------

bool tex_byte_open_read(TexByteFile *f, const char *path) {
    tex_byte_close(f);
    FILE *in = fopen(path, "rb");
    if (!in) return false;
    Str data = STR_INIT;
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, in)) > 0) str_append_n(&data, chunk, n);
    fclose(in);
    f->len = data.len;
    f->data = (uint8_t *)str_take(&data);
    f->pos = 0;
    f->cur = f->len == 0 ? 0 : f->data[0];
    return true;
}

bool tex_byte_open_write(TexByteFile *f, const char *path) {
    tex_byte_close(f);
    f->out = fopen(path, "wb");
    return f->out != NULL;
}

void tex_byte_close(TexByteFile *f) {
    if (f->out) fclose(f->out);
    f->out = NULL;
    free(f->data);
    f->data = NULL;
    f->len = 0;
    f->pos = 0;
    f->cur = 0;
}

void tex_byte_get(TexByteFile *f) {
    if (f->pos < f->len) ++f->pos;
    f->cur = f->pos < f->len ? f->data[f->pos] : 0;
}

bool tex_byte_eof(const TexByteFile *f) { return f->pos >= f->len; }

void tex_byte_write(TexByteFile *f, int32_t byte) {
    if (f->out) fputc(byte & 0xff, f->out);
}

// --- TexWordFile -------------------------------------------------------------------------

bool tex_word_open_read(TexWordFile *f, const char *path) {
    tex_word_close(f);
    FILE *in = fopen(path, "rb");
    if (!in) return false;
    TexWordArray words = ARRAY_INIT;
    TexMemoryWord chunk[8192];
    size_t n;
    while ((n = fread(chunk, sizeof(TexMemoryWord), 8192, in)) > 0) {
        array_reserve(&words, words.len + n);
        memcpy(words.items + words.len, chunk, n * sizeof(TexMemoryWord));
        words.len += n;
    }
    fclose(in);
    f->words = words.items;
    f->len = words.len;
    f->pos = 0;
    if (f->len == 0) memset(&f->cur, 0, sizeof f->cur);
    else f->cur = f->words[0];
    return true;
}

bool tex_word_open_write(TexWordFile *f, const char *path) {
    tex_word_close(f);
    f->out = fopen(path, "wb");
    return f->out != NULL;
}

void tex_word_close(TexWordFile *f) {
    if (f->out) {
        if (f->pending.len > 0) fwrite(f->pending.items, sizeof(TexMemoryWord), f->pending.len, f->out);
        fclose(f->out);
    }
    f->out = NULL;
    array_free(&f->pending);
    free(f->words);
    f->words = NULL;
    f->len = 0;
    f->pos = 0;
}

void tex_word_get(TexWordFile *f) {
    if (f->pos < f->len) ++f->pos;
    if (f->pos < f->len) f->cur = f->words[f->pos];
    else memset(&f->cur, 0, sizeof f->cur);
}

void tex_word_put(TexWordFile *f) {
    array_push(&f->pending, f->cur);
    if (f->pending.len >= 65536) {
        fwrite(f->pending.items, sizeof(TexMemoryWord), f->pending.len, f->out);
        array_clear(&f->pending);
    }
}

bool tex_word_eof(const TexWordFile *f) { return f->pos >= f->len; }

// --- Pascal built-ins ------------------------------------------------------------------

int32_t tex_iabs(int32_t x) { return x < 0 ? -x : x; }

bool tex_podd(int32_t x) { return (x & 1) != 0; }

int32_t tex_pround(double x) { return (int32_t)lround(x); }

// --- Options -----------------------------------------------------------------------------

void tex_engine_options_init(TexEngineOptions *o) {
    memset(o, 0, sizeof *o);
    o->printable_8bit = true;
    o->interaction = -1;
    o->source_date_epoch = -1;
}

void tex_engine_options_free(TexEngineOptions *o) {
    str_free(&o->first_line);
    str_free(&o->output_dir);
    strlist_free(&o->format_dirs);
    str_free(&o->format);
}
