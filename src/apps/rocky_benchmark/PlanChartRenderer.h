/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/vsg/Common.h>
#include <vsg/text/TextLayout.h>
#include <glm/vec2.hpp>
#include <array>
#include <string_view>
#include <unordered_map>

//! Screen-space VSG batch for geographic chart art. The owning window records it once per frame.
class PlanChartRenderer
{
public:
    using Point = glm::dvec2;
    using Ink = vsg::vec4;

    //! Converts style channels to normalized vertex colors.
    static constexpr Ink rgba(unsigned r, unsigned g, unsigned b, unsigned a = 255)
    {
        return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
    }

    struct Text
    {
        vsg::TextQuads glyphs;
        Point size{0.0};
    };

    //! Loads the distributed VSG distance-field font. Throws if the runtime data is missing.
    explicit PlanChartRenderer(const vsg::Paths&);

    //! Resolves a bundled B612 resource from an installation or the source tree. Throws if missing.
    static vsg::Path findB612(const vsg::Paths&, const vsg::Path& filename);

    //! Shapes and measures one label so frames only need to place its cached glyphs.
    Text layout(std::string_view text, float pixels) const;

    //! Starts a new batch with a framebuffer-space scissor rectangle.
    void begin(Point lower, Point upper);

    //! Applies a new scissor to subsequently appended geometry.
    void clip(Point lower, Point upper);

    //! Appends a soft-edged stroke, in framebuffer pixels.
    void line(Point a, Point b, Ink ink, double width);

    //! Appends a filled disk or ring, with a one-pixel antialiasing edge.
    void circle(Point center, double radius, Ink ink, double width = 0.0);

    //! Appends a filled rectangle or an inset stroke.
    void rectangle(Point lower, Point upper, Ink ink, double width = 0.0);

    //! Appends a filled triangle in framebuffer coordinates.
    void triangle(Point a, Point b, Point c, Ink ink);

    //! Appends one regular convex symbol, with optional outline width.
    void polygon(Point center, double radius, unsigned sides, Ink ink, double width = 0.0);

    //! Adds two rows of per-vertex colors. Adjacent triangles share the vertices of each cell.
    void gradientStrip(Point origin, double step, unsigned columns, const Ink* colors);

    //! Places a label without quantizing its pixel origin.
    void text(Point origin, const Text&, Ink ink);

    //! Records the batch inside the resolved HUD pass. VSG fences protect the command-buffer storage.
    void record(vsg::RecordTraversal&, vsg::RenderPass&, vsg::Queue&, VkExtent2D);

private:
    enum class Mode { Solid, Box, Circle, Glyph };
    struct Vertex
    {
        vsg::vec2 position;
        vsg::vec2 coordinates;
        Ink ink;
        vsg::vec3 shape;
    };

    struct Batch
    {
        Point lower, upper;
        uint32_t first;
    };

    //! Adds two triangles with interpolated shape coordinates and per-primitive parameters.
    void quad(const std::array<Point, 4>& positions, const std::array<vsg::vec2, 4>& coordinates,
        Ink ink, Mode mode, vsg::vec2 size = {});

    //! Creates or rebuilds the pipeline for this render pass. Uploads the immutable font atlas once.
    void compile(vsg::Device&, vsg::RenderPass&, vsg::Queue&);

    vsg::ref_ptr<vsg::Font> _font;
    vsg::ref_ptr<vsg::RenderPass> _pass;
    vsg::ref_ptr<vsg::DescriptorSet> _atlas;
    vsg::ref_ptr<vsg::GraphicsPipeline> _pipeline;
    std::unordered_map<const vsg::CommandBuffer*, vsg::ref_ptr<vsg::Buffer>> _buffers;
    std::vector<Vertex> _vertices;
    std::vector<uint32_t> _indices;
    std::vector<Batch> _batches;
};
