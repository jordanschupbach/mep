#include "swift_lsp_internal.h"
const char *kind_word(DeclKind k) {
    switch (k) {
        case DK_CLASS: return "class";
        case DK_STRUCT: return "struct";
        case DK_ENUM: return "enum";
        case DK_ACTOR: return "actor";
        case DK_PROTOCOL: return "protocol";
        case DK_EXTENSION: return "extension";
        case DK_FUNC: return "func";
        case DK_INIT: return "init";
        case DK_DEINIT: return "deinit";
        case DK_SUBSCRIPT: return "subscript";
        case DK_VAR: return "var";
        case DK_LET: return "let";
        case DK_CASE: return "case";
        case DK_TYPEALIAS: return "typealias";
        case DK_ASSOCIATEDTYPE: return "associatedtype";
        case DK_IMPORT: return "import";
        case DK_MACRO: return "macro";
    }
    return "";
}
StrView param_text(Arena *a, Param p) {
    StrView label = sv_eq(p.label, p.name) ? p.name : indexed_concat(a, p.label, SV_LIT(" "), p.name);
    return indexed_concat(a, label, p.type.len ? SV_LIT(": ") : SV_LIT(""), p.type,
                          p.has_default ? SV_LIT(" = ...") : SV_LIT(""));
}
StrView render_doc(Arena *a, StrView doc) {
    if (sv_find(doc, SV_LIT("``"), 0) == SV_NPOS) return doc;
    Str out = {0};
    for (size_t i = 0; i < doc.len; i++) {
        if (sv_eq_cstr(sv_sub(doc, i, 2), "``") && !sv_eq_cstr(sv_sub(doc, i, 3), "```")) {
            size_t end = sv_find(doc, SV_LIT("``"), i + 2);
            if (end != SV_NPOS && sv_find_char(doc, '\n', i) > end) {
                str_push(&out, '`');
                str_append(&out, sv_sub(doc, i + 2, end - i - 2));
                str_push(&out, '`');
                i = end + 1;
                continue;
            }
        }
        str_push(&out, doc.ptr[i]);
    }
    return indexed_take(a, &out);
}
StrView first_sentence(Arena *a, StrView doc) {
    Str para = {0};
    StrView line;
    while (sv_split_next(&doc, '\n', &line)) {
        StrView t = sv_trim(line);
        if (!t.len) {
            if (para.len) break;
            continue;
        }
        if (sv_starts_with(t, SV_LIT("- ")) || sv_starts_with(t, SV_LIT("```")) || t.ptr[0] == '#') break;
        if (para.len) str_push(&para, ' ');
        str_append(&para, t);
    }
    size_t stop = sv_find(str_view(&para), SV_LIT(". "), 0);
    if (stop != SV_NPOS) str_truncate(&para, stop + 1);
    return render_doc(a, indexed_take(a, &para));
}
