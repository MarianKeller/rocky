#pragma once

#include "AirspaceWalls.h"
#include <rocky/CartographyCache.h>
#include <rocky/RasterPools.h>
#include <rocky/TerrainGrid.h>
#include <rocky/vsg/terrain/TerrainNode.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <fstream>
#include <stdexcept>
#include <sstream>
#include <vsg/vk/Device.h>
#include <vsg/vk/MemoryBufferPools.h>
#ifdef __linux__
#include <sys/resource.h>
#endif

namespace rocky_replay
{
    //! Derive velocity from measured aircraft positions only. Rebase at jumps, long gaps and discontinuities.
    struct Motion
    {
        using Clock = std::chrono::steady_clock;
        Clock::time_point previous{};
        vsg::dvec3 last{}, velocity{};
        bool enabled = false;
        std::uint64_t fixes = 0, moving = 0, jumps = 0;

        //! Run on the update thread, before record. Never use view yaw, pitch or pan to derive velocity.
        void follow(rocky::TerrainSettings& terrain, vsg::dvec3 world, Clock::time_point now, double unitsPerMetre = 1.0)
        {
            if (!enabled) return;
            ++fixes;
            const auto dt = std::chrono::duration<double>(now - previous).count();
            const auto displacement = world - last;
            if (previous == Clock::time_point{} || !(dt > 0.0 && dt < 1.0) ||
                vsg::dot(displacement, displacement) > 250.0 * 250.0 * dt * dt * unitsPerMetre * unitsPerMetre)
            {
                if (previous != Clock::time_point{}) ++jumps;
                velocity = {};
                previous = now;
                last = world;
            }
            else if (dt >= 0.1)
            {
                velocity = displacement * (1.0 / dt);
                previous = now;
                last = world;
            }
            terrain.prediction = rocky::TerrainPrediction::create(world, velocity, 8.0, unitsPerMetre);
            if (terrain.prediction && vsg::dot(velocity, velocity) > 1e-6) ++moving;
        }

        //! Distinguish active velocity forecasts from the stationary 360-degree neighborhood.
        nlohmann::json report() const
        {
            return {{"fixes", fixes}, {"nonzero_forecasts", moving}, {"motion_resets", jumps}};
        }
    };

    //! An unused cache has no measured rate. Keep raw counters for pooling results without averaging percentages.
    inline nlohmann::json hitRate(std::uint64_t hits, std::uint64_t misses)
    {
        if (hits == 0 && misses == 0) return nullptr;
        return static_cast<double>(hits) / (static_cast<double>(hits) + static_cast<double>(misses));
    }

    //! Snapshot on the application thread after record has completed, never on a frame deadline.
    inline nlohmann::json terrainReport(const rocky::TerrainNode& node)
    {
        const auto s = node.cacheStats();
        const auto& t = s.terrain;
        return {
            {"tiles", node.stats().numResidentTiles}, {"retired_tiles", t.retiredTiles},
            {"first_use_hits", t.firstUseHits}, {"first_use_misses", t.firstUseMisses},
            {"first_use_rate", hitRate(t.firstUseHits, t.firstUseMisses)},
            {"predicted_quads", t.predictedQuads}, {"deferred_quad_requests", t.deferredQuads},
            {"prefetched_first_use_hits", t.usefulPrefetches},
            {"geometry", {
                {"hits", s.geometryHits}, {"misses", s.geometryMisses},
                {"hit_rate", hitRate(s.geometryHits, s.geometryMisses)}, {"evictions", s.geometryEvictions},
                {"creations", s.creations}, {"retained_payload_bytes", s.retainedBytes},
                {"sum_of_profile_peak_payload_bytes", s.sumOfProfilePeaks},
                {"build_ns", s.preparationNanoseconds}, {"max_build_ns", s.maxPreparationNanoseconds}
            }}
        };
    }

    //! Sample VSG allocator counters. Buffer suballocations occupy the same memory, so never sum these columns.
    inline nlohmann::json poolReport(vsg::ref_ptr<vsg::MemoryBufferPools> pool)
    {
        if (!pool) return nullptr;
        return {
            {"device_memory_reserved_bytes", pool->computeMemoryTotalReserved()},
            {"device_memory_available_bytes", pool->computeMemoryTotalAvailable()},
            {"buffer_reserved_bytes", pool->computeBufferTotalReserved()},
            {"buffer_available_bytes", pool->computeBufferTotalAvailable()}
        };
    }

    //! Report one device and staging pool per replay, across all views. These are end samples, not peaks.
    inline nlohmann::json deviceReport(vsg::ref_ptr<vsg::Device> device)
    {
        if (!device) return nullptr;
        return {
            {"device", poolReport(device->deviceMemoryBufferPools.ref_ptr())},
            {"staging", poolReport(device->stagingMemoryBufferPools.ref_ptr())}
        };
    }

    //! Write a separate post-run report. Count shared DEM/cartography once, independent of the number of views.
    inline void report(const std::string& path, const std::string& policy, const rocky::TerrainNode& terrain,
        const rocky::TerrainNode* chart, const std::shared_ptr<rocky::CartographyCache>& cartography,
        const rocky::TerrainGridCache::Ptr& cache, const AirspaceGeometryStats& airspace, const nlohmann::json& extra)
    {
        if (path.empty()) return;
        nlohmann::json out{
            {"schema", "rocky-cache-1"}, {"policy", policy}, {"terrain", terrainReport(terrain)},
            {"airspace", {{"meshes", airspace.meshes}, {"retained_payload_bytes", airspace.retainedBytes},
                {"build_ns", airspace.preparationNanoseconds}}}
        };
        if (extra.is_object()) out.update(extra);
        if (rocky::RasterPools::active())
        {
            const auto stats = rocky::RasterPools::report();
            auto& report = out["raster_pools"];
            report["reserved_bytes"] = stats.reservedBytes;
            report["unsupported"] = stats.unsupported;
            report["decode_failures"] = stats.decodeFailures;
            for (const auto& p : stats.pools)
            {
                // LIFO allocation first touches one new slot only when live occupancy reaches a new peak.
                report["classes"][p.name] = {
                    {"payload_bytes", p.payloadBytes}, {"stride_bytes", p.stride}, {"slots", p.slots},
                    {"live", p.live}, {"peak", p.peak}, {"acquired", p.acquired}, {"reused", p.acquired - p.peak},
                    {"exhausted", p.exhausted}, {"invalid_releases", p.invalidReleases}
                };
            }
        }
        if (chart) out["chart"] = terrainReport(*chart);
        if (cache)
        {
            const auto d = cache->stats();
            out["dem"] = {
                {"budget_bytes", d.budgetBytes}, {"reserved_bytes", d.reservedBytes},
                {"resident_bytes", d.residentBytes}, {"peak_resident_bytes", d.peakResidentBytes},
                {"metadata_bytes", d.metadataBytes}, {"generations", d.generations},
                {"loaded_blocks", d.loadedBlocks}, {"reused_blocks", d.reusedBlocks}, {"evictions", d.evictedBlocks},
                {"resident_hits", d.residentHits}, {"mapped_misses", d.mappedMisses},
                {"selector_hit_rate", hitRate(d.residentHits, d.mappedMisses)},
                {"prefetch_hits", d.prefetchHits}, {"prefetch_misses", d.prefetchMisses},
                {"staged", d.stagedWindows}, {"promoted", d.promotedWindows}, {"discarded", d.discardedWindows},
                {"deferred", d.deferredPrefetches}, {"build_ns", d.preparationNanoseconds},
                {"max_build_ns", d.maxPreparationNanoseconds}
            };
        }
        if (cartography)
        {
            const auto c = cartography->stats();
            out["cartography"] = {
                {"budget_bytes", c.budget}, {"charged_bytes", c.bytes}, {"peak_charged_bytes", c.peakBytes},
                {"tiles", c.tiles}, {"foreground_hits", c.foregroundHits}, {"foreground_misses", c.foregroundMisses},
                {"hit_rate", hitRate(c.foregroundHits, c.foregroundMisses)}, {"prefetched", c.prefetched},
                {"promotions", c.prefetchHits}, {"speculative_hits", c.speculativeHits},
                {"speculative_misses", c.speculativeMisses}, {"evictions", c.evictions}, {"rejected", c.rejected},
                {"builds", c.preparations}, {"build_ns", c.preparationNanoseconds},
                {"max_build_ns", c.maxPreparationNanoseconds}
            };
        }
#ifdef __linux__
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) == 0) out["process_peak_rss_kib"] = usage.ru_maxrss;
        std::ifstream status("/proc/self/status");
        std::string line;
        while (std::getline(status, line))
        {
            std::istringstream input(line);
            std::string key, unit;
            std::uint64_t kib = 0;
            if (input >> key >> kib >> unit && unit == "kB" && (key == "VmRSS:" || key == "RssAnon:" ||
                key == "RssShmem:" || key == "RssFile:" || key == "VmSwap:"))
                out["process_end_kib"][key.substr(0, key.size() - 1)] = kib;
        }
#endif
        std::ofstream file(path);
        file << out.dump(2) << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write cache telemetry");
    }
}
