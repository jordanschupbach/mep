// Emacs-style syntax scanning for the Common Lisp indentation engine.
#include "lisp_format_scan.h"

#include "lisp_format_lex.h"

typedef struct ScanLevel {
    long previous, current;
} ScanLevel;

long lisp_scan_size(LispScanText text) {
    return (long)(text.prefix.len + text.suffix.len);
}

unsigned char lisp_scan_at(LispScanText text, long pos) {
    if (pos < 0) return 0;
    size_t offset = (size_t)pos;
    if (offset < text.prefix.len) return (unsigned char)text.prefix.ptr[offset];
    offset -= text.prefix.len;
    return offset < text.suffix.len ? (unsigned char)text.suffix.ptr[offset] : 0;
}

long lisp_scan_bol(LispScanText text, long pos) {
    while (pos > 0 && lisp_scan_at(text, pos - 1) != '\n') --pos;
    return pos;
}

long lisp_scan_eol(LispScanText text, long pos) {
    const long end = lisp_scan_size(text);
    while (pos < end && lisp_scan_at(text, pos) != '\n') ++pos;
    return pos;
}

LispScanState lisp_scan_state_copy(const LispScanState *source) {
    LispScanState copy = *source;
    copy.opens.items = NULL;
    copy.opens.cap = 0;
    if (source->opens.len) {
        array_reserve(&copy.opens, source->opens.len);
        memcpy(copy.opens.items, source->opens.items, source->opens.len * sizeof(long));
    }
    return copy;
}

void lisp_scan_state_free(LispScanState *state) {
    array_free(&state->opens);
    *state = (LispScanState)LISP_SCAN_STATE_INIT;
}

void lisp_scan_prepend_opens(LispScanState *state, const LispScanState *outer) {
    if (!outer->opens.len) return;
    size_t count = outer->opens.len;
    array_reserve(&state->opens, state->opens.len + count);
    memmove(state->opens.items + count, state->opens.items, state->opens.len * sizeof(long));
    memcpy(state->opens.items, outer->opens.items, count * sizeof(long));
    state->opens.len += count;
}

LispScanSyntax lisp_scan_syntax(unsigned char c) {
    switch (c) {
        case ' ':
        case '\t':
        case '\f': return LISP_SCAN_WS;
        case '\n': return LISP_SCAN_END_COMMENT;
        case '(': return LISP_SCAN_OPEN;
        case ')': return LISP_SCAN_CLOSE;
        case '"':
        case '|': return LISP_SCAN_STRING;
        case '\\': return LISP_SCAN_ESCAPE;
        case ';': return LISP_SCAN_COMMENT;
        case '\'':
        case '`':
        case ',':
        case '#': return LISP_SCAN_QUOTE;
        default: break;
    }
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || lisp_format_is_digit((char)(c)) || c >= 0x80) {
        return LISP_SCAN_WORD;
    }
    return LISP_SCAN_SYMBOL;
}

bool lisp_scan_is_word_or_symbol(unsigned char c) {
    const LispScanSyntax k = lisp_scan_syntax(c);
    return k == LISP_SCAN_WORD || k == LISP_SCAN_SYMBOL;
}

char lisp_scan_lower(unsigned char c) { return (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); }

// The East Asian wide ranges Emacs's `char-width' gives two columns.
static bool is_wide(unsigned cp) {
    return (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) ||
           (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
           (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1F64F) ||
           (cp >= 0x1F900 && cp <= 0x1F9FF) || (cp >= 0x20000 && cp <= 0x3FFFD);
}

int lisp_scan_column(LispScanText text, long p) {
    int col = 0;
    for (long q = lisp_scan_bol(text, p); q < p;) {
        const unsigned char c = lisp_scan_at(text, q);
        if (c == '\t') {
            col = (col / 8 + 1) * 8;
            q++;
        } else if (c < 0x20 || c == 0x7f) {
            col += 2;
            q++;
        } else if (c < 0x80) {
            col++;
            q++;
        } else {
            const size_t len = lisp_format_utf8_width(c);
            unsigned cp = len == 2 ? c & 0x1F : len == 3 ? c & 0x0F : len == 4 ? c & 0x07 : c;
            bool valid = len > 1;
            for (size_t k = 1; k < len; k++) {
                const unsigned char cc = lisp_scan_at(text, q + (long)(k));
                if ((cc & 0xC0) != 0x80) valid = false;
                cp = (cp << 6) | (cc & 0x3F);
            }
            if (!valid) {
                col += 4;  // a raw byte shows as \351
                q++;
                continue;
            }
            col += is_wide(cp) ? 2 : 1;
            q += (long)(len);
        }
    }
    return col;
}

/** @brief `parse-partial-sexp' (scan_sexps_forward) from `from' to `to', optionally resuming `old'. */
LispScanStop lisp_scan_parse(LispScanText text, long from, long to, int target, bool stopbefore,
                             const LispScanState *old, bool stop_string_end) {
    LispScanState s = LISP_SCAN_STATE_INIT;
    if (old) s = lisp_scan_state_copy(old);
    ARRAY(ScanLevel) levels = {0};
    array_push(&levels, ((ScanLevel){-1, -1}));
    for (size_t i = 0; i < s.opens.len; ++i) {
        array_last(&levels).current = s.opens.items[i];
        array_push(&levels, ((ScanLevel){-1, -1}));
    }
    long p = from;
    for (;;) {
        if (s.instr) {
            while (p < to) {
                const unsigned char c = lisp_scan_at(text, p);
                if (c == (unsigned char)(s.instr)) break;
                p += c == '\\' ? 2 : 1;
            }
            if (p >= to) {
                if (p > to) p = to;
                goto done;
            }
            p++;
            s.instr = 0;
            array_last(&levels).previous = array_last(&levels).current;
            if (stop_string_end) goto done;
            continue;
        }
        if (s.comment > 0) {
            while (p < to) {
                if (lisp_scan_at(text, p) == '|' && p + 1 < to && lisp_scan_at(text, p + 1) == '#') {
                    p += 2;
                    if (--s.comment == 0) break;
                } else if (lisp_scan_at(text, p) == '#' && p + 1 < to && lisp_scan_at(text, p + 1) == '|') {
                    p += 2;
                    s.comment++;
                } else {
                    p++;
                }
            }
            if (s.comment > 0) goto done;
            continue;
        }
        if (s.comment < 0) {
            while (p < to && lisp_scan_at(text, p) != '\n') p++;
            if (p >= to) goto done;
            p++;
            s.comment = 0;
            continue;
        }
        if (p >= to) goto done;
        const unsigned char c = lisp_scan_at(text, p);
        if (c == '#' && p + 1 < to && lisp_scan_at(text, p + 1) == '|') {
            s.comment = 1;
            s.comstr = p;
            p += 2;
            continue;
        }
        if (c == '@') {  // the prefix flag: never starts anything
            p++;
            continue;
        }
        switch (lisp_scan_syntax(c)) {
            case LISP_SCAN_WS:
            case LISP_SCAN_END_COMMENT:
            case LISP_SCAN_QUOTE: p++; break;
            case LISP_SCAN_COMMENT:
                s.comment = -1;
                s.comstr = p;
                p++;
                break;
            case LISP_SCAN_ESCAPE:
            case LISP_SCAN_WORD:
            case LISP_SCAN_SYMBOL: {
                if (stopbefore) goto done;
                array_last(&levels).current = p;
                if (lisp_scan_syntax(c) == LISP_SCAN_ESCAPE) p++;
                p++;
                while (p < to) {
                    const LispScanSyntax k = lisp_scan_syntax(lisp_scan_at(text, p));
                    if (k == LISP_SCAN_ESCAPE) {
                        p += 2;
                    } else if (k == LISP_SCAN_WORD || k == LISP_SCAN_SYMBOL || k == LISP_SCAN_QUOTE) {
                        p++;
                    } else {
                        break;
                    }
                }
                if (p > to) p = to;
                array_last(&levels).previous = array_last(&levels).current;
                break;
            }
            case LISP_SCAN_OPEN:
                if (stopbefore) goto done;
                s.depth++;
                array_last(&levels).current = p;
                array_push(&s.opens, p);
                array_push(&levels, ((ScanLevel){-1, -1}));
                p++;
                if (target == s.depth) goto done;
                break;
            case LISP_SCAN_CLOSE:
                s.depth--;
                if (levels.len > 1) {
                    --levels.len;
                    --s.opens.len;
                }
                array_last(&levels).previous = array_last(&levels).current;
                p++;
                if (target == s.depth) goto done;
                break;
            case LISP_SCAN_STRING:
                if (stopbefore) goto done;
                s.comstr = p;
                array_last(&levels).current = p;
                s.instr = (char)(c);
                p++;
                break;
        }
    }
done:
    s.inner = s.opens.len ? array_last(&s.opens) : -1;
    s.last = array_last(&levels).previous;
    array_free(&levels);
    return (LispScanStop){s, p};
}

/** @brief `forward-sexp' (scan_lists): where the next sexp ends; -1 where Emacs signals a scan error. */
long lisp_scan_forward_sexp(LispScanText text, long p) {
    const long n = lisp_scan_size(text);
    int depth = 0;
    while (p < n) {
        const unsigned char c = lisp_scan_at(text, p);
        if (c == '#' && p + 1 < n && lisp_scan_at(text, p + 1) == '|') {
            int nest = 1;
            p += 2;
            while (p < n && nest > 0) {
                if (lisp_scan_at(text, p) == '|' && p + 1 < n && lisp_scan_at(text, p + 1) == '#') {
                    nest--;
                    p += 2;
                } else if (lisp_scan_at(text, p) == '#' && p + 1 < n && lisp_scan_at(text, p + 1) == '|') {
                    nest++;
                    p += 2;
                } else {
                    p++;
                }
            }
            if (nest > 0) return depth == 0 ? n : -1;
            continue;
        }
        p++;
        if (c == '@') continue;
        switch (lisp_scan_syntax(c)) {
            case LISP_SCAN_ESCAPE:
            case LISP_SCAN_WORD:
            case LISP_SCAN_SYMBOL:
                if (c == '\\') {
                    if (p >= n) return -1;
                    p++;
                }
                if (depth) break;
                while (p < n) {
                    const LispScanSyntax k = lisp_scan_syntax(lisp_scan_at(text, p));
                    if (k == LISP_SCAN_ESCAPE) {
                        p++;
                        if (p >= n) return -1;
                        p++;
                    } else if (k == LISP_SCAN_WORD || k == LISP_SCAN_SYMBOL || k == LISP_SCAN_QUOTE) {
                        p++;
                    } else {
                        break;
                    }
                }
                return p;
            case LISP_SCAN_COMMENT:
                while (p < n && lisp_scan_at(text, p) != '\n') p++;
                if (p >= n) return depth == 0 ? n : -1;
                p++;
                break;
            case LISP_SCAN_OPEN: depth++; break;
            case LISP_SCAN_CLOSE:
                depth--;
                if (depth == 0) return p;
                if (depth < 0) return -1;
                break;
            case LISP_SCAN_STRING:
                for (;;) {
                    if (p >= n) return -1;
                    const unsigned char d = lisp_scan_at(text, p);
                    if (d == c) break;
                    p += d == '\\' ? 2 : 1;
                }
                p++;
                if (depth == 0) return p;
                break;
            default: break;
        }
    }
    return depth == 0 ? n : -1;
}

