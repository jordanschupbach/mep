// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse.h"
typedef struct {const ParseResult *file;Str out;} Dumper;
bool ident_empty(const Ident *self){ return (!self->name.len); }
Span delim_args_span(const DelimArgs *self){ return span_to(self->open,self->close); }
bool fn_ret_ty_is_default(const FnRetTy *self){ return self->ty == NULL; }
Span item_span_with_attributes(const Item *self){
        Span s=self->span;
        for(size_t item1=0;item1<self->attrs.len;++item1){Attribute a=self->attrs.items[item1];s = span_to(s,a.span);}
        return s;
    }
Span generic_bound_span(const GenericBound *self){
    switch (self->kind) {
    case GenericBound_Trait: return self->trait.span;
    case GenericBound_Outlives: return self->lifetime.ident.span;
    case GenericBound_Use: return self->use_span;
    }
    return (Span){0};
}
static void dump_sp(Dumper *self,Span s);
static void dump_open(Dumper *self,const char * tag,Span s);
static void dump_close(Dumper *self);
static void dump_word(Dumper *self,StrView w);
static void dump_quoted(Dumper *self,StrView w);
static void dump_ident(Dumper *self,Ident id);
static void dump_attrs(Dumper *self,AttrVec as);
static void dump_delim(Dumper *self,DelimArgs d);
static void dump_mac(Dumper *self,const MacCall * m,Span s);
static void dump_path(Dumper *self,const Path * p);
static void dump_qpath(Dumper *self,const QSelf * q,const Path * p);
static void dump_anon(Dumper *self,AnonConst c);
static void dump_generic_args(Dumper *self,const GenericArgs * a);
static void dump_bounds(Dumper *self,GenericBounds bs);
static void dump_generic_params(Dumper *self,GenericParamPtrVec ps);
static void dump_generics(Dumper *self,Generics g);
static void dump_where(Dumper *self,WhereClause w);
static void dump_ty(Dumper *self,const Ty * t);
static void dump_ty_pat(Dumper *self,const TyPat * p);
static void dump_pat(Dumper *self,const Pat * p);
static void dump_lit(Dumper *self,Lit l);
static void dump_label(Dumper *self,bool has,Label l);
static void dump_expr(Dumper *self,const Expr * e);
static void dump_closure(Dumper *self,const Closure * c);
static void dump_fn_decl(Dumper *self,const FnDecl * d);
static void dump_block(Dumper *self,const Block * b);
static void dump_stmt(Dumper *self,const Stmt * s);
static void dump_vis(Dumper *self,Visibility v);
static void dump_field_def(Dumper *self,const FieldDef * f);
static void dump_variant_data(Dumper *self,VariantData d);
static void dump_use_tree(Dumper *self,const UseTree * t);
static void dump_item(Dumper *self,const Item * it);
Span generic_param_span(const GenericParam *self){
    Span s=self->ident.span;
    for(size_t item1=0;item1<self->bounds.len;++item1){GenericBound b=self->bounds.items[item1];s = span_to(s,generic_bound_span(&b));}
    if (self->default_ty) s = span_to(s,self->default_ty->span);
    if (self->kind == GenericParam_Const) {
        s = self->const_span;
        if (self->const_default && self->const_default->value) s = span_to(s,self->const_default->value->span);
    }
    return s;
}
bool param_is_self(const Param *self){
    return self->pat && self->pat->kind == RUST_AST_PAT_Ident && sv_eq(self->pat->ident.name,SV_LIT("self")) && !self->pat->ident.raw;
}
bool fn_decl_c_variadic(const FnDecl *self){
    return !(!self->inputs.len) && self->inputs.items[self->inputs.len-1]->ty && self->inputs.items[self->inputs.len-1]->ty->kind == RUST_AST_TY_CVarArgs;
}
static void dump_sp(Dumper *self,Span s){str_appendf(&self->out,"@%u..%u",s.lo,s.hi);}
static void dump_open(Dumper *self,const char * tag,Span s){
        str_push(&self->out,'(');
        str_append(&self->out,sv_from_cstr(tag));
        str_push(&self->out,' ');
        dump_sp(self,s);
    }
static void dump_close(Dumper *self){ str_push(&self->out,')'); }
static void dump_word(Dumper *self,StrView w){
        str_push(&self->out,' ');
        str_append(&self->out,w);
    }
static void dump_quoted(Dumper *self,StrView w){
        str_append(&self->out,SV_LIT(" \""));
        for(size_t item1=0;item1<w.len;++item1){char c=w.ptr[item1];{
            if (c == '"' || c == '\\') str_push(&self->out,'\\');
            if (c == '\n') {
                str_append(&self->out,SV_LIT("\\n"));
                continue;
            }
            str_push(&self->out,c);
        }}
        str_push(&self->out,'"');
    }
static void dump_ident(Dumper *self,Ident id){
        str_push(&self->out,' ');
        if (id.raw) str_append(&self->out,SV_LIT("r#"));
        str_append(&self->out,((!id.name.len)?SV_LIT("<none>"):id.name));
    }
static void dump_attrs(Dumper *self,AttrVec as){
        for(size_t item1=0;item1<as.len;++item1){Attribute a=as.items[item1];{
            dump_open(self,a.is_doc_comment ? "doc" : "attr",a.span);
            if (a.style == AttrStyle_Inner) dump_word(self,SV_LIT("inner"));
            if (a.is_doc_comment) {
                dump_quoted(self,a.doc);
            } else {
                if (a.unsafety.kind == Safety_Unsafe) dump_word(self,SV_LIT("unsafe"));
                if (a.path) dump_path(self,a.path);
                if (a.args.kind == AttrArgs_Delimited) dump_delim(self,a.args.delim);
                if (a.args.kind == AttrArgs_Eq && a.args.expr) {
                    dump_word(self,SV_LIT("="));
                    dump_expr(self,a.args.expr);
                }
            }
            dump_close(self);
        }}
    }
static void dump_delim(Dumper *self,DelimArgs d){
        dump_open(self,"tokens",delim_args_span(&d));
        str_appendf(&self->out," %lld",(long long)(d.tok_hi - d.tok_lo));
        dump_close(self);
    }
static void dump_mac(Dumper *self,const MacCall * m,Span s){
        if (!m) return;
        dump_open(self,"mac",s);
        dump_path(self,m->path);
        dump_delim(self,m->args);
        dump_close(self);
    }
static void dump_path(Dumper *self,const Path * p){
        if (!p) return;
        dump_open(self,"path",p->span);
        for(size_t item1=0;item1<p->segments.len;++item1){PathSegment seg=p->segments.items[item1];{
            dump_ident(self,seg.ident);
            if (seg.args) dump_generic_args(self,seg.args);
        }}
        dump_close(self);
    }
static void dump_qpath(Dumper *self,const QSelf * q,const Path * p){
        if (q) {
            dump_open(self,"qself",q->path_span);
            str_appendf(&self->out," %lld",(long long)(q->position));
            dump_ty(self,q->ty);
            dump_close(self);
        }
        dump_path(self,p);
    }
static void dump_anon(Dumper *self,AnonConst c){
        if (c.value) dump_expr(self,c.value);
    }
static void dump_generic_args(Dumper *self,const GenericArgs * a){
        if (a->kind == GenericArgs_AngleBracketed) {
            dump_open(self,"args",a->span);
            for(size_t item1=0;item1<a->args.len;++item1){AngleBracketedArg arg=a->args.items[item1];{
                if (arg.is_constraint && arg.constraint) {
                    const AssocItemConstraint * c=arg.constraint;
                    dump_open(self,"constraint",c->span);
                    dump_ident(self,c->ident);
                    if (c->gen_args) dump_generic_args(self,c->gen_args);
                    if (c->is_equality) {
                        if (c->term_ty)
                            dump_ty(self,c->term_ty);
                        else
                            dump_anon(self,c->term_const);
                    } else if (c->bounds) {
                        dump_bounds(self,(*c->bounds));
                    }
                    dump_close(self);
                } else if (arg.arg.kind == GenericArg_Lifetime) {
                    dump_ident(self,arg.arg.lifetime.ident);
                } else if (arg.arg.kind == GenericArg_Type) {
                    dump_ty(self,arg.arg.ty);
                } else {
                    str_append(&self->out,SV_LIT(" (const"));
                    dump_anon(self,arg.arg.konst);
                    str_append(&self->out,SV_LIT(")"));
                }
            }}
            dump_close(self);
        } else {
            dump_open(self,a->kind == GenericArgs_Parenthesized ? "paren-args" : "paren-args-elided",a->span);
            for(size_t item2=0;item2<a->inputs.len;++item2){Ty * t=a->inputs.items[item2];dump_ty(self,t);}
            if (a->output.ty) {
                dump_word(self,SV_LIT("->"));
                dump_ty(self,a->output.ty);
            }
            dump_close(self);
        }
    }
static void dump_bounds(Dumper *self,GenericBounds bs){
        for(size_t item1=0;item1<bs.len;++item1){GenericBound b=bs.items[item1];{
            if (b.kind == GenericBound_Trait) {
                dump_open(self,"bound",b.trait.span);
                TraitBoundModifiers m=b.trait.modifiers;
                if (m.constness == BoundConstnessKind_Always) dump_word(self,SV_LIT("const"));
                if (m.constness == BoundConstnessKind_Maybe) dump_word(self,SV_LIT("[const]"));
                if (m.async_) dump_word(self,SV_LIT("async"));
                if (m.polarity == BoundPolarityKind_Maybe) dump_word(self,SV_LIT("?"));
                if (m.polarity == BoundPolarityKind_Negative) dump_word(self,SV_LIT("!"));
                if (b.trait.parens) dump_word(self,SV_LIT("parens"));
                dump_generic_params(self,b.trait.bound_generic_params);
                dump_path(self,b.trait.trait_ref);
                dump_close(self);
            } else if (b.kind == GenericBound_Outlives) {
                dump_ident(self,b.lifetime.ident);
            } else {
                dump_open(self,"use",b.use_span);
                for(size_t item2=0;item2<b.use_args.len;++item2){PreciseCapturingArg a=b.use_args.items[item2];{
                    if (a.is_lifetime)
                        dump_ident(self,a.lifetime.ident);
                    else
                        dump_path(self,a.path);
                }}
                dump_close(self);
            }
        }}
    }
static void dump_generic_params(Dumper *self,GenericParamPtrVec ps){
        for(size_t item1=0;item1<ps.len;++item1){GenericParam * p=ps.items[item1];{
            const char * tag=p->kind == GenericParam_Lifetime ? "lifetime-param"
                              : p->kind == GenericParam_Type   ? "type-param"
                                                                : "const-param";
            dump_open(self,tag,generic_param_span(p));
            dump_attrs(self,p->attrs);
            dump_ident(self,p->ident);
            dump_bounds(self,p->bounds);
            if (p->default_ty) dump_ty(self,p->default_ty);
            if (p->const_ty) dump_ty(self,p->const_ty);
            if (p->const_default) dump_anon(self,(*p->const_default));
            dump_close(self);
        }}
    }
static void dump_generics(Dumper *self,Generics g){
        if ((!g.params.len) && (!g.where_clause.predicates.len) && !g.where_clause.has_where_token) return;
        dump_open(self,"generics",g.span);
        dump_generic_params(self,g.params);
        dump_where(self,g.where_clause);
        dump_close(self);
    }
static void dump_where(Dumper *self,WhereClause w){
        if (!w.has_where_token) return;
        dump_open(self,"where",w.span);
        for(size_t item1=0;item1<w.predicates.len;++item1){WherePredicate * p=w.predicates.items[item1];{
            dump_open(self,"pred",p->span);
            dump_attrs(self,p->attrs);
            dump_generic_params(self,p->bound_generic_params);
            if (p->kind == WherePredicate_Bound) dump_ty(self,p->bounded_ty);
            if (p->kind == WherePredicate_Region) dump_ident(self,p->lifetime.ident);
            if (p->kind == WherePredicate_Eq) {
                dump_ty(self,p->lhs_ty);
                dump_ty(self,p->rhs_ty);
            }
            dump_bounds(self,p->bounds);
            dump_close(self);
        }}
        dump_close(self);
    }
static void dump_ty(Dumper *self,const Ty * t){
        if (!t) return;
        dump_open(self,rust_ast_ty_kind_name(t->kind),t->span);
        switch (t->kind) {
        case RUST_AST_TY_Ptr:
        case RUST_AST_TY_Ref:
        case RUST_AST_TY_PinnedRef:
            if (t->has_lifetime) dump_ident(self,t->lifetime.ident);
            if (t->mutbl == Mutability_Mut) dump_word(self,SV_LIT("mut"));
            break;
        case RUST_AST_TY_TraitObject:
            if (t->dyn_syntax) dump_word(self,SV_LIT("dyn"));
            break;
        default:
            break;
        }
        if (t->fn_ptr) {
            const FnPtrTy * f=t->fn_ptr;
            if (f->safety.kind == Safety_Unsafe) dump_word(self,SV_LIT("unsafe"));
            if (f->ext.kind != Extern_None) dump_word(self,SV_LIT("extern"));
            dump_generic_params(self,f->generic_params);
            dump_fn_decl(self,f->decl);
        }
        dump_generic_params(self,t->generic_params);
        dump_ty(self,t->inner);
        dump_anon(self,t->len);
        for(size_t item1=0;item1<t->elems.len;++item1){Ty * e=t->elems.items[item1];dump_ty(self,e);}
        if (t->path) dump_qpath(self,t->qself,t->path);
        dump_bounds(self,t->bounds);
        if (t->mac) dump_mac(self,t->mac,t->span);
        if (t->pat) dump_ty_pat(self,t->pat);
        if (t->kind == RUST_AST_TY_FieldOf) {
            if (t->has_variant) dump_ident(self,t->variant);
            dump_ident(self,t->field);
        }
        dump_close(self);
    }
static void dump_ty_pat(Dumper *self,const TyPat * p){
        if (!p) return;
        dump_open(self,"ty-pat",p->span);
        if (p->start) dump_anon(self,(*p->start));
        if (p->kind == TyPat_Range) dump_word(self,(p->range_end == RangeEndKind_Excluded?SV_LIT(".."):SV_LIT("..=")));
        if (p->end) dump_anon(self,(*p->end));
        if (p->kind == TyPat_NotNull) dump_word(self,SV_LIT("!null"));
        for(size_t item1=0;item1<p->alts.len;++item1){TyPat * a=p->alts.items[item1];dump_ty_pat(self,a);}
        dump_close(self);
    }
static void dump_pat(Dumper *self,const Pat * p){
        if (!p) return;
        dump_open(self,rust_ast_pat_kind_name(p->kind),p->span);
        if (p->kind == RUST_AST_PAT_Ident) {
            if (p->by_ref) dump_word(self,(p->by_ref_mutbl == Mutability_Mut?SV_LIT("ref-mut"):SV_LIT("ref")));
            if (p->mutbl == Mutability_Mut) dump_word(self,SV_LIT("mut"));
            dump_ident(self,p->ident);
        }
        if (p->kind == RUST_AST_PAT_Ref && p->mutbl == Mutability_Mut) dump_word(self,SV_LIT("mut"));
        if (p->path) dump_qpath(self,p->qself,p->path);
        for(size_t item1=0;item1<p->fields.len;++item1){PatField f=p->fields.items[item1];{
            dump_open(self,"field",f.span);
            dump_attrs(self,f.attrs);
            dump_ident(self,f.ident);
            if (f.is_shorthand) dump_word(self,SV_LIT("shorthand"));
            dump_pat(self,f.pat);
            dump_close(self);
        }}
        if (p->rest != PatRest_None) dump_word(self,SV_LIT(".."));
        for(size_t item2=0;item2<p->elems.len;++item2){Pat * e=p->elems.items[item2];dump_pat(self,e);}
        if (p->expr) dump_expr(self,p->expr);
        if (p->kind == RUST_AST_PAT_Range) {
            if (p->range_lo) dump_expr(self,p->range_lo);
            dump_word(self,(p->range_end == RangeEndKind_Excluded?SV_LIT(".."):(p->range_end == RangeEndKind_IncludedDotDotDot?SV_LIT("..."):SV_LIT("..="))));
            if (p->range_hi) dump_expr(self,p->range_hi);
        }
        dump_pat(self,p->sub);
        if (p->guard && p->guard->cond) dump_expr(self,p->guard->cond);
        if (p->mac) dump_mac(self,p->mac,p->span);
        dump_close(self);
    }
static void dump_lit(Dumper *self,Lit l){
        str_push(&self->out,' ');
        str_append(&self->out,parse_result_text(self->file,l.span));
    }
static void dump_label(Dumper *self,bool has,Label l){
        if (has) dump_ident(self,l.ident);
    }
static void dump_expr(Dumper *self,const Expr * e){
        if (!e) {
            str_append(&self->out,SV_LIT(" <null>"));
            return;
        }
        dump_open(self,rust_ast_expr_kind_name(e->kind),e->span);
        dump_attrs(self,e->attrs);
        switch (e->kind) {
        case RUST_AST_EXPR_Binary: dump_word(self,sv_from_cstr(rust_ast_binop_str(e->binop))); break;
        case RUST_AST_EXPR_AssignOp: dump_word(self,sv_from_cstr(rust_ast_assignop_str(e->assignop))); break;
        case RUST_AST_EXPR_Unary: dump_word(self,sv_from_cstr(rust_ast_unop_str(e->unop))); break;
        case RUST_AST_EXPR_Lit: dump_lit(self,e->lit); break;
        case RUST_AST_EXPR_Range: dump_word(self,(e->limits == RUST_RANGE_Closed?SV_LIT("..="):SV_LIT(".."))); break;
        case RUST_AST_EXPR_AddrOf:
            if (e->borrow == BorrowKind_Raw) dump_word(self,SV_LIT("raw"));
            if (e->borrow == BorrowKind_Pin) dump_word(self,SV_LIT("pin"));
            if (e->mutbl == Mutability_Mut) dump_word(self,SV_LIT("mut"));
            break;
        case RUST_AST_EXPR_MethodCall:
            dump_ident(self,e->seg.ident);
            if (e->seg.args) dump_generic_args(self,e->seg.args);
            break;
        case RUST_AST_EXPR_Field: dump_ident(self,e->ident); break;
        case RUST_AST_EXPR_Gen:
            if (e->capture == CaptureBy_Value) dump_word(self,SV_LIT("move"));
            break;
        case RUST_AST_EXPR_ForLoop:
            if (e->for_kind == ForLoopKind_ForAwait) dump_word(self,SV_LIT("await"));
            break;
        case RUST_AST_EXPR_Match:
            if (e->match_kind == MatchKind_Postfix) dump_word(self,SV_LIT("postfix"));
            break;
        case RUST_AST_EXPR_Block:
            if (e->block && e->block->rules == BlockCheckMode_Unsafe) dump_word(self,SV_LIT("unsafe"));
            break;
        default: break;
        }
        dump_label(self,e->has_label,e->label);
        if (e->path) dump_qpath(self,e->qself,e->path);
        if (e->pat) dump_pat(self,e->pat);
        if (e->lhs) dump_expr(self,e->lhs);
        for(size_t item1=0;item1<e->exprs.len;++item1){Expr * x=e->exprs.items[item1];dump_expr(self,x);}
        if (e->ty) dump_ty(self,e->ty);
        for(size_t item2=0;item2<e->fields.len;++item2){Ident f=e->fields.items[item2];dump_ident(self,f);}
        if (e->closure) dump_closure(self,e->closure);
        if (e->block) dump_block(self,e->block);
        for(size_t item3=0;item3<e->arms.len;++item3){Arm a=e->arms.items[item3];{
            dump_open(self,"arm",a.span);
            dump_attrs(self,a.attrs);
            dump_pat(self,a.pat);
            if (a.guard) {
                dump_word(self,SV_LIT("if"));
                dump_expr(self,a.guard->cond);
            }
            if (a.body) dump_expr(self,a.body);
            dump_close(self);
        }}
        for(size_t item4=0;item4<e->struct_fields.len;++item4){ExprField f=e->struct_fields.items[item4];{
            dump_open(self,"field",f.span);
            dump_attrs(self,f.attrs);
            dump_ident(self,f.ident);
            if (f.is_shorthand) dump_word(self,SV_LIT("shorthand"));
            dump_expr(self,f.expr);
            dump_close(self);
        }}
        if (e->rest == StructRestKind_Rest) dump_word(self,SV_LIT(".."));
        if (e->rest == StructRestKind_Base) dump_word(self,SV_LIT("..base"));
        if (e->rhs) dump_expr(self,e->rhs);
        dump_anon(self,e->anon_const);
        if (e->mac) dump_mac(self,e->mac,e->span);
        dump_close(self);
    }
static void dump_closure(Dumper *self,const Closure * c){
        if (c->binder.present) dump_generic_params(self,c->binder.generic_params);
        if (c->constness.yes) dump_word(self,SV_LIT("const"));
        if (c->coroutine_kind.kind == CoroutineKind_Async) dump_word(self,SV_LIT("async"));
        if (c->movability == Movability_Static) dump_word(self,SV_LIT("static"));
        if (c->capture == CaptureBy_Value) dump_word(self,SV_LIT("move"));
        if (c->capture == CaptureBy_Use) dump_word(self,SV_LIT("use"));
        dump_fn_decl(self,c->fn_decl);
        dump_expr(self,c->body);
    }
static void dump_fn_decl(Dumper *self,const FnDecl * d){
        if (!d) return;
        str_append(&self->out,SV_LIT(" (params"));
        for(size_t item1=0;item1<d->inputs.len;++item1){Param * p=d->inputs.items[item1];{
            dump_open(self,"param",p->span);
            dump_attrs(self,p->attrs);
            dump_pat(self,p->pat);
            dump_ty(self,p->ty);
            dump_close(self);
        }}
        str_push(&self->out,')');
        if (d->output.ty) {
            dump_word(self,SV_LIT("->"));
            dump_ty(self,d->output.ty);
        }
    }
static void dump_block(Dumper *self,const Block * b){
        if (!b) return;
        dump_open(self,"block",b->span);
        for(size_t item1=0;item1<b->stmts.len;++item1){Stmt * s=b->stmts.items[item1];dump_stmt(self,s);}
        dump_close(self);
    }
static void dump_stmt(Dumper *self,const Stmt * s){
        switch (s->kind) {
        case RUST_AST_STMT_Let: {
            const Local * l=s->local;
            dump_open(self,"let",s->span);
            dump_attrs(self,l->attrs);
            if (l->is_super) dump_word(self,SV_LIT("super"));
            dump_pat(self,l->pat);
            dump_ty(self,l->ty);
            if (l->init) dump_expr(self,l->init);
            if (l->els) {
                dump_word(self,SV_LIT("else"));
                dump_block(self,l->els);
            }
            dump_close(self);
            break;
        }
        case RUST_AST_STMT_Item: dump_item(self,s->item); break;
        case RUST_AST_STMT_Expr:
            dump_open(self,"expr-stmt",s->span);
            dump_expr(self,s->expr);
            dump_close(self);
            break;
        case RUST_AST_STMT_Semi:
            dump_open(self,"semi",s->span);
            dump_expr(self,s->expr);
            dump_close(self);
            break;
        case RUST_AST_STMT_Empty:
            dump_open(self,"empty",s->span);
            dump_close(self);
            break;
        case RUST_AST_STMT_MacCall:
            dump_open(self,"mac-stmt",s->span);
            dump_attrs(self,s->mac->attrs);
            dump_word(self,(s->mac->style == MacStmtStyle_Semicolon?SV_LIT("semi"):(s->mac->style == MacStmtStyle_Braces?SV_LIT("braces"):SV_LIT("nobraces"))));
            dump_mac(self,s->mac->mac,s->span);
            dump_close(self);
            break;
        }
    }
static void dump_vis(Dumper *self,Visibility v){
        if (v.kind == Visibility_Inherited) return;
        dump_open(self,"vis",v.span);
        if (v.path) dump_path(self,v.path);
        dump_close(self);
    }
static void dump_field_def(Dumper *self,const FieldDef * f){
        dump_open(self,"field",f->span);
        dump_attrs(self,f->attrs);
        dump_vis(self,f->vis);
        if (f->has_ident) dump_ident(self,f->ident);
        dump_ty(self,f->ty);
        if (f->default_) dump_anon(self,(*f->default_));
        dump_close(self);
    }
static void dump_variant_data(Dumper *self,VariantData d){
        if (d.kind == VariantData_Unit) return;
        str_append(&self->out,(d.kind == VariantData_Struct?SV_LIT(" (struct-fields"):SV_LIT(" (tuple-fields")));
        for(size_t item1=0;item1<d.fields.len;++item1){FieldDef * f=d.fields.items[item1];dump_field_def(self,f);}
        str_push(&self->out,')');
    }
static void dump_use_tree(Dumper *self,const UseTree * t){
        if (!t) return;
        dump_open(self,"use-tree",t->span);
        dump_path(self,t->prefix);
        if (t->kind == UseTree_Glob) dump_word(self,SV_LIT("*"));
        if (t->has_rename) {
            dump_word(self,SV_LIT("as"));
            dump_ident(self,t->rename);
        }
        for(size_t item1=0;item1<t->items.len;++item1){UseTree * u=t->items.items[item1];dump_use_tree(self,u);}
        dump_close(self);
    }
static void dump_item(Dumper *self,const Item * it){
        if (!it) return;
        dump_open(self,rust_ast_item_kind_name(it->kind),it->span);
        dump_attrs(self,it->attrs);
        dump_vis(self,it->vis);
        if (it->defaultness.kind == Defaultness_Default) dump_word(self,SV_LIT("default"));
        if (it->safety.kind == Safety_Unsafe) dump_word(self,SV_LIT("unsafe"));
        if (it->safety.kind == Safety_Safe) dump_word(self,SV_LIT("safe"));
        if (it->constness.yes) dump_word(self,SV_LIT("const"));
        if (it->is_auto) dump_word(self,SV_LIT("auto"));
        if (it->mutbl == Mutability_Mut) dump_word(self,SV_LIT("mut"));
        if (it->kind == RUST_AST_ITEM_Fn) {
            FnHeader h=it->sig.header;
            if (h.constness.yes) dump_word(self,SV_LIT("const"));
            if (h.coroutine_kind.kind != CoroutineKind_None) dump_word(self,SV_LIT("async/gen"));
            if (h.safety.kind == Safety_Unsafe) dump_word(self,SV_LIT("unsafe"));
            if (h.safety.kind == Safety_Safe) dump_word(self,SV_LIT("safe"));
            if (h.ext.kind != Extern_None) dump_word(self,SV_LIT("extern"));
        }
        if (it->has_orig_name) dump_ident(self,it->orig_name);
        if (!ident_empty(&it->ident)) dump_ident(self,it->ident);
        dump_generics(self,it->generics);
        if (it->kind == RUST_AST_ITEM_Fn) dump_fn_decl(self,it->sig.decl);
        if (it->negative) dump_word(self,SV_LIT("!"));
        if (it->trait_ref) dump_path(self,it->trait_ref);
        if (it->kind == RUST_AST_ITEM_Delegation || it->kind == RUST_AST_ITEM_DelegationMac) dump_qpath(self,it->qself,it->path);
        dump_bounds(self,it->bounds);
        dump_ty(self,it->ty);
        if (it->expr) dump_expr(self,it->expr);
        dump_where(self,it->after_where_clause);
        dump_use_tree(self,it->use_tree);
        dump_variant_data(self,it->data);
        for(size_t item1=0;item1<it->variants.len;++item1){Variant * v=it->variants.items[item1];{
            dump_open(self,"variant",v->span);
            dump_attrs(self,v->attrs);
            dump_ident(self,v->ident);
            dump_variant_data(self,v->data);
            if (v->disr_expr) dump_anon(self,(*v->disr_expr));
            dump_close(self);
        }}
        if (it->kind == RUST_AST_ITEM_MacCall) dump_mac(self,it->mac,it->span);
        if (it->kind == RUST_AST_ITEM_MacroDef) dump_delim(self,it->macro_body);
        dump_block(self,it->body);
        for(size_t item2=0;item2<it->items.len;++item2){Item * sub=it->items.items[item2];dump_item(self,sub);}
        dump_close(self);
    }
Str rust_dump_crate(const ParseResult *r){
 Dumper d={.file=r};
 if(!r->crate)return str_from_cstr("(crate)");
 dump_open(&d,"crate",r->crate->inner_span);
 dump_attrs(&d,r->crate->attrs);
 for(size_t i=0;i<r->crate->items.len;i++){
 str_append_cstr(&d.out,"\n ");
 dump_item(&d,r->crate->items.items[i]);
 }
 dump_close(&d);str_push(&d.out,'\n');return d.out;
}
Str rust_dump_expr(const ParseResult *r,const Expr *e){
 Dumper d={.file=r};dump_expr(&d,e);
 if(d.out.len && d.out.ptr[0]==' ')str_erase(&d.out,0,1);
 return d.out;
}
