#include "lisp_lsp_features.h"

// The features the analysis assumes hold. Conservative: the common
// denominator of SBCL on 64-bit Linux, which is what the generated name
// table describes, plus what every implementation shares.
static const char *const kTrueFeatures[] = {
    "COMMON-LISP", "ANSI-CL", "SBCL", "X86-64", "64-BIT", "UNIX", "LINUX", "ELF", "LITTLE-ENDIAN",
    "SB-THREAD", "SB-UNICODE", "IEEE-FLOATING-POINT", "GENCGC", "SB-PACKAGE-LOCKS", "ASDF", "ASDF2", "ASDF3",
    "ASDF3.1", "ASDF3.2", "ASDF3.3", "ASDF-UNICODE", "OS-UNIX", "SB-DOC", "SB-LDB", "SB-CORE-COMPRESSION",
};

// Features that are false on that platform but name a real one: code
// under `#+ccl` is live code, just not for this image.
static const char *const kOtherFeatures[] = {
    "CCL", "CLOZURE", "CLOZURE-COMMON-LISP", "OPENMCL", "ECL", "CLISP", "ALLEGRO", "EXCL", "FRANZ-INC",
    "LISPWORKS", "LISPWORKS-PERSONAL-EDITION", "ABCL", "ARMEDBEAR", "CMU", "CMUCL", "CMU19", "CMU20", "SCL",
    "MKCL", "CLASP", "GENERA", "MCL", "CORMANLISP", "XCL", "MEZZANO", "WINDOWS", "WIN32", "MSWINDOWS",
    "OS-WINDOWS", "DARWIN", "MACOS", "MACOSX", "OS-MACOSX", "X86", "PPC", "ARM", "ARM64", "32-BIT",
    "BIG-ENDIAN", "LISPWORKS6", "LISPWORKS7", "LISPWORKS8", "MSVC", "ANDROID", "FREEBSD", "OPENBSD", "NETBSD",
};

typedef enum Truth { FEATURE_UNKNOWN, FEATURE_TRUE, FEATURE_FALSE } Truth;

typedef struct FeatureValue {
    Truth value;
    bool constant;
} FeatureValue;

static Truth negate(Truth value) {
    if (value == FEATURE_TRUE) return FEATURE_FALSE;
    if (value == FEATURE_FALSE) return FEATURE_TRUE;
    return FEATURE_UNKNOWN;
}

static FeatureValue evaluate(const void *tree, LispAnalysisNodeAt at, int index) {
    LispAnalysisNode node = at(tree, index);
    if (node.kind == LISP_READER_SYMBOL) {
        if (sv_eq_cstr(node.name, "NIL")) return (FeatureValue){FEATURE_FALSE, true};
        for (size_t i = 0; i < sizeof(kTrueFeatures) / sizeof(*kTrueFeatures); ++i)
            if (sv_eq_cstr(node.name, kTrueFeatures[i])) return (FeatureValue){FEATURE_TRUE, false};
        for (size_t i = 0; i < sizeof(kOtherFeatures) / sizeof(*kOtherFeatures); ++i)
            if (sv_eq_cstr(node.name, kOtherFeatures[i])) return (FeatureValue){FEATURE_FALSE, false};
        return (FeatureValue){0};
    }
    if (node.kind != LISP_READER_LIST) return (FeatureValue){0};
    if (!node.count) return (FeatureValue){FEATURE_FALSE, true};

    LispAnalysisNode op = at(tree, node.children[0]);
    if (op.kind != LISP_READER_SYMBOL) return (FeatureValue){0};
    if (sv_eq_cstr(op.name, "NOT")) {
        if (node.count != 2) return (FeatureValue){0};
        FeatureValue result = evaluate(tree, at, node.children[1]);
        result.value = negate(result.value);
        return result;
    }
    bool is_and = sv_eq_cstr(op.name, "AND");
    if (!is_and && !sv_eq_cstr(op.name, "OR")) return (FeatureValue){0};

    bool all_constant = true, any_unknown = false;
    Truth decisive = is_and ? FEATURE_FALSE : FEATURE_TRUE;
    for (size_t i = 1; i < node.count; ++i) {
        FeatureValue value = evaluate(tree, at, node.children[i]);
        if (value.value == decisive) return value;
        if (value.value == FEATURE_UNKNOWN) any_unknown = true;
        if (!value.constant) all_constant = false;
    }
    if (any_unknown) return (FeatureValue){0};
    return (FeatureValue){negate(decisive), all_constant};
}

LispFeatureState lisp_lsp_feature_state(const void *tree, LispAnalysisNodeAt at, int expression, bool negated) {
    FeatureValue feature = evaluate(tree, at, expression);
    if (negated) feature.value = negate(feature.value);
    if (feature.value == FEATURE_TRUE) return LISP_FEATURE_ACTIVE;
    if (feature.value == FEATURE_FALSE && feature.constant) return LISP_FEATURE_DEAD;
    return LISP_FEATURE_OTHER;
}
