#include "csharp_parse_driver.h"

#include "csharp_tree_diagnostics.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <pthread.h>
#define CS_PARSE_THREAD 1
#endif

const char* cs_parse_without_bom(const char* text, size_t* length) {
    if (*length >= 3 && (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        *length -= 3;
        return text + 3;
    }
    return text;
}

static char16_t* allocate_text(size_t length) {
    if (length >= SIZE_MAX / sizeof(char16_t)) return NULL;
    return malloc((length + 1) * sizeof(char16_t));
}

static bool init_source(CsParseSource* source, char16_t* text, size_t length) {
    text[length] = 0;
    if (!cs_source_index_init(&source->index, text, length)) {
        free(text);
        return false;
    }
    source->text = text;
    source->length = length;
    return true;
}

bool cs_parse_source_utf8(CsParseSource* source, const char* text, size_t length) {
    text = cs_parse_without_bom(text, &length);
    char16_t* buffer = allocate_text(length);
    if (!buffer) return false;
    size_t units = cs_syntax_utf8_to_utf16(text, length, buffer);
    return init_source(source, buffer, units);
}

bool cs_parse_source_utf16(CsParseSource* source, const char16_t* text, size_t length) {
    char16_t* buffer = allocate_text(length);
    if (!buffer) return false;
    if (length) memcpy(buffer, text, length * sizeof(*buffer));
    return init_source(source, buffer, length);
}

void cs_parse_source_free(CsParseSource* source) {
    cs_syntax_arena_free(&source->arena);
    cs_source_index_free(&source->index);
    free(source->text);
    *source = (CsParseSource){0};
}

typedef struct {
    CsGreenText text;
    CsSyntaxArena* arena;
    CsParseEntry entry;
    void* context;
    CsGreenNode* result;
} ParseJob;

static void* run_parse(void* data) {
    ParseJob* job = data;
    job->result = job->entry(job->context, job->text, job->arena);
    return NULL;
}

CsGreenNode* cs_parse_run(CsParseSource* source, CsParseEntry entry, void* context) {
    ParseJob job = {{source->text, source->length}, &source->arena, entry, context, NULL};
#ifdef CS_PARSE_THREAD
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
        pthread_t thread;
        const size_t stack_size = (size_t)512 * 1024 * 1024;
        const bool started = pthread_attr_setstacksize(&attr, stack_size) == 0 &&
                             pthread_create(&thread, &attr, run_parse, &job) == 0;
        pthread_attr_destroy(&attr);
        if (started) {
            pthread_join(thread, NULL);
            return job.result;
        }
    }
#endif
    run_parse(&job);
    return job.result;
}

bool cs_parsed_tree_build(CsParsedTree* tree, CsParseEntry entry, void* context) {
    tree->green_root = cs_parse_run(&tree->source, entry, context);
    if (!tree->green_root) return false;
    tree->root = cs_tree_build(tree->green_root, &tree->source.arena, &tree->tokens);
    if (!tree->root) return false;
    return cs_tree_collect_diagnostics(tree->green_root, &tree->diagnostics);
}

void cs_parsed_tree_free(CsParsedTree* tree) {
    free(tree->tokens.data);
    cs_tree_free_diagnostics(&tree->diagnostics);
    cs_parse_source_free(&tree->source);
    *tree = (CsParsedTree){0};
}
