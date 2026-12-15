#include "tcl_lsp_help.h"

#include <ctype.h>

static void append_doc(Str *out, StrView doc, StrView path, int line) {
    if (doc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, doc);
    }
    if (path.len) {
        str_append_cstr(out, "\n\n*");
        str_append(out, path);
        str_appendf(out, ":%d*", line + 1);
    }
}

void tcl_lsp_help_api(const TclLspApi *api, Str *out) {
    str_append_cstr(out, "```tcl\n");
    str_append_cstr(out, api->usage);
    str_append_cstr(out, "\n```");
    append_doc(out, api->doc ? sv_from_cstr(api->doc) : (StrView){0}, (StrView){0}, 0);
}

void tcl_lsp_help_proc(bool method, StrView name, StrView label, StrView doc, StrView path, int line, Str *out) {
    str_append_cstr(out, method ? "```tcl\nmethod " : "```tcl\nproc ");
    str_append(out, name);
    str_append_cstr(out, " {");
    str_append(out, label);
    str_append_cstr(out, "}\n```");
    append_doc(out, doc, path, line);
}

void tcl_lsp_help_class(StrView name, const StrView *supers, size_t count, StrView doc,
                        StrView path, int line, Str *out) {
    str_append_cstr(out, "```tcl\noo::class create ");
    str_append(out, name);
    if (count) {
        str_append_cstr(out, " {superclass");
        for (size_t i = 0; i < count; ++i) {
            str_push(out, ' ');
            str_append(out, supers[i]);
        }
        str_push(out, '}');
    }
    str_append_cstr(out, "\n```");
    append_doc(out, doc, path, line);
}

void tcl_lsp_help_variable(StrView name, bool parameter, bool linked, bool procedure,
                           StrView scope, StrView doc, Str *out) {
    str_append_cstr(out, "```tcl\n");
    str_append_cstr(out, parameter ? "parameter" : linked ? "variable (linked)" :
                         procedure ? "local variable" : "variable");
    str_push(out, ' ');
    str_append(out, name);
    str_append_cstr(out, "\n```");
    if (procedure && scope.len) {
        str_append_cstr(out, "\n\nin `");
        str_append(out, scope);
        str_push(out, '`');
    }
    if (!procedure && doc.ptr) {
        str_append_cstr(out, "\n\n");
        str_append(out, doc);
    }
}

void tcl_lsp_help_signature_proc(StrView name, StrView label, StrView doc, const StrList *params,
                                 int arg, TclLspSignature *out) {
    str_append(&out->label, name);
    if (label.len) {
        str_push(&out->label, ' ');
        str_append(&out->label, label);
    }
    str_set(&out->documentation, doc);
    for (size_t i = 0; i < params->len; ++i) strlist_push(&out->params, str_view(&params->items[i]));
    out->active = arg;
}

void tcl_lsp_help_signature_api(const TclLspApi *api, StrView source, const TclLspSpan *words,
                                size_t count, int arg, TclLspSignature *out) {
    int skip = 1;
    if (count >= 2 && sv_eq_cstr(sv_from_cstr(api->kind), "ensemble")) {
        const TclLspSpan word = words[1];
        const StrView input = sv_sub(source, (size_t)word.start, (size_t)(word.end - word.start));
        const TclLspApi *sub = tcl_lsp_vocab_resolve(sv_from_cstr(api->name), input);
        if (sub) {
            api = sub;
            skip = 2;
            --arg;
        }
    }
    const StrView usage = sv_from_cstr(api->usage);
    str_set(&out->label, usage);
    if (api->doc) str_set(&out->documentation, sv_from_cstr(api->doc));
    tcl_lsp_usage_params(usage, skip, &out->params);
    out->active = arg < 0 ? 0 : arg;
}

void tcl_lsp_help_signature_free(TclLspSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
}

static StrView span_text(StrView source, TclLspSpan range) {
    return sv_sub(source, (size_t)range.start, (size_t)(range.end - range.start));
}

static const TclLspProcRecord *local_proc(const TclLspHelpContext *ctx, size_t id) {
    size_t count;
    const TclLspProcRecord *procs = tcl_lsp_records_procs(ctx->records, &count);
    return id < count ? &procs[id] : NULL;
}

static const TclLspApi *command_api(StrView name) {
    const TclLspApi *api = tcl_lsp_vocab_find(TCL_VOCAB_COMMAND, name);
    return api ? api : tcl_lsp_vocab_find(TCL_VOCAB_SUBCOMMAND, name);
}

static void local_hover(const TclLspProcRecord *proc, Str *out) {
    tcl_lsp_help_proc(proc->method, str_view(&proc->qname), str_view(&proc->params_label),
                      str_view(&proc->doc), (StrView){0}, 0, out);
}

static void proc_hover(const TclWorkspaceProc *proc, Str *out) {
    tcl_lsp_help_proc(proc->method, str_view(&proc->qname), str_view(&proc->params_label),
                      str_view(&proc->doc), str_view(&proc->path), proc->line, out);
}

static void class_hover(const TclWorkspaceClass *klass, Str *out) {
    TclLspWordViews supers = ARRAY_INIT;
    for (size_t i = 0; i < klass->supers.len; ++i) array_push(&supers, str_view(&klass->supers.items[i]));
    tcl_lsp_help_class(str_view(&klass->qname), supers.items, supers.len, str_view(&klass->doc),
                       str_view(&klass->path), klass->line, out);
    array_free(&supers);
}

static void find_files(const TclLspHelpContext *ctx, StrList *files, TclLspWordViews *paths) {
    tcl_lsp_workspace_search(ctx->workspace, ctx->path, ctx->lines, ctx->line_count, files);
    for (size_t i = 0; i < files->len; ++i) array_push(paths, str_view(&files->items[i]));
}

static bool external_hover(const TclLspHelpContext *ctx, StrView name, StrView ns, Str *out) {
    StrList files = {0};
    TclLspWordViews paths = ARRAY_INIT;
    find_files(ctx, &files, &paths);
    const TclWorkspaceProc *proc = tcl_workspace_find_proc(ctx->workspace, ctx->load, paths.items, paths.len, name, ns);
    const TclWorkspaceClass *klass = NULL;
    if (proc) {
        proc_hover(proc, out);
    } else {
        klass = tcl_workspace_find_class(ctx->workspace, ctx->load, paths.items, paths.len, name, ns);
        if (klass) class_hover(klass, out);
    }
    array_free(&paths);
    strlist_free(&files);
    return proc || klass;
}

static bool method_hover(const TclLspHelpContext *ctx, const TclLspCommandRecord *cmd, StrView word,
                          StrView ns, Str *out) {
    const StrView var = tcl_lsp_simple_var(span_text(ctx->source, cmd->words.items[0]));
    StrView klass = str_view(&cmd->name);
    if (!klass.len && var.len) klass = tcl_lsp_records_var_class(ctx->records, ctx->source, var, cmd->start);
    if (!klass.len && !var.len) return false;
    StrList files = {0};
    TclLspWordViews paths = ARRAY_INIT;
    find_files(ctx, &files, &paths);
    const TclWorkspaceProc *method = klass.len ?
        tcl_workspace_find_method(ctx->workspace, ctx->load, paths.items, paths.len, klass, word, ns) : NULL;
    if (method) {
        proc_hover(method, out);
    } else if (var.len) {
        TclWorkspaceMethods methods = ARRAY_INIT;
        tcl_workspace_find_methods(ctx->workspace, ctx->load, paths.items, paths.len, word, &methods);
        const size_t shown = methods.len < 5 ? methods.len : 5;
        for (size_t i = 0; i < shown; ++i) {
            if (i) str_append_cstr(out, "\n\n---\n\n");
            proc_hover(methods.items[i], out);
        }
        if (methods.len > shown) {
            str_appendf(out, "\n\n(%zu more classes define `", methods.len - shown);
            str_append(out, word);
            str_append_cstr(out, "`)");
        }
        array_free(&methods);
    }
    array_free(&paths);
    strlist_free(&files);
    return out->len != 0;
}

bool tcl_lsp_hover(const TclLspHelpContext *ctx, const TclLspSpan *functions, size_t count,
                   int offset, TclLspSpan *range, Str *out) {
    const TclLspProcRecord *proc = local_proc(ctx, tcl_lsp_proc_index_definition_at(ctx->procs, offset));
    if (proc) {
        local_hover(proc, out);
        *range = (TclLspSpan){proc->name_start, proc->name_end};
        return true;
    }
    int scope;
    StrView name;
    TclLspVarSite site;
    if (tcl_lsp_var_index_at(ctx->variables, offset, &scope, &name, &site)) {
        const TclLspScope *sc = tcl_lsp_scopes_get(ctx->scopes, scope);
        const TclLspVariable *var = tcl_lsp_var_find(ctx->variables, scope, name);
        const TclLspApi *api = tcl_lsp_vocab_find(TCL_VOCAB_VARIABLE, name);
        tcl_lsp_help_variable(name, var->param, var->linked, sc->kind == TCL_SCOPE_PROC, str_view(&sc->name),
                              api && api->doc ? sv_from_cstr(api->doc) : (StrView){0}, out);
        *range = (TclLspSpan){site.start, site.end};
        return true;
    }
    for (size_t i = 0; i < count; ++i) {
        const TclLspSpan span = functions[i];
        if (offset < span.start || offset > span.end) continue;
        const TclLspApi *api = tcl_lsp_vocab_find(TCL_VOCAB_FUNCTION, span_text(ctx->source, span));
        if (!api) return false;
        tcl_lsp_help_api(api, out);
        *range = span;
        return true;
    }
    const TclLspCommandRecord *cmd = tcl_lsp_command_at(ctx->records, offset, false);
    if (!cmd) return false;
    const StrView written = str_view(&cmd->name);
    const StrView builtin = tcl_lsp_builtin_name(written);
    const StrView ns = str_view(&tcl_lsp_scopes_get(ctx->scopes, cmd->scope)->ns);
    for (size_t i = 0; i < cmd->words.len && i < 2; ++i) {
        const TclLspSpan span = cmd->words.items[i];
        if (offset < span.start || offset > span.end) continue;
        *range = span;
        if (!i) {
            proc = local_proc(ctx, tcl_lsp_proc_index_resolve(ctx->procs, written, ns));
            if (proc) {
                local_hover(proc, out);
                return true;
            }
            const TclLspApi *api = command_api(builtin);
            if (api) {
                tcl_lsp_help_api(api, out);
                return true;
            }
            return written.len && external_hover(ctx, written, ns, out);
        }
        const StrView word = span_text(ctx->source, span);
        const TclLspApi *sub = tcl_lsp_vocab_resolve(builtin, word);
        if (sub) {
            tcl_lsp_help_api(sub, out);
            return true;
        }
        return (!written.len || (!command_api(builtin) &&
                                  tcl_lsp_proc_index_resolve(ctx->procs, written, ns) == SIZE_MAX)) &&
               word.len && isalpha((unsigned char)word.ptr[0]) && method_hover(ctx, cmd, word, ns, out);
    }
    return false;
}

bool tcl_lsp_signature(const TclLspHelpContext *ctx, int offset, TclLspSignature *out) {
    const TclLspCommandRecord *cmd = tcl_lsp_command_at(ctx->records, offset, true);
    if (!cmd) return false;
    const int arg = tcl_lsp_signature_argument(cmd->words.items, cmd->words.len, offset);
    const StrView name = str_view(&cmd->name);
    const StrView ns = str_view(&tcl_lsp_scopes_get(ctx->scopes, cmd->scope)->ns);
    const TclLspProcRecord *local = local_proc(ctx, tcl_lsp_proc_index_resolve(ctx->procs, name, ns));
    if (local) {
        tcl_lsp_help_signature_proc(str_view(&local->written), str_view(&local->params_label), str_view(&local->doc),
                                    &local->params, arg, out);
        return true;
    }
    const TclLspApi *api = command_api(tcl_lsp_builtin_name(name));
    if (api) {
        tcl_lsp_help_signature_api(api, ctx->source, cmd->words.items, cmd->words.len, arg, out);
        return true;
    }
    if (!name.len) return false;
    StrList files = {0};
    TclLspWordViews paths = ARRAY_INIT;
    find_files(ctx, &files, &paths);
    const TclWorkspaceProc *proc = tcl_workspace_find_proc(ctx->workspace, ctx->load, paths.items, paths.len, name, ns);
    if (proc)
        tcl_lsp_help_signature_proc(str_view(&proc->written), str_view(&proc->params_label), str_view(&proc->doc),
                                    &proc->params, arg, out);
    array_free(&paths);
    strlist_free(&files);
    return proc != NULL;
}
