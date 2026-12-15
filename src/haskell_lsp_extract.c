#include "haskell_lsp_extract.h"

typedef ARRAY(size_t) HaskellSignatureNames;

typedef struct HaskellSignature {
    HaskellSignatureNames names;
    size_t type_start;
} HaskellSignature;

typedef enum HaskellTypeDeclKind {
    HS_TYPE_DECL_NONE, HS_TYPE_DECL_ALIAS, HS_TYPE_DECL_FAMILY,
} HaskellTypeDeclKind;

typedef struct HaskellTypeDecl {
    HaskellTypeDeclKind kind;
    size_t name_token;
    Str signature;
} HaskellTypeDecl;

typedef struct HaskellClassHead {
    size_t name_token, head_end;
} HaskellClassHead;

typedef enum HaskellDataKind {
    HS_DATA, HS_NEWTYPE, HS_DATA_FAMILY, HS_CONSTRUCTOR, HS_FIELD,
} HaskellDataKind;

typedef struct HaskellDataDecl {
    HaskellDataKind kind;
    size_t name_token, end;
    StrView container;
    Str signature, type, doc;
    HaskellTypeParts parts;  /* Arguments, followed by the result when present. */
} HaskellDataDecl;

typedef ARRAY(HaskellDataDecl) HaskellDataDecls;

typedef struct HaskellEquation {
    size_t name_token, head_end;
} HaskellEquation;

static const HaskellToken *at(HaskellExtractInput input, size_t index) {
    return &input.tokens->items[input.code->items[index]];
}

static bool text_is(const HaskellToken *token, const char *text) {
    return sv_eq_cstr(token->text, text);
}

static bool is(const HaskellToken *token, HaskellTokenKind kind, const char *text) {
    return token->kind == kind && text_is(token, text);
}

static bool name_kind(HaskellTokenKind kind) {
    return kind == HS_TOK_VAR_ID || kind == HS_TOK_CON_ID || kind == HS_TOK_VAR_SYM || kind == HS_TOK_CON_SYM;
}

static HaskellParsedImport extract_import(HaskellExtractInput input, size_t start, size_t end) {
    HaskellParsedImport out = {0};
    size_t k = start + 1;
    if (k < end && is(at(input, k), HS_TOK_VAR_ID, "safe")) k++;
    if (k < end && is(at(input, k), HS_TOK_VAR_ID, "qualified")) {
        out.qualified = true;
        k++;
    }
    if (k < end && at(input, k)->kind == HS_TOK_STRING) k++;
    if (k >= end || at(input, k)->kind != HS_TOK_CON_ID) return out;
    const HaskellToken *module = at(input, k++);
    out.module = module->text;
    out.line = module->line;
    out.col = module->col;
    out.end_col = module->end_col;
    if (k < end && is(at(input, k), HS_TOK_VAR_ID, "qualified")) {
        out.qualified = true;
        k++;
    }
    if (k + 1 < end && is(at(input, k), HS_TOK_VAR_ID, "as")) {
        out.alias = at(input, k + 1)->text;
        k += 2;
    }
    if (k < end && is(at(input, k), HS_TOK_VAR_ID, "hiding")) {
        out.hiding = true;
        k++;
    }
    if (k >= end || !text_is(at(input, k), "(")) return out;
    out.has_list = true;
    size_t close = haskell_code_skip(input.tokens, input.code, k, end);
    int depth = 0;
    for (size_t j = k + 1; j + 1 < close; j++) {
        const HaskellToken *token = at(input, j);
        if (text_is(token, "(")) {
            depth++;
            if (depth == 1 && j > k + 1 && name_kind(at(input, j - 1)->kind)) out.list_has_subs = true;
        }
        if (text_is(token, ")")) depth--;
        if (!depth && name_kind(token->kind)) array_push(&out.names, token->name);
        if (depth == 1 && text_is(at(input, j - 1), "(") && j >= 2 && !text_is(at(input, j - 2), ")") &&
            (token->kind == HS_TOK_VAR_SYM || token->kind == HS_TOK_CON_SYM)) array_push(&out.names, token->name);
    }
    return out;
}

static void parsed_import_free(HaskellParsedImport *import) {
    array_free(&import->names);
}

static void reexport_item(HaskellExtractInput input, HaskellReexports *out, size_t item, size_t end) {
    const HaskellToken *token = at(input, item);
    const HaskellToken *next = item + 1 < end ? at(input, item + 1) : NULL;
    HaskellReexport entry;
    if (next && is(token, HS_TOK_KEYWORD, "module")) {
        entry = (HaskellReexport){.qualifier = next->text};
    } else if (next && next->qual.len && (is(token, HS_TOK_VAR_ID, "type") || text_is(token, "("))) {
        entry = (HaskellReexport){next->qual, next->name};
    } else if (name_kind(token->kind) && token->qual.len) {
        entry = (HaskellReexport){token->qual, token->name};
    } else {
        return;
    }
    array_push(out, entry);
}

static HaskellReexports extract_reexports(HaskellExtractInput input, size_t start, size_t end) {
    HaskellReexports out = {0};
    if (start >= end || !text_is(at(input, start), "(")) return out;
    size_t close = haskell_code_skip(input.tokens, input.code, start, end);
    size_t item = start + 1;
    int depth = 0;
    for (size_t j = item; j < close; j++) {
        const HaskellToken *token = at(input, j);
        if (text_is(token, "(") || text_is(token, "[")) depth++;
        if (text_is(token, ")") || text_is(token, "]")) depth--;
        if ((!depth && text_is(token, ",")) || j + 1 == close) {
            if (item < j || j + 1 == close) reexport_item(input, &out, item, close);
            item = j + 1;
        }
    }
    return out;
}

static void reexports_free(HaskellReexports *exports) {
    array_free(exports);
}

static bool open_bracket(const HaskellToken *token) {
    return text_is(token, "(") || text_is(token, "[") || text_is(token, "{");
}

static bool close_bracket(const HaskellToken *token) {
    return text_is(token, ")") || text_is(token, "]") || text_is(token, "}");
}

static bool starts_bindings(const HaskellToken *token) {
    return token->kind == HS_TOK_KEYWORD &&
           (text_is(token, "let") || text_is(token, "where") || text_is(token, "do") ||
            text_is(token, "of") || text_is(token, "mdo"));
}

static size_t start_before(HaskellExtractInput input, size_t k, size_t start, bool pipe, bool comma) {
    int depth = 0;
    while (k > start) {
        const HaskellToken *prev = at(input, k - 1);
        if (prev->kind == HS_TOK_SPECIAL) {
            if (close_bracket(prev)) depth++;
            if (open_bracket(prev)) {
                if (!depth) return k;
                depth--;
            }
        }
        if (!depth) {
            if (starts_bindings(prev) || text_is(prev, ";")) return k;
            if (prev->kind == HS_TOK_RESERVED_OP || prev->kind == HS_TOK_SPECIAL) {
                if ((pipe && text_is(prev, "|")) || (comma && text_is(prev, ","))) return k;
            }
            if (prev->first) return k - 1;
        }
        k--;
    }
    return start;
}

static bool inside_braces(HaskellExtractInput input, size_t start, size_t end, bool this_line) {
    int depth = 0;
    for (size_t i = end; i-- > start;) {
        const HaskellToken *token = at(input, i);
        if (text_is(token, "}")) depth++;
        if (text_is(token, "{")) {
            if (!depth) return true;
            depth--;
        }
        if (this_line && token->first) break;
    }
    return false;
}

static void bind(HaskellExtractInput input, HaskellBindings *out, size_t from, size_t to, size_t start, size_t end) {
    for (size_t i = from; i < to; i++) {
        const HaskellToken *token = at(input, i);
        if (token->kind != HS_TOK_VAR_ID || token->qual.len) continue;
        if (i + 1 < to && is(at(input, i + 1), HS_TOK_RESERVED_OP, "=") && inside_braces(input, from, i, false)) continue;
        HaskellBinding binding = {.name = token->name, .token = input.code->items[i],
                                  .scope_start = input.code->items[start], .scope_end = input.code->items[end - 1]};
        array_push(out, binding);
    }
}

static void equation(HaskellExtractInput input, HaskellBindings *out, size_t k, size_t start, size_t end) {
    if (inside_braces(input, start, k, true)) return;
    size_t a = start_before(input, k, start, false, false);
    if (a < k && is(at(input, a), HS_TOK_RESERVED_OP, "|")) return;
    size_t b = a;
    while (b < k && !is(at(input, b), HS_TOK_RESERVED_OP, "|")) b++;
    if (b > a + 1 && at(input, a)->kind == HS_TOK_VAR_ID && is(at(input, a + 1), HS_TOK_RESERVED_OP, "::")) return;
    if (a == start && b > a + 1 && at(input, a)->kind == HS_TOK_VAR_ID &&
        at(input, a + 1)->kind != HS_TOK_VAR_SYM && !text_is(at(input, a + 1), "`")) a++;
    if (a == start + 1 && b > a + 1 && text_is(at(input, start), "(") && at(input, start + 1)->kind == HS_TOK_VAR_SYM) a += 2;
    bind(input, out, a, b, start, end);
}

static void alternative(HaskellExtractInput input, HaskellBindings *out, size_t k, size_t start, size_t end) {
    size_t a = start_before(input, k, start, true, false);
    if (a == start || is(at(input, a - 1), HS_TOK_RESERVED_OP, "|")) return;
    for (size_t i = a; i < k; i++) {
        const HaskellToken *token = at(input, i);
        if (token->kind == HS_TOK_RESERVED_OP &&
            (text_is(token, "\\") || text_is(token, "::") || text_is(token, "->") || text_is(token, "="))) return;
    }
    bind(input, out, a, k, start, end);
}

typedef struct PendingType { StrView name; Str type; } PendingType;
typedef ARRAY(PendingType) PendingTypes;

static HaskellBindings extract_bindings(HaskellExtractInput input, size_t start, size_t end) {
    HaskellBindings out = {0};
    PendingTypes types = {0};
    for (size_t k = start; k < end; k++) {
        const HaskellToken *token = at(input, k);
        if (is(token, HS_TOK_RESERVED_OP, "=")) {
            equation(input, &out, k, start, end);
        } else if (is(token, HS_TOK_RESERVED_OP, "<-")) {
            bind(input, &out, start_before(input, k, start, true, true), k, start, end);
        } else if (is(token, HS_TOK_RESERVED_OP, "\\")) {
            if (k + 1 < end && is(at(input, k + 1), HS_TOK_KEYWORD, "case")) continue;
            size_t closing = k + 1;
            while (closing < end && !is(at(input, closing), HS_TOK_RESERVED_OP, "->")) closing++;
            bind(input, &out, k + 1, closing, start, end);
        } else if (is(token, HS_TOK_RESERVED_OP, "->")) {
            alternative(input, &out, k, start, end);
        } else if (token->kind == HS_TOK_VAR_ID && token->first && k > start && k + 1 < end &&
                   is(at(input, k + 1), HS_TOK_RESERVED_OP, "::")) {
            size_t last = k + 2;
            while (last < end && !(at(input, last)->first && at(input, last)->col <= token->col)) last++;
            PendingType type = {token->name, haskell_code_join(input.tokens, input.code, k + 2, last)};
            array_push(&types, type);
        }
    }
    for (size_t i = 0; i < out.len; i++) {
        for (size_t j = 0; j < types.len; j++) {
            if (sv_eq(types.items[j].name, out.items[i].name)) str_set(&out.items[i].type, str_view(&types.items[j].type));
        }
    }
    for (size_t i = 0; i < types.len; i++) str_free(&types.items[i].type);
    array_free(&types);
    return out;
}

static void bindings_free(HaskellBindings *bindings) {
    for (size_t i = 0; i < bindings->len; i++) str_free(&bindings->items[i].type);
    array_free(bindings);
}

static HaskellSignature extract_signature(HaskellExtractInput input, size_t start, size_t end) {
    HaskellSignature out = {0};
    size_t k = start;
    while (k < end) {
        const HaskellToken *token = at(input, k);
        if (token->kind == HS_TOK_VAR_ID && !token->qual.len) {
            array_push(&out.names, k);
            k++;
        } else if (text_is(token, "(") && k + 2 < end &&
                   (at(input, k + 1)->kind == HS_TOK_VAR_SYM || at(input, k + 1)->kind == HS_TOK_CON_SYM) &&
                   text_is(at(input, k + 2), ")")) {
            array_push(&out.names, k + 1);
            k += 3;
        } else {
            break;
        }
        if (k >= end || !text_is(at(input, k), ",")) break;
        k++;
    }
    if (!out.names.len || k >= end || !is(at(input, k), HS_TOK_RESERVED_OP, "::")) {
        array_free(&out.names);
        return (HaskellSignature){0};
    }
    out.type_start = k + 1;
    return out;
}


static HaskellTypeDecl extract_type_decl(HaskellExtractInput input, size_t start, size_t end) {
    const HaskellTypeDecl empty = {0};
    size_t k = start + 1;
    if (k >= end || is(at(input, k), HS_TOK_VAR_ID, "role") ||
        is(at(input, k), HS_TOK_KEYWORD, "instance")) return empty;
    if (is(at(input, k), HS_TOK_VAR_ID, "family")) {
        size_t name = k + 1;
        if (name >= end || at(input, name)->kind != HS_TOK_CON_ID) return empty;
        size_t head_end = name;
        while (head_end < end && !text_is(at(input, head_end), "where")) head_end++;
        return (HaskellTypeDecl){HS_TYPE_DECL_FAMILY, name, haskell_code_join(input.tokens, input.code, start, head_end)};
    }
    while (k < end && at(input, k)->kind != HS_TOK_CON_ID && !text_is(at(input, k), "=")) k++;
    if (k >= end || at(input, k)->kind != HS_TOK_CON_ID) return empty;
    Str signature = haskell_code_join(input.tokens, input.code, start, end);
    if (signature.len > 300) {
        str_truncate(&signature, 297);
        str_append_cstr(&signature, "...");
    }
    return (HaskellTypeDecl){HS_TYPE_DECL_ALIAS, k, signature};
}

static size_t extract_foreign_name(HaskellExtractInput input, size_t start, size_t end) {
    for (size_t k = start + 1; k + 1 < end; k++) {
        if (at(input, k)->kind == HS_TOK_VAR_ID && is(at(input, k + 1), HS_TOK_RESERVED_OP, "::")) return k;
    }
    return end;
}

static HaskellClassHead extract_class_head(HaskellExtractInput input, size_t start, size_t end) {
    size_t head_end = start + 1;
    size_t name = head_end;
    while (head_end < end && !is(at(input, head_end), HS_TOK_KEYWORD, "where")) {
        if (is(at(input, head_end), HS_TOK_RESERVED_OP, "=>")) name = head_end + 1;
        head_end++;
    }
    while (name < head_end && at(input, name)->kind != HS_TOK_CON_ID) name++;
    return (HaskellClassHead){name, head_end};
}

static size_t extract_member_end(HaskellExtractInput input, size_t start, size_t end, int column) {
    size_t k = start + 1;
    for (; k < end; k++) {
        const HaskellToken *token = at(input, k);
        if (token->first && token->col <= column) break;
    }
    return k;
}

static size_t extract_associated_family(HaskellExtractInput input, size_t start, size_t end) {
    size_t name = start + 1;
    if (name < end && is(at(input, name), HS_TOK_VAR_ID, "family")) name++;
    return name < end && at(input, name)->kind == HS_TOK_CON_ID ? name : end;
}

static Str join(HaskellExtractInput input, size_t start, size_t end) {
    return haskell_code_join(input.tokens, input.code, start, end);
}

static Str pre_doc(HaskellExtractInput input, size_t start) {
    return haskell_code_pre_doc(input.tokens, input.code, start);
}

static Str combine(StrView left, const char *separator, StrView right) {
    Str out = {0};
    str_append(&out, left);
    str_append_cstr(&out, separator);
    str_append(&out, right);
    return out;
}

static int bracket_delta(const HaskellToken *token, bool braces) {
    if (text_is(token, "(") || text_is(token, "[") || (braces && text_is(token, "{"))) return 1;
    if (text_is(token, ")") || text_is(token, "]") || (braces && text_is(token, "}"))) return -1;
    return 0;
}

static void extract_fields(HaskellExtractInput input, HaskellDataDecls *out,
                           size_t start, size_t end, StrView owner, StrView constructor) {
    size_t colon = start;
    while (colon < end && !is(at(input, colon), HS_TOK_RESERVED_OP, "::")) colon++;
    if (colon == end) return;
    Str type = join(input, colon + 1, end);
    Str doc = haskell_code_post_doc(input.tokens, input.code, end - 1);
    if (!doc.len) {
        str_free(&doc);
        doc = pre_doc(input, start);
    }
    for (size_t j = start; j < colon; j++) {
        const HaskellToken *name = at(input, j);
        if (name->kind != HS_TOK_VAR_ID) continue;
        HaskellDataDecl field = {
            .kind = HS_FIELD, .name_token = j, .end = end, .container = owner,
            .signature = combine(name->name, " :: ", str_view(&type)),
            .type = combine(constructor, " -> ", str_view(&type)),
            .doc = str_from(str_view(&doc)),
        };
        array_push(&field.parts, ((HaskellTypePart){.text = str_from(constructor)}));
        array_push(&field.parts, ((HaskellTypePart){.text = str_from(str_view(&type))}));
        array_push(out, field);
    }
    str_free(&type);
    str_free(&doc);
}

static size_t constructor_name(HaskellExtractInput input, size_t start, size_t end) {
    if (start >= end) return end;
    if (at(input, start)->kind == HS_TOK_CON_ID) return start;
    if (text_is(at(input, start), "(") && start + 2 < end && at(input, start + 1)->kind == HS_TOK_CON_SYM) return start + 1;
    while (start < end && at(input, start)->kind != HS_TOK_CON_SYM) start++;
    return start;
}

static void extract_constructor(HaskellExtractInput input, HaskellDataDecls *out,
                                size_t start, size_t end, StrView owner) {
    if (start >= end) return;
    size_t head = start;
    if (is(at(input, head), HS_TOK_VAR_ID, "forall")) {
        while (head < end && !text_is(at(input, head), ".")) head++;
        if (head == end) return;
        head++;
    }
    for (size_t j = head; j < end; j++) {
        if (is(at(input, j), HS_TOK_RESERVED_OP, "=>")) head = j + 1;
    }
    size_t name = constructor_name(input, head, end);
    if (name == end || !at(input, name)->name.len) return;
    StrView constructor = at(input, name)->name;
    HaskellDataDecl decl = {
        .kind = HS_CONSTRUCTOR, .name_token = name, .end = end, .container = owner,
        .doc = pre_doc(input, start),
    };
    if (!decl.doc.len) {
        str_free(&decl.doc);
        decl.doc = haskell_code_post_doc(input.tokens, input.code, end - 1);
    }
    if (name + 1 < end && text_is(at(input, name + 1), "{")) {
        size_t index = out->len;
        array_push(out, decl);
        size_t close = haskell_code_skip(input.tokens, input.code, name + 1, end);
        size_t field_start = name + 2;
        int depth = 0;
        for (size_t j = field_start; j < close; j++) {
            const HaskellToken *token = at(input, j);
            if (j + 1 != close) depth += bracket_delta(token, true);
            if ((depth == 0 && text_is(token, ",")) || j + 1 == close) {
                extract_fields(input, out, field_start, j, owner, constructor);
                field_start = j + 1;
            }
        }
        HaskellDataDecl *record = &out->items[index];
        record->signature = combine(constructor, " { ", (StrView){0});
        for (size_t j = index + 1; j < out->len; j++) {
            if (j > index + 1) str_append_cstr(&record->signature, ", ");
            str_append(&record->signature, str_view(&out->items[j].signature));
        }
        str_append_cstr(&record->signature, " }");
        record->type = str_from(owner);
        return;
    }

    decl.signature = join(input, start, end);
    if (at(input, head)->kind == HS_TOK_CON_ID) {
        for (size_t j = name + 1; j < end;) {
            size_t next = j + 1;
            if (text_is(at(input, j), "(") || text_is(at(input, j), "[")) {
                next = haskell_code_skip(input.tokens, input.code, j, end);
            }
            Str part = join(input, j, next);
            str_append(&decl.type, str_view(&part));
            str_append_cstr(&decl.type, " -> ");
            array_push(&decl.parts, ((HaskellTypePart){.text = part}));
            j = next;
        }
    }
    str_append(&decl.type, owner);
    array_push(&decl.parts, ((HaskellTypePart){.text = str_from(owner)}));
    array_push(out, decl);
}

static void extract_gadts(HaskellExtractInput input, HaskellDataDecls *out,
                          size_t start, size_t end, StrView owner) {
    for (size_t j = start; j < end; j++) {
        const HaskellToken *previous = at(input, j - 1);
        if (j != start && !at(input, j)->first && !text_is(previous, "{") && !text_is(previous, ";")) continue;
        size_t colon = j;
        while (colon < end && (at(input, colon)->kind == HS_TOK_CON_ID || text_is(at(input, colon), ","))) colon++;
        if (colon == end || !text_is(at(input, colon), "::")) continue;
        size_t type_start = colon + 1;
        size_t next = type_start;
        while (next < end && !(at(input, next)->first && at(input, next)->col <= at(input, j)->col)) next++;
        bool found_name = false;
        for (size_t k = j; k < colon; k++) {
            if (at(input, k)->kind != HS_TOK_CON_ID) continue;
            found_name = true;
            Str type = join(input, type_start, next);
            HaskellDataDecl constructor = {
                .kind = HS_CONSTRUCTOR, .name_token = k, .end = next, .container = owner,
                .signature = combine(at(input, k)->name, " :: ", str_view(&type)),
                .type = type, .doc = pre_doc(input, j),
                .parts = haskell_split_type(input.tokens, input.code, type_start, next),
            };
            array_push(out, constructor);
        }
        if (found_name) j = next - 1;
    }
}

static HaskellDataDecls extract_data(HaskellExtractInput input, size_t start, size_t end) {
    HaskellDataDecls out = {0};
    size_t first = start + 1;
    if (first == end || is(at(input, first), HS_TOK_KEYWORD, "instance")) return out;
    if (is(at(input, first), HS_TOK_VAR_ID, "family")) {
        size_t name = first + 1;
        if (name < end && at(input, name)->kind == HS_TOK_CON_ID) {
            array_push(&out, ((HaskellDataDecl){
                .kind = HS_DATA_FAMILY, .name_token = name, .end = end,
                .signature = join(input, start, end), .doc = pre_doc(input, start),
            }));
        }
        return out;
    }
    size_t head_end = first;
    size_t name = first;
    int depth = 0;
    for (; head_end < end; head_end++) {
        const HaskellToken *token = at(input, head_end);
        depth += bracket_delta(token, false);
        if (!depth && (is(token, HS_TOK_RESERVED_OP, "=") || is(token, HS_TOK_KEYWORD, "where") ||
                       is(token, HS_TOK_KEYWORD, "deriving"))) break;
        if (is(token, HS_TOK_RESERVED_OP, "=>")) name = head_end + 1;
    }
    while (name < head_end && at(input, name)->kind != HS_TOK_CON_ID) name++;
    if (name == head_end) return out;
    array_push(&out, ((HaskellDataDecl){
        .kind = text_is(at(input, start), "newtype") ? HS_NEWTYPE : HS_DATA,
        .name_token = name, .end = end,
        .signature = join(input, start, head_end), .doc = pre_doc(input, start),
    }));
    if (head_end == end) return out;
    StrView owner = at(input, name)->name;
    if (text_is(at(input, head_end), "where")) {
        extract_gadts(input, &out, head_end + 1, end, owner);
    } else if (text_is(at(input, head_end), "=")) {
        size_t start_constructor = head_end + 1;
        depth = 0;
        for (size_t j = start_constructor; j <= end; j++) {
            bool last = j == end || (!depth && is(at(input, j), HS_TOK_KEYWORD, "deriving"));
            if (!last) depth += bracket_delta(at(input, j), true);
            if (last || (!depth && is(at(input, j), HS_TOK_RESERVED_OP, "|"))) {
                extract_constructor(input, &out, start_constructor, j, owner);
                start_constructor = j + 1;
                if (last) break;
            }
        }
    }
    return out;
}

static HaskellEquation extract_equation(HaskellExtractInput input, size_t start, size_t end) {
    HaskellEquation absent = {end, end};
    size_t head_end = start;
    int depth = 0;
    for (; head_end < end; head_end++) {
        const HaskellToken *token = at(input, head_end);
        depth += bracket_delta(token, true);
        if (depth == 0 && token->kind == HS_TOK_RESERVED_OP && (text_is(token, "=") || text_is(token, "|"))) break;
    }
    if (head_end == end) return absent;
    const HaskellToken *first = at(input, start);
    const HaskellToken *second = start + 1 < head_end ? at(input, start + 1) : NULL;
    if (first->kind == HS_TOK_VAR_ID && !first->qual.len &&
        (!second || (second->kind != HS_TOK_VAR_SYM && second->kind != HS_TOK_CON_SYM && !text_is(second, "`")))) {
        return (HaskellEquation){start, head_end};
    }
    if (text_is(first, "(") && start + 2 < head_end && second->kind == HS_TOK_VAR_SYM &&
        text_is(at(input, start + 2), ")")) return (HaskellEquation){start + 1, head_end};
    depth = 0;
    for (size_t j = start; j < head_end; j++) {
        const HaskellToken *token = at(input, j);
        depth += bracket_delta(token, false);
        if (depth != 0) continue;
        if (token->kind == HS_TOK_VAR_SYM) return (HaskellEquation){j, head_end};
        if (text_is(token, "`") && j + 1 < head_end && at(input, j + 1)->kind == HS_TOK_VAR_ID) {
            return (HaskellEquation){j + 1, head_end};
        }
    }
    return absent;
}

typedef struct FileExtractor {
    HaskellExtractInput input;
    HaskellFileDecls file;
    StrMap functions;
    bool want_locals;
} FileExtractor;

static HaskellDecl *add_decl(FileExtractor *extractor, HaskellDeclKind kind, Str name, size_t index, size_t end) {
    const HaskellToken *token = at(extractor->input, index);
    HaskellDecl decl = {
        .kind = kind, .name = name,
        .line = token->line, .col = token->col,
        .end_col = token->line == token->end_line ? token->end_col : token->col + (int)token->text.len,
        .end_line = at(extractor->input, end - 1)->end_line,
        .def_line = -1, .def_col = -1,
    };
    array_push(&extractor->file.table.declarations, decl);
    return &extractor->file.table.declarations.items[extractor->file.table.declarations.len - 1];
}

static HaskellDecl *function_decl(FileExtractor *extractor, size_t name_index, size_t end, bool *added) {
    StrView name = at(extractor->input, name_index)->name;
    size_t *index = strmap_put(&extractor->functions, name, added);
    if (!*added) return &extractor->file.table.declarations.items[*index];
    *index = extractor->file.table.declarations.len;
    return add_decl(extractor, HS_DECL_FUNCTION, str_from(name), name_index, end);
}

static void extract_locals(FileExtractor *extractor, size_t start, size_t end) {
    if (!extractor->want_locals) return;
    HaskellBindings bindings = extract_bindings(extractor->input, start, end);
    HaskellBindings *locals = &extractor->file.locals;
    if (bindings.len) array_reserve(locals, locals->len + bindings.len);
    for (size_t i = 0; i < bindings.len; i++) array_push(locals, bindings.items[i]);
    array_free(&bindings);
}

static void set_typed_decl(HaskellExtractInput input, HaskellDecl *decl, const char *prefix, bool operator_name,
                           size_t type_start, size_t end) {
    str_free(&decl->type);
    str_free(&decl->signature);
    haskell_type_parts_free(&decl->parts);
    decl->type = join(input, type_start, end);
    str_append_cstr(&decl->signature, prefix);
    if (operator_name) str_append_cstr(&decl->signature, "(");
    str_append(&decl->signature, str_view(&decl->name));
    if (operator_name) str_append_cstr(&decl->signature, ")");
    str_append_cstr(&decl->signature, " :: ");
    str_append(&decl->signature, str_view(&decl->type));
    decl->parts = haskell_split_type(input.tokens, input.code, type_start, end);
    decl->has_sig = true;
}

static bool extract_signatures(FileExtractor *extractor, size_t start, size_t end, StrView owner, HaskellDeclKind kind) {
    HaskellExtractInput input = extractor->input;
    HaskellSignature signature = extract_signature(input, start, end);
    if (!signature.names.len) return false;
    Str doc = pre_doc(input, start);
    for (size_t i = 0; i < signature.names.len; i++) {
        size_t index = signature.names.items[i];
        const HaskellToken *name = at(input, index);
        HaskellDecl *decl;
        if (kind == HS_DECL_FUNCTION) {
            bool added;
            decl = function_decl(extractor, index, end, &added);
            if (!added) {
                decl->def_line = decl->line;
                decl->def_col = decl->col;
                decl->line = name->line;
                decl->col = name->col;
                decl->end_col = name->end_col;
            }
        } else {
            decl = add_decl(extractor, kind, str_from(name->name), index, end);
        }
        str_free(&decl->container);
        decl->container = str_from(owner);
        set_typed_decl(input, decl, "", name->kind == HS_TOK_VAR_SYM || name->kind == HS_TOK_CON_SYM, signature.type_start, end);
        if (doc.len) {
            str_free(&decl->doc);
            decl->doc = str_from(str_view(&doc));
        }
        int end_line = at(input, end - 1)->end_line;
        if (end_line > decl->end_line) decl->end_line = end_line;
    }
    str_free(&doc);
    array_free(&signature.names);
    return true;
}

static void extract_function(FileExtractor *extractor, size_t start, size_t end) {
    HaskellExtractInput input = extractor->input;
    if (!extract_signatures(extractor, start, end, (StrView){0}, HS_DECL_FUNCTION)) {
        HaskellEquation equation = extract_equation(input, start, end);
        if (equation.name_token < end) {
            bool added;
            HaskellDecl *decl = function_decl(extractor, equation.name_token, end, &added);
            if (added) {
                decl->signature = join(input, start, equation.head_end);
                decl->doc = pre_doc(input, start);
            } else {
                if (decl->def_line < 0 && decl->has_sig) {
                    const HaskellToken *name = at(input, equation.name_token);
                    decl->def_line = name->line;
                    decl->def_col = name->col;
                }
                int end_line = at(input, end - 1)->end_line;
                if (end_line > decl->end_line) decl->end_line = end_line;
            }
        }
    }
    extract_locals(extractor, start, end);
}

static void extract_module(FileExtractor *extractor, size_t start, size_t end) {
    HaskellExtractInput input = extractor->input;
    size_t index = start + 1;
    if (index >= end || at(input, index)->kind != HS_TOK_CON_ID) return;
    const HaskellToken *module = at(input, index);
    HaskellFileDecls *file = &extractor->file;
    file->module = module->text;
    file->module_line = module->line;
    file->module_col = module->col;
    str_free(&file->module_doc);
    file->module_doc = pre_doc(input, start);
    HaskellDecl *decl = add_decl(extractor, HS_DECL_MODULE, str_from(module->text), index, end);
    decl->signature = combine(SV_LIT("module"), " ", module->text);
    decl->doc = str_from(str_view(&file->module_doc));
    HaskellReexports exports = extract_reexports(input, index + 1, end);
    for (size_t i = 0; i < exports.len; i++) array_push(&file->reexports, exports.items[i]);
    reexports_free(&exports);
}

static void extract_data_decls(FileExtractor *extractor, size_t start, size_t end) {
    HaskellExtractInput input = extractor->input;
    HaskellDataDecls data = extract_data(input, start, end);
    static const HaskellDeclKind kinds[] = {HS_DECL_DATA, HS_DECL_NEWTYPE, HS_DECL_FAMILY, HS_DECL_CONSTRUCTOR, HS_DECL_FIELD};
    for (size_t i = 0; i < data.len; i++) {
        HaskellDataDecl *entry = &data.items[i];
        HaskellDecl *decl = add_decl(extractor, kinds[entry->kind], str_from(at(input, entry->name_token)->name), entry->name_token, entry->end);
        decl->container = str_from(entry->container);
        decl->signature = entry->signature;
        decl->type = entry->type;
        decl->doc = entry->doc;
        decl->parts = entry->parts;
    }
    array_free(&data);
}

static void extract_class(FileExtractor *extractor, size_t start, size_t end, bool instance) {
    HaskellExtractInput input = extractor->input;
    HaskellClassHead head = extract_class_head(input, start, end);
    if (head.name_token >= head.head_end) return;
    StrView owner = at(input, head.name_token)->name;
    Str name = instance ? join(input, head.name_token, head.head_end) : str_from(owner);
    HaskellDecl *decl = add_decl(extractor, instance ? HS_DECL_INSTANCE : HS_DECL_CLASS, name, head.name_token, end);
    decl->signature = join(input, start, head.head_end);
    decl->doc = pre_doc(input, start);
    if (instance) decl->end_col = at(input, head.head_end - 1)->end_col;
    size_t member = head.head_end + 1;
    if (member >= end) return;
    int column = at(input, member)->col;
    while (member < end) {
        size_t next = extract_member_end(input, member, end, column);
        if (!instance) {
            const HaskellToken *token = at(input, member);
            if (is(token, HS_TOK_KEYWORD, "type") || is(token, HS_TOK_KEYWORD, "data")) {
                size_t family = extract_associated_family(input, member, next);
                if (family < next) {
                    HaskellDecl *assoc = add_decl(extractor, HS_DECL_FAMILY, str_from(at(input, family)->name), family, next);
                    assoc->container = str_from(owner);
                    assoc->signature = join(input, member, next);
                    assoc->doc = pre_doc(input, member);
                }
            } else {
                extract_signatures(extractor, member, next, owner, HS_DECL_METHOD);
            }
        }
        extract_locals(extractor, member, next);
        member = next;
    }
}

static void extract_pattern(FileExtractor *extractor, size_t start, size_t end) {
    HaskellExtractInput input = extractor->input;
    const HaskellToken *name = at(input, start + 1);
    for (size_t i = 0; i < extractor->file.table.declarations.len; i++) {
        HaskellDecl *decl = &extractor->file.table.declarations.items[i];
        if (decl->kind != HS_DECL_PATTERN || !sv_eq(str_view(&decl->name), name->name)) continue;
        if (decl->def_line < 0) {
            decl->def_line = name->line;
            decl->def_col = name->col;
        }
        return;
    }
    HaskellDecl *decl = add_decl(extractor, HS_DECL_PATTERN, str_from(name->name), start + 1, end);
    decl->doc = pre_doc(input, start);
    if (start + 2 < end && text_is(at(input, start + 2), "::")) {
        set_typed_decl(input, decl, "pattern ", false, start + 3, end);
    } else {
        decl->signature = join(input, start, end - start > 12 ? start + 12 : end);
    }
}

static void extract_chunk(FileExtractor *extractor, size_t start, size_t end) {
    HaskellExtractInput input = extractor->input;
    const HaskellToken *first = at(input, start);
    if (first->kind == HS_TOK_KEYWORD) {
        if (text_is(first, "module")) {
            extract_module(extractor, start, end);
            return;
        }
        if (text_is(first, "import")) {
            HaskellParsedImport parsed = extract_import(input, start, end);
            if (parsed.module.len) array_push(&extractor->file.imports, parsed);
            else parsed_import_free(&parsed);
            return;
        }
        if (text_is(first, "data") || text_is(first, "newtype")) {
            extract_data_decls(extractor, start, end);
            return;
        }
        if (text_is(first, "type")) {
            HaskellTypeDecl type = extract_type_decl(input, start, end);
            if (type.kind != HS_TYPE_DECL_NONE) {
                HaskellDeclKind kind = type.kind == HS_TYPE_DECL_FAMILY ? HS_DECL_FAMILY : HS_DECL_TYPE;
                HaskellDecl *decl = add_decl(extractor, kind, str_from(at(input, type.name_token)->name), type.name_token, end);
                decl->signature = type.signature;
                decl->doc = pre_doc(input, start);
            }
            return;
        }
        if (text_is(first, "class") || text_is(first, "instance")) {
            extract_class(extractor, start, end, text_is(first, "instance"));
            return;
        }
        if (text_is(first, "foreign")) {
            size_t index = extract_foreign_name(input, start, end);
            if (index < end) {
                HaskellDecl *decl = add_decl(extractor, HS_DECL_FOREIGN, str_from(at(input, index)->name), index, end);
                decl->doc = pre_doc(input, start);
                set_typed_decl(input, decl, "", false, index + 2, end);
            }
            return;
        }
        if (text_is(first, "deriving") || text_is(first, "infix") || text_is(first, "infixl") ||
            text_is(first, "infixr") || text_is(first, "default")) return;
    }
    if (is(first, HS_TOK_VAR_ID, "pattern") && start + 1 < end && at(input, start + 1)->kind == HS_TOK_CON_ID) {
        extract_pattern(extractor, start, end);
    } else {
        extract_function(extractor, start, end);
    }
}

HaskellFileDecls haskell_extract_file(StrView source, HaskellExtractInput input, bool want_locals) {
    FileExtractor extractor = {.input = input, .file.module_line = -1, .want_locals = want_locals};
    extractor.file.no_prelude = sv_find(source, SV_LIT("NoImplicitPrelude"), 0) != SV_NPOS;
    strmap_init(&extractor.functions, sizeof(size_t));
    HaskellCodeRanges chunks = haskell_layout_chunks(input.tokens, input.code);
    for (size_t i = 0; i < chunks.len; i++) extract_chunk(&extractor, chunks.items[i].start, chunks.items[i].end);
    haskell_code_ranges_free(&chunks);
    strmap_free(&extractor.functions);
    StrMap *by_name = &extractor.file.table.by_name;
    strmap_init(by_name, sizeof(HaskellDeclIndices));
    for (size_t i = 0; i < extractor.file.table.declarations.len; i++) {
        const HaskellDecl *decl = &extractor.file.table.declarations.items[i];
        if (decl->kind == HS_DECL_MODULE || decl->kind == HS_DECL_INSTANCE) continue;
        HaskellDeclIndices *indices = strmap_put(by_name, str_view(&decl->name), NULL);
        array_push(indices, (int)i);
    }
    return extractor.file;
}

const HaskellDeclIndices *haskell_file_find_decls(const HaskellDeclTable *table, StrView name) {
    return strmap_get(&table->by_name, name);
}

void haskell_decl_table_free(HaskellDeclTable *table) {
    for (size_t i = 0; i < strmap_len(&table->by_name); i++) {
        HaskellDeclIndices *indices = strmap_value_at(&table->by_name, i);
        array_free(indices);
    }
    strmap_free(&table->by_name);
    for (size_t i = 0; i < table->declarations.len; i++) {
        HaskellDecl *decl = &table->declarations.items[i];
        str_free(&decl->name);
        str_free(&decl->container);
        str_free(&decl->signature);
        str_free(&decl->type);
        str_free(&decl->doc);
        haskell_type_parts_free(&decl->parts);
    }
    array_free(&table->declarations);
}

void haskell_file_decls_free(HaskellFileDecls *file) {
    str_free(&file->module_doc);
    reexports_free(&file->reexports);
    bindings_free(&file->locals);
    for (size_t i = 0; i < file->imports.len; i++) parsed_import_free(&file->imports.items[i]);
    array_free(&file->imports);
    haskell_decl_table_free(&file->table);
}
