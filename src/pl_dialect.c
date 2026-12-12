#include "pl_dialect.h"

#include <ctype.h>

static bool starts_word(StrView s, const char *word) {
    const StrView w = sv_from_cstr(word);
    return sv_starts_with(s, w) && (s.len == w.len || !(isalnum((unsigned char)s.ptr[w.len]) || s.ptr[w.len] == '_'));
}

const char *pl_dialect(StrView text) {
    if (text.len > 8192) text.len = 8192;
    int prolog = 0, perl = 0;
    size_t pos = 0;
    bool first = true;
    bool in_pod = false;
    while (pos < text.len) {
        size_t end = sv_find_char(text, '\n', pos);
        if (end == SV_NPOS) end = text.len;
        StrView line = sv_sub(text, pos, end - pos);
        pos = end + 1;
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') line.len--;
        if (first && line.len > 2 && line.ptr[0] == '#' && line.ptr[1] == '!') {
            first = false;
            if (sv_find(line, SV_LIT("perl"), 0) != SV_NPOS) return "perl";
            if (sv_find(line, SV_LIT("swipl"), 0) != SV_NPOS || sv_find(line, SV_LIT("prolog"), 0) != SV_NPOS ||
                sv_find(line, SV_LIT("gprolog"), 0) != SV_NPOS) {
                return "prolog";
            }
            continue;
        }
        first = false;
        if (line.len >= 2 && line.ptr[0] == '=' && isalpha((unsigned char)line.ptr[1])) {
            in_pod = !sv_eq(sv_sub(line, 0, 4), SV_LIT("=cut"));
            perl += 2;
            continue;
        }
        if (in_pod) continue;
        size_t i = 0;
        while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
        const StrView s = sv_tail(line, i);
        if (s.len == 0) continue;
        const char c0 = s.ptr[0];
        if (c0 == '%' && (s.len == 1 || s.ptr[1] == ' ' || s.ptr[1] == '\t' || s.ptr[1] == '%' || s.ptr[1] == '!')) {
            prolog++;
            continue;
        }
        if (c0 == '#') continue;
        if (i == 0 && s.len >= 2 && c0 == ':' && s.ptr[1] == '-') {
            prolog += 3;
            continue;
        }
        if (i == 0 && islower((unsigned char)c0) && sv_find(s, SV_LIT(":-"), 0) != SV_NPOS &&
            sv_find_char(s, '$', 0) == SV_NPOS && sv_find_char(s, ';', 0) == SV_NPOS) {
            prolog += 2;
            continue;
        }
        static const char *const kPerlStarts[] = {"use",   "my",      "our",   "sub",     "package", "print",
                                                  "require", "local", "BEGIN", "__END__", "__DATA__"};
        bool perl_start = c0 == '$' || c0 == '@';
        for (size_t k = 0; !perl_start && k < sizeof kPerlStarts / sizeof kPerlStarts[0]; k++)
            perl_start = starts_word(s, kPerlStarts[k]);
        if (perl_start) {
            perl += 2;
            continue;
        }
        const char last = s.ptr[s.len - 1];
        if (last == ';' || last == '{' || last == '}') perl++;
        if (perl + prolog > 40) break;
    }
    return prolog > perl ? "prolog" : "perl";
}
