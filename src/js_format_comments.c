// Prettier 3.6.2 comment handling: main/comments/{attach,print}.js,
// language-js/comments/{handle-comments,printer-methods}.js and
// language-js/print/comment.js.

#include <stdlib.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "js_format_internal.h"

// ---------------------------------------------------------------- attach.js

static bool CanAttachComment(const JsNode *n) {
    return n->type != JSN_EmptyStatement && n->type != JSN_TemplateElement && n->type != JSN_ChainExpression &&
           n->type != JSN_TSEmptyBodyFunctionExpression;
}

static uint64_t NodeKey(const JsNode *n) { return (uint64_t)(uintptr_t)n; }

static int CmpNodePos(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const JsNode *a = *(JsNode *const *)pa;
    const JsNode *b = *(JsNode *const *)pb;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    if (a->end != b->end) return a->end < b->end ? -1 : 1;
    return 0;
}

const JsfNodes *jsf_SortedChildNodes(JsfPrinter *pr, JsNode *n) {
    JsfNodes **hit = (JsfNodes **)intmap_get(&pr->child_cache, NodeKey(n));
    if (hit) return *hit;
    JsNodePtrArray raw = ARRAY_INIT;
    // getCommentChildNodes (acorn): `bar() // c\n {}` keeps comments off the FunctionExpression.
    JsNode *v = jn_value(n);
    if (n->type == JSN_MethodDefinition && jsf_Is(v, JSN_FunctionExpression) && jn_params(v).count == 0 &&
        !jn_returnType(v) && !jn_typeParameters(v) && jn_body(v)) {
        for (uint32_t i = 0; i < jn_decorators(n).count; i++) array_push(&raw, jn_decorators(n).items[i]);
        array_push(&raw, jn_key(n));
        array_push(&raw, jn_body(v));
    } else {
        js_collect_children(n, &raw);
    }
    JsfNodes *out = (JsfNodes *)arena_calloc(&pr->a->mem, 1, sizeof *out);
    for (size_t i = 0; i < raw.len; i++) {
        JsNode *c = raw.items[i];
        if (!c) continue;
        if (CanAttachComment(c)) {
            jsf_nodes_push(pr, out, c);
        } else {
            const JsfNodes *sub = jsf_SortedChildNodes(pr, c);
            for (size_t j = 0; j < sub->len; j++) jsf_nodes_push(pr, out, sub->items[j]);
        }
    }
    array_free(&raw);
    if (out->len > 1) sort_stable(out->items, out->len, sizeof *out->items, CmpNodePos, NULL);
    *(JsfNodes **)intmap_put(&pr->child_cache, NodeKey(n), NULL) = out;
    return out;
}

static int FindExpressionIndexForComment(const JsNodeList *quasis, uint32_t start) {
    const int64_t pos = (int64_t)start - 1;
    for (uint32_t i = 1; i < quasis->count; ++i) {
        if (pos < (int64_t)quasis->items[i]->start) return (int)i - 1;
    }
    return 0;
}

void jsf_DecorateComment(JsfPrinter *pr, JsNode *node, JsfComment *c, JsNode *enclosing) {
    JsNode *preceding = NULL;
    JsNode *following = NULL;
    while (true) {
        const JsfNodes *kids = jsf_SortedChildNodes(pr, node);
        size_t left = 0, right = kids->len;
        bool descended = false;
        preceding = following = NULL;
        while (left < right) {
            const size_t middle = (left + right) >> 1;
            JsNode *child = kids->items[middle];
            if (child->start <= c->start && c->end <= child->end) {
                node = child;
                enclosing = child;
                descended = true;
                break;
            }
            if (child->end <= c->start) {
                preceding = child;
                left = middle + 1;
                continue;
            }
            if (c->end <= child->start) {
                following = child;
                right = middle;
                continue;
            }
            // overlap: should not happen with a well-formed tree
            right = left;
        }
        if (!descended) break;
    }
    if (jsf_Is(enclosing, JSN_TemplateLiteral)) {
        const JsNodeList *quasis = &jn_quasis(enclosing);
        const int idx = FindExpressionIndexForComment(quasis, c->start);
        if (preceding && FindExpressionIndexForComment(quasis, preceding->start) != idx) preceding = NULL;
        if (following && FindExpressionIndexForComment(quasis, following->start) != idx) following = NULL;
    }
    c->enclosing = enclosing;
    c->preceding = preceding;
    c->following = following;
}

// comments_of[n], created empty when absent (the C++ map's operator[]).
static JsfComments *CommentsSlot(JsfPrinter *pr, const JsNode *n) {
    JsfComments **slot = (JsfComments **)intmap_put(&pr->comments_of, NodeKey(n), NULL);
    if (!*slot) *slot = (JsfComments *)xcalloc(1, sizeof(JsfComments));
    return *slot;
}

void jsf_AddLeading(JsfPrinter *pr, JsNode *n, JsfComment *c) {
    c->leading = true;
    c->trailing = false;
    jsf_comments_push(CommentsSlot(pr, n), c);
}
void jsf_AddTrailing(JsfPrinter *pr, JsNode *n, JsfComment *c) {
    c->leading = false;
    c->trailing = true;
    jsf_comments_push(CommentsSlot(pr, n), c);
}
void jsf_AddDangling(JsfPrinter *pr, JsNode *n, JsfComment *c) {
    c->leading = false;
    c->trailing = false;
    jsf_comments_push(CommentsSlot(pr, n), c);
}

// /[\S\n  ]/ absent.
static bool IsAllEmptyAndNoLineBreak(StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char ch = (unsigned char)s.ptr[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\v' || ch == '\f') continue;
        if (ch == 0xC2 && i + 1 < s.len && (unsigned char)s.ptr[i + 1] == 0xA0) {
            i++;
            continue;
        }
        if (ch == 0xEF && sv_eq(sv_sub(s, i, 3), SV_LIT("\xEF\xBB\xBF"))) {
            i += 2;
            continue;
        }
        if (ch == 0xE2 && i + 2 < s.len && (unsigned char)s.ptr[i + 1] == 0x80) {
            const unsigned char b = (unsigned char)s.ptr[i + 2];
            if ((b >= 0x80 && b <= 0x8A) || b == 0xAF) {
                i += 2;
                continue;
            }
        }
        if (ch == 0xE3 && sv_eq(sv_sub(s, i, 3), SV_LIT("\xE3\x80\x80"))) {
            i += 2;
            continue;
        }
        return false;
    }
    return true;
}

static int CmpCommentStart(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const JsfComment *a = *(JsfComment *const *)pa;
    const JsfComment *b = *(JsfComment *const *)pb;
    return a->start < b->start ? -1 : a->start > b->start ? 1 : 0;
}

typedef struct Ties {
    JsfComment **items;
    size_t len, cap;
} Ties;

static void BreakTies(JsfPrinter *pr, Ties *ties) {
    if (ties->len == 0) return;
    JsNode *preceding = ties->items[0]->preceding;
    JsNode *following = ties->items[0]->following;
    int64_t gap_end = following->start;
    size_t first_leading = ties->len;
    for (; first_leading > 0; --first_leading) {
        JsfComment *c = ties->items[first_leading - 1];
        const StrView gap = sv_sub(pr->text, c->end, (size_t)gap_end - c->end);
        bool is_gap = true;
        for (size_t i = 0; i < gap.len; i++) {
            const char ch = gap.ptr[i];
            if (!(ch == '(' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f')) {
                is_gap = false;
                break;
            }
        }
        if (is_gap) {
            gap_end = c->start;
        } else {
            break;
        }
    }
    for (size_t i = 0; i < ties->len; i++) {
        if (i < first_leading) {
            jsf_AddTrailing(pr, preceding, ties->items[i]);
        } else {
            jsf_AddLeading(pr, following, ties->items[i]);
        }
    }
    JsNode *both[2] = {preceding, following};
    for (int k = 0; k < 2; k++) {
        JsfComments *cs = CommentsSlot(pr, both[k]);
        if (cs->len > 1) sort_stable(cs->items, cs->len, sizeof *cs->items, CmpCommentStart, NULL);
    }
    ties->len = 0;
}

void jsf_Attach(JsfPrinter *pr, JsNode *program, JsfComments *comments) {
    // all_comments_ = comments (a copy; the caller keeps its list)
    if (comments != &pr->all_comments) {
        pr->all_comments.len = 0;
        for (size_t i = 0; i < comments->len; i++) jsf_comments_push(&pr->all_comments, comments->items[i]);
    }
    const JsfComments *cl = &pr->all_comments;
    if (cl->len == 0) return;
    for (size_t i = 0; i < cl->len; i++) jsf_DecorateComment(pr, program, cl->items[i], NULL);

    Ties ties = {NULL, 0, 0};
    for (size_t index = 0; index < cl->len; index++) {
        JsfComment *c = cl->items[index];
        JsNode *preceding = c->preceding;
        JsNode *following = c->following;
        JsNode *enclosing = c->enclosing;
        const bool is_last = index + 1 == cl->len;

        // isOwnLineComment
        bool own_line;
        {
            uint32_t start = c->start;
            if (preceding) {
                for (size_t k = index; k-- > 0;) {
                    JsfComment *o = cl->items[k];
                    if (o->preceding != preceding ||
                        !IsAllEmptyAndNoLineBreak(sv_sub(pr->text, o->end, start - o->end))) {
                        break;
                    }
                    start = o->start;
                }
            }
            own_line = jsf_HasNewline(pr, start, true);
        }
        if (own_line) {
            c->placement = JSF_PLACE_OWN_LINE;
            if (jsf_HandleOwnLine(pr, c, program, is_last)) {
            } else if (following) {
                jsf_AddLeading(pr, following, c);
            } else if (preceding) {
                jsf_AddTrailing(pr, preceding, c);
            } else {
                jsf_AddDangling(pr, enclosing ? enclosing : program, c);
            }
            continue;
        }
        bool end_of_line;
        {
            uint32_t end = c->end;
            if (following) {
                for (size_t k = index + 1; k < cl->len; k++) {
                    JsfComment *o = cl->items[k];
                    if (o->following != following ||
                        !IsAllEmptyAndNoLineBreak(sv_sub(pr->text, end, o->start - end))) {
                        break;
                    }
                    end = o->end;
                }
            }
            end_of_line = jsf_HasNewline(pr, end, false);
        }
        if (end_of_line) {
            c->placement = JSF_PLACE_END_OF_LINE;
            if (jsf_HandleEndOfLine(pr, c, program, is_last)) {
            } else if (preceding) {
                jsf_AddTrailing(pr, preceding, c);
            } else if (following) {
                jsf_AddLeading(pr, following, c);
            } else {
                jsf_AddDangling(pr, enclosing ? enclosing : program, c);
            }
            continue;
        }
        c->placement = JSF_PLACE_REMAINING;
        if (jsf_HandleRemaining(pr, c, program, is_last)) {
        } else if (preceding && following) {
            if (ties.len > 0 && ties.items[ties.len - 1]->following != following) BreakTies(pr, &ties);
            array_push(&ties, c);
        } else if (preceding) {
            jsf_AddTrailing(pr, preceding, c);
        } else if (following) {
            jsf_AddLeading(pr, following, c);
        } else {
            jsf_AddDangling(pr, enclosing ? enclosing : program, c);
        }
    }
    BreakTies(pr, &ties);
    array_free(&ties);
}

// ---------------------------------------------------------------- handle-comments.js

static bool IsRealFunctionLikeNode(const JsNode *n) {
    if (!n) return false;
    switch (n->type) {
        case JSN_ArrowFunctionExpression:
        case JSN_FunctionExpression:
        case JSN_FunctionDeclaration:
        case JSN_TSDeclareFunction:
        case JSN_TSCallSignatureDeclaration:
        case JSN_TSConstructSignatureDeclaration:
        case JSN_TSMethodSignature:
        case JSN_TSConstructorType:
        case JSN_TSFunctionType:
            return true;
        default:
            return false;
    }
}

static bool IsClassLike(const JsNode *n) {
    return n && (n->type == JSN_ClassDeclaration || n->type == JSN_ClassExpression ||
                 n->type == JSN_TSInterfaceDeclaration);
}

static bool IsPropertyLike(const JsNode *n) {
    if (!n) return false;
    switch (n->type) {
        case JSN_PropertyDefinition:
        case JSN_TSAbstractPropertyDefinition:
        case JSN_TSAbstractMethodDefinition:
        case JSN_MethodDefinition:
        case JSN_AccessorProperty:
        case JSN_TSAbstractAccessorProperty:
        case JSN_TSParameterProperty:
            return true;
        default:
            return false;
    }
}

// The handlers' shared context (the C++ Handlers struct).
typedef struct Handlers {
    JsfPrinter *p;
    JsfComment *comment;
    JsNode *preceding;
    JsNode *enclosing;
    JsNode *following;
    JsNode *ast;
    bool is_last;
} Handlers;

static int NextChar(const Handlers *h, int64_t i) { return jsf_GetNextNonSpaceNonCommentCharacter(h->p, i); }

static bool IsSingleLineComment(const Handlers *h) {
    return jsf_IsLineComment(h->comment) || !jsf_HasNewlineInRange(h->p, h->comment->start, h->comment->end);
}

static void AddBlockStatementFirstComment(Handlers *h, JsNode *n) {
    // properties (ObjectExpression/ObjectPattern) or body (ClassBody, BlockStatement, Program,
    // StaticBlock, TSInterfaceBody), else properties: all of them are list[0].
    const JsNodeList *body = &n->list[0];
    for (uint32_t i = 0; i < body->count; i++) {
        JsNode *s = body->items[i];
        if (s && s->type != JSN_EmptyStatement) {
            jsf_AddLeading(h->p, s, h->comment);
            return;
        }
    }
    jsf_AddDangling(h->p, n, h->comment);
}

static void AddBlockOrNotComment(Handlers *h, JsNode *n) {
    if (n->type == JSN_BlockStatement) {
        AddBlockStatementFirstComment(h, n);
    } else {
        jsf_AddLeading(h->p, n, h->comment);
    }
}

static bool ClosureTypeCast(Handlers *h) {
    if (h->following && jsf_IsTypeCastComment(h->comment)) {
        jsf_AddLeading(h->p, h->following, h->comment);
        return true;
    }
    return false;
}

static bool IfStatement(Handlers *h) {
    JsNode *enclosing = h->enclosing, *following = h->following, *preceding = h->preceding;
    if (!jsf_Is(enclosing, JSN_IfStatement) || !following) return false;
    if (NextChar(h, h->comment->end) == ')') {
        jsf_AddTrailing(h->p, preceding, h->comment);
        return true;
    }
    if (preceding && preceding == jn_consequent(enclosing) && following == jn_alternate(enclosing)) {
        const int64_t else_idx = jsf_GetNextNonSpaceNonCommentCharacterIndex(h->p, jn_consequent(enclosing)->end);
        if ((int64_t)h->comment->start < else_idx || jn_alternate(enclosing)->type == JSN_BlockStatement) {
            if (preceding->type == JSN_BlockStatement) {
                jsf_AddTrailing(h->p, preceding, h->comment);
                return true;
            }
            if (IsSingleLineComment(h) && !jsf_HasNewlineInRange(h->p, preceding->start, h->comment->start)) {
                jsf_AddTrailing(h->p, preceding, h->comment);
                return true;
            }
            jsf_AddDangling(h->p, enclosing, h->comment);
            return true;
        }
    }
    if (following->type == JSN_BlockStatement) {
        AddBlockStatementFirstComment(h, following);
        return true;
    }
    if (following->type == JSN_IfStatement) {
        AddBlockOrNotComment(h, jn_consequent(following));
        return true;
    }
    if (jn_consequent(enclosing) == following) {
        jsf_AddLeading(h->p, following, h->comment);
        return true;
    }
    return false;
}

static bool While(Handlers *h) {
    JsNode *enclosing = h->enclosing, *following = h->following;
    if (!jsf_Is(enclosing, JSN_WhileStatement) || !following) return false;
    if (NextChar(h, h->comment->end) == ')') {
        jsf_AddTrailing(h->p, h->preceding, h->comment);
        return true;
    }
    if (following->type == JSN_BlockStatement) {
        AddBlockStatementFirstComment(h, following);
        return true;
    }
    if (jn_body(enclosing) == following) {
        jsf_AddLeading(h->p, following, h->comment);
        return true;
    }
    return false;
}

static bool TryStatement(Handlers *h) {
    JsNode *enclosing = h->enclosing, *following = h->following;
    if ((!jsf_Is(enclosing, JSN_TryStatement) && !jsf_Is(enclosing, JSN_CatchClause)) || !following) return false;
    if (enclosing->type == JSN_CatchClause && h->preceding) {
        jsf_AddTrailing(h->p, h->preceding, h->comment);
        return true;
    }
    if (following->type == JSN_BlockStatement) {
        AddBlockStatementFirstComment(h, following);
        return true;
    }
    if (following->type == JSN_TryStatement) {
        AddBlockOrNotComment(h, jn_finalizer(following));
        return true;
    }
    if (following->type == JSN_CatchClause) {
        AddBlockOrNotComment(h, jn_body(following));
        return true;
    }
    return false;
}

static bool MemberExpression(Handlers *h) {
    if (jsf_IsMemberExpression(h->enclosing) && jsf_Is(h->following, JSN_Identifier)) {
        jsf_AddLeading(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool ConditionalExpression(Handlers *h) {
    const bool same_line = h->preceding && !jsf_HasNewlineInRange(h->p, h->preceding->end, h->comment->start);
    if ((!h->preceding || !same_line) &&
        (jsf_Is(h->enclosing, JSN_ConditionalExpression) || jsf_IsConditionalType(h->enclosing)) && h->following) {
        jsf_AddLeading(h->p, h->following, h->comment);
        return true;
    }
    return false;
}

static bool ObjectPropertyAssignment(Handlers *h) {
    JsNode *enclosing = h->enclosing;
    if (jsf_IsObjectProperty(enclosing) && jn_has(enclosing, JS_FLAG_SHORTHAND) && jn_key(enclosing) == h->preceding &&
        jsf_Is(jn_value(enclosing), JSN_AssignmentPattern)) {
        jsf_AddTrailing(h->p, jn_left(jn_value(enclosing)), h->comment);
        return true;
    }
    return false;
}

static bool ClassComments(Handlers *h) {
    JsNode *enclosing = h->enclosing, *following = h->following, *preceding = h->preceding;
    if (!IsClassLike(enclosing)) return false;
    if (jn_decorators(enclosing).count != 0 && !jsf_Is(following, JSN_Decorator)) {
        jsf_AddTrailing(h->p, jn_decorators(enclosing).items[jn_decorators(enclosing).count - 1], h->comment);
        return true;
    }
    if (jn_body(enclosing) && following == jn_body(enclosing)) {
        AddBlockStatementFirstComment(h, jn_body(enclosing));
        return true;
    }
    if (following) {
        const bool is_class = enclosing->type != JSN_TSInterfaceDeclaration;
        if (is_class && jn_superClass(enclosing) && following == jn_superClass(enclosing) && preceding &&
            (preceding == jn_id(enclosing) || preceding == jn_typeParameters(enclosing))) {
            jsf_AddTrailing(h->p, preceding, h->comment);
            return true;
        }
        const JsNodeList *lists[2] = {is_class ? &jn_implements(enclosing) : NULL,
                                      is_class ? NULL : &jn_extends_list(enclosing)};
        const JsfKey keys[2] = {K_implements, K_extends_};
        for (int i = 0; i < 2; i++) {
            if (!lists[i] || lists[i]->count == 0 || following != lists[i]->items[0]) continue;
            if (preceding && (preceding == jn_id(enclosing) || preceding == jn_typeParameters(enclosing) ||
                              (is_class && preceding == jn_superClass(enclosing)))) {
                jsf_AddTrailing(h->p, preceding, h->comment);
            } else {
                jsf_AddDangling(h->p, enclosing, h->comment);
                h->comment->marker = (uint8_t)keys[i];
            }
            return true;
        }
    }
    return false;
}

static void SetPrettierIgnore(JsfPrinter *pr, const JsNode *n) {
    *(bool *)intmap_put(&pr->prettier_ignore, NodeKey(n), NULL) = true;
}

static bool IgnoreComments(Handlers *h) {
    if (jsf_IsPrettierIgnoreComment(h->comment) && jsf_Is(h->enclosing, JSN_TSMappedType) && h->following &&
        h->following == jn_key(h->enclosing)) {
        SetPrettierIgnore(h->p, h->enclosing);
        h->comment->unignore = true;
        return true;
    }
    return false;
}

static bool UnionTypeComments(Handlers *h) {
    if (jsf_IsUnionType(h->enclosing)) {
        if (jsf_IsPrettierIgnoreComment(h->comment)) {
            SetPrettierIgnore(h->p, h->following);
            h->comment->unignore = true;
        }
        if (h->preceding) {
            jsf_AddTrailing(h->p, h->preceding, h->comment);
            return true;
        }
        return false;
    }
    if (jsf_IsUnionType(h->following) && jsf_IsPrettierIgnoreComment(h->comment)) {
        SetPrettierIgnore(h->p, jn_types(h->following).items[0]);
        h->comment->unignore = true;
    }
    return false;
}

static bool TSFunctionTrailingComments(Handlers *h) {
    JsNode *enclosing = h->enclosing;
    if (!h->following && enclosing &&
        (enclosing->type == JSN_TSMethodSignature || enclosing->type == JSN_TSDeclareFunction ||
         enclosing->type == JSN_TSAbstractMethodDefinition) &&
        NextChar(h, h->comment->end) == ';') {
        jsf_AddTrailing(h->p, enclosing, h->comment);
        return true;
    }
    return false;
}

static bool TSMappedTypeComments(Handlers *h) {
    if (!jsf_Is(h->enclosing, JSN_TSMappedType)) return false;
    if (!h->preceding) {
        jsf_AddDangling(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool LastUnionElementInExpression(Handlers *h) {
    JsNode *enclosing = h->enclosing, *preceding = h->preceding;
    if (jsf_IsUnionType(preceding) && enclosing &&
        ((enclosing->type == JSN_TSArrayType && !h->following) || enclosing->type == JSN_TSIntersectionType)) {
        jsf_AddTrailing(h->p, jn_types(preceding).items[jn_types(preceding).count - 1], h->comment);
        return true;
    }
    return false;
}

static bool CommentsInDestructuringPattern(Handlers *h) {
    if ((jsf_Is(h->enclosing, JSN_ObjectPattern) || jsf_Is(h->enclosing, JSN_ArrayPattern)) &&
        jsf_Is(h->following, JSN_TSTypeAnnotation)) {
        if (h->preceding) {
            jsf_AddTrailing(h->p, h->preceding, h->comment);
        } else {
            jsf_AddDangling(h->p, h->enclosing, h->comment);
        }
        return true;
    }
    return false;
}

static bool MethodNameComments(Handlers *h) {
    JsNode *enclosing = h->enclosing, *preceding = h->preceding;
    if (enclosing && preceding && NextChar(h, h->comment->end) == '(' &&
        (enclosing->type == JSN_Property || enclosing->type == JSN_TSAbstractMethodDefinition) &&
        preceding->type == JSN_Identifier && jn_key(enclosing) == preceding && NextChar(h, preceding->end) != ':') {
        jsf_AddTrailing(h->p, preceding, h->comment);
        return true;
    }
    if (jsf_Is(preceding, JSN_Decorator) && IsPropertyLike(enclosing) &&
        (jsf_IsLineComment(h->comment) || h->comment->placement == JSF_PLACE_OWN_LINE)) {
        jsf_AddTrailing(h->p, preceding, h->comment);
        return true;
    }
    return false;
}

static bool FunctionNameComments(Handlers *h) {
    if (NextChar(h, h->comment->end) != '(') return false;
    JsNode *enclosing = h->enclosing;
    if (h->preceding && enclosing &&
        (enclosing->type == JSN_FunctionDeclaration || enclosing->type == JSN_FunctionExpression ||
         enclosing->type == JSN_MethodDefinition)) {
        jsf_AddTrailing(h->p, h->preceding, h->comment);
        return true;
    }
    return false;
}

static bool CommentAfterArrowParams(Handlers *h) {
    if (!jsf_Is(h->enclosing, JSN_ArrowFunctionExpression)) return false;
    const int64_t index = jsf_GetNextNonSpaceNonCommentCharacterIndex(h->p, h->comment->end);
    // (text_.substr(index, 2): the index is at most the text's length)
    if (index != JSF_NO_INDEX && sv_eq(sv_sub(h->p->text, (size_t)index, 2), SV_LIT("=>"))) {
        jsf_AddDangling(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool CommentInEmptyParens(Handlers *h) {
    if (NextChar(h, h->comment->end) != ')') return false;
    JsNode *enclosing = h->enclosing;
    if (enclosing && ((IsRealFunctionLikeNode(enclosing) && jn_params(enclosing).count == 0) ||
                      (jsf_IsCallLikeExpression(enclosing) && jsf_GetCallArguments(h->p, enclosing).len == 0))) {
        jsf_AddDangling(h->p, enclosing, h->comment);
        return true;
    }
    if ((jsf_Is(enclosing, JSN_MethodDefinition) || jsf_Is(enclosing, JSN_TSAbstractMethodDefinition)) &&
        jn_params(jn_value(enclosing)).count == 0) {
        jsf_AddDangling(h->p, jn_value(enclosing), h->comment);
        return true;
    }
    return false;
}

static bool LastFunctionArg(Handlers *h) {
    JsNode *enclosing = h->enclosing, *preceding = h->preceding, *following = h->following;
    if (preceding &&
        (preceding->type == JSN_Identifier || preceding->type == JSN_AssignmentPattern ||
         preceding->type == JSN_ObjectPattern || preceding->type == JSN_ArrayPattern ||
         preceding->type == JSN_RestElement || preceding->type == JSN_TSParameterProperty) &&
        IsRealFunctionLikeNode(enclosing) && NextChar(h, h->comment->end) == ')') {
        jsf_AddTrailing(h->p, preceding, h->comment);
        return true;
    }
    if (!jsf_IsBlockComment(h->comment) && enclosing &&
        (enclosing->type == JSN_FunctionDeclaration || enclosing->type == JSN_FunctionExpression) &&
        jsf_Is(following, JSN_BlockStatement) && jn_body(enclosing) == following) {
        const int64_t idx = jsf_GetNextNonSpaceNonCommentCharacterIndex(h->p, h->comment->end);
        if (idx == (int64_t)following->start) {
            AddBlockStatementFirstComment(h, following);
            return true;
        }
    }
    return false;
}

static bool LabeledStatement(Handlers *h) {
    if (jsf_Is(h->enclosing, JSN_LabeledStatement)) {
        jsf_AddLeading(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool BreakAndContinue(Handlers *h) {
    if ((jsf_Is(h->enclosing, JSN_ContinueStatement) || jsf_Is(h->enclosing, JSN_BreakStatement)) &&
        !jn_label(h->enclosing)) {
        jsf_AddTrailing(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool CallExpression(Handlers *h) {
    JsNode *enclosing = h->enclosing;
    if (jsf_IsCallExpression(enclosing) && h->preceding && jn_callee(enclosing) == h->preceding &&
        jn_arguments(enclosing).count != 0) {
        jsf_AddLeading(h->p, jn_arguments(enclosing).items[0], h->comment);
        return true;
    }
    return false;
}

static bool PropertyComments(Handlers *h) {
    if (jsf_IsObjectProperty(h->enclosing)) {
        jsf_AddLeading(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool OnlyComments(Handlers *h) {
    if (jn_body_list(h->ast).count == 0) {
        if (h->is_last) {
            jsf_AddDangling(h->p, h->ast, h->comment);
        } else {
            jsf_AddLeading(h->p, h->ast, h->comment);
        }
        return true;
    }
    return false;
}

static bool ForComments(Handlers *h) {
    if (jsf_Is(h->enclosing, JSN_ForInStatement) || jsf_Is(h->enclosing, JSN_ForOfStatement)) {
        jsf_AddLeading(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool ModuleSpecifiers(Handlers *h) {
    if (jsf_Is(h->enclosing, JSN_ImportSpecifier) || jsf_Is(h->enclosing, JSN_ExportSpecifier)) {
        jsf_AddLeading(h->p, h->enclosing, h->comment);
        return true;
    }
    const bool is_import = jsf_Is(h->preceding, JSN_ImportSpecifier) && jsf_Is(h->enclosing, JSN_ImportDeclaration);
    const bool is_export =
        jsf_Is(h->preceding, JSN_ExportSpecifier) && jsf_Is(h->enclosing, JSN_ExportNamedDeclaration);
    if ((is_import || is_export) && jsf_HasNewline(h->p, h->comment->end, false)) {
        jsf_AddTrailing(h->p, h->preceding, h->comment);
        return true;
    }
    return false;
}

static bool AssignmentPattern(Handlers *h) {
    if (jsf_Is(h->enclosing, JSN_AssignmentPattern)) {
        jsf_AddLeading(h->p, h->enclosing, h->comment);
        return true;
    }
    return false;
}

static bool VariableDeclarator(Handlers *h) {
    JsNode *enclosing = h->enclosing, *following = h->following;
    if (enclosing &&
        (enclosing->type == JSN_VariableDeclarator || enclosing->type == JSN_AssignmentExpression ||
         enclosing->type == JSN_TSTypeAliasDeclaration) &&
        following &&
        (following->type == JSN_ObjectExpression || following->type == JSN_ArrayExpression ||
         following->type == JSN_TemplateLiteral || following->type == JSN_TaggedTemplateExpression ||
         following->type == JSN_TSTypeLiteral || jsf_IsBlockComment(h->comment))) {
        jsf_AddLeading(h->p, following, h->comment);
        return true;
    }
    return false;
}

static bool SwitchDefaultCase(Handlers *h) {
    JsNode *enclosing = h->enclosing, *following = h->following;
    if (!enclosing || enclosing->type != JSN_SwitchCase || jn_test(enclosing) || !following ||
        jn_consequent_list(enclosing).count == 0 || following != jn_consequent_list(enclosing).items[0]) {
        return false;
    }
    if (following->type == JSN_BlockStatement && jsf_IsLineComment(h->comment)) {
        AddBlockStatementFirstComment(h, following);
    } else {
        jsf_AddDangling(h->p, enclosing, h->comment);
    }
    return true;
}

static bool LastBinaryOperatorOperand(Handlers *h) {
    JsNode *enclosing = h->enclosing, *preceding = h->preceding;
    if (!h->following && jsf_Is(enclosing, JSN_UnaryExpression) &&
        (jsf_Is(preceding, JSN_LogicalExpression) || jsf_Is(preceding, JSN_BinaryExpression))) {
        if (jsf_HasNewlineInRange(h->p, jn_argument(enclosing)->start, jn_right(preceding)->start) &&
            IsSingleLineComment(h) && !jsf_HasNewlineInRange(h->p, jn_right(preceding)->start, h->comment->start)) {
            jsf_AddTrailing(h->p, jn_right(preceding), h->comment);
            return true;
        }
    }
    return false;
}

static Handlers MakeHandlers(JsfPrinter *pr, JsfComment *c, JsNode *ast, bool is_last) {
    Handlers h = {pr, c, c->preceding, c->enclosing, c->following, ast, is_last};
    return h;
}

bool jsf_HandleOwnLine(JsfPrinter *pr, JsfComment *c, JsNode *ast, bool is_last) {
    Handlers hh = MakeHandlers(pr, c, ast, is_last);
    Handlers *h = &hh;
    return IgnoreComments(h) || ConditionalExpression(h) || LastFunctionArg(h) || MemberExpression(h) ||
           IfStatement(h) || While(h) || TryStatement(h) || ClassComments(h) || ForComments(h) ||
           UnionTypeComments(h) || OnlyComments(h) || ModuleSpecifiers(h) || AssignmentPattern(h) ||
           MethodNameComments(h) || LabeledStatement(h) || BreakAndContinue(h) ||
           CommentsInDestructuringPattern(h) || TSMappedTypeComments(h);
}

bool jsf_HandleEndOfLine(JsfPrinter *pr, JsfComment *c, JsNode *ast, bool is_last) {
    Handlers hh = MakeHandlers(pr, c, ast, is_last);
    Handlers *h = &hh;
    return ClosureTypeCast(h) || LastFunctionArg(h) || ConditionalExpression(h) || ModuleSpecifiers(h) ||
           IfStatement(h) || While(h) || TryStatement(h) || ClassComments(h) || LabeledStatement(h) ||
           CallExpression(h) || PropertyComments(h) || OnlyComments(h) || VariableDeclarator(h) ||
           BreakAndContinue(h) || SwitchDefaultCase(h) || LastUnionElementInExpression(h) ||
           LastBinaryOperatorOperand(h) || TSMappedTypeComments(h);
}

bool jsf_HandleRemaining(JsfPrinter *pr, JsfComment *c, JsNode *ast, bool is_last) {
    Handlers hh = MakeHandlers(pr, c, ast, is_last);
    Handlers *h = &hh;
    return IgnoreComments(h) || IfStatement(h) || While(h) || ObjectPropertyAssignment(h) ||
           CommentInEmptyParens(h) || MethodNameComments(h) || OnlyComments(h) || CommentAfterArrowParams(h) ||
           FunctionNameComments(h) || BreakAndContinue(h) || TSFunctionTrailingComments(h);
}

// ---------------------------------------------------------------- print.js

static StrView TrimEndJs(StrView s) {
    const StrView t = jsf_TrimJs(s);
    if (t.len == 0) return sv_sub(s, 0, 0);
    return sv_sub(s, 0, (size_t)(t.ptr - s.ptr) + t.len);
}
static StrView TrimStartJs2(StrView s) {
    const StrView t = jsf_TrimJs(s);
    if (t.len == 0) return sv_tail(s, s.len);
    return sv_tail(s, (size_t)(t.ptr - s.ptr));
}

JsfDoc *jsf_PrintComment(JsfPrinter *pr, JsfComment *c) {
    c->printed = true;
    if (jsf_IsLineComment(c)) return jsf_Sv(pr, TrimEndJs(sv_sub(pr->text, c->start, c->end - c->start)));
    if (jsf_IsIndentableBlockComment(c)) {
        // value.split("\n")
        ARRAY(StrView) lines = ARRAY_INIT;
        StrView v = c->value;
        while (true) {
            const size_t nl = sv_find_char(v, '\n', 0);
            array_push(&lines, sv_sub(v, 0, nl));
            if (nl == SV_NPOS) break;
            v = sv_tail(v, nl + 1);
        }
        JsfParts ps = {NULL, 0, 0};
        for (size_t i = 0; i < lines.len; i++) {
            if (i == 0) {
                jdoc_push(pr->a, &ps, jsf_Sv(pr, TrimEndJs(lines.items[i])));
            } else {
                const StrView t = i + 1 < lines.len ? jsf_TrimJs(lines.items[i]) : TrimStartJs2(lines.items[i]);
                jdoc_push(pr->a, &ps, jdoc_own(pr->a, jsf_cat(pr, 2, SV_LIT(" "), t)));
            }
        }
        array_free(&lines);
        return jdoc_cat(pr->a, 3, jsf_S(pr, "/*"), jdoc_join(pr->a, pr->a->hardline, &ps), jsf_S(pr, "*/"));
    }
    return jdoc_cat(pr->a, 3, jsf_S(pr, "/*"), jdoc_replace_end_of_line(pr->a, c->value), jsf_S(pr, "*/"));
}

JsfDoc *jsf_PrintLeadingComment(JsfPrinter *pr, JsfComment *c) {
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_PrintComment(pr, c));
    if (jsf_IsBlockComment(c)) {
        jdoc_push(pr->a, &parts,
                  jsf_HasNewline(pr, c->end, false)
                      ? (jsf_HasNewline(pr, c->start, true) ? pr->a->hardline : pr->a->line)
                      : jsf_S(pr, " "));
    } else {
        jdoc_push(pr->a, &parts, pr->a->hardline);
    }
    const int64_t index = jsf_SkipNewline(pr, jsf_SkipSpaces(pr, c->end, false), false);
    if (index != JSF_NO_INDEX && jsf_HasNewline(pr, index, false)) jdoc_push(pr->a, &parts, pr->a->hardline);
    return jdoc_cat_parts(pr->a, &parts);
}

JsfTrailingPrinted jsf_PrintTrailingComment(JsfPrinter *pr, JsfComment *c, const JsfTrailingPrinted *prev) {
    JsfDoc *printed = jsf_PrintComment(pr, c);
    const bool is_block = jsf_IsBlockComment(c);
    JsfTrailingPrinted out;
    if ((prev && prev->has_line_suffix && !prev->is_block) || jsf_HasNewline(pr, c->start, true)) {
        const bool line_before_empty = jsf_IsPreviousLineEmpty(pr, c->start);
        out.doc = jdoc_line_suffix(
            pr->a, jdoc_cat(pr->a, 3, pr->a->hardline, line_before_empty ? pr->a->hardline : NULL, printed));
        out.is_block = is_block;
        out.has_line_suffix = true;
        return out;
    }
    if (!is_block || (prev && prev->has_line_suffix)) {
        JsfDoc *sp = jsf_S(pr, " ");
        out.doc = jdoc_cat(pr->a, 2, jdoc_line_suffix(pr->a, jdoc_cat(pr->a, 2, sp, printed)), pr->a->break_parent);
        out.is_block = is_block;
        out.has_line_suffix = true;
        return out;
    }
    JsfDoc *sp = jsf_S(pr, " ");
    out.doc = jdoc_cat(pr->a, 2, sp, printed);
    out.is_block = is_block;
    out.has_line_suffix = false;
    return out;
}

JsfDoc *jsf_PrintDanglingComments(JsfPrinter *pr, bool indent, JsfCommentPred filter, void *ctx, JsfKey marker) {
    JsfComments *cs = jsf_CommentsOf(pr, jsf_node(pr));
    if (!cs || cs->len == 0) return NULL;
    JsfParts parts = {NULL, 0, 0};
    for (size_t i = 0; i < cs->len; i++) {
        JsfComment *c = cs->items[i];
        if (c->leading || c->trailing || c->marker != (uint8_t)marker || (filter && !filter(c, ctx))) continue;
        jdoc_push(pr->a, &parts, jsf_PrintComment(pr, c));
    }
    if (parts.len == 0) return NULL;
    JsfDoc *doc = jdoc_join(pr->a, pr->a->hardline, &parts);
    return indent ? jdoc_indent(pr->a, jdoc_cat(pr->a, 2, pr->a->hardline, doc)) : doc;
}

JsfSeparate jsf_PrintCommentsSeparately(JsfPrinter *pr) {
    JsfSeparate out = {NULL, NULL, false};
    JsfComments *cs = jsf_CommentsOf(pr, jsf_node(pr));
    if (!cs) return out;
    JsfParts leading = {NULL, 0, 0}, trailing = {NULL, 0, 0};
    JsfTrailingPrinted prev = {NULL, false, false};
    bool have_prev = false;
    bool any = false;
    for (size_t i = 0; i < cs->len; i++) {
        JsfComment *c = cs->items[i];
        if (c->ignored) continue;
        any = true;
        if (c->leading) {
            jdoc_push(pr->a, &leading, jsf_PrintLeadingComment(pr, c));
        } else if (c->trailing) {
            prev = jsf_PrintTrailingComment(pr, c, have_prev ? &prev : NULL);
            have_prev = true;
            jdoc_push(pr->a, &trailing, prev.doc);
        }
    }
    if (!any) return out;
    out.any = true;
    out.leading = jdoc_cat_parts(pr->a, &leading);
    out.trailing = jdoc_cat_parts(pr->a, &trailing);
    return out;
}

JsfDoc *jsf_PrintComments(JsfPrinter *pr, JsfDoc *doc) {
    JsfSeparate s = jsf_PrintCommentsSeparately(pr);
    if (!s.any) return doc;
    if (doc && doc->kind == JSF_DOC_LABEL) {
        return jdoc_label(pr->a, doc->label, jdoc_cat(pr->a, 3, s.leading, doc->contents, s.trailing));
    }
    return jdoc_cat(pr->a, 3, s.leading, doc, s.trailing);
}

const JsfComment *jsf_UnprintedComment(const JsfPrinter *pr) {
    for (size_t i = 0; i < pr->all_comments.len; i++) {
        const JsfComment *c = pr->all_comments.items[i];
        if (!c->printed && !c->ignored) return c;
    }
    return NULL;
}

JsfDoc *jsf_PrintIgnored(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    for (size_t i = 0; i < pr->all_comments.len; i++) {
        JsfComment *c = pr->all_comments.items[i];
        if (c->start >= n->start && c->end <= n->end) c->ignored = true;
    }
    return jsf_Sv(pr, sv_sub(pr->text, n->start, n->end - n->start));
}
