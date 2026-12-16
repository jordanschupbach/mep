// Crystal AST helpers and the dump projection for tools/crystal_ast_dump.cr.
#include "crystal_ast.h"

CrNode *cr_make(CrAst *ast, CrystalNodeKind kind) {
    CrNode *n = arena_calloc(&ast->arena, 1, sizeof(*n));
    ast->count++;
    n->kind = kind;
    n->splat_index = -1;
    n->block_arity = -1;
    n->name_size_ = -1;
    n->output = true;
    n->magic = CRYSTAL_TOK_EOF_;
    n->number_kind = CRYSTAL_NUM_I32;
    return n;
}
static CrystalAstLocationView read_location(const void *node) {
    const CrNode *n = node;
    return (CrystalAstLocationView){n->kind,
                                    {n->location.line, n->location.column},
                                    {n->end_location.line, n->end_location.column},
                                    n->exps.len != 0,
                                    n->exps.len ? n->exps.items[0] : NULL,
                                    n->exps.len ? array_last(&n->exps) : NULL,
                                    n->exps2.len ? array_last(&n->exps2) : NULL,
                                    n->value_node,
                                    n->right,
                                    n->exp,
                                    n->name_node};
}
CrLocation cr_loc(const CrNode *n) {
    CrystalAstLocation loc = crystal_ast_location(n, false, read_location);
    return (CrLocation){loc.line, loc.column};
}
CrLocation cr_end_loc(const CrNode *n) {
    CrystalAstLocation loc = crystal_ast_location(n, true, read_location);
    return (CrLocation){loc.line, loc.column};
}
static CrystalAstText text(StrView s) { return (CrystalAstText){s.ptr, s.len}; }
static CrystalAstText name_part(const void *node, size_t i) {
    const CrNode *n = node;
    return text(n->names.items[i]);
}
int cr_name_size(CrNode *n) {
    CrystalAstName name = {n->kind,
                           text(n->name),
                           n->var ? text(n->var->name) : (CrystalAstText){0},
                           n->var ? n->var->kind : CRYSTAL_NODE_Nop,
                           n->names.len,
                           n->global};
    return crystal_ast_name_size(name, &n->name_size_, name_part, n);
}
void cr_assign_doc(CrNode *n, bool has, StrView doc) {
    if (!crystal_ast_accepts_doc(n->kind))
        return;
    n->has_doc = has;
    n->doc = has ? doc : SV_LIT("");
}
void cr_set_visibility(CrNode *n, CrVisibility visibility) {
    while (n)
        switch (crystal_ast_visibility_action(n->kind)) {
        case CRYSTAL_VISIBILITY_IGNORE:
            return;
        case CRYSTAL_VISIBILITY_SET:
            n->visibility = visibility;
            return;
        case CRYSTAL_VISIBILITY_TARGET:
            n = n->target;
            break;
        }
}

typedef struct {
    Arena arena;
    CrStrings scalars;
    ARRAY(CrystalAstDumpChild) children;
} Fields;
static void emit(void *data, const char *p, size_t len) { str_append_n(data, p, len); }
static void scalar(Fields *f, const char *name, const char *value) {
    StrView s = cr_concat(&f->arena, sv_from_cstr(name), SV_LIT("="), sv_from_cstr(value));
    arena_push(&f->arena, &f->scalars, s);
}
static const char *quoted(Fields *f, StrView value, char quote) {
    Str s = STR_INIT;
    str_push(&s, quote);
    crystal_ast_dump_escape(text(value), quote, emit, &s);
    str_push(&s, quote);
    return cr_take(&f->arena, &s).ptr;
}
static const char *quoted_list(Fields *f, CrStrings values) {
    Str s = STR_INIT;
    str_push(&s, '[');
    for (size_t i = 0; i < values.len; i++) {
        if (i)
            str_append_cstr(&s, ", ");
        str_append_cstr(&s, quoted(f, values.items[i], '"'));
    }
    str_push(&s, ']');
    return cr_take(&f->arena, &s).ptr;
}
static const char *label(Fields *f, const char *fmt, ...) MEP_PRINTF(2, 3);
static const char *label(Fields *f, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    Str s = STR_INIT;
    str_vappendf(&s, fmt, args);
    va_end(args);
    return cr_take(&f->arena, &s).ptr;
}
static const char *visibility_name(CrVisibility v) {
    return v == CR_PRIVATE ? "Private" : v == CR_PROTECTED ? "Protected" : "Public";
}
static void add_child(Fields *f, CrystalAstDumpChildKind kind, const char *name, StrView key, const CrNode *first,
                      const CrNode *second) {
    CrystalAstDumpChild c = {kind, text(sv_from_cstr(name)), text(key), first, second};
    arena_push(&f->arena, &f->children, c);
}
static void child(Fields *f, const char *name, const CrNode *n) {
    if (n)
        add_child(f, CRYSTAL_DUMP_NODE, name, SV_LIT(""), n, NULL);
}
static void list(Fields *f, const char *name, CrNodes nodes) {
    for (size_t i = 0; i < nodes.len; i++)
        add_child(f, CRYSTAL_DUMP_NODE, label(f, "%s[%zu]", name, i), SV_LIT(""), nodes.items[i], NULL);
}
static void fields(const CrNode *n, Fields *f) {
    switch (n->kind) {
    case CRYSTAL_NODE_Nop:
    case CRYSTAL_NODE_NilLiteral:
    case CRYSTAL_NODE_ImplicitObj:
    case CRYSTAL_NODE_Self:
    case CRYSTAL_NODE_Underscore:
        break;
    case CRYSTAL_NODE_Expressions:
        list(f, "expressions", n->exps);
        scalar(f, "keyword", n->keyword == CR_EXP_NONE ? "None" : n->keyword == CR_EXP_PAREN ? "Paren" : "Begin");
        break;
    case CRYSTAL_NODE_BoolLiteral:
        scalar(f, "value", n->bool_value ? "true" : "false");
        break;
    case CRYSTAL_NODE_NumberLiteral:
        scalar(f, "value", quoted(f, n->value, '"'));
        scalar(f, "kind", crystal_number_kind_name(n->number_kind));
        break;
    case CRYSTAL_NODE_CharLiteral:
        scalar(f, "value", quoted(f, cr_encode(&f->arena, n->ch), '\''));
        break;
    case CRYSTAL_NODE_StringLiteral:
    case CRYSTAL_NODE_SymbolLiteral:
    case CRYSTAL_NODE_MacroLiteral:
        scalar(f, "value", quoted(f, n->value, '"'));
        break;
    case CRYSTAL_NODE_StringInterpolation:
        list(f, "expressions", n->exps);
        scalar(f, "heredoc_indent", label(f, "%d", n->heredoc_indent));
        break;
    case CRYSTAL_NODE_ArrayLiteral:
        list(f, "elements", n->exps);
        child(f, "of", n->of);
        child(f, "name", n->name_node);
        break;
    case CRYSTAL_NODE_HashLiteral: {
        for (size_t i = 0; i < n->entries.len; i++) {
            const char *slot = label(f, "entries[%zu]", i);
            const CrNode *k = n->entries.items[i].first;
            const CrNode *v = n->entries.items[i].second;
            add_child(f, CRYSTAL_DUMP_HASH_ENTRY, slot, SV_LIT(""), k, v);
        }
        if (n->has_of) {
            const CrNode *k = n->of_key;
            const CrNode *v = n->of_value;
            add_child(f, CRYSTAL_DUMP_HASH_ENTRY, "of", SV_LIT(""), k, v);
        }
        child(f, "name", n->name_node);
        break;
    }
    case CRYSTAL_NODE_NamedTupleLiteral:
        for (size_t i = 0; i < n->named_entries.len; i++) {
            const char *slot = label(f, "entries[%zu]", i);
            StrView key = n->named_entries.items[i].first;
            const CrNode *v = n->named_entries.items[i].second;
            add_child(f, CRYSTAL_DUMP_NAMED_ENTRY, slot, key, v, NULL);
        }
        break;
    case CRYSTAL_NODE_RangeLiteral:
        child(f, "from", n->left);
        child(f, "to", n->right);
        scalar(f, "exclusive", n->exclusive ? "true" : "false");
        break;
    case CRYSTAL_NODE_RegexLiteral:
        child(f, "value", n->value_node);
        scalar(f, "options", label(f, "%u", n->regex_options));
        break;
    case CRYSTAL_NODE_TupleLiteral:
        list(f, "elements", n->exps);
        break;
    case CRYSTAL_NODE_Var:
    case CRYSTAL_NODE_InstanceVar:
    case CRYSTAL_NODE_ClassVar:
    case CRYSTAL_NODE_Global:
        scalar(f, "name", quoted(f, n->name, '"'));
        break;
    case CRYSTAL_NODE_Block:
        list(f, "args", n->exps);
        child(f, "body", n->body);
        if (n->splat_index >= 0)
            scalar(f, "splat_index", label(f, "%d", n->splat_index));
        for (size_t i = 0; i < n->unpacks.len; i++) {
            CrUnpack kv = n->unpacks.items[i];
            const char *slot = label(f, "unpacks{%d}", kv.first);
            const CrNode *c = kv.second;
            add_child(f, CRYSTAL_DUMP_NODE, slot, SV_LIT(""), c, NULL);
        }
        break;
    case CRYSTAL_NODE_Call:
        child(f, "obj", n->obj);
        scalar(f, "name", quoted(f, n->name, '"'));
        list(f, "args", n->args);
        child(f, "block", n->block);
        child(f, "block_arg", n->block_arg);
        list(f, "named_args", n->named_args);
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        scalar(f, "global", n->global ? "true" : "false");
        scalar(f, "name_size", label(f, "%d", n->name_size_));
        scalar(f, "visibility", visibility_name(n->visibility));
        scalar(f, "args_in_brackets", n->args_in_brackets ? "true" : "false");
        scalar(f, "has_parentheses", n->has_parentheses ? "true" : "false");
        break;
    case CRYSTAL_NODE_NamedArgument:
        scalar(f, "name", quoted(f, n->name, '"'));
        child(f, "value", n->value_node);
        break;
    case CRYSTAL_NODE_If:
        child(f, "cond", n->cond);
        child(f, "then", n->then_);
        child(f, "else", n->else_);
        scalar(f, "ternary", n->ternary ? "true" : "false");
        if (n->else_location.line > 0)
            scalar(f, "else_location", label(f, "%d:%d", n->else_location.line, n->else_location.column));
        break;
    case CRYSTAL_NODE_Unless:
        child(f, "cond", n->cond);
        child(f, "then", n->then_);
        child(f, "else", n->else_);
        if (n->else_location.line > 0)
            scalar(f, "else_location", label(f, "%d:%d", n->else_location.line, n->else_location.column));
        break;
    case CRYSTAL_NODE_Assign:
        child(f, "target", n->target);
        child(f, "value", n->value_node);
        break;
    case CRYSTAL_NODE_OpAssign:
        child(f, "target", n->target);
        scalar(f, "op", quoted(f, n->value, '"'));
        child(f, "value", n->value_node);
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        break;
    case CRYSTAL_NODE_MultiAssign:
        list(f, "targets", n->exps);
        list(f, "values", n->exps2);
        break;
    case CRYSTAL_NODE_ReadInstanceVar:
        child(f, "obj", n->obj);
        scalar(f, "name", quoted(f, n->name, '"'));
        break;
    case CRYSTAL_NODE_And:
    case CRYSTAL_NODE_Or:
        child(f, "left", n->left);
        child(f, "right", n->right);
        break;
    case CRYSTAL_NODE_Arg:
        scalar(f, "name", quoted(f, n->name, '"'));
        scalar(f, "external_name", quoted(f, n->external_name, '"'));
        child(f, "default_value", n->default_value);
        child(f, "restriction", n->restriction);
        list(f, "parsed_annotations", n->annotations);
        break;
    case CRYSTAL_NODE_ProcNotation:
        list(f, "inputs", n->exps);
        child(f, "output", n->right);
        break;
    case CRYSTAL_NODE_Def:
        if (n->has_names)
            scalar(f, "free_vars", quoted_list(f, n->names));
        child(f, "receiver", n->receiver);
        scalar(f, "name", quoted(f, n->name, '"'));
        list(f, "args", n->args);
        child(f, "double_splat", n->double_splat);
        child(f, "body", n->body);
        child(f, "block_arg", n->block_arg);
        child(f, "return_type", n->return_type);
        if (n->block_arity >= 0)
            scalar(f, "block_arity", label(f, "%d", n->block_arity));
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        if (n->splat_index >= 0)
            scalar(f, "splat_index", label(f, "%d", n->splat_index));
        scalar(f, "abstract", n->is_abstract ? "true" : "false");
        scalar(f, "visibility", visibility_name(n->visibility));
        scalar(f, "calls_super", n->calls_super ? "true" : "false");
        scalar(f, "calls_initialize", n->calls_initialize ? "true" : "false");
        scalar(f, "calls_previous_def", n->calls_previous_def ? "true" : "false");
        scalar(f, "uses_block_arg", n->uses_block_arg ? "true" : "false");
        scalar(f, "assigns_special_var", n->assigns_special_var ? "true" : "false");
        break;
    case CRYSTAL_NODE_Macro:
        scalar(f, "name", quoted(f, n->name, '"'));
        list(f, "args", n->args);
        child(f, "body", n->body);
        child(f, "double_splat", n->double_splat);
        child(f, "block_arg", n->block_arg);
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        if (n->splat_index >= 0)
            scalar(f, "splat_index", label(f, "%d", n->splat_index));
        scalar(f, "visibility", visibility_name(n->visibility));
        break;
    case CRYSTAL_NODE_Not:
    case CRYSTAL_NODE_PointerOf:
    case CRYSTAL_NODE_SizeOf:
    case CRYSTAL_NODE_InstanceSizeOf:
    case CRYSTAL_NODE_AlignOf:
    case CRYSTAL_NODE_InstanceAlignOf:
    case CRYSTAL_NODE_Out:
    case CRYSTAL_NODE_MacroVerbatim:
    case CRYSTAL_NODE_Splat:
    case CRYSTAL_NODE_DoubleSplat:
    case CRYSTAL_NODE_Return:
    case CRYSTAL_NODE_Break:
    case CRYSTAL_NODE_Next:
        child(f, "exp", n->exp);
        break;
    case CRYSTAL_NODE_OffsetOf:
        child(f, "offsetof_type", n->left);
        child(f, "offset", n->right);
        break;
    case CRYSTAL_NODE_VisibilityModifier:
        scalar(f, "modifier", visibility_name(n->modifier));
        child(f, "exp", n->exp);
        break;
    case CRYSTAL_NODE_IsA:
        child(f, "obj", n->obj);
        child(f, "const", n->right);
        scalar(f, "nil_check", n->nil_check ? "true" : "false");
        break;
    case CRYSTAL_NODE_RespondsTo:
        child(f, "obj", n->obj);
        scalar(f, "name", quoted(f, n->name, '"'));
        break;
    case CRYSTAL_NODE_Require:
        scalar(f, "string", quoted(f, n->value, '"'));
        break;
    case CRYSTAL_NODE_When:
        list(f, "conds", n->exps);
        child(f, "body", n->body);
        scalar(f, "exhaustive", n->exhaustive ? "true" : "false");
        break;
    case CRYSTAL_NODE_Case:
        child(f, "cond", n->cond);
        list(f, "whens", n->exps);
        child(f, "else", n->else_);
        scalar(f, "exhaustive", n->exhaustive ? "true" : "false");
        break;
    case CRYSTAL_NODE_Select:
        list(f, "whens", n->exps);
        child(f, "else", n->else_);
        break;
    case CRYSTAL_NODE_Path:
        scalar(f, "names", quoted_list(f, n->names));
        scalar(f, "global", n->global ? "true" : "false");
        scalar(f, "visibility", visibility_name(n->visibility));
        break;
    case CRYSTAL_NODE_ClassDef:
        child(f, "name", n->name_node);
        child(f, "body", n->body);
        child(f, "superclass", n->superclass);
        if (n->has_names)
            scalar(f, "type_vars", quoted_list(f, n->names));
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        if (n->splat_index >= 0)
            scalar(f, "splat_index", label(f, "%d", n->splat_index));
        scalar(f, "abstract", n->is_abstract ? "true" : "false");
        scalar(f, "struct", n->is_struct ? "true" : "false");
        scalar(f, "visibility", visibility_name(n->visibility));
        break;
    case CRYSTAL_NODE_ModuleDef:
        child(f, "name", n->name_node);
        child(f, "body", n->body);
        if (n->has_names)
            scalar(f, "type_vars", quoted_list(f, n->names));
        if (n->splat_index >= 0)
            scalar(f, "splat_index", label(f, "%d", n->splat_index));
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        scalar(f, "visibility", visibility_name(n->visibility));
        break;
    case CRYSTAL_NODE_AnnotationDef:
        child(f, "name", n->name_node);
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        break;
    case CRYSTAL_NODE_While:
    case CRYSTAL_NODE_Until:
        child(f, "cond", n->cond);
        child(f, "body", n->body);
        break;
    case CRYSTAL_NODE_Generic:
        child(f, "name", n->name_node);
        list(f, "type_vars", n->exps);
        list(f, "named_args", n->named_args);
        scalar(f, "suffix",
               n->suffix == CR_SUFFIX_NONE       ? "None"
               : n->suffix == CR_SUFFIX_QUESTION ? "Question"
               : n->suffix == CR_SUFFIX_ASTERISK ? "Asterisk"
                                                 : "Bracket");
        break;
    case CRYSTAL_NODE_TypeDeclaration:
        child(f, "var", n->var);
        child(f, "declared_type", n->declared_type);
        child(f, "value", n->value_node);
        break;
    case CRYSTAL_NODE_UninitializedVar:
        child(f, "var", n->var);
        child(f, "declared_type", n->declared_type);
        break;
    case CRYSTAL_NODE_Rescue:
        child(f, "body", n->body);
        list(f, "types", n->exps);
        if (n->has_name)
            scalar(f, "name", quoted(f, n->name, '"'));
        break;
    case CRYSTAL_NODE_ExceptionHandler:
        child(f, "body", n->body);
        list(f, "rescues", n->exps);
        child(f, "else", n->else_);
        child(f, "ensure", n->ensure_);
        if (n->else_location.line > 0)
            scalar(f, "else_location", label(f, "%d:%d", n->else_location.line, n->else_location.column));
        if (n->ensure_location.line > 0)
            scalar(f, "ensure_location", label(f, "%d:%d", n->ensure_location.line, n->ensure_location.column));
        scalar(f, "implicit", n->implicit ? "true" : "false");
        scalar(f, "suffix", n->suffix_ ? "true" : "false");
        break;
    case CRYSTAL_NODE_ProcLiteral:
        child(f, "def", n->def_);
        break;
    case CRYSTAL_NODE_ProcPointer:
        child(f, "obj", n->obj);
        scalar(f, "name", quoted(f, n->name, '"'));
        list(f, "args", n->args);
        scalar(f, "global", n->global ? "true" : "false");
        break;
    case CRYSTAL_NODE_Union:
        list(f, "types", n->exps);
        break;
    case CRYSTAL_NODE_Yield:
        list(f, "exps", n->exps);
        child(f, "scope", n->scope);
        scalar(f, "has_parentheses", n->has_parentheses ? "true" : "false");
        break;
    case CRYSTAL_NODE_Include:
    case CRYSTAL_NODE_Extend:
    case CRYSTAL_NODE_Metaclass:
        child(f, "name", n->name_node);
        break;
    case CRYSTAL_NODE_LibDef:
        child(f, "name", n->name_node);
        child(f, "body", n->body);
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        scalar(f, "visibility", visibility_name(n->visibility));
        break;
    case CRYSTAL_NODE_FunDef:
        scalar(f, "name", quoted(f, n->name, '"'));
        list(f, "args", n->args);
        child(f, "return_type", n->return_type);
        child(f, "body", n->body);
        scalar(f, "real_name", quoted(f, n->value, '"'));
        scalar(f, "varargs", n->varargs ? "true" : "false");
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        break;
    case CRYSTAL_NODE_TypeDef:
        scalar(f, "name", quoted(f, n->name, '"'));
        child(f, "type_spec", n->restriction);
        if (n->name_location.line > 0)
            scalar(f, "name_location", label(f, "%d:%d", n->name_location.line, n->name_location.column));
        break;
    case CRYSTAL_NODE_CStructOrUnionDef:
        scalar(f, "name", quoted(f, n->name, '"'));
        child(f, "body", n->body);
        scalar(f, "union", n->is_union ? "true" : "false");
        break;
    case CRYSTAL_NODE_EnumDef:
        child(f, "name", n->name_node);
        list(f, "members", n->exps);
        child(f, "base_type", n->restriction);
        scalar(f, "visibility", visibility_name(n->visibility));
        break;
    case CRYSTAL_NODE_ExternalVar:
        scalar(f, "name", quoted(f, n->name, '"'));
        child(f, "type_spec", n->restriction);
        if (n->has_real_name)
            scalar(f, "real_name", quoted(f, n->value, '"'));
        break;
    case CRYSTAL_NODE_Alias:
        child(f, "name", n->name_node);
        child(f, "value", n->value_node);
        scalar(f, "visibility", visibility_name(n->visibility));
        break;
    case CRYSTAL_NODE_Cast:
    case CRYSTAL_NODE_NilableCast:
        child(f, "obj", n->obj);
        child(f, "to", n->right);
        break;
    case CRYSTAL_NODE_TypeOf:
        list(f, "expressions", n->exps);
        break;
    case CRYSTAL_NODE_Annotation:
        child(f, "path", n->name_node);
        list(f, "args", n->args);
        list(f, "named_args", n->named_args);
        break;
    case CRYSTAL_NODE_MacroExpression:
        child(f, "exp", n->exp);
        scalar(f, "output", n->output ? "true" : "false");
        break;
    case CRYSTAL_NODE_MacroIf:
        child(f, "cond", n->cond);
        child(f, "then", n->then_);
        child(f, "else", n->else_);
        scalar(f, "is_unless", n->is_unless ? "true" : "false");
        break;
    case CRYSTAL_NODE_MacroFor:
        list(f, "vars", n->exps);
        child(f, "exp", n->exp);
        child(f, "body", n->body);
        break;
    case CRYSTAL_NODE_MacroVar:
        scalar(f, "name", quoted(f, n->name, '"'));
        list(f, "exps", n->exps);
        break;
    case CRYSTAL_NODE_MagicConstant:
        scalar(f, "name", crystal_token_name(n->magic));
        break;
    case CRYSTAL_NODE_Asm:
        scalar(f, "text", quoted(f, n->value, '"'));
        list(f, "outputs", n->exps);
        list(f, "inputs", n->exps2);
        if (n->has_names)
            scalar(f, "clobbers", quoted_list(f, n->names));
        scalar(f, "volatile", n->volatile_ ? "true" : "false");
        scalar(f, "alignstack", n->alignstack ? "true" : "false");
        scalar(f, "intel", n->intel ? "true" : "false");
        scalar(f, "can_throw", n->can_throw ? "true" : "false");
        break;
    case CRYSTAL_NODE_AsmOperand:
        scalar(f, "constraint", quoted(f, n->value, '"'));
        child(f, "exp", n->exp);
        break;
    }
}
static CrystalAstDumpNode read_fields(const void *data) {
    const CrNode *n = data;
    Fields *f = xcalloc(1, sizeof(*f));
    arena_init(&f->arena);
    fields(n, f);
    return (CrystalAstDumpNode){n->kind, f, f->scalars.len, f->children.len};
}
static CrystalAstText read_scalar(const void *data, size_t i) {
    const Fields *f = data;
    return text(f->scalars.items[i]);
}
static CrystalAstDumpChild read_child(const void *data, size_t i) {
    const Fields *f = data;
    return f->children.items[i];
}
static void release_fields(const void *data) {
    Fields *f = (Fields *)data;
    arena_free(&f->arena);
    free(f);
}
Str cr_dump_ast(const CrNode *root) {
    static const CrystalAstDumpOps ops = {read_fields, read_scalar, read_child, release_fields, read_location, emit};
    Str out = STR_INIT;
    crystal_ast_dump(root, &ops, &out);
    return out;
}
