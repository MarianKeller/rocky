/**
 * rocky c++
 * MIT License
 */
#include "PlanChart.h"
#include "CockpitLink.h"
#include "PlanChartRenderer.h"
#include "WindowChartPass.h"
#ifdef ROCKY_CHART_TOUCH
#include "ChartTouch.h"
#endif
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
#include <chrono>
#include <cstdlib>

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
        XY lower{std::numeric_limits<double>::infinity()};
        XY upper{-std::numeric_limits<double>::infinity()};
        double length = 0.0;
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
        int airportType = -1;
        bool winchOnly = false;
        std::optional<double> primaryAxis;
        std::string surface;
        bool restricted = false;
        bool contextOnly = false;
        Fill fill = Fill::None;
        std::optional<double> roseDegrees;
        LabelPlacement label;
        PlanChartRenderer::Text labelText, ceiling, floor, radioText;
        std::vector<std::pair<XY, XY>> anchors;
    };

    struct VisiblePoint
    {
        XY position;
        std::size_t feature;
        LabelPlacement* label;
        std::optional<std::size_t> partner;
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
                const double low = lower[i] - a[i], high = upper[i] - a[i];
                const double from = std::min(0.0, delta[i]), to = std::max(0.0, delta[i]);
                if (low <= from && to <= high) continue;
                if (high < from || low > to || delta[i] == 0.0) return false;
                const double first = low / delta[i], last = high / delta[i];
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
            path.lower = glm::min(path.lower, p);
            path.upper = glm::max(path.upper, p);
        }
        feature.lower = glm::min(feature.lower, path.lower);
        feature.upper = glm::max(feature.upper, path.upper);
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
        {
            for (std::size_t i = 1; i < path.points.size(); ++i)
                path.length += glm::length(path.points[i] - path.points[i - 1]);
            feature.paths.push_back(std::move(path));
        }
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
        if (f.symbol == "glider") return 1.65 * cap;
        if (f.symbol == "civil" || f.symbol == "military" || f.symbol == "field") return 1.04 * cap;
        return 0.68 * cap;
    }

    //! Annex 4 symbol 110 includes TACAN as well as VOR-family facilities.
    bool hasRose(const ChartFeature& f)
    {
        return f.symbol == "TACAN" || f.symbol == "VOR" || f.symbol == "VOR/DME" || f.symbol == "VORTAC";
    }

    //! The radio suffix is a symbol key in the openAIP exporter. Leave other source names intact.
    std::string radioName(const ChartFeature& f)
    {
        const auto suffix = " " + f.symbol;
        if (f.name.size() > suffix.size() && f.name.compare(f.name.size() - suffix.size(), suffix.size(), suffix) == 0)
            return f.name.substr(0, f.name.size() - suffix.size());
        return f.name;
    }

    //! Pair a land aerodrome with a radio facility only when both core marks would occupy the same space.
    bool runwayMark(const ChartFeature& f)
    {
        return f.symbol == "civil" || f.symbol == "military" || f.symbol == "field" || f.symbol == "glider";
    }

    //! A rose remains at the surveyed location. A paired facility's core icon goes inside its label.
    bool radioMark(const ChartFeature& f)
    {
        return hasRose(f) || f.symbol == "NDB" || f.symbol == "DME";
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
        // Reserve space for the separate activity mark without enlarging the runway itself.
        if (f.symbol == "glider") r *= 0.56;
        constexpr auto white = rgba(255, 255, 250);
        const auto point = [=](double x, double y) { return p + XY(x, y) * r; };
        const auto stroke = 0.176 * r;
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
        else if (hasRose(f) || f.symbol == "DME")
        {
            draw.circle(p, r, white);
            if (f.symbol == "VOR/DME" || f.symbol == "DME")
                draw.rectangle(point(-0.88, -0.75), point(0.88, 0.75), k, stroke);
            if (f.symbol != "DME" && f.symbol != "TACAN") draw.polygon(p, 0.73 * r, 6, k, stroke);
            // Three squared lobes, hollow on TACAN and filled around the VORTAC hexagon.
            if (f.symbol == "TACAN" || f.symbol == "VORTAC")
            {
                const auto vertex = [&](int i, double offset, double distance) {
                    const auto a = i * glm::two_pi<double>() / 3.0;
                    return point(distance * std::sin(a) + offset * std::cos(a),
                        distance * std::cos(a) - offset * std::sin(a));
                };
                for (int i = 0; i < 3; ++i)
                {
                    const auto a = vertex(i, -0.32, 0.55), b = vertex(i, -0.32, 0.96);
                    const auto c = vertex(i, 0.32, 0.96), d = vertex(i, 0.32, 0.55);
                    draw.line(a, b, k, stroke);
                    draw.line(b, c, k, stroke);
                    draw.line(c, d, k, stroke);
                    if (f.symbol == "TACAN") draw.line(d, vertex(i + 1, -0.32, 0.55), k, stroke);
                    else draw.line((a + b) * 0.5, (c + d) * 0.5, k, r * 0.47);
                }
            }
            draw.circle(p, stroke, k);
        }
        else if (f.symbol == "obstacle" || f.symbol == "turbine")
        {
            draw.circle(p, r, white);
            if (f.symbol == "turbine")
            {
                draw.line(point(0, 0), point(0, 0.78), k, stroke);
                for (int i = 0; i < 3; ++i)
                {
                    const auto a = i * glm::two_pi<double>() / 3.0;
                    draw.line(p, point(0.84 * std::sin(a), -0.84 * std::cos(a)), k, stroke);
                }
            }
            else
            {
                draw.line(point(-0.62, 0.72), point(0, -0.70), k, stroke);
                draw.line(point(0, -0.70), point(0.62, 0.72), k, stroke);
                draw.circle(point(0, 0.48), 0.135 * r, k);
            }
        }
        else if (f.symbol == "outlanding")
        {
            draw.rectangle(point(-1, -0.75), point(1, 0.75), white);
            draw.rectangle(point(-0.88, -0.63), point(0.88, 0.63), k, stroke);
            draw.line(point(-0.58, 0.3), point(0.58, -0.3), k, stroke);
        }
        else if (f.symbol == "civil" || f.symbol == "military" || f.symbol == "heliport" ||
            f.symbol == "field" || f.symbol == "glider" || f.symbol == "closed" || f.symbol == "water")
        {
            draw.circle(p, r, white);
            draw.circle(p, 0.78 * r, k, stroke * 1.3);
            if (f.symbol == "heliport")
                draw.text(p - heliport.size * 0.5, heliport, k);
            else if (f.symbol == "closed")
            {
                draw.line(point(-0.7, -0.7), point(0.7, 0.7), k, stroke);
                draw.line(point(-0.7, 0.7), point(0.7, -0.7), k, stroke);
            }
            else if (f.symbol == "water")
            {
                draw.line(point(0, -0.55), point(0, 0.5), k, stroke);
                draw.line(point(-0.3, -0.26), point(0.3, -0.26), k, stroke);
                for (double x : {-0.48, 0.48}) draw.line(point(x, 0.12), point(0, 0.5), k, stroke);
            }
            else
            {
                if (f.symbol == "military" || f.airportType == 0) draw.circle(p, 0.49 * r, k, stroke * 0.78);
                if (f.airportType == 0 || f.airportType == 3 || f.airportType == 9)
                    for (auto d : {XY(1, 0), XY(-1, 0), XY(0, 1), XY(0, -1)})
                        draw.line(p + d * (0.73 * r), p + d * r, k, stroke);
                if (f.primaryAxis && (f.surface == "soft" || f.surface == "paved"))
                {
                    const auto a = glm::radians(*f.primaryAxis);
                    const auto d = XY(std::sin(a), -std::cos(a)) * r;
                    draw.line(p - d, p + d, white, r * 0.58);
                    draw.line(p - d, p + d, k, r * 0.43);
                    if (f.surface == "soft") draw.line(p - d * 0.91, p + d * 0.91, white, r * 0.22);
                }
                else if (f.airportType < 0)
                    for (auto axis : f.headings)
                    {
                        const auto a = glm::radians(axis);
                        const auto d = XY(std::sin(a), -std::cos(a)) * (0.62 * r);
                        draw.line(p - d, p + d, k, stroke);
                    }
                if (f.symbol == "glider")
                {
                    constexpr auto green = rgba(0, 111, 63);
                    for (bool casing : {true, false})
                    {
                        const auto color = casing ? white : green;
                        const auto w = (casing ? 0.30 : 0.15) * r;
                        draw.line(point(-0.92, 1.31), point(0.93, 1.31), color, w);
                        draw.line(point(-0.58, 1.57), point(0.49, 1.06), color, w);
                        draw.line(point(0.42, 1.07), point(0.82, 1.07), color, w);
                        draw.line(point(-0.72, 1.56), point(-0.43, 1.56), color, w);
                    }
                    if (f.winchOnly)
                    {
                        draw.line(point(0.65, 1.36), point(1.02, 1.68), green, stroke * 0.7);
                        draw.rectangle(point(0.98, 1.5), point(1.38, 1.76), green);
                    }
                }
            }
        }
        else
        {
            draw.polygon(p, r, 4, white);
            draw.polygon(p, r * 0.78, 4, k, stroke);
        }
    }

    //! Chart plates use feet AMSL by default. Keep other datums and units explicit.
    std::string chartLimit(const std::string& value)
    {
        const auto suffix = value.find(" ft ");
        if (suffix == std::string::npos) return value;
        if (value.compare(suffix, std::string::npos, " ft AMSL") == 0) return value.substr(0, suffix);
        if (value.compare(suffix, std::string::npos, " ft AGL") == 0) return value.substr(0, suffix) + " AGL";
        return value;
    }

    //! Preserve special-use types even when the source also declares an underlying ATS class.
    std::string airspaceCode(const JSON& props, const std::string& name)
    {
        const auto type = props.value("airspaceType", -1);
        if (type >= 1 && type <= 3)
        {
            // Keep the published restriction identifier when it is a single designator (LOR18, LSD10, ...).
            const auto code = name.substr(0, name.find_first_of(" ("));
            if (code.size() <= 9 && code.find_first_of("0123456789") != std::string::npos) return code;
        }
        switch (type)
        {
        case 1: return "R";
        case 2: return "DGR";
        case 3: return "P";
        case 5: return "TMZ";
        case 6: return "RMZ";
        case 8: return "TRA";
        case 10: return "FIR";
        case 13: return "ATZ";
        case 15: return "AWY";
        case 25: return "MTA";
        case 9: return "TSA";
        case 21: return "GLD";
        case 28: return "SPORT";
        case 32: return "VFR";
        case 33: return "FIS";
        }
        if (props.contains("icaoClass") && props.at("icaoClass").is_number_integer())
        {
            const int code = props.at("icaoClass");
            if (code >= 0 && code <= 6) return std::string(1, char('A' + code));
        }
        const auto suffix = name.rfind("  [");
        if (suffix != std::string::npos && suffix + 5 == name.size() && name.back() == ']')
            return name.substr(suffix + 3, 1);
        if (type == 4) return "CTR";
        if (type == 7) return "TMA";
        if (type == 26) return "CTA";
        // Never present an arbitrary prefix of an identifier as an airspace class.
        return name.size() <= 6 ? name : "?";
    }

    //! Place repeat marks by arc length on the original exterior, independent of clipping and camera motion.
    void anchorAirspace(ChartFeature& f)
    {
        for (const auto& ring : f.paths)
        {
            if (ring.hole || ring.winding == 0.0) continue;
            const auto& points = ring.points;
            double length = 0.0;
            for (std::size_t i = 1; i < points.size(); ++i)
                length += glm::length(points[i] - points[i - 1]);
            if (length <= 0.0) continue;
            const auto metres = length / std::cosh(f.anchor.y / earthRadius);
            const auto repeat = f.fill == Fill::ControlZone ? 13000.0 : 21000.0;
            const auto marks = static_cast<unsigned>(std::clamp(std::round(metres / repeat), 1.0, 256.0));
            const auto spacing = length / marks;
            double traversed = 0.0;
            unsigned mark = 0;
            for (std::size_t i = 1; i < points.size(); ++i)
            {
                const auto delta = points[i] - points[i - 1];
                const auto segment = glm::length(delta);
                if (segment == 0.0) continue;
                const auto normal = XY(-delta.y, delta.x) * (ring.winding > 0.0 ? 1.0 : -1.0) / segment;
                const auto end = traversed + segment;
                for (; mark < marks; ++mark)
                {
                    const auto position = (mark + 0.5) * spacing;
                    if (position >= end) break;
                    f.anchors.emplace_back(points[i - 1] + delta * ((position - traversed) / segment), normal);
                }
                traversed = end;
            }
        }
        if (f.anchors.empty()) f.anchors.emplace_back(f.anchor, XY(0.0));
    }

    //! Draw a fixed chart plate. Scissor partial plates and clip the hit box to the same viewport.
    std::optional<ScreenBox> plate(PlanChartRenderer& draw, const Viewport& vp, const ChartFeature& f,
        XY anchor, XY inward, double cap, std::vector<ScreenBox>& occupied, const std::optional<XY>& ship)
    {
        const double pad = cap * 0.21;
        const double badge = std::max(cap * 1.82, f.labelText.size.x + 2.0 * pad);
        const double limits = std::max(f.ceiling.size.x, f.floor.size.x) + 2.0 * pad;
        const double row = std::max(f.ceiling.size.y, f.floor.size.y) + pad * 1.7;
        const XY half((badge + limits) * 0.5, row);
        // Prefer the short displacement perpendicular to an east-west edge.
        const auto side = std::abs(inward.y) > 0.42 ? XY(0, std::copysign(1.0, inward.y)) :
            XY(std::copysign(1.0, inward.x), 0);
        const auto center = anchor + side * (half + cap * 0.64);
        const ScreenBox box{center - half, center + half};
        const ScreenBox hit{glm::max(box.lower, vp.lower), glm::min(box.upper, vp.upper)};
        if (hit.lower.x >= hit.upper.x || hit.lower.y >= hit.upper.y ||
            (vp.circular && (!vp.contains(box.lower) || !vp.contains(box.upper) ||
                !vp.contains({box.lower.x, box.upper.y}) || !vp.contains({box.upper.x, box.lower.y}))) ||
            std::any_of(occupied.begin(), occupied.end(),
                [&](const ScreenBox& b) { return b.overlaps(hit); }))
            return {};
        // Fade across the last cap height before ownship protection takes over. Never slide the anchor.
        float opacity = 1.0f;
        if (ship)
        {
            const auto gap = glm::abs(center - *ship) - half;
            opacity = float(std::clamp(std::max(gap.x, gap.y) / cap - 1.18, 0.0, 1.0));
            opacity = opacity * opacity * (3.0f - 2.0f * opacity);
        }
        // Keep the backing and leader in step with the glyphs.
        const auto tint = [opacity](Ink color) { color.a *= opacity; return color; };
        const auto ink = tint(f.ink);
        const auto joint = box.lower.x + badge;
        const auto end = glm::clamp(anchor, box.lower, box.upper);
        draw.line(anchor, end, ink, cap * 0.095);
        draw.circle(anchor, cap * 0.12, ink);
        // A short badge straddles the separator. Keep the terrain visible behind the two limit rows.
        const auto badgeHeight = f.labelText.size.y * 0.5 + pad;
        const XY badgeMin(box.lower.x, center.y - badgeHeight), badgeMax(joint, center.y + badgeHeight);
        draw.rectangle(badgeMin - cap * 0.045, badgeMax + cap * 0.045, tint(rgba(255, 255, 252, 240)));
        draw.rectangle(badgeMin, badgeMax, ink);
        draw.text(XY(box.lower.x + badge * 0.5, center.y) - f.labelText.size * 0.5, f.labelText,
            tint(rgba(255, 255, 255)));
        const auto mid = joint + limits * 0.5;
        // Scissor the complete framed plate in map space. Never draw a substitute border at the viewport edge.
        const XY topLeft(joint, box.lower.y);
        draw.rectangle(topLeft, box.upper, tint(rgba(255, 255, 253, 245)));
        draw.rectangle(topLeft, box.upper, ink, cap * 0.095);
        draw.line({joint + pad, center.y}, {box.upper.x - pad, center.y}, ink, cap * 0.072);
        draw.text(XY(mid, center.y - row * 0.5) - f.ceiling.size * 0.5, f.ceiling, ink);
        draw.text(XY(mid, center.y + row * 0.5) - f.floor.size * 0.5, f.floor, ink);
        occupied.push_back(hit);
        return hit;
    }

    //! Reuse a clear feature-relative slot during motion and return the full, unclipped label rectangle.
    std::optional<ScreenBox> placeLabel(const Viewport& vp, XY p, XY dimensions, double extent,
        LabelPlacement& placement, std::vector<ScreenBox>& occupied, double pad)
    {
        const double gap = extent + pad;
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
            // If a mask moves over the current slot, try the remaining slots in this frame.
            const bool retained = i == 0 && placement.shown;
            const auto margin = retained ? 0.0 : pad;
            const ScreenBox clearance{box.lower - margin, box.upper + margin};
            // Let the viewport scissor carry a label out instead of flipping it across its symbol.
            const ScreenBox hit{glm::max(box.lower, vp.lower), glm::min(box.upper, vp.upper)};
            if (hit.lower.x >= hit.upper.x || hit.lower.y >= hit.upper.y ||
                ((vp.circular || !retained) && (!vp.contains(clearance.lower) || !vp.contains(clearance.upper) ||
                    !vp.contains({clearance.lower.x, clearance.upper.y}) ||
                    !vp.contains({clearance.upper.x, clearance.lower.y}))) || vp.masked(clearance) ||
                std::any_of(occupied.begin(), occupied.end(), [&](const ScreenBox& b) { return b.overlaps(clearance); }))
                continue;
            placement = {slot, true};
            occupied.push_back(box);
            return box;
        }
        return {};
    }

    //! Preserve the association between each row and its own source feature at the clipped chart edge.
    void registerRow(const Viewport& vp, const ScreenBox& row, std::size_t feature,
        std::vector<std::pair<ScreenBox, std::size_t>>& labels)
    {
        const ScreenBox hit{glm::max(row.lower, vp.lower), glm::min(row.upper, vp.upper)};
        if (hit.lower.x < hit.upper.x && hit.lower.y < hit.upper.y) labels.emplace_back(hit, feature);
    }

    //! Share the placement rules between ordinary point labels and nearby aerodrome/radio pairs.
    std::optional<ScreenBox> label(PlanChartRenderer& draw, const Viewport& vp, XY p, const ChartFeature& f,
        LabelPlacement& placement, std::vector<ScreenBox>& occupied, double cap)
    {
        if (f.labelText.glyphs.empty()) return {};
        const double pad = cap * 0.21;
        const auto gap = hasRose(f) ? 2.50 * cap : radius(f, cap);
        const auto box = placeLabel(vp, p, f.labelText.size + 2.0 * pad, gap, placement, occupied, pad);
        if (!box) return {};
        draw.halo(box->lower + pad, f.labelText, f.ink, 0.072 * cap);
        return ScreenBox{glm::max(box->lower, vp.lower), glm::min(box->upper, vp.upper)};
    }

    //! Keep the runway and rose georeferenced. The two-row key is a label, never a displaced map position.
    void pairedLabel(PlanChartRenderer& draw, const Viewport& vp, const VisiblePoint& field, const VisiblePoint& station,
        const std::vector<ChartFeature>& features, const PlanChartRenderer::Text& heliport,
        std::vector<ScreenBox>& occupied, double cap, std::optional<std::size_t> selected,
        std::vector<std::pair<ScreenBox, std::size_t>>& labels)
    {
        const auto& airport = features[field.feature];
        const auto& radio = features[station.feature];
        const auto& ident = radio.radioText;
        const double pad = cap * 0.21;
        const double icon = cap * 0.63;
        const double lowerWidth = ident.size.x + 2.0 * icon + pad;
        const double width = std::max(airport.labelText.size.x, lowerWidth) + 2.0 * pad;
        const double row = std::max({airport.labelText.size.y, ident.size.y, 2.0 * icon}) + 2.0 * pad;
        const double gap = std::max(hasRose(radio) ? 2.70 * cap : radius(radio, cap),
            glm::length(field.position - station.position) + radius(airport, cap));
        const auto box = placeLabel(vp, station.position, {width, 2.0 * row}, gap, *field.label, occupied, pad);
        if (!box)
        {
            // In a narrow viewport keep a fitting airport identifier even if both rows would not fit.
            field.label->shown = false;
            const auto compact = placeLabel(vp, station.position, airport.labelText.size + 2.0 * pad, gap,
                *field.label, occupied, pad);
            if (compact)
            {
                draw.halo(compact->lower + pad, airport.labelText, airport.ink, 0.072 * cap);
                registerRow(vp, *compact, field.feature, labels);
            }
            return;
        }
        const auto split = box->lower + XY(0, row);
        const auto end = split + XY(width, 0);
        const auto background = [&](std::size_t feature) {
            return selected == feature ? rgba(193, 239, 248) : rgba(255, 255, 250, 235);
        };
        draw.rectangle(box->lower, end, background(field.feature));
        draw.rectangle(split, box->upper, background(station.feature));
        draw.line(split, end, radio.ink, 0.055 * cap);
        draw.text(box->lower + (XY(width, row) - airport.labelText.size) * 0.5, airport.labelText, airport.ink);
        const auto origin = split + XY((width - lowerWidth) * 0.5, row * 0.5);
        symbol(draw, origin + XY(icon, 0), radio, heliport, false, icon);
        draw.text(origin + XY(2.0 * icon + pad, -ident.size.y * 0.5), ident, radio.ink);
        registerRow(vp, {box->lower, end}, field.feature, labels);
        registerRow(vp, {split, box->upper}, station.feature, labels);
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
        for (const auto& feature : _features)
            _geometryZoomLevels.push_back(feature.minZoom);
        std::sort(_geometryZoomLevels.begin(), _geometryZoomLevels.end());
        _geometryZoomLevels.erase(std::unique(_geometryZoomLevels.begin(), _geometryZoomLevels.end()),
            _geometryZoomLevels.end());
        for (const auto& layer : _map->layers())
            _tileLayers.push_back({layer, true});
        // Production-style replay can record the chart without an application UI backend.
        auto record = [this](vsg::RecordTraversal& traversal, vsg::RenderPass& pass, vsg::Queue& queue,
            VkExtent2D extent)
        {
            if (!_renderer.canRecordGeometryCache(traversal.getCommandBuffer()->getDevice(), extent))
                draw(false, false);
            if (_overlayPrepared && _prepared) _overlayPrepared();
            const bool emitted = _renderer.record(traversal, pass, queue, extent);
            if (emitted && _prepared) _recorded = traversal.getFrameStamp()->frameCount;
            _prepared = false;
        };
#ifdef ROCKY_HAS_IMGUI
        if (interactive)
        {
            const auto font = PlanChartRenderer::findB612(app.vsgcontext->searchPaths, "B612-Regular.ttf");
            _hud = std::make_unique<WindowImGuiHUD>(app, window, [&](ImGuiContext*, const ImVec2&) { draw(); }, font);
            _hud->setNativeDraw(record);
            _hud->state()->interactive = true;
            _hud->state()->visible = true;
            _inputUpdate = app.vsgcontext->onUpdate([this](VSGContext) { update(); });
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

    //! Match a newly prepared chart batch to its actual VSG traversal after recording has joined.
    bool recorded(std::uint64_t frame) const { return _recorded && *_recorded == frame; }

    //! Returns a snapshot after the chart's record traversal.
    PlanChartGeometryCacheStats geometryCacheStats() const { return _renderer.geometryCacheStats(); }

    //! Remove only the legacy toolbar. Native chart picking, wheel, drag and pinch remain active.
    void useCockpit()
    {
        _externalControls = true;
        _controls.reset();
    }

    //! Change chart state between frames. Cancel an in-progress pick before changing its geometry.
    void control(rocky_panel::CockpitAction action)
    {
        using Action = rocky_panel::CockpitAction;
        _press.reset();
        _pendingSelection.reset();
        _pendingCovering.clear();
        switch (action)
        {
        case Action::ZoomIn: _zoom = std::max(0.08, _zoom * 0.8); break;
        case Action::ZoomOut: _zoom = std::min(32.0, _zoom * 1.25); break;
        case Action::Recenter:
            _offset = XY(0.0);
            _zoom = 1.0;
            break;
        case Action::ToggleReplay: break;
        case Action::ClearSelection:
            _selected.reset();
            _previousSelection.reset();
            _previousClick.reset();
            _covering.clear();
            break;
        default:
        {
            const auto group = uint32_t(action) - uint32_t(Action::ToggleAirspaces);
            if (group >= std::size(rocky_panel::layerNames)) return;
            const auto name = rocky_panel::layerNames[group];
            const bool show = std::any_of(_layers.begin(), _layers.end(),
                [name](const FeatureLayer& entry) { return entry.name == name && !entry.visible; });
            for (auto& entry : _layers)
                if (entry.name == name) entry.visible = show;
            if (_selected && !_layers[_features[*_selected].layer].visible) control(Action::ClearSelection);
            break;
        }
        }
    }

    //! Limit the inspector payload to the selected item's recorded properties.
    void describe(rocky_panel::CockpitSnapshot& state) const
    {
        using namespace rocky_panel;
        state.zoom = 1.0 / _zoom;
        for (std::size_t i = 0; i < std::size(layerNames); ++i)
        {
            const auto bit = 1u << i;
            for (const auto& layer : _layers)
            {
                if (layer.name != layerNames[i]) continue;
                if (!(state.available & bit)) state.enabled |= bit;
                state.available |= bit;
                if (!layer.visible) state.enabled &= ~bit;
            }
        }
        if (!_selected) return;
        const auto& item = _features[*_selected];
        copyField(state.title, item.name.empty() ? item.id : item.name);
        std::size_t line = 0;
        if (item.symbol == "airspace") copyField(state.details[line++], "Activation unknown");
        for (const auto& detail : item.details)
        {
            if (line == std::size(state.details)) break;
            if (!detail.empty() && detail != item.name) copyField(state.details[line++], detail);
        }
    }

    //! Each call to follow resets the camera. Apply the absolute chart transform only once per fresh pose.
    void requestUpdate() { _posePending = true; }

#ifdef ROCKY_HAS_IMGUI
    //! Consume the latest pointer sample after VSG event dispatch, before either raster or overlay traversal.
    void update()
    {
        if (!_posePending) return;
        _posePending = false;
        if (_layersChanged)
        {
            Map::Layers layers;
            for (const auto& layer : _tileLayers)
                if (layer.second) layers.push_back(layer.first);
            _map->setLayers(std::move(layers));
            _layersChanged = false;
        }
#ifdef ROCKY_CHART_TOUCH
        const auto* touch = dynamic_cast<const ChartTouch*>(_window.get());
        if (touch && touch->suppressTap())
        {
            _press.reset();
            if (const auto& pinch = touch->pinch()) applyPinch(*pinch);
        }
#endif
        if (const auto& press = _press; press && !_released) applyDrag(*press);
        _camera->center.x += _offset.x;
        _camera->center.y += _offset.y;
        _camera->eye.x += _offset.x;
        _camera->eye.y += _offset.y;
        _projection->top *= _zoom;
        _projection->bottom *= _zoom;
        _projection->left *= _zoom;
        _projection->right *= _zoom;
    }

    //! ImGui grants the press to the chart during picking. Stop at the first release even if another press follows.
    void applyDrag(const XY& press)
    {
        const auto state = _hud->state();
        auto point = state->mousePosition;
        if (!state->presses.empty() && !state->presses.front().down)
        {
            point = state->presses.front().position;
            _released = true;
        }
        const XY pos(point.x, point.y);
        if (!_dragged && glm::length(pos - press) < 6.0) return;
        const auto vp = viewport();
        const auto size = vp.upper - vp.lower;
        if (size.x <= 0.0 || size.y <= 0.0) return;
        _dragged = true;
        const XY span(_projection->right - _projection->left, _projection->bottom - _projection->top);
        _offset -= (pos - _cursor) * span * _zoom / size;
        _cursor = pos;
    }

#ifdef ROCKY_CHART_TOUCH
    //! Keep the ground point under the previous finger midpoint beneath the new midpoint.
    void applyPinch(const ChartTouch::Pinch& pinch)
    {
        const auto vp = viewport();
        for (const auto& finger : pinch.start)
        {
            if (!vp.contains(finger) || vp.masked({finger, finger}) ||
                (_controls && _controls->overlaps({finger, finger})))
                return;
        }
        const double before = glm::length(pinch.previous[1] - pinch.previous[0]);
        const double after = glm::length(pinch.current[1] - pinch.current[0]);
        if (std::min(before, after) < 12.0) return;

        const auto oldMid = (pinch.previous[0] + pinch.previous[1]) * 0.5;
        const auto newMid = (pinch.current[0] + pinch.current[1]) * 0.5;
        const auto size = vp.upper - vp.lower;
        if (size.x <= 0.0 || size.y <= 0.0) return;
        const auto unitsPerPixel = XY(_projection->right - _projection->left,
            _projection->bottom - _projection->top) / size;
        const double zoom = std::clamp(_zoom * before / after, 0.08, 32.0);
        _offset += ((oldMid - vp.center()) * _zoom - (newMid - vp.center()) * zoom) * unitsPerPixel;
        _zoom = zoom;
    }
#endif
#endif

    //! Accepts true heading in radians and the aircraft position independently of chart pan.
    void ownship(double lon, double lat, double heading)
    {
        _ownship = XY(earthRadius * glm::radians(lon), earthRadius * std::asinh(std::tan(glm::radians(lat))));
        _heading = heading;
    }

    //! Installs a higher layer in the same HUD pass, including its input mask.
    void setOverlay(std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
        std::function<bool(double, double, double, double, VkExtent2D)> covers, std::function<void()> prepared)
    {
        _overlayPrepared = std::move(prepared);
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
        const auto emptyProperties = JSON::object();
        for (const auto& item : content.at("features"))
        {
            ChartFeature f;
            geometry(f, item.at("geometry"));
            if (f.paths.empty()) continue;
            const auto fields = item.find("properties");
            const auto& props = fields == item.end() || fields->is_null() ? emptyProperties : *fields;
            const auto id = item.value("id", JSON(_features.size()));
            f.id = id.is_string() ? id.get<std::string>() : id.dump();
            f.name = props.value("name", f.id);
            f.symbol = props.value("symbol", std::string{});
            f.details = props.value("details", std::vector<std::string>{});
            auto text = f.name;
            if (props.value("airportType", -1) == 6) text = "UL " + text;
            if (f.symbol == "airspace" && f.details.size() >= 2)
            {
                text = airspaceCode(props, f.name);
                const int type = props.value("airspaceType", -1);
                f.contextOnly = type == 10 || type == 33 || text == "?" || (type == 0 && text == "E") ||
                    (type != 5 && type != 6 && f.details[1].rfind("FL", 0) == 0);
                f.ceiling = _renderer.layout(chartLimit(f.details[0]), _renderer.capitalPixels(24));
                f.floor = _renderer.layout(chartLimit(f.details[1]), _renderer.capitalPixels(24));
            }
            f.labelText = _renderer.layout(text, _renderer.capitalPixels(20));
            if (radioMark(f)) f.radioText = _renderer.layout(radioName(f), _renderer.capitalPixels(20));
            f.dash = props.value("dash", std::vector<double>{});
            if (std::any_of(f.dash.begin(), f.dash.end(), [](double v) { return !std::isfinite(v) || v < 1.0; }))
                throw std::runtime_error("Invalid plan feature line pattern");
            for (auto& length : f.dash) length *= std::max(1.0, _renderer.capitalPixels(20) / 12.0);
            f.airportType = props.value("airportType", -1);
            f.winchOnly = props.value("winchOnly", false);
            if (props.contains("primaryRunway"))
            {
                const auto& runway = props.at("primaryRunway");
                const double axis = runway.at("axis");
                if (!(axis >= 0.0 && axis < 180.0)) throw std::runtime_error("Invalid runway axis");
                f.primaryAxis = axis;
                f.surface = runway.at("surface").get<std::string>();
            }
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
                if (!f.ceiling.glyphs.empty())
                {
                    anchorAirspace(f);
                    const auto cap = _renderer.capitalPixels(20);
                    _plateReach = glm::max(_plateReach, XY(f.labelText.size.x +
                        std::max(f.ceiling.size.x, f.floor.size.x) + 4.0 * cap, 5.0 * cap));
                }
                const int type = props.value("airspaceType", -1);
                const bool equipment = type == 5 || type == 6;
                f.ink = f.restricted ? rgba(185, 16, 43) : rgba(0, 91, 158);
                if (type == 21) f.ink = rgba(0, 111, 63);
                if (f.fill == Fill::ControlZone)
                {
                    // A muted chart red and long dashes distinguish CTRs from solid, hatched restrictions.
                    f.ink = rgba(166, 35, 54);
                    f.dash = {30.0, 12.0};
                }
                else if (equipment) f.dash = {36.0, 10.0, 9.0, 10.0};
                if (f.restricted || f.fill == Fill::ControlZone) f.priority = 1;
                else if (equipment) f.priority = 2;
                else if (f.details.size() >= 2 && f.details[1] == "GND") f.priority = 3;
                else if (f.details.size() >= 2 && f.details[1].rfind("FL", 0) != 0) f.priority = 15;
            }
            else if (f.airportType == 4 || f.symbol == "military" || f.symbol == "closed" ||
                f.symbol == "obstacle" || f.symbol == "turbine")
                f.ink = rgba(187, 21, 54);
            else if (f.symbol == "field" || f.symbol == "civil" || f.symbol == "heliport" ||
                f.symbol == "glider" || f.symbol == "water" ||
                f.symbol == "compulsory" || f.symbol == "on request" || f.symbol == "NDB" || hasRose(f) ||
                f.symbol == "DME")
                f.ink = rgba(83, 43, 130);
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

    struct TintRow
    {
        std::vector<Crossing> crossings;
        std::array<int, 4> leftWinding{}; // Sum at the rectangular scissor's left edge, before circular clipping.
    };

    //! Scan-converts enabled volumes with half-open edges, including holes and disconnected parts.
    //! Reuse row storage across frames. No clipped geometry is written back into the picking index.
    void tint(PlanChartRenderer& draw, const Viewport& vp, XY world, XY scale,
        const std::vector<std::size_t>& visible)
    {
        const auto start = int(std::ceil(vp.lower.y - 0.5));
        const auto finish = int(std::ceil(vp.upper.y - 0.5));
        if (finish <= start) return;
        std::size_t crossings = 0;
        _rows.resize(finish - start);
        for (auto& row : _rows)
        {
            row.crossings.clear();
            row.leftWinding.fill(0);
        }
        const auto center = vp.center();
        const auto pixel = [&](XY p) { return center + (p - world) * XY(scale.x, -scale.y); };
        for (auto id : visible)
        {
            const auto& f = _features[id];
            if (f.fill == Fill::None) continue;
            for (const auto& ring : f.paths)
            {
                if (ring.winding == 0) continue;
                const auto lower = pixel({ring.lower.x, ring.upper.y});
                const auto upper = pixel({ring.upper.x, ring.lower.y});
                if (upper.x < vp.lower.x || lower.x > vp.upper.x || upper.y < start + 0.5 || lower.y > finish - 0.5)
                    continue;
                // Screen y is inverted. Normalize either GeoJSON winding before subtracting holes.
                const int sign = (ring.winding > 0) != ring.hole ? 1 : -1;
                auto point = pixel(ring.points.front());
                for (std::size_t k = 1; k < ring.points.size(); ++k)
                {
                    auto a = point;
                    point = pixel(ring.points[k]);
                    auto b = point;
                    const int change = a.y < b.y ? sign : -sign;
                    if (a.y > b.y) std::swap(a, b);
                    const auto first = std::max<double>(start, std::ceil(a.y - 0.5));
                    const auto last = std::min<double>(finish, std::ceil(b.y - 0.5));
                    if (last <= first) continue;
                    const double slope = (b.x - a.x) / (b.y - a.y);
                    for (int y = int(first); y < int(last); ++y)
                    {
                        auto& row = _rows[y - start];
                        const auto x = a.x + (y + 0.5 - a.y) * slope;
                        if (x <= vp.lower.x) row.leftWinding[unsigned(f.fill)] += change;
                        else if (x < vp.upper.x)
                        {
                            if (!draw.acceptCrossing(++crossings)) return;
                            row.crossings.push_back({x, change, f.fill});
                        }
                    }
                }
            }
        }
        constexpr std::array colors{rgba(0, 0, 0, 0), rgba(0, 127, 197, 22),
            rgba(216, 40, 58, 46), rgba(210, 25, 48, 34)};
        const auto style = [](const std::array<int, 4>& count) {
            return count[3] ? 3u : count[2] ? 2u : count[1] ? 1u : 0u;
        };
        const auto radius = (vp.upper - vp.lower) * 0.5;
        struct Span
        {
            XY lower, upper;
            unsigned style;
        };
        std::optional<Span> span;
        // Extend identical spans across adjacent rows. Every shared edge stays on the original raster boundary.
        const auto append = [&](double left, double right, int y, unsigned fill) {
            if (span && span->style == fill && span->lower.x == left && span->upper == XY(right, y))
                span->upper.y = y + 1;
            else
            {
                if (span) draw.surfaceRectangle(span->lower, span->upper, colors[span->style]);
                span = Span{XY(left, y), XY(right, y + 1), fill};
            }
        };
        for (int y = start; y < finish; ++y)
        {
            auto& row = _rows[y - start];
            auto count = row.leftWinding;
            auto active = style(count);
            if (row.crossings.empty() && active == 0) continue;
            std::sort(row.crossings.begin(), row.crossings.end(), [](const Crossing& a, const Crossing& b) {
                return a.x < b.x;
            });
            double left = vp.lower.x, right = vp.upper.x;
            if (vp.circular)
            {
                const double dy = (y + 0.5 - center.y) / radius.y;
                const double dx = radius.x * std::sqrt(std::max(0.0, 1.0 - dy * dy));
                left = center.x - dx;
                right = center.x + dx;
            }
            for (const auto& edge : row.crossings)
            {
                if (edge.x >= right) break;
                count[unsigned(edge.fill)] += edge.change;
                const unsigned next = style(count);
                if (next == active) continue;
                const auto x = std::max(edge.x, left);
                if (active && x > left) append(left, x, y, active);
                active = next;
                left = x;
            }
            // Crossings past the clip cannot affect the visible span. Closed rings balance beyond the viewport.
            if (active && right > left) append(left, right, y, active);
        }
        if (span) draw.surfaceRectangle(span->lower, span->upper, colors[span->style]);
    }

    //! Projects a feature path on demand, clipping dashes and restriction ticks at the view boundary.
    void drawPath(PlanChartRenderer& draw, const Viewport& vp, const ChartFeature& f, const Path& path,
        XY scale, XY world, double pen, bool selected) const
    {
        const auto center = vp.center();
        const auto toPixel = [&](XY p) { return center + (p - world) * XY(scale.x, -scale.y); };
        const auto lower = toPixel({path.lower.x, path.upper.y});
        const auto upper = toPixel({path.upper.x, path.lower.y});
        if (upper.x < vp.lower.x || lower.x > vp.upper.x || upper.y < vp.lower.y || lower.y > vp.upper.y) return;

        const bool airspace = f.symbol == "airspace";
        auto ink = selected ? rgba(0, 131, 167) : f.ink;
        if (f.contextOnly && !selected && f.priority > 2) ink.a = 0.56f;
        const double width = pen * (selected ? 2.9 : !airspace || (f.contextOnly && f.priority > 2) ? 1.0 :
            f.priority <= 2 ? 1.95 : 1.55);
        auto band = ink;
        band.a = f.contextOnly ? 0.06f : f.priority <= 2 ? 0.22f : 0.14f;
        const auto side = (path.winding > 0.0) == path.hole ? 1.0 : -1.0;
        const double period = std::accumulate(f.dash.begin(), f.dash.end(), 0.0);
        const bool phased = period > 0.0 || f.restricted;
        double phase = 0.0;
        auto point = toPixel(path.points.front());
        for (std::size_t i = 1; i < path.points.size(); ++i)
        {
            const auto a = point;
            point = toPixel(path.points[i]);
            const auto b = point;
            const auto delta = b - a;
            double first = 0.0, last = 1.0;
            const bool inside = vp.clip(a, delta, first, last);
            if (!inside && !phased) continue;
            const auto length = glm::length(delta);
            const auto origin = phase;
            // Dash and tick spacing includes the original lengths of fully clipped segments.
            if (phased) phase += length;
            if (!inside || length <= 1e-6) continue;

            const auto unit = delta / length;
            const auto inward = side * XY(-unit.y, unit.x);
            const auto clippedA = a + delta * first, clippedB = a + delta * last;
            if (airspace)
            {
                const auto offset = inward * (width * 1.9);
                stroke(draw, vp, a + offset, b + offset, band, float(width * 3.8));
                draw.line(clippedA, clippedB, rgba(255, 255, 249, 198), width + pen * 1.65);
            }
            const double begin = length * first, end = length * last;
            if (period == 0.0)
                draw.line(clippedA, clippedB, ink, width);
            else
            {
                const auto firstDash = std::floor((origin + begin) / period) * period - origin;
                for (std::size_t dash = 0; ; ++dash)
                {
                    const auto start = firstDash + static_cast<double>(dash) * period;
                    if (!(start < end)) break;
                    double offset = start;
                    for (std::size_t d = 0; d < f.dash.size(); ++d)
                    {
                        const double right = offset + f.dash[d];
                        if (d % 2 == 0 && right > begin && offset < end)
                            draw.line(a + std::max(begin, offset) * unit, a + std::min(end, right) * unit, ink, width);
                        offset = right;
                    }
                }
            }
            if (f.restricted)
            {
                const auto step = 5.0 * width;
                const auto firstTick = std::ceil((origin + begin) / step) * step - origin;
                for (std::size_t tick = 0; ; ++tick)
                {
                    const auto s = firstTick + static_cast<double>(tick) * step;
                    if (!(s < end)) break;
                    const auto p = a + unit * s;
                    stroke(draw, vp, p, p + width * (3.0 * inward + 1.5 * unit), ink, float(width * 0.7));
                }
            }
        }
    }

#ifdef ROCKY_HAS_IMGUI
    //! Draw the desktop toolbar only when this chart owns its controls.
    void toolbar(const Viewport& vp)
    {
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
    }

    //! Grant map presses and commit taps. Camera motion runs before traversal.
    std::optional<XY> handleInput(const Viewport& vp)
    {
        const auto& io = ImGui::GetIO();
        const auto pos = XY(io.MousePos.x, io.MousePos.y);
        if (!_externalControls) toolbar(vp);
        const bool overMap = vp.contains(pos) && !vp.masked({pos, pos}) &&
            std::none_of(_referenceBoxes.begin(), _referenceBoxes.end(),
                [&](const ScreenBox& b) { return b.overlaps({pos, pos}); }) &&
            !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !io.WantCaptureMouse;
#ifdef ROCKY_CHART_TOUCH
        const auto* touch = dynamic_cast<const ChartTouch*>(_window.get());
        if (touch && touch->suppressTap())
        {
            _press.reset();
            return {};
        }
#endif
        if (overMap && io.MouseWheel != 0.0f)
            _zoom = std::clamp(_zoom * std::exp(-0.2 * io.MouseWheel), 0.08, 32.0);
        if (ImGui::IsMouseClicked(0) && overMap)
        {
            _press = _cursor = pos;
            _dragged = _released = false;
            return pos;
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
            double distance = glm::dot(d, d);
            if (point.partner && radioMark(_features[point.feature]))
            {
                const auto& field = points[*point.partner];
                const auto cap = _renderer.capitalPixels(20);
                const auto toField = glm::length(field.position - click);
                // The actual runway mark wins its core. The outer compass ring selects the beacon.
                if (toField <= radius(_features[field.feature], cap)) distance = toleranceSquared;
                else if (hasRose(_features[point.feature]) && std::abs(std::sqrt(distance) - 2.45 * cap) <= 0.65 * cap)
                    distance = 0.0;
            }
            if (distance <= toleranceSquared) candidates.emplace_back(0, distance, point.feature);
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
        constexpr auto black = rgba(0, 0, 0);
        constexpr auto white = rgba(255, 255, 255);
        const XY start(vp.lower.x + cap * 0.55, vp.upper.y - cap * 0.48);
        const ScreenBox bar{start - XY(0.3, 1.94) * cap,
            start + XY(std::max(length, _scaleLabel.size.x) + 0.3 * cap, 0.32 * cap)};
        if (vp.contains(bar.lower) && vp.contains(bar.upper) && !vp.masked(bar))
        {
            occupied.push_back(bar);
            draw.halo(start - XY(0, 1.7 * cap), _scaleLabel, black, 0.08 * cap);
            for (bool casing : {true, false})
            {
                const auto color = casing ? white : black;
                const auto width = (casing ? 0.24 : 0.10) * cap;
                draw.line(start, start + XY(length, 0), color, width);
                for (double x : {0.0, length})
                    draw.line(start + XY(x, 0), start + XY(x, -0.32 * cap), color, width);
            }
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
                if (covered)
                {
                    const XY middle = origin + XY(0, text.size.y * 0.5);
                    const XY a = middle - XY(1.55 * cap, 0), b = middle - XY(0.3 * cap, 0);
                    draw.line(a, b, white, 0.23 * cap);
                    draw.line(a, b, black, 0.09 * cap);
                }
                draw.halo(origin, text, black, 0.08 * cap);
            }
        }
        if (w >= 6 * cap && vp.upper.y - vp.lower.y >= 3 * cap)
        {
            occupied.push_back({north - cap, north + XY(1, 1.8) * cap});
            draw.triangle(north + XY(0, -0.93) * cap, north + XY(-0.49, 0.28) * cap,
                north + XY(0.49, 0.28) * cap, rgba(255, 255, 250));
            draw.triangle(north + XY(0, -0.72) * cap, north + XY(-0.36, 0.20) * cap, north + XY(0.36, 0.20) * cap, ink);
            draw.halo(north + XY(-_northLabel.size.x * 0.5, cap * 0.4), _northLabel, ink, cap * 0.08);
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

    //! Queries the immutable feature index and retains the current chart priority and selection order.
    std::vector<std::size_t> visibleFeatures(const Viewport& vp, XY world, XY scale, double zoom, bool labels)
    {
        const auto half = (vp.upper - vp.lower) / (2.0 * scale);
        // Include plates whose anchor is off screen. Use the same scissor for text and its badge.
        const auto query = labels ? half + _plateReach / scale : half;
        const double lower[] = {world.x - query.x, world.y - query.y}, upper[] = {world.x + query.x, world.y + query.y};
        std::vector<std::size_t> visible;
        _index.Search(lower, upper, [&](const std::size_t& item) {
            const auto& f = _features[item];
            if (f.anchors.empty() && (f.upper.x < world.x - half.x || f.lower.x > world.x + half.x ||
                f.upper.y < world.y - half.y || f.lower.y > world.y + half.y)) return true;
            if (_layers[f.layer].visible && (_selected == item || zoom + 0.25 >= f.minZoom))
                visible.push_back(item);
            return true;
        });
        std::sort(visible.begin(), visible.end(), [&](auto a, auto b) {
            if ((_selected == a) != (_selected == b)) return _selected == a;
            return std::tie(_features[a].priority, a) < std::tie(_features[b].priority, b);
        });
        return visible;
    }

    //! Appends the chart prefix with identical fill priority, then paths in the original reverse order.
    void geometryPrefix(PlanChartRenderer& draw, const Viewport& vp, XY world, XY scale,
        const std::vector<std::size_t>& visible, double pen)
    {
        std::optional<rocky::detail::BenchmarkScope> phase;
        phase.emplace("chart.tint");
        tint(draw, vp, world, scale, visible);
        phase.emplace("chart.paths");
        for (auto iter = visible.rbegin(); iter != visible.rend() && draw.geometryCaptureFits(); ++iter)
        {
            const auto item = *iter;
            const auto& f = _features[item];
            if (f.type != ChartFeature::Type::Point)
            {
                for (const auto& path : f.paths) drawPath(draw, vp, f, path, scale, world, pen, _selected == item);
            }
        }
    }

    struct GeometryCacheView
    {
        std::uint64_t key;
        std::size_t zoomBand;
        VkExtent2D extent;
        XY lower, upper, world, scale;
        std::optional<std::size_t> selection;
        std::vector<bool> layers;
        double maxPhaseLength;
        bool oversized;
    };

    //! Reprojects a guard-band prefix while its projected positions and dash phase stay within half a pixel.
    bool reuseGeometry(const Viewport& vp, XY world, XY scale, double zoom, double pen)
    {
        constexpr auto guardPixels = 160.0;
        const auto size = vp.upper - vp.lower;
        const auto extent = _window->extent2D();
        const auto device = _window->getDevice();
        if (!_geometryCacheEnabled || vp.circular || !device ||
            size.x > 4096.0 - 2.0 * guardPixels || size.y > 4096.0 - 2.0 * guardPixels)
        {
            _geometryView.reset();
            _renderer.invalidateGeometryCache();
            return false;
        }
        const auto zoomBand = static_cast<std::size_t>(
            std::upper_bound(_geometryZoomLevels.begin(), _geometryZoomLevels.end(), zoom + 0.25) -
            _geometryZoomLevels.begin());
        const auto step = glm::abs(scale / _previousGeometryScale - 1.0);
        // A long dashed boundary can lose phase coherence much faster than the viewport changes scale.
        // Estimate the full per-frame error used by the reuse test before doing optional preparation.
        const auto phase = _geometryView ? _geometryView->maxPhaseLength : 0.0;
        const auto zoomMotion = std::max(step.x, step.y) * (glm::length(size) + phase);
        _previousGeometryScale = scale;
        if (_geometryView)
        {
            const auto& cached = *_geometryView;
            const auto factor = scale / cached.scale;
            const auto shift = vp.center() * (XY(1.0) - factor) + (cached.world - world) * XY(scale.x, -scale.y);
            const auto a = (vp.lower - shift) / factor;
            const auto b = (vp.upper - shift) / factor;
            const auto margin = guardPixels - 12.0 * pen - 3.0;
            const auto change = glm::abs(factor - 1.0);
            const auto error = std::max(change.x, change.y) * (glm::length(size) + cached.maxPhaseLength);
            const bool sameLayers = cached.layers.size() == _layers.size() &&
                std::equal(cached.layers.begin(), cached.layers.end(), _layers.begin(),
                    [](bool previous, const FeatureLayer& current) { return previous == current.visible; });
            if (cached.extent.width == extent.width && cached.extent.height == extent.height &&
                cached.lower == vp.lower && cached.upper == vp.upper && cached.zoomBand == zoomBand &&
                cached.selection == _selected && sameLayers && error <= 0.5 &&
                a.x >= vp.lower.x - margin && a.y >= vp.lower.y - margin &&
                b.x <= vp.upper.x + margin && b.y <= vp.upper.y + margin)
            {
                if (_renderer.useGeometryCache(cached.key, device.get(), extent, factor, shift, vp.lower, vp.upper))
                    return true;
                if (cached.oversized || ++_cacheRetryFrames < 12)
                    return false;
            }
        }

        // Require roughly four frames of expected use under the half-pixel bound. A zoom reversal
        // can still reuse the previous immutable batch without an upload.
        if (zoomMotion > 0.125) return false;
        _renderer.invalidateGeometryCache();
        _cacheRetryFrames = 0;
        const auto start = std::chrono::steady_clock::now();
        const Viewport expanded{vp.lower - guardPixels, vp.upper + guardPixels, false, {}};
        const auto guarded = visibleFeatures(expanded, world, scale, zoom, false);
        std::vector<bool> layers;
        layers.reserve(_layers.size());
        for (const auto& layer : _layers)
            layers.push_back(layer.visible);
        double maxPhaseLength = 0.0;
        for (const auto id : guarded)
        {
            const auto& feature = _features[id];
            if (!feature.dash.empty() || feature.restricted)
                for (const auto& path : feature.paths)
                    maxPhaseLength = std::max(maxPhaseLength, path.length * std::max(scale.x, scale.y));
        }
        const auto key = ++_nextGeometryKey;
        _renderer.beginGeometryCapture(key, expanded.lower, expanded.upper);
        geometryPrefix(_renderer, expanded, world, scale, guarded, pen);
        _geometryView.emplace(GeometryCacheView{key, zoomBand, extent, vp.lower, vp.upper, world, scale,
            _selected, std::move(layers), maxPhaseLength, !_renderer.geometryCaptureFits()});
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
        _renderer.finishGeometryCapture(static_cast<std::uint64_t>(elapsed));
        _renderer.begin(vp.lower, vp.upper);
        return false;
    }

    //! Queries visible features and renders them independently of the raster pager's tile readiness.
    void draw(bool allowCache = true, bool processInput = true)
    {
        const rocky::detail::BenchmarkScope trace("chart.prepare");
        const auto vp = viewport();
        auto& draw = _renderer;
        draw.beginFrame();
        draw.begin(vp.lower, vp.upper);
        const auto scale = (vp.upper - vp.lower) /
            XY(_projection->right - _projection->left, _projection->top - _projection->bottom);
        if (scale.x <= 0.0 || scale.y <= 0.0) return;
        const XY world(_camera->center.x, _camera->center.y);
        const auto zoom = std::log2(std::min(scale.x, scale.y) * (2.0 * glm::pi<double>() * earthRadius / 256.0));
        const auto visible = visibleFeatures(vp, world, scale, zoom, true);

        std::vector<ScreenBox> occupied;
        const double cap = draw.capitalPixels(20);
        std::vector<VisiblePoint> points;
        std::vector<std::pair<ScreenBox, std::size_t>> labels;
        // Separate CPU geometry costs from pager work and GPU completion in interactive captures.
        std::optional<rocky::detail::BenchmarkScope> phase;
        const auto pen = std::max(1.0, cap / 16.0);
        bool reused = false;
        if (allowCache)
        {
            try
            {
                reused = reuseGeometry(vp, world, scale, zoom, pen);
            }
            catch (const std::bad_alloc&)
            {
                _geometryView.reset();
                draw.abandonGeometryCapture();
                draw.begin(vp.lower, vp.upper);
            }
        }
        if (!reused) geometryPrefix(draw, vp, world, scale, visible, pen);
        phase.emplace("chart.symbols");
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
                if (!vp.contains(p, r) || vp.masked(box) ||
                    std::any_of(_referenceBoxes.begin(), _referenceBoxes.end(), clear))
                {
                    path.label.shown = false;
                    continue;
                }

                // During point placement occupied[i] is the core of points[i]. Only a single matching
                // aerodrome/radio collision may share space. Selection can put either feature first.
                std::optional<std::size_t> partner;
                bool blocked = false;
                for (std::size_t i = 0; i < points.size(); ++i)
                {
                    if (!clear(occupied[i])) continue;
                    const auto& other = _features[points[i].feature];
                    if (partner || points[i].partner ||
                        !((runwayMark(f) && radioMark(other)) || (radioMark(f) && runwayMark(other))))
                    {
                        blocked = true;
                        break;
                    }
                    partner = i;
                }
                if (blocked)
                {
                    path.label.shown = false;
                    continue;
                }
                if (partner) points[*partner].partner = points.size();
                occupied.push_back(box);
                points.push_back({p, item, &path.label, partner});
            }
        }
        // Draw roses only for admitted stations. A masked or rejected point must not leave a detached ring.
        for (const auto& point : points)
        {
            const auto& f = _features[point.feature];
            if (!hasRose(f)) continue;
            rose(draw, vp, point.position, f, cap);
            occupied.push_back({point.position - 2.5 * cap, point.position + 2.5 * cap});
        }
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
            if (point.partner && radioMark(f)) continue;
            symbol(draw, point.position, f, _heliport, _selected == point.feature, radius(f, cap));
        }
        phase.emplace("chart.labels");
        // Merge point and area priorities. Optional heliport text cannot displace controlled limits.
        auto next = points.begin();
        for (auto item : visible)
        {
            auto& f = _features[item];
            if (f.type == ChartFeature::Type::Point)
            {
                while (next != points.end() && next->feature == item)
                {
                    if (next->partner)
                    {
                        const auto& other = points[*next->partner];
                        if (*next->partner > static_cast<std::size_t>(next - points.begin()))
                        {
                            const bool field = runwayMark(f);
                            pairedLabel(draw, vp, field ? *next : other, field ? other : *next,
                                _features, _heliport, occupied, cap, _selected, labels);
                        }
                    }
                    else if (auto box = label(draw, vp, next->position, f, *next->label, occupied, cap))
                        labels.emplace_back(*box, item);
                    ++next;
                }
            }
            else if (!f.anchors.empty())
            {
                // Retain background geometry and the full tap inventory at every label scale.
                if (f.contextOnly && f.priority > 2 && _selected != item && zoom < 13.75) continue;
                for (const auto& [position, normal] : f.anchors)
                {
                    const auto p = vp.center() + (position - world) * XY(scale.x, -scale.y);
                    if (auto box = plate(draw, vp, f, p, XY(normal.x, -normal.y), cap, occupied, ship))
                        labels.emplace_back(*box, item);
                }
            }
            else
            {
                const auto p = vp.center() + (f.anchor - world) * XY(scale.x, -scale.y);
                if (auto box = label(draw, vp, p, f, f.label, occupied, cap)) labels.emplace_back(*box, item);
            }
        }
        phase.reset();
        if (ship) aircraft(*ship, cap);
        if (_overlay)
        {
            const auto extent = _window->extent2D();
            draw.clip({0.0, 0.0}, {extent.width, extent.height});
            _overlay(draw, extent);
        }
#ifdef ROCKY_HAS_IMGUI
        if (processInput && _hud)
            if (const auto click = handleInput(vp))
                pick(*click, vp, world, scale, visible, points, labels);
#else
        static_cast<void>(processInput);
#endif
        _prepared = true;
    }

    bool _prepared = false;
    std::optional<std::uint64_t> _recorded;
    PlanChartRenderer _renderer;
    const bool _geometryCacheEnabled = std::getenv("ROCKY_NO_PLAN_GEOMETRY_CACHE") == nullptr;
    std::vector<double> _geometryZoomLevels;
    std::optional<GeometryCacheView> _geometryView;
    std::uint64_t _nextGeometryKey = 0;
    unsigned _cacheRetryFrames = 0;
    XY _previousGeometryScale{1.0};
    XY _plateReach{0.0};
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
    std::vector<TintRow> _rows;
    std::vector<std::string> _credits;
    RTree<std::size_t, double, 2> _index;
    std::vector<std::pair<Layer::Ptr, bool>> _tileLayers;
    bool _layersChanged = false, _externalControls = false;
    XY _offset{0.0}, _cursor{0.0};
    double _zoom = 1.0;
    std::optional<XY> _press, _previousClick;
    std::optional<std::size_t> _selected, _previousSelection;
    bool _dragged = false, _released = false, _posePending = false;
    std::function<void(PlanChartRenderer&, VkExtent2D)> _overlay;
    std::function<void()> _overlayPrepared;
    std::function<bool(double, double, double, double, VkExtent2D)> _overlayCovers;
    std::unique_ptr<WindowChartPass> _pass;
#ifdef ROCKY_HAS_IMGUI
    std::unique_ptr<WindowImGuiHUD> _hud;
    CallbackSub _inputUpdate;
#endif
};

std::shared_ptr<PlanChart> addPlanChart(Application& app, const Window& window, const FlightMapView& view,
    const JSON& config, const std::string& referrer, const VkRect2D& area, bool circular, float pixelsPerMm, bool interactive)
{
    return std::make_shared<PlanChart>(app, window, view, config, referrer, area, circular, pixelsPerMm, interactive);
}

void useCockpitControls(PlanChart& chart)
{
    chart.useCockpit();
}

bool recordedPlanChart(const PlanChart& chart, std::uint64_t frame)
{
    return chart.recorded(frame);
}

PlanChartGeometryCacheStats planChartGeometryCacheStats(const PlanChart& chart)
{
    return chart.geometryCacheStats();
}

void controlPlanChart(PlanChart& chart, rocky_panel::CockpitAction action)
{
    chart.control(action);
}

void describePlanChart(const PlanChart& chart, rocky_panel::CockpitSnapshot& snapshot)
{
    chart.describe(snapshot);
}

void requestPlanChartUpdate(PlanChart& chart)
{
    chart.requestUpdate();
}

void setPlanOwnship(PlanChart& chart, double lon, double lat, double heading)
{
    chart.ownship(lon, lat, heading);
}

void setPlanChartOverlay(PlanChart& chart, std::function<void(PlanChartRenderer&, VkExtent2D)> draw,
    std::function<bool(double, double, double, double, VkExtent2D)> covers, std::function<void()> prepared)
{
    chart.setOverlay(std::move(draw), std::move(covers), std::move(prepared));
}
