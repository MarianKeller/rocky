// CPU rasterizer for the simulated instruments and traffic notification.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace rocky_panel
{
    struct OverlayPixels
    {
        std::uint32_t* row;
        unsigned width, height, pitch;
    };

    struct OverlayReadings
    {
        unsigned airspeed, heading, altitude;
        int varioTenths;

        //! Compare the presented values to reuse a completed staging image between changes.
        bool operator==(const OverlayReadings& other) const;
    };

    //! Sample an independent simulated feed, using elapsed monotonic seconds since producer startup.
    OverlayReadings simulatedReadings(double elapsed);

    //! Prepares B612 at the fixed demo sizes. All glyph storage is immutable after construction.
    class OverlayPaint
    {
    public:
        //! Rasterize the requested role's glyphs. Throw on missing or unsuitable font data.
        OverlayPaint(const char* font, bool alert);

        //! Paint simulated readings into the producer's staging image while it owns the slot.
        void instrument(OverlayPixels target, const OverlayReadings& readings) const;

        //! Paint a simulation banner or clear its plane when the injected warning has ended.
        void alert(OverlayPixels target, bool active) const;

    private:
        struct Glyph
        {
            std::vector<std::uint8_t> coverage;
            int width = 0, height = 0, left = 0, top = 0, advance = 0;
        };

        struct Font
        {
            std::array<Glyph, 95> glyphs;
            int digitAdvance = 0;

            //! Blend antialiased glyphs on the opaque panel. Fixed cells stabilize changing digits.
            void draw(OverlayPixels target, std::string_view text, int left, int baseline,
                std::uint32_t ink, bool fixed = false) const;

            //! Return the width of a text run in pixels using individual B612 advances.
            int measure(std::string_view text) const;
        };

        //! Load a single pinned FreeType face at an em size and retain its printable ASCII glyphs.
        static Font loadFont(void* face, unsigned pixels);

        Font caption, numeric;
    };
}
