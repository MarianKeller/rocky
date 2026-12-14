#pragma once

#include <libinput.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace rocky_panel
{
    /// Each producer owns a path-only context. No seat enumeration, device grabs or compositor are required.
    class PanelTouch
    {
    public:
        enum class Type { Down, Move, Up, Cancel };
        struct Contact
        {
            Type type;
            uint32_t slot = 0;
            int x = 0, y = 0;
        };

        /// No configured path selects view-only operation. USB enumeration can finish after the display starts.
        PanelTouch()
        {
            if (const auto* path = std::getenv("ROCKY_TOUCH_DEVICE")) _path = path;
            if (_path.empty()) return;
            if (access(_path.c_str(), F_OK) != 0 && errno == ENOENT)
            {
                _retry = Clock::now() + std::chrono::seconds(1);
                std::fprintf(stderr, "Waiting for panel touchscreen: %s\n", _path.c_str());
            }
            else if (!connect())
                throw std::runtime_error("Cannot open configured panel touchscreen " + _path);
        }

        PanelTouch(const PanelTouch&) = delete;
        PanelTouch& operator=(const PanelTouch&) = delete;

        /// Close the input descriptor before the producer's window is released.
        ~PanelTouch()
        {
            if (_input) libinput_unref(_input);
        }

        /// Drain a bounded batch on the producer thread. Cancel gestures on disconnect or event overflow.
        template<typename Handler>
        void poll(uint32_t width, uint32_t height, Handler handle)
        {
            if (_path.empty()) return;
            if (!_input)
            {
                const auto now = Clock::now();
                if (now < _retry) return;
                _retry = now + std::chrono::seconds(1);
                if (access(_path.c_str(), F_OK) != 0 || !connect()) return;
            }
            if (libinput_dispatch(_input) != 0)
            {
                disconnect();
                handle(Contact{Type::Cancel});
                return;
            }
            Contact batch[128];
            unsigned used = 0;
            for (unsigned count = 0; count < 128; ++count)
            {
                auto* event = libinput_get_event(_input);
                if (!event) break;
                const auto type = libinput_event_get_type(event);
                if (type == LIBINPUT_EVENT_DEVICE_REMOVED)
                {
                    libinput_event_destroy(event);
                    disconnect();
                    handle(Contact{Type::Cancel});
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
                                int(std::clamp(x, 0.0, width - 1.0)), int(std::clamp(y, 0.0, height - 1.0))};
                    }
                }
                libinput_event_destroy(event);
            }
            if (libinput_next_event_type(_input) != LIBINPUT_EVENT_NONE)
            {
                disconnect();
                handle(Contact{Type::Cancel});
                return;
            }
            for (unsigned i = 0; i < used; ++i) handle(batch[i]);
        }

    private:
        using Clock = std::chrono::steady_clock;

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
            _input = libinput_unref(_input);
            _retry = Clock::now() + std::chrono::seconds(1);
            std::fprintf(stderr, "Panel touchscreen disconnected\n");
        }

        libinput* _input = nullptr;
        std::string _path;
        Clock::time_point _retry{};
    };
}
