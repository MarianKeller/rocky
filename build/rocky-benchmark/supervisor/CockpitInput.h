#pragma once

#include "Cockpit.h"
#include "PanelTouch.h"
#include <array>

namespace rocky_panel
{
    /// Dispatch only taps that started on an acknowledged Qt control, independently of chart input.
    class CockpitInput
    {
    public:
        /// Change the hit area only after scanout confirms that the new controls were visible.
        void cover(const QRect& rect) { _rect = rect; }

        /// Cancel interrupted, multiple and overlong contacts until all fingers lift.
        CockpitRelease poll(Cockpit& ui, bool blocked, uint64_t now)
        {
            CockpitRelease result;
            if (blocked || (_contacts && now - _down > 3000000)) result.redraw = ui.cancel();
            _touch.poll(1200, 1920, [&](const PanelTouch::Contact& contact)
            {
                using Type = PanelTouch::Type;
                const auto id = contact.slot;
                if (contact.type == Type::Cancel || id >= _held.size())
                {
                    result.redraw |= ui.cancel();
                    _held.fill(false);
                    _contacts = 0;
                    blocked = true;
                    return;
                }
                const QPoint point(contact.x, contact.y);
                if (contact.type == Type::Down)
                {
                    if (_held[id] || !_rect.contains(point)) return;
                    _held[id] = true;
                    if (++_contacts > 1 || blocked || result.action)
                    {
                        result.redraw |= ui.cancel();
                        return;
                    }
                    _down = now;
                    _owner = id;
                    _point = point;
                    result.redraw |= ui.press(point);
                }
                else if (!_held[id]) return;
                else if (contact.type == Type::Up)
                {
                    _held[id] = false;
                    if (--_contacts) return;
                    if (blocked || id != _owner) result.redraw |= ui.cancel();
                    else
                    {
                        const auto release = ui.release(_point);
                        result.redraw |= release.redraw;
                        if (release.action) result.action = release.action;
                        blocked = true;
                    }
                }
                else if (_owner == id)
                {
                    _point = point;
                    result.redraw |= ui.move(point);
                }
            });
            return result;
        }

    private:
        PanelTouch _touch;
        QRect _rect;
        QPoint _point;
        std::array<bool, 16> _held{};
        unsigned _contacts = 0;
        uint32_t _owner = 0;
        uint64_t _down = 0;
    };
}
