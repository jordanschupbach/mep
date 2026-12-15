#include "fortran_lsp_render.h"
#include "fortran_lsp_text.h"
#include "fortran_lsp_vocab.h"

const char *fortran_symbol_kind_word(FortranSymbolKind k) {
    switch (k) {
        case FORTRAN_SYMBOL_VARIABLE: return "variable";
        case FORTRAN_SYMBOL_PARAMETER: return "parameter";
        case FORTRAN_SYMBOL_DUMMY: return "dummy argument";
        case FORTRAN_SYMBOL_RESULT: return "function result";
        case FORTRAN_SYMBOL_FUNCTION: return "function";
        case FORTRAN_SYMBOL_SUBROUTINE: return "subroutine";
        case FORTRAN_SYMBOL_MODULE: return "module";
        case FORTRAN_SYMBOL_TYPE: return "derived type";
        case FORTRAN_SYMBOL_INTERFACE: return "generic interface";
        case FORTRAN_SYMBOL_NAMELIST: return "namelist group";
        case FORTRAN_SYMBOL_COMMON: return "common block";
        case FORTRAN_SYMBOL_USE: return "use-associated name";
        case FORTRAN_SYMBOL_ASSOCIATE: return "associate name";
        case FORTRAN_SYMBOL_COMPONENT: return "component";
        case FORTRAN_SYMBOL_BINDING: return "type-bound procedure";
        case FORTRAN_SYMBOL_PROGRAM: return "program";
        case FORTRAN_SYMBOL_ENTRY: return "entry";
    }
    return "";
}

static void arguments(Str *out, const FortranRenderSymbol *s) {
    str_push(out, '(');
    for (size_t i = 0; i < s->dummy_count; i++) {
        if (i) str_append_cstr(out, ", ");
        str_append(out, s->dummy(s->ctx, i));
    }
    str_push(out, ')');
}

static void word_space(Str *out, StrView word) {
    if (!word.len) return;
    str_append(out, word);
    str_push(out, ' ');
}

Str fortran_render_symbol(const FortranRenderSymbol *s) {
    Str out = STR_INIT;
    if (s->kind == FORTRAN_SYMBOL_FUNCTION || s->kind == FORTRAN_SYMBOL_SUBROUTINE) {
        word_space(&out, s->type);
        str_append_cstr(&out, s->kind == FORTRAN_SYMBOL_FUNCTION ? "function " : "subroutine ");
        str_append(&out, s->spelling);
        arguments(&out, s);
        if (s->detail.len) {
            str_append_cstr(&out, "  ! ");
            str_append(&out, s->detail);
        }
        return out;
    }
    if (s->kind == FORTRAN_SYMBOL_USE) {
        str_append(&out, s->spelling);
        str_append_cstr(&out, "  ! from module ");
        str_append(&out, sv_sub(s->from, 0, sv_find_char(s->from, ':', 0)));
        return out;
    }
    str_append(&out, s->type.len ? s->type : sv_from_cstr(fortran_symbol_kind_word(s->kind)));
    bool in = (s->attrs & FORTRAN_ATTR_INTENT_IN) != 0, write = (s->attrs & FORTRAN_ATTR_INTENT_OUT) != 0;
    if (in && write) str_append_cstr(&out, ", intent(inout)");
    else if (in) str_append_cstr(&out, ", intent(in)");
    else if (write) str_append_cstr(&out, ", intent(out)");
    static const struct { uint32_t bit; const char *text; } attributes[] = {
        {FORTRAN_ATTR_PARAMETER, ", parameter"}, {FORTRAN_ATTR_ALLOCATABLE, ", allocatable"},
        {FORTRAN_ATTR_POINTER, ", pointer"}, {FORTRAN_ATTR_TARGET, ", target"},
        {FORTRAN_ATTR_OPTIONAL, ", optional"}, {FORTRAN_ATTR_SAVE, ", save"},
        {FORTRAN_ATTR_VALUE, ", value"}, {FORTRAN_ATTR_PROTECTED, ", protected"},
        {FORTRAN_ATTR_CONTIGUOUS, ", contiguous"},
    };
    for (size_t i = 0; i < sizeof attributes / sizeof *attributes; i++) {
        if (s->attrs & attributes[i].bit) str_append_cstr(&out, attributes[i].text);
    }
    str_append_cstr(&out, " :: ");
    str_append(&out, s->spelling);
    if (s->array) str_append_cstr(&out, "(...)");
    return out;
}

static size_t skip_blanks(StrView line, size_t i) {
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    return i;
}

static void entity_tail(StrView line, size_t start, StrView *dims, Str *init) {
    size_t i = skip_blanks(line, start);
    for (size_t group = 0; group < 2; group++) {
        char open = group == 0 ? '(' : '[';
        char close = group == 0 ? ')' : ']';
        if (i >= line.len || line.ptr[i] != open) continue;
        size_t begin = i;
        int depth = 0;
        for (; i < line.len; i++) {
            if (line.ptr[i] == open) depth++;
            else if (line.ptr[i] == close && --depth == 0) break;
        }
        if (i == line.len) return;
        if (group == 0) *dims = sv_sub(line, begin, i - begin + 1);
        i = skip_blanks(line, i + 1);
    }
    if (i >= line.len || line.len - i < 2 || line.ptr[i] != '=' || line.ptr[i + 1] == '=') return;
    bool arrow = line.ptr[i + 1] == '>';
    i += arrow ? 2 : 1;
    size_t first = i;
    int depth = 0;
    char quote = 0;
    for (; i < line.len; i++) {
        char c = line.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') quote = c;
        else if (c == '(' || c == '[') depth++;
        else if (c == ')' || c == ']') depth--;
        else if ((c == ',' && !depth) || c == '!' || c == '&') break;
    }
    Str value = str_from(fortran_lsp_doc_trim(sv_sub(line, first, i - first)));
    if (i < line.len && line.ptr[i] == '&') str_append_cstr(&value, " ...");
    if (value.len > 120) {
        str_truncate(&value, 117);
        str_append_cstr(&value, "...");
    }
    if (value.len) {
        str_append_cstr(init, arrow ? "=> " : "= ");
        str_append(init, str_view(&value));
    }
    str_free(&value);
}

Str fortran_render_declaration(const FortranRenderSymbol *s, StrView line, size_t end_column) {
    Str out = fortran_render_symbol(s);
    if (s->kind == FORTRAN_SYMBOL_FUNCTION || s->kind == FORTRAN_SYMBOL_SUBROUTINE || s->kind == FORTRAN_SYMBOL_USE) return out;
    StrView dims = SV_LIT("");
    Str init = STR_INIT;
    entity_tail(line, end_column, &dims, &init);
    if (dims.len && sv_ends_with(str_view(&out), SV_LIT("(...)"))) {
        str_truncate(&out, out.len - 5);
        str_append(&out, dims);
    } else if (dims.len && !s->array) {
        str_append(&out, dims);
    }
    if (init.len && s->kind != FORTRAN_SYMBOL_DUMMY) {
        str_push(&out, ' ');
        str_append(&out, str_view(&init));
    }
    str_free(&init);
    return out;
}

Str fortran_render_procedure(const FortranRenderSymbol *s) {
    Str out = STR_INIT;
    if (sv_eq_cstr(s->detail, "module procedure")) {
        str_append_cstr(&out, "module procedure ");
        str_append(&out, s->spelling);
        return out;
    }
    word_space(&out, s->prefix);
    if (s->kind == FORTRAN_SYMBOL_FUNCTION) word_space(&out, s->type);
    const char *kind = s->kind == FORTRAN_SYMBOL_SUBROUTINE ? "subroutine " :
                       s->kind == FORTRAN_SYMBOL_ENTRY ? "entry " : "function ";
    str_append_cstr(&out, kind);
    str_append(&out, s->spelling);
    arguments(&out, s);
    if (s->result.len) {
        str_append_cstr(&out, " result(");
        str_append(&out, s->result);
        str_push(&out, ')');
    }
    return out;
}

Str fortran_render_binding(const FortranRenderSymbol *s) {
    Str out = STR_INIT;
    if (sv_eq_cstr(s->detail, "generic binding")) {
        str_append_cstr(&out, "generic :: ");
        str_append(&out, s->spelling);
        str_append_cstr(&out, " => ");
        for (size_t i = 0; i < s->specific_count; i++) {
            if (i) str_append_cstr(&out, ", ");
            str_append(&out, s->specific(s->ctx, i));
        }
        return out;
    }
    str_append(&out, sv_starts_with(s->type, SV_LIT("procedure(")) ? s->type : SV_LIT("procedure"));
    if (sv_eq_cstr(s->pass, "-")) str_append_cstr(&out, ", nopass");
    else if (s->pass.len) {
        str_append_cstr(&out, ", pass(");
        str_append(&out, s->pass);
        str_push(&out, ')');
    }
    bool deferred = sv_eq_cstr(s->detail, "deferred");
    if (deferred) str_append_cstr(&out, ", deferred");
    str_append_cstr(&out, " :: ");
    str_append(&out, s->spelling);
    if (!deferred && s->target.len && !sv_eq(s->target, s->name)) {
        str_append_cstr(&out, " => ");
        str_append(&out, s->target);
    }
    return out;
}

Str fortran_render_intrinsic_hover(StrView word) {
    Str out = STR_INIT;
    if (!word.len) return out;
    Str name = str_from(word);
    str_ascii_lower(&name);
    const FortranVocabEntry *entry = FortranVocabFind(str_cstr(&name), name.len);
    str_free(&name);
    if (!entry) return out;
    if (*entry->signature) {
        str_append_cstr(&out, "```fortran\n");
        str_append_cstr(&out, entry->signature);
        str_append_cstr(&out, "\n```\n");
    }
    str_append_cstr(&out, entry->summary);
    if (*entry->klass || *entry->module || *entry->standard) {
        str_append_cstr(&out, "\n\n*");
        str_append_cstr(&out, entry->klass);
        if (*entry->module) {
            if (*entry->klass) str_append_cstr(&out, ", ");
            str_append_cstr(&out, "module ");
            str_append_cstr(&out, entry->module);
        }
        if (*entry->standard) {
            if (*entry->klass || *entry->module) str_append_cstr(&out, " -- ");
            str_append_cstr(&out, entry->standard);
        }
        str_push(&out, '*');
    }
    if (!out.ptr) str_reserve(&out, 1);
    return out;
}

static Str named_text(const char *prefix, StrView name) {
    Str text = str_from_cstr(prefix);
    str_append(&text, name);
    return text;
}

static bool is_proc(FortranSymbolKind kind) {
    return kind == FORTRAN_SYMBOL_FUNCTION || kind == FORTRAN_SYMBOL_SUBROUTINE || kind == FORTRAN_SYMBOL_ENTRY;
}

static Str target_declaration(FortranRenderTarget target) {
    return fortran_render_declaration(&target.symbol, target.line, target.end_column);
}

static FortranLookupTarget dummy_target(const FortranRenderOps *ops, FortranLookupTarget target,
                                        int unit, StrView name) {
    if (unit < 0) return (FortranLookupTarget){NULL, -1};
    Str lower = str_from(name);
    str_ascii_lower(&lower);
    int id = ops->members->lookup->name(target.doc, unit, str_view(&lower));
    str_free(&lower);
    return (FortranLookupTarget){id >= 0 ? target.doc : NULL, id};
}

static void append_owned(Str *text, const char *prefix, Str value) {
    str_append_cstr(text, prefix);
    str_append(text, str_view(&value));
    str_free(&value);
}

static Str procedure_declaration(const FortranRenderOps *ops, FortranLookupTarget target, FortranRenderTarget record) {
    const FortranRenderSymbol *symbol = &record.symbol;
    Str text = fortran_render_procedure(symbol);
    if (record.unit < 0) return text;
    size_t shown = 0;
    for (size_t i = 0; i < symbol->dummy_count; i++) {
        FortranLookupTarget dummy = dummy_target(ops, target, record.unit, symbol->dummy(symbol->ctx, i));
        if (!dummy.doc) continue;
        FortranRenderTarget decl = ops->target(dummy);
        if (!decl.declared) continue;
        if (++shown > 40) {
            str_append_cstr(&text, "\n    ! ...");
            break;
        }
        append_owned(&text, "\n    ", target_declaration(decl));
    }
    if (symbol->kind == FORTRAN_SYMBOL_FUNCTION && !symbol->type.len) {
        StrView name = symbol->result.len ? symbol->result : symbol->name;
        FortranLookupTarget result = dummy_target(ops, target, record.unit, name);
        if (result.doc) {
            FortranRenderTarget decl = ops->target(result);
            if (decl.declared) append_owned(&text, "\n    ", target_declaration(decl));
        }
    }
    return text;
}

static Str type_heading(const FortranRenderSymbol *symbol, StrView extends, bool detail) {
    Str text = str_from_cstr("type");
    if (detail && sv_eq_cstr(symbol->detail, "abstract")) str_append_cstr(&text, ", abstract");
    if (extends.len) {
        str_append_cstr(&text, ", extends(");
        str_append(&text, extends);
        str_push(&text, ')');
    }
    str_append_cstr(&text, " :: ");
    str_append(&text, symbol->spelling);
    return text;
}

static Str type_declaration(const FortranRenderOps *ops, FortranLookupTarget target, const FortranRenderSymbol *symbol,
                            StrView extends) {
    Str text = type_heading(symbol, extends, true);
    FortranResolveComponents members = ops->members->components(target.doc, target.symbol);
    size_t shown = 0, bindings = 0;
    for (size_t i = 0; i < members.count; i++) {
        FortranRenderTarget member = ops->target((FortranLookupTarget){target.doc, members.items[i]});
        if (member.symbol.kind == FORTRAN_SYMBOL_BINDING) {
            bindings++;
        } else if (shown < 40) {
            shown++;
            append_owned(&text, "\n    ", target_declaration(member));
        }
    }
    if (bindings) {
        str_append_cstr(&text, "\ncontains");
        for (size_t i = 0; i < members.count && shown < 40; i++) {
            FortranRenderTarget member = ops->target((FortranLookupTarget){target.doc, members.items[i]});
            if (member.symbol.kind != FORTRAN_SYMBOL_BINDING) continue;
            shown++;
            append_owned(&text, "\n    ", fortran_render_binding(&member.symbol));
        }
    }
    if (members.count > shown) str_appendf(&text, "\n    ! ... %zu more", members.count - shown);
    str_append_cstr(&text, "\nend type ");
    str_append(&text, symbol->spelling);
    return text;
}

static FortranLookupTarget named_procedure(const FortranRenderOps *ops, FortranLookupTarget target, StrView name) {
    return fortran_lookup_in(ops->members->lookup, target.doc, fortran_member_scope(ops->members, target), name, 0);
}

static Str interface_declaration(const FortranRenderOps *ops, FortranLookupTarget target,
                                 const FortranRenderSymbol *symbol, bool one_line) {
    Str text = named_text("interface ", symbol->spelling);
    size_t count = symbol->specific_count;
    if (one_line) {
        str_appendf(&text, " (%zu specific%s)", count, count == 1 ? "" : "s");
        return text;
    }
    for (size_t i = 0; i < count && i < 50; i++) {
        StrView name = symbol->specific(symbol->ctx, i);
        FortranLookupTarget proc = named_procedure(ops, target, name);
        if (proc.doc && is_proc(ops->members->symbol(proc.doc, proc.symbol).kind)) {
            FortranRenderTarget record = ops->target(proc);
            append_owned(&text, "\n    ", fortran_render_procedure(&record.symbol));
        } else {
            str_append_cstr(&text, "\n    module procedure ");
            str_append(&text, name);
        }
    }
    if (count > 50) str_appendf(&text, "\n    ! ... %zu more", count - 50);
    str_append_cstr(&text, "\nend interface ");
    str_append(&text, symbol->spelling);
    return text;
}

Str fortran_render_target(const FortranRenderOps *ops, FortranLookupTarget target, bool one_line) {
    FortranRenderTarget record = ops->target(target);
    const FortranRenderSymbol *symbol = &record.symbol;
    if (is_proc(symbol->kind)) {
        if (record.unit >= 0 || symbol->dummy_count || (!one_line && symbol->kind == FORTRAN_SYMBOL_ENTRY))
            return one_line ? fortran_render_procedure(symbol) : procedure_declaration(ops, target, record);
        return target_declaration(record);
    }
    switch (symbol->kind) {
    case FORTRAN_SYMBOL_INTERFACE:
        return interface_declaration(ops, target, symbol, one_line);
    case FORTRAN_SYMBOL_TYPE:
        return one_line ? type_heading(symbol, record.extends, false) : type_declaration(ops, target, symbol, record.extends);
    case FORTRAN_SYMBOL_BINDING: {
        Str text = fortran_render_binding(symbol);
        if (!one_line && !sv_eq_cstr(symbol->detail, "generic binding")) {
            FortranLookupTarget proc = named_procedure(ops, target, symbol->target);
            if (proc.doc && is_proc(ops->members->symbol(proc.doc, proc.symbol).kind))
                append_owned(&text, "\n\n", procedure_declaration(ops, proc, ops->target(proc)));
        }
        return text;
    }
    case FORTRAN_SYMBOL_MODULE: return named_text("module ", symbol->spelling);
    case FORTRAN_SYMBOL_PROGRAM:
        if (!one_line) return named_text("program ", symbol->spelling);
        break;
    default: break;
    }
    return target_declaration(record);
}

int fortran_render_completion_kind(FortranSymbolKind kind) {
    if (is_proc(kind) || kind == FORTRAN_SYMBOL_INTERFACE) return 3;
    switch (kind) {
    case FORTRAN_SYMBOL_MODULE: return 9;
    case FORTRAN_SYMBOL_TYPE: return 22;
    case FORTRAN_SYMBOL_PARAMETER: return 21;
    case FORTRAN_SYMBOL_BINDING: return 2;
    case FORTRAN_SYMBOL_COMPONENT: return 5;
    default: return 6;
    }
}
