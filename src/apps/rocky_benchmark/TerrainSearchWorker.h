#pragma once

#include "TerrainSearchLoad.h"
#include <rocky/BenchmarkTrace.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace terrain_load
{
    //! Runs at most one terrain-only A* workload against a pinned publication of the flight cache.
    class Worker
    {
    public:
        //! Starts one idle worker. Destruction cancels pending work and joins any active bounded search.
        Worker() : _thread([this] { run(); }) {}

        //! Stops the worker and releases the last DEM lease before the caller destroys the cache.
        ~Worker()
        {
            {
                std::lock_guard lock(_mutex);
                _stopping = true;
                _pending.reset();
            }
            _ready.notify_one();
            _thread.join();
        }

        //! Submits one search if the shared window covers its footprint. No I/O runs on this thread.
        void offer(std::shared_ptr<const rocky::TerrainGridCache::Snapshot> snapshot, rocky::TerrainGrid::Bounds box)
        {
            if (!snapshot)
            {
                ++_unavailable;
                return;
            }
            const auto cover = snapshot->grid->bounds();
            if (box.west < cover.west || box.south < cover.south || box.east > cover.east || box.north > cover.north)
            {
                ++_unavailable;
                return;
            }
            {
                std::lock_guard lock(_mutex);
                if (_active || _pending)
                {
                    ++_missed;
                    return;
                }
                _pending = Job{std::move(snapshot), box};
            }
            _ready.notify_one();
        }

        //! Reports shared-window search activity. Success here means a fixed-height benchmark path was found.
        void report(std::ostream& out) const
        {
            out << "Concurrent terrain A*: " << _completed.load() << " completed, " << _found.load()
                << " paths, " << _missed.load() << " overruns, " << _unavailable.load() << " unavailable releases\n";
        }

    private:
        struct Job
        {
            std::shared_ptr<const rocky::TerrainGridCache::Snapshot> snapshot;
            rocky::TerrainGrid::Bounds box;
        };

        //! Executes the fixed-height workload outside the render thread and retires its snapshot before idling.
        void run()
        {
            for (;;)
            {
                std::unique_lock lock(_mutex);
                _ready.wait(lock, [this] { return _stopping || _pending.has_value(); });
                if (_stopping) return;
                if (!_pending) continue;
                _active = true;
                auto job = std::move(*_pending);
                _pending.reset();
                lock.unlock();
                {
                    const rocky::detail::BenchmarkScope trace("dem.shared_astar");
                    if (searchTerrain(*job.snapshot->grid, job.box).second) ++_found;
                    ++_completed;
                }
                job.snapshot.reset();
                lock.lock();
                _active = false;
            }
        }

        std::mutex _mutex;
        std::condition_variable _ready;
        std::optional<Job> _pending;
        bool _active = false;
        bool _stopping = false;
        std::atomic<unsigned> _completed{0}, _found{0}, _missed{0}, _unavailable{0};
        std::thread _thread;
    };
}
