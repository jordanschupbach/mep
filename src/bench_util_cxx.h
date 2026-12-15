#pragma once

#include "bench_util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <list>
#include <string>
#include <utility>
#include <vector>

namespace mep::bench {

class Timer {
public:
    double ElapsedMs() const { return bench_elapsed_ms(start_); }
    void Reset() { start_ = time_monotonic_ns(); }

private:
    int64_t start_ = time_monotonic_ns();
};

struct Result {
    std::string scenario;
    long long n = 0;
    double ms = 0.0;
    double min_ms = 0.0;
    double p95_ms = 0.0;
    int reps = 0;
};

inline BenchSession *&ActiveSession() {
    static BenchSession *session = nullptr;
    return session;
}

inline const BenchSession &Opts() { return *ActiveSession(); }

inline void RecordResult(const std::string &binary, const std::string &path, const Result &r) {
    bench_record(ActiveSession(), binary.c_str(), path.c_str(),
                 {r.scenario.c_str(), r.n, r.ms, r.min_ms, r.p95_ms, r.reps});
}

class Session {
public:
    Session(int argc, char **argv, std::string binary) : binary_(std::move(binary)) {
        bench_session_init(&session_, argc, argv, binary_.c_str());
        ActiveSession() = &session_;
        for (size_t i = 0; i < session_.rest.len; i++) rest_.emplace_back(session_.rest.items[i]);
    }

    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    ~Session() {
        ActiveSession() = nullptr;
        bench_session_free(&session_);
    }

    const std::vector<std::string> &Rest() const { return rest_; }

    void Add(const std::string &id, std::function<void()> fn) {
        callbacks_.push_back(std::move(fn));
        bench_add(&session_, id.c_str(), Invoke, &callbacks_.back());
    }

    int Run() { return bench_run(&session_); }

private:
    static void Invoke(void *context) { (*static_cast<std::function<void()> *>(context))(); }

    std::string binary_;
    BenchSession session_{};
    std::vector<std::string> rest_;
    std::list<std::function<void()>> callbacks_;
};

template <class F>
void Measure(const std::string &scenario, long long n, F &&fn) {
    auto callback = [&fn] { fn(); };
    bench_measure(ActiveSession(), scenario.c_str(), n,
                  [](void *context) { (*static_cast<decltype(callback) *>(context))(); }, &callback);
}

}  // namespace mep::bench
