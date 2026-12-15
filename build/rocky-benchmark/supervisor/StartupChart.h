// Fixed-format startup chart loading for the native portrait display bench.
#pragma once

#include "AtomicOutput.h"
#include "OverlayFallback.h"
#include "../../../src/apps/rocky_benchmark/ChartAtlasChecksum.h"

#include <sys/stat.h>

namespace rocky_supervisor
{
    constexpr uint32_t startupWidth = 1200, startupHeight = 960;
    constexpr size_t startupHeaderBytes = 40, startupRowBytes = startupWidth * sizeof(uint32_t);
    constexpr size_t startupPayloadBytes = startupRowBytes * startupHeight;

    //! Read only a regular local artifact of bounded size. An incomplete read never yields usable pixels.
    inline std::vector<uint8_t> readStartupFile(const char* path, size_t maxBytes, size_t minBytes = 1)
    {
        std::vector<uint8_t> bytes(maxBytes);
        const int file = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (file < 0) return {};
        struct stat info{};
        if (fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0 &&
            uint64_t(info.st_size) >= minBytes && uint64_t(info.st_size) <= maxBytes)
        {
            bytes.resize(static_cast<size_t>(info.st_size));
            size_t offset = 0;
            while (offset < bytes.size())
            {
                const auto amount = read(file, bytes.data() + offset, bytes.size() - offset);
                if (amount < 0 && errno == EINTR) continue;
                if (amount <= 0) break;
                offset += static_cast<size_t>(amount);
            }
            uint8_t extra = 0;
            if (offset != bytes.size() || read(file, &extra, 1) != 0) bytes.clear();
        }
        else bytes.clear();
        close(file);
        return bytes;
    }

    //! Decode an unsigned field without assuming host byte order or alignment.
    inline uint64_t startupField(const uint8_t* bytes, unsigned count)
    {
        uint64_t result = 0;
        for (unsigned i = 0; i < count; ++i)
            result |= uint64_t(bytes[i]) << (8 * i);
        return result;
    }

    //! Validate the exact raster layout, checksum, chart config and workload before exposing any pixels.
    inline std::vector<uint8_t> readStartupChart(const char* path, const char* configPath, const char* workloadPath)
    {
        constexpr auto fileBytes = startupHeaderBytes + startupPayloadBytes;
        auto file = readStartupFile(path, fileBytes, fileBytes);
        if (file.empty() || std::memcmp(file.data(), "RKYCHRT1", 8) ||
            startupField(file.data() + 8, 4) != startupWidth || startupField(file.data() + 12, 4) != startupHeight)
            return {};
        const auto* payload = file.data() + startupHeaderBytes;
        if (startupField(file.data() + 16, 8) != chartAtlasChecksum(payload, startupPayloadBytes))
            return {};
        const auto config = readStartupFile(configPath, 2 * 1024 * 1024);
        const auto workload = readStartupFile(workloadPath, 65536);
        if (config.empty() || workload.empty() ||
            startupField(file.data() + 24, 8) != chartAtlasChecksum(config.data(), config.size()) ||
            startupField(file.data() + 32, 8) != chartAtlasChecksum(workload.data(), workload.size()))
            return {};
        return file;
    }

    //! Read and prepare the startup-only chart in a private buffer, away from the KMS dispatch thread.
    inline ScanoutBuffer loadStartupChart(AtomicOutput& output, const Rect& scene, uint32_t instrumentHeight,
        const char* path, const char* configPath, const char* workloadPath)
    {
        const auto chart = readStartupChart(path, configPath, workloadPath);
        if (chart.empty() || scene.width != startupWidth || scene.height != 2 * startupHeight)
            return {};
        auto buffer = output.allocate(scene, DRM_FORMAT_XRGB8888, true);
        if (!buffer.framebuffer) return {};
        auto* const pixels = static_cast<uint32_t*>(buffer.mapping);
        const auto stride = buffer.pitch / sizeof(uint32_t);
        rocky_panel::drawSceneFailure(pixels, scene.width, startupHeight, stride, instrumentHeight);
        auto* destination = static_cast<uint8_t*>(buffer.mapping) + startupHeight * buffer.pitch;
        const auto* payload = chart.data() + startupHeaderBytes;
        for (uint32_t y = 0; y < startupHeight; ++y)
            std::memcpy(destination + y * buffer.pitch, payload + y * startupRowBytes, startupRowBytes);
        return buffer;
    }
}
