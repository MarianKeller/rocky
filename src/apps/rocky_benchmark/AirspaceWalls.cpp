#include "AirspaceWalls.h"

#include <rocky/vsg/VSGUtils.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace ROCKY_NAMESPACE;

namespace
{
    using Column = std::array<double, 4>;
    using Json = nlohmann::json;

    constexpr auto vertexSource = R"glsl(#version 450
layout(push_constant) uniform PushConstants { mat4 projection; mat4 modelview; } pc;
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 color;
layout(location = 0) out vec4 vertexColor;
layout(location = 1) out vec2 wall;
void main()
{
    vec4 eye = pc.modelview * vec4(position, 1.0);
    gl_Position = pc.projection * eye;
    // Mesh columns always consist of a floor vertex followed by a ceiling vertex.
    wall = vec2(float(gl_VertexIndex & 1), length(eye.xyz));
    vertexColor = color;
}
)glsl";

    constexpr auto fragmentSource = R"glsl(#version 450
layout(location = 0) in vec4 vertexColor;
layout(location = 1) in vec2 wall;
layout(location = 0) out vec4 color;
void main()
{
    // Fade distant context before it stacks across the horizon. Keep terrain depth testing intact.
    float fade = 1.0 - smoothstep(4500.0, 24000.0, wall.y);
    float alpha = vertexColor.a;
    if (alpha < 0.2)
    {
        float edge = min(wall.x, 1.0 - wall.x);
        float pixels = edge / max(fwidth(wall.x), 0.00001);
        alpha += 0.42 * (1.0 - smoothstep(0.7, 2.2, pixels));
    }
    color = vec4(vertexColor.rgb, alpha * fade);
}
)glsl";

    struct Geometry
    {
        std::vector<vsg::vec3> vertices;
        std::vector<vsg::vec4> colors;
        std::vector<std::uint32_t> indices;
    };

    //! Reads one geodetic column containing both resolved ellipsoidal limits.
    Column readColumn(const Json& value)
    {
        const auto column = value.get<Column>();
        for (auto number : column)
            if (!std::isfinite(number))
                throw std::runtime_error("Non-finite airspace wall column");
        if (std::abs(column[0]) > 180.0 || std::abs(column[1]) > 90.0 || column[2] >= column[3])
            throw std::runtime_error("Invalid airspace wall column");
        return column;
    }

    //! Builds one double-sided wall and its edge cues, leaving breaks at unresolved heights.
    void appendWall(Geometry& mesh, Geometry& edges, const Json& wall, const SRSOperation& toWorld,
        const glm::dvec3& origin, const vsg::vec4& color)
    {
        bool havePrevious = false;
        double distanceBetweenPosts = 0.0;
        Column previous{};
        const vsg::vec4 wallColor(color.r, color.g, color.b, 0.072f);
        const vsg::vec4 edgeColor(color.r, color.g, color.b, 0.68f);
        for (const auto& value : wall)
        {
            if (value.is_null())
            {
                havePrevious = false;
                continue;
            }

            const auto column = readColumn(value);
            glm::dvec3 bottom(column[0], column[1], column[2]), top(column[0], column[1], column[3]);
            if (!toWorld.transform(bottom, bottom) || !toWorld.transform(top, top))
                throw std::runtime_error("Could not project an airspace boundary");
            const vsg::vec3 low(to_vsg(bottom - origin)), high(to_vsg(top - origin));
            const auto index = static_cast<std::uint32_t>(mesh.vertices.size());
            mesh.vertices.insert(mesh.vertices.end(), {low, high});
            mesh.colors.insert(mesh.colors.end(), 2, wallColor);
            if (havePrevious)
            {
                mesh.indices.insert(mesh.indices.end(), {index - 2, index, index + 1, index - 2, index + 1, index - 1});
                edges.vertices.insert(edges.vertices.end(), {
                    mesh.vertices[index - 2], low, mesh.vertices[index - 1], high});
                edges.colors.insert(edges.colors.end(), 4, edgeColor);
                const auto north = (column[1] - previous[1]) * 111170.0;
                const auto east = (column[0] - previous[0]) * 111320.0 * std::cos(glm::radians(column[1]));
                distanceBetweenPosts += std::hypot(east, north);
                if (distanceBetweenPosts >= 2400.0)
                {
                    edges.vertices.insert(edges.vertices.end(), {low, high});
                    edges.colors.insert(edges.colors.end(), 2, vsg::vec4(color.r, color.g, color.b, 0.32f));
                    distanceBetweenPosts = 0.0;
                }
            }
            else
            {
                distanceBetweenPosts = 0.0;
            }
            previous = column;
            havePrevious = true;
        }
    }

    //! Copies packed CPU arrays into a pair of immutable VSG vertex buffers for compilation.
    vsg::DataList makeVertexArrays(const Geometry& geometry)
    {
        auto positions = vsg::vec3Array::create(geometry.vertices.size());
        auto colors = vsg::vec4Array::create(geometry.colors.size());
        std::copy(geometry.vertices.begin(), geometry.vertices.end(), positions->begin());
        std::copy(geometry.colors.begin(), geometry.colors.end(), colors->begin());
        return {positions, colors};
    }

    //! Shares the terrain depth buffer using core Vulkan state and leaves it unchanged for transparent fragments.
    vsg::ref_ptr<vsg::StateGroup> makePass(const vsg::ref_ptr<vsg::PipelineLayout>& layout, const vsg::ShaderStages& shaders,
        VkPrimitiveTopology topology, const vsg::ref_ptr<vsg::Node>& geometry)
    {
        auto vertices = vsg::VertexInputState::create(
            vsg::VertexInputState::Bindings{
                {0, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX}, {1, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX}},
            vsg::VertexInputState::Attributes{
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0}});
        auto raster = vsg::RasterizationState::create();
        raster->cullMode = VK_CULL_MODE_NONE;
        auto depth = vsg::DepthStencilState::create();
        depth->depthWriteEnable = VK_FALSE;
        auto blend = vsg::ColorBlendState::create();
        blend->configureAttachments(true);
        auto pipeline = vsg::GraphicsPipeline::create(layout, shaders, vsg::GraphicsPipelineStates{
            vertices, vsg::InputAssemblyState::create(topology), raster, vsg::MultisampleState::create(), depth, blend});
        auto state = vsg::StateGroup::create();
        state->add(vsg::BindGraphicsPipeline::create(pipeline));
        state->addChild(geometry);
        return state;
    }
}

vsg::ref_ptr<vsg::Node> makeAirspaceWalls(const SRS& world, const std::filesystem::path& path)
{
    if (std::filesystem::file_size(path) > 16u * 1024u * 1024u)
        throw std::runtime_error("Airspace package exceeds the local replay size limit");
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("Could not read the airspace package");
    const auto package = Json::parse(input);
    if (package.at("format") != "rocky-airspace-walls-1" || package.at("height_crs") != "EPSG:4979")
        throw std::runtime_error("Unsupported airspace package format or height datum");
    const auto& features = package.at("features");
    if (!features.is_array() || features.empty())
        throw std::runtime_error("Airspace package contains no features");

    const auto bounds = package.at("bounds").get<std::array<double, 4>>();
    const auto toWorld = SRS::WGS84.to(world);
    glm::dvec3 origin((bounds[0] + bounds[2]) * 0.5, (bounds[1] + bounds[3]) * 0.5, 0.0);
    if (!toWorld.transform(origin, origin))
        throw std::runtime_error("Could not project the airspace region origin");

    Geometry mesh, edges;
    std::size_t count = 0;
    for (const auto& volume : features)
    {
        // Use the source type for restrictions, independent of the underlying ATS classification.
        const auto type = volume.at("type");
        const auto& classification = volume.at("class");
        const auto color = type == 1 || type == 2 || type == 3 ? vsg::vec4(0.52f, 0.025f, 0.095f, 1.0f) :
            classification.is_number_integer() && classification.get<int>() <= 4 ?
            vsg::vec4(0.012f, 0.115f, 0.46f, 1.0f) : vsg::vec4(0.225f, 0.07f, 0.385f, 1.0f);
        const auto first = mesh.indices.size();
        for (const auto& wall : volume.at("walls"))
            appendWall(mesh, edges, wall, toWorld, origin, color);
        if (mesh.indices.size() != first)
        {
            ++count;
            std::clog << "Airspace " << volume.at("name").get<std::string>() << " ["
                << volume.at("id").get<std::string>() << "], " << (mesh.indices.size() - first) / 6 << " wall segments\n";
        }
    }
    if (count == 0)
        throw std::runtime_error("Airspace package contains no valid wall segments");

    auto indices = vsg::uintArray::create(mesh.indices.size());
    std::copy(mesh.indices.begin(), mesh.indices.end(), indices->begin());
    auto walls = vsg::VertexIndexDraw::create();
    walls->assignArrays(makeVertexArrays(mesh));
    walls->assignIndices(indices);
    walls->indexCount = static_cast<std::uint32_t>(indices->size());
    walls->instanceCount = 1;

    auto lines = vsg::VertexDraw::create();
    lines->assignArrays(makeVertexArrays(edges));
    lines->vertexCount = static_cast<std::uint32_t>(edges.vertices.size());
    lines->instanceCount = 1;

    const vsg::ShaderStages shaders{
        vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", vertexSource),
        vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", fragmentSource)};
    auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{},
        vsg::PushConstantRanges{{VK_SHADER_STAGE_VERTEX_BIT, 0, 128}});
    auto overlay = vsg::MatrixTransform::create(vsg::translate(to_vsg(origin)));
    overlay->addChild(makePass(layout, shaders, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, walls));
    overlay->addChild(makePass(layout, shaders, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, lines));
    std::clog << count << " airspace volumes from openAIP, snapshot "
        << package.at("snapshot_utc").get<std::string>() << ", activation unknown" << std::endl;
    return overlay;
}
