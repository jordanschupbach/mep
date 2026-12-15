#include "apl_control.h"

const AplControlPair *apl_control_pair(StrView word) {
    static const AplControlPair pairs[] = {
        {"IF", "ENDIF", false}, {"FOR", "ENDFOR", true}, {"WHILE", "ENDWHILE", true},
        {"REPEAT", "ENDREPEAT", true}, {"SELECT", "ENDSELECT", false}, {"TRAP", "ENDTRAP", false},
        {"WITH", "ENDWITH", false}, {"HOLD", "ENDHOLD", false}, {"SECTION", "ENDSECTION", false},
        {"PROPERTY", "ENDPROPERTY", false}, {"DISPOSABLE", "ENDDISPOSABLE", false},
        {"NAMESPACE", "ENDNAMESPACE", false}, {"CLASS", "ENDCLASS", false}, {"INTERFACE", "ENDINTERFACE", false},
    };
    for (size_t i = 0; i < sizeof(pairs) / sizeof(*pairs); i++) {
        if (sv_eq_cstr(word, pairs[i].open)) return &pairs[i];
    }
    return NULL;
}

bool apl_control_is_end(StrView word) {
    return sv_starts_with(word, SV_LIT("END"));
}

bool apl_control_matches_end(const AplControlPair *pair, StrView word) {
    return sv_eq(word, SV_LIT("END")) || sv_eq_cstr(word, pair->close);
}

bool apl_control_matches_until(const AplControlPair *pair) {
    const StrView opener = sv_from_cstr(pair->open);
    return sv_eq(opener, SV_LIT("REPEAT")) || sv_eq(opener, SV_LIT("WHILE"));
}
