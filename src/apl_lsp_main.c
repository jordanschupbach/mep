// CLI entry point and Content-Length framed stdio transport.
#include "apl_lsp_server.h"

#include <errno.h>
#include <stdio.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "apl_lsp_cli.h"
#include "rpc_framing.h"

void apl_server_send(StrView body) {
    Str frame = STR_INIT;
    rpc_frame_message(&frame, body);
    fwrite(str_cstr(&frame), 1, frame.len, stdout);
    fflush(stdout);
    str_free(&frame);
}

int main(int argc, char **argv) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    const int cli_status = apl_lsp_run_cli(argc, argv);
    if (cli_status >= 0) return cli_status;

    AplServer *server = apl_server_create();
    Str buffer = STR_INIT;
    char chunk[4096];
    while (apl_server_running(server)) {
#if defined(_WIN32)
        const int got = _read(_fileno(stdin), chunk, (unsigned int)sizeof(chunk));
#else
        const ssize_t got = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;
#endif
        if (got <= 0) break;
        str_append_n(&buffer, chunk, (size_t)got);
        if (!rpc_pump_frames(&buffer, apl_server_handle, server)) break;
    }
    const int status = apl_server_exit_code(server);
    str_free(&buffer);
    apl_server_free(server);
    return status;
}
