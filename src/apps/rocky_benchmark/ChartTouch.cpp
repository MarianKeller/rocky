#include "ChartTouch.h"
#include <vsg/ui/PointerEvent.h>
#include <iterator>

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
                if (auto* chart = dynamic_cast<ChartTouch*>(window.get()))
                    chart->pollTouch(getEvents());
            return true;
        }
    };
}

/// Sample contact events as late as possible before dispatch.
vsg::ref_ptr<vsg::Viewer> makeChartViewer()
{
    return ChartViewer::create();
}

/// Retire the emulated button on device removal or a cancelled contact sequence.
void ChartTouch::cancelTouch(vsg::Window* window, vsg::UIEvents& events)
{
    if (!_contacts.empty() && !_multiple)
    {
        const auto now = vsg::clock::now();
        events.push_back(vsg::MoveEvent::create(window, now, -1, -1, vsg::BUTTON_MASK_1));
        events.push_back(vsg::ButtonReleaseEvent::create(window, now, -1, -1, vsg::BUTTON_MASK_1, 1));
    }
    _contacts.clear();
    _start.reset();
    _pinch.reset();
    _multiple = false;
    _suppressTap = true;
}

/// Forward one finger through the existing pointer controls. A second contact cancels the tap and starts a pinch.
void ChartTouch::touch(vsg::Window* window, vsg::UIEvents& events, Phase type, uint32_t id,
    std::optional<Point> position)
{
    auto contact = _contacts.find(id);
    if (type == Phase::Begin)
    {
        if (contact != _contacts.end() || _contacts.size() >= 16 || !position) return;
    }
    else if (contact == _contacts.end()) return;
    const auto point = position ? *position : contact->second;
    const auto time = vsg::clock::now();
    const auto x = static_cast<int32_t>(point.x), y = static_cast<int32_t>(point.y);
    const auto pair = [&]() -> Pair { return {_contacts.begin()->second, std::next(_contacts.begin())->second}; };
    if (type == Phase::Begin)
    {
        _contacts.emplace(id, point);
        if (_contacts.size() == 1 && !_multiple)
        {
            events.push_back(vsg::MoveEvent::create(window, time, x, y, vsg::BUTTON_MASK_OFF));
            events.push_back(vsg::ButtonPressEvent::create(window, time, x, y, vsg::BUTTON_MASK_OFF, 1));
        }
        else
        {
            if (!_multiple)
            {
                events.push_back(vsg::MoveEvent::create(window, time, -1, -1, vsg::BUTTON_MASK_1));
                events.push_back(vsg::ButtonReleaseEvent::create(window, time, -1, -1, vsg::BUTTON_MASK_1, 1));
                _multiple = _suppressTap = true;
                _start = pair();
            }
            else
                _start.reset(); // Extra contacts invalidate the gesture until all fingers lift.
        }
        return;
    }

    if (type == Phase::Update)
    {
        if (_start && _contacts.size() == 2)
        {
            if (!_pinch) _pinch = Pinch{*_start, pair(), pair()};
            contact->second = point;
            _pinch->current = pair();
        }
        else if (!_multiple)
        {
            contact->second = point;
            events.push_back(vsg::MoveEvent::create(window, time, x, y, vsg::BUTTON_MASK_1));
        }
        return;
    }

    if (!_multiple)
        events.push_back(vsg::ButtonReleaseEvent::create(window, time, x, y, vsg::BUTTON_MASK_1, 1));
    _contacts.erase(contact);
    _start.reset();
    if (_contacts.empty()) _multiple = false;
}
