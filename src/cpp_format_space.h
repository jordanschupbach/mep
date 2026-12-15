#ifndef MEP_CPP_FORMAT_SPACE_H
#define MEP_CPP_FORMAT_SPACE_H

#include "cpp_format_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

// What a `(`/`[`/`{` is *for*. Only the distinctions the spacing table and the
// line splitter actually act on exist here; everything else is Group/Init.
enum {
    CPP_FMT_CTX_NONE = 0,
    CPP_FMT_PAREN_CONTROL,  // the ( of if/while/for/switch -- gets a space before
    CPP_FMT_PAREN_CATCH,    // the ( of catch: spaced like a control one, but it
                    // always declares, so `catch (E &e)` gets the `&` right
    CPP_FMT_PAREN_CALL,     // foo(...), sizeof(...), a declarator's parameter list
    CPP_FMT_PAREN_DECL,     // a parameter list we are confident is a declarator's
    CPP_FMT_PAREN_GROUP,    // (a + b)
    CPP_FMT_PAREN_CAST,     // (int)x -- no space after the )
    CPP_FMT_PAREN_FN_PTR,    // the ( of `GType (*fn)(...)` -- a declarator, spaced
    CPP_FMT_BRACKET_SUB,    // a[i]
    CPP_FMT_BRACKET_LAMBDA, // the [...] of a lambda
    CPP_FMT_BRACKET_ATTR,   // the [[ of an attribute
    CPP_FMT_BRACE_BLOCK,    // a compound statement, class/enum/namespace body, ...
    CPP_FMT_BRACE_INIT,     // a braced-init-list
    CPP_FMT_COLON_LABEL,    // the : of case/default/public/a goto label
    CPP_FMT_COLON_TERNARY,  // the : of a ?:
    CPP_FMT_COLON_CTOR_INIT, // the : introducing a member initializer list
    CPP_FMT_COLON_BASE      // the : introducing a base-class list
};

typedef struct CppFmtAnnotations {
    // Annotations, all filled by Annotate() and all *cosmetic*: guessing any
    // of them wrong changes spacing, never the token stream (see cpp_format.h).
    bool unary;     // prefix operator, binds to what follows
    bool postfix;   // ++/-- applied to what precedes
    bool pointer;   // */&/&& used as a declarator: `int *p`
    bool tmpl_open;
    bool tmpl_close;
    bool op_name;   // part of an `operator@` name
    unsigned char ctx;
    size_t match;   // bracket partner, both directions

    // Escape hatches the spacing table consults first. The only place in C++
    // where whitespace between two tokens is *semantic* rather than cosmetic
    // is a `#define`'s macro name and the `(` after it -- `#define X(a)` is a
    // function-like macro and `#define X (a)` is an object-like one -- and
    // the re-lex-and-compare check cannot see the difference, because the
    // token stream is identical. So that one case is pinned here from the
    // original source instead of being re-derived.
    bool no_space_before;
    bool force_space_before;

    // For a `{` with ctx CPP_FMT_BRACE_BLOCK: what kind of thing it opens, which is
    // all the line builder needs to know to indent case labels, leave
    // namespace bodies alone and keep `} while (...)` on one line.
    unsigned char brace_head;  // 1 switch, 2 class, 3 namespace, 4 do, 5 enum
} CppFmtAnnotations;

typedef struct CppFmtSpacingToken {
    CppFmtTokenKind kind;
    StrView text;
    bool pp, pp_lead;
    const CppFmtAnnotations *style;
} CppFmtSpacingToken;

int cpp_fmt_width(StrView text);
/** @brief Layout precedence for binary operators, or -1 when the token is not a split point. */
int cpp_fmt_operator_class(CppFmtSpacingToken token);
/** @brief Returns an owned block comment, aligning conventional single-star continuations. */
Str cpp_fmt_reindent_comment(StrView text, int indent);
/** @brief Number of spaces between adjacent tokens on one output line. */
int cpp_fmt_spacing(CppFmtSpacingToken a, CppFmtSpacingToken b, int trailing_comment_gap);

#ifdef __cplusplus
}
#endif
#endif
