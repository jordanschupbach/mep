// mep's D language server, analysis half: see d_lsp.h. The analysis is
// d_lsp_index.c's (tree-sitter-d's tree, scopes and resolved references);
// the druntime/Phobos vocabulary is d_lsp_vocab_data.c's; formatting is
// d_format.c's (a port of dfmt).
#include "d_lsp.h"

#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/mem.h"
#include "d_format.h"
#include "d_lsp_index.h"
#include "d_lsp_vocab.h"

struct DLspDocument {
    StrList lines;
    Str text;  // the lines joined by '\n'
    ARRAY(uint32_t) line_starts;
    DIndex ix;
};

// --- Positions ---------------------------------------------------------------------

static uint32_t offset_of(const DLspDocument *doc, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= doc->line_starts.len) return (uint32_t)doc->text.len;
    const uint32_t start = doc->line_starts.items[line];
    const size_t len = doc->lines.items[line].len;
    if (col < 0) col = 0;
    return start + (uint32_t)((size_t)col > len ? len : (size_t)col);
}

static void position_of(const DLspDocument *doc, uint32_t offset, int *line, int *col) {
    size_t lo = 0, hi = doc->line_starts.len;
    while (lo + 1 < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (doc->line_starts.items[mid] <= offset)
            lo = mid;
        else
            hi = mid;
    }
    *line = (int)lo;
    *col = (int)(offset - (doc->line_starts.len ? doc->line_starts.items[lo] : 0));
}

static DLspRange range_of(const DLspDocument *doc, uint32_t start, uint32_t end) {
    DLspRange r;
    position_of(doc, start, &r.line, &r.col);
    position_of(doc, end, &r.end_line, &r.end_col);
    return r;
}

static StrView text_of(const DLspDocument *doc, uint32_t start, uint32_t end) {
    return sv_make(doc->text.ptr + start, end - start);
}

static StrView ref_text(const DLspDocument *doc, const DRef *r) { return text_of(doc, r->start, r->end); }

DLspDocument *d_lsp_analyze(const StrView *lines, size_t count) {
    DLspDocument *doc = xcalloc(1, sizeof(*doc));
    for (size_t i = 0; i < count; ++i) {
        strlist_push(&doc->lines, lines[i]);
        array_push(&doc->line_starts, (uint32_t)doc->text.len);
        str_append(&doc->text, lines[i]);
        if (i + 1 < count) str_push(&doc->text, '\n');
    }
    if (count == 0) array_push(&doc->line_starts, 0);
    doc->ix = d_index_build(str_view(&doc->text));
    return doc;
}

void d_lsp_document_free(DLspDocument *doc) {
    if (!doc) return;
    strlist_free(&doc->lines);
    str_free(&doc->text);
    array_free(&doc->line_starts);
    d_index_free(&doc->ix);
    free(doc);
}

// --- Diagnostics -------------------------------------------------------------------

static void push_diagnostic(DLspDiagnosticList *out, DLspRange range, DLspSeverity severity, const char *code,
                            Str message, bool unnecessary) {
    DLspDiagnostic d = {.range = range, .severity = severity, .message = message, .unnecessary = unnecessary};
    d.code = str_from(sv_from_cstr(code));
    array_push(out, d);
}

// The outermost function scope around `scope` (a nested function's
// variables can be used by the functions inside it).
static int outermost_function_scope(const DIndex *ix, int scope) {
    int found = -1;
    for (int s = scope; s >= 0; s = ix->scopes.items[s].parent)
        if (ix->scopes.items[s].function) found = s;
    return found;
}

static bool name_used_in(const DLspDocument *doc, StrView name, uint32_t start, uint32_t end, uint32_t except) {
    const DIndex *ix = &doc->ix;
    for (size_t i = 0; i < ix->refs.len; ++i) {
        const DRef *r = &ix->refs.items[i];
        if (r->start < start) continue;
        if (r->start >= end) break;
        if (r->start != except && sv_eq(ref_text(doc, r), name)) return true;
    }
    return false;
}

static bool mixin_in_range(const DLspDocument *doc, int function, uint32_t start, uint32_t end) {
    const DIndex *ix = &doc->ix;
    if (function >= 0) return (ix->function_flags.items[function] & (D_FN_MIXIN | D_FN_ASM)) != 0;
    // No function declaration (a function literal at module level): any
    // function declared inside the range with a mixin.
    if (!ix->file_has_mixin) return false;
    (void)start, (void)end;
    return true;
}

DLspDiagnosticList d_lsp_diagnostics(const DLspDocument *doc) {
    DLspDiagnosticList out = {0};
    const DIndex *ix = &doc->ix;
    for (size_t i = 0; i < ix->errors.len; ++i) {
        const DSyntaxError *e = &ix->errors.items[i];
        push_diagnostic(&out, range_of(doc, e->start, e->end), D_LSP_SEVERITY_ERROR, "syntax-error",
                        str_from(str_view(&e->message)), false);
    }
    if (ix->errors.len) return out;  // the tree is unreliable around errors
    for (size_t i = 0; i < ix->decls.len; ++i) {
        const DDecl *d = &ix->decls.items[i];
        const StrView name = str_view(&d->name);
        if (name.len == 0 || name.ptr[0] == '_') continue;
        if (d->kind == DK_VARIABLE && d->local && !d->loop_or_catch) {
            const int fs = outermost_function_scope(ix, d->scope);
            if (fs < 0) continue;
            const DScope *scope = &ix->scopes.items[fs];
            const int owner = scope->owner;
            if (mixin_in_range(doc, owner, scope->start, scope->end)) continue;
            if (name_used_in(doc, name, scope->start, scope->end, d->name_start)) continue;
            Str message = STR_INIT;
            str_appendf(&message, "variable `%.*s` is never used", (int)name.len, name.ptr);
            push_diagnostic(&out, range_of(doc, d->name_start, d->name_end), D_LSP_SEVERITY_WARNING,
                            "unused-variable", message, true);
        } else if (d->kind == DK_IMPORT_BIND && !d->exported) {
            if (ix->file_has_mixin) continue;
            if (name_used_in(doc, name, 0, (uint32_t)doc->text.len + 1, d->name_start)) continue;
            Str message = STR_INIT;
            str_appendf(&message, "`%.*s` is imported but never used", (int)name.len, name.ptr);
            push_diagnostic(&out, range_of(doc, d->name_start, d->name_end), D_LSP_SEVERITY_WARNING,
                            "unused-import", message, true);
        }
    }
    return out;
}

Str d_lsp_format_diagnostic(StrView path, const DLspDiagnostic *d) {
    const char *severity = "hint";
    switch (d->severity) {
    case D_LSP_SEVERITY_ERROR: severity = "error"; break;
    case D_LSP_SEVERITY_WARNING: severity = "warning"; break;
    case D_LSP_SEVERITY_INFORMATION: severity = "info"; break;
    case D_LSP_SEVERITY_HINT: break;
    }
    Str text = str_from(path);
    str_appendf(&text, ":%lld:%lld: %s: ", (long long)d->range.line + 1, (long long)d->range.col + 1, severity);
    str_append(&text, str_view(&d->message));
    str_append_cstr(&text, " [");
    str_append(&text, str_view(&d->code));
    str_push(&text, ']');
    return text;
}

bool d_lsp_diagnostic_fails(const DLspDiagnostic *d) {
    return d->severity == D_LSP_SEVERITY_ERROR || d->severity == D_LSP_SEVERITY_WARNING;
}

// --- The vocabulary ----------------------------------------------------------------

// The first vocabulary entry named `name`, or d_vocab_count.
static size_t vocab_first(StrView name) {
    size_t lo = 0, hi = d_vocab_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(d_vocab[mid].name), name) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static bool module_imported(const DLspDocument *doc, const char *module) {
    if (strcmp(module, "object") == 0) return true;
    const StrList *imports = &doc->ix.imports;
    for (size_t i = 0; i < imports->len; ++i)
        if (sv_eq_cstr(str_view(&imports->items[i]), module)) return true;
    // `import std.algorithm;` imports std.algorithm.searching etc. (package modules).
    for (size_t i = 0; i < imports->len; ++i) {
        const StrView m = str_view(&imports->items[i]);
        const StrView mod = sv_from_cstr(module);
        if (mod.len > m.len && sv_starts_with(mod, m) && mod.ptr[m.len] == '.' &&
            sv_find_char(sv_tail(mod, m.len + 1), '.', 0) == SV_NPOS)
            return true;
    }
    return false;
}

// The best vocabulary entry for `name`: one from an imported module first.
static const DVocabEntry *vocab_lookup(const DLspDocument *doc, StrView name, bool functions_only) {
    const DVocabEntry *fallback = NULL;
    for (size_t i = vocab_first(name); i < d_vocab_count && sv_eq_cstr(name, d_vocab[i].name); ++i) {
        const DVocabEntry *e = &d_vocab[i];
        if (functions_only && e->kind != D_VOCAB_FUNCTION && e->kind != D_VOCAB_TEMPLATE) continue;
        if (module_imported(doc, e->module)) return e;
        if (!fallback) fallback = e;
    }
    return fallback;
}

static DLspKind vocab_completion_kind(unsigned char kind) {
    switch ((DVocabKind)kind) {
    case D_VOCAB_FUNCTION: return D_LSP_KIND_FUNCTION;
    case D_VOCAB_TYPE: return D_LSP_KIND_STRUCT;
    case D_VOCAB_ENUM: return D_LSP_KIND_ENUM;
    case D_VOCAB_TEMPLATE: return D_LSP_KIND_FUNCTION;
    case D_VOCAB_VARIABLE: return D_LSP_KIND_VARIABLE;
    case D_VOCAB_ALIAS: return D_LSP_KIND_CLASS;
    case D_VOCAB_ENUM_MEMBER: return D_LSP_KIND_ENUM_MEMBER;
    }
    return D_LSP_KIND_TEXT;
}

static Str vocab_markdown(const DVocabEntry *e) {
    Str s = STR_INIT;
    str_appendf(&s, "```d\n%s\n```\n\n`%s`", e->signature, e->module);
    if (e->doc[0]) str_appendf(&s, "\n\n%s", e->doc);
    return s;
}

// --- Completion --------------------------------------------------------------------

static bool word_byte(char c) {
    return c == '_' || (unsigned char)c >= 0x80 || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

static DLspKind decl_completion_kind(DDeclKind k) {
    switch (k) {
    case DK_FUNCTION: return D_LSP_KIND_FUNCTION;
    case DK_METHOD: return D_LSP_KIND_METHOD;
    case DK_CTOR: return D_LSP_KIND_CONSTRUCTOR;
    case DK_STRUCT: case DK_UNION: return D_LSP_KIND_STRUCT;
    case DK_CLASS: case DK_TEMPLATE: case DK_MIXIN_TEMPLATE: case DK_ALIAS: return D_LSP_KIND_CLASS;
    case DK_INTERFACE: return D_LSP_KIND_INTERFACE;
    case DK_ENUM: return D_LSP_KIND_ENUM;
    case DK_ENUM_MEMBER: return D_LSP_KIND_ENUM_MEMBER;
    case DK_FIELD: return D_LSP_KIND_FIELD;
    case DK_CONSTANT: return D_LSP_KIND_CONSTANT;
    case DK_TEMPLATE_PARAMETER: return D_LSP_KIND_TYPE_PARAMETER;
    case DK_IMPORT_BIND: return D_LSP_KIND_FUNCTION;
    case DK_VARIABLE: case DK_PARAMETER: case DK_LABEL: return D_LSP_KIND_VARIABLE;
    }
    return D_LSP_KIND_TEXT;
}

typedef struct Completer {
    DLspCompletionItemList *out;
    StrMap seen;
    StrView prefix;
    int start, end;
} Completer;

static void offer(Completer *c, StrView label, DLspKind kind, StrView detail, StrView doc) {
    if (label.len == 0 || !sv_starts_with(label, c->prefix)) return;
    bool added = false;
    strmap_put(&c->seen, label, &added);
    if (!added) return;
    DLspCompletionItem item = {
        .label = str_from(label),
        .insert_text = str_from(label),
        .kind = kind,
        .detail = str_from(detail),
        .documentation = str_from(doc),
        .replace_start = c->start,
        .replace_end = c->end,
    };
    array_push(c->out, item);
}

static void offer_decl(Completer *c, const DDecl *d) {
    if (d->kind == DK_CTOR) return;
    offer(c, str_view(&d->name), decl_completion_kind(d->kind), str_view(&d->signature), str_view(&d->doc));
}

static void offer_vocab(Completer *c, const DVocabEntry *e) {
    offer(c, sv_from_cstr(e->name), vocab_completion_kind(e->kind), sv_from_cstr(e->signature),
          sv_from_cstr(e->doc));
}

static void offer_module_members(Completer *c, StrView module) {
    for (size_t i = 0; i < d_vocab_count; ++i)
        if (sv_eq_cstr(module, d_vocab[i].module)) offer_vocab(c, &d_vocab[i]);
}

// Module names continuing `path` (`std.al` -> std.algorithm, ...), offered
// as their next component when `component` (after a dot), whole otherwise.
static void offer_modules(Completer *c, StrView path, bool component) {
    for (size_t i = 0; i < d_vocab_module_count; ++i) {
        const StrView m = sv_from_cstr(d_vocab_modules[i]);
        if (!sv_starts_with(m, path)) continue;
        if (!component) {
            offer(c, m, D_LSP_KIND_MODULE, SV_LIT(""), SV_LIT(""));
            continue;
        }
        StrView rest = sv_tail(m, path.len);
        const size_t dot = sv_find_char(rest, '.', 0);
        if (dot != SV_NPOS) rest = sv_sub(rest, 0, dot);
        offer(c, rest, D_LSP_KIND_MODULE, SV_LIT(""), SV_LIT(""));
    }
}

static void offer_members(Completer *c, const DIndex *ix, int aggregate) {
    const int body = ix->decls.items[aggregate].body_scope;
    for (size_t i = 0; i < ix->decls.len; ++i)
        if (ix->decls.items[i].scope == body && ix->decls.items[i].kind != DK_TEMPLATE_PARAMETER)
            offer_decl(c, &ix->decls.items[i]);
}

static const char *const properties[] = {"alignof", "dup", "idup", "init", "keys", "length", "mangleof", "max",
                                         "min",     "ptr", "sizeof", "stringof", "tupleof", "values"};

static void offer_ufcs(Completer *c, const DLspDocument *doc) {
    for (size_t i = 0; i < sizeof properties / sizeof *properties; ++i)
        offer(c, sv_from_cstr(properties[i]), D_LSP_KIND_PROPERTY, SV_LIT(""), SV_LIT(""));
    const DIndex *ix = &doc->ix;
    for (size_t i = 0; i < ix->decls.len; ++i) {
        const DDecl *d = &ix->decls.items[i];
        if ((d->kind == DK_FUNCTION && d->scope == 0) || d->kind == DK_IMPORT_BIND) offer_decl(c, d);
    }
    for (size_t i = 0; i < d_vocab_count; ++i)
        if (d_vocab[i].kind == D_VOCAB_FUNCTION && module_imported(doc, d_vocab[i].module)) offer_vocab(c, &d_vocab[i]);
}

// What a dotted path `a.b.c` (before the cursor's dot) names: an aggregate, or -1.
static int resolve_path(const DLspDocument *doc, StrView path, int scope, uint32_t offset) {
    const DIndex *ix = &doc->ix;
    StrView rest = path, part;
    int current = -1;
    bool first = true;
    while (sv_split_next(&rest, '.', &part)) {
        int d;
        if (first) {
            if (sv_eq_cstr(part, "this")) {
                for (int s = scope; s >= 0; s = ix->scopes.items[s].parent) {
                    const int owner = ix->scopes.items[s].owner;
                    if (owner >= 0 && (ix->decls.items[owner].kind == DK_STRUCT ||
                                       ix->decls.items[owner].kind == DK_CLASS ||
                                       ix->decls.items[owner].kind == DK_UNION))
                        return owner;
                }
                return -1;
            }
            d = d_index_lookup(ix, part, scope, offset);
            first = false;
        } else {
            if (current < 0) return -1;
            const int body = ix->decls.items[current].body_scope;
            d = -1;
            for (size_t i = 0; i < ix->decls.len; ++i)
                if (ix->decls.items[i].scope == body && sv_eq(str_view(&ix->decls.items[i].name), part)) {
                    d = (int)i;
                    break;
                }
        }
        if (d < 0) return -1;
        const DDecl *decl = &ix->decls.items[d];
        if (decl->kind == DK_STRUCT || decl->kind == DK_CLASS || decl->kind == DK_INTERFACE ||
            decl->kind == DK_UNION || decl->kind == DK_ENUM || decl->kind == DK_TEMPLATE)
            current = d;
        else if (decl->type.len)
            current = d_index_type_decl(ix, str_view(&decl->type), decl->scope, decl->start);
        else
            current = -1;
    }
    return current;
}

static void offer_scope(Completer *c, const DLspDocument *doc, int scope, uint32_t offset) {
    const DIndex *ix = &doc->ix;
    bool *in_chain = xcalloc(ix->scopes.len, sizeof *in_chain);
    for (int s = scope; s >= 0; s = ix->scopes.items[s].parent) in_chain[s] = true;
    // Innermost first, so a local shadows a global of the same name.
    for (int s = scope; s >= 0; s = ix->scopes.items[s].parent) {
        const bool ordered = ix->scopes.items[s].function;
        for (size_t i = 0; i < ix->decls.len; ++i) {
            const DDecl *d = &ix->decls.items[i];
            if (d->scope != s) continue;
            if (ordered && d->name_start > offset && d->kind != DK_FUNCTION) continue;
            offer_decl(c, d);
        }
    }
    free(in_chain);
    size_t count = 0;
    const char *const *keywords = d_keywords(&count);
    for (size_t i = 0; i < count; ++i) offer(c, sv_from_cstr(keywords[i]), D_LSP_KIND_KEYWORD, SV_LIT(""), SV_LIT(""));
    for (size_t i = 0; i < d_vocab_count; ++i)
        if (module_imported(doc, d_vocab[i].module)) offer_vocab(c, &d_vocab[i]);
}

DLspCompletionItemList d_lsp_completions(const DLspDocument *doc, int line, int col) {
    DLspCompletionItemList out = {0};
    if (line < 0 || (size_t)line >= doc->lines.len) return out;
    const StrView text = str_view(&doc->lines.items[line]);
    if (col < 0) col = 0;
    if ((size_t)col > text.len) col = (int)text.len;
    int start = col;
    while (start > 0 && word_byte(text.ptr[start - 1])) --start;
    Completer c = {.out = &out, .prefix = sv_sub(text, (size_t)start, (size_t)(col - start)), .start = start,
                   .end = col};
    strmap_init(&c.seen, 1);
    const uint32_t offset = offset_of(doc, line, col);
    const int scope = d_index_scope_at(&doc->ix, offset);

    // An import line: module paths, or after `:` the module's members.
    const StrView before = sv_sub(text, 0, (size_t)col);
    const StrView trimmed = sv_trim_left(before);
    size_t import_at = SV_NPOS;
    if (sv_starts_with(trimmed, SV_LIT("import "))) import_at = (size_t)(trimmed.ptr - text.ptr) + 7;
    else {
        const size_t k = sv_find(before, SV_LIT(" import "), 0);
        if (k != SV_NPOS && sv_find_char(before, ';', 0) == SV_NPOS) import_at = k + 8;
    }
    if (import_at != SV_NPOS && import_at <= (size_t)col) {
        StrView path = sv_trim(sv_sub(text, import_at, (size_t)col - import_at));
        const size_t colon = sv_find_char(path, ':', 0);
        if (colon != SV_NPOS) {
            offer_module_members(&c, sv_trim(sv_sub(path, 0, colon)));
        } else {
            const size_t comma = sv_rfind_char(path, ',');
            if (comma != SV_NPOS) path = sv_trim(sv_tail(path, comma + 1));
            const size_t dot = sv_rfind_char(path, '.');
            offer_modules(&c, sv_sub(path, 0, dot == SV_NPOS ? 0 : dot + 1), true);
        }
        strmap_free(&c.seen);
        return out;
    }

    if (start > 0 && text.ptr[start - 1] == '.') {
        // `a.b.` : members of what `a.b` is, else a module path, else UFCS.
        int k = start - 1;
        while (k > 0 && (word_byte(text.ptr[k - 1]) || text.ptr[k - 1] == '.')) --k;
        StrView path = sv_sub(text, (size_t)k, (size_t)(start - 1 - k));
        if (path.len && path.ptr[0] == '.') path = sv_tail(path, 1);
        bool module_path = false;
        if (path.len) {
            Str dotted = str_from(path);
            str_push(&dotted, '.');
            for (size_t i = 0; i < d_vocab_module_count; ++i)
                if (sv_starts_with(sv_from_cstr(d_vocab_modules[i]), str_view(&dotted))) module_path = true;
            if (module_path) {
                offer_modules(&c, str_view(&dotted), true);
                offer_module_members(&c, path);
            }
            str_free(&dotted);
        }
        if (!module_path) {
            const int aggregate = path.len ? resolve_path(doc, path, scope, offset) : -1;
            if (aggregate >= 0) offer_members(&c, &doc->ix, aggregate);
            offer_ufcs(&c, doc);
        }
    } else {
        offer_scope(&c, doc, scope, offset);
    }
    strmap_free(&c.seen);
    return out;
}

// --- Hover -------------------------------------------------------------------------

static Str decl_markdown(const DDecl *d) {
    Str s = STR_INIT;
    str_append_cstr(&s, "```d\n");
    if (d->signature.len)
        str_append(&s, str_view(&d->signature));
    else
        str_append(&s, str_view(&d->name));
    str_append_cstr(&s, "\n```");
    if (d->doc.len) {
        str_append_cstr(&s, "\n\n");
        str_append(&s, str_view(&d->doc));
    }
    return s;
}

// The declaration at a position: a resolved reference's, or a declaration's own name.
static int decl_at(const DLspDocument *doc, uint32_t offset, int *ref) {
    *ref = d_index_ref_at(&doc->ix, offset);
    if (*ref >= 0) return doc->ix.refs.items[*ref].decl;
    return d_index_decl_name_at(&doc->ix, offset);
}

DLspHoverInfo d_lsp_hover(const DLspDocument *doc, int line, int col) {
    DLspHoverInfo info = {0};
    const uint32_t offset = offset_of(doc, line, col);
    int ref = -1;
    const int d = decl_at(doc, offset, &ref);
    if (d >= 0) {
        const DDecl *decl = &doc->ix.decls.items[d];
        info.found = true;
        info.text = decl_markdown(decl);
        if (ref >= 0)
            info.range = range_of(doc, doc->ix.refs.items[ref].start, doc->ix.refs.items[ref].end);
        else
            info.range = range_of(doc, decl->name_start, decl->name_end);
        // An import binding: what it imports.
        if (decl->kind == DK_IMPORT_BIND) {
            const DVocabEntry *e = vocab_lookup(doc, str_view(&decl->name), false);
            if (e) {
                str_free(&info.text);
                info.text = vocab_markdown(e);
            }
        }
        return info;
    }
    if (ref < 0) return info;
    const DRef *r = &doc->ix.refs.items[ref];
    const DVocabEntry *e = vocab_lookup(doc, ref_text(doc, r), r->member);
    if (!e) return info;
    info.found = true;
    info.text = vocab_markdown(e);
    info.range = range_of(doc, r->start, r->end);
    return info;
}

// --- Signature help ----------------------------------------------------------------

// The parameters of a signature: the last top-level parenthesized list.
static void split_parameters(StrView sig, StrList *params) {
    size_t open = SV_NPOS, close = SV_NPOS;
    int depth = 0;
    char quote = 0;
    size_t group_start = 0;
    for (size_t i = 0; i < sig.len; ++i) {
        const char ch = sig.ptr[i];
        if (quote) {
            if (ch == '\\') ++i;
            else if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '"' || ch == '\'' || ch == '`') {
            quote = ch;
        } else if (ch == '(') {
            if (depth == 0) group_start = i;
            ++depth;
        } else if (ch == ')') {
            if (depth > 0 && --depth == 0) {
                // `if (...)` constraints are left out of signatures already.
                open = group_start;
                close = i;
            }
        }
    }
    if (open == SV_NPOS) return;
    const StrView inside = sv_sub(sig, open + 1, close - open - 1);
    size_t from = 0;
    depth = 0;
    quote = 0;
    for (size_t i = 0; i <= inside.len; ++i) {
        const char ch = i < inside.len ? inside.ptr[i] : ',';
        if (quote) {
            if (ch == '\\') ++i;
            else if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '"' || ch == '\'' || ch == '`') quote = ch;
        else if (ch == '(' || ch == '[' || ch == '{') ++depth;
        else if (ch == ')' || ch == ']' || ch == '}') --depth;
        else if (ch == ',' && depth == 0) {
            const StrView p = sv_trim(sv_sub(inside, from, i - from));
            if (p.len) strlist_push(params, p);
            from = i + 1;
        }
    }
}

DLspSignatureHelp d_lsp_signature_at(const DLspDocument *doc, int line, int col) {
    DLspSignatureHelp help = {0};
    const uint32_t offset = offset_of(doc, line, col);
    const char *t = doc->text.ptr;
    // Back to the unmatched `(`, counting the commas on the way.
    int depth = 0, commas = 0;
    uint32_t i = offset;
    uint32_t limit = offset > 4000 ? offset - 4000 : 0;
    bool found = false;
    while (i > limit) {
        const char ch = t[--i];
        if (ch == ')' || ch == ']' || ch == '}') {
            ++depth;
        } else if (ch == '(' || ch == '[' || ch == '{') {
            if (depth == 0) {
                if (ch != '(') return help;
                found = true;
                break;
            }
            --depth;
        } else if (ch == ',' && depth == 0) {
            ++commas;
        } else if (ch == ';' && depth == 0) {
            return help;
        }
    }
    if (!found) return help;
    uint32_t end = i;
    while (end > 0 && (t[end - 1] == ' ' || t[end - 1] == '\t')) --end;
    // `f!(T)(` / `f!T(`: past the template arguments.
    if (end > 0 && t[end - 1] == ')') {
        int d = 0;
        uint32_t k = end;
        while (k > 0) {
            const char ch = t[--k];
            if (ch == ')') ++d;
            else if (ch == '(' && --d == 0) break;
        }
        if (k > 0 && t[k - 1] == '!') end = k - 1;
    } else {
        uint32_t k = end;
        while (k > 0 && word_byte(t[k - 1])) --k;
        if (k > 0 && t[k - 1] == '!') {
            end = k - 1;
        }
    }
    uint32_t start = end;
    while (start > 0 && word_byte(t[start - 1])) --start;
    if (start == end) return help;
    const StrView name = text_of(doc, start, end);
    const DIndex *ix = &doc->ix;
    const int scope = d_index_scope_at(ix, start);
    int d = d_index_lookup(ix, name, scope, start);
    if (d < 0 || (ix->decls.items[d].kind != DK_FUNCTION && ix->decls.items[d].kind != DK_METHOD)) {
        d = -1;
        for (size_t k = 0; k < ix->decls.len; ++k) {
            const DDecl *decl = &ix->decls.items[k];
            if ((decl->kind == DK_FUNCTION || decl->kind == DK_METHOD) && sv_eq(str_view(&decl->name), name)) {
                d = (int)k;
                break;
            }
        }
    }
    if (d >= 0) {
        const DDecl *decl = &ix->decls.items[d];
        help.label = str_from(str_view(&decl->signature));
        help.documentation = str_from(str_view(&decl->doc));
    } else {
        const DVocabEntry *e = vocab_lookup(doc, name, true);
        if (!e) return help;
        help.label = str_from(sv_from_cstr(e->signature));
        help.documentation = str_from(sv_from_cstr(e->doc));
    }
    help.found = true;
    split_parameters(str_view(&help.label), &help.params);
    help.active_param = commas;
    if (help.params.len && help.active_param >= (int)help.params.len) {
        const StrView last = str_view(&help.params.items[help.params.len - 1]);
        help.active_param = sv_ends_with(last, SV_LIT("...")) ? (int)help.params.len - 1 : (int)help.params.len - 1;
    }
    return help;
}

// --- Navigation --------------------------------------------------------------------

DLspLocationList d_lsp_definition(const DLspDocument *doc, int line, int col) {
    DLspLocationList out = {0};
    int ref = -1;
    const int d = decl_at(doc, offset_of(doc, line, col), &ref);
    if (d < 0) return out;
    const DDecl *decl = &doc->ix.decls.items[d];
    DLspLocation loc = {.range = range_of(doc, decl->name_start, decl->name_end)};
    array_push(&out, loc);
    return out;
}

DLspReferenceList d_lsp_references(const DLspDocument *doc, int line, int col) {
    DLspReferenceList out = {0};
    int ref = -1;
    const int d = decl_at(doc, offset_of(doc, line, col), &ref);
    if (d < 0) return out;
    const DDecl *decl = &doc->ix.decls.items[d];
    if (decl->kind != DK_CTOR) {
        DLspReference def = {.range = range_of(doc, decl->name_start, decl->name_end), .is_definition = true};
        array_push(&out, def);
    }
    for (size_t i = 0; i < doc->ix.refs.len; ++i) {
        const DRef *r = &doc->ix.refs.items[i];
        if (r->decl != d) continue;
        DLspReference use = {.range = range_of(doc, r->start, r->end)};
        array_push(&out, use);
    }
    return out;
}

static bool renamable(const DDecl *d) {
    return d->local && (d->kind == DK_VARIABLE || d->kind == DK_PARAMETER || d->kind == DK_CONSTANT ||
                        d->kind == DK_ALIAS || d->kind == DK_FUNCTION || d->kind == DK_TEMPLATE_PARAMETER);
}

// Why renaming the local `d` is not certain, or NULL.
static const char *rename_blocker(const DLspDocument *doc, int d) {
    const DIndex *ix = &doc->ix;
    const DDecl *decl = &ix->decls.items[d];
    if (ix->errors.len) return "the file has syntax errors";
    const int fs = outermost_function_scope(ix, decl->scope);
    if (fs < 0) return "not a local declaration";
    const DScope *scope = &ix->scopes.items[fs];
    if (scope->owner >= 0 && (ix->function_flags.items[scope->owner] & (D_FN_MIXIN | D_FN_WITH | D_FN_ASM)))
        return "the function has a mixin, an asm block or a with statement";
    if (scope->owner < 0 && ix->file_has_mixin) return "the file has a string mixin";
    // A same-named identifier left unresolved (a member, or something the
    // analysis cannot see) might mean the declaration too.
    for (size_t i = 0; i < ix->refs.len; ++i) {
        const DRef *r = &ix->refs.items[i];
        if (r->start < scope->start || r->start >= scope->end) continue;
        if (r->decl < 0 && !r->member && sv_eq(ref_text(doc, r), str_view(&decl->name)))
            return "an unresolved use of the name";
    }
    return NULL;
}

DLspRenameTarget d_lsp_prepare_rename(const DLspDocument *doc, int line, int col) {
    DLspRenameTarget target = {0};
    int ref = -1;
    const uint32_t offset = offset_of(doc, line, col);
    const int d = decl_at(doc, offset, &ref);
    if (d < 0 || !renamable(&doc->ix.decls.items[d]) || rename_blocker(doc, d)) return target;
    target.found = true;
    if (ref >= 0)
        target.range = range_of(doc, doc->ix.refs.items[ref].start, doc->ix.refs.items[ref].end);
    else
        target.range = range_of(doc, doc->ix.decls.items[d].name_start, doc->ix.decls.items[d].name_end);
    target.placeholder = str_from(str_view(&doc->ix.decls.items[d].name));
    return target;
}

static bool valid_identifier(StrView name) {
    if (name.len == 0 || (name.ptr[0] >= '0' && name.ptr[0] <= '9')) return false;
    for (size_t i = 0; i < name.len; ++i)
        if (!word_byte(name.ptr[i])) return false;
    return !d_is_keyword(name);
}

DLspTextEditList d_lsp_rename(const DLspDocument *doc, int line, int col, StrView new_name, Str *error) {
    DLspTextEditList edits = {0};
    int ref = -1;
    const int d = decl_at(doc, offset_of(doc, line, col), &ref);
    if (d < 0 || !renamable(&doc->ix.decls.items[d])) {
        str_set(error, SV_LIT("only local variables, parameters and nested declarations can be renamed"));
        return edits;
    }
    const char *blocker = rename_blocker(doc, d);
    if (blocker) {
        str_set(error, SV_LIT("cannot rename safely: "));
        str_append_cstr(error, blocker);
        return edits;
    }
    if (!valid_identifier(new_name)) {
        str_set(error, SV_LIT("not a valid D identifier"));
        return edits;
    }
    const DIndex *ix = &doc->ix;
    const DDecl *decl = &ix->decls.items[d];
    if (sv_eq(new_name, str_view(&decl->name))) return edits;
    // The new name must not already mean something where the old one is used.
    const int clash = d_index_lookup(ix, new_name, decl->scope, decl->end);
    bool conflict = clash >= 0 && ix->decls.items[clash].scope == decl->scope;
    for (size_t i = 0; i < ix->refs.len && !conflict; ++i) {
        const DRef *r = &ix->refs.items[i];
        if (r->decl == d && d_index_lookup(ix, new_name, r->scope, r->start) >= 0) conflict = true;
    }
    if (conflict) {
        str_set(error, SV_LIT("the new name is already declared here"));
        return edits;
    }
    DLspTextEdit def = {.range = range_of(doc, decl->name_start, decl->name_end), .new_text = str_from(new_name)};
    array_push(&edits, def);
    for (size_t i = 0; i < ix->refs.len; ++i) {
        const DRef *r = &ix->refs.items[i];
        if (r->decl != d) continue;
        DLspTextEdit e = {.range = range_of(doc, r->start, r->end), .new_text = str_from(new_name)};
        array_push(&edits, e);
    }
    return edits;
}

// --- Outline / folding -------------------------------------------------------------

static bool outline_kind(DDeclKind k, DLspSymbolKind *out) {
    switch (k) {
    case DK_FUNCTION: *out = D_LSP_SYMBOL_KIND_FUNCTION; return true;
    case DK_METHOD: *out = D_LSP_SYMBOL_KIND_METHOD; return true;
    case DK_CTOR: *out = D_LSP_SYMBOL_KIND_CONSTRUCTOR; return true;
    case DK_STRUCT: case DK_UNION: *out = D_LSP_SYMBOL_KIND_STRUCT; return true;
    case DK_CLASS: case DK_TEMPLATE: case DK_MIXIN_TEMPLATE: *out = D_LSP_SYMBOL_KIND_CLASS; return true;
    case DK_INTERFACE: *out = D_LSP_SYMBOL_KIND_INTERFACE; return true;
    case DK_ENUM: *out = D_LSP_SYMBOL_KIND_ENUM; return true;
    case DK_ENUM_MEMBER: *out = D_LSP_SYMBOL_KIND_ENUM_MEMBER; return true;
    case DK_FIELD: *out = D_LSP_SYMBOL_KIND_FIELD; return true;
    case DK_VARIABLE: *out = D_LSP_SYMBOL_KIND_VARIABLE; return true;
    case DK_CONSTANT: *out = D_LSP_SYMBOL_KIND_CONSTANT; return true;
    case DK_ALIAS: *out = D_LSP_SYMBOL_KIND_CLASS; return true;
    case DK_IMPORT_BIND: case DK_PARAMETER: case DK_TEMPLATE_PARAMETER: case DK_LABEL: return false;
    }
    return false;
}

DLspSymbolList d_lsp_symbols(const DLspDocument *doc) {
    DLspSymbolList out = {0};
    const DIndex *ix = &doc->ix;
    int *symbol_of = xmalloc((ix->decls.len ? ix->decls.len : 1) * sizeof *symbol_of);
    for (size_t i = 0; i < ix->decls.len; ++i) {
        symbol_of[i] = -1;
        const DDecl *d = &ix->decls.items[i];
        DLspSymbolKind kind;
        if (d->local || !outline_kind(d->kind, &kind)) continue;
        int parent = -1;
        for (int p = d->parent; p >= 0; p = ix->decls.items[p].parent)
            if (symbol_of[p] >= 0) {
                parent = symbol_of[p];
                break;
            }
        DLspSymbol s = {
            .name = str_from(str_view(&d->name)),
            .detail = str_from(str_view(&d->signature)),
            .kind = kind,
            .range = range_of(doc, d->start, d->end),
            .sel_range = range_of(doc, d->name_start, d->name_end),
            .parent = parent,
        };
        symbol_of[i] = (int)out.len;
        array_push(&out, s);
    }
    free(symbol_of);
    return out;
}

static void push_fold(DLspFoldList *out, int start, int end, const char *kind) {
    if (end <= start) return;
    if (out->len && out->items[out->len - 1].start_line == start) return;
    DLspFold f = {.start_line = start, .end_line = end};
    f.kind = str_from(sv_from_cstr(kind));
    array_push(out, f);
}

static int cmp_fold(const void *a, const void *b) {
    const DLspFold *x = a, *y = b;
    if (x->start_line != y->start_line) return x->start_line < y->start_line ? -1 : 1;
    return x->end_line > y->end_line ? -1 : x->end_line < y->end_line;
}

DLspFoldList d_lsp_folds(const DLspDocument *doc) {
    DLspFoldList out = {0};
    const DIndex *ix = &doc->ix;
    int l0, c0, l1, c1;
    for (size_t i = 1; i < ix->scopes.len; ++i) {
        const DScope *s = &ix->scopes.items[i];
        position_of(doc, s->start, &l0, &c0);
        position_of(doc, s->end, &l1, &c1);
        push_fold(&out, l0, l1, "");
    }
    // Comments: a block comment over lines, or a run of line comments.
    for (size_t i = 0; i < ix->comments.len; ++i) {
        position_of(doc, ix->comments.items[i].start, &l0, &c0);
        position_of(doc, ix->comments.items[i].end, &l1, &c1);
        while (i + 1 < ix->comments.len) {
            int n0, nc0, n1, nc1;
            position_of(doc, ix->comments.items[i + 1].start, &n0, &nc0);
            if (n0 != l1 + 1) break;
            position_of(doc, ix->comments.items[i + 1].end, &n1, &nc1);
            l1 = n1;
            ++i;
        }
        push_fold(&out, l0, l1, "comment");
    }
    // Runs of imports.
    for (size_t i = 0; i < ix->import_spans.len; ++i) {
        position_of(doc, ix->import_spans.items[i].start, &l0, &c0);
        position_of(doc, ix->import_spans.items[i].end, &l1, &c1);
        while (i + 1 < ix->import_spans.len) {
            int n0, nc0, n1, nc1;
            position_of(doc, ix->import_spans.items[i + 1].start, &n0, &nc0);
            if (n0 > l1 + 1) break;
            position_of(doc, ix->import_spans.items[i + 1].end, &n1, &nc1);
            l1 = n1;
            ++i;
        }
        push_fold(&out, l0, l1, "imports");
    }
    if (out.len > 1) qsort(out.items, out.len, sizeof *out.items, cmp_fold);
    // One fold per start line (the outermost).
    size_t w = 0;
    for (size_t i = 0; i < out.len; ++i) {
        if (w && out.items[w - 1].start_line == out.items[i].start_line) {
            str_free(&out.items[i].kind);
            continue;
        }
        out.items[w++] = out.items[i];
    }
    out.len = w;
    return out;
}

// --- Formatting --------------------------------------------------------------------

DLspTextEditList d_lsp_format(const StrView *lines, size_t count, int width, Str *error) {
    DLspTextEditList edits = {0};
    Str text = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    if (count) str_push(&text, '\n');
    DFormatOptions options = d_format_defaults();
    if (width > 0) options.width = width;
    DFormatResult result = d_format(str_view(&text), &options);
    if (!result.ok) {
        str_clear(error);
        if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
        str_append(error, str_view(&result.error));
    } else if (!sv_eq(str_view(&text), str_view(&result.text))) {
        // One edit replacing the whole document.
        DLspTextEdit edit = {0};
        if (count) {
            edit.range.end_line = (int)(count - 1);
            edit.range.end_col = (int)lines[count - 1].len;
        }
        // The document's last line has no newline of its own here.
        StrView formatted = str_view(&result.text);
        if (formatted.len && formatted.ptr[formatted.len - 1] == '\n') --formatted.len;
        edit.new_text = str_from(formatted);
        array_push(&edits, edit);
    }
    d_format_free(&result);
    str_free(&text);
    return edits;
}

// --- Freeing -----------------------------------------------------------------------

void d_lsp_diagnostics_free(DLspDiagnosticList *list) {
    for (size_t i = 0; i < list->len; ++i) {
        str_free(&list->items[i].code);
        str_free(&list->items[i].message);
    }
    array_free(list);
}

void d_lsp_completions_free(DLspCompletionItemList *list) {
    for (size_t i = 0; i < list->len; ++i) {
        DLspCompletionItem *item = &list->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(list);
}

void d_lsp_hover_free(DLspHoverInfo *value) { str_free(&value->text); }

void d_lsp_signature_free(DLspSignatureHelp *value) {
    str_free(&value->label);
    strlist_free(&value->params);
    str_free(&value->documentation);
}

void d_lsp_definition_free(DLspLocationList *list) { array_free(list); }

void d_lsp_references_free(DLspReferenceList *list) { array_free(list); }

void d_lsp_edits_free(DLspTextEditList *list) {
    for (size_t i = 0; i < list->len; ++i) str_free(&list->items[i].new_text);
    array_free(list);
}

void d_lsp_rename_target_free(DLspRenameTarget *value) { str_free(&value->placeholder); }

void d_lsp_symbols_free(DLspSymbolList *list) {
    for (size_t i = 0; i < list->len; ++i) {
        str_free(&list->items[i].name);
        str_free(&list->items[i].detail);
    }
    array_free(list);
}

void d_lsp_folds_free(DLspFoldList *list) {
    for (size_t i = 0; i < list->len; ++i) str_free(&list->items[i].kind);
    array_free(list);
}
