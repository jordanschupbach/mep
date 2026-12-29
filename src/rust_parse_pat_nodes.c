// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
static void walk_pat(Parser *self,Pat *p,bool *flag,bool (*visit)(Parser *,bool *,Pat *)){
if(!p||!visit(self,flag,p))return;
switch(p->kind){
case RUST_AST_PAT_Ident:case RUST_AST_PAT_Box:case RUST_AST_PAT_Deref:case RUST_AST_PAT_Ref:case RUST_AST_PAT_Paren:case RUST_AST_PAT_Guard:walk_pat(self,p->sub,flag,visit);break;
case RUST_AST_PAT_Struct:for(size_t i=0;i<p->fields.len;i++)walk_pat(self,p->fields.items[i].pat,flag,visit);break;
case RUST_AST_PAT_TupleStruct:case RUST_AST_PAT_Or:case RUST_AST_PAT_Tuple:case RUST_AST_PAT_Slice:for(size_t i=0;i<p->elems.len;i++)walk_pat(self,p->elems.items[i],flag,visit);break;
}
}
static const char * expected_to_string_or_fallback(Expected e);
static bool float_is_middle_dot(StrView sym);
static bool could_be_unclosed_char_literal(StrView lifetime_name);
static const char * expected_to_string_or_fallback(Expected e){
    switch (e) {
    case Expected_ParameterName: return "parameter name";
    case Expected_ArgumentName: return "argument name";
    case Expected_Identifier: return "identifier";
    case Expected_BindingPattern: return "binding pattern";
    case Expected_None: return "pattern";
    }
    return "pattern";
}
static bool float_is_middle_dot(StrView sym){
    // break_up_float: components are runs of identifier characters separated by
    // `.`, `+` or `-` punctuation.
    char storage[3];charVec comps={storage,0,3};  // 'i' ident run, or the punct char
    bool in_ident=false;
    for(size_t item1=0;item1<sym.len;++item1){char c=sym.ptr[item1];{
        if (c == '.' || c == '+' || c == '-') {
            if(comps.len==3)return false;
            storage[comps.len++]=c;
            in_ident = false;
        } else if (!in_ident) {
            if(comps.len==3)return false;
            storage[comps.len++]='i';
            in_ident = true;
        }
    }}
    return comps.len == 3 && comps.items[0] == 'i' && comps.items[1] == '.' && comps.items[2] == 'i';
}
static bool could_be_unclosed_char_literal(StrView lifetime_name){
    if (lifetime_name.len < 2 || lifetime_name.ptr[0] != '\'') return false;
    StrView rest=sv_sub(lifetime_name,1,SV_NPOS);
    size_t len=1;
    rust_decode_utf8(rest,0,&len);
    return len == rest.len;
}
Pat * rp_parse_pat_allow_top_guard(Parser *self,Expected expected,RecoverComma rc,RecoverColon ra,CommaRecoveryMode rt){
    Pat * pat=rp_parse_pat_no_top_guard(self,expected,rc,ra,rt);if(self->failed)return NULL;
    {bool condition_1=(rp_eat_keyword(self,KW(If)));if(self->failed)return NULL;if (condition_1) {
        Span leading_if_span=self->st_.prev_token.span;
        Expr * cond=rp_parse_expr(self);if(self->failed)return NULL;
        Guard * guard=rust_copy(self->arena_,&(Guard){0},sizeof(Guard));
        guard->cond = cond;
        guard->span_with_leading_if = span_to(leading_if_span,cond->span);
        Pat * g=rp_mk_pat(self,span_to(pat->span,guard->span_with_leading_if),RUST_AST_PAT_Guard);
        g->sub = pat;
        g->guard = guard;
        return g;
    }}
    return pat;
}
Pat * rp_parse_pat_no_top_alt(Parser *self,Expected expected,PatternLocation syntax_loc){
    return rp_parse_pat_with_range_pat(self,true,expected,syntax_loc);
}
Pat * rp_parse_pat_no_top_guard(Parser *self,Expected expected,RecoverComma rc,RecoverColon ra,CommaRecoveryMode rt){
    return rp_parse_pat_no_top_guard_inner(self,expected,rc,ra,rt,PatternLocation_None).first;
}
typedef struct {Parser * parser;Expected expected;RecoverComma recover_comma;RecoverColon recover_colon;CommaRecoveryMode comma_mode;PatternLocation location;OptSpan leading;Span lo;PatPtrVec patterns;} rp_parse_pat_no_top_guard_inner_context;
static RustParseOrSeparator rp_parse_pat_no_top_guard_inner_part(void * opaque,bool leading){Parser *self=((rp_parse_pat_no_top_guard_inner_context*)opaque)->parser;if(self->failed)return (RustParseOrSeparator){0};
            rp_parse_pat_no_top_guard_inner_context * ctx=((rp_parse_pat_no_top_guard_inner_context *)opaque);
            Parser * p=ctx->parser;
            switch (rp_eat_or_separator(p,leading ? (OptSpan){0} : (OptSpan){true,ctx->lo})) {
            case EatOrResult_AteOr:
                if (leading) ctx->leading = (OptSpan){true,p->st_.prev_token.span};
                return RUST_PAT_ATE_OR;
            case EatOrResult_TrailingVert: return RUST_PAT_TRAILING_OR;
            case EatOrResult_None: return RUST_PAT_NO_OR;
            }
            return RUST_PAT_NO_OR;
        }
static void * rp_parse_pat_no_top_guard_inner_part_2(void * opaque,bool first){Parser *self=((rp_parse_pat_no_top_guard_inner_context*)opaque)->parser;if(self->failed)return NULL;
            rp_parse_pat_no_top_guard_inner_context * ctx=((rp_parse_pat_no_top_guard_inner_context *)opaque);
            Parser * p=ctx->parser;
            Pat * pattern=NULL;
            {{
                pattern = rp_parse_pat_no_top_alt(p,ctx->expected,ctx->location);if(self->failed)goto recover_1;
            }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
                if (!first || !rp_tok_is_reserved_ident(p,p->st_.token) ||
                    rp_tok_is_keyword(p,p->st_.token,RUST_KW_In) || rp_tok_is_keyword(p,p->st_.token,RUST_KW_If)) {rp_raise(self,err);return NULL;}
                rp_emit_err(p,err);
                rp_bump(p);if(self->failed)return NULL;
                pattern = rp_mk_pat(p,p->st_.token.span,RUST_AST_PAT_Wild);
            }done_1:;}
            if (ctx->recover_comma == RecoverComma_Yes && !rp_pat_could_be_never_pattern(pattern))
                {rp_maybe_recover_unexpected_comma(p,pattern->span,ctx->comma_mode);if(self->failed)return NULL;}
            return pattern;
        }
static bool rp_parse_pat_no_top_guard_inner_part_3(void * opaque){Parser *self=((rp_parse_pat_no_top_guard_inner_context*)opaque)->parser;if(self->failed)return false;
            Parser * p=((rp_parse_pat_no_top_guard_inner_context *)opaque)->parser;
            return rp_check(p,EXP(Or)) || p->st_.token.kind == RUST_TOK_OrOr;
        }
static void * rp_parse_pat_no_top_guard_inner_part_4(void * opaque,void * pattern){Parser *self=((rp_parse_pat_no_top_guard_inner_context*)opaque)->parser;if(self->failed)return NULL;
            rp_parse_pat_no_top_guard_inner_context * ctx=((rp_parse_pat_no_top_guard_inner_context *)opaque);
            Pat * pat=((Pat *)pattern);
            if (ctx->recover_colon == RecoverColon_Yes && ctx->parser->st_.token.kind == RUST_TOK_Colon)
                return rp_recover_colon_colon_in_pat_typo(ctx->parser,pat,ctx->expected);
            return pat;
        }
static void rp_parse_pat_no_top_guard_inner_part_5(void * opaque,void * pattern){Parser *self=((rp_parse_pat_no_top_guard_inner_context*)opaque)->parser;if(self->failed)return ;
            rp_parse_pat_no_top_guard_inner_context * ctx=((rp_parse_pat_no_top_guard_inner_context *)opaque);
            Pat * pat=((Pat *)pattern);
            if ((!ctx->patterns.len)) ctx->lo = ctx->leading.has ? ctx->leading.span : pat->span;
            arena_push(self->arena_,&ctx->patterns,(pat));
        }
static void * rp_parse_pat_no_top_guard_inner_part_6(void * opaque){Parser *self=((rp_parse_pat_no_top_guard_inner_context*)opaque)->parser;if(self->failed)return NULL;
            rp_parse_pat_no_top_guard_inner_context * ctx=((rp_parse_pat_no_top_guard_inner_context *)opaque);
            Pat * pat=rp_mk_pat(ctx->parser,span_to(ctx->lo,ctx->parser->st_.prev_token.span),RUST_AST_PAT_Or);
            pat->elems = ctx->patterns;
            return pat;
        }
PatPtrboolPair rp_parse_pat_no_top_guard_inner(Parser *self,Expected expected,RecoverComma rc,RecoverColon ra,CommaRecoveryMode rt,PatternLocation syntax_loc){
    rp_parse_pat_no_top_guard_inner_context context={.parser=self,.expected=expected,.recover_comma=rc,.recover_colon=ra,.comma_mode=rt,.location=syntax_loc,.leading=(OptSpan){0},.lo=(Span){0},.patterns=(PatPtrVec){0}};
    static const RustParseOrOps ops={
        rp_parse_pat_no_top_guard_inner_part,
        rp_parse_pat_no_top_guard_inner_part_2,
        rp_parse_pat_no_top_guard_inner_part_3,
        rp_parse_pat_no_top_guard_inner_part_4,
        rp_parse_pat_no_top_guard_inner_part_5,
        rp_parse_pat_no_top_guard_inner_part_6,
    };
    bool trailing=0;
    Pat * pattern=((Pat *)rust_parse_or_pattern(&ops,&context,&trailing));if(self->failed)return (PatPtrboolPair){0};
    return (PatPtrboolPair){pattern,trailing};
}
PatPtrboolPair rp_parse_pat_before_ty(Parser *self,Expected expected,RecoverComma rc,PatternLocation syntax_loc){
    // We use `parse_pat_allow_top_alt` regardless of whether we actually want top-level
    // or-patterns so that we can detect when a user tries to use it. This allows us to print a
    // better error message.
    PatPtrboolPair r=rp_parse_pat_no_top_guard_inner(self,expected,rc,RecoverColon_No,CommaRecoveryMode_LikelyTuple,syntax_loc);if(self->failed)return (PatPtrboolPair){0};
    Pat * pat=r.first;
    bool trailing_vert=r.second;
    bool colon=rp_eat(self,EXP(Colon));if(self->failed)return (PatPtrboolPair){0};

    if (pat->kind == RUST_AST_PAT_Or) {
        const char * msg=syntax_loc == PatternLocation_FunctionParameter
                              ? "function parameters require top-level or-patterns in parentheses"
                              : "`let` bindings require top-level or-patterns in parentheses";
        // a trailing vert has already been reported: the error is a delayed bug then
        if (!trailing_vert) rp_emit(self,sv_from_cstr(msg),pat->span);
    }
    return (PatPtrboolPair){pat,colon};
}
PatPtrboolPair rp_parse_fn_param_pat_colon(Parser *self){
    // In order to get good UX, we first recover in the case of a leading vert for an illegal
    // top-level or-pat. Normally, this means recovering both `|` and `||`, but in this case,
    // a leading `||` probably doesn't indicate an or-pattern attempt, so we handle that
    // separately.
    if (self->st_.token.kind == RUST_TOK_OrOr) {
        rp_emit(self,SV_LIT("unexpected `||` before function parameter"),self->st_.token.span);
        rp_bump(self);if(self->failed)return (PatPtrboolPair){0};
    }
    return rp_parse_pat_before_ty(self,Expected_ParameterName,RecoverComma_No,PatternLocation_FunctionParameter);
}
EatOrResult rp_eat_or_separator(Parser *self,OptSpan lo){
    {bool condition_1=(rp_recover_trailing_vert(self,lo));if(self->failed)return (EatOrResult){0};if (condition_1) return EatOrResult_TrailingVert;}
    if (self->st_.token.kind == RUST_TOK_OrOr) {
        // Found `||`; Recover and pretend we parsed `|`.
        rp_emit(self,SV_LIT("unexpected token `||` in pattern"),self->st_.token.span);
        rp_bump(self);if(self->failed)return (EatOrResult){0};
        return EatOrResult_AteOr;
    }
    {bool condition_2=(rp_eat(self,EXP(Or)));if(self->failed)return (EatOrResult){0};if (condition_2) return EatOrResult_AteOr;}
    return EatOrResult_None;
}
bool rp_recover_trailing_vert(Parser *self,OptSpan lo){
    (void)lo;
    Token t=rp_look_ahead_tok(self,1);
    bool is_end_ahead=t.kind == RUST_TOK_FatArrow || (t.kind == RUST_TOK_Ident && !t.raw && t.kw == RUST_KW_If) ||
                        t.kind == RUST_TOK_Eq || t.kind == RUST_TOK_Semi || t.kind == RUST_TOK_Colon || t.kind == RUST_TOK_Comma ||
                        t.kind == RUST_TOK_CloseBracket || t.kind == RUST_TOK_CloseParen || t.kind == RUST_TOK_CloseBrace;
    if (is_end_ahead && (self->st_.token.kind == RUST_TOK_Or || self->st_.token.kind == RUST_TOK_OrOr)) {
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("a trailing `"),rp_token_str(self,self->st_.token)),SV_LIT("` is not allowed in an or-pattern")),self->st_.token.span);
        rp_bump(self);if(self->failed)return false;
        return true;
    }
    return false;
}
static bool rp_maybe_recover_trailing_expr_is_one_tuple_index(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_Literal && t.lit == RUST_LIT_Integer && (!t.suffix.len);
    }
static bool rp_maybe_recover_trailing_expr_is_two_tuple_indexes(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_Literal && t.lit == RUST_LIT_Float && (!t.suffix.len) && float_is_middle_dot(t.sym);
    }
OptSpan rp_maybe_recover_trailing_expr(Parser *self,Span pat_span,bool is_end_bound){
    if (rp_tok_is_keyword(self,self->st_.prev_token,RUST_KW_Underscore) || !rp_may_recover(self)) {
        // Don't recover anything after an `_` or if recovery is disabled.
        return (OptSpan){0};
    }

    // Returns `true` iff `token` is an unsuffixed integer.
    
    // Returns `true` iff `token` is an unsuffixed `x.y` float.
    

    // Check for `.hello` or `.0`.
    bool has_dot_expr=rp_check_noexpect(self,RUST_TOK_Dot) && (rp_tok_is_ident(self,rp_look_ahead_tok(self,1)) || rp_maybe_recover_trailing_expr_is_one_tuple_index(self,rp_look_ahead_tok(self,1)) || rp_maybe_recover_trailing_expr_is_two_tuple_indexes(self,rp_look_ahead_tok(self,1)));

    // Check for operators.
    // `|` is excluded as it is used in pattern alternatives and lambdas,
    // `?` is included for error propagation,
    // `[` is included for indexing operations,
    // `[]` is excluded as `a[]` isn't an expression and should be recovered as `a, []` (cf. `tests/ui/parser/pat-lt-bracket-7.rs`),
    // `as` is included for type casts
    Tok k=self->st_.token.kind;
    bool has_trailing_operator=k == RUST_TOK_Plus || k == RUST_TOK_Minus || k == RUST_TOK_Star || k == RUST_TOK_Slash || k == RUST_TOK_Percent ||
        k == RUST_TOK_Caret || k == RUST_TOK_And || k == RUST_TOK_Shl || k == RUST_TOK_Shr || k == RUST_TOK_Question ||
        (k == RUST_TOK_OpenBracket && (rp_look_ahead_tok(self,1).kind != RUST_TOK_CloseBracket)) ||
        rp_tok_is_keyword(self,self->st_.token,RUST_KW_As);

    if (!has_dot_expr && !has_trailing_operator) {
        // Nothing to recover here.
        return (OptSpan){0};
    }

    // Let's try to parse an expression to emit a better diagnostic.
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    self->st_.restrictions = ((Restrictions)self->st_.restrictions | R_IS_PAT);
    Expr * expr=NULL;
    {{
        // Parse `?`, `.f`, `(arg0, arg1, ...)` or `[expr]` until they've all been eaten.
        expr = rp_parse_expr_dot_or_call_with(self,(AttrVec){0},rp_mk_expr(self,pat_span,RUST_AST_EXPR_Dummy),pat_span);if(self->failed)goto recover_1;
        // Contonue by trying to parse the `(` or `.` that was not part of an expression.
        expr = rp_parse_expr_assoc_rest_with(self,prec_bound_unbounded(),false,expr).first;if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return (OptSpan){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        return (OptSpan){0};
    }done_1:;}
    self->st_.restrictions = (Restrictions)(self->st_.restrictions & ~R_IS_PAT);

    // Check if the expression is the start or end bound of a range pattern.
    bool is_bound=is_end_bound || rp_tok_is_range_separator(self,self->st_.token) ||
                    (self->st_.token.kind == RUST_TOK_CloseParen && (rp_tok_is_range_separator(self,rp_look_ahead_tok(self,1))));

    Span span=expr->span;
    // Stashed (StashKey::ExprInPat): emitted by
    // maybe_augment_stashed_expr_in_pats_with_suggestions or at the end.
    arena_push(self->arena_,&self->late_,((PErr){.msg=(is_bound?SV_LIT("expected a pattern range bound, found an expression"):SV_LIT("expected a pattern, found an expression")),.span=span}));
    arena_push(self->arena_,&self->expr_in_pat_stash_,(span));
    return (OptSpan){true,span};
}
void rp_maybe_augment_stashed_expr_in_pats_with_suggestions(Parser *self,const Stmt * stmt){
    // rustc walks the statement's patterns and steals each stashed error at the
    // pattern's span (only to add suggestions); stealing emits it now.
    if (!stmt) return;
    SpanVec mine=(SpanVec){0};
    SpanVec rest=(SpanVec){0};
    for(size_t item1=0;item1<self->expr_in_pat_stash_.len;++item1){Span sp=self->expr_in_pat_stash_.items[item1];arena_push(self->arena_,(span_contains(stmt->span,sp) ? &mine : &rest),(sp));}
    for(size_t i=1;i<mine.len;i++){Span key=mine.items[i];size_t j=i;while(j&&mine.items[j-1].lo>key.lo){mine.items[j]=mine.items[j-1];--j;}mine.items[j]=key;}
    for(size_t item2=0;item2<mine.len;++item2){Span sp=mine.items[item2];(void)rp_steal_late_error(self,sp);}
    self->expr_in_pat_stash_ = rest;
}
static Pat * rp_parse_pat_with_range_pat_part(Parser *self){
            return rp_parse_pat_allow_top_guard(self,Expected_None,RecoverComma_No,RecoverColon_No,CommaRecoveryMode_EitherTupleOrPipe);
        }
static void rp_parse_pat_with_range_pat_part_read(Parser *self,void *data,void *out){(void)data;*(Pat * *)out=rp_parse_pat_with_range_pat_part(self);if(self->failed)return ;}
static PatPtrVec rp_parse_pat_with_range_pat_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){PatPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_pat_with_range_pat_part_read,sizeof(Pat *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (PatPtrVec){0};list.cap=list.len;return list;}
static Pat * rp_parse_pat_with_range_pat_inner(Parser *self,bool allow_range_pat,Expected expected,PatternLocation syntax_loc){
    
    // (maybe_recover_from_interpolated_ty_qpath / eat_metavar_pat: macro expansion only.)

    Span lo=self->st_.token.span;

    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Let) && (rp_tok_can_begin_pattern(self,rp_look_ahead_tok(self,1),false))) {
        rp_bump(self);if(self->failed)return NULL;
        // Trim extra space after the `let`
        rp_emit(self,SV_LIT("expected pattern, found `let`"),lo);
        lo = self->st_.token.span;
    }

    Pat * pat=NULL;
    MaybeRangeEndKindSpanPair form=(MaybeRangeEndKindSpanPair){0};
    if (rp_check(self,EXP(And)) || self->st_.token.kind == RUST_TOK_AndAnd) {
        pat = rp_parse_pat_deref(self,expected);if(self->failed)return NULL;
    } else if (rp_check(self,EXP(OpenParen))) {
        pat = rp_parse_pat_tuple_or_parens(self);if(self->failed)return NULL;
    } else if (rp_check(self,EXP(OpenBracket))) {
        // Parse `[pat, pat,...]` as a slice pattern.
        PatPtrVec pats=rp_parse_pat_with_range_pat_part_list(self,NULL,EXP(OpenBracket),EXP(CloseBracket),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return NULL;
        pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Slice);
        pat->elems = pats;
    } else if (rp_check(self,EXP(DotDot)) && !rp_is_pat_range_end_start(self,1)) {
        // A rest pattern `..`.
        rp_bump(self);if(self->failed)return NULL;  // `..`
        pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Rest);
    } else if (rp_check(self,EXP(DotDotDot)) && !rp_is_pat_range_end_start(self,1)) {
        pat = rp_recover_dotdotdot_rest_pat(self,lo,expected);if(self->failed)return NULL;
    } else {bool condition_1=((form=rp_parse_range_end(self)).has);if(self->failed)return NULL;if (condition_1) {
        pat = rp_parse_pat_range_to(self,form.value);if(self->failed)return NULL;  // `..=X`, `...X`, or `..X`.
    } else {bool condition_2=(rp_eat(self,EXP(Bang)));if(self->failed)return NULL;if (condition_2) {
        pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Never);
    } else {bool condition_3=(rp_eat_keyword(self,KW(Underscore)));if(self->failed)return NULL;if (condition_3) {
        // Parse `_`
        pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Wild);
    } else {bool condition_4=(rp_eat_keyword(self,KW(Mut)));if(self->failed)return NULL;if (condition_4) {
        pat = rp_parse_pat_ident_mut(self);if(self->failed)return NULL;
    } else {bool condition_5=(rp_eat_keyword(self,KW(Ref)));if(self->failed)return NULL;if (condition_5) {
        if (rp_check_keyword(self,KW(Box))) {
            // Suggest `box ref`.
            Span span=span_to(self->st_.prev_token.span,self->st_.token.span);
            rp_bump(self);if(self->failed)return NULL;
            rp_emit(self,SV_LIT("switch the order of `ref` and `box`"),span);
        }
        // Parse ref ident @ pat / ref mut ident @ pat / ref pin const|mut ident @ pat
        PinnednessMutabilityPair pm=rp_parse_pin_and_mut(self);if(self->failed)return NULL;
        ByRef br=(ByRef){0};
        br.yes = true;
        br.pinned = pm.first;
        br.mutbl = pm.second;
        pat = rp_parse_pat_ident(self,br,Mutability_Not,syntax_loc);if(self->failed)return NULL;
    } else {bool condition_6=(rp_eat_keyword(self,KW(Box)));if(self->failed)return NULL;if (condition_6) {
        pat = rp_parse_pat_box(self);if(self->failed)return NULL;
    } else if (rp_check_inline_const(self,0)) {
        // Parse `const pat`
        Expr * const_expr=rp_parse_const_block(self,span_to(lo,self->st_.token.span),true);if(self->failed)return NULL;
        {bool condition_7=((form=rp_parse_range_end(self)).has);if(self->failed)return NULL;if (condition_7) {
            pat = rp_parse_pat_range_begin_with(self,const_expr,form.value);if(self->failed)return NULL;
        } else {
            pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Expr);
            pat->expr = const_expr;
        }}
    } else if (rp_is_builtin(self)) {
        pat = rp_parse_pat_builtin(self);if(self->failed)return NULL;
    } else if (rp_can_be_ident_pat(self) || (rp_is_lit_bad_ident(self).has && rp_may_recover(self))) {
        // Parse `ident @ pat`
        // This can give false positives and parse nullary enums,
        // they are dealt with later in resolve.
        pat = rp_parse_pat_ident(self,(ByRef){0},Mutability_Not,syntax_loc);if(self->failed)return NULL;
    } else if (rp_is_start_of_pat_with_path(self)) {
        // Parse pattern starting with a path
        QSelf * qself=NULL;
        Path * path=NULL;
        {bool condition_8=(rp_eat_lt(self));if(self->failed)return NULL;if (condition_8) {
            // Parse a qualified path
            QSelfPtrPathPtrPair qp=rp_parse_qpath(self,PathStyle_Pat);if(self->failed)return NULL;
            qself = qp.first;
            path = qp.second;
        } else {
            // Parse an unqualified path
            path = rp_parse_path(self,PathStyle_Pat);if(self->failed)return NULL;
        }}
        Span span=span_to(lo,self->st_.prev_token.span);

        if (qself == NULL && rp_check(self,EXP(Bang))) {
            pat = rp_parse_pat_mac_invoc(self,path);if(self->failed)return NULL;
        } else {bool condition_9=((form=rp_parse_range_end(self)).has);if(self->failed)return NULL;if (condition_9) {
            Expr * begin=rp_mk_expr(self,span,RUST_AST_EXPR_Path);
            begin->qself = qself;
            begin->path = path;
            pat = rp_parse_pat_range_begin_with(self,begin,form.value);if(self->failed)return NULL;
        } else if (rp_check(self,EXP(OpenBrace))) {
            pat = rp_parse_pat_struct(self,qself,path);if(self->failed)return NULL;
        } else if (rp_check(self,EXP(OpenParen))) {
            pat = rp_parse_pat_tuple_struct(self,qself,path);if(self->failed)return NULL;
        } else {
            {bool condition_10=(rp_maybe_recover_trailing_expr(self,span,false).has);if(self->failed)return NULL;if (condition_10) {
                pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Err);
            } else {
                pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Path);
                pat->qself = qself;
                pat->path = path;
            }}
        }}
    } else if (rp_tok_is_lifetime(self,self->st_.token) && !self->st_.token.raw && could_be_unclosed_char_literal(self->st_.token.sym) &&
               !(rp_look_ahead_tok(self,1).kind == RUST_TOK_Colon)) {
        // Recover a `'a` as a `'a'` literal
        Lifetime lt=rp_expect_lifetime(self);if(self->failed)return NULL;
        StrView msg=rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected "),sv_from_cstr(expected_to_string_or_fallback(expected))),SV_LIT(", found ")),rp_token_descr(self,self->st_.token));
        Expr * lit=rp_recover_unclosed_char_expr(self,lt.ident,msg,self->st_.token.span);
        Expr * e=rp_mk_expr(self,lo,RUST_AST_EXPR_Lit);
        e->lit = lit->lit;
        pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Expr);
        pat->expr = e;
    } else {
        // Try to parse everything else as literal with optional minus
        Expr * begin=NULL;
        {{
            begin = rp_parse_literal_maybe_minus(self);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            rp_fatal_unexpected_non_pat(self,expected);return NULL;
        }done_1:;}
        OptSpan rec=rp_maybe_recover_trailing_expr(self,begin->span,false);if(self->failed)return NULL;
        if (rec.has) begin = rp_mk_expr_err(self,rec.span);
        {bool condition_11=((form=rp_parse_range_end(self)).has);if(self->failed)return NULL;if (condition_11) {
            pat = rp_parse_pat_range_begin_with(self,begin,form.value);if(self->failed)return NULL;
        } else {
            pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Expr);
            pat->expr = begin;
        }}
    }}}}}}}

    pat->span = span_to(lo,self->st_.prev_token.span);
    pat = rp_maybe_recover_from_bad_qpath_pat(self,pat);if(self->failed)return NULL;
    {bool condition_12=(rp_eat_noexpect(self,RUST_TOK_At));if(self->failed)return NULL;if (condition_12) {pat = rp_recover_intersection_pat(self,pat);if(self->failed)return NULL;}}

    if (!allow_range_pat) rp_ban_pat_range_if_ambiguous(self,pat);

    return pat;
}
Pat * rp_parse_pat_with_range_pat(Parser *self,bool allow_range_pat,Expected expected,PatternLocation syntax_loc){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return NULL;}++self->depth_;Pat * value=rp_parse_pat_with_range_pat_inner(self,allow_range_pat,expected,syntax_loc);--self->depth_;return value;}
Pat * rp_recover_dotdotdot_rest_pat(Parser *self,Span lo,Expected expected){
    // A typoed rest pattern `...`.
    rp_bump(self);if(self->failed)return NULL;  // `...`
    rp_emit(self,SV_LIT("unexpected `...`"),lo);
    if (expected == Expected_ParameterName) {
        // We have `...` in a closure argument, likely meant to be var-arg, which aren't
        // supported in closures (#146489).
        return rp_mk_pat(self,(Span){0},RUST_AST_PAT_Err);
    }
    return rp_mk_pat(self,(Span){0},RUST_AST_PAT_Rest);
}
Pat * rp_recover_intersection_pat(Parser *self,Pat * lhs){
    Pat * rhs=rp_parse_pat_no_top_alt(self,Expected_None,PatternLocation_None);if(self->failed)return NULL;
    Span whole_span=span_to(lhs->span,rhs->span);

    if (rhs->kind == RUST_AST_PAT_Ident && rhs->sub == NULL) {
        // The user inverted the order, so help them fix that.
        rhs->sub = lhs;
        rp_emit(self,SV_LIT("pattern on wrong side of `@`"),whole_span);
    } else {
        // The special case above doesn't apply so we may have e.g. `A(x) @ B(y)`.
        rhs = rp_mk_pat(self,whole_span,RUST_AST_PAT_Wild);
        rp_emit(self,SV_LIT("left-hand side of `@` must be a binding"),whole_span);
    }
    rhs->span = whole_span;
    return rhs;
}
void rp_ban_pat_range_if_ambiguous(Parser *self,const Pat * pat){
    if (pat->kind != RUST_AST_PAT_Range) return;
    if (pat->range_end == RangeEndKind_IncludedDotDotDot) return;
    rp_emit(self,SV_LIT("the range pattern here has ambiguous interpretation"),pat->span);
}
Pat * rp_parse_pat_deref(Parser *self,Expected expected){
    rp_expect_and(self);if(self->failed)return NULL;
    if (rp_tok_is_lifetime(self,self->st_.token)) {
        StrView name=self->st_.token.sym;
        rp_bump(self);if(self->failed)return NULL;  // `'a`
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("unexpected lifetime `"),name),SV_LIT("` in pattern")),self->st_.prev_token.span);
    }

    PinnednessMutabilityPair pm=rp_parse_pin_and_mut(self);if(self->failed)return NULL;
    Pat * subpat=rp_parse_pat_with_range_pat(self,false,expected,PatternLocation_None);if(self->failed)return NULL;
    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_Ref);
    p->sub = subpat;
    p->pinned = pm.first;
    p->mutbl = pm.second;
    return p;
}
static Pat * rp_parse_pat_tuple_or_parens_part(Parser *self){
            return rp_parse_pat_allow_top_guard(self,Expected_None,RecoverComma_No,RecoverColon_No,CommaRecoveryMode_LikelyTuple);
        }
static void rp_parse_pat_tuple_or_parens_part_read(Parser *self,void *data,void *out){(void)data;*(Pat * *)out=rp_parse_pat_tuple_or_parens_part(self);if(self->failed)return ;}
static PatPtrVec rp_parse_pat_tuple_or_parens_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){PatPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_pat_tuple_or_parens_part_read,sizeof(Pat *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (PatPtrVec){0};list.cap=list.len;return list;}
Pat * rp_parse_pat_tuple_or_parens(Parser *self){
    Span open_paren=self->st_.token.span;
    Trailing trailing_comma=Trailing_No;
    PatPtrVec fields=rp_parse_pat_tuple_or_parens_part_list(self,NULL,EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),&trailing_comma,NULL);if(self->failed)return NULL;

    // Here, `(pat,)` is a tuple pattern.
    // For backward compatibility, `(..)` is a tuple pattern as well.
    bool paren_pattern=fields.len == 1 && !(trailing_comma == Trailing_Yes || fields.items[0]->kind == RUST_AST_PAT_Rest);

    Pat * pat=NULL;
    if (paren_pattern) {
        Pat * inner=fields.items[0];
        Span close_paren=self->st_.prev_token.span;
        MaybeRangeEndKindSpanPair form=(MaybeRangeEndKindSpanPair){0};
        {bool condition_1=(inner->kind == RUST_AST_PAT_Expr && rp_may_recover(self) && (form=rp_parse_range_end(self)).has);if(self->failed)return NULL;if (condition_1) {
            // (pat) with optional parentheses are _not_ ambiguous: `(pat)..` / `(pat)..=`
            rp_emit(self,SV_LIT("range pattern bounds cannot have parentheses"),open_paren);
            (void)close_paren;
            pat = rp_parse_pat_range_begin_with(self,inner->expr,form.value);if(self->failed)return NULL;
        } else {bool condition_2=(inner->kind == RUST_AST_PAT_Err && rp_may_recover(self) && (form=rp_parse_range_end(self)).has);if(self->failed)return NULL;if (condition_2) {
            // (pat) with optional parentheses are _not_ ambiguous: `(pat)..` / `(pat)..=`
            rp_emit(self,SV_LIT("range pattern bounds cannot have parentheses"),open_paren);
            pat = rp_parse_pat_range_begin_with(self,rp_mk_expr_err(self,inner->span),form.value);if(self->failed)return NULL;
        } else {
            pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Paren);
            pat->sub = inner;
        }}}
    } else {
        pat = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Tuple);
        pat->elems = fields;
    }

    {bool condition_3=(rp_maybe_recover_trailing_expr(self,span_to(open_paren,self->st_.prev_token.span),false).has);if(self->failed)return NULL;if (condition_3) return rp_mk_pat(self,(Span){0},RUST_AST_PAT_Err);}
    return pat;
}
Pat * rp_parse_pat_ident_mut(Parser *self){
    Span mut_span=self->st_.prev_token.span;

    rp_recover_additional_muts(self);if(self->failed)return NULL;

    ByRef byref=rp_parse_byref(self);if(self->failed)return NULL;

    rp_recover_additional_muts(self);if(self->failed)return NULL;

    // Parse the pattern we hope to be an identifier.
    Pat * pat=rp_parse_pat_no_top_alt(self,Expected_Identifier,PatternLocation_None);if(self->failed)return NULL;

    // If we don't have `mut $ident (@ pat)?`, error.
    if (pat->kind == RUST_AST_PAT_Ident && !pat->by_ref && pat->mutbl == Mutability_Not) {
        // Mutable binding: `mut ident` / `mut ref ident`
        pat->by_ref = byref.yes;
        pat->by_ref_mutbl = byref.mutbl;
        pat->pinned = byref.pinned;
        pat->mutbl = Mutability_Mut;
    } else {
        // Add `mut` to any binding in the parsed pattern.
        bool changed_any_binding=rp_make_all_value_bindings_mutable(self,pat);
        rp_ban_mut_general_pat(self,mut_span,pat,changed_any_binding);
    }
    return pat;
}
static bool rp_make_all_value_bindings_mutable_f(Parser *self,bool *capture_changed,Pat * p){(void)self;
        if (p->kind == RUST_AST_PAT_Ident && !p->by_ref && p->mutbl == Mutability_Not) {
            (*capture_changed) = true;
            p->mutbl = Mutability_Mut;
        }
        return true;
    }
bool rp_make_all_value_bindings_mutable(Parser *self,Pat * pat){(void)self;
    bool changed=false;
    
    walk_pat(self,pat,&changed,rp_make_all_value_bindings_mutable_f);
    return changed;
}
void rp_ban_mut_general_pat(Parser *self,Span lo,const Pat * pat,bool changed_any_binding){
    if (changed_any_binding)
        rp_emit(self,SV_LIT("`mut` must be attached to each individual binding"),span_to(lo,pat->span));
    else
        rp_emit(self,SV_LIT("`mut` must be followed by a named binding"),span_until(lo,pat->span));
}
void rp_recover_additional_muts(Parser *self){
    Span lo=self->st_.token.span;
    for(;;){bool condition_1=(rp_eat_keyword(self,KW(Mut)));if(self->failed)return ;if(!condition_1)break;{
    }}
    if (span_eq(lo,self->st_.token.span)) return;
    Span span=span_to(lo,self->st_.prev_token.span);
    rp_emit(self,SV_LIT("`mut` on a binding may not be repeated"),span);
}
Pat * rp_parse_pat_mac_invoc(Parser *self,Path * path){
    rp_bump(self);if(self->failed)return NULL;
    MacCall * mac=rust_copy(self->arena_,&(MacCall){0},sizeof(MacCall));
    mac->path = path;
    mac->args = rp_parse_delim_args(self);if(self->failed)return NULL;
    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_MacCall);
    p->mac = mac;
    return p;
}
void rp_fatal_unexpected_non_pat(Parser *self,Expected expected){
    StrView msg=rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected "),sv_from_cstr(expected_to_string_or_fallback(expected))),SV_LIT(", found ")),rp_token_descr(self,self->st_.token));
    rp_fail(self,msg,self->st_.token.span);return ;
}
MaybeRangeEndKindSpanPair rp_parse_range_end(Parser *self){
    RangeEndKind re=0;
    {bool condition_1=(rp_eat(self,EXP(DotDotDot)));if(self->failed)return (MaybeRangeEndKindSpanPair){0};if (condition_1)
        re = RangeEndKind_IncludedDotDotDot;
    else {bool condition_2=(rp_eat(self,EXP(DotDotEq)));if(self->failed)return (MaybeRangeEndKindSpanPair){0};if (condition_2)
        re = RangeEndKind_IncludedDotDotEq;
    else {bool condition_3=(rp_eat(self,EXP(DotDot)));if(self->failed)return (MaybeRangeEndKindSpanPair){0};if (condition_3)
        re = RangeEndKind_Excluded;
    else
        return (MaybeRangeEndKindSpanPair){0};}}}
    return (MaybeRangeEndKindSpanPair){true,{re,self->st_.prev_token.span}};
}
Pat * rp_parse_pat_range_begin_with(Parser *self,Expr * begin,RangeEndKindSpanPair re){
    Expr * end=NULL;
    if (rp_is_pat_range_end_start(self,0)) {
        // Parsing e.g. `X..=Y`.
        end = rp_parse_pat_range_end(self);if(self->failed)return NULL;
    } else {
        // Parsing e.g. `X..`.
        if (re.first != RangeEndKind_Excluded) {
            // FIXME(Centril): Consider semantic errors instead in `ast_validation`.
            rp_inclusive_range_with_incorrect_end(self);if(self->failed)return NULL;
        }
    }
    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_Range);
    p->range_lo = begin;
    p->range_hi = end;
    p->range_end = re.first;
    p->range_end_span = re.second;
    return p;
}
void rp_inclusive_range_with_incorrect_end(Parser *self){
    Span span=self->st_.prev_token.span;
    // If the user typed "..==" instead of "..=", we want to give them
    // a specific error message telling them to use "..=".
    // If they typed "..=>", suggest they use ".. =>".
    // Otherwise, we assume that they meant to type a half open exclusive
    // range and give them an error telling them to do that instead.
    bool no_space=self->st_.token.span.lo == span.hi;
    if (self->st_.token.kind == RUST_TOK_Eq && no_space) {
        Span span_with_eq=span_to(span,self->st_.token.span);

        // Ensure the user doesn't receive unhelpful unexpected token errors
        rp_bump(self);if(self->failed)return ;
        if (rp_is_pat_range_end_start(self,0)) {
            {{
                (void)rp_parse_pat_range_end(self);if(self->failed)goto recover_1;
            }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            }done_1:;}
        }
        rp_emit(self,SV_LIT("unexpected `=` after inclusive range"),span_with_eq);
    } else if (self->st_.token.kind == RUST_TOK_Gt && self->st_.prev_token.kind == RUST_TOK_DotDotEq && no_space) {
        rp_emit(self,SV_LIT("unexpected `>` after inclusive range"),self->st_.token.span);
    } else {
        rp_emit(self,SV_LIT("inclusive range with no end"),span);
    }
}
Pat * rp_parse_pat_range_to(Parser *self,RangeEndKindSpanPair re){
    Expr * end=rp_parse_pat_range_end(self);if(self->failed)return NULL;
    if (re.first == RangeEndKind_IncludedDotDotDot) {
        re.first = RangeEndKind_IncludedDotDotEq;
        rp_emit(self,SV_LIT("range-to patterns with `...` are not allowed"),re.second);
    }
    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_Range);
    p->range_hi = end;
    p->range_end = re.first;
    p->range_end_span = re.second;
    return p;
}
bool rp_is_pat_range_end_start(Parser *self,size_t dist){
    if (rp_check_inline_const(self,dist)) return true;
    Token t=rp_look_ahead_tok(self,dist);
    return rp_tok_is_path_start(self,t)  // e.g. `MY_CONST`;
           || t.kind == RUST_TOK_Dot  // e.g. `.5` for recovery;
           || t.kind == RUST_TOK_Literal || t.kind == RUST_TOK_Minus || rp_tok_is_bool_lit(self,t) ||
           rp_tok_is_lifetime(self,t)  // recover `'a` instead of `'a'`
           || (rp_may_recover(self)  // recover leading `(`
               && t.kind == RUST_TOK_OpenParen && rp_look_ahead_tok(self,dist + 1).kind != RUST_TOK_OpenParen &&
               rp_is_pat_range_end_start(self,dist + 1));
}
Expr * rp_parse_pat_range_end(Parser *self){
    // recover leading `(`
    OptSpan open_paren=(OptSpan){0};
    {bool condition_1=(rp_may_recover(self) && rp_eat_noexpect(self,RUST_TOK_OpenParen));if(self->failed)return NULL;if (condition_1) open_paren = (OptSpan){true,self->st_.prev_token.span};}

    Expr * bound=NULL;
    if (rp_check_inline_const(self,0)) {
        bound = rp_parse_const_block(self,self->st_.token.span,true);if(self->failed)return NULL;
    } else if (rp_check_path(self)) {
        Span lo=self->st_.token.span;
        QSelf * qself=NULL;
        Path * path=NULL;
        {bool condition_2=(rp_eat_lt(self));if(self->failed)return NULL;if (condition_2) {
            // Parse a qualified path
            QSelfPtrPathPtrPair qp=rp_parse_qpath(self,PathStyle_Pat);if(self->failed)return NULL;
            qself = qp.first;
            path = qp.second;
        } else {
            // Parse an unqualified path
            path = rp_parse_path(self,PathStyle_Pat);if(self->failed)return NULL;
        }}
        Span hi=self->st_.prev_token.span;
        bound = rp_mk_expr(self,span_to(lo,hi),RUST_AST_EXPR_Path);
        bound->qself = qself;
        bound->path = path;
    } else {
        bound = rp_parse_literal_maybe_minus(self);if(self->failed)return NULL;
    }

    OptSpan recovered=rp_maybe_recover_trailing_expr(self,bound->span,true);if(self->failed)return NULL;

    // recover trailing `)`
    if (open_paren.has) {
        rp_expect(self,EXP(CloseParen));if(self->failed)return NULL;
        rp_emit(self,SV_LIT("range pattern bounds cannot have parentheses"),open_paren.span);
    }

    return recovered.has ? rp_mk_expr_err(self,recovered.span) : bound;
}
bool rp_is_start_of_pat_with_path(Parser *self){
    return rp_check_path(self)
           // Just for recovery (see `can_be_ident`).
           || (rp_tok_is_ident(self,self->st_.token) && !rp_tok_is_bool_lit(self,self->st_.token) && !rp_tok_is_keyword(self,self->st_.token,RUST_KW_In));
}
bool rp_can_be_ident_pat(Parser *self){
    if (!rp_check_ident(self)) return false;
    if (rp_tok_is_bool_lit(self,self->st_.token)) return false;            // Avoid `true` or `false` as a binding as it is a literal.
    if (rp_tok_is_path_segment_keyword(self,self->st_.token)) return false;  // Avoid e.g. `Self` as it is a path.
    // Avoid `in`. Due to recovery in the list parser this messes with `for ( $pat in $expr )`.
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_In)) return false;
    // Try to do something more complex?
    Tok k=rp_look_ahead_tok(self,1).kind;
    return !(k == RUST_TOK_OpenParen     // A tuple struct pattern.
             || k == RUST_TOK_OpenBrace  // A struct pattern.
             || k == RUST_TOK_DotDotDot || k == RUST_TOK_DotDotEq || k == RUST_TOK_DotDot  // A range pattern.
             || k == RUST_TOK_PathSep  // A tuple / struct variant pattern.
             || k == RUST_TOK_Bang);   // A macro expanding to a pattern.
}
Pat * rp_parse_pat_ident(Parser *self,ByRef by_ref,Mutability mutbl,PatternLocation syntax_loc){
    Ident ident=rp_parse_ident_common(self,false);if(self->failed)return NULL;

    if (rp_may_recover(self) && syntax_loc != PatternLocation_FunctionParameter && rp_check_noexpect(self,RUST_TOK_Lt) &&
        (rp_tok_can_begin_type(self,rp_look_ahead_tok(self,1)))) {
        rp_fail(self,SV_LIT("generic args in patterns require the turbofish syntax"),self->st_.token.span);return NULL;
    }

    Pat * sub=NULL;
    {bool condition_1=(rp_eat(self,EXP(At)));if(self->failed)return NULL;if (condition_1) {sub = rp_parse_pat_no_top_alt(self,Expected_BindingPattern,PatternLocation_None);if(self->failed)return NULL;}}

    // Just to be friendly, if they write something like `ref Some(i)`,
    // we end up here with `(` as the current token.
    // This shortly leads to a parse error. Note that if there is no explicit
    // binding mode then we do not end up here, because the lookahead
    // will direct us over to `parse_enum_variant()`.
    if (self->st_.token.kind == RUST_TOK_OpenParen) {rp_fail(self,SV_LIT("expected identifier, found enum pattern"),self->st_.prev_token.span);return NULL;}

    // Check for method calls after the `ident`,
    // but not `ident @ subpat` as `subpat` was already checked and `ident` continues with `@`.
    {bool condition_2=(sub == NULL && rp_maybe_recover_trailing_expr(self,ident.span,false).has);if(self->failed)return NULL;if (condition_2) return rp_mk_pat(self,(Span){0},RUST_AST_PAT_Err);}

    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_Ident);
    p->by_ref = by_ref.yes;
    p->by_ref_mutbl = by_ref.mutbl;
    p->pinned = by_ref.pinned;
    p->mutbl = mutbl;
    p->ident = ident;
    p->sub = sub;
    return p;
}
Pat * rp_parse_pat_struct(Parser *self,QSelf * qself,Path * path){
    rp_bump(self);if(self->failed)return NULL;
    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_Struct);
    p->qself = qself;
    p->path = path;
    {{
        rp_parse_pat_fields(self,p);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
        rp_emit_err(self,e);
        rp_recover_stmt(self);
        p->fields.len=0;
        p->rest = PatRest_Recovered;
    }done_1:;}
    rp_bump(self);if(self->failed)return NULL;
    return p;
}
static Pat * rp_parse_pat_tuple_struct_part(Parser *self){
        return rp_parse_pat_allow_top_guard(self,Expected_None,RecoverComma_No,RecoverColon_No,CommaRecoveryMode_EitherTupleOrPipe);
    }
static void rp_parse_pat_tuple_struct_part_read(Parser *self,void *data,void *out){(void)data;*(Pat * *)out=rp_parse_pat_tuple_struct_part(self);if(self->failed)return ;}
static PatPtrVec rp_parse_pat_tuple_struct_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){PatPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_pat_tuple_struct_part_read,sizeof(Pat *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (PatPtrVec){0};list.cap=list.len;return list;}
Pat * rp_parse_pat_tuple_struct(Parser *self,QSelf * qself,Path * path){
    PatPtrVec fields=rp_parse_pat_tuple_struct_part_list(self,NULL,EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return NULL;
    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_TupleStruct);
    p->qself = qself;
    p->path = path;
    p->elems = fields;
    return p;
}
bool rp_isnt_pattern_start(Parser *self){
    Tok k=self->st_.token.kind;
    return k == RUST_TOK_Eq || k == RUST_TOK_Colon || k == RUST_TOK_Comma || k == RUST_TOK_Semi || k == RUST_TOK_At ||
           k == RUST_TOK_OpenBrace || k == RUST_TOK_CloseBrace || k == RUST_TOK_CloseParen;
}
static bool rp_parse_pat_builtin_part(Parser *self,Pat * *capture_res,Span lo,Ident ident){
        (void)lo;
        if (sv_eq(ident.name,SV_LIT("deref"))) {
            Pat * sub=rp_parse_pat_allow_top_guard(self,Expected_None,RecoverComma_Yes,RecoverColon_Yes,CommaRecoveryMode_LikelyTuple);if(self->failed)return false;
            (*capture_res) = rp_mk_pat(self,(Span){0},RUST_AST_PAT_Deref);
            (*capture_res)->sub = sub;
            return true;
        }
        return false;
    }
static void rp_parse_pat_builtin_part_invoke(Parser *self,Pat * *capture_res){Span lo=self->st_.token.span;rp_bump(self);if(self->failed)return ;rp_bump(self);if(self->failed)return ;if(self->st_.token.kind!=RUST_TOK_Ident||self->st_.token.raw){rp_fail(self,SV_LIT("expected identifier after `builtin #`"),self->st_.token.span);return ;}Ident ident=rp_tok_ident(self,self->st_.token);rp_bump(self);if(self->failed)return ;rp_expect(self,EXP(OpenParen));if(self->failed)return ;bool known=rp_parse_pat_builtin_part(self,capture_res,lo,ident);if(self->failed)return ;if(!known){rp_fail(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("unknown `builtin #` construct `"),ident.name),SV_LIT("`")),span_to(lo,ident.span));return ;}rp_expect(self,EXP(CloseParen));if(self->failed)return ;}
Pat * rp_parse_pat_builtin(Parser *self){
    Pat * res=NULL;
    rp_parse_pat_builtin_part_invoke(self,&res);if(self->failed)return NULL;
    return res;
}
Pat * rp_parse_pat_box(Parser *self){
    Span box_span=self->st_.prev_token.span;

    if (rp_isnt_pattern_start(self)) {
        rp_emit(self,rust_concat(self->arena_,SV_LIT("expected pattern, found "),rp_token_descr(self,self->st_.token)),self->st_.token.span);

        // We cannot use `parse_pat_ident()` since it will complain `box`
        // is not an identifier.
        Pat * sub=NULL;
        {bool condition_1=(rp_eat(self,EXP(At)));if(self->failed)return NULL;if (condition_1) {sub = rp_parse_pat_no_top_alt(self,Expected_BindingPattern,PatternLocation_None);if(self->failed)return NULL;}}

        Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_Ident);
        p->ident.name=SV_LIT("box");
        p->ident.span = box_span;
        p->sub = sub;
        return p;
    }
    Pat * pat=rp_parse_pat_with_range_pat(self,false,Expected_None,PatternLocation_None);if(self->failed)return NULL;
    Pat * p=rp_mk_pat(self,(Span){0},RUST_AST_PAT_Box);
    p->sub = pat;
    return p;
}
void rp_parse_pat_fields(Parser *self,Pat * out){
    PatFieldVec fields=(PatFieldVec){0};
    PatRest etc=PatRest_None;
    Span etc_span=(Span){0};
    bool ate_comma=true;
    MaybePErr delayed_err=(MaybePErr){0};

    while (self->st_.token.kind != RUST_TOK_CloseBrace) {
        // check that a comma comes after every field
        if (!ate_comma) {
            PErr err=(PErr){0};
            if (self->st_.token.kind == RUST_TOK_At) {
                Ident prev_field=fields.items[fields.len-1].ident;
                err = rp_report_misplaced_at_in_struct_pat(self,prev_field);
            } else {
                err = (PErr){.msg=SV_LIT("expected `,`"),.span=self->st_.token.span};
            }
            if (delayed_err.has) rp_emit_err(self,delayed_err.value);
            {rp_raise(self,err);return ;}
        }
        ate_comma = false;

        if (rp_check(self,EXP(DotDot)) || rp_check_noexpect(self,RUST_TOK_DotDotDot) || rp_check_keyword(self,KW(Underscore))) {
            etc = PatRest_Rest;
            etc_span = self->st_.token.span;

            rp_recover_bad_dot_dot(self);
            rp_bump(self);if(self->failed)return ;  // `..` || `...` || `_`

            if (self->st_.token.kind == RUST_TOK_CloseBrace) break;
            PErr err=(PErr){.msg=rust_concat(self->arena_,SV_LIT("expected `}`, found "),rp_token_descr(self,self->st_.token)),.span=self->st_.token.span};
            if (self->st_.token.kind == RUST_TOK_Comma) {
                rp_bump(self);if(self->failed)return ;
                ate_comma = true;
            }

            if (self->st_.token.kind == RUST_TOK_CloseBrace) {
                // If the struct looks otherwise well formed, recover and continue.
                rp_emit_err(self,err);
                break;
            } else if (rp_tok_is_ident(self,self->st_.token) && ate_comma) {
                // Accept fields coming after `..,`.
                // This way we avoid "pattern missing fields" errors afterwards.
                // We delay this error until the end in order to have a span for a
                // suggested fix.
                if (delayed_err.has) {
                    rp_emit_err(self,delayed_err.value);
                    {rp_raise(self,err);return ;}
                }
                delayed_err=(MaybePErr){true,err};
            } else {
                if (delayed_err.has) rp_emit_err(self,delayed_err.value);
                {rp_raise(self,err);return ;}
            }
        }

        AttrWrapper attrs=(AttrWrapper){0};
        {{
            attrs = rp_parse_outer_attributes(self);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            if (delayed_err.has) rp_emit_err(self,delayed_err.value);
            {rp_raise(self,caught_1);return ;}
        }done_1:;}
        Span lo=self->st_.token.span;
        PatField field=(PatField){0};
        {{
            field = rp_parse_pat_field(self,lo,attrs.attrs);if(self->failed)goto recover_2;
        }goto done_2;recover_2:;if(self->fatal)return ;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
            if (delayed_err.has) {
                rp_emit_err(self,delayed_err.value);
                delayed_err.has=false;
            }
            {rp_raise(self,caught_2);return ;}
        }done_2:;}
        ate_comma = rp_eat(self,EXP(Comma));if(self->failed)return ;
        arena_push(self->arena_,&fields,(field));
    }

    if (delayed_err.has) rp_emit_err(self,delayed_err.value);
    out->fields = fields;
    out->rest = etc;
    out->rest_span = etc_span;
}
PErr rp_report_misplaced_at_in_struct_pat(Parser *self,Ident prev_field){
    Span span=span_to(prev_field.span,self->st_.token.span);
    Token t=rp_look_ahead_tok(self,1);
    if (t.kind == RUST_TOK_DotDot) return (PErr){.msg=SV_LIT("`@ ..` is not supported in struct patterns"),.span=span_to(span,t.span)};
    return (PErr){.msg=SV_LIT("unexpected `@` in struct pattern"),.span=span};
}
void rp_recover_bad_dot_dot(Parser *self){
    if (self->st_.token.kind == RUST_TOK_DotDot) return;
    rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected field pattern, found `"),rp_token_str(self,self->st_.token)),SV_LIT("`")),self->st_.token.span);
}
PatField rp_parse_pat_field(Parser *self,Span lo,AttrVec attrs){
    // Check if a colon exists one ahead. This means we're parsing a fieldname.
    Span hi=(Span){0};
    PatField f=(PatField){0};
    if ((rp_look_ahead_tok(self,1).kind == RUST_TOK_Colon)) {
        // Parsing a pattern of the form `fieldname: pat`.
        Ident fieldname=rp_parse_field_name(self);if(self->failed)return (PatField){0};
        rp_bump(self);if(self->failed)return (PatField){0};
        Pat * pat=rp_parse_pat_allow_top_guard(self,Expected_None,RecoverComma_No,RecoverColon_No,CommaRecoveryMode_EitherTupleOrPipe);if(self->failed)return (PatField){0};
        hi = pat->span;
        f.ident = fieldname;
        f.pat = pat;
        f.is_shorthand = false;
    } else {
        // Parsing a pattern of the form `(box) (ref) (mut) fieldname`.
        bool is_box=rp_eat_keyword(self,KW(Box));if(self->failed)return (PatField){0};
        Span boxed_span=self->st_.token.span;
        Mutability mutability=rp_parse_mutability(self);if(self->failed)return (PatField){0};
        ByRef by_ref=rp_parse_byref(self);if(self->failed)return (PatField){0};

        Ident fieldname=rp_parse_ident_common(self,false);if(self->failed)return (PatField){0};
        hi = self->st_.prev_token.span;
        Pat * fieldpat=rp_mk_pat(self,span_to(boxed_span,hi),RUST_AST_PAT_Ident);
        fieldpat->by_ref = by_ref.yes;
        fieldpat->by_ref_mutbl = by_ref.mutbl;
        fieldpat->pinned = by_ref.pinned;
        fieldpat->mutbl = mutability;
        fieldpat->ident = fieldname;
        Pat * subpat=fieldpat;
        if (is_box) {
            subpat = rp_mk_pat(self,span_to(lo,hi),RUST_AST_PAT_Box);
            subpat->sub = fieldpat;
        }
        f.ident = fieldname;
        f.pat = subpat;
        f.is_shorthand = true;
    }
    f.attrs = attrs;
    f.span = span_to(lo,hi);
    return f;
}
static bool rp_pat_could_be_never_pattern_visit(Parser *self,bool *capture_could_be,Pat * p){(void)self;
        if (p->kind == RUST_AST_PAT_Never || p->kind == RUST_AST_PAT_MacCall) {
            (*capture_could_be) = true;
            return false;
        }
        if (p->kind == RUST_AST_PAT_Or) {
            bool all=true;
            for(size_t item1=0;item1<p->elems.len;++item1){Pat * q=p->elems.items[item1];if (!rp_pat_could_be_never_pattern(q)) all = false;}
            (*capture_could_be) = all;
            return false;
        }
        return true;
    }
bool rp_pat_could_be_never_pattern(Pat * pat){
    bool could_be=false;
    
    walk_pat(NULL,pat,&could_be,rp_pat_could_be_never_pattern_visit);
    return could_be;
}
Ty * rp_pat_to_ty(Parser *self,const Pat * pat){
    Ty * t=NULL;
    switch (pat->kind) {
    case RUST_AST_PAT_Wild: t = rp_mk_ty(self,pat->span,RUST_AST_TY_Infer); break;
    case RUST_AST_PAT_Ident:
        if (pat->by_ref || pat->mutbl != Mutability_Not || pat->sub) return NULL;
        t = rp_mk_ty(self,pat->span,RUST_AST_TY_Path);
        t->path = rp_mk_path(self,pat->ident.span);
        {
            PathSegment s=(PathSegment){0};
            s.ident = pat->ident;
            arena_push(self->arena_,&t->path->segments,(s));
        }
        break;
    case RUST_AST_PAT_Path:
        t = rp_mk_ty(self,pat->span,RUST_AST_TY_Path);
        t->qself = pat->qself;
        t->path = pat->path;
        break;
    case RUST_AST_PAT_MacCall:
        t = rp_mk_ty(self,pat->span,RUST_AST_TY_MacCall);
        t->mac = pat->mac;
        break;
    case RUST_AST_PAT_Ref: {
        Ty * inner=pat->sub ? rp_pat_to_ty(self,pat->sub) : NULL;
        if (!inner) return NULL;
        t = rp_mk_ty(self,pat->span,pat->pinned == Pinnedness_Pinned ? RUST_AST_TY_PinnedRef : RUST_AST_TY_Ref);
        t->inner = inner;
        t->mutbl = pat->mutbl;
        break;
    }
    case RUST_AST_PAT_Slice: {
        if (pat->elems.len != 1) return NULL;
        Ty * inner=rp_pat_to_ty(self,pat->elems.items[0]);
        if (!inner) return NULL;
        t = rp_mk_ty(self,pat->span,RUST_AST_TY_Slice);
        t->inner = inner;
        break;
    }
    case RUST_AST_PAT_Tuple: {
        TyPtrVec tys=(TyPtrVec){0};
        for(size_t item1=0;item1<pat->elems.len;++item1){Pat * q=pat->elems.items[item1];{
            Ty * e=rp_pat_to_ty(self,q);
            if (!e) return NULL;
            arena_push(self->arena_,&tys,(e));
        }}
        t = rp_mk_ty(self,pat->span,RUST_AST_TY_Tup);
        t->elems = tys;
        break;
    }
    default: return NULL;
    }
    return t;
}
Pat * rp_maybe_recover_from_bad_qpath_pat(Parser *self,Pat * pat){
    if (rp_may_recover(self) && self->st_.token.kind == RUST_TOK_PathSep) {
        {Ty * ty=rp_pat_to_ty(self,pat);if (ty) {
            QSelfPtrPathPtrPair qp=rp_maybe_recover_from_bad_qpath_stage_2(self,ty->span,ty,PathStyle_Pat);if(self->failed)return NULL;
            Pat * p=rp_mk_pat(self,qp.second->span,RUST_AST_PAT_Path);
            p->qself = qp.first;
            p->path = qp.second;
            return p;
        }}
    }
    return pat;
}
Pat * rp_recover_colon_colon_in_pat_typo(Parser *self,Pat * first_pat,Expected expected){
    if (self->st_.token.kind != RUST_TOK_Colon) return first_pat;
    // Look for `Foo:bar` and recover as `Foo::bar`.
    ParserState snapshot_pat=rp_create_snapshot_for_diagnostic(self);
    ParserState snapshot_type=rp_create_snapshot_for_diagnostic(self);
    PErr err=(PErr){0};
    {{
        rp_expected_one_of_not_found(self,(ExpTokList){0},(ExpTokList){0});if(self->failed)goto recover_1;
        return first_pat;  // Ok(_): nothing to recover
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
        err = e;
    }done_1:;}
    ParserState cur=self->st_;
    ParserState final_state=cur;

    // Try parsing the pattern after the colon on the pattern snapshot.
    self->st_ = snapshot_pat;
    rp_bump(self);if(self->failed)return NULL;
    Pat * pat=NULL;
    {{
        pat = rp_parse_pat_no_top_alt(self,expected,PatternLocation_None);if(self->failed)goto recover_2;
    }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
        pat = NULL;
    }done_2:;}
    if (pat) {
        Span new_span=span_to(first_pat->span,pat->span);
        bool show_sugg=false;
        if ((pat->kind == RUST_AST_PAT_Struct || pat->kind == RUST_AST_PAT_TupleStruct || pat->kind == RUST_AST_PAT_Path) &&
            pat->qself == NULL) {
            if (first_pat->kind == RUST_AST_PAT_Ident) {
                PathSegment s=(PathSegment){0};
                s.ident = first_pat->ident;
                {size_t pos=0;arena_push(self->arena_,&pat->path->segments,(s));memmove(pat->path->segments.items+pos+1,pat->path->segments.items+pos,(pat->path->segments.len-pos-1)*sizeof(*pat->path->segments.items));pat->path->segments.items[pos]=s;}
                pat->path->span = new_span;
                show_sugg = true;
                first_pat = pat;
            } else if (first_pat->kind == RUST_AST_PAT_Path) {
                PathSegmentVec segs=first_pat->path->segments;
                for(size_t j=0;j<pat->path->segments.len;++j)arena_push(self->arena_,&segs,(pat->path->segments.items[j]));
                pat->path->segments = segs;
                pat->path->span = new_span;
                pat->qself = first_pat->qself;
                first_pat = pat;
                show_sugg = true;
            }
        } else if (pat->kind == RUST_AST_PAT_Ident && !pat->by_ref && pat->mutbl == Mutability_Not && pat->sub == NULL) {
            if (first_pat->kind == RUST_AST_PAT_Ident) {
                Pat * p=rp_mk_pat(self,new_span,RUST_AST_PAT_Path);
                p->path = rp_mk_path(self,new_span);
                PathSegment a, b;
                a.ident = first_pat->ident;
                b.ident = pat->ident;
                arena_push(self->arena_,&p->path->segments,(a));
                arena_push(self->arena_,&p->path->segments,(b));
                first_pat = p;
                show_sugg = true;
            } else if (first_pat->kind == RUST_AST_PAT_Path) {
                Pat * p=rp_mk_pat(self,new_span,RUST_AST_PAT_Path);
                p->qself = first_pat->qself;
                p->path = rp_mk_path(self,new_span);
                p->path->segments = first_pat->path->segments;
                PathSegment b=(PathSegment){0};
                b.ident = pat->ident;
                arena_push(self->arena_,&p->path->segments,(b));
                first_pat = p;
                show_sugg = true;
            }
        }
        if (!show_sugg) {
            // Carry on as if we had not done anything. This should be unreachable.
            first_pat = rp_mk_pat(self,new_span,RUST_AST_PAT_Err);
        }
        final_state = self->st_;  // restore_snapshot(snapshot_pat)
    }

    // Try parsing a type after the colon on the type snapshot.
    self->st_ = snapshot_type;
    rp_bump(self);if(self->failed)return NULL;
    Ty * ty=NULL;
    {{
        ty = rp_parse_ty(self);if(self->failed)goto recover_3;
    }goto done_3;recover_3:;if(self->fatal)return NULL;PErr caught_3=self->error;(void)caught_3;self->failed=false;{
        ty = NULL;
    }done_3:;}
    if (ty) {
        final_state = self->st_;  // restore_snapshot(snapshot_type)
        Span new_span=span_to(first_pat->span,ty->span);
        first_pat = rp_mk_pat(self,new_span,RUST_AST_PAT_Err);
    }
    self->st_ = final_state;
    rp_emit_err(self,err);
    return first_pat;
}
void rp_maybe_recover_unexpected_comma(Parser *self,Span lo,CommaRecoveryMode rt){
    if (self->st_.token.kind != RUST_TOK_Comma) return;
    rp_recover_unexpected_comma(self,lo,rt);return ;
}
void rp_recover_unexpected_comma(Parser *self,Span lo,CommaRecoveryMode rt){
    (void)lo;
    (void)rt;
    // An unexpected comma after a top-level pattern is a clue that the
    // user (perhaps more accustomed to some other language) forgot the
    // parentheses in what should have been a tuple pattern; return a
    // suggestion-enhanced error here rather than choking on the comma later.
    Span comma_span=self->st_.token.span;
    rp_bump(self);if(self->failed)return ;
    {{
        rp_skip_pat_list(self);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        // We didn't expect this to work anyway; we just wanted to advance to the
        // end of the comma-sequence so we know the span to suggest parenthesizing.
    }done_1:;}
    rp_fail(self,SV_LIT("unexpected `,` in pattern"),comma_span);return ;
}
void rp_skip_pat_list(Parser *self){
    while (!rp_check(self,EXP(CloseParen))) {
        (void)rp_parse_pat_no_top_alt(self,Expected_None,PatternLocation_None);if(self->failed)return ;
        {bool condition_1=(!rp_eat(self,EXP(Comma)));if(self->failed)return ;if (condition_1) return;}
    }
}
