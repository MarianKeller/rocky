// Qt 6 offscreen cockpit for the dedicated portrait bench. The display supervisor owns scanout.
#include "OverlayTransport.h"
#include "CockpitInput.h"
#include "CockpitLink.h"

#include <QtGui/QFontDatabase>
#include <QtGui/QGuiApplication>

#include <cmath>

namespace
{
    using namespace rocky_panel;

    //! Validate the local snapshot before decoding any replay or chart data on the Qt thread.
    bool decode(const CockpitSnapshot& input, CockpitState& state)
    {
        if (input.paused > 1 || !std::isfinite(input.zoom) || input.zoom < 0.03 || input.zoom > 12.51 ||
            input.available >= (1u << std::size(layerNames)) || (input.enabled & ~input.available) ||
            input.replay[sizeof(input.replay) - 1] || input.title[sizeof(input.title) - 1]) return false;
        state.connected = true;
        state.paused = input.paused;
        state.zoom = input.zoom;
        state.availableLayers = input.available;
        state.enabledLayers = input.enabled;
        state.replayName = QString::fromUtf8(input.replay);
        state.selectedTitle = QString::fromUtf8(input.title);
        state.selectedDetails.clear();
        for (const auto& line : input.details)
        {
            if (line[sizeof(line) - 1]) return false;
            if (line[0]) state.selectedDetails.push_back(QString::fromUtf8(line));
        }
        return true;
    }

    //! Exchange state without coupling the GUI frame clock to scene progress or startup.
    bool refresh(CockpitLink& link, Cockpit& ui, CockpitState& state, bool sceneVisible)
    {
        const auto now = cockpitUs();
        if (link.connectPeer(now))
        {
            CockpitSnapshot input;
            for (int i = 0; i < 4 && link.read(input); ++i)
                if (!decode(input, state)) link.disconnect();
            CockpitRequest pulse;
            if (link.due(now)) link.write(pulse);
            if (link.live(cockpitUs()) && sceneVisible) return ui.setState(state);
        }
        state = {};
        return ui.setState(state);
    }

    //! Repaint on changes only. A matching KMS acknowledgement releases the single CPU staging lease.
    void run(QGuiApplication& app, int socket, int toggle, Cockpit& ui, CockpitInput& input, QImage& page)
    {
        CockpitLink link(false);
        CockpitState state;
        Message ready;
        ready.kind = Kind::Ready;
        ready.role = Role::Gui;
        std::optional<uint32_t> previous;
        bool dirty = true, takeover = true, sceneVisible = false;
        uint64_t last = 0;
        const bool trace = std::getenv("ROCKY_COCKPIT_TRACE") != nullptr;
        for (;;)
        {
            app.processEvents();
            const auto begin = nowUs();
            constexpr auto limit = std::chrono::duration_cast<std::chrono::microseconds>(PanelTouch::interruption);
            const bool interrupted = !last || begin - last > static_cast<uint64_t>(limit.count());
            last = begin;
            dirty |= refresh(link, ui, state, sceneVisible);
            const bool togglePage = rocky_overlay::toggleRequested(toggle);
            if (takeover || interrupted) dirty |= ui.dismiss();
            else if (togglePage) dirty |= ui.toggleMap();
            const auto release = input.poll(ui, takeover || interrupted || togglePage, begin);
            dirty |= release.redraw;
            if (dirty) ui.paint(page);

            ready.flags = pageVisible | (dirty ? pageDirty : 0u);
            ready.timeUs = nowUs();
            const auto receipt = rocky_overlay::publish(socket, ready, previous);
            takeover = (receipt.flags & activeAlert) != 0;
            sceneVisible = (receipt.flags & sceneWithdrawn) == 0;
            const bool hidden = receipt.kind == Kind::Hidden;
            if (!hidden) input.cover(ui.captureRect(), receipt.timeUs);
            if (trace && dirty && !hidden)
            {
                std::fprintf(stderr, "Qt draw seq=%llu width=%d connected=%d paused=%d layers=%u selected=%d "
                    "action=%u draw_us=%llu latch_us=%llu vblank_us=%llu\n",
                    static_cast<unsigned long long>(ready.sequence), ui.captureRect().width(),
                    int(state.connected), int(state.paused), state.enabledLayers, int(!state.selectedTitle.isEmpty()),
                    release.action ? 1u + uint32_t(*release.action) : 0u,
                    static_cast<unsigned long long>(ready.timeUs - begin),
                    static_cast<unsigned long long>(receipt.timeUs - begin),
                    static_cast<unsigned long long>(receipt.timeUs));
            }
            dirty = hidden;
            // Do not execute a release that coincided with preemption, stalled scanout or session loss.
            if (release.action && sceneVisible && !takeover && !hidden && state.connected && nowUs() - begin < 100000)
            {
                CockpitRequest command;
                command.command = 1u + uint32_t(*release.action);
                link.write(command);
            }
        }
    }
}

//! Keep Qt offscreen. Dispatch only contacts starting in the acknowledged cockpit region.
int main(int argc, char** argv)
{
    using namespace rocky_overlay;
    using namespace rocky_panel;
    try
    {
        sigset_t mask{};
        sigemptyset(&mask);
        sigaddset(&mask, SIGUSR1);
        if (sigprocmask(SIG_BLOCK, &mask, nullptr)) throw std::runtime_error("Cannot block page signal");
        const Descriptor toggle{signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK)};
        if (toggle.fd < 0) throw std::runtime_error("Cannot monitor page signal");
        const Descriptor socket{overlaySocket()};
        QGuiApplication app(argc, argv);
        const auto id = QFontDatabase::addApplicationFont(qEnvironmentVariable("ROCKY_B612_FONT"));
        const auto families = QFontDatabase::applicationFontFamilies(id);
        if (id < 0 || families.isEmpty()) throw std::runtime_error("Cannot load the cockpit font");
        Cockpit ui(families.front());
        CockpitInput input;
        int fd = -1;
        const auto offer = receive(socket.fd, &fd);
        const Descriptor memory{fd};
        const Staging staging{offer, memory.fd, Role::Gui};
        const auto& pixels = staging.image;
        QImage page(reinterpret_cast<uchar*>(pixels.row), pixels.width, pixels.height, pixels.pitch * 4,
            QImage::Format_ARGB32_Premultiplied);
        // Prime text layout and the expanded sheet while the staging buffer is still private. Otherwise the first
        // open can exceed the input interruption limit and dismiss itself on the next poll. The mandatory first
        // paint in run() clears the sheet and draws only the closed target before publishing a ready message.
        ui.toggleMap();
        ui.paint(page);
        ui.dismiss();
        run(app, socket.fd, toggle.fd, ui, input, page);
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "Qt cockpit: %s\n", error.what());
        return 1;
    }
}
