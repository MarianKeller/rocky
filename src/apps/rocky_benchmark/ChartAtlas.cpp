#include "ChartAtlas.h"
#include "ChartAtlasChecksum.h"
#include <nlohmann/json.hpp>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace
{
    using Json = nlohmann::json;
    constexpr std::size_t maxMetadata = 1024 * 1024;
    constexpr unsigned maxTextureSide = 4096;
    constexpr unsigned indirection = 32;

    //! Checks GPU fetches for a drawable shape before any descriptor can reference it.
    bool validBands(const vsg::usvec2Array2D& bands, const vsg::vec4Array2D& curves,
        const std::array<unsigned, 4>& locator)
    {
        const auto [x, y, maxX, maxY] = locator;
        if (x >= bands.width() || y >= bands.height() || maxX >= indirection || maxY >= indirection)
            return false;
        const unsigned headers = maxX + maxY + 2;
        if (bands.width() - x < 2 * indirection + headers) return false;
        const std::size_t first = std::size_t(y) * bands.width() + x;
        for (unsigned i = 0; i < indirection; ++i)
        {
            if (bands[first + i].x > maxY || bands[first + indirection + i].x > maxX)
                return false;
        }
        for (unsigned i = 0; i < headers; ++i)
        {
            const auto header = bands[first + 2 * indirection + i];
            const auto offset = first + header.y;
            if (offset > bands.size() || header.x > bands.size() - offset) return false;
            for (std::size_t j = offset; j < offset + header.x; ++j)
            {
                const auto curve = bands[j];
                if (curve.x >= curves.width() || curve.y >= curves.height() ||
                    std::size_t(curve.y) * curves.width() + curve.x + 1 >= curves.size())
                    return false;
            }
        }
        return true;
    }

    //! Reads at most one metadata record, refusing oversized files before parsing.
    std::string readMetadata(std::istream& stream)
    {
        std::string result;
        for (char c; stream.get(c);)
        {
            if (c == '\n') return result;
            if (result.size() == maxMetadata) break;
            result.push_back(c);
        }
        throw std::runtime_error("Incomplete or oversized Slughorn chart metadata");
    }

    //! Reads a fixed-size texture and verifies its recorded checksum.
    void readTexture(std::istream& stream, vsg::Data& texture, std::uint64_t checksum)
    {
        if (!stream.read(static_cast<char*>(texture.dataPointer()), texture.dataSize()) ||
            chartAtlasChecksum(texture.dataPointer(), texture.dataSize()) != checksum)
            throw std::runtime_error("Invalid Slughorn chart texture");
    }
}

ChartAtlas::ChartAtlas(const vsg::Path& path)
{
    const std::uint16_t endian = 1;
    if (*reinterpret_cast<const unsigned char*>(&endian) != 1)
        throw std::runtime_error("The chart atlas requires little-endian texture storage");
    std::ifstream in(std::filesystem::u8path(path.string()), std::ios::binary);
    if (readMetadata(in) != "ROCKY-SLUGCHART-2") throw std::runtime_error("Wrong Slughorn chart atlas version");
    const auto meta = Json::parse(readMetadata(in));
    const auto width = meta.at("width").get<unsigned>();
    const auto curveRows = meta.at("curveRows").get<unsigned>();
    const auto bandRows = meta.at("bandRows").get<unsigned>();
    lineHeight = meta.at("lineHeight").get<float>();
    if (!width || width > maxTextureSide || (width & (width - 1)) ||
        !curveRows || curveRows > maxTextureSide || !bandRows || bandRows > maxTextureSide ||
        std::uint64_t(width) * (curveRows * 16u + bandRows * 4u) > 16u * 1024u * 1024u ||
        meta.at("layout").get<unsigned>() != indirection ||
        !std::isfinite(lineHeight) || lineHeight <= 0.0f || lineHeight > 4.0f)
        throw std::runtime_error("Invalid Slughorn chart dimensions");
    for (auto side = width; side > 1; side >>= 1) ++widthLog2;
    curves = vsg::vec4Array2D::create(width, curveRows, vsg::Data::Properties{VK_FORMAT_R32G32B32A32_SFLOAT});
    bands = vsg::usvec2Array2D::create(width, bandRows, vsg::Data::Properties{VK_FORMAT_R16G16_UINT});
    readTexture(in, *curves, meta.at("curveChecksum").get<std::uint64_t>());
    readTexture(in, *bands, meta.at("bandChecksum").get<std::uint64_t>());
    if (in.peek() != std::char_traits<char>::eof()) throw std::runtime_error("Trailing Slughorn chart data");

    const auto& records = meta.at("glyphs");
    const auto& templates = meta.at("symbols");
    if (!records.is_array() || records.empty() || records.size() > 4096 ||
        !templates.is_array() || templates.size() != 5)
        throw std::runtime_error("Invalid Slughorn chart glyph count");
    parameters = vsg::vec4Array::create((records.size() + templates.size()) * 2);
    std::uint32_t shape = 0;
    // Both namespaces use identical GPU records. Only glyphs expose text layout metrics.
    const auto addShape = [&](const Json& record, bool symbol)
    {
        if (!record.is_array() || record.size() != 14) throw std::runtime_error("Invalid Slughorn chart glyph");
        std::array<float, 9> metric{};
        for (unsigned i = 0; i < metric.size(); ++i)
        {
            metric[i] = record[i + 1].get<float>();
            if (!std::isfinite(metric[i])) throw std::runtime_error("Non-finite Slughorn chart glyph metric");
        }
        const std::array<unsigned, 4> address{record[10].get<unsigned>(), record[11].get<unsigned>(),
            record[12].get<unsigned>(), record[13].get<unsigned>()};
        if (metric[0] < 0 || metric[3] < 0 || metric[4] < 0 ||
            (metric[3] > 0 && metric[4] > 0 && !validBands(*bands, *curves, address)))
            throw std::runtime_error("Invalid Slughorn chart glyph bounds");
        if (symbol)
        {
            if (metric[3] <= 0 || metric[4] <= 0 || !symbols.emplace(record[0].get<std::string>(), shape).second)
                throw std::runtime_error("Invalid Slughorn chart symbol");
        }
        else
        {
            const auto codepoint = record[0].get<unsigned>();
            if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
                throw std::runtime_error("Invalid Unicode scalar in chart atlas");
            const Glyph glyph{metric[0], metric[1], metric[2], metric[3], metric[4], shape};
            if (!glyphs.emplace(codepoint, glyph).second) throw std::runtime_error("Duplicate Slughorn chart glyph");
        }
        (*parameters)[shape * 2] = vsg::vec4{metric[5], metric[6], metric[7], metric[8]};
        (*parameters)[shape * 2 + 1] = vsg::vec4{float(address[0]), float(address[1]),
            float(address[2]), float(address[3])};
        ++shape;
    };
    for (const auto& record : records) addShape(record, false);
    for (const auto& record : templates) addShape(record, true);
    for (const auto* name : {"box", "disk", "triangle", "diamond", "hexagon"})
        if (!symbols.count(name)) throw std::runtime_error("Missing Slughorn symbol template");
    if (!glyphs.count('H') || glyphs.at('H').height <= 0.0f)
        throw std::runtime_error("Missing capital height reference in Slughorn chart atlas");
}

vsg::ref_ptr<vsg::DescriptorSet> ChartAtlas::descriptors(vsg::ref_ptr<vsg::Data> lookup) const
{
    auto sampler = vsg::Sampler::create();
    sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler->minFilter = sampler->magFilter = VK_FILTER_NEAREST;
    sampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    vsg::DescriptorSetLayoutBindings bindings{
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    vsg::Descriptors resources{
        vsg::DescriptorImage::create(sampler, curves, 0),
        vsg::DescriptorImage::create(sampler, bands, 1),
        vsg::DescriptorBuffer::create(parameters, 2, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)};
    if (lookup)
    {
        bindings.push_back({3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
        resources.push_back(vsg::DescriptorBuffer::create(lookup, 3, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER));
    }
    return vsg::DescriptorSet::create(vsg::DescriptorSetLayout::create(bindings), resources);
}

std::string ChartAtlas::fragmentSource(const vsg::Paths& paths, const char* body) const
{
    const auto path = vsg::findFile("shaders/rocky.slug.glsl", paths);
    std::ifstream shader(std::filesystem::u8path(path.string()));
    if (!shader) throw std::runtime_error("Could not find the shared Rocky Slughorn shader");
    std::ostringstream out;
    out << "#version 450\n#define SLUG_INDIRECTION_SIZE 32\n#define SLUG_TEXTURE_WIDTH_LOG2 " << widthLog2
        << '\n' << shader.rdbuf() << '\n';
    out << R"glsl(
layout(set = 0, binding = 0) uniform sampler2D curves;
layout(set = 0, binding = 1) uniform usampler2D bands;
layout(set = 0, binding = 2, std430) readonly buffer ChartShapes { vec4 shapeData[]; };
float slug_Render(vec2, vec2, vec4, ivec2, ivec2, sampler2D, usampler2D, int);
float chartCoverage(int id, vec2 uv, vec2 footprint)
{
    int index = id * 2;
    ivec4 address = ivec4(shapeData[index + 1]);
    return slug_Render(uv, footprint, shapeData[index], address.xy, address.zw,
        curves, bands, SLUG_TEXTURE_WIDTH_LOG2);
}
)glsl" << body;
    return out.str();
}
