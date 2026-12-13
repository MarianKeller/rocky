// The dummy X server routes input only. Physical pixels always come from the supervisor's KMS plane.
#pragma once

#include "Cockpit.h"
#include <xcb/xinput.h>
#include <cstdlib>
#include <memory>

namespace rocky_panel
{
    //! Own one input-only sibling above Rocky. The uncovered chart keeps its original XI2 input path.
    class CockpitInput
    {
    public:
        //! Bind to the launcher's X display, never to a desktop window manager or the DRM primary node.
        CockpitInput() : _connection(xcb_connect(nullptr, nullptr), &xcb_disconnect)
        {
            auto* x = _connection.get();
            if (xcb_connection_has_error(x)) throw std::runtime_error("Cannot connect to panel input");
            const auto* screen = xcb_setup_roots_iterator(xcb_get_setup(x)).data;
            if (!screen || screen->width_in_pixels != 1200 || screen->height_in_pixels != 1920)
                throw std::runtime_error("Panel input must use native 1200 x 1920 coordinates");
            const auto* ext = xcb_get_extension_data(x, &xcb_input_id);
            if (!ext || !ext->present) throw std::runtime_error("XInput extension missing");
            _opcode = ext->major_opcode;
            const auto query = xcb_input_xi_query_version(x, 2, 2);
            const auto version = std::unique_ptr<xcb_input_xi_query_version_reply_t, decltype(&std::free)>(
                xcb_input_xi_query_version_reply(x, query, nullptr), &std::free);
            if (!version || version->major_version != 2 || version->minor_version < 2)
                throw std::runtime_error("XI 2.2 touch input required");
            const uint32_t events = XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;
            check(xcb_change_window_attributes_checked(x, screen->root, XCB_CW_EVENT_MASK, &events));
            _window = xcb_generate_id(x);
            const uint32_t unmanaged = 1;
            check(xcb_create_window_checked(x, 0, _window, screen->root, 0, 0, 1, 1, 0,
                XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, XCB_CW_OVERRIDE_REDIRECT, &unmanaged));
            struct
            {
                xcb_input_event_mask_t header{XCB_INPUT_DEVICE_ALL_MASTER, 1};
                uint32_t bits = XCB_INPUT_XI_EVENT_MASK_TOUCH_BEGIN | XCB_INPUT_XI_EVENT_MASK_TOUCH_UPDATE |
                    XCB_INPUT_XI_EVENT_MASK_TOUCH_END | XCB_INPUT_XI_EVENT_MASK_BUTTON_PRESS |
                    XCB_INPUT_XI_EVENT_MASK_BUTTON_RELEASE | XCB_INPUT_XI_EVENT_MASK_MOTION;
            } selection;
            check(xcb_input_xi_select_events_checked(x, _window, 1, &selection.header));
        }

        //! Match input to the acknowledged page only. Reassert stacking when a new scene window maps.
        void cover(QRect rect)
        {
            if (_rect == rect && !_raise) return;
            auto* x = _connection.get();
            const uint32_t bounds[] = {uint32_t(rect.x()), uint32_t(rect.y()), uint32_t(rect.width()),
                uint32_t(rect.height()), XCB_STACK_MODE_ABOVE};
            xcb_configure_window(x, _window, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH |
                XCB_CONFIG_WINDOW_HEIGHT | XCB_CONFIG_WINDOW_STACK_MODE, bounds);
            if (_rect.isEmpty()) xcb_map_window(x, _window);
            xcb_flush(x);
            _rect = rect;
            _raise = false;
        }

        //! Bound work per refresh. Cancel interrupted, multiple and overlong contacts until all fingers lift.
        CockpitRelease poll(Cockpit& ui, bool blocked, uint64_t now)
        {
            auto* x = _connection.get();
            if (xcb_connection_has_error(x)) throw std::runtime_error("Lost panel input");
            CockpitRelease result;
            if (blocked || (_contacts && now - _down > 3000000)) result.redraw = ui.cancel();
            for (unsigned i = 0; i < 128; ++i)
            {
                const auto message = std::unique_ptr<xcb_generic_event_t, decltype(&std::free)>(
                    xcb_poll_for_event(x), &std::free);
                if (!message) break;
                const auto type = message->response_type & 0x7f;
                if (type == XCB_MAP_NOTIFY)
                {
                    if (reinterpret_cast<xcb_map_notify_event_t*>(message.get())->window != _window) _raise = true;
                    continue;
                }
                if (type != XCB_GE_GENERIC) continue;
                const auto& header = *reinterpret_cast<xcb_ge_generic_event_t*>(message.get());
                if (header.extension != _opcode) continue;
                const auto event = header.event_type;
                const bool touch = event >= XCB_INPUT_TOUCH_BEGIN && event <= XCB_INPUT_TOUCH_END;
                if (!touch && (event < XCB_INPUT_BUTTON_PRESS || event > XCB_INPUT_MOTION)) continue;
                // The XI2 pointer and touch records have the same fixed coordinates. Ignore touch-emulated clicks.
                const auto& e = *reinterpret_cast<xcb_input_button_press_event_t*>(message.get());
                if (!touch && ((e.flags & XCB_INPUT_POINTER_EVENT_FLAGS_POINTER_EMULATED) ||
                    (event != XCB_INPUT_MOTION && e.detail != 1))) continue;
                const QPoint point(e.root_x >> 16, e.root_y >> 16);
                const auto id = touch ? uint64_t(e.detail) : uint64_t(1) << 32;
                if (event == XCB_INPUT_TOUCH_BEGIN || event == XCB_INPUT_BUTTON_PRESS)
                {
                    if (++_contacts > 1 || blocked || result.action)
                    {
                        result.redraw |= ui.cancel();
                        continue;
                    }
                    _down = now;
                    _owner = id;
                    result.redraw |= ui.press(point);
                }
                else if (event == XCB_INPUT_TOUCH_END || event == XCB_INPUT_BUTTON_RELEASE)
                {
                    if (!_contacts || --_contacts) continue;
                    if (blocked || id != _owner) result.redraw |= ui.cancel();
                    else
                    {
                        const auto release = ui.release(point);
                        result.redraw |= release.redraw;
                        if (release.action) result.action = release.action;
                        blocked = true; // No second command on a page that has not reached scanout.
                    }
                }
                else if (_contacts && _owner == id) result.redraw |= ui.move(point);
            }
            return result;
        }

    private:
        //! Check X initialization synchronously before entering the frame loop.
        void check(xcb_void_cookie_t cookie)
        {
            if (auto* error = xcb_request_check(_connection.get(), cookie))
            {
                std::free(error);
                throw std::runtime_error("Cannot select cockpit input region");
            }
        }

        std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> _connection;
        xcb_window_t _window{};
        uint8_t _opcode{};
        QRect _rect;
        bool _raise = false;
        unsigned _contacts = 0;
        uint64_t _owner = 0, _down = 0;
    };
}
