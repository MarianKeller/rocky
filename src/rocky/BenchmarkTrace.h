#pragma once

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ROCKY_NAMESPACE::detail
{
    //! Buffers opt-in CPU timings so tracing does not write to the benchmark disk during replay.
    class BenchmarkScope
    {
        using Clock = std::chrono::steady_clock;

        struct Event
        {
            const char* stage;
            Clock::time_point begin, end;
            std::thread::id thread;
        };

        struct Trace
        {
            std::string path;
            std::mutex mutex;
            std::vector<Event> events;
            std::size_t dropped = 0;

            //! Copies the trace destination once so later environment changes cannot invalidate it.
            Trace()
            {
                if (const char* value = std::getenv("ROCKY_BENCHMARK_TRACE"); value && *value)
                {
                    path = value;
                    events.reserve(8192);
                }
            }

            //! Writes the collected events during normal process shutdown, after application workers join.
            ~Trace()
            {
                if (path.empty()) return;
                std::ofstream out(path);
                out << "stage,start_ns,duration_ns,thread\n";
                for (const auto& event : events)
                {
                    using std::chrono::duration_cast;
                    using std::chrono::nanoseconds;
                    out << event.stage << ',' << duration_cast<nanoseconds>(event.begin.time_since_epoch()).count()
                        << ',' << duration_cast<nanoseconds>(event.end - event.begin).count() << ','
                        << event.thread << '\n';
                }
                out << "dropped," << dropped << ",0,0\n";
            }
        };

        Trace* _trace = nullptr;
        const char* _stage;
        Clock::time_point _begin;

    public:
        //! Starts timing a stage whose name must have static storage duration.
        explicit BenchmarkScope(const char* stage) : _stage(stage)
        {
            static Trace trace;
            if (!trace.path.empty())
            {
                _trace = &trace;
                _begin = Clock::now();
            }
        }

        BenchmarkScope(const BenchmarkScope&) = delete;
        BenchmarkScope& operator=(const BenchmarkScope&) = delete;

        //! Adds the elapsed wall time of this scope, including any lock or I/O wait.
        ~BenchmarkScope()
        {
            if (!_trace) return;
            const auto end = Clock::now();
            std::lock_guard lock(_trace->mutex);
            if (_trace->events.size() == 1'000'000)
                ++_trace->dropped;
            else
                _trace->events.push_back({_stage, _begin, end, std::this_thread::get_id()});
        }
    };
}
