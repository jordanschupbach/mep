#include "haskell_lsp_signature.h"

#include "haskell_haddock.h"
#include "haskell_lsp_docs.h"

typedef struct Application {
    int head;
    int nargs;
} Application;

static const HaskellToken *code_at(HaskellExtractInput input, int index) {
    return &input.tokens->items[input.code->items[index]];
}

static bool is_open(StrView text) {
    return sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{");
}

static bool is_close(StrView text) {
    return sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}");
}

static bool is_name(HaskellTokenKind kind) {
    return kind == HS_TOK_VAR_ID || kind == HS_TOK_CON_ID || kind == HS_TOK_VAR_SYM || kind == HS_TOK_CON_SYM;
}

static int last_before(HaskellExtractInput input, int line, int col) {
    size_t lo = 0, hi = input.code->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const HaskellToken *token = &input.tokens->items[input.code->items[mid]];
        if (token->line < line || (token->line == line && token->col < col)) lo = mid + 1;
        else hi = mid;
    }
    return (int)lo - 1;
}

static Application application_at(HaskellExtractInput input, int line, int col) {
    const Application absent = {-1, 0};
    int last = last_before(input, line, col);
    if (last < 0) return absent;
    const HaskellToken *tail = code_at(input, last);
    bool touching = tail->end_line == line && tail->end_col == col && is_name(tail->kind);
    int head = -1;
    int count = 0;
    int k = last;
    while (k >= 0 && last - k < 2000) {
        const HaskellToken *token = code_at(input, k);
        StrView text = token->text;
        if (token->kind == HS_TOK_SPECIAL && is_close(text)) {
            int depth = 0;
            for (; k >= 0; k--) {
                StrView part = code_at(input, k)->text;
                if (is_close(part)) depth++;
                if (is_open(part) && --depth == 0) break;
            }
            if (k < 0) break;
            head = k--;
            count++;
            continue;
        }
        if (token->kind == HS_TOK_SPECIAL && (is_open(text) || sv_eq_cstr(text, ",") ||
                                             sv_eq_cstr(text, ";") || sv_eq_cstr(text, "`"))) break;
        if (token->kind == HS_TOK_RESERVED_OP || token->kind == HS_TOK_VAR_SYM ||
            token->kind == HS_TOK_CON_SYM || token->kind == HS_TOK_KEYWORD) break;
        head = k;
        count++;
        if (token->first) {
            if (!k) break;
            int prev_first = k - 1;
            while (prev_first > 0 && !code_at(input, prev_first)->first) prev_first--;
            if (token->col <= code_at(input, prev_first)->col) break;
        }
        k--;
    }
    if (head < 0 || (touching && count == 1)) return absent;
    HaskellTokenKind kind = code_at(input, head)->kind;
    if (kind != HS_TOK_VAR_ID && kind != HS_TOK_CON_ID) return absent;
    return (Application){head, count - 1 - (touching ? 1 : 0)};
}

static int type_bracket_delta(char c) {
    if (c == '(' || c == '[') return 1;
    if (c == ')' || c == ']') return -1;
    return 0;
}

static bool starts_at(StrView text, size_t offset, StrView marker) {
    return sv_starts_with(sv_tail(text, offset), marker);
}

static HaskellNames std_args(StrView type) {
    HaskellNames args = {0};
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < type.len; i++) {
        depth += type_bracket_delta(type.ptr[i]);
        if (depth) continue;
        if (starts_at(type, i, SV_LIT(" => "))) {
            args.len = 0;
        } else if (starts_at(type, i, SV_LIT(" -> "))) {
            array_push(&args, sv_trim(sv_sub(type, start, i - start)));
        } else {
            continue;
        }
        i += 3;
        start = i + 1;
    }
    return args;
}

static size_t after_context(StrView label, size_t start) {
    int depth = 0;
    for (size_t i = start; i + 1 < label.len; i++) {
        depth += type_bracket_delta(label.ptr[i]);
        if (!depth && starts_at(label, i, SV_LIT("=> "))) start = i + 3;
    }
    return start;
}

static HaskellSignatureHelp make_help(StrView name, StrView type, StrView doc,
                                      const HaskellTypeParts *parts, const HaskellNames *std, int nargs) {
    HaskellSignatureHelp out = {0};
    size_t count = parts ? parts->len - 1 : std->len;
    if (!count) return out;
    bool op = name.len && !haskell_id_start((unsigned char)name.ptr[0]);
    if (op) str_push(&out.label, '(');
    str_append(&out.label, name);
    if (op) str_push(&out.label, ')');
    str_append_cstr(&out.label, " :: ");
    str_append(&out.label, type);
    StrView label = str_view(&out.label);
    size_t from = after_context(label, sv_find(label, SV_LIT(" :: "), 0) + 4);
    for (size_t i = 0; i < count; i++) {
        StrView arg = parts ? str_view(&parts->items[i].text) : std->items[i];
        HaskellSignatureParam param = {0};
        size_t at = sv_find(label, arg, from);
        if (at != SV_NPOS) {
            from = at + arg.len;
            param.start = (int)at;
            param.end = (int)from;
        }
        if (parts && parts->items[i].doc.len) param.doc = haskell_parameter_markdown(str_view(&parts->items[i].doc));
        array_push(&out.params, param);
    }
    if (doc.len) out.documentation = haskell_haddock_markdown(doc);
    out.active_param = (size_t)nargs < count ? nargs : (int)count - 1;
    return out;
}

HaskellSignatureHelp haskell_signature_at(HaskellLookup lookup, HaskellExtractInput input, int line, int col) {
    HaskellSignatureHelp out = {0};
    Application app = application_at(input, line, col);
    if (app.head < 0) return out;
    HaskellTarget target = haskell_resolve_token(lookup, input.tokens, input.code->items[app.head]);
    if (target.matches.declarations.len) {
        HaskellDeclRef ref = target.matches.declarations.items[0];
        const HaskellDecl *decl = &lookup.files[ref.file]->table.declarations.items[ref.index];
        if (decl->parts.len > 1) {
            out = make_help(str_view(&decl->name), str_view(&decl->type), str_view(&decl->doc), &decl->parts, NULL, app.nargs);
        }
    } else if (target.matches.stdlib.len) {
        const HaskellStdEntry *entry = target.matches.stdlib.items[0];
        StrView signature = sv_from_cstr(entry->signature);
        size_t colon = sv_find(signature, SV_LIT(" :: "), 0);
        if (colon != SV_NPOS) {
            StrView type = sv_tail(signature, colon + 4);
            HaskellNames args = std_args(type);
            out = make_help(sv_from_cstr(entry->name), type, sv_from_cstr(entry->doc), NULL, &args, app.nargs);
            haskell_names_free(&args);
        }
    }
    haskell_matches_free(&target.matches);
    return out;
}

void haskell_signature_help_free(HaskellSignatureHelp *help) {
    str_free(&help->label);
    str_free(&help->documentation);
    for (size_t i = 0; i < help->params.len; i++) str_free(&help->params.items[i].doc);
    array_free(&help->params);
}
