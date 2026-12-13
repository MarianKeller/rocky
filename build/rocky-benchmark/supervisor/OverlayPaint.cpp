// The protected demo overlays draw into CPU memory without Rocky, Qt, X11 or Vulkan.
#include "OverlayPaint.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace rocky_panel
{
    namespace
    {
        constexpr std::uint32_t panel = 0xff101a24, rule = 0xff445462, white = 0xffffffff;
        constexpr std::uint32_t captionInk = 0xffc6d3dd, warning = 0xffb41224;
        constexpr int captionSize = 31, numericSize = 108, warningSize = 94;

        //! Overwrite a half-open rectangle known to fit in the startup-validated staging image.
        void fill(OverlayPixels target, unsigned x, unsigned y, unsigned width, unsigned height, std::uint32_t color)
        {
            for (unsigned row = 0; row < height; ++row)
            {
                std::fill_n(target.row + (y + row) * target.pitch + x, width, color);
            }
        }

        //! Composite an antialiased glyph pixel onto an opaque background in little-endian ARGB8888.
        std::uint32_t over(std::uint32_t under, std::uint32_t ink, unsigned alpha)
        {
            std::uint32_t result = 0xff000000;
            for (unsigned shift : {0, 8, 16})
            {
                const unsigned base = (under >> shift) & 255, source = (ink >> shift) & 255;
                result |= ((source * alpha + base * (255 - alpha) + 127) / 255) << shift;
            }
            return result;
        }
    }

    bool OverlayReadings::operator==(const OverlayReadings& other) const
    {
        return airspeed == other.airspeed && heading == other.heading &&
            altitude == other.altitude && varioTenths == other.varioTenths;
    }

    OverlayReadings simulatedReadings(double elapsed)
    {
        return {
            static_cast<unsigned>(std::lround(84 + 7 * std::sin(elapsed / 6))),
            static_cast<unsigned>(std::fmod(257 + 30 * elapsed, 360)),
            static_cast<unsigned>(std::lround(3300 + 140 * std::sin(elapsed / 9))),
            static_cast<int>(std::lround(14 * std::cos(elapsed / 9)))
        };
    }

    OverlayPaint::OverlayPaint(const char* filename, bool alerts)
    {
        FT_Library libraryHandle = nullptr;
        if (FT_Init_FreeType(&libraryHandle))
        {
            throw std::runtime_error("Could not initialize the CPU overlay font library");
        }
        const std::unique_ptr<std::remove_pointer_t<FT_Library>, decltype(&FT_Done_FreeType)>
            library(libraryHandle, FT_Done_FreeType);
        FT_Face faceHandle = nullptr;
        if (FT_New_Face(library.get(), filename, 0, &faceHandle))
        {
            throw std::runtime_error("Could not open the B612 Regular overlay font");
        }
        const std::unique_ptr<std::remove_pointer_t<FT_Face>, decltype(&FT_Done_Face)> face(faceHandle, FT_Done_Face);
        if (alerts)
        {
            numeric = loadFont(face.get(), warningSize);
            if (numeric.measure("SIMULATED TRAFFIC") > 920)
            {
                throw std::runtime_error("Overlay font does not fit the simulated alert surface");
            }
        }
        else
        {
            caption = loadFont(face.get(), captionSize);
            numeric = loadFont(face.get(), numericSize);
            if (numeric.digitAdvance * 4 > 284)
            {
                throw std::runtime_error("Overlay font does not fit the four-column instrument surface");
            }
        }
    }

    OverlayPaint::Font OverlayPaint::loadFont(void* handle, unsigned pixels)
    {
        auto* face = static_cast<FT_Face>(handle);
        if (FT_Set_Pixel_Sizes(face, 0, pixels))
        {
            throw std::runtime_error("Could not set the B612 overlay pixel size");
        }
        Font font;
        for (unsigned i = 0; i < font.glyphs.size(); ++i)
        {
            const unsigned character = i + ' ';
            if (!FT_Get_Char_Index(face, character) || FT_Load_Char(face, character, FT_LOAD_RENDER))
            {
                throw std::runtime_error("The B612 overlay font is missing a required glyph");
            }
            const auto& bitmap = face->glyph->bitmap;
            auto& glyph = font.glyphs[i];
            if (bitmap.width > 2 * pixels || bitmap.rows > 2 * pixels ||
                (bitmap.rows && (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY || bitmap.num_grays != 256 ||
                    bitmap.pitch < static_cast<int>(bitmap.width))))
            {
                throw std::runtime_error("The B612 overlay font returned an unsupported bitmap");
            }
            glyph.width = static_cast<int>(bitmap.width);
            glyph.height = static_cast<int>(bitmap.rows);
            glyph.left = face->glyph->bitmap_left;
            glyph.top = face->glyph->bitmap_top;
            glyph.advance = static_cast<int>((face->glyph->advance.x + 32) / 64);
            glyph.coverage.reserve(bitmap.width * bitmap.rows);
            for (unsigned row = 0; row < bitmap.rows; ++row)
            {
                const auto* start = bitmap.buffer + row * bitmap.pitch;
                glyph.coverage.insert(glyph.coverage.end(), start, start + bitmap.width);
            }
            if (character >= '0' && character <= '9')
            {
                font.digitAdvance = std::max(font.digitAdvance, glyph.advance);
            }
        }
        return font;
    }

    void OverlayPaint::Font::draw(OverlayPixels target, std::string_view text, int left, int baseline,
        std::uint32_t ink, bool fixed) const
    {
        for (const unsigned char character : text)
        {
            const auto& glyph = glyphs[character - ' '];
            const int advance = fixed ? digitAdvance : glyph.advance;
            const int x = left + glyph.left + (advance - glyph.advance) / 2;
            const int y = baseline - glyph.top;
            const int first = std::max(0, -x);
            const int end = std::min(glyph.width, static_cast<int>(target.width) - x);
            if (first < end)
            {
                for (int j = std::max(0, -y); j < glyph.height && y + j < static_cast<int>(target.height); ++j)
                {
                    for (int i = first; i < end; ++i)
                    {
                        const auto alpha = glyph.coverage[j * glyph.width + i];
                        if (!alpha) continue;
                        auto& pixel = target.row[(y + j) * target.pitch + x + i];
                        pixel = alpha == 255 ? ink : over(pixel, ink, alpha);
                    }
                }
            }
            left += advance;
        }
    }

    int OverlayPaint::Font::measure(std::string_view text) const
    {
        int advance = 0;
        for (const unsigned char character : text)
        {
            advance += glyphs[character - ' '].advance;
        }
        return advance;
    }

    void OverlayPaint::instrument(OverlayPixels target, const OverlayReadings& readings) const
    {
        fill(target, 0, 0, target.width, target.height, panel);
        fill(target, 0, target.height - 2, target.width, 2, rule);
        std::array<std::array<char, 12>, 4> values{};
        std::snprintf(values[0].data(), values[0].size(), "%3u", readings.airspeed);
        std::snprintf(values[1].data(), values[1].size(), "%03u", readings.heading);
        std::snprintf(values[2].data(), values[2].size(), "%4u", readings.altitude);
        const auto magnitude = std::abs(std::clamp(readings.varioTenths, -99, 99));
        std::snprintf(values[3].data(), values[3].size(), "%c%d.%d",
            readings.varioTenths < 0 ? '-' : '+', magnitude / 10, magnitude % 10);
        const std::array<std::string_view, 4> labels{"SIM IAS / KT", "SIM HDG / TRUE", "SIM ALT / FT", "SIM VARIO / M/S"};

        const auto column = target.width / labels.size();
        for (unsigned i = 0; i < labels.size(); ++i)
        {
            const auto x = i * column;
            if (i) fill(target, x, 20, 2, target.height - 40, rule);
            const auto left = static_cast<int>(x), width = static_cast<int>(column);
            caption.draw(target, labels[i], left + (width - caption.measure(labels[i])) / 2, 34, captionInk);
            const std::string_view value = values[i].data();
            const auto valueWidth = static_cast<int>(value.size()) * numeric.digitAdvance;
            numeric.draw(target, value, left + (width - valueWidth) / 2, 129, white, true);
        }
    }

    void OverlayPaint::alert(OverlayPixels target, bool active) const
    {
        fill(target, 0, 0, target.width, target.height, active ? warning : 0);
        if (!active) return;
        static constexpr std::string_view text = "SIMULATED TRAFFIC";
        const auto start = (static_cast<int>(target.width) - numeric.measure(text)) / 2;
        numeric.draw(target, text, start, 84, white);
    }
}
