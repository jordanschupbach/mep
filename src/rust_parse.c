// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
bool token_type_set_is_empty(TokenTypeSet *self){ return rust_parse_expected_empty(&self->expected_); }
void token_type_set_insert(TokenTypeSet *self,TokenType t){ rust_parse_expected_insert(&self->expected_,((unsigned)t)); }
void token_type_set_clear(TokenTypeSet *self){ self->expected_=(RustParseExpected){0}; }
bool token_type_set_contains(TokenTypeSet *self,TokenType t){
        return rust_parse_expected_contains(&self->expected_,((unsigned)t));
    }
TokenTypeVec token_type_set_items(TokenTypeSet *self,Arena *arena){
        uint8_t types[RUST_EXPECT_Count_];
        size_t count=rust_parse_expected_items(&self->expected_,types);
        TokenTypeVec v=(TokenTypeVec){0};
        
        for (size_t i=0; i < count; ++i) arena_push(arena,&v,(((TokenType)types[i])));
        return v;
    }
InnerAttrPolicy inner_attr_policy_permitted(void){ return (InnerAttrPolicy)INIT_InnerAttrPolicy; }
InnerAttrPolicy inner_attr_policy_forbidden(void){
        InnerAttrPolicy p=(InnerAttrPolicy)INIT_InnerAttrPolicy;
        p.permitted = false;
        return p;
    }
InnerAttrPolicy inner_attr_policy_forbidden_after(InnerAttrForbiddenReasonKind r,Span sp){
        InnerAttrPolicy p=(InnerAttrPolicy)INIT_InnerAttrPolicy;
        p.permitted = false;
        p.has_reason = true;
        p.reason = r;
        p.prev_span = sp;
        return p;
    }
PrecBound prec_bound_unbounded(void){ return (PrecBound){0}; }
PrecBound prec_bound_included(ExprPrecedence p){
        PrecBound b=(PrecBound){0};
        b.kind = PrecBound_Included;
        b.prec = p;
        return b;
    }
PrecBound prec_bound_excluded(ExprPrecedence p){
        PrecBound b=(PrecBound){0};
        b.kind = PrecBound_Excluded;
        b.prec = p;
        return b;
    }
bool attr_wrapper_is_empty(AttrWrapper *self){ return (!self->attrs.len); }
AttrWrapper attr_wrapper_empty(void){ return (AttrWrapper){0}; }
SeqSep seq_sep_trailing_allowed(ExpTok s){
        SeqSep r=(SeqSep)INIT_SeqSep;
        r.has_sep = true;
        r.sep = s;
        r.trailing_sep_allowed = true;
        return r;
    }
SeqSep seq_sep_none(void){ return (SeqSep)INIT_SeqSep; }
void rp_fail(Parser *self,StrView msg,Span sp){ {rp_raise(self,(PErr){.msg=msg,.span=sp});return ;} }
void rp_emit(Parser *self,StrView msg,Span sp){ arena_push(self->arena_,&self->diags,((PErr){.msg=msg,.span=sp})); }
void rp_emit_err(Parser *self,PErr e){ arena_push(self->arena_,&self->diags,(e)); }
PErr rp_make_err(Parser *self,StrView msg,Span sp){(void)self; return (PErr){.msg=msg,.span=sp}; }
ParserState rp_create_snapshot_for_diagnostic(Parser *self){ return self->st_; }
void rp_restore_snapshot(Parser *self,ParserState s){ self->st_ = s; }
StrView rp_text(Parser *self,Span s){ return sv_sub(self->src_,s.lo,s.hi - s.lo); }
uint32_t rp_cur_index(Parser *self){ return self->st_.cursor.pos - 1; }
bool rp_may_recover(Parser *self){ return self->st_.recovery == Recovery_Allowed; }
void rp_unexpected(Parser *self){ rp_unexpected_any(self);return ; }
bool rp_check_noexpect(Parser *self,Tok t){ return self->st_.token.kind == t; }
bool rp_eat_noexpect(Parser *self,Tok t){
        bool p=rp_check_noexpect(self,t);
        if (p) {rp_bump(self);if(self->failed)return false;}
        return p;
    }
bool rp_eat(Parser *self,ExpTok exp){
        bool p=rp_check(self,exp);
        if (p) {rp_bump(self);if(self->failed)return false;}
        return p;
    }
bool rp_check_or_expected(Parser *self,bool ok,TokenType tt){
        if (!ok) token_type_set_insert(&self->st_.expected_token_types,tt);
        return ok;
    }
bool rp_check_ident(Parser *self){ return rp_check_or_expected(self,rp_tok_is_ident(self,self->st_.token),RUST_EXPECT_Ident); }
bool rp_check_path(Parser *self){ return rp_check_or_expected(self,rp_tok_is_path_start(self,self->st_.token),RUST_EXPECT_Path); }
bool rp_check_type(Parser *self){ return rp_check_or_expected(self,rp_tok_can_begin_type(self,self->st_.token),RUST_EXPECT_Type); }
bool rp_check_plus(Parser *self){ return rp_check_or_expected(self,self->st_.token.kind == RUST_TOK_Plus || self->st_.token.kind == RUST_TOK_PlusEq,RUST_EXPECT_Plus); }
bool rp_eat_plus(Parser *self){ return rp_break_and_eat(self,EXP(Plus)); }
void rp_expect_and(Parser *self){
        {bool condition_1=(!rp_break_and_eat(self,EXP(And)));if(self->failed)return ;if (condition_1) {rp_unexpected(self);return ;}}
    }
void rp_expect_or(Parser *self){
        {bool condition_1=(!rp_break_and_eat(self,EXP(Or)));if(self->failed)return ;if (condition_1) {rp_unexpected(self);return ;}}
    }
void rp_expect_lt(Parser *self){
        {bool condition_1=(!rp_eat_lt(self));if(self->failed)return ;if (condition_1) {rp_unexpected(self);return ;}}
    }
Constness rp_parse_constness(Parser *self,Case c){ return rp_parse_constness_(self,c,false); }
Constness rp_parse_closure_constness(Parser *self){ return rp_parse_constness_(self,Case_Sensitive,true); }
Mutability rp_parse_mutability(Parser *self){ return rp_eat_keyword(self,KW(Mut)) ? Mutability_Mut : Mutability_Not; }
Span rp_token_uninterpolated_span(Parser *self){ return self->st_.token.span; }
Span rp_prev_token_uninterpolated_span(Parser *self){ return self->st_.prev_token.span; }
bool rp_tok_is_ident(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Ident; }
bool rp_tok_is_lifetime(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Lifetime; }
bool rp_tok_is_keyword(Parser *self,Token t,Kw k){(void)self; return t.kind == RUST_TOK_Ident && !t.raw && t.kw == k; }
bool rp_tok_is_ident_named(Parser *self,Token t,StrView name){(void)self; return t.kind == RUST_TOK_Ident && sv_eq(t.sym,name); }
bool rp_tok_is_reserved_ident(Parser *self,Token t){
        return t.kind == RUST_TOK_Ident && !t.raw && rust_lex_kw_is_reserved(t.kw,self->edition_);
    }
bool rp_tok_is_non_reserved_ident(Parser *self,Token t){
        return t.kind == RUST_TOK_Ident && (t.raw || !rust_lex_kw_is_reserved(t.kw,self->edition_));
    }
bool rp_tok_is_used_keyword(Parser *self,Token t){
        return t.kind == RUST_TOK_Ident && !t.raw && rust_lex_kw_is_used_keyword(t.kw,self->edition_);
    }
bool rp_tok_is_unused_keyword(Parser *self,Token t){
        return t.kind == RUST_TOK_Ident && !t.raw && rust_lex_kw_is_unused_keyword(t.kw,self->edition_);
    }
bool rp_tok_is_special_ident(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Ident && !t.raw && rust_lex_kw_is_special(t.kw); }
bool rp_tok_is_path_segment_keyword(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_Ident && !t.raw && rust_lex_kw_is_path_segment_keyword(t.kw);
    }
bool rp_tok_is_bool_lit(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_Ident && !t.raw && (t.kw == RUST_KW_True || t.kw == RUST_KW_False);
    }
bool rp_tok_is_lit(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Literal; }
bool rp_tok_is_numeric_lit(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_Literal && (t.lit == RUST_LIT_Integer || t.lit == RUST_LIT_Float);
    }
bool rp_tok_is_integer_lit(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Literal && t.lit == RUST_LIT_Integer; }
bool rp_tok_is_qpath_start(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Lt || t.kind == RUST_TOK_Shl; }
bool rp_tok_is_path_start(Parser *self,Token t){
        return t.kind == RUST_TOK_PathSep || rp_tok_is_qpath_start(self,t) || rp_tok_is_path_segment_keyword(self,t) ||
               rp_tok_is_non_reserved_ident(self,t);
    }
bool rp_tok_is_mutability(Parser *self,Token t){ return rp_tok_is_keyword(self,t,RUST_KW_Mut) || rp_tok_is_keyword(self,t,RUST_KW_Const); }
bool rp_tok_is_range_separator(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_DotDot || t.kind == RUST_TOK_DotDotDot || t.kind == RUST_TOK_DotDotEq;
    }
bool rp_tok_is_like_plus(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Plus || t.kind == RUST_TOK_PlusEq; }
bool rp_tok_is_punct(Parser *self,Token t){(void)self; return rust_lex_token_is_punct(t.kind); }
bool rp_tok_is_close_delim_or_eof(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_CloseParen || t.kind == RUST_TOK_CloseBrace || t.kind == RUST_TOK_CloseBracket || t.kind == RUST_TOK_Eof;
    }
bool rp_tok_is_open_delim(Parser *self,Token t){(void)self;
        return t.kind == RUST_TOK_OpenParen || t.kind == RUST_TOK_OpenBrace || t.kind == RUST_TOK_OpenBracket;
    }
bool rp_tok_can_begin_string_literal(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_Literal; }
Ident rp_tok_ident(Parser *self,Token t){(void)self;
        Ident id=(Ident){0};
        id.name=t.sym;
        id.span = t.span;
        id.raw = t.raw;
        return id;
    }
bool rp_ident_is_reserved(Parser *self,Ident id){
        return !id.raw && rust_lex_kw_is_reserved(rust_lex_kw_lookup(id.name.ptr,id.name.len),self->edition_);
    }
StrView rp_token_str(Parser *self,Token t){ return rust_token_to_string(t,self->src_); }
void rp_label_expected_raw_ref(Parser *self){(void)self;}
Expr * rp_mk_expr(Parser *self,Span sp,ExprKind k){
        Expr * e=rust_copy(self->arena_,&(Expr)INIT_Expr,sizeof(Expr));
        e->span = sp;
        e->kind = k;
        return e;
    }
Expr * rp_mk_expr_with_attrs(Parser *self,Span sp,ExprKind k,AttrVec attrs){
        Expr * e=rp_mk_expr(self,sp,k);
        e->attrs = attrs;
        return e;
    }
Expr * rp_mk_expr_err(Parser *self,Span sp){ return rp_mk_expr(self,sp,RUST_AST_EXPR_Err); }
Expr * rp_mk_unit_expr(Parser *self,Span sp){ return rp_mk_expr(self,sp,RUST_AST_EXPR_Tup); }
Pat * rp_mk_pat(Parser *self,Span sp,PatKind k){
        Pat * p=rust_copy(self->arena_,&(Pat)INIT_Pat,sizeof(Pat));
        p->span = sp;
        p->kind = k;
        return p;
    }
Ty * rp_mk_ty(Parser *self,Span sp,TyKind k){
        Ty * t=rust_copy(self->arena_,&(Ty)INIT_Ty,sizeof(Ty));
        t->span = sp;
        t->kind = k;
        return t;
    }
Stmt * rp_mk_stmt(Parser *self,Span sp,StmtKind k){
        Stmt * s=rust_copy(self->arena_,&(Stmt)INIT_Stmt,sizeof(Stmt));
        s->span = sp;
        s->kind = k;
        return s;
    }
Block * rp_mk_block(Parser *self,StmtPtrVec stmts,BlockCheckMode rules,Span sp){
        Block * b=rust_copy(self->arena_,&(Block){0},sizeof(Block));
        b->stmts = stmts;
        b->rules = rules;
        b->span = sp;
        return b;
    }
Block * rp_mk_block_err(Parser *self,Span sp){
        Stmt * s=rp_mk_stmt(self,sp,RUST_AST_STMT_Expr);
        s->expr = rp_mk_expr_err(self,sp);
        StmtPtrVec v=(StmtPtrVec){rust_copy(self->arena_,(Stmt *[]){s},sizeof(Stmt *)*1),1,1};
        return rp_mk_block(self,v,BlockCheckMode_Default,sp);
    }
Path * rp_mk_path(Parser *self,Span sp){
        Path * p=rust_copy(self->arena_,&(Path){0},sizeof(Path));
        p->span = sp;
        return p;
    }
bool rp_is_builtin(Parser *self){ return rp_tok_is_keyword(self,self->st_.token,RUST_KW_Builtin) && (rp_look_ahead_tok(self,1).kind == RUST_TOK_Pound); }
Guard * rp_eat_metavar_guard(Parser *self){(void)self; return NULL; }
StrView rp_token_type_to_string(TokenType type){
    return sv_from_cstr(rust_parse_expected_spelling(((uint8_t)type)));
}
Token rp_next_token_from_vec(Parser *self,uint32_t idx){
    if (idx < self->tok_hi_) return self->toks_[idx];
    Token eof=(Token)INIT_Token;
    eof.kind = RUST_TOK_Eof;
    if (self->tok_hi_ < self->file_->tokens.len) {
        Token t=self->toks_[self->tok_hi_];
        eof.span = t.kind == RUST_TOK_Eof ? t.span : (Span){t.span.lo,t.span.lo};
    } else {
        uint32_t end=((uint32_t)self->src_.len);
        eof.span = (Span){end,end};
    }
    return eof;
}
void rp_bump(Parser *self){
    Token next=rp_next_token_from_vec(self,self->st_.cursor.pos);
    // rustc's Eof comes with DUMMY_SP, which bump() replaces by the span of
    // the token before it ("better diagnostics"): errors at end of input
    // point at the last token.
    if (next.kind == RUST_TOK_Eof && self->st_.cursor.pos > self->tok_lo_) next.span = self->st_.token.span;
    if (!rust_parse_cursor_advance(&self->st_.cursor,self->tok_hi_,&self->work_,self->work_budget_))
        {rp_raise(self,(PErr){.msg=SV_LIT("parser work budget exceeded"),.span=self->st_.token.span});return ;}
    self->st_.prev_token = self->st_.token;
    self->st_.token = next;
    self->st_.token_spacing = next.spacing;
    token_type_set_clear(&self->st_.expected_token_types);
}
void rp_bump_with(Parser *self,Token next,Spacing spacing){
    self->st_.prev_token = self->st_.token;
    self->st_.token = next;
    self->st_.token_spacing = spacing;
    token_type_set_clear(&self->st_.expected_token_types);
}
Token rp_look_ahead_tok(Parser *self,size_t dist){
    if (dist == 0) return self->st_.token;
    size_t idx=0;
    if (rust_parse_cursor_lookahead(&self->st_.cursor,self->tok_hi_,dist,&idx)) return self->toks_[idx];
    Token eof=(Token)INIT_Token;
    eof = rp_next_token_from_vec(self,self->tok_hi_);
    return eof;
}
bool rp_is_keyword_ahead(Parser *self,size_t dist,KwList kws){
    Token t=rp_look_ahead_tok(self,dist);
    for(size_t item1=0;item1<kws.len;++item1){Kw k=kws.items[item1];if (rp_tok_is_keyword(self,t,k)) return true;}
    return false;
}
bool rp_steal_late_error(Parser *self,Span sp){
    for (size_t i=0; i < self->late_.len; ++i) {
        if (span_eq(self->late_.items[i].span,sp)) {
            rp_emit_err(self,self->late_.items[i]);
            --self->late_.len;memmove(self->late_.items+i,self->late_.items+i+1,(self->late_.len-i)*sizeof(PErr));
            return true;
        }
    }
    return false;
}
void rp_finish(Parser *self){
    for(size_t item1=0;item1<self->late_.len;++item1){PErr e=self->late_.items[item1];rp_emit_err(self,e);}
    self->late_.len=0;
}
void rp_unexpected_any(Parser *self){
    rp_expect_one_of(self,(ExpTokList){0},(ExpTokList){0});if(self->failed)return ;
    {rp_abort(self);return ;}
}
bool rp_expect(Parser *self,ExpTok exp){
    if (token_type_set_is_empty(&self->st_.expected_token_types)) {
        if (self->st_.token.kind == exp.tok) {
            rp_bump(self);if(self->failed)return false;
            return false;
        }
        {rp_raise(self,rp_unexpected_err(self,exp.tok));return false;}
    }
    return rp_expect_one_of(self,(ExpTokList){(ExpTok[]){exp},1},(ExpTokList){0});
}
bool rp_expect_one_of(Parser *self,ExpTokList edible,ExpTokList inedible){
    for(size_t item1=0;item1<edible.len;++item1){ExpTok e=edible.items[item1];if (e.tok == self->st_.token.kind) {
            rp_bump(self);if(self->failed)return false;
            return false;
        }}
    for(size_t item2=0;item2<inedible.len;++item2){ExpTok e=inedible.items[item2];if (e.tok == self->st_.token.kind) return false;}
    if (self->st_.token.kind != RUST_TOK_Eof && self->st_.last_unexpected_token_span.has && span_eq(self->st_.last_unexpected_token_span.span,self->st_.token.span))
        {rp_abort(self);return false;}
    rp_expected_one_of_not_found(self,edible,inedible);if(self->failed)return false;
    return true;
}
Ident rp_parse_ident(Parser *self){ return rp_parse_ident_common(self,rp_may_recover(self)); }
Ident rp_parse_ident_common(Parser *self,bool recover){
    IdentboolPair r=rp_ident_or_err(self,recover);if(self->failed)return (Ident){0};
    if (!r.second && rp_ident_is_reserved(self,r.first)) {
        PErr err=rp_expected_ident_found_err(self);if(self->failed)return (Ident){0};
        if (recover)
            rp_emit_err(self,err);
        else
            {rp_raise(self,err);return (Ident){0};}
    }
    rp_bump(self);if(self->failed)return (Ident){0};
    return r.first;
}
IdentboolPair rp_ident_or_err(Parser *self,bool recover){
    if (self->st_.token.kind == RUST_TOK_Ident) return (IdentboolPair){rp_tok_ident(self,self->st_.token),self->st_.token.raw};
    return rp_expected_ident_found(self,recover);
}
bool rp_check(Parser *self,ExpTok exp){
    bool present=self->st_.token.kind == exp.tok;
    if (!present) token_type_set_insert(&self->st_.expected_token_types,exp.tt);
    return present;
}
bool rp_check_noexpect_past_close_delim(Parser *self,Tok t){(void)self;
    // The token after the enclosing delimited group's close delimiter.
    // Only reachable for interpolated (macro) tokens in rustc; approximate.
    (void)t;
    return false;
}
bool rp_check_keyword(Parser *self,ExpKw exp){
    bool is_kw=rp_tok_is_keyword(self,self->st_.token,exp.kw);
    if (!is_kw) token_type_set_insert(&self->st_.expected_token_types,exp.tt);
    return is_kw;
}
bool rp_eq_ignore_ascii_case(StrView a,StrView b){
    if (a.len != b.len) return false;
    for (size_t i=0; i < a.len; ++i) {
        char x = a.ptr[i], y = b.ptr[i];
        if (x >= 'A' && x <= 'Z') x = ((char)x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = ((char)y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}
bool rp_check_keyword_case(Parser *self,ExpKw exp,Case c){
    if (rp_check_keyword(self,exp)) return true;
    return c == Case_Insensitive && self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && rp_eq_ignore_ascii_case(self->st_.token.sym,sv_from_cstr(rust_lex_kw_str(exp.kw)));
}
bool rp_eat_keyword(Parser *self,ExpKw exp){
    bool is_kw=rp_check_keyword(self,exp);
    if (is_kw) {rp_bump(self);if(self->failed)return false;}
    return is_kw;
}
bool rp_eat_keyword_case(Parser *self,ExpKw exp,Case c){
    {bool condition_1=(rp_eat_keyword(self,exp));if(self->failed)return false;if (condition_1) return true;}
    if (c == Case_Insensitive && self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && rp_eq_ignore_ascii_case(self->st_.token.sym,sv_from_cstr(rust_lex_kw_str(exp.kw)))) {
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("keyword `"),sv_from_cstr(rust_lex_kw_str(exp.kw))),SV_LIT("` is written in the wrong case")),self->st_.token.span);
        rp_bump(self);if(self->failed)return false;
        return true;
    }
    return false;
}
bool rp_eat_keyword_noexpect(Parser *self,Kw k){
    bool is_kw=rp_tok_is_keyword(self,self->st_.token,k);
    if (is_kw) {rp_bump(self);if(self->failed)return false;}
    return is_kw;
}
void rp_expect_keyword(Parser *self,ExpKw exp){
    {bool condition_1=(!rp_eat_keyword(self,exp));if(self->failed)return ;if (condition_1) {rp_unexpected(self);return ;}}
}
bool rp_is_kw_followed_by_ident(Parser *self,Kw k){
    return rp_tok_is_keyword(self,self->st_.token,k) && rp_tok_is_non_reserved_ident(self,rp_look_ahead_tok(self,1));
}
bool rp_check_const_arg(Parser *self){
    bool is_mcg_arg=rp_check_or_expected(self,rp_tok_can_begin_const_arg(self,self->st_.token),RUST_EXPECT_Const);
    bool is_mgca_arg=rp_is_keyword_ahead(self,0,(KwList){(Kw[]){RUST_KW_Const},1}) && rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBrace;
    return is_mcg_arg || is_mgca_arg;
}
bool rp_check_const_closure(Parser *self){
    if (!rp_is_keyword_ahead(self,0,(KwList){(Kw[]){RUST_KW_Const},1})) return false;
    Token t=rp_look_ahead_tok(self,1);
    if (t.kind == RUST_TOK_Ident && !t.raw && (t.kw == RUST_KW_Move || t.kw == RUST_KW_Use || t.kw == RUST_KW_Static)) return true;
    return t.kind == RUST_TOK_OrOr || t.kind == RUST_TOK_Or;
}
bool rp_check_inline_const(Parser *self,size_t dist){
    return rp_is_keyword_ahead(self,dist,(KwList){(Kw[]){RUST_KW_Const},1}) && rp_look_ahead_tok(self,dist + 1).kind == RUST_TOK_OpenBrace;
}
bool rp_break_and_eat(Parser *self,ExpTok exp){
    if (self->st_.token.kind == exp.tok) {
        rp_bump(self);if(self->failed)return false;
        return true;
    }
    RustLexTokenKind first, second;
    if (rust_parse_split_token(((RustLexTokenKind)self->st_.token.kind),&first,&second) &&
        first == ((RustLexTokenKind)exp.tok)) {
        Span first_span=rp_start_point(self,self->st_.token.span);
        Span second_span=span_with_lo(self->st_.token.span,first_span.hi);
        Token t1=self->st_.token;
        t1.kind = ((Tok)first);
        t1.span = first_span;
        self->st_.token = t1;
        ++self->st_.cursor.splits;
        Token t2=t1;
        t2.kind = ((Tok)second);
        t2.span = second_span;
        rp_bump_with(self,t2,self->st_.token_spacing);
        return true;
    }
    token_type_set_insert(&self->st_.expected_token_types,exp.tt);
    return false;
}
bool rp_eat_lt(Parser *self){
    bool ate=rp_break_and_eat(self,EXP(Lt));if(self->failed)return false;
    if (ate) ++self->st_.unmatched_angle_bracket_count;
    return ate;
}
void rp_expect_gt(Parser *self){
    {bool condition_1=(rp_break_and_eat(self,EXP(Gt)));if(self->failed)return ;if (condition_1) {
        if (self->st_.unmatched_angle_bracket_count > 0) --self->st_.unmatched_angle_bracket_count;
        return;
    }}
    rp_unexpected(self);return ;
}
bool rp_expect_any_with_type(Parser *self,ExpTokList closes_expected,TokList closes_not_expected){
    for(size_t item1=0;item1<closes_expected.len;++item1){ExpTok c=closes_expected.items[item1];if (rp_check(self,c)) return true;}
    for(size_t item2=0;item2<closes_not_expected.len;++item2){Tok k=closes_not_expected.items[item2];if (rp_check_noexpect(self,k)) return true;}
    return false;
}
void rp_recover_missing_braces_around_closure_body(Parser *self,ClosureSpans closure_spans,PErr expect_err){
    for(;;){bool condition_1=(rp_eat(self,EXP(Semi)));if(self->failed)return ;if(!condition_1)break;{
        {{
            (void)rp_parse_stmt_without_recovery(self,false,ForceCollect_No,false);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        }done_1:;}
    }}
    // The error becomes "closure bodies that contain statements must be
    // surrounded by braces", spanning the closing pipe and the next token.
    Span preceding_pipe_span=closure_spans.closing_pipe;
    rp_emit_err(self,(PErr){.msg=SV_LIT("closure bodies that contain statements must be surrounded by braces"),.span=preceding_pipe_span.lo < self->st_.token.span.lo ? preceding_pipe_span : self->st_.token.span});
    (void)expect_err;
}
CoroutineKind rp_parse_coroutine_kind(Parser *self,Case c){
    Span span=self->st_.token.span;
    CoroutineKind k=(CoroutineKind){0};
    {bool condition_1=(rp_eat_keyword_case(self,KW(Async),c));if(self->failed)return (CoroutineKind){0};if (condition_1) {
        {bool condition_2=(self->edition_ >= RUST_EDITION_E2024 && rp_eat_keyword_case(self,KW(Gen),c));if(self->failed)return (CoroutineKind){0};if (condition_2) {
            k.kind = CoroutineKind_AsyncGen;
            k.span = span_to(span,self->st_.prev_token.span);
        } else {
            k.kind = CoroutineKind_Async;
            k.span = span;
        }}
    } else {bool condition_3=(self->edition_ >= RUST_EDITION_E2024 && rp_eat_keyword_case(self,KW(Gen),c));if(self->failed)return (CoroutineKind){0};if (condition_3) {
        k.kind = CoroutineKind_Gen;
        k.span = span;
    }}}
    return k;
}
Safety rp_parse_safety(Parser *self,Case c){
    Safety s=(Safety){0};
    {bool condition_1=(rp_eat_keyword_case(self,KW(Unsafe),c));if(self->failed)return (Safety){0};if (condition_1) {
        s.kind = Safety_Unsafe;
        s.span = self->st_.prev_token.span;
    } else {bool condition_2=(rp_eat_keyword_case(self,KW(Safe),c));if(self->failed)return (Safety){0};if (condition_2) {
        s.kind = Safety_Safe;
        s.span = self->st_.prev_token.span;
    }}}
    return s;
}
Constness rp_parse_constness_(Parser *self,Case c,bool is_closure){
    Constness k=(Constness){0};
    {bool condition_1=(rp_check_const_closure(self) == is_closure && rp_look_ahead_tok(self,1).kind != RUST_TOK_OpenBrace && rp_eat_keyword_case(self,KW(Const),c));if(self->failed)return (Constness){0};if (condition_1) {
        k.yes = true;
        k.span = self->st_.prev_token.span;
    }}
    return k;
}
Expr * rp_parse_const_block(Parser *self,Span span,bool pat){
    rp_expect_keyword(self,KW(Const));if(self->failed)return NULL;
    AttrVecBlockPtrPair r=rp_parse_inner_attrs_and_block(self,(OptSpan){0});if(self->failed)return NULL;
    Expr * value=rp_mk_expr(self,r.second->span,RUST_AST_EXPR_Block);
    value->block = r.second;
    Span blk_span=value->span;
    Expr * e=NULL;
    if (pat) {
        rp_emit(self,SV_LIT("const blocks cannot be used as patterns"),blk_span);
        e = rp_mk_expr(self,span_to(span,blk_span),RUST_AST_EXPR_Err);
    } else {
        e = rp_mk_expr(self,span_to(span,blk_span),RUST_AST_EXPR_ConstBlock);
        e->anon_const.value = value;
    }
    e->attrs = r.first;
    return e;
}
ByRef rp_parse_byref(Parser *self){
    ByRef b=(ByRef){0};
    {bool condition_1=(rp_eat_keyword(self,KW(Ref)));if(self->failed)return (ByRef){0};if (condition_1) {
        PinnednessMutabilityPair pm=rp_parse_pin_and_mut(self);if(self->failed)return (ByRef){0};
        b.yes = true;
        b.pinned = pm.first;
        b.mutbl = pm.second;
    }}
    return b;
}
MaybeMutability rp_parse_mut_or_const(Parser *self){
    {bool condition_1=(rp_eat_keyword(self,KW(Mut)));if(self->failed)return (MaybeMutability){0};if (condition_1) return (MaybeMutability){true,Mutability_Mut};}
    {bool condition_2=(rp_eat_keyword(self,KW(Const)));if(self->failed)return (MaybeMutability){0};if (condition_2) return (MaybeMutability){true,Mutability_Not};}
    return (MaybeMutability){0};
}
Ident rp_parse_field_name(Parser *self){
    if (self->st_.token.kind == RUST_TOK_Literal && self->st_.token.lit == RUST_LIT_Integer) {
        if (!(!self->st_.token.suffix.len)) rp_emit(self,SV_LIT("suffixes on a tuple index are invalid"),self->st_.token.span);
        rp_bump(self);if(self->failed)return (Ident){0};
        Ident id=(Ident){0};
        id.name=self->st_.prev_token.sym;
        id.span = self->st_.prev_token.span;
        return id;
    }
    return rp_parse_ident_common(self,true);
}
DelimArgs rp_parse_delim_args(Parser *self){
    MaybeDelimArgs a=rp_parse_delim_args_inner(self);if(self->failed)return (DelimArgs){0};
    if (!a.has) {rp_unexpected_any(self);return (DelimArgs){0};}
    return a.value;
}
AttrArgs rp_parse_attr_args(Parser *self){
    AttrArgs a=(AttrArgs){0};
    {MaybeDelimArgs d=rp_parse_delim_args_inner(self);if(self->failed)return (AttrArgs){0};if (d.has) {
        a.kind = AttrArgs_Delimited;
        a.delim = d.value;
    } else {bool condition_1=(rp_eat(self,EXP(Eq)));if(self->failed)return (AttrArgs){0};if (condition_1) {
        a.kind = AttrArgs_Eq;
        a.eq_span = self->st_.prev_token.span;
        a.expr = rp_parse_expr_force_collect(self);if(self->failed)return (AttrArgs){0};
    }}}
    return a;
}
MaybeDelimArgs rp_parse_delim_args_inner(Parser *self){
    bool delimited=rp_check(self,EXP(OpenParen)) || rp_check(self,EXP(OpenBracket)) || rp_check(self,EXP(OpenBrace));
    if (!delimited) return (MaybeDelimArgs){0};
    DelimArgs d=(DelimArgs){0};
    d.delim = self->st_.token.kind == RUST_TOK_OpenParen ? DelimKind_Paren : self->st_.token.kind == RUST_TOK_OpenBracket ? DelimKind_Bracket : DelimKind_Brace;
    d.open = self->st_.token.span;
    uint32_t open_idx=rp_cur_index(self);
    uint32_t close_idx=self->partner_[open_idx];
    d.tok_lo = open_idx + 1;
    d.tok_hi = close_idx;
    (void)rp_parse_token_tree(self);if(self->failed)return (MaybeDelimArgs){0};
    d.close = self->st_.prev_token.span;
    return (MaybeDelimArgs){true,d};
}
Span rp_parse_token_tree(Parser *self){
    Span lo=self->st_.token.span;
    if (rp_tok_is_open_delim(self,self->st_.token)) {
        uint32_t open_idx=rp_cur_index(self);
        uint32_t close_idx=self->partner_[open_idx];
        if (close_idx == UINT32_MAX || close_idx >= self->tok_hi_) close_idx = self->tok_hi_;
        // Jump to the close delimiter, then past it.
        self->st_.cursor.pos = close_idx;
        rp_bump(self);if(self->failed)return (Span){0};  // token = close delimiter
        rp_bump(self);if(self->failed)return (Span){0};  // past it
        return span_to(lo,self->st_.prev_token.span);
    }
    rp_bump(self);if(self->failed)return (Span){0};
    return lo;
}
Visibility rp_parse_visibility(Parser *self,FollowedByType fbt){
    Visibility v=(Visibility)INIT_Visibility;
    {bool condition_1=(!rp_eat_keyword(self,KW(Pub)));if(self->failed)return (Visibility){0};if (condition_1) {
        v.kind = Visibility_Inherited;
        v.span = span_shrink_to_lo(self->st_.token.span);
        return v;
    }}
    Span lo=self->st_.prev_token.span;
    if (rp_check(self,EXP(OpenParen))) {
        if (rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_In},1})) {
            rp_bump(self);if(self->failed)return (Visibility){0};  // (
            rp_bump(self);if(self->failed)return (Visibility){0};  // in
            Path * path=rp_parse_path(self,PathStyle_Mod);if(self->failed)return (Visibility){0};
            rp_expect(self,EXP(CloseParen));if(self->failed)return (Visibility){0};
            v.kind = Visibility_Restricted;
            v.path = path;
            v.shorthand = false;
            v.span = span_to(lo,self->st_.prev_token.span);
            return v;
        } else if (rp_look_ahead_tok(self,2).kind == RUST_TOK_CloseParen && rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Crate,RUST_KW_Super,RUST_KW_SelfLower},3})) {
            rp_bump(self);if(self->failed)return (Visibility){0};  // (
            Path * path=rp_parse_path(self,PathStyle_Mod);if(self->failed)return (Visibility){0};
            rp_expect(self,EXP(CloseParen));if(self->failed)return (Visibility){0};
            v.kind = Visibility_Restricted;
            v.path = path;
            v.shorthand = true;
            v.span = span_to(lo,self->st_.prev_token.span);
            return v;
        } else if (fbt == FollowedByType_No) {
            rp_recover_incorrect_vis_restriction(self);if(self->failed)return (Visibility){0};
        }
    }
    v.kind = Visibility_Public;
    v.span = lo;
    return v;
}
void rp_recover_incorrect_vis_restriction(Parser *self){
    rp_bump(self);if(self->failed)return ;  // (
    Path * path=rp_parse_path(self,PathStyle_Mod);if(self->failed)return ;
    rp_expect(self,EXP(CloseParen));if(self->failed)return ;
    rp_emit(self,SV_LIT("incorrect visibility restriction"),path->span);
}
ImplRestriction rp_parse_impl_restriction(Parser *self){
    ImplRestriction r=(ImplRestriction){0};
    {bool condition_1=(rp_eat_keyword(self,KW(Impl)));if(self->failed)return (ImplRestriction){0};if (condition_1) {
        Span lo=self->st_.prev_token.span;
        rp_expect(self,EXP(OpenParen));if(self->failed)return (ImplRestriction){0};
        {bool condition_2=(rp_eat_keyword(self,KW(In)));if(self->failed)return (ImplRestriction){0};if (condition_2) {
            Path * path=rp_parse_path(self,PathStyle_Mod);if(self->failed)return (ImplRestriction){0};
            rp_expect(self,EXP(CloseParen));if(self->failed)return (ImplRestriction){0};
            r.restricted = true;
            r.path = path;
            r.span = span_to(lo,self->st_.prev_token.span);
            return r;
        } else if (rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseParen && rp_is_keyword_ahead(self,0,(KwList){(Kw[]){RUST_KW_Crate,RUST_KW_Super,RUST_KW_SelfLower},3})) {
            Path * path=rp_parse_path(self,PathStyle_Mod);if(self->failed)return (ImplRestriction){0};
            rp_expect(self,EXP(CloseParen));if(self->failed)return (ImplRestriction){0};
            r.restricted = true;
            r.shorthand = true;
            r.path = path;
            r.span = span_to(lo,self->st_.prev_token.span);
            return r;
        } else {
            Path * path=rp_parse_path(self,PathStyle_Mod);if(self->failed)return (ImplRestriction){0};
            rp_expect(self,EXP(CloseParen));if(self->failed)return (ImplRestriction){0};
            rp_emit(self,SV_LIT("incorrect `impl` restriction"),path->span);
        }}
    }}
    r.span = span_shrink_to_lo(self->st_.token.span);
    return r;
}
Extern rp_parse_extern(Parser *self,Case c){
    Extern e=(Extern){0};
    {bool condition_1=(rp_eat_keyword_case(self,KW(Extern),c));if(self->failed)return (Extern){0};if (condition_1) {
        Span extern_span=self->st_.prev_token.span;
        MaybeStrLit abi=rp_parse_abi(self);if(self->failed)return (Extern){0};
        if (abi.has) {
            extern_span = span_to(extern_span,abi.value.span);
            e.kind = Extern_Explicit;
            e.abi = abi.value;
        } else {
            e.kind = Extern_Implicit;
        }
        e.span = extern_span;
    }}
    return e;
}
MaybeStrLit rp_parse_abi(Parser *self){
    StrLit s=(StrLit){0};
    Lit non_str=(Lit)INIT_Lit;
    bool had_lit=false;
    {bool condition_1=(rp_parse_str_lit(self,&s,&non_str,&had_lit));if(self->failed)return (MaybeStrLit){0};if (condition_1) return (MaybeStrLit){true,s};}
    if (had_lit && non_str.kind != RUST_LIT_Err) rp_emit(self,SV_LIT("non-string ABI literal"),non_str.span);
    return (MaybeStrLit){0};
}
bool rp_check_path_sep_and_look_ahead(Parser *self,TokenPredicate looker){
    if (rp_check(self,EXP(PathSep))) {
        if (rp_may_recover(self) && rp_look_ahead_tok(self,1).kind == RUST_TOK_Colon) return looker(self,rp_look_ahead_tok(self,2));
        return looker(self,rp_look_ahead_tok(self,1));
    }
    return false;
}
static bool rp_is_import_coupler_part(Parser *self,Token t){(void)self; return t.kind == RUST_TOK_OpenBrace || t.kind == RUST_TOK_Star; }
bool rp_is_import_coupler(Parser *self){
    return rp_check_path_sep_and_look_ahead(self,rp_is_import_coupler_part);
}
bool rp_expr_requires_semi_to_be_stmt(const Expr * e){
    switch (e->kind) {
    case RUST_AST_EXPR_If: case RUST_AST_EXPR_Match: case RUST_AST_EXPR_Block: case RUST_AST_EXPR_While: case RUST_AST_EXPR_Loop:
    case RUST_AST_EXPR_ForLoop: case RUST_AST_EXPR_TryBlock: case RUST_AST_EXPR_ConstBlock:
        return false;
    case RUST_AST_EXPR_MacCall:
        return e->mac == NULL || e->mac->args.delim != DelimKind_Brace;
    default:
        return true;
    }
}
MaybeSpan rp_missing_semi_from_binop(Parser *self,const char * kind_desc,const Expr * expr,OptSpan decl_lo){
    (void)decl_lo;
    if (self->st_.token.kind == RUST_TOK_Semi) return (MaybeSpan){0};
    if (!rp_may_recover(self)) return (MaybeSpan){0};
    if (expr->kind == RUST_AST_EXPR_Binary && expr->lhs && expr->rhs &&
        rp_is_multiline(self,span_until(span_shrink_to_hi(expr->lhs->span),span_shrink_to_lo(expr->rhs->span))) &&
        (expr->binop == RUST_BIN_Mul || expr->binop == RUST_BIN_BitAnd) && rp_expr_requires_semi_to_be_stmt(expr->rhs)) {
        Span lhs_end_span=span_shrink_to_hi(expr->lhs->span);
        rp_emit(self,rust_concat(self->arena_,SV_LIT("expected `;`, found "),rp_token_descr(self,self->st_.token)),lhs_end_span);
        (void)kind_desc;
        return (MaybeSpan){true,expr->lhs->span};
    }
    return (MaybeSpan){0};
}
bool rp_ident_can_begin_expr(Parser *self,Token t){
    return rust_parse_ident_can_begin_expr(((RustLexKeyword)t.kw),t.raw,((RustLexEdition)self->edition_));
}
bool rp_ident_can_begin_type(Parser *self,Token t){
    return rust_parse_ident_can_begin_type(((RustLexKeyword)t.kw),t.raw,((RustLexEdition)self->edition_));
}
bool rp_tok_can_begin_expr(Parser *self,Token t){
    return rust_parse_tok_can_begin_expr(((RustLexTokenKind)t.kind),((RustLexKeyword)t.kw),t.raw,((RustLexEdition)self->edition_));
}
bool rp_tok_can_begin_pattern(Parser *self,Token t,bool pat_with_or){(void)self;
    return rust_parse_tok_can_begin_pattern(((RustLexTokenKind)t.kind),pat_with_or);
}
bool rp_tok_can_begin_type(Parser *self,Token t){
    return rust_parse_tok_can_begin_type(((RustLexTokenKind)t.kind),((RustLexKeyword)t.kw),t.raw,((RustLexEdition)self->edition_));
}
bool rp_tok_can_begin_const_arg(Parser *self,Token t){(void)self;
    return rust_parse_tok_can_begin_const_arg(((RustLexTokenKind)t.kind),((RustLexKeyword)t.kw),t.raw);
}
bool rp_tok_can_begin_item(Parser *self,Token t){(void)self;
    return rust_parse_tok_can_begin_item(((RustLexTokenKind)t.kind),((RustLexKeyword)t.kw));
}
bool rp_tok_can_begin_literal_maybe_minus(Parser *self,Token t){(void)self;
    return rust_parse_tok_can_begin_literal_maybe_minus(((RustLexTokenKind)t.kind),((RustLexKeyword)t.kw),t.raw);
}
bool rp_ident_is_raw_guess(Parser *self,Ident id){
    return rust_parse_ident_is_raw_guess(id.name.ptr,id.name.len,((RustLexEdition)self->edition_));
}
bool rp_is_multiline(Parser *self,Span s){
    return rust_line_at(self->file_->lines,s.lo).line != rust_line_at(self->file_->lines,s.hi).line;
}
StrView rp_token_descr(Parser *self,Token t){
    StrView s=rp_token_str(self,t);
    if (rp_tok_is_special_ident(self,t)) return rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("reserved identifier `"),s),SV_LIT("`"));
    if (rp_tok_is_used_keyword(self,t)) return rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("keyword `"),s),SV_LIT("`"));
    if (rp_tok_is_unused_keyword(self,t)) return rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("reserved keyword `"),s),SV_LIT("`"));
    if (t.kind == RUST_TOK_DocComment) return rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("doc comment `"),s),SV_LIT("`"));
    return rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`"),s),SV_LIT("`"));
}
Span rp_start_point(Parser *self,Span s){
    if (s.lo >= s.hi) return s;
    size_t len=1;
    rust_decode_utf8(self->src_,s.lo,&len);
    uint32_t hi=s.lo + ((uint32_t)len);
    if (hi > s.hi) hi = s.hi;
    return (Span){s.lo,hi};
}
Expr * rp_mk_closure_expr(Parser *self,Span sp,Expr * body){
    Expr * e=rp_mk_expr(self,sp,RUST_AST_EXPR_Closure);
    Closure * c=rust_copy(self->arena_,&(Closure){0},sizeof(Closure));
    c->fn_decl = rust_copy(self->arena_,&(FnDecl){0},sizeof(FnDecl));
    c->fn_decl->output.span = sp;
    c->fn_arg_span = sp;
    c->fn_decl_span = sp;
    c->body = body;
    e->closure = c;
    return e;
}
PErr rp_expected_ident_found_err(Parser *self){
    {{
        rp_expected_ident_found(self,false);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return (PErr){0};PErr e=self->error;(void)e;self->failed=false;{
        return e;
    }done_1:;}
    return (PErr){.msg=SV_LIT("expected identifier"),.span=self->st_.token.span};
}
Maybesize_tStrViewPair rp_is_lit_bad_ident(Parser *self){
    if (self->st_.token.kind == RUST_TOK_Literal && (self->st_.token.lit == RUST_LIT_Integer || self->st_.token.lit == RUST_LIT_Float) &&
        !(!self->st_.token.suffix.len)) {
        // MetaItemLit::from_token(..).is_none(): the suffix is not a valid one.
        StrView suf=self->st_.token.suffix;
        static const char* const ints[] = {"i8", "i16", "i32", "i64", "i128", "isize",
                                           "u8", "u16", "u32", "u64", "u128", "usize"};
        static const char* const floats[] = {"f16", "f32", "f64", "f128"};
        bool valid=false;
        for(size_t item1=0;item1<sizeof(ints)/sizeof(*ints);++item1){const char *s=ints[item1];if (sv_eq(suf,sv_from_cstr(s))) valid = true;}
        for(size_t item2=0;item2<sizeof(floats)/sizeof(*floats);++item2){const char *s=floats[item2];if (sv_eq(suf,sv_from_cstr(s))) valid = true;}
        // Floats with an integer suffix are invalid; ints with a float suffix are fine
        // unless the literal is not decimal.
        if (valid && self->st_.token.lit == RUST_LIT_Float) {
            valid = false;
            for(size_t item3=0;item3<sizeof(floats)/sizeof(*floats);++item3){const char *s=floats[item3];if (sv_eq(suf,sv_from_cstr(s))) valid = true;}
        }
        if (valid && self->st_.token.lit == RUST_LIT_Integer) {
            bool is_float_suffix=sv_eq(suf,SV_LIT("f16")) || sv_eq(suf,SV_LIT("f32")) || sv_eq(suf,SV_LIT("f64")) || sv_eq(suf,SV_LIT("f128"));
            StrView s=self->st_.token.sym;
            bool non_decimal=s.len > 1 && s.ptr[0] == '0' && (s.ptr[1] == 'x' || s.ptr[1] == 'o' || s.ptr[1] == 'b');
            if (is_float_suffix && non_decimal) valid = false;
        }
        if (!valid) return (Maybesize_tStrViewPair){true,{self->st_.token.sym.len,self->st_.token.suffix}};
    }
    return (Maybesize_tStrViewPair){0};
}
static bool rp_expected_ident_found_valid_follow(Parser *self,Tok k){(void)self;
        switch (k) {
        case RUST_TOK_Eq: case RUST_TOK_Colon: case RUST_TOK_Comma: case RUST_TOK_Semi: case RUST_TOK_PathSep: case RUST_TOK_OpenBrace:
        case RUST_TOK_OpenParen: case RUST_TOK_CloseBrace: case RUST_TOK_CloseParen:
            return true;
        default:
            return false;
        }
    }
IdentboolPair rp_expected_ident_found(Parser *self,bool recover){
    
    if (self->st_.prev_token.kind == RUST_TOK_DocComment && rp_expected_ident_found_valid_follow(self,self->st_.token.kind))
        {rp_raise(self,(PErr){.msg=SV_LIT("found a documentation comment that doesn't document anything"),.span=self->st_.prev_token.span});return (IdentboolPair){0};}

    bool have_recovered=false;
    IdentboolPair recovered_ident=(IdentboolPair){0};
    Token bad_token=self->st_.token;
    if (self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && rp_ident_is_raw_guess(self,rp_tok_ident(self,self->st_.token)) &&
        rp_expected_ident_found_valid_follow(self,rp_look_ahead_tok(self,1).kind)) {
        have_recovered = true;
        recovered_ident=(IdentboolPair){rp_tok_ident(self,self->st_.token),true};
    }
    if (self->st_.token.kind == RUST_TOK_Comma && rp_look_ahead_tok(self,1).kind == RUST_TOK_Ident) {
        if (recover) {
            rp_bump(self);if(self->failed)return (IdentboolPair){0};
            {{
                recovered_ident = rp_ident_or_err(self,false);if(self->failed)goto recover_1;
                have_recovered = true;
            }goto done_1;recover_1:;if(self->fatal)return (IdentboolPair){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
                have_recovered = false;
            }done_1:;}
        }
    }
    {Maybesize_tStrViewPair bad=rp_is_lit_bad_ident(self);if (bad.has) {
        Ident id=(Ident){0};
        id.name=bad.value.second;
        id.span = (Span){self->st_.token.span.lo + ((uint32_t)bad.value.first),self->st_.token.span.hi};
        recovered_ident=(IdentboolPair){id,false};
        have_recovered = true;
    }}
    PErr err=(PErr){.msg=rust_concat(self->arena_,SV_LIT("expected identifier, found "),rp_token_descr(self,bad_token)),.span=bad_token.span};
    if (self->st_.token.kind == RUST_TOK_Lt) {
        Token maybe_keyword=self->st_.prev_token;
        if (rp_tok_is_keyword(self,maybe_keyword,RUST_KW_Fn) || rp_tok_is_keyword(self,maybe_keyword,RUST_KW_Type) ||
            rp_tok_is_keyword(self,maybe_keyword,RUST_KW_Struct) || rp_tok_is_keyword(self,maybe_keyword,RUST_KW_Enum) ||
            rp_tok_is_keyword(self,maybe_keyword,RUST_KW_Union) || rp_tok_is_keyword(self,maybe_keyword,RUST_KW_Trait)) {
            {{
                (void)rp_parse_generics(self);if(self->failed)goto recover_2;
            }goto done_2;recover_2:;if(self->fatal)return (IdentboolPair){0};PErr caught_2=self->error;(void)caught_2;self->failed=false;{
            }done_2:;}
        }
    }
    if (have_recovered && recover) {
        rp_emit_err(self,err);
        return recovered_ident;
    }
    {rp_raise(self,err);return (IdentboolPair){0};}
}
static bool rp_expected_one_of_not_found_contains(Parser *self,StrViewTokenTypePairVec *capture_uniq,TokenType t){(void)self;
        for(size_t item5=0;item5<capture_uniq->len;++item5){StrViewTokenTypePair *k=&capture_uniq->items[item5];if (k->second == t) return true;}
        return false;
    }
void rp_expected_one_of_not_found(Parser *self,ExpTokList edible,ExpTokList inedible){
    for(size_t item1=0;item1<edible.len;++item1){ExpTok e=edible.items[item1];token_type_set_insert(&self->st_.expected_token_types,e.tt);}
    for(size_t item2=0;item2<inedible.len;++item2){ExpTok e=inedible.items[item2];token_type_set_insert(&self->st_.expected_token_types,e.tt);}
    TokenTypeVec expected=token_type_set_items(&self->st_.expected_token_types,self->arena_);
    StrViewTokenTypePairVec keyed=(StrViewTokenTypePairVec){0};
    
    for(size_t item3=0;item3<expected.len;++item3){TokenType t=expected.items[item3];arena_push(self->arena_,&keyed,((StrViewTokenTypePair){rp_token_type_to_string(t),t}));}
    for(size_t i=1;i<keyed.len;i++){StrViewTokenTypePair key=keyed.items[i];size_t j=i;
while(j && sv_cmp(keyed.items[j-1].first,key.first)>0){keyed.items[j]=keyed.items[j-1];--j;}keyed.items[j]=key;}
    // dedup on equal neighbours
    StrViewTokenTypePairVec uniq=(StrViewTokenTypePairVec){0};
    for(size_t item4=0;item4<keyed.len;++item4){StrViewTokenTypePair *k=&keyed.items[item4];if ((!uniq.len) || uniq.items[uniq.len-1].second != k->second) arena_push(self->arena_,&uniq,((*k)));}
    

    if (rp_expected_one_of_not_found_contains(self,&uniq,RUST_EXPECT_Semi)) {
        if (self->st_.prev_token.kind == RUST_TOK_Question) {rp_maybe_recover_from_ternary_operator(self,(OptSpan){0});if(self->failed)return ;}
        bool dummy=span_eq(self->st_.token.span,(Span){0,0}) || span_eq(self->st_.prev_token.span,(Span){0,0});
        if (dummy) {
        } else if (!rp_is_multiline(self,span_until(self->st_.prev_token.span,self->st_.token.span))) {
        } else if ((self->st_.token.kind == RUST_TOK_Comma || self->st_.token.kind == RUST_TOK_Colon) && self->st_.prev_token.kind == RUST_TOK_CloseParen) {
        } else if ((rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseBrace ||
                    (rp_tok_can_begin_expr(self,rp_look_ahead_tok(self,1)) && rp_look_ahead_tok(self,1).kind != RUST_TOK_Colon)) &&
                   (self->st_.token.kind == RUST_TOK_Comma || self->st_.token.kind == RUST_TOK_Colon)) {
            rp_emit(self,rust_concat(self->arena_,SV_LIT("expected `;`, found "),rp_token_descr(self,self->st_.token)),self->st_.token.span);
            rp_bump(self);if(self->failed)return ;
            return;
        } else {
            Token t=self->st_.token;
            bool cond=t.kind == RUST_TOK_CloseBrace ||
                        ((rp_tok_can_begin_expr(self,t) || rp_tok_can_begin_item(self,t)) && t.kind != RUST_TOK_Semi && t.kind != RUST_TOK_Pound) ||
                        (rp_is_multiline(self,span_until(span_shrink_to_hi(self->st_.prev_token.span),span_shrink_to_lo(self->st_.token.span))) && t.kind == RUST_TOK_Pound);
            if (cond && !rp_expected_one_of_not_found_contains(self,&uniq,RUST_EXPECT_Comma)) {
                rp_emit(self,rust_concat(self->arena_,SV_LIT("expected `;`, found "),rp_token_descr(self,self->st_.token)),span_shrink_to_hi(self->st_.prev_token.span));
                return;
            }
        }
    }
    if (self->st_.token.kind == RUST_TOK_EqEq && self->st_.prev_token.kind == RUST_TOK_Ident && rp_expected_one_of_not_found_contains(self,&uniq,RUST_EXPECT_Eq))
        {rp_raise(self,(PErr){.msg=SV_LIT("unexpected `==`"),.span=self->st_.token.span});return ;}
    if ((rp_tok_is_keyword(self,self->st_.token,RUST_KW_Move) || rp_tok_is_keyword(self,self->st_.token,RUST_KW_Use)) && rp_tok_is_keyword(self,self->st_.prev_token,RUST_KW_Async)) {
        Span span=span_to(self->st_.prev_token.span,self->st_.token.span);
        if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Move)) {rp_raise(self,(PErr){.msg=SV_LIT("`async move` blocks are only allowed in Rust 2018 or later"),.span=span});return ;}
        {rp_raise(self,(PErr){.msg=SV_LIT("`async use` blocks are only allowed in Rust 2018 or later"),.span=span});return ;}
    }
    StrView expect=SV_LIT("");
    for (size_t i=0; i < uniq.len; ++i) {
        if (i > 0) {
            if (uniq.len > 2 && i == uniq.len - 1)
                expect=rust_concat(self->arena_,expect,SV_LIT(", or "));
            else if (uniq.len == 2 && i == 1)
                expect=rust_concat(self->arena_,expect,SV_LIT(" or "));
            else
                expect=rust_concat(self->arena_,expect,SV_LIT(", "));
        }
        expect=rust_concat(self->arena_,expect,uniq.items[i].first);
    }
    StrView actual=rp_token_descr(self,self->st_.token);
    StrView msg=SV_LIT("");
    if (uniq.len > 1)
        msg=rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected one of "),expect),SV_LIT(", found ")),actual);
    else if ((!uniq.len))
        msg=rust_concat(self->arena_,SV_LIT("unexpected token: "),actual);
    else
        msg=rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected "),expect),SV_LIT(", found ")),actual);
    self->st_.last_unexpected_token_span = (OptSpan){true,self->st_.token.span};
    PErr err=(PErr){.msg=msg,.span=self->st_.token.span};
    {bool condition_1=(rp_check_too_many_raw_str_terminators(self,&err));if(self->failed)return ;if (condition_1) {
        {bool condition_2=(rp_expected_one_of_not_found_contains(self,&uniq,RUST_EXPECT_Semi) && rp_eat(self,EXP(Semi)));if(self->failed)return ;if (condition_2) {
            rp_emit_err(self,err);
            return;
        }}
        {rp_raise(self,err);return ;}
    }}
    {rp_raise(self,err);return ;}
}
bool rp_check_too_many_raw_str_terminators(Parser *self,PErr * err){
    if (self->st_.prev_token.kind == RUST_TOK_Literal && (self->st_.prev_token.lit == RUST_LIT_StrRaw || self->st_.prev_token.lit == RUST_LIT_ByteStrRaw) &&
        self->st_.token.kind == RUST_TOK_Pound && !rp_is_multiline(self,span_until(span_shrink_to_hi(self->st_.prev_token.span),span_shrink_to_lo(self->st_.token.span)))) {
        err->msg=SV_LIT("too many `#` when terminating raw string");
        Span span=self->st_.token.span;
        while (self->st_.token.kind == RUST_TOK_Pound && !rp_is_multiline(self,span_until(span_shrink_to_hi(span),span_shrink_to_lo(self->st_.token.span)))) {
            span = span_with_hi(span,self->st_.token.span.hi);
            rp_bump(self);if(self->failed)return false;
        }
        err->span = span;
        return true;
    }
    return false;
}
PErr rp_unexpected_err(Parser *self,Tok t){
    StrView token_s=sv_from_cstr(rust_lex_token_spelling(t));
    StrView this_token_str=rp_token_descr(self,self->st_.token);
    Span sp=(Span){0};
    if (self->st_.token.kind == RUST_TOK_Eof && self->subparser_name_) {
        sp = span_shrink_to_hi(self->st_.prev_token.span);
    } else {
        sp = self->st_.token.span;
    }
    StrView found=((self->st_.token.kind == RUST_TOK_Eof && self->subparser_name_)?rust_concat(self->arena_,SV_LIT("end of "),sv_from_cstr(self->subparser_name_)):this_token_str);
    return (PErr){.msg=rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected `"),token_s),SV_LIT("`, found ")),found),.span=sp};
}
Crate * rp_parse_crate_root(Parser *self){ return rp_parse_crate_mod(self); }

// A missing delimiter is represented by a zero-initialized ExpTok.
// Each reader writes a value of the caller's element type into arena storage.
void *rp_sequence(Parser *self,void *data,void (*read)(Parser *,void *,void *),size_t size,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing_out,bool *recovered_out,size_t *length){
 bool first=true,recovered=false;
 Trailing trailing=Trailing_No;
 size_t len=0,cap=0;
 unsigned char *items=NULL;
 if(open.tok)rp_expect(self,open);
 if(close.tok)stops=(ExpTokList){&close,1};
 while(!self->failed && !rp_expect_any_with_type(self,stops,other)){
 if(rp_tok_is_close_delim_or_eof(self,self->st_.token))break;
 if(sep.has_sep && !first){
 bool rec=rp_expect(self,sep.sep);
 if(self->fatal)break;
 bool had_closure=self->st_.has_current_closure;
 self->st_.has_current_closure=false;
 if(self->failed){
 PErr err=self->error;self->failed=false;
 if(had_closure && self->st_.token.kind==RUST_TOK_Semi){
 rp_recover_missing_braces_around_closure_body(self,self->st_.current_closure,err);
 continue;
 }
 Tok s=sep.sep.tok,k=self->st_.token.kind;
 if((s==RUST_TOK_Comma&&(k==RUST_TOK_Dot||k==RUST_TOK_Lt||k==RUST_TOK_Semi))||
 (s==RUST_TOK_Semi&&(k==RUST_TOK_Colon||k==RUST_TOK_Comma))||
 (s==RUST_TOK_Colon&&k==RUST_TOK_Semi)||
 (s==RUST_TOK_FatArrow&&(k==RUST_TOK_Eq||k==RUST_TOK_RArrow||k==RUST_TOK_Ge||k==RUST_TOK_Gt)))rp_bump(self);
 if(self->failed)break;
 if(self->st_.prev_token.kind==RUST_TOK_Ident&&self->st_.token.kind==RUST_TOK_DotDot){rp_emit_err(self,err);break;}
 self->st_.last_unexpected_token_span=(OptSpan){0};
 if(len==cap)items=arena_array_grow(self->arena_,items,len,&cap,size);
 read(self,data,items+len*size);
 if(!self->failed){rp_emit_err(self,err);++len;continue;}
 if(self->fatal)break;
 self->failed=false;
 if(self->st_.token.kind==RUST_TOK_Colon||(stops.len==1&&stops.items[0].tt==RUST_EXPECT_CloseParen))rp_raise(self,err);
 else rp_emit_err(self,err);
 break;
 }
 if(rec){recovered=true;break;}
 }
 first=false;
 if(sep.trailing_sep_allowed && rp_expect_any_with_type(self,stops,other)){trailing=Trailing_Yes;break;}
 if(len==cap)items=arena_array_grow(self->arena_,items,len,&cap,size);
 read(self,data,items+len*size);
 if(!self->failed)++len;
 }
 if(!self->failed){
 if(trailing_out)*trailing_out=trailing;
 if(recovered_out)*recovered_out=recovered;
 if(close.tok&&!recovered)rp_eat(self,close);
 }
 *length=len;return items;
}

static Parser parser_new(ParseResult *file,uint32_t lo,uint32_t hi,const char *name){
 Parser p=INIT_Parser;
 p.file_=file;p.src_=file->source;p.toks_=file->tokens.items;p.partner_=file->partner.items;
 p.tok_lo_=lo;p.tok_hi_=hi;p.edition_=file->edition;p.subparser_name_=name;p.arena_=&file->arena;
 p.max_depth_=file->options.max_depth?file->options.max_depth:256;
 uint64_t n=hi>=lo?hi-lo:0;
 p.work_budget_=file->options.work_budget?file->options.work_budget:64*n+1000000;
 p.st_.cursor.pos=lo;
 rp_bump(&p);
 p.st_.cursor.bumps=0;
 p.st_.prev_token=(Token)INIT_Token;
 return p;
}

static void add_diag(ParseResult *r,DiagnosticVec *out,StrView msg,Span sp,bool after){
 LineCol lc=rust_line_at(r->lines,sp.lo);
 arena_push(&r->arena,out,((Diagnostic){msg,sp,lc.line,lc.col,after}));
}
static void collect_diags(Parser *p,DiagnosticVec *out,bool after){
 for(size_t i=0;i<p->diags.len;i++){
 PErr e=p->diags.items[i];add_diag(p->file_,out,e.msg,e.span,after);
 }
}
static ParseResult *lex_file(StrView text,ParseOptions opts,bool fragment,LexResult *lexed){
 ParseResult *r=xcalloc(1,sizeof(*r));
 arena_init(&r->arena);
 r->source=rust_keep(&r->arena,text);
 r->options=opts;r->edition=opts.edition;
 r->lines=rust_line_index(&r->arena,r->source);
 *lexed=rust_lex(&r->arena,r->source,(LexOptions){opts.edition,!fragment&&opts.strip_shebang_frontmatter});
 r->tokens=lexed->tokens;r->partner=lexed->partner;r->comments=lexed->comments;
 return r;
}
void rust_parse_free(ParseResult *r){
 if(!r)return;
 arena_free(&r->arena);free(r);
}
ParseResult *rust_parse_file(StrView text,ParseOptions opts){
 LexResult lx;
 ParseResult *r=lex_file(text,opts,false,&lx);
 r->shebang=lx.shebang;r->frontmatter=lx.frontmatter;
 // Keep secondary diagnostics after a fatal lexer error for editor recovery.
 bool bad_utf8=false;
 for(size_t i=0;i<text.len;){
 uint32_t cp;size_t len=utf8_decode(text.ptr+i,text.len-i,&cp);
 if(cp==UTF8_REPLACEMENT&&len==1){
 add_diag(r,&r->diagnostics,SV_LIT("stream did not contain valid UTF-8"),(Span){(uint32_t)i,(uint32_t)i},false);
 bad_utf8=true;break;
 }
 i+=len;
 }
 for(size_t i=0;i<lx.errors.len;i++){
 LexDiag e=lx.errors.items[i];
 add_diag(r,&r->diagnostics,e.message,e.span,bad_utf8||(lx.fatal&&lx.fatal_index>=0&&i>(size_t)lx.fatal_index));
 }
 Parser p=parser_new(r,0,(uint32_t)(r->tokens.len-1),NULL);
 for(size_t i=0;i<lx.late_errors.len;i++){
 LexDiag e=lx.late_errors.items[i];arena_push(p.arena_,&p.late_,((PErr){e.message,e.span}));
 }
 r->crate=rp_parse_crate_root(&p);
 if(p.failed){r->crate=NULL;if(!p.fatal)rp_emit_err(&p,p.error);}
 rp_finish(&p);
 if(!r->crate){
 r->crate=arena_calloc(&r->arena,1,sizeof(Crate));
 r->crate->inner_span.hi=(uint32_t)text.len;
 }
 collect_diags(&p,&r->diagnostics,bad_utf8||lx.fatal);
 return r;
}
Fragment rust_parse_fragment(ParseResult *file,uint32_t lo,uint32_t hi,FragmentKind kind,bool prefix){
 Fragment f={.kind=kind};
 if(hi>=file->tokens.len)hi=(uint32_t)(file->tokens.len-1);
 Parser p=parser_new(file,lo,hi,"macro arguments");
 switch(kind){
 case FragmentKind_Expr:f.expr=rp_parse_expr(&p);break;
 case FragmentKind_Ty:f.ty=rp_parse_ty(&p);break;
 case FragmentKind_Pat:f.pat=rp_parse_pat_allow_top_guard(&p,Expected_None,RecoverComma_No,RecoverColon_No,CommaRecoveryMode_EitherTupleOrPipe);break;
 case FragmentKind_Path:f.path=rp_parse_path(&p,PathStyle_Type);break;
 case FragmentKind_Block:f.block=rp_parse_block(&p);break;
 case FragmentKind_Items:
 case FragmentKind_Stmts:
 case FragmentKind_ExprList:
 while(!p.failed && p.st_.token.kind!=RUST_TOK_Eof){
 if(kind==FragmentKind_ExprList){
 Expr *e=rp_parse_expr(&p);if(p.failed)break;
 arena_push(p.arena_,&f.exprs,e);if(!rp_eat(&p,EXP(Comma)))break;
 }else if(kind==FragmentKind_Items){
 Item *it=rp_parse_item(&p,ForceCollect_No,AllowConstBlockItems_Yes);
 if(p.failed)break;
 if(!it){rp_emit(&p,rust_concat(p.arena_,SV_LIT("expected item, found "),rp_token_descr(&p,p.st_.token)),p.st_.token.span);break;}
 arena_push(p.arena_,&f.items,it);
 }else{
 Stmt *s=rp_parse_full_stmt(&p,AttemptLocalParseRecovery_No);if(p.failed)break;
 if(!s){rp_emit(&p,rust_concat(p.arena_,SV_LIT("expected statement, found "),rp_token_descr(&p,p.st_.token)),p.st_.token.span);break;}
 arena_push(p.arena_,&f.stmts,s);
 }
 }
 break;
 }
 if(p.failed&&!p.fatal)rp_emit_err(&p,p.error);
 bool consumed=p.st_.token.kind==RUST_TOK_Eof;
 f.end_tok=consumed?hi:rp_cur_index(&p);
 collect_diags(&p,&f.diagnostics,false);
 if(!prefix&&!consumed&&!f.diagnostics.len)
 add_diag(file,&f.diagnostics,rust_concat(p.arena_,SV_LIT("unexpected token: "),rp_token_descr(&p,p.st_.token)),p.st_.token.span,false);
 f.ok=!f.diagnostics.len&&(prefix||consumed);
 return f;
}
ParseResult *rust_parse_string_fragment(StrView text,FragmentKind kind,Fragment *out,ParseOptions opts){
 LexResult lx;ParseResult *r=lex_file(text,opts,true,&lx);
 for(size_t i=0;i<lx.errors.len;i++)add_diag(r,&r->diagnostics,lx.errors.items[i].message,lx.errors.items[i].span,false);
 r->crate=arena_calloc(&r->arena,1,sizeof(Crate));
 *out=rust_parse_fragment(r,0,(uint32_t)(r->tokens.len-1),kind,false);
 if(r->diagnostics.len){
 DiagnosticVec all={0};
 for(size_t i=0;i<r->diagnostics.len;i++)arena_push(&r->arena,&all,r->diagnostics.items[i]);
 for(size_t i=0;i<out->diagnostics.len;i++)arena_push(&r->arena,&all,out->diagnostics.items[i]);
 out->diagnostics=all;out->ok=false;
 }
 return r;
}
