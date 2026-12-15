#include "python_lsp_external.h"

#include "base/map.h"
#include "base/mem.h"
#include "json.h"
#include "python_lsp_interpreter.h"

#include "embed/lsp/python_definition.py.h"
#include "embed/lsp/python_introspect.py.h"
#include "embed/lsp/python_members.py.h"
#include "embed/lsp/python_modules.py.h"
#include "embed/lsp/python_return_type.py.h"

#include <limits.h>
#include <stdlib.h>

typedef enum { HOVER, MEMBERS, MODULES, RETURN_TYPE, DEFINITION, LOOKUP_COUNT } LookupKind;

typedef struct {
    StrView name, detail, doc;
    int kind;
} Member;

typedef struct {
    Str output;
    ARRAY(Member) members;
    PythonType return_type;
    PythonDefinition definition;
} LookupResult;

struct PythonExternalCache {
    StrMap results[LOOKUP_COUNT];
};

static StrView json_string(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static bool dotted_ident(StrView name) {
    bool start = true;
    for (size_t i = 0; i < name.len; ++i) {
        char c = name.ptr[i];
        if (c == '.' && !start) {
            start = true;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
              (!start && c >= '0' && c <= '9'))) return false;
        start = false;
    }
    return !start;
}

static PythonType parse_type(const JsonValue *value, int depth) {
    PythonType type = {0};
    if (depth > 16) return type;
    StrView name = json_string(json_object_get(value, SV_LIT("name")));
    if (dotted_ident(name)) type.qualified_name = str_from(name);
    const JsonValue *elements = json_object_get(value, SV_LIT("elements"));
    if (elements && elements->type == JSON_ARRAY) {
        for (size_t i = 0; i < elements->len; ++i) {
            *python_type_append_element(&type) = parse_type(&elements->items[i], depth + 1);
        }
    }
    return type;
}

static void parse_members(LookupResult *result) {
    StrView rows = str_view(&result->output), row;
    while (sv_split_next(&rows, '\n', &row)) {
        Member member = {0};
        if (!sv_split_next(&row, '\t', &member.name) || !member.name.len) continue;
        StrView kind;
        if (sv_split_next(&row, '\t', &kind)) {
            Str number = str_from(kind);
            member.kind = atoi(str_cstr(&number));
            str_free(&number);
            sv_split_next(&row, '\t', &member.detail);
            member.doc = row;
        }
        if (member.kind <= 0) member.kind = 5;
        array_push(&result->members, member);
    }
}

static void parse_definition(LookupResult *result, const JsonValue *value) {
    StrView path = json_string(json_object_get(value, SV_LIT("path")));
    if (!path.len) return;
    result->definition.found = true;
    result->definition.path = str_from(path);
    const JsonValue *line = json_object_get(value, SV_LIT("line"));
    if (line && line->type == JSON_NUMBER) {
        double n = line->number;
        result->definition.pos.line = n >= INT_MIN && n <= INT_MAX ? (int)n : INT_MIN;
    }
}

static const LookupResult *cached_lookup(const PythonExternalLookup *lookup, LookupKind kind, StrView name) {
    static const char *const scripts[] = {
        kEmbed_lsp_python_introspect_py, kEmbed_lsp_python_members_py, kEmbed_lsp_python_modules_py,
        kEmbed_lsp_python_return_type_py, kEmbed_lsp_python_definition_py,
    };
    Str python = python_lsp_find_interpreter(lookup->configured, lookup->directory);
    Str key = str_from(str_view(&python));
    str_push(&key, '\n');
    str_append(&key, lookup->directory);
    str_push(&key, '\n');
    str_append(&key, name);
    bool added;
    LookupResult *result = strmap_put(&lookup->cache->results[kind], str_view(&key), &added);
    str_free(&key);
    if (added) {
        Str directory = str_from(lookup->directory);
        Str argument = str_from(name);
        *result = (LookupResult){0};
        result->output = python_lsp_run_introspection(str_cstr(&python), scripts[kind],
                                                      str_cstr(&directory), str_cstr(&argument));
        str_free(&directory);
        str_free(&argument);
        if (kind == MEMBERS || kind == MODULES) {
            parse_members(result);
        } else if (kind == RETURN_TYPE || kind == DEFINITION) {
            JsonValue value = {0};
            if (json_parse(str_view(&result->output), &value)) {
                if (kind == RETURN_TYPE) result->return_type = parse_type(&value, 0);
                else parse_definition(result, &value);
            }
            json_free(&value);
            str_free(&result->output);
        }
    }
    str_free(&python);
    return result;
}

static void clear_results(StrMap *map) {
    for (size_t i = 0; i < strmap_len(map); ++i) {
        LookupResult *result = strmap_value_at(map, i);
        str_free(&result->output);
        array_free(&result->members);
        python_type_free(&result->return_type);
        str_free(&result->definition.path);
    }
    strmap_clear(map);
}

PythonExternalCache *python_external_cache_new(void) {
    PythonExternalCache *cache = xmalloc(sizeof(*cache));
    for (size_t i = 0; i < LOOKUP_COUNT; ++i) strmap_init(&cache->results[i], sizeof(LookupResult));
    return cache;
}

void python_external_cache_clear(PythonExternalCache *cache) {
    // Definition results are keyed by interpreter and retained on configuration changes.
    for (size_t i = 0; i < DEFINITION; ++i) clear_results(&cache->results[i]);
}

void python_external_cache_free(PythonExternalCache *cache) {
    for (size_t i = 0; i < LOOKUP_COUNT; ++i) {
        clear_results(&cache->results[i]);
        strmap_free(&cache->results[i]);
    }
    free(cache);
}

static bool offer_members(const PythonExternalLookup *lookup, LookupKind kind, StrView name,
                          PythonCompletionOffer offer, void *target) {
    const LookupResult *result = cached_lookup(lookup, kind, name);
    for (size_t i = 0; i < result->members.len; ++i) {
        const Member *member = &result->members.items[i];
        offer(target, member->name, member->kind, member->detail, member->doc);
    }
    return result->members.len != 0;
}

bool python_external_members(const void *context, StrView name, PythonCompletionOffer offer, void *target) {
    return offer_members(context, MEMBERS, name, offer, target);
}

bool python_external_modules(const void *context, StrView name, PythonCompletionOffer offer, void *target) {
    return offer_members(context, MODULES, name, offer, target);
}

static PythonType clone_type(const PythonType *source) {
    PythonType type = {.qualified_name = str_from(str_view(&source->qualified_name))};
    for (size_t i = 0; i < source->elements.len; ++i) {
        *python_type_append_element(&type) = clone_type(&source->elements.items[i]);
    }
    return type;
}

PythonType python_external_return_type(const void *context, StrView name) {
    return clone_type(&cached_lookup(context, RETURN_TYPE, name)->return_type);
}

Str python_external_hover(const PythonExternalLookup *lookup, StrView name) {
    return str_from(str_view(&cached_lookup(lookup, HOVER, name)->output));
}

PythonDefinition python_external_definition(const PythonExternalLookup *lookup, StrView name) {
    const PythonDefinition *cached = &cached_lookup(lookup, DEFINITION, name)->definition;
    PythonDefinition result = *cached;
    result.path = str_from(str_view(&cached->path));
    return result;
}
