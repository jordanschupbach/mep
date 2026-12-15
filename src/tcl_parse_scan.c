// Tcl's parser: see tcl_parse.h.
//
// A port of Tcl 8.6.16's generic/tclParse.c, generic/tclCompExpr.c
// (ParseExpr, ParseLexeme), generic/tclStrToD.c (TclParseNumber's scanner)
// and generic/tclUtil.c (TclFindElement), which carry this notice:
//
// This software is copyrighted by the Regents of the University of
// California, Sun Microsystems, Inc., Scriptics Corporation, ActiveState
// Corporation and other parties.  The following terms apply to all files
// associated with the software unless explicitly disclaimed in
// individual files.
//
// The authors hereby grant permission to use, copy, modify, distribute,
// and license this software and its documentation for any purpose, provided
// that existing copyright notices are retained in all copies and that this
// notice is included verbatim in any distributions. No written agreement,
// license, or royalty fee is required for any of the authorized uses.
// Modifications to this software may be copyrighted by their authors
// and need not follow the licensing terms described here, provided that
// the new terms are clearly indicated on the first page of each file where
// they apply.
//
// IN NO EVENT SHALL THE AUTHORS OR DISTRIBUTORS BE LIABLE TO ANY PARTY
// FOR DIRECT, INDIRECT, SPECIAL, INCIDENTAL, OR CONSEQUENTIAL DAMAGES
// ARISING OUT OF THE USE OF THIS SOFTWARE, ITS DOCUMENTATION, OR ANY
// DERIVATIVES THEREOF, EVEN IF THE AUTHORS HAVE BEEN ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// THE AUTHORS AND DISTRIBUTORS SPECIFICALLY DISCLAIM ANY WARRANTIES,
// INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE, AND NON-INFRINGEMENT.  THIS SOFTWARE
// IS PROVIDED ON AN "AS IS" BASIS, AND THE AUTHORS AND DISTRIBUTORS HAVE
// NO OBLIGATION TO PROVIDE MAINTENANCE, SUPPORT, UPDATES, ENHANCEMENTS, OR
// MODIFICATIONS.
//
// GOVERNMENT USE: If you are acquiring this software on behalf of the
// U.S. government, the Government shall have only "Restricted Rights"
// in the software and related documentation as defined in the Federal
// Acquisition Regulations (FARs) in Clause 52.227.19 (c) (2).  If you
// are acquiring the software on behalf of the Department of Defense, the
// software shall be classified as "Commercial Computer Software" and the
// Government shall have only "Restricted Rights" as defined in Clause
// 252.227-7014 (b) (3) of DFARs.  Notwithstanding the foregoing, the
// authors grant the U.S. Government and others acting in its behalf
// permission to use and distribute the software in accordance with the
// terms specified in this license.
#include "tcl_parse_scan.h"

#include <ctype.h>

static char byte_at(StrView text, int end, int i) {
    return i >= 0 && i < end ? text.ptr[i] : '\0';
}

static int parse_hex(StrView text, int end, int src, int numBytes, int *result) {
    int r = 0, q = src;
    while (numBytes--) {
        const unsigned char d = (unsigned char)(byte_at(text, end, q));
        if (!isxdigit(d) || r > 0x10FFF) break;
        ++q;
        r <<= 4;
        if (d >= 'a') r |= 10 + d - 'a';
        else if (d >= 'A') r |= 10 + d - 'A';
        else r |= d - '0';
    }
    *result = r;
    return q - src;
}

static void append_utf8(Str *out, int c) {
    if (!out) return;
    const unsigned u = (unsigned)c;
    if (u < 0x80) {
        str_push(out, (char)(u));
    } else if (u < 0x800) {
        str_push(out, (char)(0xC0 | (u >> 6)));
        str_push(out, (char)(0x80 | (u & 0x3F)));
    } else if (u < 0x10000) {
        str_push(out, (char)(0xE0 | (u >> 12)));
        str_push(out, (char)(0x80 | ((u >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (u & 0x3F)));
    } else {
        str_push(out, (char)(0xF0 | (u >> 18)));
        str_push(out, (char)(0x80 | ((u >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((u >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (u & 0x3F)));
    }
}

int tcl_parse_utf8_len(unsigned char c) {
    if (c < 0xC0) return 1;
    if (c < 0xE0) return 2;
    if (c < 0xF0) return 3;
    if (c < 0xF8) return 4;
    return 1;
}

// TclParseBackslash: the number of bytes read; the value goes to *out.
int tcl_parse_backslash(StrView text, int end, int src, int numBytes, Str *out) {
    if (numBytes == 0) return 0;
    if (numBytes == 1) {
        if (out) str_push(out, '\\');
        return 1;
    }
    int q = src + 1;
    int count = 2;
    int result = 0;
    const char c = byte_at(text, end, q);
    switch (c) {
    case 'a': result = 0x7; break;
    case 'b': result = 0x8; break;
    case 'f': result = 0xC; break;
    case 'n': result = 0xA; break;
    case 'r': result = 0xD; break;
    case 't': result = 0x9; break;
    case 'v': result = 0xB; break;
    case 'x':
        count += parse_hex(text, end, q + 1, (numBytes > 3) ? 2 : numBytes - 2, &result);
        if (count == 2) result = 'x';
        else result &= 0xFF;
        break;
    case 'u':
        count += parse_hex(text, end, q + 1, (numBytes > 5) ? 4 : numBytes - 2, &result);
        if (count == 2) {
            result = 'u';
        } else if (((result & 0xFC00) == 0xD800) && (count == 6) && byte_at(text, end, q + 5) == '\\' && byte_at(text, end, q + 6) == 'u' &&
                   numBytes >= 10) {
            int low = 0;
            const int count2 = parse_hex(text, end, q + 7, 4, &low);
            if (count2 == 4 && (low & 0xFC00) == 0xDC00) {
                result = ((result & 0x3FF) << 10 | (low & 0x3FF)) + 0x10000;
                count += count2 + 2;
            }
        }
        break;
    case 'U':
        count += parse_hex(text, end, q + 1, (numBytes > 9) ? 8 : numBytes - 2, &result);
        if (count == 2) result = 'U';
        else if ((result & ~0x7FF) == 0xD800) result = 0xFFFD;
        break;
    case '\n':
        count--;
        do {
            q++;
            count++;
        } while (count < numBytes && (byte_at(text, end, q) == ' ' || byte_at(text, end, q) == '\t'));
        result = ' ';
        break;
    case '\0':
        result = '\\';
        count = 1;
        break;
    default:
        if (c >= '0' && c <= '7') {
            result = c - '0';
            q++;
            if (numBytes == 2 || !(byte_at(text, end, q) >= '0' && byte_at(text, end, q) <= '7')) break;
            count = 3;
            result = (result << 3) + (byte_at(text, end, q) - '0');
            q++;
            if (numBytes == 3 || !(byte_at(text, end, q) >= '0' && byte_at(text, end, q) <= '7') || result >= 0x20) break;
            count = 4;
            result = ((result << 3) + (byte_at(text, end, q) - '0')) & 0xFF;
            break;
        }
        {
            int n = tcl_parse_utf8_len((unsigned char)(c));
            if (n > numBytes - 1) n = numBytes - 1;
            if (n < 1) n = 1;
            if (out) str_append(out, sv_sub(text, (size_t)q, (size_t)n));
            return n + 1;
        }
    }
    if (result > 0x10FFFF) result = 0xFFFD;
    append_utf8(out, result);
    return count;
}


static bool list_space(char c) {
    return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r' || c == '\n';
}

static bool list_trailing(StrView text, int start, int end, bool quoted, Str *error, int *error_pos) {
    int next = start;
    while (next < end && !list_space(byte_at(text, end, next)) && next - start < 20) ++next;
    str_append_cstr(error, quoted ? "list element in quotes followed by \"" : "list element in braces followed by \"");
    str_append(error, sv_sub(text, (size_t)start, (size_t)(next - start)));
    str_append_cstr(error, "\" instead of space");
    *error_pos = start;
    return false;
}

bool tcl_parse_split_list(StrView text, int start, int end, TclParseListElements *out, Str *error, int *error_pos) {
    int offset = start;
    while (offset < end) {
        while (offset < end && list_space(byte_at(text, end, offset))) ++offset;
        if (offset == end) break;
        TclParseListElement element = {.literal = true};
        int braces = 0;
        const char opening = byte_at(text, end, offset);
        if (opening == '{') {
            braces = 1;
            element.braced = true;
            ++offset;
        } else if (opening == '"') {
            element.quoted = true;
            ++offset;
        }
        element.start = offset;
        int size = -1;
        while (offset < end) {
            const char c = byte_at(text, end, offset);
            if (c == '{' && braces) {
                ++braces;
            } else if ((c == '}' && braces == 1) || (c == '"' && element.quoted)) {
                size = offset - element.start;
                ++offset;
                if (offset < end && !list_space(byte_at(text, end, offset)))
                    return list_trailing(text, offset, end, element.quoted, error, error_pos);
                break;
            } else if (c == '}' && braces > 1) {
                --braces;
            } else if (c == '\\') {
                if (!braces) element.literal = false;
                offset += tcl_parse_backslash(text, end, offset, end - offset, NULL);
                continue;
            } else if (list_space(c) && !braces && !element.quoted) {
                size = offset - element.start;
                break;
            }
            ++offset;
        }
        if (size < 0) {
            if (braces || element.quoted) {
                str_append_cstr(error, braces ? "unmatched open brace in list" : "unmatched open quote in list");
                *error_pos = element.start - 1;
                return false;
            }
            size = offset - element.start;
        }
        element.size = size;
        array_push(out, element);
    }
    return true;
}

void tcl_parse_element_value(StrView text, const TclParseListElement *element, Str *output) {
    if (element->braced || element->literal) {
        str_append(output, sv_sub(text, (size_t)element->start, (size_t)element->size));
        return;
    }
    const int end = element->start + element->size;
    for (int i = element->start; i < end;) {
        if (byte_at(text, end, i) == '\\') {
            i += tcl_parse_backslash(text, end, i, end - i, output);
        } else {
            str_push(output, byte_at(text, end, i++));
        }
    }
}


#if defined(__GNUC__) || defined(__clang__)
#define TCL_SCAN_FALLTHROUGH __attribute__((fallthrough))
#else
#define TCL_SCAN_FALLTHROUGH ((void)0)
#endif

static bool decimal_digit(char c) {
    return c >= '0' && c <= '9';
}

int tcl_parse_number(StrView text, int pos, int end, bool *is_double) {
    enum State {
        INITIAL, SIGNUM, ZERO, ZERO_X, ZERO_O, ZERO_B, BIN, HEXADECIMAL, OCTAL, BAD_OCTAL, DECIMAL,
        LEADING_RADIX_POINT, FRACTION, EXPONENT_START, EXPONENT_SIGNUM, EXPONENT, sI, sIN, sINF, sINFI, sINFIN,
        sINFINI, sINFINIT, sINFINITY, sN, sNA, sNAN, sNANPAREN, sNANHEX, sNANFINISH,
    };
    enum State state = INITIAL, acceptState = INITIAL;
    int p = pos, acceptPoint = pos;
    int numSigDigs = 0;
    bool explicitOctal = false;
    while (true) {
        const char c = byte_at(text, end, p);
        switch (state) {
        case INITIAL:
            if (list_space(c) && c != '\0') goto endgame;
            if (c == '+' || c == '-') {
                state = SIGNUM;
                break;
            }
            TCL_SCAN_FALLTHROUGH;
        case SIGNUM:
            if (c == '0') {
                state = ZERO;
                break;
            } else if (decimal_digit(c)) {
                numSigDigs = 1;
                state = DECIMAL;
                break;
            } else if (c == '.') {
                state = LEADING_RADIX_POINT;
                break;
            } else if (c == 'I' || c == 'i') {
                state = sI;
                break;
            } else if (c == 'N' || c == 'n') {
                state = sN;
                break;
            }
            goto endgame;
        case ZERO:
            acceptState = state;
            acceptPoint = p;
            if (c == 'x' || c == 'X') {
                state = ZERO_X;
                break;
            }
            if (c == 'b' || c == 'B') {
                state = ZERO_B;
                break;
            }
            if (c == 'o' || c == 'O') {
                explicitOctal = true;
                state = ZERO_O;
                break;
            }
            goto octal_digits;
        case OCTAL:
            acceptState = state;
            acceptPoint = p;
            TCL_SCAN_FALLTHROUGH;
        case ZERO_O:
        octal_digits:
            if (c >= '0' && c <= '7') {
                state = OCTAL;
                break;
            }
            TCL_SCAN_FALLTHROUGH;
        case BAD_OCTAL:
            if (explicitOctal) goto endgame;
            if (decimal_digit(c)) {
                state = BAD_OCTAL;
                break;
            } else if (c == '.') {
                state = FRACTION;
                break;
            } else if (c == 'E' || c == 'e') {
                state = EXPONENT_START;
                break;
            }
            goto endgame;
        case HEXADECIMAL:
            acceptState = state;
            acceptPoint = p;
            TCL_SCAN_FALLTHROUGH;
        case ZERO_X:
            if (isxdigit((unsigned char)c)) {
                state = HEXADECIMAL;
                break;
            }
            goto endgame;
        case BIN:
            acceptState = state;
            acceptPoint = p;
            TCL_SCAN_FALLTHROUGH;
        case ZERO_B:
            if (c == '0' || c == '1') {
                state = BIN;
                break;
            }
            goto endgame;
        case DECIMAL:
            acceptState = state;
            acceptPoint = p;
            if (decimal_digit(c)) {
                state = DECIMAL;
                break;
            } else if (c == '.') {
                state = FRACTION;
                break;
            } else if (c == 'E' || c == 'e') {
                state = EXPONENT_START;
                break;
            }
            goto endgame;
        case FRACTION:
            acceptState = state;
            acceptPoint = p;
            if (c == 'E' || c == 'e') {
                state = EXPONENT_START;
                break;
            }
            TCL_SCAN_FALLTHROUGH;
        case LEADING_RADIX_POINT:
            if (decimal_digit(c)) {
                state = FRACTION;
                break;
            }
            goto endgame;
        case EXPONENT_START:
            if (c == '+' || c == '-') {
                state = EXPONENT_SIGNUM;
                break;
            }
            TCL_SCAN_FALLTHROUGH;
        case EXPONENT_SIGNUM:
            if (decimal_digit(c)) {
                state = EXPONENT;
                break;
            }
            goto endgame;
        case EXPONENT:
            acceptState = state;
            acceptPoint = p;
            if (decimal_digit(c)) break;
            goto endgame;
        case sI:
            if (c == 'n' || c == 'N') { state = sIN; break; }
            goto endgame;
        case sIN:
            if (c == 'f' || c == 'F') { state = sINF; break; }
            goto endgame;
        case sINF:
            acceptState = state;
            acceptPoint = p;
            if (c == 'i' || c == 'I') { state = sINFI; break; }
            goto endgame;
        case sINFI:
            if (c == 'n' || c == 'N') { state = sINFIN; break; }
            goto endgame;
        case sINFIN:
            if (c == 'i' || c == 'I') { state = sINFINI; break; }
            goto endgame;
        case sINFINI:
            if (c == 't' || c == 'T') { state = sINFINIT; break; }
            goto endgame;
        case sINFINIT:
            if (c == 'y' || c == 'Y') { state = sINFINITY; break; }
            goto endgame;
        case sN:
            if (c == 'a' || c == 'A') { state = sNA; break; }
            goto endgame;
        case sNA:
            if (c == 'n' || c == 'N') { state = sNAN; break; }
            goto endgame;
        case sNAN:
            acceptState = state;
            acceptPoint = p;
            if (c == '(') { state = sNANPAREN; break; }
            goto endgame;
        case sNANHEX:
            if (c == ')') { state = sNANFINISH; break; }
            TCL_SCAN_FALLTHROUGH;
        case sNANPAREN:
            if (list_space(c) && c != '\0') break;
            if (numSigDigs < 13 && isxdigit((unsigned char)c)) {
                numSigDigs++;
                state = sNANHEX;
                break;
            }
            goto endgame;
        case sNANFINISH:
        case sINFINITY:
            acceptState = state;
            acceptPoint = p;
            goto endgame;
        }
        if (p >= end) goto endgame;  // Tcl reads the NUL and stops at it
        p++;
    }
endgame:
    if (acceptState == INITIAL) return -1;
    if (is_double) {
        *is_double = acceptState == FRACTION || acceptState == EXPONENT || acceptState == sINF ||
                     acceptState == sINFINITY || acceptState == sNAN || acceptState == sNANFINISH;
    }
    return acceptPoint;
}

static bool boolean_prefix(StrView text, const char *word, size_t min) {
    const StrView full = sv_from_cstr(word);
    if (text.len < min || text.len > full.len) return false;
    for (size_t i = 0; i < text.len; ++i) {
        if (tolower((unsigned char)text.ptr[i]) != (unsigned char)full.ptr[i]) return false;
    }
    return true;
}

bool tcl_parse_boolean(StrView text) {
    if (!text.len) return false;
    if (tcl_parse_number(text, 0, (int)text.len, NULL) == (int)text.len) return true;
    return boolean_prefix(text, "true", 1) || boolean_prefix(text, "false", 1) ||
           boolean_prefix(text, "yes", 1) || boolean_prefix(text, "no", 1) ||
           boolean_prefix(text, "on", 2) || boolean_prefix(text, "off", 2);
}

unsigned tcl_parse_char_type(char c) {
    switch (c) {
    case '\0': case '$': case '[': case '\\': return TCL_PARSE_TYPE_SUBS;
    case '\t': case '\v': case '\f': case '\r': case ' ': return TCL_PARSE_TYPE_SPACE;
    case '\n': case ';': return TCL_PARSE_TYPE_COMMAND_END;
    case '"': return TCL_PARSE_TYPE_QUOTE;
    case ')': return TCL_PARSE_TYPE_CLOSE_PAREN;
    case ']': return TCL_PARSE_TYPE_CLOSE_BRACK;
    case '{': case '}': return TCL_PARSE_TYPE_BRACE;
    default: return TCL_PARSE_TYPE_NORMAL;
    }
}

bool tcl_parse_is_bareword(char c) {
    const unsigned char b = (unsigned char)c;
    if (b < '0' || b > 'z') return false;
    if (b <= '9' || b >= 'a') return true;
    if (b == '_') return true;
    return b >= 'A' && b <= 'Z';
}

unsigned char tcl_parse_precedence(unsigned char lexeme) {
    switch (lexeme) {
    case TCL_PARSE_BINARY_PLUS: case TCL_PARSE_BINARY_MINUS: return TCL_PARSE_PREC_ADD;
    case TCL_PARSE_COMMA: return TCL_PARSE_PREC_COMMA;
    case TCL_PARSE_MULT: case TCL_PARSE_DIVIDE: case TCL_PARSE_MOD: return TCL_PARSE_PREC_MULT;
    case TCL_PARSE_LESS: case TCL_PARSE_GREATER: case TCL_PARSE_LEQ: case TCL_PARSE_GEQ: return TCL_PARSE_PREC_COMPARE;
    case TCL_PARSE_BIT_AND: return TCL_PARSE_PREC_BIT_AND;
    case TCL_PARSE_BIT_XOR: return TCL_PARSE_PREC_BIT_XOR;
    case TCL_PARSE_BIT_OR: return TCL_PARSE_PREC_BIT_OR;
    case TCL_PARSE_QUESTION: case TCL_PARSE_COLON: return TCL_PARSE_PREC_CONDITIONAL;
    case TCL_PARSE_LEFT_SHIFT: case TCL_PARSE_RIGHT_SHIFT: return TCL_PARSE_PREC_SHIFT;
    case TCL_PARSE_EQUAL: case TCL_PARSE_NEQ: case TCL_PARSE_STREQ: case TCL_PARSE_STRNEQ: case TCL_PARSE_IN_LIST: case TCL_PARSE_NOT_IN_LIST: return TCL_PARSE_PREC_EQUAL;
    case TCL_PARSE_AND: return TCL_PARSE_PREC_AND;
    case TCL_PARSE_OR: return TCL_PARSE_PREC_OR;
    case TCL_PARSE_EXPON: return TCL_PARSE_PREC_EXPON;
    case TCL_PARSE_CLOSE_PAREN: return TCL_PARSE_PREC_CLOSE_PAREN;
    case TCL_PARSE_END: return TCL_PARSE_PREC_END;
    case TCL_PARSE_UNARY_PLUS: case TCL_PARSE_UNARY_MINUS: case TCL_PARSE_FUNCTION: case TCL_PARSE_NOT: case TCL_PARSE_BIT_NOT: return TCL_PARSE_PREC_UNARY;
    case TCL_PARSE_START: return TCL_PARSE_PREC_START;
    case TCL_PARSE_OPEN_PAREN: return TCL_PARSE_PREC_OPEN_PAREN;
    default: return 0;
    }
}

static unsigned char lexeme_table(unsigned char c) {
    if (c < 0x20) return TCL_PARSE_INVALID;
    switch (c) {
    case ' ': return TCL_PARSE_INVALID;
    case '"': return TCL_PARSE_QUOTED;
    case '#': return TCL_PARSE_INVALID;
    case '$': return TCL_PARSE_VARIABLE;
    case '%': return TCL_PARSE_MOD;
    case '\'': return TCL_PARSE_INVALID;
    case '(': return TCL_PARSE_OPEN_PAREN;
    case ')': return TCL_PARSE_CLOSE_PAREN;
    case '+': return TCL_PARSE_PLUS;
    case ',': return TCL_PARSE_COMMA;
    case '-': return TCL_PARSE_MINUS;
    case '/': return TCL_PARSE_DIVIDE;
    case ':': return TCL_PARSE_COLON;
    case ';': return TCL_PARSE_INVALID;
    case '?': return TCL_PARSE_QUESTION;
    case '@': return TCL_PARSE_INVALID;
    case '[': return TCL_PARSE_SCRIPT;
    case '\\': return TCL_PARSE_INVALID;
    case ']': return TCL_PARSE_INVALID;
    case '^': return TCL_PARSE_BIT_XOR;
    case '_': return TCL_PARSE_INVALID;
    case '`': return TCL_PARSE_INVALID;
    case '{': return TCL_PARSE_BRACED;
    case '}': return TCL_PARSE_INVALID;
    case '~': return TCL_PARSE_BIT_NOT;
    case 0x7F: return TCL_PARSE_INVALID;
    default: return 0;
    }
}

static bool not_alpha(StrView text, int text_end, int start, int numBytes) {
    return numBytes == 2 || ((unsigned char)byte_at(text, text_end, start + 2) & 0x80) ||
           !isalpha((unsigned char)byte_at(text, text_end, start + 2));
}

int tcl_parse_lexeme(StrView text, int text_end, int start, int numBytes, unsigned char *lexemePtr, bool *isDouble) {
    if (numBytes == 0) {
        *lexemePtr = TCL_PARSE_END;
        return 0;
    }
    const unsigned char byte = (unsigned char)byte_at(text, text_end, start);
    if (byte < 0x80 && lexeme_table(byte) != 0) {
        *lexemePtr = lexeme_table(byte);
        return 1;
    }
    const char c1 = numBytes > 1 ? byte_at(text, text_end, start + 1) : '\0';
    switch (byte) {
    case '*':
        if (c1 == '*') { *lexemePtr = TCL_PARSE_EXPON; return 2; }
        *lexemePtr = TCL_PARSE_MULT;
        return 1;
    case '=':
        if (c1 == '=') { *lexemePtr = TCL_PARSE_EQUAL; return 2; }
        *lexemePtr = TCL_PARSE_INCOMPLETE;
        return 1;
    case '!':
        if (c1 == '=') { *lexemePtr = TCL_PARSE_NEQ; return 2; }
        *lexemePtr = TCL_PARSE_NOT;
        return 1;
    case '&':
        if (c1 == '&') { *lexemePtr = TCL_PARSE_AND; return 2; }
        *lexemePtr = TCL_PARSE_BIT_AND;
        return 1;
    case '|':
        if (c1 == '|') { *lexemePtr = TCL_PARSE_OR; return 2; }
        *lexemePtr = TCL_PARSE_BIT_OR;
        return 1;
    case '<':
        if (c1 == '<') { *lexemePtr = TCL_PARSE_LEFT_SHIFT; return 2; }
        if (c1 == '=') { *lexemePtr = TCL_PARSE_LEQ; return 2; }
        *lexemePtr = TCL_PARSE_LESS;
        return 1;
    case '>':
        if (c1 == '>') { *lexemePtr = TCL_PARSE_RIGHT_SHIFT; return 2; }
        if (c1 == '=') { *lexemePtr = TCL_PARSE_GEQ; return 2; }
        *lexemePtr = TCL_PARSE_GREATER;
        return 1;
    case 'i':
        if (numBytes > 1 && c1 == 'n' && not_alpha(text, text_end, start, numBytes)) {
            *lexemePtr = TCL_PARSE_IN_LIST;
            return 2;
        }
        break;
    case 'e':
        if (numBytes > 1 && c1 == 'q' && not_alpha(text, text_end, start, numBytes)) {
            *lexemePtr = TCL_PARSE_STREQ;
            return 2;
        }
        break;
    case 'n':
        if (numBytes > 1 && not_alpha(text, text_end, start, numBytes)) {
            if (c1 == 'e') { *lexemePtr = TCL_PARSE_STRNEQ; return 2; }
            if (c1 == 'i') { *lexemePtr = TCL_PARSE_NOT_IN_LIST; return 2; }
        }
        break;
    default:
        break;
    }
    bool dbl = false;
    const int end = tcl_parse_number(text, start, start + numBytes, &dbl);
    if (end >= 0) {
        bool number = false;
        if (end < start + numBytes && !tcl_parse_is_bareword(byte_at(text, text_end, end))) {
            number = true;
        } else {
            if (dbl) {
                for (int q = start; q < end; q++) {
                    if (!tcl_parse_is_bareword(byte_at(text, text_end, q))) {
                        number = true;
                        break;
                    }
                }
            }
            if (!number) {
                unsigned char lex = 0;
                tcl_parse_lexeme(text, text_end, end, numBytes - (end - start), &lex, NULL);
                if ((TCL_PARSE_NODE_TYPE & lex) == TCL_PARSE_BINARY) number = true;
            }
        }
        if (number) {
            *lexemePtr = TCL_PARSE_NUMBER;
            if (isDouble) *isDouble = dbl;
            return end - start;
        }
    }
    if (!tcl_parse_is_bareword(byte_at(text, text_end, start)) || byte_at(text, text_end, start) == '_') {
        int n = tcl_parse_utf8_len(byte);
        if (n > numBytes) n = numBytes;
        *lexemePtr = TCL_PARSE_INVALID;
        return n;
    }
    int e = start;
    int nb = numBytes;
    while (nb && tcl_parse_is_bareword(byte_at(text, text_end, e))) {
        e++;
        nb--;
    }
    *lexemePtr = TCL_PARSE_BAREWORD;
    return e - start;
}

static void parse_fail(TclParseState *p, const char *message) {
    if (!*p->message) *p->message = message;
}

static bool parse_dollar(TclParseState *p, int index) {
    p->tokens->len = (size_t)index + 1;
    TclParseToken *token = &p->tokens->items[index];
    token->type = TCL_TOKEN_TEXT;
    token->size = 1;
    token->num_components = 0;
    return true;
}

static int parse_whitespace(const TclParseState *p, int src, int numBytes, bool *incomplete, unsigned *typePtr) {
    unsigned type = TCL_PARSE_TYPE_NORMAL;
    int q = src;
    while (true) {
        while (numBytes && ((type = tcl_parse_char_type(byte_at(p->text, p->end, q))) & TCL_PARSE_TYPE_SPACE)) {
            numBytes--;
            q++;
        }
        if (numBytes && (type & TCL_PARSE_TYPE_SUBS)) {
            if (byte_at(p->text, p->end, q) != '\\') break;
            if (--numBytes == 0) break;
            if (byte_at(p->text, p->end, q + 1) != '\n') break;
            q += 2;
            if (--numBytes == 0) {
                *incomplete = true;
                break;
            }
            continue;
        }
        break;
    }
    *typePtr = type;
    return q - src;
}

int tcl_parse_all_whitespace(StrView text, int end, int src, int numBytes) {
    const TclParseState state = {.text = text, .end = end};
    const TclParseState *p = &state;
    bool dummy = false;
    unsigned type = 0;
    int q = src;
    do {
        int scanned = parse_whitespace(p, q, numBytes, &dummy, &type);
        q += scanned;
        numBytes -= scanned;
    } while (numBytes && byte_at(p->text, p->end, q) == '\n' && (q++, numBytes--));
    return q - src;
}

static int parse_comment(TclParseState *p, int src, int numBytes, TclParseCommand *cmd) {
    int q = src;
    while (numBytes) {
        unsigned type = 0;
        int scanned;
        do {
            scanned = parse_whitespace(p, q, numBytes, &p->incomplete, &type);
            q += scanned;
            numBytes -= scanned;
        } while (numBytes && byte_at(p->text, p->end, q) == '\n' && (q++, numBytes--));
        if (numBytes == 0 || byte_at(p->text, p->end, q) != '#') break;
        if (cmd->comment_start < 0) cmd->comment_start = q;
        while (numBytes) {
            if (byte_at(p->text, p->end, q) == '\\') {
                scanned = parse_whitespace(p, q, numBytes, &p->incomplete, &type);
                if (scanned) {
                    q += scanned;
                    numBytes -= scanned;
                } else {
                    scanned = tcl_parse_backslash(p->text, p->end, q, numBytes, NULL);
                    q += scanned;
                    numBytes -= scanned;
                }
            } else {
                q++;
                numBytes--;
                if (byte_at(p->text, p->end, q - 1) == '\n') break;
            }
        }
        cmd->comment_size = q - cmd->comment_start;
    }
    return q - src;
}

static bool parse_tokens(TclParseState *p, int src, int numBytes, unsigned mask) {
    const int originalTokens = (int)p->tokens->len;
    unsigned type = 0;
    while (numBytes && !((type = tcl_parse_char_type(byte_at(p->text, p->end, src))) & mask)) {
        TclParseToken tk = {.type = TCL_TOKEN_TEXT};
        tk.start = src;
        if ((type & TCL_PARSE_TYPE_SUBS) == 0) {
            while ((++src, --numBytes) && !(tcl_parse_char_type(byte_at(p->text, p->end, src)) & (mask | TCL_PARSE_TYPE_SUBS))) {
            }
            tk.type = TCL_TOKEN_TEXT;
            tk.size = src - tk.start;
            array_push(p->tokens, tk);
        } else if (byte_at(p->text, p->end, src) == '$') {
            const int varToken = (int)p->tokens->len;
            if (!tcl_parse_var_name(p, src, numBytes)) return false;
            src += p->tokens->items[varToken].size;
            numBytes -= p->tokens->items[varToken].size;
        } else if (byte_at(p->text, p->end, src) == '[') {
            src++;
            numBytes--;
            if (p->depth >= 1000) {
                parse_fail(p, "too many nested commands");
                p->term = src;
                return false;
            }
            while (true) {
                TclParseCommand nested = {0};
                TclParseState np = {0};
                np.text = p->text;
                np.message = p->message;
                np.depth = p->depth + 1;
                const int curEnd = src + numBytes;
                np.end = curEnd;
                const bool ok = tcl_parse_command(&np, src, numBytes, true, &nested);
                array_free(&nested.tokens);
                if (!ok) {
                    p->term = np.term;
                    p->incomplete = np.incomplete;
                    return false;
                }
                src = nested.command_start + nested.command_size;
                numBytes = curEnd - src;
                if (np.term < p->end && byte_at(p->text, p->end, np.term) == ']' && !np.incomplete) break;
                if (numBytes == 0) {
                    parse_fail(p, "missing close-bracket");
                    p->term = tk.start;
                    p->incomplete = true;
                    return false;
                }
            }
            tk.type = TCL_TOKEN_COMMAND;
            tk.size = src - tk.start;
            array_push(p->tokens, tk);
        } else if (byte_at(p->text, p->end, src) == '\\') {
            tk.size = tcl_parse_backslash(p->text, p->end, src, numBytes, NULL);
            if (tk.size == 1) {
                tk.type = TCL_TOKEN_TEXT;
                array_push(p->tokens, tk);
                src++;
                numBytes--;
                continue;
            }
            if (byte_at(p->text, p->end, src + 1) == '\n') {
                if (numBytes == 2) p->incomplete = true;
                if (mask & TCL_PARSE_TYPE_SPACE) {
                    if ((int)p->tokens->len == originalTokens) {
                        tk.type = TCL_TOKEN_TEXT;
                        tk.size = 0;
                        array_push(p->tokens, tk);
                        p->term = src;
                        return true;
                    }
                    break;
                }
            }
            tk.type = TCL_TOKEN_BS;
            array_push(p->tokens, tk);
            src += tk.size;
            numBytes -= tk.size;
        } else {  // '\0'
            tk.type = TCL_TOKEN_TEXT;
            tk.size = 1;
            array_push(p->tokens, tk);
            src++;
            numBytes--;
        }
    }
    if ((int)p->tokens->len == originalTokens) {
        TclParseToken tk = {.type = TCL_TOKEN_TEXT};
        tk.start = src;
        tk.type = TCL_TOKEN_TEXT;
        tk.size = 0;
        array_push(p->tokens, tk);
    }
    p->term = src;
    return true;
}

bool tcl_parse_var_name(TclParseState *p, int start, int numBytes) {
    if (numBytes == 0) return false;
    int src = start;
    const int varIndex = (int)p->tokens->len;
    TclParseToken var = {.type = TCL_TOKEN_TEXT};
    var.type = TCL_TOKEN_VARIABLE;
    var.start = src;
    array_push(p->tokens, var);
    src++;
    numBytes--;
    if (numBytes == 0) return parse_dollar(p, varIndex);
    TclParseToken name = {.type = TCL_TOKEN_TEXT};
    name.type = TCL_TOKEN_TEXT;
    name.start = src;
    if (byte_at(p->text, p->end, src) == '{') {
        src++;
        numBytes--;
        name.start = src;
        while (numBytes && byte_at(p->text, p->end, src) != '}') {
            numBytes--;
            src++;
        }
        if (numBytes == 0) {
            parse_fail(p, "missing close-brace for variable name");
            p->term = name.start - 1;
            p->incomplete = true;
            return false;
        }
        name.size = src - name.start;
        array_push(p->tokens, name);
        src++;
    } else {
        while (numBytes) {
            if (tcl_parse_is_bareword(byte_at(p->text, p->end, src))) {
                src++;
                numBytes--;
                continue;
            }
            if (byte_at(p->text, p->end, src) == ':' && numBytes != 1 && byte_at(p->text, p->end, src + 1) == ':') {
                src += 2;
                numBytes -= 2;
                while (numBytes && byte_at(p->text, p->end, src) == ':') {
                    src++;
                    numBytes--;
                }
                continue;
            }
            break;
        }
        const bool array = numBytes && byte_at(p->text, p->end, src) == '(';
        name.size = src - name.start;
        if (name.size == 0 && !array) return parse_dollar(p, varIndex);
        array_push(p->tokens, name);
        if (array) {
            if (!parse_tokens(p, src + 1, numBytes - 1, TCL_PARSE_TYPE_CLOSE_PAREN)) return false;
            if (p->term == src + numBytes || byte_at(p->text, p->end, p->term) != ')') {
                parse_fail(p, "missing )");
                p->term = src;
                p->incomplete = true;
                return false;
            }
            src = p->term + 1;
        }
    }
    TclParseToken *v = &p->tokens->items[varIndex];
    v->size = src - v->start;
    v->num_components = (int)p->tokens->len - (varIndex + 1);
    return true;
}

bool tcl_parse_braces(TclParseState *p, int start, int numBytes, int *termPtr) {
    if (numBytes == 0) return false;
    int src = start;
    const int startIndex = (int)p->tokens->len;
    TclParseToken tk = {.type = TCL_TOKEN_TEXT};
    tk.type = TCL_TOKEN_TEXT;
    tk.start = src + 1;
    int level = 1;
    while (true) {
        while (++src, --numBytes) {
            if (tcl_parse_char_type(byte_at(p->text, p->end, src)) != TCL_PARSE_TYPE_NORMAL) break;
        }
        if (numBytes == 0) break;
        switch (byte_at(p->text, p->end, src)) {
        case '{':
            level++;
            break;
        case '}':
            if (--level == 0) {
                if (src != tk.start || (int)p->tokens->len == startIndex) {
                    tk.size = src - tk.start;
                    array_push(p->tokens, tk);
                }
                *termPtr = src + 1;
                return true;
            }
            break;
        case '\\': {
            const int length = tcl_parse_backslash(p->text, p->end, src, numBytes, NULL);
            if (length > 1 && byte_at(p->text, p->end, src + 1) == '\n') {
                if (numBytes == 2) p->incomplete = true;
                tk.size = src - tk.start;
                if (tk.size != 0) array_push(p->tokens, tk);
                TclParseToken bs = {.type = TCL_TOKEN_TEXT};
                bs.type = TCL_TOKEN_BS;
                bs.start = src;
                bs.size = length;
                array_push(p->tokens, bs);
                src += length - 1;
                numBytes -= length - 1;
                tk = (TclParseToken){.type = TCL_TOKEN_TEXT};
                tk.start = src + 1;
            } else {
                src += length - 1;
                numBytes -= length - 1;
            }
            break;
        }
        default:
            break;
        }
    }
    // missingBraceError
    p->term = start;
    p->incomplete = true;
    const char *msg = "missing close-brace";
    bool openBrace = false;
    while (--src > start) {
        const char c = byte_at(p->text, p->end, src);
        if (c == '{') {
            openBrace = true;
        } else if (c == '\n') {
            openBrace = false;
        } else if (c == '#') {
            if (openBrace && list_space(byte_at(p->text, p->end, src - 1))) {
                msg = "missing close-brace: possible unbalanced brace in comment";
                break;
            }
        }
    }
    parse_fail(p, msg);
    return false;
}

bool tcl_parse_quoted_string(TclParseState *p, int start, int numBytes, int *termPtr) {
    if (numBytes == 0) return false;
    if (!parse_tokens(p, start + 1, numBytes - 1, TCL_PARSE_TYPE_QUOTE)) return false;
    if (byte_at(p->text, p->end, p->term) != '"') {
        parse_fail(p, "missing \"");
        p->term = start;
        p->incomplete = true;
        return false;
    }
    *termPtr = p->term + 1;
    return true;
}

bool tcl_parse_command(TclParseState *p, int start, int numBytes, bool nested, TclParseCommand *cmd) {
    TclParseTokens *tokens = &cmd->tokens;
    array_clear(tokens);
    p->tokens = tokens;
    p->incomplete = false;
    cmd->comment_start = -1;
    cmd->comment_size = 0;
    cmd->num_words = 0;
    const unsigned terminators = nested ? (TCL_PARSE_TYPE_COMMAND_END | TCL_PARSE_TYPE_CLOSE_BRACK) : TCL_PARSE_TYPE_COMMAND_END;
    int scanned = parse_comment(p, start, numBytes, cmd);
    int src = start + scanned;
    numBytes -= scanned;
    if (numBytes == 0 && nested) p->incomplete = true;
    cmd->command_start = src;
    unsigned type = 0;
    while (true) {
        bool expandWord = false;
        const int wordIndex = (int)p->tokens->len;
        TclParseToken word = {.type = TCL_TOKEN_TEXT};
        word.type = TCL_TOKEN_WORD;
        scanned = parse_whitespace(p, src, numBytes, &p->incomplete, &type);
        src += scanned;
        numBytes -= scanned;
        if (numBytes == 0) {
            p->term = src;
            break;
        }
        if (type & terminators) {
            p->term = src;
            src++;
            break;
        }
        word.start = src;
        array_push(tokens, word);
        cmd->num_words++;
    parseWord:
        if (byte_at(p->text, p->end, src) == '"') {
            int termPtr = 0;
            if (!tcl_parse_quoted_string(p, src, numBytes, &termPtr)) goto error;
            src = termPtr;
            numBytes = p->end - src;
        } else if (byte_at(p->text, p->end, src) == '{') {
            const int expIdx = wordIndex + 1;
            int termPtr = 0;
            if (!tcl_parse_braces(p, src, numBytes, &termPtr)) goto error;
            src = termPtr;
            numBytes = p->end - src;
            if (!expandWord && (int)p->tokens->len - expIdx == 1 && p->tokens->items[expIdx].size == 1 && byte_at(p->text, p->end, p->tokens->items[expIdx].start) == '*' &&
                numBytes > 0) {
                bool inc = p->incomplete;
                const int ws = parse_whitespace(p, termPtr, numBytes, &inc, &type);
                p->incomplete = inc;
                if (ws == 0 && type != TCL_PARSE_TYPE_COMMAND_END) {
                    expandWord = true;
                    (void)array_pop(tokens);
                    goto parseWord;
                }
            }
        } else {
            if (!parse_tokens(p, src, numBytes, TCL_PARSE_TYPE_SPACE | terminators)) goto error;
            src = p->term;
            numBytes = p->end - src;
        }
        {
            TclParseToken *w = &p->tokens->items[wordIndex];
            w->size = src - w->start;
            w->num_components = (int)p->tokens->len - (wordIndex + 1);
            if (expandWord) {
                // Tcl expands literal lists here. Keep a single word token.
                w->type = TCL_TOKEN_EXPANDWORD;
            } else if (w->num_components == 1 && p->tokens->items[wordIndex + 1].type == TCL_TOKEN_TEXT) {
                w->type = TCL_TOKEN_SIMPLEWORD;
            }
        }
        scanned = parse_whitespace(p, src, numBytes, &p->incomplete, &type);
        if (scanned) {
            src += scanned;
            numBytes -= scanned;
            continue;
        }
        if (numBytes == 0) {
            p->term = src;
            break;
        }
        if (type & terminators) {
            p->term = src;
            src++;
            break;
        }
        if (byte_at(p->text, p->end, src - 1) == '"') {
            parse_fail(p, "extra characters after close-quote");
        } else {
            parse_fail(p, "extra characters after close-brace");
        }
        p->term = src;
        goto error;
    }
    cmd->command_size = src - cmd->command_start;
    cmd->term = p->term;
    return true;
error:
    cmd->command_size = p->end - cmd->command_start;
    cmd->term = p->term;
    return false;
}

enum { OT_LITERAL = -3, OT_TOKENS = -2, OT_EMPTY = -1 };

typedef struct OpNode {
    unsigned char lexeme, precedence;
    int prev;
} OpNode;

typedef ARRAY(OpNode) OpNodes;

static StrView expr_slice(StrView text, int start, int length) {
    if (length <= 0 || start < 0 || (size_t)start >= text.len) return (StrView){0};
    const size_t remaining = text.len - (size_t)start;
    return (StrView){text.ptr + start, (size_t)length < remaining ? (size_t)length : remaining};
}

static void expr_append_excerpt(Str *out, StrView text, int start, int length, int limit) {
    str_append(out, expr_slice(text, start, length < limit ? length : limit - 3));
    if (length >= limit) str_append_cstr(out, "...");
}

static void expr_quoted_error(Str *out, const char *prefix, StrView text, int start, int length) {
    str_append_cstr(out, prefix);
    str_append(out, expr_slice(text, start, length));
    str_append_cstr(out, "\"");
}

void tcl_parse_expr(StrView text, int startPos, int endPos, TclParseExpr *r) {
    const char *operand_error = NULL;
    TclParseState state = {.text = text, .end = endPos, .tokens = &r->tokens, .message = &operand_error};
    TclParseState *p = &state;
    int start = startPos;
    int numBytes = endPos - startPos;
    OpNodes nodes = ARRAY_INIT;
    array_reserve(&nodes, 64);
    OpNode n0 = {0};
    n0.lexeme = TCL_PARSE_START;
    n0.precedence = tcl_parse_precedence(TCL_PARSE_START);
    array_push(&nodes, n0);
    int incomplete = 0, lastParsed = 0;
    int complete = OT_EMPTY;
    const char *message = NULL;
    Str detail = STR_INIT;
    Str post = STR_INIT;
    int scanned = 0;
    bool insertMark = false;
    const int limit = 25;
    const char *mark = "_@_";
    while (true) {
        OpNode node = {0};
        int nodeIndex = (int)nodes.len;
        scanned = tcl_parse_all_whitespace(text, endPos, start, numBytes);
        start += scanned;
        numBytes -= scanned;
        unsigned char lexeme = 0;
        scanned = tcl_parse_lexeme(text, endPos, start, numBytes, &lexeme, NULL);
        if ((TCL_PARSE_NODE_TYPE & lexeme) == 0) {
            switch (lexeme) {
            case TCL_PARSE_INVALID:
                expr_quoted_error(&detail, "invalid character \"", text, start, scanned);
                goto error;
            case TCL_PARSE_INCOMPLETE:
                expr_quoted_error(&detail, "incomplete operator \"", text, start, scanned);
                goto error;
            case TCL_PARSE_BAREWORD: {
                const int after = start + scanned + tcl_parse_all_whitespace(text, endPos, start + scanned, numBytes - scanned);
                const StrView word = expr_slice(text, start, scanned);
                if (byte_at(text, endPos, after) == '(') {
                    lexeme = TCL_PARSE_FUNCTION;
                    array_push(&r->functions, ((TclParseName){start, scanned}));
                } else if (tcl_parse_boolean(word)) {
                    lexeme = TCL_PARSE_BOOLEAN;
                } else {
                    Str quoted = STR_INIT;
                    expr_append_excerpt(&quoted, text, start, scanned, limit);
                    const char *w = str_cstr(&quoted);
                    str_append_cstr(&detail, "invalid bareword \"");
                    str_append(&detail, str_view(&quoted));
                    str_append_cstr(&detail, "\"");
                    str_appendf(&post, "should be \"$%s\" or \"{%s}\" or \"%s(...)\" or ...", w, w, w);
                    str_free(&quoted);
                    if (byte_at(text, endPos, start) == '0') {
                        const int stop = tcl_parse_number(text, start, start + scanned, NULL);
                        const int st = stop < 0 ? start : stop;
                        if (isdigit((unsigned char)(byte_at(text, endPos, st))) || st == start + 1) {
                            const char c1 = byte_at(text, endPos, start + 1);
                            if (c1 == 'b') str_append_cstr(&post, " (invalid binary number?)");
                            else if (c1 == 'o') str_append_cstr(&post, " (invalid octal number?)");
                            else if (isdigit((unsigned char)(c1))) str_append_cstr(&post, " (invalid octal number?)");
                        }
                    }
                    goto error;
                }
                break;
            }
            case TCL_PARSE_PLUS:
            case TCL_PARSE_MINUS:
                lexeme = (unsigned char)(lexeme | ((lastParsed >= 0) ? TCL_PARSE_UNARY : TCL_PARSE_BINARY));
                break;
            default:
                break;
            }
        }
        switch (TCL_PARSE_NODE_TYPE & lexeme) {
        case TCL_PARSE_LEAF: {
            if ((lastParsed < 0)) {
                message = "missing operator at " "_@_";
                scanned = 0;
                insertMark = true;
                goto error;
            }
            if (lexeme == TCL_PARSE_NUMBER || lexeme == TCL_PARSE_BOOLEAN) {
                array_push(&r->literals, ((TclParseName){start, scanned}));
                complete = lastParsed = OT_LITERAL;
                start += scanned;
                numBytes -= scanned;
                continue;
            }
            const int wordIndex = (int)r->tokens.len;
            TclParseToken word = {0};
            word.type = TCL_TOKEN_WORD;
            word.start = start;
            array_push(&r->tokens, word);
            bool ok = true;
            int end = start;
            switch (lexeme) {
            case TCL_PARSE_QUOTED:
                ok = tcl_parse_quoted_string(p, start, numBytes, &end);
                scanned = end - start;
                break;
            case TCL_PARSE_BRACED:
                ok = tcl_parse_braces(p, start, numBytes, &end);
                scanned = end - start;
                break;
            case TCL_PARSE_VARIABLE:
                ok = tcl_parse_var_name(p, start, numBytes);
                if (ok && r->tokens.items[wordIndex + 1].type != TCL_TOKEN_VARIABLE) {
                    message = "invalid character \"$\"";
                    goto error;
                }
                if (ok) scanned = r->tokens.items[wordIndex + 1].size;
                break;
            case TCL_PARSE_SCRIPT: {
                TclParseToken cmdTok = {0};
                cmdTok.type = TCL_TOKEN_COMMAND;
                cmdTok.start = start;
                const int stop = start + numBytes;
                start++;
                while (true) {
                    TclParseCommand nested = {0};
                    TclParseState np = {.text = text, .end = stop, .message = &operand_error};
                    const bool parsed = tcl_parse_command(&np, start, stop - start, true, &nested);
                    array_free(&nested.tokens);
                    if (!parsed) {
                        p->term = np.term;
                        p->incomplete = np.incomplete;
                        ok = false;
                        break;
                    }
                    start = nested.command_start + nested.command_size;
                    if (np.term < stop && byte_at(text, endPos, np.term) == ']' && !np.incomplete) break;
                    if (start == stop) {
                        message = "missing close-bracket";
                        p->term = cmdTok.start;
                        p->incomplete = true;
                        ok = false;
                        break;
                    }
                }
                const int e = start;
                start = cmdTok.start;
                scanned = e - start;
                cmdTok.size = scanned;
                array_push(&r->tokens, cmdTok);
                break;
            }
            default:
                break;
            }
            if (!ok) {
                // The script parser's message (missing ", missing close-brace, ...) stands.
                if (!message) message = operand_error;
                start = p->term;
                scanned = p->incomplete ? 1 : 0;
                goto error;
            }
            TclParseToken *w = &r->tokens.items[wordIndex];
            w->size = scanned;
            w->num_components = (int)r->tokens.len - wordIndex - 1;
            complete = lastParsed = OT_TOKENS;
            break;
        }
        case TCL_PARSE_UNARY:
            if ((lastParsed < 0)) {
                message = "missing operator at " "_@_";
                scanned = 0;
                insertMark = true;
                goto error;
            }
            node.lexeme = lexeme;
            node.precedence = tcl_parse_precedence(lexeme);
            node.prev = incomplete;
            array_push(&nodes, node);
            incomplete = lastParsed = nodeIndex;
            break;
        case TCL_PARSE_BINARY: {
            const unsigned char precedence = tcl_parse_precedence(lexeme);
            if ((lastParsed >= 0)) {
                const OpNode *m1 = &nodes.items[nodeIndex - 1];
                if (lexeme == TCL_PARSE_CLOSE_PAREN && m1->lexeme == TCL_PARSE_OPEN_PAREN) {
                    if (nodeIndex >= 2 && nodes.items[nodeIndex - 2].lexeme == TCL_PARSE_FUNCTION) {
                        scanned = 0;
                        complete = lastParsed = OT_EMPTY;
                        break;
                    }
                    message = "empty subexpression at " "_@_";
                    scanned = 0;
                    insertMark = true;
                    goto error;
                }
                if (m1->precedence > precedence) {
                    if (m1->lexeme == TCL_PARSE_OPEN_PAREN) {
                        message = "unbalanced open paren";
                    } else if (m1->lexeme == TCL_PARSE_COMMA) {
                        message = "missing function argument at " "_@_";
                        scanned = 0;
                        insertMark = true;
                    } else if (m1->lexeme == TCL_PARSE_START) {
                        message = "empty expression";
                    }
                } else if (lexeme == TCL_PARSE_CLOSE_PAREN) {
                    message = "unbalanced close paren";
                } else if (lexeme == TCL_PARSE_COMMA && m1->lexeme == TCL_PARSE_OPEN_PAREN && nodeIndex >= 2 &&
                           nodes.items[nodeIndex - 2].lexeme == TCL_PARSE_FUNCTION) {
                    message = "missing function argument at " "_@_";
                    scanned = 0;
                    insertMark = true;
                }
                if (!message) {
                    message = "missing operand at " "_@_";
                    scanned = 0;
                    insertMark = true;
                }
                goto error;
            }
            int incIdx = incomplete;
            while (true) {
                OpNode *inc = &nodes.items[incIdx = incomplete];
                if (inc->precedence < precedence) break;
                if (inc->precedence == precedence) {
                    if (lexeme == TCL_PARSE_EXPON) break;
                    if (inc->lexeme == TCL_PARSE_QUESTION &&
                        ((complete < 0) || nodes.items[complete].lexeme != TCL_PARSE_COLON))
                        break;
                    if (inc->lexeme == TCL_PARSE_COLON && lexeme == TCL_PARSE_QUESTION) break;
                }
                if (inc->lexeme == TCL_PARSE_OPEN_PAREN && lexeme != TCL_PARSE_CLOSE_PAREN) {
                    message = "unbalanced open paren";
                    goto error;
                }
                if (inc->lexeme == TCL_PARSE_QUESTION &&
                    ((complete < 0) || nodes.items[complete].lexeme != TCL_PARSE_COLON)) {
                    message = "missing operator \":\" at " "_@_";
                    scanned = 0;
                    insertMark = true;
                    goto error;
                }
                if ((complete >= 0) && nodes.items[complete].lexeme == TCL_PARSE_COLON &&
                    inc->lexeme != TCL_PARSE_QUESTION) {
                    message = "unexpected operator \":\" without preceding \"?\"";
                    goto error;
                }
                if (inc->lexeme == TCL_PARSE_START) {
                    goto done;
                }
                complete = incomplete;
                incomplete = inc->prev;
                if (inc->lexeme == TCL_PARSE_OPEN_PAREN) break;
            }
            const OpNode *incNode = &nodes.items[incIdx];
            if (lexeme == TCL_PARSE_CLOSE_PAREN && incNode->lexeme != TCL_PARSE_OPEN_PAREN) {
                message = "unbalanced close paren";
                goto error;
            }
            if (lexeme == TCL_PARSE_COMMA) {
                if (incNode->lexeme != TCL_PARSE_OPEN_PAREN || incIdx < 1 ||
                    nodes.items[incIdx - 1].lexeme != TCL_PARSE_FUNCTION) {
                    message = "unexpected \",\" outside function argument list";
                    goto error;
                }
            }
            if ((complete >= 0) && nodes.items[complete].lexeme == TCL_PARSE_COLON) {
                message = "unexpected operator \":\" without preceding \"?\"";
                goto error;
            }
            if (lexeme == TCL_PARSE_CLOSE_PAREN) break;
            node.lexeme = lexeme;
            node.precedence = precedence;
            node.prev = incomplete;
            array_push(&nodes, node);
            incomplete = lastParsed = nodeIndex;
            break;
        }
        default:
            break;
        }
        start += scanned;
        numBytes -= scanned;
    }
error:
    if (message) str_append_cstr(&r->message, message);
    else str_append(&r->message, str_view(&detail));
    str_append_cstr(&r->message, "\nin expression \"");
    if (start - limit < startPos) {
        str_append(&r->message, expr_slice(text, startPos, start - startPos));
    } else {
        str_append_cstr(&r->message, "...");
        str_append(&r->message, expr_slice(text, start - limit + 3, limit - 3));
    }
    expr_append_excerpt(&r->message, text, start, scanned, limit);
    if (insertMark) str_append_cstr(&r->message, mark);
    if (start + scanned + limit > endPos) {
        str_append(&r->message, expr_slice(text, start + scanned, endPos - start - scanned));
    } else {
        str_append(&r->message, expr_slice(text, start + scanned, limit - 3));
        str_append_cstr(&r->message, "...");
    }
    str_append_cstr(&r->message, "\"");
    if (post.len) {
        str_append_cstr(&r->message, ";\n");
        str_append(&r->message, str_view(&post));
    }
    r->failed = true;
    r->error_pos = start;
    r->incomplete = p->incomplete;
done:
    array_free(&nodes);
    str_free(&detail);
    str_free(&post);
}

void tcl_parse_expr_free(TclParseExpr *expr) {
    array_free(&expr->tokens);
    array_free(&expr->functions);
    array_free(&expr->literals);
    str_free(&expr->message);
    *expr = (TclParseExpr){0};
}

void tcl_parse_script(StrView text, int start, int end, bool nested, TclParseScript *out) {
    int src = start;
    out->end = end;
    for (;;) {
        TclParseCommand command = {0};
        TclParseState state = {.text = text, .end = end, .message = &out->message};
        if (!tcl_parse_command(&state, src, end - src, nested, &command)) {
            array_free(&command.tokens);
            out->error_pos = state.term;
            out->incomplete = state.incomplete;
            return;
        }
        const int next = command.command_start + command.command_size;
        if (command.num_words > 0 || command.comment_start >= 0 || command.tokens.len) {
            array_push(&out->commands, command);
        } else {
            array_free(&command.tokens);
        }
        if (nested && state.term < end && byte_at(text, end, state.term) == ']' && !state.incomplete) {
            out->end = state.term;
            return;
        }
        if (next >= end) {
            if (nested) {
                out->message = "missing close-bracket";
                out->error_pos = start - 1;
                out->incomplete = true;
            }
            return;
        }
        src = next;
    }
}

void tcl_parse_script_free(TclParseScript *script) {
    for (size_t i = 0; i < script->commands.len; ++i)
        array_free(&script->commands.items[i].tokens);
    array_free(&script->commands);
    *script = (TclParseScript){0};
}

bool tcl_parse_word_literal(StrView text, const TclParseToken *tokens, size_t count, size_t word, Str *out) {
    if (word >= count || tokens[word].type == TCL_TOKEN_EXPANDWORD) return false;
    str_clear(out);
    const size_t components = (size_t)tokens[word].num_components;
    for (size_t i = word + 1; i < count && i - word <= components; ++i) {
        const TclParseToken *token = &tokens[i];
        if (token->type == TCL_TOKEN_TEXT) {
            str_append(out, expr_slice(text, token->start, token->size));
        } else if (token->type == TCL_TOKEN_BS) {
            tcl_parse_backslash(text, (int)text.len, token->start, token->size, out);
        } else {
            return false;
        }
    }
    return true;
}
