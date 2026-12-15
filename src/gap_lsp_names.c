#include "gap_lsp_names.h"

#include "gap_cursor.h"

#include <ctype.h>
#include <string.h>

static const GapBinder binders[] = {
    {"BindGlobal", false, NULL, 13},
    {"BindConstant", false, NULL, 14},
    {"DeclareGlobalFunction", false, NULL, 12},
    {"DeclareGlobalVariable", false, NULL, 13},
    {"DeclareGlobalName", false, NULL, 13},
    {"DeclareOperation", false, NULL, 6},
    {"DeclareOperationKernel", false, NULL, 6},
    {"DeclareConstructor", false, NULL, 6},
    {"DeclareConstructorKernel", false, NULL, 6},
    {"DeclareAttribute", true, NULL, 7},
    {"DeclareAttributeKernel", true, NULL, 7},
    {"DeclareProperty", true, NULL, 7},
    {"DeclarePropertyKernel", true, NULL, 7},
    {"DeclareSynonymAttr", true, NULL, 7},
    {"DeclareSynonym", false, NULL, 12},
    {"DeclareFilter", false, NULL, 5},
    {"DeclareCategory", false, NULL, 5},
    {"DeclareCategoryKernel", false, NULL, 5},
    {"DeclareRepresentation", false, NULL, 5},
    {"DeclareRepresentationKernel", false, NULL, 5},
    {"DeclareInfoClass", false, NULL, 14},
    {"DeclareCategoryCollections", false, "Collection", 5},
    {"DeclareCategoryFamily", false, "Family", 5},
};

bool gap_lsp_installer(StrView callee) {
    return sv_eq(callee, SV_LIT("InstallGlobalFunction")) || sv_eq(callee, SV_LIT("InstallValue")) || sv_eq(callee, SV_LIT("InstallFlushableValue")) ||
           sv_eq(callee, SV_LIT("InstallMethod")) || sv_eq(callee, SV_LIT("InstallOtherMethod")) || sv_eq(callee, SV_LIT("InstallImmediateMethod")) ||
           sv_eq(callee, SV_LIT("InstallTrueMethod")) || sv_eq(callee, SV_LIT("InstallMethodWithRandomSource")) ||
           sv_eq(callee, SV_LIT("InstallEarlyMethod")) || sv_eq(callee, SV_LIT("InstallSynonym"));
}

const char *gap_lsp_kind_word(const char *kind) {
    if (strcmp(kind, "Func") == 0) return "function";
    if (strcmp(kind, "Oper") == 0) return "operation";
    if (strcmp(kind, "Meth") == 0) return "method";
    if (strcmp(kind, "Constr") == 0) return "constructor";
    if (strcmp(kind, "Attr") == 0) return "attribute";
    if (strcmp(kind, "Prop") == 0) return "property";
    if (strcmp(kind, "Filt") == 0) return "filter";
    if (strcmp(kind, "Repr") == 0) return "representation";
    if (strcmp(kind, "Coll") == 0) return "collections category";
    if (strcmp(kind, "Fam") == 0) return "family";
    if (strcmp(kind, "InfoClass") == 0) return "info class";
    if (strcmp(kind, "Var") == 0) return "variable";
    return "name";
}

const GapVocabEntry *gap_lsp_vocab_lower_bound(StrView name) {
    size_t lo = 0, hi = kGapVocabSize;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(kGapVocab[mid].name), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    return kGapVocab + lo;
}

const char *const *gap_lsp_global_lower_bound(StrView name) {
    size_t lo = 0, hi = kGapGlobalsSize;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(kGapGlobals[mid]), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    return kGapGlobals + lo;
}

static bool stray_startup_name(StrView name) {
    if (name.len > 5 || sv_eq(name, SV_LIT("last")) || sv_eq(name, SV_LIT("last2")) || sv_eq(name, SV_LIT("last3")))
        return false;
    for (size_t i = 0; i < name.len; i++) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (!islower(c) && !isdigit(c)) return false;
    }
    return true;
}

bool gap_lsp_known_global(StrView name) {
    if (stray_startup_name(name)) return false;
    const char *const *entry = gap_lsp_global_lower_bound(name);
    return entry != kGapGlobals + kGapGlobalsSize && sv_eq_cstr(name, *entry);
}

bool gap_lsp_documented(StrView name) {
    const GapVocabEntry *entry = gap_lsp_vocab_lower_bound(name);
    return entry != kGapVocab + kGapVocabSize && sv_eq_cstr(name, entry->name);
}

int gap_lsp_completion_kind(const char *kind) {
    if (strcmp(kind, "Func") == 0) return 3;
    if (strcmp(kind, "Oper") == 0 || strcmp(kind, "Meth") == 0 || strcmp(kind, "Constr") == 0) return 2;
    if (strcmp(kind, "Attr") == 0 || strcmp(kind, "Prop") == 0) return 10;
    if (strcmp(kind, "Filt") == 0 || strcmp(kind, "Repr") == 0 || strcmp(kind, "Coll") == 0 || strcmp(kind, "Fam") == 0)
        return 7;
    return strcmp(kind, "InfoClass") == 0 ? 21 : 6;
}

const GapBinder *gap_lsp_find_binder(StrView callee) {
    for (size_t i = 0; i < sizeof binders / sizeof binders[0]; i++) {
        if (sv_eq_cstr(callee, binders[i].callee)) return &binders[i];
    }
    return NULL;
}

void gap_lsp_bound_names(const GapBinder *binder, StrView name, StrList *out) {
    if (binder->suffix) {
        Str bound = str_from(name);
        str_append_cstr(&bound, binder->suffix);
        strlist_push(out, str_view(&bound));
        str_free(&bound);
        return;
    }
    strlist_push(out, name);
    if (binder->has_set) {
        Str bound = str_from(SV_LIT("Has"));
        str_append(&bound, name);
        strlist_push(out, str_view(&bound));
        str_set(&bound, SV_LIT("Set"));
        str_append(&bound, name);
        strlist_push(out, str_view(&bound));
        str_free(&bound);
    }
}

bool gap_lsp_ident_char(int c) { return isalnum(c) || c == '_' || c == '@'; }

bool gap_lsp_valid_identifier(StrView name) {
    if (!name.len || gap_scan_keyword(name) != GAP_TOKEN_Ident) return false;
    bool alpha = false;
    for (size_t i = 0; i < name.len; i++) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (!gap_lsp_ident_char(c)) return false;
        if (!isdigit(c)) alpha = true;
    }
    return alpha;
}

static StrView bound_string(StrView text, const GapScanToken *token) {
    StrView spelling = sv_sub(text, token->begin, token->end - token->begin);
    if (spelling.len < 3 || spelling.ptr[0] != '"' || spelling.ptr[spelling.len - 1] != '"') return (StrView){0};
    StrView name = sv_sub(spelling, 1, spelling.len - 2);
    return gap_lsp_valid_identifier(name) ? name : (StrView){0};
}

static void autoreadable_names(const GapScanToken *tokens, size_t count, size_t start, StrView text, StrList *names) {
    int depth = 0;
    for (size_t i = start; i < count && tokens[i].kind != GAP_TOKEN_Eof; i++) {
        GapTokenKind token = tokens[i].kind;
        if (token == GAP_TOKEN_LParen || token == GAP_TOKEN_LBracket) depth++;
        if ((token == GAP_TOKEN_RParen || token == GAP_TOKEN_RBracket) && --depth == 0) break;
        if (token == GAP_TOKEN_String && depth == 2) {
            StrView name = bound_string(text, &tokens[i]);
            if (name.ptr) strlist_push(names, name);
        }
    }
}

static void unique_names(StrList *names) {
    strlist_sort(names);
    size_t write = 0;
    for (size_t read = 0; read < names->len; read++) {
        if (write && sv_eq(str_view(&names->items[write - 1]), str_view(&names->items[read]))) {
            str_free(&names->items[read]);
        } else {
            names->items[write++] = names->items[read];
        }
    }
    names->len = write;
}

StrList gap_lsp_top_level_names(StrView text) {
    GapCursor cursor;
    gap_cursor_init(&cursor, text);
    do {
        gap_cursor_advance(&cursor);
    } while (gap_cursor_token(&cursor)->kind != GAP_TOKEN_Eof);
    StrList names = {0};
    const GapScanToken *tokens = cursor.tokens.items;
    size_t count = cursor.tokens.len;
    int functions = 0;
    for (size_t i = 0; i < count; i++) {
        const GapScanToken *token = &tokens[i];
        if (token->kind == GAP_TOKEN_Function) functions++;
        if (token->kind == GAP_TOKEN_End && functions > 0) functions--;
        if (functions || token->kind != GAP_TOKEN_Ident) continue;
        GapTokenKind previous = i ? tokens[i - 1].kind : GAP_TOKEN_Eof;
        if (previous == GAP_TOKEN_Dot || previous == GAP_TOKEN_BangDot) continue;
        GapTokenKind next = i + 1 < count ? tokens[i + 1].kind : GAP_TOKEN_Eof;
        StrView name = str_view(&token->name);
        if (next == GAP_TOKEN_Assign || previous == GAP_TOKEN_For) {
            strlist_push(&names, name);
        } else if (next == GAP_TOKEN_LParen) {
            if (sv_eq(name, SV_LIT("DeclareAutoreadableVariables"))) {
                autoreadable_names(tokens, count, i + 1, text, &names);
            } else if (i + 2 < count && tokens[i + 2].kind == GAP_TOKEN_String) {
                const GapBinder *binder = gap_lsp_find_binder(name);
                if (!binder) continue;
                StrView bound = bound_string(text, &tokens[i + 2]);
                if (bound.ptr) gap_lsp_bound_names(binder, bound, &names);
            }
        }
    }
    gap_cursor_free(&cursor);
    unique_names(&names);
    return names;
}
