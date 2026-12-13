// Rocky's FIFO client for the independent panel supervisor. Only this process uses Vulkan.
#pragma once

#include "Protocol.h"
#include <drm_fourcc.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <array>
#include <cstdio>

namespace rocky_panel
{
    class SceneClient
    {
        std::array<int, sceneSlots> allocations{-1, -1, -1, -1};
        size_t allocationSize = 0;
        uint64_t serial = 0, lastLatch = 0;
        uint32_t lastVblank = 0;

        //! Bound startup and flip waits independently of the supervisor's own display deadlines.
        static bool waitFor(int socket, Message& msg, int timeoutMs, int* dma = nullptr)
        {
            const auto deadline = nowUs() + timeoutMs * uint64_t(1000);
            for (;;)
            {
                const auto now = nowUs();
                if (now >= deadline) return false;
                pollfd event{socket, POLLIN, 0};
                const auto result = poll(&event, 1, static_cast<int>((deadline - now + 999) / 1000));
                if (result < 0 && errno == EINTR) continue;
                if (result <= 0 || !(event.revents & POLLIN)) return false;
                if (receiveMessage(socket, msg, dma)) return true;
                if (errno != EAGAIN) return false;
            }
        }

    public:
        SceneClient() = default;
        SceneClient(const SceneClient&) = delete;
        SceneClient& operator=(const SceneClient&) = delete;

        //! Close pool references after the swapchain worker stops, including incomplete startup.
        ~SceneClient()
        {
            for (int dma : allocations)
                if (dma >= 0) close(dma);
        }

        //! Require exactly the fixed linear layout expected by PanelImport and reject aliased slots.
        bool connectPool(int socket, uint32_t width, uint32_t height)
        {
            int type = 0;
            socklen_t len = sizeof(type);
            if (getsockopt(socket, SOL_SOCKET, SO_TYPE, &type, &len) != 0 || type != SOCK_SEQPACKET ||
                width != 1200 || height != 1920)
                return false;

            std::array<struct stat, sceneSlots> files{};
            for (uint32_t slot = 0; slot < sceneSlots; ++slot)
            {
                Message m;
                auto& file = files[slot];
                if (!waitFor(socket, m, 3000, &allocations[slot]) ||
                    m.kind != Kind::Buffer || m.role != Role::Scene || m.slot != slot ||
                    m.sequence || m.timeUs || m.flags || m.vblank ||
                    m.width != width || m.height != height || m.pitch != width * 4 ||
                    m.format != DRM_FORMAT_XRGB8888 || m.bytes != uint64_t(m.pitch) * height ||
                    fstat(allocations[slot], &file) != 0 || file.st_size != static_cast<off_t>(m.bytes))
                    return false;
                for (uint32_t i = 0; i < slot; ++i)
                    if (files[i].st_ino == file.st_ino && files[i].st_dev == file.st_dev) return false;
                allocationSize = m.bytes;
            }
            return true;
        }

        //! Vulkan consumes the duplicate on successful import. The pool retains its original references.
        int exportBuffer(unsigned slot, size_t& bytes) const
        {
            if (slot >= sceneSlots || allocations[slot] < 0) return -1;
            bytes = allocationSize;
            return fcntl(allocations[slot], F_DUPFD_CLOEXEC, 3);
        }

        //! The FIFO worker has already observed GPU completion. Retire the prior image only on a matching flip.
        bool present(int socket, unsigned slot, const SceneEvidence& evidence, Message* receipt = nullptr)
        {
            Message frame;
            frame.kind = Kind::Ready;
            frame.slot = slot;
            frame.sequence = ++serial;
            frame.evidence = evidence;
            frame.timeUs = nowUs();
            Message ack;
            if (!sendMessage(socket, frame) || !waitFor(socket, ack, 500) ||
                (ack.kind != Kind::Latched && ack.kind != Kind::Hidden) || ack.role != Role::Scene ||
                ack.sequence != serial || ack.slot != slot || ack.timeUs <= lastLatch ||
                ack.width || ack.height || ack.pitch || ack.format || ack.bytes || ack.flags ||
                ack.timeUs < frame.timeUs || ack.timeUs > nowUs() ||
                (lastLatch && (ack.vblank == lastVblank || uint32_t(ack.vblank - lastVblank) >= 0x80000000u)))
                return false;
            lastLatch = ack.timeUs;
            lastVblank = ack.vblank;
            if (receipt) *receipt = ack;
            return true;
        }
    };
}
