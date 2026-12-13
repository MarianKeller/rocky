// Interactive host bench surface, separate from Rocky and the protected display producers.
#pragma once

#include "CockpitAction.h"
#include "Protocol.h"

#include <QtCore/QPoint>
#include <QtCore/QRect>
#include <QtCore/QStringList>
#include <QtGui/QFont>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtGui/QPen>
#include <QtGui/QPolygon>
#include <QtGui/QTextLayout>

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace rocky_panel
{
    //! Effective state from Rocky's bench control channel. Layer masks use the action declaration order.
    struct CockpitState
    {
        QString replayName, selectedTitle;
        QStringList selectedDetails;
        double zoom = 1.0;
        uint32_t enabledLayers = 0, availableLayers = 0;
        bool paused = false, connected = false;
    };

    //! Redraw after a completed or canceled press. Only a valid release may issue a scene command.
    struct CockpitRelease
    {
        bool redraw = false;
        std::optional<CockpitAction> action;
    };

    //! QPainter controls for native portrait scanout. Call from the Qt producer's event thread.
    class Cockpit
    {
    public:
        //! Bind the pinned B612 Regular family loaded by the Qt producer.
        explicit Cockpit(const QString& fontFamily) : body(fontFamily) { }

        //! Consume the menu and its gaps. The chart and glide inset lie below both capture rectangles.
        QRect captureRect() const
        {
            return page == Page::Closed ? QRect(930, 288, 246, 246) : QRect(12, sheetTop, 1176, sheetEnd - sheetTop);
        }

        //! Update from the scene's acknowledged state. Abort controls whose meaning changed mid-press.
        bool setState(const CockpitState& next)
        {
            const bool linkChanged = next.connected != state.connected;
            const bool filterChanged = filtered(next) != filtered(state);
            const bool layersChanged = next.availableLayers != state.availableLayers ||
                next.enabledLayers != state.enabledLayers;
            const bool selectionChanged = next.selectedTitle != state.selectedTitle ||
                next.selectedDetails != state.selectedDetails;
            const bool replayChanged = next.paused != state.paused || next.replayName != state.replayName;
            bool redraw = linkChanged || filterChanged || (next.connected && next.paused != state.paused);
            switch (page)
            {
            case Page::Closed: break;
            case Page::Map: redraw |= replayChanged || selectionChanged; break;
            case Page::Layers: redraw |= layersChanged; break;
            case Page::Inspect: redraw |= selectionChanged; break;
            case Page::Status: redraw |= replayChanged || next.zoom != state.zoom; break;
            }
            const auto bit = layerBit(pressed);
            const bool layerChanged = bit && (((state.enabledLayers ^ next.enabledLayers) |
                (state.availableLayers ^ next.availableLayers)) & bit);
            const bool changedMeaning = (pressed == Key::Replay && replayChanged) ||
                ((pressed == Key::Inspect || pressed == Key::Clear) && selectionChanged) || layerChanged;
            state = next;
            if (pressed != Key::None && (changedMeaning || !enabled(pressed))) redraw |= cancel();
            return redraw;
        }

        //! Bind one press to its original key. A second press withdraws the first.
        bool press(QPoint point)
        {
            if (pressed != Key::None) return cancel();
            const auto key = keyAt(point);
            if (!enabled(key)) return false;
            pressed = key;
            return true;
        }

        //! Cancel as soon as the contact leaves its key. Moving back cannot rearm it.
        bool move(QPoint point)
        {
            return pressed != Key::None && keyAt(point) != pressed && cancel();
        }

        //! Invoke only the original key on matching release. No action may take over another key's press.
        CockpitRelease release(QPoint point)
        {
            const auto key = pressed;
            CockpitRelease result{cancel(), {}};
            if (key == Key::None || keyAt(point) != key || !enabled(key)) return result;
            switch (key)
            {
            case Key::Open:
            case Key::Back: page = Page::Map; break;
            case Key::Close: page = Page::Closed; break;
            case Key::Layers: page = Page::Layers; break;
            case Key::Inspect: page = Page::Inspect; break;
            case Key::Status: page = Page::Status; break;
            case Key::Clear: result.action = CockpitAction::ClearSelection; break;
            case Key::ZoomIn: result.action = CockpitAction::ZoomIn; break;
            case Key::ZoomOut: result.action = CockpitAction::ZoomOut; break;
            case Key::Recenter: result.action = CockpitAction::Recenter; break;
            case Key::Replay: result.action = CockpitAction::ToggleReplay; break;
            case Key::Airspaces: result.action = CockpitAction::ToggleAirspaces; break;
            case Key::Aerodromes: result.action = CockpitAction::ToggleAerodromes; break;
            case Key::Heliports: result.action = CockpitAction::ToggleHeliports; break;
            case Key::Reporting: result.action = CockpitAction::ToggleReportingPoints; break;
            case Key::Obstacles: result.action = CockpitAction::ToggleObstacles; break;
            case Key::Navaids: result.action = CockpitAction::ToggleNavaids; break;
            case Key::None: break;
            }
            return result;
        }

        //! Drop an in-progress press after interruption or loss of the input device.
        bool cancel()
        {
            const bool redraw = pressed != Key::None;
            pressed = Key::None;
            return redraw;
        }

        //! Toggle the map sheet for the bench's scripted input.
        bool toggleMap()
        {
            cancel();
            page = page == Page::Closed ? Page::Map : Page::Closed;
            return true;
        }

        //! Restore the minimal control after host preemption.
        bool dismiss()
        {
            if (page == Page::Closed) return cancel();
            page = Page::Closed;
            cancel();
            return true;
        }

        //! Paint only while the producer holds its staging lease. Clear unused pixels to transparent.
        void paint(QImage& image) const
        {
            if (image.size() != QSize(1200, 1920) || image.format() != QImage::Format_ARGB32_Premultiplied)
                throw std::runtime_error("Invalid Qt cockpit surface");
            // Staging is zeroed on allocation. Clear the sheet before painting the smaller, closed target.
            if (page == Page::Closed)
                for (uint32_t y = sheetTop; y < sheetEnd; ++y) std::memset(image.scanLine(y), 0, image.width() * 4);
            QPainter painter(&image);
            if (!painter.isActive()) throw std::runtime_error("Cannot paint the Qt cockpit surface");
            if (page == Page::Closed)
            {
                drawClosed(painter);
                return;
            }

            border(painter, captureRect(), panel());
            drawText(painter, {48, 300, 722, 84}, title(), 64, Qt::white);
            drawCaptions(painter, {772, 291, 388, 96}, captions(), Qt::AlignRight | Qt::AlignVCenter);

            if (page == Page::Status) drawStatus(painter);
            if (page == Page::Inspect) drawSelection(painter);
            for (unsigned index = 0; index < keys().size(); ++index)
            {
                const auto key = keys()[index];
                if (key != Key::None) drawKey(painter, cell(index), key);
            }
        }

    private:
        enum class Page { Closed, Map, Layers, Inspect, Status };
        enum class Key
        {
            None, Open, Close, Back, Layers, Inspect, Status, Clear, ZoomIn, ZoomOut, Recenter, Replay,
            Airspaces, Aerodromes, Heliports, Reporting, Obstacles, Navaids
        };

        //! Report chart filtering of any available layer.
        static bool filtered(const CockpitState& snapshot)
        {
            return snapshot.connected && (snapshot.availableLayers & ~snapshot.enabledLayers) != 0;
        }

        //! Cell layout uses DS1's 246 px targets and 56 px gaps at the nominal pitch.
        static QRect cell(unsigned index)
        {
            return {24 + int(index % 4) * 302, 392 + int(index / 4) * 302, 246, 246};
        }

        //! Stable key order keeps Close and Map in their usual positions when changing sheets.
        const std::array<Key, 8>& keys() const
        {
            static const std::array<Key, 8> map{Key::ZoomIn, Key::ZoomOut, Key::Recenter, Key::Close,
                Key::Layers, Key::Replay, Key::Status, Key::Inspect};
            static const std::array<Key, 8> layers{Key::Airspaces, Key::Aerodromes, Key::Heliports, Key::Close,
                Key::Reporting, Key::Obstacles, Key::Navaids, Key::Back};
            static const std::array<Key, 8> inspect{Key::None, Key::None, Key::None, Key::Close,
                Key::Clear, Key::None, Key::None, Key::Back};
            static const std::array<Key, 8> status{Key::None, Key::None, Key::None, Key::Close,
                Key::None, Key::None, Key::None, Key::Back};
            switch (page)
            {
            case Page::Layers: return layers;
            case Page::Inspect: return inspect;
            case Page::Status: return status;
            default: return map;
            }
        }

        //! Match a native pixel to one half-open Qt rectangle, leaving gaps inactive.
        Key keyAt(QPoint point) const
        {
            if (page == Page::Closed) return captureRect().contains(point) ? Key::Open : Key::None;
            for (unsigned index = 0; index < keys().size(); ++index)
                if (cell(index).contains(point)) return keys()[index];
            return Key::None;
        }

        //! Translate a layer control to the shared six-bit state masks.
        static uint32_t layerBit(Key key)
        {
            if (key < Key::Airspaces || key > Key::Navaids) return 0;
            return 1u << (int(key) - int(Key::Airspaces));
        }

        //! Navigation within Qt stays available while a scene command is disconnected.
        bool enabled(Key key) const
        {
            switch (key)
            {
            case Key::None: return false;
            case Key::ZoomIn:
            case Key::ZoomOut:
            case Key::Recenter:
            case Key::Replay: return state.connected;
            case Key::Inspect:
            case Key::Clear: return state.connected && !state.selectedTitle.isEmpty();
            default:
                const auto bit = layerBit(key);
                return bit == 0 || (state.connected && (state.availableLayers & bit) != 0);
            }
        }

        //! DS1 dark instrument panel.
        static QColor panel() { return QColor(0x10, 0x1a, 0x24); }

        //! DS1 flat panel rule.
        static QColor rule() { return QColor(0x44, 0x54, 0x62); }

        //! DS1 secondary ink on an opaque dark background.
        static QColor caption() { return QColor(0xc6, 0xd3, 0xdd); }

        //! DS1 active control on a dark background.
        static QColor active() { return QColor(0x84, 0xd9, 0xff); }

        //! Keep every nontransparent shape within the validated geometry.
        static void border(QPainter& painter, QRect rect, const QColor& background, const QColor& edge = rule())
        {
            painter.fillRect(rect, edge);
            painter.fillRect(rect.adjusted(2, 2, -2, -2), background);
        }

        //! Draw a fixed-size B612 label. Clip a long field to its own region.
        void drawText(QPainter& painter, QRect box, const QString& value, int pixels,
            const QColor& ink, int align = Qt::AlignLeft | Qt::AlignVCenter) const
        {
            QFont font(body);
            font.setPixelSize(pixels);
            painter.setFont(font);
            painter.setPen(ink);
            painter.drawText(box, align | Qt::TextSingleLine, value);
        }

        //! Wrap an inspection field to fit its reserved rows without shrinking the glyphs.
        void drawWrapped(QPainter& painter, QRect box, const QString& value, int pixels, const QColor& ink) const
        {
            QFont font(body);
            font.setPixelSize(pixels);
            QTextLayout layout(value.simplified(), font);
            QTextOption option;
            option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            layout.setTextOption(option);
            layout.beginLayout();
            qreal height = 0;
            for (;;)
            {
                auto line = layout.createLine();
                if (!line.isValid()) break;
                line.setLineWidth(box.width());
                line.setPosition(QPointF(0, height));
                const auto next = height + line.height();
                if (next > box.height()) break;
                height = next;
            }
            layout.endLayout();
            painter.save();
            painter.setClipRect(box, Qt::IntersectClip);
            painter.setPen(ink);
            layout.draw(&painter, box.topLeft());
            painter.restore();
        }

        //! Identify the current sheet independently of chart rendering.
        QString title() const
        {
            switch (page)
            {
            case Page::Layers: return QStringLiteral("Chart layers");
            case Page::Inspect: return QStringLiteral("Chart selection");
            case Page::Status: return QStringLiteral("Replay status");
            default: return QStringLiteral("Map");
            }
        }

        //! Keep a paused replay and filtered chart visible with the sheet open or closed.
        QStringList captions() const
        {
            if (!state.connected) return {QStringLiteral("No scene")};
            QStringList result;
            if (filtered(state)) result << QStringLiteral("Filtered");
            if (state.paused) result << QStringLiteral("Paused");
            return result;
        }

        //! Lay out connection conditions without squeezing either label when they occur together.
        void drawCaptions(QPainter& painter, QRect box, const QStringList& values, int align) const
        {
            if (values.empty()) return;
            const auto height = box.height() / int(values.size());
            for (const auto& value : values)
            {
                drawText(painter, {box.x(), box.y(), box.width(), height}, value, 46, caption(), align);
                box.translate(0, height);
            }
        }

        //! Draw the minimal command, leaving only one native-pixel capture rectangle above the chart.
        void drawClosed(QPainter& painter) const
        {
            const auto target = captureRect();
            const auto status = captions();
            const auto height = 108 + int(status.size()) * 48;
            const QRect face(target.x(), target.y() + (target.height() - height) / 2, target.width(), height);
            const auto down = pressed == Key::Open;
            border(painter, face, down ? QColor(0x22, 0x36, 0x45) : panel(), down ? active() : rule());
            drawText(painter, {face.x() + 22, face.y() + 6, 150, 86}, QStringLiteral("Map"), 64, Qt::white);
            const auto glyph = face.x() + 185;
            for (int row = 0; row < 3; ++row)
                painter.fillRect(glyph, face.y() + 28 + row * 14, 36, 4, down ? active() : caption());
            drawCaptions(painter, {face.x() + 20, face.y() + 88, 206, height - 108},
                status, Qt::AlignLeft | Qt::AlignVCenter);
        }

        //! Return the visible action or layer identity. Use dedicated two-line placement for reporting points.
        static QString label(Key key)
        {
            switch (key)
            {
            case Key::ZoomIn: return QStringLiteral("Zoom in");
            case Key::ZoomOut: return QStringLiteral("Zoom out");
            case Key::Recenter: return QStringLiteral("Recenter");
            case Key::Layers: return QStringLiteral("Layers");
            case Key::Replay: return QStringLiteral("Replay");
            case Key::Inspect: return QStringLiteral("Inspect");
            case Key::Status: return QStringLiteral("Status");
            case Key::Close: return QStringLiteral("Close");
            case Key::Clear: return QStringLiteral("Clear");
            case Key::Back: return QStringLiteral("Map");
            case Key::Airspaces: return QStringLiteral("Airspaces");
            case Key::Aerodromes: return QStringLiteral("Airfields");
            case Key::Heliports: return QStringLiteral("Heliports");
            case Key::Reporting: return QStringLiteral("Reporting");
            case Key::Obstacles: return QStringLiteral("Obstacles");
            case Key::Navaids: return QStringLiteral("Navaids");
            default: return {};
            }
        }

        //! Draw functional command symbols, with a matching text label below each symbol.
        void drawGlyph(QPainter& painter, QPoint center, Key key, const QColor& ink) const
        {
            painter.save();
            painter.translate(center);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(QPen(ink, 4));
            switch (key)
            {
            case Key::ZoomIn:
            case Key::ZoomOut:
                painter.drawLine(-22, 0, 22, 0);
                if (key == Key::ZoomIn) painter.drawLine(0, -22, 0, 22);
                break;
            case Key::Recenter:
                painter.drawEllipse(QPoint(0, 0), 19, 19);
                painter.drawLine(-26, 0, -12, 0);
                painter.drawLine(12, 0, 26, 0);
                painter.drawLine(0, -26, 0, -12);
                painter.drawLine(0, 12, 0, 26);
                painter.fillRect(-3, -3, 6, 6, ink);
                break;
            case Key::Close:
            case Key::Clear:
                painter.drawLine(-17, -17, 17, 17);
                painter.drawLine(-17, 17, 17, -17);
                break;
            case Key::Layers:
                painter.drawPolygon(QPolygon{{QPoint(0, -24), QPoint(25, -12), QPoint(0, 0), QPoint(-25, -12)}});
                painter.drawPolyline(QPolygon{{QPoint(-25, 0), QPoint(0, 12), QPoint(25, 0)}});
                painter.drawPolyline(QPolygon{{QPoint(-25, 12), QPoint(0, 24), QPoint(25, 12)}});
                break;
            case Key::Replay:
                if (state.paused)
                {
                    painter.setBrush(ink);
                    painter.drawPolygon(QPolygon{{QPoint(-15, -20), QPoint(22, 0), QPoint(-15, 20)}});
                }
                else
                {
                    painter.fillRect(-17, -20, 10, 40, ink);
                    painter.fillRect(7, -20, 10, 40, ink);
                }
                break;
            case Key::Status:
                painter.drawEllipse(QPoint(0, 0), 23, 23);
                painter.fillRect(-3, -14, 6, 6, ink);
                painter.drawLine(0, -2, 0, 13);
                break;
            case Key::Inspect:
                painter.drawEllipse(QPoint(-6, -6), 16, 16);
                painter.drawLine(6, 6, 23, 23);
                break;
            case Key::Back:
                painter.drawPolyline(QPolygon{{QPoint(-2, -18), QPoint(-21, 0), QPoint(-2, 18)}});
                painter.drawLine(-21, 0, 24, 0);
                break;
            default: break;
            }
            painter.restore();
        }

        //! Use stable feedback for the pressed key and the layer state acknowledged by Rocky.
        void drawKey(QPainter& painter, QRect rect, Key key) const
        {
            const bool down = key == pressed;
            const bool canAct = enabled(key);
            const auto textInk = canAct ? QColor(Qt::white) : caption();
            const auto bit = layerBit(key);
            const bool on = canAct && (bit & state.enabledLayers);
            if (down) painter.fillRect(rect.adjusted(6, 4, -6, -8), QColor(0x22, 0x36, 0x45));
            painter.fillRect(rect.x() + 12, rect.bottom() - 13, rect.width() - 24, down || on ? 4 : 2,
                down || on ? active() : rule());

            if (bit)
            {
                drawText(painter, {rect.x(), rect.y() + 41, rect.width(), 62}, label(key), 52, textInk, Qt::AlignCenter);
                if (key == Key::Reporting)
                    drawText(painter, {rect.x(), rect.y() + 96, rect.width(), 62}, QStringLiteral("points"),
                        52, textInk, Qt::AlignCenter);
                const auto detail = !canAct ? QStringLiteral("No data") : on ? QStringLiteral("On") :
                    QStringLiteral("Off");
                drawText(painter, {rect.x(), rect.y() + 157, rect.width(), 64}, detail, 46,
                    on ? active() : caption(), Qt::AlignCenter);
                return;
            }
            drawGlyph(painter, {rect.center().x(), rect.y() + 59}, key, down ? active() : textInk);
            drawText(painter, {rect.x(), rect.y() + 90, rect.width(), 68}, label(key), 52, textInk, Qt::AlignCenter);
            QString detail;
            if (key == Key::Replay)
                detail = !canAct ? QStringLiteral("No scene") : state.paused ? QStringLiteral("Resume") :
                    QStringLiteral("Pause");
            if (key == Key::Inspect && !canAct) detail = QStringLiteral("No item");
            if (key == Key::Clear) detail = QStringLiteral("Selection");
            if (!detail.isEmpty())
                drawText(painter, {rect.x(), rect.y() + 157, rect.width(), 64}, detail, 46, caption(), Qt::AlignCenter);
        }

        //! Present actual scene control state and identify the simulated workload.
        void drawStatus(QPainter& painter) const
        {
            drawText(painter, {48, 398, 838, 58}, QStringLiteral("Flight replay"), 48, caption());
            const auto name = state.connected && !state.replayName.isEmpty() ? state.replayName :
                QStringLiteral("Unavailable");
            drawWrapped(painter, {48, 470, 838, 128}, name, 56, Qt::white);
            if (state.connected)
            {
                drawText(painter, {48, 612, 368, 60}, state.paused ? QStringLiteral("Paused") :
                    QStringLiteral("Playing"), 50, Qt::white);
                const auto zoom = QStringLiteral("Chart zoom  %1\u00d7").arg(state.zoom, 0, 'g', 3);
                drawText(painter, {456, 612, 430, 60}, zoom, 50, Qt::white);
            }
            drawText(painter, {48, 764, 838, 62}, QStringLiteral("Simulated inputs"), 48, caption());
        }

        //! Display the selection already made by Rocky without drawing replacement map symbology.
        void drawSelection(QPainter& painter) const
        {
            const auto valid = state.connected && !state.selectedTitle.isEmpty();
            const auto selection = valid ? state.selectedTitle : QStringLiteral("No chart selection");
            drawWrapped(painter, {48, 398, 838, 120}, selection, 56, Qt::white);
            if (!valid) return;
            const auto detail = state.selectedDetails.mid(0, 3).join(QStringLiteral("   \u00b7   "));
            drawWrapped(painter, {48, 530, 838, 150}, detail, 44, caption());
        }

        QFont body;
        CockpitState state;
        Page page = Page::Closed;
        Key pressed = Key::None;
    };
}
