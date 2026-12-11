#include "FlightMapView.h"

#include <rocky/ElevationLayer.h>
#include <rocky/ImageLayer.h>
#include <rocky/StyledFeatureLayer.h>
#include <rocky/URI.h>
#include <rocky/vsg/MapManipulator.h>
#include <rocky/vsg/RTT.h>
#include <rocky/vsg/SharedRenderData.h>
#include <rocky/vsg/ViewDependentState.h>

#include <algorithm>
#include <stdexcept>

using namespace ROCKY_NAMESPACE;

namespace
{
    constexpr auto insetVertex = R"glsl(#version 450
layout(location = 0) in vec4 positionUV;
layout(location = 0) out vec2 uv;
void main()
{
    gl_Position = vec4(positionUV.xy, 0.0, 1.0);
    uv = positionUV.zw;
}
)glsl";

    constexpr auto insetFragment = R"glsl(#version 450
layout(set = 0, binding = 0) uniform sampler2D plan;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
void main()
{
    float radius = length(uv * 2.0 - 1.0);
    float edge = max(fwidth(radius), 0.001);
    if (radius > 1.0)
        discard;
    vec3 surface = texture(plan, uv).rgb;
    float rim = smoothstep(1.0 - 4.0 * edge, 1.0 - 3.0 * edge, radius);
    color = vec4(mix(surface, vec3(0.10, 0.13, 0.16), rim), 1.0 - smoothstep(1.0-edge, 1.0, radius));
}
)glsl";

    //! Creates a depth-independent screen quad sampling the map attachment through a circular mask.
    vsg::ref_ptr<vsg::Node> makeInset(
        const vsg::ref_ptr<vsg::ImageInfo>& texture, VkExtent2D frame, unsigned size, unsigned margin)
    {
        const auto textureLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}});
        const auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{textureLayout},
            vsg::PushConstantRanges{});
        const auto image = vsg::DescriptorImage::create(texture, 0, 0);
        const auto set = vsg::DescriptorSet::create(textureLayout, vsg::Descriptors{image});
        const auto vertexInput = vsg::VertexInputState::create(
            vsg::VertexInputState::Bindings{{0, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX}},
            vsg::VertexInputState::Attributes{{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}});
        const auto raster = vsg::RasterizationState::create();
        raster->cullMode = VK_CULL_MODE_NONE;
        const auto depth = vsg::DepthStencilState::create();
        depth->depthTestEnable = depth->depthWriteEnable = VK_FALSE;
        const auto blend = vsg::ColorBlendState::create();
        blend->configureAttachments(true);
        const vsg::ShaderStages shaders{
            vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", insetVertex),
            vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", insetFragment)};
        const auto pipeline = vsg::GraphicsPipeline::create(layout, shaders, vsg::GraphicsPipelineStates{
            vertexInput, vsg::InputAssemblyState::create(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP), raster,
            vsg::MultisampleState::create(), depth, blend});

        const auto right = 1.0f - 2.0f * margin / frame.width;
        const auto left = right - 2.0f * size / frame.width;
        const auto top = -1.0f + 2.0f * margin / frame.height;
        const auto bottom = top + 2.0f * size / frame.height;
        const auto quad = vsg::vec4Array::create(4);
        (*quad)[0] = vsg::vec4(left, top, 0.0f, 0.0f);
        (*quad)[1] = vsg::vec4(left, bottom, 0.0f, 1.0f);
        (*quad)[2] = vsg::vec4(right, top, 1.0f, 0.0f);
        (*quad)[3] = vsg::vec4(right, bottom, 1.0f, 1.0f);
        const auto draw = vsg::VertexDraw::create();
        draw->assignArrays({quad});
        draw->vertexCount = 4;
        draw->instanceCount = 1;
        const auto node = vsg::StateGroup::create();
        node->add(vsg::BindGraphicsPipeline::create(pipeline));
        node->add(vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, set));
        node->addChild(draw);
        return node;
    }

    //! Loads the local plan-map styles and layers, then appends the shared native elevation.
    vsg::ref_ptr<MapNode> loadPlan(Application& app, const std::string& location, const ElevationLayer::Ptr& elevation)
    {
        auto map = MapNode::create(app.vsgcontext);
        const auto document = URI(location).read(app.io());
        if (!document) throw std::runtime_error(document.error().string());
        const auto parsed = map->from_json(document->content.data, app.io().from(location));
        if (!parsed) throw std::runtime_error(parsed.error().string());
        if (!map->map->layer<ImageLayer>() && !map->map->layer<StyledFeatureLayer>())
            throw std::runtime_error("The secondary map needs a cartographic layer");
        map->map->add(elevation);
        const auto opened = map->map->openAllLayers(app.io());
        if (!opened) throw std::runtime_error(opened.error().string());
        auto& terrain = map->terrainSettings();
        terrain.lighting = false;
        // A small north-up viewport needs less screen-space error than the terrain outside view.
        terrain.tilePixelSize = 64.0f;
        terrain.pixelError = 8.0f;
        terrain.maxLevel = std::min(terrain.maxLevel.value(), 12u);
        return map;
    }
}

void FlightMapView::follow(double lon, double lat) const
{
    if (!camera)
        return;

    const auto& world = map->srs();
    const auto center = GeoPoint(SRS::WGS84, lon, lat, 0.0).transform(world);
    const auto basis = world.isGeocentric() ? glm::dmat3(world.topocentricToWorldMatrix(center)) : glm::dmat3(1.0);
    camera->center = to_vsg(center);
    camera->eye = camera->center + 40000.0 * to_vsg(basis[2]);
    camera->up = to_vsg(basis[1]);
}

FlightMapView addFlightMapView(Application& app, Window& window, const std::string& location,
    const ElevationLayer::Ptr& elevation, bool inset)
{
    auto plan = loadPlan(app, location, elevation);
    auto look = vsg::LookAt::create();
    const auto frame = window.vsgWindow->extent2D();
    const auto diameter = std::min({384u, frame.width / 2, frame.height / 2});
    const auto planWidth = inset ? diameter : frame.width - frame.width / 2;
    const auto planHeight = inset ? diameter : frame.height;
    const auto originX = inset ? 0u : frame.width / 2;
    constexpr double halfHeight = 7500.0;
    const auto halfWidth = halfHeight * planWidth / planHeight;
    const auto camera = vsg::Camera::create(
        vsg::Orthographic::create(-halfWidth, halfWidth, -halfHeight, halfHeight, 1000.0, 90000.0), look,
        vsg::ViewportState::create(originX, 0, planWidth, planHeight));
    const vsg::vec4 background(0.76f, 0.73f, 0.62f, 1.0f);

    ViewIDType viewID = 0;
    if (inset)
    {
        auto context = vsg::Context::create(window.vsgWindow->getOrCreateDevice());
        const auto texture = vsg::ImageInfo::create();
        const auto offscreen = RTT::createOffScreenRenderGraph(*context, {diameter, diameter}, texture,
            vsg::ImageInfo::create(), background);
        const auto view = app.vsgcontext->createView(camera, plan);
        if (!view)
            throw std::runtime_error("No view slot for the inset map");
        const auto vds = ViewDependentStateEx::create(view, context->device);
        view->viewDependentState = vds;
        viewID = view->viewID;
        app.vsgcontext->sharedRenderData->viewDependentState[view->viewID] = vds;
        app.vsgcontext->activeViewIDs.push_back(view->viewID);
        offscreen->addChild(view);
        window.commandGraph->children.insert(window.commandGraph->children.begin(), offscreen);
        app.scene->addChild(makeInset(texture, frame, diameter, std::min({24u, frame.width / 16, frame.height / 16})));
    }
    else
    {
        auto& main = window.view(0);
        main.vsgView->camera->viewportState = vsg::ViewportState::create(0, 0, originX, frame.height);
        main.renderGraph->renderArea = {{0, 0}, {originX, frame.height}};

        auto& secondary = window.addView(camera, plan);
        if (!secondary)
            throw std::runtime_error("No view slot for the side-by-side map");
        viewID = secondary.viewID;
        secondary.renderGraph->renderArea = {{static_cast<int>(originX), 0}, {planWidth, planHeight}};
        secondary.renderGraph->setClearValues({{background.r, background.g, background.b, background.a}});
        auto& handlers = app.viewer->getEventHandlers();
        const auto manipulator = MapManipulator::get(secondary.vsgView);
        handlers.erase(std::remove(handlers.begin(), handlers.end(), manipulator), handlers.end());
    }
    return {plan, look, viewID};
}
