#include "AirspaceWalls.h"
#include "CacheTelemetry.h"
#include "SyntheticOverlay.h"
#include "FlightMapView.h"
#ifdef ROCKY_CHART_XINPUT
#include "ChartTouchWindow.h"
#elif defined(ROCKY_HEADLESS_PANEL)
#include "ChartTouch.h"
#endif
#include "LoopWatchdog.h"
#include "telemetry/ReplayLog.h"
#include "GlideInset.h"
#include "GlideReplay.h"
#include "PlanChart.h"
#include "ReplayControls.h"
#include "PlanChartRenderer.h"
#include "TerrainSearchWorker.h"

#include <rocky/rocky.h>
#include <rocky/BenchmarkTrace.h>
#include <rocky/Utils.h>
#ifdef __linux__
#include <sched.h>
#include "SceneEvidence.h"
#endif
#include <rocky/GDALElevationLayer.h>
#include <rocky/GDALImageLayer.h>
#ifdef ROCKY_HAS_GDAL
#include <gdal_priv.h>
#include "PreparedVisual.h"
#endif
#include <rocky/StyledFeatureLayer.h>
#include <vsg/utils/Profiler.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace ROCKY_NAMESPACE;

#ifdef __linux__
namespace
{
    //! Scope the replay input to one viewer call. A different thread or a second queue request gets no evidence.
    struct SceneSubmission
    {
        const Application& app;
        const vsg::View& scene;
        const FlightMapView& plan;
        uint64_t sampleUs;
        bool stationary;
        static inline thread_local const SceneSubmission* current = nullptr;

        //! Borrow the viewer and its cameras only until the synchronous presentation call returns.
        SceneSubmission(const Application& application, const vsg::View& sceneView,
            const FlightMapView& chart, std::chrono::steady_clock::time_point sampled, bool hold) :
            app(application), scene(sceneView), plan(chart),
            sampleUs(std::chrono::duration_cast<std::chrono::microseconds>(sampled.time_since_epoch()).count()),
            stationary(hold)
        {
            current = this;
        }

        //! Discard unused evidence when acquisition fails or the viewer skips presentation.
        ~SceneSubmission() { current = nullptr; }

        //! Fingerprint the actual camera vectors so a running viewer with a frozen pose can be detected.
        static uint64_t poseKey(const vsg::LookAt& camera) noexcept
        {
            uint64_t key = 14695981039346656037ull;
            for (const auto& vector : {camera.eye, camera.center, camera.up})
            {
                for (unsigned i = 0; i < 3; ++i)
                {
                    const double component = vector[i];
                    if (!std::isfinite(component)) return 0;
                    uint64_t bits;
                    static_assert(sizeof(bits) == sizeof(component));
                    std::memcpy(&bits, &component, sizeof(bits));
                    key = (key ^ bits) * 1099511628211ull;
                }
            }
            return key ? key : 1;
        }
    };
}

//! Called by the panel WSI layer after record traversal and before queuing this particular swapchain image.
extern "C" __attribute__((visibility("default"))) void rocky_panel_capture_v1(rocky_panel::SceneEvidence* out) noexcept
{
    *out = {};
    const auto* submission = std::exchange(SceneSubmission::current, nullptr);
    if (!submission) return;
    const auto frame = submission->app.frameCount();
    const auto terrain = submission->app.mapNode->terrainNode->frameReadiness(submission->scene.viewID, frame);
    const auto& plan = submission->plan;
    const auto chart = plan.map ? plan.map->terrainNode->frameReadiness(plan.viewID, frame) : TerrainFrameReadiness{};
    if (!terrain.drawn || (plan.map && !chart.drawn) || (plan.chart && !recordedPlanChart(*plan.chart, frame)))
        return;
    const auto* camera = submission->scene.camera.get();
    const auto* look = camera ? dynamic_cast<const vsg::LookAt*>(camera->viewMatrix.get()) : nullptr;
    if (!look) return;
    out->record = frame + 1; // Reserve zero for missing evidence, including VSG's zero-based first frame.
    out->sampleUs = submission->sampleUs;
    out->pose = SceneSubmission::poseKey(*look);
    if (plan.map && plan.camera) out->chartPose = SceneSubmission::poseKey(*plan.camera);
    out->views = rocky_panel::syntheticView | (plan.map ? rocky_panel::chartView : 0u) |
        (submission->stationary ? rocky_panel::stationary : 0u);
    out->complete = (terrain.pagingComplete() ? rocky_panel::syntheticView : 0u) |
        (chart.pagingComplete() ? rocky_panel::chartView : 0u);
}
#endif

namespace
{
    using Clock = std::chrono::steady_clock;
    constexpr std::size_t maxLoopSamples = 1200000;

    //! Times the two blocking frame-advance operations on the viewer thread.
    class FrameAdvanceTrace : public vsg::Inherit<vsg::Instrumentation, FrameAdvanceTrace>
    {
        mutable std::optional<detail::BenchmarkScope> _phase;

    public:
        //! Starts timing the named VSG scope. Only the viewer owns this instrument.
        void enter(const vsg::SourceLocation* location, uint64_t& reference, const vsg::Object*) const override
        {
            const std::string_view name = location->name ? location->name : "";
            if (name == "Viewer pollEvents")
                _phase.emplace("viewer_poll_events");
            else if (name == "Viewer acquireNextFrame")
                _phase.emplace("viewer_acquire");
            else
                return;
            reference = 1;
        }

        //! Completes the scope selected at entry.
        void leave(const vsg::SourceLocation*, uint64_t& reference, const vsg::Object*) const override
        {
            if (reference) _phase.reset();
        }
    };

    struct Site
    {
        const char* name;
        double lon, lat, altitude;
    };

    constexpr std::array<Site, 3> sites{{
        {"berlin", 13.405, 52.52, 1200.0},
        {"zurich", 8.5417, 47.3769, 2500.0},
        {"innsbruck", 11.4041, 47.2692, 3600.0}
    }};

    // West to east, covering the Alpine valleys, major CTRs and the eastern border.
    constexpr std::array<Site, 8> austriaSites{{
        {"hohenems", 9.700, 47.385, 2800.0},
        sites[2],
        {"salzburg", 13.003, 47.795, 2400.0},
        {"klagenfurt", 14.337, 46.642, 2400.0},
        {"linz", 14.193, 48.236, 1600.0},
        {"graz", 15.437, 46.991, 1900.0},
        {"vienna", 16.569, 48.110, 1500.0},
        {"neusiedl", 16.825, 47.939, 1300.0}
    }};

    //! Selects a named replay, keeping the historical DACH schedule as the default.
    std::vector<Site> selectSites(const std::string& name, bool valley)
    {
        if (valley)
            return name == "all" || name == "innsbruck" ? std::vector<Site>{sites[2]} : std::vector<Site>{};
        if (name == "all")
            return {sites.begin(), sites.end()};
        if (name == "austria")
            return {austriaSites.begin(), austriaSites.end()};
        for (const auto& site : sites)
            if (name == site.name)
                return {site};
        for (const auto& site : austriaSites)
            if (name == site.name)
                return {site};
        return {};
    }

    struct Leg
    {
        const char* name;
        double startX, endX, startRange, endRange;
    };

    //! Builds a pan and zoom schedule for the requested chart scale, in kilometres.
    std::array<Leg, 4> mapLegs(double wide, double close)
    {
        const auto offset = std::min(wide * 0.001, 0.20);
        return {{
            {"settle", -offset, -offset, wide, wide},
            {"pan", -offset, offset, wide, wide},
            {"zoom", offset, offset, wide, close},
            {"return", offset, -offset, close, wide}
        }};
    }

    struct FlightLeg
    {
        double east, north, heading, pitch;
    };

    constexpr std::array<FlightLeg, 5> flightPoses{{
        {-0.028, -0.022, 38.0, -9.0},
        {-0.028, -0.022, 38.0, -9.0},
        { 0.000,  0.004, 65.0, -12.0},
        { 0.034,  0.014, 105.0, -16.0},
        { 0.062,  0.010, 138.0, -9.0}
    }};
    constexpr std::array<const char*, 4> flightPhases{{"settle", "approach", "turn", "depart"}};
    constexpr std::array<const char*, 4> valleyPhases{{"settle", "leg-1", "leg-2", "leg-3"}};

    struct ValleyTrack
    {
        static constexpr unsigned segments = 2048;
        std::string id = "innsbruck", label = "Inn Valley";
        double lon = 11.50, lat = 47.282, agl = 500.0, peak = 500.0;
        double axis = 72.0, alongRadius = 2100.0, crossRadius = 550.0;
        // Arc length by default, elapsed seconds when the turn schedule is enabled.
        std::array<double, segments + 1> cumulative{};
    };

    struct ValleyRoute
    {
        std::vector<ValleyTrack> tracks;
        std::size_t activeTrack = 0;
        TerrainGrid::Ptr heights;
        TerrainGridCache::Ptr cache;
        Clock::time_point nextPrefetch;
        double headingDegrees = 0.0;
        bool scriptChart = false;
        AirspaceQuery airspace;
        SyntheticOverlay overlay;
        AirspaceCue cue;
        std::size_t cueTrack = std::size_t(-1);
        Clock::time_point nextSearch;
        std::unique_ptr<terrain_load::Worker> search;
        std::shared_ptr<GlideInset> glide;
        std::unique_ptr<rocky_replay::GlideReplay> planner;
        rocky_replay::Motion chartPrediction;
    };

    struct ValleyPosition
    {
        double lon, lat, heading;
    };

    //! Walk the ancestor chain and bounded neighbor rings. The callback returns false to cancel the walk.
    template<class Radius, class Visit>
    bool visitInitialTiles(const TileKey& anchor, Radius radiusAt, Visit visit)
    {
        for (unsigned level = 0; level <= anchor.level; ++level)
        {
            const auto center = anchor.createAncestorKey(level);
            const int radius = radiusAt(level);
            for (int y = -radius; y <= radius; ++y)
            {
                const auto row = std::int64_t(center.y) + y;
                if (row < 0 || row >= center.profile.numTiles(level).y) continue;
                for (int x = -radius; x <= radius; ++x)
                    if (!visit(center.createNeighborKey(x, y))) return false;
            }
        }
        return true;
    }

    //! One elevation worker writes the pins. The frame owner only releases its reference.
    //! These are visual layer images. No analysis blocks or derived heightfields enter this cache.
    struct InitialTerrain
    {
        static constexpr std::size_t pinLimit = 20u * 1024u * 1024u;
        struct Pins
        {
            std::array<Image::Ptr, 74> images{};
            std::size_t count = 0;
            std::shared_ptr<std::atomic<std::size_t>> peak = std::make_shared<std::atomic<std::size_t>>(0u);

            //! Keep the decoded tile alive for the weak resident cache. Never retain indirect image storage.
            void retain(const Image::Ptr& image)
            {
                if (!image || count == images.size() || dynamic_cast<const Mosaic*>(image.get())) return;
                const auto size = image->sizeInBytes();
                const auto bytes = peak->load(std::memory_order_relaxed);
                if (size == 0 || size > pinLimit - bytes) return;
                images[count++] = image;
                peak->store(bytes + size, std::memory_order_relaxed);
            }
        };

        std::shared_ptr<Pins> pins;
        std::shared_ptr<std::atomic<std::size_t>> peak;
        jobs::future<bool> elevation, relief;
        Clock::time_point deadline;

        //! Drop the warm-up references without joining workers or touching their array contents.
        void release()
        {
            elevation.reset();
            relief.reset();
            pins.reset();
        }
    };

    //! On one existing forecast worker, warm at most 6 + 2*9 + 2*25 local keys during graphics setup.
    //! Only direct base rasters participate. Cache misses and cancellations leave normal paging authoritative.
    template<class LayerType>
    jobs::future<bool> primeTerrain(const std::shared_ptr<LayerType>& layer, const TileKey& anchor, IOOptions options,
        Clock::time_point deadline, std::weak_ptr<InitialTerrain::Pins> pins = {})
    {
        if (!layer || !layer->isOpen() || !layer->prefetch.value() || layer->tileSize.value() > 257u ||
            !anchor.valid() || anchor.level > 9u || layer->profile != anchor.profile ||
            !layer->uri.has_value() || layer->uri->isRemote()) return {};
        const auto path = std::filesystem::u8path(layer->uri->full());
        std::error_code error;
        if (path.extension() != ".tif" || !std::filesystem::is_regular_file(path, error)) return {};
        options.speculativeTileRead = true;
        options.maxNetworkAttempts = 1;
        auto& scheduler = options.services().jobs;
        auto pool = scheduler.get_pool("rocky::terrain_prefetch", 2u);
        return scheduler.dispatch([options, layer, anchor, pins, deadline](Cancelable& job) {
            const auto io = options.with(job);
            return visitInitialTiles(anchor, [](unsigned level) { return level >= 8 ? 2 : level >= 6 ? 1 : 0; },
                [&](const TileKey& key) {
                    if (job.canceled() || Clock::now() >= deadline) return false;
                    if (layer->mayHaveData(key))
                    {
                        const auto result = layer->createTile(key, io);
                        if (auto owner = pins.lock(); owner && result.ok()) owner->retain(result->image());
                    }
                    return true;
                });
        }, jobs::context{"initial terrain", pool, {}, nullptr});
    }

    //! Warm the initial Mercator chart while the viewer compiles. The single cache worker visits at most
    //! 29 keys per opted-in layer. Missing entries remain ordinary demand reads and never signal readiness.
    jobs::future<bool> primeChart(const FlightMapView& plan, const ValleyPosition& pose, IOOptions options)
    {
        if (!options.services().cartographyCache) return {};
        const auto layers = plan.map->map->layers<ImageLayer>(
            [](auto layer) { return layer->isOpen() && layer->prefetch.value(); });
        if (layers.empty()) return {};
        const auto depth = std::min(12u, plan.map->terrainSettings().maxLevel.value());
        const auto anchor = TileKey::createTileKeyContainingPoint(
            GeoPoint(SRS::WGS84, pose.lon, pose.lat, 0.0), depth, plan.map->profile);
        if (!anchor.valid()) return {};
        options.speculativeTileRead = true;
        options.maxNetworkAttempts = 1;
        auto& scheduler = options.services().jobs;
        auto pool = scheduler.get_pool("rocky::cartography_prefetch", 1u);
        const auto deadline = Clock::now() + std::chrono::seconds(4);
        return scheduler.dispatch([options, layers, anchor, deadline](Cancelable& job) {
            const auto io = options.with(job);
            return visitInitialTiles(anchor,
                [&](unsigned level) { return level > 1 && level + 1 >= anchor.level ? 1 : 0; },
                [&](const TileKey& key) {
                    for (const auto& layer : layers)
                    {
                        if (job.canceled() || Clock::now() >= deadline) return false;
                        if (layer->mayHaveData(key)) static_cast<void>(layer->createTile(key, io));
                    }
                    return true;
                });
        }, jobs::context{"initial chart", pool, [] { return -FLT_MAX; }, nullptr});
    }

    struct Sample
    {
        const char* site;
        const char* phase;
        unsigned replay, frame;
        Clock::time_point begin, end;
        Application::Stats timings;
        std::size_t resident;
        StyledFeatureLayer::Stats vectors;
        unsigned width, height;
        double cameraAgl = std::numeric_limits<double>::quiet_NaN();
        double cameraPitch = std::numeric_limits<double>::quiet_NaN();
        std::uint64_t demGeneration = 0, demResidentBytes = 0;
        std::size_t planResidentTiles = 0;
        TerrainFrameReadiness terrainReadiness, planReadiness;
        std::uint64_t recordSequence = 0;
        double poseFraction = 0.0;
        double heading = std::numeric_limits<double>::quiet_NaN();
        double altitude = std::numeric_limits<double>::quiet_NaN();
        std::chrono::microseconds transition{}, camera{};
        GlideInset::Recorded glide{};
        Clock::time_point sampled{};
    };

    //! Sets the same camera pose for a given normalized position in a replay leg.
    GeoPoint setCamera(MapManipulator& manip, const Site& site, const Leg& leg, double position, double pitch)
    {
        const double t = position * position * (3.0 - 2.0 * position);
        Viewpoint view;
        view.point = GeoPoint(SRS::WGS84, site.lon + leg.startX + t * (leg.endX - leg.startX), site.lat);
        view.pitch = Angle(pitch, Units::DEGREES);
        view.range = Distance(leg.startRange + t * (leg.endRange - leg.startRange), Units::KILOMETERS);
        manip.setViewpoint(view, std::chrono::duration<float>(0));
        return view.position();
    }

    //! Replays the same chart pan and range schedule with the interactive feature catalog visible.
    void setPlanCamera(const FlightMapView& plan, const Site& site, const Leg& leg, double position)
    {
        const auto t = position * position * (3.0 - 2.0 * position);
        const auto rangeKm = leg.startRange + t * (leg.endRange - leg.startRange);
        plan.follow(site.lon + leg.startX + t * (leg.endX - leg.startX), site.lat,
            rangeKm * 1000.0 / FlightMapView::defaultGroundHeightMetres);
    }

    //! Sets an ellipsoidal camera pose from true heading and pitch in the local tangent frame.
    void setEye(vsg::LookAt& view, const SRS& world, double lon, double lat, double height, double heading, double pitch)
    {
        auto eye = GeoPoint(SRS::WGS84, lon, lat, height).transform(world);
        const auto basis = world.topocentricToWorldMatrix(eye);
        const glm::dvec3 forward(std::sin(heading) * std::cos(pitch),
            std::cos(heading) * std::cos(pitch), std::sin(pitch));
        view.eye = to_vsg(eye);
        view.center = view.eye + 1000.0 * to_vsg(glm::dmat3(basis) * forward);
        view.up = to_vsg(glm::dvec3(basis[2]));
    }

    //! Sets the conventional fixed-ellipsoidal-altitude replay camera.
    void setFlightCamera(vsg::LookAt& view, const SRS& world, const Site& site, unsigned leg, double position)
    {
        const auto& from = flightPoses[leg];
        const auto& to = flightPoses[leg + 1];
        const auto lerp = [position](double a, double b) { return a + position * (b - a); };
        setEye(view, world, site.lon + lerp(from.east, to.east), site.lat + lerp(from.north, to.north),
            site.altitude, glm::radians(lerp(from.heading, to.heading)), glm::radians(lerp(from.pitch, to.pitch)));
    }

    //! Returns a point and its tangent heading on the evaluation track.
    ValleyPosition valleyPosition(const ValleyTrack& track, double fraction)
    {
        const double axis = glm::radians(track.axis), angle = glm::radians(360.0 * fraction - 90.0);
        const auto along = track.alongRadius * std::cos(angle), cross = track.crossRadius * std::sin(angle);
        const auto dAlong = -track.alongRadius * std::sin(angle), dCross = track.crossRadius * std::cos(angle);
        const auto east = along * std::sin(axis) + cross * std::cos(axis);
        const auto north = along * std::cos(axis) - cross * std::sin(axis);
        return {track.lon + east / (111320.0 * std::cos(glm::radians(track.lat))), track.lat + north / 111170.0,
            std::atan2(dAlong * std::sin(axis) + dCross * std::cos(axis),
                dAlong * std::cos(axis) - dCross * std::sin(axis))};
    }

    //! Reads bounded, uniquely identified evaluation tracks, preserving file order.
    std::vector<ValleyTrack> readValleyTracks(const std::filesystem::path& path)
    {
        if (path.empty()) return {ValleyTrack{}};
        std::ifstream input(path);
        if (!input || std::filesystem::file_size(path) > 65536)
            throw std::runtime_error("Missing or oversized valley tour file");
        const auto doc = nlohmann::json::parse(input);
        const auto& entries = doc.at("tracks");
        if (!entries.is_array() || entries.empty() || entries.size() > 32)
            throw std::runtime_error("Valley tour must contain 1 to 32 tracks");
        std::vector<ValleyTrack> tracks;
        for (const auto& entry : entries)
        {
            ValleyTrack track;
            track.id = entry.at("id").get<std::string>();
            track.label = entry.at("label").get<std::string>();
            track.lon = entry.at("longitude").get<double>();
            track.lat = entry.at("latitude").get<double>();
            track.axis = entry.at("axis_deg").get<double>();
            track.alongRadius = entry.at("along_radius_m").get<double>();
            track.crossRadius = entry.at("cross_radius_m").get<double>();
            track.agl = entry.value("agl_m", 500.0);
            track.peak = entry.value("peak_agl_m", track.agl);
            if (track.id.empty() || track.id.size() > 40 || track.label.empty() || track.label.size() > 96 ||
                track.id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos ||
                track.label.find_first_of("\r\n\t") != std::string::npos ||
                !std::isfinite(track.lon) || std::abs(track.lon) >= 179.0 ||
                !std::isfinite(track.lat) || std::abs(track.lat) >= 80.0 ||
                !std::isfinite(track.axis) || track.axis < 0.0 || track.axis >= 360.0 ||
                !std::isfinite(track.alongRadius) || track.alongRadius < 50.0 || track.alongRadius > 10000.0 ||
                !std::isfinite(track.crossRadius) || track.crossRadius < 50.0 || track.crossRadius > track.alongRadius ||
                !std::isfinite(track.peak) || track.peak < track.agl || track.peak > 5000.0 ||
                !std::isfinite(track.agl) || track.agl < 100.0 || track.agl > 5000.0 ||
                std::any_of(tracks.begin(), tracks.end(), [&](const auto& t) { return t.id == track.id; }))
                throw std::runtime_error("Invalid valley track: " + track.id);
            tracks.push_back(std::move(track));
        }
        return tracks;
    }

    //! Allocate more replay time to high-curvature segments while preserving the original lap duration.
    //! Replaces arc lengths with elapsed seconds once during route preflight. The caller validates the rate.
    void scheduleTurns(ValleyTrack& track, double duration, double degreesPerSecond)
    {
        std::array<double, ValleyTrack::segments> travel{}, turn{};
        double previous = valleyPosition(track, 0.0).heading;
        double minimum = 0.0;
        for (unsigned i = 0; i < ValleyTrack::segments; ++i)
        {
            travel[i] = track.cumulative[i + 1] - track.cumulative[i];
            const double heading = valleyPosition(track, double(i + 1) / ValleyTrack::segments).heading;
            turn[i] = std::abs(std::remainder(glm::degrees(heading - previous), 360.0)) / degreesPerSecond;
            minimum += turn[i];
            previous = heading;
        }
        if (degreesPerSecond * duration <= 360.0 || minimum >= duration)
            throw std::runtime_error("Turn rate too low for the requested lap duration");

        // Blend translation and rotation continuously, avoiding a speed discontinuity at the turn entry.
        // The total duration increases monotonically with seconds per metre.
        double low = 0.0, high = duration / track.cumulative.back();
        for (unsigned pass = 0; pass < 32; ++pass)
        {
            const double pace = (low + high) * 0.5;
            for (unsigned i = 0; i < ValleyTrack::segments; ++i)
                track.cumulative[i + 1] = track.cumulative[i] + std::hypot(travel[i] * pace, turn[i]);
            if (track.cumulative.back() < duration) low = pace;
            else high = pace;
        }
    }

    //! Opens one terrain service and validates every route before the first window is created.
    ValleyRoute loadValley(const std::filesystem::path& path, std::uint64_t budgetBytes,
        const std::filesystem::path& tour, std::uint64_t sourceLimit)
    {
        auto grid = TerrainGrid::open(path, sourceLimit);
        if (!grid) throw std::runtime_error(grid.error().message);
        ValleyRoute route;
        route.heights = grid.release();
        route.tracks = readValleyTracks(tour);
        if (budgetBytes)
        {
            auto cache = TerrainGridCache::create(route.heights, budgetBytes);
            if (!cache) throw std::runtime_error(cache.error().message);
            route.cache = cache.release();
            // The first pose, rather than the center of the circuit, owns the initial local working set.
            const auto pose = valleyPosition(route.tracks.front(), 0.0);
            route.cache->prefetch(pose.lon, pose.lat, sourceLimit ? 16u * 1024u * 1024u : 0u);
            route.nextPrefetch = Clock::now() + std::chrono::seconds(1);
            std::clog << "Reserved " << route.cache->reservedBytes() << " bytes for the shared DEM cache" << std::endl;
        }
        for (auto& track : route.tracks)
        {
            auto previous = valleyPosition(track, 0.0);
            for (unsigned i = 0; i <= ValleyTrack::segments; ++i)
            {
                const auto pose = valleyPosition(track, double(i) / ValleyTrack::segments);
                if (!std::isfinite(route.heights->sample(pose.lon, pose.lat)))
                    throw std::runtime_error("Route " + track.id + " crosses missing DEM data");
                if (i > 0)
                    track.cumulative[i] = track.cumulative[i - 1] + GeoPoint(SRS::WGS84, previous.lon, previous.lat)
                        .geodesicDistanceTo(GeoPoint(SRS::WGS84, pose.lon, pose.lat)).as(Units::METERS);
                previous = pose;
            }
            std::clog << track.label << " loop " << track.cumulative.back() << " m, "
                << track.agl << " m AGL, level camera" << std::endl;
        }
        return route;
    }

    constexpr auto replayHold = std::chrono::seconds(5);

    //! Configure the terrain-relative view. The pose timestamp belongs to the input sample,
    //! so setup straddling a release boundary cannot consume the next fix with an earlier pose.
    double setValleyCamera(vsg::LookAt& view, const SRS& world, ValleyRoute& route,
        const FlightMapView& plan, double progress, rocky_benchmark::ReplayLog* progressLog = nullptr,
        Clock::time_point stationaryUntil = {}, Clock::time_point poseTime = Clock::now())
    {
        const auto& track = route.tracks[route.activeTrack];
        const auto target = track.cumulative.back() * progress;
        const auto next = std::max(track.cumulative.begin() + 1,
            std::lower_bound(track.cumulative.begin(), track.cumulative.end(), target));
        const auto part = (target - next[-1]) / (*next - next[-1]);
        const auto pose = valleyPosition(track, (next - track.cumulative.begin() - 1 + part) / ValleyTrack::segments);
        const auto now = Clock::now();
        if (route.cache && now >= route.nextPrefetch)
        {
            route.cache->prefetch(pose.lon, pose.lat);
            route.nextPrefetch = now + std::chrono::seconds(1);
        }

        const auto snapshot = route.cache ? route.cache->snapshot() : nullptr;
        if (route.search && now >= route.nextSearch)
        {
            route.nextSearch = now + std::chrono::seconds(1);
            constexpr double halfSpan = 6000.0;
            const auto dx = halfSpan / (111320.0 * std::cos(glm::radians(pose.lat)));
            const auto dy = halfSpan / 111170.0;
            route.search->offer(snapshot, {pose.lon - dx, pose.lat - dy, pose.lon + dx, pose.lat + dy});
        }
        double ground = snapshot ? snapshot->grid->sample(pose.lon, pose.lat) :
            std::numeric_limits<double>::quiet_NaN();
        // Preflight visits the whole demo path, so the mapped samples are warm even before publication.
        if (!std::isfinite(ground))
            ground = route.heights->sample(pose.lon, pose.lat);
        if (!std::isfinite(ground)) throw std::runtime_error("Missing DEM data under the valley camera");
        // Optional smooth climb and descent for a vertical crossing replay. Default tracks retain constant AGL.
        const auto lift = 0.5 - 0.5 * std::cos(glm::two_pi<double>() * progress);
        const double height = ground + track.agl + (track.peak - track.agl) * lift;
        route.headingDegrees = glm::degrees(pose.heading);
        if (route.planner)
        {
            if (stationaryUntil > now && progress == 0.0)
                route.planner->startStationary(stationaryUntil - replayHold, stationaryUntil, route.cache,
                    pose.lon, pose.lat, height, route.headingDegrees);
            route.planner->follow(poseTime, snapshot, pose.lon, pose.lat, height, route.headingDegrees, progress > 0.0);
        }
        route.overlay.lon = pose.lon;
        route.overlay.lat = pose.lat;
        route.overlay.height = height;
        route.overlay.agl = height - ground;
        if (route.airspace)
        {
            const bool reset = route.activeTrack != route.cueTrack;
            if (reset) route.overlay.labels.clear();
            auto nextCue = route.airspace(pose.lon, pose.lat, ground, height, reset);
            if (reset || nextCue.name != route.cue.name || nextCue.state != route.cue.state)
            {
                route.cueTrack = route.activeTrack;
                std::ostringstream line;
                line << "Replay airspace " << (nextCue.state.empty() ? "no resolved volume" : nextCue.name)
                    << " " << nextCue.state
                    << " at " << height - ground << " m AGL, activation unknown\n";
                if (progressLog) progressLog->post(line.str().c_str());
                else std::clog << line.str();
            }
            route.cue = std::move(nextCue);
        }
        setEye(view, world, pose.lon, pose.lat, height, pose.heading, 0.0);
        if (plan.chart) setPlanOwnship(*plan.chart, pose.lon, pose.lat, pose.heading);
        if (plan.map && route.chartPrediction.enabled)
        {
            // Use the aircraft fix even while a touch gesture moves the chart independently.
            const auto fix = GeoPoint(SRS::WGS84, pose.lon, pose.lat, 0.0).transform(plan.map->srs());
            const double scale = 1.0 / std::cos(glm::radians(pose.lat));
            if (fix.valid()) route.chartPrediction.follow(plan.map->terrainSettings(), to_vsg(fix), now, scale);
            else plan.map->terrainSettings().prediction.reset();
        }
        if (route.scriptChart)
        {
            // An independent closed pan/zoom sequence superimposed on the chart's ownship follow.
            const auto theta = glm::two_pi<double>() * progress;
            plan.follow(pose.lon + 0.035 * std::sin(theta), pose.lat, 1.0 - 0.25 * (1.0 - std::cos(theta)));
        }
        else
            plan.follow(pose.lon, pose.lat);
        if (route.glide)
            route.glide->follow(poseTime, pose.lon, pose.lat, height, pose.heading,
                snapshot ? snapshot->grid : nullptr, route.heights);
        return height - ground;
    }

    //! Reports the shared color/vector budget separately from the DEM allocation.
    void reportCartography(const IOOptions& io, std::ostream& out)
    {
        if (RasterPools::active())
        {
            const auto stats = RasterPools::report();
            out << "Raster pools live/peak/slots/acquired/exhausted/invalid";
            for (const auto& p : stats.pools)
                out << ' ' << p.name << '=' << p.live << '/' << p.peak << '/' << p.slots << '/'
                    << p.acquired << '/' << p.exhausted << '/' << p.invalidReleases;
            out << " unsupported=" << stats.unsupported << " decode_failures=" << stats.decodeFailures << '\n';
        }
        if (const auto& cache = io.services().cartographyCache)
        {
            // Match the JSON lookup counter. A competing insert may reuse an entry after a miss.
            const auto s = cache->stats();
            out << "Cartography cache " << s.bytes << '/' << s.budget << " bytes, " << s.tiles << " tiles, "
                << s.foregroundHits << " hits, " << s.prefetched << " prefetched, " << s.prefetchHits << " used" << std::endl;
        }
    }

    //! Takes the same post-frame paging sample in both replay modes. This is render telemetry.
    Sample captureFrame(Application& app, const Window& window, const vsg::View& view, const FlightMapView& plan,
        const ValleyRoute* route, const StyledFeatureLayer* styled, const char* site, const char* phase,
        unsigned replay, unsigned frame, Clock::time_point begin, double agl, double poseFraction)
    {
        const auto end = Clock::now();
        const auto extent = window.vsgWindow->extent2D();
        const auto dem = route && route->cache ? route->cache->snapshot() : nullptr;
        const auto recorded = app.frameCount();
        return {site, phase, replay, frame, begin, end, app.stats, app.mapNode->terrainNode->stats().numResidentTiles,
            styled ? styled->stats() : StyledFeatureLayer::Stats{}, extent.width, extent.height, agl,
            route ? 0.0 : std::numeric_limits<double>::quiet_NaN(), dem ? dem->generation : 0,
            dem ? dem->populatedBytes : 0, plan.map ? plan.map->terrainNode->stats().numResidentTiles : 0,
            plan.map == app.mapNode ? TerrainFrameReadiness{} :
                app.mapNode->terrainNode->frameReadiness(view.viewID, recorded),
            plan.map ? plan.map->terrainNode->frameReadiness(plan.viewID, recorded) : TerrainFrameReadiness{},
            recorded, poseFraction, route ? route->headingDegrees : std::numeric_limits<double>::quiet_NaN(),
            route ? route->overlay.height : std::numeric_limits<double>::quiet_NaN()};
    }

#ifdef __linux__
    //! Keep time-sensitive preview and display work on the same pair, separate from bulk paging.
    cpu_set_t frameCores()
    {
        cpu_set_t viewer;
        CPU_ZERO(&viewer);
        // Keep one spare scheduling choice when desktop or driver work preempts the viewer.
        CPU_SET(6, &viewer);
        CPU_SET(7, &viewer);
        return viewer;
    }
#endif

    //! After the first frame, presentation and helper threads already have their own inherited CPU set.
    void assignFrameCores()
    {
#ifdef __linux__
        const auto viewer = frameCores();
        if (sched_setaffinity(0, sizeof(viewer), &viewer) != 0)
            throw std::runtime_error("Cannot apply RK3588 frame affinity");
#endif
    }

    //! Pace frame starts using steady time. A late frame resets the deadline, so stalls never trigger catch-up bursts.
    struct FramePacer
    {
        Clock::duration period{};
        Clock::time_point next{};
        bool assignCores;

        //! A zero rate preserves the unpaced benchmark path.
        FramePacer(unsigned fps, bool radxaScheduling) : assignCores(radxaScheduling)
        {
            if (fps) period = std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1.0 / fps));
        }

        //! Let the window system start on the background mask before narrowing the frame thread to CPUs 6 and 7.
        bool frame(Application& app)
        {
            if (!app.frame()) return false;
            if (assignCores)
            {
                assignFrameCores();
                assignCores = false;
            }
            return true;
        }

        //! Wait before reading flight state so the viewer receives the newest available pose.
        Clock::time_point start()
        {
            if (period == Clock::duration::zero()) return Clock::now();
            if (next != Clock::time_point{}) std::this_thread::sleep_until(next);
            const auto now = Clock::now();
            next = now + period;
            return now;
        }
    };

    //! Filter CPU scheduling jitter in simulated camera motion only. All workload and sample timestamps stay on wall time.
    struct ReplayClock
    {
        double rate = 0.0;
        double poseSeconds = 0.0;
        double first = 0.0, last = 1.0;

        //! Follow wall time with a short phase correction. Reset at track changes or if presentation stalls.
        double sample(double elapsed)
        {
            if (rate == 0.0 || elapsed <= 0.0 || poseSeconds == 0.0)
                return poseSeconds = std::max(0.0, elapsed);
            const double step = 1.0 / rate;
            const double predicted = poseSeconds + step;
            const double error = elapsed - predicted;
            // Under overload follow actual time. Never feed an earlier pose to the map after a short frame.
            const double next = std::abs(error) > 3.0 * step ? elapsed : predicted + error / 12.0;
            return poseSeconds = std::max(next, poseSeconds);
        }
    };

    //! Repeats the selected tracks. An optional bounded capture shares the finite replay sample format.
    bool loopValley(Application& app, const Window& window, const vsg::View& sceneView, vsg::LookAt& view,
        const SRS& world, ValleyRoute& route, const FlightMapView& plan, const StyledFeatureLayer* styled,
        unsigned legSeconds, unsigned targetLaps, FramePacer& pacer, ReplayClock motion, std::vector<Sample>& samples,
        bool interactiveCapture, bool afterAcquire, rocky_replay::Motion& prediction, InitialTerrain& initial)
    {
        auto start = Clock::now();
        const double lapSeconds = 3.0 * legSeconds;
        // A clip retains the full lap's speed and includes no stationary frames between repetitions.
        const bool clipped = motion.first > 0.0 || motion.last < 1.0;
        const double duration = (motion.last - motion.first) * lapSeconds;
        const bool continuous = !clipped && route.tracks.size() == 1;
        double orbitStart = 0.0;
        double settleSeconds = clipped ? 0.0 : replayHold.count();
        std::uint64_t completedLaps = 0;
        unsigned frame = 0;
        if (targetLaps)
        {
            const auto planned = static_cast<std::size_t>((replayHold.count() + 3 * legSeconds) * targetLaps) * 120;
            samples.reserve(std::min(maxLoopSamples, planned));
        }
        LoopWatchdog watchdog;
        rocky_benchmark::ReplayLog progressLog;
        rocky_panel::ReplayControls controls(targetLaps && !interactiveCapture ? nullptr : plan.chart.get());
        auto previous = start;
        bool holding = false;
        bool firstFrame = true;
        std::clog << "Continuous valley flythrough, " << duration << " seconds per replay, "
            << route.tracks.size() << " tracks" << std::endl;
        std::clog << "Starting " << route.tracks.front().label << std::endl;
        for (;;)
        {
            const auto begin = pacer.start();
            // Prime the first stationary camera before realization. On later frames the optional hook
            // reads controls and computes the pose only after the swapchain image is available.
            const bool late = afterAcquire && !firstFrame;
            bool finished = false;
            Clock::time_point sampled{}, cameraStart{}, cameraEnd{};
            double elapsed = 0.0, lapProgress = 0.0, agl = 0.0;
#ifdef __linux__
            std::optional<SceneSubmission> submission;
#endif
            const auto updatePose = [&] {
                sampled = late ? Clock::now() : begin;
                if (holding) start += sampled - previous;
                previous = sampled;
                const bool paused = controls.update(route.tracks[route.activeTrack].label, progressLog);
                elapsed = std::chrono::duration<double>(sampled - start).count();
                double pose = (holding ? motion.poseSeconds : motion.sample(elapsed - settleSeconds)) - orbitStart;
                holding = paused;
                if (continuous ? pose >= duration : elapsed >= settleSeconds + duration)
                {
                    ++completedLaps;
                    // Sample before resetting the track. Only the diagnostic worker may wait on the log sink.
                    std::ostringstream report;
                    report << route.tracks[route.activeTrack].label << " completed lap " << completedLaps << '\n';
                    reportCartography(app.io(), report);
                    if (route.search) route.search->report(report);
                    if (route.glide) route.glide->report(report);
                    progressLog.post(report.str().c_str());
                    if (targetLaps && completedLaps >= targetLaps)
                    {
                        finished = true;
                        if (!late) return;
                        // The last acquisition owns a real image. Submit the final pose before stopping.
                        --completedLaps;
                        pose = duration;
                    }
                    else
                        frame = 0;
                    if (!finished && continuous)
                    {
                        // Carry the filtered clock across a closed orbit. A display period rarely divides
                        // a lap exactly, and restarting at zero would discard the remainder at every crossing.
                        pose = std::fmod(pose, duration);
                        orbitStart = motion.poseSeconds - pose;
                    }
                    else if (!finished)
                    {
                        const auto nextTrack = (route.activeTrack + 1) % route.tracks.size();
                        settleSeconds = clipped || nextTrack == route.activeTrack ? 0.0 : replayHold.count();
                        // Site changes and the wrap of a single clipped track are both discontinuities.
                        if (route.planner) route.planner->revoke();
                        if (route.glide) route.glide->follow(sampled, 0, 0, 0, 0, nullptr, nullptr);
                        route.nextPrefetch = route.nextSearch = sampled;
                        if (nextTrack != route.activeTrack)
                        {
                            route.activeTrack = nextTrack;
                            progressLog.post(("Starting " + route.tracks[nextTrack].label + "\n").c_str());
                        }
                        start = sampled;
                        elapsed = 0.0;
                        pose = motion.poseSeconds = 0.0;
                    }
                }
                cameraStart = targetLaps ? Clock::now() : sampled;
                lapProgress = std::min(motion.last, motion.first + pose / lapSeconds);
                // The replay owns an exact stationary pose during the initial hold, even through viewer compilation.
                const auto stationaryUntil = firstFrame && !clipped ?
                    start + replayHold : Clock::time_point{};
                agl = setValleyCamera(view, world, route, plan, lapProgress, &progressLog, stationaryUntil, sampled);
                firstFrame = false;
                // Only a scheduled discontinuity has a known future center. Real flight continues using
                // the aircraft-centered cache. A pause keeps the original generation active.
                if (!clipped && !continuous && route.cache && route.nextPrefetch != Clock::time_point::max() &&
                    (!targetLaps || completedLaps + 1 < targetLaps) && elapsed + 4.0 >= settleSeconds + duration)
                {
                    const auto nextTrack = (route.activeTrack + 1) % route.tracks.size();
                    const auto nextPose = valleyPosition(route.tracks[nextTrack], 0.0);
                    route.cache->stage(nextPose.lon, nextPose.lat);
                    route.nextPrefetch = Clock::time_point::max();
                }
                prediction.follow(app.mapNode->terrainSettings(), view.eye, sampled);
                cameraEnd = targetLaps ? Clock::now() : sampled;
#ifdef __linux__
                submission.emplace(app, sceneView, plan, sampled, paused || elapsed < settleSeconds);
#endif
            };
            if (!late)
            {
                updatePose();
                if (finished) return true;
            }
            const bool submitted = late ? app.frameAfterAcquire(updatePose) : pacer.frame(app);
            if (submitted && sampled == Clock::time_point{})
                throw std::runtime_error("Continuous replay skipped input sampling");
            // End sampling even when the chart was skipped or recorded on another thread.
            if (route.planner) route.planner->releasePreview(route.cache);
            if (!submitted)
            {
                if (app.viewer->active())
                    throw std::runtime_error("Inn Valley flythrough could not acquire the next display frame");
                return !targetLaps;
            }
            if (initial.pins && (Clock::now() >= initial.deadline ||
                app.mapNode->terrainNode->frameReadiness(sceneView.viewID, app.frameCount()).pagingComplete()))
                initial.release();
            if (targetLaps)
            {
                if (samples.size() == maxLoopSamples)
                    throw std::runtime_error("Continuous replay exceeded the frame capture limit");
                const auto phase = elapsed < settleSeconds ? 0u : 1u + std::min(2u, unsigned(lapProgress * 3.0));
                samples.push_back(captureFrame(app, window, sceneView, plan, &route, styled,
                    route.tracks[route.activeTrack].id.c_str(), valleyPhases[phase],
                    static_cast<unsigned>(completedLaps), frame++, begin, agl, lapProgress));
                auto& sample = samples.back();
                if (route.glide && plan.chart && recordedPlanChart(*plan.chart, sample.recordSequence))
                    sample.glide = route.glide->recorded();
                sample.sampled = sampled;
                sample.transition = std::chrono::duration_cast<std::chrono::microseconds>(cameraStart - sampled);
                sample.camera = std::chrono::duration_cast<std::chrono::microseconds>(cameraEnd - cameraStart);
            }
            watchdog.frameCompleted();
            if (finished) return true;
        }
    }

    //! Writes raw timings after the route so result I/O cannot stall it.
    bool writeSamples(const std::filesystem::path& path, const std::vector<Sample>& samples)
    {
        std::ofstream out(path);
        out << "site,phase,replay,frame,monotonic_ns,wall_us,frame_us,events_us,update_us,record_us,present_us,"
               "resident_tiles,vector_reads,vector_hits,vector_tiles_built,vector_features,vector_cache_bytes,"
               "width,height,camera_agl_m,camera_pitch_deg,dem_generation,dem_resident_bytes,plan_resident_tiles,"
               "synthetic_drawn,synthetic_waiting_children,synthetic_waiting_data,synthetic_inherited,"
               "synthetic_no_elevation,synthetic_nodata,synthetic_paging_ready,"
               "plan_drawn,plan_waiting_children,plan_waiting_data,plan_inherited,"
               "plan_no_elevation,plan_nodata,plan_paging_ready,record_sequence,pose_fraction,"
               "camera_heading_deg,camera_altitude_m,loop_transition_us,loop_camera_us,"
               "synthetic_requested,synthetic_failed,synthetic_filled,synthetic_resampled,"
               "plan_requested,plan_failed,plan_filled,plan_resampled,"
               "synthetic_native_covered,synthetic_native_attributed,synthetic_edm,synthetic_flm,"
               "synthetic_edited,synthetic_infilled,synthetic_interpolated,synthetic_hem_complete,"
               "plan_native_covered,plan_native_attributed,plan_edm,plan_flm,"
               "plan_edited,plan_infilled,plan_interpolated,plan_hem_complete,"
               "glide_state,glide_generation,glide_capture_us,glide_marks,glide_relief,"
               "glide_decision,glide_requested,glide_prior,glide_published,glide_first_published,glide_acquire_us,"
               "sample_ns\n";
        out.precision(17);
        for (const auto& s : samples)
        {
            using std::chrono::duration_cast;
            out << s.site << ',' << s.phase << ',' << s.replay << ',' << s.frame << ','
                << duration_cast<std::chrono::nanoseconds>(s.begin.time_since_epoch()).count() << ','
                << duration_cast<std::chrono::microseconds>(s.end - s.begin).count() << ','
                << s.timings.frame.count() << ',' << s.timings.events.count() << ',' << s.timings.update.count() << ','
                << s.timings.record.count() << ',' << s.timings.present.count() << ',' << s.resident << ','
                << s.vectors.reads << ',' << s.vectors.hits << ',' << s.vectors.tilesBuilt << ','
                << s.vectors.features << ',' << s.vectors.cacheBytes << ',' << s.width << ',' << s.height << ','
                << s.cameraAgl << ',' << s.cameraPitch << ',' << s.demGeneration << ',' << s.demResidentBytes << ','
                << s.planResidentTiles;
            for (const auto& view : {s.terrainReadiness, s.planReadiness})
                out << ',' << view.drawn << ',' << view.awaitingSubdivision << ',' << view.awaitingData << ','
                    << view.inheritedElevation << ',' << view.noElevation << ',' << view.elevationWithNoData
                    << ',' << view.pagingComplete();
            out << ',' << s.recordSequence << ',' << s.poseFraction << ',' << s.heading << ',' << s.altitude
                << ',' << s.transition.count() << ',' << s.camera.count();
            for (const auto& view : {s.terrainReadiness, s.planReadiness})
                out << ',' << view.requestedElevation << ',' << view.failedLoads << ',' << view.filledElevation
                    << ',' << view.resampledElevation;
            for (const auto& view : {s.terrainReadiness, s.planReadiness})
            {
                const TerrainGrid::Quality quality{view.nativeQuality};
                out << ',' << view.nativeCovered << ',' << view.nativeAttributed
                    << ',' << quality.editingCodes() << ',' << quality.fillingCodes()
                    << ',' << quality.edited() << ',' << quality.filled() << ',' << quality.interpolated()
                    << ',' << (quality.hasHeightError() && view.nativeAttributed == view.drawn);
            }
            const auto sampleTime = s.sampled == Clock::time_point{} ? s.begin : s.sampled;
            out << ',' << s.glide.state << ',' << s.glide.generation << ',' << s.glide.captureUs << ','
                << s.glide.marks << ',' << s.glide.relief << ',' << s.glide.decision << ',' << s.glide.requested
                << ',' << s.glide.prior << ',' << s.glide.published << ',' << s.glide.firstPublished
                << ',' << s.glide.acquireUs << ',' << duration_cast<std::chrono::nanoseconds>(sampleTime.time_since_epoch()).count() << '\n';
        }
        out.close();
        return static_cast<bool>(out);
    }

    //! Configure the visual sampler before scene compilation. The pinned analysis grid remains independent.
    void configureRelief(Application& app, const TerrainGrid& grid, const std::string& path,
        const std::string& profile, bool compact, bool prepared)
    {
#ifdef ROCKY_HAS_GDAL
        auto map = app.mapNode->map;
        auto& terrain = app.mapNode->terrainSettings();
        if (!terrain.syntheticWaterMask.value() || map->layers<ImageLayer>().size() != 1)
            throw std::runtime_error("Relief requires a synthetic scene with one water material");
        std::unique_ptr<GDALDataset, decltype(&GDALClose)> image(
            static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_ReadOnly)), GDALClose);
        const auto usage = image ? image->GetMetadataItem("ROCKY_USAGE") : nullptr;
        if (!usage || std::string_view(usage) != "synthetic-relief-v1" || image->GetRasterCount() != 3 ||
            !image->GetSpatialRef() || !image->GetSpatialRef()->IsGeographic())
            throw std::runtime_error("Expected a synthetic-relief-v1 geographic material from prepare-relief.py");
        for (int band = 1; band <= 3; ++band)
            if (image->GetRasterBand(band)->GetRasterDataType() != GDT_Byte)
                throw std::runtime_error("Expected byte relief channels");

        // A plausible-looking material for a neighbouring region must never override the water mask.
        const auto bounds = grid.bounds();
        const auto crs = image->GetSpatialRef()->GetAuthorityCode(nullptr);
        double gt[6]{};
        if (!crs || std::string_view(crs) != "4326" || image->GetGeoTransform(gt) != CE_None ||
            gt[2] != 0.0 || gt[4] != 0.0 ||
            !(std::abs(gt[1] - grid.longitudeStep()) < 1e-12 && std::abs(gt[5] + grid.latitudeStep()) < 1e-12 &&
              std::abs(gt[0] + gt[1] * 0.5 - bounds.west) < 1e-9 &&
              std::abs(gt[3] + gt[5] * 0.5 - bounds.north) < 1e-9 &&
              std::abs(gt[0] + gt[1] * (image->GetRasterXSize() - 0.5) - bounds.east) < 1e-9 &&
              std::abs(gt[3] + gt[5] * (image->GetRasterYSize() - 0.5) - bounds.south) < 1e-9))
            throw std::runtime_error("Relief sample grid does not match the terrain pack");

        std::shared_ptr<GDALImageLayer> material = prepared ?
            std::make_shared<rocky_replay::PreparedGDALImageLayer>() : GDALImageLayer::create();
        material->name = "Synthetic terrain relief";
        material->uri = URI(path);
        material->interpolation = Interpolation::Bilinear;
        // Only the visual RGB relief and water texture changes. Keep the terrain mesh and DEM grids intact.
        if (compact) material->tileSize = 128u;
        map->setLayers(map->layers([](Layer::ConstPtr layer) {
            return dynamic_cast<const ImageLayer*>(layer.get()) == nullptr;
        }));
        map->add(material);
        auto& defines = app.vsgcontext->shaderCompileSettings->defines;
        defines.insert("ROCKY_RELIEF_MATERIAL");
        if (profile != "baseline") defines.insert("ROCKY_ENHANCED_RELIEF");
        if (profile == "enhanced-depth") defines.insert("ROCKY_RELIEF_DEPTH");
#else
        throw std::runtime_error("Synthetic relief requires GDAL");
#endif
    }

    //! Opt-in RK3588 replay profile. Apply before creating the window so presentation inherits the fast cores.
    void configureRadxaScheduling(Application& app)
    {
#ifdef __linux__
        cpu_set_t allowed, render, loaders;
        if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0)
            throw std::runtime_error("Cannot read the process CPU affinity");
        CPU_ZERO(&render);
        CPU_ZERO(&loaders);
        for (int cpu = 0; cpu < 8; ++cpu)
        {
            if (!CPU_ISSET(cpu, &allowed))
                throw std::runtime_error("RK3588 scheduling requires access to CPUs 0 through 7");
            if (cpu >= 4 && cpu < 7) CPU_SET(cpu, &render);
            if (cpu < 6) CPU_SET(cpu, &loaders);
        }
        if (sched_setaffinity(0, sizeof(render), &render) != 0)
            throw std::runtime_error("Cannot apply RK3588 render affinity");

        // Install before any tile workers start. Leave CPUs 6 and 7 free of bulk paging.
        app.io().services().jobs.set_thread_name_function([loaders](const char* name)
        {
            detail::setThreadName(name);
            const std::string_view pool(name);
            if (pool == "rocky::terrain_loader" || pool == "rocky::cartography_prefetch" || pool == "rocky::terrain_prefetch")
            {
                if (sched_setaffinity(0, sizeof(loaders), &loaders) != 0)
                    std::clog << "Cannot apply RK3588 tile affinity to " << name << std::endl;
            }
        });
#else
        static_cast<void>(app);
        throw std::runtime_error("RK3588 scheduling requires Linux");
#endif
    }

    //! Opens the benchmark map and runs timed replays or leaves the Inn Valley flythrough looping.
    int run(int argc, char** argv)
    {
        // Keep the cold path on the same monotonic time base as the supervisor's flip receipts.
        const auto entered = Clock::now();
        vsg::CommandLine args(&argc, argv);
        std::string output, siteName = "all", valleyDEM, surveyPath, tourPath, airspacePath, planPath, planOnlyPath;
        unsigned width = 1920, height = 1080, frames = 180, replays = 2, legSeconds = 0, targetLaps = 0;
        unsigned workers = 0, tileCache = std::numeric_limits<unsigned>::max();
        int windowX = 0, windowY = 0;
        unsigned demCacheMiB = static_cast<unsigned>(TerrainGridCache::defaultBudget / (1024u * 1024u));
        unsigned cartographyCacheMiB = 0;
        unsigned mappingMiB = 0;
        args.read("--dem-source-mib", mappingMiB);
        double cameraPitch = -70.0, wideRange = 6.0, closeRange = 0.9;
        std::string texture = "off";
        args.read("--terrain-texture", texture);
        const bool radxaScheduling = args.read("--rk3588-scheduling");
        const bool metricGrid = args.read("--metric-grid");
        unsigned fpsLimit = 0;
        double turnRate = 0.0;
        const bool paceTurns = args.read("--turn-rate", turnRate);
        ReplayClock motion;
        const bool filterReplay = args.read("--replay-hz", motion.rate);
        const bool clipReplay = args.read("--lap-window", motion.first, motion.last);
        std::string reliefPath, terrainProfile = "baseline";
        args.read("--fps-limit", fpsLimit);
        args.read("--terrain-profile", terrainProfile);
        const bool primeView = args.read("--prime-view");
        const bool compactRelief = args.read("--compact-relief");
        const bool relief = args.read("--relief-material", reliefPath);
        std::string visualDirectory, visualRevision;
        const bool compactOverview = args.read("--compact-overview");
        unsigned visualHalo = 0;
        const bool setHalo = args.read("--visual-halo", visualHalo);
        const bool prepared = args.read("--prepared-visual", visualDirectory, visualRevision);
        unsigned prepareLevel = 0;
        const bool prepare = args.read("--prepare-visual", prepareLevel);
        double west = 0.0, south = 0.0, east = 0.0, north = 0.0;
        const bool visualBounds = args.read("--visual-bounds", west, south, east, north);
        float gridMinutes = 0.5f;
        float chartPixelsPerMm = 96.0f / 25.4f;
        const bool terrainOnly = args.read("--terrain-only");
        const bool flight = args.read("--flight");
        const bool valley = args.read("--valley-dem", valleyDEM);
        std::string policy = valley || flight ? "aircraft" : "camera";
        std::string cacheReport;
        args.read("--prefetch-policy", policy);
        args.read("--cache-report", cacheReport);
        const bool fixedRaster = args.read("--fixed-raster-pools");
        rocky_replay::Motion prediction;
        prediction.enabled = policy == "aircraft";
        const bool survey = args.read("--survey-visual", surveyPath);
        const bool loop = args.read("--loop");
        const bool tour = args.read("--valley-tour", tourPath);
        const bool airspace = args.read("--airspace-pack", airspacePath);
        const bool baseDistance = args.read("--airspace-base-readout");
        const bool sideMap = args.read("--side-map", planPath);
        const bool insetMap = args.read("--inset-map", planPath);
        const bool planOnly = args.read("--plan-replay", planOnlyPath);
        if (!loop && std::getenv("ROCKY_PANEL_TRANSPORT") &&
            (flight || valley || planOnly || !std::getenv("ROCKY_KMS_CSV")))
            throw std::runtime_error("Supervised finite mode requires the panel map benchmark and flip receipts");
        const bool glideInset = args.read("--glide-inset");
        const bool chartUI = !args.read("--no-chart-ui");
        const bool unmanagedWindow = args.read("--unmanaged-window");
        const bool scriptChart = args.read("--script-chart");
        const bool sharedSearch = args.read("--shared-astar");
        std::string glideProfile, landingData;
        const bool profile = args.read("--glide-profile", glideProfile);
        const bool regionPreview = args.read("--glide-region", glideProfile);
        const bool planner = profile || regionPreview;
        const bool inventory = args.read("--landing-data", landingData);
        double safetyHeight = 100.0;
        const bool setHeight = args.read("--safety-height-m", safetyHeight);
        const bool alternateSites = args.read("--alternate-sites");
        const bool gpuProfile = args.read("--gpu-profile");
        const bool haveOutput = args.read("--output", output);
        const bool boundedLoop = args.read("--laps", targetLaps);
        const bool interactiveCapture = args.read("--interactive-capture");
        const bool afterAcquire = args.read("--sample-after-acquire");
        args.read("--site", siteName);
        args.read("--width", width);
        args.read("--height", height);
        args.read("--window-x", windowX);
        args.read("--window-y", windowY);
        args.read("--frames-per-leg", frames);
        args.read("--replays", replays);
        args.read("--seconds-per-leg", legSeconds);
        args.read("--camera-pitch", cameraPitch);
        args.read("--chart-pixels-per-mm", chartPixelsPerMm);
        const bool configureGrid = args.read("--synthetic-grid-minutes", gridMinutes);
        const bool configureMapRanges = args.read("--map-ranges", wideRange, closeRange);
        args.read("--workers", workers);
        args.read("--tile-cache", tileCache);
        unsigned chartTileCache = 0;
        const bool overrideChartCache = args.read("--chart-tile-cache", chartTileCache);
        const bool configureDemCache = args.read("--dem-cache-mib", demCacheMiB);
        const bool configureCartography = args.read("--cartography-cache-mib", cartographyCacheMiB);
        const auto selected = selectSites(siteName, valley);
        if (args.errors() || selected.empty() || (configureDemCache && !valley) ||
            (metricGrid && (!valley || configureGrid)) ||
            (texture != "off" && (terrainProfile == "baseline" ||
                (texture != "light" && texture != "standard" && texture != "strong"))) ||
            (paceTurns && (!loop || !std::isfinite(turnRate) || turnRate <= 0.0 || turnRate > 360.0)) ||
            (clipReplay && (!loop || !(0.0 <= motion.first && motion.first < motion.last && motion.last <= 1.0))) ||
            (filterReplay && (!loop || !std::isfinite(motion.rate) || motion.rate < 20.0 || motion.rate > 240.0)) ||
            (policy != "off" && policy != "camera" && policy != "aircraft") ||
            (primeView && (!loop || !valley || !prediction.enabled)) ||
            (compactOverview && (!loop || !valley)) || (setHalo && (!prepare || visualHalo > 16)) ||
            (prepared && (!relief || visualDirectory.empty() || visualRevision.empty())) ||
            (prepare && (!prepared || !loop || boundedLoop || prepareLevel > 18)) || (visualBounds != prepare) ||
            fpsLimit > 240 || (compactRelief && !relief) || (relief && (!valley || reliefPath.empty())) ||
            (terrainProfile != "baseline" && (!relief ||
                (terrainProfile != "enhanced" && terrainProfile != "enhanced-depth"))) ||
            !std::isfinite(gridMinutes) || gridMinutes < 0.0f || gridMinutes > 60.0f ||
            mappingMiB > 4096 || (mappingMiB && !valley) ||
            (fixedRaster && cartographyCacheMiB > 256) ||
            cartographyCacheMiB > 4096 || std::uint64_t(cartographyCacheMiB) * 1048576u > SIZE_MAX ||
            (configureMapRanges && (flight || valley || !std::isfinite(wideRange) || !std::isfinite(closeRange) ||
                wideRange > 10000.0 || wideRange < closeRange || closeRange <= 0.0)) ||
            (loop && (!valley || gpuProfile || haveOutput != boundedLoop)) ||
            (tour && (!loop || tourPath.empty())) ||
            (afterAcquire && (!loop || !valley)) ||
            (interactiveCapture && (!boundedLoop || !sideMap || !chartUI || !std::getenv("ROCKY_COCKPIT_SESSION"))) ||
            (boundedLoop && (!loop || targetLaps == 0 || targetLaps > 100)) ||
            ((!loop || boundedLoop) && (!haveOutput || output.empty())) ||
            (survey && (!valley || surveyPath.empty())) ||
            (valley && (flight || valleyDEM.empty())) || (airspace && (!valley || airspacePath.empty())) ||
            (baseDistance && !airspace) || (glideInset && !sideMap) ||
            (planOnly && (flight || valley || terrainOnly || planOnlyPath.empty())) ||
            ((scriptChart || overrideChartCache) && !sideMap && !insetMap) ||
            (overrideChartCache && chartTileCache == std::numeric_limits<unsigned>::max()) ||
            ((sharedSearch || planner) && (!valley || demCacheMiB == 0)) ||
            (planner && glideProfile.empty()) || (regionPreview && (!glideInset || !loop || profile)) ||
            (profile && (cacheReport.empty() || (loop && !boundedLoop))) ||
            (inventory && (!planner || landingData.empty())) ||
            (setHeight && !glideInset && !planner) || !std::isfinite(safetyHeight) || safetyHeight < 0 ||
            (!cacheReport.empty() && cacheReport == output) ||
            !std::isfinite(chartPixelsPerMm) || chartPixelsPerMm < 1.0f || chartPixelsPerMm > 24.0f ||
            ((sideMap || insetMap) && (!valley || (sideMap && insetMap) || planPath.empty() || width < 2 || height < 2)) ||
            width == 0 || height == 0 ||
            width > 8192 || height > 8192 || frames < 2 || frames > 10000 || replays == 0 || replays > 20 ||
            workers > 64 || legSeconds > 60 || !std::isfinite(cameraPitch) || cameraPitch < -90.0 || cameraPitch > -5.0)
        {
            std::cerr << "Usage: rocky_benchmark (--map MAP | --plan-replay MAP) "
                      << "(--output CSV | --loop [--laps 1..100 --output CSV [--interactive-capture]]) "
                      << "[--site SITE] [--sample-after-acquire] "
                      << "(all, berlin, zurich, austria, or an Austrian replay name) "
                      << "[--width PIXELS --height PIXELS --frames-per-leg N --replays N] "
                      << "[--seconds-per-leg N] [--camera-pitch DEGREES] [--map-ranges WIDE_KM CLOSE_KM] "
                      << "[--synthetic-grid-minutes MINUTES] [--fps-limit 0..240] [--replay-hz 20..240] "
                      << "[--turn-rate DEGREES_PER_SECOND] [--lap-window FIRST_FRACTION LAST_FRACTION] "
                      << "[--relief-material TIFF [--compact-relief]] [--prime-view] "
                      << "[--compact-overview] [--prepared-visual DIR REVISION "
                      << "[--prepare-visual LEVEL --visual-bounds W S E N [--visual-halo N]]] "
                      << "[--terrain-texture off|light|standard|strong] [--metric-grid] "
                      << "[--terrain-profile baseline|enhanced|enhanced-depth] "
                      << "[--rk3588-scheduling] [--workers N --tile-cache N --chart-tile-cache N] "
                      << "[--fixed-raster-pools] "
                      << "[--cartography-cache-mib N] [--prefetch-policy off|camera|aircraft] [--cache-report JSON] "
                      << "[--terrain-only] [--flight | --valley-dem PACK [--valley-tour JSON] [--survey-visual TIFF] "
                      << "[--airspace-pack PACK [--airspace-base-readout]] [--dem-cache-mib N] [--dem-source-mib N]] "
                      << "[--side-map MAP [--glide-inset] | --inset-map MAP] [--script-chart] [--no-chart-ui] "
                      << "[--chart-pixels-per-mm PX] [--shared-astar] [--unmanaged-window] "
                      << "[--glide-profile JSON | --glide-region JSON] [--landing-data JSON] [--safety-height-m N] "
                      << "[--window-x X] [--window-y Y] "
                      << "[--alternate-sites] [--gpu-profile]\n";
            return 2;
        }

        const auto initializing = Clock::now();
        if (fixedRaster && !RasterPools::enable())
            throw std::runtime_error("Fixed raster pools unavailable for this build or process");
        FramePacer pacer(fpsLimit, radxaScheduling);
        std::clog << "Terrain profile " << terrainProfile << ", frame limit " << fpsLimit << " (0 = off)\n";
#ifdef ROCKY_HEADLESS_PANEL
        const bool panel = std::getenv("ROCKY_PANEL_TRANSPORT") != nullptr;
        Application app(panel ? makeChartViewer() : vsg::Viewer::create(), argc, argv,
            panel ? Application::Systems::MapOnly : Application::Systems::Default);
#elif defined(ROCKY_CHART_XINPUT)
        const bool touchChart = chartUI && (sideMap || insetMap || planOnly);
        Application app(touchChart ? makeChartViewer() : vsg::Viewer::create(), argc, argv);
#else
        Application app(argc, argv);
#endif
        if (app.commandLineStatus.failed()) throw std::runtime_error(app.commandLineStatus.error().message);
        if (radxaScheduling)
        {
            configureRadxaScheduling(app);
            // Select the fixed forecast pool size on first use, after installing the affinity hook.
            if (prediction.enabled)
                app.io().services().jobs.get_pool("rocky::terrain_prefetch", 3u);
        }
        if (valley) app.vsgcontext->shaderCompileSettings->defines.insert("ROCKY_RELATIVE_TERRAIN");
        auto& defines = app.vsgcontext->shaderCompileSettings->defines;
        if (metricGrid || texture != "off") defines.insert("ROCKY_GROUND_DETAIL");
        if (texture != "off") defines.insert("ROCKY_GRAIN_TEXTURE");
        const auto* audit = std::getenv("ROCKY_TERRAIN_AUDIT");
        if (audit && std::string_view(audit) == "1" && std::getenv("ROCKY_PANEL_TRANSPORT") &&
            interactiveCapture && sideMap && width == 1200 && height == 1920)
            defines.insert("ROCKY_TERRAIN_AUDIT");
        if (metricGrid) defines.insert("ROCKY_METRIC_GRID");
        if (texture == "standard") defines.insert("ROCKY_GRAIN_STANDARD");
        if (texture == "light") defines.insert("ROCKY_GRAIN_LIGHT");
        if (texture == "strong") defines.insert("ROCKY_GRAIN_STRONG");
        if (configureCartography)
        {
            const auto configured = app.io().services().from_json(
                "{\"cartographyCacheMiB\":" + std::to_string(cartographyCacheMiB) + "}");
            if (configured.failed()) throw std::runtime_error(configured.error().string());
        }
        if (valley || planOnly)
            app.vsgcontext->setMeteredUpdateBudget(32, 1800);
        const auto planConfig = planOnly ? configurePlanMap(app, *app.mapNode, planOnlyPath) : nlohmann::json{};
        auto map = app.mapNode->map;
        if (!planOnly && !map->layer<ElevationLayer>()) throw std::runtime_error("The benchmark map needs a DEM layer");
        auto styled = map->layer<StyledFeatureLayer>();
        if (terrainOnly)
        {
            const auto preserveMaterial = app.mapNode->terrainSettings().syntheticWaterMask.value();
            map->setLayers(map->layers([preserveMaterial](Layer::ConstPtr layer) {
                return dynamic_cast<const VectorTileLayer*>(layer.get()) == nullptr &&
                    (preserveMaterial || dynamic_cast<const ImageLayer*>(layer.get()) == nullptr);
            }));
            styled.reset();
        }
        else if (!styled && !map->layer<ImageLayer>() && !app.mapNode->terrainSettings().syntheticColor.value())
            throw std::runtime_error("The full benchmark needs a cartographic layer");
        auto& terrain = app.mapNode->terrainSettings();
        if (configureGrid || (valley && !terrain.syntheticGridMinutes.has_value()))
            terrain.syntheticGridMinutes = gridMinutes;
        const auto world = app.mapNode->srs();
        const auto opening = Clock::now();
        std::optional<ValleyRoute> valleyRoute;
        // One startup task owns all mutable airspace objects until the viewer joins it before compilation.
        struct AirspaceScene
        {
            vsg::ref_ptr<vsg::Node> node;
            AirspaceQuery query;
            std::vector<SyntheticMark> marks;
            AirspaceGeometryStats stats;
        };
        std::future<AirspaceScene> buildingAirspace;
        vsg::ref_ptr<vsg::Group> airspaceRoot;
        if (airspace)
        {
            buildingAirspace = std::async(std::launch::async,
                [world, path = std::filesystem::u8path(airspacePath), baseDistance, paths = app.vsgcontext->searchPaths]
                {
                    AirspaceScene result;
                    result.node = makeAirspaceWalls(world, path, result.query, result.marks, baseDistance,
                        paths, &result.stats);
                    return result;
                });
        }
        AirspaceGeometryStats airspaceStats;
        ElevationLayer::Ptr nativeElevation;
#ifdef ROCKY_HAS_GDAL
        std::shared_ptr<rocky_replay::PreparedGDALElevationLayer> baseRaster;
        std::shared_ptr<rocky_replay::PreparedGDALImageLayer> materialRaster;
        const auto visualRoot = std::filesystem::u8path(visualDirectory);
#endif
        if (valley)
        {
            if (!world.isGeocentric() || !terrain.syntheticColor.value())
                throw std::runtime_error("The valley replay requires a geocentric synthetic vision map");
            valleyRoute = loadValley(std::filesystem::u8path(valleyDEM), demCacheMiB * 1024ull * 1024ull,
                std::filesystem::u8path(tourPath), std::uint64_t(mappingMiB) * 1024u * 1024u);
            if (paceTurns)
            {
                for (auto& track : valleyRoute->tracks)
                    scheduleTurns(track, 3.0 * (legSeconds ? legSeconds : 30u), turnRate);
            }
            if (relief) configureRelief(app, *valleyRoute->heights, reliefPath, terrainProfile, compactRelief, prepared);
#ifdef ROCKY_HAS_GDAL
            if (compactOverview)
            {
                // Change only the background raster. The native and survey readers below keep their own grids.
                const auto source = map->layer<GDALElevationLayer>();
                if (!source || map->layers<GDALElevationLayer>().size() != 1 || source->isOpen())
                    throw std::runtime_error("Compact overview requires one unopened GDAL elevation layer");
                source->tileSize = 65u;
            }
            if (prepared)
            {
                // Only replace the visual background before adding analysis and national survey layers.
                // Keep the original URI resolution context and the exact map layer ordering.
                auto layers = map->layers();
                const auto source = map->layer<GDALElevationLayer>();
                materialRaster = std::dynamic_pointer_cast<rocky_replay::PreparedGDALImageLayer>(map->layer<GDALImageLayer>());
                if (!source || !materialRaster || map->layers<GDALElevationLayer>().size() != 1)
                    throw std::runtime_error("Prepared visuals require one GDAL base elevation and one relief layer");
                baseRaster = std::make_shared<rocky_replay::PreparedGDALElevationLayer>(source->to_json(), app.io());
                baseRaster->uri = source->uri;
                for (auto& layer : layers)
                    if (layer == source) layer = baseRaster;
                if (!prepare)
                {
                    baseRaster->setPreparedVisual(visualRoot / "elevation.rkv", visualRevision);
                    materialRaster->setPreparedVisual(visualRoot / "relief.rkv", visualRevision);
                }
                map->setLayers(std::move(layers));
            }
#else
            if (compactOverview) throw std::runtime_error("Compact overview requires GDAL");
#endif
            valleyRoute->scriptChart = scriptChart;
            if (!terrain.prefetchMargin.has_value()) terrain.prefetchMargin = 2400.0f;
            if (sharedSearch) valleyRoute->search = std::make_unique<terrain_load::Worker>();
            if (planner)
                valleyRoute->planner = std::make_unique<rocky_replay::GlideReplay>(
                    std::filesystem::u8path(glideProfile), std::filesystem::u8path(landingData), safetyHeight, regionPreview,
                    boundedLoop && !cacheReport.empty());
#ifdef __linux__
            if (radxaScheduling && regionPreview && valleyRoute->planner)
                valleyRoute->planner->assignWorkerCores(frameCores());
#endif
            nativeElevation = makeTerrainGridElevationLayer(valleyRoute->heights, valleyRoute->cache);
            if (terrain.tileSize == 33u && terrain.maxLevel == 13u)
            {
                // A 33-vertex patch replaces four 17-vertex patches. Retain all the original DEM
                // sample locations, including the shared edges, one quadtree level earlier.
                nativeElevation->tileSize = 129u;
                nativeElevation->minLevel = 10u;
                nativeElevation->maxDataLevel = 13u;
            }
            // Keep coverage independent of the currently resident cache window.
            if (!tour)
            {
                constexpr double radiusMetres = 16000.0;
                const auto& track = valleyRoute->tracks.front();
                const auto dx = radiusMetres / (111320.0 * std::cos(glm::radians(track.lat)));
                const auto dy = radiusMetres / 111170.0;
                nativeElevation->crop = GeoExtent(SRS::WGS84, track.lon - dx, track.lat - dy,
                    track.lon + dx, track.lat + dy);
            }
            map->add(nativeElevation);
            if (survey)
            {
#ifdef ROCKY_HAS_GDAL
                // Only the visual stack gets the survey layer. Glide, search and AGL retain the pinned analysis pack.
                auto detail = GDALElevationLayer::create();
                detail->name = "Survey terrain (visual only)";
                detail->uri = URI(surveyPath);
                detail->interpolation = Interpolation::Bilinear;
                detail->tileSize = nativeElevation->tileSize.value();
                detail->minLevel = 11u;
                detail->maxDataLevel = nativeElevation->maxDataLevel.value();
                map->add(detail);
#else
                throw std::runtime_error("Survey relief requires GDAL");
#endif
            }
            if (airspace)
            {
                // Reserve its draw order now. Only the viewer writes to the live scene graph.
                airspaceRoot = vsg::Group::create();
                app.scene->addChild(airspaceRoot);
            }
        }
        const auto layersReady = Clock::now();
        // Application constructs the primary terrain before the replay selects its shader variants.
        // Finalize its descriptor layout before the first viewer compile, including the grain sampler.
        if (valley) app.mapNode->terrainNode->rebuildRenderPipeline(app.vsgcontext);
#ifdef ROCKY_HAS_GDAL
        // Only enable predictive base reads for ordinary local GeoTIFFs in the offline benchmark.
        if (prediction.enabled)
        {
            for (const auto& layer : map->layers<TileLayer>())
            {
                const auto* raster = dynamic_cast<const GDAL_detail::Options*>(layer.get());
                if (raster && raster->uri.has_value() && !raster->uri->isRemote() && !layer->prefetch.has_value())
                {
                    const auto path = std::filesystem::u8path(raster->uri->full());
                    if (path.extension() == ".tif" && std::filesystem::is_regular_file(path))
                        layer->prefetch = true;
                }
            }
        }
#endif
        auto opened = map->openAllLayers(app.io());
        if (opened.failed()) throw std::runtime_error(opened.error().message);
        InitialTerrain initial;
#ifdef ROCKY_HAS_GDAL
        if (prepare)
        {
            // Operate offline in a fresh directory. Only a verified pair can be selected at installation.
            if (!std::filesystem::create_directory(visualRoot))
                throw std::runtime_error("Expected a new visual output directory");
            const rocky_replay::PreparedVisualOptions options{
                west, south, east, north, prepareLevel, visualRevision, visualHalo};
            std::string error;
            if (!baseRaster->prepareVisual(visualRoot / "elevation.rkv", options, app.io(), error) ||
                !materialRaster->prepareVisual(visualRoot / "relief.rkv", options, app.io(), error))
                throw std::runtime_error("Visual preparation failed: " + error);
            return 0;
        }
        if (loop && prediction.enabled && valleyRoute && primeView)
        {
            const auto first = valleyPosition(valleyRoute->tracks.front(), 0.0);
            const auto anchor = TileKey::createTileKeyContainingPoint(
                GeoPoint(SRS::WGS84, first.lon, first.lat, 0.0), 9u, app.mapNode->profile);
            initial.deadline = Clock::now() + std::chrono::seconds(4);
            initial.pins = std::make_shared<InitialTerrain::Pins>();
            initial.peak = initial.pins->peak;
            initial.elevation = primeTerrain(
                map->layer<GDALElevationLayer>(), anchor, app.io(), initial.deadline, initial.pins);
            if (relief && app.io().services().cartographyCache)
                initial.relief = primeTerrain(map->layer<GDALImageLayer>(), anchor, app.io(), initial.deadline);
        }
#endif
        if (workers) terrain.concurrency = workers;
        if (policy == "off")
        {
            terrain.prefetchMargin = 0.0f;
            terrain.prefetchNearby = false;
        }
        else if (prediction.enabled && !terrain.prefetchMargin.has_value()) terrain.prefetchMargin = 1800.0f;
        if (tileCache != std::numeric_limits<unsigned>::max()) terrain.tileCacheSize = tileCache;
        app.renderContinuously = true;
        auto traits = vsg::WindowTraits::create(windowX, windowY, width, height,
            tour ? "Rocky Valley Tour" : valley ? "Rocky Inn Valley evaluation replay" : "Rocky map evaluation replay");
        traits->decoration = false;
        traits->overrideRedirect = unmanagedWindow;
#ifdef __linux__
        // The interactive copy path can use two images. Direct KMS raises this to its surface minimum.
        const auto* lowLatency = std::getenv("ROCKY_PRESENT_LOW_LATENCY");
        const auto* present = std::getenv("ROCKY_X11_PRESENT");
        const bool paced = std::getenv("ROCKY_PANEL_FD") || (present && std::string_view(present) == "1");
        if (paced && lowLatency && std::string_view(lowLatency) == "1")
            traits->swapchainPreferences.imageCount = 2;
#endif
#ifdef ROCKY_HEADLESS_PANEL
        auto& window = panel ? app.display.addWindow(traits, makePanelWindow) : app.display.addWindow(traits);
#elif defined(ROCKY_CHART_XINPUT)
        auto& window = touchChart ?
            app.display.addWindow(traits, ChartTouchWindow::make) : app.display.addWindow(traits);
#else
        auto& window = app.display.addWindow(traits);
#endif
        if (terrain.syntheticColor.value())
            window.view(0).renderGraph->setClearValues({{0.22f, 0.43f, 0.65f, 1.0f}});
        auto view = window.view(0).vsgView;
        auto manip = MapManipulator::get(view);
        if (!manip) throw std::runtime_error("No map manipulator was created");
        const auto windowReady = Clock::now();
        FlightMapView plan;
        jobs::future<bool> initialChart;
        if (planOnly)
            plan = makeFullPlanView(app, window, planOnlyPath, planConfig, chartPixelsPerMm, chartUI);
        else if (sideMap || insetMap)
        {
            plan = addFlightMapView(app, window, planPath, insetMap,
                sideMap, chartPixelsPerMm, chartUI);
            // Retain the secondary view's render resources independently of the source data cache.
            if (overrideChartCache) plan.map->terrainSettings().tileCacheSize = chartTileCache;
            valleyRoute->chartPrediction.enabled = prediction.enabled;
            if (prediction.enabled)
                initialChart = primeChart(plan, valleyPosition(valleyRoute->tracks.front(), 0.0), app.io());
            if (policy == "off")
            {
                plan.map->terrainSettings().prefetchMargin = 0.0f;
                plan.map->terrainSettings().prefetchNearby = false;
            }
        }
        if (sideMap)
        {
            // A fixed still-air demo model. The same pinned DEM also supplies the synthetic view.
            auto glide = glideInset ? std::make_shared<GlideInset>(20.0, safetyHeight, regionPreview) : nullptr;
            valleyRoute->glide = glide;
            setPlanChartOverlay(*plan.chart,
                [glide, regionPreview, route = &*valleyRoute, tour, camera = view->camera, last = std::size_t(-1),
                    caption = PlanChartRenderer::Text{},
                    previous = AirspaceCue{}, name = PlanChartRenderer::Text{}, state = PlanChartRenderer::Text{}]
                (PlanChartRenderer& draw, VkExtent2D extent) mutable
                {
                    if (glide)
                        glide->draw(draw, extent, regionPreview ? route->planner.get() : nullptr,
                            regionPreview && route->cache ? route->cache->snapshot() : nullptr);
                    if (tour && last != route->activeTrack)
                    {
                        last = route->activeTrack;
                        const auto& title = route->tracks[last].label;
                        caption = draw.layout(title, draw.capitalPixels(24));
                        const auto available = extent.height > extent.width ? extent.width : extent.width / 2;
                        if (caption.size.x + 96.0 + 8.5 * draw.capitalPixels(20) > available)
                            caption = draw.layout(title.substr(0, title.find(" / ")), draw.capitalPixels(20));
                    }
                    using Renderer = PlanChartRenderer;
                    const bool portrait = extent.height > extent.width;
                    const auto sceneWidth = portrait ? extent.width : extent.width / 2;
                    const auto sceneHeight = portrait ? extent.height / 2 : extent.height;
                    if (tour && caption.size.x + 96.0 + 8.5 * draw.capitalPixels(20) <= sceneWidth)
                    {
                        const auto corner = caption.size + Renderer::Point(48, 42);
                        draw.rectangle({20, 20}, corner, Renderer::rgba(21, 33, 45, 235));
                        draw.text({34, 31}, caption, Renderer::rgba(255, 255, 255));
                    }
                    const auto& cue = route->cue;
                    route->overlay.draw(draw, *camera, {sceneWidth, sceneHeight}, *route->heights, cue,
                        sceneHeight - (cue.state.empty() ? 15.0 : draw.capitalPixels(20) * 4.5));
                    if (cue.state.empty()) return;
                    if (cue.name != previous.name || cue.state != previous.state)
                    {
                        name = draw.layout(cue.name, draw.capitalPixels(20));
                        state = draw.layout("SIM  " + cue.state + "   ACT?", draw.capitalPixels(20));
                        previous = cue;
                    }
                    const auto width = std::max(name.size.x, state.size.x) + 32.0;
                    const auto height = name.size.y + state.size.y + 38.0;
                    const auto base = sceneHeight - 22.0;
                    if (width > sceneWidth - 40.0 || base - height < caption.size.y + 50.0) return;
                    if (glide && glide->covers(20, base - height, 20 + width, base, extent)) return;
                    draw.rectangle({20, base - height}, {20 + width, base}, Renderer::rgba(18, 35, 54, 222));
                    draw.text({36, base - height + 12}, name, Renderer::rgba(183, 221, 255));
                    draw.text({36, base - state.size.y - 12}, state, Renderer::rgba(255, 255, 255));
                },
                [glide](double left, double top, double right, double bottom, VkExtent2D extent)
                {
                    return glide && glide->covers(left, top, right, bottom, extent);
                },
                [owner = std::this_thread::get_id(), route = &*valleyRoute, regionPreview]
                {
                    // Check the DEM after the chart's last possible geometry fallback. A threaded
                    // traversal defers this to the frame owner after recording joins.
                    if (regionPreview && std::this_thread::get_id() == owner)
                        route->planner->releasePreview(route->cache, true);
                });

        }
        vsg::ref_ptr<vsg::LookAt> flightView;
        if (flight || valley)
        {
            auto& handlers = app.viewer->getEventHandlers();
            handlers.erase(std::remove(handlers.begin(), handlers.end(), manip), handlers.end());
            flightView = vsg::LookAt::create();
            view->camera->viewMatrix = flightView;
            const auto viewport = view->camera->getViewport();
            view->camera->projectionMatrix = vsg::Perspective::create(44.0, viewport.width / viewport.height, 15.0, 450000.0);
        }

        app.mapNode->terrainNode->setFrameReadinessTracking(true);
        if (plan.map)
            plan.map->terrainNode->setFrameReadinessTracking(true);
        const auto chartReady = Clock::now();
        if (buildingAirspace.valid())
        {
            auto result = buildingAirspace.get();
            airspaceRoot->addChild(result.node);
            valleyRoute->airspace = std::move(result.query);
            valleyRoute->overlay.marks = std::move(result.marks);
            airspaceStats = result.stats;
        }
        const auto overlaysReady = Clock::now();
        // Sample counters off the timed path. The finite and bounded-loop modes use the same schema.
        const auto reportCaches = [&](const std::vector<Sample>& captured) {
            if (cacheReport.empty()) return;
            nlohmann::json extra;
            extra["vsg_end"] = rocky_replay::deviceReport(window.vsgWindow->getDevice());
            extra["prediction"] = prediction.report();
            if (valleyRoute && plan.map) extra["chart_prediction"] = valleyRoute->chartPrediction.report();
            if (plan.chart)
            {
                const auto c = planChartGeometryCacheStats(*plan.chart);
                extra["chart_airspace"] = {
                    {"hits", c.hits}, {"dynamic_frames", c.dynamicFrames},
                    {"hit_rate", rocky_replay::hitRate(c.hits, c.dynamicFrames)},
                    {"builds", c.builds}, {"evictions", c.evictions},
                    {"upload_bytes", c.uploadBytes}, {"retained_gpu_bytes", c.retainedGpuBytes},
                    {"peak_retained_gpu_bytes", c.peakRetainedGpuBytes},
                    {"preparation_ns", c.preparationNanoseconds}, {"max_preparation_ns", c.maxPreparationNanoseconds}
                };
            }
            if (valleyRoute)
            {
                const auto source = valleyRoute->heights->mappingStats();
                extra["dem_source"] = {
                    {"file_bytes", source.fileBytes}, {"index_bytes", source.indexBytes},
                    {"capacity_bytes", source.capacityBytes}, {"mapped_bytes", source.mappedBytes},
                    {"hits", source.hits}, {"misses", source.misses}, {"evictions", source.evictions},
                    {"failures", source.failures}
                };
            }
            if (valleyRoute && valleyRoute->planner) extra["glide"] = valleyRoute->planner->results();
            if (glideInset) extra["inset_safety_height_m"] = safetyHeight;
            if (!captured.empty())
            {
                using std::chrono::duration_cast;
                using std::chrono::nanoseconds;
                const auto& first = captured.front();
                const auto& last = captured.back();
                const auto us = [](auto d) { return duration_cast<std::chrono::microseconds>(d).count(); };
                extra["startup"] = {
                    {"entered_us", us(entered.time_since_epoch())}, {"arguments_us", us(initializing - entered)},
                    {"compact_overview", compactOverview}, {"prime_view", primeView},
                    {"compact_relief", compactRelief},
                    {"visual_pin_limit_bytes", primeView ? InitialTerrain::pinLimit : 0u},
                    {"visual_pin_peak_bytes", initial.peak ? initial.peak->load(std::memory_order_relaxed) : 0u},
                    {"application_us", us(opening - initializing)}, {"package_us", us(layersReady - opening)},
                    {"window_us", us(windowReady - layersReady)}, {"chart_us", us(chartReady - windowReady)},
                    {"airspace_wait_us", us(overlaysReady - chartReady)}, {"preroll_us", us(first.begin - overlaysReady)},
                    {"first_return_us", us(first.end - entered)},
                    {"first_frame_us", us(first.end - first.begin)}, {"first_timed_viewer_us", first.timings.frame.count()}
                };
                extra["capture"] = {
                    {"frames", captured.size()},
                    {"first_monotonic_ns", duration_cast<nanoseconds>(first.begin.time_since_epoch()).count()},
                    {"last_monotonic_ns", duration_cast<nanoseconds>(last.begin.time_since_epoch()).count()},
                    {"first_record_sequence", first.recordSequence}, {"last_record_sequence", last.recordSequence}
                };
            }
#ifdef ROCKY_HAS_GDAL
            if (baseRaster && materialRaster)
            {
                // Count backend activity separately from hits in the in-memory tile caches.
                const auto counters = [](const rocky_replay::PreparedVisualStats& s) {
                    return nlohmann::json{{"hits", s.hits}, {"misses", s.misses}, {"bytes", s.readBytes},
                        {"errors", s.errors}, {"entries", s.entries}, {"index_bytes", s.indexBytes}};
                };
                extra["prepared_visual"] = {{"elevation", counters(baseRaster->preparedVisualStats())},
                    {"relief", counters(materialRaster->preparedVisualStats())}, {"revision", visualRevision},
                    {"base_posts", baseRaster->tileSize.value()}, {"base_max_level", baseRaster->maxDataLevel.value()},
                    {"relief_max_level", materialRaster->maxDataLevel.value()}};
            }
#endif
            rocky_replay::report(cacheReport, policy, *app.mapNode->terrainNode,
                plan.map ? plan.map->terrainNode.get() : nullptr, app.io().services().cartographyCache,
                valleyRoute ? valleyRoute->cache : nullptr, airspaceStats, extra);
        };
        const auto tracePath = std::getenv("ROCKY_BENCHMARK_TRACE");
        if (!gpuProfile && tracePath && *tracePath)
            app.viewer->instrumentation = FrameAdvanceTrace::create();
        if (loop)
        {
            std::vector<Sample> samples;
            const auto complete = loopValley(app, window, *view, *flightView, world, *valleyRoute, plan,
                styled.get(), legSeconds ? legSeconds : 30u, targetLaps, pacer, motion, samples,
                interactiveCapture, afterAcquire, prediction, initial);
            reportCaches(samples);
            if (boundedLoop && !writeSamples(output, samples))
                throw std::runtime_error("Could not write continuous benchmark CSV");
            return complete ? 0 : 4;
        }

        vsg::ref_ptr<vsg::Profiler> profiler;
        if (gpuProfile)
        {
            auto settings = vsg::Profiler::Settings::create();
            settings->log_size = 262144;
            profiler = vsg::Profiler::create(settings);
            app.viewer->assignInstrumentation(profiler);
        }

        const auto legs = mapLegs(wideRange, closeRange);
        std::vector<Sample> samples;
        const auto framesPerLeg = legSeconds ? legSeconds * 60 + 1 : frames;
        samples.reserve(selected.size() * replays * legs.size() * framesPerLeg);
        std::vector<std::pair<unsigned, unsigned>> schedule;
        for (unsigned site = 0; site < selected.size(); ++site)
            for (unsigned replay = 0; replay < replays; ++replay)
                schedule.emplace_back(site, replay);
        if (alternateSites)
            std::stable_sort(schedule.begin(), schedule.end(),
                [](const auto& lhs, const auto& rhs) { return lhs.second < rhs.second; });

        bool complete = true;
        for (const auto& [siteIndex, replay] : schedule)
        {
            const auto& site = selected[siteIndex];
            for (unsigned index = 0; index < legs.size(); ++index)
            {
                const auto& leg = legs[index];
                const auto* phase = valley ? valleyPhases[index] : flight ? flightPhases[index] : leg.name;
                const unsigned duration = valley && index == 0 ? std::min(5u, legSeconds) : legSeconds;
                std::clog << site.name << " replay " << replay + 1 << '/' << replays << ' ' << phase << std::endl;
                const auto legStart = Clock::now();
                for (unsigned frame = 0; duration || frame < frames; ++frame)
                {
                    const auto begin = pacer.start();
                    const double position = duration ?
                        std::min(1.0, std::chrono::duration<double>(begin - legStart).count() / duration) :
                        double(frame) / (frames - 1);
                    auto agl = std::numeric_limits<double>::quiet_NaN();
                    if (valley)
                        agl = setValleyCamera(*flightView, world, *valleyRoute, plan,
                            index ? (index - 1 + position) / 3.0 : 0.0);
                    else if (flight) setFlightCamera(*flightView, world, site, index, position);
                    else if (planOnly) setPlanCamera(plan, site, leg, position);
                    else
                    {
                        // The map-only control has no simulated aircraft. Use the ground track of its focal point.
                        const auto point = setCamera(*manip, site, leg, position, cameraPitch);
                        if (prediction.enabled) prediction.follow(terrain, to_vsg(point.transform(world)), begin);
                    }
                    if (flight || valley) prediction.follow(terrain, flightView->eye, begin);
#ifdef __linux__
                    // The manipulator installs the final LookAt during update. Read it at submission, after record.
                    SceneSubmission submission(app, *view, plan, begin, index == 0);
#endif
                    if (!pacer.frame(app)) { complete = false; break; }
                    samples.push_back(captureFrame(app, window, *view, plan, valley ? &*valleyRoute : nullptr,
                        styled.get(), site.name, phase, replay, frame, begin, agl,
                        valley ? (index ? (index - 1 + position) / 3.0 : 0.0) : position));
                    if (position == 1.0) break;
                }
                if (!complete) break;
            }
            if (!complete) break;
        }

        if (profiler)
        {
            app.viewer->deviceWaitIdle();
            profiler->finish();
            std::ofstream report(output + ".vsg.txt");
            profiler->log->report(report);
            report.close();
            if (!report) throw std::runtime_error("Could not write VSG profile");
        }
        reportCaches(samples);
        if (!writeSamples(output, samples)) throw std::runtime_error("Could not write benchmark CSV");
        reportCartography(app.io(), std::clog);
        if (valleyRoute && valleyRoute->search) valleyRoute->search->report(std::clog);
        if (valleyRoute && valleyRoute->glide) valleyRoute->glide->report(std::clog);
        if (styled && styled->stats().features == 0)
        {
            std::cerr << "No styled vector features were built. Check the dataset and replay length.\n";
            return 3;
        }
        return complete ? 0 : 4;
    }
}

//! Reports Vulkan and workload errors to the invoking benchmark runner.
int main(int argc, char** argv)
{
    try { return run(argc, argv); }
    catch (const vsg::Exception& e) { std::cerr << e.message << " (VkResult " << e.result << ")\n"; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; }
    return 1;
}
