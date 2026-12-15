#include "fortran_parse_fixed.h"
#include "fortran_parse_token_access.h"

// Every keyword a statement can begin with (joined spellings included), for
// fixed form's blank-free statements (`CALLFOO(X)`, `GOTO10`, `DO10I=1,N`).
static const char *const lead_words[] = {
    "doubleprecision", "doublecomplex", "blockdata", "selectcase", "selecttype", "selectrank", "errorstop",
    "elseif", "elsewhere", "endfile", "implicit", "subroutine", "function", "program", "module", "submodule",
    "character", "integer", "logical", "complex", "real", "byte", "dimension", "parameter", "equivalence",
    "common", "data", "external", "intrinsic", "save", "entry", "format", "include", "assign", "goto",
    "continue", "call", "return", "stop", "pause", "print", "read", "write", "open", "close", "inquire",
    "rewind", "backspace", "do", "if", "else", "end", "namelist", "allocatable", "allocate", "deallocate",
    "pointer", "target", "optional", "intent", "contains", "interface", "use", "cycle", "exit", "where",
    "nullify", "recursive", "pure", "elemental", NULL};
// Words that begin a statement but are not split off (they are whole words already,
// or begin a two-word keyword: `double precision`, `go to`, `block data`).
static const char *const whole_words[] = {
    "double", "go", "block", "select", "error", "type", "class", "procedure", "abstract", "generic", "final",
    "sequence", "import", "enum", "enumerator", "associate", "critical", "change", "sync", "lock", "unlock",
    "event", "fail", "form", "rank", "case", "flush", "wait", "value", "volatile", "protected", "public",
    "private", "contiguous", "asynchronous", "bind", "codimension", "impure", "non_recursive", "forall",
    "casedefault", "typeis", "classis", "classdefault", "dowhile", "doconcurrent", "elseif", "automatic",
    "static", "structure", "record", "union", "map", "virtual", "options", "dimension", NULL};

static bool has_word(const char *const *words, StrView word) {
    for (; *words; words++) {
        if (sv_eq_cstr(word, *words)) return true;
    }
    return false;
}

static bool name_or_integer(FortranExprToken token) {
    return token.kind == FORTRAN_TOKEN_NAME || token.kind == FORTRAN_TOKEN_INT;
}

bool fortran_fixed_merge_name(FortranExprTokens tokens, size_t index, FortranFixedName *merged) {
    FortranExprToken first = fortran_token_at(tokens, index);
    if (first.kind != FORTRAN_TOKEN_NAME || !name_or_integer(fortran_token_at(tokens, index + 1)) ||
        has_word(lead_words, first.lower) || has_word(whole_words, first.lower)) return false;
    for (const char *const *p = lead_words; *p; p++) {
        if (sv_starts_with(first.lower, sv_from_cstr(*p))) return false;
    }
    size_t end = index + 2;
    while (name_or_integer(fortran_token_at(tokens, end))) end++;
    if (!fortran_token_is_op(tokens, end, "=") && !fortran_token_is_op(tokens, end, "(") &&
        !fortran_token_is_op(tokens, end, "%")) return false;
    *merged = (FortranFixedName){
        .text = str_from(first.text), .lower = str_from(first.lower),
        .end_index = end, .end = fortran_token_at(tokens, end - 1).end,
    };
    for (size_t i = index + 1; i < end; i++) {
        FortranExprToken part = fortran_token_at(tokens, i);
        str_append(&merged->text, part.text);
        str_append(&merged->lower, part.lower);
    }
    return true;
}

size_t fortran_fixed_split_keyword(FortranExprToken token, FortranExprToken split[3]) {
    StrView word = token.lower;
    if (token.kind != FORTRAN_TOKEN_NAME || !word.len || has_word(lead_words, word) ||
        has_word(whole_words, word)) return 0;
    if (word.len > 3 && sv_starts_with(word, SV_LIT("end")) && has_word(lead_words, sv_tail(word, 3))) return 0;

    for (const char *const *p = lead_words; *p; p++) {
        StrView keyword = sv_from_cstr(*p);
        if (word.len <= keyword.len || !sv_starts_with(word, keyword)) continue;
        FortranExprToken head = token;
        head.text = sv_sub(token.text, 0, keyword.len);
        head.lower = sv_sub(word, 0, keyword.len);
        head.end = (FortranSourcePos){token.pos.line, token.pos.col + (int)keyword.len};
        split[0] = head;

        FortranExprToken tail = token;
        tail.text = sv_tail(token.text, keyword.len);
        tail.lower = sv_tail(word, keyword.len);
        tail.pos = head.end;
        size_t digits = 0;
        while (digits < tail.text.len && tail.text.ptr[digits] >= '0' && tail.text.ptr[digits] <= '9') digits++;
        if (!digits) {
            split[1] = tail;
            return 2;
        }
        FortranExprToken label = tail;
        label.kind = FORTRAN_TOKEN_INT;
        label.text = label.lower = sv_sub(tail.text, 0, digits);
        label.end = (FortranSourcePos){tail.pos.line, tail.pos.col + (int)digits};
        split[1] = label;
        if (digits == tail.text.len) return 2;

        tail.text = sv_tail(tail.text, digits);
        tail.lower = sv_tail(tail.lower, digits);
        tail.pos = label.end;
        split[2] = tail;
        return 3;
    }
    return 0;
}

bool fortran_construct_prefix(FortranExprTokens tokens, size_t index) {
    return fortran_token_is_name(tokens, index) && fortran_token_is_op(tokens, index + 1, ":") &&
           !fortran_token_is_op(tokens, index + 2, ":");
}
