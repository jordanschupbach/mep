#include "crystal_lsp_completion.h"

#include "crystal_lsp_stdlib_lookup.h"
#include "crystal_lsp_positions.h"
#include "crystal_lsp_references.h"
#include "crystal_lsp_type_text.h"

#include <ctype.h>

void crystal_completion_init(CrystalCompletion* completion, StrView prefix, int start, int end,
                             CrystalCompletionEmit emit, void* context) {
    *completion = (CrystalCompletion){.prefix = prefix, .start = start, .end = end, .emit = emit, .context = context};
    strmap_init(&completion->seen, sizeof(char));
}

void crystal_completion_free(CrystalCompletion* completion) {
    str_free(&completion->sort_text);
    strmap_free(&completion->seen);
}

void crystal_completion_add(CrystalCompletion* completion, CrystalCompletionCandidate candidate) {
    if (!sv_starts_with(candidate.label, completion->prefix)) return;
    bool added;
    strmap_put(&completion->seen, candidate.label, &added);
    if (!added) return;
    str_set(&completion->sort_text, candidate.sort_prefix);
    str_append(&completion->sort_text, candidate.label);
    completion->emit(completion->context, candidate, str_view(&completion->sort_text),
                     completion->start, completion->end);
}

void crystal_completion_add_keywords(CrystalCompletion* completion) {
    static const char* const keywords[] = {
        "abstract", "alias", "annotation", "as", "as?", "asm", "begin", "break", "case", "class", "def", "do", "else",
        "elsif", "end", "ensure", "enum", "extend", "false", "for", "fun", "if", "in", "include", "instance_sizeof",
        "is_a?", "lib", "macro", "module", "next", "nil", "nil?", "of", "out", "pointerof", "private", "protected",
        "require", "rescue", "responds_to?", "return", "select", "self", "sizeof", "struct", "super", "then", "true",
        "type", "typeof", "uninitialized", "union", "unless", "until", "when", "while", "with", "yield",
    };
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i) {
        crystal_completion_add(completion, (CrystalCompletionCandidate){
            sv_from_cstr(keywords[i]), SV_LIT("keyword"), SV_LIT(""), SV_LIT("5"), 14,
        });
    }
}

int crystal_completion_kind(StrView kind) {
    /* LSP CompletionItemKind values. */
    static const struct { const char* name; int value; } kinds[] = {
        {"class", 7}, {"struct", 22}, {"union", 22}, {"module", 9}, {"lib", 9}, {"enum", 13},
        {"const", 21}, {"member", 20}, {"getter", 10}, {"setter", 10}, {"macro", 3},
        {"alias", 8}, {"annotation", 8},
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        if (sv_eq_cstr(kind, kinds[i].name)) return kinds[i].value;
    }
    return 2;
}

void crystal_completion_add_std_types(CrystalCompletion* completion) {
    if (!completion->prefix.len) return;
    size_t count;
    const CrystalStdType* types = CrystalStdTypes(&count);
    for (size_t i = 0; i < count; ++i) {
        const StrView name = sv_from_cstr(types[i].name);
        if (sv_find(name, SV_LIT("::"), 0) != SV_NPOS) continue;
        const StrView kind = sv_from_cstr(types[i].kind);
        crystal_completion_add(completion, (CrystalCompletionCandidate){
            crystal_lsp_base_type(name), kind, sv_from_cstr(types[i].doc), SV_LIT("4"), crystal_completion_kind(kind),
        });
    }
}

void crystal_completion_add_std_namespace(CrystalCompletion* completion, StrView container) {
    size_t count;
    const CrystalStdType* types = CrystalStdTypes(&count);
    Str qualified = str_from(container);
    str_append(&qualified, SV_LIT("::"));
    const StrView prefix = str_view(&qualified);
    for (size_t i = 0; i < count; ++i) {
        const StrView name = sv_from_cstr(types[i].name);
        if (!sv_starts_with(name, prefix) || sv_find(name, SV_LIT("::"), prefix.len) != SV_NPOS) continue;
        const StrView label = sv_make(name.ptr + prefix.len, name.len - prefix.len);
        const StrView kind = sv_from_cstr(types[i].kind);
        crystal_completion_add(completion, (CrystalCompletionCandidate){
            label, kind, sv_from_cstr(types[i].doc), SV_LIT("3"), crystal_completion_kind(kind),
        });
    }
    str_free(&qualified);

    const CrystalStdType* type = crystal_std_find_type(container);
    if (!type) return;
    const CrystalStdConst* constants = crystal_std_owner_constants(sv_from_cstr(type->name), &count);
    for (size_t i = 0; i < count; ++i) {
        const CrystalStdConst* entry = &constants[i];
        crystal_completion_add(completion, (CrystalCompletionCandidate){
            sv_from_cstr(entry->name), sv_from_cstr(entry->value), sv_from_cstr(entry->doc), SV_LIT("3"), 21,
        });
    }
}

StrView crystal_completion_namespace(StrView line, int separator) {
    if (separator < 0 || (size_t)separator > line.len) return (StrView){0};
    size_t start = (size_t)separator;
    while (start && (line.ptr[start - 1] == ':' ||
                     crystal_lsp_identifier_byte((unsigned char)line.ptr[start - 1]))) --start;
    return sv_make(line.ptr + start, (size_t)separator - start);
}

static bool candidate_in_mode(CrystalCompletionDefinition def, CrystalCompletionMode mode, StrView container,
                              bool project) {
    const bool method = crystal_lsp_method_kind(def.kind);
    if (mode == CRYSTAL_COMPLETE_RECEIVER) return method && !sv_eq_cstr(def.kind, "fun");
    const bool type = crystal_lsp_type_kind(def.kind);
    const bool constant = sv_eq_cstr(def.kind, "const");
    if (mode == CRYSTAL_COMPLETE_NAMESPACE) {
        return sv_eq(crystal_lsp_last_segment(def.owner), container) &&
               (type || constant || (!project && sv_eq_cstr(def.kind, "member")));
    }
    return project ? !def.owner.len && (method || type) : (method && !def.owner.len) || type || constant;
}

void crystal_completion_add_definitions(CrystalCompletion* completion, CrystalCompletionMode mode, StrView container,
                                        size_t file_count, CrystalCompletionRead read, const void* context,
                                        const CrystalProjectDefinitions* project) {
    const StrView segment = crystal_lsp_last_segment(container);
    for (unsigned source = 0; source < 2; ++source) {
        const bool from_project = source != 0;
        const size_t count = from_project ? (project ? project->len : 0) : file_count;
        for (size_t i = 0; i < count; ++i) {
            CrystalCompletionDefinition def;
            if (from_project) {
                const CrystalProjectDefinition* row = &project->items[i];
                def = (CrystalCompletionDefinition){row->name, row->kind, row->owner, row->signature, row->doc};
            } else {
                def = read(context, i);
            }
            if (!candidate_in_mode(def, mode, segment, from_project)) continue;
            crystal_completion_add(completion, (CrystalCompletionCandidate){
                def.name, def.signature, def.doc, from_project ? SV_LIT("2") : SV_LIT("1"),
                crystal_completion_kind(def.kind),
            });
        }
    }
}

void crystal_completion_add_std_methods(CrystalCompletion* completion, bool receiver) {
    size_t count;
    const CrystalStdMethod* methods = receiver ? CrystalStdMethods(&count) : crystal_std_owner_methods(SV_LIT(""), &count);
    Str signature = {0};
    Str documentation = {0};
    for (size_t i = 0; i < count; ++i) {
        const CrystalStdMethod* method = &methods[i];
        if ((receiver && (!*method->owner || method->kind != 0)) || !isalpha((unsigned char)method->name[0])) continue;
        const StrView label = sv_from_cstr(method->name);
        if (!sv_starts_with(label, completion->prefix) || strmap_has(&completion->seen, label)) continue;
        str_clear(&signature);
        crystal_std_method_signature(&signature, method);
        StrView doc = sv_from_cstr(method->doc);
        if (!receiver) {
            str_clear(&documentation);
            crystal_lsp_method_doc(&documentation,
                (CrystalMethodText){str_view(&signature), sv_from_cstr(method->owner), doc});
            doc = str_view(&documentation);
        }
        crystal_completion_add(completion, (CrystalCompletionCandidate){
            label, str_view(&signature), doc, SV_LIT("3"), receiver ? 2 : 3,
        });
    }
    str_free(&signature);
    str_free(&documentation);
}

void crystal_completion_collect(CrystalCompletion* completion, StrView line, char before, int separator,
                                size_t file_count, const CrystalProjectDefinitions* project,
                                const CrystalCompletionOps* ops, void* context) {
    switch (before) {
    case '.':
        if (ops->receiver(context, completion, crystal_lsp_receiver_text(line, separator))) return;
        crystal_completion_add_definitions(completion, CRYSTAL_COMPLETE_RECEIVER, (StrView){0},
                                           file_count, ops->definition, context, project);
        crystal_completion_add_std_methods(completion, true);
        return;
    case ':': {
        const StrView container = crystal_completion_namespace(line, separator);
        crystal_completion_add_definitions(completion, CRYSTAL_COMPLETE_NAMESPACE, container,
                                           file_count, ops->definition, context, project);
        crystal_completion_add_std_namespace(completion, container);
        return;
    }
    case '@':
        ops->member_variables(context);
        return;
    default:
        ops->lexical(context, completion);
        crystal_completion_add_definitions(completion, CRYSTAL_COMPLETE_PLAIN, (StrView){0},
                                           file_count, ops->definition, context, project);
        crystal_completion_add_std_methods(completion, false);
        crystal_completion_add_std_types(completion);
        crystal_completion_add_keywords(completion);
        return;
    }
}
