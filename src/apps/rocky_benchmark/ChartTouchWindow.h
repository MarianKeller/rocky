#pragma once

#include "ChartTouch.h"
#include <vsg/platform/xcb/Xcb_Window.h>

/// Supplies native XInput2 touch alongside VSG's core XCB events. All state belongs to the viewer thread.
class ChartTouchWindow : public vsgXcb::Xcb_Window, public ChartTouch
{
public:
    static vsg::ref_ptr<vsg::Window> make(vsg::ref_ptr<vsg::WindowTraits> traits);
    ~ChartTouchWindow() override;
    /// Drain the private XI2 connection once after acquisition and before event dispatch.
    void pollTouch(vsg::UIEvents& events) override;
private:
    explicit ChartTouchWindow(vsg::ref_ptr<vsg::WindowTraits>);
    xcb_connection_t* _touchConnection = nullptr;
    uint8_t _opcode = 0;
};
