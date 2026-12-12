#include "ChartAtlasChecksum.h"
#include <slughorn/canvas.hpp>
#define SLUGHORN_FREETYPE_IMPLEMENTATION
#include <slughorn/freetype.hpp>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
    //! Authors one normalized filled template. The renderer supplies position, scale and ink.
    void addSymbol(slughorn::Atlas& atlas, const char* name)
    {
        using namespace slughorn;
        canvas::Canvas canvas{atlas, KeyIterator{name}};
        const std::string_view kind{name};
        if (kind == "disk")
            canvas.circle(0.5f, 0.5f, 0.5f);
        else if (kind == "box")
        {
            canvas.moveTo(0.0f, 0.0f);
            canvas.lineTo(1.0f, 0.0f);
            canvas.lineTo(1.0f, 1.0f);
            canvas.lineTo(0.0f, 1.0f);
            canvas.closePath();
        }
        else if (kind == "triangle")
        {
            canvas.moveTo(0.0f, 0.0f);
            canvas.lineTo(1.0f, 0.0f);
            canvas.lineTo(0.0f, 1.0f);
            canvas.closePath();
        }
        else
        {
            const unsigned sides = kind == "diamond" ? 4 : 6;
            canvas.moveTo(1.0f, 0.5f);
            for (unsigned i = 1; i < sides; ++i)
            {
                const double angle = 6.283185307179586 * i / sides;
                canvas.lineTo(float(0.5 + 0.5 * std::cos(angle)), float(0.5 + 0.5 * std::sin(angle)));
            }
            canvas.closePath();
        }
        canvas.fill(Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f, Key{name});
    }

    struct Font
    {
        FT_Library library{};
        FT_Face face{};

        //! Releases the native build tool's FreeType objects even if atlas generation fails.
        ~Font()
        {
            if (face) FT_Done_Face(face);
            if (library) FT_Done_FreeType(library);
        }
    };

    //! Builds glyph outlines and stable named shapes in one texture pair using the pinned SDK.
    void generate(const char* fontPath, const std::filesystem::path& output)
    {
        using namespace slughorn;
        using Json = nlohmann::json;
        Font font;
        if (FT_Init_FreeType(&font.library) || FT_New_Face(font.library, fontPath, 0, &font.face) ||
            FT_Select_Charmap(font.face, FT_ENCODING_UNICODE) || !font.face->units_per_EM)
            throw std::runtime_error("Could not open the Unicode outline font");

        Atlas atlas{2048};
        std::vector<std::uint32_t> codepoints;
        FT_UInt glyphIndex = 0;
        for (auto cp = FT_Get_First_Char(font.face, &glyphIndex); glyphIndex;
            cp = FT_Get_Next_Char(font.face, cp, &glyphIndex))
        {
            if (!freetype::loadGlyph(font.face, static_cast<std::uint32_t>(cp), atlas))
                throw std::runtime_error("Could not compile glyph " + std::to_string(cp));
            codepoints.push_back(static_cast<std::uint32_t>(cp));
        }
        constexpr const char* symbols[]{"box", "disk", "triangle", "diamond", "hexagon"};
        for (auto name : symbols) addSymbol(atlas, name);
        atlas.build();
        const auto& curves = atlas.getCurveTextureData();
        const auto& bands = atlas.getBandTextureData();
        if (curves.format != Atlas::TextureData::Format::RGBA32F ||
            bands.format != Atlas::TextureData::Format::RG16UI || curves.width != bands.width ||
            curves.empty() || bands.empty())
            throw std::runtime_error("Unexpected Slughorn texture format");
        Json metadata = {
            {"width", curves.width}, {"curveRows", curves.height}, {"bandRows", bands.height},
            {"layout", Atlas::INDIRECTION_SIZE}, {"sdk", slughorn::versionString()},
            {"lineHeight", static_cast<float>(font.face->height) / font.face->units_per_EM},
            {"curveChecksum", chartAtlasChecksum(curves.bytes.data(), curves.bytes.size())},
            {"bandChecksum", chartAtlasChecksum(bands.bytes.data(), bands.bytes.size())},
            {"glyphs", Json::array()}, {"symbols", Json::array()}
        };
        // Glyphs and symbols share the same addressing record. Names and scalars remain separate namespaces.
        const auto appendShape = [&](const Key& key, const Json& id, const char* category)
        {
            const auto shape = atlas.getShape(key);
            if (!shape) throw std::runtime_error("Missing compiled chart shape " + id.dump());
            metadata[category].push_back({
                id, shape->advance, shape->bearing.x, shape->bearing.y, shape->width, shape->height,
                shape->bandScaleX, shape->bandScaleY, shape->bandOffsetX, shape->bandOffsetY,
                shape->bandTexX, shape->bandTexY, shape->bandMaxX, shape->bandMaxY
            });
        };
        for (auto cp : codepoints) appendShape(Key{cp}, cp, "glyphs");
        for (auto name : symbols) appendShape(Key{name}, name, "symbols");
        auto stage = output;
        stage += ".tmp";
        std::ofstream out(stage, std::ios::binary | std::ios::trunc);
        out << "ROCKY-SLUGCHART-2\n" << metadata.dump() << '\n';
        for (const auto* texture : {&curves, &bands})
            out.write(reinterpret_cast<const char*>(texture->bytes.data()), texture->bytes.size());
        out.close();
        if (!out) throw std::runtime_error("Could not write Slughorn chart atlas");
        std::filesystem::rename(stage, output);
        std::cout << codepoints.size() << " glyph entries, " << curves.bytes.size() + bands.bytes.size()
                  << " texture bytes\n";
    }
}

//! Converts the reviewed B612 font to a read-only chart asset on the build host.
int main(int argc, char** argv)
{
    if (argc != 3)
    {
        std::cerr << "Usage: rocky_chart_atlas B612-Regular.ttf OUTPUT.slugchart\n";
        return 2;
    }
    try { generate(argv[1], argv[2]); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
