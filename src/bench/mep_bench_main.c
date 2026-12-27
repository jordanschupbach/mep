// Headless benchmark suite. The native backends are installed for the
// benchmarks that drive a windowless editor.
#include "bench/register.h"
#include "gfx/backend.h"
#include "gfx/backend_native.h"

int main(int argc, char **argv) {
    GfxNativeBackendSet *native = gfx_native_backend_set_new();
    GfxBackends backends = gfx_native_backend_set_backends(native);
    gfx_set_backends(&backends);

    BenchSession session;
    bench_session_init(&session, argc, argv, "mep_bench");
    bench_register_core(&session);
    bench_register_syntax(&session);
    bench_register_editor(&session);
    bench_register_project(&session);
    bench_register_docs(&session);
    bench_register_libs(&session);
    bench_register_format(&session);
    bench_register_compute(&session);
    int status = bench_run(&session);
    bench_session_free(&session);
    return status;
}
