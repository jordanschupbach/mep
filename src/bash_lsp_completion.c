// Completion, hover and signature help share a cursor context.
#include "bash_lsp.h"
#include "bash_parse_lex.h"
#include "base/fs.h"
#include "base/thread.h"
#include <string.h>
#include <sys/stat.h>

static bool word_char(char c) {
    return c && !strchr(" \t;&|()<>\"'`$={}", c);
}
static StrView line_at(const BashIndex *ix, int line) {
    return line >= 0 && (size_t)line < ix->lines.len ? ix->lines.items[line] : SV_LIT("");
}
static int column_at(StrView line, int col) {
    if (col < 0) return 0;
    return (size_t)col > line.len ? (int)line.len : col;
}
typedef struct {
    BashStrings words;
    StrView token;
    int start;
    bool in_test;
} LineContext;

static LineContext context_at(Arena *a, StrView line, int col) {
    size_t end = (size_t)column_at(line, col), start = end;
    while (start && word_char(line.ptr[start - 1]))
        start--;
    LineContext ctx = {.token = sv_sub(line, start, end - start), .start = (int)start};
    // Only words in the current command matter. Keep quoted separators.
    char quote = 0;
    size_t first = 0;
    for (size_t i = 0; i <= start; i++) {
        char c = i < start ? line.ptr[i] : ' ';
        if (i < start && quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
            continue;
        }
        if (c == '#' && first == i) break;
        bool separator = strchr(";&|(){`", c) != NULL;
        if (!separator && c != ' ' && c != '\t') continue;
        if (separator)
            ctx.words.len = 0;
        else if (i > first)
            arena_push(a, &ctx.words, sv_sub(line, first, i - first));
        first = i + 1;
    }
    static const char *const starters[] = {"then", "do", "else", "elif", "if", "while", "until", "!", "time", "{"};
    size_t skip = 0;
    while (skip < ctx.words.len) {
        bool starter = false;
        for (size_t i = 0; i < sizeof starters / sizeof *starters; i++)
            if (sv_eq_cstr(ctx.words.items[skip], starters[i])) starter = true;
        if (!starter) break;
        skip++;
    }
    if (skip) {
        ctx.words.items += skip;
        ctx.words.len -= skip;
        ctx.words.cap -= skip;
    }
    for (size_t i = 0; i < ctx.words.len; i++) {
        StrView w = ctx.words.items[i];
        if (sv_eq_cstr(w, "[[") || sv_eq_cstr(w, "[") || sv_eq_cstr(w, "test")) ctx.in_test = true;
        if (sv_eq_cstr(w, "]]") || sv_eq_cstr(w, "]")) ctx.in_test = false;
    }
    return ctx;
}

void bash_path_free(BashPath *path) {
    strlist_free(&path->dirs);
    strlist_free(&path->commands);
    *path = (BashPath){0};
}
static bool executable(const char *file) {
#ifdef _WIN32
    struct _stat s;
    return !_stat(file, &s) && (s.st_mode & _S_IFMT) == _S_IFREG && (s.st_mode & _S_IEXEC);
#else
    struct stat s;
    return !stat(file, &s) && S_ISREG(s.st_mode) && (s.st_mode & 0111);
#endif
}
static void refresh_commands(BashPath *path) {
    int64_t now = time_monotonic_ns();
    if (path->commands.len && now - path->refreshed <= INT64_C(30000000000)) return;
    strlist_free(&path->commands);
    path->refreshed = now;
    for (size_t i = 0; i < path->dirs.len; i++) {
        const Str *dir = &path->dirs.items[i];
        if (!dir->len) continue;
        StrList names = {0};
        fs_list_dir(str_cstr(dir), &names);
        for (size_t j = 0; j < names.len; j++) {
            StrView name = str_view(&names.items[j]);
            Str file = path_join(str_view(dir), name);
            if (executable(str_cstr(&file))) strlist_push(&path->commands, name);
            str_free(&file);
        }
        strlist_free(&names);
    }
    strlist_sort(&path->commands);
}

static StrView comment_above(BashIndex *ix, int line) {
    int first = line;
    while (first > 0) {
        StrView s = line_at(ix, first - 1);
        int f = bash_index_first_nonblank(s);
        if (f < 0 || s.ptr[f] != '#' || (first == 1 && ix->records.facts.has_shebang)) break;
        first--;
    }
    Str out = {0};
    for (int k = first; k < line; k++) {
        StrView s = line_at(ix, k);
        StrView t = sv_tail(s, (size_t)bash_index_first_nonblank(s) + 1);
        if (t.len && t.ptr[0] == ' ') t = sv_tail(t, 1);
        if (out.len) str_push(&out, '\n');
        str_append(&out, t);
    }
    return indexed_take(&ix->parse.arena, &out);
}

// Positional parameters are named where the function assigns them to locals.
typedef struct {
    Arena *a;
    StrView names[9];
    size_t count;
    bool rest;
} Params;
static void note_param(Params *p, StrView number, StrView name, bool optional) {
    if (number.len != 1 || number.ptr[0] < '1' || number.ptr[0] > '9') return;
    size_t n = (size_t)(number.ptr[0] - '0');
    if (p->count < n) p->count = n;
    StrView *slot = &p->names[n - 1];
    if (name.len && (!slot->len || slot->ptr[0] == '$'))
        *slot = optional ? indexed_concat(p->a, SV_LIT("["), name, SV_LIT("]")) : name;
}
static bool param_command(void *data, const BashCommand *c, const BashCommand *fn) {
    (void)fn;
    for (size_t i = 0; i < c->assignments.len; i++) {
        const BashAssignment *a = &c->assignments.items[i];
        const BashWordParts *parts = &a->value.parts;
        if (parts->len == 1 && parts->items[0].kind == BASH_PART_DOUBLE_QUOTED) parts = &parts->items[0].parts;
        if (parts->len == 1 && parts->items[0].kind == BASH_PART_PARAM) {
            const BashWordPart *p = &parts->items[0];
            note_param(data, p->name, a->name, sv_eq_cstr(p->op, ":-") || sv_eq_cstr(p->op, "-"));
        }
    }
    return true;
}
static void param_part(void *data, const BashWordPart *part, const BashCommand *fn) {
    (void)fn;
    if (part->kind != BASH_PART_PARAM) return;
    Params *p = data;
    if (sv_eq_cstr(part->name, "@") || sv_eq_cstr(part->name, "*")) p->rest = true;
    note_param(p, part->name, SV_LIT(""), false);
}
static StrView function_signature(BashIndex *ix, const BashFunctionDef *d, BashStrings *params) {
    Params p = {.a = &ix->parse.arena};
    for (size_t i = 0; i < d->cmd->sub.len; i++)
        bash_walk_command(&d->cmd->sub.items[i],
                          (BashVisitor){.context = &p, .command = param_command, .part = param_part}, NULL);
    Str label = str_from(str_view(&d->name));
    for (size_t i = 0; i < p.count + (p.rest ? 1u : 0u); i++) {
        StrView name = i == p.count ? SV_LIT("[args...]") : p.names[i];
        if (!name.len) {
            Str fallback = str_printf("$%zu", i + 1);
            name = indexed_take(p.a, &fallback);
        }
        str_push(&label, ' ');
        str_append(&label, name);
        if (params) arena_push(p.a, params, name);
    }
    return indexed_take(p.a, &label);
}
static const BashFunctionDef *find_function(const BashIndex *ix, StrView name) {
    for (size_t i = 0; i < ix->records.definitions.len; i++) {
        const BashFunctionDef *d = &ix->records.definitions.items[i];
        if (sv_eq(str_view(&d->name), name)) return d;
    }
    return NULL;
}
static StrView describe(Arena *a, const BashLspVocabEntry *e) {
    StrView doc = sv_from_cstr(e->doc);
    return e->synopsis && *e->synopsis ? indexed_concat(a, sv_from_cstr(e->synopsis), SV_LIT("\n\n"), doc) : doc;
}

typedef struct {
    Arena *arena;
    BashCompletions out;
    StrMap seen;
    StrView prefix;
    int start, end;
} Suggestions;
static bool matches(Suggestions *s, StrView name) {
    if (!sv_starts_with(name, s->prefix)) return false;
    bool added;
    strmap_put(&s->seen, name, &added);
    return added;
}
static void add(Suggestions *s, StrView name, BashLspKind kind, StrView detail, StrView doc) {
    BashLspCompletionItem item = {name, name, kind, detail, doc, s->start, s->end};
    arena_push(s->arena, &s->out, item);
}
static void variables(Suggestions *s, BashIndex *ix, int line, bool braced) {
    const BashCommand *here = NULL;
    for (size_t i = 0; i < ix->records.definitions.len; i++) {
        const BashCommand *c = ix->records.definitions.items[i].cmd;
        if (bash_range_contains(&c->range, line, s->end)) here = c;
    }
    // Locals in the enclosing function take precedence over globals.
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < ix->records.vars.len; i++) {
            const BashOccurrence *o = &ix->records.vars.items[i];
            if (o->kind == BASH_OCC_READ || (pass == 0 ? (!o->scope || o->scope != here) : o->scope != NULL)) continue;
            StrView name = str_view(&o->name);
            if (!matches(s, name)) continue;
            Str doc = str_printf("assigned on line %d", o->range.line + 1);
            add(s, name, BASH_KIND_VARIABLE, o->scope ? SV_LIT("local") : SV_LIT("variable"),
                indexed_take(s->arena, &doc));
        }
    }
    BashLspVocabulary vocab = bash_lsp_variable_vocab();
    for (size_t i = 0; i < vocab.count; i++) {
        const BashLspVocabEntry *e = &vocab.items[i];
        if (!bash_lex_is_name_char(e->name[0]) && (s->prefix.len || braced)) continue;
        StrView name = sv_from_cstr(e->name);
        if (matches(s, name)) add(s, name, BASH_KIND_CONSTANT, SV_LIT("shell variable"), sv_from_cstr(e->doc));
    }
}
static void commands(Suggestions *s, BashIndex *ix, BashPath *path) {
    BashLspVocabulary vocab = bash_lsp_keyword_vocab();
    for (size_t i = 0; i < vocab.count; i++) {
        const BashLspVocabEntry *e = &vocab.items[i];
        StrView name = sv_from_cstr(e->name);
        if (bash_lex_is_name_char(e->name[0]) && matches(s, name))
            add(s, name, BASH_KIND_KEYWORD, SV_LIT("keyword"), describe(s->arena, e));
    }
    for (size_t i = 0; i < ix->records.definitions.len; i++) {
        const BashFunctionDef *d = &ix->records.definitions.items[i];
        StrView name = str_view(&d->name);
        if (matches(s, name))
            add(s, name, BASH_KIND_FUNCTION, function_signature(ix, d, NULL), comment_above(ix, d->cmd->range.line));
    }
    vocab = bash_lsp_builtin_vocab();
    for (size_t i = 0; i < vocab.count; i++) {
        const BashLspVocabEntry *e = &vocab.items[i];
        StrView name = sv_from_cstr(e->name);
        if (matches(s, name)) add(s, name, BASH_KIND_FUNCTION, sv_from_cstr(e->synopsis), sv_from_cstr(e->doc));
    }
    if (!path || !s->prefix.len) return;
    refresh_commands(path);
    size_t count = 0;
    for (size_t i = 0; i < path->commands.len && count < 200; i++) {
        StrView name = str_view(&path->commands.items[i]);
        if (!matches(s, name)) continue;
        add(s, indexed_keep(s->arena, name), BASH_KIND_FILE, SV_LIT("command"), SV_LIT(""));
        count++;
    }
}

static void options(Suggestions *s, BashLspVocabulary vocab, const char *detail) {
    for (size_t i = 0; i < vocab.count; i++) {
        const BashLspVocabEntry *e = &vocab.items[i];
        StrView name = sv_from_cstr(e->name);
        if (sv_starts_with(name, s->prefix))
            add(s, name, detail ? BASH_KIND_CONSTANT : BASH_KIND_OPERATOR, sv_from_cstr(detail ? detail : e->synopsis),
                sv_from_cstr(e->doc));
    }
}
BashCompletions bash_lsp_completions(BashIndex *ix, int line, int col, BashPath *path) {
    StrView text = line_at(ix, line);
    int end = column_at(text, col), start = end;
    while (start > 0 && bash_lex_is_name_char(text.ptr[start - 1]))
        start--;
    int d = start;
    if (d > 1 && (text.ptr[d - 1] == '!' || text.ptr[d - 1] == '#') && text.ptr[d - 2] == '{') d--;
    bool braced = d > 1 && text.ptr[d - 1] == '{' && text.ptr[d - 2] == '$';
    Suggestions s = {.arena = &ix->parse.arena, .start = start, .end = end};
    strmap_init(&s.seen, 1);
    if (braced || (d > 0 && text.ptr[d - 1] == '$')) {
        s.prefix = sv_sub(text, (size_t)start, (size_t)(end - start));
        variables(&s, ix, line, braced);
    } else {
        LineContext ctx = context_at(s.arena, text, end);
        s.prefix = ctx.token;
        s.start = ctx.start;
        StrView cmd = ctx.words.len ? ctx.words.items[0] : SV_LIT("");
        bool dash = sv_starts_with(ctx.token, SV_LIT("-"));
        if (sv_eq_cstr(cmd, "set") &&
            (sv_eq_cstr(array_last(&ctx.words), "-o") || sv_eq_cstr(array_last(&ctx.words), "+o")))
            options(&s, bash_lsp_set_option_vocab(), "set -o");
        else if (sv_eq_cstr(cmd, "shopt") && !dash)
            options(&s, bash_lsp_shopt_vocab(), "shopt");
        else if (dash && ctx.in_test)
            options(&s, bash_lsp_test_operator_vocab(), NULL);
        else if (dash && ctx.words.len) {
            BashLspOptionsTable table = bash_lsp_builtin_options();
            for (size_t i = 0; i < table.count; i++) {
                const BashLspOption *o = &table.items[i];
                StrView name = sv_from_cstr(o->option);
                if (!sv_eq_cstr(cmd, o->builtin) || !sv_starts_with(name, ctx.token)) continue;
                StrView detail =
                    *o->arg ? indexed_concat(s.arena, name, SV_LIT(" "), sv_from_cstr(o->arg)) : SV_LIT("");
                add(&s, name, BASH_KIND_CONSTANT, detail, sv_from_cstr(o->doc));
            }
        } else if (!ctx.words.len)
            commands(&s, ix, path);
    }
    strmap_free(&s.seen);
    return s.out;
}

typedef struct {
    int line, col;
    const BashWordPart *found;
} ParamAt;
static int64_t span_size(BashRange r) {
    return (int64_t)(r.end_line - r.line) * 10000 + r.end_col - r.col;
}
static void find_param(void *data, const BashWordPart *p, const BashCommand *fn) {
    (void)fn;
    ParamAt *at = data;
    if (p->kind != BASH_PART_PARAM || !p->braced || !bash_range_contains(&p->range, at->line, at->col)) return;
    if (!at->found || span_size(p->range) < span_size(at->found->range)) at->found = p;
}

static BashLspHoverInfo hover(BashRange r, StrView text) {
    return (BashLspHoverInfo){true, text, r};
}
static BashLspHoverInfo variable_hover(BashIndex *ix, const BashOccurrence *o) {
    StrView name = str_view(&o->name);
    Str s = str_from_cstr(o->scope ? "local variable " : "variable ");
    str_append(&s, name);
    const BashIndexVarInfo *info = bash_index_find_var(ix->scopes, o->scope, name);
    if (info) {
        Str attrs = {0};
        if (info->array) str_append_cstr(&attrs, " array");
        if (info->integer) str_append_cstr(&attrs, " integer");
        if (info->readonly) str_append_cstr(&attrs, " read-only");
        if (info->exported) str_append_cstr(&attrs, " exported");
        if (info->nameref) str_append_cstr(&attrs, " name-reference");
        if (attrs.len) str_appendf(&s, " (%s)", str_cstr(&attrs) + 1);
        str_free(&attrs);
    }
    if (o->scope) {
        for (size_t i = 0; i < ix->records.definitions.len; i++) {
            const BashFunctionDef *d = &ix->records.definitions.items[i];
            if (d->cmd == o->scope) str_appendf(&s, ", in function %s", str_cstr(&d->name));
        }
    }
    const BashOccurrence *def = NULL;
    for (size_t i = 0; i < ix->records.vars.len; i++) {
        const BashOccurrence *x = &ix->records.vars.items[i];
        if (x->scope != o->scope || x->kind == BASH_OCC_READ || !sv_eq(str_view(&x->name), name)) continue;
        if (!def || x->kind == BASH_OCC_DECLARE) def = x;
        if (def->kind == BASH_OCC_DECLARE) break;
    }
    if (def) {
        StrView src = line_at(ix, def->range.line);
        int f = bash_index_first_nonblank(src);
        str_appendf(&s, "\n\nline %d: ", def->range.line + 1);
        str_append(&s, f > 0 ? sv_tail(src, (size_t)f) : src);
    } else {
        const BashLspVocabEntry *e = bash_lsp_vocab_find(bash_lsp_variable_vocab(), name);
        if (e) {
            str_set(&s, SV_LIT("shell variable "));
            str_append(&s, name);
            str_appendf(&s, "\n\n%s", e->doc);
        } else
            str_append_cstr(&s, "\n\nnot assigned in this file");
    }
    return hover(o->range, indexed_take(&ix->parse.arena, &s));
}
static bool operator_char(char c) {
    return word_char(c) || (c && strchr("=<>!{}", c));
}
static BashLspHoverInfo word_hover(Arena *a, StrView text, int line, int col) {
    int left = col, right = col;
    while (left > 0 && operator_char(text.ptr[left - 1]))
        left--;
    while ((size_t)right < text.len && operator_char(text.ptr[right]))
        right++;
    if (left == right) return (BashLspHoverInfo){0};
    StrView word = sv_sub(text, (size_t)left, (size_t)(right - left));
    LineContext ctx = context_at(a, text, left);
    BashRange r = {line, left, line, right};
    StrView cmd = ctx.words.len ? ctx.words.items[0] : SV_LIT("");
    const BashLspVocabEntry *e;
    if (ctx.in_test || sv_eq_cstr(cmd, "test") || sv_eq_cstr(cmd, "[")) {
        e = bash_lsp_vocab_find(bash_lsp_test_operator_vocab(), word);
        if (e) return hover(r, describe(a, e));
    }
    if (ctx.words.len) {
        if (sv_eq_cstr(cmd, "set") && sv_eq_cstr(array_last(&ctx.words), "-o")) {
            e = bash_lsp_vocab_find(bash_lsp_set_option_vocab(), word);
            if (e) return hover(r, indexed_concat(a, SV_LIT("set -o "), word, SV_LIT("\n\n"), sv_from_cstr(e->doc)));
        }
        if (sv_eq_cstr(cmd, "shopt")) {
            e = bash_lsp_vocab_find(bash_lsp_shopt_vocab(), word);
            if (e) return hover(r, indexed_concat(a, SV_LIT("shopt "), word, SV_LIT("\n\n"), sv_from_cstr(e->doc)));
        }
        if (word.len >= 2 && word.ptr[0] == '-') {
            BashLspOptionsTable table = bash_lsp_builtin_options();
            for (size_t i = 0; i < table.count; i++) {
                const BashLspOption *o = &table.items[i];
                if (sv_eq_cstr(cmd, o->builtin) && sv_eq_cstr(word, o->option)) {
                    Str s = str_printf("%s %s%s%s\n\n%s", o->builtin, o->option, *o->arg ? " " : "", o->arg, o->doc);
                    return hover(r, indexed_take(a, &s));
                }
            }
        }
    }
    e = bash_lsp_vocab_find(bash_lsp_keyword_vocab(), word);
    if (e && (!ctx.words.len || sv_eq_cstr(word, "then") || sv_eq_cstr(word, "do") || sv_eq_cstr(word, "in") ||
              sv_eq_cstr(word, "esac") || sv_eq_cstr(word, "fi") || sv_eq_cstr(word, "done") ||
              sv_eq_cstr(word, "]]") || sv_eq_cstr(word, "}")))
        return hover(r, describe(a, e));
    if (!ctx.words.len) {
        e = bash_lsp_vocab_find(bash_lsp_builtin_vocab(), word);
        if (e) return hover(r, describe(a, e));
    }
    return (BashLspHoverInfo){0};
}
BashLspHoverInfo bash_lsp_hover(BashIndex *ix, int line, int col) {
    StrView text = line_at(ix, line);
    if (col < 0 || (size_t)col > text.len) return (BashLspHoverInfo){0};
    Arena *a = &ix->parse.arena;
    const BashOccurrence *var = bash_index_occurrence_at(&ix->records.vars, line, col);
    if (var) return variable_hover(ix, var);
    ParamAt at = {.line = line, .col = col};
    bash_walk(&ix->parse.program, (BashVisitor){.context = &at, .part = find_param});
    const BashWordPart *p = at.found;
    bool on_name = p && p->name.len && bash_range_touches(&p->name_range, line, col);
    if (on_name && !bash_lex_is_name(p->name)) {
        const BashLspVocabEntry *e = bash_lsp_vocab_find(bash_lsp_variable_vocab(), p->name);
        if (e)
            return hover(p->name_range, indexed_concat(a, SV_LIT("$"), p->name, SV_LIT("\n\n"), sv_from_cstr(e->doc)));
        if (p->name.ptr[0] >= '1' && p->name.ptr[0] <= '9')
            return hover(p->name_range, indexed_concat(a, SV_LIT("positional parameter $"), p->name));
    }
    if (p && !on_name) {
        StrView key = p->length ? SV_LIT("length") : p->op;
        if (p->indirect) {
            key = sv_eq_cstr(p->op, "!*") || sv_eq_cstr(p->op, "!@") ? SV_LIT("prefix") : SV_LIT("indirect");
            if (p->has_subscript && (sv_eq_cstr(p->subscript, "@") || sv_eq_cstr(p->subscript, "*")))
                key = SV_LIT("keys");
        }
        const BashLspVocabEntry *e = bash_lsp_vocab_find(bash_lsp_expansion_vocab(), key);
        if (e) return hover(p->range, describe(a, e));
    }
    int pos = col;
    if ((size_t)pos < text.len && text.ptr[pos] == '$') pos++;
    if (pos > 0 && (size_t)pos < text.len && text.ptr[pos - 1] == '$') {
        StrView name = sv_sub(text, (size_t)pos, 1);
        const BashLspVocabEntry *e = bash_lsp_vocab_find(bash_lsp_variable_vocab(), name);
        if (e && !bash_lex_is_name_start(name.ptr[0]))
            return hover((BashRange){line, pos - 1, line, pos + 1},
                         indexed_concat(a, SV_LIT("$"), name, SV_LIT("\n\n"), sv_from_cstr(e->doc)));
    }
    const BashOccurrence *call = bash_index_occurrence_at(&ix->records.calls, line, col);
    if (call) {
        const BashFunctionDef *d = find_function(ix, str_view(&call->name));
        if (d) {
            Str s = str_from_cstr("function ");
            str_append(&s, function_signature(ix, d, NULL));
            str_appendf(&s, "\n\ndefined on line %d", d->name_range.line + 1);
            StrView doc = comment_above(ix, d->cmd->range.line);
            if (doc.len) {
                str_append_cstr(&s, "\n\n");
                str_append(&s, doc);
            }
            return hover(call->range, indexed_take(a, &s));
        }
    }
    return word_hover(a, text, line, col);
}

// Builtin synopses use bracketed groups (which can nest) and plain words.
BashLspSignature bash_lsp_signature_help(BashIndex *ix, int line, int col) {
    BashLspSignature sig = {.active_param = -1};
    Arena *a = &ix->parse.arena;
    LineContext ctx = context_at(a, line_at(ix, line), col);
    if (!ctx.words.len) return sig;
    StrView cmd = ctx.words.items[0];
    const BashFunctionDef *d = find_function(ix, cmd);
    if (d) {
        sig.label = function_signature(ix, d, &sig.params);
        sig.documentation = comment_above(ix, d->cmd->range.line);
        sig.found = true;
        size_t arg = ctx.words.len - 1;
        if (arg < sig.params.len)
            sig.active_param = (int)arg;
        else if (sig.params.len && sv_eq_cstr(array_last(&sig.params), "[args...]"))
            sig.active_param = (int)sig.params.len - 1;
        return sig;
    }
    const BashLspVocabEntry *e = bash_lsp_vocab_find(bash_lsp_builtin_vocab(), cmd);
    if (!e) return sig;
    StrView label = sv_from_cstr(e->synopsis);
    label = sv_sub(label, 0, sv_find(label, SV_LIT(" or "), 0));
    sig.found = true;
    sig.label = label;
    sig.documentation = sv_from_cstr(e->doc);
    size_t p = sv_find_char(label, ' ', 0);
    while (p < label.len) {
        while (p < label.len && label.ptr[p] == ' ')
            p++;
        if (p >= label.len) break;
        size_t q = p;
        if (label.ptr[p] == '[') {
            int depth = 0;
            while (q < label.len) {
                char ch = label.ptr[q++];
                if (ch == '[') depth++;
                if (ch == ']' && --depth == 0) break;
            }
        } else
            while (q < label.len && label.ptr[q] != ' ')
                q++;
        arena_push(a, &sig.params, sv_sub(label, p, q - p));
        p = q;
    }
    StrView tok = ctx.token;
    if (tok.len >= 2 && tok.ptr[0] == '-') {
        for (size_t i = 0; i < sig.params.len; i++) {
            StrView param = sig.params.items[i];
            if (sv_find(param, tok, 0) != SV_NPOS ||
                (sv_starts_with(param, SV_LIT("[-")) && sv_find_char(param, tok.ptr[1], 0) != SV_NPOS &&
                 sv_find_char(param, ' ', 0) == SV_NPOS)) {
                sig.active_param = (int)i;
                break;
            }
        }
    } else {
        size_t positional = 0, seen = 0;
        for (size_t i = 1; i < ctx.words.len; i++)
            if (!sv_starts_with(ctx.words.items[i], SV_LIT("-"))) positional++;
        for (size_t i = 0; i < sig.params.len; i++) {
            StrView param = sig.params.items[i];
            if (sv_starts_with(param, SV_LIT("[-"))) continue;
            if (seen == positional || sv_find(param, SV_LIT("..."), 0) != SV_NPOS) {
                sig.active_param = (int)i;
                break;
            }
            seen++;
        }
    }
    return sig;
}
