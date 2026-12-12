#include "FlightMapView.h"
#ifdef ROCKY_HAS_IMGUI
#include "PlanChart.h"
#endif

#include <rocky/ElevationLayer.h>
#include <rocky/ImageLayer.h>
#include <rocky/StyledFeatureLayer.h>
#include <rocky/URI.h>
#include <rocky/vsg/MapManipulator.h>
#include <rocky/vsg/RTT.h>
#include <rocky/vsg/SharedRenderData.h>
#include <rocky/vsg/ViewDependentState.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace ROCKY_NAMESPACE;

namespace
{
    constexpr double groundHalfHeight = FlightMapView::defaultGroundHeightMetres * 0.5;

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

}

nlohmann::json configurePlanMap(Application& app, MapNode& node, const std::string& location)
{
    const auto source = URI(location).read(app.io());
    if (!source) throw std::runtime_error(source.error().string());
    auto config = nlohmann::json::parse(source->content.data);
    config.erase("services");
    auto* map = &node;
    const auto parsed = map->from_json(config.dump(), app.io().from(location));
    if (!parsed) throw std::runtime_error(parsed.error().string());
    map->profile = Profile("spherical-mercator");
    map->map->setLayers(map->map->layers([](Layer::ConstPtr layer) {
        return dynamic_cast<const ElevationLayer*>(layer.get()) == nullptr;
    }));
    if (!map->map->layer<ImageLayer>() && !map->map->layer<StyledFeatureLayer>())
        throw std::runtime_error("The plan map needs a cartographic layer");
    const auto opened = map->map->openAllLayers(app.io());
    if (!opened) throw std::runtime_error(opened.error().string());
    auto& terrain = map->terrainSettings();
    terrain.lighting = false;
    terrain.syntheticColor = false;
    terrain.castShadows = false;
    terrain.tileSize = 2;
    terrain.skirtRatio = 0.0f;
    terrain.tilePixelSize = 256.0f;
    terrain.pixelError = 48.0f;
    if (!terrain.prefetchMargin.has_value()) terrain.prefetchMargin = 5100.0f;
    terrain.maxLevel = std::min(terrain.maxLevel.value(), 16u);
    return config;
}

FlightMapView makeFullPlanView(Application& app, Window& window, const std::string& location,
    const nlohmann::json& config, float pixelsPerMm, bool chartUI)
{
    auto& view = window.view(0);
    const auto extent = window.vsgWindow->extent2D();
    const auto aspect = double(extent.width) / extent.height;
    auto look = vsg::LookAt::create();
    auto projection = vsg::Orthographic::create(-1.0, 1.0, -1.0, 1.0, 1000.0, 90000.0);
    const auto camera = view.vsgView->camera;
    camera->viewMatrix = look;
    camera->projectionMatrix = projection;
    view.renderGraph->setClearValues({{0.76f, 0.73f, 0.62f, 1.0f}});
    auto& handlers = app.viewer->getEventHandlers();
    const auto manipulator = MapManipulator::get(view.vsgView);
    handlers.erase(std::remove(handlers.begin(), handlers.end(), manipulator), handlers.end());
    FlightMapView plan{app.mapNode, look, projection, aspect, view.viewID};
    plan.chart = addPlanChart(app, window, plan, config, location,
        VkRect2D{{0, 0}, extent}, false, pixelsPerMm, chartUI);
    return plan;
}

void FlightMapView::follow(double lon, double lat, double scale) const
{
    if (!camera)
        return;

    const auto center = GeoPoint(SRS::WGS84, lon, lat, 0.0).transform(map->srs());
    if (!center.valid())
        return;
    const auto halfHeight = scale * groundHalfHeight / std::cos(glm::radians(std::clamp(lat, -85.0, 85.0)));
    projection->left = -halfHeight * aspect;
    projection->right = halfHeight * aspect;
    projection->bottom = -halfHeight;
    projection->top = halfHeight;
    camera->center = to_vsg(center);
    camera->eye = camera->center + vsg::dvec3(0, 0, 40000.0);
    camera->up = vsg::dvec3(0, 1, 0);
    if (chart) updatePlanChart(*chart, *this);
}

FlightMapView addFlightMapView(Application& app, Window& window, const std::string& location,
    bool inset, bool requireHUD, float pixelsPerMm, bool chartUI)
{
    auto plan = MapNode::create(app.vsgcontext);
    const auto config = configurePlanMap(app, *plan, location);
    // Both factories update the same terrain loader pool every frame. Respect the primary map's worker budget.
    plan->terrainSettings().concurrency = app.mapNode->terrainSettings().concurrency.value();
    auto look = vsg::LookAt::create();
    const auto frame = window.vsgWindow->extent2D();
    const auto diameter = std::min({384u, frame.width / 2, frame.height / 2});
    const bool portrait = frame.height > frame.width;
    const auto originX = inset || portrait ? 0u : frame.width / 2;
    const auto originY = inset || !portrait ? 0u : frame.height / 2;
    const auto planWidth = inset ? diameter : frame.width - originX;
    const auto planHeight = inset ? diameter : frame.height - originY;
    const auto aspect = double(planWidth) / planHeight;
    const auto halfWidth = groundHalfHeight * aspect;
    const auto projection = vsg::Orthographic::create(-halfWidth, halfWidth, -groundHalfHeight, groundHalfHeight,
        1000.0, 90000.0);
    const auto camera = vsg::Camera::create(
        projection, look,
        vsg::ViewportState::create(originX, originY, planWidth, planHeight));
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
        const auto sceneWidth = portrait ? frame.width : originX;
        const auto sceneHeight = portrait ? originY : frame.height;
        main.vsgView->camera->viewportState = vsg::ViewportState::create(0, 0, sceneWidth, sceneHeight);
        main.renderGraph->renderArea = {{0, 0}, {sceneWidth, sceneHeight}};

        auto& secondary = window.addView(camera, plan);
        if (!secondary)
            throw std::runtime_error("No view slot for the side-by-side map");
        viewID = secondary.viewID;
        secondary.renderGraph->renderArea = {{int(originX), int(originY)}, {planWidth, planHeight}};
        secondary.renderGraph->setClearValues({{background.r, background.g, background.b, background.a}});
        auto& handlers = app.viewer->getEventHandlers();
        const auto manipulator = MapManipulator::get(secondary.vsgView);
        handlers.erase(std::remove(handlers.begin(), handlers.end(), manipulator), handlers.end());
    }
    FlightMapView result{plan, look, projection, aspect, viewID};
    if (requireHUD || config.contains("planFeatures"))
    {
        const auto margin = std::min({24u, frame.width / 16, frame.height / 16});
        const VkRect2D area{{int(inset ? margin : originX), int(inset ? margin : originY)}, {planWidth, planHeight}};
        result.chart = addPlanChart(app, window, result, config, location, area, inset, pixelsPerMm, chartUI);
    }
    return result;
}
