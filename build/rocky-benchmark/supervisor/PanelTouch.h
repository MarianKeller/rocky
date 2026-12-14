#pragma once

#include <libinput.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <string>

namespace rocky_panel
{
    /// Each producer owns a path-only context. No seat enumeration, device grabs or compositor are required.
    class PanelTouch
    {
    public:
        static constexpr auto interruption = std::chrono::milliseconds(45);
        enum class Type { Down, Move, Up, Cancel };
        struct Contact
        {
            Type type;
            uint32_t slot = 0;
            int x = 0, y = 0;
            uint64_t timeUs = 0;
        };

        /// No configured path selects view-only operation. USB enumeration can finish after the display starts.
        PanelTouch(uint32_t width, uint32_t height)
        {
            if (const auto* path = std::getenv("ROCKY_TOUCH_DEVICE")) _path = path;
            if (_path.empty()) return;
            if (access(_path.c_str(), F_OK) != 0 && errno == ENOENT)
            {
                _retry = Clock::now() + std::chrono::seconds(1);
                std::fprintf(stderr, "Waiting for panel touchscreen: %s\n", _path.c_str());
            }
            else if (!connect())
            {
                // Enumeration can change between the existence check and libinput opening the device.
                if (access(_path.c_str(), F_OK) == 0 || errno != ENOENT)
                    throw std::runtime_error("Cannot open configured panel touchscreen " + _path);
                _retry = Clock::now() + std::chrono::seconds(1);
            }

            try
            {
                _worker = std::thread([this, width, height] { readLoop(width, height); });
            }
            catch (...)
            {
                if (_input) libinput_unref(_input);
                throw;
            }
        }

        PanelTouch(const PanelTouch&) = delete;
        PanelTouch& operator=(const PanelTouch&) = delete;

        /// Close the input descriptor before the producer's window is released.
        ~PanelTouch()
        {
            _stop.store(true, std::memory_order_relaxed);
            if (_worker.joinable()) _worker.join();
            if (_input) libinput_unref(_input);
        }

        /// Take a fixed batch without waiting for input, device teardown or hotplug. Only the frame owner
        /// invokes handlers. Discard delayed batches at the existing cockpit interruption interval.
        template<typename Handler>
        void poll(Handler handle)
        {
            if (_path.empty()) return;
            std::unique_lock lock(_mutex, std::try_to_lock);
            if (!lock || !_used) return;
            Batch events;
            const auto count = _used;
            const auto oldest = _oldest;
            const auto generation = _generation.load(std::memory_order_relaxed);
            _used = 0;
            std::copy_n(_events.begin(), count, events.begin());
            lock.unlock();
            for (unsigned i = 0; i < count; ++i)
            {
                // A removal can overtake the copied batch during a callback. Never forward a later
                // release from that batch once a cancellation or interruption has been observed.
                if (Clock::now() - oldest > interruption || generation != _generation.load(std::memory_order_relaxed))
                {
                    handle(Contact{Type::Cancel});
                    return;
                }
                handle(events[i]);
            }
        }

    private:
        using Clock = std::chrono::steady_clock;
        using Batch = std::array<Contact, 128>;

        /// Sole libinput owner between construction and join. A readable fd wakes the worker immediately.
        /// The timeout bounds idle shutdown polling, including the interval between reopen attempts.
        void readLoop(uint32_t width, uint32_t height)
        {
            while (!_stop.load(std::memory_order_relaxed))
            {
                pollfd fd{_input ? libinput_get_fd(_input) : -1, POLLIN, 0};
                const int result = ::poll(&fd, 1, 50);
                if (result < 0 && errno == EINTR) continue;
                if (result < 0 || (fd.revents & (POLLERR | POLLHUP | POLLNVAL)))
                {
                    if (_input) disconnect();
                    if (result < 0)
                    {
                        // A failed poll must neither spin nor disable future hotplug recovery.
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        if (!_input && Clock::now() >= _retry) readBatch(width, height);
                    }
                }
                else if (result || !_input)
                    readBatch(width, height);
            }
        }

        /// Publish an entire dispatch or a cancellation. A lost contact invalidates all pending taps.
        /// The worker must never hold this lock around libinput operations.
        bool enqueue(const Contact* batch, unsigned count, Clock::time_point started)
        {
            if (!count) return true;
            std::lock_guard lock(_mutex);
            if (batch[0].type == Type::Cancel)
            {
                _generation.fetch_add(1, std::memory_order_relaxed);
                _used = 0;
            }
            if (count > _events.size() - _used)
            {
                _generation.fetch_add(1, std::memory_order_relaxed);
                _events[0] = {Type::Cancel};
                _used = 1;
                return false;
            }
            _oldest = _used ? std::min(_oldest, started) : started;
            std::copy_n(batch, count, _events.begin() + _used);
            _used += count;
            return true;
        }

        /// Read one bounded dispatch on the input worker and discard partial batches on removal.
        void readBatch(uint32_t width, uint32_t height)
        {
            if (!_input)
            {
                const auto now = Clock::now();
                if (now < _retry) return;
                _retry = now + std::chrono::seconds(1);
                if (access(_path.c_str(), F_OK) != 0 || !connect()) return;
            }
            auto started = Clock::now();
            if (libinput_dispatch(_input) != 0)
            {
                disconnect();
                return;
            }
            Batch batch;
            unsigned used = 0;
            for (unsigned count = 0; count < batch.size(); ++count)
            {
                auto* event = libinput_get_event(_input);
                if (!event) break;
                const auto type = libinput_event_get_type(event);
                if (type == LIBINPUT_EVENT_DEVICE_REMOVED)
                {
                    libinput_event_destroy(event);
                    disconnect();
                    return;
                }
                if (type == LIBINPUT_EVENT_TOUCH_CANCEL)
                {
                    used = 0;
                    batch[used++] = {Type::Cancel};
                }
                else if (type == LIBINPUT_EVENT_TOUCH_DOWN || type == LIBINPUT_EVENT_TOUCH_MOTION ||
                    type == LIBINPUT_EVENT_TOUCH_UP)
                {
                    auto* touch = libinput_event_get_touch_event(event);
                    // libinput and the Linux steady clock use CLOCK_MONOTONIC. Consider each stamp,
                    // since a synthesized event need not arrive in timestamp order.
                    const auto stamp = libinput_event_touch_get_time_usec(touch);
                    const auto now = Clock::now();
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch());
                    if (stamp > static_cast<uint64_t>(us.count()))
                    {
                        libinput_event_destroy(event);
                        disconnect();
                        return;
                    }
                    started = std::min(started, Clock::time_point(std::chrono::microseconds(stamp)));
                    const auto id = static_cast<uint32_t>(libinput_event_touch_get_seat_slot(touch));
                    if (type == LIBINPUT_EVENT_TOUCH_UP)
                        batch[used++] = {Type::Up, id};
                    else
                    {
                        const auto x = libinput_event_touch_get_x_transformed(touch, width);
                        const auto y = libinput_event_touch_get_y_transformed(touch, height);
                        if (!std::isfinite(x) || !std::isfinite(y))
                        {
                            used = 0;
                            batch[used++] = {Type::Cancel};
                        }
                        else
                            batch[used++] = {type == LIBINPUT_EVENT_TOUCH_DOWN ? Type::Down : Type::Move, id,
                                int(std::clamp(x, 0.0, width - 1.0)), int(std::clamp(y, 0.0, height - 1.0)), stamp};
                    }
                }
                libinput_event_destroy(event);
            }
            if (libinput_next_event_type(_input) != LIBINPUT_EVENT_NONE || !enqueue(batch.data(), used, started))
                disconnect();
        }

        /// Use only the process's own device permissions and report the negative errno expected by libinput.
        static int openDevice(const char* path, int flags, void*)
        {
            const int fd = open(path, flags | O_CLOEXEC | O_NOCTTY);
            return fd < 0 ? -errno : fd;
        }

        /// The context owns the descriptor until removal or shutdown.
        static void closeDevice(int fd, void*) { close(fd); }

        /// Reject non-touch devices even if the configured symlink has changed.
        bool connect()
        {
            static const libinput_interface callbacks{openDevice, closeDevice};
            _input = libinput_path_create_context(&callbacks, nullptr);
            if (!_input) return false;
            auto* device = libinput_path_add_device(_input, _path.c_str());
            if (!device || !libinput_device_has_capability(device, LIBINPUT_DEVICE_CAP_TOUCH))
            {
                _input = libinput_unref(_input);
                return false;
            }
            std::fprintf(stderr, "Panel touchscreen connected: %s\n", libinput_device_get_name(device));
            return true;
        }

        /// Retry the configured path once per second after a loss or overload.
        void disconnect()
        {
            const Contact cancel{Type::Cancel};
            enqueue(&cancel, 1, Clock::now());
            _input = libinput_unref(_input);
            _retry = Clock::now() + std::chrono::seconds(1);
            std::fprintf(stderr, "Panel touchscreen disconnected\n");
        }

        libinput* _input = nullptr;
        std::string _path;
        Clock::time_point _retry{};
        std::mutex _mutex;
        Batch _events;
        unsigned _used = 0;
        Clock::time_point _oldest{};
        std::atomic<uint64_t> _generation{0};
        std::atomic<bool> _stop{false};
        std::thread _worker;
    };
}
