/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <array>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace rocky_benchmark
{
    //! Best-effort progress only. One producer, one worker, no waiting for storage on a frame deadline.
    class ReplayLog
    {
        using Message = std::array<char, 1024>;
        std::array<Message, 16> messages{};
        std::mutex mutex;
        std::condition_variable changed;
        unsigned head = 0, count = 0, dropped = 0;
        bool stopping = false;
        std::thread worker;

        //! Copy one message under the lock, then release the producer before touching stderr.
        void drain()
        {
            for (;;)
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [this] { return count || stopping; });
                if (!count) return;
                const auto message = messages[head];
                head = (head + 1) % messages.size();
                --count;
                lock.unlock();
                std::fputs(message.data(), stderr);
            }
        }

    public:
        //! Start before the measured loop. The worker never accesses scene or display objects.
        ReplayLog() : worker(&ReplayLog::drain, this) { }

        //! After the producer stops, drain pending messages. A blocked sink can delay shutdown only.
        ~ReplayLog()
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                stopping = true;
            }
            changed.notify_one();
            worker.join();
            if (dropped) std::fprintf(stderr, "Dropped %u replay diagnostics\n", dropped);
        }

        //! Copy a complete, null-terminated line or block. Drop on contention, overflow or oversize.
        void post(const char* message)
        {
            const auto length = std::strlen(message);
            std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
            if (!lock || count == messages.size() || length >= messages.front().size())
            {
                ++dropped;
                return;
            }
            std::memcpy(messages[(head + count) % messages.size()].data(), message, length + 1);
            ++count;
            lock.unlock();
            changed.notify_one();
        }
    };
}
