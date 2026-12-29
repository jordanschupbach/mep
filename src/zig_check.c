// mep-zig-lsp's semantic checks: a port of the diagnostic half of Zig 0.16's
// lib/std/zig/AstGen.zig (MIT, Copyright (c) Zig contributors; the license is
// reproduced in zig_ast_core.h). See zig_check.h.
//
// AstGen walks the tree once, lowering it to ZIR; this walks it the same way
// and in the same order, keeping only what decides an error: the scope chain
// (Scope.LocalVal / LocalPtr / Namespace / GenZir / Defer), the result
// location kind of each operand (none / ref / ref_const / discard -- `.ref`
// is what marks a `var` as mutated), and the per-GenZir flags (comptime,
// @TypeOf, inside a defer, the function body). Function names below are
// AstGen's, so each piece can be read against the Zig source.
//
// A hard error (AstGen's `fail*`) propagates to the container member
// boundary, matching the scope of AstGen's error.AnalysisFail handler,
// so one undeclared name hides the later errors of that declaration, as in
// `zig ast-check`. Soft errors (`append*`) are just recorded.

#include "zig_check.h"

#include <string.h>

#include "base/mem.h"

#include "zig_check_literals.h"
#include "zig_check_result.h"
#include "zig_check_rules.h"
#include "zig_check_scope.h"
#include "zig_ast_diagnostics.h"

typedef ZigCheckResultInfo Ri;
typedef ZigCheckIdCategory IdCat;
typedef ZigCheckScopeFrame S;

typedef enum NonErr { NON_ERR_NONE, NON_ERR_PEER, NON_ERR_CATCH, NON_ERR_IF } NonErr;

// The GenZir flags that matter, plus the scope it hangs off and the
// Result::scopes entry new names go into.
typedef struct Gz {
    int scope;
    int rscope;
    bool is_comptime;
    bool is_typeof;
    bool c_import;
    ZigNodeIndex any_defer;
} Gz;

typedef struct DiagnosticNote {
    uint32_t offset;
    StrView message;
} DiagnosticNote;

typedef struct DiagnosticNotes {
    DiagnosticNote items[2];
    size_t count;
} DiagnosticNotes;

typedef struct Checker {
    ZigAstView tree;
    StrView source;
    bool zon;
    ZigCheckScopeStack scopes;
    ZigCheckResult res;
    Arena text_arena;  // Temporary identifier and diagnostic text.
    bool in_fn;
} Checker;

typedef struct BlockVisit {
    Checker *checker;
    Gz *state;
} BlockVisit;

static StrView joinMessage(Checker *check, const StrView *parts, size_t count);
static bool failNode(Checker *check, ZigNodeIndex n, StrView msg, DiagnosticNotes notes);
static int push(Checker *check, S *s);
static bool localVarRef(Checker *check, Gz g, Ri ri, ZigNodeIndex ident, ZigTokenIndex tok);
static bool comptimeExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node);
static bool fullBodyExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node);
static bool labeledBlockExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigNodeSlice stmts, bool force_comptime);
static bool blockExprStmts(Checker *check, Gz g, ZigNodeIndex block_node, ZigNodeSlice stmts);
static int deferStmt(Checker *check, Gz g, ZigNodeIndex node, bool is_err);
static int varDecl(Checker *check, Gz g, ZigNodeIndex node);
static bool assign(Checker *check, Gz g, ZigNodeIndex node);
static bool assignOp(Checker *check, Gz g, ZigNodeIndex node);
static int assignDestructureMaybeDecls(Checker *check, Gz g, ZigNodeIndex node);
static bool lvalExpr(Checker *check, Gz g, ZigNodeIndex node);
static int capture(Checker *check, Gz g, int parent, ZigTokenIndex payload_token);
static bool whileExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, bool is_statement);
static bool forExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, bool is_statement);
static bool switchExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigSwitchRecord sw, NonErr non_err,
                    const ZigIfRecord *if_full, const ZigFlowTokens *if_tokens);
static bool comptimeItem(Checker *check, Gz g, ZigNodeIndex val);
static bool expr(Checker *check, Gz g, Ri ri, ZigNodeIndex node);
static bool arrayInitType(Checker *check, Gz g, ZigNodeIndex type_node);
static bool asmExpr(Checker *check, Gz g, ZigNodeIndex node);
static bool fnProtoExpr(Checker *check, Gz g, ZigNodeIndex node);
static bool fnProtoExprInner(Checker *check, Gz g, ZigFnRecord function);
static bool containerDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd);
static bool containerMember(Checker *check, Gz g, ZigNodeIndex m);
static bool structDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd, bool is_root);
static bool tupleDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd, ZigNodeIndex tuple_member);
static bool unionDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd);
static bool enumDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd);
static bool opaqueDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd);
static bool globalVarDecl(Checker *check, Gz g, ZigNodeIndex node);
static bool testDecl(Checker *check, Gz g, ZigNodeIndex node);
static bool fnDecl(Checker *check, Gz g, ZigNodeIndex decl_node, ZigNodeIndex body);
static bool fnDeclInner(Checker *check, Gz g, ZigNodeIndex decl_node, ZigNodeIndex body_node, ZigFnRecord function);

#define messageText(check, ...) \
    joinMessage(check, (const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))

static ZigCheckResult run(Checker *check) {
    S top = zig_check_scope_make();
    push(check, &top);
    Gz g = {.rscope = -1, .is_comptime = true, .any_defer = ZIG_INDEX_NONE};
    // generate(): the file is a struct.
    ZigNodeIndex buffer[2];
    ZigContainerRecord root;
    if (!zig_ast_container_record(check->tree, 0, buffer, check->zon, &root)) return check->res;
    const ZigNodeIndex tuple = zig_check_first_tuple_field(check->tree, root.members);
    if (tuple != ZIG_INDEX_NONE) (void)failNode(check, tuple, SV_LIT("file cannot be a tuple"), (DiagnosticNotes){0});
    else (void)structDecl(check, g, 0, root, true);
    return check->res;
}

static ZigAstData nodeData(Checker *check, ZigNodeIndex node) { return check->tree.nodes[node].data; }
static ZigTokenIndex nodeMainToken(Checker *check, ZigNodeIndex node) { return check->tree.nodes[node].main_token; }
static ZigNodeTag nodeTag(Checker *check, ZigNodeIndex node) { return check->tree.nodes[node].tag; }
static ZigTokenTag tokenTag(Checker *check, ZigTokenIndex token) { return check->tree.tokens[token].tag; }
static StrView tokenSlice(Checker *check, ZigTokenIndex token) {
    return zig_ast_token_slice(check->source, check->tree, token);
}

// ---- positions and errors ----------------------------------------------

static uint32_t tokStart(Checker *check, ZigTokenIndex tok) { return check->tree.tokens[tok].start; }

static StrView joinMessage(Checker *check, const StrView *parts, size_t count) {
    size_t len = 0;
    for (size_t i = 0; i < count; ++i) len += parts[i].len;
    char *text = arena_alloc(&check->text_arena, len);
    size_t offset = 0;
    for (size_t i = 0; i < count; ++i) {
        const StrView part = parts[i];
        if (part.len) memcpy(text + offset, part.ptr, part.len);
        offset += part.len;
    }
    return sv_make(text, len);
}

static DiagnosticNote noteTok(Checker *check, ZigTokenIndex tok, StrView msg) { return (DiagnosticNote){tokStart(check, tok), msg}; }
static DiagnosticNote noteNode(Checker *check, ZigNodeIndex n, StrView msg) {
    return (DiagnosticNote){zig_check_node_main(check->tree, check->source, n), msg};
}

static void appendNotes(ZigCheckDiagnostic *diagnostic, DiagnosticNotes notes) {
    for (size_t i = 0; i < notes.count; ++i)
        zig_check_diagnostic_note(diagnostic, notes.items[i].offset, notes.items[i].message);
}
static void appendTok(Checker *check, ZigTokenIndex tok, StrView msg, DiagnosticNotes notes) {
    appendNotes(zig_check_result_token_error(&check->res, check->tree, check->source, tok, msg), notes);
}
static void appendNode(Checker *check, ZigNodeIndex n, StrView msg, DiagnosticNotes notes) {
    appendNotes(zig_check_result_node_error(&check->res, check->tree, check->source, n, msg), notes);
}
static bool failTok(Checker *check, ZigTokenIndex tok, StrView msg, DiagnosticNotes notes) {
    appendTok(check, tok, msg, notes);
    return false;
}
static bool failNode(Checker *check, ZigNodeIndex n, StrView msg, DiagnosticNotes notes) {
    appendNode(check, n, msg, notes);
    return false;
}

// ---- names ---------------------------------------------------------------

// identAsString: `@"name"` and `name` are the same name.
static StrView identName(Checker *check, ZigTokenIndex tok) {
    const StrView raw = tokenSlice(check, tok);
    if (!raw.len || raw.ptr[0] != '@') return raw;
    Str decoded = zig_check_decode_string(sv_make(raw.ptr + 1, raw.len - 1));
    const StrView name = sv_make(arena_strndup(&check->text_arena, decoded.ptr, decoded.len), decoded.len);
    str_free(&decoded);
    return name;
}
static bool tokenIdentEql(Checker *check, ZigTokenIndex a, ZigTokenIndex b) {
    return zig_check_identifiers_equal(zig_ast_token_slice(check->source, check->tree, a), zig_ast_token_slice(check->source, check->tree, b));
}

// ---- scopes and results -------------------------------------------------

static int push(Checker *check, S *s) { return zig_check_scope_push(&check->scopes, s); }
static Gz subBlockWithParent(Checker *check, Gz g, int parent_scope) {
    S s = zig_check_scope_make();
    s.kind = ZIG_SCOPE_GEN;
    s.parent = parent_scope;
    Gz n = g;
    n.scope = push(check, &s);
    return n;
}
static Gz subBlock(Checker *check, Gz g) { return subBlockWithParent(check, g, g.scope); }

static int openResultScope(Checker *check, Gz g, ZigNodeIndex node) {
    return zig_check_result_ast_scope(&check->res, check->tree, check->source, g.rscope, node, false, false);
}
static int addBinding(Checker *check, int rscope, ZigTokenIndex name_token, ZigCheckBindingKind kind, ZigNodeIndex node) {
    return zig_check_result_binding(&check->res, (ZigCheckBinding){name_token, kind, node, rscope});
}
static ZigCheckBindingKind kindFor(IdCat c) {
    switch (c) {
        case ZIG_ID_LOCAL_CONSTANT: return ZIG_BINDING_LOCAL_CONST;
        case ZIG_ID_LOCAL_VARIABLE: return ZIG_BINDING_LOCAL_VAR;
        case ZIG_ID_FUNCTION_PARAMETER: return ZIG_BINDING_PARAM;
        default: return ZIG_BINDING_CAPTURE;
    }
}

// A Scope.LocalVal / LocalPtr on top of `parent`.
static int pushLocal(Checker *check, Gz g, int parent, bool ptr, ZigTokenIndex name_tok, IdCat cat, bool maybe_comptime,
              ZigNodeIndex decl_node) {
    S s = zig_check_scope_make();
    s.kind = ptr ? ZIG_SCOPE_LOCAL_PTR : ZIG_SCOPE_LOCAL_VAL;
    s.parent = parent;
    const StrView name = identName(check, name_tok);
    str_set(&s.name, name);
    s.token = name_tok;
    s.cat = cat;
    s.maybe_comptime = maybe_comptime;
    s.binding = addBinding(check, g.rscope, name_tok, kindFor(cat), decl_node);
    return push(check, &s);
}

static S *sc(Checker *check, int i) { return &check->scopes.items[i]; }

// ---- AstGen: scope checks -----------------------------------------------

static bool detectLocalShadowing(Checker *check, int scope, ZigTokenIndex name_token, IdCat id_cat) {
    StrView raw = tokenSlice(check, name_token);
    if (raw.ptr[0] != '@' && zig_check_is_primitive(raw)) {
        return failTok(check, name_token, messageText(check, SV_LIT("name shadows primitive '"), raw, SV_LIT("'")),
                (DiagnosticNotes){{noteTok(check, name_token, messageText(check, SV_LIT("consider using @\""), raw, SV_LIT("\" to disambiguate")))}, 1});
    }
    StrView name = identName(check, name_token);
    const ZigCheckShadow shadow = zig_check_scope_shadow(&check->scopes, scope, name);
    switch (shadow.kind) {
        case ZIG_SHADOW_NONE: return true;
        case ZIG_SHADOW_SAME_SCOPE:
            return failTok(check, name_token, messageText(check, SV_LIT("redeclaration of "), sv_from_cstr(zig_check_id_category_name(shadow.category)), SV_LIT(" '"), name, SV_LIT("'")), (DiagnosticNotes){{noteTok(check, shadow.location, SV_LIT("previous declaration here"))}, 1});
        case ZIG_SHADOW_OUTER_SCOPE:
            return failTok(check, name_token, messageText(check, sv_from_cstr(zig_check_id_category_name(id_cat)), SV_LIT(" '"), name, SV_LIT("' shadows "), sv_from_cstr(zig_check_id_category_name(shadow.category)), SV_LIT(" from outer scope")),
                    (DiagnosticNotes){{noteTok(check, shadow.location, SV_LIT("previous declaration here"))}, 1});
        case ZIG_SHADOW_NAMESPACE:
            return failTok(check, name_token, messageText(check, sv_from_cstr(zig_check_id_category_name(id_cat)), SV_LIT(" shadows declaration of '"), name, SV_LIT("'")),
                    (DiagnosticNotes){{noteNode(check, shadow.location, SV_LIT("declared here"))}, 1});
    }
    return true;
}

static void reportUnused(void *context, ZigTokenIndex token, StrView message,
                         ZigTokenIndex note_token, const char *note) {
    Checker *checker = context;
    ZigCheckDiagnostic *diagnostic = zig_check_result_token_error(
        &checker->res, checker->tree, checker->source, token, message);
    if (note) zig_check_diagnostic_note(diagnostic, tokStart(checker, note_token), sv_from_cstr(note));
}

static bool sameLabel(void *context, ZigTokenIndex a, ZigTokenIndex b) {
    return tokenIdentEql(context, a, b);
}

static void checkUsed(Checker *check, int outer, int inner) {
    zig_check_scope_check_used(&check->scopes, outer, inner, reportUnused, check);
}

static bool checkLabelRedefinition(Checker *check, int scope, ZigTokenIndex label) {
    const ZigTokenIndex previous = zig_check_scope_previous_label(&check->scopes, scope, label, sameLabel, check);
    if (previous != ZIG_INDEX_NONE)
        return failTok(check, label, messageText(check, SV_LIT("redefinition of label '"), identName(check, label), SV_LIT("'")),
                (DiagnosticNotes){{noteTok(check, previous, SV_LIT("previous definition here"))}, 1});
    return true;
}

static void setLabel(Checker *check, Gz g, int gen_scope, ZigTokenIndex label) {
    S *s = sc(check, gen_scope);
    s->label = label;
    s->label_used = false;
    s->label_binding = addBinding(check, g.rscope, label, ZIG_BINDING_LABEL, 0);
}

// ---- identifiers ---------------------------------------------------------

static bool identifier(Checker *check, Gz g, Ri ri, ZigNodeIndex ident, bool force_comptime) {
    ZigTokenIndex tok = nodeMainToken(check, ident);
    StrView raw = tokenSlice(check, tok);
    if (sv_eq_cstr(raw, "_")) return failNode(check, ident, SV_LIT("'_' used as an identifier without @\"_\" syntax"), (DiagnosticNotes){0});
    switch (zig_check_primitive_use(raw)) {
        case ZIG_PRIMITIVE_VALID: return true;
        case ZIG_PRIMITIVE_LEADING_ZERO:
            return failNode(check, ident, messageText(check, SV_LIT("primitive integer type '"), raw, SV_LIT("' has leading zero")), (DiagnosticNotes){0});
        case ZIG_PRIMITIVE_TOO_WIDE:
            return failNode(check, ident, messageText(check, SV_LIT("primitive integer type '"), raw, SV_LIT("' exceeds maximum bit width of 65535")), (DiagnosticNotes){0});
        case ZIG_PRIMITIVE_NAME: break;
    }
    if (force_comptime) ri.rl = ZIG_RL_NONE;
    return localVarRef(check, g, ri, ident, tok);
}

static bool localVarRef(Checker *check, Gz g, Ri ri, ZigNodeIndex ident, ZigTokenIndex tok) {
    StrView name = identName(check, tok);
    const ZigCheckResolution resolved = zig_check_scope_resolve(&check->scopes, &check->res, g.scope, name, tok, ri, g.is_typeof, false);
    switch (resolved.kind) {
        case ZIG_RESOLVE_UNDECLARED:
            return failNode(check, ident, messageText(check, SV_LIT("use of undeclared identifier '"), name, SV_LIT("'")), (DiagnosticNotes){0});
        case ZIG_RESOLVE_AMBIGUOUS:
            return failNode(check, ident, SV_LIT("ambiguous reference"),
                     (DiagnosticNotes){{noteNode(check, resolved.first, SV_LIT("declared here")), noteNode(check, resolved.second, SV_LIT("also declared here"))}, 2});
        case ZIG_RESOLVE_MUTABLE_CAPTURE:
            return failNode(check, ident, messageText(check, SV_LIT("mutable '"), name, SV_LIT("' not accessible from here")),
                     (DiagnosticNotes){{noteTok(check, resolved.first, SV_LIT("declared mutable here")),
                      noteNode(check, resolved.second, SV_LIT("crosses namespace boundary here"))}, 2});
        case ZIG_RESOLVE_EXPIRED_ADDRESS:
            return failNode(check, ident, messageText(check, SV_LIT("returning address of expired local variable '"), name, SV_LIT("'")),
                     (DiagnosticNotes){{noteTok(check, resolved.first, SV_LIT("declared runtime-known here"))}, 1});
        case ZIG_RESOLVE_OK:
        case ZIG_RESOLVE_TEST_LOCAL: return true;
    }
    return true;
}

// ---- noreturn ------------------------------------------------------------

// Whether AstGen's result for this expression is a noreturn instruction
// (addEnsureResult / refIsNoReturn): return, break, continue,
// unreachable, @compileError, @panic, @trap.
static bool isNoReturn(Checker *check, ZigNodeIndex n) {
    return zig_check_is_noreturn(check->tree, check->source, n);
}

static bool reachableExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigNodeIndex reachable_node) {
    if (!expr(check, g, ri, node)) return false;
    if (isNoReturn(check, node)) {
        appendNode(check, reachable_node, SV_LIT("unreachable code"), (DiagnosticNotes){{noteNode(check, node, SV_LIT("control flow is diverted here"))}, 1});
    }
    return true;
}
static bool reachableExprComptime(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigNodeIndex reachable_node, bool comptime) {
    if (comptime) {
        if (!comptimeExpr(check, g, ri, node)) return false;
    }
    else {
        if (!expr(check, g, ri, node)) return false;
    }
    if (isNoReturn(check, node)) {
        appendNode(check, reachable_node, SV_LIT("unreachable code"), (DiagnosticNotes){{noteNode(check, node, SV_LIT("control flow is diverted here"))}, 1});
    }
    return true;
}

// ---- comptime ------------------------------------------------------------

static bool typeExpr(Checker *check, Gz g, ZigNodeIndex n) { return comptimeExpr(check, g, (Ri){0}, n); }

static bool comptimeExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node) {
    if (g.is_comptime) {
        if (!expr(check, g, ri, node)) return false;
        return true;
    }
    switch (zig_check_comptime_action(nodeTag(check, node))) {
        case ZIG_CHECK_COMPTIME_IDENTIFIER: return identifier(check, g, ri, node, true);
        case ZIG_CHECK_COMPTIME_DIRECT: return expr(check, g, ri, node);
        case ZIG_CHECK_COMPTIME_BLOCK: {
            ZigNodeIndex buffer[2];
            ZigNodeSlice statements;
            if (zig_ast_label_before(check->tree, nodeMainToken(check, node)) != ZIG_INDEX_NONE &&
                zig_ast_block_statements(check->tree, node, buffer, &statements)) {
                if (!labeledBlockExpr(check, g, (Ri){ZIG_RL_NONE, ri.ctx}, node, statements, true)) return false;
                return true;
            }
            break;
        }
        case ZIG_CHECK_COMPTIME_WRAP: break;
    }
    Gz c = subBlock(check, g);
    c.is_comptime = true;
    c.scope = g.scope;  // fullBodyExpr(&block_scope, scope, ...)
    return fullBodyExpr(check, c, (Ri){ZIG_RL_NONE, ri.ctx}, node);
}

// ---- blocks --------------------------------------------------------------

static bool fullBodyExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node) {
    ZigNodeIndex buffer[2];
    ZigNodeSlice stmts;
    if (!zig_ast_block_statements(check->tree, node, buffer, &stmts)) {
        if (!expr(check, g, ri, node)) return false;
        return true;
    }
    if (zig_ast_label_before(check->tree, nodeMainToken(check, node)) != ZIG_INDEX_NONE) {
        if (!labeledBlockExpr(check, g, ri, node, stmts, false)) return false;
        return true;
    }
    Gz sub = subBlock(check, g);
    if (!blockExprStmts(check, sub, node, stmts)) return false;
    return true;
}

static bool blockExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigNodeSlice stmts) {
    if (zig_ast_label_before(check->tree, nodeMainToken(check, node)) != ZIG_INDEX_NONE) {
        if (!labeledBlockExpr(check, g, ri, node, stmts, false)) return false;
        return true;
    }
    Gz sub = subBlock(check, g);
    if (!blockExprStmts(check, sub, node, stmts)) return false;
    return true;
}

static bool labeledBlockExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigNodeSlice stmts, bool force_comptime) {
    ZigTokenIndex label = nodeMainToken(check, node) - 2;
    if (!checkLabelRedefinition(check, g.scope, label)) return false;
    Gz b = subBlock(check, g);
    if (force_comptime) b.is_comptime = true;
    setLabel(check, g, b.scope, label);
    sc(check, b.scope)->break_ri = ri;
    sc(check, b.scope)->cont = ZIG_CONT_NONE;
    if (!blockExprStmts(check, b, node, stmts)) return false;
    if (!sc(check, b.scope)->label_used) appendTok(check, label, SV_LIT("unused block label"), (DiagnosticNotes){0});
    return true;
}

static bool visitStatement(void *context, ZigCheckStatementAction action, ZigNodeIndex node) {
    BlockVisit *block = context;
    Checker *checker = block->checker;
    Gz *state = block->state;
    switch (action) {
        case ZIG_CHECK_STMT_VARIABLE: state->scope = varDecl(checker, *state, node); break;
        case ZIG_CHECK_STMT_DESTRUCTURE: state->scope = assignDestructureMaybeDecls(checker, *state, node); break;
        case ZIG_CHECK_STMT_DEFER: state->scope = deferStmt(checker, *state, node, false); break;
        case ZIG_CHECK_STMT_ERRDEFER: state->scope = deferStmt(checker, *state, node, true); break;
        case ZIG_CHECK_STMT_ASSIGN: return assign(checker, *state, node);
        case ZIG_CHECK_STMT_ASSIGN_OP: return assignOp(checker, *state, node);
        case ZIG_CHECK_STMT_WHILE: return whileExpr(checker, *state, (Ri){0}, node, true);
        case ZIG_CHECK_STMT_FOR: return forExpr(checker, *state, (Ri){0}, node, true);
        case ZIG_CHECK_STMT_EXPRESSION: return expr(checker, *state, (Ri){0}, node);
    }
    return state->scope >= 0;
}

static void reportUnreachable(void *context, ZigNodeIndex node, ZigNodeIndex reason) {
    Checker *checker = ((BlockVisit *)context)->checker;
    appendNode(checker, node, SV_LIT("unreachable code"), (DiagnosticNotes){{noteNode(checker, reason, SV_LIT("control flow is diverted here"))}, 1});
}

static bool blockExprStmts(Checker *check, Gz g, ZigNodeIndex block_node, ZigNodeSlice stmts) {
    if (!stmts.len) return true;
    g.rscope = openResultScope(check, g, block_node);
    const int parent_scope = g.scope;
    BlockVisit visit = {check, &g};
    const bool completed = zig_check_visit_statements(check->tree, check->source, stmts,
                                                      visitStatement, reportUnreachable, &visit);
    if (!completed) return false;
    checkUsed(check, parent_scope, g.scope);
    return true;
}

// ---- statements ----------------------------------------------------------

static int deferStmt(Checker *check, Gz g, ZigNodeIndex node, bool is_err) {
    Gz d = subBlock(check, g);
    sc(check, d.scope)->cur_defer = node;
    d.any_defer = node;
    int sub_scope = d.scope;
    ZigNodeIndex expr_node;
    if (is_err) {
        const ZigAstData data = nodeData(check, node);
        expr_node = data.rhs;
        const ZigTokenIndex ptok = data.lhs;
        if (ptok != ZIG_INDEX_NONE) {
            if (sv_eq_cstr(tokenSlice(check, ptok), "_")) {
                appendTok(check, ptok, SV_LIT("discard of error capture; omit it instead"), (DiagnosticNotes){0});
            } else {
                d.rscope = openResultScope(check, g, node);
                sub_scope = pushLocal(check, d, d.scope, false, ptok, ZIG_ID_CAPTURE, false, 0);
            }
        }
    } else {
        expr_node = nodeData(check, node).lhs;
    }
    Gz e = d;
    e.scope = sub_scope;
    if (!expr(check, e, (Ri){0}, expr_node)) return -1;
    checkUsed(check, g.scope, sub_scope);
    S s = zig_check_scope_make();
    s.kind = ZIG_SCOPE_DEFER;
    s.parent = g.scope;
    return push(check, &s);
}

static bool checkLocalRestrictions(Checker *check, ZigCheckLocal decl) {
    const ZigCheckDeclValidation restriction = decl.restrictions;
    if (!restriction.error) return true;
    if (restriction.error_is_token)
        return failTok(check, restriction.error_index, messageText(check, sv_from_cstr(restriction.error), tokenSlice(check, decl.name), SV_LIT("'")), (DiagnosticNotes){0});
    return failNode(check, restriction.error_index, sv_from_cstr(restriction.error), (DiagnosticNotes){0});
}

static int varDecl(Checker *check, Gz g, ZigNodeIndex node) {
    const ZigCheckLocal decl = zig_check_local_declaration(check->tree, check->source, node, false, g.is_comptime);
    if (decl.kind != ZIG_CHECK_LOCAL_DECLARATION) return g.scope;
    if (decl.invalid_name) { failTok(check, decl.name, SV_LIT("'_' used as an identifier without @\"_\" syntax"), (DiagnosticNotes){0}); return -1; }
    const IdCat category = decl.constant ? ZIG_ID_LOCAL_CONSTANT : ZIG_ID_LOCAL_VARIABLE;
    if (!detectLocalShadowing(check, g.scope, decl.name, category)) return -1;
    if (!checkLocalRestrictions(check, decl)) return -1;
    if ((decl.align != ZIG_INDEX_NONE) && !expr(check, g, (Ri){0}, decl.align)) return -1;
    if (decl.comptime_error) { failTok(check, decl.comptime, sv_from_cstr(decl.comptime_error), (DiagnosticNotes){0}); return -1; }
    if (decl.comptime_warning) appendTok(check, decl.comptime, sv_from_cstr(decl.comptime_warning), (DiagnosticNotes){0});
    if ((decl.type != ZIG_INDEX_NONE) && !typeExpr(check, g, decl.type)) return -1;
    const bool forced = decl.comptime != ZIG_INDEX_NONE;
    if (!reachableExprComptime(check, g, (Ri){0}, decl.initializer, node, forced)) return -1;
    return pushLocal(check, g, g.scope, !decl.constant, decl.name, category, decl.constant || forced || g.is_comptime, node);
}

static bool assign(Checker *check, Gz g, ZigNodeIndex node) {
    const ZigAstData data = nodeData(check, node);
    const ZigNodeIndex lhs = data.lhs;
    const ZigNodeIndex rhs = data.rhs;
    if (zig_check_is_discard(check->tree, check->source, lhs)) {
        if (!expr(check, g, (Ri){ZIG_RL_DISCARD, ZIG_CTX_ASSIGNMENT}, rhs)) return false;
        return true;
    }
    if (!lvalExpr(check, g, lhs)) return false;
    if (!expr(check, g, (Ri){0}, rhs)) return false;
    return true;
}

static bool assignOp(Checker *check, Gz g, ZigNodeIndex node) {
    const ZigAstData data = nodeData(check, node);
    const ZigNodeIndex lhs = data.lhs;
    const ZigNodeIndex rhs = data.rhs;
    if (!lvalExpr(check, g, lhs)) return false;
    if (!expr(check, g, (Ri){0}, rhs)) return false;
    return true;
}

static bool assignDestructure(Checker *check, Gz g, ZigNodeIndex node) {
    const ZigDestructureRecord full = zig_ast_destructure_record(check->tree, node);
    const ZigTokenIndex comptime = zig_ast_destructure_comptime(check->tree, full.variables.items[0]);
    if (comptime != ZIG_INDEX_NONE && g.is_comptime) {
        appendTok(check, comptime, SV_LIT("redundant comptime keyword in already comptime scope"), (DiagnosticNotes){0});
        return true;
    }
    Gz inner = g;
    if (comptime != ZIG_INDEX_NONE) {
        inner = subBlock(check, g);
        inner.is_comptime = true;
    }
    for (size_t i = 0; i < full.variables.len; ++i) {
        const ZigNodeIndex v = full.variables.items[i];
        if (zig_check_is_discard(check->tree, check->source, v)) continue;
        if (!lvalExpr(check, inner, v)) return false;
    }
    if (!expr(check, inner, (Ri){0}, full.value)) return false;
    return true;
}

static int assignDestructureMaybeDecls(Checker *check, Gz g, ZigNodeIndex node) {
    const ZigDestructureRecord full = zig_ast_destructure_record(check->tree, node);
    const ZigTokenIndex comptime = zig_ast_destructure_comptime(check->tree, full.variables.items[0]);
    if (comptime != ZIG_INDEX_NONE && g.is_comptime) {
        appendTok(check, comptime, SV_LIT("redundant comptime keyword in already comptime scope"), (DiagnosticNotes){0});
    }
    bool is_comptime = (comptime != ZIG_INDEX_NONE) || g.is_comptime;
    bool any_non_const = false, any_lvalue_expr = false;
    for (size_t i = 0; i < full.variables.len; ++i) {
        const ZigNodeIndex v = full.variables.items[i];
        const ZigCheckLocal decl = zig_check_local_declaration(check->tree, check->source, v, true, g.is_comptime);
        switch (decl.kind) {
            case ZIG_CHECK_LOCAL_DISCARD:
                any_non_const = true;
                break;
            case ZIG_CHECK_LOCAL_DECLARATION:
                if (decl.invalid_name) { failTok(check, decl.name, SV_LIT("'_' used as an identifier without @\"_\" syntax"), (DiagnosticNotes){0}); return -1; }
                if (!checkLocalRestrictions(check, decl)) return -1;
                if (!decl.constant) any_non_const = true;
                if ((decl.align != ZIG_INDEX_NONE) && !expr(check, g, (Ri){0}, decl.align)) return -1;
                if ((decl.type != ZIG_INDEX_NONE) && !typeExpr(check, g, decl.type)) return -1;
                break;
            case ZIG_CHECK_LOCAL_EXPRESSION:
                any_non_const = true;
                any_lvalue_expr = true;
                break;
        }
    }
    if (comptime != ZIG_INDEX_NONE && !any_non_const) {
        appendTok(check, comptime,
                  SV_LIT("'comptime const' is redundant; instead wrap the initialization expression with 'comptime'"), (DiagnosticNotes){0});
    }
    Gz inner = g;
    if (comptime != ZIG_INDEX_NONE) {
        inner = subBlock(check, g);
        inner.is_comptime = true;
        inner.scope = g.scope;
    }
    if (any_lvalue_expr) {
        for (size_t i = 0; i < full.variables.len; ++i) {
            const ZigNodeIndex v = full.variables.items[i];
            if (zig_check_local_declaration(check->tree, check->source, v, true, g.is_comptime).kind != ZIG_CHECK_LOCAL_EXPRESSION)
                continue;
            if (!lvalExpr(check, inner, v)) return -1;
        }
    }
    if (!reachableExpr(check, inner, (Ri){0}, full.value, node)) return -1;
    int cur = g.scope;
    for (size_t i = 0; i < full.variables.len; ++i) {
        const ZigNodeIndex v = full.variables.items[i];
        const ZigCheckLocal decl = zig_check_local_declaration(check->tree, check->source, v, true, g.is_comptime);
        if (!decl.introduces_binding) continue;
        const IdCat category = decl.constant ? ZIG_ID_LOCAL_CONSTANT : ZIG_ID_LOCAL_VARIABLE;
        if (!detectLocalShadowing(check, cur, decl.name, category)) return -1;
        cur = pushLocal(check, g, cur, true, decl.name, category, decl.constant || is_comptime, v);
    }
    return cur;
}

static bool lvalExpr(Checker *check, Gz g, ZigNodeIndex node) {
    if (!zig_check_valid_lvalue(check->tree, check->source, node))
        return failNode(check, node, SV_LIT("invalid left-hand side to assignment"), (DiagnosticNotes){0});
    if (!expr(check, g, (Ri){ZIG_RL_REF, ZIG_CTX_NONE}, node)) return false;
    return true;
}

// ---- control flow --------------------------------------------------------

static bool ret(Checker *check, Gz g, ZigNodeIndex node) {
    if (!check->in_fn) return failNode(check, node, SV_LIT("'return' outside function scope"), (DiagnosticNotes){0});
    if (g.any_defer != ZIG_INDEX_NONE) {
        return failNode(check, node, SV_LIT("cannot return from defer expression"), (DiagnosticNotes){{noteNode(check, g.any_defer, SV_LIT("defer expression here"))}, 1});
    }
    const ZigNodeIndex operand = nodeData(check, node).lhs;
    if (operand == ZIG_INDEX_NONE) return true;
    if (!reachableExpr(check, g, (Ri){ZIG_RL_NONE, ZIG_CTX_RETURN}, operand, node)) return false;
    return true;
}

static bool branchExpr(Checker *check, Gz g, ZigNodeIndex node, bool is_continue) {
    const ZigAstData data = nodeData(check, node);
    const ZigTokenIndex token = data.lhs;
    const ZigNodeIndex operand = data.rhs;
    const ZigCheckControlTarget target = zig_check_scope_control(&check->scopes, &check->res, g.scope, token, operand != ZIG_INDEX_NONE, is_continue,
                                                 sameLabel, check);
    if (target.missing_label) return failTok(check, token, messageText(check, SV_LIT("label not found: '"), identName(check, token), SV_LIT("'")), (DiagnosticNotes){0});
    if (target.error) {
        if (target.defer_node != ZIG_INDEX_NONE)
            return failNode(check, node, sv_from_cstr(target.error), (DiagnosticNotes){{noteNode(check, target.defer_node, SV_LIT("defer expression here"))}, 1});
        return failNode(check, node, sv_from_cstr(target.error), (DiagnosticNotes){0});
    }
    if ((target.check_operand) && !reachableExpr(check, g, target.operand_info, operand, node)) return false;
    return true;
}

// A capture `|x|` / `|*x|` starting at `payload_token` (the `*` or the
// name): pushes it on `parent` unless it is `_`. Returns the new scope.
static int capture(Checker *check, Gz g, int parent, ZigTokenIndex payload_token) {
    const ZigCheckCapture decoded = zig_check_capture(check->tree, check->source, payload_token);
    if (decoded.discarded) {
        if (decoded.by_reference) { failTok(check, payload_token, SV_LIT("pointer modifier invalid on discard"), (DiagnosticNotes){0}); return -1; }
        return parent;
    }
    if (!detectLocalShadowing(check, parent, decoded.name, ZIG_ID_CAPTURE)) return -1;
    return pushLocal(check, g, parent, false, decoded.name, ZIG_ID_CAPTURE, false, 0);
}

static bool ifExpr(Checker *check, Gz g, Ri ri, ZigIfRecord f, ZigFlowTokens tokens) {
    Gz block = subBlock(check, g);
    bool payload_is_ref = zig_check_capture(check->tree, check->source, tokens.payload).by_reference;
    Ri cond_ri = {payload_is_ref ? ZIG_RL_REF : ZIG_RL_NONE, ZIG_CTX_NONE};
    if (!expr(check, block, cond_ri, f.cond)) return false;

    Gz then_g = subBlockWithParent(check, g, block.scope);
    then_g.rscope = openResultScope(check, g, f.then_expr);
    int then_sub = then_g.scope;
    if (tokens.payload != ZIG_INDEX_NONE) {
        then_sub = capture(check, then_g, then_g.scope, tokens.payload);
        if (then_sub < 0) return false;
    }
    Gz tb = then_g;
    tb.scope = then_sub;
    if (!fullBodyExpr(check, tb, ri, f.then_expr)) return false;
    checkUsed(check, then_g.scope, then_sub);

    if (f.else_expr != ZIG_INDEX_NONE) {
        ZigNodeIndex else_node = f.else_expr;
        Gz else_g = subBlockWithParent(check, g, block.scope);
        else_g.rscope = openResultScope(check, g, else_node);
        int sub = else_g.scope;
        if (tokens.error != ZIG_INDEX_NONE) {
            ZigTokenIndex et = tokens.error;
            if (!sv_eq_cstr(tokenSlice(check, et), "_")) {
                if (!detectLocalShadowing(check, else_g.scope, et, ZIG_ID_CAPTURE)) return false;
                sub = pushLocal(check, else_g, else_g.scope, false, et, ZIG_ID_CAPTURE, false, 0);
            }
        }
        Gz eb = else_g;
        eb.scope = sub;
        ZigSwitchRecord sw;
        if (zig_check_error_switch(check->tree, check->source, else_node, tokens.error, true, &sw)) {
            if (!switchExpr(check, eb, ri, else_node, sw, NON_ERR_PEER, NULL, NULL)) return false;
        } else {
            if (!fullBodyExpr(check, eb, ri, else_node)) return false;
        }
        checkUsed(check, else_g.scope, sub);
    }
    return true;
}

static bool whileExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, bool is_statement) {
    (void)is_statement;
    ZigWhileRecord w;
    if (!zig_ast_while_record(check->tree, node, &w)) return true;
    const ZigFlowTokens tokens = zig_ast_flow_tokens(check->tree, w.token, w.cond, w.then_expr, w.else_expr, false);
    if ((tokens.label != ZIG_INDEX_NONE) && !checkLabelRedefinition(check, g.scope, tokens.label)) return false;
    if (g.is_comptime && tokens.inline_token != ZIG_INDEX_NONE)
        appendTok(check, tokens.inline_token, SV_LIT("redundant inline keyword in comptime scope"), (DiagnosticNotes){0});
    Gz loop = subBlock(check, g);
    Gz cond = subBlock(check, loop);
    bool payload_is_ref = zig_check_capture(check->tree, check->source, tokens.payload).by_reference;
    Ri cond_ri = {payload_is_ref ? ZIG_RL_REF : ZIG_RL_NONE, ZIG_CTX_NONE};
    if (!fullBodyExpr(check, cond, cond_ri, w.cond)) return false;

    Gz then_g = subBlockWithParent(check, g, cond.scope);
    then_g.rscope = openResultScope(check, g, w.then_expr);
    int then_sub = then_g.scope;
    if (tokens.payload != ZIG_INDEX_NONE) {
        then_sub = capture(check, then_g, then_g.scope, tokens.payload);
        if (then_sub < 0) return false;
    }
    Gz cont = subBlockWithParent(check, then_g, then_sub);

    S *ls = sc(check, loop.scope);
    if (tokens.label != ZIG_INDEX_NONE) setLabel(check, g, loop.scope, tokens.label);
    ls->allow_unlabeled = true;
    ls->cont = ZIG_CONT_BREAK;
    ls->break_ri = ri;

    if (w.continuation != ZIG_INDEX_NONE) {
        Gz ce = then_g;
        ce.scope = then_sub;
        if (!expr(check, ce, (Ri){0}, w.continuation)) return false;
    }
    if (!fullBodyExpr(check, cont, (Ri){0}, w.then_expr)) return false;
    checkUsed(check, then_g.scope, then_sub);

    if (w.else_expr != ZIG_INDEX_NONE) {
        ZigNodeIndex else_node = w.else_expr;
        Gz else_g = subBlockWithParent(check, g, cond.scope);
        else_g.rscope = openResultScope(check, g, else_node);
        int sub = else_g.scope;
        if (tokens.error != ZIG_INDEX_NONE) {
            ZigTokenIndex et = tokens.error;
            if (!sv_eq_cstr(tokenSlice(check, et), "_")) {
                if (!detectLocalShadowing(check, else_g.scope, et, ZIG_ID_CAPTURE)) return false;
                sub = pushLocal(check, else_g, else_g.scope, false, et, ZIG_ID_CAPTURE, false, 0);
            }
        }
        sc(check, loop.scope)->allow_unlabeled = false;
        sc(check, loop.scope)->cont = ZIG_CONT_NONE;
        Gz eb = else_g;
        eb.scope = sub;
        if (!fullBodyExpr(check, eb, ri, else_node)) return false;
        checkUsed(check, else_g.scope, sub);
    }
    if (tokens.label != ZIG_INDEX_NONE && !sc(check, loop.scope)->label_used) appendTok(check, tokens.label, SV_LIT("unused while loop label"), (DiagnosticNotes){0});
    return true;
}

static bool forExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, bool is_statement) {
    (void)is_statement;
    ZigForRecord loop_record;
    if (!zig_ast_for_record(check->tree, node, &loop_record)) return true;
    const ZigFlowTokens tokens = zig_ast_flow_tokens(check->tree, loop_record.token, loop_record.inputs.items[loop_record.inputs.len - 1],
                                                    loop_record.then_expr, loop_record.else_expr, true);
    if ((tokens.label != ZIG_INDEX_NONE) && !checkLabelRedefinition(check, g.scope, tokens.label)) return false;
    if (g.is_comptime && tokens.inline_token != ZIG_INDEX_NONE)
        appendTok(check, tokens.inline_token, SV_LIT("redundant inline keyword in comptime scope"), (DiagnosticNotes){0});
    bool any_len_checks = false;
    ZigTokenIndex capture_token = tokens.payload;
    for (size_t i = 0; i < loop_record.inputs.len; ++i) {
        const ZigNodeIndex input = loop_record.inputs.items[i];
        const ZigCheckForInput decoded = zig_check_for_input(check->tree, check->source, input, capture_token);
        if (decoded.error) return failTok(check, decoded.error_token, sv_from_cstr(decoded.error), (DiagnosticNotes){0});
        capture_token = decoded.capture.next;
        if (!expr(check, g, (Ri){0}, decoded.first)) return false;
        if ((decoded.second != ZIG_INDEX_NONE) && !expr(check, g, (Ri){0}, decoded.second)) return false;
        if (decoded.bounded) any_len_checks = true;
        else if (decoded.capture.discarded) appendTok(check, decoded.capture.name, SV_LIT("discard of unbounded counter"), (DiagnosticNotes){0});
    }
    if (!any_len_checks) return failNode(check, node, SV_LIT("unbounded for loop"), (DiagnosticNotes){0});
    Gz loop = subBlock(check, g);
    Gz cond = subBlock(check, loop);
    S *ls = sc(check, loop.scope);
    if (tokens.label != ZIG_INDEX_NONE) setLabel(check, g, loop.scope, tokens.label);
    ls->allow_unlabeled = true;
    ls->cont = ZIG_CONT_BREAK;
    ls->break_ri = ri;

    Gz then_g = subBlockWithParent(check, g, cond.scope);
    then_g.rscope = openResultScope(check, g, loop_record.then_expr);
    int sub = then_g.scope;
    capture_token = tokens.payload;
    for (size_t i = 0; i < loop_record.inputs.len; ++i) {
        const ZigCheckCapture decoded = zig_check_capture(check->tree, check->source, capture_token);
        capture_token = decoded.next;
        if (decoded.discarded) continue;
        if (!detectLocalShadowing(check, sub, decoded.name, ZIG_ID_CAPTURE)) return false;
        sub = pushLocal(check, then_g, sub, false, decoded.name, ZIG_ID_CAPTURE, false, 0);
    }
    Gz tb = then_g;
    tb.scope = sub;
    if (!fullBodyExpr(check, tb, (Ri){0}, loop_record.then_expr)) return false;
    checkUsed(check, then_g.scope, sub);

    if (loop_record.else_expr != ZIG_INDEX_NONE) {
        ZigNodeIndex else_node = loop_record.else_expr;
        Gz else_g = subBlockWithParent(check, g, cond.scope);
        sc(check, loop.scope)->allow_unlabeled = false;
        sc(check, loop.scope)->cont = ZIG_CONT_NONE;
        if (!fullBodyExpr(check, else_g, ri, else_node)) return false;
    }
    if (tokens.label != ZIG_INDEX_NONE && !sc(check, loop.scope)->label_used) appendTok(check, tokens.label, SV_LIT("unused for loop label"), (DiagnosticNotes){0});
    return true;
}

// switchExpr. For catch_/if_, `node` is the catch / if node; for none
// and peer, the switch node.
static bool switchExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigSwitchRecord sw, NonErr non_err,
                const ZigIfRecord *if_full, const ZigFlowTokens *if_tokens) {
    ZigNodeIndex operand_node = sw.cond;
    ZigTokenIndex err_token = 0;
    if (non_err == NON_ERR_CATCH) {
        operand_node = nodeData(check, node).lhs;
        err_token = nodeMainToken(check, node) + 2;
    } else if (non_err == NON_ERR_IF) {
        operand_node = if_full->cond;
        err_token = if_tokens->error;
    }
    bool is_err_switch = non_err != NON_ERR_NONE;
    bool needs_non_err = non_err == NON_ERR_CATCH || non_err == NON_ERR_IF;
    enum Ref { REF_NO, REF_YES, REF_YES_CONST };
    enum Ref non_err_is_ref = REF_NO;
    if (non_err == NON_ERR_CATCH) {
        non_err_is_ref = ri.rl == ZIG_RL_REF ? REF_YES : ri.rl == ZIG_RL_REF_CONST ? REF_YES_CONST : REF_NO;
    } else if (non_err == NON_ERR_IF) {
        non_err_is_ref = (zig_check_capture(check->tree, check->source, if_tokens->payload).by_reference)
                             ? REF_YES
                             : REF_NO;
    }
    if ((sw.label != ZIG_INDEX_NONE) && !checkLabelRedefinition(check, g.scope, sw.label)) return false;
    if (needs_non_err) {
        if (sv_eq_cstr(tokenSlice(check, err_token), "_")) return failTok(check, err_token, SV_LIT("discard of error capture; omit it instead"), (DiagnosticNotes){0});
        if (!detectLocalShadowing(check, g.scope, err_token, ZIG_ID_CAPTURE)) return false;
    }
    const ZigCheckSwitchValidation validation = zig_check_switch_prongs(check->tree, check->source, sw.cases, is_err_switch);
    if (validation.error) {
        DiagnosticNotes notes = {0};
        if (validation.note) {
            notes.items[0] = validation.note_is_token ? noteTok(check, validation.note_index, sv_from_cstr(validation.note))
                                                     : noteNode(check, validation.note_index, sv_from_cstr(validation.note));
            notes.count = 1;
        }
        if (validation.error_is_token) return failTok(check, validation.error_index, sv_from_cstr(validation.error), notes);
        return failNode(check, validation.error_index, sv_from_cstr(validation.error), notes);
    }
    Gz block = subBlock(check, g);
    Ri operand_ri = {0};
    if (validation.reference_payload || (needs_non_err && non_err_is_ref == REF_YES))
        operand_ri.rl = ZIG_RL_REF;
    else if (needs_non_err && non_err_is_ref == REF_YES_CONST)
        operand_ri.rl = ZIG_RL_REF_CONST;
    if (needs_non_err) {
        if (!reachableExpr(check, g, operand_ri, operand_node, node)) return false;
    }
    else {
        if (!expr(check, g, operand_ri, operand_node)) return false;
    }

    if (sw.label != ZIG_INDEX_NONE) {
        setLabel(check, g, block.scope, sw.label);
        sc(check, block.scope)->cont = ZIG_CONT_SWITCH_CONTINUE;
    }
    sc(check, block.scope)->break_ri = ri;

    if (non_err == NON_ERR_IF) {
        Gz scratch = subBlockWithParent(check, g, block.scope);
        scratch.rscope = openResultScope(check, g, if_full->then_expr);
        int then_sub = scratch.scope;
        if (if_tokens->payload != ZIG_INDEX_NONE) {
            ZigTokenIndex ident = if_tokens->payload + (non_err_is_ref != REF_NO ? 1u : 0u);
            if (!sv_eq_cstr(tokenSlice(check, ident), "_")) {
                if (!detectLocalShadowing(check, scratch.scope, ident, ZIG_ID_CAPTURE)) return false;
                then_sub = pushLocal(check, scratch, scratch.scope, false, ident, ZIG_ID_CAPTURE, false, 0);
            }
        }
        Gz tb = scratch;
        tb.scope = then_sub;
        if (!fullBodyExpr(check, tb, sc(check, block.scope)->break_ri, if_full->then_expr)) return false;
        checkUsed(check, scratch.scope, then_sub);
    }

    for (size_t i = 0; i < sw.cases.len; ++i) {
        const ZigNodeIndex case_node = sw.cases.items[i];
        ZigSwitchCaseRecord c;
        if (!zig_ast_switch_case_record(check->tree, case_node, &c)) continue;
        Gz scratch = subBlockWithParent(check, g, block.scope);
        // Items, in the outer scope.
        Gz items = scratch;
        items.scope = g.scope;
        for (size_t value_index = 0; value_index < c.values.len; ++value_index) {
            const ZigNodeIndex val = c.values.items[value_index];
            if (nodeTag(check, val) == ZIG_NODE_switch_range) {
                const ZigAstData data = nodeData(check, val);
                const ZigNodeIndex a = data.lhs;
                const ZigNodeIndex b = data.rhs;
                if (!fullBodyExpr(check, items, (Ri){0}, a)) return false;
                if (!fullBodyExpr(check, items, (Ri){0}, b)) return false;
            } else if (!(nodeTag(check, val) == ZIG_NODE_identifier && sv_eq_cstr(tokenSlice(check, nodeMainToken(check, val)), "_"))) {
                Gz ci = items;
                ci.is_comptime = true;
                if (!comptimeItem(check, ci, val)) return false;
            }
        }
        scratch.rscope = openResultScope(check, g, c.target);
        int switch_scope = scratch.scope;
        if (needs_non_err) switch_scope = pushLocal(check, scratch, scratch.scope, false, err_token, ZIG_ID_CAPTURE, false, 0);
        int body_scope = switch_scope;
        const ZigTokenIndex payload_token = zig_ast_capture_after(check->tree, c.arrow);
        if (payload_token != ZIG_INDEX_NONE) {
            const ZigCheckCapture decoded = zig_check_capture(check->tree, check->source, payload_token);
            const bool capture_is_ref = decoded.by_reference;
            const ZigTokenIndex ident = decoded.name;
            const bool discarded = decoded.discarded;
            int payload_sub = switch_scope;
            if (discarded) {
                if (capture_is_ref) return failTok(check, payload_token, SV_LIT("pointer modifier invalid on discard"), (DiagnosticNotes){0});
            } else {
                if (!detectLocalShadowing(check, switch_scope, ident, ZIG_ID_CAPTURE)) return false;
                payload_sub = pushLocal(check, scratch, switch_scope, false, ident, ZIG_ID_CAPTURE, false, 0);
            }
            if (is_err_switch && capture_is_ref && !discarded) {
                return failTok(check, ident, SV_LIT("error set cannot be captured by reference"), (DiagnosticNotes){0});
            }
            if (decoded.tag_name != ZIG_INDEX_NONE) {
                ZigTokenIndex tag_token = decoded.tag_name;
                if (sv_eq_cstr(tokenSlice(check, tag_token), "_")) return failTok(check, tag_token, SV_LIT("discard of tag capture; omit it instead"), (DiagnosticNotes){0});
                if (!detectLocalShadowing(check, payload_sub, tag_token, ZIG_ID_SWITCH_TAG_CAPTURE)) return false;
                if (is_err_switch) return failTok(check, tag_token, SV_LIT("cannot capture tag of error union"), (DiagnosticNotes){0});
                body_scope = pushLocal(check, scratch, payload_sub, false, tag_token, ZIG_ID_SWITCH_TAG_CAPTURE, false, 0);
            } else if (discarded) {
                return failTok(check, payload_token, SV_LIT("discard of capture; omit it instead"), (DiagnosticNotes){0});
            } else {
                body_scope = payload_sub;
            }
        }
        Gz body = scratch;
        body.scope = body_scope;
        if (!fullBodyExpr(check, body, sc(check, block.scope)->break_ri, c.target)) return false;
        // With an error switch the captured error itself is not checked.
        checkUsed(check, needs_non_err ? switch_scope : scratch.scope, body_scope);
    }
    if (sw.label != ZIG_INDEX_NONE && !sc(check, block.scope)->label_used) appendTok(check, sw.label, SV_LIT("unused switch label"), (DiagnosticNotes){0});
    return true;
}

// A switch item: comptimeExpr in the outer scope.
static bool comptimeItem(Checker *check, Gz g, ZigNodeIndex val) { return expr(check, g, (Ri){0}, val); }

static bool orelseCatchExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigTokenIndex payload_token) {
    const ZigAstData data = nodeData(check, node);
    const ZigNodeIndex lhs = data.lhs;
    const ZigNodeIndex rhs = data.rhs;
    Gz block = subBlock(check, g);
    Ri operand_ri = {0};
    if (ri.rl == ZIG_RL_REF)
        operand_ri.rl = ZIG_RL_REF;
    else if (ri.rl == ZIG_RL_REF_CONST)
        operand_ri.rl = ZIG_RL_REF_CONST;
    if (!reachableExpr(check, block, operand_ri, lhs, rhs)) return false;
    Gz else_g = subBlockWithParent(check, block, g.scope);
    int sub = else_g.scope;
    if (payload_token != ZIG_INDEX_NONE) {
        ZigTokenIndex p = payload_token;
        if (sv_eq_cstr(tokenSlice(check, p), "_")) {
            appendTok(check, p, SV_LIT("discard of error capture; omit it instead"), (DiagnosticNotes){0});
        } else {
            if (!detectLocalShadowing(check, g.scope, p, ZIG_ID_CAPTURE)) return false;
            else_g.rscope = openResultScope(check, g, rhs);
            sub = pushLocal(check, else_g, else_g.scope, false, p, ZIG_ID_CAPTURE, false, 0);
        }
    }
    Gz eb = else_g;
    eb.scope = sub;
    ZigSwitchRecord sw;
    if (nodeTag(check, node) == ZIG_NODE_catch_ &&
        zig_check_error_switch(check->tree, check->source, rhs, payload_token, true, &sw)) {
        if (!switchExpr(check, eb, ri, rhs, sw, NON_ERR_PEER, NULL, NULL)) return false;
    } else {
        if (!fullBodyExpr(check, eb, ri, rhs)) return false;
    }
    checkUsed(check, else_g.scope, sub);
    return true;
}

static bool tryExpr(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigNodeIndex operand) {
    if (!check->in_fn) return failNode(check, node, SV_LIT("'try' outside function scope"), (DiagnosticNotes){0});
    if (g.any_defer != ZIG_INDEX_NONE) {
        return failNode(check, node, SV_LIT("'try' not allowed inside defer expression"),
                 (DiagnosticNotes){{noteNode(check, g.any_defer, SV_LIT("defer expression here"))}, 1});
    }
    Ri ori = {0};
    if (ri.rl == ZIG_RL_REF)
        ori.rl = ZIG_RL_REF;
    else if (ri.rl == ZIG_RL_REF_CONST)
        ori.rl = ZIG_RL_REF_CONST;
    if (!expr(check, g, ori, operand)) return false;
    return true;
}

// ---- calls and builtins --------------------------------------------------

static bool callExpr(Checker *check, Gz g, ZigNodeIndex node) {
    ZigNodeIndex buffer[1];
    ZigCallRecord call;
    if (!zig_ast_call_record(check->tree, node, buffer, &call)) return true;
    ZigNodeIndex callee = call.callee;
    if (nodeTag(check, callee) == ZIG_NODE_field_access) {
        if (!expr(check, g, (Ri){ZIG_RL_REF, ZIG_CTX_NONE}, nodeData(check, callee).lhs)) return false;
    } else if (nodeTag(check, callee) != ZIG_NODE_enum_literal) {
        if (!expr(check, g, (Ri){0}, callee)) return false;
    }
    for (size_t i = 0; i < call.params.len; ++i) {
        const ZigNodeIndex p = call.params.items[i];
        if (!expr(check, g, (Ri){0}, p)) return false;
    }
    return true;
}

static bool builtinCall(Checker *check, Gz g, Ri ri, ZigNodeIndex node, ZigNodeSlice params) {
    const StrView name = tokenSlice(check, nodeMainToken(check, node));
    Str error = {0};
    const ZigCheckBuiltinAction action = zig_check_builtin_action(name, params.len, check->in_fn, g.c_import, &error);
    if (action == ZIG_CHECK_BUILTIN_ERROR) {
        appendNode(check, node, str_view(&error), (DiagnosticNotes){0});
        str_free(&error);
        return false;
    }
    str_free(&error);
    switch (action) {
        case ZIG_CHECK_BUILTIN_ERROR: return false;
        case ZIG_CHECK_BUILTIN_IMPORT: {
            const ZigNodeIndex operand = params.items[0];
            if (nodeTag(check, operand) != ZIG_NODE_string_literal)
                return failNode(check, operand, SV_LIT("@import operand must be a string literal"), (DiagnosticNotes){0});
            const ZigTokenIndex token = nodeMainToken(check, operand);
            const char *path_error = zig_check_import_path_error(tokenSlice(check, token));
            if (path_error)
                return failTok(check, token, sv_from_cstr(path_error), (DiagnosticNotes){0});
            return true;
        }
        case ZIG_CHECK_BUILTIN_FIELD:
            if (!expr(check, g, (Ri){ri.rl == ZIG_RL_REF ? ZIG_RL_REF : ZIG_RL_REF_CONST, ZIG_CTX_NONE}, params.items[0])) return false;
            if (!comptimeExpr(check, g, (Ri){0}, params.items[1])) return false;
            return true;
        case ZIG_CHECK_BUILTIN_TYPEOF: {
            Gz ts = subBlock(check, g);
            ts.is_typeof = true;
            for (size_t i = 0; i < params.len; ++i) {
                const ZigNodeIndex p = params.items[i];
                if (!reachableExpr(check, ts, (Ri){0}, p, node)) return false;
            }
            return true;
        }
        case ZIG_CHECK_BUILTIN_C_IMPORT: {
            Gz cs = subBlock(check, g);
            cs.is_comptime = true;
            cs.c_import = true;
            if (!fullBodyExpr(check, cs, (Ri){0}, params.items[0])) return false;
            return true;
        }
        case ZIG_CHECK_BUILTIN_NORMAL:
            for (size_t i = 0; i < params.len; ++i) {
                const ZigNodeIndex p = params.items[i];
                if (!expr(check, g, (Ri){0}, p)) return false;
            }
            return true;
    }
    return true;
}

// ---- expr ----------------------------------------------------------------

static bool expr(Checker *check, Gz g, Ri ri, ZigNodeIndex node) {
    ZigCheckOperands operands;
    if (zig_check_expression_operands(check->tree, check->source, node, ri, &operands)) {
        if (operands.unknown_array_length != ZIG_INDEX_NONE)
            return failNode(check, operands.unknown_array_length, SV_LIT("unable to infer array size"), (DiagnosticNotes){0});
        for (size_t i = 0; i < operands.count; ++i) {
            const ZigCheckOperand operand = operands.items[i];
            switch (operand.mode) {
                case ZIG_CHECK_OPERAND_EXPRESSION: if (!expr(check, g, operand.info, operand.node)) return false; break;
                case ZIG_CHECK_OPERAND_COMPTIME: if (!comptimeExpr(check, g, operand.info, operand.node)) return false; break;
                case ZIG_CHECK_OPERAND_REACHABLE_COMPTIME:
                    if (!reachableExprComptime(check, g, operand.info, operand.node, node, true)) return false;
                    break;
            }
        }
        return true;
    }
    const ZigAstData d = nodeData(check, node);
    switch (nodeTag(check, node)) {
        case ZIG_NODE_assign: return assign(check, g, node);
        case ZIG_NODE_assign_destructure: return assignDestructure(check, g, node);
        case ZIG_NODE_assign_shl:
        case ZIG_NODE_assign_shl_sat:
        case ZIG_NODE_assign_shr:
        case ZIG_NODE_assign_bit_and:
        case ZIG_NODE_assign_bit_or:
        case ZIG_NODE_assign_bit_xor:
        case ZIG_NODE_assign_div:
        case ZIG_NODE_assign_sub:
        case ZIG_NODE_assign_sub_wrap:
        case ZIG_NODE_assign_sub_sat:
        case ZIG_NODE_assign_mod:
        case ZIG_NODE_assign_add:
        case ZIG_NODE_assign_add_wrap:
        case ZIG_NODE_assign_add_sat:
        case ZIG_NODE_assign_mul:
        case ZIG_NODE_assign_mul_wrap:
        case ZIG_NODE_assign_mul_sat: return assignOp(check, g, node);
        case ZIG_NODE_identifier: return identifier(check, g, ri, node, false);
        case ZIG_NODE_asm_simple:
        case ZIG_NODE_asm_: return asmExpr(check, g, node);
        case ZIG_NODE_builtin_call_two:
        case ZIG_NODE_builtin_call_two_comma:
        case ZIG_NODE_builtin_call:
        case ZIG_NODE_builtin_call_comma: {
            ZigNodeIndex buffer[2];
            ZigNodeSlice params;
            if (zig_ast_builtin_parameters(check->tree, node, buffer, &params)) {
                if (!builtinCall(check, g, ri, node, params)) return false;
            }
            return true;
        }
        case ZIG_NODE_call_one:
        case ZIG_NODE_call_one_comma:
        case ZIG_NODE_call:
        case ZIG_NODE_call_comma: return callExpr(check, g, node);
        case ZIG_NODE_return_: return ret(check, g, node);
        case ZIG_NODE_if_simple:
        case ZIG_NODE_if_: {
            ZigIfRecord f;
            if (!zig_ast_if_record(check->tree, node, &f)) return true;
            const ZigFlowTokens tokens = zig_ast_flow_tokens(check->tree, ZIG_INDEX_NONE, f.cond, f.then_expr, f.else_expr, false);
            ZigSwitchRecord sw;
            if (zig_check_error_switch(check->tree, check->source, f.else_expr, tokens.error, false, &sw)) {
                if (!switchExpr(check, g, ri, node, sw, NON_ERR_IF, &f, &tokens)) return false;
            }
            else {
                if (!ifExpr(check, g, ri, f, tokens)) return false;
            }
            return true;
        }
        case ZIG_NODE_while_simple:
        case ZIG_NODE_while_cont:
        case ZIG_NODE_while_: return whileExpr(check, g, ri, node, false);
        case ZIG_NODE_for_simple:
        case ZIG_NODE_for_: return forExpr(check, g, ri, node, false);
        case ZIG_NODE_block_two:
        case ZIG_NODE_block_two_semicolon:
        case ZIG_NODE_block:
        case ZIG_NODE_block_semicolon: {
            ZigNodeIndex buffer[2];
            ZigNodeSlice statements;
            if ((zig_ast_block_statements(check->tree, node, buffer, &statements)) && !blockExpr(check, g, ri, node, statements)) return false;
            return true;
        }
        case ZIG_NODE_catch_: {
            ZigTokenIndex catch_token = nodeMainToken(check, node);
            ZigTokenIndex payload = ZIG_INDEX_NONE;
            if (tokenTag(check, catch_token + 1) == ZIG_TOKEN_pipe) payload = catch_token + 2;
            ZigSwitchRecord sw;
            if (zig_check_error_switch(check->tree, check->source, d.rhs, payload, false, &sw)) {
                if (!switchExpr(check, g, ri, node, sw, NON_ERR_CATCH, NULL, NULL)) return false;
                return true;
            }
            if (!orelseCatchExpr(check, g, ri, node, payload)) return false;
            return true;
        }
        case ZIG_NODE_orelse_: return orelseCatchExpr(check, g, ri, node, ZIG_INDEX_NONE);
        case ZIG_NODE_container_decl:
        case ZIG_NODE_container_decl_trailing:
        case ZIG_NODE_container_decl_arg:
        case ZIG_NODE_container_decl_arg_trailing:
        case ZIG_NODE_container_decl_two:
        case ZIG_NODE_container_decl_two_trailing:
        case ZIG_NODE_tagged_union:
        case ZIG_NODE_tagged_union_trailing:
        case ZIG_NODE_tagged_union_enum_tag:
        case ZIG_NODE_tagged_union_enum_tag_trailing:
        case ZIG_NODE_tagged_union_two:
        case ZIG_NODE_tagged_union_two_trailing: {
            ZigNodeIndex buffer[2];
            ZigContainerRecord container;
            if (zig_ast_container_record(check->tree, node, buffer, false, &container)) {
                if (!containerDecl(check, g, node, container)) return false;
            }
            return true;
        }
        case ZIG_NODE_break_: return branchExpr(check, g, node, false);
        case ZIG_NODE_continue_: return branchExpr(check, g, node, true);
        case ZIG_NODE_error_set_decl:
            return zig_check_error_set(check->tree, check->source, node, &check->res);
        case ZIG_NODE_comptime_: {
            if (g.is_comptime) {
                appendTok(check, nodeMainToken(check, node), SV_LIT("redundant comptime keyword in already comptime scope"), (DiagnosticNotes){0});
            }
            ZigNodeIndex body = d.lhs;
            Ri bri = ri;
            if (nodeTag(check, body) == ZIG_NODE_identifier) {
                if (g.is_comptime) {
                    if (!expr(check, g, ri, body)) return false;
                } else {
                    if (!identifier(check, g, ri, body, true)) return false;
                }
                return true;
            }
            if (!comptimeExpr(check, g, bri, body)) return false;
            return true;
        }
        case ZIG_NODE_switch_:
        case ZIG_NODE_switch_comma: {
            ZigSwitchRecord sw;
            if ((zig_ast_switch_record(check->tree, node, &sw)) && !switchExpr(check, g, ri, node, sw, NON_ERR_NONE, NULL, NULL)) return false;
            return true;
        }
        case ZIG_NODE_suspend_: return fullBodyExpr(check, subBlock(check, g), (Ri){0}, d.lhs);
        case ZIG_NODE_try_: return tryExpr(check, g, ri, node, d.lhs);
        case ZIG_NODE_array_init_one:
        case ZIG_NODE_array_init_one_comma:
        case ZIG_NODE_array_init_dot_two:
        case ZIG_NODE_array_init_dot_two_comma:
        case ZIG_NODE_array_init_dot:
        case ZIG_NODE_array_init_dot_comma:
        case ZIG_NODE_array_init:
        case ZIG_NODE_array_init_comma: {
            ZigNodeIndex buffer[2];
            ZigInitRecord init;
            if (!zig_ast_init_record(check->tree, node, buffer, true, &init)) return true;
            if ((init.type != ZIG_INDEX_NONE) && !arrayInitType(check, g, init.type)) return false;
            for (size_t i = 0; i < init.items.len; ++i) {
                const ZigNodeIndex e = init.items.items[i];
                if (!expr(check, g, (Ri){0}, e)) return false;
            }
            return true;
        }
        case ZIG_NODE_struct_init_one:
        case ZIG_NODE_struct_init_one_comma:
        case ZIG_NODE_struct_init_dot_two:
        case ZIG_NODE_struct_init_dot_two_comma:
        case ZIG_NODE_struct_init_dot:
        case ZIG_NODE_struct_init_dot_comma:
        case ZIG_NODE_struct_init:
        case ZIG_NODE_struct_init_comma: {
            ZigNodeIndex buffer[2];
            ZigInitRecord init;
            if (!zig_ast_init_record(check->tree, node, buffer, false, &init)) return true;
            if ((init.type != ZIG_INDEX_NONE) && !arrayInitType(check, g, init.type)) return false;
            for (size_t i = 0; i < init.items.len; ++i) {
                const ZigNodeIndex e = init.items.items[i];
                if (!expr(check, g, (Ri){0}, e)) return false;
            }
            return true;
        }
        case ZIG_NODE_fn_proto_simple:
        case ZIG_NODE_fn_proto_multi:
        case ZIG_NODE_fn_proto_one:
        case ZIG_NODE_fn_proto: {
            if (!fnProtoExpr(check, g, node)) return false;
            return true;
        }
        default: return true;
    }
}

// `[_]T{...}` / `T{...}`: the type, with `[_]` allowed.
static bool arrayInitType(Checker *check, Gz g, ZigNodeIndex type_node) {
    ZigArrayTypeRecord array;
    if (zig_ast_array_type_record(check->tree, type_node, &array)) {
        ZigNodeIndex len = array.count;
        if (!(nodeTag(check, len) == ZIG_NODE_identifier && sv_eq_cstr(tokenSlice(check, nodeMainToken(check, len)), "_"))) {
            if (!comptimeExpr(check, g, (Ri){0}, len)) return false;
        }
        if (!typeExpr(check, g, array.element)) return false;
        if ((array.sentinel != ZIG_INDEX_NONE) && !comptimeExpr(check, g, (Ri){0}, array.sentinel)) return false;
        return true;
    }
    if (!typeExpr(check, g, type_node)) return false;
    return true;
}

static bool asmExpr(Checker *check, Gz g, ZigNodeIndex node) {
    ZigAsmRecord assembly;
    if (!zig_ast_asm_record(check->tree, node, &assembly)) return true;
    if (!comptimeExpr(check, g, (Ri){0}, assembly.template_expr)) return false;
    const size_t outputs = zig_ast_asm_outputs(check->tree, assembly.items);
    for (size_t i = 0; i < outputs; ++i) {
        const ZigNodeIndex out = assembly.items.items[i];
        ZigTokenIndex symbolic_name = nodeMainToken(check, out);
        bool has_arrow = tokenTag(check, symbolic_name + 4) == ZIG_TOKEN_arrow;
        if (has_arrow) {
            const ZigNodeIndex ty = nodeData(check, out).lhs;
            if (ty != ZIG_INDEX_NONE && !typeExpr(check, g, ty)) return false;
        } else {
            if (!localVarRef(check, g, (Ri){ZIG_RL_REF, ZIG_CTX_NONE}, node, symbolic_name + 4)) return false;
        }
    }
    for (size_t i = outputs; i < assembly.items.len; ++i) {
        const ZigNodeIndex in = assembly.items.items[i];
        if (!expr(check, g, (Ri){0}, nodeData(check, in).lhs)) return false;
    }
    if ((assembly.clobbers != ZIG_INDEX_NONE) && !comptimeExpr(check, g, (Ri){0}, assembly.clobbers)) return false;
    return true;
}

static bool checkDeclaration(Checker *check, ZigCheckDeclValidation validation) {
    if (!validation.error) return true;
    if (validation.error_is_token) return failTok(check, validation.error_index, sv_from_cstr(validation.error), (DiagnosticNotes){0});
    return failNode(check, validation.error_index, sv_from_cstr(validation.error), (DiagnosticNotes){0});
}

static bool fnProtoExpr(Checker *check, Gz g, ZigNodeIndex node) {
    if (!checkDeclaration(check, zig_check_function_declaration(check->tree, check->source, node, true, false))) return false;
    ZigNodeIndex buffer[1];
    ZigFnRecord function;
    if ((zig_ast_fn_record(check->tree, node, buffer, &function)) && !fnProtoExprInner(check, g, function)) return false;
    return true;
}

static bool fnProtoExprInner(Checker *check, Gz g, ZigFnRecord function) {
    Gz b = subBlock(check, g);
    b.scope = g.scope;
    ZigParameterIterator iterator = zig_check_parameters(check->tree, &function);
    for (;;) {
        const ZigCheckParameter param = zig_check_parameter_next(&iterator, check->source, false);
        if (param.kind == ZIG_CHECK_PARAM_END) break;
        Gz pg = b;
        pg.is_comptime = true;
        if (!fullBodyExpr(check, pg, (Ri){0}, param.type)) return false;
    }
    Gz c = b;
    c.is_comptime = true;
    if ((function.callconv != ZIG_INDEX_NONE) && !comptimeExpr(check, c, (Ri){0}, function.callconv)) return false;
    if (!comptimeExpr(check, c, (Ri){0}, function.result)) return false;
    return true;
}

// ---- declarations --------------------------------------------------------

static bool containerDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd) {
    bool prev_in_fn = check->in_fn;
    check->in_fn = false;
    bool ok = true;
    switch (zig_check_container_kind(check->tree, cd.token)) {
        case ZIG_CHECK_CONTAINER_STRUCT: ok = structDecl(check, g, node, cd, false); break;
        case ZIG_CHECK_CONTAINER_UNION: ok = unionDecl(check, g, node, cd); break;
        case ZIG_CHECK_CONTAINER_ENUM: ok = enumDecl(check, g, node, cd); break;
        case ZIG_CHECK_CONTAINER_OPAQUE: ok = opaqueDecl(check, g, node, cd); break;
        default: break;
    }
    check->in_fn = prev_in_fn;
    return ok;
}

// Scope.Namespace + scanContainer. Returns the namespace scope.
static Gz openNamespace(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd, ZigCheckContainerKind kind, bool is_root) {
    S ns = zig_check_scope_make();
    ns.kind = ZIG_SCOPE_NS;
    ns.parent = g.scope;
    ns.node = node;
    Gz n = g;
    n.scope = push(check, &ns);
    n.is_comptime = true;
    n.is_typeof = false;
    n.any_defer = ZIG_INDEX_NONE;
    n.rscope = zig_check_result_ast_scope(&check->res, check->tree, check->source, g.rscope, node, true, is_root);
    if (!zig_check_scan_namespace(check->tree, check->source, cd.members, kind, &check->scopes, n.scope, n.rscope, &check->res)) {
        n.scope = -1;
        return n;
    }
    // The block_scope (a GenZir) sits on the namespace.
    Gz b = subBlock(check, n);
    return b;
}

// containerMember: a declaration, its errors contained.
// Reports whether the member is a field.
static bool containerMember(Checker *check, Gz g, ZigNodeIndex m) {
    switch (zig_check_container_member(check->tree, m, ZIG_CHECK_CONTAINER_UNKNOWN).kind) {
        case ZIG_CHECK_MEMBER_FIELD: return true;
        case ZIG_CHECK_MEMBER_FUNCTION: {
            const ZigNodeIndex body = nodeTag(check, m) == ZIG_NODE_fn_decl ? nodeData(check, m).rhs : ZIG_INDEX_NONE;
            (void)fnDecl(check, g, m, body);
            return false;
        }
        case ZIG_CHECK_MEMBER_VARIABLE:
            (void)globalVarDecl(check, g, m);
            return false;
        case ZIG_CHECK_MEMBER_COMPTIME: {
            Gz c = subBlock(check, g);
            c.is_comptime = true;
            c.any_defer = ZIG_INDEX_NONE;
            (void)fullBodyExpr(check, c, (Ri){0}, nodeData(check, m).lhs);
            return false;
        }
        case ZIG_CHECK_MEMBER_TEST:
            (void)testDecl(check, g, m);
            return false;
        default: return false;
    }
}

static bool checkField(Checker *check, Gz g, ZigNodeIndex member, ZigCheckFieldKind kind, ZigTokenTag layout,
                bool tagged, ZigNodeIndex container) {
    const ZigCheckFieldValidation validation = zig_check_container_field(check->tree, member, kind, layout, tagged);
    if ((validation.type != ZIG_INDEX_NONE) && !typeExpr(check, g, validation.type)) return false;
    for (size_t i = 0; i < validation.checks.operand_count; ++i)
        { if (!expr(check, g, (Ri){0}, validation.checks.operands[i])) return false; }
    if (validation.suggest_tagged_union)
        return failNode(check, validation.checks.error_index, sv_from_cstr(validation.checks.error),
                 (DiagnosticNotes){{noteNode(check, container, SV_LIT("consider 'union(enum)' here to make it a tagged union"))}, 1});
    if (!checkDeclaration(check, validation.checks)) return false;
    return true;
}

static ZigTokenTag containerLayout(Checker *check, ZigContainerRecord cd) {
    const ZigTokenIndex token = zig_ast_container_layout(check->tree, cd.token);
    return token == ZIG_INDEX_NONE ? ZIG_TOKEN_invalid : check->tree.tokens[token].tag;
}

static bool structDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd, bool is_root) {
    const ZigNodeSlice members = cd.members;
    if (!is_root) {
        const ZigNodeIndex tuple = zig_check_first_tuple_field(check->tree, members);
        if (tuple != ZIG_INDEX_NONE) {
            if (!tupleDecl(check, g, node, cd, tuple)) return false;
            return true;
        }
    }
    Gz b = openNamespace(check, g, node, cd, ZIG_CHECK_CONTAINER_STRUCT, is_root);
    if (b.scope < 0) return false;
    const ZigTokenTag layout = is_root ? ZIG_TOKEN_invalid : containerLayout(check, cd);
    if (cd.arg != ZIG_INDEX_NONE) {
        if (layout != ZIG_TOKEN_keyword_packed)
            return failNode(check, cd.arg, SV_LIT("non-packed struct does not support backing integer type"), (DiagnosticNotes){0});
        if (!typeExpr(check, b, cd.arg)) return false;
    }
    for (size_t i = 0; i < members.len; ++i) {
        const ZigNodeIndex m = members.items[i];
        if ((containerMember(check, b, m)) && !checkField(check, b, m, ZIG_CHECK_FIELD_STRUCT, layout, false, ZIG_INDEX_NONE)) return false;
    }
    return true;
}

static bool tupleDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd, ZigNodeIndex tuple_member) {
    const ZigTokenTag layout = containerLayout(check, cd);
    if (layout == ZIG_TOKEN_keyword_extern) return failNode(check, node, SV_LIT("extern tuples are not supported"), (DiagnosticNotes){0});
    if (layout == ZIG_TOKEN_keyword_packed) return failNode(check, node, SV_LIT("packed tuples are not supported"), (DiagnosticNotes){0});
    if (cd.arg != ZIG_INDEX_NONE) return failNode(check, cd.arg, SV_LIT("tuple does not support backing integer type"), (DiagnosticNotes){0});
    Gz b = g;
    b.is_comptime = true;
    for (size_t i = 0; i < cd.members.len; ++i) {
        const ZigNodeIndex m = cd.members.items[i];
        ZigFieldRecord field;
        if (!zig_ast_field_record(check->tree, m, &field))
            return failNode(check, m, SV_LIT("tuple declarations are not allowed"), (DiagnosticNotes){{noteNode(check, tuple_member, SV_LIT("tuple field here"))}, 1});
        if (!checkField(check, b, m, ZIG_CHECK_FIELD_TUPLE, layout, false, ZIG_INDEX_NONE)) return false;
    }
    return true;
}

static bool unionDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd) {
    Gz b = openNamespace(check, g, node, cd, ZIG_CHECK_CONTAINER_UNION, false);
    if (b.scope < 0) return false;
    if ((cd.arg != ZIG_INDEX_NONE) && !typeExpr(check, b, cd.arg)) return false;
    const ZigTokenTag layout = containerLayout(check, cd);
    const bool tagged = cd.arg != ZIG_INDEX_NONE || cd.enum_token != ZIG_INDEX_NONE;
    for (size_t i = 0; i < cd.members.len; ++i) {
        const ZigNodeIndex m = cd.members.items[i];
        if ((containerMember(check, b, m)) && !checkField(check, b, m, ZIG_CHECK_FIELD_UNION, layout, tagged, ZIG_INDEX_NONE)) return false;
    }
    return true;
}

static bool enumDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd) {
    const ZigTokenIndex layout = zig_ast_container_layout(check->tree, cd.token);
    if (layout != ZIG_INDEX_NONE) {
        return failTok(check, layout,
                SV_LIT("enums do not support 'packed' or 'extern'; instead provide an explicit integer tag type"), (DiagnosticNotes){0});
    }
    Gz b = openNamespace(check, g, node, cd, ZIG_CHECK_CONTAINER_ENUM, false);
    if (b.scope < 0) return false;
    if ((cd.arg != ZIG_INDEX_NONE) && !typeExpr(check, b, cd.arg)) return false;
    for (size_t i = 0; i < cd.members.len; ++i) {
        const ZigNodeIndex m = cd.members.items[i];
        if ((containerMember(check, b, m)) && !checkField(check, b, m, ZIG_CHECK_FIELD_ENUM, ZIG_TOKEN_invalid, false, node)) return false;
    }
    return true;
}

static bool opaqueDecl(Checker *check, Gz g, ZigNodeIndex node, ZigContainerRecord cd) {
    Gz b = openNamespace(check, g, node, cd, ZIG_CHECK_CONTAINER_OPAQUE, false);
    if (b.scope < 0) return false;
    const ZigTokenIndex layout = zig_ast_container_layout(check->tree, cd.token);
    if (layout != ZIG_INDEX_NONE)
        return failTok(check, layout, SV_LIT("opaque types do not support 'packed' or 'extern'"), (DiagnosticNotes){0});
    for (size_t i = 0; i < cd.members.len; ++i) {
        const ZigNodeIndex m = cd.members.items[i];
        if (containerMember(check, b, m)) return failNode(check, m, SV_LIT("opaque types cannot have fields"), (DiagnosticNotes){0});
    }
    return true;
}

static bool globalVarDecl(Checker *check, Gz g, ZigNodeIndex node) {
    const ZigCheckDeclValidation validation = zig_check_global_declaration(check->tree, check->source, node);
    if (!checkDeclaration(check, validation)) return false;
    Gz c = subBlock(check, g);
    c.is_comptime = true;
    for (size_t i = 0; i < validation.operand_count; ++i) { if (!expr(check, c, (Ri){0}, validation.operands[i])) return false; }
    return true;
}

static bool testDecl(Checker *check, Gz g, ZigNodeIndex node) {
    const ZigNodeIndex body = nodeData(check, node).rhs;
    ZigTokenIndex tn = nodeMainToken(check, node) + 1;
    if (tokenTag(check, tn) == ZIG_TOKEN_string_literal) {
        const char *error = zig_check_test_name_error(zig_ast_token_slice(check->source, check->tree, tn));
        if (error)
            return failTok(check, tn, sv_from_cstr(error), (DiagnosticNotes){0});
    } else if (tokenTag(check, tn) == ZIG_TOKEN_identifier) {
        StrView raw = tokenSlice(check, tn);
        if (sv_eq_cstr(raw, "_")) return failTok(check, tn, SV_LIT("'_' used as an identifier without @\"_\" syntax"), (DiagnosticNotes){0});
        if (raw.ptr[0] != '@' && zig_check_is_primitive(raw)) return failTok(check, tn, SV_LIT("cannot test a primitive"), (DiagnosticNotes){0});
        StrView name = identName(check, tn);
        const ZigCheckResolution resolved = zig_check_scope_resolve(&check->scopes, &check->res, g.scope, name, tn, (Ri){0}, false, true);
        switch (resolved.kind) {
            case ZIG_RESOLVE_UNDECLARED:
                return failTok(check, tn, messageText(check, SV_LIT("use of undeclared identifier '"), name, SV_LIT("'")), (DiagnosticNotes){0});
            case ZIG_RESOLVE_AMBIGUOUS:
                return failTok(check, tn, SV_LIT("ambiguous reference"),
                        (DiagnosticNotes){{noteNode(check, resolved.first, SV_LIT("declared here")), noteNode(check, resolved.second, SV_LIT("also declared here"))}, 2});
            case ZIG_RESOLVE_TEST_LOCAL: {
                const char *category = zig_check_id_category_name(resolved.category);
                return failTok(check, tn, messageText(check, SV_LIT("cannot test a "), sv_from_cstr(category)),
                        (DiagnosticNotes){{noteTok(check, resolved.first, messageText(check, sv_from_cstr(category), SV_LIT(" declared here")))}, 1});
            }
            case ZIG_RESOLVE_MUTABLE_CAPTURE:
            case ZIG_RESOLVE_EXPIRED_ADDRESS:
            case ZIG_RESOLVE_OK: break;
        }
    }
    bool prev = check->in_fn;
    check->in_fn = true;
    Gz f = subBlock(check, g);
    f.is_comptime = false;
    f.any_defer = ZIG_INDEX_NONE;
    f.rscope = openResultScope(check, g, node);
    const bool ok = fullBodyExpr(check, f, (Ri){0}, body);
    check->in_fn = prev;
    return ok;
}

static bool fnDecl(Checker *check, Gz g, ZigNodeIndex decl_node, ZigNodeIndex body) {
    ZigNodeIndex buffer[1];
    ZigFnRecord function;
    if (!zig_ast_fn_record(check->tree, decl_node, buffer, &function)) return true;
    const ZigCheckDeclValidation validation = zig_check_function_declaration(check->tree, check->source, decl_node, false, body != ZIG_INDEX_NONE);
    if (!checkDeclaration(check, validation)) return false;
    Gz type_gz = subBlock(check, g);
    type_gz.is_comptime = true;
    type_gz.scope = g.scope;
    if ((validation.is_extern) && !fnProtoExprInner(check, type_gz, function)) return false;
    for (size_t i = 0; i < validation.operand_count; ++i) { if (!expr(check, type_gz, (Ri){0}, validation.operands[i])) return false; }
    if ((!validation.is_extern) && !fnDeclInner(check, type_gz, decl_node, body, function)) return false;
    return true;
}

static bool fnDeclInner(Checker *check, Gz g, ZigNodeIndex decl_node, ZigNodeIndex body_node, ZigFnRecord function) {
    Gz decl = subBlock(check, g);
    decl.is_comptime = true;
    decl.rscope = openResultScope(check, g, decl_node);
    int params_scope = decl.scope;
    ZigParameterIterator iterator = zig_check_parameters(check->tree, &function);
    for (;;) {
        const ZigCheckParameter param = zig_check_parameter_next(&iterator, check->source, true);
        if (param.kind == ZIG_CHECK_PARAM_END) break;
        if (param.kind == ZIG_CHECK_PARAM_MISSING_TOKEN) return failTok(check, param.error_index, SV_LIT("missing parameter name"), (DiagnosticNotes){0});
        if (param.kind == ZIG_CHECK_PARAM_MISSING_NODE) return failNode(check, param.error_index, SV_LIT("missing parameter name"), (DiagnosticNotes){0});
        if (param.kind == ZIG_CHECK_PARAM_AMBIGUOUS) {
            const ZigNodeIndex type = param.error_index;
            const StrView ident = tokenSlice(check, nodeMainToken(check, type));
            return failNode(check, type, SV_LIT("missing parameter name or type"),
                     (DiagnosticNotes){{noteNode(check, type, messageText(check, SV_LIT("if this is a name, annotate its type: '"), ident, SV_LIT(": T'"))),
                      noteNode(check, type, messageText(check, SV_LIT("if this is a type, give it a name: 'name: "), ident, SV_LIT("'")))}, 2});
        }
        if ((param.name != ZIG_INDEX_NONE) && !detectLocalShadowing(check, params_scope, param.name, ZIG_ID_FUNCTION_PARAMETER)) return false;
        if (param.type != ZIG_INDEX_NONE) {
            Gz pg = subBlock(check, decl);
            pg.scope = params_scope;
            if (!fullBodyExpr(check, pg, (Ri){0}, param.type)) return false;
        }
        if (param.name != ZIG_INDEX_NONE)
            params_scope = pushLocal(check, decl, params_scope, false, param.name, ZIG_ID_FUNCTION_PARAMETER, false, 0);
    }
    Gz ret_gz = subBlockWithParent(check, decl, params_scope);
    ret_gz.scope = params_scope;
    if (!fullBodyExpr(check, ret_gz, (Ri){0}, function.result)) return false;
    if (function.callconv != ZIG_INDEX_NONE) {
        Gz cc = subBlock(check, decl);
        cc.scope = g.scope;
        if (!expr(check, cc, (Ri){0}, function.callconv)) return false;
    }
    bool prev = check->in_fn;
    check->in_fn = true;
    Gz body = subBlockWithParent(check, decl, params_scope);
    body.is_comptime = false;
    body.any_defer = ZIG_INDEX_NONE;
    const bool ok = fullBodyExpr(check, body, (Ri){0}, body_node);
    if (ok) checkUsed(check, decl.scope, params_scope);
    check->in_fn = prev;
    return ok;
}

ZigCheckResult zig_check_run(ZigAstView tree, StrView source, bool zon) {
    Checker check = {.tree = tree, .source = source, .zon = zon};
    ZigCheckResult result = run(&check);
    arena_free(&check.text_arena);
    zig_check_scope_stack_free(&check.scopes);
    return result;
}
