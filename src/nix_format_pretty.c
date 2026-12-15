// Builds a layout document from the syntax tree using nixfmt's Pretty rules.
#include "nix_format_pretty.h"

typedef NixLayoutDoc Doc;
typedef NixFmtExpr Expr;
typedef NixFmtTerm Term;
typedef NixFmtParam Param;
typedef const Expr *ExprP;
typedef const Term *TermP;
typedef NixFmtLeaf Leaf;
typedef NixFmtWhole Whole;
typedef NixFmtAnnHdr AnnHdr;
typedef NixFmtSyntaxStringPart StringPart;
typedef NixFmtStrLine StrLine;
typedef NixFmtSimpleSel SimpleSel;
typedef NixFmtSelector Selector;
typedef NixFmtBinder Binder;
typedef NixFmtParamAttr ParamAttr;
typedef NixFmtTokenKind Tok;

static Doc Element(Arena *arena, NixLayoutElem elem) {
    NixLayoutElem *item = arena_alloc(arena, sizeof(*item));
    *item = elem;
    return (Doc){item, 1};
}

static Doc Join(Arena *arena, const Doc *docs, size_t count) {
    NixLayoutBuilder result = {.arena = arena};
    for (size_t i = 0; i < count; ++i) {
        if (!result.doc.len)
            result.doc = docs[i];
        else
            nix_layout_append(&result, docs[i]);
    }
    return result.doc;
}

#define JOIN(...) Join(arena, (const Doc[]){__VA_ARGS__}, sizeof((const Doc[]){__VA_ARGS__}) / sizeof(Doc))

static Doc TextA(Arena *arena, NixLayoutText annotation, StrView text) {
    if (!text.len) return (Doc){0};
    return Element(arena, (NixLayoutElem){.kind = NIX_LAYOUT_TEXT, .tann = annotation, .text = text});
}

static Doc Text(Arena *arena, StrView text) { return TextA(arena, NIX_TEXT_REGULAR, text); }
static Doc CommentD(Arena *arena, StrView text) { return TextA(arena, NIX_TEXT_COMMENT, text); }

static Doc Spc(Arena *arena, NixLayoutSpacing spacing, int count) {
    return Element(arena, (NixLayoutElem){.kind = NIX_LAYOUT_SPACING, .sp = spacing, .n = count});
}

static Doc Softbreak(Arena *arena) { return Spc(arena, NIX_SOFTBREAK, 0); }
static Doc Break(Arena *arena) { return Spc(arena, NIX_BREAK, 0); }
static Doc Softspace(Arena *arena) { return Spc(arena, NIX_SOFTSPACE, 0); }
static Doc Line(Arena *arena) { return Spc(arena, NIX_SPACE, 0); }
static Doc Hardspace(Arena *arena) { return Spc(arena, NIX_HARDSPACE, 0); }
static Doc Hardline(Arena *arena) { return Spc(arena, NIX_HARDLINE, 0); }
static Doc Emptyline(Arena *arena) { return Spc(arena, NIX_EMPTYLINE, 0); }
static Doc Newline(Arena *arena) { return Spc(arena, NIX_NEWLINES, 1); }

static Doc GroupA(Arena *arena, NixLayoutGroup annotation, Doc doc) {
    return Element(arena, (NixLayoutElem){.kind = NIX_LAYOUT_GROUP, .group = annotation, .kids = doc});
}
static Doc Group(Arena *arena, Doc doc) { return GroupA(arena, NIX_GROUP_REGULAR, doc); }
static Doc Nest(Arena *arena, Doc doc) { return nix_layout_nest(arena, doc, 1, 0); }
static Doc Offset(Arena *arena, int columns, Doc doc) { return nix_layout_nest(arena, doc, 0, columns); }
static int TextWidth(StrView text) { return nix_layout_text_width(text); }

static bool AllSpaces(StrView text) {
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] != ' ') return false;
    return true;
}

static bool HasTrivia(AnnHdr ann) { return ann.pre.count != 0 || ann.trail.len != 0; }

static void MoveAnnTrailUp(Arena *arena, AnnHdr *ann) {
    ann->pre = nixfmt_trivia_append_trail(arena, ann->pre, ann->trail);
    ann->trail = (StrView){0};
}

static Leaf MoveTrailUp(Arena *arena, Leaf leaf) {
    MoveAnnTrailUp(arena, &leaf.ann);
    return leaf;
}

static Leaf NoTrail(Leaf leaf) {
    leaf.ann.trail = (StrView){0};
    return leaf;
}

static Leaf NoPre(Leaf leaf) {
    leaf.ann.pre = (NixFmtTriviaSpan){0};
    return leaf;
}

static ExprP Prepend(Arena *arena, ExprP e, NixFmtTriviaSpan extra) {
    if (!extra.count) return e;
    AnnHdr first = *nixfmt_first_expr_token(e);
    first.pre = nixfmt_trivia_concat(arena, extra, first.pre);
    return nixfmt_replace_first_token(arena, e, first);
}

static StrView DecoratedText(Arena *arena, const char *before, StrView text, const char *after) {
    const size_t pre = strlen(before), post = strlen(after);
    char *buffer = arena_alloc(arena, pre + text.len + post);
    memcpy(buffer, before, pre);
    if (text.len) memcpy(buffer + pre, text.ptr, text.len);
    memcpy(buffer + pre + text.len, after, post);
    return sv_make(buffer, pre + text.len + post);
}

static StrView TokenText(Arena *arena, Leaf leaf) {
    switch (leaf.tok) {
    case NIX_FMT_TOK_INTEGER:
    case NIX_FMT_TOK_FLOAT:
    case NIX_FMT_TOK_IDENTIFIER:
        return leaf.text;
    case NIX_FMT_TOK_ENV_PATH:
        return DecoratedText(arena, "<", leaf.text, ">");
    default:
        return sv_from_cstr(nixfmt_token_spelling(leaf.tok));
    }
}

static Doc PTrivium(Arena *arena, NixFmtTriviaView t) {
    switch (t.kind) {
    case NIX_FMT_EMPTY_LINE:
        return Emptyline(arena);
    case NIX_FMT_LINE_COMMENT:
        return JOIN(CommentD(arena, DecoratedText(arena, "#", t.text, "")), Hardline(arena));
    case NIX_FMT_LANG_ANNOTATION:
        return JOIN(CommentD(arena, DecoratedText(arena, "/* ", t.text, " */")), Hardspace(arena));
    case NIX_FMT_BLOCK_COMMENT: {
        NixLayoutBuilder body = {.arena = arena};
        for (size_t i = 0; i < t.line_count; ++i) {
            const StrView line = t.lines[i];
            if (!line.len)
                nix_layout_append(&body, Emptyline(arena));
            else {
                nix_layout_append(&body, CommentD(arena, line));
                nix_layout_append(&body, Hardline(arena));
            }
        }
        return JOIN(CommentD(arena, t.doc ? SV_LIT("/**") : SV_LIT("/*")), Hardline(arena), Offset(arena, 2, body.doc),
                    CommentD(arena, SV_LIT("*/")), Hardline(arena));
    }
    }
    return (Doc){0};
}

static Doc PTrivia(Arena *arena, NixFmtTriviaSpan trivia) {
    if (!trivia.count) return (Doc){0};
    if (trivia.count == 1 && trivia.items[0].kind == NIX_FMT_LANG_ANNOTATION) return PTrivium(arena, trivia.items[0]);
    NixLayoutBuilder out = {.arena = arena};
    nix_layout_append(&out, Hardline(arena));
    for (size_t i = 0; i < trivia.count; ++i) nix_layout_append(&out, PTrivium(arena, trivia.items[i]));
    return out.doc;
}

static Doc PTrail(Arena *arena, StrView c) {
    if (!c.len) return (Doc){0};
    return JOIN(Hardspace(arena), TextA(arena, NIX_TEXT_TRAILING_COMMENT, DecoratedText(arena, "# ", c, "")),
                Hardline(arena));
}
static Doc PHdr(Arena *arena, AnnHdr h, Doc value) {
    return JOIN(PTrivia(arena, h.pre), value, PTrail(arena, h.trail));
}
static Doc PLeaf(Arena *arena, Leaf l) { return PHdr(arena, l.ann, Text(arena, TokenText(arena, l))); }
static Doc POptionalLeaf(Arena *arena, NixFmtOptionalLeaf l) { return l.present ? PLeaf(arena, l.value) : (Doc){0}; }

// ---- predicates ----

static Doc PExpr(Arena *arena, ExprP e);
static Doc PTerm(Arena *arena, TermP t);
static Doc PrettyTerm(Arena *arena, const Term *t);
static bool IsAbsorbable(const Term *t);
static bool IsSimpleT(const Term *t);
static bool IsSimple(const Expr *e);

static bool HasOnlyTermComments(NixFmtTermItems items) {
    if (!items.count) return false;
    for (size_t i = 0; i < items.count; ++i)
        if (!items.items[i].comments) return false;
    return true;
}
static bool IsSimpleT(const Term *t) {
    switch (t->kind) {
    case NIX_FMT_TERM_SIMPLE_STRING:
    case NIX_FMT_TERM_INDENTED_STRING:
        return !HasTrivia(t->str.ann);
    case NIX_FMT_TERM_PATH:
        return !HasTrivia(t->path.ann);
    case NIX_FMT_TERM_TOKEN:
        return !HasTrivia(t->leaf.ann) &&
               (t->leaf.tok == NIX_FMT_TOK_IDENTIFIER || t->leaf.tok == NIX_FMT_TOK_INTEGER ||
                t->leaf.tok == NIX_FMT_TOK_FLOAT || t->leaf.tok == NIX_FMT_TOK_ENV_PATH);
    case NIX_FMT_TERM_SELECTION:
        if (!IsSimpleT(t->sel_term) || t->or_kw.present) return false;
        for (size_t i = 0; i < t->sels.count; ++i)
            if (t->sels.items[i].sel.kind != NIX_FMT_SIMPLE_SEL_ID) return false;
        return true;
    case NIX_FMT_TERM_PARENTHESIZED:
        if (HasTrivia(t->open.ann) || HasTrivia(t->close.ann)) return false;
        return IsSimple(t->paren);
    default:
        return false;
    }
}
static bool IsSimple(const Expr *e) {
    if (e->kind == NIX_FMT_EXPR_TERM) return IsSimpleT(e->term);
    if (e->kind == NIX_FMT_EXPR_APPLICATION) {
        if (e->a->kind == NIX_FMT_EXPR_APPLICATION && e->a->a->kind == NIX_FMT_EXPR_APPLICATION) return false;
        return IsSimple(e->a) && IsSimple(e->b);
    }
    return false;
}

static bool IsAbsorbable(const Term *t) {
    switch (t->kind) {
    case NIX_FMT_TERM_INDENTED_STRING:
        if (t->str.lines.count >= 2) return true;
        break;
    case NIX_FMT_TERM_PATH:
        return false;
    case NIX_FMT_TERM_SET:
        if (t->set_items.count != 0) return true;
        if (t->open.ann.line != t->close.ann.line) return true;
        if (HasTrivia(t->open.ann)) return true;
        break;
    case NIX_FMT_TERM_LIST:
        if (t->list_items.count != 0) return true;
        if (t->open.ann.line != t->close.ann.line) return true;
        if (HasTrivia(t->open.ann)) return true;
        break;
    case NIX_FMT_TERM_PARENTHESIZED:
        if (!HasTrivia(t->open.ann) && t->paren->kind == NIX_FMT_EXPR_TERM) {
            const Term *inner = t->paren->term;
            const NixFmtTriviaSpan pre = nixfmt_first_term_token(inner)->pre;
            for (size_t i = 0; i < pre.count; ++i)
                if (pre.items[i].kind != NIX_FMT_LANG_ANNOTATION) return false;
            return IsAbsorbable(inner);
        }
        break;
    default:
        break;
    }
    return false;
}

static bool ParamHasTrivia(ParamAttr a) {
    if (a.ellipsis) return HasTrivia(a.name.ann);
    return HasTrivia(a.name.ann) || (a.comma.present && HasTrivia(a.comma.value.ann));
}

static bool PlainParam(ParamAttr a) { return !a.ellipsis && !a.qmark.present; }

static bool CanFlattenAttrs(Leaf open, NixFmtParamAttrs attrs, Leaf close) {
    if (open.ann.line != close.ann.line) return false;
    if (HasTrivia(close.ann)) return false;
    for (size_t i = 0; i < attrs.count; ++i)
        if (ParamHasTrivia(attrs.items[i])) return false;
    switch (attrs.count) {
    case 0:
        return true;
    case 1:
        return attrs.items[0].ellipsis || PlainParam(attrs.items[0]);
    case 2:
        return PlainParam(attrs.items[0]) && (attrs.items[1].ellipsis || PlainParam(attrs.items[1]));
    case 3:
        return PlainParam(attrs.items[0]) && PlainParam(attrs.items[1]) && attrs.items[2].ellipsis;
    default:
        return false;
    }
}

static bool IsAbsorbableExpr(const Expr *e) {
    switch (e->kind) {
    case NIX_FMT_EXPR_TERM:
        return IsAbsorbable(e->term);
    case NIX_FMT_EXPR_WITH:
        return e->b->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->b->term);
    case NIX_FMT_EXPR_ABSTRACTION: {
        const Param *p = e->param;
        if (p->kind == NIX_FMT_PARAM_ID) {
            if (e->a->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->a->term)) return true;
            if (e->a->kind == NIX_FMT_EXPR_ABSTRACTION) return IsAbsorbableExpr(e->a);
            return false;
        }
        if (p->kind == NIX_FMT_PARAM_SET && CanFlattenAttrs(p->open, p->attrs, p->close) &&
            p->open.ann.pre.count == 0 && !p->open.ann.trail.len &&
            e->k1.ann.line == nixfmt_first_expr_token(e->a)->line)
            return IsAbsorbableExpr(e->a);
        return false;
    }
    default:
        return false;
    }
}

static bool IsUpdateConcatPlus(Tok t) {
    return t == NIX_FMT_TOK_UPDATE || t == NIX_FMT_TOK_CONCAT || t == NIX_FMT_TOK_PLUS;
}

// ---- strings ----

static Doc PWhole(Arena *arena, const Whole *w) {
    return Group(arena, JOIN(PExpr(arena, w->e), PTrivia(arena, w->trivia)));
}
static Doc AbsorbExpr(Arena *arena, bool wide, ExprP e);
static Doc PrettyApp(Arena *arena, bool indent_function, Doc pre, bool has_post, ExprP f, ExprP a);

// What goes inside `( )` or a `${ }` alone on its string line.
static Doc ParenInner(Arena *arena, ExprP e) {
    if (IsAbsorbableExpr(e)) return Group(arena, AbsorbExpr(arena, false, e));
    if (e->kind == NIX_FMT_EXPR_APPLICATION) return PrettyApp(arena, true, (Doc){0}, true, e->a, e->b);
    if (e->kind == NIX_FMT_EXPR_TERM && e->term->kind == NIX_FMT_TERM_SELECTION) {
        if (IsAbsorbable(e->term->sel_term)) return JOIN(Break(arena), Group(arena, PExpr(arena, e)), Break(arena));
        return JOIN(Group(arena, PExpr(arena, e)), Break(arena));
    }
    return JOIN(Break(arena), Group(arena, PExpr(arena, e)), Break(arena));
}

static Doc PStringPart(Arena *arena, StringPart p) {
    if (!p.interp) return Text(arena, p.text);
    const Whole *w = p.whole;
    if (w->trivia.count == 0 && w->e->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(w->e->term)) {
        return Group(arena, JOIN(Text(arena, SV_LIT("${")), PrettyTerm(arena, w->e->term), Text(arena, SV_LIT("}"))));
    }
    if (w->trivia.count == 0 && IsSimple(w->e)) {
        Doc d = PExpr(arena, w->e);
        Doc flat;
        const bool compact = nix_layout_compact(arena, d, NULL, &flat);
        return JOIN(Text(arena, SV_LIT("${")), (compact ? flat : d), Text(arena, SV_LIT("}")));
    }
    Doc whole = PWhole(arena, w);
    Doc flat;
    const int width = 30;
    const bool compact = nix_layout_compact(arena, whole, &width, &flat);
    Doc inner = compact ? flat : JOIN(Break(arena), Nest(arena, whole), Break(arena));
    return Group(arena, JOIN(Text(arena, SV_LIT("${")), inner, Text(arena, SV_LIT("}"))));
}

static Doc PStrLine(Arena *arena, StrLine parts) {
    // An interpolation alone on its line (after nothing but spaces).
    const StringPart *lead = NULL;
    const StringPart *interp = NULL;
    if (parts.count == 1 && parts.items[0].interp) interp = &parts.items[0];
    if (parts.count == 2 && !parts.items[0].interp && parts.items[1].interp && AllSpaces(parts.items[0].text)) {
        lead = &parts.items[0];
        interp = &parts.items[1];
    }
    if (interp && interp->whole->trivia.count == 0) {
        const StrView pre = lead ? lead->text : (StrView){0};
        return JOIN(Text(arena, pre), Offset(arena, TextWidth(pre),
                                             Group(arena, JOIN(Text(arena, SV_LIT("${")),
                                                               Nest(arena, ParenInner(arena, interp->whole->e)),
                                                               Text(arena, SV_LIT("}"))))));
    }
    if (parts.count == 1 && parts.items[0].interp) {
        return Group(arena,
                     JOIN(Text(arena, SV_LIT("${")), Break(arena), Nest(arena, PWhole(arena, parts.items[0].whole)),
                          Break(arena), Text(arena, SV_LIT("}"))));
    }
    if (parts.count != 0 && !parts.items[0].interp) {
        const StrView t = parts.items[0].text;
        size_t k = 0;
        size_t width;
        while ((width = nixfmt_space_at(t, k))) k += width;
        NixLayoutBuilder rest = {.arena = arena};
        for (size_t i = 1; i < parts.count; ++i) nix_layout_append(&rest, PStringPart(arena, parts.items[i]));
        return JOIN(Text(arena, t), Offset(arena, TextWidth(sv_sub(t, 0, k)), rest.doc));
    }
    NixLayoutBuilder out = {.arena = arena};
    for (size_t i = 0; i < parts.count; ++i) nix_layout_append(&out, PStringPart(arena, parts.items[i]));
    return out.doc;
}

static Doc RenderStringLines(Arena *arena, NixFmtStrLines lines, Doc sep) {
    NixLayoutBuilder out = {.arena = arena};
    for (size_t i = 0; i < lines.count; ++i) {
        if (i) nix_layout_append(&out, sep);
        nix_layout_append(&out, PStrLine(arena, lines.items[i]));
    }
    return out.doc;
}

static Doc PrettySimpleString(Arena *arena, NixFmtStrLines lines) {
    return Group(arena, JOIN(Text(arena, SV_LIT("\"")), RenderStringLines(arena, lines, Text(arena, SV_LIT("\n"))),
                             Text(arena, SV_LIT("\""))));
}

static Doc PrettyIndentedString(Arena *arena, NixFmtStrLines lines) {
    return Group(arena, JOIN(Text(arena, SV_LIT("''")), (lines.count >= 2 ? Break(arena) : (Doc){0}),
                             Nest(arena, RenderStringLines(arena, lines, Newline(arena))), Text(arena, SV_LIT("''"))));
}

// ---- selectors, items, binders ----

static Doc PSimpleSel(Arena *arena, SimpleSel s) {
    switch (s.kind) {
    case NIX_FMT_SIMPLE_SEL_ID:
        return PLeaf(arena, s.id);
    case NIX_FMT_SIMPLE_SEL_INTERP:
        return PHdr(arena, s.interp.ann, PStringPart(arena, s.interp.part));
    case NIX_FMT_SIMPLE_SEL_STR:
        return PHdr(arena, s.str.ann, PrettySimpleString(arena, s.str.lines));
    }
    return (Doc){0};
}
static Doc PSelector(Arena *arena, Selector s) { return JOIN(POptionalLeaf(arena, s.dot), PSimpleSel(arena, s.sel)); }
static Doc HcatSels(Arena *arena, NixFmtSelectors sels) {
    NixLayoutBuilder out = {.arena = arena};
    for (size_t i = 0; i < sels.count; ++i) nix_layout_append(&out, PSelector(arena, sels.items[i]));
    return out.doc;
}

static Doc PBinder(Arena *arena, const Binder *binder);

typedef struct ItemDoc {
    NixFmtTriviaSpan trivia;
    Doc value;
    bool comments;
} ItemDoc;

typedef ItemDoc (*ItemPrinter)(Arena *arena, const void *items, size_t index);

static ItemDoc BinderItemDoc(Arena *arena, const void *items, size_t index) {
    const NixFmtBinderItem *item = &((const NixFmtBinderItem *)items)[index];
    return (ItemDoc){item->trivia, item->comments ? (Doc){0} : PBinder(arena, &item->value), item->comments};
}

static ItemDoc TermItemDoc(Arena *arena, const void *items, size_t index) {
    const NixFmtTermItem *item = &((const NixFmtTermItem *)items)[index];
    return (ItemDoc){item->trivia, item->comments ? (Doc){0} : PTerm(arena, item->value), item->comments};
}

static Doc RenderItems(Arena *arena, Doc sep, const void *items, size_t count, ItemPrinter print) {
    NixLayoutBuilder out = {.arena = arena};
    size_t i = 0;
    if (!count) return out.doc;
    ItemDoc item = print(arena, items, i);
    while (i < count) {
        if (item.comments && i + 1 < count && item.trivia.count &&
            item.trivia.items[item.trivia.count - 1].kind == NIX_FMT_LANG_ANNOTATION) {
            const ItemDoc next = print(arena, items, i + 1);
            if (!next.comments) {
                --item.trivia.count;
                nix_layout_append(&out, PTrivia(arena, item.trivia));
                nix_layout_append(&out, PTrivium(arena, item.trivia.items[item.trivia.count]));
                nix_layout_append(&out, Hardspace(arena));
                nix_layout_append(&out, Group(arena, next.value));
                i += 2;
            } else {
                nix_layout_append(&out, PTrivia(arena, item.trivia));
                nix_layout_append(&out, sep);
                item = next;
                ++i;
                continue;
            }
        } else {
            nix_layout_append(&out, item.comments ? PTrivia(arena, item.trivia) : Group(arena, item.value));
            ++i;
        }
        if (i < count) {
            nix_layout_append(&out, sep);
            item = print(arena, items, i);
        }
    }
    return out.doc;
}

static Doc AbsorbRHS(Arena *arena, ExprP e);

static Doc PBinder(Arena *arena, const Binder *b) {
    if (b->kind == NIX_FMT_BINDER_INHERIT) {
        const bool compact = b->kw.ann.line == b->semi.ann.line && b->ids.count < 4;
        const Doc sep = compact ? Line(arena) : Hardline(arena);
        const Doc nosep = compact ? Break(arena) : Hardline(arena);
        NixLayoutBuilder ids = {.arena = arena};
        for (size_t i = 0; i < b->ids.count; ++i) {
            if (i) nix_layout_append(&ids, sep);
            nix_layout_append(&ids, PSimpleSel(arena, b->ids.items[i]));
        }
        if (!b->from)
            return Group(arena,
                         JOIN(PLeaf(arena, b->kw), sep, Nest(arena, JOIN(ids.doc, nosep, PLeaf(arena, b->semi)))));
        return Group(arena,
                     JOIN(PLeaf(arena, b->kw),
                          Nest(arena, JOIN(GroupA(arena, NIX_GROUP_REGULAR, JOIN(Line(arena), PTerm(arena, b->from))),
                                           sep, ids.doc, nosep, PLeaf(arena, b->semi)))));
    }
    bool simple = b->sels.count <= 4;
    for (size_t i = 0; simple && i < b->sels.count; ++i) simple = b->sels.items[i].sel.kind == NIX_FMT_SIMPLE_SEL_ID;
    Doc rhs = simple ? AbsorbRHS(arena, b->rhs)
                     : JOIN(Break(arena), GroupA(arena, NIX_GROUP_PRIORITY, AbsorbRHS(arena, b->rhs)));
    return Group(arena, JOIN(HcatSels(arena, b->sels), Nest(arena, JOIN(Hardspace(arena), PLeaf(arena, b->eq), rhs)),
                             PLeaf(arena, b->semi)));
}

static Doc PrettySet(Arena *arena, bool wide, NixFmtOptionalLeaf rec, Leaf open, NixFmtBinderItems items, Leaf close) {
    Doc krec = rec.present ? JOIN(PLeaf(arena, rec.value), Hardspace(arena)) : (Doc){0};
    if (!HasTrivia(open.ann) && (items.count == 0) && close.ann.pre.count == 0) {
        return JOIN(krec, PLeaf(arena, open), (open.ann.line != close.ann.line ? Hardline(arena) : Hardspace(arena)),
                    PLeaf(arena, close));
    }
    const Doc sep = ((wide && items.count != 0) || open.ann.line != close.ann.line) ? Hardline(arena) : Line(arena);
    Doc body = Nest(arena, JOIN(PTrail(arena, open.ann.trail),
                                RenderItems(arena, Hardline(arena), items.items, items.count, BinderItemDoc)));
    return JOIN(krec, PLeaf(arena, NoTrail(open)), sep, body, sep, PLeaf(arena, close));
}

static Doc PrettyTermWide(Arena *arena, const Term *t) {
    if (t->kind == NIX_FMT_TERM_SET) return PrettySet(arena, true, t->rec, t->open, t->set_items, t->close);
    return PrettyTerm(arena, t);
}

static Doc RenderList(Arena *arena, Doc item_sep, Leaf open, NixFmtTermItems items, Leaf close) {
    Doc sur;
    if (open.ann.line != close.ann.line || HasOnlyTermComments(items) || (HasTrivia(open.ann) && (items.count == 0)))
        sur = Hardline(arena);
    else if (items.count == 0)
        sur = Hardspace(arena);
    else
        sur = Line(arena);
    Doc body = Nest(arena, JOIN(PTrail(arena, open.ann.trail),
                                RenderItems(arena, item_sep, items.items, items.count, TermItemDoc)));
    return JOIN(PLeaf(arena, NoTrail(open)), sur, body, sur, PLeaf(arena, close));
}

static Doc PrettyTerm(Arena *arena, const Term *t) {
    switch (t->kind) {
    case NIX_FMT_TERM_TOKEN:
        return PLeaf(arena, t->leaf);
    case NIX_FMT_TERM_SIMPLE_STRING:
        return PHdr(arena, t->str.ann, PrettySimpleString(arena, t->str.lines));
    case NIX_FMT_TERM_INDENTED_STRING:
        return PHdr(arena, t->str.ann, PrettyIndentedString(arena, t->str.lines));
    case NIX_FMT_TERM_PATH:
        return PHdr(arena, t->path.ann, PStrLine(arena, t->path.parts));
    case NIX_FMT_TERM_SELECTION: {
        const Term *inner = t->sel_term;
        Doc sep = {0};
        if (inner->kind == NIX_FMT_TERM_TOKEN) {
            if (inner->leaf.tok == NIX_FMT_TOK_INTEGER || inner->leaf.tok == NIX_FMT_TOK_FLOAT) sep = Hardspace(arena);
        } else if (inner->kind == NIX_FMT_TERM_PARENTHESIZED) {
            sep = Softbreak(arena);
        } else {
            sep = Break(arena);
        }
        Doc out = JOIN(PTerm(arena, t->sel_term), sep, HcatSels(arena, t->sels));
        if (t->or_kw.present)
            out = JOIN(out, JOIN(Softspace(arena), Nest(arena, JOIN(PLeaf(arena, t->or_kw.value), Hardspace(arena),
                                                                    PTerm(arena, t->or_def)))));
        return out;
    }
    case NIX_FMT_TERM_LIST:
        if (!t->open.ann.trail.len && (t->list_items.count == 0) && t->close.ann.pre.count == 0) {
            return JOIN(PLeaf(arena, t->open),
                        (t->open.ann.line != t->close.ann.line ? Hardline(arena) : Hardspace(arena)),
                        PLeaf(arena, t->close));
        }
        return RenderList(arena, Hardline(arena), t->open, t->list_items, t->close);
    case NIX_FMT_TERM_SET:
        return PrettySet(arena, false, t->rec, t->open, t->set_items, t->close);
    case NIX_FMT_TERM_PARENTHESIZED:
        return Group(arena, JOIN(PLeaf(arena, MoveTrailUp(arena, t->open)),
                                 Nest(arena, JOIN(ParenInner(arena, t->paren), PTrivia(arena, t->close.ann.pre))),
                                 PLeaf(arena, NoPre(t->close))));
    }
    return (Doc){0};
}

static Doc PTerm(Arena *arena, TermP t) {
    if (t->kind == NIX_FMT_TERM_LIST) return Group(arena, PrettyTerm(arena, t));
    return PrettyTerm(arena, t);
}

// ---- parameters ----

static Doc PParamAttr(Arena *arena, ParamAttr a) {
    if (a.ellipsis) return PLeaf(arena, a.name);
    if (!a.qmark.present) return JOIN(PLeaf(arena, a.name), POptionalLeaf(arena, a.comma));
    return Group(arena, JOIN(PLeaf(arena, a.name), Hardspace(arena),
                             Nest(arena, JOIN(PLeaf(arena, a.qmark.value), AbsorbRHS(arena, a.def))),
                             POptionalLeaf(arena, a.comma)));
}

static bool LoneLeaf(Leaf l) { return !HasTrivia(l.ann); }

// `, name # foo` -> `name, # foo`
static ParamAttr MoveParamAttrComment(Arena *arena, ParamAttr a) {
    if (a.ellipsis || !a.comma.present || !LoneLeaf(a.comma.value)) return a;
    if (!a.qmark.present) {
        if (a.name.ann.trail.len) {
            a.comma.value.ann.trail = a.name.ann.trail;
            a.name.ann.trail = (StrView){0};
        }
        return a;
    }
    AnnHdr last = *nixfmt_last_expr_token(a.def);
    a.comma.value.ann.trail = last.trail;
    if (last.trail.len) {
        last.trail = (StrView){0};
        a.def = nixfmt_replace_last_token(arena, a.def, last);
    }
    return a;
}

// Comments before a `, name` belong to that name, not to the comma before
// it; and the last attribute gets a comma.
static void MoveParamsComments(Arena *arena, ParamAttr *v, size_t n) {
    for (size_t i = 0; i < n; i++) {
        ParamAttr *x = &v[i];
        if (x->ellipsis) continue;
        if (x->comma.present && !x->comma.value.ann.trail.len && i + 1 < n && !v[i + 1].ellipsis) {
            NixFmtTriviaSpan *dst = &v[i + 1].name.ann.pre;
            *dst = nixfmt_trivia_concat(arena, x->comma.value.ann.pre, *dst);
            x->comma.value.ann.pre = (NixFmtTriviaSpan){0};
            continue;
        }
        if (x->comma.present && !x->comma.value.ann.trail.len && i + 2 == n && v[i + 1].ellipsis) {
            NixFmtTriviaSpan *dst = &v[i + 1].name.ann.pre;
            *dst = nixfmt_trivia_concat(arena, x->comma.value.ann.pre, *dst);
            x->comma.value.ann.pre = (NixFmtTriviaSpan){0};
            break;
        }
        if (!x->comma.present && i + 1 == n) {
            Leaf comma = {0};
            comma.tok = NIX_FMT_TOK_COMMA;
            comma.ann.line = x->name.ann.line;
            x->comma = (NixFmtOptionalLeaf){comma, true};
        }
    }
}

static Doc PParam(Arena *arena, const Param *p) {
    switch (p->kind) {
    case NIX_FMT_PARAM_ID:
        return PLeaf(arena, p->name);
    case NIX_FMT_PARAM_CONTEXT:
        return JOIN(PParam(arena, p->first), PLeaf(arena, p->at), PParam(arena, p->second));
    case NIX_FMT_PARAM_SET: {
        if ((p->attrs.count == 0)) {
            return Group(arena, JOIN(PLeaf(arena, MoveTrailUp(arena, p->open)),
                                     (p->open.ann.line != p->close.ann.line ? Hardline(arena) : Hardspace(arena)),
                                     PLeaf(arena, p->close)));
        }
        const size_t count = p->attrs.count;
        ParamAttr *attrs = arena_alloc(arena, xmul(count, sizeof(*attrs)));
        memcpy(attrs, p->attrs.items, count * sizeof(*attrs));
        MoveParamsComments(arena, attrs, count);
        const Doc sep = CanFlattenAttrs(p->open, p->attrs, p->close) ? Line(arena) : Hardline(arena);
        NixLayoutBuilder docs = {.arena = arena};
        for (size_t i = 0; i < count; i++) {
            if (i) nix_layout_append(&docs, sep);
            ParamAttr a = MoveParamAttrComment(arena, attrs[i]);
            if (i + 1 == count && !a.ellipsis && a.comma.present && LoneLeaf(a.comma.value) &&
                a.comma.value.tok == NIX_FMT_TOK_COMMA) {
                a.comma = (NixFmtOptionalLeaf){0};
                nix_layout_append(&docs, JOIN(PParamAttr(arena, a), TextA(arena, NIX_TEXT_TRAILING, SV_LIT(","))));
            } else {
                nix_layout_append(&docs, PParamAttr(arena, a));
            }
        }
        return Group(arena, JOIN(PLeaf(arena, MoveTrailUp(arena, p->open)), sep, Nest(arena, docs.doc), sep,
                                 Nest(arena, PTrivia(arena, p->close.ann.pre)), PLeaf(arena, NoPre(p->close))));
    }
    }
    return (Doc){0};
}

// ---- applications ----

static Doc AbsorbParen(Arena *arena, Leaf open, ExprP expr, Leaf close) {
    const NixFmtTriviaSpan moved = nixfmt_trivia_append_trail(arena, (NixFmtTriviaSpan){0}, open.ann.trail);
    Doc inner = GroupA(arena, NIX_GROUP_REGULAR,
                       Nest(arena, JOIN(PExpr(arena, Prepend(arena, expr, moved)), PTrivia(arena, close.ann.pre))));
    return GroupA(
        arena, NIX_GROUP_PRIORITY,
        Nest(arena, JOIN(PLeaf(arena, NoTrail(open)), Break(arena), inner, Break(arena), PLeaf(arena, NoPre(close)))));
}

typedef struct AppCtx {
    Arena *arena;
    bool indent_function;
    bool comment_empty;
} AppCtx;

static Doc AbsorbInner(Arena *arena, ExprP e) {
    if (e->kind == NIX_FMT_EXPR_TERM && e->term->kind == NIX_FMT_TERM_LIST) {
        const Term *t = e->term;
        bool simple = t->list_items.count <= 6;
        for (size_t i = 0; simple && i < t->list_items.count; ++i) {
            const NixFmtTermItem item = t->list_items.items[i];
            simple = item.comments || IsSimpleT(item.value);
        }
        if (simple) return RenderList(arena, Line(arena), t->open, t->list_items, t->close);
    }
    return PExpr(arena, e);
}
static bool IsTermKind(ExprP e, NixFmtTermKind k) { return e->kind == NIX_FMT_EXPR_TERM && e->term->kind == k; }

static Doc AbsorbApp(const AppCtx *ctx, ExprP e) {
    Arena *arena = ctx->arena;
    if (e->kind == NIX_FMT_EXPR_APPLICATION) {
        ExprP f2 = e->a;
        ExprP a2 = e->b;
        if (IsTermKind(a2, NIX_FMT_TERM_SELECTION)) {
            return JOIN(GroupA(arena, NIX_GROUP_TRANSPARENT, AbsorbApp(ctx, f2)), Line(arena),
                        Nest(arena, GroupA(arena, NIX_GROUP_REGULAR, AbsorbInner(arena, a2))));
        }
        if (f2->kind == NIX_FMT_EXPR_APPLICATION && IsTermKind(f2->b, NIX_FMT_TERM_LIST) &&
            IsTermKind(a2, NIX_FMT_TERM_LIST)) {
            return GroupA(arena, NIX_GROUP_TRANSPARENT,
                          JOIN(GroupA(arena, NIX_GROUP_TRANSPARENT, AbsorbApp(ctx, f2->a)),
                               Nest(arena, GroupA(arena, NIX_GROUP_REGULAR,
                                                  JOIN(Line(arena), Group(arena, AbsorbInner(arena, f2->b)),
                                                       Line(arena), Group(arena, AbsorbInner(arena, a2)))))));
        }
        return JOIN(GroupA(arena, NIX_GROUP_TRANSPARENT, AbsorbApp(ctx, f2)), Line(arena),
                    Nest(arena, GroupA(arena, NIX_GROUP_PRIORITY, AbsorbInner(arena, a2))));
    }
    if (ctx->indent_function && ctx->comment_empty)
        return Nest(arena, GroupA(arena, NIX_GROUP_REGULAR, JOIN(Break(arena), PExpr(arena, e))));
    return PExpr(arena, e);
}

static Doc AbsorbLast(Arena *arena, ExprP a) {
    if (a->kind == NIX_FMT_EXPR_TERM) {
        const Term *t = a->term;
        if (IsAbsorbable(t)) return GroupA(arena, NIX_GROUP_PRIORITY, Nest(arena, PrettyTerm(arena, t)));
        if (t->kind == NIX_FMT_TERM_PARENTHESIZED) {
            const Expr *in = t->paren;
            if (in->kind == NIX_FMT_EXPR_ABSTRACTION && in->param->kind == NIX_FMT_PARAM_ID &&
                in->a->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(in->a->term) && !HasTrivia(t->open.ann) &&
                !HasTrivia(in->param->name.ann) && !HasTrivia(in->k1.ann)) {
                return GroupA(
                    arena, NIX_GROUP_PRIORITY,
                    Nest(arena, JOIN(PLeaf(arena, t->open), PLeaf(arena, in->param->name), PLeaf(arena, in->k1),
                                     Hardspace(arena), PrettyTermWide(arena, in->a->term), PLeaf(arena, t->close))));
            }
            if (in->kind == NIX_FMT_EXPR_APPLICATION && IsTermKind(in->a, NIX_FMT_TERM_TOKEN) &&
                in->a->term->leaf.tok == NIX_FMT_TOK_IDENTIFIER && in->b->kind == NIX_FMT_EXPR_TERM &&
                IsAbsorbable(in->b->term) && !HasTrivia(t->open.ann) && !HasTrivia(in->a->term->leaf.ann) &&
                !HasTrivia(t->close.ann)) {
                return GroupA(
                    arena, NIX_GROUP_PRIORITY,
                    Nest(arena, JOIN(PLeaf(arena, t->open), Text(arena, in->a->term->leaf.text), Hardspace(arena),
                                     PrettyTermWide(arena, in->b->term), PLeaf(arena, t->close))));
            }
            return AbsorbParen(arena, t->open, t->paren, t->close);
        }
    }
    return GroupA(arena, NIX_GROUP_REGULAR, Nest(arena, PExpr(arena, a)));
}
static Doc PrettyApp(Arena *arena, bool indent_function, Doc pre, bool has_post, ExprP f, ExprP a) {
    AnnHdr first = *nixfmt_first_expr_token(f);
    MoveAnnTrailUp(arena, &first);
    const NixFmtTriviaSpan comment = first.pre;
    first.pre = (NixFmtTriviaSpan){0};
    const ExprP fw = nixfmt_replace_first_token(arena, f, first);
    const AppCtx ctx = {arena, indent_function, comment.count == 0};
    const Doc post = has_post ? Break(arena) : (Doc){0};
    Doc out = PTrivia(arena, comment);
    if (fw->kind == NIX_FMT_EXPR_APPLICATION && IsTermKind(fw->b, NIX_FMT_TERM_LIST) &&
        IsTermKind(a, NIX_FMT_TERM_LIST)) {
        out = JOIN(out, GroupA(arena, NIX_GROUP_REGULAR,
                               JOIN(pre, GroupA(arena, NIX_GROUP_TRANSPARENT, AbsorbApp(&ctx, fw->a)), Line(arena),
                                    Nest(arena, Group(arena, AbsorbInner(arena, fw->b))), Line(arena),
                                    Nest(arena, Group(arena, AbsorbInner(arena, a))), post)));
    } else {
        Doc rendered = JOIN(pre, GroupA(arena, NIX_GROUP_TRANSPARENT, AbsorbApp(&ctx, fw)));
        const bool simple = (f->kind != NIX_FMT_EXPR_APPLICATION || f->a->kind != NIX_FMT_EXPR_APPLICATION) &&
                            IsSimple(f) && IsSimple(a);
        Doc flat;
        if (simple && nix_layout_compact(arena, rendered, NULL, &flat))
            out = JOIN(out, GroupA(arena, NIX_GROUP_REGULAR, JOIN(flat, Hardspace(arena), AbsorbLast(arena, a))));
        else
            out = JOIN(out, GroupA(arena, NIX_GROUP_REGULAR, JOIN(rendered, Line(arena), AbsorbLast(arena, a), post)));
    }
    if (has_post && comment.count != 0) out = JOIN(out, Hardline(arena));
    return out;
}

// ---- operators ----

typedef struct OperationPart {
    const Leaf *op;
    ExprP expr;
} OperationPart;

typedef ARRAY(OperationPart) OperationParts;

static void Flatten(const Leaf *op_l, ExprP e, Leaf op, OperationParts *out) {
    if (e->kind == NIX_FMT_EXPR_OPERATION && e->k1.tok == op.tok) {
        Flatten(op_l, e->a, op, out);
        Flatten(&e->k1, e->b, op, out);
        return;
    }
    array_push(out, ((OperationPart){op_l, e}));
}

static Doc AbsorbOperation(Arena *arena, ExprP e) {
    if (e->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->term)) return JOIN(Hardspace(arena), PTerm(arena, e->term));
    if (e->kind == NIX_FMT_EXPR_OPERATION) return GroupA(arena, NIX_GROUP_REGULAR, JOIN(Line(arena), PExpr(arena, e)));
    if (e->kind == NIX_FMT_EXPR_APPLICATION)
        return Group(arena, JOIN(Hardspace(arena), PrettyApp(arena, false, Line(arena), false, e->a, e->b)));
    return JOIN(Hardspace(arena), PExpr(arena, e));
}

static Doc PrettyOp(Arena *arena, bool force_first_wide, ExprP operation, Leaf op) {
    OperationParts parts = ARRAY_INIT;
    Flatten(NULL, operation, op, &parts);
    const bool pipe = op.tok == NIX_FMT_TOK_PIPE_FORWARD || op.tok == NIX_FMT_TOK_PIPE_BACKWARD;
    const Doc sep = pipe && parts.len >= 4 ? Hardline(arena) : Line(arena);
    NixLayoutBuilder out = {.arena = arena};
    for (size_t i = 0; i < parts.len; ++i) {
        const Leaf *op_l = parts.items[i].op;
        ExprP e = parts.items[i].expr;
        if (!op_l) {
            if (e->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->term) && force_first_wide)
                nix_layout_append(&out, PrettyTermWide(arena, e->term));
            else
                nix_layout_append(&out, PExpr(arena, e));
        } else {
            nix_layout_append(&out, sep);
            nix_layout_append(&out, PLeaf(arena, MoveTrailUp(arena, *op_l)));
            nix_layout_append(&out, Nest(arena, AbsorbOperation(arena, e)));
        }
    }
    array_free(&parts);
    return GroupA(arena, NIX_GROUP_REGULAR, out.doc);
}

static Doc PrettyWith(Arena *arena, bool absorb, ExprP e) {
    if (absorb && e->b->kind == NIX_FMT_EXPR_TERM) {
        return GroupA(arena, NIX_GROUP_REGULAR,
                      JOIN(Break(arena), PLeaf(arena, e->k1), Hardspace(arena),
                           Nest(arena, Group(arena, PExpr(arena, e->a))), PLeaf(arena, e->k2), Hardspace(arena),
                           GroupA(arena, NIX_GROUP_PRIORITY, PrettyTermWide(arena, e->b->term))));
    }
    return JOIN(Group(arena, JOIN(PLeaf(arena, e->k1), Hardspace(arena), Nest(arena, Group(arena, PExpr(arena, e->a))),
                                  PLeaf(arena, e->k2))),
                Line(arena), PExpr(arena, e->b));
}

static Doc AbsorbExpr(Arena *arena, bool wide, ExprP e) {
    if (e->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->term))
        return wide ? PrettyTermWide(arena, e->term) : PrettyTerm(arena, e->term);
    if (e->kind == NIX_FMT_EXPR_WITH && e->b->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->b->term))
        return PrettyWith(arena, true, e);
    return PExpr(arena, e);
}

static Doc AbsorbRHS(Arena *arena, ExprP e) {
    if (e->kind == NIX_FMT_EXPR_TERM && e->term->kind == NIX_FMT_TERM_SET) {
        const NixFmtBinderItems items = e->term->set_items;
        if (items.count == 1 && !items.items[0].comments && items.items[0].value.kind == NIX_FMT_BINDER_INHERIT) {
            return Nest(arena, JOIN(Hardspace(arena), Group(arena, AbsorbExpr(arena, false, e))));
        }
    }
    if (IsAbsorbableExpr(e)) return Nest(arena, JOIN(Hardspace(arena), Group(arena, AbsorbExpr(arena, true, e))));
    if (e->kind == NIX_FMT_EXPR_TERM) {
        const Term *t = e->term;
        if (t->kind == NIX_FMT_TERM_PARENTHESIZED)
            return Nest(arena, JOIN(Hardspace(arena), AbsorbParen(arena, t->open, t->paren, t->close)));
        if (t->kind == NIX_FMT_TERM_SIMPLE_STRING || t->kind == NIX_FMT_TERM_INDENTED_STRING ||
            t->kind == NIX_FMT_TERM_PATH) {
            return Nest(arena, JOIN(Hardspace(arena), Group(arena, PExpr(arena, e))));
        }
        return Nest(arena, GroupA(arena, NIX_GROUP_REGULAR, JOIN(Line(arena), PExpr(arena, e))));
    }
    if (e->kind == NIX_FMT_EXPR_APPLICATION)
        return Nest(arena, PrettyApp(arena, false, Line(arena), false, e->a, e->b));
    if (e->kind == NIX_FMT_EXPR_WITH)
        return Nest(arena, GroupA(arena, NIX_GROUP_REGULAR, JOIN(Line(arena), PExpr(arena, e))));
    if (e->kind == NIX_FMT_EXPR_OPERATION && IsUpdateConcatPlus(e->k1.tok)) {
        if (e->a->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->a->term) &&
            nixfmt_first_term_token(e->a->term)->pre.count == 0) {
            return JOIN(Hardspace(arena), PrettyOp(arena, true, e, e->k1));
        }
        if (!HasTrivia(e->k1.ann) && e->b->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->b->term)) {
            return Nest(
                arena,
                GroupA(arena, NIX_GROUP_REGULAR,
                       JOIN(Line(arena), PExpr(arena, e->a), Line(arena),
                            GroupA(arena, NIX_GROUP_TRANSPARENT,
                                   JOIN(Text(arena, TokenText(arena, e->k1)), Hardspace(arena),
                                        GroupA(arena, NIX_GROUP_PRIORITY, PrettyTermWide(arena, e->b->term)))))));
        }
    }
    return Nest(arena, JOIN(Line(arena), Group(arena, PExpr(arena, e))));
}

// ---- expressions ----

static Doc PrettyIf(Arena *arena, Doc sep, ExprP e) {
    if (e->kind != NIX_FMT_EXPR_IF) return JOIN(Line(arena), Nest(arena, Group(arena, PExpr(arena, e))));
    return JOIN(Group(arena, JOIN(PLeaf(arena, e->k1), Line(arena), Nest(arena, PExpr(arena, e->a)), Line(arena),
                                  PLeaf(arena, e->k2))),
                sep, Nest(arena, Group(arena, PExpr(arena, e->b))), sep, PLeaf(arena, MoveTrailUp(arena, e->k3)),
                Hardspace(arena), PrettyIf(arena, Hardline(arena), e->c));
}

static Doc AbsorbAbs(Arena *arena, int depth, ExprP e) {
    if (e->kind == NIX_FMT_EXPR_ABSTRACTION && e->param->kind == NIX_FMT_PARAM_ID) {
        return JOIN(Hardspace(arena), PLeaf(arena, e->param->name), PLeaf(arena, e->k1),
                    AbsorbAbs(arena, depth + 1, e->a));
    }
    if (IsAbsorbableExpr(e))
        return JOIN(Hardspace(arena), GroupA(arena, NIX_GROUP_PRIORITY, AbsorbExpr(arena, false, e)));
    return JOIN((depth <= 2 ? Line(arena) : Hardline(arena)), PExpr(arena, e));
}

static ExprP TokenExpr(Arena *arena, Leaf l) {
    Term *t = arena_calloc(arena, 1, sizeof(*t));
    t->kind = NIX_FMT_TERM_TOKEN;
    t->leaf = l;
    Expr *e = arena_calloc(arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_TERM;
    e->term = (t);
    return e;
}
static ExprP App(Arena *arena, ExprP f, ExprP a) {
    Expr *e = arena_calloc(arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_APPLICATION;
    e->a = (f);
    e->b = (a);
    return e;
}
// insertIntoApp: `assert` put in front of the condition's function call.
typedef struct Application {
    ExprP function, argument;
} Application;

static Application InsertIntoApp(Arena *arena, ExprP insert, ExprP e) {
    if (e->kind == NIX_FMT_EXPR_APPLICATION) {
        const Application app = InsertIntoApp(arena, insert, e->a);
        return (Application){App(arena, app.function, app.argument), e->b};
    }
    return (Application){insert, e};
}

static Doc PExpr(Arena *arena, ExprP e) {
    switch (e->kind) {
    case NIX_FMT_EXPR_TERM:
        return PTerm(arena, e->term);
    case NIX_FMT_EXPR_WITH:
        return PrettyWith(arena, false, e);
    case NIX_FMT_EXPR_LET: {
        const NixFmtTriviaSpan moved = nixfmt_trivia_append_trail(arena, e->k2.ann.pre, e->k2.ann.trail);
        const ExprP body = Prepend(arena, e->a, moved);
        Doc bindings = RenderItems(arena, Hardline(arena), e->binders.items, e->binders.count, BinderItemDoc);
        Doc let_part = Group(arena, JOIN(PLeaf(arena, e->k1), Hardline(arena), Nest(arena, bindings)));
        Doc in_part = Group(arena, JOIN(Text(arena, SV_LIT("in")), Hardline(arena), PExpr(arena, body)));
        return JOIN(let_part, Hardline(arena), in_part);
    }
    case NIX_FMT_EXPR_ASSERT: {
        const Application app = InsertIntoApp(arena, TokenExpr(arena, e->k1), e->a);
        return Group(arena, JOIN(PrettyApp(arena, false, (Doc){0}, false, app.function, app.argument),
                                 PLeaf(arena, e->k2), Hardline(arena), PExpr(arena, e->b)));
    }
    case NIX_FMT_EXPR_IF: {
        AnnHdr first = *nixfmt_first_expr_token(e);
        MoveAnnTrailUp(arena, &first);
        return GroupA(arena, NIX_GROUP_REGULAR,
                      PrettyIf(arena, Line(arena), nixfmt_replace_first_token(arena, e, first)));
    }
    case NIX_FMT_EXPR_ABSTRACTION: {
        const Param *p = e->param;
        if (p->kind == NIX_FMT_PARAM_ID)
            return GroupA(arena, NIX_GROUP_REGULAR,
                          JOIN(Break(arena), PLeaf(arena, p->name), PLeaf(arena, e->k1), AbsorbAbs(arena, 1, e->a)));
        if (p->kind == NIX_FMT_PARAM_SET) {
            const int body_line = nixfmt_first_expr_token(e->a)->line;
            if (CanFlattenAttrs(p->open, p->attrs, p->close) && e->k1.ann.line == body_line && IsAbsorbableExpr(e->a)) {
                return JOIN(PParam(arena, p), PLeaf(arena, e->k1), Hardspace(arena),
                            GroupA(arena, NIX_GROUP_PRIORITY, PExpr(arena, e->a)));
            }
            if (e->k1.ann.line != body_line)
                return JOIN(PParam(arena, p), PLeaf(arena, e->k1), Hardline(arena), PExpr(arena, e->a));
        }
        if (e->a->kind == NIX_FMT_EXPR_TERM && IsAbsorbable(e->a->term)) {
            return JOIN(PParam(arena, p), PLeaf(arena, e->k1), Line(arena),
                        Group(arena, PrettyTermWide(arena, e->a->term)));
        }
        return JOIN(PParam(arena, p), PLeaf(arena, e->k1), Line(arena), PExpr(arena, e->a));
    }
    case NIX_FMT_EXPR_APPLICATION:
        return PrettyApp(arena, false, (Doc){0}, false, e->a, e->b);
    case NIX_FMT_EXPR_OPERATION: {
        const Tok t = e->k1.tok;
        if (t == NIX_FMT_TOK_LESS || t == NIX_FMT_TOK_GREATER || t == NIX_FMT_TOK_LESS_EQUAL ||
            t == NIX_FMT_TOK_GREATER_EQUAL || t == NIX_FMT_TOK_EQUAL || t == NIX_FMT_TOK_UNEQUAL) {
            return JOIN(PExpr(arena, e->a), Softspace(arena), PLeaf(arena, e->k1), Hardspace(arena),
                        PExpr(arena, e->b));
        }
        return PrettyOp(arena, false, e, e->k1);
    }
    case NIX_FMT_EXPR_MEMBER_CHECK:
        return JOIN(PExpr(arena, e->a), Softspace(arena), PLeaf(arena, e->k1), Hardspace(arena),
                    HcatSels(arena, e->sels));
    case NIX_FMT_EXPR_NEGATION:
    case NIX_FMT_EXPR_INVERSION:
        return JOIN(PLeaf(arena, e->k1), PExpr(arena, e->a));
    }
    return (Doc){0};
}

NixLayoutDoc nixfmt_pretty_file(Arena *arena, const NixFmtWhole *whole) { return PWhole(arena, whole); }
