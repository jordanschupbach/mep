// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR Apache-2.0).
#include "rust_parse_internal.h"
static bool attr_ops__part(void * parser,RustLexTokenKind kind){Parser *self=(Parser*)parser;if(self->failed)return false;
        Parser * p=((Parser *)parser);
        return kind == RUST_TOK_Pound ? rp_eat(p,EXP(Pound)) : rp_eat(p,EXP(Bang));
    }
static void attr_ops__part_2(void * parser,RustLexTokenKind kind){Parser *self=(Parser*)parser;if(self->failed)return ;
        Parser * p=((Parser *)parser);
        switch (kind) {
        case RUST_TOK_OpenBracket: rp_expect(p,EXP(OpenBracket));if(self->failed)return ; break;
        case RUST_TOK_CloseBracket: rp_expect(p,EXP(CloseBracket));if(self->failed)return ; break;
        case RUST_TOK_OpenParen: rp_expect(p,EXP(OpenParen));if(self->failed)return ; break;
        case RUST_TOK_CloseParen: rp_expect(p,EXP(CloseParen));if(self->failed)return ; break;
        }
    }
static bool attr_ops__part_3(void * parser,RustLexKeyword unused1){(void)unused1;Parser *self=(Parser*)parser;if(self->failed)return false; return rp_eat_keyword(((Parser *)parser),KW(Unsafe)); }
static RustParseAttrSpan attr_ops__part_4(void * parser){Parser *self=(Parser*)parser;if(self->failed)return (RustParseAttrSpan){0};
        Span span=((Parser *)parser)->st_.prev_token.span;
        return (RustParseAttrSpan){.lo=span.lo,.hi=span.hi};
    }
static void attr_ops__part_5(void * parser,void * attr){Parser *self=(Parser*)parser;if(self->failed)return ; rp_parse_attr_item(((Parser *)parser),((Attribute *)attr));if(self->failed)return ; }
static void attr_ops__part_6(void * parser,void * attr){Parser *self=(Parser*)parser;if(self->failed)return ;
        ((Attribute *)attr)->path = rp_parse_path(((Parser *)parser),PathStyle_Mod);if(self->failed)return ;
    }
static void attr_ops__part_7(void * parser,void * attr){Parser *self=(Parser*)parser;if(self->failed)return ;
        ((Attribute *)attr)->args = rp_parse_attr_args(((Parser *)parser));if(self->failed)return ;
    }
static const RustParseAttrOps attr_ops_={
    attr_ops__part,
    attr_ops__part_2,
    attr_ops__part_3,
    attr_ops__part_4,
    attr_ops__part_5,
    attr_ops__part_6,
    attr_ops__part_7,
};
static bool attr_list_ops__part(void * parser){Parser *self=(Parser*)parser;if(self->failed)return false; return rp_check(((Parser *)parser),EXP(Pound)); }
static bool attr_list_ops__part_2(void * parser){Parser *self=(Parser*)parser;if(self->failed)return false; return rp_look_ahead_tok(((Parser *)parser),1).kind == RUST_TOK_Bang; }
static uint8_t attr_list_ops__part_3(void * parser){Parser *self=(Parser*)parser;if(self->failed)return (uint8_t){0};
        Token token=((Parser *)parser)->st_.token;
        return token.kind == RUST_TOK_DocComment ? ((uint8_t)token.doc) : 0;
    }
static bool attr_list_ops__part_4(void * parser,void * list,RustParseInnerPolicy mode){Parser *self=(Parser*)parser;if(self->failed)return false;
        Parser * p=((Parser *)parser);
        AttrVec * attrs=((AttrVec *)list);
        InnerAttrPolicy policy=mode == RUST_ATTR_PERMITTED ? inner_attr_policy_permitted() : inner_attr_policy_forbidden();
        if (mode == RUST_ATTR_AFTER_OUTER_DOC || mode == RUST_ATTR_AFTER_OUTER_ATTRIBUTE) {
            InnerAttrForbiddenReasonKind reason=mode == RUST_ATTR_AFTER_OUTER_DOC ? InnerAttrForbiddenReasonKind_AfterOuterDocComment
                                                           : InnerAttrForbiddenReasonKind_AfterOuterAttribute;
            policy = inner_attr_policy_forbidden_after(reason,attrs->items[attrs->len-1].span);
        }
        Attribute attr=rp_parse_attribute(p,policy);if(self->failed)return false;
        if (mode != RUST_ATTR_PERMITTED && attr.style != AttrStyle_Outer) return false;
        arena_push(self->arena_,attrs,(attr));
        return true;
    }
static void attr_list_ops__part_5(void * parser,void * list,bool inner,const char * diagnostic){Parser *self=(Parser*)parser;if(self->failed)return ;
        Parser * p=((Parser *)parser);
        Token doc=p->st_.token;
        if (diagnostic) rp_emit(p,sv_from_cstr(diagnostic),doc.span);
        rp_bump(p);if(self->failed)return ;
        arena_push(self->arena_,((AttrVec *)list),(rp_mk_doc_comment_attr(p,doc,inner ? AttrStyle_Inner : AttrStyle_Outer)));
    }
static const RustParseAttrListOps attr_list_ops_={
    attr_list_ops__part,
    attr_list_ops__part_2,
    attr_list_ops__part_3,
    attr_list_ops__part_4,
    attr_list_ops__part_5,
};
Attribute rp_mk_doc_comment_attr(Parser *self,Token doc_tok,AttrStyle style){
    Attribute a=(Attribute){0};
    a.style = style;
    a.span = self->st_.prev_token.span;
    a.is_doc_comment = true;
    a.comment_kind = doc_tok.doc_kind;
    a.doc=doc_tok.sym;
    return a;
}
AttrWrapper rp_parse_outer_attributes(Parser *self){
    AttrWrapper w=(AttrWrapper){0};
    w.start_pos = self->st_.cursor.bumps;
    w.has_start_pos = true;
    rust_parse_attribute_list(&attr_list_ops_,self,&w.attrs,false);if(self->failed)return (AttrWrapper){0};
    return w;
}
Attribute rp_parse_attribute(Parser *self,InnerAttrPolicy inner_parse_policy){
    Span lo=self->st_.token.span;
    Attribute attr=(Attribute){0};
    AttrStyle style=rust_parse_attribute(&attr_ops_,self,&attr) ? AttrStyle_Inner : AttrStyle_Outer;if(self->failed)return (Attribute){0};
    Span attr_sp=span_to(lo,self->st_.prev_token.span);
    if (style == AttrStyle_Inner) rp_error_on_forbidden_inner_attr(self,attr_sp,inner_parse_policy,true);
    attr.style = style;
    attr.span = attr_sp;
    return attr;
}
void rp_error_on_forbidden_inner_attr(Parser *self,Span attr_sp,InnerAttrPolicy policy,bool suggest_to_outer){
    (void)suggest_to_outer;  // suggestion only
    if (policy.permitted) return;
    bool after_doc=policy.has_reason && policy.reason == InnerAttrForbiddenReasonKind_AfterOuterDocComment;
    bool after_attribute=policy.has_reason && policy.reason == InnerAttrForbiddenReasonKind_AfterOuterAttribute;
    rp_emit(self,sv_from_cstr(rust_parse_forbidden_inner_attribute(after_doc,after_attribute)),attr_sp);
    // annotate_following_item_if_applicable: notes and suggestions only.
}
void rp_parse_attr_item(Parser *self,Attribute * out){
    RustParseAttrSpan safety_span=(RustParseAttrSpan){0};
    {bool condition_1=(rust_parse_attribute_item(&attr_ops_,self,out,&safety_span));if(self->failed)return ;if (condition_1) {
        out->unsafety.kind = Safety_Unsafe;
        out->unsafety.span = (Span){safety_span.lo,safety_span.hi};
    } else {
        out->unsafety = (Safety){0};
    }}
}
AttrVec rp_parse_inner_attributes(Parser *self){
    AttrVec attrs=(AttrVec){0};
    rust_parse_attribute_list(&attr_list_ops_,self,&attrs,true);if(self->failed)return (AttrVec){0};
    return attrs;
}
