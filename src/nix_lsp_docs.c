#include "nix_lsp_docs.h"

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "base/map.h"
#include "json.h"

static bool loaded;
static StrMap docs;

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
static bool capture_docs(Str *source) {
    int output[2];
    if (pipe(output) != 0) return false;
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(output[1], STDOUT_FILENO);
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(output[0]);
        close(output[1]);
        char program[] = "nix";
        char command[] = "__dump-language";
        char *const args[] = {program, command, NULL};
        execvp(program, args);
        _exit(127);
    }
    close(output[1]);
    if (pid < 0) {
        close(output[0]);
        return false;
    }
    char buffer[8192];
    for (;;) {
        const ssize_t count = read(output[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        str_append_n(source, buffer, (size_t)count);
    }
    close(output[0]);
    int status;
    pid_t result;
    do {
        result = waitpid(pid, &status, 0);
    } while (result < 0 && errno == EINTR);
    return result == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

void nix_lsp_docs_load(void) {
    if (loaded) return;
    loaded = true;
    strmap_init(&docs, sizeof(Str));
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    Str source = STR_INIT;
    JsonValue root = {0};
    if (capture_docs(&source) && json_parse(str_view(&source), &root) && root.type == JSON_OBJECT) {
        for (size_t i = 0; i < root.nmembers; ++i) {
            const JsonMember *member = &root.members[i];
            const JsonValue *doc = json_object_get(&member->value, SV_LIT("doc"));
            if (doc && doc->type == JSON_STRING && doc->string.len) {
                Str *stored = strmap_put(&docs, str_view(&member->key), NULL);
                str_set(stored, str_view(&doc->string));
            }
        }
    }
    json_free(&root);
    str_free(&source);
#endif
}

StrView nix_lsp_docs_get(StrView name) {
    const Str *doc = loaded ? strmap_get(&docs, name) : NULL;
    return doc ? str_view(doc) : (StrView){0};
}

void nix_lsp_docs_free(void) {
    if (!loaded) return;
    for (size_t i = 0; i < strmap_len(&docs); ++i) str_free(strmap_value_at(&docs, i));
    strmap_free(&docs);
    loaded = false;
}
