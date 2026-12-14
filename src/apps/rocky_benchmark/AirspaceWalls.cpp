#include "AirspaceWalls.h"
#include "PlanChartRenderer.h"

#include <rocky/vsg/VSGUtils.h>
#include <nlohmann/json.hpp>
#include <vsg/nodes/Switch.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace ROCKY_NAMESPACE;

namespace
{
    using Column = std::array<double, 4>;
    using Json = nlohmann::json;

    using Point = std::array<double, 2>;

    enum class Position { Outside, Below, Inside, Above };

    struct Volume
    {
        std::string name;
        std::vector<std::vector<Point>> rings;
        std::array<std::pair<int, double>, 2> limits;
        Point low{180, 90}, high{-180, -90};
        Position last = Position::Outside;
        std::string entry;
        bool unknownCeiling = false;
        bool context = false;

        //! Bound complete geographic rings once when the local pack is opened.
        void measure()
        {
            for (const auto& ring : rings)
            {
                if (ring.size() < 4 || ring.front() != ring.back())
                    throw std::runtime_error("Invalid vertical cue footprint");
                for (const auto& point : ring)
                    for (unsigned i = 0; i < 2; ++i)
                    {
                        low[i] = std::min(low[i], point[i]);
                        high[i] = std::max(high[i], point[i]);
                    }
            }
        }

        //! Fast reject before the even-odd test on complete rings, including holes.
        bool covers(double lon, double lat) const
        {
            if (lon < low[0] || lon > high[0] || lat < low[1] || lat > high[1]) return false;
            bool inside = false;
            for (const auto& ring : rings)
                for (std::size_t i = 1; i < ring.size(); ++i)
                {
                    const auto& a = ring[i - 1];
                    const auto& b = ring[i];
                    if ((a[1] > lat) != (b[1] > lat) && lon < a[0] + (b[0] - a[0]) * (lat - a[1]) / (b[1] - a[1]))
                        inside = !inside;
                }
            return inside;
        }
    };

    //! Replay-thread state. Distances use native heights and original geoid posts, never the displayed mesh.
    struct VerticalReplay
    {
        std::array<double, 4> bounds;
        std::vector<Volume> volumes, sectors;
        bool showBaseDistance;
        bool standard;
        double west, north, dx, dy;
        int cols, rows;
        std::vector<double> offsets;

        //! Validate regional data once, outside the render loop. Reject ambiguous units and open footprints.
        VerticalReplay(const Json& package, bool readout) : showBaseDistance(readout)
        {
            standard = package.value("replayAtmosphere", "") == "ISA-1976-demo";
            bounds = package.at("bounds").get<decltype(bounds)>();
            const auto& grid = package.at("egm2008");
            west = grid.at("west");
            north = grid.at("north");
            dx = grid.at("dx");
            dy = grid.at("dy");
            cols = grid.at("cols");
            rows = grid.at("rows");
            offsets = grid.at("values").get<std::vector<double>>();
            if (cols < 2 || rows < 2 || std::size_t(cols) * rows != offsets.size() || offsets.size() > 250000 ||
                !(dx > 0 && dy < 0) || std::any_of(offsets.begin(), offsets.end(), [](double v) { return std::abs(v) > 150; }))
                throw std::runtime_error("Invalid regional EGM2008 window");
            for (const auto& feature : package.at("features"))
            {
                auto& v = volumes.emplace_back();
                v.name = feature.at("name").get<std::string>();
                const auto& type = feature.at("type");
                v.context = type == 5 || type == 6 || (type == 0 && feature.at("class") == 4);
                v.rings = feature.at("rings").get<decltype(v.rings)>();
                for (unsigned i = 0; i < 2; ++i)
                {
                    const auto& limit = feature.at(i == 0 ? "lower" : "upper");
                    const auto& datum = limit.at("referenceDatum");
                    const auto& unit = limit.at("unit");
                    if (standard && datum == 2 && unit == 6)
                    {
                        const double fl = limit.at("value");
                        if (!(fl >= 0 && fl <= 600)) throw std::runtime_error("Invalid ISA replay level");
                        v.limits[i] = {2, fl * 30.48};
                        continue;
                    }
                    if ((datum != 0 && datum != 1) || (unit != 0 && unit != 1))
                        throw std::runtime_error("Unsupported vertical comparison");
                    v.limits[i] = {datum.get<int>(), limit.at("value").get<double>() * (unit == 1 ? 0.3048 : 1.0)};
                }
                v.measure();
            }
            if (package.contains("sectors"))
                for (const auto& feature : package.at("sectors"))
                {
                    const auto& lower = feature.at("lower");
                    if (!lower.is_object() || !lower.contains("value") || !lower.at("value").is_number()) continue;
                    const auto unit = lower.value("unit", -1), datum = lower.value("referenceDatum", -1);
                    const bool pressure = unit == 6 && datum == 2;
                    if (!pressure && ((unit != 0 && unit != 1) || (datum != 0 && datum != 1))) continue;
                    const auto category = feature.at("icao").get<int>();
                    if (category < 0 || category > 4) continue;
                    auto& sector = sectors.emplace_back();
                    sector.name = std::string(1, char('A' + category)) + " " + feature.at("name").get<std::string>();
                    sector.rings = feature.at("rings").get<decltype(sector.rings)>();
                    sector.measure();
                    const auto& upper = feature.at("upper");
                    sector.unknownCeiling = !upper.is_object() ||
                        (upper.value("referenceDatum", -1) == 2 && (!standard || upper.value("value", 999.0) > 600));
                    sector.limits[0] = {datum, lower.at("value").get<double>() * (unit == 1 ? 0.3048 : 1.0)};
                }
        }

        //! Sample only within the package and grid. A transition requires two successive samples inside the footprint.
        AirspaceCue sample(double lon, double lat, double ground, double height, bool reset)
        {
            const double x = (lon - west) / dx, y = (lat - north) / dy;
            if (!(lon >= bounds[0] && lon <= bounds[2] && lat >= bounds[1] && lat <= bounds[3] &&
                x >= 0 && x < cols - 1 && y >= 0 && y < rows - 1 && std::isfinite(ground) && std::isfinite(height)))
            {
                for (auto& v : volumes) v.last = Position::Outside;
                return {"", "VERTICAL UNKNOWN"};
            }
            const auto column = int(x), row = int(y);
            const auto interpolate = [&](int j) {
                const auto i = j * cols + column;
                return offsets[i] + (x - column) * (offsets[i + 1] - offsets[i]);
            };
            const auto geoid = interpolate(row) + (y - row) * (interpolate(row + 1) - interpolate(row));
            // The replay samples pressure independently of the display triangles. ISA equates pressure
            // altitude to geopotential height. Geometric heights are needed for ranking and mixed references.
            constexpr double radius = 6356766.0;
            const double z = height - geoid;
            const double pressureAltitude = radius * z / (radius + z);
            const double bases[] = {ground, geoid};
            const auto geometric = [&](const std::pair<int, double>& limit) {
                return limit.first == 2 ? geoid + radius * limit.second / (radius - limit.second) :
                    bases[limit.first] + limit.second;
            };
            AirspaceCue cue;
            unsigned count = 0;
            double best = std::numeric_limits<double>::infinity();
            for (auto& volume : volumes)
            {
                if (reset) volume.last = Position::Outside;
                if (!volume.covers(lon, lat))
                {
                    volume.last = Position::Outside;
                    continue;
                }
                const auto& limits = volume.limits;
                const auto floor = geometric(limits[0]);
                const auto ceiling = geometric(limits[1]);
                if (floor >= ceiling)
                {
                    volume.last = Position::Outside;
                    continue;
                }
                ++count;
                const bool below = limits[0].first == 2 ? pressureAltitude < limits[0].second : height < floor;
                const bool above = limits[1].first == 2 ? pressureAltitude > limits[1].second : height > ceiling;
                const auto now = below ? Position::Below : above ? Position::Above : Position::Inside;
                if (now != volume.last)
                {
                    volume.entry = volume.last == Position::Below ? "IN FROM BELOW" :
                        volume.last == Position::Above ? "IN FROM ABOVE" : "INSIDE";
                    volume.last = now;
                }
                // Prefer a nearby controlled or special-use boundary to a broad equipment or background
                // sector. Count all overlapping volumes independently of the displayed status.
                const auto gap = std::min(std::abs(height - floor), std::abs(height - ceiling));
                const auto contextPenalty = volume.context ? 600.0 : 0.0;
                const auto rank = contextPenalty + (now == Position::Inside ? -1.0 / (1.0 + gap) : gap);
                if (rank >= best) continue;
                best = rank;
                cue.name = volume.name;
                cue.state = now == Position::Below ? "BELOW FLOOR" :
                    now == Position::Above ? "ABOVE CEILING" : volume.entry;
            }
            if (count > 1) cue.name += " +" + std::to_string(count - 1);
            if (!showBaseDistance && !cue.state.empty()) return cue;
            // Even a TMA with an unresolved FL ceiling has a usable AMSL floor. Never invent FL clearance.
            double nearest = std::numeric_limits<double>::infinity();
            double flightLevel = nearest;
            const Volume* pressure = nullptr;
            const Volume* base = nullptr;
            double gap = 0.0;
            for (const auto& sector : sectors)
            {
                if (!sector.covers(lon, lat)) continue;
                const auto& lower = sector.limits[0];
                if (lower.first == 2 && (!standard || lower.second < 0 || lower.second > 600))
                {
                    if (lower.second < flightLevel)
                    {
                        flightLevel = lower.second;
                        pressure = &sector;
                    }
                    continue;
                }
                const auto offset = (lower.first == 2 ? geometric({2, lower.second * 30.48}) : geometric(lower)) - height;
                if ((offset < 0 && !sector.unknownCeiling) || std::abs(offset) >= nearest) continue;
                base = &sector;
                nearest = std::abs(offset);
                gap = offset;
            }
            if (showBaseDistance && base)
            {
                const int feet = int(std::floor(gap / 3.048)) * 10;
                const auto value = feet < 0 ? std::to_string(feet) : feet > 0 ? "+" + std::to_string(feet) : "<10";
                cue.floor = base->name + "  BASE " + value + " ft" + (gap < 0 ? "  TOP ?" : "");
            }
            else if (!showBaseDistance && base && nearest < 1250.0)
            {
                // A resolved floor alone can support a relative position, never a containment claim.
                cue.name = base->name;
                cue.state = gap > 0 ? "BELOW FLOOR" : gap < 0 ? "ABOVE BASE  TOP ?" : "AT BASE";
            }
            else if (showBaseDistance && pressure)
                cue.floor = pressure->name + "  FL" + std::to_string(int(flightLevel)) + "  REL ?";
            return cue;
        }
    };

    constexpr auto vertexSource = R"glsl(#version 450
layout(push_constant) uniform PushConstants { mat4 projection; mat4 modelview; } pc;
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 color;
layout(location = 2) in float distanceAlong;
layout(location = 0) out vec4 vertexColor;
layout(location = 1) out vec3 wall;
void main()
{
    vec4 eye = pc.modelview * vec4(position, 1.0);
    gl_Position = pc.projection * eye;
    // Mesh columns always consist of a floor vertex followed by a ceiling vertex.
    wall = vec3(float(gl_VertexIndex & 1), length(eye.xyz), distanceAlong);
    vertexColor = color;
}
)glsl";

    constexpr auto fragmentSource = R"glsl(#version 450
layout(location = 0) in vec4 vertexColor;
layout(location = 1) in vec3 wall;
layout(location = 0) out vec4 color;
void main()
{
    float alpha = vertexColor.a;
    float fade = 1.0 - smoothstep(3000.0, 8000.0, wall.y);
    if (alpha < 0.2)
    {
        float edge = min(wall.x, 1.0 - wall.x);
        float pixels = edge / max(fwidth(wall.x), 0.00001);
        // Teeth point into the volume. A floor points up, a ceiling down. Anchor the phase to the wall in metres.
        float periodPixels = 300.0 / max(fwidth(wall.z), 0.001);
        float spacing = abs(fract(wall.z / 300.0 + 0.5) - 0.5) * periodPixels;
        float tooth = 1.0 - smoothstep(12.0, 14.0, pixels + 1.45 * spacing);
        float visible = smoothstep(25.0, 55.0, periodPixels) * smoothstep(38.0, 70.0, 1.0 / max(fwidth(wall.x), 0.00001));
        float rim = 1.0 - smoothstep(1.0, 3.2, pixels);
        alpha += 0.69 * max(rim, tooth * visible);
    }
    color = vec4(vertexColor.rgb, alpha * fade);
}
)glsl";

    // Each strip carries both end codes, its length and a signed marking height (negative on soft surfaces).
    constexpr auto runwayFragment = R"glsl(
layout(location = 0) in vec4 strip;
layout(location = 1) in vec3 wall;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 3, std430) readonly buffer RunwayGlyphs { vec4 glyphs[]; };

// Evaluate one B612 outline in a runway-aligned cell. Index 10, 11 or 12 denotes L, R or C.
float paintGlyph(int index, vec2 cell, vec2 footprint)
{
    if (any(greaterThan(abs(cell - 0.5), vec2(0.55)))) return 0.0;
    vec4 bounds = glyphs[2 * index];
    return chartCoverage(int(glyphs[2 * index + 1].x), bounds.xy + cell * bounds.zw, footprint * bounds.zw);
}

void main()
{
    // Edge zero is on the left looking from the low end. Rotate both axes for the reciprocal approach.
    bool reverse = wall.z > 0.5 * strip.z;
    float x = reverse ? 1.0 - wall.x : wall.x;
    float distanceIn = reverse ? strip.z - wall.z : wall.z;
    int code = int(round(reverse ? strip.y : strip.x));
    int suffix = code / 100;
    float height = abs(strip.w);
    float y = (distanceIn - 15.0) / height;
    vec2 footprint = max(vec2(fwidth(wall.x) / 0.34, fwidth(wall.z) / height), vec2(0.00001));
    float legible = 1.0 - smoothstep(0.08, 0.22, max(footprint.x, footprint.y));
    float paint = 0.0;
    if (code > 0 && legible > 0.0)
    {
        if (suffix > 0 && y > 1.10)
            paint = paintGlyph(9 + suffix, vec2((x - 0.5) / 0.34 + 0.5, (y - 1.2) / 0.75),
                footprint / vec2(1.0, 0.75));
        else
        {
            bool left = x < 0.5;
            int digit = left ? (code / 10) % 10 : code % 10;
            paint = paintGlyph(digit, vec2((x - (left ? 0.30 : 0.70)) / 0.34 + 0.5, y), footprint);
        }
    }

    float across = abs(wall.x - 0.5);
    float px = max(fwidth(wall.x), 0.0001);
    float border = smoothstep(0.45 - px, 0.45, across);
    float dash = 1.0 - smoothstep(0.21, 0.25, abs(fract(wall.z / 60.0) - 0.5));
    float stripe = (1.0 - smoothstep(0.012, 0.012 + px, across)) * dash;
    bool paved = strip.w > 0.0;
    if (!paved || (code > 0 && y < (suffix > 0 ? 2.1 : 1.15))) stripe = 0.0;
    float detail = 1.0 - smoothstep(0.08, 0.42, px);
    float ink = max(max(border, stripe) * detail, paint * legible);
    vec3 surface = paved ? vec3(0.045, 0.057, 0.070) : vec3(0.16, 0.28, 0.07);
    color = vec4(mix(surface, vec3(0.96), ink), 1.0 - smoothstep(4500.0, 24000.0, wall.y));
}
)glsl";

    constexpr auto surfaceVertex = R"glsl(#version 450
layout(push_constant) uniform PushConstants { mat4 projection; mat4 modelview; } pc;
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 material;
layout(location = 2) in float north;
layout(location = 0) out vec3 eye;
layout(location = 1) out vec2 grid;
layout(location = 2) flat out vec3 ink;
void main()
{
    vec4 view = pc.modelview * vec4(position, 1.0);
    gl_Position = pc.projection * view;
    eye = view.xyz;
    grid = vec2(material.w, north) / 400.0;
    ink = material.xyz;
}
)glsl";

    constexpr auto surfaceFragment = R"glsl(#version 450
layout(location = 0) in vec3 eye;
layout(location = 1) in vec2 grid;
layout(location = 2) flat in vec3 ink;
layout(location = 0) out vec4 color;
void main()
{
    // Only the closest boundary can contribute a lattice at a pixel. An invisible face must not mask another one.
    // Suppress a crossing close to the eye without cutting a horizontal slit across distant AGL slopes.
    float range = length(eye);
    float crossing = max(smoothstep(1.0, 24.0, abs(eye.y)), smoothstep(80.0, 450.0, range));
    float fade = (1.0 - smoothstep(3000.0, 8000.0, range)) *
        (1.0 - smoothstep(300.0, 1250.0, abs(eye.y))) * crossing;
    // Use a world-fixed lattice so a large face has motion parallax even without its rim in view.
    vec2 footprint = max(fwidth(grid), vec2(0.00001));
    vec2 distancePx = abs(fract(grid + 0.5) - 0.5) / footprint;
    // A foreshortened axis must not erase the still resolvable perpendicular lines.
    vec2 lines = (1.0 - smoothstep(vec2(0.55), vec2(1.65), distancePx)) *
        (1.0 - smoothstep(vec2(0.025), vec2(0.085), footprint));
    // A solid lattice marks a floor. Break the lines on a ceiling, independent of which side is visible.
    if (ink.r < 0.0)
    {
        // Filter each dash along its own line. Converge to the mean duty cycle below pixel resolution.
        vec2 dash = abs(fract(grid.yx * 8.0 + 0.5) - 0.5);
        vec2 pattern = 1.0 - smoothstep(vec2(0.26), vec2(0.39), dash);
        lines *= mix(pattern, vec2(0.65), smoothstep(vec2(0.025), vec2(0.10), footprint.yx));
    }
    // The vertical fade assumes level replay. The depth and colour passes discard the same samples.
    if (fade < 0.001) discard;
    color = vec4(abs(ink), (0.055 + 0.41 * max(lines.x, lines.y)) * fade);
}
)glsl";

    struct Geometry
    {
        std::vector<vsg::vec3> vertices;
        std::vector<vsg::vec4> colors;
        std::vector<std::uint32_t> indices;
        std::vector<float> stations;
    };

    struct GeometryBudget
    {
        static constexpr std::size_t limit = 32u * 1024u * 1024u;
        std::size_t bytes = 0;

        //! Reserves immutable vertex and index payload before allocating or appending it.
        void add(std::size_t vertices, std::size_t indices)
        {
            constexpr auto vertexSize = sizeof(vsg::vec3) + sizeof(vsg::vec4) + sizeof(float);
            constexpr auto indexSize = sizeof(std::uint32_t);
            auto available = limit - bytes;
            if (vertices > available / vertexSize)
                throw std::runtime_error("Regional airspace geometry exceeds the replay payload budget");
            available -= vertices * vertexSize;
            if (indices > available / indexSize)
                throw std::runtime_error("Regional airspace geometry exceeds the replay payload budget");
            bytes += vertices * vertexSize + indices * indexSize;
        }
    };

    //! Accept only reciprocal two-digit designators with matching L/R/C suffixes. Never infer one from a heading.
    bool runwayNames(const std::string& pair, std::array<std::string, 2>& names)
    {
        const auto split = pair.find('/');
        if (split == std::string::npos) return false;
        names = {pair.substr(0, split), pair.substr(split + 1)};
        const auto number = [](const std::string& name) {
            if ((name.size() != 2 && name.size() != 3) || name[0] < '0' || name[0] > '9' ||
                name[1] < '0' || name[1] > '9') return 0;
            return 10 * (name[0] - '0') + (name[1] - '0');
        };
        const int a = number(names[0]), b = number(names[1]);
        if (a < 1 || b < 1 || a > 36 || b > 36 || std::abs(a - b) != 18 || names[0].size() != names[1].size())
            return false;
        if (names[0].size() == 2) return true;
        const char x = names[0][2], y = names[1][2];
        return (x == 'L' && y == 'R') || (x == 'R' && y == 'L') || (x == 'C' && y == 'C');
    }

    //! Encode a validated designator as number plus 100/200/300 for the L/R/C glyph table entries.
    float runwayCode(const std::string& name)
    {
        const int suffix = name.size() == 2 ? 0 : name[2] == 'L' ? 100 : name[2] == 'R' ? 200 : 300;
        return float(suffix + (name[0] - '0') * 10 + (name[1] - '0'));
    }

    //! Compile DEM-sampled runway edges for the depth-tested perspective pass. Never extend to approach paths.
    void appendLandmarks(Geometry& mesh, std::vector<SyntheticMark>& marks, const Json& data,
        const SRSOperation& toWorld, const glm::dvec3& origin, GeometryBudget& budget)
    {
        for (const auto& mark : data.at("marks"))
        {
            const auto p = mark.at("point").get<std::array<double, 3>>();
            glm::dvec3 ground(p[0], p[1], p[2]);
            if (std::abs(p[0]) > 180 || std::abs(p[1]) > 90 || !toWorld.transform(ground, ground))
                throw std::runtime_error("Invalid synthetic landmark");
            auto name = mark.at("name").get<std::string>();
            // Older packs duplicated the single runway's designators after the ICAO code on the airport sign.
            if (mark.at("kind") == "airport" && name.size() > 5 && name[4] == ' ')
            {
                std::array<std::string, 2> names;
                if (runwayNames(name.substr(5), names)) name.resize(4);
            }
            marks.push_back({mark.at("id"), name, mark.at("kind"), p[0], p[1], p[2], to_vsg(ground)});
        }
        for (const auto& runway : data.at("runways"))
        {
            const auto& strip = runway.at("strip");
            if (strip.size() < 4 || strip.size() % 2 != 0 || strip.size() > 320)
                throw std::runtime_error("Invalid runway strip");
            budget.add(strip.size(), (strip.size() / 2 - 1) * 6);
            const auto length = strip.back().at(3).get<float>();
            if (length < 150.0f || strip.front().at(3) != 0.0) throw std::runtime_error("Invalid runway length");
            std::array<std::string, 2> names;
            const bool named = runwayNames(runway.value("ends", std::string{}), names);
            if (!named) std::clog << "Omitting unverified runway designators for " << runway.at("id") << '\n';
            // Elongate the digits along the approach axis for perspective. Keep both ends clear on short strips.
            const float height = std::min(145.0f, length * 0.13f);
            const vsg::vec4 material(named ? runwayCode(names[0]) : 0.0f, named ? runwayCode(names[1]) : 0.0f,
                length, runway.at("paved").get<bool>() ? height : -height);
            double station = -1.0;
            for (std::size_t i = 0; i < strip.size(); ++i)
            {
                const auto p = strip.at(i).get<Column>();
                if ((i % 2 == 0 && p[3] <= station) || (i % 2 == 1 && p[3] != station))
                    throw std::runtime_error("Invalid runway station order");
                station = p[3];
                // A small visual offset keeps the reference strip clear of coplanar terrain triangles.
                glm::dvec3 point(p[0], p[1], p[2] + 2.0);
                if (std::abs(p[0]) > 180 || std::abs(p[1]) > 90 || p[3] < 0 || p[3] > 6001 ||
                    !toWorld.transform(point, point))
                    throw std::runtime_error("Invalid runway vertex");
                const auto k = static_cast<std::uint32_t>(mesh.vertices.size());
                mesh.vertices.emplace_back(to_vsg(point - origin));
                mesh.colors.push_back(material);
                mesh.stations.push_back(static_cast<float>(p[3]));
                if (i >= 3 && i % 2)
                    mesh.indices.insert(mesh.indices.end(), {k - 3, k - 2, k, k - 3, k, k - 1});
            }
        }
        std::clog << data.at("runways").size() << " runway strips, " << marks.size() << " synthetic marks\n";
    }

    //! Reads one geodetic column containing both resolved ellipsoidal limits.
    Column readColumn(const Json& value)
    {
        const auto column = value.get<Column>();
        for (auto number : column)
            if (!std::isfinite(number))
                throw std::runtime_error("Non-finite airspace wall column");
        if (std::abs(column[0]) > 180.0 || std::abs(column[1]) > 90.0 || column[2] >= column[3])
            throw std::runtime_error("Invalid airspace wall column");
        return column;
    }

    //! Builds one double-sided wall and its edge cues, leaving breaks at unresolved heights.
    void appendWall(Geometry& mesh, Geometry& edges, const Json& wall, const SRSOperation& toWorld,
        const glm::dvec3& origin, const vsg::vec4& color, GeometryBudget& budget)
    {
        bool havePrevious = false;
        double distanceBetweenPosts = 0.0, station = 0.0;
        Column previous{};
        const vsg::vec4 wallColor(color.r, color.g, color.b, 0.072f);
        const vsg::vec4 edgeColor(color.r, color.g, color.b, 0.68f);
        for (const auto& value : wall)
        {
            if (value.is_null())
            {
                havePrevious = false;
                continue;
            }

            const auto column = readColumn(value);
            glm::dvec3 bottom(column[0], column[1], column[2]), top(column[0], column[1], column[3]);
            if (!toWorld.transform(bottom, bottom) || !toWorld.transform(top, top))
                throw std::runtime_error("Could not project an airspace boundary");
            budget.add(havePrevious ? 6 : 2, havePrevious ? 6 : 0);
            const vsg::vec3 low(to_vsg(bottom - origin)), high(to_vsg(top - origin));
            const auto index = static_cast<std::uint32_t>(mesh.vertices.size());
            mesh.vertices.insert(mesh.vertices.end(), {low, high});
            mesh.colors.insert(mesh.colors.end(), 2, wallColor);
            if (havePrevious)
            {
                mesh.indices.insert(mesh.indices.end(), {index - 2, index, index + 1, index - 2, index + 1, index - 1});
                edges.vertices.insert(edges.vertices.end(), {
                    mesh.vertices[index - 2], low, mesh.vertices[index - 1], high});
                edges.colors.insert(edges.colors.end(), 4, edgeColor);
                const auto north = (column[1] - previous[1]) * 111170.0;
                const auto east = (column[0] - previous[0]) * 111320.0 * std::cos(glm::radians(column[1]));
                const auto length = std::hypot(east, north);
                distanceBetweenPosts += length;
                station += length;
                if (distanceBetweenPosts >= 2400.0)
                {
                    budget.add(2, 0);
                    edges.vertices.insert(edges.vertices.end(), {low, high});
                    edges.colors.insert(edges.colors.end(), 2, vsg::vec4(color.r, color.g, color.b, 0.32f));
                    distanceBetweenPosts = 0.0;
                }
            }
            else
            {
                distanceBetweenPosts = 0.0;
            }
            mesh.stations.insert(mesh.stations.end(), 2, static_cast<float>(station));
            previous = column;
            havePrevious = true;
        }
    }

    //! Copies packed CPU arrays into immutable VSG vertex buffers for compilation.
    vsg::DataList makeVertexArrays(const Geometry& geometry)
    {
        auto positions = vsg::vec3Array::create(geometry.vertices.size());
        auto colors = vsg::vec4Array::create(geometry.colors.size());
        std::copy(geometry.vertices.begin(), geometry.vertices.end(), positions->begin());
        std::copy(geometry.colors.begin(), geometry.colors.end(), colors->begin());
        auto stations = vsg::floatArray::create(geometry.vertices.size());
        if (geometry.stations.empty()) std::fill(stations->begin(), stations->end(), 0.0f);
        else std::copy(geometry.stations.begin(), geometry.stations.end(), stations->begin());
        return {positions, colors, stations};
    }

    //! Use one palette on every face, giving restriction type priority over the underlying ATS class.
    vsg::vec4 airspaceColor(const Json& volume)
    {
        const auto& type = volume.at("type");
        const auto& classification = volume.at("class");
        if (type == 1 || type == 2 || type == 3) return {0.52f, 0.025f, 0.095f, 1.0f};
        if (classification.is_number_integer() && classification >= 0 && classification <= 4)
            return {0.012f, 0.115f, 0.46f, 1.0f};
        return {0.225f, 0.07f, 0.385f, 1.0f};
    }

    //! Copy an indexed mesh into immutable buffers shared by the replay frames.
    vsg::ref_ptr<vsg::VertexIndexDraw> indexedDraw(const Geometry& mesh)
    {
        auto indices = vsg::uintArray::create(mesh.indices.size());
        std::copy(mesh.indices.begin(), mesh.indices.end(), indices->begin());
        auto draw = vsg::VertexIndexDraw::create();
        draw->assignArrays(makeVertexArrays(mesh));
        draw->assignIndices(indices);
        draw->indexCount = static_cast<std::uint32_t>(indices->size());
        draw->instanceCount = 1;
        return draw;
    }

    //! Keep off-route faces resident but skip their draw calls. Only the replay thread changes the masks.
    struct Surfaces
    {
        using Bounds = std::array<double, 4>;
        vsg::ref_ptr<vsg::Switch> visible = vsg::Switch::create();
        std::vector<Bounds> envelopes;

        //! Validate each triangle list before upload. The two planar coordinates anchor the texture across faces.
        Surfaces(const Json& faces, const Bounds& bounds, const SRSOperation& toWorld, const glm::dvec3& origin,
            GeometryBudget& budget)
        {
            if (!faces.is_array() || faces.size() > 4096)
                throw std::runtime_error("Invalid replay surface count");
            const double lon = (bounds[0] + bounds[2]) * 0.5, lat = (bounds[1] + bounds[3]) * 0.5;
            const double scale = 111320 * std::cos(glm::radians(lat));
            for (const auto& face : faces)
            {
                const auto& role = face.at("role");
                if (role != "floor" && role != "ceiling") throw std::runtime_error("Unknown airspace surface");
                auto material = airspaceColor(face);
                // The sign selects the ceiling pattern. All palette entries have positive red.
                if (role == "ceiling") material.r = -material.r;
                auto& box = envelopes.emplace_back(Bounds{180, 90, -180, -90});
                Geometry mesh;
                const auto& vertices = face.at("vertices");
                const auto& indices = face.at("indices");
                if (!vertices.is_array()) throw std::runtime_error("Invalid airspace surface vertices");
                if (!indices.is_array() || indices.empty() || indices.size() % 3)
                    throw std::runtime_error("Incomplete airspace triangles");
                budget.add(vertices.size(), indices.size());
                mesh.vertices.reserve(vertices.size());
                mesh.stations.reserve(vertices.size());
                mesh.colors.reserve(vertices.size());
                for (const auto& vertex : vertices)
                {
                    const auto p = vertex.get<std::array<double, 3>>();
                    glm::dvec3 point(p[0], p[1], p[2]);
                    if (p[0] < bounds[0] - 1e-8 || p[0] > bounds[2] + 1e-8 ||
                        p[1] < bounds[1] - 1e-8 || p[1] > bounds[3] + 1e-8 || std::abs(p[2]) > 30000 ||
                        !toWorld.transform(point, point))
                        throw std::runtime_error("Invalid airspace surface vertex");
                    for (int i = 0; i < 2; ++i)
                    {
                        box[i] = std::min(box[i], p[i]);
                        box[i + 2] = std::max(box[i + 2], p[i]);
                    }
                    mesh.vertices.emplace_back(to_vsg(point - origin));
                    material.w = static_cast<float>((p[0] - lon) * scale);
                    mesh.colors.push_back(material);
                    mesh.stations.push_back(static_cast<float>((p[1] - lat) * 111170));
                }
                mesh.indices.reserve(indices.size());
                for (const auto& index : indices)
                {
                    if (!index.is_number_unsigned() || index.get<std::uint64_t>() >= mesh.vertices.size())
                        throw std::runtime_error("Invalid airspace surface index");
                    mesh.indices.push_back(index.get<std::uint32_t>());
                }
                visible->addChild(true, indexedDraw(mesh));
            }
            std::clog << envelopes.size() << " horizontal airspace meshes\n";
        }

        //! Pad the 8 km fragment fade to reject only meshes which are already invisible.
        void select(double lon, double lat)
        {
            const double east = 111320 * std::cos(glm::radians(lat));
            for (std::size_t i = 0; i < envelopes.size(); ++i)
            {
                const auto& b = envelopes[i];
                const auto x = (std::clamp(lon, b[0], b[2]) - lon) * east;
                const auto y = (std::clamp(lat, b[1], b[3]) - lat) * 111170;
                visible->children[i].mask = vsg::boolToMask(x * x + y * y < 8500.0 * 8500.0);
            }
        }
    };

    enum class Pass { Overlay, NearestSurface, SurfaceColor };

    //! Finish the world overlay by resolving the nearest face against terrain, then blending at the winning depth.
    vsg::ref_ptr<vsg::StateGroup> makePass(const vsg::ref_ptr<vsg::PipelineLayout>& layout, const vsg::ShaderStages& shaders,
        VkPrimitiveTopology topology, const vsg::ref_ptr<vsg::Node>& geometry, Pass pass = Pass::Overlay)
    {
        auto vertices = vsg::VertexInputState::create(
            vsg::VertexInputState::Bindings{
                {0, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX}, {1, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX},
                {2, sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX}},
            vsg::VertexInputState::Attributes{
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
                {2, 2, VK_FORMAT_R32_SFLOAT, 0}});
        auto raster = vsg::RasterizationState::create();
        raster->cullMode = VK_CULL_MODE_NONE;
        auto depth = vsg::DepthStencilState::create();
        depth->depthWriteEnable = pass == Pass::NearestSurface ? VK_TRUE : VK_FALSE;
        if (pass == Pass::SurfaceColor) depth->depthCompareOp = VK_COMPARE_OP_EQUAL;
        auto blend = vsg::ColorBlendState::create();
        blend->configureAttachments(pass != Pass::NearestSurface);
        if (pass == Pass::NearestSurface)
            for (auto& attachment : blend->attachments) attachment.colorWriteMask = 0;
        auto pipeline = vsg::GraphicsPipeline::create(layout, shaders, vsg::GraphicsPipelineStates{
            vertices, vsg::InputAssemblyState::create(topology), raster, vsg::MultisampleState::create(), depth, blend});
        auto state = vsg::StateGroup::create();
        state->add(vsg::BindGraphicsPipeline::create(pipeline));
        state->addChild(geometry);
        return state;
    }

    //! Bind the immutable glyph table once for all runway surfaces. Depth and projection are shared with the terrain.
    vsg::ref_ptr<vsg::StateGroup> runwayPass(const Geometry& strips, const vsg::Paths& paths)
    {
        ChartAtlas font(PlanChartRenderer::findB612(paths, "B612-Regular.slugchart"));
        constexpr std::string_view codes = "0123456789LRC";
        auto lookup = vsg::vec4Array::create(2 * codes.size());
        for (std::size_t i = 0; i < codes.size(); ++i)
        {
            const auto& g = font.glyphs.at(codes[i]);
            const float width = std::max(g.width, font.glyphs.at('0').width);
            (*lookup)[2 * i] = vsg::vec4(g.bearingX + (g.width - width) * 0.5f, g.bearingY - g.height, width, g.height);
            (*lookup)[2 * i + 1] = vsg::vec4(float(g.shape), 0.0f, 0.0f, 0.0f);
        }
        auto atlas = font.descriptors(lookup);
        auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{atlas->setLayout},
            vsg::PushConstantRanges{{VK_SHADER_STAGE_VERTEX_BIT, 0, 128}});
        const vsg::ShaderStages shaders{
            vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", vertexSource),
            vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", font.fragmentSource(paths, runwayFragment))};
        auto state = makePass(layout, shaders, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, indexedDraw(strips));
        state->add(vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, atlas));
        return state;
    }
}

vsg::ref_ptr<vsg::Node> makeAirspaceWalls(const SRS& world, const std::filesystem::path& path,
    AirspaceQuery& query, std::vector<SyntheticMark>& marks, bool showBaseDistance, const vsg::Paths& paths,
    AirspaceGeometryStats* geometryStats)
{
    const auto start = std::chrono::steady_clock::now();
    if (std::filesystem::file_size(path) > 16u * 1024u * 1024u)
        throw std::runtime_error("Airspace package exceeds the local replay size limit");
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("Could not read the airspace package");
    const auto package = Json::parse(input);
    if (package.at("format") != "rocky-airspace-walls-1" || package.at("height_crs") != "EPSG:4979")
        throw std::runtime_error("Unsupported airspace package format or height datum");
    if (package.contains("replayAtmosphere"))
    {
        if (package.at("replayAtmosphere") != "ISA-1976-demo")
            throw std::runtime_error("Unsupported replay atmosphere");
        std::clog << "Simulation only, flight-level geometry estimated using standard atmosphere\n";
    }
    const auto& features = package.at("features");
    if (!features.is_array() || features.empty())
        throw std::runtime_error("Airspace package contains no features");

    AirspaceQuery regionalQuery;
    std::vector<SyntheticMark> regionalMarks;
    if (package.contains("egm2008"))
    {
        auto replay = std::make_shared<VerticalReplay>(package, showBaseDistance);
        regionalQuery = [replay](double lon, double lat, double ground, double height, bool reset) {
            return replay->sample(lon, lat, ground, height, reset);
        };
    }

    const auto bounds = package.at("bounds").get<std::array<double, 4>>();
    const auto toWorld = SRS::WGS84.to(world);
    glm::dvec3 origin((bounds[0] + bounds[2]) * 0.5, (bounds[1] + bounds[3]) * 0.5, 0.0);
    if (!toWorld.transform(origin, origin))
        throw std::runtime_error("Could not project the airspace region origin");

    GeometryBudget budget;
    Geometry mesh, edges, strips;
    if (package.contains("landmarks"))
        appendLandmarks(strips, regionalMarks, package.at("landmarks"), toWorld, origin, budget);
    std::size_t count = 0;
    for (const auto& volume : features)
    {
        const auto color = airspaceColor(volume);
        const auto first = mesh.indices.size();
        for (const auto& wall : volume.at("walls"))
            appendWall(mesh, edges, wall, toWorld, origin, color, budget);
        if (mesh.indices.size() != first)
        {
            ++count;
            std::clog << "Airspace " << volume.at("name").get<std::string>() << " ["
                << volume.at("id").get<std::string>() << "], " << (mesh.indices.size() - first) / 6 << " wall segments\n";
        }
    }
    if (count == 0)
        throw std::runtime_error("Airspace package contains no valid wall segments");

    auto walls = indexedDraw(mesh);
    auto lines = vsg::VertexDraw::create();
    lines->assignArrays(makeVertexArrays(edges));
    lines->vertexCount = static_cast<std::uint32_t>(edges.vertices.size());
    lines->instanceCount = 1;

    const vsg::ShaderStages shaders{
        vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", vertexSource),
        vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", fragmentSource)};
    auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{},
        vsg::PushConstantRanges{{VK_SHADER_STAGE_VERTEX_BIT, 0, 128}});
    auto overlay = vsg::MatrixTransform::create(vsg::translate(to_vsg(origin)));
    std::size_t meshes = 2;
    if (!strips.indices.empty())
    {
        overlay->addChild(runwayPass(strips, paths));
        ++meshes;
    }
    overlay->addChild(makePass(layout, shaders, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, walls));
    overlay->addChild(makePass(layout, shaders, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, lines));
    if (package.contains("surfaces"))
    {
        const vsg::ShaderStages surfaceShaders{
            vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", surfaceVertex),
            vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", surfaceFragment)};
        auto surfaces = std::make_shared<Surfaces>(package.at("surfaces"), bounds, toWorld, origin, budget);
        meshes += surfaces->envelopes.size();
        // Submit all depth draws before any colour draw. Ordinary alpha blending already accumulated
        // farther grids by the time a nearer face was processed. No depth-dependent world draws follow.
        for (auto pass : {Pass::NearestSurface, Pass::SurfaceColor})
            overlay->addChild(makePass(layout, surfaceShaders, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, surfaces->visible, pass));
        regionalQuery = [surfaces, sample = std::move(regionalQuery)](
            double lon, double lat, double ground, double height, bool reset) {
            surfaces->select(lon, lat);
            return sample ? sample(lon, lat, ground, height, reset) : AirspaceCue{};
        };
    }
    std::clog << count << " airspace volumes from openAIP, snapshot "
        << package.at("snapshot_utc").get<std::string>() << ", activation unknown" << std::endl;
    marks.insert(marks.end(), std::make_move_iterator(regionalMarks.begin()), std::make_move_iterator(regionalMarks.end()));
    query = std::move(regionalQuery);
    if (geometryStats)
    {
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
        *geometryStats = {meshes, budget.bytes, static_cast<std::uint64_t>(elapsed)};
    }
    return overlay;
}
