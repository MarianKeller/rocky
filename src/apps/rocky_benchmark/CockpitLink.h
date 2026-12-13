// Same-build, local replay controls. No part of this channel is a flight or alert input.
#pragma once

#include "CockpitAction.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <string_view>
#include <type_traits>

namespace rocky_panel
{
    constexpr std::string_view layerNames[] = {
        "Airspaces", "Aerodromes", "Heliports", "Reporting points", "Obstacles", "Navaids"
    };

    //! Copy a bounded UTF-8 field without cutting a multibyte character.
    template<std::size_t N>
    void copyField(char (&field)[N], std::string_view value)
    {
        auto n = std::min(N - 1, value.size());
        while (n && n < value.size() && (value[n] & 0xc0) == 0x80) --n;
        if (n) std::memcpy(field, value.data(), n);
        field[n] = 0;
    }

    struct CockpitSnapshot
    {
        uint64_t stamp = 0;
        double zoom = 1.0;
        uint32_t enabled = 0, available = 0, paused = 0;
        char replay[128]{}, title[160]{}, details[3][160]{};
    };

    struct CockpitRequest
    {
        uint64_t stamp = 0;
        uint32_t command = 0; // Zero is a heartbeat. Commands start at one.
        uint32_t reserved = 0;
    };
}

#ifdef __linux__
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cerrno>
#include <cstddef>

namespace rocky_panel
{
    //! Elapsed CLOCK_MONOTONIC time shared by Qt and the local replay loop.
    inline uint64_t cockpitUs()
    {
        using namespace std::chrono;
        return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
    }

    //! One nonblocking connection per process pair. Reconnects never carry over queued commands.
    class CockpitLink
    {
    public:
        //! Bind only the replay side. In standalone mode the launcher supplies no session name.
        explicit CockpitLink(bool server) : _server(server)
        {
            const char* token = std::getenv("ROCKY_COCKPIT_SESSION");
            if (!token || std::strlen(token) != 32) return;
            _address.sun_family = AF_UNIX;
            std::memcpy(_address.sun_path + 1, token, 32);
            if (!_server) return;
            _listener = socket(AF_UNIX, socketFlags, 0);
            if (_listener < 0 || bind(_listener, address(), length) || listen(_listener, 1))
            {
                if (_listener >= 0) close(_listener);
                _listener = -1;
                _address.sun_family = 0;
            }
        }

        //! Drop the session without waiting for a stalled peer.
        ~CockpitLink()
        {
            disconnect();
            if (_listener >= 0) close(_listener);
        }

        CockpitLink(const CockpitLink&) = delete;
        CockpitLink& operator=(const CockpitLink&) = delete;

        //! Return true only if this run was configured with a usable control channel.
        bool enabled() const { return _address.sun_family == AF_UNIX; }

        //! Accept at most one peer or try one local connect per retry interval.
        bool connectPeer(uint64_t now)
        {
            if (_peer >= 0) return true;
            if (!enabled() || now < _retry) return false;
            _retry = now + 100000;
            if (_server)
                _peer = accept4(_listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
            else
            {
                _peer = socket(AF_UNIX, socketFlags, 0);
                if (_peer >= 0 && connect(_peer, address(), length)) disconnect();
            }
            if (_peer < 0) return false;
            _last = now;
            _next = 0;
            return true;
        }

        //! Suppress commands on a quiet session even if the kernel has not observed process exit.
        bool live(uint64_t now)
        {
            if (_peer >= 0 && now >= _last && now - _last > 500000) disconnect();
            return _peer >= 0;
        }

        //! Refresh idle sessions at 10 Hz. User changes are sent immediately.
        bool due(uint64_t now) const { return _peer >= 0 && now >= _next; }

        //! Drop stale, truncated or malformed datagrams. No partial message can take effect.
        template<typename T>
        bool read(T& value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            if (_peer < 0) return false;
            T packet{};
            const auto bytes = recv(_peer, &packet, sizeof(packet), MSG_TRUNC | MSG_DONTWAIT);
            if (bytes < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return false;
            const auto now = cockpitUs();
            if (bytes != sizeof(packet) || packet.stamp > now || now - packet.stamp > 250000)
            {
                disconnect();
                return false;
            }
            _last = packet.stamp;
            value = packet;
            return true;
        }

        //! Never retry commands across a failure. The UI only reflects the replay's returned state.
        template<typename T>
        bool write(T& packet)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            if (_peer < 0) return false;
            packet.stamp = cockpitUs();
            if (send(_peer, &packet, sizeof(packet), MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof(packet))
            {
                disconnect();
                return false;
            }
            _next = packet.stamp + 100000;
            return true;
        }

        //! Retire all pending records with their originating connection.
        void disconnect()
        {
            if (_peer >= 0) close(_peer);
            _peer = -1;
        }

    private:
        //! Expose only the active bytes of the Linux abstract socket address.
        const sockaddr* address() const { return reinterpret_cast<const sockaddr*>(&_address); }

        static constexpr auto length = offsetof(sockaddr_un, sun_path) + 33;
        static constexpr int socketFlags = SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK;
        sockaddr_un _address{};
        int _listener = -1, _peer = -1;
        uint64_t _last = 0, _retry = 0, _next = 0;
        bool _server;
    };
}
#endif
