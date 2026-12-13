// Independent producers for the instrument and simulated traffic planes.
#include "OverlayTransport.h"

namespace
{
    using namespace rocky_overlay;
    using namespace rocky_panel;

    //! Render on change and send a fresh receipt at display cadence. Await the receipt before any later write.
    void produce(int socket, int signalFd, Role role, const Staging& staging, const OverlayPaint& paint,
        bool active)
    {
        const auto start = nowUs();
        std::optional<OverlayReadings> previous;
        std::optional<bool> previousAlert;
        std::optional<uint32_t> previousVblank;
        Message ready;
        ready.kind = Kind::Ready;
        ready.role = role;
        for (;;)
        {
            if (toggleRequested(signalFd)) active = !active;
            ready.timeUs = nowUs();
            if (role == Role::Alert)
            {
                if (!previousAlert || *previousAlert != active) paint.alert(staging.image, active);
                previousAlert = active;
                ready.flags = active ? activeAlert : 0;
            }
            else
            {
                const auto readings = simulatedReadings((ready.timeUs - start) / 1e6);
                if (!previous || !(*previous == readings)) paint.instrument(staging.image, readings);
                previous = readings;
            }
            publish(socket, ready, previousVblank);
        }
    }
}

//! Run one separately launched overlay role. The inherited socket owns its dedicated staging session.
int main(int argc, char** argv)
{
    try
    {
        const auto mode = argc == 2 ? std::string_view{argv[1]} : std::string_view{};
        const auto* font = std::getenv("ROCKY_B612_FONT");
        if (!(mode == "instrument" || mode == "alert") || !font || !*font)
        {
            throw std::runtime_error("Set ROCKY_B612_FONT and run rocky_panel_overlay instrument or alert");
        }
        const auto role = mode == "alert" ? Role::Alert : Role::Instrument;
        sigset_t mask{};
        sigemptyset(&mask);
        if (role == Role::Alert) sigaddset(&mask, SIGUSR1);
        if (sigprocmask(SIG_BLOCK, &mask, nullptr) != 0)
        {
            throw std::system_error(errno, std::generic_category(), "block simulated alert signal");
        }
        const Descriptor alerts{role == Role::Alert ? signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK) : -1};
        if (role == Role::Alert && alerts.fd < 0)
        {
            throw std::system_error(errno, std::generic_category(), "open simulated alert descriptor");
        }
        const Descriptor socket{overlaySocket()};
        const OverlayPaint paint{font, role == Role::Alert};
        int fd = -1;
        const auto offer = receive(socket.fd, &fd);
        const Descriptor memfd{fd};
        const Staging staging{offer, memfd.fd, role};
        produce(socket.fd, alerts.fd, role, staging, paint, role == Role::Alert && (offer.flags & activeAlert));
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "CPU overlay: %s\n", error.what());
        return 1;
    }
}
