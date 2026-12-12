/**
 * rocky c++
 * MIT License
 */
#include "PlanChart.h"
#include "PlanChartRenderer.h"
#include "WindowChartPass.h"
#ifdef ROCKY_HAS_IMGUI
#include "WindowImGuiHUD.h"
#endif

#include <rocky/URI.h>
#include <rocky/BenchmarkTrace.h>
#include <rocky/rtree.h>
#include <nlohmann/json.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <tuple>

using namespace ROCKY_NAMESPACE;
using JSON = nlohmann::json;

namespace
{
    using XY = glm::dvec2;
    using Ink = PlanChartRenderer::Ink;
    constexpr double earthRadius = 6378137.0;
    constexpr double mercatorLimit = 85.0511287798066;

    //! Converts chart style channels to normalized vertex colors.
    constexpr Ink rgba(unsigned r, unsigned g, unsigned b, unsigned a = 255)
    {
        return PlanChartRenderer::rgba(r, g, b, a);
    }

    struct LabelPlacement
    {
        unsigned slot = 0;
        bool shown = false;
    };

    struct Path
    {
        std::vector<XY> points;
        bool hole = false;
        double winding = 0.0;
        LabelPlacement label;
    };

    enum class Fill { None, Delta, ControlZone, Restriction };

    struct ChartFeature
    {
        enum class Type { Point, Line, Polygon };
        Type type = Type::Point;
        std::vector<Path> paths;
        XY lower{std::numeric_limits<double>::infinity()};
        XY upper{-std::numeric_limits<double>::infinity()};
        XY anchor{0.0};
        std::string id, name, symbol;
        std::vector<std::string> details;
        std::vector<double> dash, headings;
        std::size_t layer = 0;
        int priority = 25;
        double minZoom = 0.0;
        Ink ink = rgba(33, 48, 112);
        bool restricted = false;
        Fill fill = Fill::None;
        std::optional<double> roseDegrees;
        LabelPlacement label;
        PlanChartRenderer::Text labelText, ceiling, floor;
        std::optional<XY> boundaryLabel;
    };

    struct VisiblePoint
    {
        XY position;
        std::size_t feature;
        LabelPlacement* label;
    };

    struct FeatureLayer
    {
        std::size_t source;
        std::string name;
        bool visible;
    };

    struct ScreenBox
    {
        XY lower, upper;

        //! Tests screen-space label and symbol footprints.
        bool overlaps(const ScreenBox& rhs) const
        {
            return lower.x < rhs.upper.x && upper.x > rhs.lower.x && lower.y < rhs.upper.y && upper.y > rhs.lower.y;
        }
    };

    struct Viewport
    {
        XY lower, upper;
        bool circular;
        std::function<bool(const ScreenBox&)> masked;

        //! Converts a framebuffer point into a centered chart coordinate.
        XY center() const { return (lower + upper) * 0.5; }

        //! Applies the identical rectangular or circular mask to art and picking.
        bool contains(XY p, double margin = 0.0) const
        {
            if (circular)
            {
                const auto radii = (upper - lower) * 0.5 - margin;
                if (radii.x <= 0.0 || radii.y <= 0.0) return false;
                const auto normalized = (p - center()) / radii;
                return glm::dot(normalized, normalized) <= 1.0;
            }
            return p.x >= lower.x + margin && p.y >= lower.y + margin &&
                p.x <= upper.x - margin && p.y <= upper.y - margin;
        }

        //! Clips a parametric line to the visible plan area, retaining its original dash phase.
        bool clip(XY a, XY delta, double& begin, double& end) const
        {
            if (circular)
            {
                const auto radii = (upper - lower) * 0.5 - 1.0;
                if (radii.x <= 0.0 || radii.y <= 0.0) return false;
                const auto org = (a - center()) / radii, dir = delta / radii;
                const double q = glm::dot(dir, dir), b = glm::dot(org, dir);
                const double d = b * b - q * (glm::dot(org, org) - 1.0);
                if (q == 0.0 || d < 0.0) return false;
                const double root = std::sqrt(d);
                begin = std::max(begin, (-b - root) / q);
                end = std::min(end, (-b + root) / q);
                return begin < end;
            }
            for (int i = 0; i < 2; ++i)
            {
                if (delta[i] == 0.0)
                {
                    if (a[i] < lower[i] || a[i] > upper[i]) return false;
                    continue;
                }
                const double first = (lower[i] - a[i]) / delta[i], last = (upper[i] - a[i]) / delta[i];
                begin = std::max(begin, std::min(first, last));
                end = std::min(end, std::max(first, last));
            }
            return begin < end;
        }
    };

    //! Projects a GeoJSON position to the same planar CRS as the tile layer.
    XY project(const JSON& location)
    {
        const auto lon = location.at(0).get<double>(), lat = location.at(1).get<double>();
        if (!std::isfinite(lon) || !std::isfinite(lat) || std::abs(lon) > 180.0 || std::abs(lat) > 90.0)
            throw std::runtime_error("Invalid WGS84 position in plan feature");
        return { earthRadius * glm::radians(lon),
            earthRadius * std::asinh(std::tan(glm::radians(std::clamp(lat, -mercatorLimit, mercatorLimit)))) };
    }

    //! Adds one projected path to a feature, closing polygon rings and computing their winding.
    void addPath(ChartFeature& feature, const JSON& positions, bool hole)
    {
        Path path;
        path.hole = hole;
        path.points.reserve(positions.size() + 1);
        for (const auto& location : positions)
        {
            auto p = project(location);
            path.points.push_back(p);
            feature.lower = glm::min(feature.lower, p);
            feature.upper = glm::max(feature.upper, p);
        }
        if (feature.type == ChartFeature::Type::Polygon && path.points.size() >= 3)
        {
            if (path.points.front() != path.points.back()) path.points.push_back(path.points.front());
            const auto origin = path.points.front();
            for (std::size_t i = 1; i < path.points.size(); ++i)
            {
                auto a = path.points[i - 1] - origin, b = path.points[i] - origin;
                path.winding += a.x * b.y - a.y * b.x;
            }
        }
        const auto minPoints = feature.type == ChartFeature::Type::Point ? 1u :
            feature.type == ChartFeature::Type::Line ? 2u : 4u;
        if (path.points.size() >= minPoints)
            feature.paths.push_back(std::move(path));
    }

    //! Parses supported GeoJSON types while preserving rings and polygon holes for hit testing.
    void geometry(ChartFeature& feature, const JSON& g)
    {
        if (g.is_null()) return;
        const auto type = g.at("type").get<std::string>();
        const auto& coords = g.at("coordinates");
        if (type == "Point")
            addPath(feature, JSON::array({coords}), false);
        else if (type == "MultiPoint")
            for (const auto& p : coords) addPath(feature, JSON::array({p}), false);
        else if (type == "LineString" || type == "MultiLineString")
        {
            feature.type = ChartFeature::Type::Line;
            if (type == "LineString") addPath(feature, coords, false);
            else for (const auto& line : coords) addPath(feature, line, false);
        }
        else if (type == "Polygon" || type == "MultiPolygon")
        {
            feature.type = ChartFeature::Type::Polygon;
            const auto addPolygon = [&](const JSON& r) {
                for (std::size_t i = 0; i < r.size(); ++i) addPath(feature, r[i], i != 0);
            };
            if (type == "Polygon") addPolygon(coords);
            else for (const auto& polygon : coords) addPolygon(polygon);
        }
        else
            throw std::runtime_error("Unsupported plan feature geometry: " + type);
    }

#ifdef ROCKY_HAS_IMGUI
    //! Converts plan coordinates to the current ImGui framebuffer.
    ImVec2 pixel(XY p) { return { float(p.x), float(p.y) }; }
#endif

    //! Draws a line after applying the plan view's physical clip.
    void stroke(PlanChartRenderer& draw, const Viewport& vp, XY a, XY b, Ink ink, float width)
    {
        double first = 0.0, last = 1.0;
        if (vp.clip(a, b - a, first, last))
            draw.line(glm::mix(a, b, first), glm::mix(a, b, last), ink, width);
    }

    //! Returns a point's squared distance from a segment in screen pixels.
    double distanceSquared(XY p, XY a, XY b)
    {
        const auto ab = b - a;
        const auto length = glm::dot(ab, ab);
        const auto t = length > 0.0 ? std::clamp(glm::dot(p - a, ab) / length, 0.0, 1.0) : 0.0;
        const auto d = p - (a + ab * t);
        return glm::dot(d, d);
    }

    //! Tests a projected ring with a horizontal ray. Boundary proximity is handled separately.
    bool contains(const Path& ring, XY point)
    {
        bool inside = false;
        for (std::size_t i = 1; i < ring.points.size(); ++i)
        {
            const auto a = ring.points[i - 1], b = ring.points[i];
            if ((a.y > point.y) != (b.y > point.y) &&
                point.x < a.x + (b.x - a.x) * (point.y - a.y) / (b.y - a.y))
                inside = !inside;
        }
        return inside;
    }

    //! Tests the complete lateral footprint including interior rings, independently of display scale.
    bool covers(const ChartFeature& f, XY p)
    {
        bool inside = false;
        for (const auto& path : f.paths)
            if (contains(path, p)) inside = !inside;
        return inside;
    }

    //! Sizes the outside of a point mark from D06's operational capital height.
    double radius(const ChartFeature& f, double cap)
    {
        if (f.symbol == "civil" || f.symbol == "military") return 0.80 * cap;
        return 0.68 * cap;
    }

    //! Only VOR-family beacons have a compass rose, including a co-located DME.
    bool hasRose(const ChartFeature& f)
    {
        return f.symbol == "VOR" || f.symbol == "VOR/DME" || f.symbol == "VORTAC";
    }

    //! Draws VOR azimuth ticks behind point marks. With no alignment evidence leave the ring ungraduated.
    void rose(PlanChartRenderer& draw, const Viewport& vp, XY p, const ChartFeature& f, double cap)
    {
        const double r = cap * 2.45;
        auto ink = f.ink;
        ink.a = 0.82f;
        const double width = std::max(1.0, cap * 0.042);
        const auto direction = [&](double degrees)
        {
            const auto angle = glm::radians(degrees + f.roseDegrees.value_or(0.0));
            return XY(std::sin(angle), -std::cos(angle));
        };
        if (vp.contains(p, r + width)) draw.circle(p, r, ink, width);
        else
            for (int i = 0; i < 360; i += 5)
                stroke(draw, vp, p + r * direction(i), p + r * direction(i + 5), ink, float(width));
        if (!f.roseDegrees) return;
        for (int i = 0; i < 360; i += 10)
        {
            const auto axis = direction(i);
            const double length = i % 90 == 0 ? 0.26 : i % 30 == 0 ? 0.17 : 0.09;
            stroke(draw, vp, p + r * (1.0 - length) * axis, p + r * axis, ink, float(width * (i % 30 ? 1.0 : 1.5)));
        }
        const auto north = direction(0);
        const auto lateral = XY(-north.y, north.x) * (r * 0.08);
        const auto tip = p + north * (r * 1.10);
        const auto base = p + north * (r * 0.89);
        if (vp.contains(tip) && vp.contains(base + lateral) && vp.contains(base - lateral))
            draw.triangle(tip, base + lateral, base - lateral, f.ink);
    }

    //! Draws one chart mark in local units, using source runway headings only.
    void symbol(PlanChartRenderer& draw, XY p, const ChartFeature& f,
        const PlanChartRenderer::Text& heliport, bool selected, double r)
    {
        const auto k = f.ink;
        constexpr auto white = rgba(255, 255, 250);
        const auto point = [=](double x, double y) { return p + XY(x, y) * r; };
        const auto stroke = 0.145 * r;
        if (selected)
        {
            draw.circle(p, 1.24 * r, white, stroke * 2.0);
            draw.circle(p, 1.24 * r, rgba(0, 131, 167), stroke);
        }
        if (f.symbol == "compulsory" || f.symbol == "on request")
        {
            const std::array corners{point(0, -0.96), point(0.94, 0.68), point(-0.94, 0.68)};
            for (unsigned i = 0; i < corners.size(); ++i)
                draw.line(corners[i], corners[(i + 1) % corners.size()], white, 2.2 * stroke);
            draw.triangle(corners[0], corners[1], corners[2], f.symbol == "compulsory" ? k : white);
            for (unsigned i = 0; i < corners.size(); ++i)
                draw.line(corners[i], corners[(i + 1) % corners.size()], k, stroke);
        }
        else if (f.symbol == "NDB")
        {
            draw.circle(p, r, white);
            draw.circle(p, 0.12 * r, k);
            for (int ring = 1; ring <= 3; ++ring)
                for (int i = 0; i < ring * 6; ++i)
                {
                    const auto a = glm::two_pi<double>() * i / (ring * 6);
                    draw.circle(p + XY(std::cos(a), std::sin(a)) * (0.28 * ring * r), 0.084 * r, k);
                }
        }
        else if (f.symbol == "VOR/DME" || f.symbol == "VOR" || f.symbol == "DME" || f.symbol == "VORTAC")
        {
            draw.circle(p, r, white);
            if (f.symbol != "DME") draw.polygon(p, 0.72 * r, 6, k, stroke);
            if (f.symbol == "DME" || f.symbol == "VOR/DME")
                draw.rectangle(point(-0.91, -0.70), point(0.91, 0.70), k, stroke);
            if (f.symbol == "VORTAC")
                for (double a : {0.0, 120.0, 240.0})
                {
                    const auto d = XY(std::sin(glm::radians(a)), -std::cos(glm::radians(a)));
                    draw.line(p + d * (r * 0.64), p + d * r, k, 2 * stroke);
                }
            draw.circle(p, stroke, k);
        }
        else if (f.symbol == "obstacle" || f.symbol == "turbine")
        {
            draw.circle(p, r, white);
            draw.line(point(-0.58, 0.72), point(0, -0.70), k, stroke);
            draw.line(point(0, -0.70), point(0.58, 0.72), k, stroke);
            if (f.symbol == "turbine") draw.line(point(-0.8, -0.4), point(0.8, -0.4), k, stroke);
        }
        else if (f.symbol == "field" || f.symbol == "outlanding")
        {
            draw.rectangle(point(-1, -0.75), point(1, 0.75), white);
            draw.rectangle(point(-0.88, -0.63), point(0.88, 0.63), k, stroke);
            draw.line(point(-0.58, 0.3), point(0.58, -0.3), k, stroke);
        }
        else if (f.symbol == "civil" || f.symbol == "military" || f.symbol == "heliport" ||
            f.symbol == "glider" || f.symbol == "closed" || f.symbol == "water")
        {
            draw.circle(p, r, white);
            draw.circle(p, 0.78 * r, k, stroke);
            if (f.symbol == "heliport")
                draw.text(p - heliport.size * 0.5, heliport, k);
            else if (f.symbol == "closed")
            {
                draw.line(point(-0.7, -0.7), point(0.7, 0.7), k, stroke);
                draw.line(point(-0.7, 0.7), point(0.7, -0.7), k, stroke);
            }
            else if (f.symbol == "glider")
            {
                draw.line(point(-1, -0.26), point(1, -0.26), k, stroke);
                draw.line(point(0, -0.56), point(0, 0.62), k, stroke);
                draw.line(point(-0.3, 0.5), point(0.3, 0.5), k, stroke);
            }
            else if (f.symbol == "water")
            {
                draw.line(point(0, -0.55), point(0, 0.5), k, stroke);
                draw.line(point(-0.3, -0.26), point(0.3, -0.26), k, stroke);
                for (double x : {-0.48, 0.48}) draw.line(point(x, 0.12), point(0, 0.5), k, stroke);
            }
            else
            {
                if (f.symbol == "military") draw.circle(p, 0.51 * r, k, stroke);
                for (auto heading : f.headings)
                {
                    const auto angle = glm::radians(heading);
                    const auto direction = XY(std::sin(angle), -std::cos(angle)) * r;
                    draw.line(p - direction, p + direction, white, stroke * 2.5);
                    draw.line(p - direction, p + direction, k, stroke * 1.65);
                }
            }
        }
        else
        {
            draw.polygon(p, r, 4, white);
            draw.polygon(p, r * 0.78, 4, k, stroke);
        }
    }

    //! Casings follow glyph outlines so that roads and relief remain visible between words.
    void halo(PlanChartRenderer& draw, XY origin, const PlanChartRenderer::Text& text, Ink ink, double width)
    {
        for (auto d : {XY(-1, 0), XY(1, 0), XY(0, -1), XY(0, 1)})
            draw.text(origin + d * width, text, rgba(255, 255, 250, 245));
        draw.text(origin, text, ink);
    }

    //! Keeps a fitting feature-relative anchor and a common footprint for drawing and picking.
    std::optional<ScreenBox> label(PlanChartRenderer& draw, const Viewport& vp, XY p, const ChartFeature& f,
        LabelPlacement& placement, std::vector<ScreenBox>& occupied, double cap)
    {
        if (f.labelText.glyphs.empty()) return {};
        const bool limits = !f.ceiling.glyphs.empty();
        const double pad = cap * (limits ? 0.15 : 0.21);
        auto dimensions = f.labelText.size;
        if (limits)
        {
            dimensions.x = std::max({dimensions.x, f.ceiling.size.x, f.floor.size.x});
            dimensions.y += f.ceiling.size.y + f.floor.size.y + pad * 4;
        }
        dimensions += 2.0 * pad;
        const double gap = limits ? pad : (hasRose(f) ? 2.50 * cap : radius(f, cap)) + pad;
        const std::array origins{
            p + XY(gap, -dimensions.y * 0.5), p - XY(dimensions.x + gap, dimensions.y * 0.5),
            p - XY(dimensions.x * 0.5, gap + dimensions.y), p + XY(-dimensions.x * 0.5, gap),
            p + XY(gap, gap), p - XY(dimensions.x + gap, dimensions.y + gap),
            p + XY(gap, -dimensions.y - gap), p + XY(-dimensions.x - gap, gap)};
        for (unsigned i = 0; i < origins.size(); ++i)
        {
            const auto slot = (placement.slot + i) % unsigned(origins.size());
            const auto origin = origins[slot];
            const ScreenBox box{origin, origin + dimensions};
            const auto margin = i == 0 && placement.shown ? 0.0 : pad;
            const ScreenBox clearance{box.lower - margin, box.upper + margin};
            if (!vp.contains(clearance.lower) || !vp.contains(clearance.upper) ||
                !vp.contains({clearance.lower.x, clearance.upper.y}) ||
                !vp.contains({clearance.upper.x, clearance.lower.y}) || vp.masked(clearance) ||
                std::any_of(occupied.begin(), occupied.end(), [&](const ScreenBox& b) { return b.overlaps(clearance); }))
                continue;
            placement = {slot, true};
            occupied.push_back(box);
            if (limits)
            {
                draw.rectangle(box.lower, box.upper, rgba(253, 253, 249, 70));
                const double casing = 0.058 * cap;
                halo(draw, {origin.x + (dimensions.x - f.labelText.size.x) * 0.5, origin.y + pad},
                    f.labelText, f.ink, casing);
                const auto y = origin.y + f.labelText.size.y + 3.0 * pad;
                const auto mid = origin.x + dimensions.x * 0.5;
                halo(draw, {mid - f.ceiling.size.x * 0.5, y}, f.ceiling, f.ink, casing);
                const auto line = y + f.ceiling.size.y + pad;
                draw.line({origin.x + pad, line}, {box.upper.x - pad, line}, f.ink, cap * 0.055);
                halo(draw, {mid - f.floor.size.x * 0.5, line + pad}, f.floor, f.ink, casing);
            }
            else
                halo(draw, origin + pad, f.labelText, f.ink, 0.072 * cap);
            return box;
        }
        placement.shown = false;
        return {};
    }
}

class PlanChart
{
public:
    //! Reads each independent source, builds its spatial index and attaches a single final window pass.
    PlanChart(Application& app, const Window& window, const FlightMapView& view, const JSON& config,
        const std::string& referrer, const VkRect2D& area, bool circular, float pixelsPerMm, bool interactive) :
        _renderer(app.vsgcontext->searchPaths, pixelsPerMm),
        _heliport(_renderer.layout("H", _renderer.capitalPixels(20) * 0.62f)),
        _hitRadius(11.0 * pixelsPerMm),
        _camera(view.camera), _projection(view.projection), _window(window.vsgWindow), _map(view.map->map),
        _area(area), _initialExtent(_window->extent2D()), _circular(circular)
    {
        if (config.contains("chartRelief"))
        {
            const auto& relief = config.at("chartRelief");
            _credits.push_back(relief.at("credit").get<std::string>());
            const auto interval = std::to_string(relief.at("intervalFt").get<int>()) + " ft";
            _contours = _renderer.layout(interval, _renderer.capitalPixels(20));
            _partial = _renderer.layout("Relief limited", _renderer.capitalPixels(20));
            _reliefTiles = relief.at("cells").get<std::vector<std::array<int, 2>>>();
            std::sort(_reliefTiles.begin(), _reliefTiles.end());
        }
        const auto sources = config.value("planFeatures", JSON::array());
        if (!sources.is_array())
            throw std::runtime_error("planFeatures must list GeoJSON sources");
        for (std::size_t i = 0; i < sources.size(); ++i)
            load(sources[i], i, referrer, app.io());
        for (const auto& layer : _map->layers())
            _tileLayers.push_back({layer, true});
        // Production-style replay can record the chart without an application UI backend.
        auto record = [this](vsg::RecordTraversal& traversal, vsg::RenderPass& pass, vsg::Queue& queue,
            VkExtent2D extent) { _renderer.record(traversal, pass, queue, extent); };
#ifdef ROCKY_HAS_IMGUI
        if (interactive)
        {
            const auto font = PlanChartRenderer::findB612(app.vsgcontext->searchPaths, "B612-Regular.ttf");
            _hud = std::make_unique<WindowImGuiHUD>(app, window, [&](ImGuiContext*, const ImVec2&) { draw(); }, font);
            _hud->setNativeDraw(record);
            _hud->state()->interactive = true;
            _hud->state()->visible = true;
            return;
        }
#else
        static_cast<void>(interactive);
#endif
        _pass = std::make_unique<WindowChartPass>(app, window,
            [this, record](vsg::RecordTraversal& traversal, vsg::RenderPass& pass, vsg::Queue& queue, VkExtent2D extent)
            {
                draw();
                record(traversal, pass, queue, extent);
            });
    }

    //! Applies requested pan, zoom and tile layer toggles on the update thread.
    void update(const FlightMapView& view)
    {
        if (_layersChanged)
        {
            Map::Layers layers;
            for (const auto& layer : _tileLayers)
                if (layer.second) layers.push_back(layer.first);
            _map->setLayers(std::move(layers));
            _layersChanged = false;
        }
        view.camera->center.x += _offset.x;
        view.camera->center.y += _offset.y;
        view.camera->eye.x += _offset.x;
        view.camera->eye.y += _offset.y;
        view.projection->top *= _zoom;
        view.projection->bottom *= _zoom;
        view.projection->left *= _zoom;
        view.projection->right *= _zoom;
    }

    //! Accepts true heading in radians and the aircraft position independently of chart pan.
    void ownship(double lon, double lat, double heading)
    {
        _ownship = XY(earthRadius * glm::radians(lon), earthRadius * std::asinh(std::tan(glm::radians(lat))));
        _heading = heading;
    }

    //! Installs a higher layer in the same HUD pass, including its input mask.
    void setOverlay(std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
        std::function<bool(double, double, double, double, VkExtent2D)> covers)
    {
        _overlay = std::move(draw);
        _overlayCovers = std::move(covers);
    }

private:
    //! Parses one FeatureCollection. Layer names scope visibility and source ordinals scope stable IDs.
    void load(const JSON& source, std::size_t sourceNumber, const std::string& referrer, const IOOptions& io)
    {
        const auto uri = URI(source.at("uri").get<std::string>(), referrer);
        const auto raw = uri.read(io);
        if (!raw) throw std::runtime_error(raw.error().string());
        const auto content = JSON::parse(raw->content.data);
        if (content.value("type", std::string{}) != "FeatureCollection")
            throw std::runtime_error("Expected a GeoJSON FeatureCollection");
        const auto name = source.value("name", std::string("Features"));
        const auto credit = source.value("credit", std::string{});
        if (!credit.empty()) _credits.push_back(credit);
        for (const auto& item : content.at("features"))
        {
            ChartFeature f;
            geometry(f, item.at("geometry"));
            if (f.paths.empty()) continue;
            const auto fields = item.value("properties", JSON::object());
            const auto props = fields.is_null() ? JSON::object() : fields;
            const auto id = item.value("id", JSON(_features.size()));
            f.id = id.is_string() ? id.get<std::string>() : id.dump();
            f.name = props.value("name", f.id);
            f.symbol = props.value("symbol", std::string{});
            f.details = props.value("details", std::vector<std::string>{});
            auto text = f.name;
            if (f.symbol == "airspace" && f.details.size() >= 2)
            {
                const auto gap = text.find("  [");
                if (gap != std::string::npos) text.erase(gap, 1);
                text += "  ACT?";
                f.ceiling = _renderer.layout(f.details[0], _renderer.capitalPixels(24));
                f.floor = _renderer.layout(f.details[1], _renderer.capitalPixels(24));
            }
            f.labelText = _renderer.layout(text, _renderer.capitalPixels(20));
            f.dash = props.value("dash", std::vector<double>{});
            if (std::any_of(f.dash.begin(), f.dash.end(), [](double v) { return !std::isfinite(v) || v < 1.0; }))
                throw std::runtime_error("Invalid plan feature line pattern");
            for (auto& length : f.dash) length *= std::max(1.0, _renderer.capitalPixels(20) / 12.0);
            f.headings = props.value("headings", std::vector<double>{});
            f.minZoom = props.value("minZoom", source.value("minZoom", 0.0));
            f.priority = props.value("priority", 25);
            f.restricted = props.value("restricted", false);
            if (props.contains("roseTrueDeg"))
            {
                const auto angle = props.at("roseTrueDeg").get<double>();
                if (std::isfinite(angle) && std::abs(angle) <= 180.0) f.roseDegrees = angle;
            }
            if (f.symbol == "airspace" && f.type == ChartFeature::Type::Polygon)
            {
                // Older local packs only contain the standardized designator and [class] suffix.
                const bool ctr = props.contains("airspaceType") ?
                    props.at("airspaceType") == 4 : f.name.rfind("CTR ", 0) == 0;
                const bool delta = props.contains("icaoClass") ?
                    props.at("icaoClass") == 3 : f.name.find("[D]") != std::string::npos;
                if (f.restricted) f.fill = Fill::Restriction;
                else if (ctr) f.fill = Fill::ControlZone;
                else if (delta) f.fill = Fill::Delta;
            }
            f.anchor = props.contains("anchor") ? project(props.at("anchor")) : (f.upper + f.lower) * 0.5;
            if (auto ink = props.find("ink"); ink != props.end())
            {
                const auto channel = [&](unsigned i) { return std::clamp(ink->at(i).get<float>(), 0.0f, 1.0f); };
                f.ink = Ink(channel(0), channel(1), channel(2), 1.0f);
            }
            if (f.symbol == "airspace")
            {
                if (f.restricted) f.ink = rgba(129, 50, 82);
                else if (f.ink.g < 0.21f) f.ink = rgba(38, 63, 121);
                if (f.restricted || f.fill == Fill::ControlZone) f.priority = 1;
                else if (f.details.size() >= 2 && f.details[1] == "GND") f.priority = 2;
                else if (f.details.size() >= 2 && f.details[1].rfind("FL", 0) != 0) f.priority = 15;
            }
            else if (f.symbol == "civil" || f.symbol == "heliport" || f.symbol == "military")
                f.ink = rgba(32, 38, 45);
            const auto group = props.value("layer", name);
            const auto found = std::find_if(_layers.begin(), _layers.end(), [&](const FeatureLayer& entry) {
                return entry.source == sourceNumber && entry.name == group;
            });
            f.layer = std::size_t(found - _layers.begin());
            if (found == _layers.end()) _layers.push_back({sourceNumber, group, source.value("visible", true)});
            const double lower[] = {f.lower.x, f.lower.y}, upper[] = {f.upper.x, f.upper.y};
            _index.Insert(lower, upper, _features.size());
            _features.push_back(std::move(f));
        }
    }

    //! Returns one viewport in window coordinates, preserving the inset mask.
    Viewport viewport() const
    {
        const auto size = _window->extent2D();
        const auto ratio = XY(double(size.width) / std::max(_initialExtent.width, 1u),
            double(size.height) / std::max(_initialExtent.height, 1u));
        const auto lower = XY(
            _circular ? double(_initialExtent.width) - _area.offset.x - _area.extent.width : _area.offset.x,
            _area.offset.y) * ratio;
        return { lower, lower + XY(_area.extent.width, _area.extent.height) * ratio, _circular,
            [this, size](const ScreenBox& box)
            {
                return _overlayCovers && _overlayCovers(box.lower.x, box.lower.y, box.upper.x, box.upper.y, size);
            } };
    }

    //! Each row uses a winding count per style. Coincident vertical layers receive a single tint.
    struct Crossing
    {
        double x;
        int change;
        Fill fill;
    };

    //! Scan-converts enabled volumes with half-open edges, including holes and disconnected parts.
    //! Reuse row storage across frames. No clipped geometry is written back into the picking index.
    void tint(PlanChartRenderer& draw, const Viewport& vp, XY world, XY scale,
        const std::vector<std::size_t>& visible, std::vector<std::vector<Crossing>>& rows)
    {
        const auto start = int(std::ceil(vp.lower.y - 0.5));
        const auto finish = int(std::ceil(vp.upper.y - 0.5));
        if (finish <= start) return;
        rows.resize(finish - start);
        for (auto& row : rows) row.clear();
        const auto pixel = [&](XY p) { return vp.center() + (p - world) * XY(scale.x, -scale.y); };
        for (auto id : visible)
        {
            const auto& f = _features[id];
            if (f.fill == Fill::None) continue;
            for (const auto& ring : f.paths)
            {
                if (ring.winding == 0) continue;
                // Screen y is inverted. Normalize either GeoJSON winding before subtracting holes.
                const int sign = (ring.winding > 0) != ring.hole ? 1 : -1;
                for (std::size_t k = 1; k < ring.points.size(); ++k)
                {
                    auto a = pixel(ring.points[k - 1]), b = pixel(ring.points[k]);
                    const int change = a.y < b.y ? sign : -sign;
                    if (a.y > b.y) std::swap(a, b);
                    const auto first = std::max<double>(start, std::ceil(a.y - 0.5));
                    const auto last = std::min<double>(finish, std::ceil(b.y - 0.5));
                    if (last <= first) continue;
                    const double slope = (b.x - a.x) / (b.y - a.y);
                    for (int y = int(first); y < int(last); ++y)
                        rows[y - start].push_back({a.x + (y + 0.5 - a.y) * slope, change, f.fill});
                }
            }
        }
        constexpr std::array colors{rgba(0, 0, 0, 0), rgba(32, 82, 166, 25),
            rgba(207, 72, 106, 44), rgba(153, 27, 55, 55)};
        for (int y = start; y < finish; ++y)
        {
            auto& row = rows[y - start];
            if (row.empty()) continue;
            std::sort(row.begin(), row.end(), [](const Crossing& a, const Crossing& b) { return a.x < b.x; });
            double left = vp.lower.x, right = vp.upper.x;
            if (vp.circular)
            {
                const auto radius = (vp.upper - vp.lower) * 0.5;
                const double dy = (y + 0.5 - vp.center().y) / radius.y;
                const double dx = radius.x * std::sqrt(std::max(0.0, 1.0 - dy * dy));
                left = vp.center().x - dx;
                right = vp.center().x + dx;
            }
            std::array<int, 4> count{};
            unsigned active = 0;
            for (const auto& edge : row)
            {
                count[unsigned(edge.fill)] += edge.change;
                const unsigned next = count[3] ? 3 : count[2] ? 2 : count[1] ? 1 : 0;
                if (next == active) continue;
                const auto x = std::clamp(edge.x, left, right);
                if (active && x > left)
                {
                    const XY a(left, y), b(x, y), c(x, y + 1), d(left, y + 1);
                    draw.surfaceTriangle(a, b, c, colors[active]);
                    draw.surfaceTriangle(a, c, d, colors[active]);
                }
                active = next;
                left = x;
            }
        }
    }

    //! Projects a feature path on demand, clipping dashes and restriction ticks at the view boundary.
    void drawPath(PlanChartRenderer& draw, const Viewport& vp, const ChartFeature& f, const Path& path,
        XY scale, XY world, bool selected) const
    {
        const auto toPixel = [&](XY p) { return vp.center() + (p - world) * XY(scale.x, -scale.y); };
        const auto ink = selected ? rgba(0, 131, 167) : f.ink;
        const double pen = std::max(1.0, draw.capitalPixels(20) / 16.0);
        const double width = pen * (selected ? 2.0 : 1.0);
        double phase = 0.0;
        const double period = std::accumulate(f.dash.begin(), f.dash.end(), 0.0);
        for (std::size_t i = 1; i < path.points.size(); ++i)
        {
            const auto a = toPixel(path.points[i - 1]), b = toPixel(path.points[i]);
            const auto delta = b - a;
            const auto length = glm::length(delta);
            double first = 0.0, last = 1.0;
            if (length > 1e-6 && vp.clip(a, delta, first, last))
            {
                const auto unit = delta / length;
                const auto side = (path.winding > 0.0) == path.hole ? 1.0 : -1.0;
                const auto inward = side * XY(-unit.y, unit.x);
                if (f.symbol == "airspace")
                {
                    auto band = ink;
                    band.a = 0.08f;
                    const auto offset = inward * (width * 2.0);
                    stroke(draw, vp, a + offset, b + offset, band, float(width * 4.0));
                }
                if (period == 0.0)
                    draw.line(a + delta * first, a + delta * last, ink, width);
                else
                {
                    const double begin = length * first, end = length * last;
                    for (double start = std::floor((phase + begin) / period) * period - phase; start < end; start += period)
                    {
                        double offset = start;
                        for (std::size_t d = 0; d < f.dash.size(); ++d)
                        {
                            double right = offset + f.dash[d];
                            if (d % 2 == 0 && right > begin && offset < end)
                                draw.line(a + std::max(begin, offset) * unit, a + std::min(end, right) * unit, ink, width);
                            offset = right;
                        }
                    }
                }
                if (f.restricted)
                {
                    const auto step = 5.0 * width;
                    for (double s = std::ceil((phase + length * first) / step) * step - phase; s < length * last; s += step)
                    {
                        const auto p = a + unit * s;
                        stroke(draw, vp, p, p + width * (3.0 * inward + 1.5 * unit), ink, float(width * 0.7));
                    }
                }
            }
            phase += length;
        }
    }

#ifdef ROCKY_HAS_IMGUI
    //! Draws controls and consumes clicks and single-contact drags within the plan's viewport.
    std::optional<XY> handleInput(const Viewport& vp, XY scale)
    {
        const auto& io = ImGui::GetIO();
        const auto pos = XY(io.MousePos.x, io.MousePos.y);
        const auto toolbarY = _circular ? vp.upper.y + 5.0 : vp.lower.y + 8.0;
        ImGui::SetNextWindowPos(pixel({vp.lower.x + 8, toolbarY}), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.94f);
        ImGui::Begin("##PlanControls", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
        if (ImGui::Button("Layers")) ImGui::OpenPopup("Plan layers");
        if (ImGui::BeginPopup("Plan layers"))
        {
            for (std::size_t i = 0; i < _layers.size(); ++i)
            {
                auto& item = _layers[i];
                ImGui::PushID(int(i));
                if (ImGui::Checkbox(item.name.c_str(), &item.visible) && !item.visible && _selected &&
                    _features[*_selected].layer == i) _selected.reset();
                ImGui::PopID();
            }
            if (_tileLayers.size() > 1)
            {
                ImGui::Separator();
                for (std::size_t i = 1; i < _tileLayers.size(); ++i)
                {
                    ImGui::PushID(-int(i));
                    const auto& name = _tileLayers[i].first->name;
                    _layersChanged = ImGui::Checkbox(name.c_str(), &_tileLayers[i].second) || _layersChanged;
                    ImGui::PopID();
                }
            }
            for (const auto& credit : _credits) ImGui::TextUnformatted(credit.c_str());
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("+")) _zoom = std::max(0.08, _zoom * 0.8);
        ImGui::SameLine();
        if (ImGui::Button("-")) _zoom = std::min(32.0, _zoom * 1.25);
        ImGui::SameLine();
        if (ImGui::Button("Center")) { _offset = XY(0.0); _zoom = 1.0; }
        if ((_selected || !_covering.empty()) && ImGui::Button("Clear selection"))
        {
            _selected.reset();
            _covering.clear();
        }
        if (_selected)
        {
            const auto& f = _features[*_selected];
            ImGui::Separator();
            ImGui::TextUnformatted(f.name.c_str());
            ImGui::Text("%s [%s]", f.symbol.c_str(), f.id.c_str());
            if (f.symbol == "airspace") ImGui::TextUnformatted("Activation unknown");
            for (const auto& detail : f.details)
                if (!detail.empty() && detail != f.name) ImGui::TextUnformatted(detail.c_str());
        }
        if (!_covering.empty())
        {
            ImGui::Separator();
            ImGui::TextUnformatted("Airspace at tap / activation unknown");
            for (auto id : _covering)
            {
                const auto& volume = _features[id];
                if (!_layers[volume.layer].visible) continue;
                ImGui::Text("%s  %s", volume.name.c_str(),
                    volume.name.find('[') == std::string::npos ? "[class ?]" : "");
                if (volume.details.size() >= 2)
                    ImGui::Text("  %s / %s", volume.details[0].c_str(), volume.details[1].c_str());
                for (std::size_t n = 2; n < volume.details.size(); ++n)
                    ImGui::Text("  %s", volume.details[n].c_str());
            }
        }
        const auto origin = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
        _controls = ScreenBox{XY(origin.x, origin.y), XY(origin.x + size.x, origin.y + size.y)};
        ImGui::End();

        const bool overMap = vp.contains(pos) && !vp.masked({pos, pos}) &&
            std::none_of(_referenceBoxes.begin(), _referenceBoxes.end(),
                [&](const ScreenBox& b) { return b.overlaps({pos, pos}); }) &&
            !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !io.WantCaptureMouse;
        if (overMap && io.MouseWheel != 0.0f)
            _zoom = std::clamp(_zoom * std::exp(-0.2 * io.MouseWheel), 0.08, 32.0);
        if (ImGui::IsMouseClicked(0) && overMap)
        {
            _press = _cursor = pos;
            _dragged = false;
            return pos;
        }
        if (_press && ImGui::IsMouseDown(0))
        {
            if (!_dragged && glm::length(pos - *_press) >= 6.0) _dragged = true;
            if (_dragged)
            {
                _offset -= (pos - _cursor) / XY(scale.x, -scale.y);
                _cursor = pos;
            }
        }
        if (_press && ImGui::IsMouseReleased(0))
        {
            if (!_dragged && overMap)
            {
                _selected = _previousSelection = _pendingSelection;
                _previousClick = _press;
                _covering.swap(_pendingCovering);
                if (_selected)
                {
                    const auto& f = _features[*_selected];
                    std::clog << "Plan selection " << _layers[f.layer].name << " | " << f.name << " [" << f.id << "]\n";
                }
            }
            _press.reset();
        }
        return {};
    }
#endif

    //! Snapshots the press-frame candidates. Only a non-drag release publishes the selection.
    void pick(XY click, const Viewport& vp, XY world, XY scale, const std::vector<std::size_t>& visible,
        const std::vector<VisiblePoint>& points, const std::vector<std::pair<ScreenBox, std::size_t>>& labels)
    {
        _pendingCovering.clear();
        const double toleranceSquared = _hitRadius * _hitRadius;
        const auto toPixel = [&](XY p) { return vp.center() + (p - world) * XY(scale.x, -scale.y); };
        const XY hit = world + (click - vp.center()) / XY(scale.x, -scale.y);
        std::vector<std::tuple<int, double, std::size_t>> candidates;
        for (const auto& [box, id] : labels)
            if (click.x >= box.lower.x && click.x <= box.upper.x && click.y >= box.lower.y && click.y <= box.upper.y)
                candidates.emplace_back(0, -1.0, id);
        for (const auto& point : points)
        {
            const auto d = point.position - click;
            if (glm::dot(d, d) <= toleranceSquared) candidates.emplace_back(0, glm::dot(d, d), point.feature);
        }
        for (auto id : visible)
        {
            const auto& f = _features[id];
            if (f.type == ChartFeature::Type::Point) continue;
            double best = std::numeric_limits<double>::infinity();
            bool inside = false;
            for (const auto& path : f.paths)
            {
                if (f.type == ChartFeature::Type::Polygon && contains(path, hit)) inside = !inside;
                for (std::size_t i = 1; i < path.points.size(); ++i)
                    best = std::min(best, distanceSquared(click, toPixel(path.points[i - 1]), toPixel(path.points[i])));
            }
            if (best <= toleranceSquared) candidates.emplace_back(1, best, id);
            else if (inside) candidates.emplace_back(2, (f.upper.x - f.lower.x) * (f.upper.y - f.lower.y), id);
        }
        // Include all enabled volumes even when the display scale suppressed their geometry.
        const double location[] = {hit.x, hit.y};
        _index.Search(location, location, [&](const std::size_t& item)
        {
            const auto& f = _features[item];
            if (_layers[f.layer].visible && f.symbol == "airspace" && covers(f, hit))
                _pendingCovering.push_back(item);
            return true;
        });
        std::sort(_pendingCovering.begin(), _pendingCovering.end());
        std::sort(candidates.begin(), candidates.end());
        std::vector<std::size_t> ordered;
        for (const auto& candidate : candidates)
        {
            const auto id = std::get<2>(candidate);
            if (std::find(ordered.begin(), ordered.end(), id) == ordered.end()) ordered.push_back(id);
        }
        _pendingSelection.reset();
        if (!ordered.empty())
        {
            _pendingSelection = ordered.front();
            if (_previousClick && glm::length(*_previousClick - click) < 8.0 && _previousSelection)
            {
                auto i = std::find(ordered.begin(), ordered.end(), *_previousSelection);
                if (i != ordered.end() && ++i != ordered.end()) _pendingSelection = *i;
            }
        }
    }

    //! Reserves chart orientation and a ground scale before allocating any feature labels.
    void reference(const Viewport& vp, XY world, XY scale, double cap, std::vector<ScreenBox>& occupied)
    {
        if (vp.circular) return;
        auto& draw = _renderer;
        constexpr auto ink = rgba(20, 42, 59);
        const auto north = XY(vp.upper.x - cap, vp.lower.y + 1.15 * cap);
        const auto w = vp.upper.x - vp.lower.x;
        const double pixels = scale.x * std::cosh(world.y / earthRadius);
        const double target = 0.21 * w / pixels;
        const double power = std::pow(10.0, std::floor(std::log10(target)));
        const auto metres = (target >= 5 * power ? 5 : target >= 2 * power ? 2 : 1) * power;
        const auto length = metres * pixels;
        if (_scaleMetres != metres)
        {
            _scaleMetres = metres;
            const auto digits = metres >= 1000 ? std::to_string(int(metres / 1000)) + " km" :
                std::to_string(int(metres)) + " m";
            _scaleLabel = draw.layout(digits, float(cap));
            _northLabel = draw.layout("N", float(cap));
        }
        const XY start(vp.lower.x + cap * 0.55, vp.upper.y - cap * 0.48);
        const ScreenBox bar{start - XY(0.3, 1.94) * cap,
            start + XY(std::max(length, _scaleLabel.size.x) + 0.3 * cap, 0.32 * cap)};
        if (vp.contains(bar.lower) && vp.contains(bar.upper) && !vp.masked(bar))
        {
            occupied.push_back(bar);
            draw.rectangle(bar.lower, bar.upper, rgba(255, 255, 250, 213));
            draw.text(start - XY(0, 1.7 * cap), _scaleLabel, ink);
            draw.line(start, start + XY(length, 0), ink, 0.10 * cap);
            for (double x : {0.0, length})
                draw.line(start + XY(x, 0), start + XY(x, -0.32 * cap), ink, 0.10 * cap);
        }
        if (!_reliefTiles.empty())
        {
            const double step = glm::two_pi<double>() * earthRadius / 4096;
            const XY center = XY(2048.0) + world * XY(1, -1) / step;
            const auto half = (vp.upper - vp.lower) * 0.5 / scale / step;
            bool covered = scale.x * step >= 256.0;
            for (int x = int(std::floor(center.x - half.x)); covered && x <= center.x + half.x; ++x)
                for (int y = int(std::floor(center.y - half.y)); covered && y <= center.y + half.y; ++y)
                    covered = std::binary_search(_reliefTiles.begin(), _reliefTiles.end(), std::array{x, y});
            const auto& text = covered ? _contours : _partial;
            const auto origin = vp.upper - text.size - cap * 0.6;
            const auto left = origin - XY(covered ? 1.8 : 0.3, 0.3) * cap;
            const ScreenBox box{left, vp.upper - cap * 0.3};
            if (vp.contains(left) && !vp.masked(box) && !box.overlaps(bar))
            {
                occupied.push_back(box);
                draw.rectangle(left, box.upper, rgba(255, 255, 250, 213));
                if (covered)
                {
                    const XY y(0, text.size.y * 0.5);
                    draw.line(origin + y - XY(1.55 * cap, 0), origin + y - XY(0.3 * cap, 0),
                        rgba(111, 77, 52), 0.09 * cap);
                }
                draw.text(origin, text, ink);
            }
        }
        if (w >= 6 * cap && vp.upper.y - vp.lower.y >= 3 * cap)
        {
            occupied.push_back({north - cap, north + XY(1, 1.8) * cap});
            draw.triangle(north + XY(0, -0.93) * cap, north + XY(-0.49, 0.28) * cap,
                north + XY(0.49, 0.28) * cap, rgba(255, 255, 250));
            draw.triangle(north + XY(0, -0.72) * cap, north + XY(-0.36, 0.20) * cap, north + XY(0.36, 0.20) * cap, ink);
            halo(draw, north + XY(-_northLabel.size.x * 0.5, cap * 0.4), _northLabel, ink, cap * 0.08);
        }
    }

    //! Draws a cased aircraft aligned with the actual tangent of the replay orbit.
    void aircraft(XY position, double cap)
    {
        const auto forward = XY(std::sin(_heading), -std::cos(_heading)) * cap;
        const auto right = XY(-forward.y, forward.x);
        for (bool casing : {true, false})
        {
            const auto ink = casing ? rgba(255, 255, 255) : rgba(18, 30, 42);
            const auto width = cap * (casing ? 0.36 : 0.18);
            _renderer.line(position - forward * 0.88, position + forward * 0.93, ink, width);
            for (double sign : {-1.0, 1.0})
                _renderer.line(position + forward * 0.25, position + right * sign - forward * 0.12, ink, width);
            _renderer.line(position - forward * 0.72 - right * 0.39,
                position - forward * 0.72 + right * 0.39, ink, width);
        }
    }

    //! Keeps a geographic boundary anchor until it leaves the view, even on a long clipped edge.
    std::optional<XY> anchorFor(ChartFeature& f, const Viewport& vp, XY world, XY scale)
    {
        const auto axis = XY(scale.x, -scale.y);
        const auto pixel = [&](XY p) { return vp.center() + (p - world) * axis; };
        if (f.boundaryLabel && f.label.shown && vp.contains(pixel(*f.boundaryLabel)))
            return pixel(*f.boundaryLabel);
        f.boundaryLabel.reset();
        if (vp.contains(pixel(f.anchor))) return pixel(f.anchor);
        if (f.symbol != "airspace") return {};
        double longest = 0.0;
        for (const auto& path : f.paths)
            for (std::size_t i = 1; i < path.points.size(); ++i)
            {
                const auto a = pixel(path.points[i - 1]), delta = pixel(path.points[i]) - a;
                double begin = 0.0, end = 1.0;
                if (!vp.clip(a, delta, begin, end)) continue;
                const auto length = glm::length(delta) * (end - begin);
                if (length <= longest) continue;
                longest = length;
                f.boundaryLabel = glm::mix(path.points[i - 1], path.points[i], (begin + end) * 0.5);
            }
        if (f.boundaryLabel) return pixel(*f.boundaryLabel);
        // A zone can cover the entire chart with no visible edge. Keep its non-FL floor available
        // without converting a pressure level or inferring activation or a vertical conflict.
        if (f.details.size() >= 2 && f.details[1].rfind("FL", 0) != 0 && covers(f, world))
            return vp.lower + (vp.upper - vp.lower) * XY(0.04, 0.21);
        return {};
    }

    //! Queries visible features and renders them independently of the raster pager's tile readiness.
    void draw()
    {
        const rocky::detail::BenchmarkScope trace("chart.prepare");
        const auto vp = viewport();
        auto& draw = _renderer;
        draw.begin(vp.lower, vp.upper);
        const auto scale = (vp.upper - vp.lower) /
            XY(_projection->right - _projection->left, _projection->top - _projection->bottom);
        if (scale.x <= 0.0 || scale.y <= 0.0) return;
        const XY world(_camera->center.x, _camera->center.y);
        const auto zoom = std::log2(std::min(scale.x, scale.y) * (2.0 * glm::pi<double>() * earthRadius / 256.0));
        const auto half = (vp.upper - vp.lower) / (2.0 * scale);
        const double lower[] = {world.x - half.x, world.y - half.y}, upper[] = {world.x + half.x, world.y + half.y};
        std::vector<std::size_t> visible;
        _index.Search(lower, upper, [&](const std::size_t& item) {
            const auto& f = _features[item];
            if (_layers[f.layer].visible && (_selected == item || zoom + 0.25 >= f.minZoom))
                visible.push_back(item);
            return true;
        });
        std::sort(visible.begin(), visible.end(), [&](auto a, auto b) {
            if ((_selected == a) != (_selected == b)) return _selected == a;
            return std::tie(_features[a].priority, a) < std::tie(_features[b].priority, b);
        });

        std::vector<ScreenBox> occupied;
        const double cap = draw.capitalPixels(20);
        std::vector<VisiblePoint> points;
        std::vector<std::pair<ScreenBox, std::size_t>> labels;
        tint(draw, vp, world, scale, visible, _rows);
        for (auto item : visible)
        {
            auto& f = _features[item];
            if (f.type != ChartFeature::Type::Point)
            {
                for (const auto& path : f.paths) drawPath(draw, vp, f, path, scale, world, _selected == item);
            }
        }
        // Draw roses beneath all point marks. Their extent must not displace unrelated chart features.
        for (auto item : visible)
        {
            const auto& f = _features[item];
            if (hasRose(f))
                for (const auto& path : f.paths)
                    rose(draw, vp, vp.center() + (path.points.front() - world) * XY(scale.x, -scale.y), f, cap);
        }
        _referenceBoxes.clear();
        reference(vp, world, scale, cap, _referenceBoxes);
        if (_controls) _referenceBoxes.push_back(*_controls);
        for (auto item : visible)
        {
            auto& f = _features[item];
            if (f.type != ChartFeature::Type::Point) continue;
            for (auto& path : f.paths)
            {
                const auto p = vp.center() + (path.points[0] - world) * XY(scale.x, -scale.y);
                const auto r = radius(f, cap);
                const ScreenBox box{p - r, p + r};
                const auto clear = [&](const ScreenBox& b) { return b.overlaps(box); };
                if (vp.contains(p, r) && !vp.masked(box) &&
                    std::none_of(_referenceBoxes.begin(), _referenceBoxes.end(), clear) &&
                    std::none_of(occupied.begin(), occupied.end(), clear))
                {
                    occupied.push_back(box);
                    points.push_back({p, item, &path.label});
                }
                else path.label.shown = false;
            }
        }
        // Reserve graduations only against text. Adjacent beacons and airport marks still get drawn.
        for (const auto& point : points)
            if (hasRose(_features[point.feature]))
                occupied.push_back({point.position - 2.5 * cap, point.position + 2.5 * cap});
        occupied.insert(occupied.end(), _referenceBoxes.begin(), _referenceBoxes.end());
        std::optional<XY> ship;
        if (_ownship)
        {
            const auto p = vp.center() + (*_ownship - world) * XY(scale.x, -scale.y);
            const ScreenBox box{p - cap * 1.18, p + cap * 1.18};
            if (vp.contains(p, cap * 1.18) && !vp.masked(box))
            {
                ship = p;
                occupied.push_back(box);
            }
        }
        for (const auto& point : points)
        {
            const auto& f = _features[point.feature];
            symbol(draw, point.position, f, _heliport, _selected == point.feature, radius(f, cap));
        }
        // Merge point and area priorities. Optional heliport text cannot displace controlled limits.
        auto next = points.begin();
        // Keep optional context below one compact stack on the portrait panel.
        double labelArea = 0.0;
        const double contextBudget = (vp.upper.x - vp.lower.x) * (vp.upper.y - vp.lower.y) * 0.045;
        for (auto item : visible)
        {
            auto& f = _features[item];
            if (f.type == ChartFeature::Type::Point)
            {
                while (next != points.end() && next->feature == item)
                {
                    if (auto box = label(draw, vp, next->position, f, *next->label, occupied, cap))
                        labels.emplace_back(*box, item);
                    ++next;
                }
            }
            else
            {
                if (f.symbol == "airspace" && f.priority > 1 && labelArea >= contextBudget && _selected != item)
                    continue;
                const auto anchor = anchorFor(f, vp, world, scale);
                if (!anchor) continue;
                auto box = label(draw, vp, *anchor, f, f.label, occupied, cap);
                // Keep a covering control zone readable when its boundary label hits a protected mask.
                if (!box && f.symbol == "airspace" && f.priority == 1 && covers(f, world))
                {
                    f.boundaryLabel.reset();
                    const auto inset = vp.lower + (vp.upper - vp.lower) * XY(0.04, 0.21);
                    box = label(draw, vp, inset, f, f.label, occupied, cap);
                }
                if (!box) continue;
                labels.emplace_back(*box, item);
                const auto size = box->upper - box->lower;
                if (f.symbol == "airspace") labelArea += size.x * size.y;
                if (f.boundaryLabel)
                {
                    const auto end = glm::clamp(*anchor, box->lower, box->upper);
                    draw.line(*anchor, end, f.ink, cap * 0.07);
                    draw.circle(*anchor, cap * 0.11, f.ink);
                }
            }
        }
        if (ship) aircraft(*ship, cap);
        if (_overlay)
        {
            const auto extent = _window->extent2D();
            draw.clip({0.0, 0.0}, {extent.width, extent.height});
            _overlay(draw, extent);
        }
#ifdef ROCKY_HAS_IMGUI
        if (_hud)
            if (const auto click = handleInput(vp, scale))
                pick(*click, vp, world, scale, visible, points, labels);
#endif
    }

    PlanChartRenderer _renderer;
    PlanChartRenderer::Text _heliport;
    std::optional<XY> _ownship;
    double _heading = 0.0, _scaleMetres = -1.0;
    PlanChartRenderer::Text _scaleLabel, _northLabel, _contours, _partial;
    std::vector<std::array<int, 2>> _reliefTiles;
    std::vector<ScreenBox> _referenceBoxes;
    std::optional<ScreenBox> _controls;
    std::vector<std::size_t> _covering, _pendingCovering;
    std::optional<std::size_t> _pendingSelection;
    double _hitRadius;
    vsg::ref_ptr<vsg::LookAt> _camera;
    vsg::ref_ptr<vsg::Orthographic> _projection;
    vsg::ref_ptr<vsg::Window> _window;
    Map::Ptr _map;
    VkRect2D _area;
    VkExtent2D _initialExtent;
    bool _circular;
    std::vector<FeatureLayer> _layers;
    std::vector<ChartFeature> _features;
    std::vector<std::vector<Crossing>> _rows;
    std::vector<std::string> _credits;
    RTree<std::size_t, double, 2> _index;
    std::vector<std::pair<Layer::Ptr, bool>> _tileLayers;
    bool _layersChanged = false;
    XY _offset{0.0}, _cursor{0.0};
    double _zoom = 1.0;
    std::optional<XY> _press, _previousClick;
    std::optional<std::size_t> _selected, _previousSelection;
    bool _dragged = false;
    std::function<void(PlanChartRenderer&, VkExtent2D)> _overlay;
    std::function<bool(double, double, double, double, VkExtent2D)> _overlayCovers;
    std::unique_ptr<WindowChartPass> _pass;
#ifdef ROCKY_HAS_IMGUI
    std::unique_ptr<WindowImGuiHUD> _hud;
#endif
};

std::shared_ptr<PlanChart> addPlanChart(Application& app, const Window& window, const FlightMapView& view,
    const JSON& config, const std::string& referrer, const VkRect2D& area, bool circular, float pixelsPerMm, bool interactive)
{
    return std::make_shared<PlanChart>(app, window, view, config, referrer, area, circular, pixelsPerMm, interactive);
}

void updatePlanChart(PlanChart& chart, const FlightMapView& view)
{
    chart.update(view);
}

void setPlanOwnship(PlanChart& chart, double lon, double lat, double heading)
{
    chart.ownship(lon, lat, heading);
}

void setPlanChartOverlay(PlanChart& chart, std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
    std::function<bool(double, double, double, double, VkExtent2D)> covers)
{
    chart.setOverlay(std::move(draw), std::move(covers));
}
