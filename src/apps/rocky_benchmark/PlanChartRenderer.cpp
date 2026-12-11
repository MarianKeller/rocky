/**
 * rocky c++
 * MIT License
 */
#include "PlanChartRenderer.h"
#include <vsg/text/StandardLayout.h>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace
{
    using Point = PlanChartRenderer::Point;

    constexpr auto vertexShader = R"glsl(#version 450
layout(push_constant) uniform View { vec2 scale; } view;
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
    color = ink;
    parameters = shape;
    gl_Position = vec4(position * view.scale - 1.0, 0.0, 1.0);
}
)glsl";

    constexpr auto fragmentShader = R"glsl(#version 450
layout(set = 0, binding = 0) uniform sampler2D atlas;
layout(location = 0) in vec2 local;
layout(location = 1) in vec4 color;
layout(location = 2) flat in vec3 parameters;
layout(location = 0) out vec4 result;
void main()
{
    float coverage = 1.0;
    if (parameters.z == 1.0)
    {
        vec2 edge = abs(local) - parameters.xy;
        coverage = 1.0 - smoothstep(-0.5, 0.5, max(edge.x, edge.y));
    }
    else if (parameters.z == 2.0)
    {
        float radius = length(local);
        float edge = max(radius - parameters.x, parameters.y - radius);
        coverage = 1.0 - smoothstep(-0.5, 0.5, edge);
    }
    else if (parameters.z == 3.0)
    {
        // The VSG atlas stores a signed normalized distance with its contour at zero.
        float distance = textureLod(atlas, local, 0.0).r;
        float width = max(fwidth(distance) * 0.65, 0.006);
        coverage = smoothstep(-width, width, distance);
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

    //! Forms signed-distance coordinates matching the winding from corners().
    std::array<vsg::vec2, 4> localBox(double x, double y)
    {
        return {gpuPoint({-x, -y}), gpuPoint({-x, y}), gpuPoint({x, y}), gpuPoint({x, -y})};
    }

    //! Decodes validated GeoJSON UTF-8 for VSG's codepoint layout. Missing glyphs use a visible replacement.
    vsg::ref_ptr<vsg::uintArray> codepoints(std::string_view text, const vsg::Font& font)
    {
        std::vector<std::uint32_t> glyphs;
        for (auto i = text.begin(); i != text.end();)
        {
            const auto lead = static_cast<unsigned char>(*i++);
            const unsigned trailing = lead < 0x80 ? 0 : lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
            auto c = std::uint32_t(lead & (0x7f >> (trailing ? trailing + 1 : 0)));
            for (unsigned j = 0; j < trailing && i != text.end(); ++j)
                c = (c << 6) | (static_cast<unsigned char>(*i++) & 0x3f);
            glyphs.push_back(c == '\n' || font.glyphIndexForCharcode(c) != 0 ? c : '?');
        }
        auto result = vsg::uintArray::create(glyphs.size());
        std::copy(glyphs.begin(), glyphs.end(), result->begin());
        return result;
    }
}

PlanChartRenderer::PlanChartRenderer(const vsg::Paths& paths)
{
    const auto path = findB612(paths, "B612-Regular.vsgb");
    _font = vsg::read_cast<vsg::Font>(path);
    if (!_font || !_font->atlas || !_font->glyphMetrics)
        throw std::runtime_error("Could not load the B612 chart font: " + path.string());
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

PlanChartRenderer::Text PlanChartRenderer::layout(std::string_view text, float pixels) const
{
    Text result;
    auto data = codepoints(text, *_font);
    auto layout = vsg::StandardLayout::create();
    layout->horizontal = {pixels, 0.0f, 0.0f};
    layout->vertical = {0.0f, -pixels, 0.0f};
    layout->layout(data, *_font, result.glyphs);
    if (result.glyphs.empty()) return result;

    Point lower{std::numeric_limits<double>::max()}, upper{-std::numeric_limits<double>::max()};
    for (const auto& glyph : result.glyphs)
        for (const auto& p : glyph.vertices)
        {
            lower = glm::min(lower, Point(p.x, p.y));
            upper = glm::max(upper, Point(p.x, p.y));
        }
    for (auto& glyph : result.glyphs)
        for (auto& p : glyph.vertices)
            p -= vsg::vec3(float(lower.x), float(lower.y), 0.0f);
    result.size = upper - lower;
    return result;
}

void PlanChartRenderer::begin(Point lower, Point upper)
{
    _vertices.clear();
    _indices.clear();
    _batches.clear();
    clip(lower, upper);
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
    const auto base = static_cast<uint32_t>(_vertices.size());
    for (auto i : {0u, 1u, 2u, 0u, 2u, 3u}) _indices.push_back(base + i);
    for (unsigned i = 0; i < positions.size(); ++i)
        _vertices.push_back({gpuPoint(positions[i]), coordinates[i], ink, {size.x, size.y, float(mode)}});
}

void PlanChartRenderer::line(Point a, Point b, Ink ink, double width)
{
    const auto delta = b - a;
    const auto half = glm::length(delta) * 0.5;
    if (half <= 0.00001) return;
    const auto axis = delta / (2.0 * half);
    const Point normal{-axis.y, axis.x};
    const auto across = width * 0.5;
    quad(corners((a + b) * 0.5, normal * (across + 1), axis * (half + 1)), localBox(across + 1, half + 1),
        ink, Mode::Box, gpuPoint({across, half}));
}

void PlanChartRenderer::circle(Point center, double radius, Ink ink, double width)
{
    const auto outer = radius + (width > 0.0 ? width * 0.5 : 0.0);
    const auto inner = width > 0.0 ? radius - width * 0.5 : -1.0;
    quad(corners(center, {outer + 1, 0.0}, {0.0, outer + 1}), localBox(outer + 1, outer + 1),
        ink, Mode::Circle, gpuPoint({outer, inner}));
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
    quad(corners((upper + lower) * 0.5, {half.x + 1, 0.0}, {0.0, half.y + 1}), localBox(half.x + 1, half.y + 1),
        ink, Mode::Box, gpuPoint(half));
}

void PlanChartRenderer::triangle(Point a, Point b, Point c, Ink ink)
{
    for (const auto p : {a, b, c})
    {
        _indices.push_back(static_cast<uint32_t>(_vertices.size()));
        _vertices.push_back({gpuPoint(p), {}, ink, {}});
    }
}

void PlanChartRenderer::gradientStrip(Point origin, double step, unsigned columns, const Ink* colors)
{
    const auto base = static_cast<uint32_t>(_vertices.size());
    for (unsigned col = 0; col + 1 < columns; ++col)
    {
        const auto a = base + col, b = a + columns;
        for (auto index : {a, a + 1, b, a + 1, b + 1, b}) _indices.push_back(index);
    }
    for (unsigned row = 0; row < 2; ++row)
        for (unsigned col = 0; col < columns; ++col)
            _vertices.push_back({gpuPoint(origin + Point(col * step, row * step)), {}, colors[row * columns + col], {}});
}

void PlanChartRenderer::polygon(Point center, double radius, unsigned sides, Ink ink, double width)
{
    const auto step = glm::two_pi<double>() / sides;
    auto previous = center + Point{radius, 0.0};
    for (unsigned i = 1; i <= sides; ++i)
    {
        const auto next = center + Point{std::cos(i * step), std::sin(i * step)} * radius;
        if (width > 0.0) line(previous, next, ink, width);
        else triangle(center, previous, next, ink);
        previous = next;
    }
}

void PlanChartRenderer::text(Point origin, const Text& label, Ink ink)
{
    for (const auto& glyph : label.glyphs)
    {
        std::array<Point, 4> positions;
        std::array<vsg::vec2, 4> coordinates;
        for (unsigned i = 0; i < positions.size(); ++i)
        {
            positions[i] = origin + Point(glyph.vertices[i].x, glyph.vertices[i].y);
            coordinates[i] = glyph.texcoords[i];
        }
        quad(positions, coordinates, ink, Mode::Glyph);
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
        auto sampler = vsg::Sampler::create();
        sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        auto layout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}});
        _atlas = vsg::DescriptorSet::create(layout, vsg::Descriptors{vsg::DescriptorImage::create(sampler, _font->atlas)});
        _atlas->compile(*context);
    }

    const auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{_atlas->setLayout},
        vsg::PushConstantRanges{{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(vsg::vec2)}});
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
    const vsg::ShaderStages shaders{
        vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", vertexShader),
        vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", fragmentShader)};
    _pipeline = vsg::GraphicsPipeline::create(layout, shaders, vsg::GraphicsPipelineStates{
        input, vsg::InputAssemblyState::create(), vsg::ViewportState::create(0, 0, 1, 1),
        vsg::DynamicState::create(VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR),
        raster, vsg::MultisampleState::create(), depth, blend});
    _pipeline->compile(*context);
    context->record();
    context->waitForCompletion();
    _pass = &pass;
}

void PlanChartRenderer::record(vsg::RecordTraversal& traversal, vsg::RenderPass& pass, vsg::Queue& queue, VkExtent2D extent)
{
    if (_indices.empty()) return;

    auto* command = traversal.getCommandBuffer();
    auto* device = command->getDevice();
    if (_pass.get() != &pass) compile(*device, pass, queue);
    const VkDeviceSize vertexBytes = _vertices.size() * sizeof(Vertex);
    const VkDeviceSize indexBytes = _indices.size() * sizeof(uint32_t);
    const auto bytes = vertexBytes + indexBytes;
    auto& buffer = _buffers[command];
    // CommandGraph reuses a command buffer only after its submission fence releases it.
    if (!buffer || buffer->size < bytes)
        buffer = vsg::createBufferAndMemory(device, std::max<VkDeviceSize>(65536, bytes * 2),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto* memory = buffer->getDeviceMemory(device->deviceID);
    void* mapped = nullptr;
    const auto status = memory->map(buffer->getMemoryOffset(device->deviceID), bytes, 0, &mapped);
    if (status != VK_SUCCESS) throw vsg::Exception{"Could not map the chart vertex buffer", status};
    std::memcpy(mapped, _vertices.data(), vertexBytes);
    std::memcpy(static_cast<char*>(mapped) + vertexBytes, _indices.data(), indexBytes);
    memory->unmap();

    const VkViewport viewport{0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f};
    const vsg::vec2 scale(2.0f / viewport.width, 2.0f / viewport.height);
    const auto layout = _pipeline->layout->vk(device->deviceID);
    const auto descriptor = _atlas->vk(device->deviceID);
    const auto vertexBuffer = buffer->vk(device->deviceID);
    constexpr VkDeviceSize offset = 0;
    vkCmdBindPipeline(*command, VK_PIPELINE_BIND_POINT_GRAPHICS, _pipeline->vk(0));
    vkCmdBindDescriptorSets(*command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &descriptor, 0, nullptr);
    vkCmdSetViewport(*command, 0, 1, &viewport);
    vkCmdPushConstants(*command, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(scale), &scale);
    vkCmdBindVertexBuffers(*command, 0, 1, &vertexBuffer, &offset);
    vkCmdBindIndexBuffer(*command, vertexBuffer, vertexBytes, VK_INDEX_TYPE_UINT32);
    for (std::size_t i = 0; i < _batches.size(); ++i)
    {
        const auto& batch = _batches[i];
        const auto low = glm::max(Point(0), glm::floor(batch.lower));
        const auto high = glm::min(Point(extent.width, extent.height), glm::ceil(batch.upper));
        const auto end = i + 1 < _batches.size() ? _batches[i + 1].first : static_cast<uint32_t>(_indices.size());
        if (high.x <= low.x || high.y <= low.y || end == batch.first) continue;
        const VkRect2D scissor{{int(low.x), int(low.y)}, {unsigned(high.x - low.x), unsigned(high.y - low.y)}};
        vkCmdSetScissor(*command, 0, 1, &scissor);
        vkCmdDrawIndexed(*command, end - batch.first, 1, batch.first, 0, 0);
    }
}
