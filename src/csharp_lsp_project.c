#include "csharp_lsp_project.h"

#include "base/array.h"
#include "base/mem.h"

#include <ctype.h>

typedef struct {
    Str path;
    CsLspSourceRows declarations;
} ProjectFile;

struct CsLspProject {
    ARRAY(ProjectFile) files;
    size_t version;
};

CsLspProject* cs_lsp_project_store_create(void) {
    return xcalloc(1, sizeof(CsLspProject));
}

static void free_file(ProjectFile* file) {
    str_free(&file->path);
    cs_lsp_source_rows_free(&file->declarations);
}

void cs_lsp_project_store_free(CsLspProject* project) {
    for (size_t i = 0; i < project->files.len; ++i) free_file(&project->files.items[i]);
    array_free(&project->files);
    free(project);
}

static void normalize_bases(StrList* bases) {
    Str joined = strlist_join(bases, SV_LIT(", "));
    strlist_free(bases);
    StrView text = str_view(&joined);
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i <= text.len; ++i) {
        if (i < text.len && text.ptr[i] == '<') ++depth;
        if (i < text.len && text.ptr[i] == '>') --depth;
        if (i != text.len && (text.ptr[i] != ',' || depth)) continue;
        while (start < i && text.ptr[start] == ' ') ++start;
        if (start < i) strlist_push(bases, sv_sub(text, start, i - start));
        start = i + 1;
    }
    str_free(&joined);
}

static void append_type_parameter(StrList* parameters, StrView text) {
    if (text.len > 2 && sv_starts_with(text, SV_LIT("in")) && isupper((unsigned char)text.ptr[2]))
        text = sv_tail(text, 2);
    if (text.len > 3 && sv_starts_with(text, SV_LIT("out")) && isupper((unsigned char)text.ptr[3]))
        text = sv_tail(text, 3);
    strlist_push(parameters, text);
}

static void normalize_type_parameters(CsLspSourceTypeRow* row) {
    // Workspace lookup historically derives generic arity from the indexed signature.
    strlist_free(&row->type_parameters);
    Str needle = str_from(str_view(&row->name));
    str_append_cstr(&needle, "<");
    StrView signature = str_view(&row->signature);
    size_t open = sv_find(signature, str_view(&needle), 0);
    size_t start = open == SV_NPOS ? signature.len : open + needle.len;
    str_free(&needle);
    Str parameter = STR_INIT;
    int depth = 0;
    for (size_t i = start; i < signature.len; ++i) {
        char ch = signature.ptr[i];
        if (ch == '<') ++depth;
        if (ch == '>' && depth-- == 0) break;
        if (ch == ',' && !depth) {
            append_type_parameter(&row->type_parameters, str_view(&parameter));
            str_clear(&parameter);
        } else if (!isspace((unsigned char)ch)) {
            str_append_n(&parameter, &ch, 1);
        }
    }
    if (parameter.len) append_type_parameter(&row->type_parameters, str_view(&parameter));
    str_free(&parameter);
}

void cs_lsp_project_store_update(CsLspProject* project, StrView path, const CsParsedTree* tree) {
    ProjectFile file = {.path = str_from(path)};
    cs_lsp_analyze_tree(tree, NULL, &file.declarations);
    for (size_t i = 0; i < file.declarations.types.len; ++i) {
        CsLspSourceTypeRow* row = &file.declarations.types.items[i];
        normalize_bases(&row->bases);
        normalize_type_parameters(row);
    }
    for (size_t i = 0; i < project->files.len; ++i) {
        ProjectFile* existing = &project->files.items[i];
        if (!sv_eq(str_view(&existing->path), str_view(&file.path))) continue;
        free_file(existing);
        array_remove(&project->files, i);
        break;
    }
    array_push(&project->files, file);
    ++project->version;
}

size_t cs_lsp_project_store_count(const CsLspProject* project) { return project->files.len; }

size_t cs_lsp_project_store_version(const CsLspProject* project) { return project->version; }

CsLspProjectFile cs_lsp_project_store_file(const CsLspProject* project, size_t index) {
    const ProjectFile* file = &project->files.items[index];
    return (CsLspProjectFile){str_view(&file->path), &file->declarations};
}
