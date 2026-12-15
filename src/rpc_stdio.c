#include "rpc_stdio.h"

#include <errno.h>
#include <stdio.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

void rpc_stdio_set_binary(void) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
}

void rpc_stdio_run(void *context, RpcStdioRunningFn running, RpcMessageFn on_message) {
    Str buffer = {0};
    char chunk[4096];
    while (running(context)) {
        // Read bytes as they arrive, including short handshakes.
#ifdef _WIN32
        const int got = _read(_fileno(stdin), chunk, (unsigned int)sizeof(chunk));
#else
        const ssize_t got = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;
#endif
        if (got <= 0) break;
        str_append_n(&buffer, chunk, (size_t)got);
        if (!rpc_pump_frames(&buffer, on_message, context)) break;
    }
    str_free(&buffer);
}

void rpc_stdio_send(StrView body) {
    Str frame = {0};
    rpc_frame_message(&frame, body);
    fwrite(frame.ptr, 1, frame.len, stdout);
    fflush(stdout);
    str_free(&frame);
}
