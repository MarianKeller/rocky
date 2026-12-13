#include "ChartTouchWindow.h"

#include <vsg/ui/PointerEvent.h>
#include <xcb/xinput.h>

#include <cstdlib>
#include <iterator>
#include <memory>

/// Keep the normal Rocky window setup while adding an independent queue for touch events.
vsg::ref_ptr<vsg::Window> ChartTouchWindow::make(vsg::ref_ptr<vsg::WindowTraits> traits)
{
    return vsg::ref_ptr<ChartTouchWindow>(new ChartTouchWindow(traits));
}

/// Select XI 2.2 touch events on this window alone. Older servers retain VSG's core pointer behavior.
ChartTouchWindow::ChartTouchWindow(vsg::ref_ptr<vsg::WindowTraits> traits) : vsgXcb::Xcb_Window(traits)
{
    _touchConnection = xcb_connect(nullptr, nullptr);
    if (xcb_connection_has_error(_touchConnection)) return;
    const auto* ext = xcb_get_extension_data(_touchConnection, &xcb_input_id);
    if (!ext || !ext->present) return;
    const auto version = xcb_input_xi_query_version(_touchConnection, 2, 2);
    const auto reply = std::unique_ptr<xcb_input_xi_query_version_reply_t, decltype(&std::free)>(
        xcb_input_xi_query_version_reply(_touchConnection, version, nullptr), &std::free);
    if (!reply || reply->major_version != 2 || reply->minor_version < 2) return;

    struct
    {
        xcb_input_event_mask_t header{XCB_INPUT_DEVICE_ALL_MASTER, 1};
        uint32_t bits = XCB_INPUT_XI_EVENT_MASK_TOUCH_BEGIN | XCB_INPUT_XI_EVENT_MASK_TOUCH_UPDATE |
            XCB_INPUT_XI_EVENT_MASK_TOUCH_END;
    } selection;
    auto* error = xcb_request_check(_touchConnection,
        xcb_input_xi_select_events_checked(_touchConnection, _window, 1, &selection.header));
    if (!error) _opcode = ext->major_opcode;
    std::free(error);
}

/// Release the private XI2 connection and its event selection before the base destroys the window.
ChartTouchWindow::~ChartTouchWindow()
{
    xcb_disconnect(_touchConnection);
}

namespace
{
    class ChartViewer : public vsg::Inherit<vsg::Viewer, ChartViewer>
    {
    public:
        /// Keep resize and close events in VSG's early poll. Only touch can safely wait for a drawable image.
        bool acquireNextFrame() override
        {
            if (!vsg::Viewer::acquireNextFrame()) return false;
            for (auto& window : windows())
                if (auto* chart = dynamic_cast<ChartTouchWindow*>(window.get()))
                    chart->pollTouch(getEvents());
            return true;
        }
    };
}

vsg::ref_ptr<vsg::Viewer> makeChartViewer()
{
    return ChartViewer::create();
}

/// Coalesce pinch updates while preserving ordered button transitions for the HUD.
void ChartTouchWindow::pollTouch(vsg::UIEvents& events)
{
    _pinch.reset();
    _suppressTap = _multiple;
    if (!_opcode || !valid()) return;

    while (auto* message = xcb_poll_for_event(_touchConnection))
    {
        const auto* header = reinterpret_cast<const xcb_ge_generic_event_t*>(message);
        if ((message->response_type & 0x7f) == XCB_GE_GENERIC && header->extension == _opcode &&
            (header->event_type == XCB_INPUT_TOUCH_BEGIN || header->event_type == XCB_INPUT_TOUCH_UPDATE ||
                header->event_type == XCB_INPUT_TOUCH_END))
        {
            const auto* event = reinterpret_cast<const xcb_input_touch_begin_event_t*>(message);
            touch(events, header->event_type, event->detail, Point(event->event_x, event->event_y) / 65536.0);
        }
        std::free(message);
    }
}

/// Forward one finger through the existing pointer controls. A second contact cancels the tap and starts a pinch.
void ChartTouchWindow::touch(vsg::UIEvents& events, unsigned type, uint32_t id, Point point)
{
    const auto time = vsg::clock::now();
    const auto x = static_cast<int32_t>(point.x), y = static_cast<int32_t>(point.y);
    const auto pair = [&]() -> Pair { return {_contacts.begin()->second, std::next(_contacts.begin())->second}; };
    if (type == XCB_INPUT_TOUCH_BEGIN)
    {
        _contacts.emplace(id, point);
        if (_contacts.size() == 1 && !_multiple)
        {
            events.push_back(vsg::MoveEvent::create(this, time, x, y, vsg::BUTTON_MASK_OFF));
            events.push_back(vsg::ButtonPressEvent::create(this, time, x, y, vsg::BUTTON_MASK_OFF, 1));
        }
        else
        {
            if (!_multiple)
            {
                events.push_back(vsg::MoveEvent::create(this, time, -1, -1, vsg::BUTTON_MASK_1));
                events.push_back(vsg::ButtonReleaseEvent::create(this, time, -1, -1, vsg::BUTTON_MASK_1, 1));
                _multiple = _suppressTap = true;
                _start = pair();
            }
            else
                _start.reset(); // Extra contacts invalidate the gesture until all fingers lift.
        }
        return;
    }

    auto contact = _contacts.find(id);
    if (contact == _contacts.end()) return;
    if (type == XCB_INPUT_TOUCH_UPDATE)
    {
        if (_start && _contacts.size() == 2)
        {
            if (!_pinch) _pinch = Pinch{*_start, pair(), pair()};
            contact->second = point;
            _pinch->current = pair();
        }
        else if (!_multiple)
            events.push_back(vsg::MoveEvent::create(this, time, x, y, vsg::BUTTON_MASK_1));
        return;
    }

    if (!_multiple)
        events.push_back(vsg::ButtonReleaseEvent::create(this, time, x, y, vsg::BUTTON_MASK_1, 1));
    _contacts.erase(contact);
    _start.reset();
    if (_contacts.empty()) _multiple = false;
}
