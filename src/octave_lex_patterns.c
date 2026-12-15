#include "octave_lex_patterns.h"

static char byte_at(StrView text, size_t pos) { return pos < text.len ? text.ptr[pos] : '\0'; }

size_t octave_newline_len(StrView text, size_t pos) {
    if (byte_at(text, pos) == '\n') return 1;
    if (byte_at(text, pos) == '\r') return byte_at(text, pos + 1) == '\n' ? 2 : 1;
    return 0;
}

static const char *const keywords[] = {
    "__FILE__", "__LINE__", "arguments", "break", "case", "catch", "classdef", "continue", "do", "else", "elseif",
    "end", "end_try_catch", "end_unwind_protect", "endarguments", "endclassdef", "endenumeration", "endevents",
    "endfor", "endfunction", "endif", "endmethods", "endparfor", "endproperties", "endspmd", "endswitch",
    "endwhile", "enumeration", "events", "for", "function", "get", "global", "if", "methods", "otherwise",
    "parfor", "persistent", "properties", "return", "set", "spmd", "switch", "try", "until", "unwind_protect",
    "unwind_protect_cleanup", "while",
};

bool octave_keyword(StrView s) {
    for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); ++i)
        if (sv_eq_cstr(s, keywords[i])) return true;
    return false;
}

// Octave's iskeyword(): the table minus the context words.
bool octave_reserved_keyword(StrView s) {
    if (sv_eq_cstr(s, "set") || sv_eq_cstr(s, "get") || sv_eq_cstr(s, "arguments") ||
        sv_eq_cstr(s, "enumeration") || sv_eq_cstr(s, "events") || sv_eq_cstr(s, "methods") ||
        sv_eq_cstr(s, "properties"))
        return false;
    return octave_keyword(s);
}

// The end-token kinds of token.h, by keyword.
OctaveEndType octave_end_type(StrView s) {
    if (sv_eq_cstr(s, "end")) return OCTAVE_END_SIMPLE;
    if (sv_eq_cstr(s, "endif")) return OCTAVE_END_IF;
    if (sv_eq_cstr(s, "endfor")) return OCTAVE_END_FOR;
    if (sv_eq_cstr(s, "endparfor")) return OCTAVE_END_PARFOR;
    if (sv_eq_cstr(s, "endwhile")) return OCTAVE_END_WHILE;
    if (sv_eq_cstr(s, "endswitch")) return OCTAVE_END_SWITCH;
    if (sv_eq_cstr(s, "end_try_catch")) return OCTAVE_END_TRYCATCH;
    if (sv_eq_cstr(s, "end_unwind_protect")) return OCTAVE_END_UNWIND;
    if (sv_eq_cstr(s, "endfunction")) return OCTAVE_END_FUNCTION;
    if (sv_eq_cstr(s, "endclassdef")) return OCTAVE_END_CLASSDEF;
    if (sv_eq_cstr(s, "endproperties")) return OCTAVE_END_PROPERTIES;
    if (sv_eq_cstr(s, "endmethods")) return OCTAVE_END_METHODS;
    if (sv_eq_cstr(s, "endevents")) return OCTAVE_END_EVENTS;
    if (sv_eq_cstr(s, "endenumeration")) return OCTAVE_END_ENUMERATION;
    if (sv_eq_cstr(s, "endarguments")) return OCTAVE_END_ARGUMENTS;
    if (sv_eq_cstr(s, "endspmd")) return OCTAVE_END_SPMD;
    return OCTAVE_END_NONE;
}

const char *octave_end_type_name(OctaveEndType t) {
    switch (t) {
    case OCTAVE_END_SIMPLE: return "end";
    case OCTAVE_END_IF: return "endif";
    case OCTAVE_END_FOR: return "endfor";
    case OCTAVE_END_PARFOR: return "endparfor";
    case OCTAVE_END_WHILE: return "endwhile";
    case OCTAVE_END_SWITCH: return "endswitch";
    case OCTAVE_END_TRYCATCH: return "end_try_catch";
    case OCTAVE_END_UNWIND: return "end_unwind_protect";
    case OCTAVE_END_FUNCTION: return "endfunction";
    case OCTAVE_END_CLASSDEF: return "endclassdef";
    case OCTAVE_END_PROPERTIES: return "endproperties";
    case OCTAVE_END_METHODS: return "endmethods";
    case OCTAVE_END_EVENTS: return "endevents";
    case OCTAVE_END_ENUMERATION: return "endenumeration";
    case OCTAVE_END_ARGUMENTS: return "endarguments";
    case OCTAVE_END_SPMD: return "endspmd";
    case OCTAVE_END_NONE: break;
    }
    return "";
}

bool octave_space_tab(char c) { return c == ' ' || c == '\t'; }
bool octave_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool ident_char(char c) { return octave_ident_start(c) || (c >= '0' && c <= '9'); }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool hex_digit(char c) { return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// `{S}*{CCHAR}\{{S}*{NL}` at p: the line opening a block comment.
bool octave_block_comment_at(StrView text, size_t p, char brace, size_t *len) {
    size_t q = p;
    while (octave_space_tab(byte_at(text, q))) q++;
    if (byte_at(text, q) != '%' && byte_at(text, q) != '#') return false;
    if (byte_at(text, q + 1) != brace) return false;
    q += 2;
    while (octave_space_tab(byte_at(text, q))) q++;
    const size_t nl = octave_newline_len(text, q);
    if (!nl) return false;
    *len = q + nl - p;
    return true;
}
// `{S}*{CCHAR}{ANY_EXCEPT_NL}*` at p; returns the end (before the NL) or npos.
size_t octave_line_comment_at(StrView text, size_t p) {
    size_t q = p;
    while (octave_space_tab(byte_at(text, q))) q++;
    if (byte_at(text, q) != '%' && byte_at(text, q) != '#') return SIZE_MAX;
    while (q < text.len && text.ptr[q] != '\n' && text.ptr[q] != '\r') q++;
    if (q >= text.len) return SIZE_MAX;
    return q;
}
// `\.\.\.{ANY_EXCEPT_NL}*{NL}` at p; returns the length.
size_t octave_continuation_at(StrView text, size_t p) {
    if (!(byte_at(text, p) == '.' && byte_at(text, p + 1) == '.' && byte_at(text, p + 2) == '.')) return 0;
    size_t q = p + 3;
    while (q < text.len && text.ptr[q] != '\n' && text.ptr[q] != '\r') q++;
    const size_t nl = octave_newline_len(text, q);
    if (!nl) return 0;
    return q + nl - p;
}
size_t octave_ident_len(StrView text, size_t p) {
    if (!octave_ident_start(byte_at(text, p))) return 0;
    size_t q = p + 1;
    while (ident_char(byte_at(text, q))) q++;
    return q - p;
}
// {FQIDENT}: IDENT ({S}* . {S}* IDENT)*; longest.
size_t octave_qualified_ident_len(StrView text, size_t p) {
    size_t n = octave_ident_len(text, p);
    if (!n) return 0;
    size_t q = p + n;
    for (;;) {
        size_t r = q;
        while (octave_space_tab(byte_at(text, r))) r++;
        if (byte_at(text, r) != '.') break;
        r++;
        while (octave_space_tab(byte_at(text, r))) r++;
        const size_t m = octave_ident_len(text, r);
        if (!m) break;
        q = r + m;
    }
    return q - p;
}
// {FQIDENT}{S}*@{S}*{FQIDENT}
size_t octave_superclass_ref_len(StrView text, size_t p) {
    const size_t a = octave_qualified_ident_len(text, p);
    if (!a) return 0;
    size_t q = p + a;
    while (octave_space_tab(byte_at(text, q))) q++;
    if (byte_at(text, q) != '@') return 0;
    q++;
    while (octave_space_tab(byte_at(text, q))) q++;
    const size_t b = octave_qualified_ident_len(text, q);
    if (!b) return 0;
    return q + b - p;
}
static size_t size_suffix(StrView text, size_t q) {
    if (byte_at(text, q) != 's' && byte_at(text, q) != 'u') return 0;
    if (byte_at(text, q + 1) == '8') return 2;
    if ((byte_at(text, q + 1) == '1' && byte_at(text, q + 2) == '6') || (byte_at(text, q + 1) == '3' && byte_at(text, q + 2) == '2') ||
        (byte_at(text, q + 1) == '6' && byte_at(text, q + 2) == '4'))
        return 3;
    return 0;
}
static size_t digits_len(StrView text, size_t q) {
    if (!digit(byte_at(text, q))) return 0;
    size_t n = 1;
    while (digit(byte_at(text, q + n)) || byte_at(text, q + n) == '_') n++;
    return n;
}
// {REAL_DECIMAL}[IiJj]?
static size_t decimal_len(StrView text, size_t p) {
    size_t q = p;
    const size_t d1 = digits_len(text, q);
    if (d1) {
        q += d1;
        if (byte_at(text, q) == '.') {
            q++;
            q += digits_len(text, q);  // DIGITS\.? or DIGITS?\.DIGITS (both covered)
        }
    } else if (byte_at(text, q) == '.' && digits_len(text, q + 1)) {
        q += 1 + digits_len(text, q + 1);
    } else {
        return 0;
    }
    if (byte_at(text, q) == 'd' || byte_at(text, q) == 'D' || byte_at(text, q) == 'e' || byte_at(text, q) == 'E') {
        size_t r = q + 1;
        if (byte_at(text, r) == '+' || byte_at(text, r) == '-') r++;
        const size_t e = digits_len(text, r);
        if (e) q = r + e;
    }
    if (byte_at(text, q) == 'i' || byte_at(text, q) == 'I' || byte_at(text, q) == 'j' || byte_at(text, q) == 'J') q++;
    return q - p;
}

// Octave's number patterns; 0 when none.
size_t octave_number_len(StrView text, size_t p) {
    size_t best = 0;
    // {BINARY_NUMBER} / {HEXADECIMAL_NUMBER}
    if (byte_at(text, p) == '0' && (byte_at(text, p + 1) == 'b' || byte_at(text, p + 1) == 'B') && (byte_at(text, p + 2) == '0' || byte_at(text, p + 2) == '1')) {
        size_t q = p + 3;
        while (byte_at(text, q) == '0' || byte_at(text, q) == '1' || byte_at(text, q) == '_') q++;
        q += size_suffix(text, q);
        best = q - p > best ? q - p : best;
    }
    if (byte_at(text, p) == '0' && (byte_at(text, p + 1) == 'x' || byte_at(text, p + 1) == 'X') && hex_digit(byte_at(text, p + 2))) {
        size_t q = p + 3;
        while (hex_digit(byte_at(text, q)) || byte_at(text, q) == '_') q++;
        q += size_suffix(text, q);
        best = q - p > best ? q - p : best;
    }
    // {DECIMAL_DIGITS}/\.[\*/\\^\'] -- digits only, but the context counts in the length
    size_t d = 0;
    if (digit(byte_at(text, p))) {
        d = 1;
        while (digit(byte_at(text, p + d)) || byte_at(text, p + d) == '_') d++;
        const char c = byte_at(text, p + d + 1);
        if (byte_at(text, p + d) == '.' && (c == '*' || c == '/' || c == '\\' || c == '^' || c == '\'')) {
            if (d + 2 > best) {
                // Wins over {DECIMAL_NUMBER} when longer (or equal: listed first).
                const size_t dec = decimal_len(text, p);
                if (d + 2 >= dec) return d;
            }
        }
    }
    const size_t decimal = decimal_len(text, p);
    return decimal > best ? decimal : best;
}
OctaveStringScan octave_string_body(StrView text, size_t start, char quote, Str *decoded) {
    size_t pos = start;
    while (pos < text.len) {
        char c = byte_at(text, pos);
        if (c == '\n' || c == '\r') break;
        if (c == quote) {
            if (byte_at(text, pos + 1) != quote) return (OctaveStringScan){pos + 1 - start, NULL};
            str_push(decoded, quote);
            pos += 2;
        } else if (quote == '"' && c == '\\') {
            char escaped = byte_at(text, pos + 1);
            if (escaped >= '0' && escaped <= '7') {
                size_t end = pos + 1;
                unsigned int value = 0;
                while (end <= pos + 3 && byte_at(text, end) >= '0' && byte_at(text, end) <= '7') {
                    value = value * 8 + (unsigned int)(byte_at(text, end) - '0');
                    ++end;
                }
                if (value > 0xff)
                    return (OctaveStringScan){end - start, "invalid octal escape sequence in character string"};
                str_push(decoded, (char)value);
                pos = end;
            } else if (escaped == 'x' && hex_digit(byte_at(text, pos + 2))) {
                pos += 2;
                unsigned int value = 0;
                while (hex_digit(byte_at(text, pos))) {
                    char h = byte_at(text, pos++);
                    value = value * 16 + (unsigned int)(digit(h) ? h - '0' : (h | 0x20) - 'a' + 10);
                }
                str_push(decoded, (char)(value & 0xff));
            } else {
                size_t newline = octave_newline_len(text, pos + 1);
                if (newline) {
                    pos += 1 + newline;
                    continue;
                }
                switch (escaped) {
                case 'a': escaped = '\a'; break;
                case 'b': escaped = '\b'; break;
                case 'f': escaped = '\f'; break;
                case 'n': escaped = '\n'; break;
                case 'r': escaped = '\r'; break;
                case 't': escaped = '\t'; break;
                case 'v': escaped = '\v'; break;
                default: break;
                }
                str_push(decoded, escaped);
                pos += text.len - pos >= 2 ? 2 : 1;
            }
        } else {
            str_push(decoded, c);
            ++pos;
        }
    }
    return (OctaveStringScan){pos - start, "unterminated character string constant"};
}

void octave_cursor_advance(OctaveLexCursor *cursor, StrView text, size_t count) {
    while (count && cursor->pos < text.len) {
        char c = text.ptr[cursor->pos++];
        if (c == '\n' || (c == '\r' && byte_at(text, cursor->pos) != '\n')) {
            ++cursor->line;
            cursor->column = 1;
            cursor->drift = 0;
        } else if (c != '\r') {
            ++cursor->column;
        }
        --count;
    }
}

static bool command_open(char c) { return c == '(' || c == '[' || c == '{'; }

static bool command_close(char c) { return c == ')' || c == ']' || c == '}'; }

static bool command_word_byte(char c) {
    return c != '#' && c != '%' && !octave_space_tab(c) && c != '\r' && c != '\n' && c != '.' && c != ',' &&
           c != ';' && c != '"' && c != '\'' && !command_open(c) && !command_close(c);
}

OctaveCommandStep octave_command_step(StrView text, size_t pos, int depth, bool has_argument) {
    char c = byte_at(text, pos);
    size_t continuation = octave_continuation_at(text, pos);
    if (continuation)
        return has_argument ? (OctaveCommandStep){.action = OCTAVE_COMMAND_FINISH} :
                              (OctaveCommandStep){.action = OCTAVE_COMMAND_CONTINUE, .len = continuation};

    if (c == '#' || c == '%' || c == '\n' || c == '\r' || pos >= text.len) {
        if (has_argument) return (OctaveCommandStep){.action = OCTAVE_COMMAND_FINISH};
        if (c == '#' || c == '%') {
            size_t end = pos + 1;
            while (end < text.len && text.ptr[end] != '\n' && text.ptr[end] != '\r') ++end;
            return (OctaveCommandStep){.action = OCTAVE_COMMAND_COMMENT, .len = end - pos};
        }
        return (OctaveCommandStep){.action = OCTAVE_COMMAND_LINE_END};
    }

    if (c == ';' || (c == ',' && !depth))
        return (OctaveCommandStep){.action = has_argument ? OCTAVE_COMMAND_FINISH : OCTAVE_COMMAND_SEPARATOR};

    size_t end = pos + 1;
    if (command_open(c)) {
        while (command_open(byte_at(text, end))) ++end;
        return (OctaveCommandStep){OCTAVE_COMMAND_APPEND, end - pos, (int)(end - pos)};
    }
    if (command_close(c)) {
        while (command_close(byte_at(text, end))) ++end;
        return (OctaveCommandStep){OCTAVE_COMMAND_APPEND, end - pos, -(int)(end - pos)};
    }
    if ((c == '"' || c == '\'') && !depth) return (OctaveCommandStep){.action = OCTAVE_COMMAND_STRING};
    if (octave_space_tab(c)) {
        while (octave_space_tab(byte_at(text, end))) ++end;
        if (!depth) {
            return has_argument ? (OctaveCommandStep){.action = OCTAVE_COMMAND_FINISH} :
                                  (OctaveCommandStep){.action = OCTAVE_COMMAND_SKIP, .len = end - pos};
        }
    } else if (command_word_byte(c)) {
        while (end < text.len && command_word_byte(text.ptr[end])) ++end;
    }
    return (OctaveCommandStep){.action = OCTAVE_COMMAND_APPEND, .len = end - pos};
}

OctaveLexComment octave_comment_span(const OctaveLexCursor *cursor, size_t source_len,
                                     size_t begin, size_t end, int line, bool block, bool full_line, bool continuation) {
    int end_line = cursor->line - 1;
    if (block) end_line = cursor->line - 2 >= line ? cursor->line - 2 : line;
    else if (full_line) end_line = line;
    return (OctaveLexComment){
        .begin = (int)(begin < source_len ? begin : source_len),
        .end = (int)(end < source_len ? end : source_len),
        .line = line, .end_line = end_line, .block = block,
        .full_line = full_line, .continuation = continuation,
    };
}

static size_t without_line_end(StrView text, size_t begin, size_t end) {
    while (end > begin && (text.ptr[end - 1] == '\n' || text.ptr[end - 1] == '\r')) --end;
    return end;
}

static size_t scan_block_comment(OctaveLexCursor *cursor, StrView text) {
    int depth = 0;
    size_t end = cursor->pos;
    while (cursor->pos < text.len) {
        size_t len;
        if (octave_block_comment_at(text, cursor->pos, '{', &len)) {
            ++depth;
            end = cursor->pos + len;
            octave_cursor_advance(cursor, text, len);
        } else if (octave_block_comment_at(text, cursor->pos, '}', &len)) {
            end = without_line_end(text, cursor->pos, cursor->pos + len);
            octave_cursor_advance(cursor, text, len);
            if (!--depth) break;
        } else {
            end = cursor->pos;
            while (end < text.len && text.ptr[end] != '\n' && text.ptr[end] != '\r') ++end;
            octave_cursor_advance(cursor, text, end - cursor->pos + octave_newline_len(text, end));
        }
    }
    return end;
}

bool octave_comments_scan(OctaveLexCursor *cursor, StrView text, size_t source_len, bool have_pending,
                          OctaveCommentSink emit, void *context, bool *trailing_space) {
    bool matched = false;
    bool after_lone_cr = false;
    for (;;) {
        size_t begin = cursor->pos;
        int line = cursor->line - 1;
        size_t block_len;
        // Line-comment mode rechecks a block opener even after code.
        if (!after_lone_cr && octave_block_comment_at(text, begin, '{', &block_len)) {
            size_t end = scan_block_comment(cursor, text);
            emit(context, octave_comment_span(cursor, source_len, begin, end, line, true, true, false));
            return true;
        }

        size_t end = octave_line_comment_at(text, begin);
        if (end == SIZE_MAX) return matched;
        bool full = !have_pending && (!begin || text.ptr[begin - 1] == '\n' || text.ptr[begin - 1] == '\r');
        if (!full) {
            *trailing_space = octave_space_tab(byte_at(text, begin));
            octave_cursor_advance(cursor, text, end - begin);
            emit(context, octave_comment_span(cursor, source_len, begin, end, line, false, false, false));
            return true;
        }

        size_t newline = octave_newline_len(text, end);
        after_lone_cr = newline == 1 && byte_at(text, end) == '\r';
        octave_cursor_advance(cursor, text, end - begin + newline);
        emit(context, octave_comment_span(cursor, source_len, begin, end, line, false, true, false));
        matched = true;
    }
}

bool octave_continuation_scan(OctaveLexCursor *cursor, StrView text, size_t source_len, size_t len,
                              OctaveCommentSink emit, void *context) {
    size_t begin = cursor->pos + 3;
    size_t start = begin;
    while (octave_space_tab(byte_at(text, start))) ++start;
    size_t end = without_line_end(text, cursor->pos, cursor->pos + len);
    if (start < end)
        emit(context, octave_comment_span(cursor, source_len, begin, end, cursor->line - 1, false, false, true));
    octave_cursor_advance(cursor, text, len);
    return start > begin;
}

void octave_lex_stacks_init(OctaveLexStacks *stacks) {
    *stacks = (OctaveLexStacks){0};
    array_push(&stacks->object_index, false);
    array_push(&stacks->modes, OCTAVE_LEX_INITIAL);
}

void octave_lex_stacks_free(OctaveLexStacks *stacks) {
    array_free(&stacks->nest);
    array_free(&stacks->modes);
    array_free(&stacks->object_index);
    array_free(&stacks->function_name);
    array_free(&stacks->pending);
}

OctaveLexMode octave_lex_mode(const OctaveLexStacks *stacks) {
    return stacks->modes.items[stacks->modes.len - 1];
}

void octave_lex_push_mode(OctaveLexStacks *stacks, OctaveLexMode mode) { array_push(&stacks->modes, mode); }

void octave_lex_pop_mode(OctaveLexStacks *stacks) {
    if (stacks->modes.len > 1) --stacks->modes.len;
}

OctaveNest octave_lex_nest(const OctaveLexStacks *stacks) {
    return stacks->nest.len ? stacks->nest.items[stacks->nest.len - 1] : OCTAVE_NEST_NONE;
}

void octave_lex_push_nest(OctaveLexStacks *stacks, OctaveNest nest) { array_push(&stacks->nest, nest); }

void octave_lex_pop_nest(OctaveLexStacks *stacks) {
    if (stacks->nest.len) --stacks->nest.len;
}

void octave_lex_push_index(OctaveLexStacks *stacks, bool index) { array_push(&stacks->object_index, index); }

void octave_lex_pop_index(OctaveLexStacks *stacks) {
    if (stacks->object_index.len > 1) --stacks->object_index.len;
    else stacks->object_index.items[0] = false;
}

bool octave_lex_index_front(const OctaveLexStacks *stacks) {
    return stacks->object_index.items[stacks->object_index.len - 1];
}

bool octave_lex_inside_index(const OctaveLexStacks *stacks) {
    for (size_t i = 0; i < stacks->object_index.len; ++i)
        if (stacks->object_index.items[i]) return true;
    return false;
}

bool octave_lex_matrix_spacing(const OctaveLexStacks *stacks) {
    OctaveNest nest = octave_lex_nest(stacks);
    return nest == OCTAVE_NEST_BRACKET || (nest == OCTAVE_NEST_BRACE && !octave_lex_index_front(stacks));
}

bool octave_lex_has_function_name(const OctaveLexStacks *stacks) {
    return stacks->function_name.len && stacks->function_name.items[stacks->function_name.len - 1];
}

void octave_lex_begin_function_name(OctaveLexStacks *stacks) { array_push(&stacks->function_name, false); }

void octave_lex_finish_function_name(OctaveLexStacks *stacks) {
    if (stacks->function_name.len) stacks->function_name.items[stacks->function_name.len - 1] = true;
}

void octave_lex_pop_function_name(OctaveLexStacks *stacks) {
    if (stacks->function_name.len) --stacks->function_name.len;
}

void octave_lex_unput(OctaveLexStacks *stacks, char value) { array_push(&stacks->pending, value); }

char octave_lex_take_pending(OctaveLexStacks *stacks) {
    return stacks->pending.len ? stacks->pending.items[--stacks->pending.len] : '\0';
}

bool octave_binary_operator(StrView op) {
    static const char *const ops[] = {
        "+", "-", "@", "~", "!", "*", "/", ":", "=", "+=", "&=", "/=", "./", "./=", ".\\", ".\\=",
        ".*", ".*=", ".^", ".^=", "&", "&&", "==", ">=", ">", "<=", "<", "!=", "~=", "|", "||",
        "\\", "\\=", "*=", "|=", "^", "^=", "-=",
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); ++i)
        if (sv_eq_cstr(op, ops[i])) return true;
    return false;
}

OctaveOperatorStep octave_operator_step(StrView text, size_t pos, bool may_be_command, bool previous_space,
                                        bool matrix_spacing, bool previous_op) {
    static const char *const ops[] = {
        ".*=", "./=", ".\\=", ".^=", ".*", "./", ".\\", ".^", ".'", "<=", "==", "!=", "~=", ">=", "&&", "||",
        "++", "--", "+=", "-=", "*=", "/=", "\\=", "^=", "&=", "|=", ":", "&", "|", "<", ">", "*",
        "/", "\\", "^", ";", "+", "-", "~", "!", ",", ".", "=",
    };
    StrView remaining = sv_tail(text, pos);
    OctaveOperatorStep step = {.action = OCTAVE_OPERATOR_ERROR};
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); ++i) {
        StrView spelling = sv_from_cstr(ops[i]);
        if (sv_starts_with(remaining, spelling)) {
            step.spelling = ops[i];
            step.len = spelling.len;
            break;
        }
    }

    if (!step.spelling) {
        if (may_be_command && previous_space) step.action = OCTAVE_OPERATOR_COMMAND;
        return step;
    }

    StrView op = sv_make(step.spelling, step.len);
    step.action = OCTAVE_OPERATOR_EMIT;
    if (sv_eq_cstr(op, ";") || sv_eq_cstr(op, ",")) {
        step.action = OCTAVE_OPERATOR_SEPARATOR;
    } else if (sv_eq_cstr(op, ".")) {
        step.action = may_be_command && previous_space ? OCTAVE_OPERATOR_COMMAND : OCTAVE_OPERATOR_DOT;
    } else if (!sv_eq_cstr(op, "\\") && !sv_eq_cstr(op, ".'") && !sv_eq_cstr(op, "=")) {
        bool space_after = octave_space_tab(byte_at(text, pos + step.len));
        if (may_be_command && previous_space && !space_after) {
            step.action = OCTAVE_OPERATOR_COMMAND;
        } else if ((sv_eq_cstr(op, "+") || sv_eq_cstr(op, "-") || sv_eq_cstr(op, "~") || sv_eq_cstr(op, "!") ||
                    sv_eq_cstr(op, "++") || sv_eq_cstr(op, "--")) &&
                   !may_be_command && matrix_spacing && previous_space && !previous_op &&
                   !((sv_eq_cstr(op, "+") || sv_eq_cstr(op, "-")) && space_after)) {
            step.action = OCTAVE_OPERATOR_COMMA;
        }
    }
    return step;
}

static bool word_in(StrView word, const char *const *choices, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(word, choices[i])) return true;
    return false;
}

static bool keyword_in_context(OctaveLexFeedback *state, OctaveLexStacks *stacks, StrView word, bool first_token) {
    if (!octave_keyword(word)) return false;

    // A plain `arguments` behaves as a name but never starts a command.
    bool prior_bos = state->at_bos;
    state->at_bos = false;
    static const char *const statement_followers[] = {
        "break", "catch", "continue", "else", "otherwise", "return", "unwind_protect_cleanup",
        "try", "unwind_protect", "spmd",
    };
    static const char *const class_elements[] = {"enumeration", "events", "methods", "properties"};
    if (word_in(word, statement_followers, sizeof(statement_followers) / sizeof(*statement_followers))) {
        state->at_bos = true;
    } else if (sv_eq_cstr(word, "persistent") || sv_eq_cstr(word, "global")) {
        state->looking_at_decl_list = true;
    } else if (sv_eq_cstr(word, "end") &&
               (octave_lex_inside_index(stacks) ||
                (state->defining_fcn && !state->looking_at_return_list && !octave_lex_has_function_name(stacks)))) {
        state->at_bos = prior_bos;
        return false;
    } else if (octave_end_type(word) != OCTAVE_END_NONE) {
        state->at_bos = true;
    } else if (sv_eq_cstr(word, "for") || sv_eq_cstr(word, "parfor") || sv_eq_cstr(word, "while")) {
        ++state->looping;
    } else if (sv_eq_cstr(word, "do")) {
        state->at_bos = true;
        ++state->looping;
    } else if (sv_eq_cstr(word, "get") || sv_eq_cstr(word, "set")) {
        if (!state->maybe_classdef_get_set_method) {
            state->at_bos = prior_bos;
            return false;
        }
    } else if (word_in(word, class_elements, sizeof(class_elements) / sizeof(*class_elements))) {
        if (!state->classdef_element_names_are_keywords) {
            state->at_bos = prior_bos;
            return false;
        }
    } else if (sv_eq_cstr(word, "classdef")) {
        if (first_token) {
            state->reading_classdef_file = true;
            state->reading_script_file = false;
        }
    } else if (sv_eq_cstr(word, "function")) {
        ++state->defining_fcn;
        octave_lex_begin_function_name(stacks);
        if (first_token) {
            state->reading_fcn_file = true;
            state->reading_script_file = false;
        }
    } else if (sv_eq_cstr(word, "arguments") && !state->arguments_is_keyword) {
        return false;
    }
    return true;
}

OctaveWord octave_lex_word(OctaveLexFeedback *state, OctaveLexStacks *stacks, StrView word, bool first_token) {
    if (state->looking_at_indirect_ref) {
        state->looking_for_object_index = true;
        return (OctaveWord){OCTAVE_WORD_FIELD, false};
    }
    if (keyword_in_context(state, stacks, word, first_token)) {
        state->looking_for_object_index = false;
        return (OctaveWord){OCTAVE_WORD_KEYWORD, false};
    }
    static const char *const value_names[] = {"e", "pi", "I", "i", "J", "j", "Inf", "inf", "NaN", "nan"};
    bool command = state->at_bos && !state->parsing_anon_fcn_body &&
                   !word_in(word, value_names, sizeof(value_names) / sizeof(*value_names));
    if (!sv_eq_cstr(word, "end")) state->looking_for_object_index = true;
    state->at_bos = false;
    return (OctaveWord){OCTAVE_WORD_NAME, command};
}

static int token_offset(size_t pos, size_t source_len) { return (int)(pos < source_len ? pos : source_len); }

OctaveTokenSpan octave_token_span(const OctaveLexCursor *cursor, size_t source_len, OctaveTokenKind kind) {
    int offset = token_offset(cursor->pos, source_len);
    return (OctaveTokenSpan){
        .kind = kind, .begin = offset, .end = offset, .line = cursor->line - 1, .col = cursor->column - 1,
        .after_line = cursor->line, .after_col = cursor->column + cursor->drift,
    };
}

OctaveTokenSpan octave_token_consume(OctaveLexCursor *cursor, StrView text, size_t source_len,
                                    OctaveTokenKind kind, size_t len) {
    OctaveTokenSpan token = octave_token_span(cursor, source_len, kind);
    octave_cursor_advance(cursor, text, len);
    token.end = token_offset(cursor->pos, source_len);
    token.after_line = cursor->line;
    token.after_col = cursor->column + cursor->drift;
    return token;
}

OctaveTokenSpan octave_token_synthetic(OctaveLexCursor *cursor, size_t source_len, OctaveTokenKind kind) {
    ++cursor->drift;
    OctaveTokenSpan token = octave_token_span(cursor, source_len, kind);
    token.synthetic = true;
    return token;
}

OctaveTokenSpan octave_token_error(const OctaveLexCursor *cursor, size_t source_len, int line, int column) {
    OctaveTokenSpan token = octave_token_span(cursor, source_len, OCTAVE_TOKEN_LexError);
    token.after_line = line;
    token.after_col = column + (line == cursor->line ? cursor->drift : 0);
    return token;
}

void octave_token_count(OctaveTokenCounter *counter, OctaveLexFeedback *feedback, OctaveTokenKind kind, bool count) {
    if (kind != OCTAVE_TOKEN_Semi && kind != OCTAVE_TOKEN_Comma && kind != OCTAVE_TOKEN_Newline)
        feedback->arguments_is_keyword = false;
    if (kind != OCTAVE_TOKEN_Newline && count) ++counter->count;
}

void octave_command_arg_reset(OctaveCommandArg *arg) {
    str_clear(&arg->text);
    arg->begin = -1;
    arg->depth = 0;
}

void octave_command_arg_start(OctaveCommandArg *arg, const OctaveLexCursor *cursor, size_t source_len) {
    if (arg->begin >= 0) return;
    arg->begin = token_offset(cursor->pos, source_len);
    arg->line = cursor->line - 1;
    arg->col = cursor->column - 1;
}

OctaveTokenSpan octave_command_arg_span(const OctaveCommandArg *arg, const OctaveLexCursor *cursor, size_t source_len) {
    OctaveTokenSpan token = octave_token_span(cursor, source_len, OCTAVE_TOKEN_SqString);
    if (arg->begin >= 0) token.begin = arg->begin;
    token.line = arg->line;
    token.col = arg->col;
    token.command_arg = true;
    return token;
}
