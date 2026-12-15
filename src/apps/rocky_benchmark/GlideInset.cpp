/**
 * rocky c++
 * MIT License
 */
#include "GlideInset.h"
#include "GlideReplay.h"
#include "GlideTiming.h"
#include "PlanChartRenderer.h"
#include <rocky/BenchmarkTrace.h>

#include <glm/geometric.hpp>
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
    using glide_timing::Clock;
    using Point = PlanChartRenderer::Point;
    using Ink = PlanChartRenderer::Ink;
    constexpr double pi = 3.14159265358979323846;
    constexpr double mapRadius = 12000.0;
    constexpr unsigned radialStep = 50;
    constexpr unsigned bearings = 120;
    constexpr double spacing = 125.0;
    constexpr double levelBand = 25.0;
    constexpr unsigned reliefHalf = 104;
    constexpr unsigned reliefSide = 2 * reliefHalf + 1;
    constexpr auto belowInk = PlanChartRenderer::rgba(74, 194, 91);
    constexpr auto levelInk = PlanChartRenderer::rgba(255, 221, 78);
    constexpr auto aboveInk = PlanChartRenderer::rgba(255, 94, 88);
    constexpr auto labelInk = PlanChartRenderer::rgba(240, 248, 243);
    constexpr auto unknownInk = PlanChartRenderer::rgba(218, 180, 252);
    constexpr auto limitInk = PlanChartRenderer::rgba(240, 248, 243, 110);
    constexpr auto previewInk = PlanChartRenderer::rgba(131, 224, 255);

    enum class ReachEnd : std::uint8_t { Terrain, Unknown, Limit };
    enum class PreviewStatus : unsigned { Samples, Empty, Unavailable };

    struct Fix
    {
        double lon, lat, height;
        rocky::TerrainGrid::Ptr resident, source;
        Clock::time_point capture, release;
        std::uint64_t epoch;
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
        std::array<ReachEnd, bearings> ends{};
        std::array<ReliefSample, reliefSide * reliefSide> terrain;
        double lon, lat;
        double east, north;
        double reliefLon, reliefLat;
        std::weak_ptr<const rocky::TerrainGrid> resident;
        unsigned clippedByCoverage = 0;
        unsigned generation = 0;
        long long timeMs = 0;
        Clock::time_point capture;
    };

    struct Disk
    {
        Point center;
        float radius;
    };

    //! Anchors the disk just above the bottom edge of the current framebuffer.
    Disk disk(VkExtent2D extent)
    {
        const float radius = std::min({178.0f, extent.width * 0.23f, extent.height * 0.22f});
        return {{extent.width * 0.5, extent.height - radius - 18.0f}, radius};
    }

    //! Precomputes the hillshade ramp for one relative-height color.
    auto reliefRamp(const Ink& color)
    {
        std::array<Ink, 256> ramp{};
        for (unsigned shade = 0; shade < ramp.size(); ++shade)
        {
            const auto light = shade / 255.0f;
            ramp[shade] = Ink(color.value[0] * light, color.value[1] * light, color.value[2] * light, 1.0f);
        }
        return ramp;
    }

    //! Classifies valid terrain against the current ellipsoidal aircraft height.
    Ink relief(const ReliefSample& sample, double aircraftHeight)
    {
        static const auto below = reliefRamp(belowInk), level = reliefRamp(levelInk), above = reliefRamp(aboveInk);
        if (!std::isfinite(sample.elevation))
            return sample.striped ? PlanChartRenderer::rgba(108, 91, 122) : PlanChartRenderer::rgba(58, 49, 75);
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

    //! Calculates the conventional radial control against the selected DEM.
    void radial(Estimate& result, const Fix& fix, const rocky::TerrainGrid& grid, double ratio, double clearance)
    {
        std::array<double, bearings> x{}, y{};
        for (unsigned i = 0; i < bearings; ++i)
        {
            const auto theta = 2.0 * pi * i / bearings;
            x[i] = result.east * std::sin(theta);
            y[i] = result.north * std::cos(theta);
        }
        std::array<float, bearings> sector{};
        const double heightAtZero = fix.height - clearance;
        for (unsigned i = 0; i < bearings; ++i)
        {
            const auto j = (i + 1) % bearings;
            for (unsigned distance = radialStep; distance <= mapRadius; distance += radialStep)
            {
                const double d = distance, previous = distance - radialStep;
                const auto lon = std::minmax({previous * x[i], previous * x[j], d * x[i], d * x[j]});
                const auto lat = std::minmax({previous * y[i], previous * y[j], d * y[i], d * y[j]});
                const auto bounds = grid.footprintExtrema(
                    {fix.lon + lon.first, fix.lat + lat.first, fix.lon + lon.second, fix.lat + lat.second});
                if (!bounds.complete())
                {
                    result.ends[i] = ReachEnd::Unknown;
                    ++result.clippedByCoverage;
                    break;
                }
                if (double(bounds.maximum) > heightAtZero - d / ratio) break;
                sector[i] = float(d);
            }
            if (sector[i] == mapRadius) result.ends[i] = ReachEnd::Limit;
        }
        // At each boundary use the shorter of the adjoining sectors so the display does not extend into a gap.
        for (unsigned i = 0; i < bearings; ++i)
            result.range[i] = std::min(sector[i], sector[(i + bearings - 1) % bearings]);
    }

    //! Samples relief from a pinned DEM. In preview mode all imagery comes from the planner's resident window.
    std::shared_ptr<Estimate> estimate(const Fix& fix, double ratio, double clearance, bool preview)
    {
        const rocky::detail::BenchmarkScope trace(preview ? "glide.relief" : "glide.radial");
        const auto start = Clock::now();
        auto result = std::make_shared<Estimate>();
        result->lon = fix.lon;
        result->lat = fix.lat;
        // Local east/north scale at the simulated position. Both the DEM and flight heights are ellipsoidal.
        const auto east = 1.0 / (111320.0 * std::cos(fix.lat * pi / 180.0));
        const auto north = 1.0 / 111170.0;
        result->east = east;
        result->north = north;
        auto grid = preview ? fix.resident : fix.source;
        if (!preview && fix.resident)
        {
            constexpr auto paddedRadius = (reliefHalf + 0.5) * spacing;
            const auto bounds = fix.resident->bounds();
            if (fix.lon - paddedRadius * east >= bounds.west && fix.lon + paddedRadius * east <= bounds.east &&
                fix.lat - paddedRadius * north >= bounds.south && fix.lat + paddedRadius * north <= bounds.north)
                grid = fix.resident;
        }
        if (!preview) radial(*result, fix, *grid, ratio, clearance);
        sampleRelief(*result, *grid, fix.source->bounds());
        result->resident = fix.resident;
        result->capture = fix.capture;
        result->timeMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        return result;
    }

    //! Composites altitude-relative relief with subpixel motion and shared vertices across each row.
    void drawRelief(PlanChartRenderer& draw, Disk d, const Estimate& frame, Point origin, double height)
    {
        const rocky::detail::BenchmarkScope trace("chart.relief");
        const float radius = d.radius - 2.0f;
        const float unit = float(spacing / mapRadius) * radius;
        const float left = origin.x - d.center.x - reliefHalf * unit;
        const float top = origin.y - d.center.y - reliefHalf * unit;
        const float rr = radius * radius;
        constexpr int last = reliefSide - 1;
        std::array<PlanChartRenderer::CellStrip, last> strips{};
        for (int row = 0; row < last; ++row)
        {
            const float y = top + row * unit;
            const float nearest = std::max({0.0f, y, -(y + unit)});
            if (nearest >= radius) continue;
            const float limit = std::sqrt(rr - nearest * nearest);
            const auto first = std::clamp(int(std::floor((-limit - left) / unit)), 0, last);
            const auto end = std::clamp(int(std::ceil((limit - left) / unit)), 0, last);
            if (first < end)
                strips[row] = {static_cast<unsigned>(first), static_cast<unsigned>(end)};
        }
        draw.gradientMesh(d.center + Point(left, top), unit, strips.data(), strips.size(),
            [&](unsigned row, unsigned col)
            {
                const float x = left + col * unit, y = top + row * unit;
                auto color = relief(frame.terrain[row * reliefSide + col], height);
                color.a = std::clamp((rr - x * x - y * y) / (4.0f * radius), 0.0f, 1.0f);
                return color;
            });
    }

    //! Returns a screen point along a north-up true bearing.
    Point point(Disk d, double heading, double radii)
    {
        return {d.center.x + float(std::sin(heading) * radii), d.center.y - float(std::cos(heading) * radii)};
    }

    //! Draws a confirmed edge, a broken unknown edge, or a subdued range-limit tick.
    void drawReachEdge(PlanChartRenderer& draw, Point a, Point b, ReachEnd end)
    {
        if (end == ReachEnd::Terrain)
        {
            draw.line(a, b, labelInk, 1.7);
            return;
        }
        draw.line(a, (a + b) * 0.5, end == ReachEnd::Unknown ? unknownInk : limitInk, 1.7);
    }

    //! Clips each original control ray to the inset while retaining sector-end coverage cues.
    void drawRadial(PlanChartRenderer& draw, Disk d, const Estimate& frame, Point origin, double scale)
    {
        std::array<Point, bearings> edge;
        std::array<bool, bearings> clipped;
        const auto fix = Disk{origin, d.radius};
        for (unsigned i = 0; i < bearings; ++i)
        {
            const double bearing = 2.0 * pi * i / bearings;
            const double x = fix.center.x - d.center.x, y = fix.center.y - d.center.y;
            const double along = x * std::sin(bearing) - y * std::cos(bearing);
            const double radius = d.radius - 2.0f;
            // Moving the endpoint radially from the disk center could extend reach into an untested sector.
            const double limit = std::sqrt(std::max(0.0, along * along + radius * radius - x * x - y * y)) - along;
            const double range = scale * frame.range[i];
            clipped[i] = range > limit;
            edge[i] = point(fix, bearing, std::min(range, std::max(0.0, limit)));
        }
        for (unsigned i = 0; i < bearings; ++i)
            draw.surfaceTriangle(fix.center, edge[i], edge[(i + 1) % bearings],
                PlanChartRenderer::rgba(14, 29, 34, 58));
        for (unsigned i = 0; i < bearings; ++i)
        {
            const auto next = (i + 1) % bearings;
            const auto end = clipped[i] && clipped[next] ? ReachEnd::Limit : frame.ends[i];
            if (frame.range[i] > 0.0f || frame.range[next] > 0.0f)
                drawReachEdge(draw, edge[i], edge[next], end);
        }
    }

    //! Plots only exact settled positions. The small independent marks leave terrain gaps and the disk edge open.
    template<typename Project>
    PreviewStatus drawRegion(PlanChartRenderer& draw, Disk d, const rocky_replay::GlideReplay::Region& region,
        const Project& project, double scale, GlideInset::Recorded& evidence)
    {
        using Planner = rocky::GlidePlanner;
        const auto* report = region.lease.report();
        if (!report || report->status != Planner::Status::RegionComplete || report->scope != Planner::Scope::TerrainPreview)
            return PreviewStatus::Unavailable;
        evidence.state = report->revision.state;
        evidence.generation = report->generation;
        evidence.captureUs = std::chrono::duration_cast<std::chrono::microseconds>(
            report->revision.captured.time_since_epoch()).count();
        if (report->reachedCells == 0) return PreviewStatus::Empty;

        const rocky::detail::BenchmarkScope trace("glide.preview.draw");
        const auto radius = static_cast<int>(region.radiusCells);
        const auto mark = std::min(1.25, 0.24 * scale * region.spacingM);
        const auto limit = d.radius - 2.5 - mark;
        const auto* planner = region.lease.planner();
        for (int y = -radius; y <= radius; ++y)
            for (int x = -radius; x <= radius; ++x)
            {
                if (const auto sample = planner->best(x, y))
                {
                    const auto p = project(sample->longitude, sample->latitude);
                    const auto delta = p - d.center;
                    if (glm::dot(delta, delta) <= limit * limit)
                    {
                        draw.circle(p, mark, previewInk);
                        ++evidence.marks;
                    }
                }
            }
        return PreviewStatus::Samples;
    }
}

struct GlideInset::Impl
{
    double ratio, clearance;
    const bool showRegion;
    Recorded recorded{};
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<Fix> pending;
    std::shared_ptr<const Estimate> current;
    rocky::TerrainGrid::Ptr activeSource;
    std::uint64_t epoch = 0;
    std::atomic<unsigned> late{0};
    PlanChartRenderer::Text scale;
    std::array<PlanChartRenderer::Text, 3> previewStatus;
    float statusRadius = 0.0f;
    double lon = 0.0, lat = 0.0, height = 0.0, heading = 0.0;
    Clock::time_point capture;
    bool validFix = false;
    bool stopping = false;
    Clock::time_point next;
    std::thread worker;

    //! Owns all work state before starting the background analysis loop.
    Impl(double ratio_, double clearance_, bool showRegion_) :
        ratio(ratio_), clearance(clearance_), showRegion(showRegion_), worker([this] { run(); }) { }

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
            if (!pending) continue;
            auto fix = std::move(*pending);
            pending.reset();
            lock.unlock();
            auto frame = glide_timing::publishable(fix.capture, fix.release, Clock::now()) ?
                estimate(fix, ratio, clearance, showRegion) : nullptr;
            lock.lock();
            if (stopping) return;
            if (epoch != fix.epoch) continue;
            if (!frame || !glide_timing::publishable(fix.capture, fix.release, Clock::now()))
            {
                ++late;
                std::atomic_store(&current, std::shared_ptr<const Estimate>{});
                continue;
            }
            frame->generation = ++generation;
            std::atomic_store(&current, std::shared_ptr<const Estimate>(std::move(frame)));
        }
    }
};

GlideInset::GlideInset(double ratio, double clearance, bool showRegion) :
    _impl(std::make_unique<Impl>(ratio, clearance, showRegion)) { }

GlideInset::~GlideInset() = default;

void GlideInset::follow(Clock::time_point capture, double lon, double lat, double height, double heading,
    const rocky::TerrainGrid::Ptr& resident, const rocky::TerrainGrid::Ptr& source)
{
    const auto now = Clock::now();
    const bool valid = source && (!_impl->showRegion || resident) && glide_timing::fresh(capture, now) && std::isfinite(lon) &&
        std::isfinite(lat) && std::isfinite(height) && std::isfinite(heading) &&
        std::abs(lon) <= 180.0 && std::abs(lat) < 90.0;
    std::unique_lock lock(_impl->mutex);
    const auto active = valid ? (_impl->showRegion ? resident : source) : nullptr;
    _impl->validFix = valid;
    if (_impl->activeSource != active)
    {
        ++_impl->epoch;
        _impl->activeSource = active;
        _impl->pending.reset();
        _impl->next = {};
        std::atomic_store(&_impl->current, std::shared_ptr<const Estimate>{});
    }
    if (!valid) return;
    _impl->lon = lon;
    _impl->lat = lat;
    _impl->height = height;
    _impl->heading = heading;
    _impl->capture = capture;
    if (now < _impl->next) return;
    _impl->next = now + glide_timing::period;
    _impl->pending = Fix{lon, lat, height, resident, source, capture, now, _impl->epoch};
    lock.unlock();
    _impl->changed.notify_one();
}

bool GlideInset::covers(double left, double top, double right, double bottom, VkExtent2D extent) const
{
    const auto d = disk(extent);
    if (d.radius < 35.0f) return false;
    if (_impl->showRegion)
    {
        // Include the longest status above the disk even before its text has been laid out.
        const auto halfWidth = d.radius * 0.675 + 4.0;
        const auto statusBottom = d.center.y - d.radius - 6.0;
        if (right >= d.center.x - halfWidth && left <= d.center.x + halfWidth &&
            top <= statusBottom && bottom >= statusBottom - 32.0) return true;
    }
    const double x = std::clamp(d.center.x, left, right), y = std::clamp(d.center.y, top, bottom);
    return std::hypot(x - d.center.x, y - d.center.y) <= d.radius;
}

//! Capture after chart recording and before the next viewer iteration.
GlideInset::Recorded GlideInset::recorded() const
{
    return _impl->recorded;
}

void GlideInset::draw(PlanChartRenderer& draw, VkExtent2D extent, const rocky_replay::GlideReplay* preview,
    const std::shared_ptr<const rocky::TerrainGridCache::Snapshot>& terrain) const
{
    const auto d = disk(extent);
    _impl->recorded = {};
    _impl->recorded.decision = "small_view";
    if (d.radius < 35.0f) return;
    draw.circle(d.center, d.radius, PlanChartRenderer::rgba(25, 34, 37));
    const auto frame = std::atomic_load(&_impl->current);
    const bool showRegion = _impl->showRegion;
    const auto now = Clock::now();
    const bool currentFix = _impl->validFix && glide_timing::fresh(_impl->capture, now);
    const bool reliefCurrent = frame && glide_timing::fresh(frame->capture, now) &&
        (!showRegion || (terrain && frame->resident.lock() == terrain->grid));
    const auto scale = (d.radius - 2.0) / mapRadius;
    const auto east = reliefCurrent ? frame->east : 1.0 / (111320.0 * std::cos(_impl->lat * pi / 180.0));
    const auto north = reliefCurrent ? frame->north : 1.0 / 111170.0;
    const auto mapPoint = [&](double lon, double lat) -> Point {
        return {d.center.x + (lon - _impl->lon) / east * scale, d.center.y - (lat - _impl->lat) / north * scale};
    };
    if (reliefCurrent)
    {
        drawRelief(draw, d, *frame, mapPoint(frame->reliefLon, frame->reliefLat), _impl->height);
        for (unsigned km : {3u, 6u, 9u})
            draw.circle(d.center, d.radius * km * 1000.0 / mapRadius, PlanChartRenderer::rgba(217, 229, 222, 90), 1.0);
        if (!showRegion) drawRadial(draw, d, *frame, mapPoint(frame->lon, frame->lat), scale);
    }
    auto status = PreviewStatus::Unavailable;
    _impl->recorded.relief = reliefCurrent;
    auto& evidence = _impl->recorded;
    if (!showRegion || !preview) evidence.decision = "disabled";
    else if (!currentFix) evidence.decision = "invalid_fix";
    else if (!reliefCurrent) evidence.decision = "missing_relief";
    else
    {
        const auto region = preview->region(terrain);
        evidence.requested = region.requested;
        evidence.staged = region.staged;
        evidence.published = region.published;
        evidence.firstPublished = region.firstPublished;
        evidence.acquireUs = region.acquireUs;
        status = drawRegion(draw, d, region, mapPoint, scale, evidence);
        evidence.decision = status == PreviewStatus::Empty ? "empty" : region.decision;
    }
    if (reliefCurrent || (showRegion && currentFix))
        draw.triangle(point(d, _impl->heading, 11.0), point(d, _impl->heading + 2.5, 7.0),
            point(d, _impl->heading - 2.5, 7.0), labelInk);

    if (showRegion)
    {
        if (_impl->statusRadius != d.radius)
        {
            const auto cap = std::min({draw.capitalPixels(20), 18.0f, std::max(8.0f, d.radius * 0.12f)});
            constexpr std::array labels{"TERRAIN PREVIEW", "PREVIEW EMPTY", "PREVIEW UNAVAILABLE"};
            constexpr std::array compact{"PREVIEW", "NO POINTS", "NO PREVIEW"};
            for (unsigned i = 0; i < labels.size(); ++i)
            {
                auto label = draw.layout(labels[i], cap);
                const auto width = d.radius * 1.35;
                if (label.size.x > width) label = draw.layout(compact[i], cap);
                if (label.size.x > width) label = draw.layout(compact[i], float(cap * width / label.size.x));
                _impl->previewStatus[i] = std::move(label);
            }
            _impl->statusRadius = d.radius;
        }
        const auto& label = _impl->previewStatus[static_cast<unsigned>(status)];
        const auto anchor = d.center - Point(label.size.x * 0.5, d.radius + 9.0 + label.size.y);
        draw.surfaceRectangle(anchor - Point(4.0, 3.0), anchor + label.size + Point(4.0, 3.0),
            PlanChartRenderer::rgba(18, 30, 36, 235));
        draw.text(anchor, label, status == PreviewStatus::Samples ? previewInk : labelInk);
    }
    if (_impl->scale.glyphs.empty())
    {
        char scale[40];
        std::snprintf(scale, sizeof(scale), "%.0f km", mapRadius / 1000.0);
        _impl->scale = draw.layout(scale, draw.capitalPixels(20.0f));
    }
    draw.halo(d.center + Point(0.0, d.radius * 0.86) - _impl->scale.size * 0.5, _impl->scale,
        PlanChartRenderer::rgba(0, 0, 0), 0.08 * draw.capitalPixels(20.0f));
    draw.circle(d.center, d.radius, PlanChartRenderer::rgba(190, 211, 205), 2.0);
}

void GlideInset::report(std::ostream& out) const
{
    out << "Glide jobs past publication deadline: " << _impl->late.load() << '\n';
    const auto frame = std::atomic_load(&_impl->current);
    if (frame)
    {
        if (_impl->showRegion)
        {
            out << "Glide preview relief " << frame->generation << " updates, last " << frame->timeMs << " ms" << std::endl;
            return;
        }
        const auto furthest = *std::max_element(frame->range.begin(), frame->range.end());
        out << "Glide inset " << frame->generation << " updates, last " << frame->timeMs << " ms, "
            << "furthest " << furthest << " m, " << frame->clippedByCoverage << " sectors clipped by missing DEM" << std::endl;
    }
}
