#include "AtomicOutput.h"
#include "Protocol.h"
#include "SceneProgress.h"
#include "StartupChart.h"
#include "../../../src/apps/rocky_benchmark/telemetry/ReplayLog.h"

#include <poll.h>
#include <signal.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <exception>
#include <functional>
#include <future>
#include <optional>
#include <utility>

namespace
{
    using rocky_panel::Kind;
    using rocky_panel::Message;
    using rocky_panel::Role;
    using rocky_panel::SceneProgress;
    using rocky_panel::nowUs;
    using rocky_supervisor::AtomicOutput;
    using rocky_supervisor::Flip;
    using rocky_supervisor::Rect;
    using rocky_supervisor::ScanoutBuffer;
    using rocky_supervisor::startupHeight;
    using rocky_supervisor::startupWidth;

    // At 60 Hz a three-refresh scene gap is about 50 ms. Tolerate it without extending the
    // lifetime of queued images, instrument/alert/GUI deadlines or explicit failure handling.
    // Decide before the fourth flip's commit cutoff (~64.4 ms), leaving a refresh for scanout.
    constexpr uint64_t sceneStaleUs = 60'000;
    constexpr uint64_t overlayStaleUs = 45'000;
    constexpr uint64_t readyMaxAgeUs = 45'000;
    constexpr uint64_t flipTimeoutUs = 100'000;
    constexpr uint64_t dwellUs = 1'000'000;
    constexpr uint64_t stalledUs = 2'000'000;
    constexpr uint64_t sceneStartupUs = 30'000'000;
    constexpr uint64_t overlayStartupUs = 5'000'000;
    constexpr uint64_t commitLeadUs = 2200;
    constexpr uint64_t noDeadline = std::numeric_limits<uint64_t>::max();
    constexpr unsigned roleCount = 4;
    constexpr unsigned gui = static_cast<unsigned>(Role::Gui);
    constexpr unsigned transparentGui = 2;
    constexpr std::array<Rect, roleCount> bounds{{
        {0, 0, 1200, 1920}, {0, 0, 1200, 144}, {122, 172, 956, 98}, {0, 0, 1200, 1920}
    }};
    static_assert(bounds[0].width == startupWidth && bounds[0].height == 2 * startupHeight);
    static_assert(rocky_panel::sheetTop < rocky_panel::sheetEnd && rocky_panel::sheetEnd <= bounds[gui].height);
    constexpr std::array<const char*, roleCount> names{{"Scene", "Instrument", "Alert", "Gui"}};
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
        uint64_t generation = 0, offered = 0, restart = 0, nextGeneration = 0;
        int nextSocket = -1;
        bool stale = false, recovering = false;
        ScanoutBuffer fallback;
        std::array<ScanoutBuffer, rocky_panel::sceneSlots> buffers{};
        int front = -1, queuedBack = -1, guiImage = -1, guiCandidate = -1;
        uint32_t flags = 0;
        std::optional<Message> queued;
        SceneProgress content;

        //! Close staging and communications at exit. KMS allocations are owned by the display file.
        ~Producer()
        {
            if (staging != MAP_FAILED) munmap(staging, stagingBytes);
            if (socket >= 0) close(socket);
            if (nextSocket >= 0) close(nextSocket);
        }
    };

    struct SceneOffer
    {
        std::array<ScanoutBuffer, rocky_panel::sceneSlots> buffers{};
        std::array<int, rocky_panel::sceneSlots> descriptors{{-1, -1, -1, -1}};
        uint64_t generation = 0;
        int socket = -1;
        bool ready = false;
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
        int heartbeat = -1, control = -1;
        bool sceneVblankValid = false;
        std::future<SceneOffer> scenePreparation;
        std::future<ScanoutBuffer> chartPreparation;
        ScanoutBuffer startupChart;
        bool submittedStartupChart = false, startupChartVisible = false, sceneEverPresented = false;

        //! Claim the independently prepared raster only when it is complete. A failed asset leaves the failure mask.
        void finishChartPreparation()
        {
            if (!chartPreparation.valid() || chartPreparation.wait_for(std::chrono::seconds(0)) !=
                std::future_status::ready) return;
            try
            {
                startupChart = chartPreparation.get();
            }
            catch (const std::exception&)
            {
                // Allocation, file or preparation errors never stop presentation.
            }
            if (!startupChart.framebuffer) log.post("KMS startup_chart state=rejected\n");
        }

        //! Close pool exports that have not been transferred to a scene process.
        static void closeOffer(SceneOffer& offer)
        {
            if (offer.socket >= 0) close(offer.socket);
            for (const int descriptor : offer.descriptors)
                if (descriptor >= 0) close(descriptor);
        }

        //! Allocate a new pool without blocking the presentation loop. Old buffers already retired from KMS.
        SceneOffer prepareScene(SceneOffer offer)
        {
            bool retired = true;
            for (auto& buffer : offer.buffers)
            {
                if (!output.release(buffer))
                {
                    std::perror("Retire scene DMA-BUF");
                    retired = false;
                }
            }
            // A failed retirement is retried in place. Do not accumulate pools when DRM refuses a release.
            if (!retired) return offer;
            for (unsigned slot = 0; slot < offer.buffers.size(); ++slot)
            {
                auto& buffer = offer.buffers[slot];
                buffer = output.allocate(bounds[0], DRM_FORMAT_XRGB8888, false);
                if (!buffer.framebuffer || buffer.pitch != bounds[0].width * 4) return offer;
                offer.descriptors[slot] = output.exportBuffer(buffer);
                if (offer.descriptors[slot] < 0) return offer;
            }
            offer.ready = true;
            return offer;
        }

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
            // Keep the last latched bench toggle across a simulated alert producer restart.
            if (message.role == Role::Alert) message.flags = producer.flags & rocky_panel::activeAlert;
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
        void disconnect(unsigned role, const char* reason, uint64_t now, bool restart = true)
        {
            auto& source = producers[role];
            markFault(role, reason, now);
            close(source.socket);
            source.socket = -1;
            source.queued.reset();
            if (restart)
            {
                source.restart = source.generation;
                char line[150];
                std::snprintf(line, sizeof(line), "KMS retire role=%s generation=%llu reason=%s\n", names[role],
                    static_cast<unsigned long long>(source.generation), reason);
                log.post(line);
            }
        }

        //! Accept only fresh private producer endpoints from the trusted process owner.
        bool attach()
        {
            Message request;
            int socket = -1;
            if (!rocky_panel::receiveMessage(control, request, &socket))
                return errno == EAGAIN || errno == EWOULDBLOCK;
            const auto role = static_cast<unsigned>(request.role);
            int type = 0;
            socklen_t bytes = sizeof(type);
            if (request.kind != Kind::Buffer || role >= enabled || !request.sequence ||
                request.slot || request.width || request.height || request.pitch || request.format ||
                request.bytes || request.timeUs || request.vblank || request.flags ||
                getsockopt(socket, SOL_SOCKET, SO_TYPE, &type, &bytes) != 0 || type != SOCK_SEQPACKET)
            {
                close(socket);
                return false;
            }
            auto& source = producers[role];
            if (request.sequence <= source.nextGeneration)
            {
                close(socket);
                return false;
            }
            if (source.socket >= 0) disconnect(role, "replacement", nowUs(), false);
            if (source.nextSocket >= 0) close(source.nextSocket);
            source.nextGeneration = request.sequence;
            source.nextSocket = socket;
            source.restart = 0;
            return true;
        }

        //! Ask the launcher to reap the failed process. A stale generation cannot restart its replacement.
        bool requestRestarts()
        {
            for (unsigned role = 0; role < enabled; ++role)
            {
                auto& source = producers[role];
                if (!source.restart) continue;
                Message request;
                request.kind = Kind::Hidden;
                request.role = static_cast<Role>(role);
                request.sequence = source.restart;
                if (!rocky_panel::sendMessage(control, request))
                    return errno == EAGAIN || errno == EWOULDBLOCK;
                source.restart = 0;
            }
            return true;
        }

        //! Begin an independent session only after both the old front and any submitted image have retired.
        void beginSession(unsigned role, int socket, uint64_t generation)
        {
            auto& source = producers[role];
            source.socket = socket;
            source.generation = generation;
            source.sequence = source.displayed = source.captured = source.confirmed = source.fault = 0;
            source.requalifying = 0;
            source.offered = nowUs();
            source.content = {};
            source.stale = source.recovering = role == 0;
            if (role != unsigned(Role::Alert)) source.flags = 0;
            source.queuedBack = source.guiImage = source.guiCandidate = -1;
            if (source.staging != MAP_FAILED)
            {
                munmap(source.staging, source.stagingBytes);
                source.staging = MAP_FAILED;
                source.stagingBytes = 0;
            }
            char line[140];
            std::snprintf(line, sizeof(line), "KMS session role=%s generation=%llu time_us=%llu\n", names[role],
                static_cast<unsigned long long>(source.generation), static_cast<unsigned long long>(source.offered));
            log.post(line);
        }

        //! Claim prepared scene leases or discard an overtaken preparation without offering it to the old process.
        void finishScenePreparation()
        {
            if (!scenePreparation.valid() || scenePreparation.wait_for(std::chrono::seconds(0)) !=
                std::future_status::ready) return;
            auto offer = scenePreparation.get();
            auto& source = producers[0];
            source.buffers = offer.buffers;
            if (offer.generation == source.nextGeneration)
            {
                beginSession(0, std::exchange(offer.socket, -1), offer.generation);
                for (unsigned slot = 0; offer.ready && slot < offer.buffers.size(); ++slot)
                {
                    offer.ready = sendBuffer(source, 0, slot, source.buffers[slot], DRM_FORMAT_XRGB8888,
                        std::exchange(offer.descriptors[slot], -1));
                }
                if (!offer.ready) disconnect(0, "pool", nowUs());
            }
            closeOffer(offer);
        }

        //! Staging leases are private to each CPU session. Its inaccessible scanout backing may be reused.
        void installSessions()
        {
            finishScenePreparation();
            for (unsigned role = 0; role < enabled; ++role)
            {
                auto& source = producers[role];
                if (source.nextSocket < 0 || source.front >= 0 || submitted[role].acknowledge) continue;
                if (role == 0)
                {
                    if (scenePreparation.valid()) continue;
                    SceneOffer offer;
                    offer.socket = std::exchange(source.nextSocket, -1);
                    offer.generation = source.nextGeneration;
                    offer.buffers = std::exchange(source.buffers, {});
                    scenePreparation = std::async(std::launch::async, &Supervisor::prepareScene, this, offer);
                }
                else
                {
                    beginSession(role, std::exchange(source.nextSocket, -1), source.nextGeneration);
                    if (!stageOverlay(source, role)) disconnect(role, "pool", nowUs());
                }
            }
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
                role == gui ? rocky_panel::pageVisible | rocky_panel::pageDirty : 0;
            const bool missingGuiImage = role == gui && source.guiImage < 0 &&
                (ready.flags & rocky_panel::pageVisible) && !(ready.flags & rocky_panel::pageDirty);
            if (ready.kind != Kind::Ready || ready.role != static_cast<Role>(role) ||
                !validSlot || source.queued || submitted[role].acknowledge || (ready.flags & ~allowedFlags) ||
                missingGuiImage ||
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
                source.guiCandidate = source.guiImage;
                if ((ready.flags & rocky_panel::pageDirty) && received - ready.timeUs < readyMaxAgeUs)
                {
                    source.guiCandidate = source.guiImage == 0 ? 1 : 0;
                    // Enforce the GUI band ourselves. Copy both the old and new extents, including cleared pixels.
                    copyOverlay(source, source.buffers[source.guiCandidate], bounds[role],
                        rocky_panel::sheetTop, rocky_panel::sheetEnd);
                }
                source.queuedBack = (ready.flags & rocky_panel::pageVisible) ?
                    source.guiCandidate : static_cast<int>(transparentGui);
            }
            else if (role != 0 && received - ready.timeUs < readyMaxAgeUs)
            {
                // Copy on receipt while this producer has no in-flight commit. Reserve time for the ioctl.
                source.queuedBack = source.front == 0 ? 1 : 0;
                copyOverlay(source, source.buffers[source.queuedBack], bounds[role], 0, bounds[role].height);
            }
        }

        //! Check quiet sessions on the KMS timebase even when no producer sends data.
        uint64_t expiration(uint64_t now)
        {
            uint64_t deadline = noDeadline;
            for (unsigned role = 0; role < roleCount; ++role)
            {
                auto& source = producers[role];
                if (source.socket < 0) continue;
                auto& pending = submitted[role];
                if (pending.acknowledge)
                {
                    if (role == 0 && !pending.aged)
                    {
                        const auto limit = source.content.pendingDeadline(pending.acknowledge->evidence,
                            source.stale && !source.requalifying);
                        if (now >= limit)
                        {
                            markFault(role, "late_content", now);
                            pending.aged = pending.hidden = true;
                        }
                        else deadline = std::min(deadline, limit);
                    }
                    continue;
                }
                const auto retryAt = source.confirmed ? source.confirmed + stalledUs :
                    source.offered + (role == 0 ? sceneStartupUs : overlayStartupUs);
                if (retryAt <= now)
                {
                    disconnect(role, source.confirmed ? "stall" : "startup_timeout", now);
                    continue;
                }
                deadline = std::min(deadline, retryAt);
                if (!source.confirmed) continue;
                if (source.stale && !source.requalifying) continue;
                const auto silence = source.confirmed + (role == 0 ? sceneStaleUs : overlayStaleUs);
                const auto expires = role == 0 ? std::min({silence, source.content.motionDeadline(),
                    source.content.confirmed.sampleUs + SceneProgress::maxAgeUs}) : silence;
                if (expires <= now)
                {
                    const auto reason = expires == silence ? "stale" :
                        expires == source.content.motionDeadline() ? "motion_timeout" : "expired_sample";
                    markFault(role, reason, now);
                }
                else deadline = std::min(deadline, expires);
            }
            return deadline;
        }

        //! Allow a scene frame to join routine CPU updates while preserving independent alert deadlines.
        uint64_t commitDeadline(uint64_t now) const
        {
            bool change = !sceneEverPresented && startupChart.framebuffer && !startupChartVisible, allReady = true;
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
            const auto cutoff = lastDisplay + period - std::min(commitLeadUs, period);
            // At 60.07 Hz the 200 ms health pulse expires just after the twelfth flip. Committing
            // an empty update there would occupy the next refresh before any client could submit.
            if (!change) return heartbeat >= 0 ? std::max(nextHeartbeat, cutoff) : noDeadline;
            if (allReady || !lastDisplay) return now;
            return std::max(now, cutoff);
        }

        //! Copy an acknowledged CPU render into a private back buffer. Respect distinct DRM and staging strides.
        static void copyOverlay(const Producer& source, const ScanoutBuffer& buffer, const Rect& rect,
            uint32_t first, uint32_t end)
        {
            const size_t row = size_t(rect.width) * sizeof(uint32_t);
            auto* to = static_cast<uint8_t*>(buffer.mapping);
            const auto* from = static_cast<const uint8_t*>(source.staging);
            for (uint32_t y = first; y < end; ++y)
                std::memcpy(to + y * buffer.pitch, from + y * row, row);
        }

        //! Snapshot the next atomic composition. CPU slots are never copied over a front buffer.
        bool update(uint64_t now)
        {
            bool wantsEvent = heartbeat >= 0 && now >= nextHeartbeat;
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
                    const auto& frame = *selection.acknowledge;
                    const char* fault = role == 0 ? source.content.inspect(frame.evidence, frame.timeUs, now) : nullptr;
                    if (now - frame.timeUs >= readyMaxAgeUs) fault = "aged_ready";
                    selection.aged = fault != nullptr;
                    if (selection.aged)
                    {
                        // Retire the slot behind the mask without extending either progress clock.
                        markFault(role, fault, now);
                        selection.hidden = true;
                        selection.front = -1;
                    }
                    else
                    {
                        // A partial traversal may provide transport progress but cannot qualify a recovered scene.
                        if (role == 0 && source.recovering && !SceneProgress::settled(frame.evidence))
                            source.requalifying = 0;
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
            // Only a startup mask can carry the static chart. Keep it below every independently protected plane.
            submittedStartupChart = !sceneEverPresented && startupChart.framebuffer && submitted[0].front < 0;
            if (submittedStartupChart) framebuffers[layerIndex[0]] = startupChart.framebuffer;
            wantsEvent |= submittedStartupChart != startupChartVisible;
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
            // Once KMS has latched a dynamic scene, every later loss uses the original fault indication.
            sceneEverPresented |= submitted[0].front >= 0;
            if (submittedStartupChart != startupChartVisible)
            {
                startupChartVisible = submittedStartupChart;
                char line[144];
                std::snprintf(line, sizeof(line), "KMS startup_chart state=%s vblank_us=%llu vsync=%u\n",
                    startupChartVisible ? "visible" : "retired", static_cast<unsigned long long>(lastDisplay),
                    event.sequence);
                log.post(line);
            }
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
                    if (role == 0 && !selection.aged && (lastDisplay < frame.evidence.sampleUs ||
                        lastDisplay >= source.content.pendingDeadline(frame.evidence, source.stale && !source.requalifying)))
                    {
                        // The hardware already owns this front. Keep it pinned until the corrective flip.
                        markFault(role, "late_content", nowUs());
                        selection.aged = selection.hidden = true;
                    }
                    if (!selection.aged)
                    {
                        source.confirmed = lastDisplay;
                        if (role == 0) source.content.confirm(frame.evidence, lastDisplay);
                    }
                    if (!selection.hidden)
                    {
                        source.displayed = frame.sequence;
                        ++source.flips;
                        source.flags = frame.flags & ~rocky_panel::pageDirty;
                        if (role == gui) source.guiImage = source.guiCandidate;
                    }
                    if (selection.hidden && !selection.aged && SceneProgress::settled(frame.evidence))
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
                        if (role == gui &&
                            (producers[2].front < 0 || (producers[2].flags & rocky_panel::activeAlert)))
                            ack.flags |= rocky_panel::activeAlert;
                        if (role == gui && producers[0].front < 0) ack.flags |= rocky_panel::sceneWithdrawn;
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
                const auto& evidence = producers[0].content.confirmed;
                unsigned visible = 0;
                for (unsigned role = 0; role < roleCount; ++role)
                    if (producers[role].front >= 0 && !producers[role].stale) visible |= 1u << role;
                char line[512];
                std::snprintf(line, sizeof(line),
                    "KMS state vsync=%u time_us=%llu scene=%llu instrument=%llu alert=%llu "
                    "scene_flips=%llu missed=%llu instrument_flips=%llu alert_flips=%llu gui=%llu "
                    "record=%llu sample_us=%llu pose=%llu chart_pose=%llu views=%u complete=%u visible=%u\n",
                    event.sequence, static_cast<unsigned long long>(lastDisplay),
                    static_cast<unsigned long long>(producers[0].displayed),
                    static_cast<unsigned long long>(producers[1].displayed),
                    static_cast<unsigned long long>(producers[2].displayed),
                    static_cast<unsigned long long>(producers[0].flips), static_cast<unsigned long long>(sceneMissed),
                    static_cast<unsigned long long>(producers[1].flips),
                    static_cast<unsigned long long>(producers[2].flips),
                    static_cast<unsigned long long>(producers[gui].flips),
                    static_cast<unsigned long long>(evidence.record), static_cast<unsigned long long>(evidence.sampleUs),
                    static_cast<unsigned long long>(evidence.pose), static_cast<unsigned long long>(evidence.chartPose),
                    evidence.views, evidence.complete, visible);
                log.post(line);
                nextReport = lastDisplay + 500'000;
            }
        }

    public:
        //! Close any unclaimed exports before the DRM allocation owner is destroyed.
        ~Supervisor()
        {
            if (scenePreparation.valid())
            {
                auto offer = scenePreparation.get();
                closeOffer(offer);
            }
        }

        //! Take over the fixed panel only after simultaneous hardware plane validation.
        bool start(int drm, int recovery, bool testOnly, int pulse, bool withGui)
        {
            heartbeat = pulse;
            control = recovery;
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
                const auto format = role ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888;
                source.fallback = output.allocate(bounds[role], format, true);
                if (!source.fallback.framebuffer) return false;
                rocky_panel::drawUnavailable(source.fallback.mapping, bounds[role].width, bounds[role].height,
                    source.fallback.pitch, static_cast<Role>(role), bounds[unsigned(Role::Instrument)].height);
                rectangles[layerIndex[role]] = bounds[role];
                framebuffers[layerIndex[role]] = source.fallback.framebuffer;
                if (testOnly || role == 0) continue;
                const unsigned count = role == gui ? transparentGui + 1 : 2;
                for (unsigned slot = 0; slot < count; ++slot)
                {
                    auto& buffer = source.buffers[slot];
                    buffer = output.allocate(bounds[role], format, true);
                    if (!buffer.framebuffer) return false;
                }
            }
            if (!output.start(rectangles, framebuffers, testOnly))
            {
                std::fprintf(stderr, "No simultaneous hardware plane assignment for the selected panel (errno=%d)\n",
                    errno);
                return false;
            }
            if (!testOnly)
            {
                const auto* chart = std::getenv("ROCKY_STARTUP_CHART");
                const auto* config = std::getenv("ROCKY_STARTUP_CHART_CONFIG");
                const auto* workload = std::getenv("ROCKY_STARTUP_CHART_WORKLOAD");
                if (chart && config && workload)
                {
                    try
                    {
                        chartPreparation = std::async(std::launch::async, rocky_supervisor::loadStartupChart,
                            std::ref(output), bounds[0], bounds[unsigned(Role::Instrument)].height,
                            chart, config, workload);
                    }
                    catch (const std::exception&)
                    {
                        log.post("KMS startup_chart state=rejected\n");
                    }
                }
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
                if (!stopping)
                {
                    finishChartPreparation();
                    installSessions();
                    if (!requestRestarts()) return false;
                }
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
                std::array<pollfd, roleCount + 2> pollset{};
                pollset.front() = {output.descriptor(), POLLIN, 0};
                auto descriptor = pollset.begin() + 1;
                for (const auto& producer : producers)
                    *descriptor++ = {stopping ? -1 : producer.socket, POLLIN, 0};
                pollset.back() = {stopping ? -1 : control, POLLIN, 0};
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
                for (auto ready = pollset.cbegin() + 1; !stopping && ready != pollset.cend() - 1; ++ready)
                {
                    const auto role = static_cast<unsigned>(ready - pollset.cbegin() - 1);
                    const auto flags = ready->revents;
                    if (producers[role].socket < 0) continue;
                    if (flags & (POLLERR | POLLHUP | POLLNVAL)) disconnect(role, "hangup", nowUs());
                    else if (flags & POLLIN) receive(role, nowUs());
                }
                if (pollset.back().revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
                if ((pollset.back().revents & POLLIN) && !attach())
                {
                    std::fprintf(stderr, "Invalid panel recovery handoff\n");
                    return false;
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
    const bool withGui = testOnly ? probeGui : std::getenv("ROCKY_PANEL_GUI") != nullptr;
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
    const int recovery = testOnly ? -1 : takeDescriptor("ROCKY_RECOVERY_FD", true);
    if (!testOnly && (recovery < 0 || recovery == drm))
    {
        std::fprintf(stderr, "Invalid launcher channel in ROCKY_RECOVERY_FD\n");
        return 2;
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
        if (flags < 0 || fcntl(heartbeat, F_SETFL, flags | O_NONBLOCK) < 0 || heartbeat == drm || heartbeat == recovery)
        {
            std::fprintf(stderr, "Invalid heartbeat pipe in ROCKY_HEARTBEAT_FD\n");
            return 2;
        }
    }
    Supervisor supervisor;
    const bool ready = supervisor.start(drm, recovery, testOnly, heartbeat, withGui);
    close(drm);
    if (!ready) return 1;
    return testOnly || supervisor.run() ? 0 : 1;
}
