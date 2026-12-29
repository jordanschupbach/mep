// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
static bool should_end_const_arg(Tok kind);
static bool should_end_const_arg(Tok kind){
    return rust_parse_path_const_arg_end(((RustLexTokenKind)kind));
}
Span rp_generic_arg_span(GenericArg a){
    switch (a.kind) {
    case GenericArg_Lifetime: return a.lifetime.ident.span;
    case GenericArg_Type: return a.ty ? a.ty->span : (Span){0};
    case GenericArg_Const: return a.konst.value ? a.konst.value->span : (Span){0};
    }
    return (Span){0};
}
Span rp_angle_arg_span(AngleBracketedArg a){
    if (a.is_constraint) return a.constraint ? a.constraint->span : (Span){0};
    return rp_generic_arg_span(a.arg);
}
Span rp_path_segment_span(PathSegment s){
    if (s.args) return span_to(s.ident.span,s.args->span);
    return s.ident.span;
}
QSelfPtrPathPtrPair rp_parse_qpath(Parser *self,PathStyle style){
    Span lo=self->st_.prev_token.span;
    Ty * ty=rp_parse_ty(self);if(self->failed)return (QSelfPtrPathPtrPair){0};
    Path * path=NULL;
    Span path_span=(Span){0};
    {bool condition_1=(rp_eat_keyword(self,KW(As)));if(self->failed)return (QSelfPtrPathPtrPair){0};if (condition_1) {
        Span path_lo=self->st_.token.span;
        path = rp_parse_path(self,PathStyle_Type);if(self->failed)return (QSelfPtrPathPtrPair){0};
        path_span = span_to(path_lo,self->st_.prev_token.span);
    } else {
        path_span = span_to(self->st_.token.span,self->st_.token.span);
        path = rp_mk_path(self,path_span);
    }}
    rp_expect(self,EXP(Gt));if(self->failed)return (QSelfPtrPathPtrPair){0};
    if (self->st_.unmatched_angle_bracket_count > 0) --self->st_.unmatched_angle_bracket_count;

    bool coupler=rp_is_import_coupler(self);
    {bool condition_2=(!coupler && !rp_recover_colon_before_qpath_proj(self));if(self->failed)return (QSelfPtrPathPtrPair){0};if (condition_2) {rp_expect(self,EXP(PathSep));if(self->failed)return (QSelfPtrPathPtrPair){0};}}

    QSelf * qself=rust_copy(self->arena_,&(QSelf){0},sizeof(QSelf));
    qself->ty = ty;
    qself->path_span = path_span;
    qself->position = path->segments.len;

    if (!coupler) {rp_parse_path_segments(self,&path->segments,style,NULL);if(self->failed)return (QSelfPtrPathPtrPair){0};}
    path->span = span_to(lo,self->st_.prev_token.span);
    return (QSelfPtrPathPtrPair){qself,path};
}
bool rp_recover_colon_before_qpath_proj(Parser *self){
    if (!rp_check_noexpect(self,RUST_TOK_Colon) || (!rp_tok_is_non_reserved_ident(self,rp_look_ahead_tok(self,1))))
        return false;
    rp_bump(self);if(self->failed)return false;  // colon
    rp_emit(self,SV_LIT("found single colon before projection in qualified path"),self->st_.prev_token.span);
    return true;
}
Path * rp_parse_path(Parser *self,PathStyle style){ return rp_parse_path_inner(self,style,NULL); }
Path * rp_parse_path_inner(Parser *self,PathStyle style,const Generics * ty_generics){
    // (The `$path` / `$ty` metavariable cases only arise inside macro expansion.)
    Span lo=self->st_.token.span;
    Path * path=rp_mk_path(self,lo);
    {bool condition_1=(rp_eat_path_sep(self));if(self->failed)return NULL;if (condition_1) {
        PathSegment root=(PathSegment){0};
        root.ident.name=SV_LIT("{{root}}");
        root.ident.span = span_shrink_to_lo(lo);
        arena_push(self->arena_,&path->segments,(root));
    }}
    rp_parse_path_segments(self,&path->segments,style,ty_generics);if(self->failed)return NULL;
    path->span = span_to(lo,self->st_.prev_token.span);
    return path;
}
typedef struct {Parser * parser;PathSegmentVec * segments;const Generics * generics;} rp_parse_path_segments_context;
static void rp_parse_path_segments_part(void * opaque,RustParsePathStyle path_style,bool recover_extra_angles){Parser *self=((rp_parse_path_segments_context*)opaque)->parser;if(self->failed)return ;
            rp_parse_path_segments_context * ctx=((rp_parse_path_segments_context *)opaque);
            PathSegment segment=rp_parse_path_segment(ctx->parser,((PathStyle)path_style),ctx->generics);if(self->failed)return ;
            if (recover_extra_angles) {rp_check_trailing_angle_brackets(ctx->parser,segment,(ExpTokList){(ExpTok[]){EXP(PathSep)},1});if(self->failed)return ;}
            arena_push(self->arena_,ctx->segments,(segment));
        }
static bool rp_parse_path_segments_part_2(void * opaque){Parser *self=((rp_parse_path_segments_context*)opaque)->parser;if(self->failed)return false; return rp_is_import_coupler(((rp_parse_path_segments_context *)opaque)->parser); }
static bool rp_parse_path_segments_part_3(void * opaque){Parser *self=((rp_parse_path_segments_context*)opaque)->parser;if(self->failed)return false; return rp_eat_path_sep(((rp_parse_path_segments_context *)opaque)->parser); }
static bool rp_parse_path_segments_part_4(void * opaque){Parser *self=((rp_parse_path_segments_context*)opaque)->parser;if(self->failed)return false;
            Parser * p=((rp_parse_path_segments_context *)opaque)->parser;
            return rp_may_recover(p) && p->st_.token.kind == RUST_TOK_Colon &&
                   (rp_tok_is_non_reserved_ident(p,rp_look_ahead_tok(p,1)));
        }
static void rp_parse_path_segments_part_5(void * opaque){Parser *self=((rp_parse_path_segments_context*)opaque)->parser;if(self->failed)return ;
            Parser * p=((rp_parse_path_segments_context *)opaque)->parser;
            if (p->st_.token.span.lo == p->st_.prev_token.span.hi &&
                (p->st_.token.span.hi == rp_look_ahead_tok(p,1).span.lo)) {
                rp_bump(p);if(self->failed)return ;
                rp_emit(p,SV_LIT("path separator must be a double colon"),p->st_.prev_token.span);
            }
        }
void rp_parse_path_segments(Parser *self,PathSegmentVec * segments,PathStyle style,const Generics * ty_generics){
    rp_parse_path_segments_context context={.parser=self,.segments=segments,.generics=ty_generics};
    static const RustParsePathOps ops={.append_segment=rp_parse_path_segments_part,.is_import_coupler=rp_parse_path_segments_part_2,.eat_separator=rp_parse_path_segments_part_3,.single_colon_before_identifier=rp_parse_path_segments_part_4,.recover_adjacent_colon=rp_parse_path_segments_part_5};
    rust_parse_path_segments(&ops,&context,((RustParsePathStyle)style));if(self->failed)return ;
}
bool rp_eat_path_sep(Parser *self){
    bool result=rp_eat(self,EXP(PathSep));if(self->failed)return false;
    if (result && rp_may_recover(self)) {
        {bool condition_1=(rp_eat_noexpect(self,RUST_TOK_Colon));if(self->failed)return false;if (condition_1) rp_emit(self,SV_LIT("path separator must be a double colon"),self->st_.prev_token.span);}
    }
    return result;
}
static bool rp_parse_path_segment_is_args_start(Parser *self,Token t){(void)self;
        return rust_parse_path_args_start(((RustLexTokenKind)t.kind));
    }
static bool rp_parse_path_segment_check_args_start(Parser *self){
        token_type_set_insert(&self->st_.expected_token_types,RUST_EXPECT_Lt);
        token_type_set_insert(&self->st_.expected_token_types,RUST_EXPECT_OpenParen);
        return rp_parse_path_segment_is_args_start(self,self->st_.token);
    }
static Ty * rp_parse_path_segment_part(Parser *self){ return rp_parse_path_paren_arg(self); }
static void rp_parse_path_segment_part_read(Parser *self,void *data,void *out){(void)data;*(Ty * *)out=rp_parse_path_segment_part(self);if(self->failed)return ;}
static TyPtrVec rp_parse_path_segment_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){TyPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_path_segment_part_read,sizeof(Ty *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (TyPtrVec){0};list.cap=list.len;return list;}
PathSegment rp_parse_path_segment(Parser *self,PathStyle style,const Generics * ty_generics){
    Ident ident=rp_parse_path_segment_ident(self);if(self->failed)return (PathSegment){0};
    
    

    PathSegment seg=(PathSegment){0};
    seg.ident = ident;
    if (!((style == PathStyle_Type && rp_parse_path_segment_check_args_start(self)) ||
          (style != PathStyle_Mod && rp_check_path_sep_and_look_ahead(self,rp_parse_path_segment_is_args_start))))
        return seg;

    // We use `style == PathStyle::Expr` to check if this is in a recursion or not. If
    // it isn't, then we reset the unmatched angle bracket count as we're about to start
    // parsing a new path.
    if (style == PathStyle_Expr) self->st_.unmatched_angle_bracket_count = 0;

    // Generic arguments are found - `<`, `(`, `::<` or `::(`.
    (void)rp_eat_path_sep(self);if(self->failed)return (PathSegment){0};
    Span lo=self->st_.token.span;
    GenericArgs * args=rust_copy(self->arena_,&(GenericArgs){0},sizeof(GenericArgs));
    {bool condition_1=(rp_eat_lt(self));if(self->failed)return (PathSegment){0};if (condition_1) {
        // `<'a, T, A = U>`
        AngleBracketedArgVec a=rp_parse_angle_args_with_leading_angle_bracket_recovery(self,style,lo,ty_generics);if(self->failed)return (PathSegment){0};
        {{
            rp_expect_gt(self);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return (PathSegment){0};PErr err=self->error;(void)err;self->failed=false;{
            if (self->st_.token.kind == RUST_TOK_Colon && (rp_tok_is_non_reserved_ident(self,rp_look_ahead_tok(self,1))))
                {rp_raise(self,(PErr){.msg=SV_LIT("path separator must be a double colon"),.span=self->st_.token.span});return (PathSegment){0};}
            {rp_raise(self,err);return (PathSegment){0};}
        }done_1:;}
        args->kind = GenericArgs_AngleBracketed;
        args->args = a;
        args->span = span_to(lo,self->st_.prev_token.span);
    } else if (self->st_.token.kind == RUST_TOK_OpenParen && (rp_look_ahead_tok(self,1).kind == RUST_TOK_DotDot)) {
        rp_bump(self);if(self->failed)return (PathSegment){0};  // (
        rp_bump(self);if(self->failed)return (PathSegment){0};  // ..
        rp_expect(self,EXP(CloseParen));if(self->failed)return (PathSegment){0};
        Span span=span_to(lo,self->st_.prev_token.span);
        Span prev_lo=span_shrink_to_hi(self->st_.prev_token.span);
        (void)prev_lo;
        {bool condition_2=(rp_eat_noexpect(self,RUST_TOK_RArrow));if(self->failed)return (PathSegment){0};if (condition_2) {
            Span rlo=self->st_.prev_token.span;
            Ty * ty=rp_parse_ty(self);if(self->failed)return (PathSegment){0};
            rp_emit(self,SV_LIT("return type not allowed with return type notation"),span_to(rlo,ty->span));
        }}
        args->kind = GenericArgs_ParenthesizedElided;
        args->span = span;
    } else {
        // `(T, U) -> R`
        Token prev_token_before_parsing=self->st_.prev_token;
        bool have_snapshot=false;
        ParserState snapshot=(ParserState)INIT_ParserState;
        if (rp_may_recover(self) && prev_token_before_parsing.kind == RUST_TOK_PathSep &&
            ((style == PathStyle_Expr && rp_tok_can_begin_expr(self,self->st_.token)) ||
             (style == PathStyle_Pat && rp_tok_can_begin_pattern(self,self->st_.token,false)))) {
            snapshot = rp_create_snapshot_for_diagnostic(self);
            have_snapshot = true;
        }
        TyPtrVec inputs=(TyPtrVec){0};
        {{
            inputs = rp_parse_path_segment_part_list(self,NULL,EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)goto recover_2;
        }goto done_2;recover_2:;if(self->fatal)return (PathSegment){0};PErr error=self->error;(void)error;self->failed=false;{
            if (prev_token_before_parsing.kind == RUST_TOK_PathSep && have_snapshot) {
                // recover_fn_call_leading_path_sep only adds a suggestion, but it
                // parses on the snapshot (whose own errors are reported).
                ParserState cur=self->st_;
                self->st_ = snapshot;
                rp_recover_fn_call_leading_path_sep(self,style);if(self->failed)return (PathSegment){0};
                self->st_ = cur;
            }
            {rp_raise(self,error);return (PathSegment){0};}
        }done_2:;}
        Span inputs_span=span_to(lo,self->st_.prev_token.span);
        FnRetTy output=rp_parse_ret_ty(self,AllowPlus_No,RecoverQPath_No,RecoverReturnSign_No);if(self->failed)return (PathSegment){0};
        args->kind = GenericArgs_Parenthesized;
        args->span = span_to(ident.span,self->st_.prev_token.span);
        args->inputs = inputs;
        args->inputs_span = inputs_span;
        args->output = output;
    }}
    seg.args = args;
    return seg;
}
Ty * rp_parse_path_paren_arg(Parser *self){
    FnParseMode mode=(FnParseMode)INIT_FnParseMode;
    mode.req_name = ReqName_Never;
    mode.context = FnContext_Free;
    mode.req_body = false;
    Param * param=rp_parse_param_general(self,mode,false,false);if(self->failed)return NULL;
    if (param->pat && param->pat->kind != RUST_AST_PAT_Missing)
        rp_emit(self,SV_LIT("`Trait(...)` syntax does not support named parameters"),param->pat->span);
    if (param->ty && param->ty->kind == RUST_AST_TY_CVarArgs)
        rp_emit(self,SV_LIT("`Trait(...)` syntax does not support c_variadic parameters"),param->pat ? param->pat->span : param->ty->span);
    if (!(!param->attrs.len)) rp_emit(self,SV_LIT("`Trait(...)` syntax does not support attributes in parameters"),param->attrs.items[0].span);
    return param->ty;
}
Ident rp_parse_path_segment_ident(Parser *self){
    if (self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && rp_tok_is_path_segment_keyword(self,self->st_.token)) {
        Ident id=rp_tok_ident(self,self->st_.token);
        rp_bump(self);if(self->failed)return (Ident){0};
        return id;
    }
    return rp_parse_ident(self);
}
static Expr * rp_recover_fn_call_leading_path_sep_part(Parser *self){ return rp_parse_expr(self); }
static void rp_recover_fn_call_leading_path_sep_part_read(Parser *self,void *data,void *out){(void)data;*(Expr * *)out=rp_recover_fn_call_leading_path_sep_part(self);if(self->failed)return ;}
static ExprPtrVec rp_recover_fn_call_leading_path_sep_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){ExprPtrVec list={0};list.items=rp_sequence(self,data,rp_recover_fn_call_leading_path_sep_part_read,sizeof(Expr *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (ExprPtrVec){0};list.cap=list.len;return list;}
static Pat * rp_recover_fn_call_leading_path_sep_part_2(Parser *self){
                return rp_parse_pat_allow_top_guard(self,Expected_None,RecoverComma_No,RecoverColon_No,CommaRecoveryMode_LikelyTuple);
            }
static void rp_recover_fn_call_leading_path_sep_part_2_read(Parser *self,void *data,void *out){(void)data;*(Pat * *)out=rp_recover_fn_call_leading_path_sep_part_2(self);if(self->failed)return ;}
static PatPtrVec rp_recover_fn_call_leading_path_sep_part_2_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){PatPtrVec list={0};list.items=rp_sequence(self,data,rp_recover_fn_call_leading_path_sep_part_2_read,sizeof(Pat *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (PatPtrVec){0};list.cap=list.len;return list;}
void rp_recover_fn_call_leading_path_sep(Parser *self,PathStyle style){
    // Only a suggestion; the speculative parse still runs (and reports).
    {{
        if (style == PathStyle_Expr)
            {(void)rp_recover_fn_call_leading_path_sep_part_list(self,NULL,EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)goto recover_1;}
        else if (style == PathStyle_Pat)
            {(void)rp_recover_fn_call_leading_path_sep_part_2_list(self,NULL,EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)goto recover_1;}
    }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
    }done_1:;}
}
AngleBracketedArgVec rp_parse_angle_args_with_leading_angle_bracket_recovery(Parser *self,PathStyle style,Span lo,const Generics * ty_generics){
    // We need to detect whether there are extra leading left angle brackets and produce an
    // appropriate error and suggestion.
    bool is_first_invocation=style == PathStyle_Expr;
    ParserState snapshot=(ParserState)INIT_ParserState;
    if (is_first_invocation) snapshot = self->st_;
    ++self->st_.angle_bracket_nesting;
    {{
        AngleBracketedArgVec args=rp_parse_angle_args(self,ty_generics);if(self->failed)goto recover_1;
        --self->st_.angle_bracket_nesting;
        return args;
    }goto done_1;recover_1:;if(self->fatal)return (AngleBracketedArgVec){0};PErr e=self->error;(void)e;self->failed=false;{
        if (self->st_.angle_bracket_nesting > 10) {
            --self->st_.angle_bracket_nesting;
            rp_emit_err(self,e);
            {rp_abort(self);return (AngleBracketedArgVec){0};}
        }
        if (is_first_invocation && self->st_.unmatched_angle_bracket_count > 0) {
            --self->st_.angle_bracket_nesting;
            // Swap `self` with our backup of the parser state before attempting to parse
            // generic arguments.
            ParserState after=self->st_;
            self->st_ = snapshot;
            uint16_t count=after.unmatched_angle_bracket_count;
            // Eat the unmatched angle brackets.
            bool all_angle_brackets=true;
            for (uint16_t i=0; i < count; ++i) {all_angle_brackets = all_angle_brackets && rp_eat_lt(self);if(self->failed)return (AngleBracketedArgVec){0};}
            if (!all_angle_brackets) {
                // If there are other tokens in between the extraneous `<`s, we cannot simply
                // suggest to remove them.
                self->st_ = after;
                {rp_raise(self,e);return (AngleBracketedArgVec){0};}
            }
            Span span=span_with_hi(lo,lo.lo + count);
            rp_emit(self,(count > 1?SV_LIT("unmatched angle brackets"):SV_LIT("unmatched angle bracket")),span);
            // Try again without unmatched angle bracket characters.
            return rp_parse_angle_args(self,ty_generics);
        }
        --self->st_.angle_bracket_nesting;
        {rp_raise(self,e);return (AngleBracketedArgVec){0};}
    }done_1:;}
    return (AngleBracketedArgVec){0};
}
AngleBracketedArgVec rp_parse_angle_args(Parser *self,const Generics * ty_generics){
    AngleBracketedArgVec args=(AngleBracketedArgVec){0};
    AngleBracketedArg arg=(AngleBracketedArg)INIT_AngleBracketedArg;
    for(;;){bool condition_1=(rp_parse_angle_arg(self,ty_generics,&arg));if(self->failed)return (AngleBracketedArgVec){0};if(!condition_1)break;{
        arena_push(self->arena_,&args,(arg));
        {bool condition_2=(!rp_eat(self,EXP(Comma)));if(self->failed)return (AngleBracketedArgVec){0};if (condition_2) {
            if (rp_check_noexpect(self,RUST_TOK_Semi) &&
                (rp_tok_is_ident(self,rp_look_ahead_tok(self,1)) || rp_tok_is_lifetime(self,rp_look_ahead_tok(self,1)))) {
                // Add `>` to the list of expected tokens.
                rp_check(self,EXP(Gt));
                // Handle `,` to `;` substitution
                PErr err=(PErr){0};
                {{
                    rp_unexpected(self);goto recover_1;
                }goto done_1;recover_1:;if(self->fatal)return (AngleBracketedArgVec){0};PErr e=self->error;(void)e;self->failed=false;{
                    err = e;
                }done_1:;}
                rp_bump(self);if(self->failed)return (AngleBracketedArgVec){0};
                rp_emit_err(self,err);
                continue;
            }
            {bool condition_3=(!should_end_const_arg(self->st_.token.kind) && rp_handle_ambiguous_unbraced_const_arg(self,&args));if(self->failed)return (AngleBracketedArgVec){0};if (condition_3) {
                // We've managed to (partially) recover, so continue trying to parse arguments.
                continue;
            }}
            break;
        }}
    }}
    return args;
}
bool rp_parse_angle_arg(Parser *self,const Generics * ty_generics,AngleBracketedArg * out){
    Span lo=self->st_.token.span;
    MaybeGenericArg arg=rp_parse_generic_arg(self,ty_generics);if(self->failed)return false;
    if (!arg.has) return false;
    (*out) = (AngleBracketedArg)INIT_AngleBracketedArg;
    // we are using noexpect here because we first want to find out if either `=` or `:`
    // is present and then use that info to push the other token onto the tokens list
    bool separated=rp_check_noexpect(self,RUST_TOK_Colon) || rp_check_noexpect(self,RUST_TOK_Eq);
    // `separated && (check(:) | check(=))`: both checks run, but only when separated.
    bool checked=false;
    if (separated) {
        bool c1=rp_check(self,EXP(Colon));
        bool c2=rp_check(self,EXP(Eq));
        checked = c1 || c2;
    }
    if (checked) {
        Span arg_span=rp_generic_arg_span(arg.value);
        bool binder=false;
        Ident ident=(Ident){0};
        GenericArgs * gen_args=NULL;
        if (!rp_get_ident_from_generic_arg(self,arg.value,&binder,&ident,&gen_args)) {
            out->arg = arg.value;
            return true;
        }
        if (binder) {
            // FIXME(compiler-errors): this could be improved by suggesting lifting
            // this up to the trait, at least before this becomes real syntax.
            // e.g. `Trait<for<'a> Assoc = Ty>` -> `for<'a> Trait<Assoc = Ty>`
            rp_fail(self,SV_LIT("`for<...>` is not allowed on associated type bounds"),arg_span);return false;
        }
        AssocItemConstraint * c=rust_copy(self->arena_,&(AssocItemConstraint)INIT_AssocItemConstraint,sizeof(AssocItemConstraint));
        c->ident = ident;
        c->gen_args = gen_args;
        {bool condition_1=(rp_eat(self,EXP(Colon)));if(self->failed)return false;if (condition_1) {
            c->is_equality = false;
            c->bounds = rust_copy(self->arena_,&(GenericBounds){0},sizeof(GenericBounds));
            (*c->bounds) = rp_parse_generic_bounds(self);if(self->failed)return false;
        } else if (rp_check(self,EXP(Eq))) {
            c->is_equality = true;
            rp_parse_assoc_equality_term(self,ident,gen_args,c);if(self->failed)return false;
        }}
        c->span = span_to(lo,self->st_.prev_token.span);
        out->is_constraint = true;
        out->constraint = c;
        return true;
    }
    if (rp_tok_is_ident(self,self->st_.prev_token) &&
        (rp_tok_is_ident(self,self->st_.token) || (rp_tok_is_ident(self,rp_look_ahead_tok(self,1))))) {
        // We are probably inside of a `Path<>` and have a typo: `Path<a b>`; add `:` and `=`
        // to the list of expected tokens.
        rp_check(self,EXP(Colon));
        rp_check(self,EXP(Eq));
    }
    out->arg = arg.value;
    return true;
}
void rp_parse_assoc_equality_term(Parser *self,Ident ident,GenericArgs * gen_args,AssocItemConstraint * c){
    (void)gen_args;
    Span eq_span=self->st_.token.span;
    rp_expect(self,EXP(Eq));if(self->failed)return ;
    MaybeGenericArg arg=rp_parse_generic_arg(self,NULL);if(self->failed)return ;
    if (!arg.has) {
        Span after_eq=span_shrink_to_hi(eq_span);
        Span before_next=span_shrink_to_lo(self->st_.token.span);
        rp_fail(self,SV_LIT("missing type to the right of `=`"),span_to(after_eq,before_next));return ;
    }
    Span span=span_to(ident.span,self->st_.prev_token.span);
    (void)span;
    switch (arg.value.kind) {
    case GenericArg_Type: c->term_ty = arg.value.ty; break;
    case GenericArg_Const: c->term_const = arg.value.konst; break;
    case GenericArg_Lifetime:
        rp_emit(self,SV_LIT("lifetimes are not permitted in this context"),arg.value.lifetime.ident.span);
        c->term_ty = rp_mk_ty(self,arg.value.lifetime.ident.span,RUST_AST_TY_Err);
        break;
    }
}
bool rp_expr_is_valid_const_arg(Parser *self,const Expr * expr){(void)self;
    switch (expr->kind) {
    case RUST_AST_EXPR_Block:
    case RUST_AST_EXPR_Lit:
    case RUST_AST_EXPR_IncludedBytes: return true;
    case RUST_AST_EXPR_Unary: return expr->unop == RUST_AST_UN_Neg && expr->lhs && expr->lhs->kind == RUST_AST_EXPR_Lit;
    case RUST_AST_EXPR_Path:
        // A single-segment path.
        return expr->qself == NULL && expr->path && expr->path->segments.len == 1 &&
               expr->path->segments.items[0].args == NULL;
    case RUST_AST_EXPR_ConstBlock: return true;
    default: return false;
    }
}
AnonConst rp_parse_const_arg(Parser *self){
    AnonConst c=(AnonConst){0};
    if (self->st_.token.kind == RUST_TOK_OpenBrace) {
        c.value = rp_parse_expr_block(self,(MaybeLabel){0},self->st_.token.span,BlockCheckMode_Default);if(self->failed)return (AnonConst){0};
    } else {
        c = rp_parse_unambiguous_unbraced_const_arg(self);if(self->failed)return (AnonConst){0};
    }
    c.direct = true;
    return c;
}
AnonConst rp_parse_unambiguous_unbraced_const_arg(Parser *self){
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (AnonConst){0};
    Expr * expr=rp_parse_expr_res(self,R_CONST_EXPR,attrs).first;if(self->failed)return (AnonConst){0};
    if (!rp_expr_is_valid_const_arg(self,expr))
        rp_emit(self,SV_LIT("expressions must be enclosed in braces to be used as const generic arguments"),expr->span);
    AnonConst c=(AnonConst){0};
    c.value = expr;
    c.direct = true;
    return c;
}
MaybeGenericArg rp_parse_generic_arg(Parser *self,const Generics * ty_generics){
    OptSpan attr_span=(OptSpan){0};
    if (self->st_.token.kind == RUST_TOK_Pound && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBracket)) {
        AttrWrapper w=rp_parse_outer_attributes(self);if(self->failed)return (MaybeGenericArg){0};
        if (!(!w.attrs.len)) attr_span = (OptSpan){true,span_to(w.attrs.items[0].span,w.attrs.items[w.attrs.len-1].span)};
    }
    Span start=self->st_.token.span;
    GenericArg arg=(GenericArg)INIT_GenericArg;
    if (rp_check_lifetime(self) && (!rp_tok_is_like_plus(self,rp_look_ahead_tok(self,1)))) {
        // Parse lifetime argument.
        arg.kind = GenericArg_Lifetime;
        arg.lifetime = rp_expect_lifetime(self);if(self->failed)return (MaybeGenericArg){0};
    } else if (rp_check_const_arg(self)) {
        // Parse const argument.
        arg.kind = GenericArg_Const;
        arg.konst = rp_parse_const_arg(self);if(self->failed)return (MaybeGenericArg){0};
    } else if (rp_check_type(self)) {
        bool have_snapshot=false;
        ParserState snapshot=(ParserState)INIT_ParserState;
        if (rp_may_recover(self) && rp_tok_can_begin_expr(self,self->st_.token)) {
            snapshot = rp_create_snapshot_for_diagnostic(self);
            have_snapshot = true;
        }
        Ty * ty=NULL;
        {{
            ty = rp_parse_ty(self);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return (MaybeGenericArg){0};PErr err=self->error;(void)err;self->failed=false;{
            bool stopped_at_doc_comment=self->st_.token.kind == RUST_TOK_DocComment;
            if (!stopped_at_doc_comment && have_snapshot) {
                {Expr * expr=rp_recover_unbraced_const_arg_that_can_begin_ty(self,snapshot);if(self->failed)return (MaybeGenericArg){0};if (expr)
                    return (MaybeGenericArg){true,rp_dummy_const_arg_needs_braces(self,err,expr->span)};}
            }
            // Try to recover from possible `const` arg without braces.
            return (MaybeGenericArg){true,rp_recover_const_arg(self,start,err)};
        }done_1:;}
        // Since the type parser recovers from some malformed slice and array types and
        // successfully returns a type, we need to look for `TyKind::Err`s in the
        // type to determine if error recovery has occurred and if the input is not a
        // syntactically valid type after all.
        if ((ty->kind == RUST_AST_TY_Slice || ty->kind == RUST_AST_TY_Array) && ty->inner && ty->inner->kind == RUST_AST_TY_Err &&
            have_snapshot) {
            {Expr * expr=rp_recover_unbraced_const_arg_that_can_begin_ty(self,snapshot);if(self->failed)return (MaybeGenericArg){0};if (expr)
                return (MaybeGenericArg){true,rp_dummy_const_arg_needs_braces(self,(PErr){.msg=SV_LIT("invalid const generic expression"),.span=expr->span},expr->span)};}
        }
        arg.kind = GenericArg_Type;
        arg.ty = ty;
    } else if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Const)) {
        return rp_recover_const_param_declaration(self,ty_generics);
    } else if (attr_span.has) {
        rp_fail(self,SV_LIT("attributes cannot be applied here"),attr_span.span);return (MaybeGenericArg){0};
    } else {
        // Fall back by trying to parse a const-expr expression. If we successfully do so,
        // then we should report an error that it needs to be wrapped in braces.
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        {{
            AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)goto recover_2;
            Expr * expr=rp_parse_expr_res(self,R_CONST_EXPR,attrs).first;if(self->failed)goto recover_2;
            return (MaybeGenericArg){true,rp_dummy_const_arg_needs_braces(self,(PErr){.msg=SV_LIT("invalid const generic expression"),.span=expr->span},expr->span)};
        }goto done_2;recover_2:;if(self->fatal)return (MaybeGenericArg){0};PErr caught_2=self->error;(void)caught_2;self->failed=false;{
            rp_restore_snapshot(self,snapshot);
            return (MaybeGenericArg){0};
        }done_2:;}
    }

    if (attr_span.has) {
        rp_emit(self,SV_LIT("attributes cannot be applied to generic arguments"),attr_span.span);
        GenericArg r=arg;
        if (arg.kind == GenericArg_Type) {
            r.ty = rp_mk_ty(self,attr_span.span,RUST_AST_TY_Err);
        } else if (arg.kind == GenericArg_Const) {
            r.konst = (AnonConst){0};
            r.konst.value = rp_mk_expr_err(self,attr_span.span);
            r.konst.direct = true;
        }
        return (MaybeGenericArg){true,r};
    }
    return (MaybeGenericArg){true,arg};
}
bool rp_get_ident_from_generic_arg(Parser *self,GenericArg gen_arg,bool * binder,Ident * ident,GenericArgs * * args){(void)self;
    if (gen_arg.kind != GenericArg_Type || !gen_arg.ty) return false;
    const Ty * ty=gen_arg.ty;
    if (ty->kind == RUST_AST_TY_Path && ty->qself == NULL && ty->path && ty->path->segments.len == 1) {
        (*binder) = false;
        (*ident) = ty->path->segments.items[0].ident;
        (*args) = ty->path->segments.items[0].args;
        return true;
    }
    if (ty->kind == RUST_AST_TY_TraitObject && !ty->dyn_syntax && ty->bounds.len == 1 &&
        ty->bounds.items[0].kind == GenericBound_Trait) {
        PolyTraitRef tr=ty->bounds.items[0].trait;
        TraitBoundModifiers m=tr.modifiers;
        if (m.constness == BoundConstnessKind_Never && !m.async_ && m.polarity == BoundPolarityKind_Positive &&
            tr.trait_ref && tr.trait_ref->segments.len == 1) {
            (*binder) = true;
            (*ident) = tr.trait_ref->segments.items[0].ident;
            (*args) = tr.trait_ref->segments.items[0].args;
            return true;
        }
    }
    return false;
}
bool rp_check_trailing_angle_brackets(Parser *self,PathSegment segment,ExpTokList end){
    if (!rp_may_recover(self)) return false;
    // This function is intended to be invoked after parsing a path segment where there are two
    // cases:
    //
    // 1. A specific token is expected after the path segment.
    //    eg. `x.foo(`, `x.foo::<u32>(` (parenthesis - method call),
    //        `Foo::`, or `Foo::<Bar>::` (mod sep - continued path).
    // 2. No specific token is expected after the path segment.
    //    eg. `x.foo` (field access)
    //
    // This function is called after parsing `.foo` and before parsing the token `end` (if
    // present). This includes any angle bracket arguments, such as `.foo::<u32>` or
    // `Foo::<Bar>`.
    bool parsed_angle_bracket_args=segment.args && segment.args->kind == GenericArgs_AngleBracketed;
    if (!parsed_angle_bracket_args) return false;

    // Keep the span at the start so we can highlight the sequence of `>` characters to be
    // removed.
    Span lo=self->st_.token.span;
    size_t position=0;
    uint32_t number_of_shr=0;
    uint32_t number_of_gt=0;
    for (;;) {
        Token t=rp_look_ahead_tok(self,position);
        if (t.kind == RUST_TOK_Shr)
            ++number_of_shr;
        else if (t.kind == RUST_TOK_Gt)
            ++number_of_gt;
        else
            break;
        ++position;
    }
    if (number_of_gt < 1 && number_of_shr < 1) return false;

    // Finally, double check that we have our end token as otherwise this is the
    // second case.
    Token after=rp_look_ahead_tok(self,position);
    bool at_end=false;
    for(size_t item1=0;item1<end.len;++item1){ExpTok e=end.items[item1];if (e.tok == after.kind) at_end = true;}
    if (at_end) {
        // Eat from where we started until the end token so that parsing can continue
        // as if we didn't have those extra angle brackets.
        rp_eat_to_tokens(self,end);if(self->failed)return false;
        Span span=span_to(lo,self->st_.prev_token.span);
        uint32_t num_extra_brackets=number_of_gt + number_of_shr * 2;
        rp_emit(self,(num_extra_brackets == 1?SV_LIT("unmatched angle bracket"):SV_LIT("unmatched angle brackets")),span);
        return true;
    }
    return false;
}
static GenericArg rp_check_mistyped_turbofish_with_multiple_type_params_part(Parser *self){
                    MaybeGenericArg a=rp_parse_generic_arg(self,NULL);if(self->failed)return (GenericArg){0};
                    if (!a.has) {rp_unexpected_any(self);return (GenericArg){0};}
                    return a.value;
                }
static void rp_check_mistyped_turbofish_with_multiple_type_params_part_read(Parser *self,void *data,void *out){(void)data;*(GenericArg *)out=rp_check_mistyped_turbofish_with_multiple_type_params_part(self);if(self->failed)return ;}
static GenericArgVec rp_check_mistyped_turbofish_with_multiple_type_params_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){GenericArgVec list={0};list.items=rp_sequence(self,data,rp_check_mistyped_turbofish_with_multiple_type_params_part_read,sizeof(GenericArg),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (GenericArgVec){0};list.cap=list.len;return list;}
void rp_check_mistyped_turbofish_with_multiple_type_params(Parser *self,PErr e,Expr * * expr){
    {bool condition_1=((*expr)->kind == RUST_AST_EXPR_Binary && (*expr)->binop == RUST_BIN_Lt && rp_eat(self,EXP(Comma)));if(self->failed)return ;if (condition_1) {
        // Recover from bad turbofish: `foo < bar, baz > ()`.
        {{
            bool recovered=false;
            (void)rp_check_mistyped_turbofish_with_multiple_type_params_part_list(self,NULL,(ExpTok){0},(ExpTok){0},(ExpTokList){(ExpTok[]){EXP(Gt)},1},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,&recovered);if(self->failed)goto recover_1;
            {bool condition_2=(!recovered && rp_eat(self,EXP(Gt)));if(self->failed)goto recover_1;if (condition_2) {
                {{
                    (void)rp_parse_expr(self);if(self->failed)goto recover_2;
                    rp_emit_err(self,e);
                    (*expr) = rp_mk_expr_err(self,span_to((*expr)->span,self->st_.prev_token.span));
                    return;
                }goto done_2;recover_2:;if(self->fatal)return ;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                }done_2:;}
            }}
        }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        }done_1:;}
    }}
    {rp_raise(self,e);return ;}
}
bool rp_handle_ambiguous_unbraced_const_arg(Parser *self,AngleBracketedArgVec * args){
    // If we haven't encountered a closing `>`, then the argument is malformed.
    // It's likely that the user has written a const expression without enclosing it
    // in braces, so we try to parse it as a const expression and report an error
    // suggesting braces.
    AngleBracketedArg arg=args->items[args->len-1];
    --args->len;
    PErr err=(PErr){.msg=rust_concat(self->arena_,SV_LIT("expected one of `,` or `>`, found "),rp_token_descr(self,self->st_.token)),.span=self->st_.token.span};
    {{
        GenericArg a=rp_recover_const_arg(self,rp_angle_arg_span(arg),err);if(self->failed)goto recover_1;
        AngleBracketedArg aa=(AngleBracketedArg)INIT_AngleBracketedArg;
        aa.arg = a;
        arena_push(self->arena_,args,(aa));
        {bool condition_1=(rp_eat(self,EXP(Comma)));if(self->failed)goto recover_1;if (condition_1) return true;}  // Continue
    }goto done_1;recover_1:;if(self->fatal)return false;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        arena_push(self->arena_,args,(arg));
        // (delay_as_bug: not reported)
    }done_1:;}
    return false;  // Don't continue.
}
MaybeGenericArg rp_recover_const_param_decl(Parser *self,const Generics * ty_generics){
    (void)ty_generics;
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    GenericParam * param=NULL;
    {{
        param = rp_parse_const_param(self,(AttrVec){0});if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return (MaybeGenericArg){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        return (MaybeGenericArg){0};
    }done_1:;}
    Span ps=generic_param_span(param);
    rp_emit(self,SV_LIT("unexpected `const` parameter declaration"),ps);
    GenericArg a=(GenericArg)INIT_GenericArg;
    a.kind = GenericArg_Const;
    a.konst.value = rp_mk_expr_err(self,ps);
    a.konst.direct = true;
    return (MaybeGenericArg){true,a};
}
MaybeGenericArg rp_recover_const_param_declaration(Parser *self,const Generics * ty_generics){
    // We have to check for a few different cases.
    {MaybeGenericArg arg=rp_recover_const_param_decl(self,ty_generics);if(self->failed)return (MaybeGenericArg){0};if (arg.has) return arg;}

    // We haven't consumed `const` yet.
    Span start=self->st_.token.span;
    rp_bump(self);if(self->failed)return (MaybeGenericArg){0};  // `const`

    // Detect and recover from the old, pre-RFC2000 syntax for const generics.
    PErr err=(PErr){.msg=SV_LIT("expected lifetime, type, or constant, found keyword `const`"),.span=start};
    if (rp_check_const_arg(self)) {
        rp_emit_err(self,err);
        GenericArg a=(GenericArg)INIT_GenericArg;
        a.kind = GenericArg_Const;
        a.konst = rp_parse_const_arg(self);if(self->failed)return (MaybeGenericArg){0};
        return (MaybeGenericArg){true,a};
    }
    Span after_kw_const=self->st_.token.span;
    return (MaybeGenericArg){true,rp_recover_const_arg(self,after_kw_const,err)};
}
bool rp_assoc_op_from_token_is_op(Parser *self,Token t){(void)self;
    return rust_parse_path_const_arg_operator(((RustLexTokenKind)t.kind),((RustLexKeyword)t.kw),t.raw);
}
GenericArg rp_recover_const_arg(Parser *self,Span start,PErr err){
    bool is_op_or_dot=rp_assoc_op_from_token_is_op(self,self->st_.token) || self->st_.token.kind == RUST_TOK_Dot;
    bool was_op=self->st_.prev_token.kind == RUST_TOK_Plus || self->st_.prev_token.kind == RUST_TOK_Shr || self->st_.prev_token.kind == RUST_TOK_Gt;
    if (!is_op_or_dot && !was_op) {
        // Only try to parse if it is an operator or `.` / we've parsed an operator.
        {rp_raise(self,err);return (GenericArg){0};}
    }
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    if (is_op_or_dot) {rp_bump(self);if(self->failed)return (GenericArg){0};}
    {{
        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)goto recover_1;
        Expr * expr=rp_parse_expr_res(self,R_CONST_EXPR,attrs).first;if(self->failed)goto recover_1;
        if (snapshot.token.kind == RUST_TOK_EqEq) {
            rp_emit_err(self,err);
            GenericArg a=(GenericArg)INIT_GenericArg;
            a.kind = GenericArg_Const;
            a.konst.value = rp_mk_expr_err(self,span_to(start,expr->span));
            a.konst.direct = true;
            return a;
        } else if (snapshot.token.kind == RUST_TOK_Colon && expr->span.lo == snapshot.token.span.hi &&
                   expr->kind == RUST_AST_EXPR_Path) {
            // Find a mistake like "foo::var:A".
            rp_emit_err(self,err);
            GenericArg a=(GenericArg)INIT_GenericArg;
            a.kind = GenericArg_Type;
            a.ty = rp_mk_ty(self,span_to(start,expr->span),RUST_AST_TY_Err);
            return a;
        } else if (self->st_.token.kind == RUST_TOK_Comma || should_end_const_arg(self->st_.token.kind)) {
            // Avoid the following output by checking that we consumed a full const arg:
            // help: expressions must be enclosed in braces to be used as const generic
            //       arguments
            //    |
            // LL |     let sr: Vec<{ (u32, _, _) = vec![] };
            //    |                 ^                      ^
            return rp_dummy_const_arg_needs_braces(self,err,span_to(start,expr->span));
        }
    }goto done_1;recover_1:;if(self->fatal)return (GenericArg){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
    }done_1:;}
    rp_restore_snapshot(self,snapshot);
    {rp_raise(self,err);return (GenericArg){0};}
}
Expr * rp_recover_unbraced_const_arg_that_can_begin_ty(Parser *self,ParserState snapshot){
    // rustc parses the attributes on `self` and the expression on the snapshot.
    ParserState cur=(ParserState)INIT_ParserState;
    {{
        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)goto recover_1;
        cur = self->st_;
        self->st_ = snapshot;
        Expr * expr=NULL;
        {{
            expr = rp_parse_expr_res(self,R_CONST_EXPR,attrs).first;if(self->failed)goto recover_2;
        }goto done_2;recover_2:;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
            self->st_ = cur;
            {rp_raise(self,caught_2);goto recover_1;}
        }done_2:;}
        if (self->st_.token.kind == RUST_TOK_Comma || self->st_.token.kind == RUST_TOK_Gt) return expr;  // restore_snapshot(snapshot)
        self->st_ = cur;
        return NULL;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        return NULL;
    }done_1:;}
    return NULL;
}
GenericArg rp_dummy_const_arg_needs_braces(Parser *self,PErr err,Span span){
    rp_emit_err(self,err);
    GenericArg a=(GenericArg)INIT_GenericArg;
    a.kind = GenericArg_Const;
    a.konst.value = rp_mk_expr_err(self,span);
    a.konst.direct = true;
    return a;
}
