#include "bash_lsp_index_scan.h"

#include "bash_lsp_vocab.h"
#include "base/map.h"
#include "base/mem.h"
#include "bash_parse_lex.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static bool name_byte(char ch) {
    return isalnum((unsigned char)ch) || ch == '_';
}

void bash_index_string_refs(StrView text, void (*visit)(void *context, StrView name), void *context) {
    for (size_t i = 0; i + 1 < text.len; ++i) {
        if (text.ptr[i] != '$') continue;
        size_t start = i + 1;
        if (text.ptr[start] == '{') ++start;
        if (start < text.len && text.ptr[start] == '!') ++start;
        size_t end = start;
        while (end < text.len && name_byte(text.ptr[end])) ++end;
        if (end > start && !isdigit((unsigned char)text.ptr[start])) {
            visit(context, sv_make(text.ptr + start, end - start));
        }
    }
}

bool bash_index_arithmetic_ref(StrView text, size_t *cursor, BashIndexArithmeticRef *out) {
    size_t pos = *cursor;
    while (pos < text.len) {
        const char ch = text.ptr[pos];
        if (bash_lex_is_name_start(ch)) {
            size_t end = pos + 1;
            while (end < text.len && name_byte(text.ptr[end])) ++end;
            const char op = end < text.len ? text.ptr[end] : '\0';
            const bool has_next = end + 1 < text.len;
            const char next = has_next ? text.ptr[end + 1] : '\0';
            const bool assigned = (op == '=' && next != '=') ||
                                  (has_next && strchr("+-*/%", op) && next == '=') ||
                                  ((op == '+' || op == '-') && next == op);
            *out = (BashIndexArithmeticRef){pos, sv_make(text.ptr + pos, end - pos), assigned};
            *cursor = end;
            return true;
        }
        ++pos;
        if (isdigit((unsigned char)ch)) {
            while (pos < text.len && (isalnum((unsigned char)text.ptr[pos]) || text.ptr[pos] == '#')) ++pos;
        }
    }
    *cursor = pos;
    return false;
}

bool bash_index_is_plain_literal(StrView text) {
    return sv_find_char(text, '\\', 0) == SV_NPOS && sv_find_char(text, '\'', 0) == SV_NPOS &&
           sv_find_char(text, '"', 0) == SV_NPOS;
}

StrView bash_index_option_letters(StrView text) {
    if (text.len < 2 || (text.ptr[0] != '-' && text.ptr[0] != '+') || sv_eq_cstr(text, "--")) return SV_LIT("");
    return sv_make(text.ptr + 1, text.len - 1);
}

int bash_index_first_nonblank(StrView line) {
    for (size_t i = 0; i < line.len; ++i) {
        if (!bash_lex_is_blank(line.ptr[i])) return (int)i;
    }
    return -1;
}

bool bash_index_known_variable(StrView name) {
    if (bash_lsp_vocab_find(bash_lsp_variable_vocab(), name)) return true;
    static const char *const env[] = {"USER", "LOGNAME", "TERM", "EDITOR", "VISUAL", "PAGER",
        "DISPLAY", "MAIL", "SHELL", "TZ", "COLORTERM", "SSH_AUTH_SOCK", "LD_LIBRARY_PATH",
        "MANPATH", "INFOPATH", "PYTHONPATH", "CC", "CXX", "CFLAGS", "LDFLAGS", "MAKEFLAGS",
        "HISTCONTROL", "HISTFILESIZE", "HISTIGNORE", "HISTTIMEFORMAT", "INPUTRC", "FIGNORE",
        "FUNCNEST", "TIMEFORMAT", "auto_resume", "histchars", "POSIXLY_CORRECT", "EXECIGNORE",
        "READLINE_POINT", "READLINE_MARK", "COMP_KEY", "COMP_TYPE", "COMP_WORDBREAKS",
        "COPROC", "ENV", "EMACS", "INSIDE_EMACS", "NO_COLOR", "CI", "GITHUB_ACTIONS"};
    for (size_t i = 0; i < sizeof(env) / sizeof(env[0]); ++i) {
        if (sv_eq_cstr(name, env[i])) return true;
    }
    return sv_starts_with(name, SV_LIT("LC_")) || sv_starts_with(name, SV_LIT("XDG_")) ||
           sv_starts_with(name, SV_LIT("BASH_"));
}

BashIndexDeclaration bash_index_declaration(StrView command, bool in_function) {
    return (BashIndexDeclaration){
        .local = in_function && (sv_eq_cstr(command, "local") || sv_eq_cstr(command, "declare") ||
                                 sv_eq_cstr(command, "typeset")),
        .readonly = sv_eq_cstr(command, "readonly"),
        .exported = sv_eq_cstr(command, "export"),
    };
}

void bash_index_declaration_option(BashIndexDeclaration *declaration, StrView word) {
    const StrView letters = bash_index_option_letters(word);
    if (!letters.len) return;
    const bool on = word.ptr[0] == '-';
    for (size_t i = 0; i < letters.len; ++i) {
        switch (letters.ptr[i]) {
            case 'g': if (on) declaration->local = false; break;
            case 'A':
                if (on) declaration->associative = true;
                declaration->array = on;
                break;
            case 'a': declaration->array = on; break;
            case 'r': declaration->readonly = on; break;
            case 'x': declaration->exported = on; break;
            case 'n': declaration->nameref = on; break;
            case 'i': declaration->integer = on; break;
            case 'f':
            case 'F': declaration->functions = true; break;
            case 'p': declaration->print = true; break;
            default: break;
        }
    }
}

BashIndexOperandKind bash_index_read_operand(StrView word, bool names, bool has_next) {
    if (names || word.len < 2 || word.ptr[0] != '-') return BASH_INDEX_OPERAND_NAME;
    if (sv_eq_cstr(word, "--")) return BASH_INDEX_OPERAND_END_OPTIONS;
    for (size_t i = 1; i < word.len; ++i) {
        if (!strchr("adinNptu", word.ptr[i])) continue;
        if (i + 1 == word.len && has_next) {
            return word.ptr[i] == 'a' ? BASH_INDEX_OPERAND_ARRAY : BASH_INDEX_OPERAND_SKIP_VALUE;
        }
        break;
    }
    return BASH_INDEX_OPERAND_OPTION;
}

BashIndexOperandKind bash_index_mapfile_operand(StrView word, bool has_next) {
    if (word.len < 2 || word.ptr[0] != '-') return BASH_INDEX_OPERAND_NAME;
    const char last = word.ptr[word.len - 1];
    if (has_next && strchr("dnOsuCc", last)) {
        return last == 'C' ? BASH_INDEX_OPERAND_CALLBACK : BASH_INDEX_OPERAND_SKIP_VALUE;
    }
    return BASH_INDEX_OPERAND_OPTION;
}

static StrView shebang_word(StrView *input) {
    size_t start = 0;
    while (start < input->len && bash_lex_is_blank(input->ptr[start])) ++start;
    size_t end = start;
    while (end < input->len && !bash_lex_is_blank(input->ptr[end])) ++end;
    const StrView word = sv_make(input->ptr + start, end - start);
    *input = sv_make(input->ptr + end, input->len - end);
    return word;
}

BashIndexShebang bash_index_shebang(StrView line) {
    BashIndexShebang shebang = {0};
    if (!sv_starts_with(line, SV_LIT("#!"))) return shebang;
    shebang.present = true;
    StrView rest = sv_make(line.ptr + 2, line.len - 2);
    StrView program = shebang_word(&rest);
    if (sv_find(line, SV_LIT("/env"), 0) != SV_NPOS) {
        while (rest.len && bash_lex_is_blank(rest.ptr[0])) rest = sv_make(rest.ptr + 1, rest.len - 1);
        if (sv_starts_with(rest, SV_LIT("-S"))) rest = sv_make(rest.ptr + 2, rest.len - 2);
        program = shebang_word(&rest);
    }
    const size_t slash = sv_rfind_char(program, '/');
    if (slash != SV_NPOS) program = sv_make(program.ptr + slash + 1, program.len - slash - 1);
    shebang.posix = sv_eq_cstr(program, "sh") || sv_eq_cstr(program, "dash") ||
                    sv_eq_cstr(program, "ash") || sv_eq_cstr(program, "posh");
    while (rest.len) {
        const StrView flag = shebang_word(&rest);
        if (flag.len > 1 && flag.ptr[0] == '-' && flag.ptr[1] != '-' && sv_find_char(flag, 'e', 0) != SV_NPOS) {
            shebang.errexit = true;
            break;
        }
    }
    return shebang;
}

struct BashIndexScopes {
    IntMap functions;
};

typedef struct BashIndexVariable {
    BashIndexVarInfo info;
    bool local;
    bool has_info;
} BashIndexVariable;

BashIndexScopes *bash_index_scopes_new(void) {
    BashIndexScopes *scopes = xmalloc(sizeof(*scopes));
    intmap_init(&scopes->functions, sizeof(StrMap));
    return scopes;
}

void bash_index_scopes_free(BashIndexScopes *scopes) {
    if (!scopes) return;
    for (size_t i = 0; i < intmap_len(&scopes->functions); ++i) {
        strmap_free(intmap_value_at(&scopes->functions, i));
    }
    intmap_free(&scopes->functions);
    free(scopes);
}

static BashIndexVariable *put_variable(BashIndexScopes *scopes, const void *scope, StrView name) {
    bool added;
    StrMap *variables = intmap_put(&scopes->functions, (uint64_t)(uintptr_t)scope, &added);
    if (added) strmap_init(variables, sizeof(BashIndexVariable));
    return strmap_put(variables, name, NULL);
}

static const BashIndexVariable *get_variable(const BashIndexScopes *scopes, const void *scope, StrView name) {
    const StrMap *variables = intmap_get(&scopes->functions, (uint64_t)(uintptr_t)scope);
    return variables ? strmap_get(variables, name) : NULL;
}

void bash_index_add_local(BashIndexScopes *scopes, const void *function, StrView name) {
    put_variable(scopes, function, name)->local = true;
}

bool bash_index_has_local(const BashIndexScopes *scopes, const void *function, StrView name) {
    const BashIndexVariable *variable = get_variable(scopes, function, name);
    return variable && variable->local;
}

void bash_index_merge_var(BashIndexScopes *scopes, const void *scope, StrView name, BashIndexVarInfo flags) {
    BashIndexVariable *variable = put_variable(scopes, scope, name);
    variable->has_info = true;
    BashIndexVarInfo *info = &variable->info;
    info->array = info->array || flags.array;
    info->scalar = info->scalar || flags.scalar;
    info->readonly = info->readonly || flags.readonly;
    info->exported = info->exported || flags.exported;
    info->nameref = info->nameref || flags.nameref;
    info->integer = info->integer || flags.integer;
}

const BashIndexVarInfo *bash_index_find_var(const BashIndexScopes *scopes, const void *scope, StrView name) {
    const BashIndexVariable *variable = get_variable(scopes, scope, name);
    return variable && variable->has_info ? &variable->info : NULL;
}

BashIndexBuiltin bash_index_builtin(StrView name) {
    static const struct {
        const char *name;
        BashIndexBuiltin builtin;
    } builtins[] = {
        {"local", BASH_INDEX_DECLARATION}, {"declare", BASH_INDEX_DECLARATION},
        {"typeset", BASH_INDEX_DECLARATION}, {"export", BASH_INDEX_DECLARATION},
        {"readonly", BASH_INDEX_DECLARATION}, {"read", BASH_INDEX_READ},
        {"mapfile", BASH_INDEX_MAPFILE}, {"readarray", BASH_INDEX_MAPFILE},
        {"getopts", BASH_INDEX_GETOPTS}, {"printf", BASH_INDEX_PRINTF}, {"wait", BASH_INDEX_WAIT},
        {"unset", BASH_INDEX_UNSET}, {"eval", BASH_INDEX_EVAL}, {"bash", BASH_INDEX_EVAL},
        {"sh", BASH_INDEX_EVAL}, {"su", BASH_INDEX_EVAL}, {"ssh", BASH_INDEX_EVAL},
        {"source", BASH_INDEX_SOURCE}, {".", BASH_INDEX_SOURCE}, {"set", BASH_INDEX_SET},
        {"complete", BASH_INDEX_COMPLETE}, {"compgen", BASH_INDEX_COMPLETE}, {"compopt", BASH_INDEX_COMPLETE},
        {"trap", BASH_INDEX_TRAP}, {"test", BASH_INDEX_TEST}, {"[", BASH_INDEX_TEST}, {"let", BASH_INDEX_LET},
    };
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        if (sv_eq_cstr(name, builtins[i].name)) return builtins[i].builtin;
    }
    return BASH_INDEX_OTHER;
}

bool bash_index_errexit_option(StrView word, StrView next) {
    if (word.len < 2 || word.ptr[0] != '-') return false;
    if (word.ptr[word.len - 1] == 'o' && sv_eq_cstr(next, "errexit")) return true;
    return word.ptr[1] != '-' && sv_find_char(word, 'e', 0) != SV_NPOS && sv_find_char(word, 'o', 0) == SV_NPOS;
}
