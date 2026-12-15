// Dedicated single-panel output for the Radxa demo's FIFO WSI worker.
#pragma once

#include "PanelTrace.h"
#include "supervisor/SceneClient.h"
#include <ReplayLog.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <algorithm>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <memory>

namespace rocky_panel
{
    //! Require an explicit selection on the dedicated display. Never affect ordinary X11 windows.
    inline bool directRequested()
    {
        const auto* value = std::getenv("ROCKY_PANEL_DMABUF");
        return std::getenv("ROCKY_PANEL_FD") && value && std::strcmp(value, "1") == 0;
    }

    constexpr unsigned copyBuffers = 3;
    constexpr unsigned maxBuffers = 4;

    //! The latched image stays pinned. Add one queued image when throughput takes priority over latency.
    inline unsigned directImageCount()
    {
        const auto* latency = std::getenv("ROCKY_PRESENT_LOW_LATENCY");
        return latency && std::strcmp(latency, "1") == 0 ? 3u : maxBuffers;
    }

    // One FIFO writer. Either import the whole ring into Vulkan or use three CPU copy buffers.
    class Scanout
    {
        struct Buffer
        {
            void* data = MAP_FAILED;
            size_t size = 0;
            uint32_t fb = 0, handle = 0;
        };
        PanelTrace timeline;
        bool auditTerrain = false;
        std::unique_ptr<SceneClient> client;
        using Capture = void (*)(SceneEvidence*) noexcept;
        Capture capture = nullptr;
        Buffer buffers[maxBuffers];
        unsigned count = copyBuffers;
        int fd = -1;
        drmModeModeInfo mode{};
        uint32_t connector = 0, crtc = 0;
        unsigned next = 0, frames = 0, missed = 0, previous = 0;
        bool started = false, pending = false, direct = false;
        std::unique_ptr<rocky_benchmark::ReplayLog> trace;
        using Clock = std::chrono::steady_clock;

        //! Accept only a single connected panel and a compatible controller on an exclusively owned DRM device.
        bool selectPanel(unsigned width, unsigned height)
        {
            std::unique_ptr<drmModeRes, decltype(&drmModeFreeResources)> res(drmModeGetResources(fd), drmModeFreeResources);
            if (!res) return false;
            for (int i = 0; i < res->count_connectors; ++i)
            {
                std::unique_ptr<drmModeConnector, decltype(&drmModeFreeConnector)> output(
                    drmModeGetConnector(fd, res->connectors[i]), drmModeFreeConnector);
                if (!output) return false;
                if (output->connection != DRM_MODE_CONNECTED || output->connector_type == DRM_MODE_CONNECTOR_WRITEBACK)
                    continue;
                if (connector || output->connector_type != DRM_MODE_CONNECTOR_HDMIA) return false;
                connector = output->connector_id;
                for (int j = 0; j < output->count_modes; ++j)
                {
                    const auto& candidate = output->modes[j];
                    if (candidate.hdisplay == width && candidate.vdisplay == height &&
                        !(candidate.flags & DRM_MODE_FLAG_INTERLACE) &&
                        (!mode.clock || (candidate.type & DRM_MODE_TYPE_PREFERRED)))
                        mode = candidate;
                }
                for (int j = 0; j < output->count_encoders; ++j)
                {
                    std::unique_ptr<drmModeEncoder, decltype(&drmModeFreeEncoder)> encoder(
                        drmModeGetEncoder(fd, output->encoders[j]), drmModeFreeEncoder);
                    if (!encoder) return false;
                    if (encoder->encoder_id == output->encoder_id && encoder->crtc_id)
                    {
                        crtc = encoder->crtc_id;
                        break;
                    }
                    for (int k = 0; !crtc && k < res->count_crtcs && k < 32; ++k)
                        if (encoder->possible_crtcs & (1u << k)) crtc = res->crtcs[k];
                }
            }
            return connector && crtc && mode.clock;
        }

        //! Require packed XRGB rows for the existing parallel copy. The DRM file owns all GEM handles.
        bool allocate(Buffer& buffer)
        {
            drm_mode_create_dumb request{};
            request.width = mode.hdisplay;
            request.height = mode.vdisplay;
            request.bpp = 32;
            if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &request) != 0 ||
                request.pitch != request.width * 4 || request.size < size_t(request.pitch) * request.height)
                return false;
            uint32_t handles[4]{request.handle}, pitches[4]{request.pitch}, offsets[4]{};
            if (drmModeAddFB2(fd, request.width, request.height, DRM_FORMAT_XRGB8888,
                              handles, pitches, offsets, &buffer.fb, 0) != 0)
                return false;
            buffer.handle = request.handle;
            buffer.size = request.size;
            if (direct) return true;
            drm_mode_map_dumb mapping{};
            mapping.handle = request.handle;
            if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mapping) != 0) return false;
            buffer.data = mmap(nullptr, buffer.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mapping.offset);
            return buffer.data != MAP_FAILED;
        }

        //! libdrm dispatches this on the presenting thread. Sequence numbers count physical vblanks.
        static void flipped(int, unsigned sequence, unsigned seconds, unsigned micros, void* context)
        {
            auto& self = *static_cast<Scanout*>(context);
            self.timeline.complete(sequence, seconds, micros);
            self.pending = false;
            const unsigned delta = sequence - self.previous;
            if (self.frames && delta > 1u) self.missed += delta - 1u;
            self.previous = sequence;
            ++self.frames;
            if (self.trace && self.frames % 300 == 0)
            {
                char message[128];
                std::snprintf(message, sizeof(message), "KMS flips=%u missed=%u sequence=%u\n",
                    self.frames, self.missed, sequence);
                self.trace->post(message);
            }
        }

        //! Wait only for our own page flip. Abort the swapchain on disconnect or a missing completion.
        bool retire()
        {
            const auto deadline = Clock::now() + std::chrono::milliseconds(500);
            drmEventContext context{};
            context.version = 2;
            context.page_flip_handler = flipped;
            while (pending)
            {
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
                if (ms <= 0) return false;
                pollfd event{fd, POLLIN, 0};
                const int result = poll(&event, 1, static_cast<int>(ms));
                if (result < 0 && errno == EINTR) continue;
                if (result <= 0 || !(event.revents & POLLIN) || drmHandleEvent(fd, &context) != 0) return false;
            }
            return true;
        }

    public:
        //! Bind the viewer's record to this image on the Vulkan queue thread, before FIFO handoff.
        void captureContent(RenderTimes& timing) const
        {
            if (capture) capture(&timing.evidence);
        }

        Scanout() = default;
        Scanout(const Scanout&) = delete;
        Scanout& operator=(const Scanout&) = delete;

        //! Tear down after the FIFO worker stops. Closing the DRM descriptor releases the dedicated display.
        ~Scanout()
        {
            // The copy ring can still have one pending flip when a bounded recording ends.
            if (pending && RenderTimes::enabled() && !retire())
                std::fprintf(stderr, "KMS trace incomplete at shutdown\n");
            for (auto& buffer : buffers)
                if (buffer.data != MAP_FAILED) munmap(buffer.data, buffer.size);
            if (fd >= 0) close(fd);
        }

        //! Take ownership of the launcher's dedicated descriptor once. Only one fixed-size swapchain per process.
        bool initialize(const char* descriptor, unsigned width, unsigned height, bool enableTrace, bool useDirect = false)
        {
            if (fd >= 0)
                return !direct && !useDirect && width == mode.hdisplay && height == mode.vdisplay &&
                    buffers[copyBuffers - 1].data != MAP_FAILED;
            const char* transport = std::getenv("ROCKY_PANEL_TRANSPORT");
            // The supervisor always exports its complete fixed pool. In the shorter FIFO trial,
            // validate all four descriptors and import only the first three into this swapchain.
            static_assert(maxBuffers == sceneSlots, "Direct images must fit the supervised pool");
            if (transport && (std::strcmp(transport, "supervisor") || !useDirect ||
                directImageCount() > sceneSlots))
            {
                std::fprintf(stderr, "Supervised presentation requires a supported direct image count\n");
                return false;
            }
            if (!timeline.start(transport != nullptr)) return false;
            if (enableTrace && !transport) trace = std::make_unique<rocky_benchmark::ReplayLog>();
            direct = useDirect;
            count = direct ? directImageCount() : copyBuffers;
            // The launcher opens the primary node before Vulkan's own independent device probes.
            char* end = nullptr;
            errno = 0;
            const auto value = descriptor ? std::strtol(descriptor, &end, 10) : -1;
            if (errno || value < 3 || value > INT_MAX || !end || *end) return false;
            static std::atomic_flag claimed = ATOMIC_FLAG_INIT;
            if (claimed.test_and_set())
            {
                std::fprintf(stderr, "KMS only supports one swapchain per process\n");
                return false;
            }
            fd = static_cast<int>(value);
            if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) return false;
            if (transport)
            {
                const auto* audit = std::getenv("ROCKY_TERRAIN_AUDIT");
                auditTerrain = audit && !std::strcmp(audit, "1") && width == 1200 && height == 1920;
                capture = reinterpret_cast<Capture>(dlsym(RTLD_DEFAULT, "rocky_panel_capture_v1"));
                if (!capture)
                {
                    std::fprintf(stderr, "Supervised presentation requires scene evidence from the benchmark\n");
                    return false;
                }
                client = std::make_unique<SceneClient>();
                if (!client->connectPool(fd, width, height))
                {
                    std::fprintf(stderr, "Cannot validate the supervisor scene pool\n");
                    return false;
                }
                std::fprintf(stderr, "KMS supervised scene %ux%u buffers=%u\n", width, height, count);
                return true;
            }
            if (drmIsMaster(fd) != 1)
            {
                std::fprintf(stderr, "KMS needs DRM master (fd=%d errno=%d)\n", fd, errno);
                return false;
            }
            if (!selectPanel(width, height))
            {
                std::fprintf(stderr, "KMS needs one HDMI panel at %ux%u (connector=%u crtc=%u)\n",
                             width, height, connector, crtc);
                return false;
            }
            for (unsigned i = 0; i < count; ++i)
            {
                if (!allocate(buffers[i]))
                {
                    std::fprintf(stderr, "KMS framebuffer allocation failed (errno=%d)\n", errno);
                    return false;
                }
            }
            std::fprintf(stderr, "KMS panel %ux%u crtc=%u buffers=%u path=%s\n",
                         width, height, crtc, count, direct ? "direct" : "copy");
            return true;
        }

        //! Export one linear panel allocation. The caller owns the returned descriptor until Vulkan imports it.
        int exportBuffer(unsigned index, size_t& bytes) const
        {
            if (!direct || index >= count) return -1;
            if (client) return client->exportBuffer(index, bytes);
            const auto& buffer = buffers[index];
            bytes = buffer.size;
            int dma = -1;
            return drmPrimeHandleToFD(fd, buffer.handle, DRM_CLOEXEC | DRM_RDWR, &dma) == 0 ? dma : -1;
        }

        //! Bench-only read after the scene has latched and before this FIFO worker can release the slot.
        //! Count surviving terrain tags in the upper half of the 1200 x 1920 XRGB scene, before Qt planes.
        TerrainAudit readTerrain(unsigned slot) const
        {
            TerrainAudit result;
            result.status = -1;
            size_t bytes = 0;
            const int dma = client->exportBuffer(slot, bytes);
            if (dma < 0) return result;
            constexpr unsigned width = 1200, height = 960;
            constexpr size_t length = width * height * 4;
            void* address = bytes == length * 2 ? mmap(nullptr, length, PROT_READ, MAP_SHARED, dma, 0) : MAP_FAILED;
            if (address != MAP_FAILED)
            {
                // Both synchronization calls may be interrupted. A failed read cannot establish coverage.
                const auto sync = [dma](uint64_t flags) {
                    dma_buf_sync request{flags | DMA_BUF_SYNC_READ};
                    int rc;
                    do rc = ioctl(dma, DMA_BUF_IOCTL_SYNC, &request); while (rc < 0 && errno == EINTR);
                    return rc == 0;
                };
                if (sync(DMA_BUF_SYNC_START))
                {
                    const auto* pixels = static_cast<const uint32_t*>(address);
                    for (unsigned y = 0; y < height; ++y)
                    {
                        // Copy sequentially from the uncached allocation. Overlay alpha can collide
                        // with a tag, so require a whole BGRA8 signature (UNORM or sRGB).
                        alignas(64) uint32_t line[width];
                        std::memcpy(line, pixels + y * width, sizeof(line));
                        for (unsigned x = 0; x < width; ++x)
                        {
                            const auto p = line[x];
                            result.direct += p == 0xcb406030 || p == 0xcb89a578;
                            result.inherited += p == 0x7f704060 || p == 0x7fb189a5;
                            if (p != 0x35303040 && p != 0x35787889 && p != 0x35606070 && p != 0x35a5a5b1)
                                continue;
                            ++result.unknown;
                            result.minX = std::min(result.minX, x);
                            result.minY = std::min(result.minY, y);
                            result.maxX = std::max(result.maxX, x);
                            result.maxY = std::max(result.maxY, y);
                        }
                    }
                    if (sync(DMA_BUF_SYNC_END) && (result.direct || result.inherited || result.unknown))
                        result.status = 1;
                }
                munmap(address, length);
            }
            close(dma);
            return result;
        }

        //! After GPU completion, wait for the replacement to latch before releasing the previous Vulkan image.
        bool presentDirect(unsigned index, const RenderTimes& timing)
        {
            if (!direct || index >= count || pending) return false;
            if (client)
            {
                if (!RenderTimes::enabled()) return client->present(fd, index, timing.evidence);
                Message receipt;
                const auto sent = RenderTimes::now();
                if (!client->present(fd, index, timing.evidence, &receipt)) return false;
                timeline.supervised(timing, index, sent, receipt.sequence, receipt.timeUs, receipt.vblank,
                    receipt.kind == Kind::Hidden);
                if (auditTerrain && receipt.kind != Kind::Hidden && receipt.sequence % 60 == 0)
                    timeline.audit(readTerrain(index));
                return true;
            }
            next = index;
            return present(timing) && retire();
        }

        //! Return the sole writable buffer. Its predecessor remains immutable until flip completion.
        void* writable() const { return buffers[next].data; }

        //! The caller must join both copy workers before submitting. Never reuse a buffer on a failed flip.
        bool present(const RenderTimes& timing)
        {
            const auto prepared = RenderTimes::enabled() ? RenderTimes::now() : 0;
            if (!retire())
            {
                std::fprintf(stderr, "KMS flip did not complete\n");
                return false;
            }
            if (!started)
            {
                if (drmModeSetCrtc(fd, crtc, buffers[next].fb, 0, 0, &connector, 1, &mode) != 0)
                {
                    std::perror("KMS set mode");
                    return false;
                }
                started = true;
            }
            else
            {
                timeline.submit(timing, next, prepared);
                if (drmModePageFlip(fd, crtc, buffers[next].fb, DRM_MODE_PAGE_FLIP_EVENT, this) != 0)
                {
                    std::perror("KMS page flip");
                    return false;
                }
                timeline.accepted();
                pending = true;
            }
            if (!direct) next = (next + 1) % copyBuffers;
            return true;
        }
    };
}
