// Roslyn fixture runner and corpus-formatting CLI for mep's C# formatter.
#include "base/fs.h"
#include "csharp_format_driver.h"
#include "csharp_format_test_scramble.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void write_corpus_file(const char* out_dir, const char* path, StrView text) {
    Str dest = STR_INIT;
    Str cwd = STR_INIT;
    str_append_cstr(&dest, out_dir);
    if (*path != '/' && fs_cwd(&cwd)) {
        str_append(&dest, str_view(&cwd));
        str_append_cstr(&dest, "/");
    }
    str_append_cstr(&dest, path);
    Str parent = STR_INIT;
    str_append(&parent, path_dirname(str_view(&dest)));
    fs_mkdir_p(str_cstr(&parent));
    fs_write_file(str_cstr(&dest), text);
    str_free(&parent);
    str_free(&cwd);
    str_free(&dest);
}

static int format_file(const char* path, const char* out_dir, const CsFormatOptions* options) {
    Str source = STR_INIT;
    if (!fs_read_file(path, &source)) {
        printf("error %s 0: cannot read\n", path);
        str_free(&source);
        return 1;
    }
    CsFormatResult result;
    bool ok = cs_format_source(str_view(&source), options, &result);
    int status = 0;
    if (!*out_dir) {
        if (!ok) {
            fprintf(stderr, "%s:%d: %s\n", path, result.error_line, result.error);
            status = 1;
        }
        fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
    } else {
        write_corpus_file(out_dir, path, str_view(&result.text));
        if (ok) printf("ok %s\n", path);
        else printf("error %s %d: %s\n", path, result.error_line, result.error);
    }
    str_free(&result.text);
    str_free(&source);
    return status;
}

static int scramble_file(const char* path, const char* out_dir, unsigned long long seed) {
    Str source = STR_INIT;
    if (!fs_read_file(path, &source)) {
        str_free(&source);
        return 0;
    }
    Str candidate = STR_INIT;
    StrView text = sv_make(str_cstr(&source), source.len);
    StrList signature = STRLIST_INIT;
    cs_format_scramble_signature(text, &signature);
    unsigned long long state = seed ^ cs_format_scramble_path_hash(path);
    static const int levels[] = {2, 1, 1};
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i) {
        if (cs_format_scramble_try(text, &signature, &state, levels[i], &candidate)) break;
    }
    if (candidate.len) {
        write_corpus_file(out_dir, path, str_view(&candidate));
        printf("ok %s\n", path);
    } else {
        printf("skip %s\n", path);
    }
    strlist_free(&signature);
    str_free(&candidate);
    str_free(&source);
    return 0;
}

typedef struct {
    const char* out_dir;
    CsFormatOptions options;
    unsigned long long seed;
    bool scramble;
} CorpusCommand;

static int process_path(const CorpusCommand* command, const char* path) {
    if (command->scramble) return scramble_file(path, command->out_dir, command->seed);
    return format_file(path, command->out_dir, &command->options);
}

static int process_stdin(const CorpusCommand* command) {
    int status = 0;
    Str line = STR_INIT;
    int byte;
    while ((byte = getchar()) != EOF) {
        if (byte == '\n') {
            if (line.len) status |= process_path(command, str_cstr(&line));
            str_truncate(&line, 0);
        } else {
            char unit = (char)byte;
            str_append_n(&line, &unit, 1);
        }
    }
    if (line.len) status |= process_path(command, str_cstr(&line));
    str_free(&line);
    return status;
}

static int corpus_files(int argc, char** argv, bool scramble) {
    if (scramble && argc < 3) return 2;
    CorpusCommand command = {.out_dir = "", .options = {.verify = true}, .scramble = scramble};
    if (scramble) command.seed = strtoull(argv[2], NULL, 10);
    bool stdin_list = false;
    int files = 0;
    for (int i = scramble ? 3 : 2; i < argc; ++i) {
        const char* arg = argv[i];
        if (strcmp(arg, "--out") == 0 && i + 1 < argc) command.out_dir = argv[++i];
        else if (!scramble && strcmp(arg, "--indent") == 0 && i + 1 < argc) {
            command.options.indent_size = command.options.tab_size = atoi(argv[++i]);
        } else if (!scramble && strcmp(arg, "--tabs") == 0) command.options.use_tabs = true;
        else if (strcmp(arg, "--stdin-list") == 0) stdin_list = true;
        else argv[2 + files++] = argv[i];
    }
    if (scramble && !*command.out_dir) {
        fputs("--scramble requires --out DIR\n", stderr);
        return 2;
    }
    int status = 0;
    for (int i = 0; i < files; ++i) status |= process_path(&command, argv[2 + i]);
    if (stdin_list) status |= process_stdin(&command);
    return status;
}

static const struct {
    const char* name;
    const char* input;
    const char* expected;
} cases[] = {
#include "csharp_format_test_cases.inc"
};

static int run_cases(void) {
    const CsFormatOptions options = {.verify = true};
    int failed = 0;
    size_t count = sizeof(cases) / sizeof(cases[0]);
    for (size_t i = 0; i < count; ++i) {
        CsFormatResult result;
        bool ok = cs_format_source(sv_from_cstr(cases[i].input), &options, &result);
        if (!ok || !sv_eq_cstr(str_view(&result.text), cases[i].expected)) {
            ++failed;
            printf("FAIL %s%s%s\n--- input\n%s\n--- expected\n%s\n--- got\n%s\n",
                   cases[i].name, ok ? "" : ": ", ok ? "" : result.error,
                   cases[i].input, cases[i].expected, str_cstr(&result.text));
        } else {
            CsFormatResult again;
            if (!cs_format_source(str_view(&result.text), &options, &again) ||
                !sv_eq(str_view(&again.text), str_view(&result.text))) {
                ++failed;
                printf("FAIL %s: not idempotent\n%s\n", cases[i].name, str_cstr(&again.text));
            }
            str_free(&again.text);
        }
        str_free(&result.text);
    }

    // A 50,000-term expression exercises the formatter's deep-stack path.
    Str deep = STR_INIT;
    str_append_cstr(&deep, "class C { string M() { return \"a\"");
    for (int i = 1; i < 50000; ++i) str_append_cstr(&deep, " + \"a\"");
    str_append_cstr(&deep, "; } }\n");
    CsFormatResult result;
    bool ok = cs_format_source(str_view(&deep), &options, &result);
    if (!ok || !sv_eq(str_view(&result.text), str_view(&deep))) {
        ++failed;
        printf("FAIL deep concatenation%s%s\n", ok ? "" : ": ", ok ? "" : result.error);
    }
    str_free(&result.text);
    str_free(&deep);
    printf("%zu/%zu cases passed\n", count + 1 - (size_t)failed, count + 1);
    return failed ? 1 : 0;
}

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return corpus_files(argc, argv, false);
    if (argc >= 2 && strcmp(argv[1], "--scramble") == 0) return corpus_files(argc, argv, true);
    return run_cases();
}
