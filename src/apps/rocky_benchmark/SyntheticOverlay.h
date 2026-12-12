#pragma once

#include "AirspaceWalls.h"
#include "PlanChartRenderer.h"
#include <rocky/TerrainGrid.h>
#include <vsg/app/Camera.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>

//! Slughorn layer for the synthetic half of the replay. All state belongs to the viewer thread.
struct SyntheticOverlay
{
    using Renderer = PlanChartRenderer;
    using XY = Renderer::Point;
    using Time = std::chrono::steady_clock::time_point;
    struct Line
    {
        std::string value;
        Renderer::Text text;

        //! Keep geometry stable between changes in the displayed value.
        void set(Renderer& draw, const std::string& next)
        {
            if (value == next) return;
            text = draw.layout(next, draw.capitalPixels(20));
            value = next;
        }
    };
    struct Label
    {
        Line line;
        Time checked{};
        bool visible = false;
    };

    std::vector<SyntheticMark> marks;
    std::vector<Label> labels;
    Line altitude, overhead;
    double lon = 0, lat = 0, height = 0, agl = 0;

    //! Screen distant signs against the native DEM at intervals up to 60 m. Missing data hides the sign.
    bool visible(const SyntheticMark& mark, double distance, const rocky::TerrainGrid& terrain) const
    {
        const auto steps = int(std::ceil(distance / 60.0));
        for (int i = 1; i < steps; ++i)
        {
            const double t = double(i) / steps;
            const auto z = terrain.sample(lon + t * (mark.lon - lon), lat + t * (mark.lat - lat));
            const auto chord = height + (mark.ground - height) * t - distance * distance * t * (1.0 - t) / 12742000;
            if (!std::isfinite(z) || z > chord) return false;
        }
        return true;
    }

    //! Project ground anchors with the same camera as the terrain. Heights beside marks are ground minus eye.
    void draw(Renderer& draw, const vsg::Camera& camera, XY size, const rocky::TerrainGrid& terrain,
        const AirspaceCue& cue, double bottom)
    {
        const double cap = draw.capitalPixels(20);
        constexpr auto white = Renderer::rgba(255, 255, 255);
        constexpr auto sky = Renderer::rgba(185, 231, 255);
        constexpr auto panel = Renderer::rgba(14, 33, 54, 225);
        altitude.set(draw, std::to_string(int(std::round(agl))) + " m AGL");
        const auto right = size.x - altitude.text.size.x - 48.0;
        double top = cap * 2.45;
        if (right > 18.0)
        {
            draw.rectangle({right, 20}, {size.x - 20, altitude.text.size.y + 42}, panel);
            draw.text({right + 14, 31}, altitude.text, white);
        }
        if (!cue.floor.empty())
        {
            overhead.set(draw, cue.floor);
            if (overhead.text.size.x + 52 < size.x)
            {
                draw.rectangle({20, top}, {overhead.text.size.x + 50, top + cap * 1.65}, panel);
                draw.text({35, top + cap * 0.26}, overhead.text, sky);
                top += cap * 1.85;
            }
        }
        labels.resize(marks.size());
        const auto transform = camera.projectionMatrix->transform() * camera.viewMatrix->transform();
        const auto now = std::chrono::steady_clock::now();
        struct Box { XY lo, hi; };
        std::array<Box, 3> occupied;
        std::size_t count = 0;
        for (std::size_t i = 0; i < marks.size() && count < occupied.size(); ++i)
        {
            const auto& m = marks[i];
            const auto clip = transform * vsg::dvec4(m.world, 1.0);
            if (clip.w < 150 || clip.w > 14000 || std::abs(clip.x) >= clip.w || std::abs(clip.y) >= clip.w) continue;
            const auto p = (XY(clip.x, clip.y) / clip.w + 1.0) * size * 0.5;
            if (p.y < top + cap * 3.2 || p.y + cap * 0.6 > bottom) continue;
            auto& label = labels[i];
            if (now - label.checked > std::chrono::milliseconds(125))
            {
                const auto dx = (m.lon - lon) * 111320 * std::cos(lat * 0.017453292519943295);
                label.visible = visible(m, std::hypot(dx, (m.lat - lat) * 111170), terrain);
                label.checked = now;
            }
            if (!label.visible) continue;
            const int delta = int(std::round((m.ground - height) / 10.0)) * 10;
            label.line.set(draw, m.name + "  " + (delta > 0 ? "+" : "") + std::to_string(delta) + " m");
            const auto& text = label.line.text;
            const XY half = text.size * 0.5 + cap * XY(0.30, 0.22);
            if (size.x <= 2 * half.x + 24) continue;
            const XY center(std::clamp(p.x, half.x + 12, size.x - half.x - 12), p.y - cap * 2.1);
            const Box box{center - half, center + half};
            bool free = true;
            const Box area{{box.lo.x, box.lo.y}, {box.hi.x, p.y + 0.5 * cap}};
            for (std::size_t j = 0; j < count; ++j)
                if (occupied[j].hi.x > area.lo.x && occupied[j].lo.x < area.hi.x &&
                    occupied[j].hi.y > area.lo.y && occupied[j].lo.y < area.hi.y) free = false;
            if (!free) continue;
            occupied[count++] = area;
            const bool field = m.kind == "airport";
            const auto ink = field ? sky : white;
            draw.line(p, {p.x, box.hi.y}, panel, 0.13 * cap);
            draw.line(p, {p.x, box.hi.y}, ink, 0.063 * cap);
            draw.rectangle(box.lo, box.hi, panel);
            draw.text(center - text.size * 0.5, text, ink);
            if (field)
            {
                draw.circle(p, cap * 0.29, panel);
                draw.circle(p, cap * 0.29, ink, cap * 0.085);
            }
            else
            {
                const auto a = p + XY(0, -0.37 * cap);
                const auto b = p + XY(0.37 * cap, 0.25 * cap);
                const auto c = p + XY(-0.37 * cap, 0.25 * cap);
                draw.triangle(a, b, c, m.kind == "compulsory" ? white : panel);
                draw.line(a, b, white, cap * 0.072);
                draw.line(b, c, white, cap * 0.072);
                draw.line(c, a, white, cap * 0.072);
            }
        }
    }
};
