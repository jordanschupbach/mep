// Windows terminal transport. Included only by job.c so Windows handles
// and SDK headers stay out of job.h and the editor's other translation units.
#include <wchar.h>

// A growable wide string.
typedef struct WBuf {
    wchar_t *items;
    size_t len, cap;
} WBuf;

static void wbuf_push(WBuf *b, wchar_t c) { array_push(b, c); }

static void wbuf_append(WBuf *b, const wchar_t *s, size_t n) {
    array_reserve(b, b->len + n + 1);
    memcpy(b->items + b->len, s, n * sizeof(wchar_t));
    b->len += n;
}

static const wchar_t *wbuf_cstr(WBuf *b) {
    array_reserve(b, b->len + 1);
    b->items[b->len] = 0;
    return b->items;
}

// UTF-8 -> UTF-16; an empty buffer for invalid input, as the C++ did.
static void terminal_wide(StrView s, WBuf *out) {
    out->len = 0;
    if (s.len == 0) return;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.ptr, (int)s.len, NULL, 0);
    if (!n) return;
    array_reserve(out, (size_t)n + 1);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.ptr, (int)s.len, out->items, n);
    out->len = (size_t)n;
}

// CreateProcess takes one command line. Escape each argv element using the
// Windows CRT rules, including empty arguments and backslashes before quotes.
static void terminal_quote(WBuf *out, const wchar_t *s, size_t n) {
    wbuf_push(out, L'"');
    size_t slashes = 0;
    for (size_t i = 0; i < n; i++) {
        const wchar_t c = s[i];
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        for (size_t k = 0; k < (c == L'"' ? slashes * 2 + 1 : slashes); k++) wbuf_push(out, L'\\');
        slashes = 0;
        wbuf_push(out, c);
    }
    for (size_t k = 0; k < slashes * 2; k++) wbuf_push(out, L'\\');
    wbuf_push(out, L'"');
}

static void terminal_close_handle(HANDLE *h) {
    if (*h) CloseHandle(*h);
    *h = NULL;
}

// The child's environment: mep's own plus extra_env, keys compared
// case-insensitively (a later value replaces an earlier one, keeping the
// first spelling of the key), sorted the way Windows expects.
typedef struct EnvVar {
    WBuf key, value;
} EnvVar;

typedef struct EnvVars {
    EnvVar *items;
    size_t len, cap;
} EnvVars;

static void env_set(EnvVars *env, const wchar_t *key, size_t klen, const wchar_t *value, size_t vlen) {
    WBuf k = {NULL, 0, 0};
    wbuf_append(&k, key, klen);
    for (size_t i = 0; i < env->len; i++) {
        if (_wcsicmp(wbuf_cstr(&env->items[i].key), wbuf_cstr(&k)) == 0) {
            env->items[i].value.len = 0;
            wbuf_append(&env->items[i].value, value, vlen);
            array_free(&k);
            return;
        }
    }
    EnvVar v;
    v.key = k;
    v.value.items = NULL;
    v.value.len = v.value.cap = 0;
    wbuf_append(&v.value, value, vlen);
    array_push(env, v);
}

static int env_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    EnvVar *x = (EnvVar *)a, *y = (EnvVar *)b;
    return _wcsicmp(wbuf_cstr(&x->key), wbuf_cstr(&y->key));
}

// Builds the CREATE_UNICODE_ENVIRONMENT block into `block`.
static void build_environment(MepJob *j, WBuf *block) {
    EnvVars env = {NULL, 0, 0};
    wchar_t *sys = GetEnvironmentStringsW();
    if (sys) {
        for (const wchar_t *p = sys; *p; p += wcslen(p) + 1) {
            const size_t len = wcslen(p);
            const wchar_t *eq = wcschr(p + (p[0] == L'=' ? 1 : 0), L'=');
            if (eq) env_set(&env, p, (size_t)(eq - p), eq + 1, len - (size_t)(eq - p) - 1);
        }
        FreeEnvironmentStringsW(sys);
    }
    WBuf k = {NULL, 0, 0}, v = {NULL, 0, 0};
    for (size_t i = 0; i + 1 < j->extra_env.len; i += 2) {
        terminal_wide(str_view(&j->extra_env.items[i]), &k);
        terminal_wide(str_view(&j->extra_env.items[i + 1]), &v);
        env_set(&env, k.items, k.len, v.items, v.len);
    }
    array_free(&k);
    array_free(&v);
    sort_stable(env.items, env.len, sizeof *env.items, env_cmp, NULL);
    block->len = 0;
    for (size_t i = 0; i < env.len; i++) {
        wbuf_append(block, env.items[i].key.items, env.items[i].key.len);
        wbuf_push(block, L'=');
        wbuf_append(block, env.items[i].value.items, env.items[i].value.len);
        wbuf_push(block, 0);
        array_free(&env.items[i].key);
        array_free(&env.items[i].value);
    }
    wbuf_push(block, 0);
    array_free(&env);
}

static void build_command(const char *const *argv, size_t argc, WBuf *command) {
    WBuf w = {NULL, 0, 0};
    command->len = 0;
    for (size_t i = 0; i < argc; i++) {
        if (command->len) wbuf_push(command, L' ');
        terminal_wide(sv_from_cstr(argv[i]), &w);
        terminal_quote(command, w.items, w.len);
    }
    array_free(&w);
}

struct WinState {
    HANDLE process, tree, input, output, error;
    HPCON console;
    Mutex console_mu;
    Thread writer;
    bool writer_started;
    AtomicInt writer_done;
    AtomicInt stdin_closing;
};

static WinState *win_state_new(void) {
    WinState *s = (WinState *)xcalloc(1, sizeof *s);
    mutex_init(&s->console_mu);
    return s;
}

static void win_state_free(WinState *s) {
    // Close output before the pseudoconsole: ClosePseudoConsole can emit a
    // final frame and would otherwise wait forever for an absent reader.
    terminal_close_handle(&s->output);
    terminal_close_handle(&s->error);
    terminal_close_handle(&s->input);
    if (s->console) ClosePseudoConsole(s->console);
    terminal_close_handle(&s->process);
    terminal_close_handle(&s->tree);
    mutex_destroy(&s->console_mu);
    free(s);
}

static void win_read_pty(void *arg);
static void win_read_pipes(void *arg);
static void win_write_pty(void *arg);

// Common tail of both spawns: the job object that owns the process tree,
// then the threads.
static bool win_adopt(MepJob *j, WinState *state, PROCESS_INFORMATION *process) {
    state->process = process->hProcess;
    // Own the tree, including grandchildren; closing a pane must not leave
    // a shell's foreground program alive. ConPTY sessions also die with mep.
    state->tree = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    memset(&limits, 0, sizeof limits);
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!state->tree ||
        !SetInformationJobObject(state->tree, JobObjectExtendedLimitInformation, &limits, sizeof limits) ||
        !AssignProcessToJobObject(state->tree, state->process)) {
        TerminateProcess(state->process, 1);
        CloseHandle(process->hThread);
        return false;
    }
    return true;
}

static void win_spawn_pty(MepJob *j, const char *const *argv, size_t argc, const char *cwd) {
    // Pipe-based jobs have a separate protocol (distinct stderr and EOF).
    // Only terminal jobs go through ConPTY; never send VT framing to an LSP.
    if (!j->use_pty || argc == 0 || !argv[0][0]) {
        mark_spawn_failed(j);
        return;
    }
    WinState *state = win_state_new();
    HANDLE child_input = NULL, child_output = NULL;
    WBuf environment = {NULL, 0, 0}, command = {NULL, 0, 0}, directory = {NULL, 0, 0}, w = {NULL, 0, 0};
    unsigned char *storage = NULL;
    bool ok = false;
    if (!CreatePipe(&child_input, &state->input, NULL, 65536) || !CreatePipe(&state->output, &child_output, NULL, 65536))
        goto done;
    {
        COORD size = {80, 24};
        if (FAILED(CreatePseudoConsole(size, child_input, child_output, 0, &state->console))) goto done;
    }
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    storage = (unsigned char *)xmalloc(bytes ? bytes : 1);
    STARTUPINFOEXW startup;
    memset(&startup, 0, sizeof startup);
    startup.StartupInfo.cb = sizeof startup;
    // Do not copy mep's redirected standard handles into the console child.
    // Null handles are populated from its new console during attachment.
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)storage;
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) goto done;
    if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, state->console,
                                   sizeof(HPCON), NULL, NULL)) {
        DeleteProcThreadAttributeList(startup.lpAttributeList);
        goto done;
    }
    build_environment(j, &environment);
    build_command(argv, argc, &command);
    {
        // cmd.exe parses /c itself, rather than using CRT argv unescaping.
        // Preserve the command string verbatim inside the /s /c outer quotes.
        terminal_wide(sv_from_cstr(argv[0]), &w);
        const wchar_t *exe = wbuf_cstr(&w);
        const wchar_t *base = exe;
        for (const wchar_t *p = exe; *p; p++)
            if (*p == L'/' || *p == L'\\') base = p + 1;
        if (_wcsicmp(base, L"cmd.exe") == 0 && argc == 5 && strcmp(argv[3], "/c") == 0) {
            command.len = 0;
            terminal_quote(&command, w.items, w.len);
            static const wchar_t kMid[] = L" /d /s /c \"";
            wbuf_append(&command, kMid, wcslen(kMid));
            terminal_wide(sv_from_cstr(argv[4]), &w);
            wbuf_append(&command, w.items, w.len);
            wbuf_push(&command, L'"');
        }
    }
    terminal_wide(sv_from_cstr(cwd ? cwd : ""), &directory);
    PROCESS_INFORMATION process;
    memset(&process, 0, sizeof process);
    const BOOL created = CreateProcessW(NULL, (wchar_t *)wbuf_cstr(&command), NULL, NULL, FALSE,
                                       EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                       environment.items, (cwd && cwd[0]) ? wbuf_cstr(&directory) : NULL,
                                       &startup.StartupInfo, &process);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    terminal_close_handle(&child_input);
    terminal_close_handle(&child_output);
    if (!created || !win_adopt(j, state, &process)) goto done;
    j->pid = (int)process.dwProcessId;
    j->windows = state;
    state = NULL;
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    j->windows->writer_started = thread_start(&j->windows->writer, win_write_pty, j);
    j->reader_started = thread_start(&j->reader_thread, win_read_pty, j);
    ok = true;
done:
    terminal_close_handle(&child_input);
    terminal_close_handle(&child_output);
    if (state) win_state_free(state);
    free(storage);
    array_free(&environment);
    array_free(&command);
    array_free(&directory);
    array_free(&w);
    if (!ok) mark_spawn_failed(j);
}

static void win_spawn_pipes(MepJob *j, const char *const *argv, size_t argc, const char *cwd) {
    if (argc == 0 || !argv[0][0]) {
        mark_spawn_failed(j);
        return;
    }
    WinState *state = win_state_new();
    HANDLE child_in = NULL, child_out = NULL, child_err = NULL;
    WBuf environment = {NULL, 0, 0}, command = {NULL, 0, 0}, directory = {NULL, 0, 0};
    unsigned char *storage = NULL;
    bool ok = false;
    SECURITY_ATTRIBUTES security = {sizeof(SECURITY_ATTRIBUTES), NULL, TRUE};
    if (!CreatePipe(&child_in, &state->input, &security, 65536) ||
        !CreatePipe(&state->output, &child_out, &security, 65536) ||
        !CreatePipe(&state->error, &child_err, &security, 65536) ||
        !SetHandleInformation(state->input, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(state->output, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(state->error, HANDLE_FLAG_INHERIT, 0))
        goto done;
    {
        // Only these three handles may cross into the child. Other
        // concurrent jobs must not inherit pipe ends and keep one another's
        // EOF alive.
        HANDLE handles[3] = {child_in, child_out, child_err};
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
        storage = (unsigned char *)xmalloc(bytes ? bytes : 1);
        STARTUPINFOEXW startup;
        memset(&startup, 0, sizeof startup);
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = child_in;
        startup.StartupInfo.hStdOutput = child_out;
        startup.StartupInfo.hStdError = child_err;
        startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)storage;
        if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) goto done;
        if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                       sizeof handles, NULL, NULL)) {
            DeleteProcThreadAttributeList(startup.lpAttributeList);
            goto done;
        }
        build_environment(j, &environment);
        build_command(argv, argc, &command);
        terminal_wide(sv_from_cstr(cwd ? cwd : ""), &directory);
        PROCESS_INFORMATION process;
        memset(&process, 0, sizeof process);
        const BOOL created = CreateProcessW(
            NULL, (wchar_t *)wbuf_cstr(&command), NULL, NULL, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | CREATE_NO_WINDOW,
            environment.items, (cwd && cwd[0]) ? wbuf_cstr(&directory) : NULL, &startup.StartupInfo, &process);
        DeleteProcThreadAttributeList(startup.lpAttributeList);
        if (!created || !win_adopt(j, state, &process)) goto done;
        terminal_close_handle(&child_in);
        terminal_close_handle(&child_out);
        terminal_close_handle(&child_err);
        j->pid = (int)process.dwProcessId;
        j->windows = state;
        state = NULL;
        ResumeThread(process.hThread);
        CloseHandle(process.hThread);
        j->windows->writer_started = thread_start(&j->windows->writer, win_write_pty, j);
        j->reader_started = thread_start(&j->reader_thread, win_read_pipes, j);
        ok = true;
    }
done:
    terminal_close_handle(&child_in);
    terminal_close_handle(&child_out);
    terminal_close_handle(&child_err);
    if (state) win_state_free(state);
    free(storage);
    array_free(&environment);
    array_free(&command);
    array_free(&directory);
    if (!ok) mark_spawn_failed(j);
}

static bool win_raw_backlogged(MepJob *j) {
    mutex_lock(&j->mu);
    const bool b = j->pending_raw_bytes >= MAX_PENDING_RAW_BYTES;
    mutex_unlock(&j->mu);
    return b;
}

static void win_finish(MepJob *j) {
    WaitForSingleObject(j->windows->process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(j->windows->process, &code);
    j->exit_code = (int)code;
    atomic_int_store(&j->finished, 1);
    activity_wake_main_loop();
}

static void win_read_pipes(void *arg) {
    MepJob *j = (MepJob *)arg;
    WinState *w = j->windows;
    Str out_partial = STR_INIT, err_partial = STR_INIT;
    while (!atomic_int_load(&j->stopping) && (w->output || w->error)) {
        bool progress = false;
        for (int is_error = 0; is_error < 2; is_error++) {
            HANDLE *pipe = is_error ? &w->error : &w->output;
            if (!*pipe) continue;
            if (!is_error && j->raw_stdout && win_raw_backlogged(j)) continue;
            DWORD available = 0;
            if (!PeekNamedPipe(*pipe, NULL, 0, NULL, &available, NULL)) {
                terminal_close_handle(pipe);
                continue;
            }
            if (!available) continue;
            char data[8192];
            DWORD count = 0;
            if (!ReadFile(*pipe, data, available < sizeof data ? available : (DWORD)sizeof data, &count, NULL) || !count) {
                terminal_close_handle(pipe);
                continue;
            }
            if (!is_error && j->raw_stdout) push_raw(j, data, count);
            else feed_chunk(j, is_error ? &err_partial : &out_partial, data, count, is_error != 0);
            progress = true;
            activity_wake_main_loop();
        }
        if (!progress) Sleep(5);
    }
    if (out_partial.len) push_line(j, false, str_view(&out_partial));
    if (err_partial.len) push_line(j, true, str_view(&err_partial));
    str_free(&out_partial);
    str_free(&err_partial);
    if (atomic_int_load(&j->stopping)) job_kill(j);
    win_finish(j);
}

static void win_write_pty(void *arg) {
    MepJob *j = (MepJob *)arg;
    WinState *w = j->windows;
    Str chunk = STR_INIT;
    while (!atomic_int_load(&j->stopping) && !atomic_int_load(&j->finished)) {
        mutex_lock(&j->stdin_mu);
        const size_t n = j->stdin_queue.len < 4096 ? j->stdin_queue.len : 4096;
        // Keep the bytes counted until the blocking write completes.
        str_set(&chunk, sv_make(j->stdin_queue.ptr, n));
        mutex_unlock(&j->stdin_mu);
        if (chunk.len == 0) {
            if (atomic_int_load(&w->stdin_closing)) {
                terminal_close_handle(&w->input);
                break;
            }
            Sleep(5);
            continue;
        }
        DWORD written = 0;
        if (!WriteFile(w->input, chunk.ptr, (DWORD)chunk.len, &written, NULL)) break;
        mutex_lock(&j->stdin_mu);
        str_erase(&j->stdin_queue, 0, written);
        mutex_unlock(&j->stdin_mu);
    }
    str_free(&chunk);
    atomic_int_store(&w->writer_done, 1);
}

static void win_close_console(void *arg) {
    WinState *w = (WinState *)arg;
    mutex_lock(&w->console_mu);
    ClosePseudoConsole(w->console);
    w->console = NULL;
    mutex_unlock(&w->console_mu);
}

static void win_read_pty(void *arg) {
    MepJob *j = (MepJob *)arg;
    WinState *w = j->windows;
    Thread closer;
    bool closer_started = false;
    for (;;) {
        if (atomic_int_load(&j->stopping)) break;
        if (!closer_started && WaitForSingleObject(w->process, 0) == WAIT_OBJECT_0) {
            // Close can emit output, so keep draining concurrently until EOF.
            closer_started = thread_start(&closer, win_close_console, w);
        }
        if (win_raw_backlogged(j)) {
            Sleep(5);
            continue;
        }
        DWORD available = 0;
        if (!PeekNamedPipe(w->output, NULL, 0, NULL, &available, NULL)) break;
        if (!available) {
            Sleep(5);
            continue;
        }
        char data[8192];
        DWORD got = 0;
        if (!ReadFile(w->output, data, available < sizeof data ? available : (DWORD)sizeof data, &got, NULL) || !got) break;
        push_raw(j, data, got);
        activity_wake_main_loop();
    }
    if (atomic_int_load(&j->stopping)) {
        job_kill(j);
        terminal_close_handle(&w->output);  // release a closer blocked on its final frame
    }
    if (closer_started) thread_join(&closer);
    win_finish(j);
}

static void win_kill(MepJob *j) {
    if (j->windows && j->windows->process && !atomic_int_load(&j->finished)) {
        atomic_int_store(&j->killed, 1);
        TerminateJobObject(j->windows->tree, 1);
        TerminateProcess(j->windows->process, 1);
    }
}

static bool win_write_stdin(MepJob *j, StrView data) {
    WinState *w = j->windows;
    if (!w || atomic_int_load(&j->finished) || atomic_int_load(&j->stopping) || atomic_int_load(&w->writer_done))
        return false;
    mutex_lock(&j->stdin_mu);
    const bool closing = atomic_int_load(&w->stdin_closing) != 0;
    if (!closing) str_append(&j->stdin_queue, data);
    mutex_unlock(&j->stdin_mu);
    return !closing;
}

static void win_close_stdin(MepJob *j) {
    if (!j->use_pty && j->windows) atomic_int_store(&j->windows->stdin_closing, 1);
}

static void win_resize(MepJob *j, int cols, int rows) {
    WinState *w = j->windows;
    if (!w) return;
    // The console is closing: keep the UI draining its output rather than wait.
    if (!mutex_try_lock(&w->console_mu)) return;
    if (w->console) {
        COORD size;
        size.X = (SHORT)(cols < 1 ? 1 : cols > 32767 ? 32767 : cols);
        size.Y = (SHORT)(rows < 1 ? 1 : rows > 32767 ? 32767 : rows);
        ResizePseudoConsole(w->console, size);
    }
    mutex_unlock(&w->console_mu);
}

static void win_close(MepJob *j) {
    WinState *w = j->windows;
    if (!w) return;
    job_request_stop(j);
    job_kill(j);
    // A paste may have filled the input pipe. Cancel its synchronous
    // writer until it observes stopping; never join a thread parked in
    // WriteFile.
    while (w->writer_started && !atomic_int_load(&w->writer_done)) {
        CancelSynchronousIo((HANDLE)w->writer.handle);
        Sleep(1);
    }
    if (w->writer_started) thread_join(&w->writer);
    if (j->reader_started) thread_join(&j->reader_thread);
    win_state_free(w);
    j->windows = NULL;
}
