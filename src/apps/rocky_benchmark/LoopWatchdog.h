/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>

#ifdef __linux__
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

//! Sends Linux systemd watchdog notifications only when the demo has completed a frame.
class LoopWatchdog
{
public:
    //! Opens the optional supervisor socket. The demo also works outside a service.
    LoopWatchdog()
    {
#ifdef __linux__
        const auto address = std::getenv("NOTIFY_SOCKET");
        const auto watchdog = std::getenv("WATCHDOG_USEC");
        if (!address || !watchdog || (*address != '/' && *address != '@'))
            return;
        const auto size = std::strlen(address);
        const auto usec = std::strtoll(watchdog, nullptr, 10);
        if (size >= sizeof(_address.sun_path) || usec <= 0)
            return;
        _address.sun_family = AF_UNIX;
        std::memcpy(_address.sun_path, address, size);
        _length = offsetof(sockaddr_un, sun_path) + size;
        if (*address == '@') _address.sun_path[0] = '\0';
        else ++_length;
        _interval = std::chrono::microseconds(usec / 3);
        _socket = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
#endif
    }

    //! Closes the local notification descriptor.
    ~LoopWatchdog()
    {
#ifdef __linux__
        if (_socket >= 0) close(_socket);
#endif
    }

    LoopWatchdog(const LoopWatchdog&) = delete;
    LoopWatchdog& operator=(const LoopWatchdog&) = delete;

    //! Publishes progress on a bounded cadence after a successful frame.
    void frameCompleted()
    {
#ifdef __linux__
        const auto now = std::chrono::steady_clock::now();
        if (_socket < 0 || now < _next)
            return;
        constexpr char event[] = "WATCHDOG=1";
        sendto(_socket, event, sizeof(event) - 1, MSG_NOSIGNAL,
            reinterpret_cast<const sockaddr*>(&_address), static_cast<socklen_t>(_length));
        _next = now + _interval;
#endif
    }

private:
#ifdef __linux__
    int _socket = -1;
    sockaddr_un _address{};
    std::size_t _length = 0;
    std::chrono::microseconds _interval{0};
    std::chrono::steady_clock::time_point _next;
#endif
};
