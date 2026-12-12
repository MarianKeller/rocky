#pragma once

#include "Common.h"
#include <chrono>

namespace ROCKY_NAMESPACE::detail
{
    //! Buffers opt-in CPU timings so tracing does not write to the benchmark disk during replay.
    class ROCKY_EXPORT BenchmarkScope
    {
        using Clock = std::chrono::steady_clock;
        struct Trace;
        Trace* _trace = nullptr;
        const char* _stage;
        Clock::time_point _begin;

    public:
        //! Starts timing a stage whose name must have static storage duration.
        explicit BenchmarkScope(const char* stage);

        BenchmarkScope(const BenchmarkScope&) = delete;
        BenchmarkScope& operator=(const BenchmarkScope&) = delete;

        //! Adds the elapsed wall time of this scope, including any lock or I/O wait.
        ~BenchmarkScope();
    };
}
