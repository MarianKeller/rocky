#include "WindowChartPass.h"
#include <algorithm>

class WindowChartPass::Node : public vsg::Inherit<vsg::Node, Node>
{
public:
    //! Records against the acquired swapchain image after the scene has resolved.
    Node(vsg::ref_ptr<vsg::Window> window, Draw draw) : _window(std::move(window)), _draw(std::move(draw)) {}

    //! Dispatches recording on its owning window's Vulkan traversal.
    void accept(vsg::RecordTraversal& traversal) const override
    {
        const_cast<Node*>(this)->record(traversal);
    }

    //! Drains work before replacing swapchain attachments or removing the callback.
    void wait()
    {
        if (_queue) _queue->waitIdle();
    }

private:
    //! Rebuilds the overlay attachments for the current swapchain after the old attachments retire.
    void prepare(vsg::ref_ptr<vsg::Swapchain> swapchain, VkExtent2D extent)
    {
        wait();
        _framebuffers.clear();
        auto device = _window->getDevice();
        const auto physical = device->getPhysicalDevice();
        const auto queues = physical->getQueueFamily(_window->traits()->queueFlags, _window->getSurface());
        _queue = device->getQueue(std::get<0>(queues));
        auto color = vsg::defaultColorAttachment(swapchain->getImageFormat());
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vsg::SubpassDescription subpass;
        subpass.colorAttachments.push_back({0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
        vsg::SubpassDependency dependency;
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        _pass = vsg::RenderPass::create(device, vsg::RenderPass::Attachments{color},
            vsg::RenderPass::Subpasses{subpass}, vsg::RenderPass::Dependencies{dependency});
        for (auto& image : swapchain->getImageViews())
            _framebuffers.push_back(vsg::Framebuffer::create(_pass, vsg::ImageViews{image},
                extent.width, extent.height, 1));
        _swapchain = std::move(swapchain);
    }

    //! Loads resolved color, draws the chart and transitions the image back to presentation.
    void record(vsg::RecordTraversal& traversal)
    {
        auto swapchain = _window->getSwapchain();
        const auto extent = _window->extent2D();
        const auto imageIndex = _window->imageIndex();
        if (!swapchain || !extent.width || !extent.height || imageIndex >= _window->numFrames()) return;
        if (_swapchain != swapchain) prepare(swapchain, extent);
        if (imageIndex >= _framebuffers.size()) return;
        VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        pass.renderPass = *_pass;
        pass.framebuffer = *_framebuffers[imageIndex];
        pass.renderArea.extent = extent;
        auto command = traversal.getCommandBuffer();
        vkCmdBeginRenderPass(*command, &pass, VK_SUBPASS_CONTENTS_INLINE);
        _draw(traversal, *_pass, *_queue, extent);
        vkCmdEndRenderPass(*command);
    }

    vsg::ref_ptr<vsg::Window> _window;
    Draw _draw;
    vsg::ref_ptr<vsg::Queue> _queue;
    vsg::ref_ptr<vsg::RenderPass> _pass;
    vsg::ref_ptr<vsg::Swapchain> _swapchain;
    std::vector<vsg::ref_ptr<vsg::Framebuffer>> _framebuffers;
};

WindowChartPass::WindowChartPass(rocky::Application& app, const rocky::Window& window, Draw draw) :
    _window(window), _node(Node::create(window.vsgWindow, std::move(draw)))
{
    attach();
    _subscriptions += app.display.onAddView([this](rocky::Window& updated, rocky::View&)
    {
        if (updated == _window) attach();
    });
    _subscriptions += app.display.onRemoveWindow([this](const rocky::Window& removed)
    {
        if (removed == _window) detach();
    });
}

WindowChartPass::~WindowChartPass()
{
    detach();
}

void WindowChartPass::attach()
{
    if (!_node) return;
    auto& children = _window.commandGraph->children;
    children.erase(std::remove(children.begin(), children.end(), _node), children.end());
    children.push_back(_node);
}

void WindowChartPass::detach()
{
    if (!_node) return;
    auto& children = _window.commandGraph->children;
    children.erase(std::remove(children.begin(), children.end(), _node), children.end());
    _node->wait();
    _node = {};
}
