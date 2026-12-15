// go/ast's SortImports (import.go), applied by gofmt before printing.
// Copyright 2011 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.
#include "go_sort_imports.h"

#include "base/mem.h"
#include "base/sort.h"
#include "go_scan.h"

#include <stdlib.h>
#include <string.h>

typedef struct ImportSpan {
    int start;
    int end;
} ImportSpan;

typedef struct ImportKey {
    GoImportSpec spec;
    Str path;
    size_t comment_first;
    size_t comment_end;
} ImportKey;

static int compare_keys(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const ImportKey *x = a;
    const ImportKey *y = b;
    int order = sv_cmp(str_view(&x->path), str_view(&y->path));
    if (!order) order = sv_cmp(x->spec.name, y->spec.name);
    if (!order) order = sv_cmp(x->spec.comment, y->spec.comment);
    return order;
}

static int compare_comments(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const GoImportComment *x = a;
    const GoImportComment *y = b;
    return (x->start > y->start) - (x->start < y->start);
}

static bool can_collapse(const ImportKey *prev, const ImportKey *next) {
    return !prev->spec.has_comment &&
           sv_eq(str_view(&prev->path), str_view(&next->path)) &&
           sv_eq(prev->spec.name, next->spec.name);
}

static int source_line(const GoLineTable *lines, int pos) {
    return go_line_position_bounded(lines->starts, lines->count, lines->size, pos).line;
}

static void attach_comments(GoLineTable *lines, const ImportSpan *pos, ImportKey *keys, size_t count,
                            const GoImportComment *comments, size_t comment_count, bool *left) {
    size_t spec = 0;
    for (size_t i = 0; i < comment_count; ++i) {
        const int start = comments[i].start;
        while (spec + 1 < count && pos[spec + 1].start <= start) ++spec;
        if (spec == 0 && pos[spec].start > start) {
            left[i] = true;
        } else if (spec + 1 < count && source_line(lines, pos[spec].start) + 1 == source_line(lines, start)) {
            ++spec;
            left[i] = true;
        }
        ImportKey *key = &keys[spec];
        if (key->comment_end == 0) key->comment_first = i;
        key->comment_end = i + 1;
    }
}

static size_t sort_run(GoLineTable *lines, int closing, GoImportSpec *specs, size_t count,
                       GoImportComment *comments, size_t comment_count) {
    if (count <= 1) return count;

    ImportSpan *pos = xcalloc(count, sizeof *pos);
    ImportKey *keys = xcalloc(count, sizeof *keys);
    for (size_t i = 0; i < count; ++i) {
        pos[i] = (ImportSpan){specs[i].start, specs[i].end};
        keys[i].spec = specs[i];
        if (!go_unquote(specs[i].literal, &keys[i].path)) str_clear(&keys[i].path);
    }

    const int begin = go_line_start(lines->starts, lines->count, source_line(lines, pos[0].start));
    const int last_end = pos[count - 1].end;
    const int end_line = source_line(lines, last_end);
    const int end = (size_t)end_line == lines->count ? last_end : go_line_start(lines->starts, lines->count, end_line + 1);

    size_t first = comment_count;
    size_t limit = comment_count;
    for (size_t i = 0; i < comment_count; ++i) {
        if (comments[i].end >= end) break;
        if (begin <= comments[i].start) {
            if (first == comment_count) first = i;
            limit = i + 1;
        }
    }
    const size_t selected = limit - first;
    GoImportComment *run_comments = selected ? comments + first : NULL;
    bool *left = selected ? xcalloc(selected, sizeof *left) : NULL;
    attach_comments(lines, pos, keys, count, run_comments, selected, left);
    sort_stable(keys, count, sizeof *keys, compare_keys, NULL);

    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        const ImportKey *key = &keys[i];
        if (i + 1 < count && can_collapse(key, &keys[i + 1])) {
            const int line = source_line(lines, key->spec.start);
            if (line != source_line(lines, closing)) lines->count = go_line_merge(lines->starts, lines->count, line);
            continue;
        }
        const ImportSpan slot = pos[kept];
        GoImportSpec spec = key->spec;
        spec.start = slot.start;
        spec.end = slot.end;
        spec.moved = true;
        specs[kept++] = spec;
        for (size_t j = key->comment_first; j < key->comment_end; ++j) {
            GoImportComment *comment = &run_comments[j];
            comment->start = left[j] ? slot.start - 1 : slot.end;
            comment->end = comment->start + comment->last_width;
            comment->moved = true;
        }
    }

    if (selected > 1) sort_stable(run_comments, selected, sizeof *run_comments, compare_comments, NULL);
    for (size_t i = 0; i < count; ++i) str_free(&keys[i].path);
    free(left);
    free(keys);
    free(pos);
    return kept;
}

size_t go_sort_import_block(GoLineTable *lines, int closing, GoImportSpec *specs, size_t count,
                            GoImportComment *comments, size_t comment_count) {
    size_t first = 0;
    size_t kept = 0;
    for (size_t limit = 1; limit <= count; ++limit) {
        if (limit < count && source_line(lines, specs[limit].start) <=
                             1 + source_line(lines, specs[limit - 1].end)) continue;
        const size_t run = sort_run(lines, closing, specs + first, limit - first, comments, comment_count);
        if (kept != first) memmove(specs + kept, specs + first, run * sizeof *specs);
        kept += run;
        first = limit;
    }

    if (kept) {
        const int last = source_line(lines, specs[kept - 1].start);
        int line = source_line(lines, closing);
        while (line > last + 1) lines->count = go_line_merge(lines->starts, lines->count, --line);
    }
    return kept;
}

static void sort_declaration(GoLineTable *lines, GoAstGenDecl *decl, GoImportComment *comments, size_t comment_count) {
    if (!decl->Lparen || !decl->Specs.list_.len) return;
    const size_t len = decl->Specs.list_.len;
    GoAstNode *const *original = decl->Specs.list_.items;
    GoImportSpec *slots = xcalloc(len, sizeof(*slots));
    Str *comment_text = xcalloc(len, sizeof(*comment_text));
    for (size_t i = 0; i < len; ++i) {
        const GoAstImportSpec *spec = original[i];
        if (spec->Comment) comment_text[i] = go_ast_comment_group_text(spec->Comment);
        slots[i] = (GoImportSpec){
            .index = i,
            .start = go_ast_node_start(spec),
            .end = go_ast_node_end(spec),
            .literal = str_view(&spec->Path->Value.value_),
            .name = spec->Name ? str_view(&spec->Name->Name.value_) : (StrView){0},
            .comment = str_view(&comment_text[i]),
            .has_comment = spec->Comment != NULL,
        };
    }

    const size_t count = go_sort_import_block(lines, decl->Rparen, slots, len, comments, comment_count);
    GoAstNodeArray retained = {0};
    go_ast_list_reserve(&retained.list_, count, sizeof(GoAstNode *));
    for (size_t i = 0; i < count; ++i) {
        const GoImportSpec slot = slots[i];
        GoAstNode *node = original[slot.index];
        GoAstImportSpec *spec = node;
        if (slot.moved) {
            if (spec->Name) spec->Name->NamePos = slot.start;
            int length = go_ast_node_end(spec->Path) - go_ast_node_start(spec->Path);
            spec->Path->ValuePos = slot.start;
            if (spec->Path->ValueEnd) spec->Path->ValueEnd = slot.start + length;
            spec->EndPos = slot.end;
        }
        go_ast_list_push(&retained.list_, &node, sizeof(node));
    }
    go_ast_list_free(&decl->Specs.list_);
    decl->Specs = retained;
    for (size_t i = 0; i < len; ++i) str_free(&comment_text[i]);
    free(comment_text);
    free(slots);
}

static GoImportComment *describe_comments(const GoAstCommentGroupArray *array) {
    const size_t count = array->list_.len;
    GoImportComment *comments = xcalloc(count, sizeof(*comments));
    GoAstCommentGroup *const *groups = array->list_.items;
    for (size_t i = 0; i < count; ++i) {
        const GoAstCommentGroup *group = groups[i];
        const size_t len = group->List.list_.len;
        GoAstComment *const *items = group->List.list_.items;
        comments[i] = (GoImportComment){
            .index = i,
            .start = go_ast_node_start(group),
            .end = go_ast_node_end(group),
            .last_width = len ? (int)items[len - 1]->Text.value_.len : 0,
        };
    }
    return comments;
}

static void apply_comments(GoAstCommentGroupArray *array, const GoImportComment *comments) {
    GoAstCommentGroup *const *original = array->list_.items;
    const size_t count = array->list_.len;
    GoAstCommentGroupArray reordered = {0};
    go_ast_list_reserve(&reordered.list_, count, sizeof(GoAstCommentGroup *));
    for (size_t i = 0; i < count; ++i) {
        const GoImportComment slot = comments[i];
        GoAstCommentGroup *group = original[slot.index];
        if (slot.moved) {
            GoAstComment *const *items = group->List.list_.items;
            for (size_t j = 0; j < group->List.list_.len; ++j) items[j]->Slash = slot.start;
        }
        go_ast_list_push(&reordered.list_, &group, sizeof(group));
    }
    go_ast_list_free(&array->list_);
    *array = reordered;
}

static GoAstGenDecl *import_decl(GoAstNode *node) {
    if (go_ast_node_kind(node) != GO_AST_GenDecl) return NULL;
    GoAstGenDecl *decl = node;
    return decl->Tok_ == GO_TOK_IMPORT ? decl : NULL;
}

void go_sort_imports(GoLineTable *lines, GoAstFile *file) {
    GoImportComment *comments = describe_comments(&file->Comments);
    GoAstNode *const *decls = file->Decls.list_.items;
    for (size_t i = 0; i < file->Decls.list_.len; ++i) {
        GoAstGenDecl *decl = import_decl(decls[i]);
        if (!decl) break;
        sort_declaration(lines, decl, comments, file->Comments.list_.len);
    }
    apply_comments(&file->Comments, comments);
    free(comments);

    file->Imports.list_.len = 0;
    for (size_t i = 0; i < file->Decls.list_.len; ++i) {
        GoAstGenDecl *decl = import_decl(decls[i]);
        if (!decl) continue;
        GoAstNode *const *specs = decl->Specs.list_.items;
        for (size_t j = 0; j < decl->Specs.list_.len; ++j) {
            GoAstImportSpec *spec = specs[j];
            go_ast_list_push(&file->Imports.list_, &spec, sizeof(spec));
        }
    }
}
