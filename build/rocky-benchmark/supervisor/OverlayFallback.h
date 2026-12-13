// Supervisor-owned fallback artwork for the dedicated Linux bench presentation.
#pragma once

#include "Protocol.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace rocky_panel
{
    //! Draw a fixed unavailable-source label into an ARGB8888 buffer without a client or font dependency.
    inline void drawUnavailable(void* dst, uint32_t width, uint32_t height, uint32_t pitch, Role role)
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
            role == Role::Scene ? std::string_view{"ROCKY UNAVAILABLE"} :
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
        const auto scale = std::min({role == Role::Scene ? 7u : 5u, width / (cells + 2), height / 9});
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
