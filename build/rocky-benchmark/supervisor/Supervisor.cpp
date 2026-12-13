#include "AtomicOutput.h"
#include "Protocol.h"
#include "OverlayFallback.h"
#include "../../../src/apps/rocky_benchmark/telemetry/ReplayLog.h"

#include <poll.h>
#include <signal.h>

#include <array>
#include <climits>
#include <cstdlib>
#include <optional>

namespace
{
    using rocky_panel::Kind;
    using rocky_panel::Message;
    using rocky_panel::Role;
    using rocky_panel::nowUs;
    using rocky_supervisor::AtomicOutput;
    using rocky_supervisor::Flip;
    using rocky_supervisor::Rect;
    using rocky_supervisor::ScanoutBuffer;

    // A dying Vulkan process can retain its socket beyond the display deadline. Allow one missed
    // refresh but reserve time for an in-flight image, a replacement commit and the panel scan.
    constexpr uint64_t staleUs = 45'000;
    constexpr uint64_t readyMaxAgeUs = staleUs;
    constexpr uint64_t flipTimeoutUs = 100'000;
    constexpr uint64_t dwellUs = 1'000'000;
    constexpr uint64_t commitLeadUs = 2200;
    constexpr uint64_t noDeadline = std::numeric_limits<uint64_t>::max();
    constexpr unsigned roleCount = 4;
    constexpr unsigned gui = static_cast<unsigned>(Role::Gui);
    constexpr std::array<Rect, roleCount> bounds{{
        {0, 0, 1200, 1920}, {0, 0, 1200, 144}, {122, 172, 956, 98}, {0, 0, 1200, 1920}
    }};
    constexpr std::array<const char*, roleCount> names{{"Scene", "Instrument", "Alert", "Gui"}};
    constexpr std::array<const char*, roleCount> descriptorNames{{
        "ROCKY_SCENE_FD", "ROCKY_INSTRUMENT_FD", "ROCKY_ALERT_FD", "ROCKY_GUI_FD"
    }};
    volatile sig_atomic_t stopping = 0;

    //! Leave the current event valid during an orderly shutdown.
    void stop(int) { stopping = 1; }

    //! Validate an inherited descriptor before taking ownership. The launcher owns the peer ends.
    int takeDescriptor(const char* name, bool socket)
    {
        const char* text = std::getenv(name);
        if (!text || !*text) return -1;
        char* end = nullptr;
        errno = 0;
        const auto value = std::strtol(text, &end, 10);
        if (errno || *end || value < 3 || value > INT_MAX) return -1;
        const auto fd = static_cast<int>(value);
        if (socket)
        {
            int type = 0;
            socklen_t bytes = sizeof(type);
            if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &bytes) != 0 || type != SOCK_SEQPACKET)
                return -1;
        }
        return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 ? fd : -1;
    }

    struct Producer
    {
        int socket = -1;
        size_t stagingBytes = 0;
        void* staging = MAP_FAILED;
        uint64_t sequence = 0, displayed = 0, flips = 0, captured = 0, confirmed = 0, fault = 0, requalifying = 0;
        bool stale = false, recovering = false;
        ScanoutBuffer fallback;
        std::array<ScanoutBuffer, rocky_panel::sceneSlots> buffers{};
        int front = -1, queuedBack = -1;
        uint32_t flags = 0;
        std::optional<Message> queued;

        //! Close staging and communications at exit. KMS allocations are owned by the display file.
        ~Producer()
        {
            if (staging != MAP_FAILED) munmap(staging, stagingBytes);
            if (socket >= 0) close(socket);
        }
    };

    struct Selection
    {
        std::optional<Message> acknowledge;
        int front = -1;
        bool hidden = false, aged = false;
    };

    class Supervisor
    {
        AtomicOutput output;
        std::array<Producer, roleCount> producers;
        std::array<Selection, roleCount> submitted;
        std::vector<uint32_t> framebuffers;
        // Index by session role. Only the supervisor translates roles to hardware stacking order.
        std::array<unsigned, roleCount> layerIndex{0, 1, 2, 3};
        unsigned enabled = 3;
        rocky_benchmark::ReplayLog log;
        uint64_t commitTime = 0, lastDisplay = 0, period = 16'647, nextReport = 0;
        uint64_t nextHeartbeat = 0;
        uint64_t sceneMissed = 0;
        uint32_t lastSceneVblank = 0;
        int heartbeat = -1;
        bool sceneVblankValid = false;

        //! Pass exactly one producer buffer and its immutable geometry before accepting readiness messages.
        static bool sendBuffer(Producer& producer, unsigned role, unsigned slot, const ScanoutBuffer& buffer,
                               uint32_t format, int fd)
        {
            if (fd < 0) return false;
            const auto& rect = bounds[role];
            Message message;
            message.kind = Kind::Buffer;
            message.role = static_cast<Role>(role);
            message.slot = slot;
            message.width = rect.width;
            message.height = rect.height;
            message.pitch = buffer.pitch;
            message.format = format;
            message.bytes = buffer.bytes;
            const auto sent = rocky_panel::sendMessage(producer.socket, message, fd);
            close(fd);
            return sent;
        }

        //! Share bounded staging memory with one CPU producer. It has no write access to scanout memory.
        static bool stageOverlay(Producer& producer, unsigned role)
        {
            const auto& rect = bounds[role];
            ScanoutBuffer spec;
            spec.pitch = rect.width * 4;
            spec.bytes = size_t(spec.pitch) * rect.height;
            const int fd = memfd_create(names[role], MFD_CLOEXEC | MFD_ALLOW_SEALING);
            if (fd < 0) return false;
            constexpr int seals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL;
            if (ftruncate(fd, spec.bytes) || fcntl(fd, F_ADD_SEALS, seals) != 0)
            {
                close(fd);
                return false;
            }
            producer.staging = mmap(nullptr, spec.bytes, PROT_READ, MAP_SHARED, fd, 0);
            producer.stagingBytes = spec.bytes;
            if (producer.staging == MAP_FAILED)
            {
                close(fd);
                return false;
            }
            return sendBuffer(producer, role, 0, spec, DRM_FORMAT_ARGB8888, fd);
        }

        //! Mark the first time continuity was lost and retain its timestamp until fallback is visible.
        void markFault(unsigned role, const char* reason, uint64_t now)
        {
            auto& source = producers[role];
            if (!source.stale)
            {
                source.fault = now;
                char line[180];
                std::snprintf(line, sizeof(line), "KMS fault role=%s reason=%s time_us=%llu confirmed_us=%llu\n",
                    names[role], reason, static_cast<unsigned long long>(now),
                    static_cast<unsigned long long>(source.confirmed));
                log.post(line);
            }
            source.stale = true;
            if (role == 0)
            {
                source.recovering = true;
                source.requalifying = 0;
                sceneVblankValid = false;
            }
        }

        //! Quarantine a failed producer session. An in-flight flip is retired before replacing its front.
        void disconnect(unsigned role, const char* reason, uint64_t now)
        {
            auto& source = producers[role];
            markFault(role, reason, now);
            close(source.socket);
            source.socket = -1;
            source.queued.reset();
        }

        //! Permit one ready frame per independent session, checking identity, monotonicity and ownership.
        void receive(unsigned role, uint64_t now)
        {
            auto& source = producers[role];
            Message ready;
            if (!rocky_panel::receiveMessage(source.socket, ready))
            {
                if (errno != EAGAIN && errno != EWOULDBLOCK) disconnect(role, "receive", now);
                return;
            }
            const bool validSlot = role == 0 ?
                ready.slot < source.buffers.size() && static_cast<int>(ready.slot) != source.front : ready.slot == 0;
            const uint32_t allowedFlags = role == 2 ? rocky_panel::activeAlert :
                role == gui ? rocky_panel::pageVisible : 0;
            if (ready.kind != Kind::Ready || ready.role != static_cast<Role>(role) ||
                !validSlot || source.queued || submitted[role].acknowledge || (ready.flags & ~allowedFlags) ||
                ready.width || ready.height || ready.pitch || ready.format || ready.bytes || ready.vblank ||
                ready.sequence != source.sequence + 1 || !ready.sequence || ready.timeUs < source.captured)
            {
                disconnect(role, "protocol", now);
                return;
            }
            // Read the clock after recvmsg so a concurrent send cannot be newer than the comparison time.
            const auto received = nowUs();
            if (!ready.timeUs || ready.timeUs > received)
            {
                disconnect(role, "timestamp", received);
                return;
            }
            source.queued = ready;
            source.sequence = ready.sequence;
            source.captured = ready.timeUs;
            if (role == gui)
            {
                // In this bench the Qt client paints one immutable page. Cache it on the first heartbeat
                // and select it or a transparent buffer on later pulses. No full-size copy per refresh.
                if (ready.sequence == 1) copyOverlay(source, source.buffers[1], bounds[role]);
                source.queuedBack = ready.flags ? 1 : 0;
            }
            else if (role != 0 && received - ready.timeUs < readyMaxAgeUs)
            {
                // Copy on receipt while this producer has no in-flight commit. Reserve time for the ioctl.
                source.queuedBack = source.front == 0 ? 1 : 0;
                copyOverlay(source, source.buffers[source.queuedBack], bounds[role]);
            }
        }

        //! Check quiet sessions on the KMS timebase even when no producer sends data.
        uint64_t expiration(uint64_t now)
        {
            uint64_t deadline = noDeadline;
            for (unsigned role = 0; role < roleCount; ++role)
            {
                auto& source = producers[role];
                if (source.socket < 0 || !source.confirmed || submitted[role].acknowledge) continue;
                if (source.stale && !source.requalifying) continue;
                const auto expires = source.confirmed + staleUs;
                if (expires <= now) markFault(role, "stale", now);
                else deadline = std::min(deadline, expires);
            }
            return deadline;
        }

        //! Allow a scene frame to join routine CPU updates while preserving independent alert deadlines.
        uint64_t commitDeadline(uint64_t now) const
        {
            bool change = false, allReady = true;
            for (unsigned role = 0; role < roleCount; ++role)
            {
                const auto& source = producers[role];
                if (source.stale && source.front >= 0) return now;
                if (!source.queued)
                {
                    if (source.socket >= 0) allReady = false;
                    continue;
                }
                // The first ready surface must not take the whole refresh. Leave room for independently
                // scheduled peers, including during an alert transition. The fixed cutoff applies even
                // if Rocky or any other producer never submits a frame.
                change = true;
            }
            if (!change) return noDeadline;
            if (allReady || !lastDisplay) return now;
            return std::max(now, lastDisplay + period - std::min(commitLeadUs, period));
        }

        //! Copy an acknowledged CPU render into a private back buffer. Respect distinct DRM and staging strides.
        static void copyOverlay(const Producer& source, const ScanoutBuffer& buffer, const Rect& rect)
        {
            const size_t row = size_t(rect.width) * sizeof(uint32_t);
            auto* to = static_cast<uint8_t*>(buffer.mapping);
            const auto* from = static_cast<const uint8_t*>(source.staging);
            for (uint32_t y = 0; y < rect.height; ++y)
                std::memcpy(to + y * buffer.pitch, from + y * row, row);
        }

        //! Snapshot the next atomic composition. CPU slots are never copied over a front buffer.
        bool update(uint64_t now)
        {
            bool wantsEvent = false;
            for (unsigned role = 0; role < enabled; ++role)
            {
                auto& source = producers[role];
                auto& selection = submitted[role];
                selection = {};
                selection.front = source.stale ? -1 : source.front;
                if (source.queued)
                {
                    selection.acknowledge = source.queued;
                    source.queued.reset();
                    selection.aged = now - selection.acknowledge->timeUs >= readyMaxAgeUs;
                    if (selection.aged)
                    {
                        // A suspended client can send an old record on resume. Retire it while masked.
                        markFault(role, "aged_ready", now);
                        selection.hidden = true;
                        selection.front = -1;
                    }
                    else
                    {
                        // Keep interrupted scene disappearances masked until a second of confirmed fresh frames.
                        selection.hidden = role == 0 && source.recovering &&
                            (!source.requalifying || now < source.requalifying + dwellUs);
                        if (selection.hidden) selection.front = -1;
                        else if (role == 0) selection.front = static_cast<int>(selection.acknowledge->slot);
                        else selection.front = source.queuedBack;
                    }
                    wantsEvent = true;
                }
                framebuffers[layerIndex[role]] = selection.front < 0 ?
                    source.fallback.framebuffer : source.buffers[selection.front].framebuffer;
                wantsEvent |= selection.front != source.front;
            }
            if (!wantsEvent) return true;
            if (!output.commit(framebuffers, true)) return false;
            commitTime = nowUs();
            return true;
        }

        //! Emit state transitions using kernel scanout timestamps and original producer or detection timestamps.
        void reportSlot(unsigned role, const Producer& source, const Selection& selection, uint64_t time)
        {
            const auto& packet = selection.acknowledge;
            const auto stamp = source.front >= 0 && packet ? packet->timeUs : source.fault;
            const auto sequence = source.displayed;
            const auto* state = selection.front < 0 ? "unavailable" :
                role == gui ? (source.flags ? "page" : "transparent") :
                role != 2 ? "available" : (source.flags & rocky_panel::activeAlert) ? "active" : "inactive";
            char line[200];
            std::snprintf(line, sizeof(line), "KMS slot role=%s state=%s seq=%llu time_us=%llu vblank_us=%llu\n",
                names[role], state, static_cast<unsigned long long>(sequence),
                static_cast<unsigned long long>(stamp), static_cast<unsigned long long>(time));
            log.post(line);
        }

        //! Release backpressure only after a replacement physically latches. Hidden acks correspond to fallback.
        void finished(Flip event)
        {
            lastDisplay = event.timeNs / 1000;
            if (heartbeat >= 0 && lastDisplay >= nextHeartbeat)
            {
                constexpr char progress = 'K';
                (void)write(heartbeat, &progress, 1);
                nextHeartbeat = lastDisplay + 200'000;
            }
            for (unsigned role = 0; role < roleCount; ++role)
            {
                auto& source = producers[role];
                auto& selection = submitted[role];
                const auto oldFlags = source.flags;
                const bool changedAvailability = (source.front < 0) != (selection.front < 0);
                source.front = selection.front;
                if (selection.acknowledge)
                {
                    const auto& frame = *selection.acknowledge;
                    if (!selection.aged) source.confirmed = lastDisplay;
                    if (!selection.hidden)
                    {
                        source.displayed = frame.sequence;
                        ++source.flips;
                        source.flags = frame.flags;
                    }
                    if (selection.hidden && !selection.aged)
                    {
                        if (!source.requalifying) source.requalifying = lastDisplay;
                    }
                    else if (!selection.hidden && source.socket >= 0)
                    {
                        source.stale = false;
                        source.recovering = false;
                        source.requalifying = 0;
                    }
                    if (source.socket >= 0)
                    {
                        Message ack;
                        ack.kind = selection.hidden ? Kind::Hidden : Kind::Latched;
                        ack.role = frame.role;
                        ack.slot = frame.slot;
                        ack.sequence = frame.sequence;
                        ack.timeUs = lastDisplay;
                        ack.flags = frame.flags;
                        ack.vblank = event.sequence;
                        if (!rocky_panel::sendMessage(source.socket, ack)) disconnect(role, "ack", nowUs());
                    }
                    if (role == 0 && !selection.hidden)
                    {
                        if (sceneVblankValid) sceneMissed += uint32_t(event.sequence - lastSceneVblank) - 1u;
                        lastSceneVblank = event.sequence;
                        sceneVblankValid = true;
                    }
                }
                if (changedAvailability || ((role == 2 || role == gui) && oldFlags != source.flags && source.front >= 0))
                    reportSlot(role, source, selection, lastDisplay);
                selection.acknowledge.reset();
            }
            if (lastDisplay >= nextReport)
            {
                char line[320];
                std::snprintf(line, sizeof(line),
                    "KMS state vsync=%u time_us=%llu scene=%llu instrument=%llu alert=%llu "
                    "scene_flips=%llu missed=%llu instrument_flips=%llu alert_flips=%llu gui=%llu\n",
                    event.sequence, static_cast<unsigned long long>(lastDisplay),
                    static_cast<unsigned long long>(producers[0].displayed),
                    static_cast<unsigned long long>(producers[1].displayed),
                    static_cast<unsigned long long>(producers[2].displayed),
                    static_cast<unsigned long long>(producers[0].flips), static_cast<unsigned long long>(sceneMissed),
                    static_cast<unsigned long long>(producers[1].flips),
                    static_cast<unsigned long long>(producers[2].flips),
                    static_cast<unsigned long long>(producers[gui].displayed));
                log.post(line);
                nextReport = lastDisplay + 500'000;
            }
        }

    public:
        //! Take over the fixed panel only after simultaneous hardware plane validation.
        bool start(int drm, const std::array<int, roleCount>& sockets, bool testOnly, int pulse, bool withGui)
        {
            heartbeat = pulse;
            if (!output.openPanel(drm, bounds[0].width, bounds[0].height))
            {
                std::fprintf(stderr, "Cannot open the exclusive atomic HDMI output (errno=%d)\n", errno);
                return false;
            }
            if (withGui)
            {
                enabled = 4;
                layerIndex = {0, 2, 3, 1};
            }
            framebuffers.resize(enabled);
            std::vector<Rect> rectangles(enabled);
            for (unsigned role = 0; role < enabled; ++role)
            {
                auto& source = producers[role];
                source.socket = sockets[role];
                source.stale = source.recovering = role == 0;
                const auto format = role ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888;
                source.fallback = output.allocate(bounds[role], format, true);
                if (!source.fallback.framebuffer) return false;
                rocky_panel::drawUnavailable(source.fallback.mapping, bounds[role].width, bounds[role].height,
                    source.fallback.pitch, static_cast<Role>(role));
                rectangles[layerIndex[role]] = bounds[role];
                framebuffers[layerIndex[role]] = source.fallback.framebuffer;
                if (testOnly) continue;
                const unsigned count = role ? 2 : rocky_panel::sceneSlots;
                for (unsigned slot = 0; slot < count; ++slot)
                {
                    auto& buffer = source.buffers[slot];
                    buffer = output.allocate(bounds[role], format, role != 0);
                    if (!buffer.framebuffer) return false;
                    if (role == 0 && buffer.pitch != bounds[role].width * 4) return false;
                }
            }
            if (!output.start(rectangles, framebuffers, testOnly))
            {
                std::fprintf(stderr, "No simultaneous hardware plane assignment for the selected panel (errno=%d)\n",
                    errno);
                return false;
            }
            // The first modeset may take longer than a freshness interval. Offer buffers only after
            // it finishes so initial producer timestamps never include the mode change.
            if (!testOnly)
            {
                auto& scene = producers[0];
                for (unsigned slot = 0; slot < rocky_panel::sceneSlots; ++slot)
                {
                    const auto& buffer = scene.buffers[slot];
                    if (!sendBuffer(scene, 0, slot, buffer, DRM_FORMAT_XRGB8888, output.exportBuffer(buffer)))
                    {
                        disconnect(0, "pool", nowUs());
                        break;
                    }
                }
                for (unsigned role = 1; role < enabled; ++role)
                    if (!stageOverlay(producers[role], role)) disconnect(role, "pool", nowUs());
            }
            period = output.periodUs();
            std::fprintf(stderr, "Display supervisor 1200x1920, period_us=%llu, planes=%u\n",
                static_cast<unsigned long long>(period), enabled);
            return true;
        }

        //! Wait on KMS and all producer sessions in one thread, excluding every unfinished producer frame.
        bool run()
        {
            while (!stopping || output.waiting())
            {
                const auto now = nowUs();
                auto deadline = stopping ? noDeadline : expiration(now);
                if (output.waiting())
                {
                    if (now >= commitTime + flipTimeoutUs)
                    {
                        std::fprintf(stderr, "Display supervisor lost the KMS completion event\n");
                        return false;
                    }
                    deadline = std::min(deadline, commitTime + flipTimeoutUs);
                }
                else if (!stopping)
                {
                    const auto due = commitDeadline(now);
                    if (due <= now)
                    {
                        if (!update(now))
                        {
                            std::perror("Display supervisor atomic commit");
                            return false;
                        }
                        continue;
                    }
                    deadline = std::min(deadline, due);
                }
                std::array<pollfd, roleCount + 1> pollset{};
                pollset[0] = {output.descriptor(), POLLIN, 0};
                for (unsigned role = 0; role < roleCount; ++role)
                    pollset[role + 1] = {stopping ? -1 : producers[role].socket, POLLIN, 0};
                // Bound an idle wait so a stop signal between the loop condition and ppoll cannot be lost.
                const auto remaining = deadline > now ? std::min(deadline - now, uint64_t(50'000)) : 0;
                const timespec delay{static_cast<time_t>(remaining / 1'000'000),
                    static_cast<long>(remaining % 1'000'000) * 1000};
                const int events = ppoll(pollset.data(), pollset.size(), &delay, nullptr);
                if (events < 0 && errno == EINTR) continue;
                if (events < 0 || (pollset[0].revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
                if (pollset[0].revents & POLLIN)
                {
                    const bool pending = output.waiting();
                    if (!output.dispatch()) return false;
                    if (pending && !output.waiting()) finished(output.lastFlip());
                }
                for (unsigned role = 0; !stopping && role < roleCount; ++role)
                {
                    const auto flags = pollset[role + 1].revents;
                    if (producers[role].socket < 0) continue;
                    if (flags & (POLLERR | POLLHUP | POLLNVAL)) disconnect(role, "hangup", nowUs());
                    else if (flags & POLLIN) receive(role, nowUs());
                }
            }
            return true;
        }
    };
}

//! Launch with private producer sessions and one inherited DRM master owned by this process.
int main(int argc, char** argv)
{
    const bool probeGui = argc == 2 && std::strcmp(argv[1], "--test-four-planes") == 0;
    const bool testOnly = probeGui || (argc == 2 && std::strcmp(argv[1], "--test-only") == 0);
    const bool withGui = testOnly ? probeGui : std::getenv("ROCKY_GUI_FD") != nullptr;
    if (argc != 1 && !testOnly)
    {
        std::fprintf(stderr, "Usage: %s [--test-only|--test-four-planes]\n", argv[0]);
        return 2;
    }
    const auto drm = takeDescriptor("ROCKY_PANEL_FD", false);
    if (drm < 0)
    {
        std::fprintf(stderr, "Missing inherited DRM master in ROCKY_PANEL_FD\n");
        return 2;
    }
    std::array<int, roleCount> sockets{{-1, -1, -1, -1}};
    if (!testOnly)
    {
        for (unsigned role = 0; role < roleCount; ++role)
        {
            if (role == gui && !withGui) continue;
            sockets[role] = takeDescriptor(descriptorNames[role], true);
            if (sockets[role] < 0 || sockets[role] == drm ||
                std::find(sockets.begin(), sockets.begin() + role, sockets[role]) != sockets.begin() + role)
            {
                std::fprintf(stderr, "Missing or duplicate producer socket in %s\n", descriptorNames[role]);
                return 2;
            }
        }
    }
    struct sigaction action{};
    action.sa_handler = stop;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, nullptr) || sigaction(SIGINT, &action, nullptr)) return 2;
    action.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &action, nullptr)) return 2;
    int heartbeat = -1;
    if (std::getenv("ROCKY_HEARTBEAT_FD"))
    {
        heartbeat = takeDescriptor("ROCKY_HEARTBEAT_FD", false);
        const auto flags = heartbeat >= 0 ? fcntl(heartbeat, F_GETFL) : -1;
        if (flags < 0 || fcntl(heartbeat, F_SETFL, flags | O_NONBLOCK) < 0 || heartbeat == drm ||
            std::find(sockets.begin(), sockets.end(), heartbeat) != sockets.end())
        {
            std::fprintf(stderr, "Invalid heartbeat pipe in ROCKY_HEARTBEAT_FD\n");
            return 2;
        }
    }
    Supervisor supervisor;
    const bool ready = supervisor.start(drm, sockets, testOnly, heartbeat, withGui);
    close(drm);
    if (!ready) return 1;
    return testOnly || supervisor.run() ? 0 : 1;
}
