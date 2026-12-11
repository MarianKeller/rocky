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
    constexpr unsigned cells = 44;
    constexpr ImU32 reachInk = IM_COL32(133, 255, 176, 255);
    constexpr ImU32 labelInk = IM_COL32(240, 248, 243, 255);

    struct Fix
    {
        double lon, lat, height, heading;
        rocky::TerrainGrid::Ptr resident, source;
    };

    struct Estimate
    {
        std::array<float, bearings> range{};
        std::array<ImU32, cells * cells> terrain{};
        double heading = 0.0;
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

    //! Tints sampled relief by its height relative to the simulated aircraft.
    ImU32 relief(float elevation, double aircraft)
    {
        if (!std::isfinite(elevation)) return IM_COL32(39, 43, 45, 255);
        const double t = std::clamp((elevation - aircraft + 800.0) / 2100.0, 0.0, 1.0);
        return IM_COL32(int(38 + 118 * t), int(65 + 66 * t), int(66 + 61 * t), 255);
    }

    //! Computes a terrain-screened demonstration envelope and a small relief map from a pinned DEM.
    std::shared_ptr<Estimate> estimate(const Fix& fix, double ratio, double clearance)
    {
        const auto start = Clock::now();
        auto result = std::make_shared<Estimate>();
        result->heading = fix.heading;
        // Local east/north scale at the simulated position. Both the DEM and flight heights are ellipsoidal.
        const auto east = 1.0 / (111320.0 * std::cos(fix.lat * pi / 180.0));
        const auto north = 1.0 / 111170.0;
        auto grid = fix.source;
        if (fix.resident)
        {
            const auto bounds = fix.resident->bounds();
            if (fix.lon - mapRadius * east >= bounds.west && fix.lon + mapRadius * east <= bounds.east &&
                fix.lat - mapRadius * north >= bounds.south && fix.lat + mapRadius * north <= bounds.north)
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
        for (unsigned row = 0; row < cells; ++row)
            for (unsigned col = 0; col < cells; ++col)
            {
                const double e = (2.0 * (col + 0.5) / cells - 1.0) * mapRadius;
                const double n = (1.0 - 2.0 * (row + 0.5) / cells) * mapRadius;
                result->terrain[row * cells + col] = relief(grid->sample(fix.lon + e * east, fix.lat + n * north),
                    fix.height);
            }
        result->completed = Clock::now();
        result->timeMs = std::chrono::duration_cast<std::chrono::milliseconds>(result->completed - start).count();
        return result;
    }

    //! Clips relief cells inside the circle using the narrower edge of each row strip.
    void drawRelief(ImDrawList& draw, Disk d, const Estimate& frame)
    {
        const float radius = d.radius - 2.0f;
        const float unit = 2.0f * radius / cells;
        for (unsigned row = 0; row < cells; ++row)
        {
            const float top = float(row) * unit - radius, bottom = top + unit;
            const float edge = std::max(std::abs(top), std::abs(bottom));
            const float limit = std::sqrt(std::max(0.0f, radius * radius - edge * edge));
            for (unsigned col = 0; col < cells; ++col)
            {
                const float left = float(col) * unit - radius;
                const float a = std::max(left, -limit), b = std::min(left + unit, limit);
                if (a < b)
                    draw.AddRectFilled({d.center.x + a, d.center.y + top}, {d.center.x + b, d.center.y + bottom},
                        frame.terrain[row * cells + col]);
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
    const auto now = Clock::now();
    if (!source || now < _impl->next) return;
    _impl->next = now + std::chrono::milliseconds(250);
    {
        std::lock_guard lock(_impl->mutex);
        _impl->pending = Fix{lon, lat, height, heading, resident, source};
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
        drawRelief(draw, d, *frame);
        for (unsigned km : {3u, 6u, 9u})
            draw.AddCircle(d.center, d.radius * km / 12.0f, IM_COL32(217, 229, 222, 90), 60);
        if (Clock::now() - frame->completed < std::chrono::seconds(2))
        {
            std::array<ImVec2, bearings> edge;
            for (unsigned i = 0; i < bearings; ++i)
                edge[i] = point(d, 2.0 * pi * i / bearings, (d.radius - 2.0f) * frame->range[i] / mapRadius);
            for (unsigned i = 0; i < bearings; ++i)
                draw.AddTriangleFilled(d.center, edge[i], edge[(i + 1) % bearings], IM_COL32(60, 218, 125, 99));
            draw.AddPolyline(edge.data(), int(edge.size()), reachInk, ImDrawFlags_Closed, 1.7f);
        }
        else
            textAt(draw, {d.center.x, d.center.y + 32.0f}, "Awaiting terrain update");
        draw.AddTriangleFilled(point(d, frame->heading, 11.0), point(d, frame->heading + 2.5, 7.0),
            point(d, frame->heading - 2.5, 7.0), labelInk);
        textAt(draw, {d.center.x, d.center.y + d.radius * 0.77f},
            frame->clippedByCoverage ? "Demo estimate | DEM gaps" : "Still-air demo estimate");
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
