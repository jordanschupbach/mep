#include "r_lsp_help.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#include "embed/lsp/r_help.R.h"
#endif

namespace {
constexpr auto kHelpTimeout = std::chrono::seconds(5);
constexpr size_t kMaxHelpBytes = 1024 * 1024;

// Arguments are data, never interpolated into R code. help() reads installed
// aliases, including names such as spline.des whose page is named splineDesign.
// Do not library()/requireNamespace() the target package: documentation lookup
// must not run its .onLoad or any code in the document being edited.
constexpr const char *kHelpScript = kEmbed_lsp_r_help_R;

#if defined(_WIN32)
// CreateProcess receives an argv-encoded command line directly, without cmd.exe.
std::string QuoteArgument(const std::string &arg) {
    std::string out = "\"";
    size_t slashes = 0;
    for (char ch : arg) {
        if (ch == '\\') { slashes++; continue; }
        out.append(slashes * (ch == '"' ? 2 : 1), '\\');
        slashes = 0;
        if (ch == '"') out += '\\';
        out += ch;
    }
    out.append(slashes * 2, '\\');
    return out + '"';
}
#endif

// The nearest `.Renviron` above the document: where a project names its own
// library (R_LIBS_USER=...), as an interactive R started there would read it.
std::string ProjectRenviron(const std::string &cwd) {
    if (cwd.empty()) return {};
    std::error_code ec;
    std::filesystem::path dir = std::filesystem::absolute(cwd, ec);
    if (ec) return {};
    for (;;) {
        const std::filesystem::path file = dir / ".Renviron";
        if (std::filesystem::is_regular_file(file, ec)) return file.string();
        if (!dir.has_parent_path() || dir.parent_path() == dir) return {};
        dir = dir.parent_path();
    }
}

// `renviron`, when set, becomes R_ENVIRON_USER for the child only.
std::string RunHelp(const std::vector<std::string> &args, const std::string &cwd, const std::string &renviron) {
    const auto deadline = std::chrono::steady_clock::now() + kHelpTimeout;
    std::string out;
#if defined(_WIN32)
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, &security, 0)) return {};
    SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);
    HANDLE null = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &security, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = null;
    startup.hStdOutput = writer;
    startup.hStdError = null;
    PROCESS_INFORMATION process{};
    std::string command;
    for (const auto &arg : args) command += (command.empty() ? "" : " ") + QuoteArgument(arg);
    if (!renviron.empty()) SetEnvironmentVariableA("R_ENVIRON_USER", renviron.c_str());
    const BOOL started = CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                       nullptr, cwd.empty() ? nullptr : cwd.c_str(), &startup, &process);
    if (!renviron.empty()) SetEnvironmentVariableA("R_ENVIRON_USER", nullptr);
    CloseHandle(writer);
    if (null != INVALID_HANDLE_VALUE) CloseHandle(null);
    if (!started) { CloseHandle(reader); return {}; }
    bool failed = false;
    for (;;) {
        if (std::chrono::steady_clock::now() >= deadline) { failed = true; break; }
        DWORD available = 0;
        if (!PeekNamedPipe(reader, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available != 0) {
            char buffer[4096];
            DWORD got = 0;
            if (!ReadFile(reader, buffer, std::min<DWORD>(available, sizeof(buffer)), &got, nullptr)) break;
            out.append(buffer, got);
            if (out.size() > kMaxHelpBytes) { failed = true; break; }
        } else if (WaitForSingleObject(process.hProcess, 10) == WAIT_OBJECT_0) break;
    }
    if (failed || WaitForSingleObject(process.hProcess, 0) != WAIT_OBJECT_0) {
        failed = true;
        TerminateProcess(process.hProcess, 1);
    }
    WaitForSingleObject(process.hProcess, 1000);
    DWORD status = 1;
    GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(reader);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return failed || status != 0 ? std::string() : out;
#else
    int fds[2];
    if (pipe(fds) != 0) return {};
    std::vector<char *> argv;
    for (const auto &arg : args) argv.push_back(const_cast<char *>(arg.c_str()));
    argv.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return {}; }
    if (pid == 0) {
        setpgid(0, 0);
        const int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, STDIN_FILENO); dup2(null, STDERR_FILENO); }
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(127);
        if (!renviron.empty()) setenv("R_ENVIRON_USER", renviron.c_str(), 1);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(fds[1]);
    bool failed = false;
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) { failed = true; break; }
        pollfd fd{fds[0], POLLIN, 0};
        const int ready = poll(&fd, 1, static_cast<int>(left.count()));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) { failed = true; break; }
        char buffer[4096];
        const ssize_t got = read(fds[0], buffer, sizeof(buffer));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        out.append(buffer, static_cast<size_t>(got));
        if (out.size() > kMaxHelpBytes) { failed = true; break; }
    }
    close(fds[0]);
    int status = 0;
    // Bound the wait as well as the read, including a child that closes stdout.
    while (!failed) {
        const pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? out : std::string();
        if (done < 0 && errno != EINTR) return {};
        if (std::chrono::steady_clock::now() >= deadline) { failed = true; break; }
        poll(nullptr, 0, 10);
    }
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return {};
#endif
}
}  // namespace

std::string RLspInstalledHelp(const RLspHoverInfo &info, const std::string &cwd) {
    if (info.help_topic.empty()) return {};
    const char *configured = std::getenv("MEP_RSCRIPT");
    const std::string rscript = configured != nullptr && configured[0] != '\0' ? configured : "Rscript";
    // --vanilla without --no-environ when the project has a .Renviron: environment
    // files only set variables, while profiles (which run code) stay disabled.
    const std::string renviron = ProjectRenviron(cwd);
    const auto lookup = [&](const std::string &topic, const char *mode) {
        std::vector<std::string> args{rscript, "--no-save", "--no-restore", "--no-site-file", "--no-init-file"};
        if (renviron.empty()) args.push_back("--no-environ");
        args.insert(args.end(), {"-e", kHelpScript, topic, info.help_package, mode});
        args.insert(args.end(), info.help_packages.begin(), info.help_packages.end());
        return RunHelp(args, cwd, renviron);
    };
    if (!info.help_member) return lookup(info.help_topic, "");
    // `x$name`: a page of its own, else the entry for `$name(...)` on the receiver's
    // class page, else that whole page; with the class unknown, every documented
    // `$name(...)` method in the script's packages.
    std::string text = lookup(info.help_topic, "member");
    const std::string &cls = info.help_fallback_topic;
    if (text.empty() && !cls.empty()) text = lookup(info.help_topic, ("method:" + cls).c_str());
    if (text.empty() && !cls.empty()) text = lookup(cls, "member");
    if (text.empty() && cls.empty()) text = lookup(info.help_topic, "method");
    return text;
}
