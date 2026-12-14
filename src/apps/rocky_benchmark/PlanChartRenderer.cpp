/**
 * rocky c++
 * MIT License
 */
#include "PlanChartRenderer.h"
#include <rocky/BenchmarkTrace.h>
#include <filesystem>
#include <iostream>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

namespace
{
    using Point = PlanChartRenderer::Point;

    constexpr auto vertexShader = R"glsl(#version 450
layout(push_constant) uniform View { vec2 scale; vec2 geometryScale; vec2 translation; } view;
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 coordinates;
layout(location = 2) in vec4 ink;
layout(location = 3) in vec3 shape;
layout(location = 0) out vec2 local;
layout(location = 1) out vec4 color;
layout(location = 2) flat out vec3 parameters;
void main()
{
    local = coordinates;
#ifdef SRGB_ATTACHMENT
    // Style values are sRGB. Vulkan will encode linear outputs when storing an sRGB attachment.
    vec3 linear = mix(pow((ink.rgb + 0.055) / 1.055, vec3(2.4)), ink.rgb / 12.92, lessThanEqual(ink.rgb, vec3(0.04045)));
    color = vec4(linear, ink.a);
#else
    color = ink;
#endif
    parameters = shape;
    gl_Position = vec4((position * view.geometryScale + view.translation) * view.scale - 1.0, 0.0, 1.0);
}
)glsl";

    constexpr auto fragmentShader = R"glsl(
layout(location = 0) in vec2 local;
layout(location = 1) in vec4 color;
layout(location = 2) flat in vec3 parameters;
layout(location = 0) out vec4 result;
void main()
{
    vec2 footprint = max(fwidth(local), vec2(1e-8));
    // Both ray coverages of the unit box are one beyond its half-pixel edge ramps.
    // Keep the atlas evaluator at edges and corners, including narrow strokes.
    if (parameters.z == 3.0 && all(greaterThan(local, 0.5 * footprint)) &&
        all(lessThan(local, 1.0 - 0.5 * footprint)))
    {
        result = color;
        return;
    }
    float coverage = 1.0;
    if (parameters.z > 0.0)
    {
        int id = int(parameters.x);
        coverage = chartCoverage(id, local, footprint);
        if (parameters.z == 2.0)
        {
            float inner = parameters.y;
            vec2 uv = (local - vec2(0.5)) / inner + vec2(0.5);
            coverage = max(0.0, coverage - chartCoverage(id, uv, footprint / inner));
        }
    }
    result = vec4(color.rgb, color.a * coverage);
}
)glsl";

    //! Converts one chart coordinate to the packed Vulkan vertex representation.
    vsg::vec2 gpuPoint(Point p) { return {float(p.x), float(p.y)}; }

    //! Forms corners in winding order, with the supplied box axes already in screen coordinates.
    std::array<Point, 4> corners(Point center, Point x, Point y)
    {
        return {center - x - y, center - x + y, center + x + y, center + x - y};
    }

    //! Reads one UTF-8 Unicode scalar, rejecting truncated, overlong and surrogate encodings.
    std::uint32_t nextCodepoint(std::string_view text, std::size_t& offset)
    {
        const auto first = static_cast<unsigned char>(text[offset++]);
        if (first < 0x80) return first;
        const unsigned trailing = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (first < 0xc2 || first > 0xf4 || text.size() - offset < trailing)
            throw std::runtime_error("Invalid UTF-8 chart label");
        std::uint32_t cp = first & (0x7f >> (trailing + 1));
        for (unsigned i = 0; i < trailing; ++i)
        {
            const auto part = static_cast<unsigned char>(text[offset++]);
            if ((part & 0xc0) != 0x80) throw std::runtime_error("Invalid UTF-8 chart continuation");
            cp = (cp << 6) | (part & 0x3f);
        }
        constexpr std::array<unsigned, 4> minimum{0, 0x80, 0x800, 0x10000};
        if (cp < minimum[trailing] || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            throw std::runtime_error("Invalid Unicode scalar in chart label");
        return cp;
    }
}

PlanChartRenderer::PlanChartRenderer(const vsg::Paths& paths, float pixelsPerMm) :
    _font(findB612(paths, "B612-Regular.slugchart")),
    _boxShape(_font.symbols.at("box")),
    _pixelsPerMm(pixelsPerMm),
    _fragmentSource(_font.fragmentSource(paths, fragmentShader)),
    _cacheAttachment("rocky_chart_geometry_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)))
{
    std::clog << "Chart vector backend: Slughorn, " << _font.glyphs.size() << " glyph entries, "
              << _font.symbols.size() << " shape templates, "
              << _font.curves->dataSize() + _font.bands->dataSize() << " texture bytes\n";
}

float PlanChartRenderer::capitalPixels(float arcMinutes) const
{
    const auto halfAngle = glm::pi<float>() * arcMinutes / (180.0f * 60.0f * 2.0f);
    return std::ceil(1200.0f * _pixelsPerMm * std::tan(halfAngle));
}

vsg::Path PlanChartRenderer::findB612(const vsg::Paths& paths, const vsg::Path& filename)
{
    auto options = vsg::Options::create();
    options->paths = paths;
    for (const auto* directory : {"data", "data/fonts/b612", "fonts/b612", "b612", ""})
    {
        const auto path = vsg::findFile(vsg::Path(directory) / filename, options);
        if (!path.empty()) return path;
    }
    throw std::runtime_error("Could not find the B612 font resource: " + filename.string());
}

PlanChartRenderer::Text PlanChartRenderer::layout(std::string_view text, float capitalPixels) const
{
    Text result;
    const auto pixels = capitalPixels / _font.glyphs.at('H').height;
    Point cursor{0.0};
    Point lower{std::numeric_limits<double>::max()}, upper{-std::numeric_limits<double>::max()};
    for (std::size_t offset = 0; offset < text.size();)
    {
        const auto cp = nextCodepoint(text, offset);
        if (cp == '\n')
        {
            cursor.x = 0.0;
            cursor.y += pixels * _font.lineHeight;
            continue;
        }
        const auto entry = _font.glyphs.find(cp);
        if (entry == _font.glyphs.end())
            throw std::runtime_error("B612 chart font lacks Unicode scalar " + std::to_string(cp));
        const auto& g = entry->second;
        if (g.width > 0.0f && g.height > 0.0f)
        {
            const auto topLeft = cursor + Point(g.bearingX, -g.bearingY) * double(pixels);
            const auto bottomRight = topLeft + Point(g.width, g.height) * double(pixels);
            result.glyphs.push_back({topLeft, bottomRight, {g.bearingX, g.bearingY},
                {g.bearingX + g.width, g.bearingY - g.height}, g.shape});
            lower = glm::min(lower, topLeft);
            upper = glm::max(upper, bottomRight);
        }
        cursor.x += g.advance * pixels;
    }
    if (!result.glyphs.empty())
    {
        result.size = upper - lower;
        for (auto& q : result.glyphs)
        {
            q.lower -= lower;
            q.upper -= lower;
        }
    }
    return result;
}

void PlanChartRenderer::begin(Point lower, Point upper)
{
    _vertices.clear();
    _indices.clear();
    _batches.clear();
    clip(lower, upper);
}

void PlanChartRenderer::beginFrame()
{
    _pendingGeometry.reset();
    _geometryUse.reset();
}

void PlanChartRenderer::beginGeometryCapture(std::uint64_t key, Point lower, Point upper)
{
    _pendingGeometry.emplace(PendingGeometry{key, 0, {}, {}});
    // Preserve the dynamic batch's allocated capacity through every optional capture.
    _vertices.swap(_pendingGeometry->vertices);
    _indices.swap(_pendingGeometry->indices);
    _capturing = key;
    _captureOverflow = false;
    begin(lower, upper);
}

void PlanChartRenderer::finishGeometryCapture(std::uint64_t elapsed)
{
    if (_capturing && _pendingGeometry)
    {
        _vertices.swap(_pendingGeometry->vertices);
        _indices.swap(_pendingGeometry->indices);
        _pendingGeometry->preparationNanoseconds = elapsed;
        if (_captureOverflow) _pendingGeometry.reset();
    }
    _capturing.reset();
}

void PlanChartRenderer::abandonGeometryCapture() noexcept
{
    _captureOverflow = true;
    finishGeometryCapture(0);
    _pendingGeometry.reset();
    _geometryUse.reset();
}

bool PlanChartRenderer::acceptCrossing(std::size_t count) noexcept
{
    if (_capturing && count > 131072) _captureOverflow = true;
    return geometryCaptureFits();
}

bool PlanChartRenderer::captureSpace(std::size_t vertices, std::size_t indices)
{
    if (!_capturing) return true;
    const auto bytes = (_vertices.size() + vertices) * sizeof(Vertex) +
        (_indices.size() + indices) * sizeof(std::uint32_t);
    _captureOverflow |= bytes > prefixPayloadLimit;
    return !_captureOverflow;
}

bool PlanChartRenderer::useGeometryCache(std::uint64_t key, const vsg::Device* device, VkExtent2D extent,
    Point scale, Point translation, Point lower, Point upper)
{
    if (!_cachedGeometry || _cachedGeometry->key != key || _cachedGeometry->device.get() != device)
        return false;
    _geometryUse.emplace(GeometryUse{extent, scale, translation, lower, upper});
    return true;
}

bool PlanChartRenderer::canRecordGeometryCache(const vsg::Device* device, VkExtent2D extent) const
{
    return !_geometryUse || (_cachedGeometry && _cachedGeometry->device.get() == device &&
        _geometryUse->extent.width == extent.width && _geometryUse->extent.height == extent.height);
}

void PlanChartRenderer::invalidateGeometryCache()
{
    if (_cachedGeometry)
        ++_cacheStats.evictions;
    _cachedGeometry.reset();
    _geometryUse.reset();
}

PlanChartGeometryCacheStats PlanChartRenderer::geometryCacheStats() const
{
    auto stats = _cacheStats;
    for (const auto& tracked : _trackedBuffers)
        if (tracked.object.ref_ptr())
            stats.retainedGpuBytes += tracked.bytes;
    return stats;
}

void PlanChartRenderer::uploadGeometryCache(vsg::Device& device)
{
    if (!_pendingGeometry) return;
    auto pending = std::move(*_pendingGeometry);
    _pendingGeometry.reset();
    if (pending.indices.empty())
    {
        invalidateGeometryCache();
        _cachedGeometry.emplace(CachedGeometry{pending.key, vsg::ref_ptr<vsg::Device>(&device), {}, 0, 0});
        ++_cacheStats.builds;
        _cacheStats.preparationNanoseconds += pending.preparationNanoseconds;
        _cacheStats.maxPreparationNanoseconds = std::max(_cacheStats.maxPreparationNanoseconds, pending.preparationNanoseconds);
        return;
    }

    const auto vertexBytes = pending.vertices.size() * sizeof(Vertex);
    const auto indexBytes = pending.indices.size() * sizeof(uint32_t);
    const auto bytes = vertexBytes + indexBytes;
    std::size_t retained = 0;
    TrackedBuffer* slot = nullptr;
    for (auto& tracked : _trackedBuffers)
    {
        if (tracked.object.ref_ptr())
            retained += tracked.bytes;
        else if (!slot)
            slot = &tracked;
    }
    if (!slot || bytes > gpuCacheBudget - retained) return;
    try
    {
        auto buffer = vsg::createBufferAndMemory(&device, bytes,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (!buffer) return;
        auto* memory = buffer->getDeviceMemory(device.deviceID);
        if (!memory || memory->totalMemorySize() > gpuCacheBudget - retained) return;
        void* mapped = nullptr;
        if (memory->map(buffer->getMemoryOffset(device.deviceID), bytes, 0, &mapped) != VK_SUCCESS) return;
        std::memcpy(mapped, pending.vertices.data(), vertexBytes);
        std::memcpy(static_cast<char*>(mapped) + vertexBytes, pending.indices.data(), indexBytes);
        memory->unmap();
        slot->object = buffer;
        slot->bytes = memory->totalMemorySize();
        _cacheStats.peakRetainedGpuBytes = std::max<std::uint64_t>(
            _cacheStats.peakRetainedGpuBytes, retained + slot->bytes);
        invalidateGeometryCache();
        _cachedGeometry.emplace(CachedGeometry{pending.key, vsg::ref_ptr<vsg::Device>(&device), std::move(buffer),
            vertexBytes, static_cast<std::uint32_t>(pending.indices.size())});
        ++_cacheStats.builds;
        _cacheStats.uploadBytes += bytes;
        _cacheStats.preparationNanoseconds += pending.preparationNanoseconds;
        _cacheStats.maxPreparationNanoseconds = std::max(_cacheStats.maxPreparationNanoseconds, pending.preparationNanoseconds);
    }
    catch (const vsg::Exception&)
    {
        // The build frame already contains the ordinary dynamic geometry.
    }
    catch (const std::bad_alloc&)
    {
        // Preserve the dynamic rendering path when optional GPU retention is unavailable.
    }
}

void PlanChartRenderer::clip(Point lower, Point upper)
{
    const auto first = static_cast<uint32_t>(_indices.size());
    if (!_batches.empty() && _batches.back().first == first) _batches.back() = {lower, upper, first};
    else _batches.push_back({lower, upper, first});
}

void PlanChartRenderer::quad(const std::array<Point, 4>& positions, const std::array<vsg::vec2, 4>& coordinates,
    Ink ink, Mode mode, vsg::vec2 size)
{
    if (!captureSpace(4, 6)) return;
    const auto base = static_cast<uint32_t>(_vertices.size());
    for (auto i : {0u, 1u, 2u, 0u, 2u, 3u}) _indices.push_back(base + i);
    for (unsigned i = 0; i < positions.size(); ++i)
        _vertices.push_back({gpuPoint(positions[i]), coordinates[i], ink, {size.x, size.y, float(mode)}});
}

void PlanChartRenderer::shapeBox(Point center, Point axisX, Point axisY, Ink ink,
    std::uint32_t shape, float innerRatio)
{
    const auto x = glm::length(axisX), y = glm::length(axisY);
    if (x <= 0.0 || y <= 0.0) return;
    const auto padX = float(0.5 / x), padY = float(0.5 / y);
    const auto positions = corners(center, axisX * (1.0 + 1.0 / x), axisY * (1.0 + 1.0 / y));
    const std::array<vsg::vec2, 4> uv{vsg::vec2{-padX, -padY}, vsg::vec2{-padX, 1 + padY},
        vsg::vec2{1 + padX, 1 + padY}, vsg::vec2{1 + padX, -padY}};
    const auto mode = innerRatio > 0 ? Mode::Ring : shape == _boxShape ? Mode::Box : Mode::Shape;
    quad(positions, uv, ink, mode, {float(shape), innerRatio});
}

void PlanChartRenderer::line(Point a, Point b, Ink ink, double width)
{
    const auto delta = b - a;
    const auto half = glm::length(delta) * 0.5;
    if (half <= 0.00001) return;
    const auto axis = delta / (2.0 * half);
    const Point normal{-axis.y, axis.x};
    const auto across = width * 0.5;
    shapeBox((a + b) * 0.5, normal * across, axis * half, ink, _boxShape);
}

void PlanChartRenderer::circle(Point center, double radius, Ink ink, double width)
{
    const auto outer = radius + (width > 0.0 ? width * 0.5 : 0.0);
    const auto inner = width > 0.0 ? radius - width * 0.5 : -1.0;
    if (outer > 0.0)
        shapeBox(center, {outer, 0.0}, {0.0, outer}, ink, _font.symbols.at("disk"),
            float(std::max(0.0, inner) / outer));
}

void PlanChartRenderer::rectangle(Point lower, Point upper, Ink ink, double width)
{
    if (width > 0.0)
    {
        const auto points = corners((lower + upper) * 0.5, {(upper.x - lower.x) * 0.5, 0.0},
            {0.0, (upper.y - lower.y) * 0.5});
        for (unsigned i = 0; i < points.size(); ++i)
            line(points[i], points[(i + 1) % points.size()], ink, width);
        return;
    }
    const auto half = (upper - lower) * 0.5;
    if (half.x > 0.0 && half.y > 0.0)
        shapeBox((upper + lower) * 0.5, {half.x, 0.0}, {0.0, half.y}, ink, _boxShape);
}

void PlanChartRenderer::triangle(Point a, Point b, Point c, Ink ink)
{
    const auto u = b - a, v = c - a;
    const auto area = std::abs(u.x * v.y - u.y * v.x);
    if (area < 0.01) return;
    // Inverse affine Jacobian maps a one-pixel carrier margin into local outline coordinates.
    const auto x = (std::abs(v.x) + std::abs(v.y)) / area;
    const auto y = (std::abs(u.x) + std::abs(u.y)) / area;
    const std::array<vsg::vec2, 4> uv{gpuPoint({-x, -y}), gpuPoint({-x, 1 + y}),
        gpuPoint({1 + x, 1 + y}), gpuPoint({1 + x, -y})};
    std::array<Point, 4> vertices;
    for (unsigned i = 0; i < uv.size(); ++i)
        vertices[i] = a + u * double(uv[i].x) + v * double(uv[i].y);
    quad(vertices, uv, ink, Mode::Shape, {float(_font.symbols.at("triangle")), 0.0f});
}

void PlanChartRenderer::surfaceTriangle(Point a, Point b, Point c, Ink ink)
{
    for (const auto p : {a, b, c})
    {
        _indices.push_back(static_cast<uint32_t>(_vertices.size()));
        _vertices.push_back({gpuPoint(p), {}, ink, {}});
    }
}

void PlanChartRenderer::surfaceRectangle(Point lower, Point upper, Ink ink)
{
    quad({lower, Point{upper.x, lower.y}, upper, Point{lower.x, upper.y}}, {}, ink, Mode::Surface);
}

void PlanChartRenderer::gradientMesh(Point origin, double step, const CellStrip* strips, unsigned stripCount,
    const std::function<Ink(unsigned, unsigned)>& color)
{
    std::uint32_t previousBase = 0;
    unsigned previousStart = 0;
    for (unsigned row = 0; row <= stripCount; ++row)
    {
        const auto above = row > 0 ? strips[row - 1] : CellStrip{};
        const auto below = row < stripCount ? strips[row] : CellStrip{};
        if (above.end == 0 && below.end == 0) continue;
        const auto first = above.end == 0 ? below.begin : below.end == 0 ? above.begin :
            std::min(above.begin, below.begin);
        const auto last = std::max(above.end, below.end);
        const auto base = static_cast<std::uint32_t>(_vertices.size());
        for (auto col = first; col <= last; ++col)
            _vertices.push_back({gpuPoint(origin + Point(col * step, row * step)), {}, color(row, col), {}});
        for (auto col = above.begin; col < above.end; ++col)
        {
            const auto a = previousBase + col - previousStart;
            const auto b = base + col - first;
            for (auto index : {a, a + 1, b, a + 1, b + 1, b})
                _indices.push_back(index);
        }
        previousBase = base;
        previousStart = first;
    }
}

void PlanChartRenderer::polygon(Point center, double radius, unsigned sides, Ink ink, double width)
{
    if (width <= 0.0 && (sides == 4 || sides == 6))
    {
        shapeBox(center, {radius, 0.0}, {0.0, radius}, ink, _font.symbols.at(sides == 4 ? "diamond" : "hexagon"));
        return;
    }
    const auto step = glm::two_pi<double>() / sides;
    auto previous = center + Point{radius, 0.0};
    for (unsigned i = 1; i <= sides; ++i)
    {
        const auto next = center + Point{std::cos(i * step), std::sin(i * step)} * radius;
        if (width > 0.0) line(previous, next, ink, width);
        else surfaceTriangle(center, previous, next, ink);
        previous = next;
    }
}

void PlanChartRenderer::halo(Point origin, const Text& label, Ink ink, double width)
{
    constexpr auto casing = rgba(255, 255, 250, 245);
    for (auto d : {Point(-1, 0), Point(1, 0), Point(0, -1), Point(0, 1)})
        text(origin + d * width, label, casing);
    text(origin, label, ink);
}

void PlanChartRenderer::text(Point origin, const Text& label, Ink ink)
{
    for (const auto& glyph : label.glyphs)
    {
        const auto lo = origin + glyph.lower - Point(1.0);
        const auto hi = origin + glyph.upper + Point(1.0);
        const auto emExtent = glyph.inkUpper - glyph.inkLower;
        const auto pxExtent = glyph.upper - glyph.lower;
        const vsg::vec2 emPerPixel{float(emExtent.x / pxExtent.x), float(emExtent.y / pxExtent.y)};
        const auto emLo = glyph.inkLower - emPerPixel;
        const auto emHi = glyph.inkUpper + emPerPixel;
        quad({lo, Point{hi.x, lo.y}, hi, Point{lo.x, hi.y}},
            {emLo, vsg::vec2{emHi.x, emLo.y}, emHi, vsg::vec2{emLo.x, emHi.y}},
            ink, Mode::Shape, {float(glyph.shape), 0.0f});
    }
}

void PlanChartRenderer::compile(vsg::Device& device, vsg::RenderPass& pass, vsg::Queue& queue)
{
    auto context = vsg::Context::create(&device);
    context->renderPass = &pass;
    context->graphicsQueue = &queue;
    context->commandPool = vsg::CommandPool::create(&device, queue.queueFamilyIndex());
    if (!_atlas)
    {
        const auto limit = device.getPhysicalDevice()->getProperties().limits.maxImageDimension2D;
        if (_font.curves->width() > limit || _font.curves->height() > limit || _font.bands->height() > limit)
            throw std::runtime_error("Slughorn chart atlas exceeds Vulkan texture limits");
        _atlas = _font.descriptors();
    }
    if (_device.get() != &device)
        _atlas->compile(*context);

    const auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{_atlas->setLayout},
        vsg::PushConstantRanges{{VK_SHADER_STAGE_VERTEX_BIT, 0, 3 * sizeof(vsg::vec2)}});
    auto input = vsg::VertexInputState::create(vsg::VertexInputState::Bindings{
        {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX}}, vsg::VertexInputState::Attributes{
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, position)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, coordinates)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, ink)},
        {3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, shape)}});
    auto raster = vsg::RasterizationState::create();
    raster->cullMode = VK_CULL_MODE_NONE;
    auto depth = vsg::DepthStencilState::create();
    depth->depthTestEnable = depth->depthWriteEnable = VK_FALSE;
    auto blend = vsg::ColorBlendState::create();
    blend->configureAttachments(true);
    const auto attachment = pass.subpasses.at(0).colorAttachments.at(0).attachment;
    const auto format = pass.attachments.at(attachment).format;
    std::string source(vertexShader);
    if (format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_A8B8G8R8_SRGB_PACK32)
        source.insert(source.find('\n') + 1, "#define SRGB_ATTACHMENT\n");
    const vsg::ShaderStages shaders{
        vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", source),
        vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", _fragmentSource)};
    _pipeline = vsg::GraphicsPipeline::create(layout, shaders, vsg::GraphicsPipelineStates{
        input, vsg::InputAssemblyState::create(), vsg::ViewportState::create(0, 0, 1, 1),
        vsg::DynamicState::create(VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR),
        raster, vsg::MultisampleState::create(), depth, blend});
    _pipeline->compile(*context);
    context->record();
    context->waitForCompletion();
    _device = &device;
    _pass = &pass;
}

bool PlanChartRenderer::record(vsg::RecordTraversal& traversal, vsg::RenderPass& pass, vsg::Queue& queue, VkExtent2D extent)
{
    const rocky::detail::BenchmarkScope trace("chart.record");
    auto* command = traversal.getCommandBuffer();
    auto* device = command->getDevice();
    const auto* prefix = _cachedGeometry && _geometryUse && canRecordGeometryCache(device, extent) ?
        &*_cachedGeometry : nullptr;
    // VSG records a CommandBuffer again only after its previous submitting fence releases it.
    // Keep an immutable prefix attached to the command rather than evicting an in-flight allocation.
    if (prefix)
        command->setObject(_cacheAttachment, prefix->buffer);
    else if (command->getObject(_cacheAttachment))
        command->setObject(_cacheAttachment, {});
    if (!prefix) ++_cacheStats.dynamicFrames;
    if (_indices.empty() && (!prefix || !prefix->indices))
    {
        if (!prefix) uploadGeometryCache(*device);
        return false;
    }
    bool emitted = false;

    if (_pass.get() != &pass || _device.get() != device) compile(*device, pass, queue);
    const VkDeviceSize vertexBytes = _vertices.size() * sizeof(Vertex);
    const VkDeviceSize indexBytes = _indices.size() * sizeof(uint32_t);
    const auto bytes = vertexBytes + indexBytes;
    const VkViewport viewport{0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f};
    const vsg::vec2 scale(2.0f / viewport.width, 2.0f / viewport.height);
    const auto layout = _pipeline->layout->vk(device->deviceID);
    const auto descriptor = _atlas->vk(device->deviceID);
    vkCmdBindPipeline(*command, VK_PIPELINE_BIND_POINT_GRAPHICS, _pipeline->vk(device->deviceID));
    vkCmdBindDescriptorSets(*command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &descriptor, 0, nullptr);
    vkCmdSetViewport(*command, 0, 1, &viewport);
    const auto bind = [&](const vsg::Buffer& buffer, VkDeviceSize indexOffset, Point factor, Point translation)
    {
        const std::array constants{scale, gpuPoint(factor), gpuPoint(translation)};
        vkCmdPushConstants(*command, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(constants), constants.data());
        const auto vertexBuffer = buffer.vk(device->deviceID);
        constexpr VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(*command, 0, 1, &vertexBuffer, &offset);
        vkCmdBindIndexBuffer(*command, vertexBuffer, indexOffset, VK_INDEX_TYPE_UINT32);
    };
    const auto emit = [&](Point lower, Point upper, std::uint32_t first, std::uint32_t last)
    {
        const auto low = glm::max(Point(0), glm::floor(lower));
        const auto high = glm::min(Point(extent.width, extent.height), glm::ceil(upper));
        if (high.x <= low.x || high.y <= low.y || last == first) return false;
        const VkRect2D scissor{{int(low.x), int(low.y)}, {unsigned(high.x - low.x), unsigned(high.y - low.y)}};
        vkCmdSetScissor(*command, 0, 1, &scissor);
        vkCmdDrawIndexed(*command, last - first, 1, first, 0, 0);
        return true;
    };
    if (prefix && _geometryUse)
    {
        ++_cacheStats.hits;
        if (prefix->buffer)
        {
            bind(*prefix->buffer, prefix->indexOffset, _geometryUse->scale, _geometryUse->translation);
            emitted = emit(_geometryUse->lower, _geometryUse->upper, 0, prefix->indices);
        }
    }
    if (_indices.empty()) return emitted;

    auto& buffer = _buffers[command];
    if (!buffer || buffer->size < bytes || !buffer->getDeviceMemory(device->deviceID))
        buffer = vsg::createBufferAndMemory(device, std::max<VkDeviceSize>(65536, bytes * 2),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto* memory = buffer ? buffer->getDeviceMemory(device->deviceID) : nullptr;
    if (!memory) throw vsg::Exception{"Chart vertex buffer allocation failed", VK_ERROR_OUT_OF_DEVICE_MEMORY};
    void* mapped = nullptr;
    const auto status = memory->map(buffer->getMemoryOffset(device->deviceID), bytes, 0, &mapped);
    if (status != VK_SUCCESS) throw vsg::Exception{"Could not map the chart vertex buffer", status};
    std::memcpy(mapped, _vertices.data(), vertexBytes);
    std::memcpy(static_cast<char*>(mapped) + vertexBytes, _indices.data(), indexBytes);
    memory->unmap();
    bind(*buffer, vertexBytes, Point(1.0), Point(0.0));
    for (std::size_t i = 0; i < _batches.size(); ++i)
    {
        const auto& batch = _batches[i];
        const auto end = i + 1 < _batches.size() ? _batches[i + 1].first : static_cast<uint32_t>(_indices.size());
        emitted |= emit(batch.lower, batch.upper, batch.first, end);
    }
    // The mandatory dynamic batch must be resident before the optional cache can claim device memory.
    if (!prefix) uploadGeometryCache(*device);
    return emitted;
}
