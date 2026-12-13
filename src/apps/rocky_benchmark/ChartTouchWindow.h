#pragma once

#include <glm/vec2.hpp>
#include <vsg/app/Viewer.h>
#include <vsg/platform/xcb/Xcb_Window.h>

#include <array>
#include <map>
#include <optional>

/// Supplies native XInput2 touch alongside VSG's core XCB events. All state belongs to the viewer thread.
class ChartTouchWindow : public vsgXcb::Xcb_Window
{
public:
    using Point = glm::dvec2;
    using Pair = std::array<Point, 2>;
    struct Pinch
    {
        Pair start, previous, current;
    };

    static vsg::ref_ptr<vsg::Window> make(vsg::ref_ptr<vsg::WindowTraits> traits);
    ~ChartTouchWindow() override;
    /// Drain the private XI2 connection once after acquisition and before event dispatch.
    void pollTouch(vsg::UIEvents& events);
    const std::optional<Pinch>& pinch() const { return _pinch; }
    bool suppressTap() const { return _suppressTap; }

private:
    explicit ChartTouchWindow(vsg::ref_ptr<vsg::WindowTraits>);
    void touch(vsg::UIEvents&, unsigned type, uint32_t id, Point position);

    xcb_connection_t* _touchConnection = nullptr;
    uint8_t _opcode = 0;
    std::map<uint32_t, Point> _contacts;
    std::optional<Pair> _start;
    std::optional<Pinch> _pinch;
    bool _multiple = false;
    bool _suppressTap = false;
};

/// Create a viewer that samples touch after the swapchain wait, keeping VSG's window event order intact.
vsg::ref_ptr<vsg::Viewer> makeChartViewer();
