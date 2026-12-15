// Checks freshness, structure, control bytes, links and coverage for help/.
// Usage: mep-check-help <mep> [--strict] [--min-coverage N] [--repo DIR]
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "help_text.h"
#include "base/map.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#ifndef MEP_SOURCE_DIR
#define MEP_SOURCE_DIR "."
#endif

static void fail(StrList *problems, const char *format, ...) MEP_PRINTF(2, 3);
static void fail(StrList *problems, const char *format, ...) {
    Str message = STR_INIT;
    va_list args;
    va_start(args, format);
    str_vappendf(&message, format, args);
    va_end(args);
    strlist_push(problems, str_view(&message));
    str_free(&message);
}

static Str read_text(const char *path) {
    Str text = STR_INIT;
    read_tool_text(path, &text);
    return text;
}

static bool at_case(StrView text, size_t pos, StrView token) {
    if (pos > text.len || token.len > text.len - pos) return false;
    for (size_t i = 0; i < token.len; ++i) {
        if (tolower((unsigned char)text.ptr[pos + i]) != tolower((unsigned char)token.ptr[i])) return false;
    }
    return true;
}

static size_t find_case(StrView text, size_t pos, StrView token) {
    for (; pos < text.len; ++pos) {
        if (at_case(text, pos, token)) return pos;
    }
    return SV_NPOS;
}

static Str replace_extension(StrView path, StrView extension) {
    const StrView previous = path_extension(path);
    Str out = str_from(sv_sub(path, 0, path.len - previous.len));
    str_append(&out, extension);
    return out;
}

static bool create_temp_dir(Str *out) {
    Str root = STR_INIT;
    fs_temp_dir(&root);
#ifndef _WIN32
    *out = path_join(str_view(&root), SV_LIT("mep-check-help-XXXXXX"));
    const bool created = mkdtemp(out->ptr) != NULL;
#else
    bool created = false;
    for (int attempt = 0; attempt < 100 && !created; ++attempt) {
        unsigned nonce;
        if (!os_random_bytes(&nonce, sizeof(nonce))) break;
        str_clear(out);
        str_appendf(out, "%s/mep-check-help-%u", str_cstr(&root), nonce);
        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str_cstr(out), -1, NULL, 0);
        if (length <= 0) break;
        wchar_t *wide = malloc((size_t)length * sizeof(*wide));
        if (!wide) break;
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str_cstr(out), -1, wide, length))
            created = CreateDirectoryW(wide, NULL) != 0;
        free(wide);
    }
#endif
    str_free(&root);
    return created;
}

static int run_export(char *mep, Str *source, Str *out, StrView temp, Str *error) {
    Str stderr_path = path_join(temp, SV_LIT(".stderr"));
    Str stdout_path = path_join(temp, SV_LIT(".stdout"));
    int code = 127;
#ifdef _WIN32
    Str command = STR_INIT;
    str_appendf(&command, "\"\"%s\" --export-org \"%s\" \"%s\" >\"%s\" 2>\"%s\"\"",
                mep, str_cstr(source), str_cstr(out), str_cstr(&stdout_path), str_cstr(&stderr_path));
    code = system(str_cstr(&command));
    str_free(&command);
#else
    posix_spawn_file_actions_t actions;
    int rc = posix_spawn_file_actions_init(&actions);
    if (rc == 0) {
        rc = posix_spawn_file_actions_addopen(&actions, 1, str_cstr(&stdout_path), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (rc == 0)
            rc = posix_spawn_file_actions_addopen(&actions, 2, str_cstr(&stderr_path), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        char flag[] = "--export-org";
        char *argv[] = {mep, flag, source->ptr, out->ptr, NULL};
        pid_t pid;
        if (rc == 0) rc = posix_spawn(&pid, mep, &actions, NULL, argv, environ);
        posix_spawn_file_actions_destroy(&actions);
        if (rc == 0) {
            int status;
            pid_t waited;
            do {
                waited = waitpid(pid, &status, 0);
            } while (waited < 0 && errno == EINTR);
            if (waited == pid && WIFEXITED(status)) code = WEXITSTATUS(status);
            else if (waited == pid && WIFSIGNALED(status)) code = -WTERMSIG(status);
        }
    }
    if (rc != 0) str_appendf(error, "cannot run %s", mep);
#endif
    if (!error->len) {
        Str message = read_text(str_cstr(&stderr_path));
        str_set(error, trim_text(str_view(&message)));
        str_free(&message);
    }
    str_free(&stdout_path);
    str_free(&stderr_path);
    return code;
}

static void check_freshness(char *mep, StrView help, const StrList *org, StrList *problems) {
    Str temp = STR_INIT;
    if (!create_temp_dir(&temp)) {
        fail(problems, "cannot create temporary directory for help export");
        str_free(&temp);
        return;
    }
    for (size_t i = 0; i < org->len; ++i) {
        const StrView name = str_view(&org->items[i]);
        if (sv_starts_with(name, SV_LIT("_"))) continue;
        Str html_name = replace_extension(name, SV_LIT("html"));
        Str committed = path_join(help, str_view(&html_name));
        if (!fs_exists(str_cstr(&committed))) {
            fail(problems, "%s: no exported %s (run `just help`)", name.ptr, str_cstr(&html_name));
        } else {
            Str source = path_join(help, name);
            Str output = path_join(str_view(&temp), str_view(&html_name));
            Str error = STR_INIT;
            const int code = run_export(mep, &source, &output, str_view(&temp), &error);
            if (code != 0) {
                if (!error.len) str_appendf(&error, "%d", code);
                fail(problems, "%s: export failed: %s", name.ptr, str_cstr(&error));
            } else {
                Str fresh = STR_INIT, old = STR_INIT;
                fs_read_file(str_cstr(&output), &fresh);
                fs_read_file(str_cstr(&committed), &old);
                if (!sv_eq(str_view(&fresh), str_view(&old)))
                    fail(problems, "%s is stale -- it differs from what %s exports now (run `just help`)",
                         str_cstr(&html_name), name.ptr);
                str_free(&fresh);
                str_free(&old);
            }
            str_free(&error);
            str_free(&source);
            str_free(&output);
        }
        str_free(&committed);
        str_free(&html_name);
    }
    fs_remove_all(str_cstr(&temp));
    str_free(&temp);
}

static void check_bytes(StrView data, const char *name, StrList *problems) {
    bool bad[32] = {false};
    for (size_t i = 0; i < data.len; ++i) {
        const unsigned char byte = (unsigned char)data.ptr[i];
        if (byte < 9 || (byte > 13 && byte < 32)) bad[byte] = true;
    }
    StrList hexes = {0};
    size_t first = SV_NPOS;
    for (unsigned byte = 0; byte < 32; ++byte) {
        if (!bad[byte]) continue;
        if (first == SV_NPOS) first = sv_find_char(data, (char)byte, 0);
        char hex[12];
        snprintf(hex, sizeof(hex), "'0x%x'", byte);
        strlist_push_cstr(&hexes, hex);
    }
    if (hexes.len) {
        strlist_sort(&hexes);
        Str list = strlist_join(&hexes, SV_LIT(", "));
        fail(problems, "%s: control byte(s) [%s] in the exported HTML (first at offset %zu)"
             " -- an unsubstituted exporter placeholder, not something the source can contain",
             name, str_cstr(&list), first);
        str_free(&list);
    }
    strlist_free(&hexes);
}

static bool has_title(StrView text) {
    const StrView open = SV_LIT("<title>"), close = SV_LIT("</title>");
    for (size_t pos = find_case(text, 0, open); pos != SV_NPOS; pos = find_case(text, pos + 1, open)) {
        const size_t start = skip_space(text, pos + open.len);
        if (start < text.len) {
            uint32_t cp;
            const size_t size = utf8_decode(text.ptr + start, text.len - start, &cp);
            if (find_case(text, start + size, close) != SV_NPOS) return true;
        }
    }
    return false;
}

static bool has_section(StrView text) {
    const StrView meta = SV_LIT("<meta"), name = SV_LIT("name=\"help-section\""), content = SV_LIT("content=\"");
    for (size_t pos = find_case(text, 0, meta); pos != SV_NPOS; pos = find_case(text, pos + 1, meta)) {
        const size_t after_meta = pos + meta.len;
        const size_t name_pos = skip_space(text, after_meta);
        if (name_pos == after_meta || !at_case(text, name_pos, name)) continue;
        const size_t after_name = name_pos + name.len;
        const size_t content_pos = skip_space(text, after_name);
        if (content_pos == after_name || !at_case(text, content_pos, content)) continue;
        const size_t start = content_pos + content.len;
        const size_t end = sv_find_char(text, '"', start);
        if (end != SV_NPOS && end > start) return true;
    }
    return false;
}

static void remove_blocks(Str *text, StrView open, StrView close) {
    const StrView input = str_view(text);
    Str out = STR_INIT;
    size_t cursor = 0;
    while (cursor < input.len) {
        const size_t pos = sv_find(input, open, cursor);
        if (pos == SV_NPOS) break;
        const size_t end = sv_find(input, close, pos + open.len);
        if (end == SV_NPOS) break;
        str_append(&out, sv_sub(input, cursor, pos - cursor));
        cursor = end + close.len;
    }
    str_append(&out, sv_tail(input, cursor));
    str_free(text);
    *text = out;
}

static void check_links(StrView help, StrView text, const char *name, StrList *problems) {
    const StrView keyword = SV_LIT("href=\"");
    size_t pos = 0;
    while ((pos = sv_find(text, keyword, pos)) != SV_NPOS) {
        const size_t start = pos + keyword.len;
        const size_t end = sv_find_char(text, '"', start);
        if (end == SV_NPOS || end == start) {
            ++pos;
            continue;
        }
        const StrView href = sv_sub(text, start, end - start);
        pos = end + 1;
        if (sv_starts_with(href, SV_LIT("http://")) || sv_starts_with(href, SV_LIT("https://")) ||
            sv_starts_with(href, SV_LIT("mailto:")) || sv_starts_with(href, SV_LIT("#"))) continue;
        Str path = path_join(help, sv_sub(href, 0, sv_find_char(href, '#', 0)));
        if (!fs_exists(str_cstr(&path)))
            fail(problems, "%s: broken link to %.*s", name, (int)href.len, href.ptr);
        str_free(&path);
    }
}

static Str snippet(StrView text) {
    Str out = STR_INIT;
    size_t count = 0;
    for (size_t pos = skip_space(text, 0); pos < text.len && count < 60;) {
        uint32_t cp;
        pos += utf8_decode(text.ptr + pos, text.len - pos, &cp);
        if (unicode_space(cp)) {
            pos = skip_space(text, pos);
            if (pos == text.len) break;
            cp = ' ';
        }
        str_push_codepoint(&out, cp);
        ++count;
    }
    return out;
}

static void check_source_links(StrView text, const char *name, StrList *problems) {
    size_t pos = 0;
    while ((pos = sv_find(text, SV_LIT("[["), pos)) != SV_NPOS) {
        const size_t first = sv_find_char(text, ']', pos + 2);
        if (first == SV_NPOS) break;
        if (!at(text, first, SV_LIT("]["))) {
            ++pos;
            continue;
        }
        const size_t second = sv_find_char(text, ']', first + 2);
        if (second == SV_NPOS) break;
        const StrView desc = sv_sub(text, first + 2, second - first - 2);
        if (!at(text, second, SV_LIT("]]")) || sv_find_char(desc, '\n', 0) == SV_NPOS) {
            ++pos;
            continue;
        }
        Str summary = snippet(sv_sub(text, pos, second + 2 - pos));
        fail(problems, "%s: link split across lines -- %s", name, str_cstr(&summary));
        str_free(&summary);
        pos = second + 2;
    }
}

static void check_pages(StrView help, const StrList *html, const StrList *org, StrList *problems) {
    StrList structure = {0}, links = {0};
    for (size_t i = 0; i < html->len; ++i) {
        const StrView name = str_view(&html->items[i]);
        Str path = path_join(help, name);
        Str bytes = STR_INIT;
        fs_read_file(str_cstr(&path), &bytes);
        check_bytes(str_view(&bytes), name.ptr, problems);
        str_free(&bytes);

        Str text = read_text(str_cstr(&path));
        if (!has_title(str_view(&text))) fail(&structure, "%s: no <title> (the sidebar label)", name.ptr);
        if (!has_section(str_view(&text))) {
            Str source = replace_extension(name, SV_LIT("org"));
            fail(&structure, "%s: no help-section meta -- add `#+HTML_HEAD: <meta name=\"help-section\" ...>` to "
                 "%s (see help/_template.org)", name.ptr, str_cstr(&source));
            str_free(&source);
        }
        remove_blocks(&text, SV_LIT("<pre"), SV_LIT("</pre>"));
        remove_blocks(&text, SV_LIT("<code"), SV_LIT("</code>"));
        check_links(help, str_view(&text), name.ptr, &links);
        str_free(&text);
        str_free(&path);
    }
    for (size_t i = 0; i < structure.len; ++i) strlist_push(problems, str_view(&structure.items[i]));
    for (size_t i = 0; i < links.len; ++i) strlist_push(problems, str_view(&links.items[i]));
    strlist_free(&structure);
    strlist_free(&links);

    for (size_t i = 0; i < org->len; ++i) {
        const StrView name = str_view(&org->items[i]);
        Str path = path_join(help, name);
        Str text = read_text(str_cstr(&path));
        check_source_links(str_view(&text), name.ptr, problems);
        str_free(&text);
        str_free(&path);
    }
}

static void scan_bindings(StrView text, bool leaders, StrMap *names) {
    const StrView keyword = leaders ? SV_LIT("mep.leader_map('") : SV_LIT("mep.command('");
    size_t pos = 0;
    while ((pos = sv_find(text, keyword, pos)) != SV_NPOS) {
        const size_t start = pos + keyword.len;
        size_t end = start;
        size_t next;
        if (leaders) {
            end = sv_find_char(text, '\'', start);
            if (end == SV_NPOS) break;
            next = skip_space(text, end + 1);
            if (end == start || !at(text, next, SV_LIT(","))) {
                ++pos;
                continue;
            }
        } else {
            while (end < text.len && (isalnum((unsigned char)text.ptr[end]) || text.ptr[end] == '_')) ++end;
            if (end == start || !at(text, end, SV_LIT("'"))) {
                ++pos;
                continue;
            }
            next = end;
        }
        strmap_put(names, sv_sub(text, start, end - start), NULL);
        pos = next + 1;
    }
}

typedef struct Missing {
    size_t count;
    Str summary;
} Missing;

static Missing find_missing(const StrMap *names, StrView prose, bool leaders) {
    Missing missing = {0};
    Str needle = STR_INIT;
    size_t *order = strmap_sorted_order(names);
    for (size_t i = 0; i < strmap_len(names); ++i) {
        StrView name = strmap_key_at(names, order[i]);
        str_set(&needle, leaders ? SV_LIT("<leader>") : SV_LIT(""));
        str_append(&needle, name);
        if (sv_find(prose, str_view(&needle), 0) != SV_NPOS) continue;
        if (missing.count < 12) {
            if (missing.count) str_append_cstr(&missing.summary, ", ");
            str_append(&missing.summary, name);
        }
        ++missing.count;
    }
    if (missing.count > 12) str_append_cstr(&missing.summary, " ...");
    free(order);
    str_free(&needle);
    return missing;
}

// Shortest round-tripping decimal, using the existing diagnostic's
// fixed/scientific thresholds.
static Str float_repr(double value) {
    if (isnan(value)) return str_from_cstr("nan");
    if (isinf(value)) return str_from_cstr(value < 0 ? "-inf" : "inf");
    char buf[64];
    int precision = 1;
    for (; precision < 17; ++precision) {
        snprintf(buf, sizeof(buf), "%.*e", precision - 1, value);
        if (strtod(buf, NULL) == value) break;
    }
    snprintf(buf, sizeof(buf), "%.*e", precision - 1, value);
    const int exponent = atoi(strchr(buf, 'e') + 1);
    if (exponent < -4 || exponent >= 16) return str_from_cstr(buf);
    const int decimals = precision - 1 - exponent;
    snprintf(buf, sizeof(buf), "%.*f", decimals > 0 ? decimals : 0, value);
    Str result = str_from_cstr(buf);
    if (!strchr(buf, '.')) str_append_cstr(&result, ".0");
    return result;
}

static void coverage(StrView repo, StrView help, const StrList *org,
                     bool strict, double minimum, StrList *problems) {
    Str path = path_join(repo, SV_LIT("src/pure_c/main.c"));
    Str text = read_text(str_cstr(&path));
    str_free(&path);
    path = path_join(repo, SV_LIT("src/builtin_lua.c"));
    Str builtin = read_text(str_cstr(&path));
    str_push(&text, '\n');
    str_append(&text, str_view(&builtin));
    str_free(&builtin);
    str_free(&path);

    StrMap commands, leaders;
    strmap_init(&commands, 1);
    strmap_init(&leaders, 1);
    scan_bindings(str_view(&text), false, &commands);
    scan_bindings(str_view(&text), true, &leaders);
    str_free(&text);

    Str prose = STR_INIT;
    for (size_t i = 0; i < org->len; ++i) {
        path = path_join(help, str_view(&org->items[i]));
        text = read_text(str_cstr(&path));
        if (i != 0) str_push(&prose, '\n');
        str_append(&prose, str_view(&text));
        str_free(&text);
        str_free(&path);
    }

    Missing missing_commands = find_missing(&commands, str_view(&prose), false);
    Missing missing_keys = find_missing(&leaders, str_view(&prose), true);
    const size_t total = strmap_len(&commands) + strmap_len(&leaders);
    const size_t documented = total - missing_commands.count - missing_keys.count;
    const double pct = total ? 100.0 * (double)documented / (double)total : 100.0;
    printf("coverage: %zu/%zu (%.1f%%) of %zu commands and %zu <leader> bindings are mentioned in help/\n",
           documented, total, pct, strmap_len(&commands), strmap_len(&leaders));
    if (missing_commands.count)
        printf("  undocumented commands (%zu): %s\n", missing_commands.count, str_cstr(&missing_commands.summary));
    if (missing_keys.count)
        printf("  undocumented <leader> keys (%zu): %s\n", missing_keys.count, str_cstr(&missing_keys.summary));
    str_free(&missing_commands.summary);
    str_free(&missing_keys.summary);
    if (strict && pct < minimum) {
        Str required = float_repr(minimum);
        fail(problems, "coverage %.1f%% is below the required %s%%", pct, str_cstr(&required));
        str_free(&required);
    }
    strmap_free(&commands);
    strmap_free(&leaders);
    str_free(&prose);
}

static int usage(void) {
    fprintf(stderr, "usage: mep-check-help [--strict] [--min-coverage MIN_COVERAGE] [--repo DIR] mep\n");
    return 2;
}

static const char *option_value(int argc, char **argv, int *index, StrView flag) {
    const StrView arg = sv_from_cstr(argv[*index]);
    if (sv_eq(arg, flag) && *index + 1 < argc) return argv[++*index];
    if (arg.len > flag.len && arg.ptr[flag.len] == '=' && sv_starts_with(arg, flag)) return arg.ptr + flag.len + 1;
    return NULL;
}

int main(int argc, char **argv) {
    char *mep = NULL;
    bool strict = false;
    double minimum = 95.0;
    const char *repo = MEP_SOURCE_DIR;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        const char *value;
        if (strcmp(arg, "--strict") == 0) {
            strict = true;
        } else if ((value = option_value(argc, argv, &i, SV_LIT("--min-coverage"))) != NULL) {
            char *end;
            minimum = strtod(value, &end);
            if (*value == '\0' || *end != '\0') return usage();
        } else if ((value = option_value(argc, argv, &i, SV_LIT("--repo"))) != NULL) {
            repo = value;
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage();
            return 0;
        } else if ((arg[0] == '-' && arg[1] != '\0') || (mep && *mep)) {
            return usage();
        } else {
            mep = argv[i];
        }
    }
    if (!mep || !*mep) return usage();
    if (!fs_is_file(mep)) {
        fprintf(stderr, "check_help: no mep binary at %s\n", mep);
        return 2;
    }

    Str help = path_join(sv_from_cstr(repo), SV_LIT("help"));
    StrList names = {0}, html = {0}, org = {0}, problems = {0};
    fs_list_dir(str_cstr(&help), &names);
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        const StrView extension = path_extension(name);
        if (sv_eq(extension, SV_LIT("html"))) strlist_push(&html, name);
        else if (sv_eq(extension, SV_LIT("org"))) strlist_push(&org, name);
    }
    strlist_free(&names);

    check_freshness(mep, str_view(&help), &org, &problems);
    check_pages(str_view(&help), &html, &org, &problems);
    coverage(sv_from_cstr(repo), str_view(&help), &org, strict, minimum, &problems);
    fflush(stdout);
    const bool failed = problems.len != 0;
    if (failed) {
        fprintf(stderr, "\ncheck_help: %zu problem(s):\n", problems.len);
        for (size_t i = 0; i < problems.len; ++i) fprintf(stderr, "  - %s\n", str_cstr(&problems.items[i]));
    } else {
        printf("check_help: help/ is consistent\n");
    }
    strlist_free(&org);
    strlist_free(&html);
    strlist_free(&problems);
    str_free(&help);
    return failed ? 1 : 0;
}
