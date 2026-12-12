#pragma once

#include <rocky/vsg/Common.h>
#include <cstdint>
#include <unordered_map>

//! Font metrics and the immutable Slughorn payload shared by all chart batches in this window.
struct ChartAtlas
{
    struct Glyph
    {
        float advance, bearingX, bearingY, width, height;
        std::uint32_t shape;
    };

    // Two std430 vec4 slots per shape. The second slot contains exact integral band coordinates.
    vsg::ref_ptr<vsg::vec4Array> parameters;
    vsg::ref_ptr<vsg::vec4Array2D> curves;
    vsg::ref_ptr<vsg::usvec2Array2D> bands;
    std::unordered_map<std::uint32_t, Glyph> glyphs;
    std::unordered_map<std::string, std::uint32_t> symbols;
    float lineHeight = 1.0f;
    int widthLog2 = 0;

    //! Reads and validates the bounded packaged atlas. Throws on missing or inconsistent data.
    explicit ChartAtlas(const vsg::Path&);
};
