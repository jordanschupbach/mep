// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
static bool expr_requires_semi_to_be_stmt(const Expr * expr);
static const Ty * path_return_type(const Path * path);
static bool type_trailing_braced_mac_call(const Ty * ty,Span * out);
static bool expr_trailing_brace(const Expr * expr,Span * out);
static bool expr_requires_semi_to_be_stmt(const Expr * expr){
    bool braced_macro=expr->kind == RUST_AST_EXPR_MacCall && expr->mac && expr->mac->args.delim == DelimKind_Brace;
    return rust_ast_expr_requires_semi(((RustAstExprKind)expr->kind),braced_macro);
}
static const Ty * path_return_type(const Path * path){
    if (path == NULL || (!path->segments.len)) return NULL;
    const GenericArgs * args=path->segments.items[path->segments.len-1].args;
    if (args == NULL) return NULL;
    if (args->kind != GenericArgs_Parenthesized) return NULL;
    return args->output.ty;
}
static bool type_trailing_braced_mac_call(const Ty * ty,Span * out){
    for (;;) {
        if (ty == NULL) return false;
        switch (ty->kind) {
        case RUST_AST_TY_MacCall:
            if (ty->mac != NULL && ty->mac->args.delim == DelimKind_Brace) {
                (*out) = ty->span;
                return true;
            }
            return false;
        case RUST_AST_TY_Ptr:
        case RUST_AST_TY_Ref:
        case RUST_AST_TY_PinnedRef:
        case RUST_AST_TY_UnsafeBinder: ty = ty->inner; break;
        case RUST_AST_TY_FnPtr:
            if (ty->fn_ptr == NULL || ty->fn_ptr->decl == NULL || ty->fn_ptr->decl->output.ty == NULL)
                return false;
            ty = ty->fn_ptr->decl->output.ty;
            break;
        case RUST_AST_TY_Path: {
            const Ty * t=path_return_type(ty->path);
            if (t == NULL) return false;
            ty = t;
            break;
        }
        case RUST_AST_TY_TraitObject:
        case RUST_AST_TY_ImplTrait: {
            if ((!ty->bounds.len) || ty->bounds.items[ty->bounds.len-1].kind != GenericBound_Trait) return false;
            const Ty * t=path_return_type(ty->bounds.items[ty->bounds.len-1].trait.trait_ref);
            if (t == NULL) return false;
            ty = t;
            break;
        }
        default: return false;
        }
    }
}
static bool expr_trailing_brace(const Expr * expr,Span * out){
    for (;;) {
        if (expr == NULL) return false;
        switch (expr->kind) {
        case RUST_AST_EXPR_AddrOf:
        case RUST_AST_EXPR_Unary:
        case RUST_AST_EXPR_Move:
        case RUST_AST_EXPR_Become:
        case RUST_AST_EXPR_Let: expr = expr->lhs; break;
        case RUST_AST_EXPR_Assign:
        case RUST_AST_EXPR_AssignOp:
        case RUST_AST_EXPR_Binary: expr = expr->rhs; break;
        case RUST_AST_EXPR_Break:
        case RUST_AST_EXPR_Ret:
        case RUST_AST_EXPR_Yeet:
        case RUST_AST_EXPR_Yield:
            if (expr->lhs == NULL) return false;
            expr = expr->lhs;
            break;
        case RUST_AST_EXPR_Range:
            if (expr->rhs == NULL) return false;
            expr = expr->rhs;
            break;
        case RUST_AST_EXPR_Closure:
            if (expr->closure == NULL) return false;
            expr = expr->closure->body;
            break;
        case RUST_AST_EXPR_Gen:
        case RUST_AST_EXPR_Block:
        case RUST_AST_EXPR_ForLoop:
        case RUST_AST_EXPR_If:
        case RUST_AST_EXPR_Loop:
        case RUST_AST_EXPR_Match:
        case RUST_AST_EXPR_Struct:
        case RUST_AST_EXPR_TryBlock:
        case RUST_AST_EXPR_While:
        case RUST_AST_EXPR_ConstBlock: (*out) = expr->span; return true;
        case RUST_AST_EXPR_Cast: return type_trailing_braced_mac_call(expr->ty,out);
        case RUST_AST_EXPR_MacCall:
            if (expr->mac != NULL && expr->mac->args.delim == DelimKind_Brace) {
                (*out) = expr->span;
                return true;
            }
            return false;
        default: return false;
        }
    }
}
Stmt * rp_parse_stmt(Parser *self,ForceCollect force_collect){
    {{
        {Stmt * parsed_value=rp_parse_stmt_without_recovery(self,false,force_collect,false);if(self->failed)goto recover_1;return parsed_value;}
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
        rp_emit_err(self,e);
        rp_recover_stmt_(self,SemiColonMode_Break,BlockMode_Ignore);
        return NULL;
    }done_1:;}
}
Stmt * rp_parse_stmt_without_recovery(Parser *self,bool capture_semi,ForceCollect force_collect,bool force_full_expr){
    (void)capture_semi;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    Span lo=self->st_.token.span;

    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Mut) && rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Let},1})) {
        rp_bump(self);if(self->failed)return NULL;
        Span mut_let_span=span_to(lo,self->st_.token.span);
        rp_emit(self,SV_LIT("invalid variable declaration"),mut_let_span);
    }

    Stmt * stmt=NULL;
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Super) && rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Let},1})) {
        Span super_span=self->st_.token.span;
        rp_expect_keyword(self,KW(Super));if(self->failed)return NULL;
        rp_expect_keyword(self,KW(Let));if(self->failed)return NULL;
        Local * local=rp_parse_local(self,(OptSpan){true,super_span},attrs.attrs);if(self->failed)return NULL;
        stmt = rp_mk_stmt(self,span_to(lo,self->st_.prev_token.span),RUST_AST_STMT_Let);
        stmt->local = local;
    } else if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Let)) {
        rp_expect_keyword(self,KW(Let));if(self->failed)return NULL;
        Local * local=rp_parse_local(self,(OptSpan){0},attrs.attrs);if(self->failed)return NULL;
        stmt = rp_mk_stmt(self,span_to(lo,self->st_.prev_token.span),RUST_AST_STMT_Let);
        stmt->local = local;
    } else if (rp_is_kw_followed_by_ident(self,RUST_KW_Mut) && rp_may_recover(self)) {
        stmt = rp_recover_stmt_local_after_let(self,lo,attrs);if(self->failed)return NULL;
    } else if (rp_is_kw_followed_by_ident(self,RUST_KW_Auto) && rp_may_recover(self)) {
        rp_bump(self);if(self->failed)return NULL;  // `auto`
        stmt = rp_recover_stmt_local_after_let(self,lo,attrs);if(self->failed)return NULL;
    } else if (rp_tok_is_ident_named(self,self->st_.token,SV_LIT("var")) && !self->st_.token.raw &&
               (rp_tok_is_non_reserved_ident(self,rp_look_ahead_tok(self,1))) && rp_may_recover(self)) {
        rp_bump(self);if(self->failed)return NULL;  // `var`
        stmt = rp_recover_stmt_local_after_let(self,lo,attrs);if(self->failed)return NULL;
    } else if (rp_check_path(self) && !rp_tok_is_qpath_start(self,self->st_.token) && !rp_is_path_start_item(self) && !rp_is_builtin(self)) {
        // We have avoided contextual keywords like `union`, items with `crate` visibility,
        // or `auto trait` items. We aim to parse an arbitrary path `a::b` but not something
        // that starts like a path (1 token), but it fact not a path.
        // Also, we avoid stealing syntax from `parse_item_`.
        //
        // `UsePreAttrPos::Yes` here means the attribute belongs unconditionally to the
        // expression, not the statement.
        // suggest_add_missing_let_for_stmt only adds a suggestion (and restores its snapshot).
        stmt = rp_parse_stmt_path_start(self,lo,attrs);if(self->failed)return NULL;
    } else {
        Item * item=rp_parse_item_common(self,attrs,false,true,(FnParseMode){.req_name=ReqName_Always,.context=FnContext_Free,.req_body=true},force_collect,AllowConstBlockItems_No);if(self->failed)return NULL;
        if (item != NULL) {
            // FIXME: Bad copy of attrs
            stmt = rp_mk_stmt(self,span_to(lo,item->span),RUST_AST_STMT_Item);
            stmt->item = item;
        } else {bool condition_1=(rp_eat(self,EXP(Semi)));if(self->failed)return NULL;if (condition_1) {
            // Do not attempt to parse an expression if we're done here.
            rp_error_outer_attrs(self,attrs);
            stmt = rp_mk_stmt(self,lo,RUST_AST_STMT_Empty);
        } else if (self->st_.token.kind != RUST_TOK_CloseBrace) {
            // Remainder are line-expr stmts. This is similar to the `parse_stmt_path_start` case
            // above.
            Restrictions restrictions=force_full_expr ? R_EMPTY : R_STMT_EXPR;
            Expr * e=rp_parse_expr_res(self,restrictions,attrs).first;if(self->failed)return NULL;
            {bool condition_2=(e->kind == RUST_AST_EXPR_Assign && rp_eat_keyword(self,KW(Else)));if(self->failed)return NULL;if (condition_2) {
                Block * bl=rp_parse_block(self);if(self->failed)return NULL;
                // Not `emit_err`: `<assignment> ... else { ... }` is not allowed.
                rp_emit(self,SV_LIT("<assignment> ... else { ... } is not allowed"),span_to(e->span,bl->span));
            }}
            stmt = rp_mk_stmt(self,span_to(lo,e->span),RUST_AST_STMT_Expr);
            stmt->expr = e;
        } else {
            rp_error_outer_attrs(self,attrs);
            return NULL;
        }}
    }
    // Steals (and so emits now) the expression-in-pattern errors stashed
    // while parsing this statement's patterns.
    rp_maybe_augment_stashed_expr_in_pats_with_suggestions(self,stmt);
    return stmt;
}
static Expr * rp_parse_stmt_path_start_part(Parser *self,AttrWrapper *capture_attrs,Expr * *capture_expr,Span *capture_lo){ return rp_parse_expr_dot_or_call_with(self,capture_attrs->attrs,(*capture_expr),(*capture_lo)); }
static Expr * rp_parse_stmt_path_start_part_restricted(Parser *self,Restrictions mode,AttrWrapper *capture_attrs,Expr * *capture_expr,Span *capture_lo){Restrictions saved=self->st_.restrictions;self->st_.restrictions=mode;Expr * result=rp_parse_stmt_path_start_part(self,capture_attrs,capture_expr,capture_lo);self->st_.restrictions=saved;return result;}
static ExprPtrboolPair rp_parse_stmt_path_start_part_2(Parser *self,Expr * *capture_expr){ return rp_parse_expr_assoc_rest_with(self,prec_bound_unbounded(),true,(*capture_expr)); }
static ExprPtrboolPair rp_parse_stmt_path_start_part_2_restricted(Parser *self,Restrictions mode,Expr * *capture_expr){Restrictions saved=self->st_.restrictions;self->st_.restrictions=mode;ExprPtrboolPair result=rp_parse_stmt_path_start_part_2(self,capture_expr);self->st_.restrictions=saved;return result;}
Stmt * rp_parse_stmt_path_start(Parser *self,Span lo,AttrWrapper attrs){
    Path * path=rp_parse_path(self,PathStyle_Expr);if(self->failed)return NULL;

    {bool condition_1=(rp_eat(self,EXP(Bang)));if(self->failed)return NULL;if (condition_1) return rp_parse_stmt_mac(self,lo,attrs.attrs,path);}

    Expr * expr=NULL;
    {bool condition_2=(rp_eat(self,EXP(OpenBrace)));if(self->failed)return NULL;if (condition_2) {
        expr = rp_parse_expr_struct(self,NULL,path,true);if(self->failed)return NULL;
    } else {
        Span hi=self->st_.prev_token.span;
        expr = rp_mk_expr(self,span_to(lo,hi),RUST_AST_EXPR_Path);
        expr->path = path;
    }}

    expr = rp_parse_stmt_path_start_part_restricted(self,R_STMT_EXPR,&attrs,&expr,&lo);if(self->failed)return NULL;

    // `parse_expr_assoc_rest_with` doesn't take `attrs` (they're attached to the lhs).
    Expr * e=rp_parse_stmt_path_start_part_2_restricted(self,R_STMT_EXPR,&expr).first;if(self->failed)return NULL;
    Stmt * s=rp_mk_stmt(self,span_to(lo,self->st_.prev_token.span),RUST_AST_STMT_Expr);
    s->expr = e;
    return s;
}
Stmt * rp_parse_stmt_mac(Parser *self,Span lo,AttrVec attrs,Path * path){
    DelimArgs args=rp_parse_delim_args(self);if(self->failed)return NULL;
    Span hi=self->st_.prev_token.span;

    MacStmtStyle style=args.delim == DelimKind_Brace ? MacStmtStyle_Braces : MacStmtStyle_NoBraces;

    MacCall * mac=rust_copy(self->arena_,&(MacCall){0},sizeof(MacCall));
    mac->path = path;
    mac->args = args;

    Stmt * s=NULL;
    if ((style == MacStmtStyle_Braces && self->st_.token.kind != RUST_TOK_Dot && self->st_.token.kind != RUST_TOK_Question) ||
        self->st_.token.kind == RUST_TOK_Semi || self->st_.token.kind == RUST_TOK_Eof) {
        s = rp_mk_stmt(self,span_to(lo,hi),RUST_AST_STMT_MacCall);
        MacCallStmt * m=rust_copy(self->arena_,&(MacCallStmt)INIT_MacCallStmt,sizeof(MacCallStmt));
        m->mac = mac;
        m->style = style;
        m->attrs = attrs;
        s->mac = m;
    } else {
        // Since none of the above applied, this is an expression statement macro.
        Expr * e=rp_mk_expr(self,span_to(lo,hi),RUST_AST_EXPR_MacCall);
        e->mac = mac;
        e = rp_maybe_recover_from_bad_qpath_mac_expr(self,e);if(self->failed)return NULL;
        e = rp_parse_expr_dot_or_call_with(self,attrs,e,lo);if(self->failed)return NULL;
        e = rp_parse_expr_assoc_rest_with(self,prec_bound_unbounded(),false,e).first;if(self->failed)return NULL;
        s = rp_mk_stmt(self,span_to(lo,hi),RUST_AST_STMT_Expr);
        s->expr = e;
    }
    return s;
}
Expr * rp_maybe_recover_from_bad_qpath_mac_expr(Parser *self,Expr * base){
    if (!(rp_may_recover(self) && self->st_.token.kind == RUST_TOK_PathSep)) return base;
    // recover_from_bad_qpath -> maybe_recover_from_bad_qpath_stage_2
    Span ty_span=base->span;
    Ty * ty=rp_mk_ty(self,ty_span,RUST_AST_TY_MacCall);
    ty->mac = base->mac;
    rp_expect(self,EXP(PathSep));if(self->failed)return NULL;
    Path * path=rp_mk_path(self,(Span){0});
    rp_parse_path_segments(self,&path->segments,PathStyle_Expr,NULL);if(self->failed)return NULL;
    path->span = span_to(ty_span,self->st_.prev_token.span);
    rp_emit(self,SV_LIT("missing angle brackets in associated item path"),ty_span);
    QSelf * qself=rust_copy(self->arena_,&(QSelf){0},sizeof(QSelf));
    qself->ty = ty;
    qself->path_span = span_shrink_to_hi(ty_span);
    qself->position = 0;
    Expr * e=rp_mk_expr(self,path->span,RUST_AST_EXPR_Path);
    e->qself = qself;
    e->path = path;
    return e;
}
void rp_error_outer_attrs(Parser *self,AttrWrapper attrs){
    if (attr_wrapper_is_empty(&attrs)) return;
    Attribute last=attrs.attrs.items[attrs.attrs.len-1];
    if (last.is_doc_comment) {
        rp_emit(self,SV_LIT("found a documentation comment that doesn't document anything"),last.span);
    } else {
        for(size_t item1=0;item1<attrs.attrs.len;++item1){Attribute a=attrs.attrs.items[item1];{
            if (a.style == AttrStyle_Outer) {
                rp_emit(self,SV_LIT("expected statement after outer attribute"),last.span);
                break;
            }
        }}
    }
}
Stmt * rp_recover_stmt_local_after_let(Parser *self,Span lo,AttrWrapper attrs){
    Local * local=rp_parse_local(self,(OptSpan){0},attrs.attrs);if(self->failed)return NULL;
    Stmt * stmt=rp_mk_stmt(self,span_to(lo,self->st_.prev_token.span),RUST_AST_STMT_Let);
    stmt->local = local;
    rp_emit(self,SV_LIT("invalid variable declaration"),lo);
    return stmt;
}
Local * rp_parse_local(Parser *self,OptSpan super_,AttrVec attrs){
    Span lo=super_.has ? super_.span : self->st_.prev_token.span;

    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Const) && (rp_tok_is_ident(self,rp_look_ahead_tok(self,1)))) {
        rp_emit(self,SV_LIT("`const` and `let` are mutually exclusive"),span_to(lo,self->st_.token.span));
        rp_bump(self);if(self->failed)return NULL;
    }

    PatPtrboolPair pc=rp_parse_pat_before_ty(self,Expected_None,RecoverComma_Yes,PatternLocation_LetBinding);if(self->failed)return NULL;
    Pat * pat=pc.first;
    bool colon=pc.second;

    // (err, ty, colon_sp): err = (snapshot after the type, colon span, type error)
    bool have_err=false;
    ParserState parser_snapshot_after_type=(ParserState)INIT_ParserState;
    PErr ty_err=(PErr){0};
    Ty * ty=NULL;
    bool has_colon_sp=false;
    Span colon_sp=(Span){0};
    if (colon) {
        // Save the state of the parser before parsing type normally, in case there is a `:`
        // instead of an `=` typo.
        ParserState parser_snapshot_before_type=rp_create_snapshot_for_diagnostic(self);
        colon_sp = self->st_.prev_token.span;
        has_colon_sp = true;
        {{
            ty = rp_parse_ty(self);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
            // we use noexpect here because we don't actually expect Eq to be here
            // but we are still checking for it in order to be able to handle it if
            // it is there
            if (rp_check_noexpect(self,RUST_TOK_Eq)) {
                rp_emit_err(self,err);
            } else {
                // Rewind to before attempting to parse the type and continue parsing.
                parser_snapshot_after_type = rp_create_snapshot_for_diagnostic(self);
                rp_restore_snapshot(self,parser_snapshot_before_type);
                have_err = true;
                ty_err = err;
            }
        }done_1:;}
    }

    Expr * init=NULL;
    {{
        init = rp_parse_initializer(self,have_err);if(self->failed)goto recover_2;
    }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
        if (have_err) {
            // init parsed, ty error: could not parse the init.
            rp_restore_snapshot(self,parser_snapshot_after_type);
            {rp_raise(self,ty_err);return NULL;}
        }
        {rp_raise(self,caught_2);return NULL;}
    }done_2:;}
    if (have_err) {
        // init parsed, ty error: could not parse the type, but `=` might have been a typo for `:`.
        rp_emit_err(self,ty_err);
    }

    LocalKind kind=LocalKind_Decl;
    Block * els=NULL;
    if (init != NULL) {
        {bool condition_1=(rp_eat_keyword(self,KW(Else)));if(self->failed)return NULL;if (condition_1) {
            if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_If)) {
                // `let...else if`. Emit the same error that `parse_block()` would,
                // but explicitly point out that this pattern is not allowed.
                {rp_raise(self,rp_error_block_no_opening_brace_msg(self,SV_LIT("conditional `else if` is not supported for `let...else`")));return NULL;}
            }
            els = rp_parse_block(self);if(self->failed)return NULL;
            rp_check_let_else_init_bool_expr(self,init);
            rp_check_let_else_init_trailing_brace(self,init);
            kind = LocalKind_InitElse;
        } else {
            kind = LocalKind_Init;
        }}
    }
    Span hi=self->st_.token.kind == RUST_TOK_Semi ? self->st_.token.span : self->st_.prev_token.span;
    Local * local=rust_copy(self->arena_,&(Local){0},sizeof(Local));
    local->is_super = super_.has;
    local->super_span = super_.span;
    local->ty = ty;
    local->pat = pat;
    local->kind = kind;
    local->init = init;
    local->els = els;
    local->span = span_to(lo,hi);
    local->has_colon = has_colon_sp;
    local->colon_span = colon_sp;
    local->attrs = attrs;
    return local;
}
void rp_check_let_else_init_bool_expr(Parser *self,const Expr * init){
    if (init->kind == RUST_AST_EXPR_Binary && (init->binop == RUST_BIN_And || init->binop == RUST_BIN_Or)) {
        StrView op=(init->binop == RUST_BIN_And?SV_LIT("&&"):SV_LIT("||"));
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("a `"),op),SV_LIT("` expression cannot be directly assigned in `let...else`")),init->span);
    }
}
void rp_check_let_else_init_trailing_brace(Parser *self,const Expr * init){
    Span span=(Span){0};
    if (expr_trailing_brace(init,&span)) {
        uint32_t hi=span.hi;
        rp_emit(self,SV_LIT("right curly brace `}` before `else` in a `let...else` statement not allowed"),span_with_lo(span,hi > 0 ? hi - 1 : hi));
    }
}
Expr * rp_parse_initializer(Parser *self,bool eq_optional){
    bool eq_consumed=0;
    switch (self->st_.token.kind) {
    case RUST_TOK_PlusEq:
    case RUST_TOK_MinusEq:
    case RUST_TOK_StarEq:
    case RUST_TOK_SlashEq:
    case RUST_TOK_PercentEq:
    case RUST_TOK_CaretEq:
    case RUST_TOK_AndEq:
    case RUST_TOK_OrEq:
    case RUST_TOK_ShlEq:
    case RUST_TOK_ShrEq:
        // Recover `let x <op>= 1` as `let x = 1` We must not use `+ BytePos(1)` here because `ne`
        // will always be `=` and the extra op will be handled by `start_point`.
        rp_emit(self,SV_LIT("can't reassign to an uninitialized variable"),self->st_.token.span);
        rp_bump(self);if(self->failed)return NULL;
        eq_consumed = true;
        break;
    default: eq_consumed = rp_eat(self,EXP(Eq));if(self->failed)return NULL; break;
    }
    if (eq_consumed || eq_optional) return rp_parse_expr(self);
    return NULL;
}
Block * rp_parse_block(Parser *self){
    AttrVecBlockPtrPair r=rp_parse_inner_attrs_and_block(self,(OptSpan){0});if(self->failed)return NULL;
    if (!(!r.first.len)) {
        Attribute last=r.first.items[r.first.len-1];
        rp_error_on_forbidden_inner_attr(self,last.span,inner_attr_policy_forbidden_after(InnerAttrForbiddenReasonKind_InCodeBlock,(Span){0}),!last.is_doc_comment);
    }
    return r.second;
}
bool rp_is_line_before_span_empty(Parser *self,Span sp){
    uint32_t i=sp.lo;
    while (i > 0) {
        char c=self->src_.ptr[i - 1];
        if (c == '\n') return true;
        if (c != ' ' && c != '\t' && c != '\r') return false;
        --i;
    }
    return true;
}
PErr rp_error_block_no_opening_brace_msg(Parser *self,StrView msg){
    Span sp=self->st_.token.span;
    // label_expected_raw_ref: label only.
    bool do_not_suggest_help=rp_tok_is_keyword(self,self->st_.token,RUST_KW_In) || self->st_.token.kind == RUST_TOK_Colon ||
                               rp_tok_is_keyword(self,self->st_.prev_token,RUST_KW_Raw);

    // Check to see if the user has written something like
    //
    //    if (cond)
    //      bar;
    //
    // which is valid in other languages, but not Rust.
    {{
        Stmt * stmt=rp_parse_stmt_without_recovery(self,false,ForceCollect_No,false);if(self->failed)goto recover_1;
        if (stmt != NULL) {
            bool first=(!rp_tok_is_keyword(self,self->st_.token,RUST_KW_Else) &&
                          (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBrace)) ||
                         do_not_suggest_help;
            if (!first && stmt->kind != RUST_AST_STMT_Empty) {
                bool stmt_own_line=rp_is_line_before_span_empty(self,sp);
                if (stmt_own_line) {(void)rp_eat(self,EXP(Semi));if(self->failed)goto recover_1;}
                // suggest_fixes_misparsed_for_loop_head: suggestions only.
            }
        }
    }goto done_1;recover_1:;if(self->fatal)return (PErr){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        // e.delay_as_bug()
    }done_1:;}
    return (PErr){.msg=msg,.span=sp};
}
void rp_error_block_no_opening_brace(Parser *self){
    StrView msg=rust_concat(self->arena_,SV_LIT("expected `{`, found "),rp_token_descr(self,self->st_.token));
    {rp_raise(self,rp_error_block_no_opening_brace_msg(self,msg));return ;}
}
AttrVecBlockPtrPair rp_parse_inner_attrs_and_block(Parser *self,OptSpan loop_header){
    return rp_parse_block_common(self,self->st_.token.span,BlockCheckMode_Default,loop_header);
}
static AttrVecBlockPtrPair rp_parse_block_common_inner(Parser *self,Span lo,BlockCheckMode blk_mode,OptSpan loop_header){
    
    Token maybe_ident=self->st_.prev_token;
    (void)rp_try_recover_unexpected_block_label(self,loop_header);if(self->failed)return (AttrVecBlockPtrPair){0};
    {bool condition_1=(!rp_eat(self,EXP(OpenBrace)));if(self->failed)return (AttrVecBlockPtrPair){0};if (condition_1) {rp_error_block_no_opening_brace(self);return (AttrVecBlockPtrPair){0};}}

    AttrVec attrs=rp_parse_inner_attributes(self);if(self->failed)return (AttrVecBlockPtrPair){0};
    Block * tail=NULL;
    {bool condition_2=(!rp_maybe_suggest_struct_literal(self,lo,blk_mode,maybe_ident,&tail));if(self->failed)return (AttrVecBlockPtrPair){0};if (condition_2)
        {tail = rp_parse_block_tail(self,lo,blk_mode,AttemptLocalParseRecovery_Yes);if(self->failed)return (AttrVecBlockPtrPair){0};}}
    return (AttrVecBlockPtrPair){attrs,tail};
}
AttrVecBlockPtrPair rp_parse_block_common(Parser *self,Span lo,BlockCheckMode blk_mode,OptSpan loop_header){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return (AttrVecBlockPtrPair){0};}++self->depth_;AttrVecBlockPtrPair value=rp_parse_block_common_inner(self,lo,blk_mode,loop_header);--self->depth_;return value;}
bool rp_maybe_suggest_struct_literal(Parser *self,Span lo,BlockCheckMode s,Token maybe_struct_name,Block * * tail){
    (void)maybe_struct_name;
    if (!(rp_tok_is_ident(self,self->st_.token) && (rp_look_ahead_tok(self,1).kind == RUST_TOK_Colon))) return false;
    // We might be having a struct literal where people forgot to include the path:
    // fn foo() -> Foo {
    //     field: value,
    // }
    ParserState before=rp_create_snapshot_for_diagnostic(self);
    Path * path=rp_mk_path(self,span_shrink_to_lo(self->st_.prev_token.span));
    bool struct_ok=false;
    Expr * struct_expr=NULL;
    {{
        struct_expr = rp_parse_expr_struct(self,NULL,path,false);if(self->failed)goto recover_1;
        struct_ok = true;
    }goto done_1;recover_1:;if(self->fatal)return false;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
    }done_1:;}
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);  // the snapshot parser after the struct
    rp_restore_snapshot(self,before);

    bool tail_ok=false;
    PErr tail_err=(PErr){0};
    Block * block_tail=NULL;
    {{
        block_tail = rp_parse_block_tail(self,lo,s,AttemptLocalParseRecovery_No);if(self->failed)goto recover_2;
        tail_ok = true;
    }goto done_2;recover_2:;if(self->fatal)return false;PErr e=self->error;(void)e;self->failed=false;{
        tail_err = e;
    }done_2:;}
    if (struct_ok && !tail_ok) {
        // We have encountered the following:
        // fn foo() -> Foo {
        //     field: value,
        // }
        // Suggest:
        // fn foo() -> Foo { Path {
        //     field: value,
        // } }
        rp_restore_snapshot(self,snapshot);
        rp_emit(self,SV_LIT("struct literal body without path"),struct_expr->span);
        StmtPtrVec stmts=(StmtPtrVec){rust_copy(self->arena_,(Stmt *[]){rp_mk_stmt_err(self,struct_expr->span)},sizeof(Stmt *)*1),1,1};
        (*tail) = rp_mk_block(self,stmts,s,span_to(lo,self->st_.prev_token.span));
        return true;
    }
    if (!struct_ok && tail_ok) {
        (*tail) = block_tail;
        return true;
    }
    if (!struct_ok && !tail_ok) {
        rp_consume_block(self,EXP(OpenBrace),EXP(CloseBrace),true);if(self->failed)return false;
        {rp_raise(self,tail_err);return false;}
    }
    (*tail) = block_tail;
    return true;
}
typedef struct {Parser * parser;StmtPtrVec * statements;AttemptLocalParseRecovery recover;bool have_snapshot;ParserState snapshot;} rp_parse_block_tail_context;
static bool rp_parse_block_tail_part(void * opaque){Parser *self=((rp_parse_block_tail_context*)opaque)->parser;if(self->failed)return true; return rp_eat(((rp_parse_block_tail_context *)opaque)->parser,EXP(CloseBrace)); }
static bool rp_parse_block_tail_part_2(void * opaque){Parser *self=((rp_parse_block_tail_context*)opaque)->parser;if(self->failed)return false; return ((rp_parse_block_tail_context *)opaque)->parser->st_.token.kind == RUST_TOK_Eof; }
static void rp_parse_block_tail_part_3(void * opaque){Parser *self=((rp_parse_block_tail_context*)opaque)->parser;if(self->failed)return ;
            rp_parse_block_tail_context * ctx=((rp_parse_block_tail_context *)opaque);
            if (rp_is_vcs_conflict_marker(ctx->parser,RUST_TOK_Shl,RUST_TOK_Lt)) {
                ctx->snapshot = rp_create_snapshot_for_diagnostic(ctx->parser);
                ctx->have_snapshot = true;
            }
        }
static void rp_parse_block_tail_part_4(void * opaque){Parser *self=((rp_parse_block_tail_context*)opaque)->parser;if(self->failed)return ;
            rp_parse_block_tail_context * ctx=((rp_parse_block_tail_context *)opaque);
            Parser * p=ctx->parser;
            Stmt * stmt=NULL;
            {{
                stmt = rp_parse_full_stmt(p,ctx->recover);if(self->failed)goto recover_1;
            }goto done_1;recover_1:;if(self->fatal)return ;PErr err=self->error;(void)err;self->failed=false;{
                if (ctx->recover != AttemptLocalParseRecovery_Yes) {rp_raise(self,err);return ;}
                if (ctx->have_snapshot) {rp_recover_vcs_conflict_marker_in(p,&ctx->snapshot);if(self->failed)return ;}
                if (p->st_.token.kind == RUST_TOK_Colon &&
                    !(rp_tok_is_integer_lit(p,p->st_.prev_token) && rp_may_recover(p) &&
                      (rp_tok_is_integer_lit(p,rp_look_ahead_tok(p,1))))) {
                    rp_bump(p);if(self->failed)return ;
                }
                rp_emit_err(p,err);
                rp_recover_stmt_(p,SemiColonMode_Ignore,BlockMode_Ignore);
                stmt = rp_mk_stmt_err(p,p->st_.token.span);
            }done_1:;}
            if (stmt) arena_push(self->arena_,ctx->statements,(stmt));
        }
Block * rp_parse_block_tail(Parser *self,Span lo,BlockCheckMode s,AttemptLocalParseRecovery recover){
    StmtPtrVec stmts=(StmtPtrVec){0};
    rp_parse_block_tail_context context={.parser=self,.statements=&stmts,.recover=recover};
    static const RustParseBlockOps ops=(RustParseBlockOps){.eat_close_brace=rp_parse_block_tail_part,.at_eof=rp_parse_block_tail_part_2,.snapshot_conflict=rp_parse_block_tail_part_3,.parse_statement=rp_parse_block_tail_part_4};
    rust_parse_block_statements(&ops,&context);if(self->failed)return NULL;
    return rp_mk_block(self,stmts,s,span_to(lo,self->st_.prev_token.span));
}
void rp_recover_vcs_conflict_marker_in(Parser *self,ParserState * snapshot){
    ParserState cur=rp_create_snapshot_for_diagnostic(self);
    rp_restore_snapshot(self,(*snapshot));
    {{
        rp_recover_vcs_conflict_marker(self);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        (*snapshot) = rp_create_snapshot_for_diagnostic(self);
        rp_restore_snapshot(self,cur);
        {rp_raise(self,caught_1);return ;}
    }done_1:;}
    (*snapshot) = rp_create_snapshot_for_diagnostic(self);
    rp_restore_snapshot(self,cur);
}
void rp_recover_missing_let_else(Parser *self,const Pat * pat){
    if (self->st_.token.kind != RUST_TOK_OpenBrace) return;
    switch (pat->kind) {
    case RUST_AST_PAT_Ident:
    case RUST_AST_PAT_Missing:
    case RUST_AST_PAT_Wild: return;
    default: break;
    }
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    {{
        (void)rp_parse_block(self);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
    }done_1:;}
}
Stmt * rp_parse_full_stmt(Parser *self,AttemptLocalParseRecovery recover){
    Stmt * stmt=rp_parse_stmt_without_recovery(self,true,ForceCollect_No,false);if(self->failed)return NULL;
    if (stmt == NULL) return NULL;

    bool eat_semi=true;
    bool add_semi_to_stmt=false;

    switch (stmt->kind) {
    case RUST_AST_STMT_Expr: {
        Expr * * expr=&stmt->expr;
        // Expression without semicolon.
        if (expr_requires_semi_to_be_stmt((*expr)) && !(!(*expr)->attrs.len) && self->st_.token.kind != RUST_TOK_Eof &&
            self->st_.token.kind != RUST_TOK_Semi && self->st_.token.kind != RUST_TOK_CloseBrace) {
            // Just check for errors and recover; do not eat semicolon yet.
            rp_attr_on_non_tail_expr(self,(*expr));
            Span sp=span_to((*expr)->span,self->st_.prev_token.span);
            (*expr) = rp_mk_expr_err(self,sp);
        } else if (self->st_.token.kind != RUST_TOK_Eof && expr_requires_semi_to_be_stmt((*expr))) {
            // Just check for errors and recover; do not eat semicolon yet.
            bool ok=false;
            bool recovered=false;
            PErr e=(PErr){0};
            {{
                rp_maybe_recover_from_ternary_operator(self,(OptSpan){true,(*expr)->span});if(self->failed)goto recover_1;
                recovered = rp_expect_one_of(self,(ExpTokList){0},(ExpTokList){(ExpTok[]){EXP(Semi),EXP(CloseBrace)},2});if(self->failed)goto recover_1;
                ok = true;
            }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
                e = err;
            }done_1:;}
            bool replace_with_err=false;
            if (ok) {
                replace_with_err = recovered;
            } else {
                bool done=false;
                {bool condition_1=(rp_recover_colon_as_semi(self));if(self->failed)return NULL;if (condition_1) {
                    // recover_colon_as_semi has already emitted a nicer error.
                    add_semi_to_stmt = true;
                    eat_semi = false;
                    done = true;
                }}
                if (!done && (*expr)->kind == RUST_AST_EXPR_Path && (*expr)->qself == NULL && (*expr)->path != NULL &&
                    (*expr)->path->segments.len == 1) {
                    PathSegment segment=(*expr)->path->segments.items[0];
                    if (self->st_.token.kind == RUST_TOK_Colon && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBrace ||
                                   (rp_look_ahead_tok(self,1).kind == RUST_TOK_Ident && !rp_look_ahead_tok(self,1).raw &&
                                    (rp_look_ahead_tok(self,1).kw == RUST_KW_For || rp_look_ahead_tok(self,1).kw == RUST_KW_Loop || rp_look_ahead_tok(self,1).kw == RUST_KW_While)))) {
                        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
                        
                        Label label=(Label){0};
                        label.ident.name=rust_concat(self->arena_,SV_LIT("'"),segment.ident.name);
                        label.ident.span = segment.ident.span;
                        {{
                            Expr * labeled_expr=rp_parse_expr_labeled(self,label,false);if(self->failed)goto recover_2;
                            rp_emit(self,SV_LIT("malformed loop label"),label.ident.span);
                            (*expr) = labeled_expr;
                            done = true;
                        }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                            rp_restore_snapshot(self,snapshot);
                        }done_2:;}
                    }
                }
                if (!done) {
                    // Continue the statement: `check_mistyped_turbofish_with_multiple_type_params`
                    // either recovers (Ok(guar)) or hands the error back.
                    if (recover == AttemptLocalParseRecovery_No) {
                        rp_check_mistyped_turbofish_with_multiple_type_params(self,e,expr);if(self->failed)return NULL;
                    } else {
                        {{
                            rp_check_mistyped_turbofish_with_multiple_type_params(self,e,expr);if(self->failed)goto recover_3;
                        }goto done_3;recover_3:;if(self->fatal)return NULL;PErr e2=self->error;(void)e2;self->failed=false;{
                            // recover_missing_dot: suggestions only.
                            rp_emit_err(self,e2);
                            rp_recover_stmt(self);
                        }done_3:;}
                    }
                    replace_with_err = true;
                }
            }
            if (replace_with_err) {
                Span sp=span_to((*expr)->span,self->st_.prev_token.span);
                (*expr) = rp_mk_expr_err(self,sp);
            }
        }
        break;
    }
    case RUST_AST_STMT_MacCall: break;
    case RUST_AST_STMT_Let: {
        Local * local=stmt->local;
        if (rp_try_recover_let_missing_semi(self,local)) {
            // `try_recover_let_missing_semi` recovers the whole statement.
            return stmt;
        }
        {{
            rp_expect_semi(self);if(self->failed)goto recover_4;
        }goto done_4;recover_4:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
            if (local->kind == LocalKind_Init || local->kind == LocalKind_InitElse) {
                {{
                    rp_check_mistyped_turbofish_with_multiple_type_params(self,e,&local->init);if(self->failed)goto recover_5;
                }goto done_5;recover_5:;if(self->fatal)return NULL;PErr caught_5=self->error;(void)caught_5;self->failed=false;{
                    // recover_missing_dot: suggestions only.
                    rp_recover_missing_let_else(self,local->pat);if(self->failed)return NULL;
                    {rp_raise(self,caught_5);return NULL;}
                }done_5:;}
                rp_expect_semi(self);if(self->failed)return NULL;
            } else {
                if (local->has_colon) {
                    // `suggest_eq` probes `.` after the type, bumping it first.
                    if (self->st_.token.kind == RUST_TOK_Dot) {rp_bump(self);if(self->failed)return NULL;}
                }
                {rp_raise(self,e);return NULL;}
            }
        }done_4:;}
        eat_semi = false;
        break;
    }
    case RUST_AST_STMT_Empty:
    case RUST_AST_STMT_Item:
    case RUST_AST_STMT_Semi: eat_semi = false; break;
    }

    {bool condition_2=(add_semi_to_stmt || (eat_semi && rp_eat(self,EXP(Semi))));if(self->failed)return NULL;if (condition_2) {
        // add_trailing_semicolon
        if (stmt->kind == RUST_AST_STMT_Expr)
            stmt->kind = RUST_AST_STMT_Semi;
        else if (stmt->kind == RUST_AST_STMT_MacCall)
            stmt->mac->style = MacStmtStyle_Semicolon;
    }}

    stmt->span = span_to(stmt->span,self->st_.prev_token.span);
    return stmt;
}
bool rp_try_recover_let_missing_semi(Parser *self,Local * local){
    if (local->kind == LocalKind_Decl) return false;
    MaybeSpan sp=rp_missing_semi_from_binop(self,"`let` binding",local->init,(OptSpan){true,span_shrink_to_lo(local->span)});
    if (sp.has) {
        self->st_.fn_body_missing_semi_guar = true;
        local->init = rp_mk_expr_err(self,sp.value);
        return true;
    }
    return false;
}
void rp_attr_on_non_tail_expr(Parser *self,const Expr * expr){
    (void)expr;
    Span span=span_shrink_to_hi(self->st_.prev_token.span);
    rp_emit(self,rust_concat(self->arena_,SV_LIT("expected `;`, found "),rp_token_descr(self,self->st_.token)),span);
}
Stmt * rp_mk_stmt_err(Parser *self,Span span){
    Stmt * s=rp_mk_stmt(self,span,RUST_AST_STMT_Expr);
    s->expr = rp_mk_expr_err(self,span);
    return s;
}
