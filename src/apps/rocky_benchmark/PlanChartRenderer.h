/**
 * rocky c++
 * MIT License
 */
#pragma once

#include <rocky/vsg/Common.h>
#include "ChartAtlas.h"
#include <glm/vec2.hpp>
#include <array>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vsg/core/observer_ptr.h>

struct PlanChartGeometryCacheStats
{
    std::uint64_t hits = 0, dynamicFrames = 0, builds = 0, evictions = 0;
    std::uint64_t uploadBytes = 0, retainedGpuBytes = 0, peakRetainedGpuBytes = 0;
    std::uint64_t preparationNanoseconds = 0, maxPreparationNanoseconds = 0;
};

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

    struct GlyphQuad
    {
        Point lower, upper;
        vsg::vec2 inkLower, inkUpper;
        std::uint32_t shape;
    };

    struct Text
    {
        std::vector<GlyphQuad> glyphs;
        Point size{0.0};
    };

    //! Loads the compiled B612 outlines and shared Slughorn evaluator. Throws if the runtime data is missing.
    explicit PlanChartRenderer(const vsg::Paths&, float pixelsPerMm);

    //! Resolves a bundled B612 resource from an installation or the source tree. Throws if missing.
    static vsg::Path findB612(const vsg::Paths&, const vsg::Path& filename);

    //! Lays out a validated B612 glyph run at the requested capital ink height in native pixels.
    Text layout(std::string_view text, float capitalPixels) const;

    //! Returns the capital ink height for the stated visual angle in the 600 mm bench configuration.
    float capitalPixels(float arcMinutes) const;

    //! Starts a new batch with a framebuffer-space scissor rectangle.
    void begin(Point lower, Point upper);

    //! Starts preparation of a new frame, discarding unrecorded cache requests.
    void beginFrame();

    //! Applies a new scissor to subsequently appended geometry.
    void clip(Point lower, Point upper);

    //! Starts a bounded offscreen CPU batch for the stable tint and path prefix.
    void beginGeometryCapture(std::uint64_t key, Point lower, Point upper);

    //! Stages an in-budget capture for a fresh immutable GPU allocation during record.
    void finishGeometryCapture(std::uint64_t preparationNanoseconds);

    //! Abandons optional work and restores the ordinary frame buffers after allocation failure.
    void abandonGeometryCapture() noexcept;

    //! Bound temporary scan conversion only during optional guard-band preparation.
    bool acceptCrossing(std::size_t count) noexcept;

    //! Reports whether the current prefix capture can still accept geometry.
    bool geometryCaptureFits() const { return !_capturing || !_captureOverflow; }

    //! Selects a device-compatible prefix and its affine mapping for this frame.
    bool useGeometryCache(std::uint64_t key, const vsg::Device*, VkExtent2D extent,
        Point scale, Point translation, Point lower, Point upper);

    //! Checks a prepared prefix against the actual traversal before recording.
    bool canRecordGeometryCache(const vsg::Device*, VkExtent2D extent) const;

    //! Releases the active prefix; recorded commands keep their own references until retirement.
    void invalidateGeometryCache();

    //! Reports post-record cache counts and live GPU allocations, including command-held allocations.
    PlanChartGeometryCacheStats geometryCacheStats() const;

    //! Appends a soft-edged stroke, in framebuffer pixels.
    void line(Point a, Point b, Ink ink, double width);

    //! Appends a filled disk or ring, with a one-pixel antialiasing edge.
    void circle(Point center, double radius, Ink ink, double width = 0.0);

    //! Appends a filled rectangle or an inset stroke.
    void rectangle(Point lower, Point upper, Ink ink, double width = 0.0);

    //! Places a filled Slughorn triangle using an affine framebuffer transform.
    void triangle(Point a, Point b, Point c, Ink ink);

    //! Appends one cell of a contiguous analysis surface without antialiasing internal edges.
    void surfaceTriangle(Point a, Point b, Point c, Ink ink);

    //! Appends an unantialiased rectangular fill with shared vertices along its diagonal.
    void surfaceRectangle(Point lower, Point upper, Ink ink);

    //! Appends one regular convex symbol, with optional outline width.
    void polygon(Point center, double radius, unsigned sides, Ink ink, double width = 0.0);

    struct CellStrip
    {
        unsigned begin = 0, end = 0; // Half-open column range in the rectangular sample grid.
    };

    //! Draws the specified cell strips, sharing unchanged sample vertices across adjacent rows.
    void gradientMesh(Point origin, double step, const CellStrip* strips, unsigned stripCount,
        const std::function<Ink(unsigned row, unsigned col)>& color);

    //! Surrounds the glyphs with a white halo while leaving the underlying map visible.
    void halo(Point origin, const Text&, Ink ink, double width);

    //! Places a label without quantizing its pixel origin.
    void text(Point origin, const Text&, Ink ink);

    //! Return true only if this HUD traversal actually emitted indexed geometry. VSG fences protect storage.
    bool record(vsg::RecordTraversal&, vsg::RenderPass&, vsg::Queue&, VkExtent2D);

private:
    enum class Mode { Surface, Shape, Ring, Box };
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

    //! Places a normalized template in its padded rectangular carrier.
    void shapeBox(Point center, Point axisX, Point axisY, Ink, std::uint32_t shape, float innerRatio = 0.0f);

    //! Creates or rebuilds the pipeline for this render pass. Uploads the immutable font atlas once.
    void compile(vsg::Device&, vsg::RenderPass&, vsg::Queue&);

    //! Accounts for the next primitive before appending to a bounded cache capture.
    bool captureSpace(std::size_t vertices, std::size_t indices);

    //! Copies one staged prefix into a fresh buffer, or drops it if the GPU budget is occupied.
    void uploadGeometryCache(vsg::Device&);

    using GeometryKey = std::uint64_t;
    static constexpr std::size_t gpuCacheBudget = 16u * 1024u * 1024u;
    static constexpr std::size_t prefixPayloadLimit = 8u * 1024u * 1024u;
    struct PendingGeometry
    {
        GeometryKey key;
        std::uint64_t preparationNanoseconds;
        std::vector<Vertex> vertices;
        std::vector<std::uint32_t> indices;
    };
    struct CachedGeometry
    {
        GeometryKey key;
        vsg::ref_ptr<vsg::Device> device;
        vsg::ref_ptr<vsg::Buffer> buffer;
        VkDeviceSize indexOffset;
        std::uint32_t indices;
    };
    struct GeometryUse
    {
        VkExtent2D extent;
        Point scale, translation, lower, upper;
    };
    struct TrackedBuffer
    {
        vsg::observer_ptr<vsg::Buffer> object;
        std::size_t bytes = 0;
    };

    ChartAtlas _font;
    std::uint32_t _boxShape;
    float _pixelsPerMm;
    std::string _fragmentSource;
    const std::string _cacheAttachment;
    vsg::ref_ptr<vsg::Device> _device;
    vsg::ref_ptr<vsg::RenderPass> _pass;
    vsg::ref_ptr<vsg::DescriptorSet> _atlas;
    vsg::ref_ptr<vsg::GraphicsPipeline> _pipeline;
    std::unordered_map<const vsg::CommandBuffer*, vsg::ref_ptr<vsg::Buffer>> _buffers;
    std::vector<Vertex> _vertices;
    std::vector<uint32_t> _indices;
    std::vector<Batch> _batches;
    std::optional<GeometryKey> _capturing;
    bool _captureOverflow = false;
    std::optional<PendingGeometry> _pendingGeometry;
    std::optional<CachedGeometry> _cachedGeometry;
    std::optional<GeometryUse> _geometryUse;
    std::array<TrackedBuffer, 4> _trackedBuffers;
    PlanChartGeometryCacheStats _cacheStats;
};
