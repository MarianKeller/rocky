#pragma once

#include <rocky/vsg/Application.h>
#include <functional>

class WindowChartPass
{
public:
    using Draw = std::function<void(vsg::RecordTraversal&, vsg::RenderPass&, vsg::Queue&, VkExtent2D)>;

    //! Appends the map overlay to the managed window. The application must outlive the pass.
    WindowChartPass(rocky::Application&, const rocky::Window&, Draw);

    //! Stops recording the callback and drains its last submission before the owner can release it.
    ~WindowChartPass();

    WindowChartPass(const WindowChartPass&) = delete;
    WindowChartPass& operator=(const WindowChartPass&) = delete;

private:
    class Node;

    //! Places the pass after the rest of the window's views.
    void attach();

    //! Detaches the node once and releases its reference to the callback.
    void detach();

    rocky::Window _window;
    vsg::ref_ptr<Node> _node;
    rocky::CallbackSubscriptions _subscriptions;
};
