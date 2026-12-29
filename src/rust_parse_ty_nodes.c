// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
static bool can_recover_return_sign(RecoverReturnSign r,Tok k);
static const char * constness_str(BoundConstnessKind k);
static const char * polarity_str(BoundPolarityKind k);
static bool can_recover_return_sign(RecoverReturnSign r,Tok k){
    switch (r) {
    case RecoverReturnSign_Yes: return k == RUST_TOK_FatArrow || k == RUST_TOK_Colon;
    case RecoverReturnSign_OnlyFatArrow: return k == RUST_TOK_FatArrow;
    case RecoverReturnSign_No: return false;
    }
    return false;
}
static const char * constness_str(BoundConstnessKind k){
    switch (k) {
    case BoundConstnessKind_Never: return "";
    case BoundConstnessKind_Always: return "const";
    case BoundConstnessKind_Maybe: return "[const]";
    }
    return "";
}
static const char * polarity_str(BoundPolarityKind k){
    switch (k) {
    case BoundPolarityKind_Positive: return "";
    case BoundPolarityKind_Negative: return "!";
    case BoundPolarityKind_Maybe: return "?";
    }
    return "";
}
bool rp_can_begin_dyn_bound_in_edition_2015(Parser *self,Token t){
    return rust_parse_dyn_bound_2015(((RustLexTokenKind)t.kind),rp_tok_is_path_start(self,t),rp_tok_is_keyword(self,t,RUST_KW_For));
}
Ty * rp_parse_ty(Parser *self){
    if (self->st_.token.kind == RUST_TOK_DotDotDot) {
        // Make sure to recover from a C-variadic type nested in another type.
        Span span=self->st_.token.span;
        rp_bump(self);if(self->failed)return NULL;
        rp_emit(self,SV_LIT("unexpected `...`"),span);
        return rp_mk_ty(self,span,RUST_AST_TY_Err);
    }
    return rp_parse_ty_common(self,AllowPlus_Yes,AllowCVariadic_No,RecoverQPath_Yes,RecoverReturnSign_Yes,NULL,true);
}
Ty * rp_parse_ty_with_generics_recovery(Parser *self,Generics ty_params){
    return rp_parse_ty_common(self,AllowPlus_Yes,AllowCVariadic_No,RecoverQPath_Yes,RecoverReturnSign_Yes,&ty_params,true);
}
Ty * rp_parse_ty_for_param(Parser *self){
    Ty * ty=rp_parse_ty_common(self,AllowPlus_Yes,AllowCVariadic_Yes,RecoverQPath_Yes,RecoverReturnSign_Yes,NULL,true);if(self->failed)return NULL;
    // Recover a trailing `= EXPR` if present.
    if (rp_may_recover(self) && rp_check_noexpect(self,RUST_TOK_Eq) && (rp_tok_can_begin_expr(self,rp_look_ahead_tok(self,1)))) {
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        rp_bump(self);if(self->failed)return NULL;
        Span eq_span=self->st_.prev_token.span;
        {{
            Expr * e=rp_parse_expr(self);if(self->failed)goto recover_1;
            rp_emit(self,SV_LIT("parameter defaults are not supported"),span_to(eq_span,e->span));
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            rp_restore_snapshot(self,snapshot);
        }done_1:;}
    }
    return ty;
}
Ty * rp_parse_ty_no_plus(Parser *self){
    return rp_parse_ty_common(self,AllowPlus_No,AllowCVariadic_No,RecoverQPath_Yes,RecoverReturnSign_Yes,NULL,true);
}
Ty * rp_parse_as_cast_ty(Parser *self){
    return rp_parse_ty_common(self,AllowPlus_No,AllowCVariadic_No,RecoverQPath_Yes,RecoverReturnSign_Yes,NULL,false);
}
Ty * rp_parse_ty_no_question_mark_recover(Parser *self){
    return rp_parse_ty_common(self,AllowPlus_Yes,AllowCVariadic_No,RecoverQPath_Yes,RecoverReturnSign_Yes,NULL,false);
}
Ty * rp_parse_ty_for_where_clause(Parser *self){
    return rp_parse_ty_common(self,AllowPlus_Yes,AllowCVariadic_No,RecoverQPath_Yes,RecoverReturnSign_OnlyFatArrow,NULL,true);
}
FnRetTy rp_parse_ret_ty(Parser *self,AllowPlus allow_plus,RecoverQPath recover_qpath,RecoverReturnSign recover_return_sign){
    FnRetTy r=(FnRetTy){0};
    {bool condition_1=(rp_eat(self,EXP(RArrow)));if(self->failed)return (FnRetTy){0};if (condition_1) {
        // FIXME(Centril): Can we unconditionally `allow_plus`?
        r.ty = rp_parse_ty_common(self,allow_plus,AllowCVariadic_No,recover_qpath,recover_return_sign,NULL,true);if(self->failed)return (FnRetTy){0};
        r.span = r.ty->span;
    } else if (can_recover_return_sign(recover_return_sign,self->st_.token.kind)) {
        // Don't `eat` to prevent `=>` from being added as an expected token which isn't
        // actually expected and could only confuse users
        rp_bump(self);if(self->failed)return (FnRetTy){0};
        rp_emit(self,SV_LIT("return types are denoted using `->`"),self->st_.prev_token.span);
        r.ty = rp_parse_ty_common(self,allow_plus,AllowCVariadic_No,recover_qpath,recover_return_sign,NULL,true);if(self->failed)return (FnRetTy){0};
        r.span = r.ty->span;
    } else {
        r.span = span_shrink_to_hi(self->st_.prev_token.span);
    }}
    return r;
}
static bool rp_parse_ty_common_part(void * opaque,RustParseTypeForm candidate){Parser *self=(Parser*)opaque;if(self->failed)return false;
        Parser * p=((Parser *)opaque);
        switch (candidate) {
        case RUST_TYPE_TUPLE: return rp_check(p,EXP(OpenParen));
        case RUST_TYPE_NEVER: return rp_eat(p,EXP(Bang));
        case RUST_TYPE_POINTER: return rp_eat(p,EXP(Star));
        case RUST_TYPE_ARRAY: return rp_eat(p,EXP(OpenBracket));
        case RUST_TYPE_REFERENCE: return rp_check(p,EXP(And)) || rp_check(p,EXP(AndAnd));
        case RUST_TYPE_TYPEOF: return rp_eat_keyword_noexpect(p,RUST_KW_Typeof);
        case RUST_TYPE_BUILTIN: return rp_is_builtin(p);
        case RUST_TYPE_INFER: return rp_eat_keyword(p,KW(Underscore));
        case RUST_TYPE_FN_POINTER: return rp_check_fn_front_matter(p,false,Case_Sensitive);
        case RUST_TYPE_BINDER: return rp_check_keyword(p,KW(For));
        case RUST_TYPE_IMPL_TRAIT: return rp_eat_keyword(p,KW(Impl));
        case RUST_TYPE_DYN_TRAIT: return rp_is_explicit_dyn_type(p);
        case RUST_TYPE_QUALIFIED_PATH: return rp_eat_lt(p);
        case RUST_TYPE_C_POINTER: return (rp_tok_is_keyword(p,p->st_.token,RUST_KW_Const) || rp_tok_is_keyword(p,p->st_.token,RUST_KW_Mut)) &&
                   (rp_look_ahead_tok(p,1).kind == RUST_TOK_Star);
        case RUST_TYPE_PATH: return rp_check_path(p);
        case RUST_TYPE_BARE_TRAIT: return rp_can_begin_bound(p);
        case RUST_TYPE_VARIADIC: return rp_eat(p,EXP(DotDotDot));
        case RUST_TYPE_UNSAFE_BINDER: return rp_check_keyword(p,KW(Unsafe)) && (rp_look_ahead_tok(p,1).kind == RUST_TOK_Lt);
        case RUST_TYPE_INVALID: return false;
        }
        return false;
    }
static Ty * rp_parse_ty_common_inner(Parser *self,AllowPlus allow_plus,AllowCVariadic allow_c_variadic,RecoverQPath recover_qpath,RecoverReturnSign recover_return_sign,const Generics * ty_generics,bool recover_question_mark){
    
    bool allow_qpath_recovery=recover_qpath == RecoverQPath_Yes;
    // (maybe_recover_from_interpolated_ty_qpath: macro expansion only.)

    if (self->st_.token.kind == RUST_TOK_Pound && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBracket)) {
        AttrWrapper w=rp_parse_outer_attributes(self);if(self->failed)return NULL;
        Span attr_span=(!w.attrs.len) ? self->st_.token.span : span_to(w.attrs.items[0].span,w.attrs.items[w.attrs.len-1].span);
        {{
            (void)rp_parse_ty(self);if(self->failed)goto recover_1;
            rp_emit(self,SV_LIT("attributes cannot be applied to types"),attr_span);
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            rp_emit(self,SV_LIT("attributes cannot be applied here"),attr_span);
        }done_1:;}
        return rp_mk_ty(self,attr_span,RUST_AST_TY_Err);
    }

    Span lo=self->st_.token.span;
    bool impl_dyn_multi=false;
    Ty * kind=NULL;
    RustParseTypeForm form=rust_parse_type_form(rp_parse_ty_common_part,self);
    switch (form) {
    case RUST_TYPE_TUPLE:
        kind = rp_parse_ty_tuple_or_parens(self,lo,allow_plus);if(self->failed)return NULL;
        break;
    case RUST_TYPE_NEVER:
        // Never type `!`
        kind = rp_mk_ty(self,lo,RUST_AST_TY_Never);
        break;
    case RUST_TYPE_POINTER:
        kind = rp_parse_ty_ptr(self);if(self->failed)return NULL;
        break;
    case RUST_TYPE_ARRAY:
        kind = rp_parse_array_or_slice_ty(self);if(self->failed)return NULL;
        break;
    case RUST_TYPE_REFERENCE:
        // Reference
        rp_expect_and(self);if(self->failed)return NULL;
        kind = rp_parse_borrowed_pointee(self);if(self->failed)return NULL;
        break;
    case RUST_TYPE_TYPEOF:
        kind = rp_parse_typeof_ty(self,lo);if(self->failed)return NULL;
        break;
    case RUST_TYPE_BUILTIN:
        kind = rp_parse_builtin_ty(self);if(self->failed)return NULL;
        break;
    case RUST_TYPE_INFER:
        // A type to be inferred `_`
        kind = rp_mk_ty(self,lo,RUST_AST_TY_Infer);
        break;
    case RUST_TYPE_FN_POINTER:
        // Function pointer type
        kind = rp_parse_ty_fn_ptr(self,lo,(GenericParamPtrVec){0},(OptSpan){0},recover_return_sign);if(self->failed)return NULL;
        break;
    case RUST_TYPE_BINDER: {
        // Function pointer type or bound list (trait object type) starting with a poly-trait.
        //   `for<'lt> [unsafe] [extern "ABI"] fn (&'lt S) -> T`
        //   `for<'lt> Trait1<'lt> + Trait2 + 'a`
        GenericParamPtrVec bound_vars=rp_parse_higher_ranked_binder(self).first;if(self->failed)return NULL;
        if (rp_check_fn_front_matter(self,false,Case_Sensitive)) {
            kind = rp_parse_ty_fn_ptr(self,lo,bound_vars,(OptSpan){true,span_shrink_to_lo(self->st_.prev_token.span)},recover_return_sign);if(self->failed)return NULL;
        } else {
            // Try to recover `for<'a> dyn Trait` or `for<'a> impl Trait`.
            {bool condition_1=(rp_may_recover(self) && (rp_eat_keyword_noexpect(self,RUST_KW_Impl) || rp_eat_keyword_noexpect(self,RUST_KW_Dyn)));if(self->failed)return NULL;if (condition_1) {
                Ident kw=rp_tok_ident(self,self->st_.prev_token);
                bool is_dyn=self->st_.prev_token.kw == RUST_KW_Dyn;
                Path * path=rp_parse_path(self,PathStyle_Type);if(self->failed)return NULL;
                bool parse_plus=allow_plus == AllowPlus_Yes && rp_check_plus(self);
                kind = rp_parse_remaining_bounds_path(self,bound_vars,path,lo,parse_plus,false);if(self->failed)return NULL;
                rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`for<...>` expected after `"),kw.name),SV_LIT("`, not before")),kw.span);
                if (is_dyn) {
                    kind->dyn_syntax = true;
                } else {
                    kind->kind = RUST_AST_TY_ImplTrait;
                }
            } else {
                Path * path=rp_parse_path(self,PathStyle_Type);if(self->failed)return NULL;
                bool parse_plus=allow_plus == AllowPlus_Yes && rp_check_plus(self);
                kind = rp_parse_remaining_bounds_path(self,bound_vars,path,lo,parse_plus,false);if(self->failed)return NULL;
            }}
        }
        break;
    }
    case RUST_TYPE_IMPL_TRAIT:
        kind = rp_parse_impl_ty(self,&impl_dyn_multi);if(self->failed)return NULL;
        break;
    case RUST_TYPE_DYN_TRAIT:
        kind = rp_parse_dyn_ty(self,&impl_dyn_multi);if(self->failed)return NULL;
        break;
    case RUST_TYPE_QUALIFIED_PATH: {
        // Qualified path
        QSelfPtrPathPtrPair qp=rp_parse_qpath(self,PathStyle_Type);if(self->failed)return NULL;
        kind = rp_mk_ty(self,lo,RUST_AST_TY_Path);
        kind->qself = qp.first;
        kind->path = qp.second;
        break;
    }
    case RUST_TYPE_C_POINTER:
        kind = rp_parse_ty_c_style_pointer(self);if(self->failed)return NULL;
        break;
    case RUST_TYPE_PATH:
        kind = rp_parse_path_start_ty(self,lo,allow_plus,ty_generics);if(self->failed)return NULL;
        break;
    case RUST_TYPE_BARE_TRAIT:
        kind = rp_parse_bare_trait_object(self,lo,allow_plus);if(self->failed)return NULL;
        break;
    case RUST_TYPE_VARIADIC:
        if (allow_c_variadic == AllowCVariadic_Yes) {
            kind = rp_mk_ty(self,lo,RUST_AST_TY_CVarArgs);
        } else {
            // FIXME(c_variadic): Should we just allow `...` syntactically
            // anywhere in a type and use semantic restrictions instead?
            // NOTE: This may regress certain MBE calls if done incorrectly.
            rp_emit(self,SV_LIT("C-variadic type `...` may not be nested inside another type"),lo);
            kind = rp_mk_ty(self,lo,RUST_AST_TY_Err);
        }
        break;
    case RUST_TYPE_UNSAFE_BINDER:
        kind = rp_parse_unsafe_binder_ty(self);if(self->failed)return NULL;
        break;
    case RUST_TYPE_INVALID:
        rp_fail(self,rust_concat(self->arena_,SV_LIT("expected type, found "),rp_token_descr(self,self->st_.token)),lo);return NULL;
    }

    Ty * ty=kind;
    ty->span = span_to(lo,self->st_.prev_token.span);

    // Try to recover from use of `+` with incorrect priority.
    if (allow_plus == AllowPlus_Yes)
        {rp_maybe_recover_from_bad_type_plus(self,ty);if(self->failed)return NULL;}
    else
        rp_maybe_report_ambiguous_plus(self,impl_dyn_multi,ty);
    if (recover_question_mark) {ty = rp_maybe_recover_from_question_mark(self,ty);if(self->failed)return NULL;}
    return allow_qpath_recovery ? rp_maybe_recover_from_bad_qpath_ty(self,ty) : ty;
}
Ty * rp_parse_ty_common(Parser *self,AllowPlus allow_plus,AllowCVariadic allow_c_variadic,RecoverQPath recover_qpath,RecoverReturnSign recover_return_sign,const Generics * ty_generics,bool recover_question_mark){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return NULL;}++self->depth_;Ty * value=rp_parse_ty_common_inner(self,allow_plus,allow_c_variadic,recover_qpath,recover_return_sign,ty_generics,recover_question_mark);--self->depth_;return value;}
Ty * rp_parse_unsafe_binder_ty(Parser *self){
    (void)rp_eat_keyword(self,KW(Unsafe));if(self->failed)return NULL;
    rp_expect_lt(self);if(self->failed)return NULL;
    GenericParamPtrVec generic_params=rp_parse_generic_params(self);if(self->failed)return NULL;
    rp_expect_gt(self);if(self->failed)return NULL;
    Ty * inner_ty=rp_parse_ty(self);if(self->failed)return NULL;
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_UnsafeBinder);
    k->generic_params = generic_params;
    k->inner = inner_ty;
    return k;
}
static Ty * rp_parse_ty_tuple_or_parens_part(Parser *self,bool *capture_trailing_plus){
            Ty * ty=rp_parse_ty(self);if(self->failed)return NULL;
            (*capture_trailing_plus) = self->st_.prev_token.kind == RUST_TOK_Plus;
            return ty;
        }
typedef struct {bool *trailing_plus;} rp_parse_ty_tuple_or_parens_part_data;
static void rp_parse_ty_tuple_or_parens_part_read(Parser *self,void *data,void *out){rp_parse_ty_tuple_or_parens_part_data *ctx=data;*(Ty * *)out=rp_parse_ty_tuple_or_parens_part(self,ctx->trailing_plus);if(self->failed)return ;}
static TyPtrVec rp_parse_ty_tuple_or_parens_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){TyPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_ty_tuple_or_parens_part_read,sizeof(Ty *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (TyPtrVec){0};list.cap=list.len;return list;}
Ty * rp_parse_ty_tuple_or_parens(Parser *self,Span lo,AllowPlus allow_plus){
    bool trailing_plus=false;
    Trailing trailing=Trailing_No;
    TyPtrVec ts=rp_parse_ty_tuple_or_parens_part_list(self,&(rp_parse_ty_tuple_or_parens_part_data){&trailing_plus},EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),&trailing,NULL);if(self->failed)return NULL;

    if (ts.len == 1 && trailing == Trailing_No) {
        Ty * ty=ts.items[0];
        bool maybe_bounds=allow_plus == AllowPlus_Yes && rp_tok_is_like_plus(self,self->st_.token);
        if (ty->kind == RUST_AST_TY_Path && ty->qself == NULL && maybe_bounds)
            return rp_parse_remaining_bounds_path(self,(GenericParamPtrVec){0},ty->path,lo,true,true);
        if (ty->kind == RUST_AST_TY_TraitObject && !ty->dyn_syntax && maybe_bounds && ty->bounds.len == 1 &&
            !trailing_plus)
            return rp_parse_remaining_bounds(self,ty->bounds,true);
        Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Paren);
        k->inner = ty;
        return k;
    }
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Tup);
    k->elems = ts;
    return k;
}
Ty * rp_parse_bare_trait_object(Parser *self,Span lo,AllowPlus allow_plus){
    // A lifetime only begins a bare trait object type if it is followed by `+`!
    if (rp_tok_is_lifetime(self,self->st_.token) && !(rp_tok_is_like_plus(self,rp_look_ahead_tok(self,1)))) {
        // In Rust 2021 and beyond, we assume that the user didn't intend to write a bare trait
        // object type with a leading lifetime bound since that seems very unlikely given the
        // fact that `dyn`-less trait objects are *semantic* errors in Rust 2021 (non-fatal in
        // Rust 2015-2018).
        if (self->edition_ >= RUST_EDITION_E2021) {
            Lifetime lt=rp_expect_lifetime(self);if(self->failed)return NULL;
            PErr err=(PErr){.msg=SV_LIT("expected type, found lifetime"),.span=lo};
            {Ty * ref_ty=rp_maybe_recover_ref_ty_no_leading_ampersand(self,lt,lo,err);if(self->failed)return NULL;if (ref_ty) return ref_ty;}
            rp_emit_err(self,err);
            return rp_mk_ty(self,(Span){0},RUST_AST_TY_Err);
        }
        rp_emit(self,SV_LIT("lifetimes must be followed by `+` to form a trait object type"),lo);
    }
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_TraitObject);
    k->bounds = rp_parse_generic_bounds_common(self,allow_plus);if(self->failed)return NULL;
    return k;
}
Ty * rp_maybe_recover_ref_ty_no_leading_ampersand(Parser *self,Lifetime lt,Span lo,PErr err){
    (void)lo;
    if (!rp_may_recover(self)) return NULL;
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    Mutability mutbl=rp_parse_mutability(self);if(self->failed)return NULL;
    {{
        Ty * ty=rp_parse_ty_no_plus(self);if(self->failed)goto recover_1;
        rp_emit_err(self,err);
        Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Ref);
        k->has_lifetime = true;
        k->lifetime = lt;
        k->mutbl = mutbl;
        k->inner = ty;
        return k;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        return NULL;
    }done_1:;}
    return NULL;
}
Ty * rp_parse_remaining_bounds_path(Parser *self,GenericParamPtrVec generic_params,Path * path,Span lo,bool parse_plus,bool parens){
    GenericBound b=(GenericBound){0};
    b.kind = GenericBound_Trait;
    b.trait.bound_generic_params = generic_params;
    b.trait.trait_ref = path;
    b.trait.span = span_to(lo,self->st_.prev_token.span);
    b.trait.parens = parens;
    GenericBounds bounds={0};arena_push(self->arena_,&bounds,b);
    return rp_parse_remaining_bounds(self,bounds,parse_plus);
}
Ty * rp_parse_remaining_bounds(Parser *self,GenericBounds bounds,bool plus){
    if (plus) {
        (void)rp_eat_plus(self);if(self->failed)return NULL;  // `+`, or `+=` gets split and `+` is discarded
        GenericBounds more=rp_parse_generic_bounds(self);if(self->failed)return NULL;
        for(size_t j=0;j<more.len;++j)arena_push(self->arena_,&bounds,(more.items[j]));
    }
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_TraitObject);
    k->bounds = bounds;
    return k;
}
Ty * rp_parse_ty_c_style_pointer(Parser *self){
    Span kw_span=self->st_.token.span;
    MaybeMutability mutbl=rp_parse_mut_or_const(self);if(self->failed)return NULL;
    {bool condition_1=(mutbl.has && rp_eat(self,EXP(Star)));if(self->failed)return NULL;if (condition_1) {
        const char * mutability=mutbl.value == Mutability_Not ? "const" : "mut";
        Ty * ty=rp_parse_ty_no_question_mark_recover(self);if(self->failed)return NULL;
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("raw pointer types must be written as `*"),sv_from_cstr(mutability)),SV_LIT(" T`")),kw_span);
        Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Ptr);
        k->mutbl = mutbl.value;
        k->inner = ty;
        return k;
    }}
    // This is unreachable because we always get into if above and return from it
    rp_fail(self,SV_LIT("this could never happen"),kw_span);return NULL;
}
Ty * rp_parse_ty_ptr(Parser *self){
    MaybeMutability m=rp_parse_mut_or_const(self);if(self->failed)return NULL;
    Mutability mutbl=Mutability_Not;
    if (m.has) {
        mutbl = m.value;
    } else {
        rp_emit(self,SV_LIT("expected `mut` or `const` keyword in raw pointer type"),self->st_.prev_token.span);
    }
    Ty * ty=rp_parse_ty_no_plus(self);if(self->failed)return NULL;
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Ptr);
    k->mutbl = mutbl;
    k->inner = ty;
    return k;
}
Ty * rp_parse_array_or_slice_ty(Parser *self){
    Ty * elt_ty=NULL;
    {{
        elt_ty = rp_parse_ty(self);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
        bool a=(rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseBracket);
        bool b=(rp_look_ahead_tok(self,1).kind == RUST_TOK_Semi);
        if (!(a || b)) {rp_raise(self,err);return NULL;}
        // Recover from `[LIT; EXPR]` and `[LIT]`
        rp_bump(self);if(self->failed)return NULL;
        rp_emit_err(self,err);
        elt_ty = rp_mk_ty(self,self->st_.prev_token.span,RUST_AST_TY_Err);
    }done_1:;}

    {bool condition_1=(rp_eat(self,EXP(Semi)));if(self->failed)return NULL;if (condition_1) {
        AnonConst length=rp_parse_expr_anon_const(self,true);if(self->failed)return NULL;
        {{
            rp_expect(self,EXP(CloseBracket));if(self->failed)goto recover_2;
        }goto done_2;recover_2:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
            // Try to recover from `X<Y, ...>` when `X::<Y, ...>` works
            rp_check_mistyped_turbofish_with_multiple_type_params(self,e,&length.value);if(self->failed)return NULL;
            rp_expect(self,EXP(CloseBracket));if(self->failed)return NULL;
        }done_2:;}
        Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Array);
        k->inner = elt_ty;
        k->len = length;
        return k;
    }}
    {bool condition_2=(rp_eat(self,EXP(CloseBracket)));if(self->failed)return NULL;if (condition_2) {
        Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Slice);
        k->inner = elt_ty;
        return k;
    }}
    return rp_maybe_recover_array_ty_without_semi(self,elt_ty);
}
Ty * rp_maybe_recover_array_ty_without_semi(Parser *self,Ty * elt_ty){
    Span span=self->st_.token.span;
    PErr err=(PErr){.msg=rust_concat(self->arena_,SV_LIT("expected `;` or `]`, found "),rp_token_descr(self,self->st_.token)),.span=span};
    if (!rp_may_recover(self)) {rp_raise(self,err);return NULL;}

    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    // Consume common erroneous separators.
    {bool condition_1=(!rp_eat(self,EXP(Comma)));if(self->failed)return NULL;if (condition_1)
        {bool condition_2=(!rp_eat(self,EXP(Colon)));if(self->failed)return NULL;if (condition_2) {(void)rp_eat(self,EXP(Star));if(self->failed)return NULL;}}}
    AnonConst length=(AnonConst){0};
    {{
        length = rp_parse_expr_anon_const(self,true);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        {rp_raise(self,err);return NULL;}
    }done_1:;}
    {{
        rp_expect(self,EXP(CloseBracket));if(self->failed)goto recover_2;
    }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        {rp_raise(self,err);return NULL;}
    }done_2:;}
    rp_emit_err(self,err);
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Array);
    k->inner = elt_ty;
    k->len = length;
    return k;
}
static Ident rp_parse_borrowed_pointee_part(Parser *self){ return rp_parse_ident(self); }
static void rp_parse_borrowed_pointee_part_read(Parser *self,void *data,void *out){(void)data;*(Ident *)out=rp_parse_borrowed_pointee_part(self);if(self->failed)return ;}
static IdentVec rp_parse_borrowed_pointee_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){IdentVec list={0};list.items=rp_sequence(self,data,rp_parse_borrowed_pointee_part_read,sizeof(Ident),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (IdentVec){0};list.cap=list.len;return list;}
Ty * rp_parse_borrowed_pointee(Parser *self){
    Span and_span=self->st_.prev_token.span;
    bool has_lifetime=false;
    Lifetime opt_lifetime=(Lifetime){0};
    if (rp_check_lifetime(self)) {
        opt_lifetime = rp_expect_lifetime(self);if(self->failed)return NULL;
        has_lifetime = true;
    }
    PinnednessMutabilityPair pm=rp_parse_pin_and_mut(self);if(self->failed)return NULL;
    Mutability mutbl=pm.second;
    if (rp_tok_is_lifetime(self,self->st_.token) && mutbl == Mutability_Mut && !has_lifetime) {
        // A lifetime is invalid here: it would be part of a bare trait bound, which requires
        // it to be followed by a plus, but we disallow plus in the pointee type.
        // So we can handle this case as an error here, and suggest `'a mut`.
        // If there *is* a plus next though, handling the error later provides better suggestions
        // (like adding parentheses)
        if (!(rp_tok_is_like_plus(self,rp_look_ahead_tok(self,1)))) {
            Span lifetime_span=self->st_.token.span;
            rp_emit(self,SV_LIT("lifetime must precede `mut`"),span_to(and_span,lifetime_span));
            opt_lifetime = rp_expect_lifetime(self);if(self->failed)return NULL;
            has_lifetime = true;
        }
    } else if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Dyn) && mutbl == Mutability_Not &&
               (rp_tok_is_keyword(self,rp_look_ahead_tok(self,1),RUST_KW_Mut))) {
        // We have `&dyn mut ...`, which is invalid and should be `&mut dyn ...`.
        Span span=span_to(and_span,rp_look_ahead_tok(self,1).span);
        rp_emit(self,SV_LIT("`mut` must precede `dyn`"),span);
        // Recovery
        mutbl = Mutability_Mut;
        Token dyn_tok=self->st_.token;
        Spacing dyn_sp=self->st_.token_spacing;
        rp_bump(self);if(self->failed)return NULL;
        rp_bump_with(self,dyn_tok,dyn_sp);
    }
    Ty * ty=rp_parse_ty_no_plus(self);if(self->failed)return NULL;
    if (self->st_.token.kind == RUST_TOK_Dot && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBrace)) {
        // & [mut] (pin) Type.{fields} -- view types (unstable).
        rp_bump(self);if(self->failed)return NULL;
        (void)rp_parse_borrowed_pointee_part_list(self,NULL,EXP(OpenBrace),EXP(CloseBrace),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return NULL;
    }
    Ty * k=rp_mk_ty(self,(Span){0},pm.first == Pinnedness_Pinned ? RUST_AST_TY_PinnedRef : RUST_AST_TY_Ref);
    k->has_lifetime = has_lifetime;
    k->lifetime = opt_lifetime;
    k->mutbl = mutbl;
    k->inner = ty;
    return k;
}
PinnednessMutabilityPair rp_parse_pin_and_mut(Parser *self){
    if (rp_tok_is_ident_named(self,self->st_.token,SV_LIT("pin")) && (rp_tok_is_mutability(self,rp_look_ahead_tok(self,1)))) {
        {bool condition_1=(!rp_eat_keyword(self,SYM(Pin)));if(self->failed)return (PinnednessMutabilityPair){0};if (condition_1) {rp_bump(self);if(self->failed)return (PinnednessMutabilityPair){0};}}
        MaybeMutability m=rp_parse_mut_or_const(self);if(self->failed)return (PinnednessMutabilityPair){0};
        return (PinnednessMutabilityPair){Pinnedness_Pinned,m.has ? m.value : Mutability_Not};
    }
    return (PinnednessMutabilityPair){Pinnedness_Not,rp_parse_mutability(self)};
}
Ty * rp_parse_typeof_ty(Parser *self,Span lo){
    rp_expect(self,EXP(OpenParen));if(self->failed)return NULL;
    (void)rp_parse_expr_anon_const(self,false);if(self->failed)return NULL;
    rp_expect(self,EXP(CloseParen));if(self->failed)return NULL;
    Span span=span_to(lo,self->st_.prev_token.span);
    rp_emit(self,SV_LIT("`typeof` is a reserved keyword but unimplemented"),span);
    return rp_mk_ty(self,(Span){0},RUST_AST_TY_Err);
}
static bool rp_parse_builtin_ty_part(Parser *self,Ty * *capture_res,Span lo,Ident ident){
        if (sv_eq(ident.name,SV_LIT("field_of"))) {
            (*capture_res) = rp_parse_ty_field_of(self,lo);if(self->failed)return false;
            return true;
        }
        return false;
    }
static void rp_parse_builtin_ty_part_invoke(Parser *self,Ty * *capture_res){Span lo=self->st_.token.span;rp_bump(self);if(self->failed)return ;rp_bump(self);if(self->failed)return ;if(self->st_.token.kind!=RUST_TOK_Ident||self->st_.token.raw){rp_fail(self,SV_LIT("expected identifier after `builtin #`"),self->st_.token.span);return ;}Ident ident=rp_tok_ident(self,self->st_.token);rp_bump(self);if(self->failed)return ;rp_expect(self,EXP(OpenParen));if(self->failed)return ;bool known=rp_parse_builtin_ty_part(self,capture_res,lo,ident);if(self->failed)return ;if(!known){rp_fail(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("unknown `builtin #` construct `"),ident.name),SV_LIT("`")),span_to(lo,ident.span));return ;}rp_expect(self,EXP(CloseParen));if(self->failed)return ;}
Ty * rp_parse_builtin_ty(Parser *self){
    Ty * res=NULL;
    rp_parse_builtin_ty_part_invoke(self,&res);if(self->failed)return NULL;
    return res;
}
Ty * rp_parse_ty_field_of(Parser *self,Span lo){
    (void)lo;
    Ty * container=rp_parse_ty(self);if(self->failed)return NULL;
    rp_expect(self,EXP(Comma));if(self->failed)return NULL;

    IdentVec fields=rp_parse_floating_field_access(self);if(self->failed)return NULL;
    (void)rp_eat_noexpect(self,RUST_TOK_Comma);if(self->failed)return NULL;

    {{
        rp_expect_one_of(self,(ExpTokList){0},(ExpTokList){(ExpTok[]){EXP(CloseParen)},1});if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
        rp_emit_err(self,e);
    }done_1:;}
    if (rp_may_recover(self)) {
        while (!rp_tok_is_close_delim_or_eof(self,self->st_.token)) {rp_bump(self);if(self->failed)return NULL;}
    }

    if ((!fields.len)) {rp_fail(self,SV_LIT("`field_of!` expects dot-separated field and variant names"),self->st_.token.span);return NULL;}
    if (fields.len > 2) {rp_fail(self,SV_LIT("`field_of!` only supports a single field or a variant with a field"),fields.items[0].span);return NULL;}
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_FieldOf);
    k->inner = container;
    if (fields.len == 1) {
        k->field = fields.items[0];
    } else {
        k->has_variant = true;
        k->variant = fields.items[0];
        k->field = fields.items[1];
    }
    return k;
}
Ty * rp_parse_ty_fn_ptr(Parser *self,Span lo,GenericParamPtrVec params,OptSpan param_insertion_point,RecoverReturnSign recover_return_sign){
    Visibility inherited_vis=(Visibility)INIT_Visibility;
    Span span_start=self->st_.token.span;
    FnHeader header=rp_parse_fn_front_matter(self,inherited_vis,Case_Sensitive,FrontMatterParsingMode_FunctionPtrType);if(self->failed)return NULL;
    if (rp_may_recover(self) && self->st_.token.kind == RUST_TOK_Lt) {rp_recover_fn_ptr_with_generics(self,lo,&params,param_insertion_point);if(self->failed)return NULL;}
    FnParseMode mode=(FnParseMode)INIT_FnParseMode;
    mode.req_name = ReqName_Never;
    mode.context = FnContext_Free;
    mode.req_body = false;
    FnDecl * decl=rp_parse_fn_decl(self,mode,AllowPlus_No,recover_return_sign);if(self->failed)return NULL;
    Span decl_span=span_to(span_start,self->st_.prev_token.span);
    FnPtrTy * f=rust_copy(self->arena_,&(FnPtrTy){0},sizeof(FnPtrTy));
    f->ext = header.ext;
    f->safety = header.safety;
    f->generic_params = params;
    f->decl = decl;
    f->decl_span = decl_span;
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_FnPtr);
    k->fn_ptr = f;
    return k;
}
void rp_recover_fn_ptr_with_generics(Parser *self,Span lo,GenericParamPtrVec * params,OptSpan param_insertion_point){
    (void)lo;
    (void)param_insertion_point;
    Generics generics=rp_parse_generics(self);if(self->failed)return ;
    rp_emit(self,SV_LIT("function pointer types may not have generic parameters"),generics.span);
    for(size_t item1=0;item1<generics.params.len;++item1){GenericParam * p=generics.params.items[item1];if (p->kind == GenericParam_Lifetime) arena_push(self->arena_,params,(p));}
}
Ty * rp_parse_impl_ty(Parser *self,bool * impl_dyn_multi){
    if (rp_tok_is_lifetime(self,self->st_.token)) {
        Token t=rp_look_ahead_tok(self,1);
        if (t.kind == RUST_TOK_Ident) {
            // Ident's Display: `r#` for raw identifiers and for reserved names.
            Ident id=rp_tok_ident(self,t);
            StrView name=rust_concat(self->arena_,(t.raw || rp_ident_is_raw_guess(self,id) ? SV_LIT("r#") : SV_LIT("")),t.sym);
            rp_emit(self,rust_concat(self->arena_,SV_LIT("expected `+` between lifetime and "),name),self->st_.token.span);
        }
    }
    // Always parse bounds greedily for better error recovery.
    GenericBounds bounds=rp_parse_generic_bounds(self);if(self->failed)return NULL;
    (*impl_dyn_multi) = bounds.len > 1 || self->st_.prev_token.kind == RUST_TOK_Plus;
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_ImplTrait);
    k->bounds = bounds;
    return k;
}
static PreciseCapturingArg rp_parse_use_bound_part(Parser *self){
            PreciseCapturingArg a=(PreciseCapturingArg){0};
            if (rp_check_keyword(self,KW(SelfUpper))) {
                rp_bump(self);if(self->failed)return (PreciseCapturingArg){0};
                Ident id=rp_tok_ident(self,self->st_.prev_token);
                a.path = rp_mk_path(self,id.span);
                PathSegment s=(PathSegment){0};
                s.ident = id;
                arena_push(self->arena_,&a.path->segments,(s));
            } else if (rp_check_ident(self)) {
                Ident id=rp_parse_ident(self);if(self->failed)return (PreciseCapturingArg){0};
                a.path = rp_mk_path(self,id.span);
                PathSegment s=(PathSegment){0};
                s.ident = id;
                arena_push(self->arena_,&a.path->segments,(s));
            } else if (rp_check_lifetime(self)) {
                a.is_lifetime = true;
                a.lifetime = rp_expect_lifetime(self);if(self->failed)return (PreciseCapturingArg){0};
            } else {
                rp_unexpected_any(self);return (PreciseCapturingArg){0};
            }
            return a;
        }
static void rp_parse_use_bound_part_read(Parser *self,void *data,void *out){(void)data;*(PreciseCapturingArg *)out=rp_parse_use_bound_part(self);if(self->failed)return ;}
static PreciseCapturingArgVec rp_parse_use_bound_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){PreciseCapturingArgVec list={0};list.items=rp_sequence(self,data,rp_parse_use_bound_part_read,sizeof(PreciseCapturingArg),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (PreciseCapturingArgVec){0};list.cap=list.len;return list;}
GenericBound rp_parse_use_bound(Parser *self,Span lo,bool parens){
    rp_expect_lt(self);if(self->failed)return (GenericBound){0};
    PreciseCapturingArgVec args=rp_parse_use_bound_part_list(self,NULL,(ExpTok){0},(ExpTok){0},(ExpTokList){(ExpTok[]){EXP(Gt)},1},(TokList){(Tok[]){RUST_TOK_Ge,RUST_TOK_Shr,RUST_TOK_Shr},3},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return (GenericBound){0};
    rp_expect_gt(self);if(self->failed)return (GenericBound){0};

    if (parens) {
        rp_expect(self,EXP(CloseParen));if(self->failed)return (GenericBound){0};
        rp_report_parenthesized_bound(self,lo,self->st_.prev_token.span,"precise capturing lists");
    }
    GenericBound b=(GenericBound){0};
    b.kind = GenericBound_Use;
    b.use_args = args;
    b.use_span = span_to(lo,self->st_.prev_token.span);
    return b;
}
bool rp_is_explicit_dyn_type(Parser *self){
    return rp_check_keyword(self,KW(Dyn)) &&
           (self->edition_ >= RUST_EDITION_E2018 ||
            (rp_can_begin_dyn_bound_in_edition_2015(self,rp_look_ahead_tok(self,1))));
}
Ty * rp_parse_dyn_ty(Parser *self,bool * impl_dyn_multi){
    rp_bump(self);if(self->failed)return NULL;  // `dyn`
    // Always parse bounds greedily for better error recovery.
    GenericBounds bounds=rp_parse_generic_bounds(self);if(self->failed)return NULL;
    (*impl_dyn_multi) = bounds.len > 1 || self->st_.prev_token.kind == RUST_TOK_Plus;
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_TraitObject);
    k->bounds = bounds;
    k->dyn_syntax = true;
    return k;
}
Ty * rp_parse_path_start_ty(Parser *self,Span lo,AllowPlus allow_plus,const Generics * ty_generics){
    // Simple path
    Path * path=rp_parse_path_inner(self,PathStyle_Type,ty_generics);if(self->failed)return NULL;
    {bool condition_1=(rp_eat(self,EXP(Bang)));if(self->failed)return NULL;if (condition_1) {
        // Macro invocation in type position
        MacCall * mac=rust_copy(self->arena_,&(MacCall){0},sizeof(MacCall));
        mac->path = path;
        mac->args = rp_parse_delim_args(self);if(self->failed)return NULL;
        Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_MacCall);
        k->mac = mac;
        return k;
    }}
    if (allow_plus == AllowPlus_Yes && rp_check_plus(self)) {
        // `Trait1 + Trait2 + 'a`
        return rp_parse_remaining_bounds_path(self,(GenericParamPtrVec){0},path,lo,true,false);
    }
    // Just a type path.
    Ty * k=rp_mk_ty(self,(Span){0},RUST_AST_TY_Path);
    k->path = path;
    return k;
}
GenericBounds rp_parse_generic_bounds(Parser *self){ return rp_parse_generic_bounds_common(self,AllowPlus_Yes); }
GenericBounds rp_parse_generic_bounds_common(Parser *self,AllowPlus allow_plus){
    GenericBounds bounds=(GenericBounds){0};

    // In addition to looping while we find generic bounds:
    // We continue even if we find a keyword. This is necessary for error recovery on,
    // for example, `impl fn()`. The only keyword that can go after generic bounds is
    // `where`, so stop if it's it.
    // We also continue if we find types (not traits), again for error recovery.
    for (;;) {
        bool go=rp_can_begin_bound(self);
        if (!go && rp_may_recover(self))
            go = rp_tok_can_begin_type(self,self->st_.token) || (rp_tok_is_reserved_ident(self,self->st_.token) && !rp_tok_is_keyword(self,self->st_.token,RUST_KW_Where));
        if (!go) break;
        if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Dyn)) {
            // Account for `&dyn Trait + dyn Other`.
            rp_bump(self);if(self->failed)return (GenericBounds){0};
            rp_emit(self,SV_LIT("invalid `dyn` keyword"),self->st_.prev_token.span);
        }
        {GenericBound parsed=rp_parse_generic_bound(self);if(self->failed)return (GenericBounds){0};arena_push(self->arena_,&bounds,parsed);}
        {bool condition_1=(allow_plus == AllowPlus_No || !rp_eat_plus(self));if(self->failed)return (GenericBounds){0};if (condition_1) break;}
    }
    return bounds;
}
bool rp_can_begin_bound(Parser *self){
    return rp_check_path(self) || rp_check_lifetime(self) || rp_check(self,EXP(Bang)) || rp_check(self,EXP(Question)) || rp_check(self,EXP(Tilde)) ||
           rp_check_keyword(self,KW(For)) || rp_check(self,EXP(OpenParen)) || rp_can_begin_maybe_const_bound(self) ||
           rp_check_keyword(self,KW(Const)) || rp_check_keyword(self,KW(Async)) || rp_check_keyword(self,KW(Use));
}
bool rp_can_begin_maybe_const_bound(Parser *self){
    return rp_check(self,EXP(OpenBracket)) && (rp_tok_is_keyword(self,rp_look_ahead_tok(self,1),RUST_KW_Const)) &&
           (rp_look_ahead_tok(self,2).kind == RUST_TOK_CloseBracket);
}
GenericBound rp_parse_generic_bound(Parser *self){
    Token leading_token=self->st_.prev_token;
    Span lo=self->st_.token.span;

    // We only admit parenthesized *trait* bounds. However, we want to gracefully recover from
    // other kinds of parenthesized bounds, so parse the opening parenthesis *here*.
    //
    // In the future we might want to lift this syntactic restriction and
    // introduce "`GenericBound::Paren(Box<GenericBound>)`".
    bool parens=rp_eat(self,EXP(OpenParen));if(self->failed)return (GenericBound){0};

    if (rp_tok_is_lifetime(self,self->st_.token)) return rp_parse_lifetime_bound(self,lo,parens);
    {bool condition_1=(rp_eat_keyword(self,KW(Use)));if(self->failed)return (GenericBound){0};if (condition_1) return rp_parse_use_bound(self,lo,parens);}
    return rp_parse_trait_bound(self,lo,parens,leading_token);
}
GenericBound rp_parse_lifetime_bound(Parser *self,Span lo,bool parens){
    Lifetime lt=rp_expect_lifetime(self);if(self->failed)return (GenericBound){0};
    if (parens) {
        rp_expect(self,EXP(CloseParen));if(self->failed)return (GenericBound){0};
        rp_report_parenthesized_bound(self,lo,self->st_.prev_token.span,"lifetime bounds");
    }
    GenericBound b=(GenericBound){0};
    b.kind = GenericBound_Outlives;
    b.lifetime = lt;
    return b;
}
void rp_report_parenthesized_bound(Parser *self,Span lo,Span hi,const char * kind){
    rp_emit(self,rust_concat(self->arena_,sv_from_cstr(kind),SV_LIT(" may not be parenthesized")),span_to(lo,hi));
}
static void rp_error_lt_bound_with_modifiers_modifier_lifetime(Parser *self,Span sp,StrView m){
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`"),m),SV_LIT("` may only modify trait bounds, not lifetime bounds")),sp);
    }
void rp_error_lt_bound_with_modifiers(Parser *self,TraitBoundModifiers modifiers,OptSpan binder_span){
    
    if (modifiers.constness != BoundConstnessKind_Never) {
        rp_error_lt_bound_with_modifiers_modifier_lifetime(self,modifiers.constness_span,sv_from_cstr(constness_str(modifiers.constness)));
        return;
    }
    if (modifiers.polarity != BoundPolarityKind_Positive) {
        rp_error_lt_bound_with_modifiers_modifier_lifetime(self,modifiers.polarity_span,sv_from_cstr(polarity_str(modifiers.polarity)));
        return;
    }
    if (modifiers.async_) {
        rp_error_lt_bound_with_modifiers_modifier_lifetime(self,modifiers.async_span,SV_LIT("async"));
        return;
    }
    if (binder_span.has) rp_error_lt_bound_with_modifiers_modifier_lifetime(self,binder_span.span,SV_LIT("for<...>"));
}
TraitBoundModifiers rp_parse_trait_bound_modifiers(Parser *self){
    TraitBoundModifiers m=(TraitBoundModifiers){0};
    Span modifier_lo=self->st_.token.span;
    rp_parse_bound_constness(self,&m);if(self->failed)return (TraitBoundModifiers){0};

    {bool condition_1=(self->edition_ >= RUST_EDITION_E2018 && rp_eat_keyword(self,KW(Async)));if(self->failed)return (TraitBoundModifiers){0};if (condition_1) {
        m.async_ = true;
        m.async_span = self->st_.prev_token.span;
    } else if (rp_may_recover(self) && self->edition_ == RUST_EDITION_E2015 && rp_is_kw_followed_by_ident(self,RUST_KW_Async)) {
        rp_bump(self);if(self->failed)return (TraitBoundModifiers){0};  // eat `async`
        rp_emit(self,SV_LIT("`async` trait bounds are only allowed in Rust 2018 or later"),self->st_.prev_token.span);
        m.async_ = true;
        m.async_span = self->st_.prev_token.span;
    }}
    Span modifier_hi=self->st_.prev_token.span;
    (void)modifier_lo;
    (void)modifier_hi;

    {bool condition_2=(rp_eat(self,EXP(Question)));if(self->failed)return (TraitBoundModifiers){0};if (condition_2) {
        m.polarity = BoundPolarityKind_Maybe;
        m.polarity_span = self->st_.prev_token.span;
    } else {bool condition_3=(rp_eat(self,EXP(Bang)));if(self->failed)return (TraitBoundModifiers){0};if (condition_3) {
        m.polarity = BoundPolarityKind_Negative;
        m.polarity_span = self->st_.prev_token.span;
    }}}

    // Enforce the mutual-exclusivity of `const`/`async` and `?`/`!`.
    if (m.polarity != BoundPolarityKind_Positive && (m.async_ || m.constness != BoundConstnessKind_Never)) {
        StrView constness=sv_from_cstr(constness_str(m.constness));
        StrView asyncness=(m.async_?SV_LIT("async"):SV_LIT(""));
        StrView glue=((!(!constness.len) && !(!asyncness.len))?SV_LIT(" "):SV_LIT(""));
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`"),constness),glue),asyncness),SV_LIT("` trait not allowed with `")),sv_from_cstr(polarity_str(m.polarity))),SV_LIT("` trait polarity modifier")),m.polarity_span);
    }
    return m;
}
void rp_parse_bound_constness(Parser *self,TraitBoundModifiers * m){
    // FIXME(const_trait_impl): remove `~const` parser support once bootstrap has the new syntax
    // in rustfmt
    {bool condition_1=(rp_eat(self,EXP(Tilde)));if(self->failed)return ;if (condition_1) {
        Span tilde=self->st_.prev_token.span;
        rp_expect_keyword(self,KW(Const));if(self->failed)return ;
        m->constness = BoundConstnessKind_Maybe;
        m->constness_span = span_to(tilde,self->st_.prev_token.span);
    } else if (rp_can_begin_maybe_const_bound(self)) {
        Span start=self->st_.token.span;
        rp_bump(self);if(self->failed)return ;
        rp_expect_keyword(self,KW(Const));if(self->failed)return ;
        rp_bump(self);if(self->failed)return ;
        m->constness = BoundConstnessKind_Maybe;
        m->constness_span = span_to(start,self->st_.prev_token.span);
    } else {bool condition_2=(rp_eat_keyword(self,KW(Const)));if(self->failed)return ;if (condition_2) {
        m->constness = BoundConstnessKind_Always;
        m->constness_span = self->st_.prev_token.span;
    }}}
}
GenericBound rp_parse_trait_bound(Parser *self,Span lo,bool parens,Token leading_token){
    GenericParamPtrVecOptSpanPair hb=rp_parse_higher_ranked_binder(self);if(self->failed)return (GenericBound){0};
    GenericParamPtrVec bound_vars=hb.first;
    OptSpan binder_span=hb.second;

    Span modifiers_lo=self->st_.token.span;
    TraitBoundModifiers modifiers=rp_parse_trait_bound_modifiers(self);if(self->failed)return (GenericBound){0};
    Span modifiers_span=span_to(modifiers_lo,self->st_.prev_token.span);
    (void)modifiers_span;

    if (binder_span.has && modifiers.polarity != BoundPolarityKind_Positive) {
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`for<...>` binder not allowed with `"),sv_from_cstr(polarity_str(modifiers.polarity))),SV_LIT("` trait polarity modifier")),modifiers.polarity_span);
    }

    // Recover erroneous lifetime bound with modifiers or binder.
    // e.g. `T: for<'a> 'a` or `T: [const] 'a`.
    if (rp_tok_is_lifetime(self,self->st_.token)) {
        rp_error_lt_bound_with_modifiers(self,modifiers,binder_span);
        return rp_parse_lifetime_bound(self,lo,parens);
    }

    GenericParamPtrVecOptSpanPair more=rp_parse_higher_ranked_binder(self);if(self->failed)return (GenericBound){0};
    if (more.second.has) {
        for(size_t j=0;j<more.first.len;++j)arena_push(self->arena_,&bound_vars,(more.first.items[j]));
        rp_emit(self,SV_LIT("`for<...>` binder should be placed before trait bound modifiers"),more.second.span);
    }

    Path * path=NULL;
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Fn) && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenParen))
        {path = rp_recover_path_from_fn(self);if(self->failed)return (GenericBound){0};}
    if (path) {
    } else if (!rp_tok_is_path_start(self,self->st_.token) && rp_tok_can_begin_type(self,self->st_.token)) {
        Ty * ty=rp_parse_ty_no_plus(self);if(self->failed)return (GenericBound){0};
        // Instead of finding a path (a trait), we found a type.
        PErr err=(PErr){.msg=SV_LIT("expected a trait, found type"),.span=ty->span};
        // If we can recover, try to extract a path from the type. Note
        // that we do not use the try operator when parsing the type because
        // if it fails then we get a parser error which we don't want (we're trying
        // to recover from errors, not make more).
        if (!rp_may_recover(self)) {rp_raise(self,err);return (GenericBound){0};}
        if (ty->kind == RUST_AST_TY_Ptr || ty->kind == RUST_AST_TY_Ref) {
            const Ty * peeled=ty;
            while ((peeled->kind == RUST_AST_TY_Ref || peeled->kind == RUST_AST_TY_Ptr) && peeled->inner) peeled = peeled->inner;
            if (peeled->kind != RUST_AST_TY_Path) {rp_raise(self,err);return (GenericBound){0};}
            path = peeled->path;
        } else if (ty->kind == RUST_AST_TY_ImplTrait && !(!ty->bounds.len) && ty->bounds.items[0].kind == GenericBound_Trait) {
            path = ty->bounds.items[0].trait.trait_ref;
        } else {
            {rp_raise(self,err);return (GenericBound){0};}
        }
        rp_emit_err(self,err);
    } else {
        path = rp_parse_path(self,PathStyle_Type);if(self->failed)return (GenericBound){0};
    }

    if (rp_may_recover(self) && self->st_.token.kind == RUST_TOK_OpenParen) {rp_recover_fn_trait_with_lifetime_params(self,path,&bound_vars);if(self->failed)return (GenericBound){0};}

    if (parens) {
        // Someone has written something like `&dyn (Trait + Other)`. The correct code
        // would be `&(dyn Trait + Other)`
        if (rp_tok_is_like_plus(self,self->st_.token) && rp_tok_is_keyword(self,leading_token,RUST_KW_Dyn)) {
            (void)rp_parse_remaining_bounds(self,(GenericBounds){0},true);if(self->failed)return (GenericBound){0};
            rp_expect(self,EXP(CloseParen));if(self->failed)return (GenericBound){0};
            rp_emit(self,SV_LIT("incorrect parentheses around trait bounds"),lo);
        } else {
            rp_expect(self,EXP(CloseParen));if(self->failed)return (GenericBound){0};
        }
    }

    GenericBound b=(GenericBound){0};
    b.kind = GenericBound_Trait;
    b.trait.bound_generic_params = bound_vars;
    b.trait.modifiers = modifiers;
    b.trait.trait_ref = path;
    b.trait.span = span_to(lo,self->st_.prev_token.span);
    b.trait.parens = parens;
    return b;
}
Path * rp_recover_path_from_fn(Parser *self){
    Span fn_token_span=self->st_.token.span;
    rp_bump(self);if(self->failed)return NULL;
    Span args_lo=self->st_.token.span;
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    FnParseMode mode=(FnParseMode)INIT_FnParseMode;
    mode.req_name = ReqName_Never;
    mode.context = FnContext_Free;
    mode.req_body = false;
    {{
        FnDecl * decl=rp_parse_fn_decl(self,mode,AllowPlus_No,RecoverReturnSign_OnlyFatArrow);if(self->failed)goto recover_1;
        rp_emit(self,SV_LIT("expected identifier, found keyword `fn`"),fn_token_span);
        Path * path=rp_mk_path(self,span_to(fn_token_span,self->st_.prev_token.span));
        PathSegment seg=(PathSegment){0};
        seg.ident.name=SV_LIT("Fn");
        seg.ident.span = fn_token_span;
        GenericArgs * args=rust_copy(self->arena_,&(GenericArgs){0},sizeof(GenericArgs));
        args->kind = GenericArgs_Parenthesized;
        args->span = span_to(args_lo,self->st_.prev_token.span);
        for(size_t item2=0;item2<decl->inputs.len;++item2){Param * p=decl->inputs.items[item2];arena_push(self->arena_,&args->inputs,(p->ty));}
        Span out_span=decl->output.ty ? decl->output.ty->span : decl->output.span;
        args->inputs_span = span_until(args_lo,out_span);
        args->output = decl->output;
        seg.args = args;
        arena_push(self->arena_,&path->segments,(seg));
        return path;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        return NULL;
    }done_1:;}
    return NULL;
}
GenericParamPtrVecOptSpanPair rp_parse_higher_ranked_binder(Parser *self){
    {bool condition_1=(rp_eat_keyword(self,KW(For)));if(self->failed)return (GenericParamPtrVecOptSpanPair){0};if (condition_1) {
        Span lo=self->st_.token.span;
        rp_expect_lt(self);if(self->failed)return (GenericParamPtrVecOptSpanPair){0};
        GenericParamPtrVec params=rp_parse_generic_params(self);if(self->failed)return (GenericParamPtrVecOptSpanPair){0};
        rp_expect_gt(self);if(self->failed)return (GenericParamPtrVecOptSpanPair){0};
        // We rely on AST validation to rule out invalid cases: There must not be
        // type or const parameters, and parameters must not have bounds.
        return (GenericParamPtrVecOptSpanPair){params,(OptSpan){true,span_to(lo,self->st_.prev_token.span)}};
    }}
    return (GenericParamPtrVecOptSpanPair){(GenericParamPtrVec){0},(OptSpan){0}};
}
void rp_recover_fn_trait_with_lifetime_params(Parser *self,Path * fn_path,GenericParamPtrVec * lifetime_defs){
    if ((!fn_path->segments.len)) return;
    PathSegment * fn_path_segment=&fn_path->segments.items[fn_path->segments.len-1];
    GenericArgs * generic_args=fn_path_segment->args;
    if (!generic_args) return;
    LifetimeVec lifetimes=(LifetimeVec){0};
    if (generic_args->kind == GenericArgs_AngleBracketed)
        for(size_t item1=0;item1<generic_args->args.len;++item1){AngleBracketedArg a=generic_args->args.items[item1];if (!a.is_constraint && a.arg.kind == GenericArg_Lifetime) arena_push(self->arena_,&lifetimes,(a.arg.lifetime));}
    if ((!lifetimes.len)) return;

    bool have_snapshot=self->st_.parsing_generics;
    ParserState snapshot=(ParserState)INIT_ParserState;
    if (have_snapshot) snapshot = rp_create_snapshot_for_diagnostic(self);

    Span inputs_lo=self->st_.token.span;
    FnParseMode mode=(FnParseMode)INIT_FnParseMode;
    mode.req_name = ReqName_Never;
    mode.context = FnContext_Free;
    mode.req_body = false;
    ParamPtrVec params=(ParamPtrVec){0};
    {{
        params = rp_parse_fn_params(self,mode);if(self->failed)goto recover_2;
    }goto done_2;recover_2:;if(self->fatal)return ;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
        if (have_snapshot) {
            rp_restore_snapshot(self,snapshot);
            return;
        }
        {rp_raise(self,caught_2);return ;}
    }done_2:;}
    TyPtrVec inputs=(TyPtrVec){0};
    for(size_t item3=0;item3<params.len;++item3){Param * p=params.items[item3];arena_push(self->arena_,&inputs,(p->ty));}
    Span inputs_span=span_to(inputs_lo,self->st_.prev_token.span);
    FnRetTy output=(FnRetTy){0};
    {{
        output = rp_parse_ret_ty(self,AllowPlus_No,RecoverQPath_No,RecoverReturnSign_No);if(self->failed)goto recover_4;
    }goto done_4;recover_4:;if(self->fatal)return ;PErr caught_4=self->error;(void)caught_4;self->failed=false;{
        if (have_snapshot) {
            rp_restore_snapshot(self,snapshot);
            return;
        }
        {rp_raise(self,caught_4);return ;}
    }done_4:;}
    GenericArgs * args=rust_copy(self->arena_,&(GenericArgs){0},sizeof(GenericArgs));
    args->kind = GenericArgs_Parenthesized;
    args->span = span_to(rp_path_segment_span((*fn_path_segment)),self->st_.prev_token.span);
    args->inputs = inputs;
    args->inputs_span = inputs_span;
    args->output = output;

    if (have_snapshot && self->st_.token.kind != RUST_TOK_Comma && self->st_.token.kind != RUST_TOK_Gt && self->st_.token.kind != RUST_TOK_Plus) {
        // We would expect another bound or the end of type params by now. Most likely we've
        // encountered a `(` *not* representing `Trait()`, but rather the start of the trait's
        // where clause, e.g. `impl<T: Fn<'a>(u8)> Foo<T> where T: ...`.
        rp_restore_snapshot(self,snapshot);
        return;
    }

    Span generic_args_span=generic_args->span;
    fn_path_segment->args = args;

    // Convert parsed `<'a>` in `Fn<'a>` into `for<'a>`.
    for(size_t item5=0;item5<lifetimes.len;++item5){Lifetime lt=lifetimes.items[item5];{
        GenericParam * p=rust_copy(self->arena_,&(GenericParam)INIT_GenericParam,sizeof(GenericParam));
        p->kind = GenericParam_Lifetime;
        p->ident = lt.ident;
        arena_push(self->arena_,lifetime_defs,(p));
    }}
    rp_emit(self,SV_LIT("`Fn` traits cannot take lifetime parameters"),generic_args_span);
}
bool rp_check_lifetime(Parser *self){
    token_type_set_insert(&self->st_.expected_token_types,RUST_EXPECT_Lifetime);
    return rp_tok_is_lifetime(self,self->st_.token);
}
Lifetime rp_expect_lifetime(Parser *self){
    if (rp_tok_is_lifetime(self,self->st_.token)) {
        Lifetime lt=(Lifetime){0};
        lt.ident = rp_tok_ident(self,self->st_.token);
        if (!self->st_.token.raw && rust_lex_kw_is_reserved(self->st_.token.kw,self->edition_) && self->st_.token.kw != RUST_KW_Underscore && self->st_.token.kw != RUST_KW_Static)
            rp_emit(self,SV_LIT("lifetimes cannot use keyword names"),lt.ident.span);
        rp_bump(self);if(self->failed)return (Lifetime){0};
        return lt;
    }
    rp_fail(self,SV_LIT("not a lifetime"),self->st_.token.span);return (Lifetime){0};
}
void rp_maybe_report_ambiguous_plus(Parser *self,bool impl_dyn_multi,const Ty * ty){
    if (impl_dyn_multi) rp_emit(self,SV_LIT("ambiguous `+` in a type"),ty->span);
}
Ty * rp_maybe_recover_from_question_mark(Parser *self,Ty * ty){
    if (self->st_.token.kind == RUST_TOK_Question) {
        rp_bump(self);if(self->failed)return NULL;
        rp_emit(self,SV_LIT("invalid `?` in type"),self->st_.prev_token.span);
        return rp_mk_ty(self,span_to(ty->span,self->st_.prev_token.span),RUST_AST_TY_Err);
    }
    return ty;
}
void rp_maybe_recover_from_bad_type_plus(Parser *self,const Ty * ty){
    // Do not add `+` to expected tokens.
    if (!rp_tok_is_like_plus(self,self->st_.token)) return;
    rp_bump(self);if(self->failed)return ;  // `+`
    (void)rp_parse_generic_bounds(self);if(self->failed)return ;
    rp_emit(self,SV_LIT("expected a path on the left-hand side of `+`"),ty->span);
}
Ty * rp_maybe_recover_from_bad_qpath_ty(Parser *self,Ty * ty){
    if (rp_may_recover(self) && self->st_.token.kind == RUST_TOK_PathSep) {
        QSelfPtrPathPtrPair qp=rp_maybe_recover_from_bad_qpath_stage_2(self,ty->span,ty,PathStyle_Type);if(self->failed)return NULL;
        Ty * r=rp_mk_ty(self,qp.second->span,RUST_AST_TY_Path);
        r->qself = qp.first;
        r->path = qp.second;
        return r;
    }
    return ty;
}
QSelfPtrPathPtrPair rp_maybe_recover_from_bad_qpath_stage_2(Parser *self,Span ty_span,Ty * ty,PathStyle style){
    rp_expect(self,EXP(PathSep));if(self->failed)return (QSelfPtrPathPtrPair){0};
    Path * path=rp_mk_path(self,(Span){0});
    rp_parse_path_segments(self,&path->segments,style,NULL);if(self->failed)return (QSelfPtrPathPtrPair){0};
    path->span = span_to(ty_span,self->st_.prev_token.span);
    rp_emit(self,SV_LIT("missing angle brackets in associated item path"),ty_span);
    QSelf * qself=rust_copy(self->arena_,&(QSelf){0},sizeof(QSelf));
    qself->ty = ty;
    qself->path_span = span_shrink_to_hi(ty_span);  // Use an empty path since `position == 0`.
    qself->position = 0;
    return (QSelfPtrPathPtrPair){qself,path};
}
void rp_maybe_recover_bounds_doubled_colon(Parser *self,const Ty * ty){
    if (ty->kind != RUST_AST_TY_Path || !ty->path) return;
    PathSegmentVec segs=ty->path->segments;
    for (size_t i=0; i + 1 < segs.len; ++i) {
        if (ty->qself && i < ty->qself->position) continue;
        Span a_span=rp_path_segment_span(segs.items[i]);
        Span b_span=rp_path_segment_span(segs.items[i + 1]);
        Span between_span=span_to(span_shrink_to_hi(a_span),span_shrink_to_lo(b_span));
        if (sv_eq(rp_text(self,between_span),SV_LIT(":: ")))
            {rp_fail(self,SV_LIT("expected `:` followed by trait or lifetime"),span_shrink_to_hi(ty->path->span));return ;}
    }
}
