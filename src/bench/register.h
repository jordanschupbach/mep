#ifndef MEP_BENCH_REGISTER_H
#define MEP_BENCH_REGISTER_H

#include "bench_util.h"

#ifdef __cplusplus
extern "C" {
#endif

void bench_register_core(BenchSession *session);
void bench_register_syntax(BenchSession *session);
void bench_register_editor(BenchSession *session);
void bench_register_project(BenchSession *session);
void bench_register_docs(BenchSession *session);

#ifdef __cplusplus
}
#endif

#endif
