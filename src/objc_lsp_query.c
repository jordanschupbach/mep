#include "objc_lsp_query.h"


typedef struct NamedQuery {
    const ObjcQuery *query;
    StrView name;
    ObjcQueryVisit visit;
    void *context;
} NamedQuery;

static void visit_files(const ObjcQuery *query, ObjcWorkspaceVisitDecls visit, const void *context) {
    objc_workspace_visit_declarations(query->workspace, query->document, query->imports, query->import_count,
                                      query->builtin, visit, context);
}

static bool named_in_file(const void *file, StrView path, const void *context) {
    const NamedQuery *named = context;
    const ObjcExtraction *extraction = file;
    const ObjcDeclIndices *names = objc_decl_index_names(&extraction->index, named->name);
    if (!names) return true;
    for (size_t i = 0; i < names->len; ++i) {
        const ObjcExtractDecl *decl = &extraction->declarations.items[names->items[i]];
        if (!named->visit(decl, path, file == named->query->builtin, named->context)) return false;
    }
    return true;
}

void objc_query_named(const ObjcQuery *query, StrView name, ObjcQueryVisit visit, void *context) {
    NamedQuery named = {query, name, visit, context};
    visit_files(query, named_in_file, &named);
}

static bool class_like(ObjcCompletionDeclKind kind) {
    return kind == OBJC_COMPLETE_CLASS || kind == OBJC_COMPLETE_CATEGORY || kind == OBJC_COMPLETE_PROTOCOL;
}

typedef struct CollectMembers {
    const ObjcQuery *query;
    StrView owner;
    ObjcMemberHits *hits;
} CollectMembers;

static bool collect_in_file(const void *file, StrView path, const void *context) {
    const CollectMembers *collect = context;
    const ObjcExtraction *extraction = file;
    const ObjcDeclIndices *members = objc_decl_index_members(&extraction->index, collect->owner);
    if (!members) return true;
    for (size_t i = 0; i < members->len; ++i) {
        const ObjcExtractDecl *decl = &extraction->declarations.items[members->items[i]];
        if (decl->kind != OBJC_COMPLETE_METHOD && decl->kind != OBJC_COMPLETE_PROPERTY &&
            decl->kind != OBJC_COMPLETE_IVAR) continue;
        objc_member_hits_add(collect->hits, (ObjcMemberHit){
            decl, path, sv_from_cstr(objc_decl_kind_word(decl->kind)), str_view(&decl->name),
            file == collect->query->builtin, decl->class_member, decl->doc.len != 0,
        });
    }
    return true;
}

typedef struct MemberQuery {
    const ObjcQuery *query;
    ObjcQueryVisit visit;
    void *context;
    bool more;
} MemberQuery;

static void collect_members(void *context, StrView owner, ObjcMemberHits *hits) {
    const MemberQuery *members = context;
    CollectMembers collect = {members->query, owner, hits};
    visit_files(members->query, collect_in_file, &collect);
}

typedef struct Parents {
    StrList *queue;
    bool found;
} Parents;

static bool append_parents(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    Parents *parents = context;
    if (!class_like(decl->kind)) return true;
    parents->found = true;
    for (size_t i = 0; i < decl->protocols.len; ++i) {
        strlist_push(parents->queue, str_view(&decl->protocols.items[i]));
    }
    if (decl->super_name.len) strlist_push(parents->queue, str_view(&decl->super_name));
    return true;
}

static bool collect_parents(void *context, StrView owner, StrList *queue) {
    const MemberQuery *members = context;
    Parents parents = {.queue = queue};
    objc_query_named(members->query, owner, append_parents, &parents);
    return parents.found;
}

static void visit_member(void *context, const ObjcMemberHit *hit) {
    MemberQuery *members = context;
    if (members->more) members->more = members->visit(hit->declaration, hit->path, hit->builtin, members->context);
}

void objc_query_members(const ObjcQuery *query, StrView owner, ObjcQueryVisit visit, void *context) {
    MemberQuery members = {query, visit, context, true};
    objc_walk_members(owner, (ObjcMemberLookup){&members, collect_members, collect_parents, visit_member});
}

static bool pos_le(int l1, int c1, int l2, int c2) {
    return l1 < l2 || (l1 == l2 && c1 <= c2);
}

static bool contains(const ObjcExtractDecl *decl, int line, int col) {
    return pos_le(decl->start_line, decl->start_col, line, col) && pos_le(line, col, decl->last_line, decl->last_col);
}

static const ObjcExtractDecl *enclosing_class(const ObjcExtraction *file, int line, int col) {
    const ObjcExtractDecl *result = NULL;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const ObjcExtractDecl *decl = &file->declarations.items[i];
        if (class_like(decl->kind) && contains(decl, line, col)) result = decl;
    }
    return result;
}

static const ObjcExtractDecl *enclosing_method(const ObjcExtraction *file, int line, int col) {
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const ObjcExtractDecl *decl = &file->declarations.items[i];
        if ((decl->kind == OBJC_COMPLETE_METHOD || decl->kind == OBJC_COMPLETE_FUNCTION) &&
            decl->definition && contains(decl, line, col)) return decl;
    }
    return NULL;
}

StrView objc_query_enclosing_class(const ObjcQuery *query, int line, int col) {
    const ObjcExtractDecl *decl = enclosing_class(query->document.declarations, line, col);
    return decl ? str_view(&decl->name) : SV_LIT("");
}

typedef struct MatchDecl {
    ObjcCompletionDeclKind kind;
    StrView name, container;
    bool class_side;
    const ObjcExtractDecl *result;
} MatchDecl;

static bool match_decl(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    MatchDecl *match = context;
    if (decl->kind != match->kind || (match->container.ptr && !sv_eq(match->container, str_view(&decl->container)))) {
        return true;
    }
    match->result = decl;
    return false;
}

static const ObjcExtractDecl *first_named(const ObjcQuery *query, StrView name, ObjcCompletionDeclKind kind,
                                          StrView container) {
    MatchDecl match = {.kind = kind, .container = container};
    objc_query_named(query, name, match_decl, &match);
    return match.result;
}

static bool match_member(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    MatchDecl *match = context;
    if (!sv_eq(match->name, str_view(&decl->name)) ||
        (match->kind == OBJC_COMPLETE_METHOD && decl->class_member != match->class_side)) return true;
    return match_decl(decl, path, builtin, context);
}

static const ObjcExtractDecl *first_member(const ObjcQuery *query, StrView owner, StrView name,
                                           ObjcCompletionDeclKind kind, bool class_side) {
    MatchDecl match = {.kind = kind, .name = name, .class_side = class_side};
    objc_query_members(query, owner, match_member, &match);
    return match.result;
}

static bool find_class(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    bool *found = context;
    *found = decl->kind == OBJC_COMPLETE_CLASS || decl->kind == OBJC_COMPLETE_CATEGORY;
    return !*found;
}

static bool is_class(StrView name, const void *context) {
    bool found = false;
    objc_query_named(context, name, find_class, &found);
    return found;
}

ObjcExpr objc_query_expression(const ObjcQuery *query) {
    return (ObjcExpr){str_view(&query->source->text), &query->source->lex, is_class, query};
}

static ObjcType type_spelling(const ObjcExtractDecl *decl) {
    return decl ? objc_type_from_spelling(str_view(&decl->type)) : (ObjcType){0};
}

static ObjcType type_result(const ObjcExtractDecl *decl, const ObjcType *receiver) {
    return decl ? objc_type_result(str_view(&decl->type), str_view(&decl->container), receiver) : (ObjcType){0};
}

static ObjcType function_type(const void *context, StrView name) {
    return type_spelling(first_named(context, name, OBJC_COMPLETE_FUNCTION, (StrView){0}));
}

static ObjcType message_type(const void *context, const ObjcType *receiver, StrView selector) {
    const ObjcQuery *query = context;
    StrView owner = str_view(&receiver->class_name);
    if (!owner.len) {
        const ObjcType unknown = {0};
        return type_result(first_named(query, selector, OBJC_COMPLETE_METHOD, (StrView){0}), &unknown);
    }
    const ObjcExtractDecl *decl = first_member(query, owner, selector, OBJC_COMPLETE_METHOD, receiver->is_class);
    if (!decl && receiver->is_class) decl = first_member(query, owner, selector, OBJC_COMPLETE_METHOD, false);
    if (!decl) decl = first_member(query, owner, selector, OBJC_COMPLETE_PROPERTY, receiver->is_class);
    return type_result(decl, receiver);
}

static ObjcType member_type(const void *context, const ObjcType *base, StrView name, bool arrow) {
    const ObjcQuery *query = context;
    StrView owner = str_view(&base->class_name);
    if (!owner.len) {
        return arrow ? (ObjcType){0} : type_spelling(first_named(query, name, OBJC_COMPLETE_PROPERTY, (StrView){0}));
    }
    if (!arrow) {
        const ObjcExtractDecl *decl = first_member(query, owner, name, OBJC_COMPLETE_PROPERTY, base->is_class);
        if (!decl) decl = first_member(query, owner, name, OBJC_COMPLETE_METHOD, base->is_class);
        if (decl) return type_result(decl, base);
    }
    const ObjcExtractDecl *decl = first_member(query, owner, name, OBJC_COMPLETE_IVAR, false);
    if (!decl) decl = first_named(query, name, OBJC_COMPLETE_FIELD, owner);
    if (!decl && first_named(query, owner, OBJC_COMPLETE_STRUCT, (StrView){0})) {
        decl = first_named(query, name, OBJC_COMPLETE_FIELD, (StrView){0});
    }
    return type_spelling(decl);
}

static ObjcType class_type(StrView name, bool class_side) {
    ObjcType type = {str_from(name), str_from(name), class_side};
    str_append_cstr(&type.spelling, " *");
    return type;
}

static bool find_super(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    if (decl->kind != OBJC_COMPLETE_CLASS || !decl->super_name.len) return true;
    *(StrView *)context = str_view(&decl->super_name);
    return false;
}

static bool find_class_or_variable(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    if (decl->kind != OBJC_COMPLETE_CLASS && decl->kind != OBJC_COMPLETE_CATEGORY &&
        decl->kind != OBJC_COMPLETE_VARIABLE) return true;
    *(const ObjcExtractDecl **)context = decl;
    return false;
}

static ObjcType name_type(const void *context, StrView name, int index, int depth) {
    const ObjcQuery *query = context;
    const ObjcToken *token = objc_parsed_token(query->source, index);
    if (!token) return (ObjcType){0};
    const ObjcExtraction *file = query->document.declarations;
    bool super = sv_eq_cstr(name, "super");
    if (super || sv_eq_cstr(name, "self")) {
        const ObjcExtractDecl *cls = enclosing_class(file, token->line, token->col);
        if (!cls) return (ObjcType){0};
        const ObjcExtractDecl *method = enclosing_method(file, token->line, token->col);
        StrView receiver = str_view(&cls->name);
        if (super) {
            StrView parent = SV_LIT("NSObject");
            objc_query_named(query, receiver, find_super, &parent);
            receiver = parent;
        }
        return class_type(receiver, method && method->class_member);
    }
    const ObjcLocal *local = objc_local_at(&file->locals, name, index);
    if (local) {
        return objc_local_type(objc_query_expression(query), objc_query_types(query),
                               str_view(&local->type), local->init_tok, depth);
    }
    const ObjcExtractDecl *cls = enclosing_class(file, token->line, token->col);
    if (cls) {
        StrView owner = str_view(&cls->name);
        const ObjcExtractDecl *decl = first_member(query, owner, name, OBJC_COMPLETE_IVAR, false);
        if (!decl && sv_starts_with(name, SV_LIT("_"))) {
            decl = first_member(query, owner, sv_tail(name, 1), OBJC_COMPLETE_PROPERTY, false);
        }
        if (decl) return type_spelling(decl);
    }
    const ObjcExtractDecl *decl = NULL;
    objc_query_named(query, name, find_class_or_variable, &decl);
    if (decl && decl->kind != OBJC_COMPLETE_VARIABLE) return class_type(name, true);
    return type_spelling(decl);
}

ObjcTypeLookup objc_query_types(const ObjcQuery *query) {
    return (ObjcTypeLookup){query, name_type, function_type, member_type, message_type};
}

static ObjcResolveDecl resolve_decl(const ObjcExtractDecl *decl, StrView path, bool builtin) {
    return (ObjcResolveDecl){
        decl, str_view(&decl->name), str_view(&decl->container), path,
        {decl->line, decl->col, decl->line, decl->end_col},
        {decl->start_line, decl->start_col, decl->last_line, decl->last_col},
        decl->kind, builtin, decl->class_member, decl->definition,
    };
}

static void resolve_document(const void *context, ObjcResolveVisit visit, void *visitor) {
    const ObjcQuery *query = context;
    const ObjcExtraction *file = query->document.declarations;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        if (!visit(resolve_decl(&file->declarations.items[i], SV_LIT(""), false), visitor)) break;
    }
}

typedef struct ResolveVisit {
    ObjcResolveVisit visit;
    void *context;
} ResolveVisit;

static bool visit_resolution(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    ResolveVisit *resolve = context;
    return resolve->visit(resolve_decl(decl, path, builtin), resolve->context);
}

static void resolve_named(const void *context, StrView name, ObjcResolveVisit visit, void *visitor) {
    ResolveVisit resolve = {visit, visitor};
    objc_query_named(context, name, visit_resolution, &resolve);
}

static void resolve_members(const void *context, StrView owner, ObjcResolveVisit visit, void *visitor) {
    ResolveVisit resolve = {visit, visitor};
    objc_query_members(context, owner, visit_resolution, &resolve);
}

static StrView resolve_enclosing_class(const void *context, int line, int col) {
    return objc_query_enclosing_class(context, line, col);
}

static bool has_selector_part(const void *identity, StrView word) {
    const ObjcExtractDecl *decl = identity;
    for (size_t i = 0; i < decl->params.len; ++i) {
        if (sv_eq(str_view(&decl->params.items[i].keyword), word)) return true;
    }
    return false;
}

ObjcNavTarget objc_query_resolve(const ObjcQuery *query, int token, bool locations) {
    const ObjcExtraction *file = query->document.declarations;
    ObjcResolveIndex index = {
        query, &file->locals, resolve_document, resolve_named, resolve_members, resolve_enclosing_class, has_selector_part,
    };
    return objc_resolve_target(objc_query_expression(query), objc_query_types(query), index, token, locations);
}

static ObjcNavTarget nav_resolve(const void *context, int token, bool locations) {
    return objc_query_resolve(context, token, locations);
}

static bool is_declaration(const void *context, int line, int col) {
    const ObjcQuery *query = context;
    const ObjcExtraction *file = query->document.declarations;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const ObjcExtractDecl *decl = &file->declarations.items[i];
        if ((decl->line == line && decl->col == col) ||
            (decl->kind == OBJC_COMPLETE_METHOD && !decl->definition && contains(decl, line, col))) return true;
    }
    return false;
}

ObjcNavLookup objc_query_navigation(const ObjcQuery *query) {
    return (ObjcNavLookup){query, nav_resolve, is_declaration};
}

static size_t query_offset(const ObjcQuery *query, int line, int col) {
    const ObjcParsedSource *source = query->source;
    return objc_line_offset(str_view(&source->text), source->line_offsets, source->line_count, line, col);
}

int objc_query_token_at(const ObjcQuery *query, int line, int col) {
    return objc_token_at(&query->source->lex, query_offset(query, line, col));
}

static ObjcPresentationDecl presentation_decl(const void *identity, StrView path) {
    const ObjcExtractDecl *decl = identity;
    return (ObjcPresentationDecl){
        decl->kind, str_view(&decl->name), str_view(&decl->container), str_view(&decl->category),
        str_view(&decl->super_name), str_view(&decl->type), str_view(&decl->signature), str_view(&decl->doc),
        path, {decl->start_line, decl->start_col, decl->last_line, decl->last_col},
        {decl->line, decl->col, decl->line, decl->end_col}, decl->depth, decl->class_member, decl->definition,
    };
}

Str objc_query_hover(const ObjcQuery *query, int line, int col, ObjcNavRange *range) {
    int index = objc_query_token_at(query, line, col);
    const ObjcToken *token = objc_parsed_token(query->source, index);
    if (!token || token->kind != OBJC_TOKEN_IDENT) return (Str){0};
    *range = (ObjcNavRange){token->line, token->col, token->end_line, token->end_col};
    ObjcNavTarget target = objc_query_resolve(query, index, true);
    Str text = objc_hover_text(&target, presentation_decl);
    objc_nav_target_free(&target);
    return text;
}

typedef struct FileMembers {
    const ObjcQuery *query;
    StrView owner;
    ObjcQueryVisit visit;
    void *context;
} FileMembers;

static bool direct_members_in_file(const void *file, StrView path, const void *context) {
    const FileMembers *members = context;
    const ObjcExtraction *extraction = file;
    const ObjcDeclIndices *indices = objc_decl_index_members(&extraction->index, members->owner);
    if (!indices) return true;
    for (size_t i = 0; i < indices->len; ++i) {
        const ObjcExtractDecl *decl = &extraction->declarations.items[indices->items[i]];
        if (!members->visit(decl, path, file == members->query->builtin, members->context)) return false;
    }
    return true;
}

static void visit_direct_members(const ObjcQuery *query, StrView owner, ObjcQueryVisit visit, void *context) {
    FileMembers members = {query, owner, visit, context};
    visit_files(query, direct_members_in_file, &members);
}

typedef struct PresentationVisit {
    ObjcPresentationVisit visit;
    void *context;
} PresentationVisit;

static bool visit_presentation(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)builtin;
    PresentationVisit *presentation = context;
    presentation->visit(presentation_decl(decl, path), presentation->context);
    return true;
}

static void documentation_named(const void *context, StrView name, ObjcPresentationVisit visit, void *visitor) {
    PresentationVisit presentation = {visit, visitor};
    objc_query_named(context, name, visit_presentation, &presentation);
}

static void documentation_members(const void *context, StrView owner, bool inherited,
                                  ObjcPresentationVisit visit, void *visitor) {
    PresentationVisit presentation = {visit, visitor};
    if (inherited) objc_query_members(context, owner, visit_presentation, &presentation);
    else visit_direct_members(context, owner, visit_presentation, &presentation);
}

Str objc_query_documentation(const ObjcQuery *query, StrView name) {
    return objc_documentation(name, (ObjcDocLookup){query, documentation_named, documentation_members});
}

static ObjcCompletionDecl completion_decl(const ObjcExtractDecl *decl) {
    return (ObjcCompletionDecl){
        decl->kind, str_view(&decl->name), str_view(&decl->type), str_view(&decl->signature),
        str_view(&decl->doc), decl->class_member, decl->params.len != 0,
    };
}

typedef struct CompletionVisit {
    const ObjcQuery *query;
    ObjcCompletionVisitDecl visit;
    void *context;
} CompletionVisit;

static bool complete_member(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    CompletionVisit *completion = context;
    completion->visit(completion_decl(decl), completion->context);
    return true;
}

static void completion_members(const void *context, StrView owner, ObjcCompletionVisitDecl visit, void *visitor) {
    CompletionVisit completion = {context, visit, visitor};
    objc_query_members(context, owner, complete_member, &completion);
}

static bool complete_field(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    CompletionVisit *completion = context;
    return completion->visit(completion_decl(decl), completion->context);
}

static bool complete_struct_fields(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    CompletionVisit *completion = context;
    if (decl->kind == OBJC_COMPLETE_STRUCT || decl->kind == OBJC_COMPLETE_TYPEDEF) {
        visit_direct_members(completion->query, str_view(&decl->name), complete_field, completion);
    }
    return true;
}

static void completion_fields(const void *context, StrView owner, ObjcCompletionVisitDecl visit, void *visitor) {
    CompletionVisit completion = {context, visit, visitor};
    objc_query_named(context, owner, complete_struct_fields, &completion);
}

static bool complete_all_in_file(const void *file, StrView path, const void *context) {
    (void)path;
    const CompletionVisit *completion = context;
    const ObjcExtraction *extraction = file;
    for (size_t i = 0; i < extraction->declarations.len; ++i) {
        if (!completion->visit(completion_decl(&extraction->declarations.items[i]), completion->context)) return false;
    }
    return true;
}

static void completion_all(const void *context, ObjcCompletionVisitDecl visit, void *visitor) {
    CompletionVisit completion = {context, visit, visitor};
    visit_files(context, complete_all_in_file, &completion);
}

void objc_query_complete(const ObjcQuery *query, int line, int col, ObjcCompletionEmit emit, void *context) {
    const ObjcParsedSource *source = query->source;
    if (line < 0 || (size_t)line >= source->line_count) return;
    const ObjcExtraction *file = query->document.declarations;
    ObjcCompletionLookup lookup = {
        query, completion_members, completion_fields, completion_all, resolve_enclosing_class,
    };
    objc_complete(objc_query_expression(query), objc_query_types(query), lookup, &file->locals,
                  source->lines[line], source->line_offsets[line], line, col, emit, context);
}

static ObjcSignatureParam signature_param(const void *params, size_t index) {
    const ObjcExtractParam *param = &((const ObjcExtractParam *)params)[index];
    return (ObjcSignatureParam){str_view(&param->keyword), str_view(&param->type), str_view(&param->name)};
}

static ObjcSignatureDecl signature_decl(const ObjcExtractDecl *decl) {
    return (ObjcSignatureDecl){
        str_view(&decl->name), str_view(&decl->type), str_view(&decl->doc), decl->params.items,
        decl->params.len, signature_param, decl->class_member, decl->variadic,
    };
}

typedef struct SignatureMethods {
    const ObjcQuery *query;
    ObjcSignatureCandidates *candidates;
    bool class_side;
} SignatureMethods;

static bool consider_signature_member(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context) {
    (void)path;
    (void)builtin;
    const SignatureMethods *methods = context;
    if (decl->kind == OBJC_COMPLETE_METHOD && decl->class_member == methods->class_side) {
        objc_signature_consider(methods->candidates, signature_decl(decl));
    }
    return true;
}

static bool consider_signatures_in_file(const void *file, StrView path, const void *context) {
    (void)path;
    const SignatureMethods *methods = context;
    const ObjcExtraction *extraction = file;
    for (size_t i = 0; i < extraction->declarations.len; ++i) {
        const ObjcExtractDecl *decl = &extraction->declarations.items[i];
        if (decl->kind == OBJC_COMPLETE_METHOD) objc_signature_consider(methods->candidates, signature_decl(decl));
    }
    return methods->candidates->count < 50;
}

static void signature_methods(const void *context, const ObjcType *receiver, ObjcSignatureCandidates *candidates) {
    SignatureMethods methods = {context, candidates, receiver->is_class};
    if (receiver->class_name.len) {
        objc_query_members(context, str_view(&receiver->class_name), consider_signature_member, &methods);
    }
    if (!candidates->count) visit_files(context, consider_signatures_in_file, &methods);
}

static bool signature_function(const void *context, StrView name, ObjcSignatureDecl *out) {
    const ObjcExtractDecl *decl = first_named(context, name, OBJC_COMPLETE_FUNCTION, (StrView){0});
    if (!decl) return false;
    *out = signature_decl(decl);
    return true;
}

ObjcSignature objc_query_signature(const ObjcQuery *query, int line, int col) {
    ObjcSignatureLookup lookup = {query, signature_methods, signature_function};
    int before = objc_tokens_before(&query->source->lex, query_offset(query, line, col));
    return objc_signature_at(objc_query_expression(query), objc_query_types(query), lookup, before);
}

void objc_query_outline(const ObjcQuery *query, ObjcOutlineEmit emit, void *context) {
    const ObjcExtraction *file = query->document.declarations;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        ObjcOutlineLine row = objc_outline_line(presentation_decl(&file->declarations.items[i], SV_LIT("")));
        emit(&row, context);
        objc_outline_line_free(&row);
    }
}

ObjcSymbols objc_query_symbols(const ObjcQuery *query) {
    const ObjcExtraction *file = query->document.declarations;
    ObjcSymbols symbols;
    objc_symbols_init(&symbols);
    for (size_t i = 0; i < file->declarations.len; ++i) {
        objc_symbols_add(&symbols, presentation_decl(&file->declarations.items[i], SV_LIT("")));
    }
    return symbols;
}

ObjcFoldRanges objc_query_folds(const ObjcQuery *query) {
    const ObjcExtraction *file = query->document.declarations;
    ObjcFoldRanges declarations = ARRAY_INIT;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const ObjcExtractDecl *decl = &file->declarations.items[i];
        if (class_like(decl->kind) && decl->last_line > decl->start_line) {
            ObjcFoldRange range = {decl->start_line, decl->last_line, ""};
            array_push(&declarations, range);
        }
    }
    ObjcFoldRanges folds = objc_folds(str_view(&query->source->text), &query->source->lex,
                                     declarations.items, declarations.len);
    array_free(&declarations);
    return folds;
}
