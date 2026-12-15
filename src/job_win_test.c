// Real Windows pipe/LSP and ConPTY integration checks. Run with a timeout in CI.
#include "base/fs.h"
#include "job.h"
#include "job_win_test_child.h"
#include "json.h"
#include "rpc_framing.h"
#include "vterm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int failures;

static void check(bool ok, const char *message) {
    if (ok) return;
    fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

static void drain(MepJob *job, Str *out) {
    StrList chunks = STRLIST_INIT;
    job_drain_raw(job, SIZE_MAX, SIZE_MAX, &chunks);
    for (size_t i = 0; i < chunks.len; ++i) str_append(out, str_view(&chunks.items[i]));
    strlist_free(&chunks);
}

static void wait_finished(MepJob *job, DWORD timeout) {
    const ULONGLONG start = GetTickCount64();
    while (!job_finished(job) && GetTickCount64() - start < timeout) Sleep(5);
}

static void screen_text(const Vt *term, Str *out) {
    str_clear(out);
    for (int row = 0; row < vt_rows(term); ++row) {
        for (int col = 0; col < vt_cols(term); ++col) str_append_cstr(out, vt_at(term, row, col)->ch);
        str_push(out, '\n');
    }
}

static bool contains(const Str *text, const char *needle) {
    return sv_find(str_view(text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool await_screen(MepJob *job, Vt *term, const char *wanted) {
    const ULONGLONG start = GetTickCount64();
    Str screen = STR_INIT;
    do {
        Str bytes = STR_INIT, reply = STR_INIT;
        drain(job, &bytes);
        if (bytes.len) vt_feed(term, bytes.ptr, bytes.len, &reply);
        if (reply.len) job_write_stdin(job, str_view(&reply));
        str_free(&reply);
        str_free(&bytes);
        screen_text(term, &screen);
        if (contains(&screen, wanted)) {
            str_free(&screen);
            return true;
        }
        Sleep(5);
    } while (GetTickCount64() - start < 8000);
    fprintf(stderr, "Child finished=%d exit=%d\nWanted %s, screen:\n%s\n",
            job_finished(job), job_exit_code(job), wanted, str_cstr(&screen));
    str_free(&screen);
    return false;
}

static void check_pipe(const char *exe, const char *folder) {
    const char *argv[] = {exe, "--pipe-child", "--flood"};
    const JobSpawnOptions raw = {.raw_stdout = true};
    MepJob *pipe = job_spawn(argv, 2, folder, &raw);
    check(!job_spawn_failed(pipe), "pipe subprocess starts (LSP transport)");
    Str payload = str_from(SV_LIT("Content-Length: 7\r\n\r\na\0b\r\nc"));
    char block[8192];
    memset(block, 'x', sizeof(block));
    for (size_t i = 0; i < 32; ++i) str_append(&payload, sv_make(block, sizeof(block)));
    check(job_write_stdin(pipe, str_view(&payload)), "queued binary pipe input accepted");
    job_close_stdin(pipe);
    check(!job_write_stdin(pipe, SV_LIT("late")), "stdin rejects writes after EOF request");
    Str output = STR_INIT;
    const ULONGLONG start = GetTickCount64();
    while (!job_finished(pipe) && GetTickCount64() - start < 8000) {
        drain(pipe, &output);
        Sleep(5);
    }
    drain(pipe, &output);
    check(job_finished(pipe) && job_exit_code(pipe) == 9, "pipe EOF and exit code");
    check(sv_eq(str_view(&output), str_view(&payload)), "raw pipes preserve CRLF, NUL, and queued data");
    JobOutLines errors = {0};
    job_drain_lines(pipe, &errors);
    check(errors.len == 2 && errors.items[0].is_stderr && errors.items[1].is_stderr &&
          sv_eq(str_view(&errors.items[0].text), SV_LIT("separate stderr")) &&
          sv_eq(str_view(&errors.items[1].text), SV_LIT("last stderr")),
          "stderr stays separate, including final partial line");
    job_out_lines_free(&errors);
    str_free(&output);
    str_free(&payload);
    job_free(pipe);

    pipe = job_spawn(argv, 2, NULL, NULL);
    job_write_stdin(pipe, SV_LIT("first\r\nlast"));
    job_close_stdin(pipe);
    wait_finished(pipe, 5000);
    JobOutLines lines = {0};
    job_drain_lines(pipe, &lines);
    size_t stdout_count = 0;
    bool correct = true;
    const StrView expected[] = {SV_LIT("first"), SV_LIT("last")};
    for (size_t i = 0; i < lines.len; ++i) {
        if (lines.items[i].is_stderr) continue;
        correct = correct && stdout_count < 2 &&
                  sv_eq(str_view(&lines.items[i].text), expected[stdout_count]);
        ++stdout_count;
    }
    check(correct && stdout_count == 2, "line-mode pipes handle CRLF and final partial line");
    job_out_lines_free(&lines);
    job_free(pipe);

    const char *missing[] = {"mep-no-such-pipe-program.exe"};
    pipe = job_spawn(missing, 1, NULL, NULL);
    check(job_spawn_failed(pipe), "pipe spawn failure reported");
    job_free(pipe);
}

static void check_backlog(const char *exe, bool pty) {
    const char *argv[] = {exe, pty ? "--child" : "--pipe-child", "--flood"};
    const JobSpawnOptions options = {.raw_stdout = true, .use_pty = pty};
    MepJob *job = job_spawn(argv, 3, NULL, &options);
    if (pty) Sleep(500);
    const size_t size = 2 * 1024 * 1024;
    char *data = malloc(size);
    if (data) {
        memset(data, 'a', size);
        job_write_stdin(job, sv_make(data, size));
        free(data);
    } else {
        check(false, "backlog test input allocated");
    }
    Sleep(pty ? 50 : 500);
    const ULONGLONG start = GetTickCount64();
    job_free(job);
    check(GetTickCount64() - start < 3000, pty ? "backlogged input/output teardown stays prompt"
                                               : "backlogged pipe teardown cancels blocked writer");
}

static void send_lsp(MepJob *job, StrView body) {
    Str frame = STR_INIT;
    rpc_frame_message(&frame, body);
    check(job_write_stdin(job, str_view(&frame)), "LSP request queued");
    str_free(&frame);
}

typedef struct LspReply {
    int id;
    bool found;
    JsonValue message;
} LspReply;

static void receive_lsp(void *context, StrView body) {
    LspReply *reply = context;
    JsonValue message = {0};
    check(json_parse(body, &message), "valid JSON message");
    const JsonValue *id = json_object_get(&message, SV_LIT("id"));
    if (id && id->type == JSON_NUMBER && id->number == reply->id) {
        json_free(&reply->message);
        reply->message = message;
        reply->found = true;
    } else {
        json_free(&message);
    }
}

static JsonValue await_lsp(MepJob *job, Str *buffer, int id) {
    LspReply reply = {.id = id};
    const ULONGLONG start = GetTickCount64();
    while (!reply.found && GetTickCount64() - start < 8000) {
        drain(job, buffer);
        if (!rpc_pump_frames(buffer, receive_lsp, &reply)) {
            check(false, "LSP response framing intact");
            break;
        }
        if (!reply.found) Sleep(5);
    }
    check(reply.found, "LSP reply received");
    return reply.message;
}

static void check_lsp(StrView exe, const char *folder) {
    Str server = path_join(path_dirname(exe), SV_LIT("mep-c-lsp.exe"));
    const char *argv[] = {str_cstr(&server)};
    const JobSpawnOptions raw = {.raw_stdout = true};
    MepJob *job = job_spawn(argv, 1, folder, &raw);
    check(!job_spawn_failed(job), "bundled C language server starts over pipes");
    if (job_spawn_failed(job)) {
        job_free(job);
        str_free(&server);
        return;
    }
    Str buffer = STR_INIT;
    send_lsp(job, SV_LIT("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"capabilities\":{}}}"));
    JsonValue message = await_lsp(job, &buffer, 1);
    const JsonValue *result = json_object_get(&message, SV_LIT("result"));
    const JsonValue *capabilities = result ? json_object_get(result, SV_LIT("capabilities")) : NULL;
    const JsonValue *hover = capabilities ? json_object_get(capabilities, SV_LIT("hoverProvider")) : NULL;
    check(hover && hover->type == JSON_BOOL && hover->boolean, "C server advertises hover");
    json_free(&message);
    send_lsp(job, SV_LIT("{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}"));

    Str code = STR_INIT;
    check(fs_read_file(MEP_SOURCE_DIR "/examples/language/c_example.c", &code), "read C example");
    const size_t at = sv_find(str_view(&code), SV_LIT("printf("), 0);
    check(at != SV_NPOS, "example contains printf");
    JsonValue source = {0};
    json_set_string(&source, str_view(&code));
    Str request = str_from(SV_LIT("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\","
                                 "\"params\":{\"textDocument\":{\"uri\":\"file:///D:/mep/examples/language/c_example.c\","
                                 "\"languageId\":\"c\",\"version\":1,\"text\":"));
    json_dump(&request, &source);
    json_free(&source);
    str_append_cstr(&request, "}}}");
    send_lsp(job, str_view(&request));
    size_t line = 0;
    for (size_t i = 0; at != SV_NPOS && i < at; ++i) if (code.ptr[i] == '\n') ++line;
    str_free(&code);
    str_clear(&request);
    str_appendf(&request, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/hover\","
                          "\"params\":{\"textDocument\":{\"uri\":\"file:///D:/mep/examples/language/c_example.c\"},"
                          "\"position\":{\"line\":%zu,\"character\":5}}}", line);
    send_lsp(job, str_view(&request));
    message = await_lsp(job, &buffer, 2);
    result = json_object_get(&message, SV_LIT("result"));
    str_clear(&request);
    if (result) json_dump(&request, result);
    check(contains(&request, "printf") && contains(&request, "formatted"),
          "printf hover in c_example.c returns signature and documentation");
    json_free(&message);
    str_free(&request);
    send_lsp(job, SV_LIT("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"shutdown\",\"params\":null}"));
    message = await_lsp(job, &buffer, 3);
    json_free(&message);
    send_lsp(job, SV_LIT("{\"jsonrpc\":\"2.0\",\"method\":\"exit\",\"params\":null}"));
    job_free(job);
    str_free(&buffer);
    str_free(&server);
}

static void check_console_child(const char *exe, const Str *folder) {
    const char *argv[] = {exe, "--child", "two words", "", "quote\"here", "trailing\\"};
    const StrView env[] = {SV_LIT("MEP_PTY_TEST"), SV_LIT("child-only"),
                           SV_LIT("TERM"), SV_LIT("xterm-256color")};
    const JobSpawnOptions options = {.raw_stdout = true, .use_pty = true, .env = env, .n_env = 2};
    MepJob *job = job_spawn(argv, 6, str_cstr(folder), &options);
    check(!job_spawn_failed(job), "ConPTY child starts");
    Vt *term = vt_new(24, 80);
    check(await_screen(job, term, "ARG5=trailing\\!"), "argv quoting preserves trailing slash");
    Str screen = STR_INIT;
    screen_text(term, &screen);
    check(contains(&screen, "ENV=child-only"), "child receives environment override");
    Str cwd = str_from(SV_LIT("CWD="));
    str_append(&cwd, path_basename(str_view(folder)));
    check(contains(&screen, str_cstr(&cwd)), "child uses requested cwd");
    str_free(&cwd);
    check(contains(&screen, "ARG2=two words!"), "argument containing spaces");
    check(contains(&screen, "ARG3=!"), "empty argument");
    check(contains(&screen, "ARG4=quote\"here!"), "quoted argument");
    check(getenv("MEP_PTY_TEST") == NULL, "parent environment unchanged");
    check(job_write_stdin(job, SV_LIT("hello\r")), "input accepted");
    check(await_screen(job, term, "INPUT=hello"), "input reaches child");
    job_resize_pty(job, 100, 35);
    vt_resize(term, 35, 100);
    job_write_stdin(job, SV_LIT("size\r"));
    check(await_screen(job, term, "SIZE=100x35"), "resize reaches child console");
    job_write_stdin(job, SV_LIT("quit\r"));
    check(await_screen(job, term, "FINAL_OUTPUT"), "last output reaches VTerm before exit");
    wait_finished(job, 5000);
    check(job_finished(job) && job_exit_code(job) == 7, "exit status is collected");
    str_free(&screen);
    vt_free(term);
    job_free(job);
}

static void check_shells(const Str *folder) {
    const JobSpawnOptions pty = {.raw_stdout = true, .use_pty = true};
    const char *comspec = getenv("COMSPEC");
    const char *shell[] = {comspec ? comspec : "cmd.exe"};
    MepJob *job = job_spawn(shell, 1, str_cstr(folder), &pty);
    Vt *term = vt_new(24, 80);
    check(job_write_stdin(job, SV_LIT("@echo SHELL_^WORKS\r")), "interactive shell input");
    check(await_screen(job, term, "SHELL_WORKS"), "interactive cmd.exe renders");
    job_write_stdin(job, SV_LIT("exit\r"));
    vt_free(term);
    job_free(job);

    const char *command[] = {"cmd.exe", "/d", "/s", "/c", "echo COMMAND_WORKS & exit /b 3"};
    job = job_spawn(command, 5, str_cstr(folder), &pty);
    term = vt_new(24, 80);
    check(await_screen(job, term, "COMMAND_WORKS"), ":term command uses cmd syntax");
    vt_free(term);
    job_free(job);

    const char *powershell[] = {"powershell.exe", "-NoLogo", "-NoProfile", "-Command", "Write-Output POWERSHELL_WORKS"};
    job = job_spawn(powershell, 5, NULL, &pty);
    term = vt_new(24, 80);
    check(await_screen(job, term, "POWERSHELL_WORKS"), "PowerShell executes inside ConPTY");
    vt_free(term);
    job_free(job);

    const char *missing[] = {"mep-no-such-terminal-program.exe"};
    job = job_spawn(missing, 1, NULL, &pty);
    check(job_spawn_failed(job) && job_finished(job), "failed executable spawn is reported");
    job_free(job);
    Str missing_folder = path_join(str_view(folder), SV_LIT("missing"));
    job = job_spawn(command, 1, str_cstr(&missing_folder), &pty);
    check(job_spawn_failed(job), "invalid cwd is reported");
    job_free(job);
    str_free(&missing_folder);
}

static void check_grandchild(const char *exe) {
    const JobSpawnOptions pty = {.raw_stdout = true, .use_pty = true};
    const char *argv[] = {exe, "--child"};
    MepJob *job = job_spawn(argv, 2, NULL, &pty);
    Vt *term = vt_new(24, 80);
    check(await_screen(job, term, "READY"), "parent console starts");
    job_write_stdin(job, SV_LIT("grandchild\r"));
    if (await_screen(job, term, "GRANDCHILD=")) {
        Str screen = STR_INIT;
        screen_text(term, &screen);
        const char *pid_text = strstr(str_cstr(&screen), "GRANDCHILD=") + sizeof("GRANDCHILD=") - 1;
        const DWORD pid = strtoul(pid_text, NULL, 10);
        HANDLE child = OpenProcess(SYNCHRONIZE, FALSE, pid);
        check(child != NULL, "grandchild starts");
        job_kill(job);
        if (child) {
            check(WaitForSingleObject(child, 3000) == WAIT_OBJECT_0, "kill reaches console grandchildren");
            CloseHandle(child);
        }
        str_free(&screen);
    } else {
        check(false, "grandchild pid is reported");
    }
    vt_free(term);
    job_free(job);
}

int main(int argc, char **argv) {
    const int child = job_win_test_child(argc, argv);
    if (child >= 0) return child;

    char exe[MAX_PATH];
    const DWORD length = GetModuleFileNameA(NULL, exe, MAX_PATH);
    if (!length || length >= MAX_PATH) {
        check(false, "test executable path available");
        return 1;
    }
    Str temp = STR_INIT, name = STR_INIT;
    fs_temp_dir(&temp);
    str_appendf(&name, "mep pty test %lu", (unsigned long)GetCurrentProcessId());
    Str folder = path_join(str_view(&temp), str_view(&name));
    str_free(&name);
    str_free(&temp);
    check(fs_mkdir(str_cstr(&folder)), "test working directory created");
    check_pipe(exe, str_cstr(&folder));
    check_backlog(exe, false);
    check_lsp(sv_make(exe, length), str_cstr(&folder));
    check_console_child(exe, &folder);
    check_shells(&folder);
    check_grandchild(exe);
    check_backlog(exe, true);
    fs_remove(str_cstr(&folder));
    str_free(&folder);
    printf("Windows pipe/LSP and ConPTY integration: %d failures\n", failures);
    return failures ? 1 : 0;
}
