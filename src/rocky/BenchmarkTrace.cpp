#include "BenchmarkTrace.h"
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ROCKY_NAMESPACE::detail;

struct BenchmarkScope::Trace
{
    struct Event
    {
        const char* stage;
        Clock::time_point begin, end;
        std::thread::id thread;
        std::uint64_t group = 0;
        unsigned level = 0, x = 0, y = 0;
    };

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
        out << "stage,start_ns,duration_ns,thread,group,level,x,y\n";
        for (const auto& event : events)
        {
            using std::chrono::duration_cast;
            using std::chrono::nanoseconds;
            out << event.stage << ',' << duration_cast<nanoseconds>(event.begin.time_since_epoch()).count()
                << ',' << duration_cast<nanoseconds>(event.end - event.begin).count() << ','
                << event.thread << ',' << event.group << ',' << event.level << ',' << event.x << ',' << event.y << '\n';
        }
        out << "dropped," << dropped << ",0,0,0,0,0,0\n";
    }
};

BenchmarkScope::Trace& BenchmarkScope::sink()
{
    static Trace trace;
    return trace;
}

void BenchmarkScope::tile(const char* stage, std::uint64_t group, unsigned level, unsigned x, unsigned y)
{
    auto& trace = sink();
    if (trace.path.empty()) return;
    const auto now = Clock::now();
    std::lock_guard lock(trace.mutex);
    if (trace.events.size() == 1'000'000)
        ++trace.dropped;
    else
        trace.events.push_back({stage, now, now, std::this_thread::get_id(), group, level, x, y});
}

BenchmarkScope::BenchmarkScope(const char* stage) : _stage(stage)
{
    auto& trace = sink();
    if (!trace.path.empty())
    {
        _trace = &trace;
        _begin = Clock::now();
    }
}

BenchmarkScope::~BenchmarkScope()
{
    if (!_trace) return;
    const auto end = Clock::now();
    std::lock_guard lock(_trace->mutex);
    if (_trace->events.size() == 1'000'000)
        ++_trace->dropped;
    else
        _trace->events.push_back({_stage, _begin, end, std::this_thread::get_id()});
}
