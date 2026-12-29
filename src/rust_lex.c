// Token projection from rustc_parse/rustc_lexer 1.97.1 and
// rustc-literal-escaper 0.0.7 (MIT OR Apache-2.0).
#include "rust_lex.h"
#include "rust_lex_scan.h"

StrView rust_keep(Arena *a, StrView s){
 return s.len?sv_make(arena_strndup(a,s.ptr,s.len),s.len):SV_LIT("");
}
StrView rust_take(Arena *a, Str s){
 StrView out=rust_keep(a,str_view(&s));
 str_free(&s);
 return out;
}
StrView rust_concat(Arena *a,StrView x,StrView y){
 Str s={0};
 str_append(&s,x);str_append(&s,y);
 return rust_take(a,s);
}
StrView rust_token_to_string(Token t,StrView src){
 switch(t.kind){
 case RUST_TOK_Literal: case RUST_TOK_Ident: case RUST_TOK_Lifetime: case RUST_TOK_DocComment:
 if (t.span.hi>src.len || (t.kind==RUST_TOK_Ident && !t.raw))return t.sym;
 return sv_sub(src,t.span.lo,t.span.hi-t.span.lo);
 default:return sv_from_cstr(rust_lex_token_spelling(t.kind));
 }
}
LineIndex rust_line_index(Arena *a, StrView src){
 size_t n=rust_lex_line_starts(src.ptr,src.len,false,NULL);
 uint32_t *starts=arena_calloc(a,n,sizeof(*starts));
 rust_lex_line_starts(src.ptr,src.len,false,starts);
 return (LineIndex){src,{starts,n,n}};
}
LineCol rust_line_at(LineIndex lines,uint32_t offset){
 StrView src=lines.src_;
 if(offset>src.len)offset=(uint32_t)src.len;
 size_t line=rust_lex_line_at(lines.starts_.items,lines.starts_.len,offset);
 uint32_t start=lines.starts_.items[line];
 if(line==0 && offset>=3 && sv_starts_with(src,SV_LIT("\xEF\xBB\xBF")))start=3;
 uint32_t col=1;
 for(size_t i=start;i<offset;){
 size_t len=1;
 rust_lex_decode_utf8(src.ptr,src.len,i,&len);
 if(!(src.ptr[i]=='\r'&&i+1<src.len&&src.ptr[i+1]=='\n'))++col;
 i+=len;
 }
 return (LineCol){(uint32_t)line+1,col};
}


_Static_assert((int)DocStyle_None == (int)RAW_DOC_NONE,"lexer enum mismatch");
_Static_assert((int)DocStyle_Outer == (int)RAW_DOC_OUTER,"lexer enum mismatch");
_Static_assert((int)DocStyle_Inner == (int)RAW_DOC_INNER,"lexer enum mismatch");

static Token project_token(Arena *a,RustLexStreamToken entry,StrView src) {
    const RustLexCookedToken cooked = entry.token;
    Token token={0};
    token.kind = cooked.kind;
    token.span = (Span){cooked.lo,cooked.hi};
    token.kw = cooked.keyword;
    token.lit = cooked.literal;
    token.raw = cooked.raw;
    token.synthetic = entry.synthetic;
    token.spacing = entry.spacing;
    token.n_hashes = cooked.hashes;
    token.doc = cooked.doc;
    token.doc_kind = cooked.block ? CommentKind_Block : CommentKind_Line;
    if (cooked.underscore_symbol) {
        token.sym = SV_LIT("_");
    } else if (token.kind == RUST_TOK_Ident || token.kind == RUST_TOK_Lifetime ||
               token.kind == RUST_TOK_Literal || token.kind == RUST_TOK_DocComment) {
        token.sym = sv_sub(src,cooked.symbol_start, cooked.symbol_end - cooked.symbol_start);
        if (cooked.intern_lifetime) {
            token.sym=rust_concat(a,SV_LIT("'"),token.sym);
        }
    }
    if (cooked.suffix_start < cooked.hi)
        token.suffix = sv_sub(src,cooked.suffix_start, cooked.hi - cooked.suffix_start);
    return token;
}

_Static_assert((int)Spacing_Alone == (int)RUST_LEX_ALONE,"lexer enum mismatch");
_Static_assert((int)Spacing_Joint == (int)RUST_LEX_JOINT,"lexer enum mismatch");
_Static_assert((int)Spacing_JointHidden == (int)RUST_LEX_JOINT_HIDDEN,"lexer enum mismatch");

static LexDiagVec project_diagnostics(Arena *a,const RustLexDiagnostic *src,size_t n){
 LexDiagVec out={arena_calloc(a,n,sizeof(LexDiag)),n,n};
 for(size_t i=0;i<n;i++)out.items[i]=(LexDiag){rust_keep(a,sv_make(src[i].message,src[i].message_size)),{src[i].span.lo,src[i].span.hi}};
 return out;
}
LexResult rust_lex(Arena *a,StrView src,LexOptions opts){
 RustLexStream s={0};
 LexResult out=INIT_LexResult;
 if(!rust_lex_stream(src.ptr,src.len,opts.edition,opts.strip_shebang_frontmatter,&s))abort();
 out.shebang=(Span){s.shebang.lo,s.shebang.hi};
 out.frontmatter=(Span){s.frontmatter.lo,s.frontmatter.hi};
 out.fatal=s.fatal_index!=SIZE_MAX;
 if(out.fatal)out.fatal_index=(int)s.fatal_index;
 out.errors=project_diagnostics(a,s.errors,s.error_count);
 out.late_errors=project_diagnostics(a,s.late_errors,s.late_error_count);
 out.comments=(CommentVec){arena_calloc(a,s.comment_count,sizeof(Comment)),s.comment_count,s.comment_count};
 for(size_t i=0;i<s.comment_count;i++){
 RustLexComment c=s.comments[i];
 out.comments.items[i]=(Comment){c.block?CommentKind_Block:CommentKind_Line,c.doc,{c.span.lo,c.span.hi}};
 }
 out.tokens=(TokenVec){arena_calloc(a,s.token_count,sizeof(Token)),s.token_count,s.token_count};
 out.partner=(uint32tVec){arena_calloc(a,s.token_count,sizeof(uint32_t)),s.token_count,s.token_count};
 for(size_t i=0;i<s.token_count;i++){
 out.tokens.items[i]=project_token(a,s.tokens[i],src);
 out.partner.items[i]=s.tokens[i].partner;
 }
 rust_lex_stream_free(&s);
 return out;
}
