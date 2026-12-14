// Supervisor-owned fallback artwork for the dedicated Linux bench presentation.
#pragma once

#include "Protocol.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string_view>

namespace rocky_panel
{
    //! Prepaint the failed scene once. Rows above the visible area stay blank under the instrument plane.
    inline void drawSceneFailure(uint32_t* pixels, uint32_t width, uint32_t height, std::size_t stride, uint32_t top)
    {
        constexpr uint32_t background = 0xff101a24u;
        constexpr uint32_t failure = 0xffff3030u;
        for (uint32_t y = 0; y < height; ++y)
            std::fill_n(pixels + y * stride, width, background);
        if (!width || top >= height) return;

        const auto rows = height - top;
        const double slope = double(width) / rows;
        // A 14 px stroke on the portrait panel. Convert perpendicular thickness to a horizontal span.
        const double radius = std::max(0.5, std::min(width, rows) * (7.0 / 1200.0));
        const double halfSpan = radius * std::hypot(1.0, slope);
        for (uint32_t y = 0; y < rows; ++y)
        {
            auto* row = pixels + (y + top) * stride;
            const double center = (y + 0.5) * slope;
            const auto first = static_cast<uint32_t>(std::max(0.0, std::floor(center - halfSpan)));
            const auto end = static_cast<uint32_t>(std::min(double(width), std::ceil(center + halfSpan)));
            for (auto x = first; x < end; ++x)
            {
                // Mirror each span and keep the overlap solid where the two diagonals meet.
                const auto mirror = width - 1 - x;
                const auto distance = std::min(std::abs(x + 0.5 - center), std::abs(mirror + 0.5 - center));
                const auto coverage = std::clamp(halfSpan + 0.5 - distance, 0.0, 1.0);
                uint32_t color = 0xff000000u;
                for (unsigned shift : {0, 8, 16})
                {
                    const auto low = (background >> shift) & 255u;
                    const auto high = (failure >> shift) & 255u;
                    color |= static_cast<uint32_t>(std::lround(low * (1.0 - coverage) + high * coverage)) << shift;
                }
                row[x] = row[mirror] = color;
            }
        }
    }

    //! Prepaint the role's independent failure buffer without a client, font, or GPU dependency.
    inline void drawUnavailable(void* dst, uint32_t width, uint32_t height, uint32_t pitch, Role role,
        uint32_t sceneTop = 0)
    {
        // The small fixed alphabet uses five bits per row. The fallback stays available without external assets.
        static constexpr std::array<std::array<unsigned char, 7>, 26> alphabet{{
            {{14, 17, 17, 31, 17, 17, 17}}, {{30, 17, 17, 30, 17, 17, 30}},
            {{14, 17, 16, 16, 16, 17, 14}}, {{30, 17, 17, 17, 17, 17, 30}},
            {{31, 16, 16, 30, 16, 16, 31}}, {{31, 16, 16, 30, 16, 16, 16}},
            {{14, 17, 16, 23, 17, 17, 15}}, {{17, 17, 17, 31, 17, 17, 17}},
            {{14, 4, 4, 4, 4, 4, 14}},     {{7, 2, 2, 2, 18, 18, 12}},
            {{17, 18, 20, 24, 20, 18, 17}}, {{16, 16, 16, 16, 16, 16, 31}},
            {{17, 27, 21, 21, 17, 17, 17}}, {{17, 25, 21, 19, 17, 17, 17}},
            {{14, 17, 17, 17, 17, 17, 14}}, {{30, 17, 17, 30, 16, 16, 16}},
            {{14, 17, 17, 17, 21, 18, 13}}, {{30, 17, 17, 30, 20, 18, 17}},
            {{15, 16, 16, 14, 1, 1, 30}},   {{31, 4, 4, 4, 4, 4, 4}},
            {{17, 17, 17, 17, 17, 17, 14}}, {{17, 17, 17, 17, 17, 10, 4}},
            {{17, 17, 17, 21, 21, 27, 17}}, {{17, 17, 10, 4, 10, 17, 17}},
            {{17, 17, 10, 4, 4, 4, 4}},     {{31, 1, 2, 4, 8, 16, 31}}
        }};
        if (!dst || pitch / sizeof(uint32_t) < width || pitch % sizeof(uint32_t) != 0) return;
        if (role == Role::Scene)
        {
            drawSceneFailure(static_cast<uint32_t*>(dst), width, height, pitch / sizeof(uint32_t), sceneTop);
            return;
        }
        // Losing the discretionary Qt surface must leave the underlying scene visible.
        if (role == Role::Gui)
        {
            auto* pixels = static_cast<uint32_t*>(dst);
            const auto stride = pitch / sizeof(uint32_t);
            for (uint32_t row = 0; row < height; ++row) std::fill_n(pixels + row * stride, width, 0u);
            if (height < 96) return;
            dst = pixels + (height - 96) * stride;
            height = 96;
        }
        const auto text = role == Role::Gui ? std::string_view{"SIM GUI UNAVAILABLE"} :
            role == Role::Instrument ? std::string_view{"SIM INSTRUMENTS UNAVAILABLE"} :
            std::string_view{"SIM ALERT INPUT UNAVAILABLE"};
        const auto color = role == Role::Alert ? 0xff101a24u : 0xffffffffu;
        const auto background = role == Role::Alert ? 0xffffc447u : 0xff101a24u;
        auto* const pixels = static_cast<uint32_t*>(dst);
        const auto stride = pitch / sizeof(uint32_t);
        for (uint32_t y = 0; y < height; ++y)
        {
            std::fill_n(pixels + y * stride, width, background);
        }
        const auto cells = static_cast<uint32_t>(text.size()) * 6 - 1;
        const auto scale = std::min({5u, width / (cells + 2), height / 9});
        if (!scale) return;
        auto x = (width - scale * cells) / 2;
        const auto y = (height - 7 * scale) / 2;
        for (const auto letter : text)
        {
            if (letter != ' ')
            {
                for (uint32_t j = 0; j < 7; ++j)
                {
                    for (uint32_t i = 0; i < 5; ++i)
                    {
                        if (!(alphabet[letter - 'A'][j] & (16u >> i))) continue;
                        for (uint32_t row = 0; row < scale; ++row)
                        {
                            std::fill_n(pixels + (y + j * scale + row) * stride + x + i * scale, scale, color);
                        }
                    }
                }
            }
            x += 6 * scale;
        }
    }
}
