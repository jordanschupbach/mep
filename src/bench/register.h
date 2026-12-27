#ifndef MEP_BENCH_REGISTER_H
#define MEP_BENCH_REGISTER_H

#include "bench_util.h"

void bench_register_core(BenchSession *session);
void bench_register_syntax(BenchSession *session);
void bench_register_editor(BenchSession *session);
void bench_register_project(BenchSession *session);
void bench_register_docs(BenchSession *session);
void bench_register_libs(BenchSession *session);
void bench_register_format(BenchSession *session);
void bench_register_compute(BenchSession *session);

#endif
