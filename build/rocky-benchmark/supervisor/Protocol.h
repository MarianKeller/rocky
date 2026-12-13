// Local, same-build protocol. Each private sequenced socket is a distinct producer session.
#pragma once

#include "SceneEvidence.h"
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>

namespace rocky_panel
{
    enum class Role : uint32_t { Scene, Instrument, Alert, Gui };
    enum class Kind : uint32_t { Buffer, Ready, Latched, Hidden };
    constexpr uint32_t protocol = 0x524b5902;
    constexpr uint32_t sceneSlots = 4;
    constexpr uint32_t activeAlert = 1;
    constexpr uint32_t pageVisible = 2;
    constexpr uint32_t pageDirty = 4; // Staging pixels changed since the last acknowledged page.
    constexpr uint32_t sceneWithdrawn = 8; // GUI acknowledgement only. Never authorize a hidden scene.
    // The cockpit sheet may change only these rows. KMS backing elsewhere stays transparent.
    constexpr uint32_t sheetTop = 288, sheetEnd = 948;

    //! Buffer carries one fd. Ready and Latched identify the frame by slot and monotonically increasing sequence.
    //! Hidden retires a candidate while a recovery mask remains on the panel.
    struct Message
    {
        uint32_t magic = protocol;
        Kind kind = Kind::Buffer;
        Role role = Role::Scene;
        uint32_t slot = 0;
        uint32_t width = 0, height = 0, pitch = 0, format = 0;
        uint64_t bytes = 0, sequence = 0, timeUs = 0;
        uint32_t vblank = 0, flags = 0;
        SceneEvidence evidence;
    };
    static_assert(offsetof(Message, evidence) == 64 && sizeof(Message) == 104);

    //! Only scene submissions carry a content record. Control, buffers and receipts retain the base layout.
    inline size_t messageSize(const Message& msg)
    {
        return msg.role == Role::Scene && msg.kind == Kind::Ready ? sizeof(Message) : offsetof(Message, evidence);
    }

    //! Use the same monotonic timebase as DRM page-flip events on the target.
    inline uint64_t nowUs()
    {
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC, &t);
        return uint64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
    }

    //! Send one complete record without ever waiting on a stalled producer. The caller retains its fd.
    inline bool sendMessage(int socket, const Message& msg, int fd = -1)
    {
        iovec data{const_cast<Message*>(&msg), messageSize(msg)};
        msghdr packet{};
        packet.msg_iov = &data;
        packet.msg_iovlen = 1;
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
        if (fd >= 0)
        {
            packet.msg_control = control;
            packet.msg_controllen = sizeof(control);
            auto* header = CMSG_FIRSTHDR(&packet);
            header->cmsg_level = SOL_SOCKET;
            header->cmsg_type = SCM_RIGHTS;
            header->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(header), &fd, sizeof(int));
        }
        ssize_t size;
        do size = sendmsg(socket, &packet, MSG_NOSIGNAL | MSG_DONTWAIT);
        while (size < 0 && errno == EINTR);
        return size == static_cast<ssize_t>(data.iov_len);
    }

    //! Consume exactly one message. Transfer exactly one close-on-exec fd if requested, closing any excess.
    inline bool receiveMessage(int socket, Message& msg, int* fd = nullptr)
    {
        msg = {};
        iovec data{&msg, sizeof(msg)};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
        msghdr packet{};
        packet.msg_iov = &data;
        packet.msg_iovlen = 1;
        packet.msg_control = control;
        packet.msg_controllen = sizeof(control);
        ssize_t size;
        do size = recvmsg(socket, &packet, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        while (size < 0 && errno == EINTR);
        if (size < 0) return false;
        int received = -1;
        bool valid = size == static_cast<ssize_t>(messageSize(msg)) &&
            msg.magic == protocol && !(packet.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
        for (auto* c = CMSG_FIRSTHDR(&packet); c; c = CMSG_NXTHDR(&packet, c))
        {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
            {
                valid = false;
                continue;
            }
            const auto count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < count; ++i)
            {
                int value;
                std::memcpy(&value, CMSG_DATA(c) + i * sizeof(int), sizeof(value));
                if (received < 0) received = value;
                else
                {
                    close(value);
                    valid = false;
                }
            }
        }
        if (!valid || (received >= 0) != (fd != nullptr))
        {
            if (received >= 0) close(received);
            errno = size == 0 ? ECONNRESET : EPROTO;
            return false;
        }
        if (fd) *fd = received;
        return true;
    }
}
