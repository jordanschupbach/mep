// mep-ts-generate: generate parser.c, node-types.json and runtime headers
// from grammar.js, or from grammar.json when supplied explicitly.
#include "base/fs.h"
#include "grammar_js.h"
#include "pipeline.h"
#include "ts_generate_embedded.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Options {
    size_t abi;
    const char *out_dir, *json, *grammar_dir;
} Options;

static bool parse_abi(const char *value, size_t *abi) {
    if (*value < '0' || *value > '9') return false;
    char *end;
    errno = 0;
    const uintmax_t number = strtoumax(value, &end, 10);
    if (errno == ERANGE || *end || number > SIZE_MAX) return false;
    *abi = (size_t)number;
    return true;
}

static bool parse_options(int argc, char **argv, Options *options) {
    options->abi = 15;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--abi") == 0) {
            if (++i == argc || !parse_abi(argv[i], &options->abi)) return false;
        } else if (strcmp(arg, "--out") == 0) {
            if (++i == argc) return false;
            options->out_dir = argv[i];
        } else if (strcmp(arg, "--json") == 0) {
            if (++i == argc) return false;
            options->json = argv[i];
        } else if ((arg[0] == '-' && arg[1]) || options->grammar_dir) {
            return false;
        } else {
            options->grammar_dir = arg;
        }
    }
    return options->grammar_dir != NULL;
}

static bool read_file(const char *path, Str *out, Str *error) {
    if (fs_read_file(path, out)) return true;
    str_appendf(error, "cannot read %s", path);
    return false;
}

static bool read_grammar(const Options *options, Str *grammar_json, Str *error) {
    if (options->json) return read_file(options->json, grammar_json, error);
    const StrView directory = sv_from_cstr(options->grammar_dir);
    Str path = path_join(directory, SV_LIT("grammar.js"));
    bool ok;
    if (fs_exists(str_cstr(&path))) {
        ok = tsgen_evaluate_grammar_js(str_cstr(&path), grammar_json, error);
    } else {
        str_free(&path);
        path = path_join(directory, SV_LIT("src/grammar.json"));
        ok = read_file(str_cstr(&path), grammar_json, error);
    }
    str_free(&path);
    return ok;
}

static bool read_version_file(const char *path, TsGenVersion *version, Str *error) {
    Str source = STR_INIT, message = STR_INIT;
    TsJson json = TS_JSON_INIT;
    bool ok = read_file(path, &source, error);
    if (ok) {
        ok = ts_json_parse(str_view(&source), &json, &message);
        if (!ok) {
            str_appendf(error, "Failed to parse `%s` -- %s", path, str_cstr(&message));
        } else {
            const TsJson *value = ts_json_get(ts_json_get(&json, SV_LIT("metadata")), SV_LIT("version"));
            if (!value || value->kind != TS_JSON_STRING) {
                str_appendf(error, "Failed to parse `%s` -- missing field `version`", path);
                ok = false;
            } else {
                unsigned major = 0, minor = 0, patch = 0;
                if (sscanf(str_cstr(&value->string), "%u.%u.%u", &major, &minor, &patch) != 3 ||
                    major > 255 || minor > 255 || patch > 255) {
                    str_appendf(error, "Failed to parse `%s` version as semver", path);
                    ok = false;
                } else {
                    *version = (TsGenVersion){(uint8_t)major, (uint8_t)minor, (uint8_t)patch};
                }
            }
        }
    }
    ts_json_free(&json);
    str_free(&message);
    str_free(&source);
    return ok;
}

// Start with an absolute spelling so relative grammar directories still
// search parents outside the checkout. Preserve the lexical path when
// walking parents, as the previous driver did for symlinked directories.
static bool read_version(StrView grammar_dir, TsGenVersion *version, bool *found, Str *error) {
    Str cwd = STR_INIT;
    if (!path_is_absolute(grammar_dir) && !fs_cwd(&cwd)) {
        str_append_cstr(error, "cannot resolve the current directory");
        str_free(&cwd);
        return false;
    }
    Str directory = path_join(str_view(&cwd), grammar_dir);
    str_free(&cwd);
    bool ok = true;
    for (;;) {
        Str candidate = path_join(str_view(&directory), SV_LIT("tree-sitter.json"));
        const bool exists = fs_exists(str_cstr(&candidate));
        if (exists) {
            ok = read_version_file(str_cstr(&candidate), version, error);
            *found = ok;
        }
        str_free(&candidate);
        if (exists) break;

        const StrView path = str_view(&directory);
        const StrView parent = path_dirname(path);
        if (!parent.len || parent.len == path.len) break;
        str_truncate(&directory, parent.len);
    }
    str_free(&directory);
    return ok;
}

static bool write_file(StrView dir, StrView name, StrView content, Str *error) {
    Str path = path_join(dir, name);
    const bool ok = fs_write_file(str_cstr(&path), content);
    if (!ok) str_appendf(error, "Failed to write %s", str_cstr(&path));
    str_free(&path);
    return ok;
}

static bool write_outputs(const Options *options, StrView grammar, StrView parser, StrView nodes, Str *error) {
    Str directory = options->out_dir ? str_from_cstr(options->out_dir)
        : path_join(sv_from_cstr(options->grammar_dir), SV_LIT("src"));
    const StrView dir = str_view(&directory);
    Str runtime_dir = path_join(dir, SV_LIT("tree_sitter"));
    bool ok = fs_mkdir_p(str_cstr(&runtime_dir));
    if (!ok) {
        str_appendf(error, "Failed to create %s", str_cstr(&runtime_dir));
    } else {
        ok = (options->json || write_file(dir, SV_LIT("grammar.json"), grammar, error)) &&
             write_file(dir, SV_LIT("parser.c"), parser, error) &&
             write_file(dir, SV_LIT("node-types.json"), nodes, error) &&
             write_file(dir, SV_LIT("tree_sitter/alloc.h"), sv_from_cstr(kTemplateAllocH), error) &&
             write_file(dir, SV_LIT("tree_sitter/array.h"), sv_from_cstr(kTemplateArrayH), error) &&
             write_file(dir, SV_LIT("tree_sitter/parser.h"), sv_from_cstr(kTemplateParserH), error);
    }
    str_free(&runtime_dir);
    str_free(&directory);
    return ok;
}

static bool generate(Options options, Str *error) {
    Str grammar = STR_INIT, message = STR_INIT, parser = STR_INIT, nodes = STR_INIT;
    TsJson json = TS_JSON_INIT;
    Arena arena;
    arena_init(&arena);
    TsGrammar parsed;
    bool ok = read_grammar(&options, &grammar, error);
    if (ok && !ts_json_parse(str_view(&grammar), &json, &message)) {
        str_appendf(error, "Failed to load grammar.json -- %s", str_cstr(&message));
        ok = false;
    }

    TsGenVersion version = {0};
    bool has_version = false;
    if (ok) ok = tsgen_parse_grammar(&json, &arena, &parsed, error);
    if (ok) ok = read_version(sv_from_cstr(options.grammar_dir), &version, &has_version, error);
    if (ok) {
        if (!has_version && options.abi > 14) {
            printf("Warning: No `tree-sitter.json` file found in your grammar, this file is required to generate with ABI %zu. "
                   "Using ABI version 14 instead.\n", options.abi);
            options.abi = 14;
        }
        tsgen_render_grammar(&parsed, options.abi, has_version ? &version : NULL, &parser, &nodes);
        ok = write_outputs(&options, str_view(&grammar), str_view(&parser), str_view(&nodes), error);
    }
    arena_free(&arena);
    ts_json_free(&json);
    str_free(&grammar);
    str_free(&message);
    str_free(&parser);
    str_free(&nodes);
    return ok;
}

int main(int argc, char **argv) {
    Options options = {0};
    if (!parse_options(argc, argv, &options)) {
        fprintf(stderr, "usage: mep-ts-generate [--abi N] [--out DIR] [--json FILE] GRAMMAR_DIR\n");
        return 2;
    }
    Str error = STR_INIT;
    const bool ok = generate(options, &error);
    if (!ok) fprintf(stderr, "mep-ts-generate: %s\n", str_cstr(&error));
    str_free(&error);
    return ok ? 0 : 1;
}
