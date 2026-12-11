/**
 * rocky c++
 * MIT License
 */
#include "GlideInset.h"
#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <optional>
#include <thread>

namespace
{
    using Clock = std::chrono::steady_clock;
    constexpr double pi = 3.14159265358979323846;
    constexpr double mapRadius = 12000.0;
    constexpr double step = 50.0;
    constexpr unsigned bearings = 120;
    constexpr double spacing = 125.0;
    constexpr double levelBand = 25.0;
    constexpr unsigned reliefHalf = 104;
    constexpr unsigned reliefSide = 2 * reliefHalf + 1;
    constexpr ImU32 belowInk = IM_COL32(74, 194, 91, 255);
    constexpr ImU32 levelInk = IM_COL32(255, 221, 78, 255);
    constexpr ImU32 aboveInk = IM_COL32(255, 94, 88, 255);
    constexpr ImU32 labelInk = IM_COL32(240, 248, 243, 255);

    struct Fix
    {
        double lon, lat, height;
        rocky::TerrainGrid::Ptr resident, source;
    };

    struct ReliefSample
    {
        float elevation;
        std::uint8_t shade;
        bool striped;
    };

    struct Estimate
    {
        std::array<float, bearings> range{};
        std::array<ReliefSample, reliefSide * reliefSide> terrain;
        double lon, lat;
        double east, north;
        double reliefLon, reliefLat;
        unsigned clippedByCoverage = 0;
        unsigned generation = 0;
        long long timeMs = 0;
        Clock::time_point completed;
    };

    struct Disk
    {
        ImVec2 center;
        float radius;
    };

    //! Anchors the disk just above the bottom edge of the current framebuffer.
    Disk disk()
    {
        const auto size = ImGui::GetIO().DisplaySize;
        const float radius = std::min({ 178.0f, size.x * 0.23f, size.y * 0.22f });
        return { { size.x * 0.5f, size.y - radius - 18.0f }, radius };
    }

    //! Precomputes the hillshade ramp for one relative-height color.
    constexpr auto reliefRamp(ImU32 color)
    {
        std::array<ImU32, 256> ramp{};
        for (unsigned shade = 0; shade < ramp.size(); ++shade)
        {
            const auto channel = [color, shade](unsigned shift) { return ((color >> shift) & 255) * shade / 255; };
            ramp[shade] = IM_COL32(channel(IM_COL32_R_SHIFT), channel(IM_COL32_G_SHIFT),
                channel(IM_COL32_B_SHIFT), 255);
        }
        return ramp;
    }

    //! Classifies valid terrain against the current ellipsoidal aircraft height.
    ImU32 relief(const ReliefSample& sample, double aircraftHeight)
    {
        static constexpr auto below = reliefRamp(belowInk), level = reliefRamp(levelInk), above = reliefRamp(aboveInk);
        if (!std::isfinite(sample.elevation))
            return sample.striped ? IM_COL32(108, 91, 122, 255) : IM_COL32(58, 49, 75, 255);
        const auto relative = sample.elevation - aircraftHeight;
        return (relative > levelBand ? above : relative < -levelBand ? below : level)[sample.shade];
    }

    //! Samples a world-aligned relief lattice with an apron for motion between worker updates.
    void sampleRelief(Estimate& result, const rocky::TerrainGrid& grid, rocky::TerrainGrid::Bounds origin)
    {
        const double dx = spacing * result.east, dy = spacing * result.north;
        const auto centerX = std::llround((result.lon - origin.west) / dx);
        const auto centerY = std::llround((origin.north - result.lat) / dy);
        result.reliefLon = origin.west + centerX * dx;
        result.reliefLat = origin.north - centerY * dy;
        const auto left = centerX - reliefHalf, top = centerY - reliefHalf;
        std::array<float, reliefSide * reliefSide> heights;
        for (unsigned row = 0; row < reliefSide; ++row)
            for (unsigned col = 0; col < reliefSide; ++col)
                heights[row * reliefSide + col] = grid.sample(origin.west + (left + col) * dx,
                    origin.north - (top + row) * dy);

        for (unsigned row = 0; row < reliefSide; ++row)
            for (unsigned col = 0; col < reliefSide; ++col)
            {
                const auto k = row * reliefSide + col;
                const auto h = heights[k];
                const auto right = heights[k + (col + 1 < reliefSide)];
                const auto down = heights[k + (row + 1 < reliefSide ? reliefSide : 0)];
                const auto slopeX = std::isfinite(h) && std::isfinite(right) ? right - h : 0.0f;
                const auto slopeY = std::isfinite(h) && std::isfinite(down) ? down - h : 0.0f;
                const auto shade = std::uint8_t(std::clamp(218.0f - (slopeX - slopeY) * 0.65f, 145.0f, 255.0f));
                result.terrain[k] = {h, shade, ((left + col + top + row) & 3) < 2};
            }
    }

    //! Computes a terrain-screened demonstration envelope and a small relief map from a pinned DEM.
    std::shared_ptr<Estimate> estimate(const Fix& fix, double ratio, double clearance)
    {
        const auto start = Clock::now();
        auto result = std::make_shared<Estimate>();
        result->lon = fix.lon;
        result->lat = fix.lat;
        // Local east/north scale at the simulated position. Both the DEM and flight heights are ellipsoidal.
        const auto east = 1.0 / (111320.0 * std::cos(fix.lat * pi / 180.0));
        const auto north = 1.0 / 111170.0;
        result->east = east;
        result->north = north;
        auto grid = fix.source;
        if (fix.resident)
        {
            constexpr auto paddedRadius = (reliefHalf + 0.5) * spacing;
            const auto bounds = fix.resident->bounds();
            if (fix.lon - paddedRadius * east >= bounds.west && fix.lon + paddedRadius * east <= bounds.east &&
                fix.lat - paddedRadius * north >= bounds.south && fix.lat + paddedRadius * north <= bounds.north)
                grid = fix.resident;
        }
        std::array<double, bearings> x{}, y{};
        for (unsigned i = 0; i < bearings; ++i)
        {
            const auto theta = 2.0 * pi * i / bearings;
            x[i] = east * std::sin(theta);
            y[i] = north * std::cos(theta);
        }
        std::array<float, bearings> sector{};
        const double heightAtZero = fix.height - clearance;
        for (unsigned i = 0; i < bearings; ++i)
        {
            const auto j = (i + 1) % bearings;
            for (double d = step; d <= mapRadius; d += step)
            {
                const double previous = d - step;
                const auto lon = std::minmax({previous * x[i], previous * x[j], d * x[i], d * x[j]});
                const auto lat = std::minmax({previous * y[i], previous * y[j], d * y[i], d * y[j]});
                const auto bounds = grid->footprintExtrema(
                    {fix.lon + lon.first, fix.lat + lat.first, fix.lon + lon.second, fix.lat + lat.second});
                if (!bounds.complete())
                {
                    ++result->clippedByCoverage;
                    break;
                }
                if (double(bounds.maximum) > heightAtZero - d / ratio) break;
                sector[i] = float(d);
            }
        }
        // At each boundary use the shorter of the adjoining sectors so the display does not extend into a gap.
        for (unsigned i = 0; i < bearings; ++i)
            result->range[i] = std::min(sector[i], sector[(i + bearings - 1) % bearings]);
        sampleRelief(*result, *grid, fix.source->bounds());
        result->completed = Clock::now();
        result->timeMs = std::chrono::duration_cast<std::chrono::milliseconds>(result->completed - start).count();
        return result;
    }

    //! Composites altitude-relative relief with subpixel motion and shared vertices across each row.
    void drawRelief(ImDrawList& draw, Disk d, const Estimate& frame, ImVec2 origin, double height)
    {
        const float radius = d.radius - 2.0f;
        const float unit = float(spacing / mapRadius) * radius;
        const float left = origin.x - d.center.x - reliefHalf * unit;
        const float top = origin.y - d.center.y - reliefHalf * unit;
        const float rr = radius * radius;
        const auto white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        constexpr int last = reliefSide - 1;
        for (int row = 0; row < last; ++row)
        {
            const float y = top + row * unit;
            const float nearest = std::max({0.0f, y, -(y + unit)});
            if (nearest >= radius) continue;
            const float limit = std::sqrt(rr - nearest * nearest);
            const auto first = std::clamp(int(std::floor((-limit - left) / unit)), 0, last);
            const auto end = std::clamp(int(std::ceil((limit - left) / unit)), 0, last);
            if (first >= end) continue;

            const auto count = end - first + 1;
            draw.PrimReserve(6 * (count - 1), 2 * count);
            const auto base = draw._VtxCurrentIdx;
            for (int i = 0; i < count - 1; ++i)
            {
                const auto a = base + i, b = a + count;
                for (auto index : {a, a + 1, b, a + 1, b + 1, b}) draw.PrimWriteIdx(ImDrawIdx(index));
            }
            for (int r = row; r <= row + 1; ++r)
                for (int col = first; col <= end; ++col)
                {
                    const float x = left + col * unit, py = top + r * unit;
                    const float opacity = std::clamp((rr - x * x - py * py) / (4.0f * radius), 0.0f, 1.0f);
                    const auto color = (relief(frame.terrain[r * reliefSide + col], height) & ~IM_COL32_A_MASK) |
                        (ImU32(255.0f * opacity) << IM_COL32_A_SHIFT);
                    draw.PrimWriteVtx({d.center.x + x, d.center.y + py}, white, color);
                }
        }
    }

    //! Returns a screen point along a north-up true bearing.
    ImVec2 point(Disk d, double heading, double radii)
    {
        return {d.center.x + float(std::sin(heading) * radii), d.center.y - float(std::cos(heading) * radii)};
    }

    //! Centers a HUD label at a known map coordinate.
    void textAt(ImDrawList& draw, ImVec2 p, const char* text, ImU32 ink = labelInk)
    {
        const auto size = ImGui::CalcTextSize(text);
        draw.AddText({p.x - size.x * 0.5f, p.y - size.y * 0.5f}, ink, text);
    }
}

struct GlideInset::Impl
{
    double ratio, clearance;
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<Fix> pending;
    std::shared_ptr<const Estimate> current;
    double lon = 0.0, lat = 0.0, height = 0.0, heading = 0.0;
    bool stopping = false;
    Clock::time_point next;
    std::thread worker;

    //! Owns all work state before starting the background analysis loop.
    Impl(double ratio_, double clearance_) : ratio(ratio_), clearance(clearance_), worker([this] { run(); }) {}

    //! Releases the worker after the last in-flight computation.
    ~Impl()
    {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        changed.notify_one();
        worker.join();
    }

    //! Coalesces rapid updates and atomically publishes immutable results outside the frame loop.
    void run()
    {
        unsigned generation = 0;
        for (;;)
        {
            std::unique_lock lock(mutex);
            changed.wait(lock, [this] { return stopping || pending.has_value(); });
            if (stopping) return;
            auto fix = std::move(*pending);
            pending.reset();
            lock.unlock();
            auto frame = estimate(fix, ratio, clearance);
            frame->generation = ++generation;
            std::atomic_store(&current, std::shared_ptr<const Estimate>(std::move(frame)));
        }
    }
};

GlideInset::GlideInset(double ratio, double clearance) : _impl(std::make_unique<Impl>(ratio, clearance)) {}

GlideInset::~GlideInset() = default;

void GlideInset::follow(double lon, double lat, double height, double heading, const rocky::TerrainGrid::Ptr& resident,
    const rocky::TerrainGrid::Ptr& source)
{
    _impl->lon = lon;
    _impl->lat = lat;
    _impl->height = height;
    _impl->heading = heading;
    const auto now = Clock::now();
    if (!source || now < _impl->next) return;
    _impl->next = now + std::chrono::milliseconds(250);
    {
        std::lock_guard lock(_impl->mutex);
        _impl->pending = Fix{lon, lat, height, resident, source};
    }
    _impl->changed.notify_one();
}

bool GlideInset::covers(double x, double y) const
{
    const auto d = disk();
    return std::hypot(x - d.center.x, y - d.center.y) <= d.radius;
}

void GlideInset::draw() const
{
    const auto d = disk();
    if (d.radius < 35.0f) return;
    auto& draw = *ImGui::GetBackgroundDrawList();
    draw.AddCircleFilled(d.center, d.radius, IM_COL32(25, 34, 37, 255), 96);
    const auto frame = std::atomic_load(&_impl->current);
    if (frame)
    {
        const auto scale = (d.radius - 2.0f) / mapRadius;
        const auto mapPoint = [&](double lon, double lat) -> ImVec2 {
            return {d.center.x + float((lon - _impl->lon) / frame->east * scale),
                d.center.y - float((lat - _impl->lat) / frame->north * scale)};
        };
        drawRelief(draw, d, *frame, mapPoint(frame->reliefLon, frame->reliefLat), _impl->height);
        for (unsigned km : {3u, 6u, 9u})
            draw.AddCircle(d.center, d.radius * km / 12.0f, IM_COL32(217, 229, 222, 90), 60);
        if (Clock::now() - frame->completed < std::chrono::seconds(2))
        {
            std::array<ImVec2, bearings> edge;
            const auto fix = Disk{mapPoint(frame->lon, frame->lat), d.radius};
            for (unsigned i = 0; i < bearings; ++i)
            {
                const double bearing = 2.0 * pi * i / bearings;
                const double x = fix.center.x - d.center.x, y = fix.center.y - d.center.y;
                const double along = x * std::sin(bearing) - y * std::cos(bearing);
                const double radius = d.radius - 2.0f;
                // Shorten the actual ray to the disk edge. Moving its endpoint radially from the disk center
                // could otherwise extend the displayed range into a sector the worker never evaluated.
                const double limit = std::sqrt(std::max(0.0, along * along + radius * radius - x * x - y * y)) - along;
                edge[i] = point(fix, bearing, std::min(scale * frame->range[i], std::max(0.0, limit)));
            }
            for (unsigned i = 0; i < bearings; ++i)
                draw.AddTriangleFilled(fix.center, edge[i], edge[(i + 1) % bearings], IM_COL32(14, 29, 34, 58));
            draw.AddPolyline(edge.data(), int(edge.size()), labelInk, ImDrawFlags_Closed, 1.7f);
        }
        else
            textAt(draw, {d.center.x, d.center.y + 32.0f}, "Awaiting terrain update");
        draw.AddTriangleFilled(point(d, _impl->heading, 11.0), point(d, _impl->heading + 2.5, 7.0),
            point(d, _impl->heading - 2.5, 7.0), labelInk);
        if (d.radius >= 130.0f)
        {
            const auto y = d.center.y + d.radius * 0.69f;
            draw.AddRectFilled({d.center.x - d.radius * 0.60f, y - 9.0f},
                {d.center.x + d.radius * 0.60f, y + 9.0f}, IM_COL32(25, 34, 37, 238), 3.0f);
            textAt(draw, {d.center.x - d.radius * 0.43f, y}, "Below", belowInk);
            textAt(draw, {d.center.x, y}, u8"\u00b125 m", levelInk);
            textAt(draw, {d.center.x + d.radius * 0.43f, y}, "Above", aboveInk);
            textAt(draw, {d.center.x, d.center.y + d.radius * 0.80f},
                frame->clippedByCoverage ? "Demo | DEM gaps hatched" : "Still-air demo estimate");
        }
    }
    else
        textAt(draw, d.center, "Loading glide terrain");
    textAt(draw, {d.center.x, d.center.y - d.radius + 12.0f}, "N");
    char scale[40];
    std::snprintf(scale, sizeof(scale), "12 km | %.0f:1", _impl->ratio);
    textAt(draw, {d.center.x, d.center.y + d.radius * 0.89f}, scale);
    draw.AddCircle(d.center, d.radius, IM_COL32(190, 211, 205, 255), 96, 2.0f);
}

void GlideInset::report() const
{
    const auto frame = std::atomic_load(&_impl->current);
    if (frame)
    {
        const auto furthest = *std::max_element(frame->range.begin(), frame->range.end());
        std::clog << "Glide inset " << frame->generation << " updates, last " << frame->timeMs << " ms, "
            << "furthest " << furthest << " m, " << frame->clippedByCoverage << " sectors clipped by missing DEM" << std::endl;
    }
}
