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
        LabelPlacement label;
        PlanChartRenderer::Text labelText;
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

    //! Paints a single point glyph at a fixed screen size, including a selection ring.
    void symbol(PlanChartRenderer& draw, XY p, const ChartFeature& f,
        const PlanChartRenderer::Text& heliport, bool selected)
    {
        const auto k = f.ink;
        constexpr auto white = rgba(255, 253, 242);
        if (selected) draw.circle(p, 12, rgba(224, 120, 10), 2.5);
        if (f.symbol == "compulsory" || f.symbol == "on request")
        {
            const std::array corners{p + XY(0, -6), p + XY(6, 4), p + XY(-6, 4)};
            for (unsigned i = 0; i < corners.size(); ++i)
                draw.line(corners[i], corners[(i + 1) % corners.size()], white, 3.5);
            if (f.symbol == "compulsory") draw.triangle(corners[0], corners[1], corners[2], k);
            for (unsigned i = 0; i < corners.size(); ++i)
                draw.line(corners[i], corners[(i + 1) % corners.size()], k, 1.5);
        }
        else if (f.symbol == "NDB")
        {
            draw.circle(p, 7.5, white);
            for (int ring = 1; ring <= 3; ++ring)
                for (int i = 0; i < ring * 6; ++i)
                {
                    const auto a = glm::two_pi<double>() * i / (ring * 6);
                    draw.circle(p + XY(std::cos(a), std::sin(a)) * (2.1 * ring), 0.65, k);
                }
        }
        else if (f.symbol == "VOR/DME" || f.symbol == "VOR" || f.symbol == "DME" || f.symbol == "VORTAC")
        {
            draw.circle(p, 8, white);
            if (f.symbol != "DME") draw.polygon(p, 6, 6, k, 1.3);
            if (f.symbol == "DME" || f.symbol == "VOR/DME")
                draw.rectangle(p - XY(7, 5), p + XY(7, 5), k, 1.0);
            draw.circle(p, 1, k);
        }
        else if (f.symbol == "obstacle" || f.symbol == "turbine")
        {
            draw.circle(p, 7, white);
            draw.line(p + XY(-4, 5), p + XY(0, -6), k, 1.6);
            draw.line(p + XY(0, -6), p + XY(4, 5), k, 1.6);
            if (f.symbol == "turbine") draw.line(p, p + XY(5, -2), k, 1.6);
        }
        else if (f.symbol.empty() || f.symbol == "waypoint")
        {
            draw.polygon(p, 7, 4, white);
            draw.polygon(p, 5.5, 4, k, 1.8);
        }
        else
        {
            draw.circle(p, 8.5, white);
            draw.circle(p, 7, k, 1.5);
            if (f.symbol == "heliport")
                draw.text(p - heliport.size * 0.5, heliport, k);
            else if (f.symbol == "military")
                draw.circle(p, 4.7, k, 1.25);
            else if (f.symbol == "civil")
                for (const auto dir : {XY(1, 0), XY(-1, 0), XY(0, 1), XY(0, -1)})
                    draw.line(p + dir * 7.0, p + dir * 9.0, k, 1.5);
            for (auto heading : f.headings)
            {
                const auto angle = glm::radians(heading);
                const auto direction = XY(std::sin(angle), -std::cos(angle)) * 4.0;
                draw.line(p - direction, p + direction, k, 1.3);
            }
        }
    }

    //! Keeps a fitting label at its previous anchor and requires clearance before showing another anchor.
    std::optional<ScreenBox> label(PlanChartRenderer& draw, const Viewport& vp, XY p, const ChartFeature& f,
        LabelPlacement& placement, std::vector<ScreenBox>& occupied)
    {
        if (f.labelText.glyphs.empty()) return {};
        const auto dimensions = f.labelText.size + XY(6.0, 4.0);
        const std::array origins{p + XY(11, -7), p - XY(dimensions.x + 11, 7), p + XY(-dimensions.x / 2, 11)};
        for (unsigned i = 0; i < origins.size(); ++i)
        {
            const auto slot = (placement.slot + i) % unsigned(origins.size());
            const auto origin = origins[slot];
            const ScreenBox box{origin, origin + dimensions};
            const auto margin = i == 0 && placement.shown ? 0.0 : 1.5;
            const ScreenBox clearance{box.lower - margin, box.upper + margin};
            if (!vp.contains(clearance.lower) || !vp.contains(clearance.upper) ||
                !vp.contains({clearance.lower.x, clearance.upper.y}) ||
                !vp.contains({clearance.upper.x, clearance.lower.y}) ||
                std::any_of(occupied.begin(), occupied.end(), [&](const ScreenBox& b) { return b.overlaps(clearance); }))
                continue;
            placement = {slot, true};
            occupied.push_back(box);
            draw.rectangle(box.lower, box.upper, rgba(255, 253, 242, 235));
            if (f.type == ChartFeature::Type::Polygon)
                draw.rectangle(box.lower, box.upper, f.ink, 1.0);
            draw.text(box.lower + XY(3, 2), f.labelText, f.ink);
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
        _renderer(app.vsgcontext->searchPaths, pixelsPerMm), _heliport(_renderer.layout("H", 11)),
        _hitRadius(11.0 * pixelsPerMm),
        _camera(view.camera), _projection(view.projection), _window(window.vsgWindow), _map(view.map->map),
        _area(area), _initialExtent(_window->extent2D()), _circular(circular)
    {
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

    //! Installs a higher layer in the same HUD pass, including its input mask.
    void setOverlay(std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
        std::function<bool(double, double, VkExtent2D)> covers)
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
                text += "\n" + f.details[0] + " / " + f.details[1];
            f.labelText = _renderer.layout(text, _renderer.capitalPixels(f.symbol == "airspace" ? 24.0f : 20.0f));
            f.dash = props.value("dash", std::vector<double>{});
            if (std::any_of(f.dash.begin(), f.dash.end(), [](double v) { return !std::isfinite(v) || v < 1.0; }))
                throw std::runtime_error("Invalid plan feature line pattern");
            f.headings = props.value("headings", std::vector<double>{});
            f.minZoom = props.value("minZoom", source.value("minZoom", 0.0));
            f.priority = props.value("priority", 25);
            f.restricted = props.value("restricted", false);
            f.anchor = props.contains("anchor") ? project(props.at("anchor")) : (f.upper + f.lower) * 0.5;
            if (auto ink = props.find("ink"); ink != props.end())
            {
                const auto channel = [&](unsigned i) { return std::clamp(ink->at(i).get<float>(), 0.0f, 1.0f); };
                f.ink = Ink(channel(0), channel(1), channel(2), 1.0f);
            }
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
        return { lower, lower + XY(_area.extent.width, _area.extent.height) * ratio, _circular };
    }

    //! Projects a feature path on demand, clipping dashes and restriction ticks at the view boundary.
    void drawPath(PlanChartRenderer& draw, const Viewport& vp, const ChartFeature& f, const Path& path,
        XY scale, XY world, bool selected) const
    {
        const auto toPixel = [&](XY p) { return vp.center() + (p - world) * XY(scale.x, -scale.y); };
        const auto ink = selected ? rgba(205, 103, 0) : f.ink;
        const float width = selected ? 2.8f : 1.55f;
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
                    const auto side = (path.winding > 0.0) == path.hole ? 1.0 : -1.0;
                    const auto inward = side * XY(-unit.y, unit.x);
                    for (double s = std::ceil((phase + length * first) / 6.0) * 6.0 - phase; s < length * last; s += 6)
                    {
                        const auto p = a + unit * s;
                        stroke(draw, vp, p, p + 4.0 * inward + 2.0 * unit, ink, 1.2f);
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
        if (_selected)
        {
            const auto& f = _features[*_selected];
            ImGui::Separator();
            ImGui::TextUnformatted(f.name.c_str());
            for (const auto& detail : f.details)
                if (!detail.empty() && detail != f.name) ImGui::TextUnformatted(detail.c_str());
        }
        ImGui::End();

        const bool overMap = vp.contains(pos) && !(_overlayCovers && _overlayCovers(pos.x, pos.y, _window->extent2D())) &&
            !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !io.WantCaptureMouse;
        if (overMap && io.MouseWheel != 0.0f)
            _zoom = std::clamp(_zoom * std::exp(-0.2 * io.MouseWheel), 0.08, 32.0);
        if (ImGui::IsMouseClicked(0) && overMap)
        {
            _press = _cursor = pos;
            _dragged = false;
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
            _press.reset();
            if (!_dragged && overMap) return pos;
        }
        return {};
    }
#endif

    //! Resolves visible points, stroke hits and polygon interiors in that order.
    void pick(XY click, const Viewport& vp, XY world, XY scale, const std::vector<std::size_t>& visible,
        const std::vector<VisiblePoint>& points, const std::vector<std::pair<ScreenBox, std::size_t>>& labels)
    {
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
        std::sort(candidates.begin(), candidates.end());
        std::vector<std::size_t> ordered;
        for (const auto& candidate : candidates)
        {
            const auto id = std::get<2>(candidate);
            if (std::find(ordered.begin(), ordered.end(), id) == ordered.end()) ordered.push_back(id);
        }
        _selected.reset();
        if (!ordered.empty())
        {
            _selected = ordered.front();
            if (_previousClick && glm::length(*_previousClick - click) < 8.0 && _previousSelection)
            {
                auto i = std::find(ordered.begin(), ordered.end(), *_previousSelection);
                if (i != ordered.end() && ++i != ordered.end()) _selected = *i;
            }
            const auto& f = _features[*_selected];
            std::clog << "Plan selection " << _layers[f.layer].name << " | " << f.name << " [" << f.id << "]\n";
        }
        _previousClick = click;
        _previousSelection = _selected;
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
            if (_layers[f.layer].visible && zoom + 0.25 >= f.minZoom) visible.push_back(item);
            return true;
        });
        std::sort(visible.begin(), visible.end(), [&](auto a, auto b) {
            return std::tie(_features[a].priority, a) < std::tie(_features[b].priority, b);
        });

        std::vector<ScreenBox> occupied;
        std::vector<VisiblePoint> points;
        std::vector<std::pair<ScreenBox, std::size_t>> labels;
        for (auto item : visible)
        {
            auto& f = _features[item];
            if (f.type != ChartFeature::Type::Point)
            {
                for (const auto& path : f.paths) drawPath(draw, vp, f, path, scale, world, _selected == item);
                continue;
            }
            for (auto& path : f.paths)
            {
                const auto p = vp.center() + (path.points[0] - world) * XY(scale.x, -scale.y);
                const ScreenBox box{p - 9.0, p + 9.0};
                if (vp.contains(p, 12) && (_selected == item ||
                    std::none_of(occupied.begin(), occupied.end(), [&](const ScreenBox& b) { return b.overlaps(box); })))
                {
                    occupied.push_back(box);
                    points.push_back({p, item, &path.label});
                }
                else path.label.shown = false;
            }
        }
        for (const auto& point : points)
            symbol(draw, point.position, _features[point.feature], _heliport, _selected == point.feature);
        for (const auto& point : points)
            if (auto box = label(draw, vp, point.position, _features[point.feature], *point.label, occupied))
                labels.emplace_back(*box, point.feature);
        for (auto item : visible)
        {
            auto& f = _features[item];
            if (f.type != ChartFeature::Type::Point)
                if (auto box = label(draw, vp, vp.center() + (f.anchor - world) * XY(scale.x, -scale.y),
                    f, f.label, occupied))
                    labels.emplace_back(*box, item);
        }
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
    std::function<bool(double, double, VkExtent2D)> _overlayCovers;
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

void setPlanChartOverlay(PlanChart& chart, std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
    std::function<bool(double, double, VkExtent2D)> covers)
{
    chart.setOverlay(std::move(draw), std::move(covers));
}
