// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
GenericBounds rp_parse_lt_param_bounds(Parser *self){
    GenericBounds lifetimes=(GenericBounds){0};
    while (rp_check_lifetime(self)) {
        GenericBound b=(GenericBound){0};
        b.kind = GenericBound_Outlives;
        b.lifetime = rp_expect_lifetime(self);if(self->failed)return (GenericBounds){0};
        arena_push(self->arena_,&lifetimes,(b));
        {bool condition_1=(!rp_eat_plus(self));if(self->failed)return (GenericBounds){0};if (condition_1) break;}
    }
    return lifetimes;
}
GenericParam * rp_parse_ty_param(Parser *self,AttrVec preceding_attrs){
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;

    if (rp_may_recover(self) && rust_parse_mistyped_const(ident.name.ptr,ident.name.len) && rp_check_ident(self))
        return rp_recover_const_param_with_mistyped_const(self,preceding_attrs,ident);

    // Parse optional colon and param bounds.
    GenericParam * p=rust_copy(self->arena_,&(GenericParam)INIT_GenericParam,sizeof(GenericParam));
    p->kind = GenericParam_Type;
    p->ident = ident;
    {bool condition_1=(rp_eat(self,EXP(Colon)));if(self->failed)return NULL;if (condition_1) {
        p->has_colon = true;
        p->colon_span = self->st_.prev_token.span;
        // recover from `impl Trait` in type param bound
        if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Impl)) {
            Span impl_span=self->st_.token.span;
            ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
            Ty * t=NULL;
            {{
                t = rp_parse_ty(self);if(self->failed)goto recover_1;
            }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            }done_1:;}
            if (t && t->kind == RUST_AST_TY_ImplTrait)
                {rp_fail(self,SV_LIT("expected trait bound, found `impl Trait` type"),span_to(impl_span,span_shrink_to_lo(self->st_.token.span)));return NULL;}
            rp_restore_snapshot(self,snapshot);
        }
        p->bounds = rp_parse_generic_bounds(self);if(self->failed)return NULL;
    }}
    {bool condition_2=(rp_eat(self,EXP(Eq)));if(self->failed)return NULL;if (condition_2) {p->default_ty = rp_parse_ty(self);if(self->failed)return NULL;}}
    p->attrs = preceding_attrs;
    return p;
}
GenericParam * rp_parse_const_param(Parser *self,AttrVec preceding_attrs){
    Span const_span=self->st_.token.span;

    rp_expect_keyword(self,KW(Const));if(self->failed)return NULL;
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;
    GenericParam * p=rust_copy(self->arena_,&(GenericParam)INIT_GenericParam,sizeof(GenericParam));
    p->kind = GenericParam_Const;
    p->ident = ident;
    p->attrs = preceding_attrs;
    {{
        rp_expect(self,EXP(Colon));if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
        if (self->st_.token.kind == RUST_TOK_Comma || self->st_.token.kind == RUST_TOK_Gt) {
            // Recover from missing type: `const N >` / `const N,`.
            Span span=span_to(const_span,ident.span);
            rp_emit_err(self,err);
            p->const_ty = rp_mk_ty(self,span,RUST_AST_TY_Err);
            p->const_span = span;
            return p;
        }
        {rp_raise(self,err);return NULL;}
    }done_1:;}
    Ty * ty=rp_parse_ty(self);if(self->failed)return NULL;

    // Parse optional const generics default value.
    AnonConst * def=NULL;
    {bool condition_1=(rp_eat(self,EXP(Eq)));if(self->failed)return NULL;if (condition_1) {
        def = rust_copy(self->arena_,&(AnonConst){0},sizeof(AnonConst));
        (*def) = rp_parse_const_arg(self);if(self->failed)return NULL;
    }}
    p->const_ty = ty;
    p->const_default = def;
    p->const_span = def ? span_to(const_span,def->value->span) : span_to(const_span,ty->span);
    return p;
}
GenericParam * rp_recover_const_param_with_mistyped_const(Parser *self,AttrVec preceding_attrs,Ident mistyped_const_ident){
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;
    rp_expect(self,EXP(Colon));if(self->failed)return NULL;
    Ty * ty=rp_parse_ty(self);if(self->failed)return NULL;

    // Parse optional const generics default value.
    AnonConst * def=NULL;
    {bool condition_1=(rp_eat(self,EXP(Eq)));if(self->failed)return NULL;if (condition_1) {
        def = rust_copy(self->arena_,&(AnonConst){0},sizeof(AnonConst));
        (*def) = rp_parse_const_arg(self);if(self->failed)return NULL;
    }}
    Span span=def ? span_to(mistyped_const_ident.span,def->value->span) : span_to(mistyped_const_ident.span,ty->span);

    rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`const` keyword was mistyped as `"),mistyped_const_ident.name),SV_LIT("`")),mistyped_const_ident.span);

    GenericParam * p=rust_copy(self->arena_,&(GenericParam)INIT_GenericParam,sizeof(GenericParam));
    p->kind = GenericParam_Const;
    p->ident = ident;
    p->attrs = preceding_attrs;
    p->const_ty = ty;
    p->const_default = def;
    p->const_span = span;
    return p;
}
typedef struct {Parser * parser;GenericParamPtrVec * params;bool prev;} rp_parse_generic_params_context;
static RustParseGenericStep rp_parse_generic_params_part(void * opaque){Parser *self=((rp_parse_generic_params_context*)opaque)->parser;if(self->failed)return (RustParseGenericStep){0};
        rp_parse_generic_params_context * ctx=((rp_parse_generic_params_context *)opaque);
        return rp_parse_one_generic_param(ctx->parser,ctx->params,ctx->prev);
    }
GenericParamPtrVec rp_parse_generic_params(Parser *self){
    GenericParamPtrVec params=(GenericParamPtrVec){0};
    bool prev=self->st_.parsing_generics;
    self->st_.parsing_generics = true;
    rp_parse_generic_params_context context={.parser=self,.params=&params,.prev=prev};
    rust_parse_generic_list(rp_parse_generic_params_part,&context);if(self->failed)return (GenericParamPtrVec){0};
    self->st_.parsing_generics = prev;
    return params;
}
static bool rp_parse_one_generic_param_part(void * p){Parser *self=(Parser*)p;if(self->failed)return false; return rp_check_lifetime(((Parser *)p)); }
static bool rp_parse_one_generic_param_part_2(void * p){Parser *self=(Parser*)p;if(self->failed)return false; return rp_check_keyword(((Parser *)p),KW(Const)); }
static bool rp_parse_one_generic_param_part_3(void * p){Parser *self=(Parser*)p;if(self->failed)return false; return rp_check_ident(((Parser *)p)); }
static bool rp_parse_one_generic_param_part_4(void * p){Parser *self=(Parser*)p;if(self->failed)return false;
            Parser * parser=((Parser *)p);
            return rp_tok_can_begin_type(parser,parser->st_.token);
        }
RustParseGenericStep rp_parse_one_generic_param(Parser *self,GenericParamPtrVec * params,bool prev){
    static const RustParseGenericChecks checks=(RustParseGenericChecks){.check_lifetime=rp_parse_one_generic_param_part,.check_const=rp_parse_one_generic_param_part_2,.check_identifier=rp_parse_one_generic_param_part_3,.can_begin_type=rp_parse_one_generic_param_part_4};
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (RustParseGenericStep){0};
    GenericParam * param=NULL;
    bool stop=false;
    bool comma=false;
    {{
        {bool condition_1=(rp_eat_keyword_noexpect(self,RUST_KW_SelfUpper));if(self->failed)goto recover_1;if (condition_1) {
            // `Self` as a generic param is invalid. Here we emit the diagnostic and continue
            // parsing the next param.
            rp_emit(self,SV_LIT("unexpected keyword `Self` in generic parameters"),self->st_.prev_token.span);
            // Eat a trailing comma, if it exists.
            (void)rp_eat(self,EXP(Comma));if(self->failed)goto recover_1;
        }}

        RustParseGenericKind kind=rust_parse_generic_kind(&checks,self);
        if (kind == RUST_GENERIC_LIFETIME) {
            Lifetime lifetime=rp_expect_lifetime(self);if(self->failed)goto recover_1;
            param = rust_copy(self->arena_,&(GenericParam)INIT_GenericParam,sizeof(GenericParam));
            param->kind = GenericParam_Lifetime;
            param->ident = lifetime.ident;
            // Parse lifetime parameter.
            {bool condition_2=(rp_eat(self,EXP(Colon)));if(self->failed)goto recover_1;if (condition_2) {
                param->has_colon = true;
                param->colon_span = self->st_.prev_token.span;
                param->bounds = rp_parse_lt_param_bounds(self);if(self->failed)goto recover_1;
            }}
            if (rp_check_noexpect(self,RUST_TOK_Eq) && (rp_tok_is_lifetime(self,rp_look_ahead_tok(self,1)))) {
                Span lo=self->st_.token.span;
                // Parse `= 'lifetime`.
                rp_bump(self);if(self->failed)goto recover_1;  // `=`
                rp_bump(self);if(self->failed)goto recover_1;  // `'lifetime`
                rp_emit(self,SV_LIT("unexpected default lifetime parameter"),span_to(lo,self->st_.prev_token.span));
            }
            param->attrs = attrs.attrs;
        } else if (kind == RUST_GENERIC_CONST) {
            // Parse const parameter.
            param = rp_parse_const_param(self,attrs.attrs);if(self->failed)goto recover_1;
        } else if (kind == RUST_GENERIC_TYPE) {
            // Parse type parameter.
            param = rp_parse_ty_param(self,attrs.attrs);if(self->failed)goto recover_1;
        } else if (kind == RUST_GENERIC_ASSOCIATED_BOUND) {
            // Trying to write an associated type bound? (#26271)
            ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
            Span lo=self->st_.token.span;
            {{
                rp_parse_ty_where_predicate_kind(self);if(self->failed)goto recover_2;
                rp_emit(self,SV_LIT("bounds on associated types do not belong here"),span_to(lo,self->st_.prev_token.span));
            }goto done_2;recover_2:;if(self->fatal)return (RustParseGenericStep){0};PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                rp_restore_snapshot(self,snapshot);
            }done_2:;}
            stop = true;
        } else {
            // Check for trailing attributes and stop parsing.
            if (!(!attrs.attrs.len)) {
                if (!(!params->len))
                    rp_emit(self,SV_LIT("trailing attribute after generic parameter"),attrs.attrs.items[0].span);
                else
                    rp_emit(self,SV_LIT("attribute without generic parameters"),attrs.attrs.items[0].span);
            }
            stop = true;
        }
        if (!stop) {comma = rp_eat(self,EXP(Comma));if(self->failed)goto recover_1;}
    }goto done_1;recover_1:;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        self->st_.parsing_generics = prev;
        {rp_raise(self,caught_1);return (RustParseGenericStep){0};}
    }done_1:;}
    if (stop || !param) return RUST_GENERIC_LIST_STOP;
    arena_push(self->arena_,params,(param));
    return comma ? RUST_GENERIC_LIST_CONTINUE : RUST_GENERIC_LIST_LAST;
}
Generics rp_parse_generics(Parser *self){
    // invalid path separator `::` in function definition
    // for example `fn invalid_path_separator::<T>() {}`
    {bool condition_1=(rp_eat_noexpect(self,RUST_TOK_PathSep));if(self->failed)return (Generics){0};if (condition_1) rp_emit(self,SV_LIT("invalid path separator in function definition"),self->st_.prev_token.span);}

    Span span_lo=self->st_.token.span;
    Generics g=(Generics){0};
    {bool condition_2=(rp_eat_lt(self));if(self->failed)return (Generics){0};if (condition_2) {
        g.params = rp_parse_generic_params(self);if(self->failed)return (Generics){0};
        rp_expect_gt_or_maybe_suggest_closing_generics(self,g.params);if(self->failed)return (Generics){0};
        g.span = span_to(span_lo,self->st_.prev_token.span);
    } else {
        g.span = span_shrink_to_hi(self->st_.prev_token.span);
    }}
    g.where_clause.has_where_token = false;
    g.where_clause.span = span_shrink_to_hi(self->st_.prev_token.span);
    return g;
}
void rp_expect_gt_or_maybe_suggest_closing_generics(Parser *self,GenericParamPtrVec params){
    (void)params;  // only feeds a suggestion
    rp_expect_gt(self);if(self->failed)return ;
}
FnContract * rp_parse_contract(Parser *self){
    Expr * requires_=NULL;
    {bool condition_1=(rp_eat_keyword_noexpect(self,RUST_KW_ContractRequires));if(self->failed)return NULL;if (condition_1) {
        Block * decls_and_precond=rp_parse_block(self);if(self->failed)return NULL;
        Expr * precond=NULL;
        if (!(!decls_and_precond->stmts.len)) {
            Stmt * last=decls_and_precond->stmts.items[decls_and_precond->stmts.len-1];
            --decls_and_precond->stmts.len;
            precond = last->kind == RUST_AST_STMT_Expr ? last->expr : rp_mk_unit_expr(self,decls_and_precond->span);
        } else {
            precond = rp_mk_unit_expr(self,decls_and_precond->span);
        }
        requires_ = rp_mk_closure_expr(self,precond->span,precond);
    }}
    Expr * ensures=NULL;
    {bool condition_2=(rp_eat_keyword_noexpect(self,RUST_KW_ContractEnsures));if(self->failed)return NULL;if (condition_2) {ensures = rp_parse_expr(self);if(self->failed)return NULL;}}
    if (!requires_ && !ensures) return NULL;
    FnContract * c=rust_copy(self->arena_,&(FnContract){0},sizeof(FnContract));
    c->requires_ = requires_;
    c->ensures = ensures;
    return c;
}
WhereClause rp_parse_where_clause(Parser *self){ return rp_parse_where_clause_common(self,false,(Ident){0},(Span){0}).first; }
WhereClauseMaybeFieldDefPtrVecPair rp_parse_struct_where_clause(Parser *self,Ident struct_name,Span body_insertion_point){
    return rp_parse_where_clause_common(self,true,struct_name,body_insertion_point);
}
WhereClauseMaybeFieldDefPtrVecPair rp_parse_where_clause_common(Parser *self,bool has_struct,Ident struct_name,Span body_insertion_point){
    WhereClause where_clause=(WhereClause){0};
    where_clause.has_where_token = false;
    where_clause.span = span_shrink_to_hi(self->st_.prev_token.span);
    MaybeFieldDefPtrVec tuple_struct_body=(MaybeFieldDefPtrVec){0};

    {bool condition_1=(!rp_eat_keyword(self,KW(Where)));if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};if (condition_1) return (WhereClauseMaybeFieldDefPtrVecPair){where_clause,(MaybeFieldDefPtrVec){0}};}

    {bool condition_2=(rp_eat_noexpect(self,RUST_TOK_Colon));if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};if (condition_2) rp_emit(self,SV_LIT("unexpected colon after `where`"),self->st_.prev_token.span);}

    where_clause.has_where_token = true;
    Span where_lo=self->st_.prev_token.span;

    if (rp_choose_generics_over_qpath(self,0)) {
        Generics generics=rp_parse_generics(self);if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};
        rp_emit(self,SV_LIT("generic parameters on `where` clauses are reserved for future use"),generics.span);
    }

    for (;;) {
        Span where_sp=span_to(where_lo,self->st_.prev_token.span);
        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};
        Span pred_lo=self->st_.token.span;
        WherePredicate * pred=NULL;
        if (rp_check_lifetime(self) && (!rp_tok_is_like_plus(self,rp_look_ahead_tok(self,1)))) {
            Lifetime lifetime=rp_expect_lifetime(self);if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};
            // Bounds starting with a colon are mandatory, but possibly empty.
            rp_expect(self,EXP(Colon));if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};
            GenericBounds bounds=rp_parse_lt_param_bounds(self);if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};
            pred = rust_copy(self->arena_,&(WherePredicate){0},sizeof(WherePredicate));
            pred->kind = WherePredicate_Region;
            pred->lifetime = lifetime;
            pred->bounds = bounds;
        } else if (rp_check_type(self)) {
            MaybeFieldDefPtrVec body=(MaybeFieldDefPtrVec){0};
            pred = rp_parse_ty_where_predicate_kind_or_recover_tuple_struct_body(self,has_struct,struct_name,body_insertion_point,pred_lo,where_sp,&body);if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};
            if (!pred) tuple_struct_body=body;
        } else {
            if (!(!attrs.attrs.len)) {
                Attribute last=attrs.attrs.items[attrs.attrs.len-1];
                if (last.is_doc_comment)
                    rp_emit(self,SV_LIT("found a documentation comment that doesn't document anything"),last.span);
                else
                    rp_emit(self,SV_LIT("attribute without where predicates"),last.span);
            }
        }
        if (!pred) break;
        pred->attrs = attrs.attrs;
        pred->span = span_to(pred_lo,self->st_.prev_token.span);
        arena_push(self->arena_,&where_clause.predicates,(pred));

        Span prev_tok=self->st_.prev_token.span;
        bool ate_comma=rp_eat(self,EXP(Comma));if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};

        {bool condition_3=(rp_eat_keyword_noexpect(self,RUST_KW_Where));if(self->failed)return (WhereClauseMaybeFieldDefPtrVecPair){0};if (condition_3) {
            rp_emit(self,SV_LIT("cannot define duplicate `where` clauses on an item"),self->st_.token.span);
            (void)prev_tok;
        } else if (!ate_comma) {
            break;
        }}
    }

    where_clause.span = span_to(where_lo,self->st_.prev_token.span);
    return (WhereClauseMaybeFieldDefPtrVecPair){where_clause,tuple_struct_body};
}
WherePredicate * rp_parse_ty_where_predicate_kind_or_recover_tuple_struct_body(Parser *self,bool has_struct,Ident struct_name,Span body_insertion_point,Span pred_lo,Span where_sp,MaybeFieldDefPtrVec * body){
    (void)struct_name;
    (void)body_insertion_point;
    (void)pred_lo;
    (void)where_sp;
    (void)(*body);
    // rustc snapshots here (when `has_struct` and the token is `(`) and, if the
    // predicate fails to parse, tries `parse_tuple_struct_body` on the snapshot
    // to report "where clauses are not allowed before tuple struct bodies".
    // item.rs's parse_tuple_struct_body is not exposed to this file, so the
    // type error propagates instead.
    (void)has_struct;
    return rp_parse_ty_where_predicate_kind(self);
}
WherePredicate * rp_parse_ty_where_predicate_kind(Parser *self){
    // Parse optional `for<'a, 'b>`.
    // This `for` is parsed greedily and applies to the whole predicate,
    // the bounded type can have its own `for` applying only to it.
    // Examples:
    // * `for<'a> Trait1<'a>: Trait2<'a /* ok */>`
    // * `(for<'a> Trait1<'a>): Trait2<'a /* not ok */>`
    // * `for<'a> for<'b> Trait1<'a, 'b>: Trait2<'a /* ok */, 'b /* not ok */>`
    GenericParamPtrVec bound_vars=rp_parse_higher_ranked_binder(self).first;if(self->failed)return NULL;

    // Parse type with mandatory colon and (possibly empty) bounds,
    // or with mandatory equality sign and the second type.
    Ty * ty=rp_parse_ty_for_where_clause(self);if(self->failed)return NULL;
    WherePredicate * pred=rust_copy(self->arena_,&(WherePredicate){0},sizeof(WherePredicate));
    {bool condition_1=(rp_eat(self,EXP(Colon)));if(self->failed)return NULL;if (condition_1) {
        pred->kind = WherePredicate_Bound;
        pred->bound_generic_params = bound_vars;
        pred->bounded_ty = ty;
        pred->bounds = rp_parse_generic_bounds(self);if(self->failed)return NULL;
        return pred;
    }}
    // FIXME: Decide what should be used here, `=` or `==`.
    // FIXME: We are just dropping the binders in lifetime_defs on the floor here.
    bool eq=rp_eat(self,EXP(Eq));if(self->failed)return NULL;
    if (!eq) {eq = rp_eat(self,EXP(EqEq));if(self->failed)return NULL;}
    if (eq) {
        pred->kind = WherePredicate_Eq;
        pred->lhs_ty = ty;
        pred->rhs_ty = rp_parse_ty(self);if(self->failed)return NULL;
        return pred;
    }
    rp_maybe_recover_bounds_doubled_colon(self,ty);if(self->failed)return NULL;
    rp_unexpected_any(self);return NULL;
}
bool rp_choose_generics_over_qpath(Parser *self,size_t start){
    // There's an ambiguity between generic parameters and qualified paths in impls.
    // If we see `<` it may start both, so we have to inspect some following tokens.
    // The following combinations can only start generics,
    // but not qualified paths (with one exception):
    //     `<` `>` - empty generic parameters
    //     `<` `#` - generic parameters with attributes
    //     `<` (LIFETIME|IDENT) `>` - single generic parameter
    //     `<` (LIFETIME|IDENT) `,` - first generic parameter in a list
    //     `<` (LIFETIME|IDENT) `:` - generic parameter with bounds
    //     `<` (LIFETIME|IDENT) `=` - generic parameter with a default
    //     `<` const                - generic const parameter
    //     `<` IDENT `?`            - RECOVERY `impl<T ?Bound` missing a `:`, meant to avoid that
    //                                `T` and `?` get parsed as qpath
    // The only truly ambiguous case is
    //     `<` IDENT `>` `::` IDENT ...
    // we disambiguate it in favor of generics (`impl<T> ::absolute::Path<T> { ... }`)
    // because this is what almost always expected in practice, qualified paths in impls
    // (`impl <Type>::AssocTy { ... }`) aren't even allowed by type checker at the moment.
    const Tok first=rp_look_ahead_tok(self,start).kind;
    if (first != RUST_TOK_Lt) return false;
    const Token second=rp_look_ahead_tok(self,start + 1);
    return rust_parse_generics_over_qpath(((RustLexTokenKind)first),((RustLexTokenKind)second.kind),((RustLexTokenKind)rp_look_ahead_tok(self,start + 2).kind),((RustLexKeyword)second.kw),second.raw);
}
