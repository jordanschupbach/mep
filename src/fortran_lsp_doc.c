#include "fortran_lsp_doc.h"
#include "fortran_lsp_text.h"
#include "fortran_lsp_call.h"

typedef ARRAY(StrView) DocLines;

static bool doc_line(const FortranDocSource *source, int row, char mark, StrView *text) {
    return fortran_lsp_doc_line(source->line(source->context, row), mark, text);
}

static void collect_lines(const FortranDocSource *source, int first, int last, int own, DocLines *lines) {
    if (first < 0 || first >= source->line_count) return;
    int i = first - 1;
    while (i >= 0 && (doc_line(source, i, '>', NULL) || doc_line(source, i, '!', NULL))) i--;
    // Leading continuation markers belong to the previous statement.
    int top = i + 1;
    while (top < first && !doc_line(source, top, '>', NULL)) top++;
    for (int row = top; row < first; row++) {
        StrView text;
        if (doc_line(source, row, '>', &text) || doc_line(source, row, '!', &text)) array_push(lines, text);
    }
    size_t leading = lines->len;
    StrView trailing;
    bool found = false;
    if (own >= first && own <= last && last > first) {
        found = source->trailing(source->context, own, &trailing);
    } else {
        for (int row = first; row <= last && !found; row++) {
            found = source->trailing(source->context, row, &trailing);
        }
    }
    if (found) {
        StrView text = sv_tail(trailing, 2);
        if (text.len && text.ptr[0] == ' ') text = sv_tail(text, 1);
        while (text.len && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\r')) text.len--;
        array_push(lines, text);
    }
    for (int row = last + 1; row < source->line_count && row - last <= 200; row++) {
        StrView text;
        if (!doc_line(source, row, '!', &text)) break;
        array_push(lines, text);
    }
    if (leading && leading < lines->len) array_insert(lines, leading, SV_LIT(""));
}

static bool letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static size_t name_length(StrView text) {
    size_t end = 0;
    while (end < text.len && fortran_lsp_name_char(text.ptr[end])) end++;
    return end;
}

static bool tag_is(StrView tag, const char *word) {
    return sv_eq_ignore_ascii_case(tag, sv_from_cstr(word));
}

static const char *tag_label(StrView tag) {
    static const struct { const char *tag, *label; } labels[] = {
        {"note", "Note"}, {"warning", "Warning"}, {"attention", "Attention"}, {"see", "See also"},
        {"sa", "See also"}, {"deprecated", "Deprecated"}, {"since", "Since"}, {"todo", "To do"},
        {"throws", "Throws"}, {"throw", "Throws"}, {"exception", "Throws"}, {"pre", "Precondition"},
        {"post", "Postcondition"}, {"author", "Author"}, {"version", "Version"}, {"bug", "Bug"},
        {"remark", "Remark"}, {"remarks", "Remark"}, {"example", "Example"},
    };
    for (size_t i = 0; i < sizeof labels / sizeof *labels; i++) {
        if (tag_is(tag, labels[i].tag)) return labels[i].label;
    }
    return NULL;
}

static void paragraph(StrList *body) {
    if (body->len && array_last(body).len) strlist_push_cstr(body, "");
}

static void push_inline(StrList *body, StrView line) {
    Str text = fortran_lsp_doc_inline_tags(line);
    array_push(body, text);
}

static FortranDoc parse_doc(const DocLines *lines) {
    FortranDoc result = {0};
    StrList body = STRLIST_INIT;
    enum { DOC_BODY, DOC_PARAM, DOC_RETURN } mode = DOC_BODY;
    size_t first = 0, last = lines->len;
    while (first < last && !lines->items[first].len) first++;
    while (last > first && !lines->items[last - 1].len) last--;
    for (size_t i = first; i < last; i++) {
        StrView raw = lines->items[i];
        StrView text = fortran_lsp_doc_trim(raw);
        if (text.len > 1 && (text.ptr[0] == '@' || text.ptr[0] == '\\') && letter(text.ptr[1])) {
            StrView tail = sv_tail(text, 1);
            size_t length = name_length(tail);
            StrView tag = sv_sub(tail, 0, length);
            StrView rest = fortran_lsp_doc_trim(sv_tail(tail, length));
            if (tag_is(tag, "param") || tag_is(tag, "tparam") || tag_is(tag, "arg")) {
                if (rest.len && rest.ptr[0] == '[') {
                    size_t close = sv_find_char(rest, ']', 0);
                    rest = close == SV_NPOS ? SV_LIT("") : fortran_lsp_doc_trim(sv_tail(rest, close + 1));
                }
                size_t param_length = name_length(rest);
                if (param_length) {
                    FortranDocParam param = {
                        str_from(sv_sub(rest, 0, param_length)),
                        fortran_lsp_doc_inline_tags(fortran_lsp_doc_trim(sv_tail(rest, param_length))),
                    };
                    str_ascii_lower(&param.name);
                    array_push(&result.params, param);
                    mode = DOC_PARAM;
                    continue;
                }
            } else if (tag_is(tag, "return") || tag_is(tag, "returns") || tag_is(tag, "result") || tag_is(tag, "retval")) {
                str_free(&result.returns);
                result.returns = fortran_lsp_doc_inline_tags(rest);
                mode = DOC_RETURN;
                continue;
            } else if (tag_is(tag, "brief") || tag_is(tag, "short") || tag_is(tag, "summary") || tag_is(tag, "details")) {
                if (tag_is(tag, "details")) paragraph(&body);
                if (rest.len) push_inline(&body, rest);
                mode = DOC_BODY;
                continue;
            } else if (tag_is(tag, "code")) {
                strlist_push_cstr(&body, "```fortran");
                mode = DOC_BODY;
                continue;
            } else if (tag_is(tag, "endcode")) {
                strlist_push_cstr(&body, "```");
                continue;
            } else {
                const char *label = tag_label(tag);
                if (label) {
                    paragraph(&body);
                    Str line = str_printf("**%s:** ", label);
                    Str inline_text = fortran_lsp_doc_inline_tags(rest);
                    str_append(&line, str_view(&inline_text));
                    str_free(&inline_text);
                    array_push(&body, line);
                    mode = DOC_BODY;
                    continue;
                }
            }
        }
        if (mode != DOC_BODY) {
            if (!text.len) {
                mode = DOC_BODY;
                continue;
            }
            Str *target = mode == DOC_PARAM ? &array_last(&result.params).text : &result.returns;
            if (target->len) str_push(target, ' ');
            Str line = fortran_lsp_doc_inline_tags(text);
            str_append(target, str_view(&line));
            str_free(&line);
        } else {
            push_inline(&body, raw);
        }
    }
    first = 0;
    last = body.len;
    while (first < last && !fortran_lsp_doc_trim(str_view(&body.items[first])).len) first++;
    while (last > first && !fortran_lsp_doc_trim(str_view(&body.items[last - 1])).len) last--;
    for (size_t i = first; i < last; i++) {
        if (i > first) str_push(&result.body, '\n');
        str_append(&result.body, str_view(&body.items[i]));
    }
    strlist_free(&body);
    return result;
}

FortranDoc fortran_doc_read(const FortranDocSource *source, int first, int last, int own) {
    DocLines lines = ARRAY_INIT;
    collect_lines(source, first, last, own, &lines);
    FortranDoc doc = parse_doc(&lines);
    array_free(&lines);
    return doc;
}

void fortran_doc_free(FortranDoc *doc) {
    str_free(&doc->body);
    str_free(&doc->returns);
    for (size_t i = 0; i < doc->params.len; i++) {
        str_free(&doc->params.items[i].name);
        str_free(&doc->params.items[i].text);
    }
    array_free(&doc->params);
}

static bool valid_target(FortranLookupTarget target) {
    return target.doc && target.symbol >= 0;
}

static bool procedure_kind(FortranSymbolKind kind) {
    return kind == FORTRAN_SYMBOL_FUNCTION || kind == FORTRAN_SYMBOL_SUBROUTINE || kind == FORTRAN_SYMBOL_ENTRY;
}

static FortranLookupTarget named_procedure(const FortranTargetDocOps *ops, FortranLookupTarget from, StrView name) {
    int scope = fortran_member_scope(ops->members, from);
    return fortran_lookup_in(ops->members->lookup, from.doc, scope, name, 0);
}

static Str summarize(const FortranTargetDocOps *ops, FortranLookupTarget target) {
    if (!valid_target(target)) return (Str){0};
    Str body = ops->body(target, NULL);
    Str summary = fortran_lsp_doc_summary(str_view(&body));
    str_free(&body);
    return summary;
}

static bool is_procedure(const FortranTargetDocOps *ops, FortranLookupTarget target) {
    return valid_target(target) && procedure_kind(ops->symbol(target).kind);
}

static void join(Str *out, StrView suffix) {
    if (!suffix.len) return;
    if (out->len) str_append_cstr(out, "\n\n");
    str_append(out, suffix);
}

static StrView dummy_at(const void *ctx, size_t index) {
    return str_view(&((const StrList *)ctx)->items[index]);
}

static void append_specific(Str *body, const char *heading, StrView label, StrView summary, bool first) {
    if (first) join(body, sv_from_cstr(heading));
    str_append_cstr(body, "\n- `");
    str_append(body, label);
    str_push(body, '`');
    if (summary.len) {
        str_append_cstr(body, ": ");
        str_append(body, summary);
    }
}

static void binding_specifics(const FortranTargetDocOps *ops, FortranLookupTarget target, FortranDocSymbol symbol, Str *body) {
    if (symbol.owner < 0) return;
    FortranLookupTarget owner = {target.doc, symbol.owner};
    for (size_t i = 0; i < symbol.specifics->len; i++) {
        StrView name = str_view(&symbol.specifics->items[i]);
        FortranLookupTarget binding = fortran_member_of(ops->members, owner, name);
        Str summary = summarize(ops, binding);
        if (!summary.len && valid_target(binding)) {
            str_free(&summary);
            summary = summarize(ops, named_procedure(ops, binding, ops->symbol(binding).target));
        }
        append_specific(body, "**Specific bindings**\n", name, str_view(&summary), i == 0);
        str_free(&summary);
    }
}

static void procedure_specifics(const FortranTargetDocOps *ops, FortranLookupTarget target, FortranDocSymbol symbol, Str *body) {
    const char *heading = symbol.kind == FORTRAN_SYMBOL_TYPE ? "**Constructors**\n" : "**Specific procedures**\n";
    for (size_t i = 0; i < symbol.specifics->len; i++) {
        StrView name = str_view(&symbol.specifics->items[i]);
        FortranLookupTarget proc = named_procedure(ops, target, name);
        if (is_procedure(ops, proc)) {
            FortranDocSymbol p = ops->symbol(proc);
            // Render all dummies, including alternate-return placeholders.
            FortranSignatureLabel label = fortran_signature_label(p.spelling, SV_LIT(""), false, p.dummies->len,
                                                                   dummy_at, p.dummies);
            Str summary = summarize(ops, proc);
            append_specific(body, heading, str_view(&label.text), str_view(&summary), i == 0);
            fortran_signature_label_free(&label);
            str_free(&summary);
        } else {
            append_specific(body, heading, name, SV_LIT(""), i == 0);
        }
    }
}

Str fortran_target_docs(const FortranTargetDocOps *ops, FortranLookupTarget target, bool list_specifics) {
    if (!valid_target(target)) return (Str){0};
    FortranDocSymbol symbol = ops->symbol(target);
    bool has_params = false;
    Str body = ops->body(target, &has_params);
    if (procedure_kind(symbol.kind)) {
        Str args = ops->arguments(target, (FortranLookupTarget){NULL, -1}, false);
        join(&body, str_view(&args));
        str_free(&args);
    } else if (symbol.kind == FORTRAN_SYMBOL_BINDING) {
        if (symbol.generic_binding) {
            if (list_specifics) binding_specifics(ops, target, symbol, &body);
        } else {
            FortranLookupTarget proc = named_procedure(ops, target, symbol.target);
            if (is_procedure(ops, proc)) {
                if (!body.len) {
                    str_free(&body);
                    body = ops->body(proc, NULL);
                }
                Str args = ops->arguments(proc, target, has_params);
                join(&body, str_view(&args));
                str_free(&args);
            }
        }
    } else if (symbol.kind == FORTRAN_SYMBOL_INTERFACE || symbol.kind == FORTRAN_SYMBOL_TYPE) {
        if (list_specifics) procedure_specifics(ops, target, symbol, &body);
    } else if (symbol.kind == FORTRAN_SYMBOL_DUMMY && !body.len) {
        str_free(&body);
        body = ops->dummy_fallback(target);
    }
    return body;
}
