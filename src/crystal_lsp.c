// Crystal language-server requests share one analysis arena per document query.
#include "crystal_lsp.h"
#include <sys/stat.h>
#include <ctype.h>
#include "crystal_lsp_analysis.h"
#include "crystal_lsp_diagnostics.h"
#include "crystal_lsp_format.h"
#include "crystal_lsp_folds.h"
#include "crystal_lsp_positions.h"
#include "crystal_lsp_outline.h"
#include "crystal_lsp_completion.h"
#include "crystal_lsp_type_text.h"
#include "crystal_lsp_stdlib_lookup.h"
#include "crystal_syntax.h"
typedef struct {
    Str text;
} RenderedText;
typedef struct {
    StrView name, signature, params, ret, doc, owner;
    bool class_method, is_macro;
    StrView path;
    CrRange range;
} MethodInfo;
typedef ARRAY(MethodInfo) Methods;
typedef ARRAY(const Local *) Locals;
typedef struct {
    int start, end;
    StrView prefix;
    char before;
    int before_col;
} CursorWord;
typedef struct {
    CrystalNameKind kind;
    StrView name, owner;
    const CrNode *node;
} NameOcc;
typedef struct {
    StrView type;
    bool class_side;
} ReceiverType;
typedef struct {
    CrystalTargetKind kind;
    int local;
    const CrystalNameOccurrence *name;
    CrRange range;
} Target;
typedef struct {
    bool found;
    StrView text, path;
    CrRange range;
} TypeInfo;
typedef struct {
    bool found;
    CrRange range;
    StrView placeholder;
} CrLspRenameTarget;
static StrView ParamsOf(StrView signature) {
    const StrView params = crystal_lsp_signature_params(sv_make(signature.ptr, signature.len));
    return sv_make(params.ptr ? params.ptr : "", params.len);
}
static MethodInfo FromStd(Arena *arena, CrystalStdMethod m) {
    MethodInfo mi = (MethodInfo){0};
    mi.name = sv_from_cstr(m.name);
    RenderedText signature = (RenderedText){0};
    crystal_std_method_signature(&signature.text, &m);
    mi.signature = cr_take(arena, &signature.text);
    mi.params = ParamsOf(sv_from_cstr(m.args));
    mi.ret = sv_from_cstr(m.ret);
    mi.doc = sv_from_cstr(m.doc);
    mi.owner = sv_from_cstr(m.owner);
    mi.class_method = m.kind == 1;
    mi.is_macro = m.kind == 2;
    mi.path = SV_LIT("<stdlib>");
    return mi;
}
static MethodInfo FromDef(Def d, StrView path) {
    MethodInfo mi = (MethodInfo){0};
    mi.name = d.name;
    mi.signature = d.signature;
    mi.params = ParamsOf(d.signature);
    mi.ret = d.ret;
    mi.doc = d.doc;
    mi.owner = d.owner;
    mi.class_method = d.class_method;
    mi.is_macro = sv_eq(d.kind, SV_LIT("macro"));
    mi.path = path;
    mi.range = d.range;
    return mi;
}
static MethodInfo FromProject(CrystalProjectDefinition def) {
    MethodInfo method = (MethodInfo){0};
    method.name = (def.name);
    method.signature = (def.signature);
    method.params = ParamsOf(method.signature);
    method.ret = (def.ret);
    method.doc = (def.doc);
    method.owner = (def.owner);
    method.class_method = def.class_method;
    method.is_macro = sv_eq_cstr(def.kind, "macro");
    method.path = (def.path);
    CrystalDiagRange range = def.range;
    method.range = range;
    return method;
}
static bool IsMethodKind(StrView kind) { return crystal_lsp_method_kind(sv_make(kind.ptr, kind.len)); }
typedef struct {
    Analysis *analysis;
    const CrystalProjectDefinitions *project;
    Methods *result;
} CrLookupMethodsContext;
static CrystalAncestorDefinition LookupMethods_definition(const void *data, bool from_project, size_t index) {
    CrLookupMethodsContext state = (*((const CrLookupMethodsContext *)data));
    if (from_project) {
        CrystalProjectDefinition def = state.project->items[index];
        return (CrystalAncestorDefinition){def.name,  def.kind,         def.superclass,
                                           def.owner, def.includes.len, def.class_method};
    }
    Def def = state.analysis->defs.items[index];
    return (CrystalAncestorDefinition){(def.name),  (def.kind),       (def.superclass),
                                       (def.owner), def.includes.len, def.class_method};
}
static StrView LookupMethods_included(const void *data, bool from_project, size_t definition, size_t index) {
    CrLookupMethodsContext state = (*((const CrLookupMethodsContext *)data));
    if (from_project)
        return str_view(&state.project->items[definition].includes.items[index]);
    return (state.analysis->defs.items[definition].includes.items[index]);
}
static void LookupMethods_user_method(void *data, bool from_project, size_t index) {
    CrLookupMethodsContext *state = ((CrLookupMethodsContext *)data);
    arena_push(&state->analysis->ast.arena, state->result,
               (from_project ? FromProject(state->project->items[index])
                             : FromDef(state->analysis->defs.items[index], SV_LIT(""))));
}
static void LookupMethods_std_method(void *data, const CrystalStdMethod *method) {
    arena_push(&((CrLookupMethodsContext *)data)->analysis->ast.arena, ((CrLookupMethodsContext *)data)->result,
               (FromStd(&((CrLookupMethodsContext *)data)->analysis->ast.arena, (*method))));
}
static void LookupMethods_constructor(void *data) {
    CrLookupMethodsContext *ctx = data;
    arena_push(&ctx->analysis->ast.arena, ctx->result,
               ((MethodInfo){.name = SV_LIT("new"), .signature = SV_LIT("def self.new")}));
}
static Methods LookupMethods(Analysis *a, const CrystalProjectDefinitions *project, CrystalMethodQuery query,
                             bool named) {
    Methods out = (Methods){0};
    CrLookupMethodsContext context = (CrLookupMethodsContext){.analysis = a, .project = project, .result = &out};
    static const CrystalMemberSearchOps ops = {
        LookupMethods_definition, LookupMethods_included,    LookupMethods_user_method,
        LookupMethods_std_method, LookupMethods_constructor,
    };
    const size_t project_count = project ? project->len : 0;
    if (named)
        crystal_lsp_methods_for(query, a->defs.len, project_count, &ops, &context);
    else
        crystal_lsp_members(query.type, query.class_side, a->defs.len, project_count, &ops, &context);
    return out;
}
static Methods MembersOf(StrView type, bool class_side, Analysis *a, const CrystalProjectDefinitions *project) {
    return LookupMethods(a, project, (CrystalMethodQuery){{0}, (type), false, false, class_side}, false);
}
static CursorWord WordAt(StrView s, int col) {
    const CrystalCursorWord word = crystal_lsp_cursor_word(sv_make(s.ptr, s.len), col);
    return (CursorWord){word.start, word.end,
                        sv_sub(s, (size_t)word.prefix_start, (size_t)(word.prefix_end - word.prefix_start)),
                        word.before, word.before_col};
}
typedef struct {
    Analysis *analysis;
    Locals *result;
} CrVisibleLocalsContext;
static CrystalBindingScope VisibleLocals_callback(const void *data, int index) {
    return bindings(&((const CrVisibleLocalsContext *)data)->analysis->scopes.items[((size_t)index)]);
}
static CrystalBindingLocal VisibleLocals_callback_2(const void *data, int index) {
    Local local = ((const CrVisibleLocalsContext *)data)->analysis->locals.items[((size_t)index)];
    return (CrystalBindingLocal){sv_make(local.name.ptr, local.name.len), local.def_range.start_line,
                                 local.def_range.start_col};
}
static void VisibleLocals_callback_3(void *data, int index) {
    CrVisibleLocalsContext *state = ((CrVisibleLocalsContext *)data);
    arena_push(&state->analysis->ast.arena, state->result, (&state->analysis->locals.items[((size_t)index)]));
}
static Locals VisibleLocals(Analysis *a, int line, int col) {
    Locals out = (Locals){0};
    CrVisibleLocalsContext context = (CrVisibleLocalsContext){.analysis = a, .result = &out};
    crystal_lsp_visible_bindings(ScopeAt(a, line, col), line, col, VisibleLocals_callback, VisibleLocals_callback_2,
                                 VisibleLocals_callback_3, &context);
    return out;
}
static StrView EnclosingOwner(Analysis *a, int line, int col) {
    const int s = ScopeAt(a, line, col);
    return a->scopes.items[((size_t)s)].owner;
}
static StrView LocalType(Analysis *a, Local l) {
    if (l.declared_type)
        return TypeText(&a->ast.arena, l.declared_type);
    if (l.first_value)
        return InferType(a, l.first_value, 0);
    return SV_LIT("");
}
static NameOcc ReadName(CrystalNameOccurrence row) {
    CrystalNamedReference occurrence = row.name;
    return (NameOcc){((CrystalNameKind)occurrence.kind), (occurrence.name), (occurrence.owner),
                     ((const CrNode *)row.node)};
}
typedef struct {
    Analysis *analysis;
    StrView rendered;
} CrIvarTypeContext;

static CrystalMemberDefinition IvarType_definition(const void *data, size_t index) {
    Def def = ((const CrIvarTypeContext *)data)->analysis->defs.items[index];

    return (CrystalMemberDefinition){def.kind, def.name, def.owner, def.ret};
}
static bool IvarType_declared_type(void *data, const void *node, StrView *type) {
    const CrNode *declaration = ((const CrNode *)node);
    if (!(declaration->kind == CRYSTAL_NODE_TypeDeclaration))
        return false;
    CrIvarTypeContext *state = ((CrIvarTypeContext *)data);
    state->rendered = TypeText(&state->analysis->ast.arena, declaration->declared_type);
    (*type) = sv_make(state->rendered.ptr, state->rendered.len);
    return true;
}
static StrView IvarType_assigned_type(void *data, const void *node) {
    const CrNode *assignment = ((const CrNode *)node);
    if (!(assignment->kind == CRYSTAL_NODE_Assign))
        return (StrView){0};
    CrIvarTypeContext *state = ((CrIvarTypeContext *)data);
    state->rendered = InferType(state->analysis, assignment->value_node, 0);
    return sv_make(state->rendered.ptr, state->rendered.len);
}
static StrView IvarType(Analysis *a, StrView owner, StrView ivar) {
    CrIvarTypeContext context = (CrIvarTypeContext){.analysis = a, .rendered = (StrView){0}};
    static const CrystalMemberTypeOps ops = {
        IvarType_definition,
        IvarType_declared_type,
        IvarType_assigned_type,
    };
    const StrView type = crystal_lsp_ivar_type(&a->names, a->defs.len, sv_make(owner.ptr, owner.len),
                                               sv_make(ivar.ptr, ivar.len), &ops, &context);
    return (type);
}
static CrystalMethodReturn MethodRet_callback(const void *data, size_t index) {
    MethodInfo method = ((const Methods *)data)->items[index];
    return (CrystalMethodReturn){(method.name), (method.ret)};
}
static StrView MethodRet(StrView type, StrView name, bool class_side, Analysis *a,
                         const CrystalProjectDefinitions *project) {
    const Methods methods = MembersOf(type, class_side, a, project);
    RenderedText output = (RenderedText){0};
    crystal_lsp_method_return(&output.text, (type), (name), class_side, methods.len, MethodRet_callback, &methods);
    return cr_take(&a->ast.arena, &output.text);
}
typedef struct {
    Analysis *analysis;
    const CrystalProjectDefinitions *project;
    int line, column;
} CrResolveReceiverContext;
static void ResolveReceiver_newline(void *data, Str *output, StrView first, bool member) {
    CrResolveReceiverContext state = (*((const CrResolveReceiverContext *)data));
    Analysis *analysis = state.analysis;
    const StrView name_view = (first);
    StrView type = SV_LIT("");
    if (member) {
        type = IvarType(analysis, EnclosingOwner(analysis, state.line, state.column), name_view);
    } else if (sv_eq(name_view, SV_LIT("self"))) {
        type = EnclosingOwner(analysis, state.line, state.column);
    } else {
        Locals listitem1 = VisibleLocals(analysis, state.line, state.column);
        for (size_t item1 = 0; item1 < listitem1.len; ++item1) {
            const Local *local = listitem1.items[item1];
            {
                if (sv_eq(local->name, name_view))
                    type = LocalType(analysis, (*local));
            }
        }
        if ((!type.len)) {
            type = MethodRet(EnclosingOwner(analysis, state.line, state.column), name_view, false, analysis,
                             state.project);
        }
        if ((!type.len)) {
            for (size_t item2 = 0; item2 < analysis->defs.len; ++item2) {
                Def def = analysis->defs.items[item2];
                {
                    if (sv_eq(def.name, name_view) && def.ret.len && IsMethodKind(def.kind))
                        type = def.ret;
                }
            }
        }
        if ((!type.len)) {
            size_t count = 0;
            const CrystalStdMethod *methods = crystal_std_owner_methods(SV_LIT(""), &count);
            for (size_t i = 0; i < count; ++i) {
                if (sv_eq(sv_from_cstr(methods[i].name), name_view) && (*methods[i].ret)) {
                    type = sv_from_cstr(methods[i].ret);
                    break;
                }
            }
        }
    }
    str_append(output, (type));
}
static void ResolveReceiver_consume(void *data, Str *output, StrView type, StrView method, bool class_side) {
    CrResolveReceiverContext state = (*((const CrResolveReceiverContext *)data));
    const StrView result = MethodRet((type), (method), class_side, state.analysis, state.project);
    str_append(output, (result));
}
static ReceiverType ResolveReceiver(Analysis *a, StrView text_in, int line, int col,
                                    const CrystalProjectDefinitions *project) {
    CrResolveReceiverContext context =
        (CrResolveReceiverContext){.analysis = a, .project = project, .line = line, .column = col};
    static const CrystalReceiverOps ops = {
        ResolveReceiver_newline,
        ResolveReceiver_consume,
    };
    RenderedText type = (RenderedText){0};
    const bool class_side = crystal_lsp_resolve_receiver(&type.text, (text_in), &ops, &context);
    return (ReceiverType){cr_take(&a->ast.arena, &type.text), class_side};
}
static CrystalMethodText DescribeMethod(MethodInfo method) {
    return (CrystalMethodText){(method.signature), (method.owner), (method.doc)};
}
static StrView MethodDoc(Arena *arena, MethodInfo method) {
    RenderedText rendered = (RenderedText){0};
    crystal_lsp_method_doc(&rendered.text, DescribeMethod(method));
    return cr_take(arena, &rendered.text);
}
static CrystalProjectNode IndexProjectDocument_read(const void *data) {
    CrNode node = (*((const CrNode *)data));
    return (CrystalProjectNode){node.kind, node.name_node,
                                (node.kind == CRYSTAL_NODE_VisibilityModifier) ? node.exp : node.body, node.exps.len};
}
static const void *IndexProjectDocument_statement(const void *data, size_t index) {
    return ((const CrNode *)data)->exps.items[index];
}
static void IndexProjectDocument_render(Str *output, const void *data) {
    Arena arena = {0};
    str_append(output, TypeText(&arena, data));
    arena_free(&arena);
}
static CrystalProjectDefinition IndexProjectDocument_callback(const void *data, size_t index) {
    Def def = ((const Analysis *)data)->defs.items[index];
    CrRange range = def.range;
    return (CrystalProjectDefinition){(def.kind), (def.owner),      (def.name), (def.signature),  (def.doc),
                                      (def.ret),  (def.superclass), {0},        def.class_method, range,
                                      {0}};
}
static void IndexProjectDocument(CrystalProjectDefinitions *project, StrView path, Analysis *request) {
    Analysis *analysis = request;
    static const CrystalProjectIncludeOps ops = {
        IndexProjectDocument_read,
        IndexProjectDocument_statement,
        IndexProjectDocument_render,
    };
    crystal_lsp_project_index(project, path, analysis->root, &ops, analysis->defs.len, IndexProjectDocument_callback,
                              analysis);
}
void crystal_lsp_project_document(CrystalProjectDefinitions *definitions, StrView path, const StrList *lines) {
    Analysis request;
    cr_analyze(&request, lines);
    IndexProjectDocument(definitions, path, &request);
    cr_analysis_free(&request);
}
typedef struct {
    CrystalCompletion value;
} CrEmitcompletionsCompletionOutput;
typedef struct {
    Analysis *analysis;
    const CrystalProjectDefinitions *project;
    StrView text;
    CursorWord word;
    CrystalCompletionEmit emit;
    void *output;
    int line, col;
} CrEmitCompletionsContext;
static CrystalCompletionDefinition EmitCompletions_receiver(const void *data, size_t index) {
    Def def = ((const CrEmitCompletionsContext *)data)->analysis->defs.items[index];
    return (CrystalCompletionDefinition){(def.name), (def.kind), (def.owner), (def.signature), (def.doc)};
}
static bool EmitCompletions_member_variables(void *data, CrystalCompletion *output, StrView expression) {
    CrEmitCompletionsContext state = (*((const CrEmitCompletionsContext *)data));
    const ReceiverType receiver = ResolveReceiver(state.analysis, (expression), state.line, state.col, state.project);
    if ((!receiver.type.len))
        return false;
    Methods listitem1 = MembersOf(receiver.type, receiver.class_side, state.analysis, state.project);
    for (size_t item1 = 0; item1 < listitem1.len; ++item1) {
        MethodInfo *method = &listitem1.items[item1];
        {
            if (method->name.len && !isalpha(((unsigned char)method->name.ptr[0])) && method->name.ptr[0] != '_')
                continue;
            const StrView doc = MethodDoc(&state.analysis->ast.arena, (*method));
            crystal_completion_add(output, (CrystalCompletionCandidate){
                                               (method->name), (method->signature), (doc),
                                               (sv_eq(method->path, SV_LIT("<stdlib>")) ? SV_LIT("2") : SV_LIT("1")),
                                               ((int)method->is_macro ? 3 : 2)});
        }
    }
    return true;
}
typedef struct {
    CrEmitCompletionsContext context;
    StrView owner;
} CrEmitcompletionsMemberOutput;
static void EmitCompletions_callback(void *context_data, StrView label) {
    CrEmitcompletionsMemberOutput member = (*((const CrEmitcompletionsMemberOutput *)context_data));
    CrEmitCompletionsContext query = member.context;
    const StrView type = IvarType(query.analysis, member.owner, (label));
    query.emit(query.output, (CrystalCompletionCandidate){label, (type), {0}, {0}, ((int)5)}, (StrView){0},
               query.word.start, query.col);
}
static void EmitCompletions_lexical(void *data) {
    CrEmitCompletionsContext *state = ((CrEmitCompletionsContext *)data);
    const StrView owner = EnclosingOwner(state->analysis, state->line, state->col);
    const int start = state->word.start;
    const StrView text = state->text;
    StrView typed = sv_sub(text, (size_t)start, (size_t)(state->col - start));
    CrEmitcompletionsMemberOutput members = (CrEmitcompletionsMemberOutput){.context = (*state), .owner = owner};
    crystal_lsp_member_completions(&state->analysis->names, (owner), (typed), EmitCompletions_callback, &members);
}
static void EmitCompletions_callback_2(void *data, CrystalCompletion *output) {
    CrEmitCompletionsContext state = (*((const CrEmitCompletionsContext *)data));
    Locals listitem2 = VisibleLocals(state.analysis, state.line, state.col);
    for (size_t item2 = 0; item2 < listitem2.len; ++item2) {
        const Local *local = listitem2.items[item2];
        {
            const StrView type = LocalType(state.analysis, (*local));
            crystal_completion_add(output,
                                   (CrystalCompletionCandidate){(local->name), (type), {0}, SV_LIT("0"), ((int)6)});
        }
    }
    const StrView owner = EnclosingOwner(state.analysis, state.line, state.col);
    if ((!owner.len))
        return;
    Methods listitem3 = MembersOf(owner, false, state.analysis, state.project);
    for (size_t item3 = 0; item3 < listitem3.len; ++item3) {
        MethodInfo *method = &listitem3.items[item3];
        {
            if (sv_eq(method->path, SV_LIT("<stdlib>")) || (!method->name.len) ||
                !isalpha(((unsigned char)method->name.ptr[0])))
                continue;
            const StrView doc = MethodDoc(&state.analysis->ast.arena, (*method));
            crystal_completion_add(output, (CrystalCompletionCandidate){(method->name), (method->signature), (doc),
                                                                        SV_LIT("1"), ((int)method->is_macro ? 3 : 2)});
        }
    }
}
static void EmitCompletions(Analysis *request, int line, int col, const CrystalProjectDefinitions *project,
                            CrystalCompletionEmit emit, void *output) {
    CrStrings lines = request->lines;
    if (line < 0 || line >= ((int)lines.len))
        return;
    StrView s = lines.items[((size_t)line)];
    const CursorWord w = WordAt(s, col);
    Analysis *a = request;
    CrEmitcompletionsCompletionOutput completion = {0};
    crystal_completion_init(&completion.value, sv_make(w.prefix.ptr, w.prefix.len), w.start,
                            col < (int)s.len ? col : (int)s.len, emit, output);
    CrEmitCompletionsContext context = (CrEmitCompletionsContext){.analysis = a,
                                                                  .project = project,
                                                                  .text = s,
                                                                  .word = w,
                                                                  .emit = emit,
                                                                  .output = output,
                                                                  .line = line,
                                                                  .col = col};
    static const CrystalCompletionOps ops = {
        EmitCompletions_receiver,
        EmitCompletions_member_variables,
        EmitCompletions_lexical,
        EmitCompletions_callback_2,
    };
    crystal_completion_collect(&completion.value, (s), w.before, w.before_col, a->defs.len, project, &ops, &context);
    crystal_completion_free(&completion.value);
}
void crystal_lsp_document_completion(const StrList *lines, int line, int column,
                                     const CrystalProjectDefinitions *project, CrystalCompletionEmit emit,
                                     void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    EmitCompletions(&request, line, column, project, emit, context);
    cr_analysis_free(&request);
}
static CrystalDiagRange TargetAt_callback(const void *data, size_t index) {
    return ((const Analysis *)data)->local_occs.items[index].reference.range;
}
static CrystalDiagRange TargetAt_callback_2(const void *data, size_t index) {
    return ((const Analysis *)data)->names.items[index].name.reference.range;
}
static Target TargetAt(Analysis *a, int line, int col) {
    const CrystalCursorTarget target = crystal_lsp_cursor_target(line, col, a->local_occs.len, a->names.len,
                                                                 TargetAt_callback, TargetAt_callback_2, a);
    CrystalDiagRange range = target.range;
    const CrRange selected = range;
    switch (target.kind) {
    case CRYSTAL_TARGET_LOCAL:
        return (Target){CRYSTAL_TARGET_LOCAL, a->local_occs.items[target.index].local, NULL, selected};
    case CRYSTAL_TARGET_NAME:
        return (Target){CRYSTAL_TARGET_NAME, -1, &a->names.items[target.index], selected};
    case CRYSTAL_TARGET_NONE:
        return (Target){0};
    }
    return (Target){0};
}
static Methods MethodsFor(Analysis *a, NameOcc o, const CrystalProjectDefinitions *project) {
    const CrNode *node = o.node;
    const bool receiver = o.kind == CRYSTAL_NAME_CALL && node && node->obj;
    const bool definition = o.kind == CRYSTAL_NAME_DEFINITION;
    const bool class_side = receiver
                                ? (node->obj->kind == CRYSTAL_NODE_Path) || (node->obj->kind == CRYSTAL_NODE_Generic)
                                : definition && node && node->receiver;
    const StrView type =
        (receiver ? ((class_side ? TypeText(&a->ast.arena, node->obj) : InferType(a, node->obj, 0))) : o.owner);
    return LookupMethods(a, project, (CrystalMethodQuery){(o.name), (type), receiver, definition, class_side}, true);
}
typedef struct {
    Analysis *analysis;
    const CrystalProjectDefinitions *project;
} CrTypeForContext;
static CrystalTypeDefinition TypeFor_callback(const void *data, bool from_project, size_t index) {
    CrTypeForContext state = (*((const CrTypeForContext *)data));
    if (!from_project) {
        Def row = state.analysis->defs.items[index];
        return (CrystalTypeDefinition){row.name, row.owner, row.kind, row.signature, row.doc, {0}, row.range};
    }

    CrystalProjectDefinition def = state.project->items[index];
    return (CrystalTypeDefinition){def.name, def.owner, def.kind, def.signature, def.doc, def.path, def.range};
}
static TypeInfo TypeFor(Analysis *a, StrView name, StrView owner, const CrystalProjectDefinitions *project) {
    CrTypeForContext context = (CrTypeForContext){.analysis = a, .project = project};
    RenderedText rendered = (RenderedText){0};
    const CrystalTypeLookup found = crystal_lsp_type_lookup(&rendered.text, (name), (owner), a->defs.len,
                                                            project ? project->len : 0, TypeFor_callback, &context);
    if (!found.found) {
        str_free(&rendered.text);
        return (TypeInfo){0};
    }
    CrystalDiagRange range = found.range;
    return (TypeInfo){true, cr_take(&a->ast.arena, &rendered.text), (found.path), range};
}
typedef struct {
    Analysis *analysis;
    const CrystalProjectDefinitions *project;
    Target target;
    StrView type;
    Methods methods;
} CrEmitHoverContext;
static CrystalHoverLocal EmitHover_local(void *data) {
    CrEmitHoverContext *state = ((CrEmitHoverContext *)data);
    Local local = state->analysis->locals.items[((size_t)state->target.local)];
    state->type = LocalType(state->analysis, local);
    return (CrystalHoverLocal){(local.name), (state->type), local.is_param, local.is_block_param};
}
static size_t EmitHover_methods(void *data) {
    CrEmitHoverContext *state = ((CrEmitHoverContext *)data);
    state->methods = MethodsFor(state->analysis, ReadName((*state->target.name)), state->project);
    return state->methods.len;
}
static CrystalMethodText EmitHover_type(const void *data, size_t index) {
    return DescribeMethod(((const CrEmitHoverContext *)data)->methods.items[index]);
}
static bool EmitHover_member_type(void *data, Str *output) {
    CrEmitHoverContext state = (*((const CrEmitHoverContext *)data));
    CrystalNamedReference target_name = state.target.name->name;
    const TypeInfo info = TypeFor(state.analysis, (target_name.name), (target_name.owner), state.project);
    if (info.found)
        str_append(output, (info.text));
    return info.found;
}
static StrView EmitHover_callback(void *data) {
    CrEmitHoverContext *state = ((CrEmitHoverContext *)data);
    CrystalNamedReference target_name = state->target.name->name;
    state->type = IvarType(state->analysis, (target_name.owner), (target_name.name));
    return (state->type);
}
static bool EmitHover(Analysis *request, int line, int col, const CrystalProjectDefinitions *project,
                      CrystalNavigationEmit emit, void *output, CrRange *selected) {
    Analysis *analysis = request;
    const Target target = TargetAt(analysis, line, col);
    const CrystalTargetKind kind = ((CrystalTargetKind)target.kind);
    CrEmitHoverContext context = (CrEmitHoverContext){
        .analysis = analysis, .project = project, .target = target, .type = (StrView){0}, .methods = (Methods){0}};
    static const CrystalHoverOps ops = {
        EmitHover_local, EmitHover_methods, EmitHover_type, EmitHover_member_type, EmitHover_callback,
    };
    RenderedText rendered = (RenderedText){0};
    if (selected && kind != CRYSTAL_TARGET_NONE)
        (*selected) = target.range;
    if (!crystal_lsp_hover_text(&rendered.text, kind, target.name ? &target.name->name : NULL, &ops, &context)) {
        str_free(&rendered.text);
        return false;
    }
    CrRange range = target.range;
    emit(output, range, str_view(&rendered.text));
    str_free(&rendered.text);
    return true;
}
bool crystal_lsp_document_hover(const StrList *lines, int line, int column, const CrystalProjectDefinitions *project,
                                CrystalNavigationEmit emit, void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    bool result = EmitHover(&request, line, column, project, emit, context, NULL);
    cr_analysis_free(&request);
    return result;
}
static StrView EmitSignatures_callback(const void *data, size_t index) {
    StrView text = ((const CrStrings *)data)->items[index];
    return sv_make(text.ptr, text.len);
}
typedef struct {
    Methods methods;
    CrystalSignatureBegin begin;
    CrystalSignaturePart parameter;
    void *output;
} CrEmitSignaturesContext;
static CrystalSignatureRow EmitSignatures_read(const void *data, size_t index) {
    MethodInfo method = ((const CrEmitSignaturesContext *)data)->methods.items[index];
    return (CrystalSignatureRow){(method.signature), (method.doc), (method.params)};
}
static void EmitSignatures_callback_2(void *data, StrView label, StrView documentation) {
    CrEmitSignaturesContext state = (*((const CrEmitSignaturesContext *)data));
    state.begin(state.output, label, documentation);
}
static void EmitSignatures_callback_3(void *data, StrView value) {
    CrEmitSignaturesContext state = (*((const CrEmitSignaturesContext *)data));
    state.parameter(state.output, value);
}
static bool EmitSignatures(Analysis *request, int line, int col, const CrystalProjectDefinitions *project,
                           CrystalSignatureBegin begin, CrystalSignaturePart parameter, void *output,
                           int *active_signature, int *active_parameter) {
    CrStrings lines = request->lines;
    CrystalSignatureSite site = (CrystalSignatureSite){0};
    if (!crystal_lsp_signature_site(lines.len, EmitSignatures_callback, &lines, line, col, &site))
        return false;
    const StrView name = cr_keep(&request->ast.arena, sv_make(site.name.ptr, site.name.len));
    const int l = site.line;
    const int b = site.name_start;
    const int commas = site.commas;
    Analysis *a = request;
    Methods ms = (Methods){0};
    if (site.has_receiver) {
        const StrView recv =
            cr_keep(&request->ast.arena, sv_make(site.receiver.ptr ? site.receiver.ptr : "", site.receiver.len));
        const ReceiverType rt = ResolveReceiver(a, recv, l, b, project);
        if (rt.type.len) {
            Methods listitem1 = MembersOf(rt.type, rt.class_side, a, project);
            for (size_t item1 = 0; item1 < listitem1.len; ++item1) {
                MethodInfo m = listitem1.items[item1];
                {
                    if (sv_eq(m.name, name))
                        arena_push(&request->ast.arena, &ms, (m));
                }
            }
            if (sv_eq(name, SV_LIT("new")) && rt.class_side) {
                Methods listitem2 = MembersOf(rt.type, false, a, project);
                for (size_t item2 = 0; item2 < listitem2.len; ++item2) {
                    MethodInfo m = listitem2.items[item2];
                    {
                        if (sv_eq(m.name, SV_LIT("initialize"))) {
                            MethodInfo n2 = m;
                            n2.signature = cr_concat(&request->ast.arena,
                                                     cr_concat(&request->ast.arena, SV_LIT("def self.new("), m.params),
                                                     SV_LIT(")"));
                            arena_push(&request->ast.arena, &ms, (n2));
                        }
                    }
                }
            }
        }
    } else {
        const StrView owner = EnclosingOwner(a, l, b);
        NameOcc o = (NameOcc){0};
        o.name = name;
        o.owner = owner;
        ms = MethodsFor(a, o, project);
    }
    if ((!ms.len))
        return false;
    CrEmitSignaturesContext context =
        (CrEmitSignaturesContext){.methods = ms, .begin = begin, .parameter = parameter, .output = output};
    static const CrystalSignatureOps ops = {
        EmitSignatures_read,
        EmitSignatures_callback_2,
        EmitSignatures_callback_3,
    };
    (*active_signature) = crystal_lsp_render_signatures(ms.len, commas, &ops, &context);
    (*active_parameter) = commas;
    return true;
}
bool crystal_lsp_document_signatures(const StrList *lines, int line, int column,
                                     const CrystalProjectDefinitions *project, CrystalSignatureBegin begin,
                                     CrystalSignaturePart parameter, void *context, int *active_signature,
                                     int *active_parameter) {
    Analysis request;
    cr_analyze(&request, lines);
    bool result =
        EmitSignatures(&request, line, column, project, begin, parameter, context, active_signature, active_parameter);
    cr_analysis_free(&request);
    return result;
}
typedef struct {
    Analysis *analysis;
    CrystalOutlineEmit emit;
    void *output;
} CrEmitOutlineContext;

static CrystalOutlineDefinition EmitOutline_callback(const void *data, size_t index) {
    Def def = ((const CrEmitOutlineContext *)data)->analysis->defs.items[index];

    return (CrystalOutlineDefinition){(def.kind),     (def.name), (def.owner), (def.signature),
                                      def.full_range, def.range,  def.parent,  def.class_method};
}
static void EmitOutline_callback_3(void *data, CrystalOutlineSymbol symbol) {
    CrEmitOutlineContext state = (*((const CrEmitOutlineContext *)data));
    state.emit(state.output, symbol);
}
static void EmitOutline(Analysis *request, CrystalOutlineEmit emit, void *output) {
    Analysis *analysis = request;
    CrEmitOutlineContext context = (CrEmitOutlineContext){.analysis = analysis, .emit = emit, .output = output};
    crystal_lsp_outline(analysis->defs.len, EmitOutline_callback, EmitOutline_callback_3, &context);
}
void crystal_lsp_document_outline(const StrList *lines, CrystalOutlineEmit emit, void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    EmitOutline(&request, emit, context);
    cr_analysis_free(&request);
}
typedef struct {
    Analysis *analysis;
    CrStrings lines;
    CrystalFoldEmit emit;
    void *output;
} CrEmitFoldsContext;
static StrView EmitFolds_line(const void *data, size_t index) {
    StrView line = ((const CrEmitFoldsContext *)data)->lines.items[index];
    return sv_make(line.ptr, line.len);
}
static CrystalFoldNode EmitFolds_node(const void *node) {
    const CrNode *n = ((const CrNode *)node);
    return (CrystalFoldNode){n->kind, n->ternary};
}
static void EmitFolds_range(const void *data, const void *node, int *start, int *end) {
    const CrRange range = NodeRange(((const CrEmitFoldsContext *)data)->analysis, ((const CrNode *)node));
    (*start) = range.start_line;
    (*end) = range.end_line;
}
static void EmitFolds_children(const void *node, CrystalFoldVisit visit, void *data) {
    const CrNode *n = ((const CrNode *)node);
    const CrNode *children[] = {n->obj,   n->exp,       n->cond,       n->then_,   n->else_,
                                n->body,  n->target,    n->value_node, n->left,    n->right,
                                n->block, n->block_arg, n->def_,       n->ensure_, n->default_value};
    for (size_t i = 0; i < sizeof(children) / sizeof(children[0]); i++)
        visit(data, children[i]);
    for (size_t item2 = 0; item2 < n->exps.len; ++item2) {
        CrNode *child = n->exps.items[item2];
        visit(data, child);
    }
    for (size_t item3 = 0; item3 < n->exps2.len; ++item3) {
        CrNode *child = n->exps2.items[item3];
        visit(data, child);
    }
    for (size_t item4 = 0; item4 < n->args.len; ++item4) {
        CrNode *child = n->args.items[item4];
        visit(data, child);
    }
    for (size_t item5 = 0; item5 < n->named_args.len; ++item5) {
        CrNode *child = n->named_args.items[item5];
        visit(data, child->value_node);
    }
    for (size_t item6 = 0; item6 < n->entries.len; ++item6) {
        CrEntry entry = n->entries.items[item6];
        visit(data, entry.second);
    }
    for (size_t item7 = 0; item7 < n->named_entries.len; ++item7) {
        CrNamedEntry entry = n->named_entries.items[item7];
        visit(data, entry.second);
    }
}
static void EmitFolds_callback(void *data, int start, int end, bool comment) {
    CrEmitFoldsContext state = (*((const CrEmitFoldsContext *)data));
    state.emit(state.output, start, end, comment);
}
static void EmitFolds(Analysis *request, CrystalFoldEmit emit, void *output) {
    CrStrings lines = request->lines;
    Analysis *analysis = request;
    CrEmitFoldsContext context =
        (CrEmitFoldsContext){.analysis = analysis, .lines = lines, .emit = emit, .output = output};
    static const CrystalFoldOps ops = {
        EmitFolds_line, EmitFolds_node, EmitFolds_range, EmitFolds_children, EmitFolds_callback,
    };
    crystal_lsp_folds(analysis->root, ((int)lines.len), &ops, &context);
}
void crystal_lsp_document_folds(const StrList *lines, CrystalFoldEmit emit, void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    EmitFolds(&request, emit, context);
    cr_analysis_free(&request);
}
typedef struct {
    Analysis *analysis;
    const CrystalProjectDefinitions *project;
    Target target;
    Methods methods;
    TypeInfo type;
} CrEmitDefinitionContext;
static CrystalDiagRange EmitDefinition_local(void *data) {
    CrEmitDefinitionContext state = (*((const CrEmitDefinitionContext *)data));
    CrRange range = state.analysis->locals.items[((size_t)state.target.local)].def_range;
    return range;
}
static size_t EmitDefinition_methods(void *data) {
    CrEmitDefinitionContext *state = ((CrEmitDefinitionContext *)data);
    state->methods = MethodsFor(state->analysis, ReadName((*state->target.name)), state->project);
    return state->methods.len;
}
static CrystalTypeLookup EmitDefinition_method(const void *data, size_t index) {
    MethodInfo method = ((const CrEmitDefinitionContext *)data)->methods.items[index];
    CrRange range = method.range;
    return (CrystalTypeLookup){true, (method.path), range};
}
static CrystalTypeLookup EmitDefinition_type(void *data) {
    CrEmitDefinitionContext *state = ((CrEmitDefinitionContext *)data);
    CrystalNamedReference name = state->target.name->name;
    state->type = TypeFor(state->analysis, (name.name), (name.owner), state->project);
    CrRange range = state->type.range;
    return (CrystalTypeLookup){state->type.found, (state->type.path), range};
}
static bool EmitDefinition(Analysis *request, int line, int col, const CrystalProjectDefinitions *project,
                           CrystalNavigationEmit emit, void *output) {
    Analysis *analysis = request;
    const Target target = TargetAt(analysis, line, col);
    CrEmitDefinitionContext context = (CrEmitDefinitionContext){
        .analysis = analysis, .project = project, .target = target, .methods = (Methods){0}, .type = (TypeInfo){0}};
    static const CrystalDefinitionOps ops = {
        EmitDefinition_local,
        EmitDefinition_methods,
        EmitDefinition_method,
        EmitDefinition_type,
    };
    const CrystalTypeLookup found = crystal_lsp_definition_target(
        ((CrystalTargetKind)target.kind), target.name ? &target.name->name : NULL, &analysis->names, &ops, &context);
    if (!found.found)
        return false;
    emit(output, found.range, found.path);
    return true;
}
bool crystal_lsp_document_definition(const StrList *lines, int line, int column,
                                     const CrystalProjectDefinitions *project, CrystalNavigationEmit emit,
                                     void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    bool result = EmitDefinition(&request, line, column, project, emit, context);
    cr_analysis_free(&request);
    return result;
}
static CrystalLocalOccurrenceChain TargetLocals(Analysis *analysis, Target target) {
    return target.kind == CRYSTAL_TARGET_LOCAL ? analysis->locals.items[((size_t)target.local)].occs
                                               : (CrystalLocalOccurrenceChain){0};
}
static void EmitReferences(Analysis *request, int line, int col, CrystalReferenceEmit emit, void *context) {
    Analysis *analysis = request;
    const Target target = TargetAt(analysis, line, col);
    crystal_lsp_collect_references(target.name ? &target.name->name : NULL, &analysis->names, &analysis->local_occs,
                                   TargetLocals(analysis, target), emit, context);
}
void crystal_lsp_document_references(const StrList *lines, int line, int column, CrystalReferenceEmit emit,
                                     void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    EmitReferences(&request, line, column, emit, context);
    cr_analysis_free(&request);
}
static CrystalRenameDefinition PrepareRename_callback(const void *data, size_t index) {
    Def def = ((const Analysis *)data)->defs.items[index];
    return (CrystalRenameDefinition){sv_make(def.name.ptr, def.name.len), sv_make(def.kind.ptr, def.kind.len)};
}
static CrLspRenameTarget PrepareRename(Analysis *analysis, Target target) {
    if (target.kind == CRYSTAL_TARGET_LOCAL) {
        return (CrLspRenameTarget){true, target.range, analysis->locals.items[((size_t)target.local)].name};
    }
    if (target.kind != CRYSTAL_TARGET_NAME)
        return (CrLspRenameTarget){0};
    CrystalDiagRange range = (CrystalDiagRange){0};
    StrView placeholder = SV_LIT("");
    if (!crystal_lsp_prepare_named_rename(target.name->name, analysis->defs.len, PrepareRename_callback, analysis,
                                          &range, &placeholder))
        return (CrLspRenameTarget){0};
    return (CrLspRenameTarget){true, range, cr_keep(&analysis->ast.arena, sv_make(placeholder.ptr, placeholder.len))};
}
static CrLspRenameTarget CrLspPrepareRename(Analysis *request, int line, int col) {
    Analysis *analysis = request;
    return PrepareRename(analysis, TargetAt(analysis, line, col));
}
bool crystal_lsp_document_prepare_rename(const StrList *lines, int line, int column, CrystalRenameEdit emit,
                                         void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    const CrLspRenameTarget target = CrLspPrepareRename(&request, line, column);
    if (!target.found) {
        cr_analysis_free(&request);
        return false;
    }
    CrRange range = target.range;
    emit(context, range, (target.placeholder));
    bool result = true;
    cr_analysis_free(&request);
    return result;
}
typedef struct {
    CrStrings lines;
    CrystalRenameEdit emit;
    void *output;
} CrEmitRenameContext;
static StrView EmitRename_callback(const void *data, size_t index) {
    return (((const CrEmitRenameContext *)data)->lines.items[index]);
}
static void EmitRename_callback_2(void *data, CrystalDiagRange range, StrView replacement) {
    CrEmitRenameContext state = (*((const CrEmitRenameContext *)data));
    state.emit(state.output, range, replacement);
}
static CrystalRenameStatus EmitRename(Analysis *request, int line, int col, StrView requested, CrystalRenameEdit emit,
                                      void *output) {
    CrStrings lines = request->lines;
    Analysis *analysis = request;
    const Target target = TargetAt(analysis, line, col);
    if (!PrepareRename(analysis, target).found)
        return CRYSTAL_RENAME_NO_TARGET;
    CrEmitRenameContext context = (CrEmitRenameContext){.lines = lines, .emit = emit, .output = output};
    const bool valid = crystal_lsp_rename_edits(requested, target.name ? &target.name->name : NULL, &analysis->names,
                                                &analysis->local_occs, TargetLocals(analysis, target), lines.len,
                                                EmitRename_callback, EmitRename_callback_2, &context);
    return valid ? CRYSTAL_RENAME_OK : CRYSTAL_RENAME_INVALID_NAME;
}
CrystalRenameStatus crystal_lsp_document_rename(const StrList *lines, int line, int column, StrView requested,
                                                CrystalRenameEdit emit, void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    CrystalRenameStatus result = EmitRename(&request, line, column, requested, emit, context);
    cr_analysis_free(&request);
    return result;
}
typedef struct {
    CrStrings lines;
    Analysis *analysis;
    CrystalDiagnosticEmit emit;
    void *context;

} CrEmitdiagnosticsDiagnostics;
static StrView EmitDiagnostics_line(void *data, size_t i) {
    return (((CrEmitdiagnosticsDiagnostics *)data)->lines.items[i]);
}
static CrystalDiagSite EmitDiagnostics_warning(void *data, size_t i) {
    CrSite site = ((CrEmitdiagnosticsDiagnostics *)data)->analysis->warnings.items[i];
    return (CrystalDiagSite){site.first, site.second};
}
static CrystalDiagScope EmitDiagnostics_scope(void *data, size_t i) {
    Scope scope = ((CrEmitdiagnosticsDiagnostics *)data)->analysis->scopes.items[i];
    return (CrystalDiagScope){scope.parent, scope.has_macro, scope.kind == SCOPE_Block || scope.kind == SCOPE_Proc};
}
static CrystalDiagLocal EmitDiagnostics_local(void *data, size_t i) {
    Local local = ((CrEmitdiagnosticsDiagnostics *)data)->analysis->locals.items[i];
    return (CrystalDiagLocal){{(local.def_range), (local.name)},
                              local.scope,
                              local.occs.reads,
                              local.bind_kind,
                              local.is_param,
                              local.is_block_param,
                              local.abstract_owner};
}
static CrystalDiagSite EmitDiagnostics_shadow(void *data, size_t i) {
    CrSite site = ((CrEmitdiagnosticsDiagnostics *)data)->analysis->shadows.items[i];
    return (CrystalDiagSite){site.first, site.second};
}
static CrystalDiagRange EmitDiagnostics_unreachable(void *data, size_t i) {
    return (((CrEmitdiagnosticsDiagnostics *)data)->analysis->unreachable_ranges.items[i]);
}
static CrystalDiagSite EmitDiagnostics_require_site(void *data, size_t i) {
    Analysis *parsed = ((CrEmitdiagnosticsDiagnostics *)data)->analysis;
    const CrNode *node = parsed->require_nodes.items[i];
    return (CrystalDiagSite){(NodeRange(parsed, node)), (node->value)};
}
static bool EmitDiagnostics_exists(const char *file) {
    struct stat status;
    return stat(file, &status) == 0;
}
static bool EmitDiagnostics_directory(const char *file) {
    struct stat status;
    return stat(file, &status) == 0 && S_ISDIR(status.st_mode);
}
static void EmitDiagnostics_emit(void *data, CrystalDiagnostic diagnostic) {
    CrEmitdiagnosticsDiagnostics *context = ((CrEmitdiagnosticsDiagnostics *)data);
    context->emit(context->context, diagnostic);
}
static void EmitDiagnostics(Analysis *request, StrView path, CrystalDiagnosticEmit emit, void *context) {
    CrStrings lines = request->lines;
    Analysis *analysis = request;
    Analysis *a = analysis;
    CrEmitdiagnosticsDiagnostics state =
        (CrEmitdiagnosticsDiagnostics){.lines = lines, .analysis = a, .emit = emit, .context = context};
    static const CrystalDiagOps ops = {
        EmitDiagnostics_line,      EmitDiagnostics_warning,     EmitDiagnostics_scope,        EmitDiagnostics_local,
        EmitDiagnostics_shadow,    EmitDiagnostics_unreachable, EmitDiagnostics_require_site, EmitDiagnostics_exists,
        EmitDiagnostics_directory, EmitDiagnostics_emit,
    };
    CrystalDiagInput input = (CrystalDiagInput){lines.len,
                                                a->warnings.len,
                                                a->scopes.len,
                                                a->locals.len,
                                                a->shadows.len,
                                                a->unreachable_ranges.len,
                                                a->require_nodes.len,
                                                a->ok,
                                                a->error_line,
                                                a->error_col,
                                                (a->error)};
    crystal_lsp_diagnostics(input, path, &ops, &state);
}
void crystal_lsp_document_diagnostics(const StrList *lines, StrView path, CrystalDiagnosticEmit emit, void *context) {
    Analysis request;
    cr_analyze(&request, lines);
    EmitDiagnostics(&request, path, emit, context);
    cr_analysis_free(&request);
}
