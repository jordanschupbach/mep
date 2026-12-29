// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
#include "uint128.h"
typedef uint8_t Fixity;
enum {Fixity_Left=RUST_FIXITY_Left,Fixity_Right=RUST_FIXITY_Right,Fixity_None=RUST_FIXITY_None};
typedef enum {ForbidLet_None,ForbidLet_NotSupportedOr,ForbidLet_NotSupportedParentheses,ForbidLet_OtherForbidden} ForbidLet;
typedef struct {Parser *parser;LetChainsPolicy policy;uint32_t depth;ForbidLet forbid;Span or_span;bool missing_let,found_incorrect_let_chain;} CondChecker;
typedef struct {bool ident;StrView text;char punct;} Comp;
typedef ARRAY(Comp) CompVec;
static RustParseOperator c_operator(AssocOp op);
static MaybeAssocOp assoc_op_from_token(Token t);
static ExprPrecedence op_precedence(AssocOp op);
static bool binop_is_comparison(BinOpKind kind);
static bool op_is_comparison(AssocOp op);
static bool op_is_assign_like(AssocOp op);
static bool op_is_binary(AssocOp op,BinOpKind k);
static Fixity op_fixity(AssocOp op);
static bool op_can_continue_expr_unambiguously(AssocOp op);
static Restrictions res_minus(Restrictions r,Restrictions x);
static bool res_contains(Restrictions r,Restrictions x);
static bool classify_expr_is_complete(const Expr * expr);
static bool expr_requires_semi_to_be_stmt(const Expr * expr);
static void pat_walk_never(const Pat * p,bool * out);
static bool pat_could_be_never_pattern(const Pat * p);
static bool unescape_char_ok(StrView s);
static bool could_be_unclosed_char_literal(Ident ident);
static bool path_is_single_kw(const Path * p,StrView name);
static const char * lit_kind_descr(LitKind k);
static bool is_int_suffix(StrView s);
static bool is_float_suffix(StrView s);
static bool looks_like_width_suffix(StrView first_chars,StrView s);
static bool int_lit_too_large(StrView sym);
static MaybeStrView meta_lit_error(Parser *self,Lit lit);
static Lit lit_from_token(Token t);
static Path * path_from_ident(Arena * arena,Ident ident);
static void cond_checker_walk(CondChecker *self,Expr * e);
static void cond_checker_with_forbid(CondChecker *self,ForbidLet f,Expr * e,bool whole);

static const Expr * cond_checker_find_let_some_expr(const Expr * e);
static void cond_checker_visit(CondChecker *self,Expr * e);
static bool find_labeled_breaks_visit(const Expr * e);
static RustParseOperator c_operator(AssocOp op){
    return (RustParseOperator){.kind=op.kind,.bin=((uint8_t)op.bin),.assign=((uint8_t)op.assign),.range=((uint8_t)op.range)};
}
static MaybeAssocOp assoc_op_from_token(Token t){
    RustParseOperator op=(RustParseOperator){0};
    if (!rust_parse_associated_operator(((RustLexTokenKind)t.kind),((RustLexKeyword)t.kw),t.raw,&op)) return (MaybeAssocOp){0};
    return (MaybeAssocOp){true,(AssocOp){.kind=((AssocOpKind)op.kind),.bin=((BinOpKind)op.bin),.assign=((AssignOpKind)op.assign),.range=((RangeLimits)op.range),.span=t.span}};
}
static ExprPrecedence op_precedence(AssocOp op){
    return ((ExprPrecedence)rust_parse_operator_precedence(c_operator(op)));
}
static bool binop_is_comparison(BinOpKind kind){
    return rust_parse_binop_is_comparison(((uint8_t)kind));
}
static bool op_is_comparison(AssocOp op){ return op.kind == RUST_ASSOC_Binary && binop_is_comparison(op.bin); }
static bool op_is_assign_like(AssocOp op){ return op.kind == RUST_ASSOC_Assign || op.kind == RUST_ASSOC_AssignOp; }
static bool op_is_binary(AssocOp op,BinOpKind k){ return op.kind == RUST_ASSOC_Binary && op.bin == k; }
static Fixity op_fixity(AssocOp op){
    return ((Fixity)rust_parse_operator_fixity(c_operator(op)));
}
static bool op_can_continue_expr_unambiguously(AssocOp op){
    return rust_parse_operator_can_continue(c_operator(op));
}
static Restrictions res_minus(Restrictions r,Restrictions x){ return ((Restrictions)r & ~x); }
static bool res_contains(Restrictions r,Restrictions x){ return (r & x) == x; }
static bool classify_expr_is_complete(const Expr * expr){
    return rust_ast_expr_is_complete(((RustAstExprKind)expr->kind));
}
static bool expr_requires_semi_to_be_stmt(const Expr * expr){
    bool braced_macro=expr->kind == RUST_AST_EXPR_MacCall && expr->mac && expr->mac->args.delim == DelimKind_Brace;
    return rust_ast_expr_requires_semi(((RustAstExprKind)expr->kind),braced_macro);
}
static void pat_walk_never(const Pat * p,bool * out){
    if (p == NULL) return;
    switch (p->kind) {
    case RUST_AST_PAT_Never:
    case RUST_AST_PAT_MacCall: (*out) = true; return;
    case RUST_AST_PAT_Or: {
        bool all=true;
        for(size_t item1=0;item1<p->elems.len;++item1){Pat * q=p->elems.items[item1];if (!pat_could_be_never_pattern(q)) all = false;}
        (*out) = all;
        return;
    }
    case RUST_AST_PAT_Ident: pat_walk_never(p->sub,out); return;
    case RUST_AST_PAT_Struct:
        for(size_t item2=0;item2<p->fields.len;++item2){PatField f=p->fields.items[item2];pat_walk_never(f.pat,out);}
        return;
    case RUST_AST_PAT_TupleStruct:
    case RUST_AST_PAT_Tuple:
    case RUST_AST_PAT_Slice:
        for(size_t item3=0;item3<p->elems.len;++item3){Pat * q=p->elems.items[item3];pat_walk_never(q,out);}
        return;
    case RUST_AST_PAT_Box:
    case RUST_AST_PAT_Deref:
    case RUST_AST_PAT_Ref:
    case RUST_AST_PAT_Paren:
    case RUST_AST_PAT_Guard: pat_walk_never(p->sub,out); return;
    default: return;
    }
}
static bool pat_could_be_never_pattern(const Pat * p){
    bool out=false;
    pat_walk_never(p,&out);
    return out;
}
static bool unescape_char_ok(StrView s){
    if ((!s.len)) return false;
    size_t len=0;
    uint32_t c=rust_decode_utf8(s,0,&len);
    if (c == '\\') return false;  // escapes never appear in a lifetime name
    if (c == '\n' || c == '\t' || c == '\'' || c == '\r') return false;
    return len == s.len;
}
static bool could_be_unclosed_char_literal(Ident ident){
    return !(!ident.name.len) && ident.name.ptr[0] == '\'' && unescape_char_ok(sv_sub(ident.name,1,SV_NPOS));
}
static bool path_is_single_kw(const Path * p,StrView name){
    return p != NULL && p->segments.len == 1 && sv_eq(p->segments.items[0].ident.name,name);
}
static const char * lit_kind_descr(LitKind k){
    switch (k) {
    case RUST_LIT_Bool: return "boolean";
    case RUST_LIT_Byte: return "byte";
    case RUST_LIT_Char: return "char";
    case RUST_LIT_Integer: return "integer";
    case RUST_LIT_Float: return "float";
    case RUST_LIT_Str:
    case RUST_LIT_StrRaw: return "string";
    case RUST_LIT_ByteStr:
    case RUST_LIT_ByteStrRaw: return "byte string";
    case RUST_LIT_CStr:
    case RUST_LIT_CStrRaw: return "C string";
    case RUST_LIT_Err: return "error";
    }
    return "error";
}
static bool is_int_suffix(StrView s){
    return sv_eq(s,SV_LIT("isize")) || sv_eq(s,SV_LIT("i8")) || sv_eq(s,SV_LIT("i16")) || sv_eq(s,SV_LIT("i32")) || sv_eq(s,SV_LIT("i64")) || sv_eq(s,SV_LIT("i128")) || sv_eq(s,SV_LIT("usize")) ||
           sv_eq(s,SV_LIT("u8")) || sv_eq(s,SV_LIT("u16")) || sv_eq(s,SV_LIT("u32")) || sv_eq(s,SV_LIT("u64")) || sv_eq(s,SV_LIT("u128"));
}
static bool is_float_suffix(StrView s){ return sv_eq(s,SV_LIT("f16")) || sv_eq(s,SV_LIT("f32")) || sv_eq(s,SV_LIT("f64")) || sv_eq(s,SV_LIT("f128")); }
static bool looks_like_width_suffix(StrView first_chars,StrView s){
    if (s.len <= 1 || sv_find_char(first_chars,s.ptr[0],0) == SV_NPOS) return false;
    for (size_t i=1; i < s.len; ++i)
        if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
    return true;
}
static bool int_lit_too_large(StrView sym){
    unsigned base=10;
    size_t i=0;
    if (sym.len >= 2 && sym.ptr[0] == '0') {
        if (sym.ptr[1] == 'x') base = 16, i = 2;
        else if (sym.ptr[1] == 'o') base = 8, i = 2;
        else if (sym.ptr[1] == 'b') base = 2, i = 2;
    }
    MepU128 v=(MepU128){0};
    const MepU128 max=mep_u128_limit(128,false);
    for (; i < sym.len; ++i) {
        char c=sym.ptr[i];
        if (c == '_') continue;
        unsigned d=0;
        if (c >= '0' && c <= '9')
            d = ((unsigned)c - '0');
        else if (c >= 'a' && c <= 'f')
            d = ((unsigned)c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = ((unsigned)c - 'A' + 10);
        else
            return false;
        if (d >= base) return false;
        if (!mep_u128_append(&v,base,d,max)) return true;
    }
    return false;
}
static MaybeStrView meta_lit_error(Parser *self,Lit lit){
    StrView suf=lit.suffix;
    switch (lit.kind) {
    case RUST_LIT_Err: return (MaybeStrView){0};
    case RUST_LIT_Integer: {
        unsigned base=10;
        if (lit.symbol.len >= 2 && lit.symbol.ptr[0] == '0') {
            if (lit.symbol.ptr[1] == 'x') base = 16;
            else if (lit.symbol.ptr[1] == 'o') base = 8;
            else if (lit.symbol.ptr[1] == 'b') base = 2;
        }
        if (!(!suf.len)) {
            if (is_float_suffix(suf)) {
                if (base != 10) {
                    if (base == 16) return (MaybeStrView){true,SV_LIT("hexadecimal float literal is not supported")};
                    if (base == 8) return (MaybeStrView){true,SV_LIT("octal float literal is not supported")};
                    return (MaybeStrView){true,SV_LIT("binary float literal is not supported")};
                }
                return (MaybeStrView){0};
            }
            if (!is_int_suffix(suf)) {
                StrView s=SV_LIT("");
                if (looks_like_width_suffix(SV_LIT("iu"),s)) return (MaybeStrView){true,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("invalid width `"),sv_sub(s,1,SV_NPOS)),SV_LIT("` for integer literal"))};
                if (sv_eq(lit.symbol,SV_LIT("0")) && (s.ptr[0] == 'B' || s.ptr[0] == 'O' || s.ptr[0] == 'X')) {
                    unsigned b=s.ptr[0] == 'B' ? 2 : s.ptr[0] == 'O' ? 8 : 16;
                    bool valid=true;
                    for (size_t i=1; i < s.len; ++i) {
                        char c=s.ptr[i];
                        if (c == '_') continue;
                        if (c == 'i' || c == 'u') break;
                        unsigned d=(c >= '0' && c <= '9')   ? ((unsigned)c - '0')
                                     : (c >= 'a' && c <= 'f') ? ((unsigned)c - 'a' + 10)
                                     : (c >= 'A' && c <= 'F') ? ((unsigned)c - 'A' + 10)
                                                              : 99u;
                        if (d >= b) {
                            valid = false;
                            break;
                        }
                    }
                    if (valid) return (MaybeStrView){true,SV_LIT("invalid base prefix for number literal")};
                }
                return (MaybeStrView){true,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("invalid suffix `"),s),SV_LIT("` for number literal"))};
            }
        }
        if (int_lit_too_large(lit.symbol)) return (MaybeStrView){true,SV_LIT("integer literal is too large")};
        return (MaybeStrView){0};
    }
    case RUST_LIT_Float:
        if (!(!suf.len) && !is_float_suffix(suf)) {
            StrView s=SV_LIT("");
            if (looks_like_width_suffix(SV_LIT("f"),s)) return (MaybeStrView){true,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("invalid width `"),sv_sub(s,1,SV_NPOS)),SV_LIT("` for float literal"))};
            return (MaybeStrView){true,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("invalid suffix `"),s),SV_LIT("` for float literal"))};
        }
        return (MaybeStrView){0};
    default:
        if (!(!suf.len)) return (MaybeStrView){true,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("suffixes on "),sv_from_cstr(lit_kind_descr(lit.kind))),SV_LIT(" literals are invalid"))};
        return (MaybeStrView){0};
    }
}
static Lit lit_from_token(Token t){
    Lit l=(Lit)INIT_Lit;
    l.kind = t.lit;
    l.symbol=t.sym;
    l.suffix=t.suffix;
    l.n_hashes = t.n_hashes;
    l.span = t.span;
    return l;
}
static Path * path_from_ident(Arena * arena,Ident ident){
    Path * p=arena_calloc(arena,1,sizeof(Path));
    p->span = ident.span;
    PathSegment seg=(PathSegment){0};
    seg.ident = ident;
    arena_push(arena,&p->segments,(seg));
    return p;
}
static void cond_checker_walk(CondChecker *self,Expr * e){
        // mut_visit::walk_expr over the sub-expressions a `let` can reach.
        if (e->lhs) {cond_checker_visit(self,e->lhs);if(self->parser->failed)return ;}
        for(size_t item1=0;item1<e->exprs.len;++item1){Expr * x=e->exprs.items[item1];cond_checker_visit(self,x);if(self->parser->failed)return ;}
        if (e->rhs) {cond_checker_visit(self,e->rhs);if(self->parser->failed)return ;}
    }
static void cond_checker_with_forbid(CondChecker *self,ForbidLet f,Expr * e,bool whole){
        ForbidLet saved=self->forbid;
        self->forbid = f;
        if (whole)
            {cond_checker_walk(self,e);if(self->parser->failed)return ;}
        else if (e->lhs)
            {cond_checker_visit(self,e->lhs);if(self->parser->failed)return ;}
        self->forbid = saved;
    }

static const Expr * cond_checker_find_let_some_expr(const Expr * e){
        if (e->kind == RUST_AST_EXPR_Let) return e;
        if (e->kind == RUST_AST_EXPR_Binary && e->binop == RUST_BIN_And) {
            const Expr * l=cond_checker_find_let_some_expr(e->lhs);
            return l ? l : cond_checker_find_let_some_expr(e->rhs);
        }
        return NULL;
    }
static void cond_checker_visit_inner(CondChecker *self,Expr * e){
        
        ++self->depth;
        Span span=e->span;
        switch (e->kind) {
        case RUST_AST_EXPR_Let:
            if (e->recovered) break;
            if (self->forbid != ForbidLet_None) {
                if (self->forbid == ForbidLet_NotSupportedOr) {
                    rp_emit(self->parser,SV_LIT("`||` operators are not supported in let chain conditions"),self->or_span);
                } else {
                    rp_emit(self->parser,SV_LIT("expected expression, found `let` statement"),span);
                    if (self->missing_let) self->found_incorrect_let_chain = true;
                }
                e->recovered = true;
            } else if (self->depth > 1) {
                if (self->policy == LetChainsPolicy_EditionDependent && self->parser->edition_ < RUST_EDITION_E2024)
                    rp_emit(self->parser,SV_LIT("let chains are only allowed in Rust 2024 or later"),span);
            }
            break;
        case RUST_AST_EXPR_Binary:
            if (e->binop == RUST_BIN_And) {
                cond_checker_walk(self,e);if(self->parser->failed)return ;
            } else if (e->binop == RUST_BIN_Or &&
                       (self->forbid == ForbidLet_None || self->forbid == ForbidLet_NotSupportedOr)) {
                ForbidLet saved=self->forbid;
                Span saved_or=self->or_span;
                self->forbid = ForbidLet_NotSupportedOr;
                self->or_span = e->op_span;
                cond_checker_walk(self,e);if(self->parser->failed)return ;
                self->forbid = saved;
                self->or_span = saved_or;
            } else {
                cond_checker_with_forbid(self,ForbidLet_OtherForbidden,e,true);if(self->parser->failed)return ;
            }
            break;
        case RUST_AST_EXPR_Paren:
            if (self->forbid == ForbidLet_None || self->forbid == ForbidLet_NotSupportedParentheses)
                {cond_checker_with_forbid(self,ForbidLet_NotSupportedParentheses,e,true);if(self->parser->failed)return ;}
            else
                {cond_checker_with_forbid(self,ForbidLet_OtherForbidden,e,true);if(self->parser->failed)return ;}
            break;
        case RUST_AST_EXPR_Assign: {
            Expr * lhs=e->lhs;
            Expr * rhs=e->rhs;
            if (lhs->kind == RUST_AST_EXPR_Call) {
                // get_path_from_rhs
                uint32_t d=0;
                const Expr * cur=rhs;
                const Path * path=NULL;
                while (true) {
                    if (cur->kind == RUST_AST_EXPR_Binary) {
                        cur = cur->lhs;
                        ++d;
                    } else if (cur->kind == RUST_AST_EXPR_Path) {
                        path = cur->path;
                        break;
                    } else {
                        break;
                    }
                }
                if (path != NULL) {
                    if (cond_checker_find_let_some_expr(rhs) != NULL && d > 0) {
                        rp_emit(self->parser,SV_LIT("let-chain with missing `let`"),lhs->span);
                        self->found_incorrect_let_chain = true;
                    }
                }
            }
            ForbidLet saved=self->forbid;
            self->forbid = ForbidLet_OtherForbidden;
            bool saved_missing=self->missing_let;
            if (lhs->kind == RUST_AST_EXPR_Binary) {
                ExprKind rk=lhs->rhs->kind;
                if (rk == RUST_AST_EXPR_Path || rk == RUST_AST_EXPR_Struct || rk == RUST_AST_EXPR_Call || rk == RUST_AST_EXPR_Array)
                    self->missing_let = true;
            }
            cond_checker_walk(self,e);if(self->parser->failed)return ;
            self->forbid = saved;
            self->missing_let = saved_missing;
            break;
        }
        case RUST_AST_EXPR_Unary:
        case RUST_AST_EXPR_Await:
        case RUST_AST_EXPR_Move:
        case RUST_AST_EXPR_Use:
        case RUST_AST_EXPR_AssignOp:
        case RUST_AST_EXPR_Range:
        case RUST_AST_EXPR_Try:
        case RUST_AST_EXPR_AddrOf:
        case RUST_AST_EXPR_Field:
        case RUST_AST_EXPR_Index:
        case RUST_AST_EXPR_Call:
        case RUST_AST_EXPR_MethodCall:
        case RUST_AST_EXPR_Tup: cond_checker_with_forbid(self,ForbidLet_OtherForbidden,e,true);if(self->parser->failed)return ; break;
        case RUST_AST_EXPR_Cast:
        case RUST_AST_EXPR_Type:
        case RUST_AST_EXPR_UnsafeBinderCast: cond_checker_with_forbid(self,ForbidLet_OtherForbidden,e,false);if(self->parser->failed)return ; break;
        default: break;
        }
        --self->depth;
    }
static void cond_checker_visit(CondChecker *self,Expr * e){if(self->parser->depth_>=self->parser->max_depth_){rp_fail(self->parser,SV_LIT("nesting too deep for mep's parser"),self->parser->st_.token.span);return ;}++self->parser->depth_;cond_checker_visit_inner(self,e);--self->parser->depth_;}
Expr * rp_parse_expr(Parser *self){
    self->st_.has_current_closure = false;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    return rp_parse_expr_res(self,R_EMPTY,attrs).first;
}
Expr * rp_parse_expr_force_collect(Parser *self){
    self->st_.has_current_closure = false;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    return rp_parse_expr_res(self,R_EMPTY,attrs).first;
}
AnonConst rp_parse_expr_anon_const(Parser *self,bool direct){
    AnonConst c=(AnonConst){0};
    c.value = rp_parse_expr(self);if(self->failed)return (AnonConst){0};
    c.direct = direct;
    return c;
}
Expr * rp_parse_expr_catch_underscore(Parser *self,Restrictions restrictions){
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    {{
        {Expr * parsed_value=rp_parse_expr_res(self,restrictions,attrs).first;if(self->failed)goto recover_1;return parsed_value;}
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
        if (self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && self->st_.token.kw == RUST_KW_Underscore && rp_may_recover(self) &&
            rp_look_ahead_tok(self,1).kind == RUST_TOK_Comma) {
            rp_emit_err(self,err);
            rp_bump(self);if(self->failed)return NULL;
            return rp_mk_expr_err(self,self->st_.prev_token.span);
        }
        {rp_raise(self,err);return NULL;}
    }done_1:;}
    return NULL;
}
static Expr * rp_parse_expr_paren_seq_part(Parser *self){ return rp_parse_expr_catch_underscore(self,R_EMPTY); }
static void rp_parse_expr_paren_seq_part_read(Parser *self,void *data,void *out){(void)data;*(Expr * *)out=rp_parse_expr_paren_seq_part(self);if(self->failed)return ;}
static ExprPtrVec rp_parse_expr_paren_seq_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){ExprPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_expr_paren_seq_part_read,sizeof(Expr *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (ExprPtrVec){0};list.cap=list.len;return list;}
ExprPtrVec rp_parse_expr_paren_seq(Parser *self){
    return rp_parse_expr_paren_seq_part_list(self,NULL,EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);
}
static ExprPtrboolPair rp_parse_expr_res_part(Parser *self,AttrWrapper *capture_attrs){ return rp_parse_expr_assoc_with(self,prec_bound_unbounded(),(*capture_attrs)); }
static ExprPtrboolPair rp_parse_expr_res_part_restricted(Parser *self,Restrictions mode,AttrWrapper *capture_attrs){Restrictions saved=self->st_.restrictions;self->st_.restrictions=mode;ExprPtrboolPair result=rp_parse_expr_res_part(self,capture_attrs);self->st_.restrictions=saved;return result;}
ExprPtrboolPair rp_parse_expr_res(Parser *self,Restrictions r,AttrWrapper attrs){
    return rp_parse_expr_res_part_restricted(self,r,&attrs);
}
static ExprPtrboolPair rp_parse_expr_assoc_with_inner(Parser *self,PrecBound min_prec,AttrWrapper attrs){
    
    Expr * lhs=NULL;
    if (rp_tok_is_range_separator(self,self->st_.token)) {
        return (ExprPtrboolPair){rp_parse_expr_prefix_range(self,attrs),false};
    } else {
        lhs = rp_parse_expr_prefix(self,attrs);if(self->failed)return (ExprPtrboolPair){0};
    }
    return rp_parse_expr_assoc_rest_with(self,min_prec,false,lhs);
}
ExprPtrboolPair rp_parse_expr_assoc_with(Parser *self,PrecBound min_prec,AttrWrapper attrs){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return (ExprPtrboolPair){0};}++self->depth_;ExprPtrboolPair value=rp_parse_expr_assoc_with_inner(self,min_prec,attrs);--self->depth_;return value;}
static ExprPtrboolPair rp_parse_expr_assoc_rest_with_part(Parser *self,PrecBound *capture_rhs_min){
                        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (ExprPtrboolPair){0};
                        return rp_parse_expr_assoc_with(self,(*capture_rhs_min),attrs);
                    }
static ExprPtrboolPair rp_parse_expr_assoc_rest_with_part_restricted(Parser *self,Restrictions mode,PrecBound *capture_rhs_min){Restrictions saved=self->st_.restrictions;self->st_.restrictions=mode;ExprPtrboolPair result=rp_parse_expr_assoc_rest_with_part(self,capture_rhs_min);self->st_.restrictions=saved;return result;}
ExprPtrboolPair rp_parse_expr_assoc_rest_with(Parser *self,PrecBound min_prec,bool starts_stmt,Expr * lhs){
    bool parsed_something=false;
    if (!rp_should_continue_as_assoc_expr(self,lhs)) return (ExprPtrboolPair){lhs,parsed_something};
    token_type_set_insert(&self->st_.expected_token_types,RUST_EXPECT_Operator);
    while (true) {
        MaybeAssocOp opt=rp_check_assoc_op(self);
        if (!opt.has) break;
        AssocOp op=opt.value;
        Span lhs_span=lhs->span;
        Span cur_op_span=self->st_.token.span;
        Restrictions restrictions=op_is_assign_like(op) ? ((Restrictions)self->st_.restrictions & R_NO_STRUCT_LITERAL) : self->st_.restrictions;
        ExprPrecedence prec=op_precedence(op);
        bool stop=false;
        switch (min_prec.kind) {
        case PrecBound_Included: stop = prec < min_prec.prec; break;
        case PrecBound_Excluded: stop = prec <= min_prec.prec; break;
        case PrecBound_Unbounded: stop = false; break;
        }
        if (stop) break;
        if (self->st_.token.kind == RUST_TOK_DotDotDot && op.kind == RUST_ASSOC_Range && op.range == RUST_RANGE_Closed)
            rp_err_dotdotdot_syntax(self,self->st_.token.span);
        if (self->st_.token.kind == RUST_TOK_LArrow) rp_err_larrow_operator(self,self->st_.token.span);
        parsed_something = true;
        rp_bump(self);if(self->failed)return (ExprPtrboolPair){0};
        if (op_is_comparison(op)) {
            {Expr * e=rp_check_no_chained_comparison(self,lhs,op);if(self->failed)return (ExprPtrboolPair){0};if (e) return (ExprPtrboolPair){e,parsed_something};}
        }
        if (op.kind == RUST_ASSOC_Binary && (op.bin == RUST_BIN_Eq || op.bin == RUST_BIN_Ne) &&
            self->st_.token.kind == RUST_TOK_Eq && self->st_.prev_token.span.hi == self->st_.token.span.lo) {
            Span sp=span_to(op.span,self->st_.token.span);
            rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("invalid comparison operator `"),sv_from_cstr(rust_ast_binop_str(op.bin))),SV_LIT("=`")),sp);
            rp_bump(self);if(self->failed)return (ExprPtrboolPair){0};
        }
        if (op_is_binary(op,RUST_BIN_Lt) && self->st_.token.kind == RUST_TOK_Gt && self->st_.prev_token.span.hi == self->st_.token.span.lo) {
            Span sp=span_to(op.span,self->st_.token.span);
            rp_emit(self,SV_LIT("invalid comparison operator `<>`"),sp);
            rp_bump(self);if(self->failed)return (ExprPtrboolPair){0};
        }
        if (op_is_binary(op,RUST_BIN_Le) && self->st_.token.kind == RUST_TOK_Gt && self->st_.prev_token.span.hi == self->st_.token.span.lo) {
            Span sp=span_to(op.span,self->st_.token.span);
            rp_emit(self,SV_LIT("invalid comparison operator `<=>`"),sp);
            rp_bump(self);if(self->failed)return (ExprPtrboolPair){0};
        }
        if (self->st_.prev_token.kind == RUST_TOK_Plus && self->st_.token.kind == RUST_TOK_Plus && span_is_empty(span_between(self->st_.prev_token.span,self->st_.token.span))) {
            Span op_span=span_to(self->st_.prev_token.span,self->st_.token.span);
            rp_bump(self);if(self->failed)return (ExprPtrboolPair){0};
            lhs = rp_recover_from_inc_dec(self,lhs,true,false,op_span,starts_stmt);if(self->failed)return (ExprPtrboolPair){0};
            continue;
        }
        if (self->st_.prev_token.kind == RUST_TOK_Minus && self->st_.token.kind == RUST_TOK_Minus &&
            span_is_empty(span_between(self->st_.prev_token.span,self->st_.token.span)) && !rp_tok_can_begin_expr(self,rp_look_ahead_tok(self,1))) {
            Span op_span=span_to(self->st_.prev_token.span,self->st_.token.span);
            rp_bump(self);if(self->failed)return (ExprPtrboolPair){0};
            lhs = rp_recover_from_inc_dec(self,lhs,false,false,op_span,starts_stmt);if(self->failed)return (ExprPtrboolPair){0};
            continue;
        }
        Span op_span=op.span;
        if (op.kind == RUST_ASSOC_Cast) {
            lhs = rp_parse_assoc_op_cast(self,lhs,lhs_span,op_span,RUST_AST_EXPR_Cast);if(self->failed)return (ExprPtrboolPair){0};
            continue;
        } else if (op.kind == RUST_ASSOC_Range) {
            lhs = rp_parse_expr_range(self,prec,lhs,op.range,cur_op_span);if(self->failed)return (ExprPtrboolPair){0};
            break;
        }
        PrecBound rhs_min=op_fixity(op) == Fixity_Right ? prec_bound_included(prec) : prec_bound_excluded(prec);
        Expr * rhs=rp_parse_expr_assoc_rest_with_part_restricted(self,res_minus(restrictions,R_STMT_EXPR),&rhs_min).first;if(self->failed)return (ExprPtrboolPair){0};
        Span span=rp_mk_expr_sp(self,lhs,lhs_span,op_span,rhs->span);
        Expr * e=NULL;
        if (op.kind == RUST_ASSOC_Binary) {
            e = rp_mk_expr(self,span,RUST_AST_EXPR_Binary);
            e->binop = op.bin;
        } else if (op.kind == RUST_ASSOC_Assign) {
            e = rp_mk_expr(self,span,RUST_AST_EXPR_Assign);
        } else {
            e = rp_mk_expr(self,span,RUST_AST_EXPR_AssignOp);
            e->assignop = op.assign;
        }
        e->op_span = cur_op_span;
        e->lhs = lhs;
        e->rhs = rhs;
        lhs = e;
    }
    return (ExprPtrboolPair){lhs,parsed_something};
}
bool rp_should_continue_as_assoc_expr(Parser *self,Expr * lhs){
    bool complete=rp_expr_is_complete(self,lhs);
    MaybeAssocOp op=assoc_op_from_token(self->st_.token);
    if (complete && !op.has) return false;
    if (!complete) return true;
    if (op.value.kind == RUST_ASSOC_Binary &&
        (op.value.bin == RUST_BIN_Mul || op.value.bin == RUST_BIN_Sub || op.value.bin == RUST_BIN_Add ||
         op.value.bin == RUST_BIN_And || op.value.bin == RUST_BIN_Or || op.value.bin == RUST_BIN_BitOr)) {
        // ambiguous_block_expr_parse only feeds suggestions.
        return false;
    }
    if (!op_can_continue_expr_unambiguously(op.value)) return false;
    rp_error_found_expr_would_be_stmt(self,lhs);
    return true;
}
void rp_error_found_expr_would_be_stmt(Parser *self,Expr * unused0){(void)unused0;
    rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected expression, found `"),rp_token_str(self,self->st_.token)),SV_LIT("`")),self->st_.token.span);
}
MaybeAssocOp rp_check_assoc_op(Parser *self){
    MaybeAssocOp op=assoc_op_from_token(self->st_.token);
    if (op.has) {
        if (res_contains(self->st_.restrictions,R_CONST_EXPR) &&
            ((op.value.kind == RUST_ASSOC_Binary &&
              (op.value.bin == RUST_BIN_Shr || op.value.bin == RUST_BIN_Gt || op.value.bin == RUST_BIN_Ge)) ||
             (op.value.kind == RUST_ASSOC_AssignOp && op.value.assign == RUST_ASSIGN_ShrAssign)))
            return (MaybeAssocOp){0};
        if (res_contains(self->st_.restrictions,R_IS_PAT) &&
            (op.value.kind == RUST_ASSOC_Assign || op.value.kind == RUST_ASSOC_AssignOp || op_is_binary(op.value,RUST_BIN_BitOr) ||
             op.value.kind == RUST_ASSOC_Range))
            return (MaybeAssocOp){0};
        op.value.span = self->st_.token.span;
        return op;
    }
    if (self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && rp_may_recover(self)) {
        if (sv_eq(self->st_.token.sym,SV_LIT("and"))) {
            rp_emit(self,SV_LIT("`and` is not a logical operator"),self->st_.token.span);
            AssocOp a=(AssocOp){0};
            a.kind = RUST_ASSOC_Binary;
            a.bin = RUST_BIN_And;
            a.span = self->st_.token.span;
            return (MaybeAssocOp){true,a};
        }
        if (sv_eq(self->st_.token.sym,SV_LIT("or"))) {
            rp_emit(self,SV_LIT("`or` is not a logical operator"),self->st_.token.span);
            AssocOp a=(AssocOp){0};
            a.kind = RUST_ASSOC_Binary;
            a.bin = RUST_BIN_Or;
            a.span = self->st_.token.span;
            return (MaybeAssocOp){true,a};
        }
    }
    return (MaybeAssocOp){0};
}
bool rp_expr_is_complete(Parser *self,const Expr * e){
    return res_contains(self->st_.restrictions,R_STMT_EXPR) && classify_expr_is_complete(e);
}
Expr * rp_parse_expr_range(Parser *self,ExprPrecedence prec,Expr * lhs,RangeLimits limits,Span cur_op_span){
    Expr * rhs=NULL;
    if (rp_is_at_start_of_range_notation_rhs(self)) {
        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
        // maybe_err_dotdotlt_syntax only adds a suggestion.
        rhs = rp_parse_expr_assoc_with(self,prec_bound_excluded(prec),attrs).first;if(self->failed)return NULL;
    }
    Span rhs_span=rhs ? rhs->span : cur_op_span;
    Span span=rp_mk_expr_sp(self,lhs,lhs->span,cur_op_span,rhs_span);
    return rp_mk_range(self,span,lhs,rhs,limits);
}
bool rp_is_at_start_of_range_notation_rhs(Parser *self){
    if (rp_tok_can_begin_expr(self,self->st_.token)) {
        if (self->st_.token.kind == RUST_TOK_OpenBrace) return !res_contains(self->st_.restrictions,R_NO_STRUCT_LITERAL);
        return true;
    }
    return false;
}
Expr * rp_parse_expr_prefix_range(Parser *self,AttrWrapper attrs){
    if (!attr_wrapper_is_empty(&attrs)) rp_emit(self,SV_LIT("attributes are not allowed on range expressions starting with `..`"),self->st_.token.span);
    if (self->st_.token.kind == RUST_TOK_DotDotDot) rp_err_dotdotdot_syntax(self,self->st_.token.span);
    RangeLimits limits=self->st_.token.kind == RUST_TOK_DotDot ? RUST_RANGE_HalfOpen : RUST_RANGE_Closed;
    MaybeAssocOp op=assoc_op_from_token(self->st_.token);
    AttrWrapper attrs2=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    Span lo=self->st_.token.span;
    rp_bump(self);if(self->failed)return NULL;
    Span span=lo;
    Expr * opt_end=NULL;
    if (rp_is_at_start_of_range_notation_rhs(self)) {
        AttrWrapper a=rp_parse_outer_attributes(self);if(self->failed)return NULL;
        Expr * x=rp_parse_expr_assoc_with(self,prec_bound_excluded(op_precedence(op.value)),a).first;if(self->failed)return NULL;
        span = span_to(lo,x->span);
        opt_end = x;
    }
    Expr * e=rp_mk_range(self,span,NULL,opt_end,limits);if(self->failed)return NULL;
    e->attrs = attrs2.attrs;
    return e;
}
static Expr * rp_parse_expr_prefix_make_it(Parser *self,AttrWrapper *capture_attrs,Expr * e){if(self->failed)return NULL;
        // make_it!: the span is lo.to(hi); the helpers already built it.
        e->attrs = capture_attrs->attrs;
        return e;
    }
static Expr * rp_parse_expr_prefix_inner(Parser *self,AttrWrapper attrs){
    
    Span lo=self->st_.token.span;
    
    switch (self->st_.token.kind) {
    case RUST_TOK_Bang: return rp_parse_expr_prefix_make_it(self,&attrs,rp_parse_expr_unary(self,lo,RUST_AST_UN_Not));
    case RUST_TOK_Tilde: return rp_parse_expr_prefix_make_it(self,&attrs,rp_recover_tilde_expr(self,lo));
    case RUST_TOK_Minus: return rp_parse_expr_prefix_make_it(self,&attrs,rp_parse_expr_unary(self,lo,RUST_AST_UN_Neg));
    case RUST_TOK_Star: return rp_parse_expr_prefix_make_it(self,&attrs,rp_parse_expr_unary(self,lo,RUST_AST_UN_Deref));
    case RUST_TOK_And:
    case RUST_TOK_AndAnd: return rp_parse_expr_prefix_make_it(self,&attrs,rp_parse_expr_borrow(self,lo));
    case RUST_TOK_Plus:
        if (rp_tok_is_numeric_lit(self,rp_look_ahead_tok(self,1))) {
            rp_emit(self,SV_LIT("leading `+` is not supported"),lo);
            rp_bump(self);if(self->failed)return NULL;
            AttrWrapper a=rp_parse_outer_attributes(self);if(self->failed)return NULL;
            return rp_parse_expr_prefix(self,a);
        }
        if (rp_look_ahead_tok(self,1).kind == RUST_TOK_Plus) {
            bool starts_stmt=self->st_.prev_token.kind == RUST_TOK_Semi || self->st_.prev_token.kind == RUST_TOK_CloseBrace;
            Span pre_span=span_to(self->st_.token.span,rp_look_ahead_tok(self,1).span);
            rp_bump(self);if(self->failed)return NULL;
            rp_bump(self);if(self->failed)return NULL;
            Expr * operand_expr=rp_parse_expr_dot_or_call(self,attrs);if(self->failed)return NULL;
            return rp_recover_from_inc_dec(self,operand_expr,true,true,pre_span,starts_stmt);
        }
        break;
    case RUST_TOK_Ident:
        if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Box)) return rp_parse_expr_prefix_make_it(self,&attrs,rp_parse_expr_box(self,lo));
        if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Move) && rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenParen)
            return rp_parse_expr_prefix_make_it(self,&attrs,rp_parse_expr_move(self,lo));
        if (rp_may_recover(self) && rp_is_mistaken_not_ident_negation(self)) return rp_parse_expr_prefix_make_it(self,&attrs,rp_recover_not_expr(self,lo));
        break;
    default: break;
    }
    return rp_parse_expr_dot_or_call(self,attrs);
}
Expr * rp_parse_expr_prefix(Parser *self,AttrWrapper attrs){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return NULL;}++self->depth_;Expr * value=rp_parse_expr_prefix_inner(self,attrs);--self->depth_;return value;}
SpanExprPtrPair rp_parse_expr_prefix_common(Parser *self,Span lo){
    rp_bump(self);if(self->failed)return (SpanExprPtrPair){0};
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (SpanExprPtrPair){0};
    Expr * expr=rp_tok_is_range_separator(self,self->st_.token) ? rp_parse_expr_prefix_range(self,attrs)
                                               : rp_parse_expr_prefix(self,attrs);if(self->failed)return (SpanExprPtrPair){0};
    return (SpanExprPtrPair){span_to(lo,expr->span),expr};
}
Expr * rp_parse_expr_unary(Parser *self,Span lo,UnOp op){
    SpanExprPtrPair r=rp_parse_expr_prefix_common(self,lo);if(self->failed)return NULL;
    Expr * e=rp_mk_expr(self,span_to(lo,r.first),RUST_AST_EXPR_Unary);
    e->unop = op;
    e->lhs = r.second;
    return e;
}
Expr * rp_recover_tilde_expr(Parser *self,Span lo){
    rp_emit(self,SV_LIT("`~` cannot be used as a unary operator"),lo);
    return rp_parse_expr_unary(self,lo,RUST_AST_UN_Not);
}
Expr * rp_parse_expr_box(Parser *self,Span box_kw){
    SpanExprPtrPair r=rp_parse_expr_prefix_common(self,box_kw);if(self->failed)return NULL;
    rp_emit(self,SV_LIT("`box_syntax` has been removed"),r.first);
    return rp_mk_expr_err(self,span_to(box_kw,r.first));
}
Expr * rp_parse_expr_move(Parser *self,Span move_kw){
    rp_bump(self);if(self->failed)return NULL;
    rp_expect(self,EXP(OpenParen));if(self->failed)return NULL;
    Expr * expr=rp_parse_expr(self);if(self->failed)return NULL;
    rp_expect(self,EXP(CloseParen));if(self->failed)return NULL;
    Span span=span_to(move_kw,self->st_.prev_token.span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Move);
    e->lhs = expr;
    e->kw_span = move_kw;
    return e;
}
static bool rp_is_mistaken_not_ident_negation_token_cannot_continue_expr(Parser *self,Token t){
        if (t.kind == RUST_TOK_Ident) return rp_ident_can_begin_expr(self,t);
        return t.kind == RUST_TOK_Literal || t.kind == RUST_TOK_Pound;
    }
bool rp_is_mistaken_not_ident_negation(Parser *self){
    
    return rp_tok_is_ident_named(self,self->st_.token,SV_LIT("not")) && rp_is_mistaken_not_ident_negation_token_cannot_continue_expr(self,rp_look_ahead_tok(self,1));
}
Expr * rp_recover_not_expr(Parser *self,Span lo){
    Token negated=rp_look_ahead_tok(self,1);
    rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("unexpected "),rp_token_descr(self,negated)),SV_LIT(" after identifier")),negated.span);
    return rp_parse_expr_unary(self,lo,RUST_AST_UN_Not);
}
static Expr * rp_parse_assoc_op_cast_mk_cast(Parser *self,Span *capture_lhs_span,Span *capture_op_span,ExprKind *capture_expr_kind,Expr * l,Ty * rhs){
        Expr * e=rp_mk_expr(self,rp_mk_expr_sp(self,l,(*capture_lhs_span),(*capture_op_span),rhs->span),(*capture_expr_kind));
        e->lhs = l;
        e->ty = rhs;
        return e;
    }
Expr * rp_parse_assoc_op_cast(Parser *self,Expr * lhs,Span lhs_span,Span op_span,ExprKind expr_kind){
    
    ParserState before_type=rp_create_snapshot_for_diagnostic(self);
    Expr * cast_expr=NULL;
    {{
        Ty * rhs=rp_parse_as_cast_ty(self);if(self->failed)goto recover_1;
        cast_expr = rp_parse_assoc_op_cast_mk_cast(self,&lhs_span,&op_span,&expr_kind,lhs,rhs);
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr type_err=self->error;(void)type_err;self->failed=false;{
        if (!rp_may_recover(self)) {rp_raise(self,type_err);return NULL;}
        ParserState after_type=rp_create_snapshot_for_diagnostic(self);
        rp_restore_snapshot(self,before_type);
        if (lhs->kind == RUST_AST_EXPR_Path && lhs->qself == NULL && lhs->path != NULL &&
            lhs->path->segments.len == 1 && self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw &&
            (self->st_.token.kw == RUST_KW_For || self->st_.token.kw == RUST_KW_Loop || self->st_.token.kw == RUST_KW_While)) {
            ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
            PathSegment segment=lhs->path->segments.items[0];
            Label label=(Label){0};
            
            label.ident.name=rust_concat(self->arena_,SV_LIT("'"),segment.ident.name);
            label.ident.span = segment.ident.span;
            {{
                Expr * expr=rp_parse_expr_labeled(self,label,false);if(self->failed)goto recover_2;
                rp_emit(self,SV_LIT("malformed loop label"),label.ident.span);
                return expr;
            }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                rp_restore_snapshot(self,snapshot);
            }done_2:;}
        }
        Path * path=NULL;
        {{
            path = rp_parse_path(self,PathStyle_Expr);if(self->failed)goto recover_3;
        }goto done_3;recover_3:;if(self->fatal)return NULL;PErr caught_3=self->error;(void)caught_3;self->failed=false;{
            rp_restore_snapshot(self,after_type);
            {rp_raise(self,type_err);return NULL;}
        }done_3:;}
        Ty * ty=rp_mk_ty(self,path->span,RUST_AST_TY_Path);
        ty->path = path;
        Expr * expr=rp_parse_assoc_op_cast_mk_cast(self,&lhs_span,&op_span,&expr_kind,lhs,ty);
        if (self->st_.token.kind == RUST_TOK_Lt) {
            rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`<` is interpreted as a start of generic arguments for `"),rp_path_to_string(self,path)),SV_LIT("`, not a comparison")),self->st_.token.span);
        } else if (self->st_.token.kind == RUST_TOK_Shl) {
            rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`<<` is interpreted as a start of generic arguments for `"),rp_path_to_string(self,path)),SV_LIT("`, not a shift")),self->st_.token.span);
        } else {
            rp_restore_snapshot(self,after_type);
            {rp_raise(self,type_err);return NULL;}
        }
        cast_expr = expr;
    }done_1:;}
    Span span=cast_expr->span;
    Expr * with_postfix=rp_parse_expr_dot_or_call_with(self,(AttrVec){0},cast_expr,span);if(self->failed)return NULL;
    if (with_postfix->kind != RUST_AST_EXPR_Cast) {
        const char * what=NULL;
        switch (with_postfix->kind) {
        case RUST_AST_EXPR_Index: what = "indexing"; break;
        case RUST_AST_EXPR_Try: what = "`?`"; break;
        case RUST_AST_EXPR_Field: what = "a field access"; break;
        case RUST_AST_EXPR_MethodCall: what = "a method call"; break;
        case RUST_AST_EXPR_Call: what = "a function call"; break;
        case RUST_AST_EXPR_Await: what = "`.await`"; break;
        case RUST_AST_EXPR_Use: what = "`.use`"; break;
        case RUST_AST_EXPR_Yield: what = "`.yield`"; break;
        case RUST_AST_EXPR_Match: what = "a postfix match"; break;
        case RUST_AST_EXPR_Err: return with_postfix;
        default: what = NULL; break;
        }
        if (what != NULL) rp_emit(self,rust_concat(self->arena_,SV_LIT("cast cannot be followed by "),sv_from_cstr(what)),span);
    }
    return with_postfix;
}
StrView rp_path_to_string(Parser *self,const Path * path){
    // pprust::path_to_string for the error message: the source text.
    return rp_text(self,path->span);
}
Expr * rp_parse_expr_borrow(Parser *self,Span lo){
    rp_expect_and(self);if(self->failed)return NULL;
    bool has_lifetime=rp_tok_is_lifetime(self,self->st_.token) && rp_look_ahead_tok(self,1).kind != RUST_TOK_Colon;
    MaybeLifetime lifetime=(MaybeLifetime){0};
    if (has_lifetime) {lifetime=(MaybeLifetime){true,rp_expect_lifetime(self)};if(self->failed)return NULL;}
    BorrowKindMutabilityPair bm=rp_parse_borrow_modifiers(self);if(self->failed)return NULL;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    Expr * expr=rp_tok_is_range_separator(self,self->st_.token) ? rp_parse_expr_prefix_range(self,attrs)
                                               : rp_parse_expr_prefix(self,attrs);if(self->failed)return NULL;
    Span span=span_to(lo,expr->span);
    if (lifetime.has) rp_emit(self,SV_LIT("borrow expressions cannot be annotated with lifetimes"),span);
    if (bm.first == BorrowKind_Ref && bm.second == Mutability_Not && expr->kind == RUST_AST_EXPR_Path &&
        expr->qself == NULL && path_is_single_kw(expr->path,SV_LIT("raw")) && expr->path->segments.items[0].args == NULL) {
        token_type_set_insert(&self->st_.expected_token_types,RUST_EXPECT_KwMut);
        token_type_set_insert(&self->st_.expected_token_types,RUST_EXPECT_KwConst);
    }
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_AddrOf);
    e->borrow = bm.first;
    e->mutbl = bm.second;
    e->lhs = expr;
    return e;
}
BorrowKindMutabilityPair rp_parse_borrow_modifiers(Parser *self){
    if (rp_check_keyword(self,KW(Raw)) && rp_tok_is_mutability(self,rp_look_ahead_tok(self,1))) {
        rp_eat_keyword(self,KW(Raw));if(self->failed)return (BorrowKindMutabilityPair){0};
        MaybeMutability m=rp_parse_mut_or_const(self);if(self->failed)return (BorrowKindMutabilityPair){0};
        return (BorrowKindMutabilityPair){BorrowKind_Raw,m.has ? m.value : Mutability_Not};
    }
    PinnednessMutabilityPair pm=rp_parse_pin_and_mut(self);if(self->failed)return (BorrowKindMutabilityPair){0};
    if (pm.first == Pinnedness_Not) return (BorrowKindMutabilityPair){BorrowKind_Ref,pm.second};
    return (BorrowKindMutabilityPair){BorrowKind_Pin,pm.second};
}
Expr * rp_parse_expr_dot_or_call(Parser *self,AttrWrapper attrs){
    Expr * base=rp_parse_expr_bottom(self);if(self->failed)return NULL;
    Span span=base->span;
    return rp_parse_expr_dot_or_call_with(self,attrs.attrs,base,span);
}
static Expr * rp_parse_expr_dot_or_call_with_inner(Parser *self,AttrVec attrs,Expr * e,Span lo){
    
    while (true) {
        bool has_question=rp_tok_is_keyword(self,self->st_.prev_token,RUST_KW_Return) ? rp_eat_noexpect(self,RUST_TOK_Question) : rp_eat(self,EXP(Question));if(self->failed)return NULL;
        if (has_question) {
            Expr * t=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Try);
            t->lhs = e;
            e = t;
            continue;
        }
        bool has_dot=0;
        if (rp_tok_is_keyword(self,self->st_.prev_token,RUST_KW_Return)) {
            has_dot = rp_eat_noexpect(self,RUST_TOK_Dot);if(self->failed)return NULL;
        } else if (self->st_.token.kind == RUST_TOK_RArrow && rp_may_recover(self)) {
            rp_bump(self);if(self->failed)return NULL;
            rp_emit(self,SV_LIT("`->` is not valid syntax for field accesses and method calls"),self->st_.prev_token.span);
            has_dot = true;
        } else {
            has_dot = rp_eat(self,EXP(Dot));if(self->failed)return NULL;
        }
        if (has_dot) {
            e = rp_parse_dot_suffix_expr(self,lo,e);if(self->failed)return NULL;
            continue;
        }
        if (rp_expr_is_complete(self,e)) break;
        if (self->st_.token.kind == RUST_TOK_OpenParen)
            {e = rp_parse_expr_fn_call(self,lo,e);if(self->failed)return NULL;}
        else if (self->st_.token.kind == RUST_TOK_OpenBracket)
            {e = rp_parse_expr_index(self,lo,e);if(self->failed)return NULL;}
        else
            break;
    }
    if (!(!attrs.len)) {
        for(size_t item1=0;item1<e->attrs.len;++item1){Attribute *a=&e->attrs.items[item1];arena_push(self->arena_,&attrs,((*a)));}
        e->attrs = attrs;
    }
    return e;
}
Expr * rp_parse_expr_dot_or_call_with(Parser *self,AttrVec attrs,Expr * e,Span lo){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return NULL;}++self->depth_;Expr * value=rp_parse_expr_dot_or_call_with_inner(self,attrs,e,lo);--self->depth_;return value;}
Expr * rp_parse_dot_suffix_expr(Parser *self,Span lo,Expr * base){
    if (self->st_.token.kind == RUST_TOK_Ident) return rp_parse_dot_suffix(self,base,lo);
    if (self->st_.token.kind == RUST_TOK_Literal && self->st_.token.lit == RUST_LIT_Integer) {
        Span ident_span=self->st_.token.span;
        StrView sym = self->st_.token.sym, suffix = self->st_.token.suffix;
        rp_bump(self);if(self->failed)return NULL;
        return rp_mk_expr_tuple_field_access(self,lo,ident_span,base,sym,suffix);
    }
    if (self->st_.token.kind == RUST_TOK_Literal && self->st_.token.lit == RUST_LIT_Float) {
        StrView suffix=self->st_.token.suffix;
        DestructuredFloat df=rp_break_up_float(self,self->st_.token.sym,self->st_.token.span);
        switch (df.kind) {
        case DestructuredFloat_Single: {
            Span ident_span=self->st_.token.span;
            rp_bump(self);if(self->failed)return NULL;
            return rp_mk_expr_tuple_field_access(self,lo,ident_span,base,df.sym1,suffix);
        }
        case DestructuredFloat_TrailingDot: {
            Token id=(Token)INIT_Token;
            id.kind = RUST_TOK_Ident;
            id.sym=df.sym1;
            id.kw = rust_lex_kw_lookup(df.sym1.ptr,df.sym1.len);
            id.span = df.span1;
            self->st_.token = id;
            Token dot=(Token)INIT_Token;
            dot.kind = RUST_TOK_Dot;
            dot.span = df.dot_span;
            rp_bump_with(self,dot,self->st_.token_spacing);
            return rp_mk_expr_tuple_field_access(self,lo,df.span1,base,df.sym1,SV_LIT(""));
        }
        case DestructuredFloat_MiddleDot: {
            Token next2=(Token)INIT_Token;
            next2.kind = RUST_TOK_Ident;
            next2.sym=df.sym2;
            next2.kw = rust_lex_kw_lookup(df.sym2.ptr,df.sym2.len);
            next2.span = df.span2;
            rp_bump_with(self,next2,self->st_.token_spacing);
            rp_bump(self);if(self->failed)return NULL;
            Expr * base1=rp_mk_expr_tuple_field_access(self,lo,df.span1,base,df.sym1,SV_LIT(""));
            return rp_mk_expr_tuple_field_access(self,lo,df.span2,base1,df.sym2,suffix);
        }
        case DestructuredFloat_Error: return base;
        }
        return base;
    }
    rp_error_unexpected_after_dot(self);
    return base;
}
void rp_error_unexpected_after_dot(Parser *self){
    StrView actual=rp_token_descr(self,self->st_.token);
    Span span=self->st_.token.span;
    if (self->st_.token.kind == RUST_TOK_Eof && self->subparser_name_ != NULL && span.hi < self->src_.len) {
        size_t len=0;
        rust_decode_utf8(self->src_,span.hi,&len);
        actual=rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`"),sv_sub(self->src_,span.hi,len)),SV_LIT("`"));
        span = span_shrink_to_hi(span);
    }
    rp_emit(self,rust_concat(self->arena_,SV_LIT("unexpected token: "),actual),span);
}
static bool rp_break_up_float_P(Parser *self,CompVec *capture_comps,size_t i,char c){(void)self; return i < capture_comps->len && !capture_comps->items[i].ident && capture_comps->items[i].punct == c; }
static bool rp_break_up_float_PM(Parser *self,CompVec *capture_comps,size_t i){ return rp_break_up_float_P(self,capture_comps,i,'+') || rp_break_up_float_P(self,capture_comps,i,'-'); }
static bool rp_break_up_float_I(Parser *self,CompVec *capture_comps,size_t i){(void)self; return i < capture_comps->len && capture_comps->items[i].ident; }
DestructuredFloat rp_break_up_float(Parser *self,StrView float_str,Span span){
    ;
    CompVec comps=(CompVec){0};
    size_t start=0;
    bool in_ident=false;
    for (size_t i=0; i < float_str.len; ++i) {
        char c=float_str.ptr[i];
        bool alnum=c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (alnum) {
            if (!in_ident) {
                start = i;
                in_ident = true;
            }
        } else if (c == '.' || c == '+' || c == '-') {
            if (in_ident) arena_push(self->arena_,&comps,((Comp){true, sv_sub(float_str,start,i - start), 0}));
            in_ident = false;
            arena_push(self->arena_,&comps,((Comp){false, SV_LIT(""), c}));
        } else {
            rp_error_unexpected_after_dot(self);
            return (DestructuredFloat)INIT_DestructuredFloat;
        }
    }
    if (in_ident) arena_push(self->arena_,&comps,((Comp){true, sv_sub(float_str,start,SV_NPOS), 0}));
    bool can_take_span_apart=sv_eq(rp_text(self,span),float_str);
    DestructuredFloat d=(DestructuredFloat)INIT_DestructuredFloat;
    
    
    
    size_t n=comps.len;
    if (n == 1 && rp_break_up_float_I(self,&comps,0)) {
        d.kind = DestructuredFloat_Single;
        d.sym1=comps.items[0].text;
        d.span1 = span;
        return d;
    }
    if (n == 2 && rp_break_up_float_I(self,&comps,0) && rp_break_up_float_P(self,&comps,1,'.')) {
        d.kind = DestructuredFloat_TrailingDot;
        d.sym1=comps.items[0].text;
        if (can_take_span_apart) {
            d.span1 = span_with_hi(span,span.lo + ((uint32_t)comps.items[0].text.len));
            d.dot_span = span_with_lo(span,d.span1.hi);
        } else {
            d.span1 = d.dot_span = span;
        }
        return d;
    }
    if (n == 3 && rp_break_up_float_I(self,&comps,0) && rp_break_up_float_P(self,&comps,1,'.') && rp_break_up_float_I(self,&comps,2)) {
        d.kind = DestructuredFloat_MiddleDot;
        d.sym1=comps.items[0].text;
        d.sym2=comps.items[2].text;
        if (can_take_span_apart) {
            d.span1 = span_with_hi(span,span.lo + ((uint32_t)comps.items[0].text.len));
            d.dot_span = (Span){d.span1.hi,d.span1.hi + 1};
            d.span2 = span_with_lo(span,d.dot_span.hi);
        } else {
            d.span1 = d.dot_span = d.span2 = span;
        }
        return d;
    }
    if ((n == 2 && rp_break_up_float_I(self,&comps,0) && rp_break_up_float_PM(self,&comps,1)) || (n == 3 && rp_break_up_float_I(self,&comps,0) && rp_break_up_float_PM(self,&comps,1) && rp_break_up_float_I(self,&comps,2)) ||
        (n == 4 && rp_break_up_float_I(self,&comps,0) && rp_break_up_float_P(self,&comps,1,'.') && rp_break_up_float_I(self,&comps,2) && rp_break_up_float_PM(self,&comps,3)) || (n == 5 && rp_break_up_float_I(self,&comps,0) && rp_break_up_float_P(self,&comps,1,'.') && rp_break_up_float_I(self,&comps,2) && rp_break_up_float_PM(self,&comps,3) && rp_break_up_float_I(self,&comps,4))) {
        rp_error_unexpected_after_dot(self);
        return (DestructuredFloat)INIT_DestructuredFloat;
    }
    // rustc panics on anything else; the lexer never produces it.
    rp_error_unexpected_after_dot(self);
    return (DestructuredFloat)INIT_DestructuredFloat;
}
static void rp_parse_floating_field_access_ins(Parser *self,IdentVec *capture_fields,size_t *capture_start_idx,Ident id){(void)self; {size_t pos=*capture_start_idx;arena_push(self->arena_,&(*capture_fields),(id));memmove((*capture_fields).items+pos+1,(*capture_fields).items+pos,((*capture_fields).len-pos-1)*sizeof(*(*capture_fields).items));(*capture_fields).items[pos]=id;} }
IdentVec rp_parse_floating_field_access(Parser *self){
    IdentVec fields=(IdentVec){0};
    OptSpan trailing_dot=(OptSpan){0};
    while (true) {
        Expr * expr=rp_parse_expr(self);if(self->failed)return (IdentVec){0};
        const Expr * current=expr;
        size_t start_idx=fields.len;
        
        while (true) {
            if (current->kind == RUST_AST_EXPR_Field) {
                rp_parse_floating_field_access_ins(self,&fields,&start_idx,current->ident);
                trailing_dot = (OptSpan){0};
                current = current->lhs;
            } else if (current->kind == RUST_AST_EXPR_Index) {
                rp_emit(self,SV_LIT("array indexing not supported in offset_of"),current->op_span);
                current = current->lhs;
            } else if (current->kind == RUST_AST_EXPR_Lit &&
                       (current->lit.kind == RUST_LIT_Float || current->lit.kind == RUST_LIT_Integer)) {
                StrView symbol=current->lit.symbol;
                if (!(!current->lit.suffix.len)) rp_emit(self,SV_LIT("suffixes on a tuple index are invalid"),current->span);
                DestructuredFloat df=rp_break_up_float(self,symbol,current->span);
                Ident id=(Ident){0};
                switch (df.kind) {
                case DestructuredFloat_Single:
                    trailing_dot = (OptSpan){0};
                    id.name=df.sym1;
                    id.span = df.span1;
                    rp_parse_floating_field_access_ins(self,&fields,&start_idx,id);
                    break;
                case DestructuredFloat_TrailingDot:
                    trailing_dot = (OptSpan){true,df.dot_span};
                    id.name=df.sym1;
                    id.span = df.span1;
                    rp_parse_floating_field_access_ins(self,&fields,&start_idx,id);
                    break;
                case DestructuredFloat_MiddleDot: {
                    trailing_dot = (OptSpan){0};
                    Ident id2=(Ident){0};
                    id2.name=df.sym2;
                    id2.span = df.span2;
                    rp_parse_floating_field_access_ins(self,&fields,&start_idx,id2);
                    id.name=df.sym1;
                    id.span = df.span1;
                    rp_parse_floating_field_access_ins(self,&fields,&start_idx,id);
                    break;
                }
                case DestructuredFloat_Error:
                    trailing_dot = (OptSpan){0};
                    id.name=symbol;
                    id.span = self->st_.prev_token.span;
                    rp_parse_floating_field_access_ins(self,&fields,&start_idx,id);
                    break;
                }
                break;
            } else if (current->kind == RUST_AST_EXPR_Path && current->qself == NULL) {
                if (current->path->segments.len == 1 && current->path->segments.items[0].args == NULL) {
                    trailing_dot = (OptSpan){0};
                    rp_parse_floating_field_access_ins(self,&fields,&start_idx,current->path->segments.items[0].ident);
                } else {
                    rp_emit(self,SV_LIT("offset_of expects dot-separated field and variant names"),current->span);
                }
                break;
            } else {
                rp_emit(self,SV_LIT("offset_of expects dot-separated field and variant names"),current->span);
                break;
            }
        }
        if (self->st_.token.kind == RUST_TOK_CloseParen || self->st_.token.kind == RUST_TOK_CloseBrace || self->st_.token.kind == RUST_TOK_CloseBracket ||
            self->st_.token.kind == RUST_TOK_Comma) {
            break;
        } else if (!trailing_dot.has) {
            rp_emit(self,SV_LIT("offset_of expects dot-separated field and variant names"),self->st_.token.span);
            break;
        }
    }
    if (trailing_dot.has) rp_emit(self,SV_LIT("offset_of expects dot-separated field and variant names"),trailing_dot.span);
    return fields;
}
Expr * rp_mk_expr_tuple_field_access(Parser *self,Span lo,Span ident_span,Expr * base,StrView field,StrView suffix){
    if (!(!suffix.len)) rp_emit(self,SV_LIT("suffixes on a tuple index are invalid"),ident_span);
    Expr * e=rp_mk_expr(self,span_to(lo,ident_span),RUST_AST_EXPR_Field);
    e->lhs = base;
    e->ident.name=field;
    e->ident.span = ident_span;
    return e;
}
Expr * rp_parse_expr_fn_call(Parser *self,Span lo,Expr * fun){
    bool have_snapshot=self->st_.token.kind == RUST_TOK_OpenParen;
    ParserState snapshot=(ParserState)INIT_ParserState;
    if (have_snapshot) snapshot = rp_create_snapshot_for_diagnostic(self);
    {{
        ExprPtrVec args=rp_parse_expr_paren_seq(self);if(self->failed)goto recover_1;
        Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Call);
        e->lhs = fun;
        e->exprs = args;
        return e;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
        // maybe_recover_struct_lit_bad_delims
        if (rp_may_recover(self) && have_snapshot && fun->kind == RUST_AST_EXPR_Path && fun->qself == NULL) {
            ParserState after=rp_create_snapshot_for_diagnostic(self);
            rp_restore_snapshot(self,snapshot);
            rp_bump(self);if(self->failed)return NULL;  // `(`
            bool ok=false;
            StructFields sf=(StructFields){0};
            {{
                sf = rp_parse_struct_fields(self,fun->path,false,EXP(CloseParen));if(self->failed)goto recover_2;
                ok = true;
            }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
            }done_2:;}
            {bool condition_1=(ok && rp_eat(self,EXP(CloseParen)));if(self->failed)return NULL;if (condition_1) {
                Span close_paren=self->st_.prev_token.span;
                Span span=span_to(lo,close_paren);
                size_t non_shorthand=0;
                for(size_t item3=0;item3<sf.fields.len;++item3){ExprField f=sf.fields.items[item3];if (!f.is_shorthand) ++non_shorthand;}
                if (non_shorthand > 0 && sv_eq(rp_text(self,close_paren),SV_LIT(")")))
                    rp_emit(self,SV_LIT("invalid `struct` delimiters or `fn` call arguments"),span);
                else
                    rp_emit_err(self,err);
                return rp_mk_expr_err(self,span);
            }}
            rp_restore_snapshot(self,after);
        }
        return rp_recover_seq_parse_error(self,EXP(OpenParen),EXP(CloseParen),lo,err);
    }done_1:;}
    return NULL;
}
Expr * rp_parse_expr_index(Parser *self,Span lo,Expr * base){
    Span prev_span=self->st_.prev_token.span;
    Span open_delim_span=self->st_.token.span;
    rp_bump(self);if(self->failed)return NULL;  // `[`
    Expr * index=rp_parse_expr(self);if(self->failed)return NULL;
    rp_suggest_missing_semicolon_before_array(self,prev_span,open_delim_span);if(self->failed)return NULL;
    rp_expect(self,EXP(CloseBracket));if(self->failed)return NULL;
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Index);
    e->lhs = base;
    e->rhs = index;
    e->op_span = span_to(open_delim_span,self->st_.prev_token.span);
    return e;
}
Expr * rp_parse_dot_suffix(Parser *self,Expr * self_arg,Span lo){
    {bool condition_1=(self->edition_ >= RUST_EDITION_E2018 && rp_eat_keyword(self,KW(Await)));if(self->failed)return NULL;if (condition_1) return rp_mk_await_expr(self,self_arg,lo);}
    {bool condition_2=(rp_eat_keyword(self,KW(Use)));if(self->failed)return NULL;if (condition_2) return rp_mk_use_expr(self,self_arg,lo);}
    {bool condition_3=(rp_eat_keyword(self,KW(Match)));if(self->failed)return NULL;if (condition_3) {
        Span match_span=self->st_.prev_token.span;
        return rp_parse_match_block(self,lo,match_span,self_arg,MatchKind_Postfix);
    }}
    {bool condition_4=(rp_eat_keyword(self,KW(Yield)));if(self->failed)return NULL;if (condition_4) {
        Span yield_span=self->st_.prev_token.span;
        Expr * e=rp_mk_expr(self,span_to(lo,yield_span),RUST_AST_EXPR_Yield);
        e->yield_kind = YieldKind_Postfix;
        e->lhs = self_arg;
        return e;
    }}
    Span fn_span_lo=self->st_.token.span;
    PathSegment seg=rp_parse_path_segment(self,PathStyle_Expr,NULL);if(self->failed)return NULL;
    rp_check_trailing_angle_brackets(self,seg,(ExpTokList){(ExpTok[]){EXP(OpenParen)},1});if(self->failed)return NULL;
    rp_check_turbofish_missing_angle_brackets(self,&seg);if(self->failed)return NULL;
    if (rp_check(self,EXP(OpenParen))) {
        ExprPtrVec args=rp_parse_expr_paren_seq(self);if(self->failed)return NULL;
        Span fn_span=span_to(fn_span_lo,self->st_.prev_token.span);
        Span span=span_to(lo,self->st_.prev_token.span);
        Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_MethodCall);
        e->seg = seg;
        e->lhs = self_arg;
        e->exprs = args;
        e->method_span = fn_span;
        return e;
    }
    Span span=span_to(lo,self->st_.prev_token.span);
    // FieldExpressionWithGeneric is stashed (StashKey::GenericInFieldExpr):
    // nothing steals it during parsing, so it is reported late.
    if (seg.args != NULL) arena_push(self->arena_,&self->late_,((PErr){.msg=SV_LIT("field expressions cannot have generic arguments"),.span=seg.args->span}));
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Field);
    e->lhs = self_arg;
    e->ident = seg.ident;
    return e;
}
static Expr * rp_parse_expr_bottom_part(Parser *self,Restrictions *capture_restrictions){
        Span lo=self->st_.token.span;
        if (self->st_.token.kind == RUST_TOK_Literal) return rp_parse_expr_lit(self);
        if (rp_check(self,EXP(OpenParen))) return rp_parse_expr_tuple_parens(self,(*capture_restrictions));
        if (rp_check(self,EXP(OpenBrace))) {
            {Expr * e=rp_maybe_recover_bad_struct_literal_path(self,false);if(self->failed)return NULL;if (e) return e;}
            return rp_parse_expr_block(self,(MaybeLabel){0},lo,BlockCheckMode_Default);
        }
        if (rp_check(self,EXP(Or)) || rp_check(self,EXP(OrOr))) return rp_parse_expr_closure(self);
        if (rp_check(self,EXP(OpenBracket))) return rp_parse_expr_array_or_repeat(self,EXP(CloseBracket));
        if (rp_is_builtin(self)) return rp_parse_expr_builtin(self);
        if (rp_check_path(self)) return rp_parse_expr_path_start(self);
        if (rp_check_keyword(self,KW(Move)) || rp_check_keyword(self,KW(Use)) || rp_check_keyword(self,KW(Static)) || rp_check_const_closure(self))
            return rp_parse_expr_closure(self);
        {bool condition_1=(rp_eat_keyword(self,KW(If)));if(self->failed)return NULL;if (condition_1) return rp_parse_expr_if(self);}
        if (rp_check_keyword(self,KW(For))) {
            if (rp_choose_generics_over_qpath(self,1)) return rp_parse_expr_closure(self);
            rp_eat_keyword(self,KW(For));if(self->failed)return NULL;
            return rp_parse_expr_for(self,(MaybeLabel){0},lo);
        }
        {bool condition_2=(rp_eat_keyword(self,KW(While)));if(self->failed)return NULL;if (condition_2) return rp_parse_expr_while(self,(MaybeLabel){0},lo);}
        {MaybeLabel label=rp_eat_label(self);if(self->failed)return NULL;if (label.has) return rp_parse_expr_labeled(self,label.value,true);}
        {bool condition_3=(rp_eat_keyword(self,KW(Loop)));if(self->failed)return NULL;if (condition_3) return rp_parse_expr_loop(self,(MaybeLabel){0},lo);}
        {bool condition_4=(rp_eat_keyword(self,KW(Match)));if(self->failed)return NULL;if (condition_4) return rp_parse_expr_match(self);}
        {bool condition_5=(rp_eat_keyword(self,KW(Unsafe)));if(self->failed)return NULL;if (condition_5) return rp_parse_expr_block(self,(MaybeLabel){0},lo,BlockCheckMode_Unsafe);}
        if (rp_check_inline_const(self,0)) return rp_parse_const_block(self,lo,false);
        if (rp_may_recover(self) && rp_is_do_catch_block(self)) return rp_recover_do_catch(self);
        if (rp_is_try_block(self)) {
            rp_expect_keyword(self,KW(Try));if(self->failed)return NULL;
            return rp_parse_try_block(self,lo);
        }
        {bool condition_6=(rp_eat_keyword(self,KW(Return)));if(self->failed)return NULL;if (condition_6) return rp_parse_expr_return(self);}
        {bool condition_7=(rp_eat_keyword(self,KW(Continue)));if(self->failed)return NULL;if (condition_7) return rp_parse_expr_continue(self,lo);}
        {bool condition_8=(rp_eat_keyword(self,KW(Break)));if(self->failed)return NULL;if (condition_8) return rp_parse_expr_break(self);}
        {bool condition_9=(rp_eat_keyword(self,KW(Yield)));if(self->failed)return NULL;if (condition_9) return rp_parse_expr_yield(self);}
        if (rp_is_do_yeet(self)) return rp_parse_expr_yeet(self);
        {bool condition_10=(rp_eat_keyword(self,KW(Become)));if(self->failed)return NULL;if (condition_10) return rp_parse_expr_become(self);}
        if (rp_check_keyword(self,KW(Let))) return rp_parse_expr_let(self,(*capture_restrictions));
        {bool condition_11=(rp_eat_keyword(self,KW(Underscore)));if(self->failed)return NULL;if (condition_11) {
            {Expr * e=rp_maybe_recover_bad_struct_literal_path(self,true);if(self->failed)return NULL;if (e) return e;}
            return rp_mk_expr(self,self->st_.prev_token.span,RUST_AST_EXPR_Underscore);
        }}
        if (self->edition_ >= RUST_EDITION_E2018) {
            bool at_async=rp_check_keyword(self,KW(Async));
            if (self->edition_ >= RUST_EDITION_E2024 && rp_is_gen_block(self,RUST_KW_Gen,at_async ? 1 : 0)) return rp_parse_gen_block(self);
            if (rp_is_gen_block(self,RUST_KW_Async,0)) return rp_parse_gen_block(self);
            if (at_async) return rp_parse_expr_closure(self);
            {bool condition_12=(rp_eat_keyword_noexpect(self,RUST_KW_Await));if(self->failed)return NULL;if (condition_12) return rp_recover_incorrect_await_syntax(self,lo);}
            return rp_parse_expr_lit(self);
        }
        return rp_parse_expr_lit(self);
    }
static Expr * rp_parse_expr_bottom_part_restricted(Parser *self,Restrictions mode,Restrictions *capture_restrictions){Restrictions saved=self->st_.restrictions;self->st_.restrictions=mode;Expr * result=rp_parse_expr_bottom_part(self,capture_restrictions);self->st_.restrictions=saved;return result;}
static Expr * rp_parse_expr_bottom_inner(Parser *self){
    
    // maybe_recover_from_interpolated_ty_qpath! and the metavariable cases
    // only apply inside macro expansion.
    Restrictions restrictions=self->st_.restrictions;
    return rp_parse_expr_bottom_part_restricted(self,res_minus(restrictions,R_ALLOW_LET),&restrictions);
}
Expr * rp_parse_expr_bottom(Parser *self){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return NULL;}++self->depth_;Expr * value=rp_parse_expr_bottom_inner(self);--self->depth_;return value;}
Expr * rp_parse_expr_lit(Parser *self){
    Span lo=self->st_.token.span;
    Lit lit=(Lit)INIT_Lit;
    {bool condition_1=(rp_parse_opt_token_lit(self,&lit));if(self->failed)return NULL;if (condition_1) {
        Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Lit);
        e->lit = lit;
        return rp_maybe_recover_from_bad_qpath(self,e);
    }}
    return rp_try_macro_suggestion(self);
}
static Expr * rp_parse_expr_tuple_parens_part(Parser *self,Restrictions *capture_restrictions){ return rp_parse_expr_catch_underscore(self,((Restrictions)(*capture_restrictions) & R_ALLOW_LET)); }
typedef struct {Restrictions *restrictions;} rp_parse_expr_tuple_parens_part_data;
static void rp_parse_expr_tuple_parens_part_read(Parser *self,void *data,void *out){rp_parse_expr_tuple_parens_part_data *ctx=data;*(Expr * *)out=rp_parse_expr_tuple_parens_part(self,ctx->restrictions);if(self->failed)return ;}
static ExprPtrVec rp_parse_expr_tuple_parens_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){ExprPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_expr_tuple_parens_part_read,sizeof(Expr *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (ExprPtrVec){0};list.cap=list.len;return list;}
Expr * rp_parse_expr_tuple_parens(Parser *self,Restrictions restrictions){
    Span lo=self->st_.token.span;
    rp_expect(self,EXP(OpenParen));if(self->failed)return NULL;
    ExprPtrVec es=(ExprPtrVec){0};
    Trailing trailing_comma=Trailing_No;
    {{
        es = rp_parse_expr_tuple_parens_part_list(self,&(rp_parse_expr_tuple_parens_part_data){&restrictions},(ExpTok){0},EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),&trailing_comma,NULL);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
        return rp_recover_seq_parse_error(self,EXP(OpenParen),EXP(CloseParen),lo,err);
    }done_1:;}
    Expr * e=NULL;
    if (es.len == 1 && trailing_comma == Trailing_No) {
        e = rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Paren);
        e->lhs = es.items[0];
    } else {
        e = rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Tup);
        e->exprs = es;
    }
    return rp_maybe_recover_from_bad_qpath(self,e);
}
static Expr * rp_parse_expr_array_or_repeat_part(Parser *self){ return rp_parse_expr(self); }
static void rp_parse_expr_array_or_repeat_part_read(Parser *self,void *data,void *out){(void)data;*(Expr * *)out=rp_parse_expr_array_or_repeat_part(self);if(self->failed)return ;}
static ExprPtrVec rp_parse_expr_array_or_repeat_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){ExprPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_expr_array_or_repeat_part_read,sizeof(Expr *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (ExprPtrVec){0};list.cap=list.len;return list;}
Expr * rp_parse_expr_array_or_repeat(Parser *self,ExpTok close){
    Span lo=self->st_.token.span;
    rp_bump(self);if(self->failed)return NULL;  // `[` or other open delim
    Expr * e=NULL;
    {bool condition_1=(rp_eat(self,close));if(self->failed)return NULL;if (condition_1) {
        e = rp_mk_expr(self,(Span){0},RUST_AST_EXPR_Array);
    } else {
        Expr * first_expr=rp_parse_expr(self);if(self->failed)return NULL;
        {bool condition_2=(rp_eat(self,EXP(Semi)));if(self->failed)return NULL;if (condition_2) {
            AnonConst count=rp_parse_expr_anon_const(self,true);if(self->failed)return NULL;
            rp_expect(self,close);if(self->failed)return NULL;
            e = rp_mk_expr(self,(Span){0},RUST_AST_EXPR_Repeat);
            e->lhs = first_expr;
            e->anon_const = count;
        } else {bool condition_3=(rp_eat(self,EXP(Comma)));if(self->failed)return NULL;if (condition_3) {
            ExprPtrVec exprs=rp_parse_expr_array_or_repeat_part_list(self,NULL,(ExpTok){0},close,(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return NULL;
            {size_t pos=0;arena_push(self->arena_,&exprs,(first_expr));memmove(exprs.items+pos+1,exprs.items+pos,(exprs.len-pos-1)*sizeof(*exprs.items));exprs.items[pos]=first_expr;}
            e = rp_mk_expr(self,(Span){0},RUST_AST_EXPR_Array);
            e->exprs = exprs;
        } else {
            rp_expect(self,close);if(self->failed)return NULL;
            e = rp_mk_expr(self,(Span){0},RUST_AST_EXPR_Array);
            arena_push(self->arena_,&e->exprs,(first_expr));
        }}}
    }}
    e->span = span_to(lo,self->st_.prev_token.span);
    return rp_maybe_recover_from_bad_qpath(self,e);
}
Expr * rp_parse_expr_path_start(Parser *self){
    QSelf * qself=NULL;
    Path * path=NULL;
    {bool condition_1=(rp_eat_lt(self));if(self->failed)return NULL;if (condition_1) {
        QSelfPtrPathPtrPair qp=rp_parse_qpath(self,PathStyle_Expr);if(self->failed)return NULL;
        qself = qp.first;
        path = qp.second;
    } else {
        path = rp_parse_path(self,PathStyle_Expr);if(self->failed)return NULL;
    }}
    Expr * e=NULL;
    {bool condition_2=(rp_eat(self,EXP(Bang)));if(self->failed)return NULL;if (condition_2) {
        if (qself != NULL) rp_emit(self,SV_LIT("macros cannot use qualified paths"),path->span);
        Span lo=path->span;
        MacCall * mac=rust_copy(self->arena_,&(MacCall){0},sizeof(MacCall));
        mac->path = path;
        mac->args = rp_parse_delim_args(self);if(self->failed)return NULL;
        e = rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_MacCall);
        e->mac = mac;
    } else {
        if (rp_check(self,EXP(OpenBrace))) {
            bool some=false;
            Expr * se=rp_maybe_parse_struct_expr(self,qself,path,&some);if(self->failed)return NULL;
            if (some) return se;
        }
        e = rp_mk_expr(self,path->span,RUST_AST_EXPR_Path);
        e->qself = qself;
        e->path = path;
    }}
    return rp_maybe_recover_from_bad_qpath(self,e);
}
static bool find_labeled_breaks_visit(const Expr * e){
        if (e == NULL) return false;
        if (e->kind == RUST_AST_EXPR_Break && e->has_label) return true;
        if (find_labeled_breaks_visit(e->lhs) || find_labeled_breaks_visit(e->rhs)) return true;
        for(size_t item1=0;item1<e->exprs.len;++item1){Expr * x=e->exprs.items[item1];if (find_labeled_breaks_visit(x)) return true;}
        if (e->block)
            for(size_t item2=0;item2<e->block->stmts.len;++item2){Stmt * s=e->block->stmts.items[item2];if (s->expr && find_labeled_breaks_visit(s->expr)) return true;}
        for(size_t item3=0;item3<e->arms.len;++item3){Arm a=e->arms.items[item3];if (find_labeled_breaks_visit(a.body) || (a.guard && find_labeled_breaks_visit(a.guard->cond))) return true;}
        if (e->closure && find_labeled_breaks_visit(e->closure->body)) return true;
        for(size_t item4=0;item4<e->struct_fields.len;++item4){ExprField f=e->struct_fields.items[item4];if (find_labeled_breaks_visit(f.expr)) return true;}
        if (e->anon_const.value && find_labeled_breaks_visit(e->anon_const.value)) return true;
        return false;
    }
Expr * rp_parse_expr_labeled(Parser *self,Label label_,bool consume_colon){
    Span lo=label_.ident.span;
    MaybeLabel label=(MaybeLabel){true,label_};
    bool ate_colon=rp_eat(self,EXP(Colon));if(self->failed)return NULL;
    Expr * expr=NULL;
    {bool condition_1=(rp_eat_keyword(self,KW(While)));if(self->failed)return NULL;if (condition_1) {
        expr = rp_parse_expr_while(self,label,lo);if(self->failed)return NULL;
    } else {bool condition_2=(rp_eat_keyword(self,KW(For)));if(self->failed)return NULL;if (condition_2) {
        expr = rp_parse_expr_for(self,label,lo);if(self->failed)return NULL;
    } else {bool condition_3=(rp_eat_keyword(self,KW(Loop)));if(self->failed)return NULL;if (condition_3) {
        expr = rp_parse_expr_loop(self,label,lo);if(self->failed)return NULL;
    } else if (rp_check_noexpect(self,RUST_TOK_OpenBrace)) {
        expr = rp_parse_expr_block(self,label,lo,BlockCheckMode_Default);if(self->failed)return NULL;
    } else if (!ate_colon && rp_may_recover(self) &&
               (self->st_.token.kind == RUST_TOK_CloseParen || self->st_.token.kind == RUST_TOK_CloseBrace || self->st_.token.kind == RUST_TOK_CloseBracket ||
                rp_tok_is_punct(self,self->st_.token)) &&
               could_be_unclosed_char_literal(label_.ident)) {
        expr = rp_recover_unclosed_char_expr(self,label_.ident,SV_LIT("expected `while`, `for`, `loop` or `{` after a label"),self->st_.token.span);
        consume_colon = false;
    } else if (!ate_colon && (rp_check_noexpect(self,RUST_TOK_Comma) || rp_check_noexpect(self,RUST_TOK_Gt))) {
        rp_emit(self,SV_LIT("expected `while`, `for`, `loop` or `{` after a label"),self->st_.token.span);
        consume_colon = false;
        expr = rp_mk_expr_err(self,lo);
    } else {
        Span err_span=self->st_.token.span;
        {{
            Expr * e=rp_parse_expr(self);if(self->failed)goto recover_1;
            Span span=e->span;
            if (find_labeled_breaks_visit(e)) {
                Stmt * stmt=rp_mk_stmt(self,span,RUST_AST_STMT_Expr);
                stmt->expr = e;
                StmtPtrVec stmts=(StmtPtrVec){rust_copy(self->arena_,(Stmt *[]){stmt},sizeof(Stmt *)*1),1,1};
                Block * blk=rp_mk_block(self,stmts,BlockCheckMode_Default,span);
                e = rp_mk_expr(self,span,RUST_AST_EXPR_Block);
                e->block = blk;
                e->has_label = true;
                e->label = label.value;
            }
            expr = e;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            rp_emit(self,SV_LIT("expected `while`, `for`, `loop` or `{` after a label"),err_span);
            {rp_raise(self,caught_1);return NULL;}
        }done_1:;}
        rp_emit(self,SV_LIT("expected `while`, `for`, `loop` or `{` after a label"),err_span);
    }}}}
    if (!ate_colon && consume_colon) rp_emit(self,SV_LIT("labeled expression must be followed by `:`"),expr->span);
    return expr;
}
Expr * rp_recover_unclosed_char_expr(Parser *self,Ident lifetime_ident,StrView err_msg,Span err_span){
    if (!rp_steal_late_error(self,lifetime_ident.span)) rp_emit(self,err_msg,err_span);
    Expr * e=rp_mk_expr(self,lifetime_ident.span,RUST_AST_EXPR_Lit);
    e->lit = rp_mk_token_lit_char(self,lifetime_ident);
    return e;
}
Lit rp_mk_token_lit_char(Parser *self,Ident lifetime_ident){(void)self;
    Lit l=(Lit)INIT_Lit;
    l.kind = RUST_LIT_Char;
    l.symbol=sv_sub(lifetime_ident.name,1,SV_NPOS);  // without_first_quote
    l.span = lifetime_ident.span;
    return l;
}
Expr * rp_recover_do_catch(Parser *self){
    Span lo=self->st_.token.span;
    rp_bump(self);if(self->failed)return NULL;  // `do`
    rp_bump(self);if(self->failed)return NULL;  // `catch`
    Span span=span_to(lo,self->st_.prev_token.span);
    rp_emit(self,SV_LIT("found removed `do catch` syntax"),span);
    return rp_parse_try_block(self,lo);
}
Expr * rp_parse_expr_opt(Parser *self){ return rp_tok_can_begin_expr(self,self->st_.token) ? rp_parse_expr(self) : NULL; }
Expr * rp_parse_expr_return(Parser *self){
    Span lo=self->st_.prev_token.span;
    Expr * inner=rp_parse_expr_opt(self);if(self->failed)return NULL;
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Ret);
    e->lhs = inner;
    return rp_maybe_recover_from_bad_qpath(self,e);
}
Expr * rp_parse_expr_yeet(Parser *self){
    Span lo=self->st_.token.span;
    rp_bump(self);if(self->failed)return NULL;  // `do`
    rp_bump(self);if(self->failed)return NULL;  // `yeet`
    Expr * inner=rp_parse_expr_opt(self);if(self->failed)return NULL;
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Yeet);
    e->lhs = inner;
    return rp_maybe_recover_from_bad_qpath(self,e);
}
Expr * rp_parse_expr_become(Parser *self){
    Span lo=self->st_.prev_token.span;
    Expr * inner=rp_parse_expr(self);if(self->failed)return NULL;
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Become);
    e->lhs = inner;
    return rp_maybe_recover_from_bad_qpath(self,e);
}
Expr * rp_parse_expr_break(Parser *self){
    Span lo=self->st_.prev_token.span;
    MaybeLabel label=rp_eat_label(self);if(self->failed)return NULL;
    Expr * kind_expr=NULL;
    if (self->st_.token.kind == RUST_TOK_Colon && label.has) {
        Label l=label.value;
        label.has=false;
        Expr * lexpr=rp_parse_expr_labeled(self,l,true);if(self->failed)return NULL;
        rp_emit(self,SV_LIT("parentheses are required around this expression to avoid confusion with a labeled break expression"),lexpr->span);
        kind_expr = lexpr;
    } else if (self->st_.token.kind != RUST_TOK_OpenBrace || !res_contains(self->st_.restrictions,R_NO_STRUCT_LITERAL)) {
        Expr * expr=rp_parse_expr_opt(self);if(self->failed)return NULL;
        if (expr != NULL) {
            // BREAK_WITH_LABEL_AND_LOOP is a lint: not reported by the parser.
            if (rp_may_recover(self) && expr->kind == RUST_AST_EXPR_Path && expr->qself == NULL &&
                expr->path->segments.len == 1 && expr->path->segments.items[0].args == NULL) {
                Ident ident=expr->path->segments.items[0].ident;
                {Expr * next=rp_parse_expr_opt(self);if(self->failed)return NULL;if (next) {
                    label=(MaybeLabel){true,rp_recover_ident_into_label(self,ident)};
                    expr = next;
                }}
            }
        }
        kind_expr = expr;
    }
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Break);
    if (label.has) {
        e->has_label = true;
        e->label = label.value;
    }
    e->lhs = kind_expr;
    return rp_maybe_recover_from_bad_qpath(self,e);
}
Expr * rp_parse_expr_continue(Parser *self,Span lo){
    MaybeLabel label=rp_eat_label(self);if(self->failed)return NULL;
    if (rp_may_recover(self) && !label.has && self->st_.token.kind == RUST_TOK_Ident) {
        Ident ident=rp_tok_ident(self,self->st_.token);
        rp_bump(self);if(self->failed)return NULL;
        label=(MaybeLabel){true,rp_recover_ident_into_label(self,ident)};
    }
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Continue);
    if (label.has) {
        e->has_label = true;
        e->label = label.value;
    }
    return e;
}
Expr * rp_parse_expr_yield(Parser *self){
    Span lo=self->st_.prev_token.span;
    Expr * inner=rp_parse_expr_opt(self);if(self->failed)return NULL;
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Yield);
    e->yield_kind = YieldKind_Prefix;
    e->lhs = inner;
    return rp_maybe_recover_from_bad_qpath(self,e);
}
static bool rp_parse_expr_builtin_part(Parser *self,Expr * *capture_result,Span lo,Ident ident){
        if (sv_eq(ident.name,SV_LIT("offset_of"))) {
            (*capture_result) = rp_parse_expr_offset_of(self,lo);if(self->failed)return false;
            return true;
        }
        if (sv_eq(ident.name,SV_LIT("type_ascribe"))) {
            (*capture_result) = rp_parse_expr_type_ascribe(self,lo);if(self->failed)return false;
            return true;
        }
        if (sv_eq(ident.name,SV_LIT("wrap_binder"))) {
            (*capture_result) = rp_parse_expr_unsafe_binder_cast(self,lo,UnsafeBinderCastKind_Wrap);if(self->failed)return false;
            return true;
        }
        if (sv_eq(ident.name,SV_LIT("unwrap_binder"))) {
            (*capture_result) = rp_parse_expr_unsafe_binder_cast(self,lo,UnsafeBinderCastKind_Unwrap);if(self->failed)return false;
            return true;
        }
        return false;
    }
static void rp_parse_expr_builtin_part_invoke(Parser *self,Expr * *capture_result){Span lo=self->st_.token.span;rp_bump(self);if(self->failed)return ;rp_bump(self);if(self->failed)return ;if(self->st_.token.kind!=RUST_TOK_Ident||self->st_.token.raw){rp_fail(self,SV_LIT("expected identifier after `builtin #`"),self->st_.token.span);return ;}Ident ident=rp_tok_ident(self,self->st_.token);rp_bump(self);if(self->failed)return ;rp_expect(self,EXP(OpenParen));if(self->failed)return ;bool known=rp_parse_expr_builtin_part(self,capture_result,lo,ident);if(self->failed)return ;if(!known){rp_fail(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("unknown `builtin #` construct `"),ident.name),SV_LIT("`")),span_to(lo,ident.span));return ;}rp_expect(self,EXP(CloseParen));if(self->failed)return ;}
Expr * rp_parse_expr_builtin(Parser *self){
    Expr * result=NULL;
    rp_parse_expr_builtin_part_invoke(self,&result);if(self->failed)return NULL;
    return result;
}
Expr * rp_parse_expr_offset_of(Parser *self,Span lo){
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
    Span span=span_to(lo,self->st_.token.span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_OffsetOf);
    e->ty = container;
    e->fields = fields;
    return e;
}
Expr * rp_parse_expr_type_ascribe(Parser *self,Span lo){
    Expr * expr=rp_parse_expr(self);if(self->failed)return NULL;
    rp_expect(self,EXP(Comma));if(self->failed)return NULL;
    Ty * ty=rp_parse_ty(self);if(self->failed)return NULL;
    Span span=span_to(lo,self->st_.token.span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Type);
    e->lhs = expr;
    e->ty = ty;
    return e;
}
Expr * rp_parse_expr_unsafe_binder_cast(Parser *self,Span lo,UnsafeBinderCastKind kind){
    Expr * expr=rp_parse_expr(self);if(self->failed)return NULL;
    Ty * ty=rp_eat(self,EXP(Comma)) ? rp_parse_ty(self) : NULL;if(self->failed)return NULL;
    Span span=span_to(lo,self->st_.token.span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_UnsafeBinderCast);
    e->binder_cast = kind;
    e->lhs = expr;
    e->ty = ty;
    return e;
}
bool rp_parse_str_lit(Parser *self,StrLit * out,Lit * non_str_lit,bool * had_lit){
    if (had_lit) (*had_lit) = false;
    Lit lit=(Lit)INIT_Lit;
    {bool condition_1=(!rp_parse_opt_meta_item_lit(self,&lit));if(self->failed)return false;if (condition_1) return false;}
    if (lit.kind == RUST_LIT_Str || lit.kind == RUST_LIT_StrRaw) {
        out->symbol=lit.symbol;
        out->suffix=lit.suffix;
        out->style = lit.kind == RUST_LIT_Str ? StrStyle_Cooked : StrStyle_Raw;
        out->n_hashes = lit.n_hashes;
        out->span = lit.span;
        return true;
    }
    if (had_lit) (*had_lit) = true;
    if (non_str_lit) (*non_str_lit) = lit;
    return false;
}
Lit rp_handle_missing_lit(Parser *self){
    Token tok=self->st_.token;
    StrView msg=rust_concat(self->arena_,SV_LIT("unexpected token: "),rp_token_descr(self,tok));
    if (self->st_.token.kind == RUST_TOK_Lifetime && !self->st_.token.raw && could_be_unclosed_char_literal(rp_tok_ident(self,self->st_.token))) {
        Lifetime lt=rp_expect_lifetime(self);if(self->failed)return (Lit){0};
        if (!rp_steal_late_error(self,lt.ident.span)) rp_emit(self,msg,tok.span);
        return rp_mk_token_lit_char(self,lt.ident);
    }
    rp_fail(self,msg,tok.span);return (Lit){0};
}
Lit rp_parse_token_lit(Parser *self){
    Lit lit=(Lit)INIT_Lit;
    {bool condition_1=(rp_parse_opt_token_lit(self,&lit));if(self->failed)return (Lit){0};if (condition_1) return lit;}
    return rp_handle_missing_lit(self);
}
Lit rp_parse_meta_item_lit(Parser *self){
    Lit lit=(Lit)INIT_Lit;
    {bool condition_1=(rp_parse_opt_meta_item_lit(self,&lit));if(self->failed)return (Lit){0};if (condition_1) return lit;}
    return rp_handle_missing_lit(self);
}
void rp_recover_after_dot(Parser *self){
    if (self->st_.token.kind != RUST_TOK_Dot) return;
    Token next=rp_look_ahead_tok(self,1);
    if (next.kind == RUST_TOK_Literal && next.lit == RUST_LIT_Integer &&
        ((!next.suffix.len) || sv_eq(next.suffix,SV_LIT("f32")) || sv_eq(next.suffix,SV_LIT("f64"))) && self->st_.token.span.hi == next.span.lo) {
        bool all=true;
        for(size_t item1=0;item1<next.sym.len;++item1){char c=next.sym.ptr[item1];if (!((c >= '0' && c <= '9') || c == '_')) all = false;}
        if (!all) return;
        Token recovered=next;
        
        recovered.lit = RUST_LIT_Float;
        recovered.sym=rust_concat(self->arena_,SV_LIT("0."),next.sym);
        recovered.span = span_to(self->st_.token.span,next.span);
        rp_emit(self,SV_LIT("float literals must have an integer part"),recovered.span);
        rp_bump(self);if(self->failed)return ;
        self->st_.token = recovered;
    }
}
bool rp_eat_token_lit(Parser *self,Lit * out){
    if (self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && rp_tok_is_bool_lit(self,self->st_.token)) {
        (*out) = (Lit)INIT_Lit;
        out->kind = RUST_LIT_Bool;
        out->symbol=self->st_.token.sym;
        out->span = self->st_.token.span;
        rp_bump(self);if(self->failed)return false;
        return true;
    }
    if (self->st_.token.kind == RUST_TOK_Literal) {
        (*out) = lit_from_token(self->st_.token);
        rp_bump(self);if(self->failed)return false;
        return true;
    }
    return false;
}
bool rp_parse_opt_token_lit(Parser *self,Lit * out){
    rp_recover_after_dot(self);if(self->failed)return false;
    Span span=self->st_.token.span;
    {bool condition_1=(!rp_eat_token_lit(self,out));if(self->failed)return false;if (condition_1) return false;}
    out->span = span;
    return true;
}
bool rp_parse_opt_meta_item_lit(Parser *self,Lit * out){
    rp_recover_after_dot(self);if(self->failed)return false;
    Span span=self->st_.token.span;
    {bool condition_1=(!rp_eat_token_lit(self,out));if(self->failed)return false;if (condition_1) return false;}
    out->span = span;
    {MaybeStrView err=meta_lit_error(self,*out);if (err.has) {
        rp_emit(self,err.value,span);
        out->kind = RUST_LIT_Err;
    }}
    return true;
}
Expr * rp_parse_literal_maybe_minus(Parser *self){
    Span lo=self->st_.token.span;
    bool minus_present=rp_eat(self,EXP(Minus));if(self->failed)return NULL;
    Lit lit=rp_parse_token_lit(self);if(self->failed)return NULL;
    Expr * expr=rp_mk_expr(self,lit.span,RUST_AST_EXPR_Lit);
    expr->lit = lit;
    if (minus_present) {
        Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Unary);
        e->unop = RUST_AST_UN_Neg;
        e->lhs = expr;
        return e;
    }
    return expr;
}
bool rp_is_array_like_block(Parser *self){
    return self->st_.token.kind == RUST_TOK_OpenBrace &&
           (rp_look_ahead_tok(self,1).kind == RUST_TOK_Ident || rp_look_ahead_tok(self,1).kind == RUST_TOK_Literal) &&
           rp_look_ahead_tok(self,2).kind == RUST_TOK_Comma && rp_tok_can_begin_expr(self,rp_look_ahead_tok(self,3));
}
Expr * rp_maybe_suggest_brackets_instead_of_braces(Parser *self,Span unused0){(void)unused0;
    ParserState before=rp_create_snapshot_for_diagnostic(self);
    {{
        Expr * arr=rp_parse_expr_array_or_repeat(self,EXP(CloseBrace));if(self->failed)goto recover_1;
        rp_emit(self,SV_LIT("this is a block expression, not an array"),arr->span);
        return rp_mk_expr_err(self,arr->span);
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,before);
        return NULL;
    }done_1:;}
    return NULL;
}
static Expr * rp_suggest_missing_semicolon_before_array_part(Parser *self){ return rp_parse_expr(self); }
static void rp_suggest_missing_semicolon_before_array_part_read(Parser *self,void *data,void *out){(void)data;*(Expr * *)out=rp_suggest_missing_semicolon_before_array_part(self);if(self->failed)return ;}
static ExprPtrVec rp_suggest_missing_semicolon_before_array_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){ExprPtrVec list={0};list.items=rp_sequence(self,data,rp_suggest_missing_semicolon_before_array_part_read,sizeof(Expr *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (ExprPtrVec){0};list.cap=list.len;return list;}
void rp_suggest_missing_semicolon_before_array(Parser *self,Span prev_span,Span open_delim_span){
    if (!rp_may_recover(self)) return;
    if (self->st_.token.kind == RUST_TOK_Comma) {
        if (!rp_is_multiline(self,span_until(prev_span,self->st_.token.span))) return;
        ParserState before=rp_create_snapshot_for_diagnostic(self);
        rp_bump(self);if(self->failed)return ;
        bool found=false;
        {{
            rp_suggest_missing_semicolon_before_array_part_list(self,NULL,(ExpTok){0},(ExpTok){0},(ExpTokList){(ExpTok[]){EXP(CloseBracket)},1},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)goto recover_1;
            found = sv_eq(rp_text(self,self->st_.token.span),SV_LIT("]"));
        }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        }done_1:;}
        rp_restore_snapshot(self,before);
        if (found) {rp_fail(self,SV_LIT("expected `;`, found `[`"),open_delim_span);return ;}
    }
}
Expr * rp_parse_expr_block(Parser *self,MaybeLabel opt_label,Span lo,BlockCheckMode blk_mode){
    if (rp_may_recover(self) && rp_is_array_like_block(self)) {
        {Expr * arr=rp_maybe_suggest_brackets_instead_of_braces(self,lo);if(self->failed)return NULL;if (arr) return arr;}
    }
    AttrVecBlockPtrPair r=rp_parse_block_common(self,lo,blk_mode,(OptSpan){0});if(self->failed)return NULL;
    Expr * e=rp_mk_expr_with_attrs(self,r.second->span,RUST_AST_EXPR_Block,r.first);
    e->block = r.second;
    if (opt_label.has) {
        e->has_label = true;
        e->label = opt_label.value;
    }
    return e;
}
Expr * rp_parse_simple_block(Parser *self){
    Block * blk=rp_parse_block(self);if(self->failed)return NULL;
    Expr * e=rp_mk_expr(self,blk->span,RUST_AST_EXPR_Block);
    e->block = blk;
    return e;
}
bool rp_enclosing_delim_is_paren(Parser *self){
    // token_cursor.stack.last().curr() is a parenthesized group.
    uint32_t i=rp_cur_index(self);
    while (i > self->tok_lo_) {
        --i;
        Tok k=self->toks_[i].kind;
        if (k == RUST_TOK_CloseParen || k == RUST_TOK_CloseBrace || k == RUST_TOK_CloseBracket) {
            uint32_t p=self->partner_[i];
            if (p == UINT32_MAX || p >= i) return false;
            i = p;
            continue;
        }
        if (k == RUST_TOK_OpenParen) return true;
        if (k == RUST_TOK_OpenBrace || k == RUST_TOK_OpenBracket) return false;
    }
    return false;
}
Expr * rp_parse_expr_closure(Parser *self){
    Span lo=self->st_.token.span;
    Token before=self->st_.prev_token;
    ClosureBinder binder=(ClosureBinder){0};
    if (rp_check_keyword(self,KW(For))) {
        Span blo=self->st_.token.span;
        GenericParamPtrVecOptSpanPair hb=rp_parse_higher_ranked_binder(self);if(self->failed)return NULL;
        binder.present = true;
        binder.span = span_to(blo,self->st_.prev_token.span);
        binder.generic_params = hb.first;
    }
    Constness constness=rp_parse_closure_constness(self);if(self->failed)return NULL;
    Movability movability=rp_eat_keyword(self,KW(Static)) ? Movability_Static : Movability_Movable;if(self->failed)return NULL;
    CoroutineKind coroutine_kind=(CoroutineKind){0};
    if (self->edition_ >= RUST_EDITION_E2018) {coroutine_kind = rp_parse_coroutine_kind(self,Case_Sensitive);if(self->failed)return NULL;}
    if (!binder.present && coroutine_kind.kind != CoroutineKind_None)
        token_type_set_insert(&self->st_.expected_token_types,RUST_EXPECT_OpenBrace);
    Span capture_kw=(Span){0};
    CaptureBy capture=rp_parse_capture_clause(self,&capture_kw);if(self->failed)return NULL;
    Span fn_arg_span=(Span){0};
    FnDecl * fn_decl=rp_parse_fn_block_decl(self,&fn_arg_span);if(self->failed)return NULL;
    Span decl_hi=self->st_.prev_token.span;
    Expr * body=NULL;
    if (fn_ret_ty_is_default(&fn_decl->output)) {
        Restrictions restrictions=res_minus(res_minus(self->st_.restrictions,R_STMT_EXPR),R_ALLOW_LET);
        Token prev=self->st_.prev_token;
        Token tok=self->st_.token;
        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
        {{
            body = rp_parse_expr_res(self,restrictions,attrs).first;if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
            body = rp_recover_closure_body(self,err,before,prev,tok,lo,decl_hi);if(self->failed)return NULL;
        }done_1:;}
    } else {
        body = rp_parse_closure_block_body(self,fn_decl->output.ty->span);if(self->failed)return NULL;
    }
    if (self->st_.token.kind == RUST_TOK_Semi && rp_enclosing_delim_is_paren(self) && rp_may_recover(self)) body = rp_mk_expr_err(self,body->span);
    Span body_span=body->span;
    Closure * c=rust_copy(self->arena_,&(Closure){0},sizeof(Closure));
    c->binder = binder;
    c->capture = capture;
    c->capture_kw = capture_kw;
    c->constness = constness;
    c->coroutine_kind = coroutine_kind;
    c->movability = movability;
    c->fn_decl = fn_decl;
    c->body = body;
    c->fn_decl_span = span_to(lo,decl_hi);
    c->fn_arg_span = fn_arg_span;
    Expr * closure=rp_mk_expr(self,span_to(lo,body->span),RUST_AST_EXPR_Closure);
    closure->closure = c;
    self->st_.has_current_closure = true;
    self->st_.current_closure.whole_closure = closure->span;
    self->st_.current_closure.closing_pipe = decl_hi;
    self->st_.current_closure.body = body_span;
    return closure;
}
Expr * rp_parse_closure_block_body(Parser *self,Span unused0){(void)unused0;
    if (rp_may_recover(self) && rp_tok_can_begin_expr(self,self->st_.token) && self->st_.token.kind != RUST_TOK_OpenBrace) {
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        Restrictions restrictions=res_minus(res_minus(self->st_.restrictions,R_STMT_EXPR),R_ALLOW_LET);
        Token tok=self->st_.token;
        {{
            Expr * expr=rp_parse_expr_res(self,restrictions,attr_wrapper_empty()).first;if(self->failed)goto recover_1;
            rp_emit(self,rust_concat(self->arena_,SV_LIT("expected `{`, found "),rp_token_descr(self,tok)),tok.span);
            return expr;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            rp_restore_snapshot(self,snapshot);
        }done_1:;}
    }
    Span body_lo=self->st_.token.span;
    return rp_parse_expr_block(self,(MaybeLabel){0},body_lo,BlockCheckMode_Default);
}
CaptureBy rp_parse_capture_clause(Parser *self,Span * kw_span){
    {bool condition_1=(rp_eat_keyword(self,KW(Move)));if(self->failed)return (CaptureBy){0};if (condition_1) {
        (*kw_span) = self->st_.prev_token.span;
        if (rp_check_keyword(self,KW(Async)))
            {rp_fail(self,SV_LIT("the order of `move` and `async` is incorrect"),span_with_lo(self->st_.token.span,self->st_.prev_token.span.lo));return (CaptureBy){0};}
        return CaptureBy_Value;
    }}
    {bool condition_2=(rp_eat_keyword(self,KW(Use)));if(self->failed)return (CaptureBy){0};if (condition_2) {
        (*kw_span) = self->st_.prev_token.span;
        if (rp_check_keyword(self,KW(Async)))
            {rp_fail(self,SV_LIT("the order of `use` and `async` is incorrect"),span_with_lo(self->st_.token.span,self->st_.prev_token.span.lo));return (CaptureBy){0};}
        return CaptureBy_Use;
    }}
    return CaptureBy_Ref;
}
static Param * rp_parse_fn_block_decl_part(Parser *self){ return rp_parse_fn_block_param(self); }
static void rp_parse_fn_block_decl_part_read(Parser *self,void *data,void *out){(void)data;*(Param * *)out=rp_parse_fn_block_decl_part(self);if(self->failed)return ;}
static ParamPtrVec rp_parse_fn_block_decl_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){ParamPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_fn_block_decl_part_read,sizeof(Param *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (ParamPtrVec){0};list.cap=list.len;return list;}
FnDecl * rp_parse_fn_block_decl(Parser *self,Span * arg_span){
    uint32_t arg_start=self->st_.token.span.lo;
    ParamPtrVec inputs=(ParamPtrVec){0};
    {bool condition_1=(!rp_eat(self,EXP(OrOr)));if(self->failed)return NULL;if (condition_1) {
        rp_expect(self,EXP(Or));if(self->failed)return NULL;
        inputs = rp_parse_fn_block_decl_part_list(self,NULL,(ExpTok){0},(ExpTok){0},(ExpTokList){(ExpTok[]){EXP(Or)},1},(TokList){(Tok[]){RUST_TOK_OrOr},1},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return NULL;
        rp_expect_or(self);if(self->failed)return NULL;
    }}
    (*arg_span) = span_with_lo(self->st_.prev_token.span,arg_start);
    FnRetTy output=rp_parse_ret_ty(self,AllowPlus_Yes,RecoverQPath_Yes,RecoverReturnSign_Yes);if(self->failed)return NULL;
    FnDecl * d=rust_copy(self->arena_,&(FnDecl){0},sizeof(FnDecl));
    d->inputs = inputs;
    d->output = output;
    return d;
}
Param * rp_parse_fn_block_param(Parser *self){
    Span lo=self->st_.token.span;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    Pat * pat=rp_parse_pat_no_top_alt(self,Expected_ParameterName,PatternLocation_None);if(self->failed)return NULL;
    Ty * ty=rp_eat(self,EXP(Colon)) ? rp_parse_ty(self) : rp_mk_ty(self,pat->span,RUST_AST_TY_Infer);if(self->failed)return NULL;
    Param * p=rust_copy(self->arena_,&(Param){0},sizeof(Param));
    p->attrs = attrs.attrs;
    p->ty = ty;
    p->pat = pat;
    p->span = span_to(lo,self->st_.prev_token.span);
    return p;
}
Expr * rp_parse_expr_if(Parser *self){
    Span lo=self->st_.prev_token.span;
    Expr * cond=rp_parse_expr_cond(self,LetChainsPolicy_EditionDependent);if(self->failed)return NULL;
    return rp_parse_if_after_cond(self,lo,cond);
}
static Block * rp_parse_if_after_cond_recover_block_from_condition(Parser *self,Expr * *capture_cond,Span *capture_lo,Span *capture_cond_span){
        Expr * blk_expr=NULL;
        if ((*capture_cond)->kind == RUST_AST_EXPR_Binary && (*capture_cond)->rhs->kind == RUST_AST_EXPR_Block && !(*capture_cond)->rhs->has_label) {
            Span binop_span=(*capture_cond)->op_span;
            rp_emit(self,SV_LIT("this `if` expression is missing a block after the condition"),(*capture_lo));
            blk_expr = (*capture_cond)->rhs;
            (*capture_cond)->rhs = rp_mk_expr_err(self,span_shrink_to_hi(binop_span));
        } else if ((*capture_cond)->kind == RUST_AST_EXPR_Block && !(*capture_cond)->has_label) {
            rp_emit(self,SV_LIT("missing condition for `if` expression"),span_shrink_to_hi((*capture_lo)));
            blk_expr = (*capture_cond);
            (*capture_cond) = rp_mk_expr_err(self,span_shrink_to_hi((*capture_cond_span)));
        } else {
            return NULL;
        }
        return blk_expr->block;
    }
Expr * rp_parse_if_after_cond(Parser *self,Span lo,Expr * cond){
    Span cond_span=cond->span;
    // recover_block_from_condition
    
    Block * thn=NULL;
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Else)) {
        {Block * b=rp_parse_if_after_cond_recover_block_from_condition(self,&cond,&lo,&cond_span);if (b) {
            thn = b;
        } else {
            rp_emit(self,SV_LIT("this `if` expression is missing a block after the condition"),lo);
            thn = rp_mk_block_err(self,span_shrink_to_hi(cond_span));
        }}
    } else {
        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;  // For recovery.
        if (rp_check(self,EXP(OpenBrace))) {
            thn = rp_parse_block(self);if(self->failed)return NULL;
        } else {Block * b=rp_parse_if_after_cond_recover_block_from_condition(self,&cond,&lo,&cond_span);if (b) {
            thn = b;
        } else {
            rp_error_on_extra_if(self,cond);if(self->failed)return NULL;
            thn = rp_parse_block(self);if(self->failed)return NULL;
        }}
        rp_error_on_if_block_attrs(self,lo,false,thn->span,attrs);
    }
    Expr * els=NULL;
    {bool condition_1=(rp_eat_keyword(self,KW(Else)));if(self->failed)return NULL;if (condition_1) {els = rp_parse_expr_else(self);if(self->failed)return NULL;}}
    Expr * e=rp_mk_expr(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_If);
    e->lhs = cond;
    e->block = thn;
    e->rhs = els;
    return e;
}
Expr * rp_parse_expr_cond(Parser *self,LetChainsPolicy let_chains_policy){
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    Expr * cond=rp_parse_expr_res(self,((Restrictions)R_NO_STRUCT_LITERAL | R_ALLOW_LET),attrs).first;if(self->failed)return NULL;
    CondChecker checker={.parser=self,.policy=let_chains_policy};
    cond_checker_visit(&checker,cond);if(self->failed)return NULL;
    if (checker.found_incorrect_let_chain) return rp_mk_expr_err(self,cond->span);
    return cond;
}
Expr * rp_parse_expr_let(Parser *self,Restrictions restrictions){
    bool recovered=false;
    if (!res_contains(restrictions,R_ALLOW_LET)) {
        if (self->st_.prev_token.kind == RUST_TOK_Or) {rp_fail(self,SV_LIT("expected expression, found `let` statement"),self->st_.token.span);return NULL;}
        rp_emit(self,SV_LIT("expected expression, found `let` statement"),self->st_.token.span);
        recovered = true;
    }
    rp_bump(self);if(self->failed)return NULL;  // `let`
    Span lo=self->st_.prev_token.span;
    Pat * pat=rp_parse_pat_no_top_guard(self,Expected_None,RecoverComma_Yes,RecoverColon_Yes,CommaRecoveryMode_LikelyTuple);if(self->failed)return NULL;
    if (self->st_.token.kind == RUST_TOK_EqEq) {
        rp_emit(self,SV_LIT("expected `=`, found `==`"),self->st_.token.span);
        rp_bump(self);if(self->failed)return NULL;
    } else {
        rp_expect(self,EXP(Eq));if(self->failed)return NULL;
    }
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    Expr * expr=rp_parse_expr_assoc_with(self,prec_bound_excluded(ExprPrecedence_LAnd),attrs).first;if(self->failed)return NULL;
    Span span=span_to(lo,expr->span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Let);
    e->pat = pat;
    e->lhs = expr;
    e->op_span = lo;
    e->recovered = recovered;
    return e;
}
Expr * rp_parse_expr_else(Parser *self){
    Span else_span=self->st_.prev_token.span;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;  // For recovery.
    Expr * expr=NULL;
    {bool condition_1=(rp_eat_keyword(self,KW(If)));if(self->failed)return NULL;if (condition_1) {
        expr = rp_parse_expr_if(self);if(self->failed)return NULL;
    } else if (rp_check(self,EXP(OpenBrace))) {
        expr = rp_parse_simple_block(self);if(self->failed)return NULL;
    } else {
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        StrView first_tok=rp_token_descr(self,self->st_.token);
        Span first_tok_span=self->st_.token.span;
        Expr * cond=NULL;
        {{
            cond = rp_parse_expr(self);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            cond = NULL;
        }done_1:;}
        if (cond != NULL && rp_check(self,EXP(OpenBrace)) &&
            (expr_requires_semi_to_be_stmt(cond) || cond->kind == RUST_AST_EXPR_MacCall)) {
            rp_emit(self,rust_concat(self->arena_,SV_LIT("expected `{`, found "),first_tok),first_tok_span);
            expr = rp_parse_if_after_cond(self,span_shrink_to_lo(cond->span),cond);if(self->failed)return NULL;
        } else {
            rp_restore_snapshot(self,snapshot);
            expr = rp_parse_simple_block(self);if(self->failed)return NULL;
        }
    }}
    rp_error_on_if_block_attrs(self,else_span,true,expr->span,attrs);
    return expr;
}
void rp_error_on_if_block_attrs(Parser *self,Span unused0,bool unused1,Span unused2,AttrWrapper attrs){(void)unused2;(void)unused1;(void)unused0;
    if (!attr_wrapper_is_empty(&attrs)) rp_emit(self,SV_LIT("outer attributes are not allowed on `if` and `else` branches"),attrs.attrs.items[attrs.attrs.len-1].span);
}
void rp_error_on_extra_if(Parser *self,const Expr * cond){
    if (cond->kind == RUST_AST_EXPR_Binary && cond->binop == RUST_BIN_And && cond->rhs->kind == RUST_AST_EXPR_If)
        {rp_fail(self,SV_LIT("unexpected `if` in the condition expression"),span_to(span_shrink_to_hi(cond->op_span),span_shrink_to_lo(cond->rhs->lhs->span)));return ;}
}
PatPtrExprPtrPair rp_parse_for_head(Parser *self){
    bool begin_paren=self->st_.token.kind == RUST_TOK_OpenParen;
    Span start_span=self->st_.token.span;
    Pat * pat=NULL;
    {{
        pat = rp_parse_pat_allow_top_guard(self,Expected_None,RecoverComma_Yes,RecoverColon_Yes,CommaRecoveryMode_LikelyTuple);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return (PatPtrExprPtrPair){0};PErr err=self->error;(void)err;self->failed=false;{
        {bool condition_1=(begin_paren && rp_eat_keyword(self,KW(In)));if(self->failed)return (PatPtrExprPtrPair){0};if (condition_1) {
            AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (PatPtrExprPtrPair){0};
            Expr * expr=NULL;
            {{
                expr = rp_parse_expr_res(self,R_NO_STRUCT_LITERAL,attrs).first;if(self->failed)goto recover_2;
            }goto done_2;recover_2:;if(self->fatal)return (PatPtrExprPtrPair){0};PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                {rp_raise(self,err);return (PatPtrExprPtrPair){0};}
            }done_2:;}
            if (self->st_.token.kind == RUST_TOK_CloseParen) {
                Span right=span_between(self->st_.prev_token.span,rp_look_ahead_tok(self,1).span);
                Span close=self->st_.token.span;
                rp_bump(self);if(self->failed)return (PatPtrExprPtrPair){0};  // )
                rp_emit(self,SV_LIT("unexpected parentheses surrounding `for` loop head"),start_span);
                (void)close;
                return (PatPtrExprPtrPair){rp_mk_pat(self,span_to(start_span,right),RUST_AST_PAT_Wild),expr};
            }
            {rp_raise(self,err);return (PatPtrExprPtrPair){0};}
        }}
        {rp_raise(self,err);return (PatPtrExprPtrPair){0};}
    }done_1:;}
    {bool condition_2=(!rp_eat_keyword(self,KW(In)));if(self->failed)return (PatPtrExprPtrPair){0};if (condition_2) {rp_error_missing_in_for_loop(self);if(self->failed)return (PatPtrExprPtrPair){0};}}
    rp_check_for_for_in_in_typo(self,self->st_.prev_token.span);if(self->failed)return (PatPtrExprPtrPair){0};
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (PatPtrExprPtrPair){0};
    Expr * expr=rp_parse_expr_res(self,R_NO_STRUCT_LITERAL,attrs).first;if(self->failed)return (PatPtrExprPtrPair){0};
    return (PatPtrExprPtrPair){pat,expr};
}
static Expr * rp_parse_expr_for_mk_for(Parser *self,Pat * *capture_pat,ForLoopKind *capture_kind,MaybeLabel *capture_opt_label,Span sp,Expr * iter,Block * body){
        Expr * e=rp_mk_expr(self,sp,RUST_AST_EXPR_ForLoop);
        e->pat = (*capture_pat);
        e->lhs = iter;
        e->block = body;
        e->for_kind = (*capture_kind);
        if (capture_opt_label->has) {
            e->has_label = true;
            e->label = capture_opt_label->value;
        }
        return e;
    }
Expr * rp_parse_expr_for(Parser *self,MaybeLabel opt_label,Span lo){
    bool is_await=self->edition_ >= RUST_EDITION_E2018 && rp_eat_keyword(self,KW(Await));if(self->failed)return NULL;
    ForLoopKind kind=is_await ? ForLoopKind_ForAwait : ForLoopKind_For;
    PatPtrExprPtrPair head=rp_parse_for_head(self);if(self->failed)return NULL;
    Pat * pat=head.first;
    Expr * expr=head.second;
    
    if (expr->kind == RUST_AST_EXPR_Block && self->st_.token.kind != RUST_TOK_OpenBrace && rp_may_recover(self)) {
        rp_emit(self,SV_LIT("missing expression to iterate on in `for` loop"),span_shrink_to_lo(expr->span));
        Expr * err_expr=rp_mk_expr_err(self,expr->span);
        Block * block=rp_mk_block(self,(StmtPtrVec){0},BlockCheckMode_Default,self->st_.prev_token.span);
        return rp_parse_expr_for_mk_for(self,&pat,&kind,&opt_label,span_to(lo,self->st_.prev_token.span),err_expr,block);
    }
    AttrVecBlockPtrPair r=rp_parse_inner_attrs_and_block(self,opt_label.has ? (OptSpan){0} : (OptSpan){true,lo});if(self->failed)return NULL;
    Expr * e=rp_parse_expr_for_mk_for(self,&pat,&kind,&opt_label,(Span){0},expr,r.second);
    rp_recover_loop_else(self,"for",lo);if(self->failed)return NULL;
    e->span = span_to(lo,self->st_.prev_token.span);
    e->attrs = r.first;
    return e;
}
void rp_recover_loop_else(Parser *self,const char * loop_kind,Span unused1){(void)unused1;
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Else) && rp_may_recover(self)) {
        Span else_span=self->st_.token.span;
        rp_bump(self);if(self->failed)return ;
        Expr * else_clause=rp_parse_expr_else(self);if(self->failed)return ;
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`"),sv_from_cstr(loop_kind)),SV_LIT("...else` loops are not supported")),span_to(else_span,else_clause->span));
    }
}
void rp_error_missing_in_for_loop(Parser *self){
    Span span=(Span){0};
    if (rp_tok_is_ident_named(self,self->st_.token,SV_LIT("of"))) {
        span = self->st_.token.span;
        rp_bump(self);if(self->failed)return ;
    } else {bool condition_1=(rp_eat(self,EXP(Eq)));if(self->failed)return ;if (condition_1) {
        span = self->st_.prev_token.span;
    } else {
        span = span_between(self->st_.prev_token.span,self->st_.token.span);
    }}
    rp_emit(self,SV_LIT("missing `in` in `for` loop"),span);
}
Expr * rp_parse_expr_while(Parser *self,MaybeLabel opt_label,Span lo){
    Expr * cond=rp_parse_expr_cond(self,LetChainsPolicy_EditionDependent);if(self->failed)return NULL;
    AttrVecBlockPtrPair r=rp_parse_inner_attrs_and_block(self,opt_label.has ? (OptSpan){0} : (OptSpan){true,lo});if(self->failed)return NULL;
    rp_recover_loop_else(self,"while",lo);if(self->failed)return NULL;
    Expr * e=rp_mk_expr_with_attrs(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_While,r.first);
    e->lhs = cond;
    e->block = r.second;
    if (opt_label.has) {
        e->has_label = true;
        e->label = opt_label.value;
    }
    return e;
}
Expr * rp_parse_expr_loop(Parser *self,MaybeLabel opt_label,Span lo){
    Span loop_span=self->st_.prev_token.span;
    AttrVecBlockPtrPair r=rp_parse_inner_attrs_and_block(self,opt_label.has ? (OptSpan){0} : (OptSpan){true,lo});if(self->failed)return NULL;
    rp_recover_loop_else(self,"loop",lo);if(self->failed)return NULL;
    Expr * e=rp_mk_expr_with_attrs(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Loop,r.first);
    e->block = r.second;
    e->kw_span = loop_span;
    if (opt_label.has) {
        e->has_label = true;
        e->label = opt_label.value;
    }
    return e;
}
MaybeLabel rp_eat_label(Parser *self){
    if (self->st_.token.kind != RUST_TOK_Lifetime) return (MaybeLabel){0};
    Ident ident=rp_tok_ident(self,self->st_.token);
    if (!self->st_.token.raw) {
        Ident bare=ident;
        bare.name=sv_sub(ident.name,1,SV_NPOS);
        if (rp_ident_is_reserved(self,bare)) rp_emit(self,SV_LIT("labels cannot use keyword names"),ident.span);
    }
    rp_bump(self);if(self->failed)return (MaybeLabel){0};
    Label l=(Label){0};
    l.ident = ident;
    return (MaybeLabel){true,l};
}
Expr * rp_parse_expr_match(Parser *self){
    Span match_span=self->st_.prev_token.span;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    Expr * scrutinee=rp_parse_expr_res(self,R_NO_STRUCT_LITERAL,attrs).first;if(self->failed)return NULL;
    return rp_parse_match_block(self,match_span,match_span,scrutinee,MatchKind_Prefix);
}
static Expr * rp_parse_match_block_mk_match(Parser *self,AttrVec *capture_attrs,Expr * *capture_scrutinee,ArmVec *capture_arms,MatchKind *capture_match_kind,Span sp){
        Expr * e=rp_mk_expr_with_attrs(self,sp,RUST_AST_EXPR_Match,(*capture_attrs));
        e->lhs = (*capture_scrutinee);
        e->arms = (*capture_arms);
        e->match_kind = (*capture_match_kind);
        return e;
    }
Expr * rp_parse_match_block(Parser *self,Span lo,Span unused1,Expr * scrutinee,MatchKind match_kind){(void)unused1;
    {{
        rp_expect(self,EXP(OpenBrace));if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        {bool condition_1=(rp_try_recover_unexpected_block_label(self,(OptSpan){0}));if(self->failed)return NULL;if (condition_1) {
            rp_bump(self);if(self->failed)return NULL;
        } else {
            {rp_raise(self,caught_1);return NULL;}
        }}
    }done_1:;}
    AttrVec attrs=rp_parse_inner_attributes(self);if(self->failed)return NULL;
    ArmVec arms=(ArmVec){0};
    
    while (self->st_.token.kind != RUST_TOK_CloseBrace) {
        {{
            {Arm parsed=rp_parse_arm(self);if(self->failed)goto recover_2;arena_push(self->arena_,&arms,parsed);}
        }goto done_2;recover_2:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
            rp_emit_err(self,e);
            rp_recover_stmt(self);
            Span span=span_to(lo,self->st_.token.span);
            if (self->st_.token.kind == RUST_TOK_CloseBrace) {rp_bump(self);if(self->failed)return NULL;}
            Arm arm=(Arm){0};
            arm.pat = rp_mk_pat(self,span,RUST_AST_PAT_Err);
            arm.body = rp_mk_expr_err(self,span);
            arm.span = span;
            arena_push(self->arena_,&arms,(arm));
            return rp_parse_match_block_mk_match(self,&attrs,&scrutinee,&arms,&match_kind,span);
        }done_2:;}
    }
    Span hi=self->st_.token.span;
    rp_bump(self);if(self->failed)return NULL;
    return rp_parse_match_block_mk_match(self,&attrs,&scrutinee,&arms,&match_kind,span_to(lo,hi));
}
static Span rp_parse_arm_body_missing_braces_err(Parser *self,SpanVec *capture_stmts){
        Span span=span_to(capture_stmts->items[0],capture_stmts->items[capture_stmts->len-1]);
        rp_emit(self,SV_LIT("`match` arm body without braces"),span);
        return span;
    }
MaybeSpan rp_parse_arm_body_missing_braces(Parser *self,Expr * first_expr,Span unused1){(void)unused1;
    if (self->st_.token.kind != RUST_TOK_Semi) return (MaybeSpan){0};
    ParserState start_snapshot=rp_create_snapshot_for_diagnostic(self);
    rp_bump(self);if(self->failed)return (MaybeSpan){0};  // `;`
    SpanVec stmts=(SpanVec){rust_copy(self->arena_,(Span[]){first_expr->span},sizeof(Span)*1),1,1};
    
    while (true) {
        if (self->st_.token.kind == RUST_TOK_CloseBrace) return (MaybeSpan){true,rp_parse_arm_body_missing_braces_err(self,&stmts)};
        if (self->st_.token.kind == RUST_TOK_Comma) {
            rp_restore_snapshot(self,start_snapshot);
            return (MaybeSpan){0};
        }
        ParserState pre_pat_snapshot=rp_create_snapshot_for_diagnostic(self);
        {{
            rp_parse_pat_no_top_alt(self,Expected_None,PatternLocation_None);if(self->failed)goto recover_1;
            if (self->st_.token.kind == RUST_TOK_FatArrow) {
                rp_restore_snapshot(self,pre_pat_snapshot);
                return (MaybeSpan){true,rp_parse_arm_body_missing_braces_err(self,&stmts)};
            }
        }goto done_1;recover_1:;if(self->fatal)return (MaybeSpan){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        }done_1:;}
        rp_restore_snapshot(self,pre_pat_snapshot);
        Stmt * stmt=NULL;
        {{
            stmt = rp_parse_stmt_without_recovery(self,true,ForceCollect_No,false);if(self->failed)goto recover_2;
        }goto done_2;recover_2:;if(self->fatal)return (MaybeSpan){0};PErr caught_2=self->error;(void)caught_2;self->failed=false;{
            rp_restore_snapshot(self,start_snapshot);
            break;
        }done_2:;}
        if (stmt == NULL) {
            rp_restore_snapshot(self,start_snapshot);
            break;
        }
        arena_push(self->arena_,&stmts,(stmt->span));
    }
    return (MaybeSpan){0};
}
Arm rp_parse_arm(Parser *self){
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (Arm){0};
    Span lo=self->st_.token.span;
    PatPtrGuardPtrPair pg=rp_parse_match_arm_pat_and_guard(self);if(self->failed)return (Arm){0};
    Pat * pat=pg.first;
    Span span_before_body=self->st_.prev_token.span;
    Expr * arm_body=NULL;
    bool is_fat_arrow=rp_check(self,EXP(FatArrow));
    Tok k=self->st_.token.kind;
    bool is_almost_fat_arrow=k == RUST_TOK_Eq || k == RUST_TOK_RArrow || k == RUST_TOK_Ge || k == RUST_TOK_Gt;
    bool armless=(!is_fat_arrow && !is_almost_fat_arrow && rp_pat_could_be_never_pattern(pat)) ||
                   self->st_.token.kind == RUST_TOK_Comma || self->st_.token.kind == RUST_TOK_CloseBrace;
    MaybePErr result=(MaybePErr){0};
    if (armless) {
        {{
            rp_expect_one_of(self,(ExpTokList){(ExpTok[]){EXP(Comma)},1},(ExpTokList){(ExpTok[]){EXP(CloseBrace)},1});if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return (Arm){0};PErr e=self->error;(void)e;self->failed=false;{
            result=(MaybePErr){true,e};
        }done_1:;}
    } else {
        {{
            rp_expect(self,EXP(FatArrow));if(self->failed)goto recover_2;
        }goto done_2;recover_2:;if(self->fatal)return (Arm){0};PErr err=self->error;(void)err;self->failed=false;{
            if (!is_almost_fat_arrow) {rp_raise(self,err);return (Arm){0};}
            if (!(self->st_.prev_token.kind == RUST_TOK_DotDotEq && self->st_.token.kind == RUST_TOK_Gt)) rp_emit_err(self,err);
            rp_bump(self);if(self->failed)return (Arm){0};
        }done_2:;}
        Span arrow_span=self->st_.prev_token.span;
        AttrWrapper battrs=rp_parse_outer_attributes(self);if(self->failed)return (Arm){0};
        Expr * expr=rp_parse_expr_res(self,R_STMT_EXPR,battrs).first;if(self->failed)return (Arm){0};
        bool require_comma=!classify_expr_is_complete(expr) && self->st_.token.kind != RUST_TOK_CloseBrace;
        if (!require_comma) {
            arm_body = expr;
            (void)rp_eat(self,EXP(Comma));if(self->failed)return (Arm){0};
        } else {MaybeSpan sp=rp_parse_arm_body_missing_braces(self,expr,arrow_span);if(self->failed)return (Arm){0};if (sp.has) {
            arm_body = rp_mk_expr_err(self,sp.value);
        } else {
            arm_body = expr;
            {{
                rp_expect_one_of(self,(ExpTokList){(ExpTok[]){EXP(Comma)},1},(ExpTokList){(ExpTok[]){EXP(CloseBrace)},1});if(self->failed)goto recover_3;
            }goto done_3;recover_3:;if(self->fatal)return (Arm){0};PErr e=self->error;(void)e;self->failed=false;{
                result=(MaybePErr){true,e};
            }done_3:;}
        }}
    }
    Span hi_span=arm_body ? arm_body->span : span_before_body;
    Span arm_span=span_to(lo,hi_span);
    bool recover_missing_comma=arm_body != NULL || rp_pat_could_be_never_pattern(pat);
    if (result.has && recover_missing_comma) {
        ParserState saved=rp_create_snapshot_for_diagnostic(self);
        bool pattern_follows=false;
        {{
            rp_parse_pat_no_top_guard(self,Expected_None,RecoverComma_Yes,RecoverColon_Yes,CommaRecoveryMode_EitherTupleOrPipe);if(self->failed)goto recover_4;
            pattern_follows = true;
        }goto done_4;recover_4:;if(self->fatal)return (Arm){0};PErr caught_4=self->error;(void)caught_4;self->failed=false;{
        }done_4:;}
        bool fat=pattern_follows && rp_check(self,EXP(FatArrow));
        rp_restore_snapshot(self,saved);
        if (fat) {
            rp_emit(self,SV_LIT("expected `,` following `match` arm"),span_shrink_to_hi(arm_span));
            result.has=false;
        }
    }
    if (result.has) {rp_raise(self,result.value);return (Arm){0};}
    Arm arm=(Arm){0};
    arm.attrs = attrs.attrs;
    arm.pat = pat;
    arm.guard = pg.second;
    arm.body = arm_body;
    arm.span = arm_span;
    arm.has_comma = self->st_.prev_token.kind == RUST_TOK_Comma && self->st_.prev_token.span.lo >= arm_span.hi;
    return arm;
}
Guard * rp_parse_match_arm_guard(Parser *self){
    {Guard * g=rp_eat_metavar_guard(self);if (g) return g;}
    {bool condition_1=(!rp_eat_keyword(self,KW(If)));if(self->failed)return NULL;if (condition_1) return NULL;}
    return rp_expect_match_arm_guard_cond(self);
}
Guard * rp_expect_match_arm_guard_cond(Parser *self){
    Span leading_if_span=self->st_.prev_token.span;
    Expr * cond=rp_parse_match_guard_condition(self);if(self->failed)return NULL;
    Span cond_span=cond->span;
    CondChecker checker={.parser=self,.policy=LetChainsPolicy_AlwaysAllowed};
    cond_checker_visit(&checker,cond);if(self->failed)return NULL;
    Guard * g=rust_copy(self->arena_,&(Guard){0},sizeof(Guard));
    g->cond = cond;
    g->span_with_leading_if = span_to(leading_if_span,cond_span);
    return g;
}
PatPtrGuardPtrPair rp_parse_match_arm_pat_and_guard(Parser *self){
    if (self->st_.token.kind == RUST_TOK_OpenParen) {
        Span left=self->st_.token.span;
        Pat * pat=rp_parse_pat_no_top_guard(self,Expected_None,RecoverComma_Yes,RecoverColon_Yes,CommaRecoveryMode_EitherTupleOrPipe);if(self->failed)return (PatPtrGuardPtrPair){0};
        if (pat->kind == RUST_AST_PAT_Paren && pat->sub != NULL && pat->sub->kind == RUST_AST_PAT_Guard) {
            Span span=pat->span;
            Guard * guard=pat->sub->guard;
            CondChecker checker={.parser=self,.policy=LetChainsPolicy_AlwaysAllowed};
            cond_checker_visit(&checker,guard->cond);if(self->failed)return (PatPtrGuardPtrPair){0};
            rp_emit(self,SV_LIT("unexpected parentheses surrounding `match` arm pattern"),left);
            if (checker.found_incorrect_let_chain) guard->cond = rp_mk_expr_err(self,guard->span_with_leading_if);
            return (PatPtrGuardPtrPair){rp_mk_pat(self,span,RUST_AST_PAT_Wild),guard};
        }
        return (PatPtrGuardPtrPair){pat,rp_parse_match_arm_guard(self)};
    }
    Pat * pat=rp_parse_pat_no_top_guard(self,Expected_None,RecoverComma_Yes,RecoverColon_Yes,CommaRecoveryMode_EitherTupleOrPipe);if(self->failed)return (PatPtrGuardPtrPair){0};
    return (PatPtrGuardPtrPair){pat,rp_parse_match_arm_guard(self)};
}
Expr * rp_parse_match_guard_condition(Parser *self){
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    {{
        {Expr * parsed_value=rp_parse_expr_res(self,((Restrictions)R_ALLOW_LET | R_IN_IF_GUARD),attrs).first;if(self->failed)goto recover_1;return parsed_value;}
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        if (self->st_.prev_token.kind == RUST_TOK_OpenBrace) {
            rp_recover_stmt_(self,SemiColonMode_Ignore,BlockMode_Ignore);
            (void)rp_eat(self,EXP(CloseBrace));if(self->failed)return NULL;
        }
        {rp_raise(self,caught_1);return NULL;}
    }done_1:;}
    return NULL;
}
Expr * rp_parse_try_block(Parser *self,Span span_lo){
    Ty * annotation=rp_eat_keyword(self,SYM(Bikeshed)) ? rp_parse_ty(self) : NULL;if(self->failed)return NULL;
    AttrVecBlockPtrPair r=rp_parse_inner_attrs_and_block(self,(OptSpan){0});if(self->failed)return NULL;
    {bool condition_1=(rp_eat_keyword(self,KW(Catch)));if(self->failed)return NULL;if (condition_1) {rp_fail(self,SV_LIT("keyword `catch` cannot follow a `try` block"),self->st_.prev_token.span);return NULL;}}
    Span span=span_to(span_lo,r.second->span);
    Expr * e=rp_mk_expr_with_attrs(self,span,RUST_AST_EXPR_TryBlock,r.first);
    e->block = r.second;
    e->ty = annotation;
    return e;
}
bool rp_is_do_catch_block(Parser *self){
    return rp_tok_is_keyword(self,self->st_.token,RUST_KW_Do) && rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Catch},1}) &&
           rp_look_ahead_tok(self,2).kind == RUST_TOK_OpenBrace && !res_contains(self->st_.restrictions,R_NO_STRUCT_LITERAL);
}
bool rp_is_do_yeet(Parser *self){ return rp_tok_is_keyword(self,self->st_.token,RUST_KW_Do) && rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Yeet},1}); }
bool rp_is_try_block(Parser *self){
    if (!rp_tok_is_keyword(self,self->st_.token,RUST_KW_Try)) return false;
    Token t=rp_look_ahead_tok(self,1);
    return (t.kind == RUST_TOK_OpenBrace || (t.kind == RUST_TOK_Ident && !t.raw && sv_eq(t.sym,SV_LIT("bikeshed")))) &&
           self->edition_ >= RUST_EDITION_E2018;
}
Expr * rp_parse_gen_block(Parser *self){
    Span lo=self->st_.token.span;
    GenBlockKind kind=0;
    {bool condition_1=(rp_eat_keyword(self,KW(Async)));if(self->failed)return NULL;if (condition_1) {
        kind = rp_eat_keyword(self,KW(Gen)) ? GenBlockKind_AsyncGen : GenBlockKind_Async;if(self->failed)return NULL;
    } else {
        rp_eat_keyword(self,KW(Gen));if(self->failed)return NULL;
        kind = GenBlockKind_Gen;
    }}
    Span kw=(Span){0};
    CaptureBy capture=rp_parse_capture_clause(self,&kw);if(self->failed)return NULL;
    Span decl_span=span_to(lo,self->st_.prev_token.span);
    AttrVecBlockPtrPair r=rp_parse_inner_attrs_and_block(self,(OptSpan){0});if(self->failed)return NULL;
    Expr * e=rp_mk_expr_with_attrs(self,span_to(lo,self->st_.prev_token.span),RUST_AST_EXPR_Gen,r.first);
    e->capture = capture;
    e->block = r.second;
    e->gen_kind = kind;
    e->kw_span = decl_span;
    return e;
}
bool rp_is_gen_block(Parser *self,Kw kw,size_t lookahead){
    if (!rp_is_keyword_ahead(self,lookahead,(KwList){(Kw[]){kw},1})) return false;
    return (rp_is_keyword_ahead(self,lookahead + 1,(KwList){(Kw[]){RUST_KW_Move,RUST_KW_Use},2}) &&
            rp_look_ahead_tok(self,lookahead + 2).kind == RUST_TOK_OpenBrace) ||
           rp_look_ahead_tok(self,lookahead + 1).kind == RUST_TOK_OpenBrace;
}
bool rp_is_async_gen_block(Parser *self){ return rp_tok_is_keyword(self,self->st_.token,RUST_KW_Async) && rp_is_gen_block(self,RUST_KW_Gen,1); }
bool rp_is_likely_struct_lit(Parser *self){
    return rp_look_ahead_tok(self,1).kind == RUST_TOK_Ident &&
           (rp_look_ahead_tok(self,2).kind == RUST_TOK_Comma || rp_look_ahead_tok(self,2).kind == RUST_TOK_Colon);
}
Expr * rp_maybe_parse_struct_expr(Parser *self,QSelf * qself,Path * path,bool * some){
    bool struct_allowed=!res_contains(self->st_.restrictions,R_NO_STRUCT_LITERAL);
    bool likely=rp_is_likely_struct_lit(self);
    (*some) = false;
    if (!struct_allowed && !likely) return NULL;
    if (struct_allowed) {
        (*some) = true;
        rp_expect(self,EXP(OpenBrace));if(self->failed)return NULL;
        return rp_parse_expr_struct(self,qself,path,true);
    }
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    (*some) = true;
    rp_expect(self,EXP(OpenBrace));if(self->failed)return NULL;
    {{
        Expr * expr=rp_parse_expr_struct(self,qself,path,false);if(self->failed)goto recover_1;
        rp_emit(self,SV_LIT("struct literals are not allowed here"),expr->span);
        return expr;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        (*some) = false;
        return NULL;
    }done_1:;}
    return NULL;
}
Expr * rp_maybe_recover_bad_struct_literal_path(Parser *self,bool is_underscore_entry_point){
    if (rp_may_recover(self) && rp_check_noexpect(self,RUST_TOK_OpenBrace) && !res_contains(self->st_.restrictions,R_NO_STRUCT_LITERAL) &&
        rp_is_likely_struct_lit(self)) {
        Span span=is_underscore_entry_point ? self->st_.prev_token.span : span_shrink_to_lo(self->st_.token.span);
        rp_bump(self);if(self->failed)return NULL;  // {
        Ident us=(Ident){0};
        us.name=SV_LIT("_");
        us.span = span;
        Expr * expr=rp_parse_expr_struct(self,NULL,path_from_ident(self->arena_,us),false);if(self->failed)return NULL;
        if (is_underscore_entry_point)
            rp_emit(self,SV_LIT("placeholder `_` is not allowed for the path in struct literals"),span);
        else
            rp_emit(self,SV_LIT("struct literal body without path"),expr->span);
        return rp_mk_expr_err(self,expr->span);
    }
    return NULL;
}
static MaybeExprField rp_parse_struct_fields_field_ident(Parser *self,MaybeIdent *capture_peek){
            if (!capture_peek->has) return (MaybeExprField){0};
            ExprField f=(ExprField){0};
            f.ident = capture_peek->value;
            f.span = capture_peek->value.span;
            f.expr = rp_mk_expr_err(self,capture_peek->value.span);
            return (MaybeExprField){true,f};
        }
StructFields rp_parse_struct_fields(Parser *self,Path * pth,bool recover,ExpTok close){
    StructFields out=(StructFields){0};
    bool in_if_guard=res_contains(self->st_.restrictions,R_IN_IF_GUARD);
    bool is_async=path_is_single_kw(pth,SV_LIT("async"));
    while (self->st_.token.kind != close.tok) {
        {bool condition_1=(rp_eat(self,EXP(DotDot)) || rp_recover_struct_field_dots(self,close.tok));if(self->failed)return (StructFields){0};if (condition_1) {
            Span exp_span=self->st_.prev_token.span;
            if (rp_check(self,close)) {
                out.rest = StructRestKind_Rest;
                out.rest_span = self->st_.prev_token.span;
                break;
            }
            {{
                Expr * e=rp_parse_expr(self);if(self->failed)goto recover_1;
                out.rest = StructRestKind_Base;
                out.base = e;
                out.rest_span = exp_span;
            }goto done_1;recover_1:;if(self->fatal)return (StructFields){0};PErr e=self->error;(void)e;self->failed=false;{
                if (!recover) {rp_raise(self,e);return (StructFields){0};}
                rp_emit_err(self,e);
                rp_recover_stmt(self);
            }done_1:;}
            rp_recover_struct_comma_after_dotdot(self,exp_span);
            break;
        }}
        MaybeIdent peek=(MaybeIdent){0};
        if (self->st_.token.kind == RUST_TOK_Ident) {
            Ident id=rp_tok_ident(self,self->st_.token);
            if ((!rp_ident_is_reserved(self,id) || self->st_.token.raw) && rp_look_ahead_tok(self,1).kind == RUST_TOK_Colon) peek=(MaybeIdent){true,id};
        }
        
        MaybeExprField parsed_field=(MaybeExprField){0};
        bool parse_failed=false;
        {{
            ExprField field_value=rp_parse_expr_field(self);if(self->failed)goto recover_2;
            parsed_field=(MaybeExprField){true,field_value};
        }goto done_2;recover_2:;if(self->fatal)return (StructFields){0};PErr e=self->error;(void)e;self->failed=false;{
            if (in_if_guard && close.tt == RUST_EXPECT_CloseBrace) {rp_raise(self,e);return (StructFields){0};}
            if (!recover) {rp_raise(self,e);return (StructFields){0};}
            rp_emit_err(self,e);
            parse_failed = true;
            if (is_async) out.recovered_async = true;
            out.rest = StructRestKind_NoneWithError;
            if (self->st_.token.kind != RUST_TOK_Comma) {
                rp_recover_stmt_(self,SemiColonMode_Comma,BlockMode_Ignore);
                if (self->st_.token.kind != RUST_TOK_Comma) break;
            }
        }done_2:;}
        bool is_shorthand=parsed_field.has && parsed_field.value.is_shorthand;
        rp_check_or_expected(self,!is_shorthand,RUST_EXPECT_Colon);
        {{
            rp_expect_one_of(self,(ExpTokList){(ExpTok[]){EXP(Comma)},1},(ExpTokList){(ExpTok[]){close},1});if(self->failed)goto recover_3;
            if (parsed_field.has) {
                arena_push(self->arena_,&out.fields,(parsed_field.value));
            } else if (parse_failed) {
                {MaybeExprField f=rp_parse_struct_fields_field_ident(self,&peek);if (f.has) arena_push(self->arena_,&out.fields,(f.value));}
            }
        }goto done_3;recover_3:;if(self->fatal)return (StructFields){0};PErr e=self->error;(void)e;self->failed=false;{
            if (!recover) {rp_raise(self,e);return (StructFields){0};}
            rp_emit_err(self,e);
            if (is_async) {
                out.recovered_async = true;
            } else {MaybeExprField f=rp_parse_struct_fields_field_ident(self,&peek);if (f.has) {
                arena_push(self->arena_,&out.fields,(f.value));
            }}
            out.rest = StructRestKind_NoneWithError;
            rp_recover_stmt_(self,SemiColonMode_Comma,BlockMode_Ignore);
            (void)rp_eat(self,EXP(Comma));if(self->failed)return (StructFields){0};
        }done_3:;}
    }
    return out;
}
Expr * rp_parse_expr_struct(Parser *self,QSelf * qself,Path * pth,bool recover){
    Span lo=pth->span;
    StructFields sf=rp_parse_struct_fields(self,pth,recover,EXP(CloseBrace));if(self->failed)return NULL;
    Span span=span_to(lo,self->st_.token.span);
    rp_expect(self,EXP(CloseBrace));if(self->failed)return NULL;
    if (sf.recovered_async) return rp_mk_expr_err(self,span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Struct);
    e->qself = qself;
    e->path = pth;
    e->struct_fields = sf.fields;
    e->rest = sf.rest;
    e->rest_span = sf.rest_span;
    e->rhs = sf.base;
    return e;
}
void rp_recover_struct_comma_after_dotdot(Parser *self,Span span){
    if (self->st_.token.kind != RUST_TOK_Comma) return;
    rp_emit(self,SV_LIT("cannot use a comma after the base struct"),span_to(span,self->st_.prev_token.span));
    rp_recover_stmt(self);
}
bool rp_recover_struct_field_dots(Parser *self,Tok close){
    {bool condition_1=(rp_look_ahead_tok(self,1).kind != close && rp_eat(self,EXP(DotDotDot)));if(self->failed)return false;if (condition_1) {
        rp_emit(self,SV_LIT("expected `..`, found `...`"),self->st_.prev_token.span);
        return true;
    }}
    return false;
}
Label rp_recover_ident_into_label(Parser *self,Ident ident){
    
    Label l=(Label){0};
    l.ident.name=rust_concat(self->arena_,SV_LIT("'"),ident.name);
    l.ident.span = ident.span;
    rp_emit(self,SV_LIT("expected a label, found an identifier"),ident.span);
    return l;
}
ExprField rp_parse_expr_field(Parser *self){
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return (ExprField){0};
    rp_recover_vcs_conflict_marker(self);if(self->failed)return (ExprField){0};
    Span lo=self->st_.token.span;
    Tok n1=rp_look_ahead_tok(self,1).kind;
    bool is_shorthand=!(n1 == RUST_TOK_Colon || n1 == RUST_TOK_Eq);
    bool is_wrong=rp_tok_is_non_reserved_ident(self,self->st_.token) &&
                    !(n1 == RUST_TOK_Colon || n1 == RUST_TOK_Eq || n1 == RUST_TOK_Comma || n1 == RUST_TOK_CloseBrace ||
                      n1 == RUST_TOK_CloseParen);
    if (is_wrong) {
        Token t1=rp_look_ahead_tok(self,1);
        rp_fail(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected one of `,`, `:`, or `}`, found `"),rp_token_str(self,t1)),SV_LIT("`")),t1.span);return (ExprField){0};
    }
    ExprField f=(ExprField){0};
    if (is_shorthand) {
        Ident ident=rp_parse_ident_common(self,false);if(self->failed)return (ExprField){0};
        f.ident = ident;
        f.expr = rp_mk_expr(self,ident.span,RUST_AST_EXPR_Path);
        f.expr->path = path_from_ident(self->arena_,ident);
    } else {
        Ident ident=rp_parse_field_name(self);if(self->failed)return (ExprField){0};
        rp_error_on_eq_field_init(self,ident);
        rp_bump(self);if(self->failed)return (ExprField){0};  // `:`
        f.ident = ident;
        f.expr = rp_parse_expr(self);if(self->failed)return (ExprField){0};
    }
    f.span = span_to(lo,f.expr->span);
    f.is_shorthand = is_shorthand;
    f.attrs = attrs.attrs;
    return f;
}
void rp_error_on_eq_field_init(Parser *self,Ident unused0){(void)unused0;
    if (self->st_.token.kind != RUST_TOK_Eq) return;
    rp_emit(self,SV_LIT("expected `:`, found `=`"),self->st_.token.span);
}
void rp_err_dotdotdot_syntax(Parser *self,Span span){ rp_emit(self,SV_LIT("unexpected token: `...`"),span); }
void rp_err_larrow_operator(Parser *self,Span span){ rp_emit(self,SV_LIT("unexpected token: `<-`"),span); }
Expr * rp_mk_range(Parser *self,Span span,Expr * start,Expr * end,RangeLimits limits){
    if (end == NULL && limits == RUST_RANGE_Closed) {
        rp_inclusive_range_with_incorrect_end(self);if(self->failed)return NULL;
        return rp_mk_expr_err(self,span);
    }
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Range);
    e->lhs = start;
    e->rhs = end;
    e->limits = limits;
    return e;
}
Expr * rp_mk_await_expr(Parser *self,Expr * self_arg,Span lo){
    Span span=span_to(lo,self->st_.prev_token.span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Await);
    e->lhs = self_arg;
    e->kw_span = self->st_.prev_token.span;
    rp_recover_from_await_method_call(self);if(self->failed)return NULL;
    return e;
}
Expr * rp_mk_use_expr(Parser *self,Expr * self_arg,Span lo){
    Span span=span_to(lo,self->st_.prev_token.span);
    Expr * e=rp_mk_expr(self,span,RUST_AST_EXPR_Use);
    e->lhs = self_arg;
    e->kw_span = self->st_.prev_token.span;
    rp_recover_from_use(self);if(self->failed)return NULL;
    return e;
}
Span rp_mk_expr_sp(Parser *self,const Expr * lhs,Span lhs_span,Span op_span,Span rhs_span){(void)self;
    Span s=lhs_span;
    for(size_t item1=0;item1<lhs->attrs.len;++item1){Attribute a=lhs->attrs.items[item1];{
        if (a.style == AttrStyle_Outer) {
            s = a.span;
            break;
        }
    }}
    return span_to(span_to(s,op_span),rhs_span);
}
PErr rp_expected_expression_found(Parser *self){
    if (self->st_.token.kind == RUST_TOK_Eof && self->subparser_name_ != NULL)
        return rp_make_err(self,rust_concat(self->arena_,SV_LIT("expected expression, found end of "),sv_from_cstr(self->subparser_name_)),span_shrink_to_hi(self->st_.prev_token.span));
    return rp_make_err(self,rust_concat(self->arena_,SV_LIT("expected expression, found "),rp_token_descr(self,self->st_.token)),self->st_.token.span);
}
void rp_maybe_recover_unexpected_block_label(Parser *self){ (void)rp_try_recover_unexpected_block_label(self,(OptSpan){0});if(self->failed)return ; }
bool rp_try_recover_unexpected_block_label(Parser *self,OptSpan unused0){(void)unused0;
    if (!(rp_check_lifetime(self) && rp_look_ahead_tok(self,1).kind == RUST_TOK_Colon && rp_look_ahead_tok(self,2).kind == RUST_TOK_OpenBrace))
        return false;
    MaybeLabel label=rp_eat_label(self);if(self->failed)return false;
    rp_bump(self);if(self->failed)return false;  // `:`
    Span span=span_to(label.value.ident.span,self->st_.prev_token.span);
    rp_emit(self,SV_LIT("block label not supported here"),span);
    return true;
}
void rp_maybe_recover_from_ternary_operator(Parser *self,OptSpan cond){
    if (self->st_.prev_token.kind != RUST_TOK_Question) return;
    Span question=self->st_.prev_token.span;
    uint32_t lo=cond.has ? cond.span.lo : question.lo;
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    bool go=0;
    {{
        rp_parse_expr(self);if(self->failed)goto recover_1;
        go = true;
    }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        go = self->st_.token.kind == RUST_TOK_Colon;
    }done_1:;}
    {bool condition_1=(go && rp_eat_noexpect(self,RUST_TOK_Colon));if(self->failed)return ;if (condition_1) {
        bool ok=false;
        {{
            rp_parse_expr(self);if(self->failed)goto recover_2;
            ok = true;
        }goto done_2;recover_2:;if(self->fatal)return ;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
        }done_2:;}
        if (ok) {rp_fail(self,SV_LIT("Rust has no ternary operator"),span_with_lo(self->st_.prev_token.span,lo));return ;}
    }}
    rp_restore_snapshot(self,snapshot);
}
static RustLexTokenKind rp_is_vcs_conflict_marker_part(const void * parser,size_t distance){Parser *self=(Parser*)parser;if(self->failed)return (RustLexTokenKind){0};
        return ((RustLexTokenKind)rp_look_ahead_tok(((Parser *)parser),distance).kind);
    }
bool rp_is_vcs_conflict_marker(Parser *self,Tok long_kind,Tok short_kind){
    return rust_parse_is_conflict_marker(rp_is_vcs_conflict_marker_part,self,((RustLexTokenKind)long_kind),((RustLexTokenKind)short_kind));
}
bool rp_conflict_marker(Parser *self,Tok long_kind,Tok short_kind,size_t expected,Span * out_span,size_t * out_len){
    if (!rp_is_vcs_conflict_marker(self,long_kind,short_kind)) return false;
    Span lo=self->st_.token.span;
    // span_to_margin(lo) != Some(0): the indentation of lo's line.
    size_t line_start=lo.lo;
    while (line_start > 0 && self->src_.ptr[line_start - 1] != '\n') --line_start;
    size_t indent=0;
    for (size_t i=line_start; i < lo.lo; ++i) {
        char c=self->src_.ptr[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            ++indent;
        } else {
            indent = 0;
            break;
        }
    }
    if (indent != 0) return false;
    size_t len=0;
    while (self->st_.token.kind == long_kind || self->st_.token.kind == short_kind) {
        Tok k=self->st_.token.kind;
        bool two=k == RUST_TOK_Shl || k == RUST_TOK_Shr || k == RUST_TOK_OrOr || k == RUST_TOK_EqEq;
        len += two ? 2 : 1;
        rp_bump(self);if(self->failed)return false;
        if (expected != 0 && expected == len) break;
    }
    if (expected != 0 && expected != len) return false;
    (*out_span) = span_to(lo,self->st_.prev_token.span);
    (*out_len) = len;
    return true;
}
void rp_recover_vcs_conflict_marker(Parser *self){
    Span start=(Span){0};
    size_t len=0;
    {bool condition_1=(!rp_conflict_marker(self,RUST_TOK_Shl,RUST_TOK_Lt,0,&start,&len));if(self->failed)return ;if (condition_1) return;}
    while (self->st_.token.kind != RUST_TOK_Eof) {
        Span sp=(Span){0};
        size_t l=0;
        (void)rp_conflict_marker(self,RUST_TOK_OrOr,RUST_TOK_Or,len,&sp,&l);if(self->failed)return ;
        (void)rp_conflict_marker(self,RUST_TOK_EqEq,RUST_TOK_Eq,len,&sp,&l);if(self->failed)return ;
        {bool condition_2=(rp_conflict_marker(self,RUST_TOK_Shr,RUST_TOK_Gt,len,&sp,&l));if(self->failed)return ;if (condition_2) break;}
        rp_bump(self);if(self->failed)return ;
    }
    rp_emit(self,SV_LIT("encountered diff marker"),start);
    {rp_abort(self);return ;}
}
void rp_recover_stmt(Parser *self){ rp_recover_stmt_(self,SemiColonMode_Ignore,BlockMode_Ignore); }
static RustLexTokenKind rp_recover_stmt__part(void * parser){Parser *self=(Parser*)parser;if(self->failed)return (RustLexTokenKind){0}; return ((RustLexTokenKind)((Parser *)parser)->st_.token.kind); }
static void rp_recover_stmt__part_2(void * parser){Parser *self=(Parser*)parser;if(self->failed)return ; rp_bump(((Parser *)parser));if(self->failed)return ; }
void rp_recover_stmt_(Parser *self,SemiColonMode break_on_semi,BlockMode break_on_block){
    rust_parse_recover_statement(rp_recover_stmt__part,rp_recover_stmt__part_2,self,((uint8_t)break_on_semi),break_on_block == BlockMode_Break);
}
static Expr * rp_check_no_chained_comparison_mk_err_expr(Parser *self,Expr * *capture_inner_op){ return rp_mk_expr_err(self,span_to((*capture_inner_op)->span,self->st_.prev_token.span)); }
Expr * rp_check_no_chained_comparison(Parser *self,Expr * inner_op,AssocOp outer_op){
    if (!(inner_op->kind == RUST_AST_EXPR_Binary && binop_is_comparison(inner_op->binop))) return NULL;
    BinOpKind op=inner_op->binop;
    Span op_span=inner_op->op_span;
    const char * msg="comparison operators cannot be chained";
    
    if ((op == RUST_BIN_Lt && op_is_binary(outer_op,RUST_BIN_Lt)) || op_is_binary(outer_op,RUST_BIN_Gt)) {
        if (op_is_binary(outer_op,RUST_BIN_Lt)) {
            ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
            rp_bump(self);if(self->failed)return NULL;
            rp_consume_tts(self,1,(Tokint64_tPairList){(Tokint64_tPair[]){(Tokint64_tPair){RUST_TOK_Lt,1},(Tokint64_tPair){RUST_TOK_Gt,-1},(Tokint64_tPair){RUST_TOK_Shr,-2}},3});if(self->failed)return NULL;
            if (!(self->st_.token.kind == RUST_TOK_OpenParen || self->st_.token.kind == RUST_TOK_PathSep)) rp_restore_snapshot(self,snapshot);
        }
        if (self->st_.token.kind == RUST_TOK_PathSep) {
            ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
            rp_bump(self);if(self->failed)return NULL;  // `::`
            bool ok=false;
            {{
                rp_parse_expr(self);if(self->failed)goto recover_1;
                ok = true;
            }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            }done_1:;}
            if (ok) {
                rp_emit(self,sv_from_cstr(msg),op_span);
                return rp_check_no_chained_comparison_mk_err_expr(self,&inner_op);
            }
            rp_restore_snapshot(self,snapshot);
            rp_fail(self,sv_from_cstr(msg),op_span);return NULL;
        } else if (self->st_.token.kind == RUST_TOK_OpenParen) {
            {bool condition_1=(!rp_consume_fn_args(self));if(self->failed)return NULL;if (condition_1) {rp_fail(self,sv_from_cstr(msg),op_span);return NULL;}}
            rp_emit(self,sv_from_cstr(msg),op_span);
            return rp_check_no_chained_comparison_mk_err_expr(self,&inner_op);
        } else {
            bool recovered=rp_attempt_chained_comparison_suggestion(self,inner_op,outer_op);if(self->failed)return NULL;
            if (recovered) {
                rp_emit(self,sv_from_cstr(msg),op_span);
                return rp_check_no_chained_comparison_mk_err_expr(self,&inner_op);
            }
            rp_fail(self,sv_from_cstr(msg),op_span);return NULL;
        }
    }
    bool recovered=rp_attempt_chained_comparison_suggestion(self,inner_op,outer_op);if(self->failed)return NULL;
    rp_emit(self,sv_from_cstr(msg),op_span);
    if (recovered) return rp_check_no_chained_comparison_mk_err_expr(self,&inner_op);
    return NULL;
}
static bool rp_attempt_chained_comparison_suggestion_outer_is(Parser *self,AssocOp *capture_outer_op,BinOpKindList ks){(void)self;
        if (capture_outer_op->kind != RUST_ASSOC_Binary) return false;
        for(size_t item2=0;item2<ks.len;++item2){BinOpKind k=ks.items[item2];if (capture_outer_op->bin == k) return true;}
        return false;
    }
bool rp_attempt_chained_comparison_suggestion(Parser *self,Expr * inner_op,AssocOp outer_op){
    if (inner_op->kind != RUST_AST_EXPR_Binary) return false;
    const Expr * l1=inner_op->lhs;
    const Expr * r1=inner_op->rhs;
    if (l1->kind == RUST_AST_EXPR_Field && r1->kind != RUST_AST_EXPR_Lit) {
        bool numeric=!(!l1->ident.name.len);
        for(size_t item1=0;item1<l1->ident.name.len;++item1){char c=l1->ident.name.ptr[item1];if (c < '0' || c > '9') numeric = false;}
        if (!numeric) return false;
    }
    BinOpKind op=inner_op->binop;
    
    if ((op == RUST_BIN_Eq && rp_attempt_chained_comparison_suggestion_outer_is(self,&outer_op,(BinOpKindList){(BinOpKind[]){RUST_BIN_Eq},1})) ||
        ((op == RUST_BIN_Lt || op == RUST_BIN_Le) && rp_attempt_chained_comparison_suggestion_outer_is(self,&outer_op,(BinOpKindList){(BinOpKind[]){RUST_BIN_Lt,RUST_BIN_Le},2})) ||
        ((op == RUST_BIN_Gt || op == RUST_BIN_Ge) && rp_attempt_chained_comparison_suggestion_outer_is(self,&outer_op,(BinOpKindList){(BinOpKind[]){RUST_BIN_Gt,RUST_BIN_Ge},2})))
        return false;
    if (op == RUST_BIN_Eq && rp_attempt_chained_comparison_suggestion_outer_is(self,&outer_op,(BinOpKindList){(BinOpKind[]){RUST_BIN_Lt,RUST_BIN_Le,RUST_BIN_Gt,RUST_BIN_Ge},4})) {
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        {{
            rp_parse_expr(self);if(self->failed)goto recover_3;
        }goto done_3;recover_3:;if(self->fatal)return false;PErr caught_3=self->error;(void)caught_3;self->failed=false;{
            rp_restore_snapshot(self,snapshot);
        }done_3:;}
        return true;
    }
    if ((op == RUST_BIN_Lt || op == RUST_BIN_Le || op == RUST_BIN_Gt || op == RUST_BIN_Ge) &&
        rp_attempt_chained_comparison_suggestion_outer_is(self,&outer_op,(BinOpKindList){(BinOpKind[]){RUST_BIN_Eq},1})) {
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        {{
            rp_parse_expr(self);if(self->failed)goto recover_4;
            return true;
        }goto done_4;recover_4:;if(self->fatal)return false;PErr caught_4=self->error;(void)caught_4;self->failed=false;{
            rp_restore_snapshot(self,snapshot);
            return false;
        }done_4:;}
    }
    return false;
}
void rp_consume_tts(Parser *self,int64_t acc,Tokint64_tPairList modifier){
    while (acc > 0) {
        for(size_t item1=0;item1<modifier.len;++item1){Tokint64_tPair m=modifier.items[item1];{
            if (self->st_.token.kind == m.first) {
                acc += m.second;
                break;
            }
        }}
        if (self->st_.token.kind == RUST_TOK_Eof) break;
        rp_bump(self);if(self->failed)return ;
    }
}
bool rp_consume_fn_args(Parser *self){
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    rp_bump(self);if(self->failed)return false;  // `(`
    rp_consume_tts(self,1,(Tokint64_tPairList){(Tokint64_tPair[]){(Tokint64_tPair){RUST_TOK_OpenParen,1},(Tokint64_tPair){RUST_TOK_CloseParen,-1}},2});if(self->failed)return false;
    if (self->st_.token.kind == RUST_TOK_Eof) {
        rp_restore_snapshot(self,snapshot);
        return false;
    }
    return true;
}
void rp_check_turbofish_missing_angle_brackets(Parser *self,PathSegment * segment){
    if (!rp_may_recover(self)) return;
    if (self->st_.token.kind == RUST_TOK_PathSep && segment->args == NULL) {
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        rp_bump(self);if(self->failed)return ;
        Span lo=self->st_.token.span;
        // parse_angle_args(None) lives in path.rs and is not shared; this is
        // the same loop over lifetimes / const args / types without the
        // associated-item-constraint forms.
        AngleBracketedArgVec args=(AngleBracketedArgVec){0};
        bool ok=true;
        {{
            while (true) {
                AngleBracketedArg a=(AngleBracketedArg)INIT_AngleBracketedArg;
                if (rp_check_lifetime(self)) {
                    a.arg.kind = GenericArg_Lifetime;
                    a.arg.lifetime = rp_expect_lifetime(self);if(self->failed)goto recover_1;
                } else if (rp_check_const_arg(self)) {
                    a.arg.kind = GenericArg_Const;
                    a.arg.konst = rp_parse_const_arg(self);if(self->failed)goto recover_1;
                } else if (rp_check_type(self)) {
                    a.arg.kind = GenericArg_Type;
                    a.arg.ty = rp_parse_ty(self);if(self->failed)goto recover_1;
                } else {
                    break;
                }
                arena_push(self->arena_,&args,(a));
                {bool condition_1=(!rp_eat(self,EXP(Comma)));if(self->failed)goto recover_1;if (condition_1) break;}
            }
        }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            ok = false;
        }done_1:;}
        if (!ok) {
            rp_restore_snapshot(self,snapshot);
            return;
        }
        Span span=span_to(lo,self->st_.prev_token.span);
        while (self->st_.token.kind == RUST_TOK_Shr || self->st_.token.kind == RUST_TOK_Gt) {rp_bump(self);if(self->failed)return ;}
        if (self->st_.token.kind == RUST_TOK_OpenParen) {
            GenericArgs * ga=rust_copy(self->arena_,&(GenericArgs){0},sizeof(GenericArgs));
            ga->kind = GenericArgs_AngleBracketed;
            ga->span = span;
            ga->args = args;
            segment->args = ga;
            rp_emit(self,SV_LIT("generic parameters without surrounding angle brackets"),span);
        } else {
            rp_restore_snapshot(self,snapshot);
        }
    }
}
void rp_check_for_for_in_in_typo(Parser *self,Span unused0){(void)unused0;
    {bool condition_1=(rp_eat_keyword(self,KW(In)));if(self->failed)return ;if (condition_1) rp_emit(self,SV_LIT("expected iterable, found keyword `in`"),self->st_.prev_token.span);}
}
Expr * rp_recover_closure_body(Parser *self,PErr err,Token before,Token unused2,Token tok,Span lo,Span unused5){(void)unused5;(void)unused2;
    if (before.kind == RUST_TOK_OpenBrace && tok.kind != RUST_TOK_OpenBrace) {
        rp_emit_err(self,err);
        rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(CloseBrace)},1});if(self->failed)return NULL;
    } else if (before.kind == RUST_TOK_OpenParen && tok.kind != RUST_TOK_OpenBrace) {
        rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(CloseParen),EXP(Comma)},2});if(self->failed)return NULL;
        rp_emit_err(self,err);
    } else {
        {rp_raise(self,err);return NULL;}
    }
    return rp_mk_expr_err(self,span_to(lo,self->st_.token.span));
}
static Span rp_eat_to_tokens_part(Parser *self){ return rp_parse_token_tree(self); }
static void rp_eat_to_tokens_part_read(Parser *self,void *data,void *out){(void)data;*(Span *)out=rp_eat_to_tokens_part(self);if(self->failed)return ;}
static SpanVec rp_eat_to_tokens_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){SpanVec list={0};list.items=rp_sequence(self,data,rp_eat_to_tokens_part_read,sizeof(Span),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (SpanVec){0};list.cap=list.len;return list;}
void rp_eat_to_tokens(Parser *self,ExpTokList closes){
    {{
        rp_eat_to_tokens_part_list(self,NULL,(ExpTok){0},(ExpTok){0},closes,(TokList){0},seq_sep_none(),NULL,NULL);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return ;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
    }done_1:;}
}
void rp_recover_from_await_method_call(Parser *self){
    if (self->st_.token.kind == RUST_TOK_OpenParen && rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseParen) {
        Span lo=self->st_.token.span;
        rp_bump(self);if(self->failed)return ;  // (
        Span span=span_to(lo,self->st_.token.span);
        rp_bump(self);if(self->failed)return ;  // )
        rp_emit(self,SV_LIT("incorrect use of `await`"),span);
    }
}
void rp_recover_from_use(Parser *self){
    if (self->st_.token.kind == RUST_TOK_OpenParen && rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseParen) {
        Span lo=self->st_.token.span;
        rp_bump(self);if(self->failed)return ;  // (
        Span span=span_to(lo,self->st_.token.span);
        rp_bump(self);if(self->failed)return ;  // )
        rp_emit(self,SV_LIT("incorrect use of `use`"),span);
    }
}
Expr * rp_recover_from_inc_dec(Parser *self,Expr * unused0,bool is_inc,bool is_pre,Span op_span,bool unused4){(void)unused4;(void)unused0;
    rp_fail(self,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("Rust has no "),(is_pre ? SV_LIT("prefix") : SV_LIT("postfix"))),SV_LIT(" ")),sv_from_cstr((is_inc ? "increment" : "decrement"))),SV_LIT(" operator")),op_span);return NULL;
}
Expr * rp_recover_seq_parse_error(Parser *self,ExpTok open,ExpTok close,Span lo,PErr err){
    rp_emit_err(self,err);
    rp_consume_block(self,open,close,true);if(self->failed)return NULL;
    return rp_mk_expr_err(self,span_to(lo,self->st_.prev_token.span));
}
void rp_consume_block(Parser *self,ExpTok open,ExpTok close,bool consume_close){
    int64_t brace_depth=0;
    while (true) {
        {bool condition_1=(rp_eat(self,open));if(self->failed)return ;if (condition_1) {
            ++brace_depth;
        } else if (rp_check(self,close)) {
            if (brace_depth == 0) {
                if (consume_close) {rp_bump(self);if(self->failed)return ;}
                return;
            }
            rp_bump(self);if(self->failed)return ;
            --brace_depth;
        } else if (self->st_.token.kind == RUST_TOK_Eof) {
            return;
        } else {
            rp_bump(self);if(self->failed)return ;
        }}
    }
}
Expr * rp_try_macro_suggestion(Parser *self){
    bool is_try=rp_tok_is_keyword(self,self->st_.token,RUST_KW_Try);
    bool is_questionmark=rp_look_ahead_tok(self,1).kind == RUST_TOK_Bang;
    bool is_open=rp_look_ahead_tok(self,2).kind == RUST_TOK_OpenParen;
    if (is_try && is_questionmark && is_open) {
        Span lo=self->st_.token.span;
        rp_bump(self);if(self->failed)return NULL;  // try
        rp_bump(self);if(self->failed)return NULL;  // !
        rp_bump(self);if(self->failed)return NULL;  // (
        rp_consume_block(self,EXP(OpenParen),EXP(CloseParen),false);if(self->failed)return NULL;
        Span hi=self->st_.token.span;
        rp_bump(self);if(self->failed)return NULL;  // )
        rp_emit(self,SV_LIT("use of deprecated `try` macro"),span_to(lo,hi));
        return rp_mk_expr_err(self,span_to(lo,hi));
    }
    {rp_raise(self,rp_expected_expression_found(self));return NULL;}
}
Expr * rp_recover_incorrect_await_syntax(Parser *self,Span await_sp){
    Span hi=(Span){0};
    if (self->st_.token.kind == RUST_TOK_Bang) {
        rp_expect(self,EXP(Bang));if(self->failed)return NULL;
        rp_expect(self,EXP(OpenParen));if(self->failed)return NULL;
        rp_parse_expr(self);if(self->failed)return NULL;
        rp_expect(self,EXP(CloseParen));if(self->failed)return NULL;
        hi = self->st_.prev_token.span;
    } else {
        (void)rp_eat(self,EXP(Question));if(self->failed)return NULL;
        Expr * expr=self->st_.token.kind == RUST_TOK_OpenBrace ? rp_parse_expr_block(self,(MaybeLabel){0},self->st_.token.span,BlockCheckMode_Default)
                                                  : rp_parse_expr(self);if(self->failed)return NULL;
        hi = expr->span;
    }
    Span sp=span_to(await_sp,hi);
    rp_emit(self,SV_LIT("incorrect use of `await`"),sp);
    Expr * e=rp_mk_expr_err(self,span_to(await_sp,sp));
    return rp_maybe_recover_from_bad_qpath(self,e);
}
static bool rp_expr_to_ty_to_bound(Parser *self,const Expr * x,GenericBound * b){(void)self;
            if (x->kind != RUST_AST_EXPR_Path || x->qself != NULL) return false;
            b->kind = GenericBound_Trait;
            b->trait.trait_ref = x->path;
            b->trait.span = x->span;
            return true;
        }
Ty * rp_expr_to_ty(Parser *self,const Expr * e){
    Ty * t=NULL;
    switch (e->kind) {
    case RUST_AST_EXPR_Path:
        t = rp_mk_ty(self,e->span,RUST_AST_TY_Path);
        t->qself = e->qself;
        t->path = e->path;
        return t;
    case RUST_AST_EXPR_MacCall:
        t = rp_mk_ty(self,e->span,RUST_AST_TY_MacCall);
        t->mac = e->mac;
        return t;
    case RUST_AST_EXPR_Paren: {
        Ty * inner=rp_expr_to_ty(self,e->lhs);
        if (!inner) return NULL;
        t = rp_mk_ty(self,e->span,RUST_AST_TY_Paren);
        t->inner = inner;
        return t;
    }
    case RUST_AST_EXPR_AddrOf: {
        if (e->borrow != BorrowKind_Ref) return NULL;
        Ty * inner=rp_expr_to_ty(self,e->lhs);
        if (!inner) return NULL;
        t = rp_mk_ty(self,e->span,RUST_AST_TY_Ref);
        t->inner = inner;
        t->mutbl = e->mutbl;
        return t;
    }
    case RUST_AST_EXPR_Repeat: {
        Ty * inner=rp_expr_to_ty(self,e->lhs);
        if (!inner) return NULL;
        t = rp_mk_ty(self,e->span,RUST_AST_TY_Array);
        t->inner = inner;
        t->len = e->anon_const;
        return t;
    }
    case RUST_AST_EXPR_Array: {
        if (e->exprs.len != 1) return NULL;
        Ty * inner=rp_expr_to_ty(self,e->exprs.items[0]);
        if (!inner) return NULL;
        t = rp_mk_ty(self,e->span,RUST_AST_TY_Slice);
        t->inner = inner;
        return t;
    }
    case RUST_AST_EXPR_Tup: {
        TyPtrVec tys=(TyPtrVec){0};
        for(size_t item1=0;item1<e->exprs.len;++item1){Expr * x=e->exprs.items[item1];{
            Ty * ty=rp_expr_to_ty(self,x);
            if (!ty) return NULL;
            arena_push(self->arena_,&tys,(ty));
        }}
        t = rp_mk_ty(self,e->span,RUST_AST_TY_Tup);
        t->elems = tys;
        return t;
    }
    case RUST_AST_EXPR_Binary: {
        if (e->binop != RUST_BIN_Add) return NULL;
        
        GenericBound l, r;
        if (!rp_expr_to_ty_to_bound(self,e->lhs,&l) || !rp_expr_to_ty_to_bound(self,e->rhs,&r)) return NULL;
        t = rp_mk_ty(self,e->span,RUST_AST_TY_TraitObject);
        arena_push(self->arena_,&t->bounds,(l));
        arena_push(self->arena_,&t->bounds,(r));
        return t;
    }
    case RUST_AST_EXPR_Underscore: return rp_mk_ty(self,e->span,RUST_AST_TY_Infer);
    default: return NULL;
    }
}
Expr * rp_maybe_recover_from_bad_qpath(Parser *self,Expr * base){
    if (rp_may_recover(self) && self->st_.token.kind == RUST_TOK_PathSep) {
        // recover_from_bad_qpath
        Ty * ty=rp_expr_to_ty(self,base);
        if (ty == NULL) return base;
        Span ty_span=ty->span;
        rp_expect(self,EXP(PathSep));if(self->failed)return NULL;
        Path * path=rp_mk_path(self,(Span){0});
        rp_parse_path_segments(self,&path->segments,PathStyle_Expr,NULL);if(self->failed)return NULL;
        path->span = span_to(ty_span,self->st_.prev_token.span);
        rp_emit(self,SV_LIT("missing angle brackets in associated item path"),ty_span);
        QSelf * q=rust_copy(self->arena_,&(QSelf){0},sizeof(QSelf));
        q->ty = ty;
        q->path_span = span_shrink_to_hi(ty_span);
        q->position = 0;
        Expr * e=rp_mk_expr(self,path->span,RUST_AST_EXPR_Path);
        e->qself = q;
        e->path = path;
        return e;
    }
    return base;
}
