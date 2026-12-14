#pragma once

#include "Common.h"
#include <chrono>
#include <cstdint>

namespace ROCKY_NAMESPACE::detail
{
    //! Buffers opt-in CPU timings so tracing does not write to the benchmark disk during replay.
    class ROCKY_EXPORT BenchmarkScope
    {
        using Clock = std::chrono::steady_clock;
        struct Trace;
        //! Return the shared process trace. The first caller fixes the destination.
        static Trace& sink();
        Trace* _trace = nullptr;
        const char* _stage;
        Clock::time_point _begin;

    public:
        //! Starts timing a stage whose name must have static storage duration.
        explicit BenchmarkScope(const char* stage);

        //! Record an instantaneous pager milestone without formatting keys or writing from a worker.
        //! Stage names require static storage. The group distinguishes independent terrain pagers.
        static void tile(const char* stage, std::uint64_t group, unsigned level, unsigned x, unsigned y);

        BenchmarkScope(const BenchmarkScope&) = delete;
        BenchmarkScope& operator=(const BenchmarkScope&) = delete;

        //! Adds the elapsed wall time of this scope, including any lock or I/O wait.
        ~BenchmarkScope();
    };
}
