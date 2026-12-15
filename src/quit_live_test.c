// mep-quit-live-test: :qa! actually ends the process, promptly, with the
// kinds of child that used to make it hang forever still attached.
//
// WHAT THIS COVERS THAT A WINDOWLESS TEST CANNOT. These regressions live
// in the shutdown path of a *real* mep -- a main loop that has exited,
// JobManager::ShutdownAll, and then each Job's reader thread being
// joined -- so they cannot be reproduced by driving Job directly without
// also rebuilding that whole sequence. What went wrong (and what this
// test fails on if it comes back): the reader thread's only exit
// condition was EOF on the child's stdout/stderr, and two perfectly
// ordinary panes never deliver it.
//
//   1. A terminal that is not on screen. Its raw-output drain gate
//      (Editor's should_poll_raw) is closed while the buffer is hidden,
//      so once kMaxPendingRawBytes is queued the reader stops polling
//      stdout *by design* -- and with the main loop gone, nothing will
//      ever drain it again, so it can never observe EOF either. It spun
//      on its poll timeout forever and ~Job's join() never returned.
//
//   2. A terminal whose PTY slave is still open in a process that left
//      the killed process group (anything that calls setsid). The direct
//      child dies; the master still reports no EOF, because that
//      grandchild holds the other end.
//
// In both cases mep's window stayed on screen, frozen, until the human
// killed the process by hand -- exactly the bug reported as ":qa doesn't
// close it all the way".
//
// Quitting also has to be *quick*, not merely finite, so this asserts a
// wall-clock bound as well. The two costs that bound catches, both
// measured on this machine before they were fixed: a terminal's shell
// sitting out ShutdownAll's whole grace period because an interactive
// shell ignores SIGTERM (half a second per quit), and exit()'s own
// teardown of every linked library after mep's work was already done
// (9.6 seconds on an NVIDIA driver, 17 under llvmpipe).
//
// Usage: mep-quit-live-test /path/to/mep [scratch directory]

#include "agent_rpc_test_harness.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/fs.h"

static int g_fd = -1;
static Str g_buf;
static int g_next_id = 1;

static void run(const char *cmd) {
    JsonValue params = tjson_object();
    tjson_set_str(&params, "cmd", cmd);
    JsonValue r;
    json_init(&r);
    agent_test_call(g_fd, g_next_id++, "command.run", &params, &g_buf, NULL, &r);
    CHECK_CTX(tjson_has(&r, "result"), ":%s failed: %s", cmd, tjson_dump(&r));
    json_free(&r);
    json_free(&params);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: mep-quit-live-test /path/to/mep [scratch directory]\n");
        return 2;
    }
    const char *mep_path = argv[1];
    Str out_dir = argc > 2 ? str_from_cstr(argv[2]) : str_printf("/tmp/mep-quit-live-%ld", (long)getpid());
    fs_mkdir_p(str_cstr(&out_dir));
    Str open_me = str_printf("%s/plain.txt", str_cstr(&out_dir));
    CHECK(agent_test_write_file(str_cstr(&open_me), "a plain file to switch to\n"));

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        execl(mep_path, mep_path, "--no-session", (char *)NULL);
        _exit(127);
    }
    Str socket_path = agent_test_socket_path(pid);
    g_fd = agent_test_wait_connect(str_cstr(&socket_path), 100);
    CHECK_CTX(g_fd >= 0, "mep never bound its agent socket within 10s");

    // --- Shape 1: a hidden terminal with a backlog at the cap --------------
    // `yes` fills the 8MB raw-output queue in well under a second once
    // the pane it lives in is showing something else instead.
    run("terminal yes");
    agent_test_sleep_ms(500);
    Str edit = str_printf("e %s", str_cstr(&open_me));
    run(str_cstr(&edit));  // same pane: the terminal is now off screen
    str_free(&edit);
    agent_test_sleep_ms(3000);

    // --- Shape 2: a PTY slave held open by an escaped grandchild -----------
    // `setsid` puts that sleep in a session of its own, so the process
    // group SIGTERM/SIGKILL of shutdown misses it entirely while it goes
    // on holding this terminal's PTY open. Short enough not to leave a
    // stray process around for long, far longer than this test's own
    // remaining runtime.
    run("split");
    run("terminal setsid sleep 45 & sleep 45");
    agent_test_sleep_ms(500);

    // --- Shape 3: a shell at its prompt ------------------------------------
    // The everyday case, and the one that makes the quit *slow* rather
    // than endless: an interactive bash/zsh ignores SIGTERM, so without
    // the SIGHUP a terminal pane now gets, this pane alone added
    // ShutdownAll's entire grace period to every :qa.
    run("split");
    run("terminal");
    agent_test_sleep_ms(800);  // let it get to its prompt

    // --- :qa! must end the process, not just the main loop -----------------
    run("qa!");
    close(g_fd);

    const double started = agent_test_now();
    const double deadline = started + 20.0;
    int status = 0;
    for (;;) {
        const pid_t waited = waitpid(pid, &status, WNOHANG);
        if (waited == pid) break;
        if (agent_test_now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            CHECK_CTX(false, "mep was still running 20s after :qa! -- its shutdown is hanging again");
        }
        agent_test_sleep_ms(50);
    }
    const double took = agent_test_now() - started;
    CHECK_CTX(WIFEXITED(status) && WEXITSTATUS(status) == 0, "mep exited abnormally after :qa! (status %d)", status);
    CHECK_CTX(!fs_exists(str_cstr(&socket_path)), "mep left its agent socket behind");
    // Roughly 0.2s in practice; generous enough not to be flaky on a busy
    // machine, far below either of the regressions described up top.
    CHECK_CTX(took < 5.0, "mep took %fs to quit -- it should be effectively instant", took);
    printf("quit_live_test passed (:qa! with three terminals -- backlogged, PTY-held and a live shell: %.2fs)\n", took);
    fs_remove_all(str_cstr(&out_dir));
    str_free(&socket_path);
    str_free(&open_me);
    str_free(&out_dir);
    str_free(&g_buf);
    return 0;
}
