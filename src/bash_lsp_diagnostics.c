// mep-bash-lsp's diagnostics: bash's own syntax errors (bash_parse.h,
// which agrees with `bash -n`), then a set of checks for code that runs
// but does something other than what it says. Each check is written to
// stay quiet on the idiomatic forms of what it looks for; the codes and
// what each one means are listed in help/bash-lsp.org.
#include "bash_lsp.h"
#include "bash_parse_lex.h"
#include "base/sort.h"
#include <string.h>

typedef enum { WORD_ARGUMENT, WORD_FOR_ITEM, WORD_REDIRECT, WORD_NO_SPLIT } WordContext;
typedef struct {
    BashIndex *ix;
    Arena *arena;
    BashDiagnostics out;
    int bashisms, in_funsub;
} Linter;

static void lint_add(Linter *lint, BashRange range, BashLspSeverity severity, const char *code, StrView message) {
    BashLspDiagnostic d = {range, severity, sv_from_cstr(code), message};
    arena_push(lint->arena, &lint->out, d);
}
static StrView command_name(const BashCommand *c) {
    StrView name = {0};
    if (c->kind == BASH_CMD_SIMPLE && c->words.len) bash_plain_word(&c->words.items[0], &name);
    return name;
}
static bool has_command_sub(BashWordParts parts) {
    for (size_t i = 0; i < parts.len; i++)
        if (parts.items[i].kind == BASH_PART_COMMAND_SUB) return true;
    return false;
}
static size_t non_equal(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (s.ptr[i] != '=') return i;
    return SV_NPOS;
}
static StrView decimal(Arena *a, int n) {
    Str s = str_printf("%d", n);
    return indexed_take(a, &s);
}
static int exit_status(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++)
        n = n * 10 + s.ptr[i] - '0';
    return n;
}
static void lint_bashism(Linter *lint, const BashRange r, const StrView what);
static void lint_lists(Linter *lint, const BashList *list, const BashCommand *fn, bool condition);
static void lint_unreachable(Linter *lint, const BashList *list);
static void lint_command(Linter *lint, const BashCommand *c, const BashCommand *fn, bool checked);
static void lint_simple(Linter *lint, const BashCommand *c, const BashCommand *fn, bool checked);
static void lint_declaration(Linter *lint, const BashCommand *c, const StrView name);
static void lint_read(Linter *lint, const BashCommand *c);
static void lint_redirect(Linter *lint, const BashRedirect *r, const BashCommand *fn);
static void lint_cond(Linter *lint, const BashCommand *c, const BashCommand *fn);
static void lint_arith(Linter *lint, const BashArith *a, const BashCommand *fn);
static void lint_for_in_ls(Linter *lint, const BashWord *w);
static void lint_word(Linter *lint, const BashWord *w, WordContext ctx, const BashCommand *fn);
static void lint_part(Linter *lint, const BashWordPart *p, WordContext ctx, const BashCommand *fn, bool in_heredoc);
static void lint_param(Linter *lint, const BashWordPart *p, WordContext ctx, const BashCommand *fn, bool in_heredoc);
static void lint_unquoted(Linter *lint, const BashWordPart *p, const StrView what);
static void lint_bashism(Linter *lint, const BashRange r, const StrView what) {
    if (!lint->ix->records.facts.posix_sh || lint->bashisms >= 50) return;
    lint->bashisms++;
    lint_add(lint, r, BASH_WARNING, "bashism",
             indexed_concat(lint->arena, what,
                            SV_LIT(" is a bash feature, and this script runs with a POSIX sh (its #! line)")));
}
static void lint_lists(Linter *lint, const BashList *list, const BashCommand *fn, bool condition) {
    lint_unreachable(lint, list);
    for (size_t i_ao = 0; i_ao < list->items.len; i_ao++) {
        const BashAndOr *ao = &list->items.items[i_ao];
        for (size_t p = 0; p < ao->pipelines.len; p++) {
            const BashPipeline *pl = &ao->pipelines.items[p];
            // A command whose failure is handled: in a condition, or
            // followed by && / ||, or negated.
            const bool checked = condition || p + 1 < ao->pipelines.len || pl->negated;
            if (pl->ops.len > 0) {
                for (size_t k = 0; k < pl->ops.len; k++) {
                    if (sv_eq_cstr(pl->ops.items[k], "|&")) lint_bashism(lint, pl->range, SV_LIT("`|&`"));
                }
            }
            for (size_t i_c = 0; i_c < pl->commands.len; i_c++) {
                const BashCommand *c = &pl->commands.items[i_c];
                lint_command(lint, c, fn, checked && pl->commands.len == 1);
            }
        }
    }
}
static void lint_unreachable(Linter *lint, const BashList *list) {
    for (size_t k = 0; k + 1 < list->items.len; k++) {
        const BashAndOr *ao = &list->items.items[k];
        if (ao->pipelines.len != 1 || ao->pipelines.items[0].commands.len != 1 || sv_eq_cstr(ao->terminator, "&"))
            continue;
        const BashCommand *c = &ao->pipelines.items[0].commands.items[0];
        const StrView name = command_name(c);
        if (!sv_eq_cstr(name, "exit") && !sv_eq_cstr(name, "return")) continue;
        const BashAndOr *next = &list->items.items[k + 1];
        // A function defined after `exit` is still never defined; but a
        // lone label-like `:` or a comment-only tail is not worth a word.
        BashRange r = next->range;
        r.end_line = array_last(&list->items).range.end_line;
        r.end_col = array_last(&list->items).range.end_col;
        lint_add(
            lint, r, BASH_HINT, "unreachable",
            indexed_concat(lint->arena, SV_LIT("this never runs: the `"), name, SV_LIT("` before it always leaves")));
        return;
    }
}
static void lint_command(Linter *lint, const BashCommand *c, const BashCommand *fn, bool checked) {
    for (size_t i_r = 0; i_r < c->redirects.len; i_r++) {
        const BashRedirect *r = &c->redirects.items[i_r];
        lint_redirect(lint, r, fn);
    }
    switch (c->kind) {
        case BASH_CMD_SIMPLE: lint_simple(lint, c, fn, checked); break;
        case BASH_CMD_IF:
            for (size_t k = 0; k < c->bodies.len; k++) {
                const bool else_body = c->has_else && k + 1 == c->bodies.len;
                if (c->bodies.items[k]) lint_lists(lint, c->bodies.items[k], fn, k % 2 == 0 && !else_body);
            }
            break;
        case BASH_CMD_WHILE:
        case BASH_CMD_UNTIL:
            for (size_t k = 0; k < c->bodies.len; k++) {
                if (c->bodies.items[k]) lint_lists(lint, c->bodies.items[k], fn, k == 0);
            }
            break;
        case BASH_CMD_FOR:
        case BASH_CMD_SELECT:
            if (!bash_lex_is_name(c->var)) {
                lint_add(lint, c->var_range, BASH_ERROR, "invalid-identifier",
                         indexed_concat(lint->arena, SV_LIT("`"), c->var, SV_LIT("' is not a valid variable name")));
            }
            if (c->kind == BASH_CMD_SELECT) lint_bashism(lint, c->keywords.items[0], SV_LIT("`select`"));
            for (size_t i_w = 0; i_w < c->items.len; i_w++) {
                const BashWord *w = &c->items.items[i_w];
                lint_word(lint, w, WORD_FOR_ITEM, fn);
                lint_for_in_ls(lint, w);
            }
            for (size_t i_b = 0; i_b < c->bodies.len; i_b++) {
                const BashList *b = c->bodies.items[i_b];
                if (b) lint_lists(lint, b, fn, false);
            }
            break;
        case BASH_CMD_FOR_ARITH:
            lint_bashism(lint, c->keywords.items[0], SV_LIT("`for ((...))`"));
            for (size_t i_a = 0; i_a < c->ariths.len; i_a++) {
                const BashArith *a = &c->ariths.items[i_a];
                lint_arith(lint, a, fn);
            }
            for (size_t i_b = 0; i_b < c->bodies.len; i_b++) {
                const BashList *b = c->bodies.items[i_b];
                if (b) lint_lists(lint, b, fn, false);
            }
            break;
        case BASH_CMD_ARITH:
            lint_bashism(lint, c->keywords.items[0], SV_LIT("`((...))`"));
            for (size_t i_a = 0; i_a < c->ariths.len; i_a++) {
                const BashArith *a = &c->ariths.items[i_a];
                lint_arith(lint, a, fn);
            }
            break;
        case BASH_CMD_CASE:
            lint_word(lint, &c->subject, WORD_NO_SPLIT, fn);
            for (size_t i_ci = 0; i_ci < c->case_items.len; i_ci++) {
                const BashCaseItem *ci = &c->case_items.items[i_ci];
                for (size_t i_w = 0; i_w < ci->patterns.len; i_w++) {
                    const BashWord *w = &ci->patterns.items[i_w];
                    lint_word(lint, w, WORD_NO_SPLIT, fn);
                }
                if (ci->body) lint_lists(lint, ci->body, fn, false);
            }
            break;
        case BASH_CMD_COND:
            lint_bashism(lint, c->keywords.items[0], SV_LIT("`[[ ]]`"));
            lint_cond(lint, c, fn);
            break;
        case BASH_CMD_FUNCTION:
            if (c->function_keyword) lint_bashism(lint, c->keywords.items[0], SV_LIT("the `function` keyword"));
            for (size_t i_s = 0; i_s < c->sub.len; i_s++) {
                const BashCommand *s = &c->sub.items[i_s];
                lint_command(lint, s, c, false);
            }
            break;
        case BASH_CMD_GROUP:
        case BASH_CMD_SUBSHELL:
            for (size_t i_b = 0; i_b < c->bodies.len; i_b++) {
                const BashList *b = c->bodies.items[i_b];
                if (b) lint_lists(lint, b, fn, checked);
            }
            break;
        case BASH_CMD_COPROC:
            lint_bashism(lint, c->keywords.items[0], SV_LIT("`coproc`"));
            for (size_t i_s = 0; i_s < c->sub.len; i_s++) {
                const BashCommand *s = &c->sub.items[i_s];
                lint_command(lint, s, fn, false);
            }
            break;
    }
}
static void lint_simple(Linter *lint, const BashCommand *c, const BashCommand *fn, bool checked) {
    for (size_t i_a = 0; i_a < c->assignments.len; i_a++) {
        const BashAssignment *a = &c->assignments.items[i_a];
        if (a->is_array && !a->declaration) lint_bashism(lint, a->range, SV_LIT("an array"));
        lint_word(lint, &a->value, WORD_NO_SPLIT, fn);
        for (size_t i_w = 0; i_w < a->elements.len; i_w++) {
            const BashWord *w = &a->elements.items[i_w];
            lint_word(lint, w, WORD_ARGUMENT, fn);
        }
        if (a->has_subscript) lint_arith(lint, &a->subscript_arith, fn);
    }
    if (!c->words.len) return;
    const StrView name = command_name(c);
    const bool declaration = sv_eq_cstr(name, "local") || sv_eq_cstr(name, "declare") || sv_eq_cstr(name, "typeset") ||
                             sv_eq_cstr(name, "export") || sv_eq_cstr(name, "readonly");
    lint_word(lint, &c->words.items[0], WORD_NO_SPLIT, fn);
    for (size_t k = 1; k < c->words.len; k++) {
        // `local x=$1`: an assignment word, which is not split.
        const StrView t = c->words.items[k].text;
        const size_t eq = sv_find_char(t, '=', 0);
        const bool assignment =
            declaration && eq != SV_NPOS && bash_lex_is_name(sv_sub(t, 0, sv_find_any(t, "[+=", 0)));
        lint_word(lint, &c->words.items[k], assignment ? WORD_NO_SPLIT : WORD_ARGUMENT, fn);
    }
    if (!name.len) return;

    // `x = 1`: a command named x, not an assignment.
    if (bash_lex_is_name(name) && c->words.len >= 2 && c->words.len <= 3 &&
        !bash_index_defines_function(&lint->ix->records, name) &&
        !bash_lsp_vocab_find(bash_lsp_builtin_vocab(), name) && !bash_lsp_vocab_find(bash_lsp_keyword_vocab(), name)) {
        StrView second;
        const bool shape =
            bash_plain_word(&c->words.items[1], &second) &&
            ((c->words.len == 3 && sv_eq_cstr(second, "=")) ||
             (c->words.len == 2 && second.len > 1 && second.ptr[0] == '=' && non_equal(second) != SV_NPOS));
        if (shape && !c->assignments.len) {
            lint_add(lint, c->words.items[0].range, BASH_WARNING, "assignment-spaces",
                     indexed_concat(lint->arena, SV_LIT("this runs a command named `"), name,
                                    SV_LIT("`; an assignment has no spaces around `=` ("), name, SV_LIT("=value)")));
        }
    }
    if (sv_eq_cstr(name, "local") && fn == NULL && lint->ix->records.facts.has_shebang && !lint->in_funsub) {
        lint_add(lint, c->words.items[0].range, BASH_ERROR, "local-outside-function",
                 SV_LIT("`local` can only be used in a function"));
    }
    if (sv_eq_cstr(name, "local") || sv_eq_cstr(name, "declare") || sv_eq_cstr(name, "typeset") ||
        sv_eq_cstr(name, "export") || sv_eq_cstr(name, "readonly")) {
        lint_declaration(lint, c, name);
    }
    if (sv_eq_cstr(name, "read")) lint_read(lint, c);
    if (sv_eq_cstr(name, "cd") && !checked && !lint->ix->records.facts.set_e) {
        lint_add(lint, c->words.items[0].range, BASH_INFORMATION, "cd-unchecked",
                 SV_LIT("if this cd fails, the commands after it run in the wrong directory: `cd ... || exit` (or "
                        "`|| return`)"));
    }
    if ((sv_eq_cstr(name, "exit") || sv_eq_cstr(name, "return")) && c->words.len >= 2) {
        StrView v;
        if (bash_plain_word(&c->words.items[1], &v) && !!v.len) {
            bool numeric = true;
            for (size_t k = v.ptr[0] == '-' ? 1 : 0; k < v.len; k++)
                numeric = numeric && v.ptr[k] >= '0' && v.ptr[k] <= '9';
            if (numeric && !sv_eq_cstr(v, "-") && (v.ptr[0] == '-' || v.len > 3 || exit_status(v) > 255)) {
                int mod = 0;
                for (size_t k = v.ptr[0] == '-' ? 1 : 0; k < v.len; k++)
                    mod = (mod * 10 + (v.ptr[k] - '0')) % 256;
                if (v.ptr[0] == '-') mod = (256 - mod) % 256;
                lint_add(lint, c->words.items[1].range, BASH_WARNING, "exit-code-range",
                         indexed_concat(lint->arena, SV_LIT("an exit status is 0 to 255; "), v,
                                        SV_LIT(" wraps around to "), decimal(lint->arena, mod)));
            }
        }
    }
    if (sv_eq_cstr(name, "source")) lint_bashism(lint, c->words.items[0].range, SV_LIT("`source` (POSIX sh has `.`)"));
    if (sv_eq_cstr(name, "let") || sv_eq_cstr(name, "declare") || sv_eq_cstr(name, "typeset") ||
        sv_eq_cstr(name, "mapfile") || sv_eq_cstr(name, "readarray")) {
        lint_bashism(lint, c->words.items[0].range, indexed_concat(lint->arena, SV_LIT("`"), name, SV_LIT("`")));
    }
    if ((sv_eq_cstr(name, "[") || sv_eq_cstr(name, "test")) && lint->ix->records.facts.posix_sh) {
        for (size_t k = 1; k < c->words.len; k++) {
            StrView t;
            if (bash_plain_word(&c->words.items[k], &t) && sv_eq_cstr(t, "=="))
                lint_bashism(lint, c->words.items[k].range, SV_LIT("`==` in test (POSIX has `=`)"));
        }
    }
    if (sv_eq_cstr(name, "[")) {
        StrView last;
        if (!bash_plain_word(&array_last(&c->words), &last) || !sv_eq_cstr(last, "]")) {
            lint_add(lint, c->words.items[0].range, BASH_ERROR, "test-missing-bracket",
                     SV_LIT("this `[` has no closing `]` -- a `]` must be the last argument (`&&` and `||` end the "
                            "command: use them between two `[ ]`, or `[[ ]]`)"));
        }
    }
}
static void lint_declaration(Linter *lint, const BashCommand *c, const StrView name) {
    bool functions = false;
    for (size_t k = 1; k < c->words.len; k++) {
        StrView t;
        if (bash_plain_word(&c->words.items[k], &t) && t.len > 1 && (t.ptr[0] == '-' || t.ptr[0] == '+') &&
            sv_find_any(t, "fF", 0) != SV_NPOS) {
            functions = true;
        }
    }
    for (size_t k = 1; k < c->words.len && !functions; k++) {
        // The raw text: an assignment word's parts are its value's.
        const StrView t = c->words.items[k].text;
        if (!t.len || t.ptr[0] == '-' || t.ptr[0] == '+') continue;
        const StrView var = sv_sub(t, 0, sv_find_any(t, "=[+", 0));
        if (sv_find_any(var, "$`'\"\\@", 0) != SV_NPOS) continue; // made at run time, or a template
        if (!bash_lex_is_name(var) && !(sv_eq_cstr(name, "export") && sv_find_char(t, '=', 0) == SV_NPOS && !var.len)) {
            lint_add(lint, c->words.items[k].range, BASH_ERROR, "invalid-identifier",
                     indexed_concat(lint->arena, SV_LIT("`"), t, SV_LIT("' is not a valid variable name")));
        }
    }
    for (size_t i_a = 0; i_a < c->assignments.len; i_a++) {
        const BashAssignment *a = &c->assignments.items[i_a];
        if (!a->declaration || sv_eq_cstr(name, "readonly")) continue;
        for (size_t i_p = 0; i_p < a->value.parts.len; i_p++) {
            const BashWordPart *p = &a->value.parts.items[i_p];
            if (p->kind == BASH_PART_COMMAND_SUB || (p->kind == BASH_PART_DOUBLE_QUOTED && has_command_sub(p->parts))) {
                lint_add(
                    lint, a->name_range, BASH_INFORMATION, "masked-return",
                    indexed_concat(lint->arena, SV_LIT("`"), name,
                                   SV_LIT("` succeeds even when the command substitution fails, hiding its status; "
                                          "declare first, then assign: `"),
                                   name, SV_LIT(" "), a->name, SV_LIT("; "), a->name, SV_LIT("=$(...)`")));
                break;
            }
        }
    }
}
static void lint_read(Linter *lint, const BashCommand *c) {
    bool raw = false;
    for (size_t k = 1; k < c->words.len; k++) {
        StrView t;
        if (!bash_plain_word(&c->words.items[k], &t) || t.len < 2 || t.ptr[0] != '-') continue;
        if (sv_find_char(t, 'r', 0) != SV_NPOS) raw = true;
        // Options that take an argument end the cluster.
        for (size_t j = 1; j < t.len; j++) {
            if (strchr("adinNptu", t.ptr[j]) != NULL) {
                if (j + 1 == t.len) k++;
                break;
            }
        }
    }
    if (!raw) {
        lint_add(
            lint, c->words.items[0].range, BASH_INFORMATION, "read-without-r",
            SV_LIT("without -r, read treats backslashes as escapes and drops them; `read -r` keeps the input as is"));
    }
    for (size_t k = 1; k < c->words.len; k++) {
        StrView t;
        if (!bash_plain_word(&c->words.items[k], &t) || !t.len || t.ptr[0] == '-') continue;
        if (k > 0) {
            StrView prev;
            if (bash_plain_word(&c->words.items[k - 1], &prev) && prev.len >= 2 && prev.ptr[0] == '-' &&
                strchr("dinNptu", prev.ptr[prev.len - 1]) != NULL) {
                continue; // an option's argument
            }
        }
        const StrView var = sv_sub(t, 0, sv_find_char(t, '[', 0));
        if (!bash_lex_is_name(var)) {
            lint_add(lint, c->words.items[k].range, BASH_ERROR, "invalid-identifier",
                     indexed_concat(lint->arena, SV_LIT("`"), t, SV_LIT("' is not a valid variable name")));
        }
    }
}
static void lint_redirect(Linter *lint, const BashRedirect *r, const BashCommand *fn) {
    if (sv_eq_cstr(r->op, "<<<")) lint_bashism(lint, r->range, SV_LIT("a here-string `<<<`"));
    if (sv_eq_cstr(r->op, "&>") || sv_eq_cstr(r->op, "&>>"))
        lint_bashism(lint, r->range, indexed_concat(lint->arena, SV_LIT("`"), r->op, SV_LIT("` (POSIX: >file 2>&1)")));
    if (!r->heredoc) lint_word(lint, &r->target, sv_eq_cstr(r->op, "<<<") ? WORD_NO_SPLIT : WORD_REDIRECT, fn);
    for (size_t i_p = 0; i_p < r->body_parts.len; i_p++) {
        const BashWordPart *p = &r->body_parts.items[i_p];
        lint_part(lint, p, WORD_NO_SPLIT, fn, true);
    }
}
static void lint_cond(Linter *lint, const BashCommand *c, const BashCommand *fn) {
    for (size_t k = 0; k < c->cond.len; k++) {
        const BashCondTerm *t = &c->cond.items[k];
        if (t->kind != BASH_TERM_WORD) continue;
        lint_word(lint, &t->word, WORD_NO_SPLIT, fn);
        if (k > 0 && c->cond.items[k - 1].kind == BASH_TERM_BINARY_OP &&
            sv_eq_cstr(c->cond.items[k - 1].word.text, "=~")) {
            const BashWordParts ps = t->word.parts;
            // Only when the quoted text looks like a regex: `=~ "::"` is a
            // substring test, and meant as one.
            const bool regexy =
                ps.len == 1 && sv_find_any(ps.items[0].text, "^$.*+?()[]{}|\\", 0) != SV_NPOS &&
                sv_find_any(sv_sub(ps.items[0].text, 1, ps.items[0].text.len - 2), "^$.*+?()[]{}|\\", 0) != SV_NPOS;
            if (regexy &&
                (ps.items[0].kind == BASH_PART_DOUBLE_QUOTED || ps.items[0].kind == BASH_PART_SINGLE_QUOTED)) {
                lint_add(lint, t->word.range, BASH_WARNING, "quoted-regex",
                         SV_LIT("a quoted right side of =~ matches as a plain string, not a regex; put the regex in a "
                                "variable and use it unquoted: re='...'; [[ $x =~ $re ]]"));
            }
        }
    }
}
static void lint_arith(Linter *lint, const BashArith *a, const BashCommand *fn) {
    for (size_t i_p = 0; i_p < a->parts.len; i_p++) {
        const BashWordPart *p = &a->parts.items[i_p];
        lint_part(lint, p, WORD_NO_SPLIT, fn, false);
    }
}
static void lint_for_in_ls(Linter *lint, const BashWord *w) {
    for (size_t i_p = 0; i_p < w->parts.len; i_p++) {
        const BashWordPart *p = &w->parts.items[i_p];
        if (p->kind != BASH_PART_COMMAND_SUB || !p->body || p->body->items.len != 1) continue;
        const BashAndOr *ao = &p->body->items.items[0];
        if (!ao->pipelines.len || (!ao->pipelines.items[0].commands.len)) continue;
        if (sv_eq_cstr(command_name(&ao->pipelines.items[0].commands.items[0]), "ls")) {
            lint_add(lint, p->range, BASH_INFORMATION, "for-in-ls",
                     SV_LIT("iterating over ls output splits file names with spaces; use a glob: for f in dir/*"));
        }
    }
}
static void lint_word(Linter *lint, const BashWord *w, WordContext ctx, const BashCommand *fn) {
    for (size_t i_p = 0; i_p < w->parts.len; i_p++) {
        const BashWordPart *p = &w->parts.items[i_p];
        lint_part(lint, p, ctx, fn, false);
    }
}
static void lint_part(Linter *lint, const BashWordPart *p, WordContext ctx, const BashCommand *fn, bool in_heredoc) {
    switch (p->kind) {
        case BASH_PART_PARAM: lint_param(lint, p, ctx, fn, in_heredoc); break;
        case BASH_PART_DOUBLE_QUOTED:
        case BASH_PART_LOCALE:
            if (p->kind == BASH_PART_LOCALE) lint_bashism(lint, p->range, SV_LIT("$\"...\" locale quoting"));
            if (p->parts.len && p->parts.items[0].kind == BASH_PART_LITERAL &&
                sv_starts_with(p->parts.items[0].text, SV_LIT("~/"))) {
                lint_add(lint, p->range, BASH_WARNING, "literal-tilde",
                         SV_LIT("~ is not expanded inside quotes; use \"$HOME\" (or leave the ~ outside the quotes: "
                                "~/\"...\")"));
            }
            for (size_t i_q = 0; i_q < p->parts.len; i_q++) {
                const BashWordPart *q = &p->parts.items[i_q];
                lint_part(lint, q, WORD_NO_SPLIT, fn, in_heredoc);
            }
            break;
        case BASH_PART_COMMAND_SUB:
            if (p->backquoted) {
                lint_add(lint, p->range, BASH_HINT, "backticks",
                         SV_LIT("`...` is the legacy form of $(...), which nests and quotes more simply"));
            }
            if (!p->quoted && !in_heredoc && (ctx == WORD_ARGUMENT || ctx == WORD_REDIRECT)) {
                lint_unquoted(lint, p, SV_LIT("$(...)"));
            }
            if (sv_starts_with(p->text, SV_LIT("${"))) {
                lint_bashism(lint, p->range, SV_LIT("${ ...; } command substitution"));
                lint->in_funsub++;
                if (p->body) lint_lists(lint, p->body, fn, false);
                lint->in_funsub--;
            } else if (p->body) {
                lint_lists(lint, p->body, fn, false);
            }
            break;
        case BASH_PART_PROCESS_SUB:
            lint_bashism(lint, p->range, SV_LIT("process substitution"));
            if (p->body) lint_lists(lint, p->body, fn, false);
            break;
        case BASH_PART_ARITH_SUB: lint_arith(lint, &p->arith, fn); break;
        case BASH_PART_ANSI_C: lint_bashism(lint, p->range, SV_LIT("$'...' quoting")); break;
        case BASH_PART_EXT_GLOB:
            lint_bashism(lint, p->range, SV_LIT("an extglob pattern"));
            for (size_t i_q = 0; i_q < p->parts.len; i_q++) {
                const BashWordPart *q = &p->parts.items[i_q];
                lint_part(lint, q, WORD_NO_SPLIT, fn, in_heredoc);
            }
            break;
        default: break;
    }
}
static void lint_param(Linter *lint, const BashWordPart *p, WordContext ctx, const BashCommand *fn, bool in_heredoc) {
    for (size_t i_a = 0; i_a < p->args.len; i_a++) {
        const BashWord *a = &p->args.items[i_a];
        lint_word(lint, a, WORD_NO_SPLIT, fn);
    }
    if (p->has_subscript) lint_arith(lint, &p->subscript_arith, fn);
    if (p->indirect) lint_bashism(lint, p->range, SV_LIT("${!name} indirection"));
    if (p->op.len && !sv_eq_cstr(p->op, "-") && !sv_eq_cstr(p->op, ":-") && !sv_eq_cstr(p->op, "=") &&
        !sv_eq_cstr(p->op, ":=") && !sv_eq_cstr(p->op, "+") && !sv_eq_cstr(p->op, ":+") && !sv_eq_cstr(p->op, "?") &&
        !sv_eq_cstr(p->op, ":?") && !sv_eq_cstr(p->op, "#") && !sv_eq_cstr(p->op, "##") && !sv_eq_cstr(p->op, "%") &&
        !sv_eq_cstr(p->op, "%%") && p->op.ptr[0] != '?' && p->op.ptr[0] != '!') {
        lint_bashism(lint, p->range, indexed_concat(lint->arena, SV_LIT("${name"), p->op, SV_LIT("...}")));
    }
    if (p->has_subscript) lint_bashism(lint, p->range, SV_LIT("an array subscript"));
    if (in_heredoc || p->quoted) return;
    const bool at = sv_eq_cstr(p->name, "@") || (p->has_subscript && sv_eq_cstr(p->subscript, "@"));
    if (at && (ctx == WORD_ARGUMENT || ctx == WORD_FOR_ITEM)) {
        if (!p->length && !p->indirect) {
            lint_add(lint, p->range, BASH_WARNING, "unquoted-at",
                     indexed_concat(lint->arena, SV_LIT("unquoted, "), p->text,
                                    SV_LIT(" re-splits every element on whitespace; \""), p->text,
                                    SV_LIT("\" passes them on as they are")));
        }
        return;
    }
    // An array named without a subscript is its first element.
    if (bash_lex_is_name(p->name) && !p->has_subscript && !p->length && !p->indirect && !p->op.len) {
        const BashIndexVarInfo *info = bash_index_find_var(
            lint->ix->scopes, bash_index_has_local(lint->ix->scopes, fn, p->name) ? fn : NULL, p->name);
        if (info && info->array && !info->scalar) {
            lint_add(lint, p->range, BASH_WARNING, "array-as-string",
                     indexed_concat(lint->arena, SV_LIT("`"), p->name, SV_LIT("` is an array; "), p->text,
                                    SV_LIT(" is only its first element (\"${"), p->name,
                                    SV_LIT("[@]}\" is all of them)")));
        }
    }
    if (ctx != WORD_ARGUMENT && ctx != WORD_REDIRECT) return;
    if (p->length || sv_eq_cstr(p->name, "#") || sv_eq_cstr(p->name, "?") || sv_eq_cstr(p->name, "$") ||
        sv_eq_cstr(p->name, "!") || sv_eq_cstr(p->name, "-"))
        return;
    if (sv_eq_cstr(p->op, ":+") || sv_eq_cstr(p->op, "+")) return; // ${x:+--flag}: usually meant to vanish when empty
    lint_unquoted(lint, p, p->text);
}
static void lint_unquoted(Linter *lint, const BashWordPart *p, const StrView what) {
    lint_add(lint, p->range, BASH_INFORMATION, "unquoted-expansion",
             indexed_concat(lint->arena, SV_LIT("unquoted, "), what,
                            SV_LIT(" is split on whitespace and glob-expanded; quote it unless that is wanted")));
}

static bool all_caps(StrView s) {
    bool letter = false;
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c >= 'a' && c <= 'z') return false;
        if (c >= 'A' && c <= 'Z') letter = true;
    }
    return letter;
}

typedef struct {
    bool read, written, reported;
} Usage;

static void *scoped_entry(StrMap *map, const BashCommand *scope, StrView name) {
    Str key = {0};
    str_append_n(&key, (const char *)&scope, sizeof scope);
    str_append(&key, name);
    void *value = strmap_put(map, str_view(&key), NULL);
    str_free(&key);
    return value;
}

static void lint_undefined(Linter *lint, const StrMap *names) {
    const BashIndexRecords *records = &lint->ix->records;
    // A nixpkgs builder receives its derivation's attributes via the environment.
    static const char *const attrs[] = {"out", "stdenv", "NIX_BUILD_TOP"};
    for (size_t i = 0; i < 3; i++) {
        const Usage *u = strmap_get(names, sv_from_cstr(attrs[i]));
        if (u && u->read && !u->written) return;
    }
    // More than five distinct unknown names suggests an external environment.
    const BashOccurrence *unknown[5];
    size_t count = 0;
    for (size_t i = 0; i < records->vars.len; i++) {
        const BashOccurrence *o = &records->vars.items[i];
        if (o->kind != BASH_OCC_READ || o->guarded) continue;
        StrView name = str_view(&o->name);
        const Usage *u = strmap_get(names, name);
        if (u->written || all_caps(name) || bash_index_known_variable(name) ||
            bash_index_reached_indirectly(records, name))
            continue;
        size_t j = 0;
        while (j < count && !sv_eq(name, str_view(&unknown[j]->name)))
            j++;
        if (j < count) continue;
        if (count == 5) return;
        unknown[count++] = o;
    }
    for (size_t i = 0; i < count; i++) {
        lint_add(lint, unknown[i]->range, BASH_WARNING, "undefined-variable",
                 indexed_concat(lint->arena, SV_LIT("`"), str_view(&unknown[i]->name),
                                SV_LIT("` is never assigned in this file (a typo?)")));
    }
}

static void lint_names(Linter *lint) {
    const BashIndexRecords *r = &lint->ix->records;
    const BashIndexFacts *f = &r->facts;
    bool self_contained =
        f->has_shebang && !f->uses_eval && !f->sources_files && !f->indirect_any && !f->indirect_prefix;
    StrMap names, scoped;
    strmap_init(&names, sizeof(Usage));
    strmap_init(&scoped, sizeof(Usage));
    for (size_t i = 0; i < r->vars.len; i++) {
        const BashOccurrence *o = &r->vars.items[i];
        StrView name = str_view(&o->name);
        Usage *any = strmap_put(&names, name, NULL);
        Usage *here = scoped_entry(&scoped, o->scope, name);
        if (o->kind == BASH_OCC_READ || o->reads_too) here->read = any->read = true;
        if (o->kind != BASH_OCC_READ) any->written = true;
        // A bare local declaration can shield a caller's variable from a callee.
        if (o->kind == BASH_OCC_WRITE) here->written = true;
    }
    for (size_t i = 0; i < r->vars.len; i++) {
        const BashOccurrence *o = &r->vars.items[i];
        StrView name = str_view(&o->name);
        if (o->kind == BASH_OCC_READ || !o->renameable || !name.len || name.ptr[0] == '_') continue;
        Usage *here = scoped_entry(&scoped, o->scope, name);
        if (here->read || here->reported || !here->written || bash_index_reached_indirectly(r, name) ||
            bash_index_has_string_ref(r, name))
            continue;
        const BashIndexVarInfo *info = bash_index_find_var(lint->ix->scopes, o->scope, name);
        if ((info && (info->exported || info->nameref)) || bash_index_known_variable(name)) continue;
        if (o->scope) {
            // Dynamic scope makes a local visible to any function called here.
            const Usage *any = strmap_get(&names, name);
            if (f->uses_eval || f->indirect_any || any->read) continue;
        } else if (!self_contained || all_caps(name))
            continue;
        here->reported = true;
        lint_add(lint, o->range, BASH_WARNING, "unused-variable",
                 indexed_concat(lint->arena, SV_LIT("`"), name, SV_LIT("` is assigned but never used"),
                                o->scope ? SV_LIT(" in this function") : SV_LIT("")));
    }
    if (self_contained) lint_undefined(lint, &names);
    strmap_free(&names);
    strmap_free(&scoped);
}

static void lint_functions(Linter *lint) {
    const BashIndexRecords *r = &lint->ix->records;
    StrMap definitions;
    strmap_init(&definitions, sizeof(const BashFunctionDef *));
    for (size_t i = 0; i < r->definitions.len; i++) {
        const BashFunctionDef *d = &r->definitions.items[i];
        if (d->conditional) continue;
        StrView name = str_view(&d->name);
        const BashFunctionDef **slot = scoped_entry(&definitions, d->parent, name);
        const BashFunctionDef *prev = *slot;
        *slot = d;
        if (!prev) continue;
        // Test suites often redefine a helper between uses.
        BashRange a = prev->cmd->range, b = d->cmd->range;
        bool called = false;
        for (size_t j = 0; j < r->calls.len; j++) {
            const BashOccurrence *o = &r->calls.items[j];
            if (o->kind != BASH_OCC_READ || !sv_eq(name, str_view(&o->name))) continue;
            bool after = o->range.line > a.end_line || (o->range.line == a.end_line && o->range.col >= a.end_col);
            bool before = o->range.line < b.line || (o->range.line == b.line && o->range.col < b.col);
            if (after && before) {
                called = true;
                break;
            }
        }
        if (!called)
            lint_add(lint, d->name_range, BASH_INFORMATION, "duplicate-function",
                     indexed_concat(lint->arena, SV_LIT("`"), name, SV_LIT("` is already defined on line "),
                                    decimal(lint->arena, d->name_range.line + 1),
                                    SV_LIT("; this definition replaces it")));
    }
    strmap_free(&definitions);
}

static int compare_diagnostics(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const BashLspDiagnostic *x = a, *y = b;
    return x->range.line != y->range.line ? x->range.line - y->range.line : x->range.col - y->range.col;
}
BashDiagnostics bash_lsp_diagnostics(BashIndex *ix) {
    Linter lint = {.ix = ix, .arena = &ix->parse.arena};
    for (size_t i = 0; i < ix->parse.errors.len; i++) {
        const BashParseError *e = &ix->parse.errors.items[i];
        BashLspDiagnostic d = {e->range, e->warning ? BASH_WARNING : BASH_ERROR, e->code, e->message};
        arena_push(lint.arena, &lint.out, d);
    }
    // After a syntax error the recovered tree is a guess.
    if (!ix->parse.has_syntax_error) {
        lint_lists(&lint, &ix->parse.program, NULL, false);
        lint_names(&lint);
        lint_functions(&lint);
    }
    sort_stable(lint.out.items, lint.out.len, sizeof(*lint.out.items), compare_diagnostics, NULL);
    return lint.out;
}
Str bash_lsp_format_diagnostic(StrView path, const BashLspDiagnostic *d) {
    static const char *const names[] = {"", "error", "warning", "info", "hint"};
    Str result = str_from(sv_eq_cstr(path, "-") ? SV_LIT("<stdin>") : path);
    str_appendf(&result, ":%d:%d: %s: ", d->range.line + 1, d->range.col + 1, names[d->severity]);
    str_append(&result, d->message);
    str_append_cstr(&result, " [");
    str_append(&result, d->code);
    str_push(&result, ']');
    return result;
}
bool bash_lsp_diagnostic_fails(const BashLspDiagnostic *d) {
    return d->severity == BASH_ERROR || d->severity == BASH_WARNING;
}
