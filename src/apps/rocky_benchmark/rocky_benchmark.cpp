#include <rocky/rocky.h>
#include <rocky/StyledFeatureLayer.h>
#include <vsg/utils/Profiler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace ROCKY_NAMESPACE;

namespace
{
    using Clock = std::chrono::steady_clock;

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

    struct Leg
    {
        const char* name;
        double startX, endX, startRange, endRange;
    };

    constexpr std::array<Leg, 4> legs{{
        {"settle", -0.006, -0.006, 6.0, 6.0},
        {"pan", -0.006, 0.006, 6.0, 6.0},
        {"zoom", 0.006, 0.006, 6.0, 0.9},
        {"return", 0.006, -0.006, 0.9, 6.0}
    }};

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
    };

    //! Sets the same camera pose for a given normalized position in a replay leg.
    void setCamera(MapManipulator& manip, const Site& site, const Leg& leg, double position, double pitch)
    {
        const double t = position * position * (3.0 - 2.0 * position);
        Viewpoint view;
        view.point = GeoPoint(SRS::WGS84, site.lon + leg.startX + t * (leg.endX - leg.startX), site.lat);
        view.pitch = Angle(pitch, Units::DEGREES);
        view.range = Distance(leg.startRange + t * (leg.endRange - leg.startRange), Units::KILOMETERS);
        manip.setViewpoint(view, std::chrono::duration<float>(0));
    }

    //! Sets an ellipsoidal aircraft position and true heading, independent of orbit distance or terrain picking.
    void setFlightCamera(vsg::LookAt& view, const SRS& world, const Site& site, unsigned leg, double position)
    {
        const auto& from = flightPoses[leg];
        const auto& to = flightPoses[leg + 1];
        const auto lerp = [position](double a, double b) { return a + position * (b - a); };
        auto eye = GeoPoint(SRS::WGS84, site.lon + lerp(from.east, to.east),
            site.lat + lerp(from.north, to.north), site.altitude).transform(world);
        const auto basis = world.topocentricToWorldMatrix(eye);
        const auto heading = glm::radians(lerp(from.heading, to.heading));
        const auto pitch = glm::radians(lerp(from.pitch, to.pitch));
        const glm::dvec3 forward(std::sin(heading) * std::cos(pitch),
            std::cos(heading) * std::cos(pitch), std::sin(pitch));
        view.eye = to_vsg(eye);
        view.center = view.eye + 1000.0 * to_vsg(glm::dmat3(basis) * forward);
        view.up = to_vsg(glm::dvec3(basis[2]));
    }

    //! Writes raw timings after the route so result I/O cannot stall it.
    bool writeSamples(const std::filesystem::path& path, const std::vector<Sample>& samples)
    {
        std::ofstream out(path);
        out << "site,phase,replay,frame,monotonic_ns,wall_us,frame_us,events_us,update_us,record_us,present_us,"
               "resident_tiles,vector_reads,vector_hits,vector_tiles_built,vector_features,vector_cache_bytes,"
               "width,height\n";
        for (const auto& s : samples)
        {
            using std::chrono::duration_cast;
            out << s.site << ',' << s.phase << ',' << s.replay << ',' << s.frame << ','
                << duration_cast<std::chrono::nanoseconds>(s.begin.time_since_epoch()).count() << ','
                << duration_cast<std::chrono::microseconds>(s.end - s.begin).count() << ','
                << s.timings.frame.count() << ',' << s.timings.events.count() << ',' << s.timings.update.count() << ','
                << s.timings.record.count() << ',' << s.timings.present.count() << ',' << s.resident << ','
                << s.vectors.reads << ',' << s.vectors.hits << ',' << s.vectors.tilesBuilt << ','
                << s.vectors.features << ',' << s.vectors.cacheBytes << ',' << s.width << ',' << s.height << '\n';
        }
        out.close();
        return static_cast<bool>(out);
    }

    //! Opens the benchmark map and runs the requested fixed-length camera replays.
    int run(int argc, char** argv)
    {
        vsg::CommandLine args(&argc, argv);
        std::string output, siteName = "all";
        unsigned width = 1920, height = 1080, frames = 180, replays = 2, legSeconds = 0;
        unsigned workers = 0, tileCache = std::numeric_limits<unsigned>::max();
        double cameraPitch = -70.0;
        const bool terrainOnly = args.read("--terrain-only");
        const bool flight = args.read("--flight");
        const bool alternateSites = args.read("--alternate-sites");
        const bool gpuProfile = args.read("--gpu-profile");
        const bool haveOutput = args.read("--output", output);
        args.read("--site", siteName);
        args.read("--width", width);
        args.read("--height", height);
        args.read("--frames-per-leg", frames);
        args.read("--replays", replays);
        args.read("--seconds-per-leg", legSeconds);
        args.read("--camera-pitch", cameraPitch);
        args.read("--workers", workers);
        args.read("--tile-cache", tileCache);
        std::vector<Site> selected;
        for (const auto& site : sites)
            if (siteName == "all" || siteName == site.name) selected.push_back(site);
        if (!haveOutput || output.empty() || selected.empty() || width == 0 || height == 0 ||
            width > 8192 || height > 8192 || frames < 2 || frames > 10000 || replays == 0 || replays > 20 ||
            workers > 64 || legSeconds > 60 || !std::isfinite(cameraPitch) || cameraPitch < -90.0 || cameraPitch > -5.0)
        {
            std::cerr << "Usage: rocky_benchmark --map MAP --output CSV [--site all|berlin|zurich|innsbruck] "
                      << "[--width PIXELS --height PIXELS --frames-per-leg N --replays N] "
                      << "[--seconds-per-leg N] [--camera-pitch DEGREES] [--workers N --tile-cache N] "
                      << "[--terrain-only] [--flight] [--alternate-sites] [--gpu-profile]\n";
            return 2;
        }

        Application app(argc, argv);
        if (app.commandLineStatus.failed()) throw std::runtime_error(app.commandLineStatus.error().message);
        auto map = app.mapNode->map;
        if (!map->layer<ElevationLayer>()) throw std::runtime_error("The benchmark map needs a DEM layer");
        auto styled = map->layer<StyledFeatureLayer>();
        if (terrainOnly)
        {
            map->setLayers(map->layers([](Layer::ConstPtr layer) {
                return dynamic_cast<const VectorTileLayer*>(layer.get()) == nullptr &&
                    dynamic_cast<const ImageLayer*>(layer.get()) == nullptr;
            }));
            styled.reset();
        }
        else if (!styled && !map->layer<ImageLayer>() && !app.mapNode->terrainSettings().syntheticColor.value())
            throw std::runtime_error("The full benchmark needs a cartographic layer");
        auto opened = map->openAllLayers(app.io());
        if (opened.failed()) throw std::runtime_error(opened.error().message);
        auto& terrain = app.mapNode->terrainSettings();
        if (workers) terrain.concurrency = workers;
        if (tileCache != std::numeric_limits<unsigned>::max()) terrain.tileCacheSize = tileCache;
        app.renderContinuously = true;
        auto traits = vsg::WindowTraits::create(0, 0, width, height,
            "Rocky DACH benchmark | This dataset is produced by Google | openAIP");
        traits->decoration = false;
        auto& window = app.display.addWindow(traits);
        if (terrain.syntheticColor.value())
            window.view(0).renderGraph->setClearValues({{0.22f, 0.43f, 0.65f, 1.0f}});
        auto view = window.view(0).vsgView;
        auto manip = MapManipulator::get(view);
        if (!manip) throw std::runtime_error("No map manipulator was created");
        vsg::ref_ptr<vsg::LookAt> flightView;
        const auto world = app.mapNode->srs();
        if (flight)
        {
            auto& handlers = app.viewer->getEventHandlers();
            handlers.erase(std::remove(handlers.begin(), handlers.end(), manip), handlers.end());
            flightView = vsg::LookAt::create();
            view->camera->viewMatrix = flightView;
            view->camera->projectionMatrix = vsg::Perspective::create(44.0, double(width) / height, 15.0, 450000.0);
        }

        vsg::ref_ptr<vsg::Profiler> profiler;
        if (gpuProfile)
        {
            auto settings = vsg::Profiler::Settings::create();
            settings->log_size = 262144;
            profiler = vsg::Profiler::create(settings);
            app.viewer->assignInstrumentation(profiler);
        }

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
                const auto* phase = flight ? flightPhases[index] : leg.name;
                std::clog << site.name << " replay " << replay + 1 << '/' << replays << ' ' << phase << std::endl;
                const auto legStart = Clock::now();
                for (unsigned frame = 0; legSeconds || frame < frames; ++frame)
                {
                    auto begin = Clock::now();
                    const double position = legSeconds ?
                        std::min(1.0, std::chrono::duration<double>(begin - legStart).count() / legSeconds) :
                        double(frame) / (frames - 1);
                    if (flight) setFlightCamera(*flightView, world, site, index, position);
                    else setCamera(*manip, site, leg, position, cameraPitch);
                    if (!app.frame()) { complete = false; break; }
                    auto end = Clock::now();
                    const auto extent = window.vsgWindow->extent2D();
                    samples.push_back({site.name, phase, replay, frame, begin, end, app.stats,
                        app.mapNode->terrainNode->stats().numResidentTiles,
                        styled ? styled->stats() : StyledFeatureLayer::Stats{}, extent.width, extent.height});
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
        if (!writeSamples(output, samples)) throw std::runtime_error("Could not write benchmark CSV");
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
