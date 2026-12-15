#include "cpp_parse_scan.h"

static CppScanToken token_at(CppScanSource source, size_t index) {
    if (!source.count) return (CppScanToken){.kind = CPP_LEX_END};
    return source.at(source.context, index < source.count ? index : source.count - 1);
}

static const char *const declaration_keywords[] = {
    "class",         "struct",   "union",        "enum",     "typedef",       "static",        "extern",
    "static_assert", "inline",   "virtual",      "explicit", "constexpr",     "consteval",     "constinit",
    "mutable",       "register", "thread_local", "friend",   "template",      "typename",      "using",
    "namespace",     "const",    "volatile",     "signed",   "unsigned",      "void",          "bool",
    "char",          "char8_t",  "char16_t",     "char32_t", "wchar_t",       "short",         "int",
    "long",          "float",    "double",       "auto",     "__extension__", "__attribute__", "__restrict",
    "__restrict__",  "__inline", "__inline__",   "__int64",  "__declspec",    "__signed__",
};

static const char *const standard_templates[] = {
    "vector",
    "map",
    "set",
    "unordered_map",
    "unordered_set",
    "multimap",
    "multiset",
    "deque",
    "list",
    "forward_list",
    "array",
    "pair",
    "tuple",
    "optional",
    "variant",
    "span",
    "queue",
    "stack",
    "priority_queue",
    "basic_string",
    "basic_string_view",
    "unique_ptr",
    "shared_ptr",
    "weak_ptr",
    "function",
    "reference_wrapper",
    "initializer_list",
    "allocator",
    "atomic",
    "integral_constant",
    "bool_constant",
    "__bool_constant",
    "enable_if",
    "enable_if_t",
    "conditional",
    "conditional_t",
    "is_same",
    "is_same_v",
    "is_base_of",
    "is_convertible",
    "remove_reference",
    "remove_reference_t",
    "remove_cv",
    "decay",
    "decay_t",
    "common_type",
    "numeric_limits",
    "char_traits",
    "iterator_traits",
    "allocator_traits",
    "hash",
    "less",
    "greater",
    "equal_to",
    "plus",
    "minus",
    "tuple_element",
    "tuple_size",
    "make_index_sequence",
    "index_sequence",
    "integer_sequence",
    "type_identity",
    "void_t",
    "invoke_result",
    "invoke_result_t",
    "is_invocable",
    "is_invocable_v",
    "result_of",
    "add_pointer",
    "underlying_type",
    "underlying_type_t",
    "make_signed",
    "make_unsigned",
    "aligned_storage",
    "complex",
    "valarray",
    "bitset",
    "chrono",
    "duration",
    "time_point",
    "ratio",
    "unique_lock",
    "lock_guard",
    "scoped_lock",
    "future",
    "promise",
    "packaged_task",
    "expected",
    "monostate",
};

static bool cpp_scan_declaration_keyword(StrView word) {
    for (size_t i = 0; i < sizeof declaration_keywords / sizeof declaration_keywords[0]; i++) {
        if (sv_eq_cstr(word, declaration_keywords[i])) return true;
    }
    return false;
}

static bool strict_template_arguments(CppScanSource source, size_t start) {
    if (!sv_eq_cstr(token_at(source, start).text, "<")) return false;
    size_t k = start + 1;
    int angle = 1;
    int nest = 0;
    int budget = 2000;
    size_t close = 0;
    while (k < source.count && budget-- > 0) {
        const CppScanToken tok = token_at(source, k);
        if (tok.kind == CPP_LEX_END) break;
        if (tok.kind == CPP_LEX_OP) {
            if (sv_eq_cstr(tok.text, "(") || sv_eq_cstr(tok.text, "[") || sv_eq_cstr(tok.text, "{")) {
                nest++;
            } else if (sv_eq_cstr(tok.text, ")") || sv_eq_cstr(tok.text, "]") || sv_eq_cstr(tok.text, "}")) {
                if (nest == 0) return false;
                nest--;
            } else if (nest == 0) {
                if (sv_eq_cstr(tok.text, "||") || sv_eq_cstr(tok.text, "&&") || sv_eq_cstr(tok.text, "=") ||
                    sv_eq_cstr(tok.text, "?") || sv_eq_cstr(tok.text, ":") || sv_eq_cstr(tok.text, "==") ||
                    sv_eq_cstr(tok.text, "!=") || sv_eq_cstr(tok.text, "<=")) {
                    return false;
                }
                if (sv_eq_cstr(tok.text, "<")) {
                    angle++;
                } else if (sv_eq_cstr(tok.text, ">") || sv_eq_cstr(tok.text, ">>") || sv_eq_cstr(tok.text, ">=") ||
                           sv_eq_cstr(tok.text, ">>=")) {
                    angle -= sv_eq_cstr(tok.text, ">>") ? 2 : 1;
                    if (angle <= 0) {
                        close = k + 1;
                        break;
                    }
                } else if (sv_eq_cstr(tok.text, ";") || sv_eq_cstr(tok.text, "{")) {
                    return false;
                }
            }
        }
        k++;
    }
    if (close == 0) return false;
    const CppScanToken after = token_at(source, close);
    if (after.kind == CPP_LEX_IDENT || after.kind == CPP_LEX_KEYWORD) return true;
    if (after.kind != CPP_LEX_OP) return after.kind == CPP_LEX_END;
    static const char *const kAllowed[] = {"(", "{", "::", "*", "&", "&&", ",", ";", ")", "]", ">", ">>"};
    for (size_t i = 0; i < sizeof kAllowed / sizeof kAllowed[0]; i++) {
        if (sv_eq_cstr(after.text, kAllowed[i])) return true;
    }
    return false;
}

void cpp_scan_collect_templates(CppScanSource source, StrMap *names) {
    strmap_init(names, 1);
    for (size_t i = 0; i < sizeof standard_templates / sizeof standard_templates[0]; i++) {
        strmap_put(names, sv_from_cstr(standard_templates[i]), NULL);
    }
    for (size_t k = 0; k + 1 < source.count; k++) {
        const CppScanToken token = token_at(source, k);
        if (!sv_eq_cstr(token_at(source, k + 1).text, "<")) continue;
        if (token.kind == CPP_LEX_KEYWORD && sv_eq_cstr(token.text, "template")) {
            // Step over the parameter list, then take the last name
            // before whatever ends the declaration's introducer.
            size_t j = k + 2;
            int angle = 1;
            while (j < source.count && token_at(source, j).kind != CPP_LEX_END && angle > 0) {
                const StrView text = token_at(source, j).text;
                if (sv_eq_cstr(text, "<"))
                    angle++;
                else if (sv_eq_cstr(text, ">"))
                    angle--;
                else if (sv_eq_cstr(text, ">>"))
                    angle -= 2;
                j++;
            }
            StrView last = {0};
            int budget = 80;
            while (j < source.count && token_at(source, j).kind != CPP_LEX_END && budget-- > 0) {
                const StrView text = token_at(source, j).text;
                if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "{") || sv_eq_cstr(text, ";") || sv_eq_cstr(text, ":") ||
                    sv_eq_cstr(text, "="))
                    break;
                if (token_at(source, j).kind == CPP_LEX_IDENT) last = text;
                j++;
            }
            if (last.len) strmap_put(names, last, NULL);
            continue;
        }
        if (token.kind == CPP_LEX_IDENT && !strmap_has(names, token.text) && strict_template_arguments(source, k + 1)) {
            strmap_put(names, token.text, NULL);
        }
    }
}

size_t cpp_scan_template_arguments(CppScanSource source, const StrMap *names, size_t start, bool *leftover) {
    if (leftover != NULL) *leftover = false;
    if (!sv_eq_cstr(token_at(source, start).text, "<")) return 0;
    // A name this file uses as a template elsewhere is a template
    // here too, and its arguments may be any constant expression:
    // `__bool_constant<sizeof(T) == 1 && is_integral<T>::value>`.
    // For every other name the strict rules below apply, because
    // `a < b && c > d` has to stay a pair of comparisons.
    const CppScanToken previous = start ? token_at(source, start - 1) : (CppScanToken){0};
    const bool known_template = previous.kind == CPP_LEX_IDENT && strmap_has(names, previous.text);
    size_t k = start + 1;
    int angle = 1;
    int nest = 0;
    int budget = 4000;
    size_t close = 0;
    while (k < source.count && budget-- > 0) {
        const CppScanToken tok = token_at(source, k);
        if (tok.kind == CPP_LEX_END) break;
        if (tok.kind == CPP_LEX_OP) {
            if (sv_eq_cstr(tok.text, "(") || sv_eq_cstr(tok.text, "[") || sv_eq_cstr(tok.text, "{")) {
                nest++;
            } else if (sv_eq_cstr(tok.text, ")") || sv_eq_cstr(tok.text, "]") || sv_eq_cstr(tok.text, "}")) {
                if (nest == 0) return 0;  // the bracket closed outside us: not a template
                nest--;
            } else if (nest == 0) {
                // Operators that a template argument list cannot
                // contain at its top level, but a chain of
                // comparisons can: `a < b || c > d` is two
                // comparisons, and this is what says so.
                if (!known_template &&
                    (sv_eq_cstr(tok.text, "||") || sv_eq_cstr(tok.text, "?") || sv_eq_cstr(tok.text, "++") ||
                     sv_eq_cstr(tok.text, "--") || sv_eq_cstr(tok.text, ":"))) {
                    return 0;
                }
                if (sv_eq_cstr(tok.text, "=") || sv_eq_cstr(tok.text, "+=") || sv_eq_cstr(tok.text, "-=") ||
                    sv_eq_cstr(tok.text, "*=") || sv_eq_cstr(tok.text, "/=") || sv_eq_cstr(tok.text, "%=") ||
                    sv_eq_cstr(tok.text, "&=") || sv_eq_cstr(tok.text, "|=") || sv_eq_cstr(tok.text, "^=") ||
                    sv_eq_cstr(tok.text, "<<=")) {
                    return 0;
                }
                // `&&` is the hard one: `a < b && c > d` is two
                // comparisons, `tuple<_Args&&...>` is a template
                // argument. What follows it decides -- an rvalue
                // reference is always at the end of its argument.
                if (sv_eq_cstr(tok.text, "&&") && !known_template) {
                    const StrView next = token_at(source, k + 1).text;
                    if (!sv_eq_cstr(next, ">") && !sv_eq_cstr(next, ">>") && !sv_eq_cstr(next, ",") &&
                        !sv_eq_cstr(next, "..."))
                        return 0;
                }
                if (sv_eq_cstr(tok.text, "<")) {
                    angle++;
                } else if (sv_eq_cstr(tok.text, ">")) {
                    angle--;
                    if (angle == 0) {
                        close = k + 1;
                        break;
                    }
                } else if (sv_eq_cstr(tok.text, ">>")) {
                    // One `>>` can close two lists at once, or one
                    // and leave a `>` for the list outside this one
                    // (`template<class T, class = A<T>>`). Which it
                    // is, is what `leftover` tells the caller.
                    angle -= 2;
                    if (angle <= 0) {
                        if (leftover != NULL) *leftover = angle < 0;
                        close = k + 1;
                        break;
                    }
                } else if (sv_eq_cstr(tok.text, ">>=") || sv_eq_cstr(tok.text, ">=")) {
                    angle--;
                    if (angle <= 0) {
                        if (leftover != NULL) *leftover = true;
                        close = k + 1;
                        break;
                    }
                } else if (sv_eq_cstr(tok.text, ";") || sv_eq_cstr(tok.text, "{")) {
                    return 0;  // a statement ended inside: this was a comparison
                }
            }
        }
        k++;
    }
    if (close == 0) return 0;
    // What follows a template argument list is narrowly constrained:
    // a name, a call, a qualification, a declarator, or the end of
    // whatever it sits in. `month > 12)` fails here, which is the
    // second half of telling a comparison chain from a template.
    const CppScanToken after = token_at(source, close);
    if (after.kind == CPP_LEX_IDENT || after.kind == CPP_LEX_KEYWORD || after.kind == CPP_LEX_END) {
        return close;
    }
    if (after.kind == CPP_LEX_OP) {
        static const char *const kAllowed[] = {"(", "{", "::", "*",  "&",   "&&", ",", ";",
                                               ")", "]", ">",  ">>", "...", "->", "=", ":"};
        for (size_t i = 0; i < sizeof kAllowed / sizeof kAllowed[0]; i++) {
            if (sv_eq_cstr(after.text, kAllowed[i])) return close;
        }
    }
    return 0;
}

size_t cpp_scan_qualified_name(CppScanSource source, const StrMap *names, size_t start) {
    size_t k = start;
    if (sv_eq_cstr(token_at(source, k).text, "::")) k++;
    CppScanToken token = token_at(source, k);
    if (token.kind == CPP_LEX_KEYWORD && (sv_eq_cstr(token.text, "typename") || sv_eq_cstr(token.text, "template"))) {
        token = token_at(source, ++k);
    }
    if (sv_eq_cstr(token.text, "~")) token = token_at(source, ++k);
    if (token.kind != CPP_LEX_IDENT) return start;
    k++;
    for (;;) {
        token = token_at(source, k);
        if (sv_eq_cstr(token.text, "<")) {
            const size_t after = cpp_scan_template_arguments(source, names, k, NULL);
            if (!after) break;
            k = after;
            continue;
        }
        if (!sv_eq_cstr(token.text, "::")) break;
        const CppScanToken next = token_at(source, k + 1);
        const bool prefixed = sv_eq_cstr(next.text, "~") || sv_eq_cstr(next.text, "template");
        if (next.kind != CPP_LEX_IDENT && !prefixed && !sv_eq_cstr(next.text, "operator")) break;
        k += 2;
        if (prefixed) {
            if (token_at(source, k).kind != CPP_LEX_IDENT) return k;
            k++;
        }
    }
    return k;
}

int cpp_scan_binary_precedence(StrView op) {
    if (sv_eq_cstr(op, "||")) return 4;
    if (sv_eq_cstr(op, "&&")) return 5;
    if (sv_eq_cstr(op, "|")) return 6;
    if (sv_eq_cstr(op, "^")) return 7;
    if (sv_eq_cstr(op, "&")) return 8;
    if (sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=")) return 9;
    if (sv_eq_cstr(op, "<=>")) return 10;
    if (sv_eq_cstr(op, "<") || sv_eq_cstr(op, ">") || sv_eq_cstr(op, "<=") || sv_eq_cstr(op, ">=")) return 11;
    if (sv_eq_cstr(op, "<<") || sv_eq_cstr(op, ">>")) return 12;
    if (sv_eq_cstr(op, "+") || sv_eq_cstr(op, "-")) return 13;
    if (sv_eq_cstr(op, "*") || sv_eq_cstr(op, "/") || sv_eq_cstr(op, "%")) return 14;
    if (sv_eq_cstr(op, ".*") || sv_eq_cstr(op, "->*")) return 15;
    return 0;
}

bool cpp_scan_assignment_op(StrView op) {
    return sv_eq_cstr(op, "=") || sv_eq_cstr(op, "+=") || sv_eq_cstr(op, "-=") || sv_eq_cstr(op, "*=") ||
           sv_eq_cstr(op, "/=") || sv_eq_cstr(op, "%=") || sv_eq_cstr(op, "&=") || sv_eq_cstr(op, "|=") ||
           sv_eq_cstr(op, "^=") || sv_eq_cstr(op, "<<=") || sv_eq_cstr(op, ">>=");
}

Str cpp_scan_spell(CppScanSource source, size_t from, size_t to) {
    Str out = {0};
    for (size_t i = from; i < to && i < source.count; i++) {
        const CppScanToken token = token_at(source, i);
        if (token.kind == CPP_LEX_END) break;
        if (out.len && token.space_before) str_push(&out, ' ');
        str_append(&out, token.text);
    }
    return out;
}

static bool spelling(CppScanToken token, const char *text) { return sv_eq_cstr(token.text, text); }

// Find the first unmatched ')', counting parenthesized groups along the way.
static size_t outer_paren(CppScanSource source, size_t index, size_t limit) {
    size_t depth = 0;
    for (; index < limit; index++) {
        const CppScanToken token = token_at(source, index);
        if (token.kind == CPP_LEX_END) break;
        if (spelling(token, "(")) depth++;
        if (spelling(token, ")")) {
            if (!depth) break;
            depth--;
        }
    }
    return index;
}

bool cpp_scan_declaration_ahead(CppScanSource source, const StrMap *names, size_t start) {
    const CppScanToken first = token_at(source, start);
    if (first.kind == CPP_LEX_KEYWORD) {
        if (spelling(first, "decltype") || spelling(first, "__typeof__") || spelling(first, "__decltype")) {
            size_t index = start + 1;
            if (spelling(token_at(source, index), "(")) index = outer_paren(source, index + 1, source.count) + 1;
            const CppScanToken after = token_at(source, index);
            return after.kind == CPP_LEX_IDENT || spelling(after, "*") || spelling(after, "&");
        }
        return cpp_scan_declaration_keyword(first.text);
    }
    if (first.kind != CPP_LEX_IDENT && !spelling(first, "::")) return false;
    size_t index = cpp_scan_qualified_name(source, names, start);
    if (index == start) return false;
    bool saw_pointer = false;
    CppScanToken token = token_at(source, index);
    while (token.kind == CPP_LEX_OP || token.kind == CPP_LEX_KEYWORD) {
        if (spelling(token, "*") || spelling(token, "&") || spelling(token, "&&"))
            saw_pointer = true;
        else if (!spelling(token, "const") && !spelling(token, "volatile") && !spelling(token, "__restrict") &&
                 !spelling(token, "__restrict__"))
            break;
        token = token_at(source, ++index);
    }
    if (token.kind == CPP_LEX_IDENT) return true;
    // The declaration interpretation wins for a parenthesized name after a pointer.
    return saw_pointer && spelling(token, "(") && token_at(source, index + 1).kind == CPP_LEX_IDENT &&
           spelling(token_at(source, index + 2), ")");
}

static bool literal(CppScanToken token) {
    return token.kind == CPP_LEX_NUMBER || token.kind == CPP_LEX_STRING || token.kind == CPP_LEX_CHAR ||
           (token.kind == CPP_LEX_KEYWORD && (spelling(token, "true") || spelling(token, "false") ||
                                              spelling(token, "nullptr") || spelling(token, "this")));
}

static bool expression_start(CppScanToken token) {
    if (token.kind == CPP_LEX_IDENT || literal(token)) return true;
    if (token.kind == CPP_LEX_KEYWORD) {
        return spelling(token, "sizeof") || spelling(token, "new") || spelling(token, "static_cast") ||
               spelling(token, "reinterpret_cast") || spelling(token, "const_cast");
    }
    return token.kind == CPP_LEX_OP &&
           (spelling(token, "(") || spelling(token, "-") || spelling(token, "*") || spelling(token, "&") ||
            spelling(token, "!") || spelling(token, "~") || spelling(token, "+") || spelling(token, "{") ||
            spelling(token, "++") || spelling(token, "--"));
}

bool cpp_scan_cast_ahead(CppScanSource source, const StrMap *names, size_t start) {
    size_t index = start + 1;
    const CppScanToken first = token_at(source, index);
    if (first.kind == CPP_LEX_IDENT || spelling(first, "::")) {
        const size_t after = cpp_scan_qualified_name(source, names, index);
        if (after == index) return false;
        index = after;
        bool saw_pointer = false;
        CppScanToken token = token_at(source, index);
        while (spelling(token, "*") || spelling(token, "&") || spelling(token, "const") ||
               spelling(token, "volatile")) {
            saw_pointer |= !spelling(token, "const");
            token = token_at(source, ++index);
        }
        if (!spelling(token, ")")) return false;
        if (!saw_pointer) {
            // An identifier, literal, or unary-only operator cannot follow a grouped expression.
            const CppScanToken next = token_at(source, index + 1);
            const bool unary = next.kind == CPP_LEX_OP && (spelling(next, "~") || spelling(next, "!"));
            if (next.kind != CPP_LEX_IDENT && !literal(next) && !unary) return false;
        }
    } else if (first.kind != CPP_LEX_KEYWORD || !(cpp_lex_fundamental_type(first.text) || spelling(first, "const") ||
                                                  spelling(first, "struct") || spelling(first, "typename"))) {
        return false;
    }
    return expression_start(token_at(source, outer_paren(source, index, source.count) + 1));
}

bool cpp_scan_lambda_ahead(CppScanSource source, size_t start) {
    if (spelling(token_at(source, start + 1), "[")) return false;  // attribute
    size_t depth = 0;
    for (size_t i = start; i < source.count; i++) {
        const CppScanToken token = token_at(source, i);
        if (token.kind == CPP_LEX_END || spelling(token, ";")) break;
        if (spelling(token, "[")) depth++;
        if (spelling(token, "]") && --depth == 0) {
            const CppScanToken after = token_at(source, i + 1);
            return after.kind == CPP_LEX_KEYWORD || spelling(after, "(") || spelling(after, "{") ||
                   spelling(after, "<") || spelling(after, "->");
        }
    }
    return false;
}

size_t cpp_scan_skip_balanced(CppScanSource source, size_t start) {
    int depth = 0;
    for (size_t i = start; i < source.count; i++) {
        const CppScanToken token = token_at(source, i);
        if (token.kind == CPP_LEX_END) return i;
        if (token.kind != CPP_LEX_OP) continue;
        if (spelling(token, "(") || spelling(token, "[") || spelling(token, "{")) depth++;
        if ((spelling(token, ")") || spelling(token, "]") || spelling(token, "}")) && --depth == 0) return i + 1;
    }
    return source.count;
}

size_t cpp_scan_skip_declaration(CppScanSource source, size_t start) {
    size_t depth = 0;
    for (size_t i = start; i < source.count; i++) {
        const CppScanToken token = token_at(source, i);
        if (token.kind == CPP_LEX_END) return i;
        if (token.kind != CPP_LEX_OP) continue;
        if (spelling(token, "(") || spelling(token, "[") || spelling(token, "{")) {
            depth++;
        } else if (spelling(token, ")") || spelling(token, "]")) {
            if (depth) depth--;
        } else if (spelling(token, "}")) {
            if (!depth) return i;  // left for the enclosing body's loop
            if (--depth == 0) return i + 1;
        } else if (spelling(token, ";") && !depth) {
            return i + 1;
        }
    }
    return source.count;
}

static bool opening(CppScanToken token) { return spelling(token, "(") || spelling(token, "[") || spelling(token, "{"); }

static bool closing(CppScanToken token) { return spelling(token, ")") || spelling(token, "]") || spelling(token, "}"); }

static bool parameter_modifier(CppScanToken token) {
    return spelling(token, "*") || spelling(token, "&") || spelling(token, "&&") || spelling(token, "...") ||
           spelling(token, "const") || spelling(token, "volatile") || spelling(token, "__restrict") ||
           spelling(token, "__restrict__");
}

// A default argument does not help distinguish an initializer from a parameter list.
static size_t before_default(CppScanSource source, size_t from, size_t to) {
    int depth = 0;
    for (size_t i = from; i < to; i++) {
        const CppScanToken token = token_at(source, i);
        if (token.kind != CPP_LEX_OP) continue;
        if (opening(token)) depth++;
        if (closing(token)) depth--;
        if (!depth && spelling(token, "=")) return i;
    }
    return to;
}

static bool function_pointer_parameter(CppScanSource source, size_t start, size_t limit) {
    if (!spelling(token_at(source, start), "(")) return false;
    const CppScanToken inner = token_at(source, start + 1);
    if (spelling(inner, "*") || spelling(inner, "&")) {
        // A second parameter list or an array bound distinguishes this from a call such as move(*this).
        const size_t after = outer_paren(source, start + 1, limit) + 1;
        return after < limit && (spelling(token_at(source, after), "(") || spelling(token_at(source, after), "["));
    }
    if (inner.kind != CPP_LEX_IDENT) return false;
    size_t probe = start + 1;
    while (probe < limit) {
        const CppScanToken part = token_at(source, probe);
        if (part.kind != CPP_LEX_IDENT && !spelling(part, "::")) break;
        probe++;
    }
    return probe < limit && spelling(token_at(source, probe), "*") && spelling(token_at(source, probe - 1), "::");
}

static bool expression_argument(CppScanSource source, const StrMap *names, size_t from, size_t to) {
    const size_t limit = before_default(source, from, to);
    if (from >= limit) return false;
    const CppScanToken first = token_at(source, from);
    if (literal(first)) return true;
    if (first.kind == CPP_LEX_KEYWORD) {
        return spelling(first, "new") || spelling(first, "sizeof") || spelling(first, "static_cast") ||
               spelling(first, "dynamic_cast") || spelling(first, "const_cast") ||
               spelling(first, "reinterpret_cast") || spelling(first, "delete") || spelling(first, "throw") ||
               spelling(first, "alignof");
    }
    if (first.kind == CPP_LEX_OP) {
        return spelling(first, "-") || spelling(first, "+") || spelling(first, "!") || spelling(first, "~") ||
               spelling(first, "*") || spelling(first, "&");
    }

    size_t index = cpp_scan_qualified_name(source, names, from);
    while (index < limit) {
        const CppScanToken token = token_at(source, index);
        if (parameter_modifier(token)) {
            index++;
        } else if (token.kind == CPP_LEX_IDENT && spelling(token_at(source, index + 1), "::") &&
                   spelling(token_at(source, index + 2), "*")) {
            index += 3;
        } else {
            break;
        }
    }
    if (index >= limit || function_pointer_parameter(source, index, limit)) return false;

    size_t tail = index;
    while (tail < limit && token_at(source, tail).kind == CPP_LEX_IDENT) tail++;
    if (tail == index) return true;
    if (tail >= limit) return false;
    const CppScanToken after = token_at(source, tail);
    return !spelling(after, "[") && !spelling(after, "(") && !spelling(after, "__attribute__") &&
           !spelling(after, "__attribute");
}

bool cpp_scan_constructor_arguments(CppScanSource source, const StrMap *names, size_t start) {
    size_t index = start + 1, argument = index;
    int depth = 1;
    while (index < source.count) {
        const CppScanToken token = token_at(source, index);
        if (token.kind == CPP_LEX_END) break;
        if (token.kind == CPP_LEX_OP) {
            if (spelling(token, "<")) {
                const size_t end = cpp_scan_template_arguments(source, names, index, NULL);
                if (end) {
                    index = end;
                    continue;
                }
            }
            if (opening(token)) depth++;
            if (closing(token) && --depth == 0) break;
            if (depth == 1 && spelling(token, ",")) {
                if (expression_argument(source, names, argument, index)) return true;
                argument = index + 1;
            }
        }
        index++;
    }
    return expression_argument(source, names, argument, index);
}

bool cpp_scan_range_for(CppScanSource source, size_t start) {
    size_t depth = 0, conditional = 0;
    for (size_t i = start; i < source.count; i++) {
        const CppScanToken token = token_at(source, i);
        if (token.kind == CPP_LEX_END) break;
        if (token.kind != CPP_LEX_OP) continue;
        if (opening(token)) depth++;
        if (closing(token)) {
            if (!depth) break;
            depth--;
        }
        if (depth) continue;
        if (spelling(token, ";")) break;
        if (spelling(token, "?")) conditional++;
        if (spelling(token, ":")) {
            if (!conditional) return true;
            conditional--;
        }
    }
    return false;
}

CppScanTemplateClose cpp_scan_template_close(CppScanToken *token, CppPos *start) {
    if (token->kind != CPP_LEX_OP) return CPP_SCAN_NO_CLOSE;
    if (spelling(*token, ">")) return CPP_SCAN_CONSUME_CLOSE;
    if (!spelling(*token, ">>") && !spelling(*token, ">=") && !spelling(*token, ">>=")) return CPP_SCAN_NO_CLOSE;
    token->text.ptr++;
    token->text.len--;
    token->space_before = false;
    start->col++;
    return CPP_SCAN_SPLIT_CLOSE;
}

bool cpp_scan_macro_name(StrView name) {
    bool uppercase = false;
    for (size_t i = 0; i < name.len; i++) {
        if (name.ptr[i] >= 'a' && name.ptr[i] <= 'z') return false;
        if (name.ptr[i] >= 'A' && name.ptr[i] <= 'Z') uppercase = true;
    }
    return uppercase && name.len > 1;
}

size_t cpp_scan_macro_end(CppScanSource source, size_t start) {
    if (token_at(source, start).kind == CPP_LEX_END) return start;
    const size_t following = start + 1;
    const CppScanToken token = token_at(source, following);
    if (token.kind != CPP_LEX_OP || !spelling(token, "(")) return following;
    return cpp_scan_skip_balanced(source, following);
}

static bool macro_leading_keyword(StrView text, bool shouted) {
    static const char *const independent[] = {
        "if",   "for",  "while",   "switch",   "do",        "return", "try",
        "case", "goto", "typedef", "template", "namespace", "using",  "static_assert",
    };
    static const char *const declaration[] = {
        "class",  "struct",  "enum",     "union",     "public", "private", "protected", "static",
        "inline", "virtual", "explicit", "constexpr", "extern", "friend",  "typename",  "const",
    };
    for (size_t i = 0; i < sizeof independent / sizeof independent[0]; i++) {
        if (sv_eq_cstr(text, independent[i])) return true;
    }
    if (!shouted) return false;
    if (cpp_lex_fundamental_type(text)) return true;
    for (size_t i = 0; i < sizeof declaration / sizeof declaration[0]; i++) {
        if (sv_eq_cstr(text, declaration[i])) return true;
    }
    return false;
}

bool cpp_scan_standalone_macro(CppScanSource source, size_t start) {
    const CppScanToken token = token_at(source, start);
    if (token.kind != CPP_LEX_IDENT) return false;
    const bool shouted = cpp_scan_macro_name(token.text);
    if (!shouted && !sv_starts_with(token.text, SV_LIT("__"))) return false;
    size_t i = start + 1;
    if (spelling(token_at(source, i), "(")) i = outer_paren(source, i + 1, source.count) + 1;
    const CppScanToken after = token_at(source, i);
    if (after.kind == CPP_LEX_END) return shouted;
    if (after.kind == CPP_LEX_IDENT) {
        const bool next_shouted = cpp_scan_macro_name(after.text);
        if (shouted && next_shouted) return true;
        return (next_shouted || sv_starts_with(after.text, SV_LIT("__"))) && spelling(token_at(source, i + 1), "(");
    }
    if (after.kind == CPP_LEX_KEYWORD) return macro_leading_keyword(after.text, shouted);
    return shouted && (spelling(after, "}") || spelling(after, "#"));
}
