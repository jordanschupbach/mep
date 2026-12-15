#include "nix_lsp_signature.h"

#include <ctype.h>

typedef NixAstNode Node;

static bool attached(StrView between) {
    bool newline = false;
    for (size_t i = 0; i < between.len; ++i) {
        const char c = between.ptr[i];
        if (c == '\n') {
            if (newline) return false;
            newline = true;
        } else if (c != ' ' && c != '\t' && c != '\r') return false;
    }
    return true;
}

Str nix_lsp_doc_comment(NixLspText text, const NixParseResult *parse, int start) {
    ARRAY(const NixParseComment *) run = ARRAY_INIT;
    int at = start;
    for (size_t i = parse->comment_count; i > 0; --i) {
        const NixParseComment *comment = &parse->comments[i - 1];
        if (comment->end > at) continue;
        if (!attached(nix_lsp_slice(text, comment->end, at))) break;
        array_push(&run, comment);
        at = comment->start;
        if (comment->block) break;
    }
    Str out = STR_INIT;
    for (size_t i = run.len; i > 0; --i) {
        const NixParseComment *comment = run.items[i - 1];
        StrView body = nix_lsp_slice(text, comment->start, comment->end);
        if (comment->block) {
            const size_t prefix = comment->doc ? 3 : 2;
            if (body.len >= prefix + 2) body = sv_sub(body, prefix, body.len - prefix - 2);
        } else if (body.len) {
            body = sv_tail(body, body.len > 1 && body.ptr[1] == ' ' ? 2 : 1);
        }
        if (out.len) str_push(&out, '\n');
        str_append(&out, body);
    }
    array_free(&run);
    size_t first = 0, last = out.len;
    while (first < last && (out.ptr[first] == '\n' || out.ptr[first] == ' ')) ++first;
    while (last > first && (out.ptr[last - 1] == '\n' || out.ptr[last - 1] == ' ')) --last;
    if (first != 0 || last != out.len) str_set(&out, sv_sub(str_view(&out), first, last - first));
    return out;
}

Str nix_lsp_builtin_signature(const NixLspBuiltin *builtin) {
    Str label = STR_INIT;
    str_append(&label, SV_LIT("builtins."));
    str_append(&label, sv_from_cstr(builtin->name));
    if (builtin->args[0]) {
        str_push(&label, ' ');
        str_append(&label, sv_from_cstr(builtin->args));
    }
    return label;
}

typedef struct CallSearch {
    int offset, before_space;
    const Node *call, *head;
} CallSearch;

static bool find_call(Node *node, void *context) {
    CallSearch *search = context;
    if (node->kind == NIX_AST_CALL && node->start < search->offset &&
        (search->offset <= node->end || node->end == search->before_space)) {
        const Node *old = search->call;
        if (!old || node->end - node->start <= old->end - old->start) search->call = node;
    }
    if ((node->kind == NIX_AST_VAR || node->kind == NIX_AST_SELECT) && node->end == search->before_space)
        search->head = node;
    return true;
}

static int active_param(const Node *call, int off, int before_space) {
    if (call->end == before_space && before_space < off) return (int)call->kids.len - 1;
    int count = 0;
    for (size_t i = 1; i < call->kids.len; ++i) {
        const Node *arg = call->kids.items[i];
        if (arg->start <= off && off <= arg->end && off < call->end) return (int)i - 1;
        if (arg->end <= off) ++count;
    }
    return count;
}

static void builtin_params(NixSignature *signature, const NixLspBuiltin *builtin) {
    signature->builtin = builtin;
    signature->label = nix_lsp_builtin_signature(builtin);
    const StrView args = sv_from_cstr(builtin->args);
    for (size_t i = 0; i < args.len;) {
        size_t end = sv_find_char(args, ' ', i);
        if (end == SV_NPOS) end = args.len;
        strlist_push(&signature->params, sv_sub(args, i, end - i));
        i = end + 1;
    }
}

static void append_param(NixSignature *signature, const Node *lambda) {
    Str param = STR_INIT;
    if (lambda->has_formals) {
        if (lambda->arg.len) {
            str_append(&param, lambda->arg);
            str_append(&param, SV_LIT(" @ "));
        }
        str_append(&param, SV_LIT("{ "));
        for (size_t i = 0; i < lambda->formals.len; ++i) {
            const NixAstFormal *formal = &lambda->formals.items[i];
            if (i) str_append(&param, SV_LIT(", "));
            str_append(&param, formal->name);
            if (formal->def) str_append(&param, SV_LIT(" ? …"));
        }
        if (lambda->ellipsis) str_append(&param, lambda->formals.len ? SV_LIT(", ...") : SV_LIT("..."));
        str_append(&param, SV_LIT(" }"));
    } else {
        str_append(&param, lambda->arg);
    }
    strlist_push(&signature->params, str_view(&param));
    str_append(&signature->label, str_view(&param));
    str_append(&signature->label, SV_LIT(": "));
    str_free(&param);
}

NixSignature nix_lsp_signature_at(NixLspText text, const NixParseResult *parse, const NixLspIndex *index, int offset) {
    NixSignature signature = {0};
    int before_space = offset;
    while (before_space > 0 && isspace((unsigned char)text.source.ptr[before_space - 1])) --before_space;
    CallSearch search = {.offset = offset, .before_space = before_space};
    nix_lsp_walk(parse->root, find_call, &search);

    const Node *head = search.call ? search.call->kids.items[0] : before_space < offset ? search.head : NULL;
    if (!head) return signature;
    const int count = search.call ? active_param(search.call, offset, before_space) : 0;
    const NixLspBuiltin *builtin = NULL;
    const NixDef *def = NULL;
    if (head->kind == NIX_AST_VAR) {
        const NixUse *use = nix_lsp_use_of(index, head);
        def = use ? use->def : NULL;
        if (def && def->kind == NIX_DEF_BUILTIN) builtin = def->builtin;
    } else if (head->kind == NIX_AST_SELECT && head->e && head->e->kind == NIX_AST_VAR &&
               sv_eq_cstr(head->e->name, "builtins") && head->path.len == 1 && !head->path.items[0].dynamic) {
        builtin = nix_lsp_find_builtin(head->path.items[0].name);
    }
    if (builtin) {
        builtin_params(&signature, builtin);
    } else if (def && (def->kind == NIX_DEF_LET || def->kind == NIX_DEF_REC) &&
               def->value && def->value->kind == NIX_AST_LAMBDA) {
        str_append(&signature.label, head->name);
        str_append(&signature.label, SV_LIT(" = "));
        for (const Node *lambda = def->value; lambda && lambda->kind == NIX_AST_LAMBDA; lambda = lambda->body)
            append_param(&signature, lambda);
        str_append(&signature.label, SV_LIT("…"));
        signature.documentation = nix_lsp_doc_comment(text, parse, def->binding_start);
    }
    if ((size_t)count < signature.params.len) {
        signature.found = true;
        signature.active_param = count;
    }
    return signature;
}

void nix_lsp_signature_free(NixSignature *signature) {
    str_free(&signature->label);
    strlist_free(&signature->params);
    str_free(&signature->documentation);
}
