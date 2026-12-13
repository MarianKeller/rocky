// Atomic KMS output for the fixed-size RK3588 display bench.
#pragma once

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace rocky_supervisor
{
    struct Rect
    {
        int32_t x = 0, y = 0;
        uint32_t width = 0, height = 0;
    };

    //! Allocations belong to one DRM file and outlive every KMS commit that references them.
    struct ScanoutBuffer
    {
        uint32_t handle = 0, framebuffer = 0, pitch = 0;
        size_t bytes = 0;
        void* mapping = MAP_FAILED;
    };

    //! Monotonic time and the controller's vblank sequence from a completed commit.
    struct Flip
    {
        uint64_t timeNs = 0;
        uint32_t sequence = 0;
    };

    class AtomicOutput
    {
        struct Property
        {
            uint32_t id = 0;
            uint64_t value = 0, min = 0, max = 0;
            bool fixed = true;
        };

        struct Plane
        {
            uint32_t id = 0, currentCrtc = 0;
            uint32_t crtc = 0, fb = 0;
            std::array<uint32_t, 4> source{}, destination{};
            Property z, alpha, blend;
            uint64_t type = 0;
            bool xrgb = false, argb = false;
        };

        struct Layer
        {
            Plane plane;
            uint64_t z = 0;
            Rect rect;
        };

        using Request = std::unique_ptr<drmModeAtomicReq, decltype(&drmModeAtomicFree)>;
        int fd = -1;
        uint32_t crtc = 0, connector = 0, crtcIndex = 0;
        uint32_t routeProperty = 0, activeProperty = 0, modeProperty = 0, blob = 0;
        drmModeModeInfo mode{};
        std::vector<Plane> planes;
        std::vector<Layer> layers;
        std::vector<ScanoutBuffer> buffers;
        std::mutex allocationMutex;
        std::vector<uint32_t> activeIds;
        Flip event;
        bool modeset = false, pending = false;

        //! Read one named property with its current value and any configurable range.
        Property property(uint32_t object, uint32_t type, const char* name, const char* enumName = nullptr) const
        {
            std::unique_ptr<drmModeObjectProperties, decltype(&drmModeFreeObjectProperties)> list(
                drmModeObjectGetProperties(fd, object, type), drmModeFreeObjectProperties);
            if (!list) return {};
            for (uint32_t i = 0; i < list->count_props; ++i)
            {
                std::unique_ptr<drmModePropertyRes, decltype(&drmModeFreeProperty)> info(
                    drmModeGetProperty(fd, list->props[i]), drmModeFreeProperty);
                if (!info || std::strcmp(info->name, name) != 0) continue;
                Property result{info->prop_id, list->prop_values[i], 0, 0,
                    (info->flags & DRM_MODE_PROP_IMMUTABLE) != 0};
                if (enumName)
                {
                    if (!(info->flags & DRM_MODE_PROP_ENUM)) return {};
                    for (int j = 0; j < info->count_enums; ++j)
                    {
                        if (std::strcmp(info->enums[j].name, enumName) != 0) continue;
                        if (result.fixed && result.value != info->enums[j].value) return {};
                        result.value = info->enums[j].value;
                        return result;
                    }
                    return {};
                }
                if (info->count_values >= 2 && (info->flags & DRM_MODE_PROP_RANGE))
                {
                    result.min = info->values[0];
                    result.max = info->values[1];
                }
                else
                {
                    result.min = result.max = result.value;
                    result.fixed = true;
                }
                return result;
            }
            return {};
        }

        //! Choose the connected dedicated HDMI panel and its preferred mode at the requested size.
        bool findPanel(uint32_t width, uint32_t height)
        {
            std::unique_ptr<drmModeRes, decltype(&drmModeFreeResources)> list(
                drmModeGetResources(fd), drmModeFreeResources);
            if (!list) return false;
            for (int i = 0; i < list->count_connectors; ++i)
            {
                std::unique_ptr<drmModeConnector, decltype(&drmModeFreeConnector)> output(
                    drmModeGetConnector(fd, list->connectors[i]), drmModeFreeConnector);
                if (!output) return false;
                if (output->connection != DRM_MODE_CONNECTED || output->connector_type == DRM_MODE_CONNECTOR_WRITEBACK)
                    continue;
                if (connector || output->connector_type != DRM_MODE_CONNECTOR_HDMIA) return false;
                connector = output->connector_id;
                for (int candidate = 0; candidate < output->count_modes; ++candidate)
                {
                    const auto& timing = output->modes[candidate];
                    if (timing.hdisplay == width && timing.vdisplay == height &&
                        !(timing.flags & DRM_MODE_FLAG_INTERLACE) &&
                        (!mode.clock || (timing.type & DRM_MODE_TYPE_PREFERRED)))
                        mode = timing;
                }
                const auto route = property(connector, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID");
                routeProperty = route.id;
                uint32_t possible = 0;
                for (int j = 0; j < output->count_encoders; ++j)
                {
                    std::unique_ptr<drmModeEncoder, decltype(&drmModeFreeEncoder)> encoder(
                        drmModeGetEncoder(fd, output->encoders[j]), drmModeFreeEncoder);
                    if (!encoder) return false;
                    possible |= encoder->possible_crtcs;
                }
                for (int j = 0; j < list->count_crtcs && j < 32; ++j)
                {
                    if (!(possible & (1u << j))) continue;
                    if (!crtc || list->crtcs[j] == route.value)
                    {
                        crtc = list->crtcs[j];
                        crtcIndex = j;
                    }
                }
            }
            if (!connector || !crtc || !mode.clock || !routeProperty) return false;
            modeProperty = property(crtc, DRM_MODE_OBJECT_CRTC, "MODE_ID").id;
            activeProperty = property(crtc, DRM_MODE_OBJECT_CRTC, "ACTIVE").id;
            return modeProperty && activeProperty;
        }

        //! Cache plane property IDs once. Keep current assignments to disable inherited scanout on takeover.
        bool inspectPlanes()
        {
            std::unique_ptr<drmModePlaneRes, decltype(&drmModeFreePlaneResources)> list(
                drmModeGetPlaneResources(fd), drmModeFreePlaneResources);
            if (!list) return false;
            for (uint32_t i = 0; i < list->count_planes; ++i)
            {
                std::unique_ptr<drmModePlane, decltype(&drmModeFreePlane)> info(
                    drmModeGetPlane(fd, list->planes[i]), drmModeFreePlane);
                if (!info) return false;
                if (!(info->possible_crtcs & (1u << crtcIndex))) continue;
                Plane plane;
                plane.id = info->plane_id;
                plane.currentCrtc = info->crtc_id;
                const auto prop = [this, &plane](const char* name) {
                    return property(plane.id, DRM_MODE_OBJECT_PLANE, name);
                };
                plane.type = prop("type").value;
                plane.fb = prop("FB_ID").id;
                plane.crtc = prop("CRTC_ID").id;
                plane.source = { prop("SRC_X").id, prop("SRC_Y").id, prop("SRC_W").id, prop("SRC_H").id };
                plane.destination = { prop("CRTC_X").id, prop("CRTC_Y").id, prop("CRTC_W").id, prop("CRTC_H").id };
                plane.z = prop("zpos");
                plane.alpha = prop("alpha");
                plane.blend = property(plane.id, DRM_MODE_OBJECT_PLANE, "pixel blend mode", "Pre-multiplied");
                for (uint32_t j = 0; j < info->count_formats; ++j)
                {
                    plane.xrgb |= info->formats[j] == DRM_FORMAT_XRGB8888;
                    plane.argb |= info->formats[j] == DRM_FORMAT_ARGB8888;
                }
                planes.push_back(plane);
            }
            return !planes.empty();
        }

        //! Set plane source and destination independently. All prototype surfaces are unscaled and linear.
        static bool setLayer(drmModeAtomicReq* request, uint32_t crtcId, const Layer& layer, uint32_t fb)
        {
            const auto& plane = layer.plane;
            const auto add = [request, id = plane.id](uint32_t key, uint64_t value) {
                return key && drmModeAtomicAddProperty(request, id, key, value) >= 0;
            };
            if (!add(plane.fb, fb) || !add(plane.crtc, fb ? crtcId : 0)) return false;
            if (!fb) return true;
            const auto& rect = layer.rect;
            return add(plane.source[0], 0) && add(plane.source[1], 0) &&
                add(plane.source[2], uint64_t(rect.width) << 16) &&
                add(plane.source[3], uint64_t(rect.height) << 16) &&
                add(plane.destination[0], rect.x) && add(plane.destination[1], rect.y) &&
                add(plane.destination[2], rect.width) && add(plane.destination[3], rect.height) &&
                (plane.z.fixed || add(plane.z.id, layer.z)) &&
                (!plane.alpha.id || plane.alpha.fixed || add(plane.alpha.id, plane.alpha.max)) &&
                (!plane.blend.id || plane.blend.fixed || add(plane.blend.id, plane.blend.value));
        }

        //! Build a complete initial modeset request and explicitly detach pre-existing visible planes.
        Request initialRequest(const std::vector<uint32_t>& ids, bool enabled) const
        {
            Request request(drmModeAtomicAlloc(), drmModeAtomicFree);
            if (!request) return request;
            const auto add = [req = request.get()](uint32_t id, uint32_t key, uint64_t value) {
                return drmModeAtomicAddProperty(req, id, key, value) >= 0;
            };
            if (!add(connector, routeProperty, enabled ? crtc : 0) ||
                !add(crtc, modeProperty, enabled ? blob : 0) || !add(crtc, activeProperty, enabled ? 1 : 0))
            {
                request.reset();
                return request;
            }
            for (const auto& plane : planes)
            {
                auto selected = std::find_if(layers.begin(), layers.end(), [&](const Layer& layer) {
                    return layer.plane.id == plane.id;
                });
                if (enabled && selected != layers.end())
                {
                    if (!setLayer(request.get(), crtc, *selected, ids[selected - layers.begin()]))
                        request.reset();
                }
                else if (selected != layers.end() || plane.currentCrtc == crtc)
                {
                    if (!setLayer(request.get(), crtc, Layer{plane, 0, {}}, 0)) request.reset();
                }
                if (!request) break;
            }
            return request;
        }

        //! Use distinct, strictly increasing z positions and let KMS validate the combination.
        bool selectLayers(const std::vector<Rect>& rects, const std::vector<uint32_t>& ids, size_t index)
        {
            if (index == rects.size())
            {
                auto request = initialRequest(ids, true);
                return request &&
                    drmModeAtomicCommit(fd, request.get(), DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET,
                                        nullptr) == 0;
            }
            for (const auto& plane : planes)
            {
                if (plane.type != (index ? DRM_PLANE_TYPE_OVERLAY : DRM_PLANE_TYPE_PRIMARY) ||
                    !(index ? plane.argb && plane.blend.id : plane.xrgb) || !plane.z.id || !plane.fb || !plane.crtc ||
                    (plane.alpha.id && plane.alpha.fixed && plane.alpha.value != plane.alpha.max) ||
                    (plane.currentCrtc && plane.currentCrtc != crtc))
                    continue;
                if (std::any_of(layers.begin(), layers.end(), [&](const Layer& layer) {
                        return layer.plane.id == plane.id;
                    }))
                    continue;
                const auto z = plane.z.fixed ? plane.z.value :
                    std::max(plane.z.min, index ? layers.back().z + 1 : uint64_t(0));
                if ((index && z <= layers.back().z) || z > plane.z.max) continue;
                layers.push_back(Layer{plane, z, rects[index]});
                if (selectLayers(rects, ids, index + 1)) return true;
                layers.pop_back();
            }
            return false;
        }

        //! Mark the pending request complete only when this controller's page-flip event is read.
        static void pageFlip(int, unsigned sequence, unsigned seconds, unsigned micros, unsigned crtcId, void* data)
        {
            auto& output = *static_cast<AtomicOutput*>(data);
            if (crtcId && crtcId != output.crtc) return;
            output.event = {uint64_t(seconds) * 1'000'000'000 + uint64_t(micros) * 1000, sequence};
            output.pending = false;
        }

    public:
        AtomicOutput() = default;
        AtomicOutput(const AtomicOutput&) = delete;
        AtomicOutput& operator=(const AtomicOutput&) = delete;

        //! A live mode is disabled on normal exit. Close the DRM file before dropping userspace mappings.
        ~AtomicOutput()
        {
            if (fd < 0) return;
            if (modeset && !pending)
            {
                auto request = initialRequest({}, false);
                if (request) drmModeAtomicCommit(fd, request.get(), DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
            }
            if (blob) drmModeDestroyPropertyBlob(fd, blob);
            close(fd);
            for (auto& buffer : buffers)
                if (buffer.mapping != MAP_FAILED) munmap(buffer.mapping, buffer.bytes);
        }

        //! Duplicate the dedicated DRM master from the launcher and keep it out of independent producers.
        bool openPanel(int descriptor, uint32_t width, uint32_t height)
        {
            fd = fcntl(descriptor, F_DUPFD_CLOEXEC, 3);
            uint64_t monotonic = 0;
            return fd >= 0 && drmIsMaster(fd) == 1 &&
                drmGetCap(fd, DRM_CAP_TIMESTAMP_MONOTONIC, &monotonic) == 0 && monotonic &&
                drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) == 0 &&
                drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0 &&
                findPanel(width, height) && inspectPlanes() &&
                drmModeCreatePropertyBlob(fd, &mode, sizeof(mode), &blob) == 0;
        }

        //! Create an optional CPU mapping for one dumb buffer. Opaque scene and premultiplied planes use DRM fourccs.
        ScanoutBuffer allocate(Rect rect, uint32_t format, bool cpu)
        {
            ScanoutBuffer buffer;
            drm_mode_create_dumb request{};
            request.width = rect.width;
            request.height = rect.height;
            request.bpp = 32;
            if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &request) != 0) return {};
            buffer.handle = request.handle;
            const auto cleanup = [this, &buffer]() {
                if (buffer.framebuffer) drmModeRmFB(fd, buffer.framebuffer);
                drm_mode_destroy_dumb destroy{};
                destroy.handle = buffer.handle;
                drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
            };
            if (request.pitch < rect.width * 4 || request.size < uint64_t(request.pitch) * rect.height ||
                request.size > std::numeric_limits<size_t>::max())
            {
                cleanup();
                return {};
            }
            buffer.bytes = static_cast<size_t>(request.size);
            buffer.pitch = request.pitch;
            uint32_t handles[4]{request.handle}, pitches[4]{request.pitch}, offsets[4]{};
            if (drmModeAddFB2(fd, rect.width, rect.height, format, handles, pitches, offsets, &buffer.framebuffer, 0))
            {
                cleanup();
                return {};
            }
            if (cpu)
            {
                drm_mode_map_dumb mapping{};
                mapping.handle = request.handle;
                if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mapping) == 0)
                    buffer.mapping = mmap(nullptr, buffer.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mapping.offset);
                if (buffer.mapping == MAP_FAILED)
                {
                    cleanup();
                    return {};
                }
                std::memset(buffer.mapping, 0, buffer.bytes);
            }
            {
                std::lock_guard<std::mutex> lock(allocationMutex);
                buffers.push_back(buffer);
            }
            return buffer;
        }

        //! Retire a buffer after KMS releases it. Only the allocation worker calls this during scanout.
        bool release(ScanoutBuffer& buffer)
        {
            if (!buffer.handle) return true;
            if (buffer.framebuffer && drmModeRmFB(fd, buffer.framebuffer) != 0) return false;
            buffer.framebuffer = 0;
            if (buffer.mapping != MAP_FAILED) munmap(buffer.mapping, buffer.bytes);
            buffer.mapping = MAP_FAILED;
            drm_mode_destroy_dumb destroy{};
            destroy.handle = buffer.handle;
            const auto destroyed = drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy) == 0;
            std::lock_guard<std::mutex> lock(allocationMutex);
            const auto owned = std::find_if(buffers.begin(), buffers.end(), [&](const ScanoutBuffer& candidate) {
                return candidate.handle == buffer.handle;
            });
            if (owned != buffers.end())
            {
                if (destroyed) buffers.erase(owned);
                else *owned = buffer;
            }
            if (destroyed) buffer = {};
            return destroyed;
        }

        //! Export a write-capable DMA-BUF without exposing a modesetting file descriptor.
        int exportBuffer(const ScanoutBuffer& buffer) const
        {
            int dma = -1;
            return drmPrimeHandleToFD(fd, buffer.handle, DRM_CLOEXEC | DRM_RDWR, &dma) == 0 ? dma : -1;
        }

        //! Verify the complete physical composition before blanking or changing the active panel.
        bool start(const std::vector<Rect>& rects, const std::vector<uint32_t>& ids, bool testOnly)
        {
            if (rects.empty() || rects.size() != ids.size() || !selectLayers(rects, ids, 0)) return false;
            for (const auto& layer : layers)
                std::fprintf(stderr, "KMS plane=%u z=%llu rect=%d,%d %ux%u\n", layer.plane.id,
                    static_cast<unsigned long long>(layer.z), layer.rect.x, layer.rect.y,
                    layer.rect.width, layer.rect.height);
            if (testOnly) return true;
            auto request = initialRequest(ids, true);
            modeset = request && drmModeAtomicCommit(fd, request.get(), DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) == 0;
            if (modeset) activeIds = ids;
            return modeset;
        }

        //! Submit one coherent composition without waiting on the scanout or any producer fence.
        bool commit(const std::vector<uint32_t>& ids, bool forceEvent)
        {
            if (!modeset || pending || ids.size() != layers.size()) return false;
            Request request(drmModeAtomicAlloc(), drmModeAtomicFree);
            if (!request) return false;
            bool changes = false;
            for (size_t i = 0; i < layers.size(); ++i)
            {
                if (activeIds[i] == ids[i]) continue;
                if (!setLayer(request.get(), crtc, layers[i], ids[i])) return false;
                changes = true;
            }
            // Hidden scene frames need a hardware event to identify the fallback's lifetime.
            if (!changes && (!forceEvent || !setLayer(request.get(), crtc, layers.back(), ids.back())))
                return false;
            if (drmModeAtomicCommit(fd, request.get(), DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT, this))
                return false;
            activeIds = ids;
            pending = true;
            return true;
        }

        //! Dispatch the kernel event after poll reports readability.
        bool dispatch()
        {
            drmEventContext context{};
            context.version = 3;
            context.page_flip_handler2 = pageFlip;
            return drmHandleEvent(fd, &context) == 0;
        }

        //! Return the sole DRM event source for the supervisor loop.
        int descriptor() const { return fd; }

        //! Expose commit state for the caller's event deadline.
        bool waiting() const { return pending; }

        //! Report the progressive panel's measured-by-mode period for coalescing deadline calculations.
        uint64_t periodUs() const
        {
            return (uint64_t(mode.htotal) * mode.vtotal * 1000 + mode.clock / 2) / mode.clock;
        }

        //! Value is valid only after the pending request has retired.
        Flip lastFlip() const { return event; }
    };
}
