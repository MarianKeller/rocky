#pragma once

#include <glm/vec2.hpp>
#include <vsg/app/Viewer.h>

#include <array>
#include <map>
#include <optional>

/// Viewer-thread gesture state shared by desktop and direct-panel event sources.
class ChartTouch
{
public:
    virtual ~ChartTouch() = default;
    /// Read the selected device once after swapchain acquisition.
    virtual void pollTouch(vsg::UIEvents& events) = 0;
    using Point = glm::dvec2;
    using Pair = std::array<Point, 2>;
    struct Pinch
    {
        Pair start, previous, current;
    };

    /// Return the coalesced pinch for this frame.
    const std::optional<Pinch>& pinch() const { return _pinch; }
    /// Ignore taps during and immediately after a multi-finger gesture.
    bool suppressTap() const { return _suppressTap; }


protected:
    enum class Phase { Begin, Update, End };

    /// Clear transient frame data without disturbing contacts still held.
    void beginTouchFrame()
    {
        _pinch.reset();
        _suppressTap = _multiple;
    }

    /// Abort a held drag without activating the underlying control.
    void cancelTouch(vsg::Window*, vsg::UIEvents&);
    /// Convert a contact into pointer or pinch events, retaining the last position on release.
    void touch(vsg::Window*, vsg::UIEvents&, Phase, uint32_t id, std::optional<Point> position);

private:
    std::map<uint32_t, Point> _contacts;
    std::optional<Pair> _start;
    std::optional<Pinch> _pinch;
    bool _multiple = false;
    bool _suppressTap = false;
};

/// Create a viewer that samples touch after the swapchain wait, keeping VSG's window event order intact.
vsg::ref_ptr<vsg::Viewer> makeChartViewer();

#ifdef ROCKY_HEADLESS_PANEL
/// Use the supervised Vulkan surface and optionally dispatch touches from ROCKY_TOUCH_DEVICE.
vsg::ref_ptr<vsg::Window> makePanelWindow(vsg::ref_ptr<vsg::WindowTraits> traits);
#endif
