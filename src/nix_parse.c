// Semantic actions for the generated Nix language-server grammar.
#include "nix_parse.h"

#include "base/array.h"
#include "base/map.h"
#include "nix_parse_driver.h"
#include "nix_parse_semantic.h"

typedef NixAstNode Node;
typedef NixAstAttrName AttrName;
typedef NixAstBinding Binding;
typedef NixAstFormal Formal;
typedef NixParseLoc Loc;

typedef struct StrPart {
    Node *e; // interpolation, otherwise a literal
    StrView text;
    bool has_indent;
} StrPart;

typedef struct Parts {
    StrPart *items;
    size_t len, cap;
} Parts;

typedef struct Value {
    Node *e;
    NixAstAttrNames names;
    Parts parts;
    NixAstFormals formals;
    bool ellipsis;
    StrView text;
    bool has_indent;
    int tok_start, tok_end;
    bool missing;
} Value;

typedef struct Parser {
    NixParseResult *out;
    NixParseSemantics semantics;
    ARRAY(Value) values;
    StrMap ranks;
} Parser;

static Node *node(Parser *p, NixAstKind kind, int start, int end) {
    return nix_ast_new(&p->out->ast, kind, start, end);
}

static StrView keep(Parser *p, StrView text) { return nix_ast_text(&p->out->ast, text); }

static NixAstNodes children(Parser *p, Node *const *items, size_t count) {
    NixAstNodes list = {.len = count};
    list.items = nix_ast_grow(&p->out->ast, items, count, &list.cap, count, sizeof(*items));
    return list;
}

#define CHILDREN(p, ...) children((p), (Node *[]){__VA_ARGS__}, sizeof((Node *[]){__VA_ARGS__}) / sizeof(Node *))

static void diagnostic(Parser *p, NixParseDiagnostics *list, int pos, int start, int end, const char *code,
                       StrView message, bool syntax) {
    const NixParseDiagnostic entry = {
        .start = start,
        .end = end < start ? start : end,
        .nix_offset = pos,
        .code = sv_from_cstr(code),
        .message = keep(p, message),
        .syntax = syntax,
    };
    NIX_AST_APPEND(&p->out->ast, *list, entry);
}

static void error(Parser *p, int pos, int start, int end, const char *code, StrView message) {
    diagnostic(p, &p->out->errors, pos, start, end, code, message, false);
}

static void semantic_error(void *context, int pos, int start, int end, const char *code, StrView message) {
    error(context, pos, start, end, code, message);
}

static int symbol_rank(void *context, StrView name) {
    const Parser *p = context;
    const int *rank = strmap_get(&p->ranks, name);
    return rank ? *rank : 2000000000;
}

static void warn_if_cursed_or(Parser *p, const Node *e) {
    if (!e || e->kind != NIX_AST_CALL || e->cursed_or_end < 0) return;
    Str message = STR_INIT;
    str_append(&message,
               SV_LIT("This expression uses `or` as an identifier in a way that will change in a future Nix "
                      "release. Wrap this entire expression in parentheses to preserve its current meaning: ("));
    str_append(&message, sv_sub(p->semantics.source, (size_t)e->start, (size_t)(e->cursed_or_end - e->start)));
    str_push(&message, ')');
    diagnostic(p, &p->out->warnings, e->start, e->start, e->cursed_or_end, "cursed-or", str_view(&message), false);
    str_free(&message);
}

static Node *string_node(Parser *p, Parts parts, int start, int end) {
    Node *n = node(p, NIX_AST_STRING, start, end);
    for (size_t i = 0; i < parts.len; ++i) {
        if (parts.items[i].e) NIX_AST_APPEND(&p->out->ast, n->kids, parts.items[i].e);
    }
    n->str_static = n->kids.len == 0;
    if (n->str_static) {
        Str value = STR_INIT;
        for (size_t i = 0; i < parts.len; ++i) str_append(&value, parts.items[i].text);
        n->str_value = keep(p, str_view(&value));
        str_free(&value);
    }
    return n;
}

// The indentation pass preserves the Nix parser's distinction between
// one literal piece and several pieces, even when none are interpolated.
static Node *indented_string(Parser *p, Parts parts, int start, int end) {
    Node *n = node(p, NIX_AST_IND_STRING, start, end);
    for (size_t i = 0; i < parts.len; ++i) {
        if (parts.items[i].e) NIX_AST_APPEND(&p->out->ast, n->kids, parts.items[i].e);
    }
    if (n->kids.len) return n;

    bool at_start = true;
    size_t min_indent = 1000000, current = 0;
    for (size_t i = 0; i < parts.len; ++i) {
        const StrPart part = parts.items[i];
        if (!part.has_indent) {
            if (at_start) {
                at_start = false;
                if (current < min_indent) min_indent = current;
            }
            continue;
        }
        for (size_t j = 0; j < part.text.len; ++j) {
            const char c = part.text.ptr[j];
            if (at_start) {
                if (c == ' ')
                    ++current;
                else if (c == '\n')
                    current = 0;
                else {
                    at_start = false;
                    if (current < min_indent) min_indent = current;
                }
            } else if (c == '\n') {
                at_start = true;
                current = 0;
            }
        }
    }

    at_start = true;
    size_t dropped = 0, nonempty = 0;
    Str line = STR_INIT, only = STR_INIT;
    for (size_t i = 0; i < parts.len; ++i) {
        str_clear(&line);
        const StrView text = parts.items[i].text;
        for (size_t j = 0; j < text.len; ++j) {
            const char c = text.ptr[j];
            if (at_start && c == ' ') {
                if (dropped++ >= min_indent) str_push(&line, c);
                continue;
            }
            if (at_start) dropped = 0;
            at_start = c == '\n';
            str_push(&line, c);
        }
        if (i + 1 == parts.len) {
            size_t tail = line.len;
            while (tail > 0 && line.ptr[tail - 1] == ' ') --tail;
            if (tail > 0 && line.ptr[tail - 1] == '\n') str_truncate(&line, tail);
        }
        if (line.len) {
            ++nonempty;
            if (nonempty == 1) str_set(&only, str_view(&line));
        }
    }
    n->str_static = nonempty <= 1;
    if (n->str_static) n->str_value = keep(p, str_view(&only));
    str_free(&line);
    str_free(&only);
    return n;
}

static AttrName string_attr(Node *e, Loc loc) {
    AttrName name = {.start = loc.begin, .end = loc.end};
    if (e && e->kind == NIX_AST_URI)
        name.name = e->text;
    else if (e && (e->kind == NIX_AST_STRING || e->kind == NIX_AST_IND_STRING) && e->str_static)
        name.name = e->str_value;
    else {
        name.dynamic = true;
        name.expr = e;
    }
    return name;
}

static Node *binary(Parser *p, const char *text, Node *left, Node *right, Loc loc) {
    Node *n = node(p, NIX_AST_BIN_OP, loc.begin, loc.end);
    n->text = sv_from_cstr(text);
    n->kids = CHILDREN(p, left, right);
    return n;
}

static Value reduce(Parser *p, int rule, const Value *v, const Loc *l, Loc here) {
    Value r = {0};
    const int cur = here.begin;
    switch (rule) {
    case R_Start:
        p->out->root = v[0].e;
        r.e = v[0].e;
        break;
    case R_Expr:
    case R_FunctionIf:
    case R_IfPipeFrom:
    case R_IfPipeInto:
    case R_IfOp:
    case R_OpApp:
    case R_Binds:
        r = v[0];
        break;
    case R_LambdaId: {
        Node *n = node(p, NIX_AST_LAMBDA, here.begin, here.end);
        n->arg = keep(p, v[0].text);
        n->arg_start = v[0].tok_start;
        n->arg_end = v[0].tok_end;
        n->body = v[2].e;
        r.e = n;
        break;
    }
    case R_LambdaFormals:
    case R_LambdaFormalsAt:
    case R_LambdaAtFormals: {
        Node *n = node(p, NIX_AST_LAMBDA, here.begin, here.end);
        const Value *fs = rule == R_LambdaAtFormals ? &v[2] : &v[0];
        const Loc *fl = rule == R_LambdaAtFormals ? &l[2] : &l[0];
        n->has_formals = true;
        n->formals = fs->formals;
        n->ellipsis = fs->ellipsis;
        n->formals_start = fl->begin;
        n->formals_end = fl->end;
        if (rule != R_LambdaFormals) {
            const Value *id = rule == R_LambdaAtFormals ? &v[0] : &v[2];
            n->arg = keep(p, id->text);
            n->arg_start = id->tok_start;
            n->arg_end = id->tok_end;
        }
        n->body = rule == R_LambdaFormals ? v[2].e : v[4].e;
        nix_parse_validate_formals(&p->semantics, n, cur);
        r.e = n;
        break;
    }
    case R_Assert:
    case R_With: {
        Node *n = node(p, rule == R_Assert ? NIX_AST_ASSERT : NIX_AST_WITH, here.begin, here.end);
        n->kids = CHILDREN(p, v[1].e);
        n->body = v[3].e;
        r.e = n;
        break;
    }
    case R_Let: {
        Node *b = v[1].e;
        if (b->dynamic_attrs.len != 0)
            error(p, cur, l[0].begin, l[0].end, "dynamic-let", SV_LIT("dynamic attributes not allowed in let"));
        Node *n = node(p, NIX_AST_LET, here.begin, here.end);
        n->recursive = true;
        n->attrs = b->attrs;
        n->dynamic_attrs = b->dynamic_attrs;
        n->inherit_from = b->inherit_from;
        n->bindings = b->bindings;
        b->attrs = (NixAstAttrDefs){0};
        b->dynamic_attrs = (NixAstDynamicAttrs){0};
        b->inherit_from = (NixAstNodes){0};
        b->bindings = (NixAstBindings){0};
        n->open = l[0].begin;
        n->close = l[2].begin;
        n->body = v[3].e;
        r.e = n;
        break;
    }
    case R_If: {
        Node *n = node(p, NIX_AST_IF, here.begin, here.end);
        n->kids = CHILDREN(p, v[1].e, v[3].e, v[5].e);
        r.e = n;
        break;
    }
    case R_PipeFromChain:
    case R_PipeFrom:
    case R_PipeIntoChain:
    case R_PipeInto: {
        Node *n = node(p, NIX_AST_PIPE, here.begin, here.end);
        n->text = sv_from_cstr((rule == R_PipeFromChain || rule == R_PipeFrom) ? "<|" : "|>");
        n->kids = CHILDREN(p, v[0].e, v[2].e);
        r.e = n;
        break;
    }
    case R_Not:
    case R_Negate: {
        Node *n = node(p, rule == R_Not ? NIX_AST_NOT : NIX_AST_NEGATE, here.begin, here.end);
        n->kids = CHILDREN(p, v[1].e);
        r.e = n;
        break;
    }
    case R_OpEq:
        r.e = binary(p, "==", v[0].e, v[2].e, here);
        break;
    case R_OpNeq:
        r.e = binary(p, "!=", v[0].e, v[2].e, here);
        break;
    case R_OpLt:
        r.e = binary(p, "<", v[0].e, v[2].e, here);
        break;
    case R_OpLeq:
        r.e = binary(p, "<=", v[0].e, v[2].e, here);
        break;
    case R_OpGt:
        r.e = binary(p, ">", v[0].e, v[2].e, here);
        break;
    case R_OpGeq:
        r.e = binary(p, ">=", v[0].e, v[2].e, here);
        break;
    case R_OpAnd:
        r.e = binary(p, "&&", v[0].e, v[2].e, here);
        break;
    case R_OpOr:
        r.e = binary(p, "||", v[0].e, v[2].e, here);
        break;
    case R_OpImpl:
        r.e = binary(p, "->", v[0].e, v[2].e, here);
        break;
    case R_OpUpdate:
        r.e = binary(p, "//", v[0].e, v[2].e, here);
        break;
    case R_OpAdd:
        r.e = binary(p, "+", v[0].e, v[2].e, here);
        break;
    case R_OpSub:
        r.e = binary(p, "-", v[0].e, v[2].e, here);
        break;
    case R_OpMul:
        r.e = binary(p, "*", v[0].e, v[2].e, here);
        break;
    case R_OpDiv:
        r.e = binary(p, "/", v[0].e, v[2].e, here);
        break;
    case R_OpConcat:
        r.e = binary(p, "++", v[0].e, v[2].e, here);
        break;
    case R_OpHasAttr: {
        Node *n = node(p, NIX_AST_HAS_ATTR, here.begin, here.end);
        n->e = v[0].e;
        n->path = v[2].names;
        r.e = n;
        break;
    }
    case R_App: {
        // makeCall: an application chain is one call with several arguments.
        Node *f = v[0].e;
        if (f->kind == NIX_AST_CALL) {
            NIX_AST_APPEND(&p->out->ast, f->kids, v[1].e);
            f->end = here.end;
            r.e = f;
        } else {
            Node *n = node(p, NIX_AST_CALL, here.begin, here.end);
            n->kids = CHILDREN(p, f, v[1].e);
            r.e = n;
        }
        warn_if_cursed_or(p, v[1].e);
        break;
    }
    case R_AppSelect:
        r = v[0];
        if (r.e && r.e->kind == NIX_AST_CALL) r.e->cursed_or_end = -1;
        break;
    case R_Select:
    case R_SelectOr: {
        Node *n = node(p, NIX_AST_SELECT, here.begin, here.end);
        n->e = v[0].e;
        n->path = v[2].names;
        if (rule == R_SelectOr) {
            n->def = v[4].e;
            warn_if_cursed_or(p, v[4].e);
        }
        r.e = n;
        break;
    }
    case R_CursedOr: {
        Node *orv = node(p, NIX_AST_VAR, l[1].begin, l[1].end);
        orv->name = sv_from_cstr("or");
        orv->text = sv_from_cstr("cursed"); // its Nix position is the call's start
        orv->nix_pos = here.begin;
        Node *n = node(p, NIX_AST_CALL, here.begin, here.end);
        n->kids = CHILDREN(p, v[0].e, orv);
        n->cursed_or_end = here.end;
        r.e = n;
        break;
    }
    case R_SelectSimple:
        r = v[0];
        break;
    case R_Var: {
        if (sv_eq_cstr(v[0].text, "__curPos") && !v[0].missing) {
            r.e = node(p, NIX_AST_CUR_POS, here.begin, here.end);
        } else {
            Node *n = node(p, NIX_AST_VAR, here.begin, here.end);
            n->name = keep(p, v[0].text);
            n->missing = v[0].missing;
            r.e = n;
        }
        break;
    }
    case R_Int:
    case R_Float: {
        Node *n = node(p, rule == R_Int ? NIX_AST_INT : NIX_AST_FLOAT, here.begin, here.end);
        n->text = keep(p, v[0].text);
        r.e = n;
        break;
    }
    case R_String:
        r.e = v[1].e;
        r.e->start = here.begin;
        r.e->end = here.end;
        break;
    case R_IndString:
        r.e = indented_string(p, v[1].parts, here.begin, here.end);
        break;
    case R_Path:
    case R_PathInterp: {
        Node *n = node(p, NIX_AST_PATH, here.begin, here.end);
        n->text = keep(p, v[0].text);
        if (rule == R_PathInterp) {
            for (size_t i = 0; i < v[1].parts.len; ++i) {
                Node *child = v[1].parts.items[i].e;
                if (child) NIX_AST_APPEND(&p->out->ast, n->kids, child);
            }
        }
        r.e = n;
        break;
    }
    case R_SPath: {
        Node *n = node(p, NIX_AST_S_PATH, here.begin, here.end);
        n->text = keep(p, v[0].text.len >= 2 ? sv_sub(v[0].text, 1, v[0].text.len - 2) : v[0].text);
        r.e = n;
        break;
    }
    case R_Uri: {
        Node *n = node(p, NIX_AST_URI, here.begin, here.end);
        n->text = keep(p, v[0].text);
        r.e = n;
        break;
    }
    case R_Paren:
        r = v[1];
        break;
    case R_OldLet:
    case R_RecSet:
    case R_Set: {
        Node *n = v[rule == R_Set ? 1 : 2].e;
        n->start = here.begin;
        n->end = here.end;
        n->open = l[rule == R_Set ? 0 : 1].begin;
        n->close = l[rule == R_Set ? 2 : 3].begin;
        if (rule != R_Set) n->recursive = true;
        if (rule == R_OldLet) n->old_let = true;
        r.e = n;
        break;
    }
    case R_EmptySet: {
        Node *n = node(p, NIX_AST_ATTRS, here.begin, here.end);
        n->open = l[0].begin;
        n->close = l[1].begin;
        r.e = n;
        break;
    }
    case R_List:
        r.e = v[1].e;
        r.e->start = here.begin;
        r.e->end = here.end;
        break;
    case R_StrPartsStr: {
        StrPart part = {.text = v[0].text};
        r.e = string_node(p, (Parts){.items = &part, .len = 1}, here.begin, here.end);
        break;
    }
    case R_StrPartsInterp:
        r.e = string_node(p, v[0].parts, here.begin, here.end);
        break;
    case R_StrPartsEmpty:
        r.e = string_node(p, (Parts){0}, here.begin, here.end);
        break;
    case R_InterpStr: {
        r = v[0];
        StrPart part = {0};
        part.text = v[1].text;
        NIX_AST_APPEND(&p->out->ast, r.parts, part);
        break;
    }
    case R_InterpExpr: {
        r = v[0];
        StrPart part = {0};
        part.e = v[2].e;
        NIX_AST_APPEND(&p->out->ast, r.parts, part);
        break;
    }
    case R_InterpFirstExpr: {
        StrPart part = {0};
        part.e = v[1].e;
        NIX_AST_APPEND(&p->out->ast, r.parts, part);
        break;
    }
    case R_InterpStrExpr: {
        NIX_AST_APPEND(&p->out->ast, r.parts, ((StrPart){.text = v[0].text}));
        NIX_AST_APPEND(&p->out->ast, r.parts, ((StrPart){.e = v[2].e}));
        break;
    }
    case R_PathStart:
    case R_HPathStart:
        r.text = v[0].text;
        break;
    case R_IndPartsStr: {
        r = v[0];
        StrPart part = {0};
        part.text = v[1].text;
        part.has_indent = v[1].has_indent;
        NIX_AST_APPEND(&p->out->ast, r.parts, part);
        break;
    }
    case R_IndPartsExpr: {
        r = v[0];
        StrPart part = {0};
        part.e = v[2].e;
        NIX_AST_APPEND(&p->out->ast, r.parts, part);
        break;
    }
    case R_IndPartsEmpty:
        break;
    case R_BindsEmpty:
        r.e = node(p, NIX_AST_ATTRS, here.begin, here.end);
        break;
    case R_BindAssign:
    case R_BindFirst: {
        const int k = rule == R_BindAssign ? 1 : 0;
        Node *attrs = rule == R_BindAssign ? v[0].e : node(p, NIX_AST_ATTRS, here.begin, here.end);
        Binding b = {0};
        b.kind = NIX_AST_BINDING_ASSIGN;
        b.path = v[k].names;
        b.value = v[k + 2].e;
        b.start = l[k].begin;
        b.end = l[k + 3].end;
        nix_parse_record_binding(&p->semantics, attrs, b);
        r.e = attrs;
        break;
    }
    case R_BindInherit: {
        Node *attrs = v[0].e;
        Binding b = {0};
        b.kind = NIX_AST_BINDING_INHERIT;
        b.path = v[2].names;
        b.start = l[1].begin;
        b.end = l[3].end;
        nix_parse_record_binding(&p->semantics, attrs, b);
        r.e = attrs;
        break;
    }
    case R_BindInheritFrom: {
        Node *attrs = v[0].e;
        Binding b = {0};
        b.kind = NIX_AST_BINDING_INHERIT_FROM;
        b.path = v[5].names;
        b.from = v[3].e;
        b.start = l[1].begin;
        b.end = l[6].end;
        nix_parse_record_binding(&p->semantics, attrs, b);
        r.e = attrs;
        break;
    }
    case R_AttrsAttr: {
        r = v[0];
        AttrName a = {0};
        a.name = keep(p, v[1].text);
        a.start = l[1].begin;
        a.end = l[1].end;
        a.missing = v[1].missing;
        NIX_AST_APPEND(&p->out->ast, r.names, a);
        break;
    }
    case R_AttrsString: {
        r = v[0];
        AttrName a = string_attr(v[1].e, l[1]);
        if (a.dynamic) {
            error(p, l[1].begin, l[1].begin, l[1].end, "dynamic-inherit",
                  SV_LIT("dynamic attributes not allowed in inherit"));
        } else {
            NIX_AST_APPEND(&p->out->ast, r.names, a);
        }
        break;
    }
    case R_AttrsEmpty:
    case R_ListEmpty:
        if (rule == R_ListEmpty) r.e = node(p, NIX_AST_LIST, here.begin, here.end);
        break;
    case R_PathAttr:
    case R_PathString: {
        r = v[0];
        if (rule == R_PathAttr) {
            AttrName a = {0};
            a.name = keep(p, v[2].text);
            a.start = l[2].begin;
            a.end = l[2].end;
            a.missing = v[2].missing;
            NIX_AST_APPEND(&p->out->ast, r.names, a);
        } else {
            NIX_AST_APPEND(&p->out->ast, r.names, string_attr(v[2].e, l[2]));
        }
        break;
    }
    case R_PathFirstAttr: {
        AttrName a = {0};
        a.name = keep(p, v[0].text);
        a.start = l[0].begin;
        a.end = l[0].end;
        a.missing = v[0].missing;
        NIX_AST_APPEND(&p->out->ast, r.names, a);
        break;
    }
    case R_PathFirstString:
        NIX_AST_APPEND(&p->out->ast, r.names, string_attr(v[0].e, l[0]));
        break;
    case R_AttrId:
        r = v[0];
        break;
    case R_AttrOr:
        r = v[0];
        r.text = SV_LIT("or");
        break;
    case R_StringAttr:
        r.e = v[1].e;
        r.e->start = here.begin;
        r.e->end = here.end;
        break;
    case R_DynamicAttr:
        r.e = v[1].e;
        break;
    case R_ListElem:
        r = v[0];
        NIX_AST_APPEND(&p->out->ast, r.e->kids, v[1].e);
        warn_if_cursed_or(p, v[1].e);
        break;
    case R_FormalsEllipsis:
        r = v[1];
        r.ellipsis = true;
        break;
    case R_OnlyEllipsis:
        r.ellipsis = true;
        break;
    case R_FormalsComma:
    case R_FormalsPlain:
        r = v[1];
        r.ellipsis = false;
        break;
    case R_FormalsEmpty:
        break;
    case R_FormalsMore:
        r = v[0];
        NIX_AST_APPEND(&p->out->ast, r.formals, v[2].formals.items[0]);
        break;
    case R_FormalsOne:
        r = v[0];
        break;
    case R_Formal:
    case R_FormalDefault: {
        Formal f = {0};
        f.name = keep(p, v[0].text);
        f.start = v[0].tok_start;
        f.end = v[0].tok_end;
        if (rule == R_FormalDefault) f.def = v[2].e;
        NIX_AST_APPEND(&p->out->ast, r.formals, f);
        break;
    }
    default:
        break;
    }
    return r;
}

static void rank_symbols(Parser *p, NixParseLexed lexed) {
    static const char *const kPre[] = {"abort",
                                       "add",
                                       "all",
                                       "any",
                                       "attrNames",
                                       "attrValues",
                                       "baseNameOf",
                                       "bitAnd",
                                       "bitOr",
                                       "bitXor",
                                       "builtins",
                                       "catAttrs",
                                       "ceil",
                                       "compareVersions",
                                       "concatLists",
                                       "concatMap",
                                       "concatStringsSep",
                                       "currentSystem",
                                       "currentTime",
                                       "deepSeq",
                                       "derivation",
                                       "dirOf",
                                       "div",
                                       "elem",
                                       "elemAt",
                                       "false",
                                       "fetchGit",
                                       "fetchTarball",
                                       "fetchurl",
                                       "filter",
                                       "floor",
                                       "foldl'",
                                       "fromJSON",
                                       "fromTOML",
                                       "functionArgs",
                                       "genList",
                                       "getAttr",
                                       "getEnv",
                                       "groupBy",
                                       "hasAttr",
                                       "hashString",
                                       "head",
                                       "import",
                                       "isAttrs",
                                       "isBool",
                                       "isFloat",
                                       "isFunction",
                                       "isInt",
                                       "isList",
                                       "isNull",
                                       "isPath",
                                       "isString",
                                       "length",
                                       "lessThan",
                                       "listToAttrs",
                                       "map",
                                       "mapAttrs",
                                       "match",
                                       "mul",
                                       "null",
                                       "outPath",
                                       "path",
                                       "pathExists",
                                       "placeholder",
                                       "readFile",
                                       "removeAttrs",
                                       "replaceStrings",
                                       "seq",
                                       "sort",
                                       "split",
                                       "stringLength",
                                       "sub",
                                       "substring",
                                       "tail",
                                       "throw",
                                       "toFile",
                                       "toJSON",
                                       "toString",
                                       "trace",
                                       "true",
                                       "tryEval",
                                       "typeOf",
                                       "name",
                                       "value",
                                       "type",
                                       "body",
                                       "or",
                                       "args",
                                       "meta",
                                       "system",
                                       "version",
                                       "drvPath",
                                       "outputs",
                                       "out",
                                       "file",
                                       "line",
                                       "column"};
    strmap_init(&p->ranks, sizeof(int));
    for (size_t i = 0; i < sizeof(kPre) / sizeof(*kPre); ++i)
        *(int *)strmap_put(&p->ranks, sv_from_cstr(kPre[i]), NULL) = (int)i;
    for (size_t i = 0; i < lexed.token_count; ++i) {
        const NixLexToken *token = &lexed.tokens[i];
        if (token->tok != T_ID) continue;
        bool added;
        int *slot = strmap_put(&p->ranks, token->text, &added);
        if (added) *slot = 1000000 + token->begin;
    }
}

static void shift(void *context, const NixLexToken *token) {
    Parser *p = context;
    const Value value = {.text = token->text,
                         .has_indent = token->has_indent,
                         .tok_start = token->src_start,
                         .tok_end = token->src_end,
                         .missing = token->synthetic};
    array_push(&p->values, value);
}

static void reduce_action(void *context, int rule, const Loc *rhs, size_t count, Loc here, bool push_result) {
    Parser *p = context;
    const size_t base = p->values.len - count;
    const Value value = reduce(p, rule, p->values.items + base, rhs, here);
    p->values.len = base;
    if (push_result) array_push(&p->values, value);
}

static void lexer_error(void *context, const NixLexToken *token) {
    Parser *p = context;
    const bool slash = sv_eq_cstr(token->error_code, "trailing-slash");
    const int start = slash ? token->src_start - 1 : token->src_start;
    const int end = slash ? token->src_start : token->src_end > start ? token->src_end : start + 1;
    error(p, token->error_offset, start, end, token->error_code.ptr, token->error);
}

static void syntax_error(void *context, int state, const NixLexToken *token) {
    Parser *p = context;
    Str message = nix_parse_syntax_message(state, token->tok);
    const StrView view = str_view(&message);
    const bool eof = sv_starts_with(view, SV_LIT("syntax error, unexpected end of file"));
    const int minimum_end = token->src_start + (token->tok == T_END ? 0 : 1);
    p->out->has_syntax_error = true;
    p->out->syntax_error_offset = token->src_start;
    diagnostic(p, &p->out->errors, eof ? token->end : token->begin, token->src_start,
               token->src_end > minimum_end ? token->src_end : minimum_end, "syntax-error", view, true);
    str_free(&message);
}

static void give_up(Parser *p) {
    p->out->recovered = false;
    Node *n = node(p, NIX_AST_ERROR, 0, (int)p->semantics.source.len);
    for (size_t i = 0; i < p->values.len; ++i) {
        const Value *value = &p->values.items[i];
        if (value->e) NIX_AST_APPEND(&p->out->ast, n->kids, value->e);
        for (size_t j = 0; j < value->parts.len; ++j) {
            Node *part = value->parts.items[j].e;
            if (part) NIX_AST_APPEND(&p->out->ast, n->kids, part);
        }
        for (size_t j = 0; j < value->formals.len; ++j) {
            Node *def = value->formals.items[j].def;
            if (def) NIX_AST_APPEND(&p->out->ast, n->kids, def);
        }
        for (size_t j = 0; j < value->names.len; ++j) {
            Node *expr = value->names.items[j].expr;
            if (expr) NIX_AST_APPEND(&p->out->ast, n->kids, expr);
        }
    }
    p->out->root = n;
}

NixParseOptions nix_parse_default_options(void) { return (NixParseOptions){.origin = SV_LIT("«string»")}; }

NixParseResult *nix_parse(StrView source, NixParseOptions options) {
    NixParseResult *out = xcalloc(1, sizeof(*out));
    nix_ast_init(&out->ast);
    out->recovered = true;
    out->syntax_error_offset = -1;

    Arena scratch;
    arena_init(&scratch);
    const NixParseLexed lexed = nix_parse_lex(&scratch, source, options.pipe_operators);
    if (lexed.comment_count) {
        const size_t bytes = xmul(lexed.comment_count, sizeof(*lexed.comments));
        NixParseComment *comments = arena_alloc(&out->ast.arena, bytes);
        memcpy(comments, lexed.comments, bytes);
        out->comments = comments;
        out->comment_count = lexed.comment_count;
    }

    Parser parser = {.out = out};
    parser.semantics = (NixParseSemantics){&out->ast, source, options.origin, &parser, semantic_error, symbol_rank};
    rank_symbols(&parser, lexed);
    array_push(&parser.values, ((Value){0}));
    const NixParseActions actions = {&parser, shift, reduce_action, lexer_error, syntax_error};
    if (!nix_parse_drive(lexed, &actions) || !out->root) give_up(&parser);
    strmap_free(&parser.ranks);
    array_free(&parser.values);
    arena_free(&scratch);
    return out;
}

void nix_parse_result_free(NixParseResult *result) {
    if (!result) return;
    nix_ast_free(&result->ast);
    free(result);
}
