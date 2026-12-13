// Shared Linux staging and page-flip protocol for CPU overlay producers.
#pragma once
#include "OverlayPaint.h"
#include "Protocol.h"

#include <drm_fourcc.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace rocky_overlay
{
    using namespace rocky_panel;
    constexpr uint64_t timeoutUs = 2000000;

    //! RAII for one process-local Linux descriptor. Descriptors are never copied.
    class Descriptor
    {
    public:
        //! Adopt an fd from the launcher or kernel.
        explicit Descriptor(int fd) : fd(fd) { }

        //! Close the descriptor even on startup failure.
        ~Descriptor() { if (fd >= 0) close(fd); }

        Descriptor(const Descriptor&) = delete;
        Descriptor& operator=(const Descriptor&) = delete;

        const int fd;
    };

    //! Map a validated staging buffer. The supervisor only publishes a private copy.
    class Staging
    {
    public:
        //! Verify dimensions, hard size seals, format and allocation bounds before touching any pixels.
        Staging(const Message& offer, int fd, Role role)
        {
            const auto width = role == Role::Alert ? 956u : 1200u;
            const auto height = role == Role::Alert ? 98u : role == Role::Gui ? 1920u : 144u;
            constexpr int required = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL;
            struct stat status{};
            const int seals = fcntl(fd, F_GET_SEALS);
            if (offer.kind != Kind::Buffer || offer.role != role || offer.slot != 0 ||
                offer.width != width || offer.height != height || offer.format != DRM_FORMAT_ARGB8888 ||
                offer.pitch < width * 4 || offer.pitch > width * 4 + 255 || offer.pitch % 4 ||
                offer.bytes != uint64_t(offer.pitch) * height || fstat(fd, &status) != 0 ||
                !S_ISREG(status.st_mode) || static_cast<uint64_t>(status.st_size) != offer.bytes ||
                seals < 0 || (seals & required) != required)
            {
                throw std::runtime_error("Invalid CPU overlay staging buffer");
            }
            auto* const map = mmap(nullptr, offer.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (map == MAP_FAILED)
            {
                throw std::system_error(errno, std::generic_category(), "map CPU overlay staging buffer");
            }
            image = {static_cast<uint32_t*>(map), width, height, offer.pitch / 4};
            bytes = offer.bytes;
        }

        //! Drop the producer's staging mapping. No device handle is owned here.
        ~Staging() { munmap(image.row, bytes); }

        Staging(const Staging&) = delete;
        Staging& operator=(const Staging&) = delete;

        OverlayPixels image{};

    private:
        uint64_t bytes = 0;
    };

    //! Wait without busy polling until either a packet is ready or the monotonic deadline expires.
    inline int wait(pollfd* event, nfds_t length, uint64_t deadline)
    {
        for (;;)
        {
            const auto time = nowUs();
            const auto remaining = time < deadline ? deadline - time : 0;
            const timespec delay{
                static_cast<time_t>(remaining / 1000000), static_cast<long>(remaining % 1000000 * 1000)
            };
            const int result = ppoll(event, length, &delay, nullptr);
            if (result >= 0) return result;
            if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "poll overlay descriptors");
        }
    }

    //! Read one complete supervisor packet. A stalled or disconnected supervisor ends the demo producer.
    inline Message receive(int socket, int* attachment = nullptr)
    {
        pollfd event{socket, POLLIN, 0};
        const auto deadline = nowUs() + timeoutUs;
        Message message;
        do
        {
            if (receiveMessage(socket, message, attachment)) return message;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
            {
                throw std::system_error(errno, std::generic_category(), "receive CPU overlay packet");
            }
        }
        while (wait(&event, 1, deadline));
        throw std::runtime_error("CPU overlay timed out waiting for the supervisor");
    }

    //! Sample the independent bench warning input without waiting. One SIGUSR1 toggles the simulated surface.
    inline bool toggleRequested(int signalFd)
    {
        if (signalFd < 0) return false;
        signalfd_siginfo signal{};
        ssize_t bytes;
        do bytes = read(signalFd, &signal, sizeof(signal));
        while (bytes < 0 && errno == EINTR);
        if (bytes < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return false;
        if (bytes != sizeof(signal) || signal.ssi_signo != SIGUSR1)
        {
            throw std::runtime_error("Could not read the simulation input");
        }
        return true;
    }

    //! Parse the inherited supervisor socket and make its ownership explicit before rendering.
    inline int overlaySocket()
    {
        const char* text = std::getenv("ROCKY_OVERLAY_FD");
        if (!text) throw std::runtime_error("ROCKY_OVERLAY_FD is required");
        const std::string_view value{text};
        int socket = -1;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), socket);
        int type = 0;
        socklen_t length = sizeof(type);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || socket < 3 ||
            getsockopt(socket, SOL_SOCKET, SO_TYPE, &type, &length) != 0 || type != SOCK_SEQPACKET ||
            fcntl(socket, F_SETFD, FD_CLOEXEC) != 0)
        {
            throw std::runtime_error("ROCKY_OVERLAY_FD must identify a connected sequenced socket");
        }
        return socket;
    }

    //! Present one update and wait for the corresponding display event before touching the leased image.
    inline Message publish(int socket, Message& ready, std::optional<uint32_t>& previousVblank)
    {
        ++ready.sequence;
        if (!sendMessage(socket, ready))
        {
            throw std::system_error(errno, std::generic_category(), "send CPU overlay packet");
        }
        const auto latched = receive(socket);
        const auto advance = previousVblank ? uint32_t(latched.vblank - *previousVblank) : 1;
        // The GUI receives takeover and scene availability from the acknowledged KMS composition.
        const auto echoed = ready.role == Role::Gui ? latched.flags & ~(activeAlert | sceneWithdrawn) : latched.flags;
        if ((latched.kind != Kind::Latched && latched.kind != Kind::Hidden) || latched.role != ready.role ||
            latched.slot != ready.slot || latched.sequence != ready.sequence || echoed != ready.flags ||
            latched.timeUs < ready.timeUs || latched.timeUs > nowUs() || !advance || advance > UINT32_MAX / 2)
        {
            throw std::runtime_error("CPU overlay acknowledgement did not match the outstanding frame");
        }
        previousVblank = latched.vblank;
        return latched;
    }
}
