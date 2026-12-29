// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
typedef enum {WrongKw_None,WrongKw_Duplicated,WrongKw_Misplaced,WrongKw_MisplacedDisallowedQualifier} WrongKw;
typedef enum {SK_Value,SK_Region,SK_Pinned,SK_Explicit} SK;
static bool ascii_eq_ignore_case(StrView a,StrView b);
static const char * item_descr(ItemKind k);
static const char * item_article(ItemKind k);
static StrView path_to_string(Parser *self,const Path * p);
static StrView vis_to_string(Parser *self,Visibility vis);
static bool ascii_eq_ignore_case(StrView a,StrView b){
    if (a.len != b.len) return false;
    for (size_t i=0; i < a.len; ++i) {
        unsigned char x=((unsigned char)a.ptr[i]);
        unsigned char y=((unsigned char)b.ptr[i]);
        if (tolower(x) != tolower(y)) return false;
    }
    return true;
}
static const char * item_descr(ItemKind k){
    switch (k) {
    case RUST_AST_ITEM_ExternCrate: return "extern crate";
    case RUST_AST_ITEM_Use: return "`use` import";
    case RUST_AST_ITEM_Static: return "static item";
    case RUST_AST_ITEM_Const: return "constant item";
    case RUST_AST_ITEM_ConstBlock: return "const block";
    case RUST_AST_ITEM_Fn: return "function";
    case RUST_AST_ITEM_Mod: return "module";
    case RUST_AST_ITEM_ForeignMod: return "extern block";
    case RUST_AST_ITEM_GlobalAsm: return "global asm item";
    case RUST_AST_ITEM_TyAlias: return "type alias";
    case RUST_AST_ITEM_Enum: return "enum";
    case RUST_AST_ITEM_Struct: return "struct";
    case RUST_AST_ITEM_Union: return "union";
    case RUST_AST_ITEM_Trait: return "trait";
    case RUST_AST_ITEM_TraitAlias: return "trait alias";
    case RUST_AST_ITEM_MacCall: return "item macro invocation";
    case RUST_AST_ITEM_MacroDef: return "macro definition";
    case RUST_AST_ITEM_Impl: return "implementation";
    case RUST_AST_ITEM_Delegation: return "delegated function";
    case RUST_AST_ITEM_DelegationMac: return "delegation";
    }
    return "item";
}
static const char * item_article(ItemKind k){
    switch (k) {
    case RUST_AST_ITEM_ExternCrate:
    case RUST_AST_ITEM_ForeignMod:
    case RUST_AST_ITEM_MacCall:
    case RUST_AST_ITEM_Enum:
    case RUST_AST_ITEM_Impl: return "an";
    default: return "a";
    }
}
static StrView path_to_string(Parser *self,const Path * p){
    StrView s=SV_LIT("");
    if (p == NULL) return s;
    bool first=true;
    for(size_t item1=0;item1<p->segments.len;++item1){PathSegment seg=p->segments.items[item1];{
        if (sv_eq(seg.ident.name,SV_LIT("{{root}}"))) {
            first = false;
            continue;
        }
        if (!first) s=rust_concat(self->arena_,s,SV_LIT("::"));
        first = false;
        if (seg.ident.raw) s=rust_concat(self->arena_,s,SV_LIT("r#"));
        s=rust_concat(self->arena_,s,seg.ident.name);
    }}
    return s;
}
static StrView vis_to_string(Parser *self,Visibility vis){
    switch (vis.kind) {
    case Visibility_Public: return SV_LIT("pub");
    case Visibility_Restricted:
        return rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("pub("),(vis.shorthand ? SV_LIT("") : SV_LIT("in "))),path_to_string(self,vis.path)),SV_LIT(")"));
    case Visibility_Inherited: return SV_LIT("");
    }
    return SV_LIT("");
}
bool rp_tok_is_keyword_case(Parser *self,Token t,Kw k,Case c){
    if (rp_tok_is_keyword(self,t,k)) return true;
    return c == Case_Insensitive && t.kind == RUST_TOK_Ident && !t.raw && ascii_eq_ignore_case(t.sym,sv_from_cstr(rust_lex_kw_str(k)));
}
static RustLexTokenKind rp_tree_look_ahead_part(const void * opaque,uint32_t idx){Parser *self=(Parser*)opaque;if(self->failed)return (RustLexTokenKind){0};
            return ((RustLexTokenKind)((const Parser *)opaque)->toks_[idx].kind);
        }
bool rp_tree_look_ahead(Parser *self,size_t dist,TreeAhead * out){
    uint32_t index=0;
    if (!rust_parse_tree_lookahead(rp_tree_look_ahead_part,self,self->partner_,self->st_.cursor.pos,self->tok_hi_,dist,&index,&out->delimited)) return false;
    out->tok = self->toks_[index];
    return true;
}
void rp_expect_semi(Parser *self){
    {bool condition_1=(rp_eat(self,EXP(Semi)) || rp_recover_colon_as_semi(self));if(self->failed)return ;if (condition_1) return;}
    rp_expect(self,EXP(Semi));if(self->failed)return ;  // Error unconditionally
}
bool rp_recover_colon_as_semi(Parser *self){
    if (rp_may_recover(self) && self->st_.token.kind == RUST_TOK_Colon) {
        Span colon=self->st_.token.span;
        bool next_line=(rp_look_ahead_tok(self,1).span.lo > colon.lo && rp_is_multiline(self,(Span){colon.lo,rp_look_ahead_tok(self,1).span.lo}));
        if (next_line) {
            rp_emit(self,SV_LIT("statements are terminated with a semicolon"),self->st_.token.span);
            rp_bump(self);if(self->failed)return false;
            return true;
        }
    }
    return false;
}
bool rp_maybe_consume_incorrect_semicolon(Parser *self,const Item * previous_item){
    (void)previous_item;  // only changes a help message
    if (self->st_.token.kind != RUST_TOK_Semi) return false;
    rp_emit(self,SV_LIT("expected item, found `;`"),self->st_.token.span);
    rp_bump(self);if(self->failed)return false;
    return true;
}
Param * rp_dummy_arg(Parser *self,Ident ident){
    Pat * pat=rp_mk_pat(self,ident.span,RUST_AST_PAT_Ident);
    pat->ident = ident;
    Param * p=rust_copy(self->arena_,&(Param){0},sizeof(Param));
    p->pat = pat;
    p->ty = rp_mk_ty(self,ident.span,RUST_AST_TY_Err);
    p->span = ident.span;
    return p;
}
void rp_eat_incorrect_doc_comment_for_param_type(Parser *self){
    if (self->st_.token.kind == RUST_TOK_DocComment) {
        rp_emit(self,SV_LIT("documentation comments cannot be applied to a function parameter's type"),self->st_.token.span);
        rp_bump(self);if(self->failed)return ;
    } else if (self->st_.token.kind == RUST_TOK_Pound && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBracket)) {
        Span lo=self->st_.token.span;
        // Skip every token until next possible arg.
        while (self->st_.token.kind != RUST_TOK_CloseBracket && self->st_.token.kind != RUST_TOK_Eof) {rp_bump(self);if(self->failed)return ;}
        Span sp=span_to(lo,self->st_.token.span);
        rp_bump(self);if(self->failed)return ;
        rp_emit(self,SV_LIT("attributes cannot be applied to a function parameter's type"),sp);
    }
}
bool rp_parameter_without_type(Parser *self,Pat * pat,bool require_name,bool first_param,Ident * out){
    (void)first_param;
    // If we find a pattern followed by an identifier, it could be an (incorrect)
    // C-style parameter declaration.
    if (rp_check_ident(self) &&
        (rp_look_ahead_tok(self,1).kind == RUST_TOK_Comma || rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseParen)) {
        // `fn foo(String s) {}`
        (*out) = rp_parse_ident_common(self,true);if(self->failed)return false;
        return true;
    }
    if (require_name &&
        (self->st_.token.kind == RUST_TOK_Comma || self->st_.token.kind == RUST_TOK_Lt || self->st_.token.kind == RUST_TOK_CloseParen)) {
        Ident ident=(Ident){0};
        if (pat->kind == RUST_AST_PAT_Ident) {
            ident = pat->ident;
        } else if (pat->kind == RUST_AST_PAT_Ref && pat->sub != NULL && pat->sub->kind == RUST_AST_PAT_Ref) {
            // `fn foo(&&self)`-like: only a suggestion when it ends in a `self` path.
            const Pat * inner=pat;
            while (inner->kind == RUST_AST_PAT_Ref && inner->sub != NULL) inner = inner->sub;
            if (inner->kind == RUST_AST_PAT_Path && inner->path != NULL && !(!inner->path->segments.len) &&
                sv_eq(inner->path->segments.items[0].ident.name,SV_LIT("self")) && !inner->path->segments.items[0].ident.raw)
                return false;
            return false;
        } else if (pat->kind == RUST_AST_PAT_Ref && pat->sub != NULL && pat->sub->kind == RUST_AST_PAT_Ident) {
            ident = pat->sub->ident;
        } else {
            return false;
        }
        if (self->st_.token.kind == RUST_TOK_Lt) return false;
        (*out) = ident;
        return true;
    }
    return false;
}
PatPtrTyPtrPair rp_recover_arg_parse(Parser *self){
    Pat * pat=rp_parse_pat_no_top_alt(self,Expected_ArgumentName,PatternLocation_None);if(self->failed)return (PatPtrTyPtrPair){0};
    rp_expect(self,EXP(Colon));if(self->failed)return (PatPtrTyPtrPair){0};
    Ty * ty=rp_parse_ty(self);if(self->failed)return (PatPtrTyPtrPair){0};
    rp_emit(self,SV_LIT("patterns aren't allowed in methods without bodies"),pat->span);
    // Pretend the pattern is `_`, to avoid duplicate errors from AST validation.
    Pat * wild=rp_mk_pat(self,pat->span,RUST_AST_PAT_Wild);
    return (PatPtrTyPtrPair){wild,ty};
}
Param * rp_recover_bad_self_param(Parser *self,Param * param){
    Span span=param->pat->span;
    rp_emit(self,SV_LIT("unexpected `self` parameter in function"),span);
    param->ty->kind = RUST_AST_TY_Err;
    return param;
}
void rp_deduplicate_recovered_params_names(Parser *self,ParamPtrVec * fn_inputs){
    StrViewVec seen=(StrViewVec){0};
    for(size_t item1=0;item1<fn_inputs->len;++item1){Param * input=fn_inputs->items[item1];{
        if (input->pat->kind == RUST_AST_PAT_Ident && input->ty->kind == RUST_AST_TY_Err) {
            StrView name=input->pat->ident.name;
            bool dup=false;
            for(size_t item2=0;item2<seen.len;++item2){StrView s=seen.items[item2];if (sv_eq(s,name)) dup = true;}
            if (dup) input->pat->kind = RUST_AST_PAT_Wild;
            arena_push(self->arena_,&seen,(name));
        }
    }}
}
Span rp_guess_head_span(Parser *self,Span sp){
    StrView t=rp_text(self,sp);
    size_t brace=sv_find_char(t,'{',0);
    if (brace == SV_NPOS) return sp;
    size_t end=brace;
    while (end > 0 && (t.ptr[end - 1] == ' ' || t.ptr[end - 1] == '\t' || t.ptr[end - 1] == '\n' || t.ptr[end - 1] == '\r')) --end;
    return (Span){sp.lo,sp.lo + ((uint32_t)end)};
}
Crate * rp_parse_crate_mod(Parser *self){
    ModParse m=rp_parse_mod(self,EXP(Eof));if(self->failed)return NULL;
    Crate * c=rust_copy(self->arena_,&(Crate){0},sizeof(Crate));
    c->attrs = m.attrs;
    c->items = m.items;
    c->inner_span = m.inner_span;
    return c;
}
Item * rp_parse_item_mod(Parser *self,AttrVec * attrs){
    Safety safety=rp_parse_safety(self,Case_Sensitive);if(self->failed)return NULL;
    rp_expect_keyword(self,KW(Mod));if(self->failed)return NULL;
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;
    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_Mod;
    item->safety = safety;
    item->ident = ident;
    {bool condition_1=(rp_eat(self,EXP(Semi)));if(self->failed)return NULL;if (condition_1) {
        item->mod_inline = false;
    } else {
        rp_expect(self,EXP(OpenBrace));if(self->failed)return NULL;
        ModParse m=rp_parse_mod(self,EXP(CloseBrace));if(self->failed)return NULL;
        for(size_t item1=0;item1<m.attrs.len;++item1){Attribute *a=&m.attrs.items[item1];arena_push(self->arena_,attrs,((*a)));}
        item->mod_inline = true;
        item->items = m.items;
        item->mod_inner_span = m.inner_span;
    }}
    return item;
}
typedef struct {Parser * parser;ItemPtrVec * items;} rp_parse_mod_context;
static bool rp_parse_mod_part(void * opaque){Parser *self=((rp_parse_mod_context*)opaque)->parser;if(self->failed)return false;
            rp_parse_mod_context * ctx=((rp_parse_mod_context *)opaque);
            return rp_maybe_consume_incorrect_semicolon(ctx->parser,(!ctx->items->len) ? NULL : ctx->items->items[ctx->items->len-1]);
        }
static bool rp_parse_mod_part_2(void * opaque){Parser *self=((rp_parse_mod_context*)opaque)->parser;if(self->failed)return false;
            rp_parse_mod_context * ctx=((rp_parse_mod_context *)opaque);
            Item * item=rp_parse_item(ctx->parser,ForceCollect_No,AllowConstBlockItems_Yes);if(self->failed)return false;
            if (!item) return false;
            arena_push(self->arena_,ctx->items,(item));
            return true;
        }
ModParse rp_parse_mod(Parser *self,ExpTok term){
    Span lo=self->st_.token.span;
    ModParse m=(ModParse){0};
    m.attrs = rp_parse_inner_attributes(self);if(self->failed)return (ModParse){0};

    rp_parse_mod_context context={.parser=self,.items=&m.items};
    static const RustParseModuleOps ops={
        rp_parse_mod_part,
        rp_parse_mod_part_2,
    };
    rust_parse_module_items(&ops,&context);if(self->failed)return (ModParse){0};

    {bool condition_1=(!rp_eat(self,term));if(self->failed)return (ModParse){0};if (condition_1) {
        StrView token_str=rp_token_descr(self,self->st_.token);
        {bool condition_2=(!rp_maybe_consume_incorrect_semicolon(self,(!m.items.len) ? NULL : m.items.items[m.items.len-1]));if(self->failed)return (ModParse){0};if (condition_2) {
            rp_fail(self,rust_concat(self->arena_,SV_LIT("expected item, found "),token_str),self->st_.token.span);return (ModParse){0};
        }}
    }}

    m.inner_span = span_to(lo,self->st_.prev_token.span);
    return m;
}
Item * rp_parse_item(Parser *self,ForceCollect force_collect,AllowConstBlockItems allow_const_block_items){
    FnParseMode fn_parse_mode=(FnParseMode){.req_name=ReqName_Always,.context=FnContext_Free,.req_body=true};
    return rp_parse_item_(self,fn_parse_mode,force_collect,allow_const_block_items);
}
Item * rp_parse_item_(Parser *self,FnParseMode fn_parse_mode,ForceCollect force_collect,AllowConstBlockItems const_block_items_allowed){
    rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
    return rp_parse_item_common(self,attrs,true,false,fn_parse_mode,force_collect,const_block_items_allowed);
}
static Item * rp_parse_item_common_inner(Parser *self,AttrWrapper attrs_w,bool mac_allowed,bool attrs_allowed,FnParseMode fn_parse_mode,ForceCollect force_collect,AllowConstBlockItems allow_const_block_items){
    (void)force_collect;
    
    AttrVec attrs=attrs_w.attrs;
    Span lo=self->st_.token.span;
    Visibility vis=rp_parse_visibility(self,FollowedByType_No);if(self->failed)return NULL;
    Defaultness def=rp_parse_defaultness(self);if(self->failed)return NULL;
    Item * item=rp_parse_item_kind(self,&attrs,mac_allowed,allow_const_block_items,lo,vis,&def,fn_parse_mode,Case_Sensitive);if(self->failed)return NULL;
    if (item != NULL) {
        rp_error_on_unconsumed_default(self,def,item->kind);
        item->span = span_to(lo,self->st_.prev_token.span);
        item->attrs = attrs;
        item->vis = vis;
        return item;
    }

    // At this point, we have failed to parse an item.
    if (vis.kind != Visibility_Inherited) {
        // MisspelledKw is a subdiagnostic.
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("visibility `"),vis_to_string(self,vis)),SV_LIT("` is not followed by an item")),vis.span);
    }

    if (def.kind == Defaultness_Default) {
        rp_emit(self,SV_LIT("`default` is not followed by an item"),def.span);
    } else if (def.kind == Defaultness_Final) {
        rp_emit(self,SV_LIT("`final` is not followed by an item"),def.span);
    }

    if (!attrs_allowed) {rp_recover_attrs_no_item(self,attrs);if(self->failed)return NULL;}
    return NULL;
}
Item * rp_parse_item_common(Parser *self,AttrWrapper attrs_w,bool mac_allowed,bool attrs_allowed,FnParseMode fn_parse_mode,ForceCollect force_collect,AllowConstBlockItems allow_const_block_items){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return NULL;}++self->depth_;Item * value=rp_parse_item_common_inner(self,attrs_w,mac_allowed,attrs_allowed,fn_parse_mode,force_collect,allow_const_block_items);--self->depth_;return value;}
void rp_error_on_unconsumed_default(Parser *self,Defaultness def,ItemKind kind){
    if (def.kind == Defaultness_Default) {
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,sv_from_cstr(item_article(kind)),SV_LIT(" ")),sv_from_cstr(item_descr(kind))),SV_LIT(" cannot be `default`")),def.span);
    } else if (def.kind == Defaultness_Final) {
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,sv_from_cstr(item_article(kind)),SV_LIT(" ")),sv_from_cstr(item_descr(kind))),SV_LIT(" cannot be `final`")),def.span);
    }
}
static Defaultness rp_parse_item_kind_def_(Parser *self,Defaultness * *capture_def){(void)self;
        Defaultness d=(*(*capture_def));
        (*(*capture_def)) = (Defaultness){0};
        return d;
    }
Item * rp_parse_item_kind(Parser *self,AttrVec * attrs,bool macros_allowed,AllowConstBlockItems allow_const_block_items,Span lo,Visibility vis,Defaultness * def,FnParseMode fn_parse_mode,Case c){
    bool check_pub=def->kind == Defaultness_Implicit;
    

    Item * info=NULL;
    Constness const_kw=(Constness){0};
    MaybeSafety static_safety=(MaybeSafety){0};
    int reuse=0;
    int macro_rules=0;
    {bool condition_1=(!rp_is_use_closure(self) && rp_eat_keyword_case(self,KW(Use),c));if(self->failed)return NULL;if (condition_1) {
        // USE ITEM
        info = rp_parse_use_item(self);if(self->failed)return NULL;
    } else if (rp_check_fn_front_matter(self,check_pub,c)) {
        // FUNCTION ITEM
        Defaultness defaultness=rp_parse_item_kind_def_(self,&def);
        FnParts f=rp_parse_fn(self,attrs,fn_parse_mode,lo,vis,c);if(self->failed)return NULL;
        info = rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
        info->kind = RUST_AST_ITEM_Fn;
        info->defaultness = defaultness;
        info->ident = f.ident;
        info->sig = f.sig;
        info->generics = f.generics;
        info->contract = f.contract;
        info->body = f.body;
    } else {bool condition_2=(rp_eat_keyword_case(self,KW(Extern),c));if(self->failed)return NULL;if (condition_2) {
        {bool condition_3=(rp_eat_keyword_case(self,KW(Crate),c));if(self->failed)return NULL;if (condition_3) {
            // EXTERN CRATE
            info = rp_parse_item_extern_crate(self);if(self->failed)return NULL;
        } else {
            // EXTERN BLOCK
            info = rp_parse_item_foreign_mod(self,attrs,(Safety){0});if(self->failed)return NULL;
        }}
    } else if (rp_is_unsafe_foreign_mod(self)) {
        // EXTERN BLOCK
        Safety safety=rp_parse_safety(self,Case_Sensitive);if(self->failed)return NULL;
        rp_expect_keyword(self,KW(Extern));if(self->failed)return NULL;
        info = rp_parse_item_foreign_mod(self,attrs,safety);if(self->failed)return NULL;
    } else {bool condition_4=((static_safety=rp_parse_global_static_front_matter(self,c)).has);if(self->failed)return NULL;if (condition_4) {
        // STATIC ITEM
        Mutability mutability=rp_parse_mutability(self);if(self->failed)return NULL;
        info = rp_parse_static_item(self,static_safety.value,mutability);if(self->failed)return NULL;
    } else if (rp_check_keyword_case(self,KW(Trait),c) || rp_check_trait_front_matter(self)) {
        // TRAIT ITEM
        info = rp_parse_item_trait(self,attrs,lo);if(self->failed)return NULL;
    } else if (rp_check_impl_frontmatter(self,0)) {
        // IMPL ITEM
        info = rp_parse_item_impl(self,attrs,rp_parse_item_kind_def_(self,&def),false);if(self->failed)return NULL;
    } else if ((allow_const_block_items == AllowConstBlockItems_Yes ||
                allow_const_block_items == AllowConstBlockItems_DoesNotMatter) &&
               rp_check_inline_const(self,0)) {
        // CONST BLOCK ITEM
        info = rp_parse_const_block_item(self);if(self->failed)return NULL;
    } else {bool condition_5=((const_kw = rp_parse_constness(self,c)).yes);if(self->failed)return NULL;if (condition_5) {
        // CONST ITEM
        rp_recover_const_mut(self,const_kw.span);if(self->failed)return NULL;
        rp_recover_missing_kw_before_item(self);if(self->failed)return NULL;
        ConstParts cp=rp_parse_const_item(self,false,const_kw.span);if(self->failed)return NULL;
        info = rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
        info->kind = RUST_AST_ITEM_Const;
        info->defaultness = rp_parse_item_kind_def_(self,&def);
        info->ident = cp.ident;
        info->generics = cp.generics;
        info->ty = cp.ty;
        info->expr = cp.rhs;
    } else if ((reuse = rp_is_reuse_item(self)) != 0) {
        info = rp_parse_item_delegation(self,attrs,rp_parse_item_kind_def_(self,&def),reuse);if(self->failed)return NULL;
    } else if (rp_check_keyword_case(self,KW(Mod),c) || (rp_check_keyword_case(self,KW(Unsafe),c) && rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Mod},1}))) {
        // MODULE ITEM
        info = rp_parse_item_mod(self,attrs);if(self->failed)return NULL;
    } else {bool condition_6=(rp_eat_keyword_case(self,KW(Type),c));if(self->failed)return NULL;if (condition_6) {
        Constness tc=rp_parse_constness(self,c);if(self->failed)return NULL;
        if (tc.yes) {
            // TYPE CONST (mgca)
            rp_recover_const_mut(self,tc.span);if(self->failed)return NULL;
            rp_recover_missing_kw_before_item(self);if(self->failed)return NULL;
            ConstParts cp=rp_parse_const_item(self,true,tc.span);if(self->failed)return NULL;
            info = rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
            info->kind = RUST_AST_ITEM_Const;
            info->defaultness = rp_parse_item_kind_def_(self,&def);
            info->ident = cp.ident;
            info->generics = cp.generics;
            info->ty = cp.ty;
            info->expr = cp.rhs;
            info->type_const = cp.type_const;
        } else {
            // TYPE ITEM
            info = rp_parse_type_alias(self,rp_parse_item_kind_def_(self,&def));if(self->failed)return NULL;
        }
    } else {bool condition_7=(rp_eat_keyword_case(self,KW(Enum),c));if(self->failed)return NULL;if (condition_7) {
        // ENUM ITEM
        info = rp_parse_item_enum(self);if(self->failed)return NULL;
    } else {bool condition_8=(rp_eat_keyword_case(self,KW(Struct),c));if(self->failed)return NULL;if (condition_8) {
        // STRUCT ITEM
        info = rp_parse_item_struct(self);if(self->failed)return NULL;
    } else if (rp_is_kw_followed_by_ident(self,RUST_KW_Union)) {
        // UNION ITEM
        rp_bump(self);if(self->failed)return NULL;  // `union`
        info = rp_parse_item_union(self);if(self->failed)return NULL;
    } else if (rp_is_builtin(self)) {
        // parse_item_builtin: no builtin items are recognised.
        return NULL;
    } else {bool condition_9=(rp_eat_keyword_case(self,KW(Macro),c));if(self->failed)return NULL;if (condition_9) {
        // MACROS 2.0 ITEM
        info = rp_parse_item_decl_macro(self,lo);if(self->failed)return NULL;
    } else if ((macro_rules = rp_is_macro_rules_item(self)) != 0) {
        // MACRO_RULES ITEM
        info = rp_parse_item_macro_rules(self,vis,macro_rules == 1);if(self->failed)return NULL;
    } else if (rp_isnt_macro_invocation(self) &&
               (rp_tok_is_ident_named(self,self->st_.token,SV_LIT("import")) || rp_tok_is_ident_named(self,self->st_.token,SV_LIT("using")) ||
                rp_tok_is_ident_named(self,self->st_.token,SV_LIT("include")) || rp_tok_is_ident_named(self,self->st_.token,SV_LIT("require")))) {
        return rp_recover_import_as_use(self);
    } else if (rp_isnt_macro_invocation(self) && vis.kind == Visibility_Public) {
        rp_recover_missing_kw_before_item(self);if(self->failed)return NULL;
        return NULL;
    } else if (rp_isnt_macro_invocation(self) && c == Case_Sensitive) {
        // Recover wrong cased keywords
        return rp_parse_item_kind(self,attrs,macros_allowed,allow_const_block_items,lo,vis,def,fn_parse_mode,Case_Insensitive);
    } else if (macros_allowed && rp_check_path(self)) {
        if (rp_isnt_macro_invocation(self)) {rp_recover_missing_kw_before_item(self);if(self->failed)return NULL;}
        // MACRO INVOCATION ITEM
        MacCall * mac=rp_parse_item_macro(self,vis);if(self->failed)return NULL;
        info = rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
        info->kind = RUST_AST_ITEM_MacCall;
        info->mac = mac;
    } else {
        return NULL;
    }}}}}}}}}
    return info;
}
Item * rp_recover_import_as_use(Parser *self){
    Span span=self->st_.token.span;
    StrView token_name=rp_token_descr(self,self->st_.token);
    ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
    rp_bump(self);if(self->failed)return NULL;
    {{
        Item * u=rp_parse_use_item(self);if(self->failed)goto recover_1;
        rp_emit(self,rust_concat(self->arena_,SV_LIT("expected item, found "),token_name),span);
        return u;
    }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        rp_restore_snapshot(self,snapshot);
        return NULL;
    }done_1:;}
    return NULL;
}
Item * rp_parse_use_item(Parser *self){
    UseTree * tree=rp_parse_use_tree(self);if(self->failed)return NULL;
    // expect_semi's error only gains a note on failure.
    rp_expect_semi(self);if(self->failed)return NULL;
    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_Use;
    item->use_tree = tree;
    return item;
}
bool rp_is_path_start_item(Parser *self){
    return rp_is_kw_followed_by_ident(self,RUST_KW_Union)  // no: `union::b`, yes: `union U { .. }`
           || rp_is_reuse_item(self) != 0              // yes: `reuse impl Trait for Struct { self.0 }`, yes: `reuse some_path::foo;`
           || rp_check_trait_front_matter(self)       // no: `auto::b`, yes: `auto trait X { .. }`
           || rp_is_async_fn(self)                    // no(2015): `async::b`, yes: `async fn`
           || rp_is_macro_rules_item(self) != 0;      // no: `macro_rules::b`, yes: `macro_rules! mac`
}
int rp_is_reuse_item(Parser *self){
    if (!rp_tok_is_keyword(self,self->st_.token,RUST_KW_Reuse)) return 0;
    // no: `reuse ::path` for compatibility reasons with macro invocations
    if ((rp_tok_is_path_start(self,rp_look_ahead_tok(self,1)) && rp_look_ahead_tok(self,1).kind != RUST_TOK_PathSep)) return 1;
    if (rp_check_impl_frontmatter(self,1)) return 2;
    return 0;
}
bool rp_isnt_macro_invocation(Parser *self){
    return rp_check_ident(self) && (rp_look_ahead_tok(self,1).kind != RUST_TOK_Bang && rp_look_ahead_tok(self,1).kind != RUST_TOK_PathSep);
}
void rp_recover_missing_kw_before_item(Parser *self){
    bool is_pub=rp_tok_is_keyword(self,self->st_.prev_token,RUST_KW_Pub);
    bool is_const=rp_tok_is_keyword(self,self->st_.prev_token,RUST_KW_Const);
    Span ident_span=self->st_.token.span;
    Span span=is_pub ? span_to(self->st_.prev_token.span,ident_span) : ident_span;

    if (!(rp_tok_is_ident(self,self->st_.token) &&
          (!is_const || (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenParen)) &&
          (rp_look_ahead_tok(self,1).kind == RUST_TOK_Lt || rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBrace || rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenParen)))
        return;
    (void)rp_parse_ident_common(self,true);if(self->failed)return ;

    bool found_generics=false;
    if (rp_check(self,EXP(Lt))) {
        found_generics = true;
        rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(Gt)},1});if(self->failed)return ;
        rp_bump(self);if(self->failed)return ;  // `>`
    }

    const char * err=NULL;
    if (rp_check(self,EXP(OpenBrace))) {
        // possible struct or enum definition where `struct` or `enum` was forgotten
        if ((rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseBrace)) {
            // `S {}` could be unit enum or struct
            err = "missing `enum` or `struct` for enum or struct definition";
        } else if ((rp_look_ahead_tok(self,2).kind == RUST_TOK_Colon) ||
                   (rp_look_ahead_tok(self,3).kind == RUST_TOK_Colon)) {
            // `S { f:` or `S { pub f:`
            err = "missing `struct` for struct definition";
        } else {
            err = "missing `enum` for enum definition";
        }
    } else if (rp_check(self,EXP(OpenParen))) {
        // possible function or tuple struct definition where `fn` or `struct` was forgotten
        rp_bump(self);if(self->failed)return ;  // `(`
        bool is_method=rp_recover_self_param(self);if(self->failed)return ;

        rp_consume_block(self,EXP(OpenParen),EXP(CloseParen),true);if(self->failed)return ;

        if (rp_check(self,EXP(RArrow)) || rp_check(self,EXP(OpenBrace))) {
            rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(OpenBrace)},1});if(self->failed)return ;
            rp_bump(self);if(self->failed)return ;  // `{`
            rp_consume_block(self,EXP(OpenBrace),EXP(CloseBrace),true);if(self->failed)return ;
            err = is_method ? "missing `fn` for method definition" : "missing `fn` for function definition";
        } else if (is_pub && rp_check(self,EXP(Semi))) {
            err = "missing `struct` for struct definition";
        } else {
            err = "missing `fn` or `struct` for function or struct definition";
        }
    } else if (found_generics) {
        err = "missing `fn` or `struct` for function or struct definition";
    }
    if (err != NULL) {rp_fail(self,sv_from_cstr(err),span);return ;}
}
MacCall * rp_parse_item_macro(Parser *self,Visibility vis){
    Path * path=rp_parse_path(self,PathStyle_Mod);if(self->failed)return NULL;  // `foo::bar`
    rp_expect(self,EXP(Bang));if(self->failed)return NULL;                        // `!`
    DelimArgs args=rp_parse_delim_args(self);if(self->failed)return NULL;      // its error only gains a suggestion
    rp_eat_semi_for_macro_if_needed(self,args);if(self->failed)return NULL;
    rp_complain_if_pub_macro(self,vis,false);
    MacCall * m=rust_copy(self->arena_,&(MacCall){0},sizeof(MacCall));
    m->path = path;
    m->args = args;
    return m;
}
void rp_recover_attrs_no_item(Parser *self,AttrVec attrs){
    if ((!attrs.len)) return;
    Attribute end=attrs.items[attrs.len-1];
    const char * msg=end.is_doc_comment ? "expected item after doc comment" : "expected item after attributes";
    rp_fail(self,sv_from_cstr(msg),end.span);return ;
}
bool rp_is_async_fn(Parser *self){ return rp_tok_is_keyword(self,self->st_.token,RUST_KW_Async) && rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Fn},1}); }
bool rp_parse_polarity(Parser *self,Span * neg_span){
    // Disambiguate `impl !Trait for Type { ... }` and `impl ! { ... }` for the never type.
    if (rp_check(self,EXP(Bang)) && (rp_tok_can_begin_type(self,rp_look_ahead_tok(self,1)))) {
        rp_bump(self);if(self->failed)return false;  // `!`
        (*neg_span) = self->st_.prev_token.span;
        return true;
    }
    return false;
}
Item * rp_parse_item_impl(Parser *self,AttrVec * attrs,Defaultness defaultness,bool is_reuse){
    Constness constness=rp_parse_constness(self,Case_Sensitive);if(self->failed)return NULL;
    Safety safety=rp_parse_safety(self,Case_Sensitive);if(self->failed)return NULL;
    rp_expect_keyword(self,KW(Impl));if(self->failed)return NULL;

    // First, parse generic parameters if necessary.
    Generics generics=(Generics){0};
    if (rp_choose_generics_over_qpath(self,0)) {
        generics = rp_parse_generics(self);if(self->failed)return NULL;
    } else {
        generics.span = span_shrink_to_hi(self->st_.prev_token.span);
    }

    if (!constness.yes) {constness = rp_parse_constness(self,Case_Sensitive);if(self->failed)return NULL;}

    if ((self->edition_ >= RUST_EDITION_E2018 && rp_tok_is_keyword(self,self->st_.token,RUST_KW_Async)) || rp_is_kw_followed_by_ident(self,RUST_KW_Async)) {
        rp_bump(self);if(self->failed)return NULL;
        rp_emit(self,SV_LIT("`async` trait implementations are unsupported"),self->st_.prev_token.span);
    }

    Span neg_span=(Span){0};
    bool negative=rp_parse_polarity(self,&neg_span);if(self->failed)return NULL;

    // Parse both types and traits as a type, then reinterpret if necessary.
    Ty * ty_first=NULL;
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_For) && (rp_look_ahead_tok(self,1).kind != RUST_TOK_Lt)) {
        Span span=span_between(self->st_.prev_token.span,self->st_.token.span);
        rp_fail(self,SV_LIT("missing trait in a trait impl"),span);return NULL;
    } else {
        ty_first = rp_parse_ty_with_generics_recovery(self,generics);if(self->failed)return NULL;
    }

    // If `for` is missing we try to recover.
    bool has_for=rp_eat_keyword(self,KW(For));if(self->failed)return NULL;
    Span missing_for_span=span_between(self->st_.prev_token.span,self->st_.token.span);

    Ty * ty_second=NULL;
    if (self->st_.token.kind == RUST_TOK_DotDot) {
        // We need to report this error after `cfg` expansion for compatibility reasons
        rp_bump(self);if(self->failed)return NULL;  // `..`, do not add it to expected tokens
        ty_second = rp_mk_ty(self,self->st_.prev_token.span,RUST_AST_TY_Dummy);
    } else if (has_for || rp_tok_can_begin_type(self,self->st_.token)) {
        ty_second = rp_parse_ty(self);if(self->failed)return NULL;
    }

    generics.where_clause = rp_parse_where_clause(self);if(self->failed)return NULL;

    ItemPtrVec impl_items=(ItemPtrVec){0};
    if (!is_reuse) {impl_items = rp_parse_item_list(self,attrs,ItemContext_Impl);if(self->failed)return NULL;}

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_Impl;
    item->constness = constness;
    if (ty_second != NULL) {
        // impl Trait for Type
        if (!has_for) rp_emit(self,SV_LIT("missing `for` in a trait impl"),missing_for_span);
        Path * path=NULL;
        if (ty_first->kind == RUST_AST_TY_Path && ty_first->qself == NULL) {
            path = ty_first->path;
        } else if (ty_first->kind == RUST_AST_TY_ImplTrait && ty_first->bounds.len == 1 &&
                   ty_first->bounds.items[0].kind == GenericBound_Trait) {
            GenericBound bound=ty_first->bounds.items[0];
            Span extra_impl_kw=span_until(ty_first->span,generic_bound_span(&bound));
            rp_emit(self,SV_LIT("unexpected `impl` keyword"),extra_impl_kw);
            path = bound.trait.trait_ref;
        } else {
            rp_fail(self,SV_LIT("expected a trait, found type"),ty_first->span);return NULL;
        }
        item->of_trait = true;
        item->defaultness = defaultness;
        item->safety = safety;
        item->negative = negative;
        item->negative_span = neg_span;
        item->trait_ref = path;
        item->ty = ty_second;
    } else {
        // impl Type
        Ty * self_ty=ty_first;
        if (safety.kind == Safety_Unsafe) rp_emit(self,SV_LIT("inherent impls cannot be unsafe"),self_ty->span);
        if (negative) rp_emit(self,SV_LIT("inherent impls cannot be negative"),self_ty->span);
        if (defaultness.kind == Defaultness_Default) rp_emit(self,SV_LIT("inherent impls cannot be default"),self_ty->span);
        item->ty = self_ty;
    }
    item->generics = generics;
    item->items = impl_items;
    return item;
}
Item * rp_parse_item_delegation(Parser *self,AttrVec * attrs,Defaultness defaultness,int kind){
    Span span=self->st_.token.span;
    rp_expect_keyword(self,KW(Reuse));if(self->failed)return NULL;
    Item * item=kind == 1 ? rp_parse_path_like_delegation(self) : rp_parse_impl_delegation(self,span,attrs,defaultness);if(self->failed)return NULL;
    return item;
}
Block * rp_parse_delegation_body(Parser *self){
    if (rp_check(self,EXP(OpenBrace))) return rp_parse_block(self);
    rp_expect(self,EXP(Semi));if(self->failed)return NULL;
    return NULL;
}
Item * rp_parse_impl_delegation(Parser *self,Span span,AttrVec * attrs,Defaultness defaultness){
    Item * impl_item=rp_parse_item_impl(self,attrs,defaultness,true);if(self->failed)return NULL;
    Span until_expr_span=span_to(span,self->st_.prev_token.span);
    if (!impl_item->of_trait) {rp_fail(self,SV_LIT("only trait impls can be reused"),until_expr_span);return NULL;}

    Block * body=rp_parse_delegation_body(self);if(self->failed)return NULL;
    Span whole_reuse_span=span_to(span,self->st_.prev_token.span);

    Item * d=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    d->kind = RUST_AST_ITEM_DelegationMac;
    d->ctx = ItemContext_Impl;
    d->span = whole_reuse_span;
    d->vis.kind = Visibility_Inherited;
    d->vis.span = whole_reuse_span;
    d->path = impl_item->trait_ref;
    d->glob = true;
    d->glob_span = whole_reuse_span;
    d->body = body;
    arena_push(self->arena_,&impl_item->items,(d));
    return impl_item;
}
static bool rp_parse_path_like_delegation_rename(Parser *self,Ident * out){
        {bool condition_1=(rp_eat_keyword(self,KW(As)));if(self->failed)return false;if (condition_1) {
            (*out) = rp_parse_ident(self);if(self->failed)return false;
            return true;
        }}
        return false;
    }
static DelegationSuffix rp_parse_path_like_delegation_part(Parser *self){
                DelegationSuffix s=(DelegationSuffix){0};
                s.ident = rp_parse_path_segment_ident(self);if(self->failed)return (DelegationSuffix){0};
                s.has_rename = rp_parse_path_like_delegation_rename(self,&s.rename);if(self->failed)return (DelegationSuffix){0};
                return s;
            }
static void rp_parse_path_like_delegation_part_read(Parser *self,void *data,void *out){(void)data;*(DelegationSuffix *)out=rp_parse_path_like_delegation_part(self);if(self->failed)return ;}
static DelegationSuffixVec rp_parse_path_like_delegation_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){DelegationSuffixVec list={0};list.items=rp_sequence(self,data,rp_parse_path_like_delegation_part_read,sizeof(DelegationSuffix),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (DelegationSuffixVec){0};list.cap=list.len;return list;}
Item * rp_parse_path_like_delegation(Parser *self){
    QSelf * qself=NULL;
    Path * path=NULL;
    {bool condition_1=(rp_eat_lt(self));if(self->failed)return NULL;if (condition_1) {
        QSelfPtrPathPtrPair qp=rp_parse_qpath(self,PathStyle_Expr);if(self->failed)return NULL;
        qself = qp.first;
        path = qp.second;
    } else {
        path = rp_parse_path(self,PathStyle_Expr);if(self->failed)return NULL;
    }}

    

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->qself = qself;
    item->path = path;
    {bool condition_2=(rp_eat_path_sep(self));if(self->failed)return NULL;if (condition_2) {
        item->kind = RUST_AST_ITEM_DelegationMac;
        {bool condition_3=(rp_eat(self,EXP(Star)));if(self->failed)return NULL;if (condition_3) {
            item->glob = true;
            item->glob_span = self->st_.prev_token.span;
        } else {
            item->suffixes = rp_parse_path_like_delegation_part_list(self,NULL,EXP(OpenBrace),EXP(CloseBrace),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return NULL;
        }}
        item->body = rp_parse_delegation_body(self);if(self->failed)return NULL;
    } else {
        item->kind = RUST_AST_ITEM_Delegation;
        Ident r=(Ident){0};
        bool has_rename=rp_parse_path_like_delegation_rename(self,&r);if(self->failed)return NULL;
        item->has_rename = has_rename;
        item->rename = r;
        if (has_rename)
            item->ident = r;
        else if (!(!path->segments.len))
            item->ident = path->segments.items[path->segments.len-1].ident;
        item->body = rp_parse_delegation_body(self);if(self->failed)return NULL;
    }}
    return item;
}
typedef struct {Parser * parser;ItemContext which;ItemPtrVec * items;} rp_parse_item_list_context;
static bool rp_parse_item_list_part(void * opaque){Parser *self=((rp_parse_item_list_context*)opaque)->parser;if(self->failed)return false; return rp_eat(((rp_parse_item_list_context *)opaque)->parser,EXP(CloseBrace)); }
static bool rp_parse_item_list_part_2(void * opaque){Parser *self=((rp_parse_item_list_context*)opaque)->parser;if(self->failed)return false; return rp_recover_doc_comment_before_brace(((rp_parse_item_list_context *)opaque)->parser); }
static bool rp_parse_item_list_part_3(void * opaque){Parser *self=((rp_parse_item_list_context*)opaque)->parser;if(self->failed)return false;
            rp_parse_item_list_context * ctx=((rp_parse_item_list_context *)opaque);
            Parser * p=ctx->parser;
            rp_recover_vcs_conflict_marker(p);if(self->failed)return false;
            boolItemPtrPair result=(boolItemPtrPair){0};
            {{
                switch (ctx->which) {
                case ItemContext_Impl: result = rp_parse_impl_item(p,ForceCollect_No);if(self->failed)goto recover_2; break;
                case ItemContext_Trait: result = rp_parse_trait_item(p,ForceCollect_No);if(self->failed)goto recover_2; break;
                default: result = rp_parse_foreign_item(p,ForceCollect_No);if(self->failed)goto recover_2; break;
                }
            }goto done_2;recover_2:;if(self->fatal)return false;PErr err=self->error;(void)err;self->failed=false;{
                rp_consume_block(p,EXP(OpenBrace),EXP(CloseBrace),true);if(self->failed)return false;
                rp_emit_err(p,err);
                return false;
            }done_2:;}
            if (!result.first) {
                Span span=p->st_.token.span;
                rp_consume_block(p,EXP(OpenBrace),EXP(CloseBrace),true);if(self->failed)return false;
                rp_emit(p,SV_LIT("non-item in item list"),span);
                return false;
            }
            if (result.second) arena_push(self->arena_,ctx->items,(result.second));
            return true;
        }
ItemPtrVec rp_parse_item_list(Parser *self,AttrVec * attrs,ItemContext which){
    ItemPtrVec items=(ItemPtrVec){0};
    if (self->st_.token.kind == RUST_TOK_Semi) {
        rp_emit(self,SV_LIT("expected `{}`, found `;`"),self->st_.token.span);
        rp_bump(self);if(self->failed)return (ItemPtrVec){0};
        return items;
    }

    rp_expect(self,EXP(OpenBrace));if(self->failed)return (ItemPtrVec){0};
    AttrVec inner=rp_parse_inner_attributes(self);if(self->failed)return (ItemPtrVec){0};
    for(size_t item1=0;item1<inner.len;++item1){Attribute *a=&inner.items[item1];arena_push(self->arena_,attrs,((*a)));}

    rp_parse_item_list_context context={.parser=self,.which=which,.items=&items};
    static const RustParseItemListOps ops={
        rp_parse_item_list_part,
        rp_parse_item_list_part_2,
        rp_parse_item_list_part_3,
    };
    rust_parse_associated_items(&ops,&context);if(self->failed)return (ItemPtrVec){0};
    return items;
}
bool rp_recover_doc_comment_before_brace(Parser *self){
    if (self->st_.token.kind == RUST_TOK_DocComment) {
        if ((rp_look_ahead_tok(self,1).kind == RUST_TOK_CloseBrace)) {
            // FIXME: merge with `DocCommentDoesNotDocumentAnything` (E0585)
            rp_emit(self,SV_LIT("found a documentation comment that doesn't document anything"),self->st_.token.span);
            rp_bump(self);if(self->failed)return false;
            return true;
        }
    }
    return false;
}
Defaultness rp_parse_defaultness(Parser *self){
    Defaultness d=(Defaultness){0};
    // We are interested in `default` followed by another identifier.
    // However, we must avoid keywords that occur as binary operators.
    // Currently, the only applicable keyword is `as` (`default as Ty`).
    if (rp_check_keyword(self,KW(Default)) &&
        (rp_look_ahead_tok(self,1).kind == RUST_TOK_Ident && !rp_look_ahead_tok(self,1).raw && !sv_eq(rp_look_ahead_tok(self,1).sym,SV_LIT("as")))) {
        rp_bump(self);if(self->failed)return (Defaultness){0};  // `default`
        d.kind = Defaultness_Default;
        d.span = rp_prev_token_uninterpolated_span(self);
    } else {bool condition_1=(rp_eat_keyword(self,KW(Final)));if(self->failed)return (Defaultness){0};if (condition_1) {
        d.kind = Defaultness_Final;
        d.span = rp_prev_token_uninterpolated_span(self);
    }}
    return d;
}
bool rp_check_trait_front_matter(Parser *self){
    const KwVecVec SUFFIXES=(KwVecVec){rust_copy(self->arena_,(KwVec[]){(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Trait},sizeof(Kw)*1),1,1},(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Auto,RUST_KW_Trait},sizeof(Kw)*2),2,2},(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Unsafe,RUST_KW_Trait},sizeof(Kw)*2),2,2},(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Unsafe,RUST_KW_Auto,RUST_KW_Trait},sizeof(Kw)*3),3,3},(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Const,RUST_KW_Trait},sizeof(Kw)*2),2,2},(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Const,RUST_KW_Auto,RUST_KW_Trait},sizeof(Kw)*3),3,3},(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Const,RUST_KW_Unsafe,RUST_KW_Trait},sizeof(Kw)*3),3,3},(KwVec){rust_copy(self->arena_,(Kw[]){RUST_KW_Const,RUST_KW_Unsafe,RUST_KW_Auto,RUST_KW_Trait},sizeof(Kw)*4),4,4}},sizeof(KwVec)*8),8,8};
    // `impl(`
    if (rp_check_keyword(self,KW(Impl)) && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenParen)) {
        // `impl(in` unambiguously introduces an `impl` restriction
        if (rp_is_keyword_ahead(self,2,(KwList){(Kw[]){RUST_KW_In},1})) return true;
        // `impl(crate | self | super)` + SUFFIX
        if (rp_is_keyword_ahead(self,2,(KwList){(Kw[]){RUST_KW_Crate,RUST_KW_SelfLower,RUST_KW_Super},3}) &&
            (rp_look_ahead_tok(self,3).kind == RUST_TOK_CloseParen)) {
            for(size_t item1=0;item1<SUFFIXES.len;++item1){KwVec suffix=SUFFIXES.items[item1];{
                bool all=true;
                for (size_t i=0; i < suffix.len && all; ++i) all = rp_is_keyword_ahead(self,i + 4,(KwList){(Kw[]){suffix.items[i]},1});
                if (all) return true;
            }}
        }
        // Recover cases like `impl(path::to::module)` + SUFFIX to suggest inserting `in`.
        for(size_t item2=0;item2<SUFFIXES.len;++item2){KwVec suffix=SUFFIXES.items[item2];{
            bool all=true;
            for (size_t i=0; i < suffix.len && all; ++i) {
                TreeAhead tt=(TreeAhead)INIT_TreeAhead;
                all = rp_tree_look_ahead(self,i + 2,&tt) && !tt.delimited && rp_tok_is_keyword(self,tt.tok,suffix.items[i]);
            }
            if (all) return true;
        }}
        return false;
    }
    for(size_t item3=0;item3<SUFFIXES.len;++item3){KwVec suffix=SUFFIXES.items[item3];{
        bool all=true;
        for (size_t i=0; i < suffix.len && all; ++i) {
            if (i == 0) {
                switch (suffix.items[i]) {
                case RUST_KW_Const: all = rp_check_keyword(self,KW(Const)); break;
                case RUST_KW_Unsafe: all = rp_check_keyword(self,KW(Unsafe)); break;
                case RUST_KW_Auto: all = rp_check_keyword(self,KW(Auto)); break;
                default: all = rp_check_keyword(self,KW(Trait)); break;
                }
            } else {
                all = rp_is_keyword_ahead(self,i,(KwList){(Kw[]){suffix.items[i]},1});
            }
        }
        if (all) return true;
    }}
    return false;
}
Item * rp_parse_item_trait(Parser *self,AttrVec * attrs,Span lo){
    ImplRestriction impl_restriction=rp_parse_impl_restriction(self);if(self->failed)return NULL;
    Constness constness=rp_parse_constness(self,Case_Sensitive);if(self->failed)return NULL;
    Safety safety=rp_parse_safety(self,Case_Sensitive);if(self->failed)return NULL;
    // Parse optional `auto` prefix.
    bool is_auto=rp_eat_keyword(self,KW(Auto));if(self->failed)return NULL;

    rp_expect_keyword(self,KW(Trait));if(self->failed)return NULL;
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;
    Generics generics=rp_parse_generics(self);if(self->failed)return NULL;

    // Parse optional colon and supertrait bounds.
    bool had_colon=rp_eat(self,EXP(Colon));if(self->failed)return NULL;
    Span span_at_colon=self->st_.prev_token.span;
    GenericBounds bounds=(GenericBounds){0};
    if (had_colon) {bounds = rp_parse_generic_bounds(self);if(self->failed)return NULL;}

    Span span_before_eq=self->st_.prev_token.span;
    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->ident = ident;
    item->constness = constness;
    {bool condition_1=(rp_eat(self,EXP(Eq)));if(self->failed)return NULL;if (condition_1) {
        // It's a trait alias.
        if (had_colon) rp_emit(self,SV_LIT("bounds are not allowed on trait aliases"),span_to(span_at_colon,span_before_eq));

        GenericBounds alias_bounds=rp_parse_generic_bounds(self);if(self->failed)return NULL;
        generics.where_clause = rp_parse_where_clause(self);if(self->failed)return NULL;
        rp_expect_semi(self);if(self->failed)return NULL;

        Span whole_span=span_to(lo,self->st_.prev_token.span);
        if (is_auto) rp_emit(self,SV_LIT("trait aliases cannot be `auto`"),whole_span);
        if (safety.kind == Safety_Unsafe) rp_emit(self,SV_LIT("trait aliases cannot be `unsafe`"),whole_span);
        if (impl_restriction.restricted) rp_emit(self,SV_LIT("trait aliases cannot be `impl`-restricted"),whole_span);

        item->kind = RUST_AST_ITEM_TraitAlias;
        item->generics = generics;
        item->bounds = alias_bounds;
    } else {
        // It's a normal trait.
        generics.where_clause = rp_parse_where_clause(self);if(self->failed)return NULL;
        ItemPtrVec items=rp_parse_item_list(self,attrs,ItemContext_Trait);if(self->failed)return NULL;
        item->kind = RUST_AST_ITEM_Trait;
        item->impl_restriction = impl_restriction;
        item->is_auto = is_auto;
        item->safety = safety;
        item->generics = generics;
        item->bounds = bounds;
        item->items = items;
    }}
    return item;
}
boolItemPtrPair rp_parse_impl_item(Parser *self,ForceCollect force_collect){
    FnParseMode fn_parse_mode=(FnParseMode){.req_name=ReqName_Always,.context=FnContext_Impl,.req_body=true};
    return rp_parse_assoc_item(self,fn_parse_mode,force_collect,ItemContext_Impl);
}
boolItemPtrPair rp_parse_trait_item(Parser *self,ForceCollect force_collect){
    FnParseMode fn_parse_mode=(FnParseMode){.req_name=ReqName_Edition2018,.context=FnContext_Trait,.req_body=false};
    return rp_parse_assoc_item(self,fn_parse_mode,force_collect,ItemContext_Trait);
}
boolItemPtrPair rp_parse_assoc_item(Parser *self,FnParseMode fn_parse_mode,ForceCollect force_collect,ItemContext ctx){
    Item * item=rp_parse_item_(self,fn_parse_mode,force_collect,AllowConstBlockItems_DoesNotMatter);if(self->failed)return (boolItemPtrPair){0};
    if (item == NULL) return (boolItemPtrPair){false,NULL};
    switch (item->kind) {
    case RUST_AST_ITEM_Const:
    case RUST_AST_ITEM_Fn:
    case RUST_AST_ITEM_TyAlias:
    case RUST_AST_ITEM_MacCall:
    case RUST_AST_ITEM_Delegation:
    case RUST_AST_ITEM_DelegationMac: break;
    case RUST_AST_ITEM_Static:
        rp_emit(self,SV_LIT("associated `static` items are not allowed"),item->span);
        item->kind = RUST_AST_ITEM_Const;
        item->defaultness = (Defaultness){0};
        item->generics = (Generics){0};
        item->safety = (Safety){0};
        item->mutbl = Mutability_Not;
        break;
    default: return (boolItemPtrPair){true,rp_error_bad_item_kind(self,item->span,item->kind,"`trait`s or `impl`s")};
    }
    item->ctx = ctx;
    return (boolItemPtrPair){true,item};
}
Item * rp_parse_type_alias(Parser *self,Defaultness defaultness){
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;
    Generics generics=rp_parse_generics(self);if(self->failed)return NULL;

    // Parse optional colon and param bounds.
    GenericBounds bounds=(GenericBounds){0};
    {bool condition_1=(rp_eat(self,EXP(Colon)));if(self->failed)return NULL;if (condition_1) {bounds = rp_parse_generic_bounds(self);if(self->failed)return NULL;}}
    generics.where_clause = rp_parse_where_clause(self);if(self->failed)return NULL;

    Ty * ty=NULL;
    {bool condition_2=(rp_eat(self,EXP(Eq)));if(self->failed)return NULL;if (condition_2) {ty = rp_parse_ty(self);if(self->failed)return NULL;}}

    WhereClause after_where_clause=rp_parse_where_clause(self);if(self->failed)return NULL;

    rp_expect_semi(self);if(self->failed)return NULL;

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_TyAlias;
    item->defaultness = defaultness;
    item->ident = ident;
    item->generics = generics;
    item->after_where_clause = after_where_clause;
    item->bounds = bounds;
    item->ty = ty;
    return item;
}
UseTree * rp_parse_use_tree(Parser *self){
    Span lo=self->st_.token.span;

    UseTree * tree=rust_copy(self->arena_,&(UseTree){0},sizeof(UseTree));
    Path * prefix=rp_mk_path(self,span_shrink_to_lo(lo));
    if (rp_check(self,EXP(OpenBrace)) || rp_check(self,EXP(Star)) || rp_is_import_coupler(self)) {
        // `use *;` or `use ::*;` or `use {...};` or `use ::{...};`
        {bool condition_1=(rp_eat_path_sep(self));if(self->failed)return NULL;if (condition_1) {
            PathSegment root=(PathSegment){0};
            root.ident.name=SV_LIT("{{root}}");
            root.ident.span = span_shrink_to_lo(lo);
            arena_push(self->arena_,&prefix->segments,(root));
        }}
        rp_parse_use_tree_glob_or_nested(self,tree);if(self->failed)return NULL;
    } else {
        // `use path::*;` or `use path::{...};` or `use path;` or `use path as bar;`
        prefix = rp_parse_path(self,PathStyle_Mod);if(self->failed)return NULL;

        {bool condition_2=(rp_eat_path_sep(self));if(self->failed)return NULL;if (condition_2) {
            rp_parse_use_tree_glob_or_nested(self,tree);if(self->failed)return NULL;
        } else {
            // Recover from using a colon as path separator.
            for(;;){bool condition_3=(rp_eat_noexpect(self,RUST_TOK_Colon));if(self->failed)return NULL;if(!condition_3)break;{
                rp_emit(self,SV_LIT("expected `::`, found `:`"),self->st_.prev_token.span);

                // We parse the rest of the path and append it to the original prefix.
                rp_parse_path_segments(self,&prefix->segments,PathStyle_Mod,NULL);if(self->failed)return NULL;
                prefix->span = span_to(lo,self->st_.prev_token.span);
            }}

            tree->kind = UseTree_Simple;
            tree->has_rename = rp_parse_rename(self,&tree->rename);if(self->failed)return NULL;
        }}
    }
    tree->prefix = prefix;
    tree->span = span_to(lo,self->st_.prev_token.span);
    return tree;
}
void rp_parse_use_tree_glob_or_nested(Parser *self,UseTree * tree){
    {bool condition_1=(rp_eat(self,EXP(Star)));if(self->failed)return ;if (condition_1) {
        tree->kind = UseTree_Glob;
        tree->glob_span = self->st_.prev_token.span;
    } else {
        Span lo=self->st_.token.span;
        tree->kind = UseTree_Nested;
        tree->items = rp_parse_use_tree_list(self);if(self->failed)return ;
        tree->nested_span = span_to(lo,self->st_.prev_token.span);
    }}
}
static UseTree * rp_parse_use_tree_list_part(Parser *self){
        rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
        return rp_parse_use_tree(self);
    }
static void rp_parse_use_tree_list_part_read(Parser *self,void *data,void *out){(void)data;*(UseTree * *)out=rp_parse_use_tree_list_part(self);if(self->failed)return ;}
static UseTreePtrVec rp_parse_use_tree_list_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){UseTreePtrVec list={0};list.items=rp_sequence(self,data,rp_parse_use_tree_list_part_read,sizeof(UseTree *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (UseTreePtrVec){0};list.cap=list.len;return list;}
UseTreePtrVec rp_parse_use_tree_list(Parser *self){
    return rp_parse_use_tree_list_part_list(self,NULL,EXP(OpenBrace),EXP(CloseBrace),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);
}
bool rp_parse_rename(Parser *self,Ident * out){
    {bool condition_1=(rp_eat_keyword(self,KW(As)));if(self->failed)return false;if (condition_1) {
        (*out) = rp_parse_ident_or_underscore(self);if(self->failed)return false;
        return true;
    }}
    return false;
}
Ident rp_parse_ident_or_underscore(Parser *self){
    if (self->st_.token.kind == RUST_TOK_Ident && !self->st_.token.raw && self->st_.token.kw == RUST_KW_Underscore) {
        Ident ident=rp_tok_ident(self,self->st_.token);
        rp_bump(self);if(self->failed)return (Ident){0};
        return ident;
    }
    return rp_parse_ident(self);
}
Item * rp_parse_item_extern_crate(Parser *self){
    // Accept `extern crate name-like-this` for better diagnostics
    Ident orig_ident=rp_parse_crate_name_with_dashes(self);if(self->failed)return NULL;
    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_ExternCrate;
    Ident rename=(Ident){0};
    {bool condition_1=(rp_parse_rename(self,&rename));if(self->failed)return NULL;if (condition_1) {
        item->has_orig_name = true;
        item->orig_name = orig_ident;
        item->ident = rename;
    } else {
        item->ident = orig_ident;
    }}
    rp_expect_semi(self);if(self->failed)return NULL;
    return item;
}
Ident rp_parse_crate_name_with_dashes(Parser *self){
    Ident ident=rp_tok_is_keyword(self,self->st_.token,RUST_KW_SelfLower) ? rp_parse_path_segment_ident(self) : rp_parse_ident(self);if(self->failed)return (Ident){0};

    if (self->st_.token.kind != RUST_TOK_Minus) return ident;

    // Accept `extern crate name-like-this` for better diagnostics.
    IdentVec idents=(IdentVec){0};
    for(;;){bool condition_1=(rp_eat(self,EXP(Minus)));if(self->failed)return (Ident){0};if(!condition_1)break;{Ident parsed=rp_parse_ident(self);if(self->failed)return (Ident){0};arena_push(self->arena_,&idents,parsed);}}
    Span fixed_name_sp=span_to(ident.span,idents.items[idents.len-1].span);
    StrView fixed_name=ident.name;
    for(size_t item1=0;item1<idents.len;++item1){Ident part=idents.items[item1];fixed_name=rust_concat(self->arena_,fixed_name,rust_concat(self->arena_,SV_LIT("_"),part.name));}

    rp_emit(self,SV_LIT("crate name using dashes are not valid in `extern crate` statements"),fixed_name_sp);

    
    Ident r=(Ident){0};
    r.name=fixed_name;
    r.span = fixed_name_sp;
    return r;
}
Item * rp_parse_item_foreign_mod(Parser *self,AttrVec * attrs,Safety safety){
    Span extern_span=rp_prev_token_uninterpolated_span(self);
    MaybeStrLit abi=rp_parse_abi(self);if(self->failed)return NULL;  // ABI?
    // FIXME: This recovery should be tested better.
    if (safety.kind == Safety_Default && rp_tok_is_keyword(self,self->st_.token,RUST_KW_Unsafe) &&
        (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBrace)) {
        {{
            rp_expect(self,EXP(OpenBrace));if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
            rp_emit_err(self,e);
        }done_1:;}
        safety.kind = Safety_Unsafe;
        safety.span = self->st_.token.span;
        (void)rp_eat_keyword(self,KW(Unsafe));if(self->failed)return NULL;
    }
    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_ForeignMod;
    item->extern_span = extern_span;
    item->safety = safety;
    item->has_abi = abi.has;
    if (abi.has) item->abi = abi.value;
    item->items = rp_parse_item_list(self,attrs,ItemContext_Foreign);if(self->failed)return NULL;
    return item;
}
boolItemPtrPair rp_parse_foreign_item(Parser *self,ForceCollect force_collect){
    FnParseMode fn_parse_mode=(FnParseMode){.req_name=ReqName_NotDotDotDot,.context=FnContext_Free,.req_body=false};
    Item * item=rp_parse_item_(self,fn_parse_mode,force_collect,AllowConstBlockItems_DoesNotMatter);if(self->failed)return (boolItemPtrPair){0};
    if (item == NULL) return (boolItemPtrPair){false,NULL};
    switch (item->kind) {
    case RUST_AST_ITEM_Static:
    case RUST_AST_ITEM_Fn:
    case RUST_AST_ITEM_TyAlias:
    case RUST_AST_ITEM_MacCall: break;
    case RUST_AST_ITEM_Const:
        rp_emit(self,SV_LIT("extern items cannot be `const`"),item->ident.span);
        item->kind = RUST_AST_ITEM_Static;
        item->mutbl = Mutability_Not;
        item->safety = (Safety){0};
        item->defaultness = (Defaultness){0};
        item->generics = (Generics){0};
        item->type_const = false;
        break;
    default: return (boolItemPtrPair){true,rp_error_bad_item_kind(self,item->span,item->kind,"`extern` blocks")};
    }
    item->ctx = ItemContext_Foreign;
    return (boolItemPtrPair){true,item};
}
Item * rp_error_bad_item_kind(Parser *self,Span span,ItemKind kind,const char * ctx){
    Span sp=rp_guess_head_span(self,span);
    rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,sv_from_cstr(item_descr(kind)),SV_LIT(" is not supported in ")),sv_from_cstr(ctx)),sp);
    return NULL;
}
bool rp_is_use_closure(Parser *self){
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Use)) {
        // Check if this could be a closure.
        size_t dist=(rp_tok_is_keyword(self,rp_look_ahead_tok(self,1),RUST_KW_Move) || rp_tok_is_keyword(self,rp_look_ahead_tok(self,1),RUST_KW_Async)) ? 2
           : 1;
        return (rp_look_ahead_tok(self,dist).kind == RUST_TOK_Or || rp_look_ahead_tok(self,dist).kind == RUST_TOK_OrOr);
    }
    return false;
}
bool rp_is_unsafe_foreign_mod(Parser *self){
    // Look for `unsafe`.
    if (!rp_tok_is_keyword(self,self->st_.token,RUST_KW_Unsafe)) return false;
    // Look for `extern`.
    if (!rp_is_keyword_ahead(self,1,(KwList){(Kw[]){RUST_KW_Extern},1})) return false;

    // Look for the optional ABI string literal.
    size_t n=(rp_tok_can_begin_string_literal(self,rp_look_ahead_tok(self,2))) ? 3 : 2;

    // Look for the `{`. Use `tree_look_ahead` because the ABI (if present)
    // might be a metavariable i.e. an invisible-delimited sequence, and
    // `tree_look_ahead` will consider that a single element when looking
    // ahead.
    TreeAhead tt=(TreeAhead)INIT_TreeAhead;
    return rp_tree_look_ahead(self,n,&tt) && tt.delimited && tt.tok.kind == RUST_TOK_OpenBrace;
}
static bool rp_parse_global_static_front_matter_part(Parser *self,Case *capture_c,Token t){
            if (rp_tok_is_keyword_case(self,t,RUST_KW_Move,(*capture_c)) || rp_tok_is_keyword_case(self,t,RUST_KW_Use,(*capture_c))) return true;
            return t.kind == RUST_TOK_Or || t.kind == RUST_TOK_OrOr;
        }
MaybeSafety rp_parse_global_static_front_matter(Parser *self,Case c){
    bool is_global_static=0;
    if (rp_check_keyword_case(self,KW(Static),c)) {
        // Check if this could be a closure.
        is_global_static = !rp_parse_global_static_front_matter_part(self,&c,rp_look_ahead_tok(self,1));
    } else {
        // `$qual static`
        is_global_static = (rp_check_keyword_case(self,KW(Unsafe),c) || rp_check_keyword_case(self,KW(Safe),c)) &&
                           (rp_tok_is_keyword_case(self,rp_look_ahead_tok(self,1),RUST_KW_Static,c));
    }

    if (is_global_static) {
        Safety safety=rp_parse_safety(self,c);if(self->failed)return (MaybeSafety){0};
        (void)rp_eat_keyword_case(self,KW(Static),c);if(self->failed)return (MaybeSafety){0};
        return (MaybeSafety){true,safety};
    }
    return (MaybeSafety){0};
}
void rp_recover_const_mut(Parser *self,Span const_span){
    {bool condition_1=(rp_eat_keyword(self,KW(Mut)));if(self->failed)return ;if (condition_1) {
        Span span=self->st_.prev_token.span;
        rp_emit(self,SV_LIT("const globals cannot be mutable"),span);
    } else {bool condition_2=(rp_eat_keyword(self,KW(Let)));if(self->failed)return ;if (condition_2) {
        Span span=self->st_.prev_token.span;
        rp_emit(self,SV_LIT("`const` and `let` are mutually exclusive"),span_to(const_span,span));
    }}}
}
Item * rp_parse_const_block_item(Parser *self){
    rp_expect_keyword(self,KW(Const));if(self->failed)return NULL;
    Block * block=rp_parse_block(self);if(self->failed)return NULL;
    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_ConstBlock;
    item->body = block;
    return item;
}
Item * rp_parse_static_item(Parser *self,Safety safety,Mutability mutability){
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;

    if (self->st_.token.kind == RUST_TOK_Lt && rp_may_recover(self)) {
        Generics generics=rp_parse_generics(self);if(self->failed)return NULL;
        rp_emit(self,SV_LIT("static items may not have generic parameters"),generics.span);
    }

    // Parse the type of a static item. That is, the `":" $ty` fragment.
    // FIXME: This could maybe benefit from `.may_recover()`?
    bool colon=rp_eat(self,EXP(Colon));if(self->failed)return NULL;
    bool eq=rp_check(self,EXP(Eq));
    bool semi=rp_check(self,EXP(Semi));
    Ty * ty=NULL;
    if (colon && !(eq || semi))
        {ty = rp_parse_ty(self);if(self->failed)return NULL;}
    else
        // If there wasn't a `:` or the colon was followed by a `=` or `;`, recover a missing type.
        ty = rp_recover_missing_global_item_type(self,colon,mutability == Mutability_Mut ? "static mut" : "static");

    Expr * expr=NULL;
    {bool condition_1=(rp_eat(self,EXP(Eq)));if(self->failed)return NULL;if (condition_1) {expr = rp_parse_expr(self);if(self->failed)return NULL;}}

    rp_expect_semi(self);if(self->failed)return NULL;

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_Static;
    item->ident = ident;
    item->ty = ty;
    item->safety = safety;
    item->mutbl = mutability;
    item->expr = expr;
    return item;
}
ConstParts rp_parse_const_item(Parser *self,bool const_arg,Span const_span){
    ConstParts cp=(ConstParts){0};
    cp.ident = rp_parse_ident_or_underscore(self);if(self->failed)return (ConstParts){0};

    cp.generics = rp_parse_generics(self);if(self->failed)return (ConstParts){0};

    // Parse the type of a constant item. That is, the `":" $ty` fragment.
    // FIXME: This could maybe benefit from `.may_recover()`?
    bool colon=rp_eat(self,EXP(Colon));if(self->failed)return (ConstParts){0};
    bool eq=rp_check(self,EXP(Eq));
    bool semi=rp_check(self,EXP(Semi));
    bool where_=rp_check_keyword(self,KW(Where));
    if (colon && !(eq || semi || where_))
        {cp.ty = rp_parse_ty(self);if(self->failed)return (ConstParts){0};}
    else
        cp.ty = rp_recover_missing_global_item_type(self,colon,"const");

    WhereClause before_where_clause=(WhereClause){0};
    if (rp_may_recover(self)) {before_where_clause = rp_parse_where_clause(self);if(self->failed)return (ConstParts){0};}

    bool has_rhs=false;
    {bool condition_1=(rp_eat(self,EXP(Eq)));if(self->failed)return (ConstParts){0};if (condition_1) {
        has_rhs = true;
        if (const_arg)
            {cp.rhs = rp_parse_expr_anon_const(self,true).value;if(self->failed)return (ConstParts){0};}
        else
            {cp.rhs = rp_parse_expr(self);if(self->failed)return (ConstParts){0};}
    }}
    cp.type_const = const_arg;

    WhereClause after_where_clause=rp_parse_where_clause(self);if(self->failed)return (ConstParts){0};

    // Provide a nice error message if the user placed a where-clause before the item body.
    // Users may be tempted to write such code if they are still used to the deprecated
    // where-clause location on type aliases and associated types. See also #89122.
    if (before_where_clause.has_where_token && has_rhs && cp.rhs != NULL)
        rp_emit(self,SV_LIT("where clauses are not allowed before const item bodies"),before_where_clause.span);

    // Merge the predicates of both where-clauses since either one can be relevant.
    // If we didn't parse a body (which is valid for associated consts in traits) and we were
    // allowed to recover, `before_where_clause` contains the predicates, otherwise they are
    // in `after_where_clause`. Further, both of them might contain predicates iff two
    // where-clauses were provided which is syntactically ill-formed but we want to recover from
    // it and treat them as one large where-clause.
    WhereClause where_clause=(WhereClause){0};
    where_clause.has_where_token = before_where_clause.has_where_token || after_where_clause.has_where_token;
    where_clause.predicates = before_where_clause.predicates;
    for(size_t item1=0;item1<after_where_clause.predicates.len;++item1){WherePredicate * p=after_where_clause.predicates.items[item1];arena_push(self->arena_,&where_clause.predicates,(p));}
    where_clause.span = after_where_clause.has_where_token ? after_where_clause.span : before_where_clause.span;
    cp.generics.where_clause = where_clause;

    // try_recover_const_missing_semi
    if (self->st_.token.kind != RUST_TOK_Semi && has_rhs && !const_arg && cp.rhs != NULL && self->st_.in_fn_body && rp_may_recover(self)) {
        MaybeSpan sp=rp_missing_semi_from_binop(self,"const",cp.rhs,(OptSpan){true,span_shrink_to_lo(const_span)});
        if (sp.has) {
            self->st_.fn_body_missing_semi_guar = true;
            cp.rhs = rp_mk_expr_err(self,sp.value);
            cp.type_const = false;
            return cp;
        }
    }

    rp_expect_semi(self);if(self->failed)return (ConstParts){0};
    return cp;
}
Ty * rp_recover_missing_global_item_type(Parser *self,bool colon_present,const char * kind){
    // Construct the error and stash it away with the hope
    // that typeck will later enrich the error with a type.
    (void)colon_present;
    Span span=span_shrink_to_hi(self->st_.prev_token.span);
    arena_push(self->arena_,&self->late_,((PErr){.msg=rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("missing type for `"),sv_from_cstr(kind)),SV_LIT("` item")),.span=span}));

    // The user intended that the type be inferred,
    // so treat this as if the user wrote e.g. `const A: _ = expr;`.
    return rp_mk_ty(self,span,RUST_AST_TY_Infer);
}
static Variant * rp_parse_item_enum_part(Parser *self,Ident *capture_ident){ return rp_parse_enum_variant(self,capture_ident->span); }
typedef struct {Ident *ident;} rp_parse_item_enum_part_data;
static void rp_parse_item_enum_part_read(Parser *self,void *data,void *out){rp_parse_item_enum_part_data *ctx=data;*(Variant * *)out=rp_parse_item_enum_part(self,ctx->ident);if(self->failed)return ;}
static VariantPtrVec rp_parse_item_enum_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){VariantPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_item_enum_part_read,sizeof(Variant *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (VariantPtrVec){0};list.cap=list.len;return list;}
Item * rp_parse_item_enum(Parser *self){
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Struct)) {
        Span span=span_to(self->st_.prev_token.span,self->st_.token.span);
        if ((rp_tok_is_ident(self,rp_look_ahead_tok(self,1)))) {
            rp_bump(self);if(self->failed)return NULL;
            rp_emit(self,SV_LIT("`enum` and `struct` are mutually exclusive"),span);
        } else {
            rp_fail(self,SV_LIT("`enum` and `struct` are mutually exclusive"),span);return NULL;
        }
    }

    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;
    Generics generics=rp_parse_generics(self);if(self->failed)return NULL;
    generics.where_clause = rp_parse_where_clause(self);if(self->failed)return NULL;

    // Possibly recover `enum Foo;` instead of `enum Foo {}`
    VariantPtrVec variants=(VariantPtrVec){0};
    if (self->st_.token.kind == RUST_TOK_Semi) {
        rp_emit(self,SV_LIT("expected `{}`, found `;`"),self->st_.token.span);
        rp_bump(self);if(self->failed)return NULL;
    } else {
        {{
            variants = rp_parse_item_enum_part_list(self,&(rp_parse_item_enum_part_data){&ident},EXP(OpenBrace),EXP(CloseBrace),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            if (rp_tok_is_non_reserved_ident(self,self->st_.prev_token) && self->st_.token.kind == RUST_TOK_Colon) {
                ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
                rp_bump(self);if(self->failed)return NULL;
                {{
                    (void)rp_parse_ty(self);if(self->failed)goto recover_2;
                }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                }done_2:;}
                rp_restore_snapshot(self,snapshot);
            }
            rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(CloseBrace)},1});if(self->failed)return NULL;
            rp_bump(self);if(self->failed)return NULL;  // }
            {rp_raise(self,caught_1);return NULL;}
        }done_1:;}
    }

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_Enum;
    item->ident = ident;
    item->generics = generics;
    for(size_t item3=0;item3<variants.len;++item3){Variant * v=variants.items[item3];if (v != NULL) arena_push(self->arena_,&item->variants,(v));}
    return item;
}
Variant * rp_parse_enum_variant(Parser *self,Span span){
    (void)span;
    rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
    AttrWrapper variant_attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
    Span vlo=self->st_.token.span;

    Visibility vis=rp_parse_visibility(self,FollowedByType_No);if(self->failed)return NULL;
    {bool condition_1=(!rp_recover_nested_adt_item(self,RUST_KW_Enum));if(self->failed)return NULL;if (condition_1) return NULL;}
    Ident ident=rp_parse_field_ident(self,"enum",vlo);if(self->failed)return NULL;

    if (self->st_.token.kind == RUST_TOK_Bang) {
        {{
            rp_unexpected(self);goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
            rp_emit_err(self,err);
        }done_1:;}
        rp_bump(self);if(self->failed)return NULL;
        (void)rp_parse_delim_args(self);if(self->failed)return NULL;
        return NULL;
    }

    VariantData struct_def=(VariantData)INIT_VariantData;
    if (rp_check(self,EXP(OpenBrace))) {
        // Parse a struct variant.
        {{
            FieldDefPtrVecboolPair r=rp_parse_record_struct_body(self,"struct",ident.span,false);if(self->failed)goto recover_2;
            struct_def.fields = r.first;
            struct_def.recovered = r.second;
        }goto done_2;recover_2:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
            if (self->st_.token.kind == RUST_TOK_Colon) {rp_raise(self,err);return NULL;}
            rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(CloseBrace)},1});if(self->failed)return NULL;
            rp_bump(self);if(self->failed)return NULL;  // }
            rp_emit_err(self,err);
            struct_def.fields.len=0;
            struct_def.recovered = true;
        }done_2:;}
        struct_def.kind = VariantData_Struct;
    } else if (rp_check(self,EXP(OpenParen))) {
        {{
            struct_def.fields = rp_parse_tuple_struct_body(self);if(self->failed)goto recover_3;
        }goto done_3;recover_3:;if(self->fatal)return NULL;PErr err=self->error;(void)err;self->failed=false;{
            if (self->st_.token.kind == RUST_TOK_Colon) {rp_raise(self,err);return NULL;}
            rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(CloseParen)},1});if(self->failed)return NULL;
            rp_bump(self);if(self->failed)return NULL;  // )
            rp_emit_err(self,err);
            struct_def.fields.len=0;
        }done_3:;}
        struct_def.kind = VariantData_Tuple;
    } else {
        struct_def.kind = VariantData_Unit;
    }

    AnonConst * disr_expr=NULL;
    {bool condition_2=(rp_eat(self,EXP(Eq)));if(self->failed)return NULL;if (condition_2) {
        disr_expr = rust_copy(self->arena_,&(AnonConst){0},sizeof(AnonConst));
        (*disr_expr) = rp_parse_expr_anon_const(self,false);if(self->failed)return NULL;
    }}

    Variant * vr=rust_copy(self->arena_,&(Variant)INIT_Variant,sizeof(Variant));
    vr->ident = ident;
    vr->vis = vis;
    vr->attrs = variant_attrs.attrs;
    vr->data = struct_def;
    vr->disr_expr = disr_expr;
    vr->span = span_to(vlo,self->st_.prev_token.span);
    return vr;
}
Item * rp_parse_item_struct(Parser *self){
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;

    Generics generics=rp_parse_generics(self);if(self->failed)return NULL;

    // There is a `where` clause.
    VariantData vdata=(VariantData)INIT_VariantData;
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Where)) {
        WhereClauseMaybeFieldDefPtrVecPair wc=rp_parse_struct_where_clause(self,ident,generics.span);if(self->failed)return NULL;
        generics.where_clause = wc.first;

        if (wc.second.has) {
            // If we see a misplaced tuple struct body: `struct Foo<T> where T: Copy, (T);`
            vdata.kind = VariantData_Tuple;
            vdata.fields = wc.second.value;
            rp_expect_semi(self);if(self->failed)return NULL;
        } else {bool condition_1=(rp_eat(self,EXP(Semi)));if(self->failed)return NULL;if (condition_1) {
            // If we see a: `struct Foo<T> where T: Copy;` style decl.
            vdata.kind = VariantData_Unit;
        } else {
            // If we see: `struct Foo<T> where T: Copy { ... }`
            FieldDefPtrVecboolPair r=rp_parse_record_struct_body(self,"struct",ident.span,generics.where_clause.has_where_token);if(self->failed)return NULL;
            vdata.kind = VariantData_Struct;
            vdata.fields = r.first;
            vdata.recovered = r.second;
        }}
    } else {bool condition_2=(rp_eat(self,EXP(Semi)));if(self->failed)return NULL;if (condition_2) {
        // No `where` so: `struct Foo<T>;`
        vdata.kind = VariantData_Unit;
    } else if (self->st_.token.kind == RUST_TOK_OpenBrace) {
        // Record-style struct definition
        FieldDefPtrVecboolPair r=rp_parse_record_struct_body(self,"struct",ident.span,generics.where_clause.has_where_token);if(self->failed)return NULL;
        vdata.kind = VariantData_Struct;
        vdata.fields = r.first;
        vdata.recovered = r.second;
    } else if (self->st_.token.kind == RUST_TOK_OpenParen) {
        // Tuple-style struct definition with optional where-clause.
        vdata.kind = VariantData_Tuple;
        vdata.fields = rp_parse_tuple_struct_body(self);if(self->failed)return NULL;
        generics.where_clause = rp_parse_where_clause(self);if(self->failed)return NULL;
        rp_expect_semi(self);if(self->failed)return NULL;
    } else {
        rp_fail(self,rust_concat(self->arena_,SV_LIT("expected `where`, `{`, `(`, or `;` after struct name, found "),rp_token_descr(self,self->st_.token)),self->st_.token.span);return NULL;
    }}

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_Struct;
    item->ident = ident;
    item->generics = generics;
    item->data = vdata;
    return item;
}
Item * rp_parse_item_union(Parser *self){
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;

    Generics generics=rp_parse_generics(self);if(self->failed)return NULL;

    VariantData vdata=(VariantData)INIT_VariantData;
    vdata.kind = VariantData_Struct;
    if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Where)) {
        generics.where_clause = rp_parse_where_clause(self);if(self->failed)return NULL;
        FieldDefPtrVecboolPair r=rp_parse_record_struct_body(self,"union",ident.span,generics.where_clause.has_where_token);if(self->failed)return NULL;
        vdata.fields = r.first;
        vdata.recovered = r.second;
    } else if (self->st_.token.kind == RUST_TOK_OpenBrace) {
        FieldDefPtrVecboolPair r=rp_parse_record_struct_body(self,"union",ident.span,generics.where_clause.has_where_token);if(self->failed)return NULL;
        vdata.fields = r.first;
        vdata.recovered = r.second;
    } else {
        rp_fail(self,rust_concat(self->arena_,SV_LIT("expected `where` or `{` after union name, found "),rp_token_descr(self,self->st_.token)),self->st_.token.span);return NULL;
    }

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_Union;
    item->ident = ident;
    item->generics = generics;
    item->data = vdata;
    return item;
}
FieldDefPtrVecboolPair rp_parse_record_struct_body(Parser *self,const char * adt_ty,Span ident_span,bool parsed_where){
    FieldDefPtrVec fields=(FieldDefPtrVec){0};
    bool recovered=false;
    {bool condition_1=(rp_eat(self,EXP(OpenBrace)));if(self->failed)return (FieldDefPtrVecboolPair){0};if (condition_1) {
        while (self->st_.token.kind != RUST_TOK_CloseBrace) {
            {{
                {FieldDef * parsed=rp_parse_field_def(self,adt_ty,ident_span);if(self->failed)goto recover_1;arena_push(self->arena_,&fields,parsed);}
            }goto done_1;recover_1:;if(self->fatal)return (FieldDefPtrVecboolPair){0};PErr err=self->error;(void)err;self->failed=false;{
                rp_consume_block(self,EXP(OpenBrace),EXP(CloseBrace),false);if(self->failed)return (FieldDefPtrVecboolPair){0};
                rp_emit_err(self,err);
                recovered = true;
                break;
            }done_1:;}
        }
        rp_expect(self,EXP(CloseBrace));if(self->failed)return (FieldDefPtrVecboolPair){0};
    } else {
        StrView where_str=(parsed_where?SV_LIT(""):SV_LIT("`where`, or "));
        rp_fail(self,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("expected "),where_str),SV_LIT("`{` after struct name, found ")),rp_token_descr(self,self->st_.token)),self->st_.token.span);return (FieldDefPtrVecboolPair){0};
    }}
    return (FieldDefPtrVecboolPair){fields,recovered};
}
Safety rp_parse_unsafe_field(Parser *self){
    Safety s=(Safety){0};
    {bool condition_1=(rp_eat_keyword(self,KW(Unsafe)));if(self->failed)return (Safety){0};if (condition_1) {
        s.kind = Safety_Unsafe;
        s.span = self->st_.prev_token.span;
    }}
    return s;
}
static FieldDef * rp_parse_tuple_struct_body_part(Parser *self){
        AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
        bool have_snapshot=false;
        ParserState snapshot=(ParserState)INIT_ParserState;
        if (rp_is_vcs_conflict_marker(self,RUST_TOK_Shl,RUST_TOK_Lt)) {
            // Account for `<<<<<<<` diff markers. We can't proactively error here because
            // that can be a valid type start, so we snapshot and reparse only we've
            // encountered another parse error.
            snapshot = rp_create_snapshot_for_diagnostic(self);
            have_snapshot = true;
        }
        Span lo=self->st_.token.span;
        Visibility vis=(Visibility)INIT_Visibility;
        Ty * ty=NULL;
        {{
            vis = rp_parse_visibility(self,FollowedByType_Yes);if(self->failed)goto recover_1;
            ty = rp_parse_ty(self);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            if (have_snapshot) {rp_recover_vcs_conflict_marker_in(self,&snapshot);if(self->failed)return NULL;}
            {rp_raise(self,caught_1);return NULL;}
        }done_1:;}
        AnonConst * default_=NULL;
        if (self->st_.token.kind == RUST_TOK_Eq) {
            ParserState before=rp_create_snapshot_for_diagnostic(self);
            rp_bump(self);if(self->failed)return NULL;
            {{
                AnonConst c=rp_parse_expr_anon_const(self,false);if(self->failed)goto recover_2;
                default_ = rust_copy(self->arena_,&(AnonConst){0},sizeof(AnonConst));
                (*default_) = c;
            }goto done_2;recover_2:;if(self->fatal)return NULL;PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                rp_restore_snapshot(self,before);
            }done_2:;}
        }
        FieldDef * f=rust_copy(self->arena_,&(FieldDef)INIT_FieldDef,sizeof(FieldDef));
        f->span = span_to(lo,ty->span);
        f->vis = vis;
        f->ty = ty;
        f->default_ = default_;
        f->attrs = attrs.attrs;
        return f;
    }
static void rp_parse_tuple_struct_body_part_read(Parser *self,void *data,void *out){(void)data;*(FieldDef * *)out=rp_parse_tuple_struct_body_part(self);if(self->failed)return ;}
static FieldDefPtrVec rp_parse_tuple_struct_body_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){FieldDefPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_tuple_struct_body_part_read,sizeof(FieldDef *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (FieldDefPtrVec){0};list.cap=list.len;return list;}
FieldDefPtrVec rp_parse_tuple_struct_body(Parser *self){
    // This is the case where we find `struct Foo<T>(T) where T: Copy;`
    // Unit like structs are handled in parse_item_struct function
    return rp_parse_tuple_struct_body_part_list(self,NULL,EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);
}
FieldDef * rp_parse_field_def(Parser *self,const char * adt_ty,Span ident_span){
    rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;
    rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
    Span lo=self->st_.token.span;
    Visibility vis=rp_parse_visibility(self,FollowedByType_No);if(self->failed)return NULL;
    Safety safety=rp_parse_unsafe_field(self);if(self->failed)return NULL;
    return rp_parse_single_struct_field(self,adt_ty,lo,vis,safety,attrs.attrs,ident_span);
}
FieldDef * rp_parse_single_struct_field(Parser *self,const char * adt_ty,Span lo,Visibility vis,Safety safety,AttrVec attrs,Span ident_span){
    (void)ident_span;
    FieldDef * a_var=rp_parse_name_and_ty(self,adt_ty,lo,vis,safety,attrs);if(self->failed)return NULL;
    switch (self->st_.token.kind) {
    case RUST_TOK_Comma: rp_bump(self);if(self->failed)return NULL; break;
    case RUST_TOK_Semi: {
        rp_bump(self);if(self->failed)return NULL;
        Span sp=self->st_.prev_token.span;
        rp_emit(self,rust_concat(self->arena_,sv_from_cstr(adt_ty),SV_LIT(" fields are separated by `,`")),sp);
        break;
    }
    case RUST_TOK_CloseBrace: break;
    case RUST_TOK_DocComment: {
        Span err_span=self->st_.token.span;
        rp_bump(self);if(self->failed)return NULL;  // consume the doc comment
        {bool condition_1=(rp_eat(self,EXP(Comma)) || self->st_.token.kind == RUST_TOK_CloseBrace);if(self->failed)return NULL;if (condition_1) {
            rp_emit(self,SV_LIT("found a documentation comment that doesn't document anything"),err_span);
        } else {
            rp_fail(self,SV_LIT("found a documentation comment that doesn't document anything"),err_span);return NULL;
        }}
        break;
    }
    default: {
        Span sp=span_shrink_to_hi(self->st_.prev_token.span);
        StrView msg=rust_concat(self->arena_,SV_LIT("expected `,`, or `}`, found "),rp_token_descr(self,self->st_.token));

        // Try to recover extra trailing angle brackets
        if (a_var->ty->kind == RUST_AST_TY_Path && a_var->ty->path != NULL && !(!a_var->ty->path->segments.len)) {
            PathSegment last_segment=a_var->ty->path->segments.items[a_var->ty->path->segments.len-1];
            {bool condition_2=(rp_check_trailing_angle_brackets(self,last_segment,(ExpTokList){(ExpTok[]){EXP(Comma),EXP(CloseBrace)},2}));if(self->failed)return NULL;if (condition_2) {
                // Handle a case like `Vec<u8>>,` where we can continue parsing fields
                // after the comma
                (void)rp_eat(self,EXP(Comma));if(self->failed)return NULL;

                // `check_trailing_angle_brackets` already emitted a nicer error, as
                // proven by the presence of `_guar`. We can continue parsing.
                return a_var;
            }}
        }

        if (rp_tok_is_ident(self,self->st_.token) ||
            (self->st_.token.kind == RUST_TOK_Pound && (rp_look_ahead_tok(self,1).kind == RUST_TOK_OpenBracket))) {
            // This is likely another field, TokenKind::Pound is used for `#[..]`
            // attribute for next field. Emit the diagnostic and continue parsing.
            rp_emit(self,msg,sp);
        } else {
            rp_fail(self,msg,sp);return NULL;
        }
        break;
    }
    }
    return a_var;
}
void rp_expect_field_ty_separator(Parser *self){
    {{
        rp_expect(self,EXP(Colon));if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return ;PErr err=self->error;(void)err;self->failed=false;{
        bool eq_typo=self->st_.token.kind == RUST_TOK_Eq && (rp_tok_is_path_start(self,rp_look_ahead_tok(self,1)));
        // Try to recover from typos like `x; usize` and `x = usize`.
        Span semi_hi=self->st_.token.span;
        bool semi_typo=self->st_.token.kind == RUST_TOK_Semi && (rp_tok_is_path_start(self,rp_look_ahead_tok(self,1)) &&
                                    // We check that the type is defined on the same line as the field.
                                    !(rp_look_ahead_tok(self,1).span.lo > semi_hi.hi && rp_is_multiline(self,(Span){semi_hi.hi,rp_look_ahead_tok(self,1).span.lo})));
        if (eq_typo || semi_typo) {
            rp_bump(self);if(self->failed)return ;
            // Gracefully handle small typos.
            rp_emit_err(self,err);
        } else {
            {rp_raise(self,err);return ;}
        }
    }done_1:;}
}
FieldDef * rp_parse_name_and_ty(Parser *self,const char * adt_ty,Span lo,Visibility vis,Safety safety,AttrVec attrs){
    Ident name=rp_parse_field_ident(self,adt_ty,lo);if(self->failed)return NULL;
    if (self->st_.token.kind == RUST_TOK_Bang) {rp_unexpected(self);return NULL;}  // "macros cannot expand to ... fields" is a note
    rp_expect_field_ty_separator(self);if(self->failed)return NULL;
    Ty * ty=rp_parse_ty(self);if(self->failed)return NULL;
    if (self->st_.token.kind == RUST_TOK_Colon && (rp_look_ahead_tok(self,1).kind != RUST_TOK_Colon)) {
        rp_emit(self,SV_LIT("found single colon in a struct field type path"),self->st_.token.span);
    }
    AnonConst * default_=NULL;
    if (self->st_.token.kind == RUST_TOK_Eq) {
        rp_bump(self);if(self->failed)return NULL;
        default_ = rust_copy(self->arena_,&(AnonConst){0},sizeof(AnonConst));
        (*default_) = rp_parse_expr_anon_const(self,false);if(self->failed)return NULL;
    }
    FieldDef * f=rust_copy(self->arena_,&(FieldDef)INIT_FieldDef,sizeof(FieldDef));
    f->span = span_to(lo,self->st_.prev_token.span);
    f->has_ident = true;
    f->ident = name;
    f->vis = vis;
    f->safety = safety;
    f->ty = ty;
    f->default_ = default_;
    f->attrs = attrs;
    return f;
}
Ident rp_parse_field_ident(Parser *self,const char * adt_ty,Span lo){
    IdentboolPair ir=rp_ident_or_err(self,true);if(self->failed)return (Ident){0};
    Ident ident=ir.first;
    bool is_raw=ir.second;
    if (!is_raw && rp_ident_is_reserved(self,ident)) {
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        PErr err=(PErr){0};
        if (rp_check_fn_front_matter(self,false,Case_Sensitive)) {
            Visibility inherited_vis=(Visibility)INIT_Visibility;
            FnParseMode fn_parse_mode=(FnParseMode){.req_name=ReqName_Always,.context=FnContext_Free,.req_body=true};
            // We use `parse_fn` to get a span for the function
            AttrVec dummy_attrs=(AttrVec){0};
            {{
                (void)rp_parse_fn(self,&dummy_attrs,fn_parse_mode,lo,inherited_vis,Case_Insensitive);if(self->failed)goto recover_1;
                err = rp_make_err(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("functions are not allowed in "),sv_from_cstr(adt_ty)),SV_LIT(" definitions")),span_to(lo,self->st_.prev_token.span));
            }goto done_1;recover_1:;if(self->fatal)return (Ident){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
                rp_restore_snapshot(self,snapshot);
                err = rp_expected_ident_found_err(self);if(self->failed)return (Ident){0};
            }done_1:;}
        } else {bool condition_1=(rp_eat_keyword(self,KW(Struct)));if(self->failed)return (Ident){0};if (condition_1) {
            {{
                Item * item=rp_parse_item_struct(self);if(self->failed)goto recover_2;
                err = rp_make_err(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("structs are not allowed in "),sv_from_cstr(adt_ty)),SV_LIT(" definitions")),span_with_hi(lo,item->ident.span.hi));
            }goto done_2;recover_2:;if(self->fatal)return (Ident){0};PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                rp_restore_snapshot(self,snapshot);
                err = rp_expected_ident_found_err(self);if(self->failed)return (Ident){0};
            }done_2:;}
        } else {
            err = rp_expected_ident_found_err(self);if(self->failed)return (Ident){0};
            bool recovered=false;
            Ident let_ident=(Ident){0};
            {bool condition_2=(rp_eat_keyword_noexpect(self,RUST_KW_Let));if(self->failed)return (Ident){0};if (condition_2) {
                bool ok=false;
                {{
                    let_ident = rp_parse_ident_common(self,false);if(self->failed)goto recover_3;
                    ok = true;
                }goto done_3;recover_3:;if(self->fatal)return (Ident){0};PErr caught_3=self->error;(void)caught_3;self->failed=false;{
                }done_3:;}
                if (ok && self->st_.token.kind == RUST_TOK_Colon) recovered = true;
            }}
            if (recovered) {
                rp_emit_err(self,err);
                return let_ident;
            }
            rp_restore_snapshot(self,snapshot);
        }}
        {rp_raise(self,err);return (Ident){0};}
    }
    rp_bump(self);if(self->failed)return (Ident){0};
    return ident;
}
Item * rp_parse_item_decl_macro(Parser *self,Span lo){
    (void)lo;
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;
    DelimArgs body=(DelimArgs){0};
    if (rp_check(self,EXP(OpenBrace))) {
        body = rp_parse_delim_args(self);if(self->failed)return NULL;  // `MacBody`
    } else if (rp_check(self,EXP(OpenParen))) {
        uint32_t params_lo=rp_cur_index(self);
        Span pspan=rp_parse_token_tree(self);if(self->failed)return NULL;  // `MacParams`
        if (!rp_check(self,EXP(OpenBrace))) {rp_unexpected(self);return NULL;}
        Span bspan=rp_parse_token_tree(self);if(self->failed)return NULL;  // `MacBody`
        uint32_t body_hi=rp_cur_index(self);   // the token after the body's `}`
        // Convert `MacParams MacBody` into `{ MacParams => MacBody }`: the
        // token range covers `(..) {..}` without its outermost two delimiters.
        body.delim = DelimKind_Brace;
        body.open = span_shrink_to_lo(pspan);
        body.close = span_shrink_to_hi(bspan);
        body.tok_lo = params_lo + 1;
        body.tok_hi = body_hi > 0 ? body_hi - 1 : body_hi;
    } else {
        rp_unexpected_any(self);return NULL;
    }

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_MacroDef;
    item->ident = ident;
    item->macro_body = body;
    item->macro_rules = false;
    return item;
}
int rp_is_macro_rules_item(Parser *self){
    if (rp_check_keyword(self,KW(MacroRules))) {
        Span macro_rules_span=self->st_.token.span;

        if ((rp_look_ahead_tok(self,1).kind == RUST_TOK_Bang) &&
            (rp_tok_is_ident(self,rp_look_ahead_tok(self,2)))) {
            return 1;
        }
        if ((rp_tok_is_ident(self,rp_look_ahead_tok(self,1)))) {
            // macro_rules foo
            rp_emit(self,SV_LIT("expected `!` after `macro_rules`"),macro_rules_span);
            return 2;
        }
    }
    return 0;
}
Item * rp_parse_item_macro_rules(Parser *self,Visibility vis,bool has_bang){
    rp_expect_keyword(self,KW(MacroRules));if(self->failed)return NULL;  // `macro_rules`

    if (has_bang) {rp_expect(self,EXP(Bang));if(self->failed)return NULL;}  // `!`
    Ident ident=rp_parse_ident(self);if(self->failed)return NULL;

    {bool condition_1=(rp_eat(self,EXP(Bang)));if(self->failed)return NULL;if (condition_1) {
        // Handle macro_rules! foo!
        Span span=self->st_.prev_token.span;
        rp_emit(self,SV_LIT("macro names aren't followed by a `!`"),span);
    }}

    DelimArgs body=rp_parse_delim_args(self);if(self->failed)return NULL;
    rp_eat_semi_for_macro_if_needed(self,body);if(self->failed)return NULL;
    rp_complain_if_pub_macro(self,vis,true);

    Item * item=rust_copy(self->arena_,&(Item)INIT_Item,sizeof(Item));
    item->kind = RUST_AST_ITEM_MacroDef;
    item->ident = ident;
    item->macro_body = body;
    item->macro_rules = true;
    return item;
}
void rp_complain_if_pub_macro(Parser *self,Visibility vis,bool macro_rules){
    if (vis.kind == Visibility_Inherited) return;

    StrView vstr=vis_to_string(self,vis);
    if (macro_rules) {
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("can't qualify macro_rules invocation with `"),vstr),SV_LIT("`")),vis.span);
    } else {
        rp_emit(self,SV_LIT("can't qualify macro invocation with `pub`"),vis.span);
    }
}
void rp_eat_semi_for_macro_if_needed(Parser *self,DelimArgs args){
    // DelimArgs::need_semicolon
    {bool condition_1=(args.delim != DelimKind_Brace && !rp_eat(self,EXP(Semi)));if(self->failed)return ;if (condition_1) {
        // report_invalid_macro_expansion_item
        rp_emit(self,SV_LIT("macros that expand to items must be delimited with braces or followed by a semicolon"),delim_args_span(&args));
    }}
}
bool rp_recover_nested_adt_item(Parser *self,Kw keyword){
    if ((rp_tok_is_keyword(self,self->st_.token,RUST_KW_Enum) || rp_tok_is_keyword(self,self->st_.token,RUST_KW_Struct) || rp_tok_is_keyword(self,self->st_.token,RUST_KW_Union)) &&
        (rp_tok_is_ident(self,rp_look_ahead_tok(self,1)))) {
        Token kw_token=self->st_.token;
        StrView kw_text=rp_token_str(self,kw_token);
        Item * item=rp_parse_item(self,ForceCollect_No,AllowConstBlockItems_DoesNotMatter);if(self->failed)return false;
        if (item != NULL) {
            Span item_span=item->span;
            if (self->st_.token.kind == RUST_TOK_Comma) item_span = span_to(item_span,self->st_.token.span);
            (void)item_span;
        }
        rp_emit(self,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,rust_concat(self->arena_,SV_LIT("`"),kw_text),SV_LIT("` definition cannot be nested inside `")),sv_from_cstr(rust_lex_kw_str(keyword))),SV_LIT("`")),kw_token.span);
        // We successfully parsed the item but we must inform the caller about nested problem.
        return false;
    }
    return true;
}
FnParts rp_parse_fn(Parser *self,AttrVec * attrs,FnParseMode fn_parse_mode,Span sig_lo,Visibility vis,Case c){
    Span fn_span=self->st_.token.span;
    FnHeader header=rp_parse_fn_front_matter(self,vis,c,FrontMatterParsingMode_Function);if(self->failed)return (FnParts){0};  // `const ... fn`
    Ident ident=rp_parse_ident(self);if(self->failed)return (FnParts){0};                                                         // `foo`
    Generics generics=rp_parse_generics(self);if(self->failed)return (FnParts){0};                                                // `<'a, T, ...>`
    FnDecl * decl=NULL;
    {{
        decl = rp_parse_fn_decl(self,fn_parse_mode,AllowPlus_Yes,RecoverReturnSign_Yes);if(self->failed)goto recover_1;
    }goto done_1;recover_1:;if(self->fatal)return (FnParts){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        // If we see `for Ty ...` then user probably meant `impl` item.
        if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_For)) {rp_fail(self,SV_LIT("you might have meant to write `impl` instead of `fn`"),fn_span);return (FnParts){0};}
        {rp_raise(self,caught_1);return (FnParts){0};}
    }done_1:;}

    // Store the end of function parameters to give better diagnostics
    // inside `parse_fn_body()`.
    Span fn_params_end_sp=span_shrink_to_hi(self->st_.prev_token.span);

    FnContract * contract=rp_parse_contract(self);if(self->failed)return (FnParts){0};

    generics.where_clause = rp_parse_where_clause(self);if(self->failed)return (FnParts){0};  // `where T: Ord`

    // `fn_params_end` is needed only when it's followed by a where clause.
    OptSpan fn_params_end=(OptSpan){0};
    if (generics.where_clause.has_where_token) fn_params_end = (OptSpan){true,fn_params_end_sp};

    Span sig_hi=self->st_.prev_token.span;

    // Either `;` or `{ ... }`.
    Block * body=rp_parse_fn_body(self,attrs,ident,&sig_hi,fn_parse_mode.req_body,fn_params_end);if(self->failed)return (FnParts){0};
    FnParts f=(FnParts){0};
    f.ident = ident;
    f.sig.header = header;
    f.sig.decl = decl;
    f.sig.span = span_to(sig_lo,sig_hi);
    f.generics = generics;
    f.contract = contract;
    f.body = body;
    return f;
}
void rp_error_fn_body_not_found(Parser *self,Span ident_span,bool req_body,OptSpan fn_params_end){
    (void)ident_span;
    {{
        if (req_body)
            {rp_expected_one_of_not_found(self,(ExpTokList){0},(ExpTokList){(ExpTok[]){EXP(OpenBrace)},1});if(self->failed)goto recover_1;}
        else
            {rp_expected_one_of_not_found(self,(ExpTokList){0},(ExpTokList){(ExpTok[]){EXP(Semi),EXP(OpenBrace)},2});if(self->failed)goto recover_1;}
        return;
    }goto done_1;recover_1:;if(self->fatal)return ;PErr err=self->error;(void)err;self->failed=false;{
        if (self->st_.token.kind == RUST_TOK_CloseBrace) {
            // The enclosing `mod`, `trait` or `impl` is being closed, so keep the `fn` in
            // the AST for typechecking.
            rp_emit_err(self,err);
            return;
        }
        if (self->st_.token.kind == RUST_TOK_RArrow && fn_params_end.has) {
            // Instead of a function body, the parser has encountered a right arrow
            // preceded by a where clause.
            static const char* const kFnTraits[] = {"FnOnce", "FnMut", "Fn"};
            bool fn_trait=false;
            for(size_t item2=0;item2<3;++item2){const char * name=kFnTraits[item2];if (rp_tok_is_ident_named(self,self->st_.prev_token,sv_from_cstr(name))) fn_trait = true;}
            {{
                (void)rp_parse_ret_ty(self,AllowPlus_Yes,RecoverQPath_Yes,RecoverReturnSign_Yes);if(self->failed)goto recover_3;
            }goto done_3;recover_3:;if(self->fatal)return ;PErr caught_3=self->error;(void)caught_3;self->failed=false;{
                {rp_raise(self,err);return ;}
            }done_3:;}
            PErr e=err;
            if (!fn_trait) e.msg=SV_LIT("return type should be specified after the function parameters");
            {rp_raise(self,e);return ;}
        }
        {rp_raise(self,err);return ;}
    }done_1:;}
}
Block * rp_parse_fn_body(Parser *self,AttrVec * attrs,Ident ident,Span * sig_hi,bool req_body,OptSpan fn_params_end){
    bool has_semi=req_body ? self->st_.token.kind == RUST_TOK_Semi
                             // Only include `;` in list of expected tokens if body is not required
                             : rp_check(self,EXP(Semi));
    AttrVec inner_attrs=(AttrVec){0};
    Block * body=NULL;
    if (has_semi) {
        // Include the trailing semicolon in the span of the signature
        rp_expect_semi(self);if(self->failed)return NULL;
        (*sig_hi) = self->st_.prev_token.span;
    } else if (rp_check(self,EXP(OpenBrace))) {
        bool prev_in_fn_body=self->st_.in_fn_body;
        self->st_.in_fn_body = true;
        {{
            AttrVecBlockPtrPair r=rp_parse_block_common(self,self->st_.token.span,BlockCheckMode_Default,(OptSpan){0});if(self->failed)goto recover_1;
            if (self->st_.fn_body_missing_semi_guar) {
                self->st_.fn_body_missing_semi_guar = false;
                Stmt * s=rp_mk_stmt(self,r.second->span,RUST_AST_STMT_Expr);
                s->expr = rp_mk_expr_err(self,r.second->span);
                arena_push(self->arena_,&r.second->stmts,(s));
            }
            inner_attrs = r.first;
            body = r.second;
        }goto done_1;recover_1:;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
            self->st_.in_fn_body = prev_in_fn_body;
            {rp_raise(self,caught_1);return NULL;}
        }done_1:;}
        self->st_.in_fn_body = prev_in_fn_body;
    } else if (self->st_.token.kind == RUST_TOK_Eq) {
        // Recover `fn foo() = $expr;`.
        rp_bump(self);if(self->failed)return NULL;  // `=`
        Span eq_sp=self->st_.prev_token.span;
        (void)rp_parse_expr(self);if(self->failed)return NULL;
        rp_expect_semi(self);if(self->failed)return NULL;  // `;`
        Span span=span_to(eq_sp,self->st_.prev_token.span);
        rp_emit(self,SV_LIT("function body cannot be `= expression;`"),span);
        body = rp_mk_block_err(self,span);
    } else {
        rp_error_fn_body_not_found(self,ident.span,req_body,fn_params_end);if(self->failed)return NULL;
    }
    for(size_t item2=0;item2<inner_attrs.len;++item2){Attribute *a=&inner_attrs.items[item2];arena_push(self->arena_,attrs,((*a)));}
    return body;
}
static int rp_check_impl_frontmatter_part(Parser *self,const Kw *capture_ALL_QUALS,Token t){
            if (rp_tok_is_keyword(self,t,RUST_KW_Impl)) return 1;
            for(size_t item1=0;item1<2;++item1){Kw q=capture_ALL_QUALS[item1];if (rp_tok_is_keyword(self,t,q)) return 0;}
            return -1;
        }
bool rp_check_impl_frontmatter(Parser *self,size_t look_ahead_n){
    static const Kw ALL_QUALS[] = {RUST_KW_Const, RUST_KW_Unsafe};
    // In most cases, we only need to check the next token, but `impl` can come after
    // qualifiers.
    if (rp_check_keyword(self,KW(Impl))) return true;
    size_t i=0;
    while (i < 2) {
        int action=rp_check_impl_frontmatter_part(self,ALL_QUALS,rp_look_ahead_tok(self,i + look_ahead_n));
        if (action == 1) return true;
        if (action == -1) return false;
        ++i;
    }
    return rp_is_keyword_ahead(self,i,(KwList){(Kw[]){RUST_KW_Impl},1});
}
static bool rp_check_fn_front_matter_part(Parser *self,Case *capture_c,size_t *capture_nquals,const ExpKw * *capture_quals,Token t){
            // `$qual fn` or `$qual $qual`:
            if (rp_tok_is_keyword_case(self,t,RUST_KW_Fn,(*capture_c))) return true;
            bool qual_next=false;
            if (t.kind == RUST_TOK_Ident && !t.raw) {
                // `$qual $qual` where the second is reserved
                for (size_t i=0; i < (*capture_nquals); ++i)
                    if (t.kw == (*capture_quals)[i].kw && rust_lex_kw_is_reserved(t.kw,self->edition_)) qual_next = true;
                if (!qual_next && (*capture_c) == Case_Insensitive) {
                    StrView lower=t.sym;
                    for (size_t i=0; i < (*capture_nquals); ++i)
                        if (sv_eq_ignore_ascii_case(lower,sv_from_cstr(rust_lex_kw_str((*capture_quals)[i].kw)))) qual_next = true;
                }
            }
            return qual_next
                   // Rule out 2015 `const async: T = val`.
                   && !rp_is_unsafe_foreign_mod(self)
                   // Rule out `async gen {` and `async gen move {`
                   && !rp_is_async_gen_block(self)
                   // Rule out `const unsafe auto` and `const unsafe trait` and `const unsafe impl`.
                   && !rp_is_keyword_ahead(self,2,(KwList){(Kw[]){RUST_KW_Auto,RUST_KW_Trait,RUST_KW_Impl},3});
        }
bool rp_check_fn_front_matter(Parser *self,bool check_pub,Case c){
    // We use an over-approximation here.
    // `const const`, `fn const` won't parse, but we're not stepping over other syntax either.
    // `pub` is added in case users got confused with the ordering like `async pub fn`,
    // only if it wasn't preceded by `default` as `default pub` is invalid.
    static const ExpKw ALL_QUALS[] = {KW_INIT(Pub), KW_INIT(Gen), KW_INIT(Const), KW_INIT(Async), KW_INIT(Unsafe), KW_INIT(Safe), KW_INIT(Extern)};
    const ExpKw * quals=check_pub ? ALL_QUALS : ALL_QUALS + 1;
    size_t nquals=check_pub ? 7 : 6;

    // Rationale for checking for "Definitely an `fn`" first.
    if (rp_check_keyword_case(self,KW(Fn),c)) return true;  // Definitely an `fn`.

    bool any=false;
    for (size_t i=0; i < nquals && !any; ++i) any = rp_check_keyword_case(self,quals[i],c);
    if (any) {
        bool la=rp_check_fn_front_matter_part(self,&c,&nquals,&quals,rp_look_ahead_tok(self,1));
        if (la) return true;
    }

    // `extern ABI fn`
    if (rp_check_keyword_case(self,KW(Extern),c) &&
        (rp_tok_can_begin_string_literal(self,rp_look_ahead_tok(self,1)))) {
        TreeAhead t2=(TreeAhead)INIT_TreeAhead;
        if (rp_tree_look_ahead(self,2,&t2) && !t2.delimited && rp_tok_is_keyword_case(self,t2.tok,RUST_KW_Fn,c)) return true;
        // This branch is only for better diagnostics; `pub`, `unsafe`, etc. are not
        // allowed here.
        if (rp_may_recover(self) && rp_tree_look_ahead(self,2,&t2) && !t2.delimited) {
            bool is_qual=false;
            for(size_t item2=0;item2<sizeof(ALL_QUALS)/sizeof(*ALL_QUALS);++item2){ExpKw q=ALL_QUALS[item2];if (rp_tok_is_keyword(self,t2.tok,q.kw)) is_qual = true;}
            TreeAhead t3=(TreeAhead)INIT_TreeAhead;
            if (is_qual && rp_tree_look_ahead(self,3,&t3) && !t3.delimited && rp_tok_is_keyword_case(self,t3.tok,RUST_KW_Fn,c))
                return true;
        }
    }
    return false;
}
FnHeader rp_parse_fn_front_matter(Parser *self,Visibility orig_vis,Case c,FrontMatterParsingMode parsing_mode){
    (void)orig_vis;  // only steers suggestions
    Span sp_start=self->st_.token.span;
    Constness constness=rp_parse_constness(self,c);if(self->failed)return (FnHeader){0};
    if (parsing_mode == FrontMatterParsingMode_FunctionPtrType && constness.yes) {
        rp_emit(self,SV_LIT("an `fn` pointer type cannot be `const`"),constness.span);
    }

    Span async_start_sp=self->st_.token.span;
    CoroutineKind coroutine_kind=rp_parse_coroutine_kind(self,c);if(self->failed)return (FnHeader){0};
    if (parsing_mode == FrontMatterParsingMode_FunctionPtrType && coroutine_kind.kind == CoroutineKind_Async) {
        rp_emit(self,SV_LIT("an `fn` pointer type cannot be `async`"),coroutine_kind.span);
    }
    // FIXME(gen_blocks): emit a similar error if the user tries to use `gen fn` or `async gen fn`.

    Span unsafe_start_sp=self->st_.token.span;
    Safety safety=rp_parse_safety(self,c);if(self->failed)return (FnHeader){0};

    Span ext_start_sp=self->st_.token.span;
    Extern ext=rp_parse_extern(self,c);if(self->failed)return (FnHeader){0};

    if (coroutine_kind.kind == CoroutineKind_Async && self->edition_ == RUST_EDITION_E2015) {
        rp_emit(self,SV_LIT("`async fn` is not permitted in Rust 2015"),coroutine_kind.span);
    }

    FnHeader header=(FnHeader){0};
    header.constness = constness;
    header.coroutine_kind = coroutine_kind;
    header.safety = safety;
    header.ext = ext;

    {bool condition_1=(!rp_eat_keyword_case(self,KW(Fn),c));if(self->failed)return (FnHeader){0};if (condition_1) {
        // It is possible for `expect_one_of` to recover given the contents of
        // `self.expected_token_types`, therefore, do not use `self.unexpected()` which doesn't
        // account for this.
        bool ok=false;
        PErr err=(PErr){0};
        {{
            (void)rp_expect_one_of(self,(ExpTokList){0},(ExpTokList){0});if(self->failed)goto recover_1;
            ok = true;
        }goto done_1;recover_1:;if(self->fatal)return (FnHeader){0};PErr e=self->error;(void)e;self->failed=false;{
            err = e;
        }done_1:;}
        if (ok) return header;

        // Qualifier keywords ordering check
        ;
        Constness recover_constness=constness;
        CoroutineKind recover_coroutine_kind=coroutine_kind;
        Safety recover_safety=safety;
        WrongKw wrong_kw=WrongKw_None;
        // This will allow the machine fix to directly place the keyword in the correct place or to indicate
        // that the keyword is already present and the second instance should be removed.
        if (rp_check_keyword(self,KW(Const))) {
            if (constness.yes) {
                wrong_kw = WrongKw_Duplicated;
            } else {
                recover_constness.yes = true;
                recover_constness.span = self->st_.token.span;
                if (parsing_mode == FrontMatterParsingMode_Function) {
                    wrong_kw = WrongKw_Misplaced;
                    (void)async_start_sp;
                } else {
                    rp_emit(self,SV_LIT("an `fn` pointer type cannot be `const`"),self->st_.token.span);
                    wrong_kw = WrongKw_MisplacedDisallowedQualifier;
                }
            }
        } else if (rp_check_keyword(self,KW(Async))) {
            if (coroutine_kind.kind == CoroutineKind_Async || coroutine_kind.kind == CoroutineKind_AsyncGen) {
                wrong_kw = WrongKw_Duplicated;
            } else if (coroutine_kind.kind == CoroutineKind_Gen) {
                recover_coroutine_kind.kind = CoroutineKind_AsyncGen;
                recover_coroutine_kind.span = self->st_.token.span;
                wrong_kw = WrongKw_Misplaced;
                (void)unsafe_start_sp;
            } else {
                recover_coroutine_kind.kind = CoroutineKind_Async;
                recover_coroutine_kind.span = self->st_.token.span;
                if (parsing_mode == FrontMatterParsingMode_Function) {
                    wrong_kw = WrongKw_Misplaced;
                } else {
                    rp_emit(self,SV_LIT("an `fn` pointer type cannot be `async`"),self->st_.token.span);
                    wrong_kw = WrongKw_MisplacedDisallowedQualifier;
                }
            }
        } else if (rp_check_keyword(self,KW(Unsafe))) {
            if (safety.kind == Safety_Unsafe) {
                wrong_kw = WrongKw_Duplicated;
            } else {
                recover_safety.kind = Safety_Unsafe;
                recover_safety.span = self->st_.token.span;
                wrong_kw = WrongKw_Misplaced;
                (void)ext_start_sp;
            }
        } else if (rp_check_keyword(self,KW(Safe))) {
            if (safety.kind == Safety_Safe) {
                wrong_kw = WrongKw_Duplicated;
            } else {
                recover_safety.kind = Safety_Safe;
                recover_safety.span = self->st_.token.span;
                wrong_kw = WrongKw_Misplaced;
            }
        }

        if (wrong_kw == WrongKw_None && rp_check_keyword(self,KW(Pub))) {
            // Recover incorrect visibility order such as `async pub`
            (void)sp_start;
            {{
                (void)rp_parse_visibility(self,FollowedByType_No);if(self->failed)goto recover_2;
            }goto done_2;recover_2:;if(self->fatal)return (FnHeader){0};PErr caught_2=self->error;(void)caught_2;self->failed=false;{
                {rp_raise(self,err);return (FnHeader){0};}
            }done_2:;}
            // Only suggestions follow.
        }

        // FIXME(gen_blocks): add keyword recovery logic for genness

        if (wrong_kw != WrongKw_None && rp_may_recover(self) &&
            (rp_tok_is_keyword_case(self,rp_look_ahead_tok(self,1),RUST_KW_Fn,c))) {
            // Advance past the misplaced keyword and `fn`
            rp_bump(self);if(self->failed)return (FnHeader){0};
            rp_bump(self);if(self->failed)return (FnHeader){0};
            // When we recover from a `MisplacedDisallowedQualifier`, we already emitted an error for the disallowed qualifier
            // So we don't need to emit another error here
            if (wrong_kw != WrongKw_MisplacedDisallowedQualifier) rp_emit_err(self,err);
            header.constness = recover_constness;
            header.safety = recover_safety;
            header.coroutine_kind = recover_coroutine_kind;
            return header;
        }

        {rp_raise(self,err);return (FnHeader){0};}
    }}

    return header;
}
FnDecl * rp_parse_fn_decl(Parser *self,FnParseMode fn_parse_mode,AllowPlus ret_allow_plus,RecoverReturnSign recover_return_sign){
    FnDecl * d=rust_copy(self->arena_,&(FnDecl){0},sizeof(FnDecl));
    d->inputs = rp_parse_fn_params(self,fn_parse_mode);if(self->failed)return NULL;
    d->output = rp_parse_ret_ty(self,ret_allow_plus,RecoverQPath_Yes,recover_return_sign);if(self->failed)return NULL;
    return d;
}
static Param * rp_parse_fn_params_part(Parser *self,FnParseMode *capture_fn_parse_mode,bool *capture_first_param){
        rp_recover_vcs_conflict_marker(self);if(self->failed)return NULL;
        ParserState snapshot=rp_create_snapshot_for_diagnostic(self);
        Param * param=NULL;
        {{
            param = rp_parse_param_general(self,(*capture_fn_parse_mode),(*capture_first_param),true);if(self->failed)goto recover_1;
        }goto done_1;recover_1:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
            rp_emit_err(self,e);
            Span lo=self->st_.prev_token.kind == RUST_TOK_OpenParen ? span_shrink_to_hi(self->st_.prev_token.span) : self->st_.prev_token.span;
            rp_restore_snapshot(self,snapshot);
            // Skip every token until next possible arg or end.
            rp_eat_to_tokens(self,(ExpTokList){(ExpTok[]){EXP(Comma),EXP(CloseParen)},2});if(self->failed)return NULL;
            // Create a placeholder argument for proper arg count (issue #34264).
            Ident dummy=(Ident){0};
            dummy.name=SV_LIT("dummy");
            dummy.span = span_to(lo,self->st_.prev_token.span);
            param = rp_dummy_arg(self,dummy);
        }done_1:;}
        // ...now that we've parsed the first argument, `self` is no longer allowed.
        (*capture_first_param) = false;
        return param;
    }
typedef struct {FnParseMode *fn_parse_mode;bool *first_param;} rp_parse_fn_params_part_data;
static void rp_parse_fn_params_part_read(Parser *self,void *data,void *out){rp_parse_fn_params_part_data *ctx=data;*(Param * *)out=rp_parse_fn_params_part(self,ctx->fn_parse_mode,ctx->first_param);if(self->failed)return ;}
static ParamPtrVec rp_parse_fn_params_part_list(Parser *self,void *data,ExpTok open,ExpTok close,ExpTokList stops,TokList other,SeqSep sep,Trailing *trailing,bool *recovered){ParamPtrVec list={0};list.items=rp_sequence(self,data,rp_parse_fn_params_part_read,sizeof(Param *),open,close,stops,other,sep,trailing,recovered,&list.len);if(self->failed)return (ParamPtrVec){0};list.cap=list.len;return list;}
ParamPtrVec rp_parse_fn_params(Parser *self,FnParseMode fn_parse_mode){
    bool first_param=true;
    // Parse the arguments, starting out with `self` being allowed...
    if (self->st_.token.kind != RUST_TOK_OpenParen
        // might be typo'd trait impl, handled elsewhere
        && !rp_tok_is_keyword(self,self->st_.token,RUST_KW_For)) {
        // recover from missing argument list, e.g. `fn main -> () {}`
        rp_emit(self,SV_LIT("missing parameters for function definition"),span_shrink_to_hi(self->st_.prev_token.span));
        return (ParamPtrVec){0};
    }

    ParamPtrVec params=rp_parse_fn_params_part_list(self,&(rp_parse_fn_params_part_data){&fn_parse_mode,&first_param},EXP(OpenParen),EXP(CloseParen),(ExpTokList){0},(TokList){0},seq_sep_trailing_allowed(EXP(Comma)),NULL,NULL);if(self->failed)return (ParamPtrVec){0};
    // Replace duplicated recovered params with `_` pattern to avoid unnecessary errors.
    rp_deduplicate_recovered_params_names(self,&params);
    return params;
}
static Param * rp_parse_param_general_inner(Parser *self,FnParseMode fn_parse_mode,bool first_param,bool recover_arg_parse_){
    
    Span lo=self->st_.token.span;
    AttrWrapper attrs=rp_parse_outer_attributes(self);if(self->failed)return NULL;

    // Possibly parse `self`. Recover if we parsed it and it wasn't allowed here.
    {Param * param=rp_parse_self_param(self);if(self->failed)return NULL;if (param) {
        param->attrs = attrs.attrs;
        return first_param ? param : rp_recover_bad_self_param(self,param);
    }}

    bool is_dot_dot_dot=self->st_.token.kind == RUST_TOK_DotDotDot;
    bool is_name_required=0;
    switch (fn_parse_mode.req_name) {
    case ReqName_Always: is_name_required = true; break;
    case ReqName_Never: is_name_required = false; break;
    case ReqName_Edition2018: is_name_required = self->edition_ >= RUST_EDITION_E2018; break;
    case ReqName_NotDotDotDot: is_name_required = !is_dot_dot_dot; break;
    default: is_name_required = true; break;
    }
    // VARARGS_WITHOUT_PATTERN is a lint.
    if (is_name_required && is_dot_dot_dot) is_name_required = false;

    Pat * pat=NULL;
    Ty * ty=NULL;
    if (is_name_required || rp_is_named_param(self)) {
        PatPtrboolPair pc=rp_parse_fn_param_pat_colon(self);if(self->failed)return NULL;
        pat = pc.first;
        if (!pc.second) {
            PErr err=(PErr){0};
            {{
                rp_unexpected(self);goto recover_1;
            }goto done_1;recover_1:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
                err = e;
            }done_1:;}
            Ident ident=(Ident){0};
            {bool condition_1=(rp_parameter_without_type(self,pat,is_name_required,first_param,&ident));if(self->failed)return NULL;if (condition_1) {
                rp_emit_err(self,err);
                return rp_dummy_arg(self,ident);
            }}
            {rp_raise(self,err);return NULL;}
        }

        rp_eat_incorrect_doc_comment_for_param_type(self);if(self->failed)return NULL;
        ty = rp_parse_ty_for_param(self);if(self->failed)return NULL;
    } else {
        ParserState parser_snapshot_before_ty=rp_create_snapshot_for_diagnostic(self);
        rp_eat_incorrect_doc_comment_for_param_type(self);if(self->failed)return NULL;
        Ty * t=NULL;
        bool ok=false;
        PErr err=(PErr){0};
        {{
            t = rp_parse_ty_for_param(self);if(self->failed)goto recover_2;
            ok = true;
        }goto done_2;recover_2:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
            err = e;
        }done_2:;}
        if (ok) {
            if (t->kind == RUST_AST_TY_Path && t->path != NULL && !(!t->path->segments.len)) {
                PathSegment segment=t->path->segments.items[t->path->segments.len-1];
                {bool condition_2=(rp_check_trailing_angle_brackets(self,segment,(ExpTokList){(ExpTok[]){EXP(CloseParen)},1}));if(self->failed)return NULL;if (condition_2) return rp_dummy_arg(self,segment.ident);}
            }
            if (self->st_.token.kind != RUST_TOK_Comma && self->st_.token.kind != RUST_TOK_CloseParen) {
                // This wasn't actually a type, but a pattern looking like a type,
                // so we are going to rollback and re-parse for recovery.
                {{
                    rp_unexpected_any(self);goto recover_3;
                }goto done_3;recover_3:;if(self->fatal)return NULL;PErr e=self->error;(void)e;self->failed=false;{
                    err = e;
                    ok = false;
                }done_3:;}
            }
        }
        if (ok) {
            pat = rp_mk_pat(self,t->span,RUST_AST_PAT_Missing);
            ty = t;
        } else if (self->st_.token.kind == RUST_TOK_DotDotDot) {
            {rp_raise(self,err);return NULL;}
        } else if (self->st_.unmatched_angle_bracket_count > 0) {
            // Recovering here would lead to a parse error on the angle bracket.
            {rp_raise(self,err);return NULL;}
        } else if (recover_arg_parse_) {
            // Recover from attempting to parse the argument as a type without pattern.
            rp_restore_snapshot(self,parser_snapshot_before_ty);
            PatPtrTyPtrPair r=rp_recover_arg_parse(self);if(self->failed)return NULL;
            pat = r.first;
            ty = r.second;
        } else {
            {rp_raise(self,err);return NULL;}
        }
    }

    Span span=span_to(lo,self->st_.prev_token.span);
    Param * p=rust_copy(self->arena_,&(Param){0},sizeof(Param));
    p->attrs = attrs.attrs;
    p->pat = pat;
    p->span = span;
    p->ty = ty;
    return p;
}
Param * rp_parse_param_general(Parser *self,FnParseMode fn_parse_mode,bool first_param,bool recover_arg_parse_){if(self->depth_>=self->max_depth_){rp_fail(self,SV_LIT("nesting too deep for mep's parser"),self->st_.token.span);return NULL;}++self->depth_;Param * value=rp_parse_param_general_inner(self,fn_parse_mode,first_param,recover_arg_parse_);--self->depth_;return value;}
static Ident rp_parse_self_param_expect_self_ident(Parser *self){
        Ident ident=rp_tok_ident(self,self->st_.token);
        rp_bump(self);if(self->failed)return (Ident){0};
        return ident;
    }
static bool rp_parse_self_param_is_isolated_self(Parser *self,size_t n){
        return rp_is_keyword_ahead(self,n,(KwList){(Kw[]){RUST_KW_SelfLower},1}) &&
               (rp_look_ahead_tok(self,n + 1).kind != RUST_TOK_PathSep);
    }
static bool rp_parse_self_param_is_isolated_pin_const_self(Parser *self,size_t n){
        return (rp_tok_is_ident_named(self,rp_look_ahead_tok(self,n),SV_LIT("pin")) && !rp_look_ahead_tok(self,n).raw) &&
               rp_is_keyword_ahead(self,n + 1,(KwList){(Kw[]){RUST_KW_Const},1}) && rp_parse_self_param_is_isolated_self(self,n + 2);
    }
static bool rp_parse_self_param_is_isolated_mut_self(Parser *self,size_t n){ return rp_is_keyword_ahead(self,n,(KwList){(Kw[]){RUST_KW_Mut},1}) && rp_parse_self_param_is_isolated_self(self,n + 1); }
static bool rp_parse_self_param_is_isolated_pin_mut_self(Parser *self,size_t n){
        return (rp_tok_is_ident_named(self,rp_look_ahead_tok(self,n),SV_LIT("pin")) && !rp_look_ahead_tok(self,n).raw) &&
               rp_parse_self_param_is_isolated_mut_self(self,n + 1);
    }
static void rp_parse_self_param_parse_self_possibly_typed(Parser *self,Ident *capture_eself_ident,Span *capture_eself_hi,Mutability *capture_m,SK *capture_sk,Ty * *capture_explicit_ty,Mutability mm){
        (*capture_eself_ident) = rp_parse_self_param_expect_self_ident(self);if(self->failed)return ;
        (*capture_eself_hi) = self->st_.prev_token.span;
        (*capture_m) = mm;
        {bool condition_1=(rp_eat(self,EXP(Colon)));if(self->failed)return ;if (condition_1) {
            (*capture_sk) = SK_Explicit;
            (*capture_explicit_ty) = rp_parse_ty(self);if(self->failed)return ;
        } else {
            (*capture_sk) = SK_Value;
        }}
    }
static Ident rp_parse_self_param_expect_self_ident_not_typed(Parser *self){
        Ident ident=rp_parse_self_param_expect_self_ident(self);if(self->failed)return (Ident){0};
        // Recover `: Type` after a qualified self
        {bool condition_1=(rp_may_recover(self) && rp_eat_noexpect(self,RUST_TOK_Colon));if(self->failed)return (Ident){0};if (condition_1) {
            ParserState snap=rp_create_snapshot_for_diagnostic(self);
            {{
                Ty * ty=rp_parse_ty(self);if(self->failed)goto recover_1;
                rp_emit(self,SV_LIT("type not allowed for shorthand `self` parameter"),ty->span);
            }goto done_1;recover_1:;if(self->fatal)return (Ident){0};PErr caught_1=self->error;(void)caught_1;self->failed=false;{
                rp_restore_snapshot(self,snap);
            }done_1:;}
        }}
        return ident;
    }
static void rp_parse_self_param_recover_self_ptr(Parser *self,SK *capture_sk,Mutability *capture_m,Ident *capture_eself_ident,Span *capture_eself_hi){
        rp_emit(self,SV_LIT("cannot pass `self` by raw pointer"),self->st_.token.span);
        (*capture_sk) = SK_Value;
        (*capture_m) = Mutability_Not;
        (*capture_eself_ident) = rp_parse_self_param_expect_self_ident(self);if(self->failed)return ;
        (*capture_eself_hi) = self->st_.prev_token.span;
    }
Param * rp_parse_self_param(Parser *self){
    // Extract an identifier *after* having confirmed that the token is one.
    
    // is `self` is `n` tokens ahead?
    
    // is `pin const self` `n` tokens ahead?
    
    // is `mut self` `n` tokens ahead?
    
    // is `pin mut self` `n` tokens ahead?
    

    // SelfKind
    ;
    SK sk=SK_Value;
    Mutability m=Mutability_Not;
    bool has_lt=false;
    Lifetime lt=(Lifetime){0};
    Ty * explicit_ty=NULL;
    Ident eself_ident=(Ident){0};
    Span eself_hi=(Span){0};

    // Parse `self` or `self: TYPE`. We already know the current token is `self`.
    
    
    // Recover for the grammar `*self`, `*const self`, and `*mut self`.
    

    // Parse optional `self` parameter of a method.
    // Only a limited set of initial token sequences is considered `self` parameters; anything
    // else is parsed as a normal function parameter list, so some lookahead is required.
    Span eself_lo=self->st_.token.span;
    if (self->st_.token.kind == RUST_TOK_And) {
        has_lt = (rp_tok_is_lifetime(self,rp_look_ahead_tok(self,1)));
        size_t skip_lifetime_count=has_lt ? 1 : 0;
        if (rp_parse_self_param_is_isolated_self(self,skip_lifetime_count + 1)) {
            // `&self`
            // `&'lt self`
            rp_bump(self);if(self->failed)return NULL;  // &
            if (has_lt) {lt = rp_expect_lifetime(self);if(self->failed)return NULL;}
            sk = SK_Region;
            m = Mutability_Not;
        } else if (rp_parse_self_param_is_isolated_mut_self(self,skip_lifetime_count + 1)) {
            // `&mut self`
            // `&'lt mut self`
            rp_bump(self);if(self->failed)return NULL;  // &
            if (has_lt) {lt = rp_expect_lifetime(self);if(self->failed)return NULL;}
            rp_bump(self);if(self->failed)return NULL;  // mut
            sk = SK_Region;
            m = Mutability_Mut;
        } else if (rp_parse_self_param_is_isolated_pin_const_self(self,skip_lifetime_count + 1)) {
            // `&pin const self`
            rp_bump(self);if(self->failed)return NULL;  // &
            if (has_lt) {lt = rp_expect_lifetime(self);if(self->failed)return NULL;}
            rp_bump(self);if(self->failed)return NULL;  // pin
            rp_bump(self);if(self->failed)return NULL;  // const
            sk = SK_Pinned;
            m = Mutability_Not;
        } else if (rp_parse_self_param_is_isolated_pin_mut_self(self,skip_lifetime_count + 1)) {
            // `&pin mut self`
            rp_bump(self);if(self->failed)return NULL;  // &
            if (has_lt) {lt = rp_expect_lifetime(self);if(self->failed)return NULL;}
            rp_bump(self);if(self->failed)return NULL;  // pin
            rp_bump(self);if(self->failed)return NULL;  // mut
            sk = SK_Pinned;
            m = Mutability_Mut;
        } else {
            // `&not_self`
            return NULL;
        }
        Span hi=self->st_.token.span;
        eself_ident = rp_parse_self_param_expect_self_ident_not_typed(self);if(self->failed)return NULL;
        eself_hi = hi;
    } else if (self->st_.token.kind == RUST_TOK_Star && rp_parse_self_param_is_isolated_self(self,1)) {
        // `*self`
        rp_bump(self);if(self->failed)return NULL;
        rp_parse_self_param_recover_self_ptr(self,&sk,&m,&eself_ident,&eself_hi);if(self->failed)return NULL;
    } else if (self->st_.token.kind == RUST_TOK_Star && (rp_tok_is_mutability(self,rp_look_ahead_tok(self,1))) &&
               rp_parse_self_param_is_isolated_self(self,2)) {
        // `*mut self` and `*const self`
        rp_bump(self);if(self->failed)return NULL;
        rp_bump(self);if(self->failed)return NULL;
        rp_parse_self_param_recover_self_ptr(self,&sk,&m,&eself_ident,&eself_hi);if(self->failed)return NULL;
    } else if (self->st_.token.kind == RUST_TOK_Ident && rp_parse_self_param_is_isolated_self(self,0)) {
        // `self` and `self: TYPE`
        rp_parse_self_param_parse_self_possibly_typed(self,&eself_ident,&eself_hi,&m,&sk,&explicit_ty,Mutability_Not);if(self->failed)return NULL;
    } else if (self->st_.token.kind == RUST_TOK_Ident && rp_parse_self_param_is_isolated_mut_self(self,0)) {
        // `mut self` and `mut self: TYPE`
        rp_bump(self);if(self->failed)return NULL;
        rp_parse_self_param_parse_self_possibly_typed(self,&eself_ident,&eself_hi,&m,&sk,&explicit_ty,Mutability_Mut);if(self->failed)return NULL;
    } else {
        return NULL;
    }

    // Param::from_self
    Span eself_span=span_to(eself_lo,eself_hi);
    Span span=span_to(eself_span,eself_ident.span);
    Ty * infer_ty=rp_mk_ty(self,eself_ident.span,RUST_AST_TY_ImplicitSelf);
    Mutability pat_mutbl=m;
    Ty * ty=NULL;
    switch (sk) {
    case SK_Explicit: ty = explicit_ty; break;
    case SK_Value: ty = infer_ty; break;
    case SK_Region:
        pat_mutbl = Mutability_Not;
        ty = rp_mk_ty(self,span,RUST_AST_TY_Ref);
        ty->inner = infer_ty;
        ty->mutbl = m;
        ty->has_lifetime = has_lt;
        ty->lifetime = lt;
        break;
    case SK_Pinned:
        ty = rp_mk_ty(self,span,RUST_AST_TY_PinnedRef);
        ty->inner = infer_ty;
        ty->mutbl = m;
        ty->has_lifetime = has_lt;
        ty->lifetime = lt;
        break;
    }
    Pat * pat=rp_mk_pat(self,span,RUST_AST_PAT_Ident);
    pat->mutbl = pat_mutbl;
    pat->ident = eself_ident;
    Param * p=rust_copy(self->arena_,&(Param){0},sizeof(Param));
    p->pat = pat;
    p->span = span;
    p->ty = ty;
    return p;
}
bool rp_is_named_param(Parser *self){
    size_t offset=0;
    if (self->st_.token.kind == RUST_TOK_And || self->st_.token.kind == RUST_TOK_AndAnd)
        offset = 1;
    else if (rp_tok_is_keyword(self,self->st_.token,RUST_KW_Mut))
        offset = 1;
    return (rp_tok_is_ident(self,rp_look_ahead_tok(self,offset))) &&
           (rp_look_ahead_tok(self,offset + 1).kind == RUST_TOK_Colon);
}
bool rp_recover_self_param(Parser *self){
    {{
        (void)rp_parse_outer_attributes(self);if(self->failed)goto recover_1;
        {bool parsed_value=rp_parse_self_param(self) != NULL;if(self->failed)goto recover_1;return parsed_value;}
    }goto done_1;recover_1:;if(self->fatal)return false;PErr caught_1=self->error;(void)caught_1;self->failed=false;{
        return false;
    }done_1:;}
    return false;
}
