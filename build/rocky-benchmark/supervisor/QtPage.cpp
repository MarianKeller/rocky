// A deliberately opaque bench page. It exercises the Qt boundary without implementing the cockpit GUI.
#include "OverlayTransport.h"

#include <QtGui/QFontDatabase>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>

namespace
{
    //! Paint once into the staging lease. The supervisor caches this immutable page in its private pool.
    void drawPage(rocky_panel::OverlayPixels surface, const QString& fontPath)
    {
        const auto id = QFontDatabase::addApplicationFont(fontPath);
        const auto families = QFontDatabase::applicationFontFamilies(id);
        if (id < 0 || families.isEmpty()) throw std::runtime_error("Cannot load the Qt bench font");

        QImage page(reinterpret_cast<uchar*>(surface.row), surface.width, surface.height, surface.pitch * 4,
                    QImage::Format_ARGB32_Premultiplied);
        page.fill(QColor(21, 43, 61));
        QPainter painter(&page);
        if (!painter.isActive()) throw std::runtime_error("Cannot paint the Qt bench page");
        QFont font(families.front());
        font.setPixelSize(62);
        painter.setFont(font);
        painter.setPen(Qt::white);
        painter.drawText(QRect(0, 831, 1200, 100), Qt::AlignCenter, QStringLiteral("Qt 6 display test"));
        font.setPixelSize(34);
        painter.setFont(font);
        painter.setPen(QColor(201, 220, 231));
        painter.drawText(QRect(0, 953, 1200, 76), Qt::AlignCenter, QStringLiteral("Full-screen simulated dialog"));
        // The entire page extends beneath both protected masks, including this witness line.
        painter.fillRect(QRect(598, 0, 4, 385), QColor(69, 196, 209));
    }
}

//! Use a private, offscreen Qt process. The event loop never owns the DRM descriptor or another role's socket.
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
        int fd = -1;
        const auto offer = receive(socket.fd, &fd);
        const Descriptor memory{fd};
        const Staging staging{offer, memory.fd, Role::Gui};
        drawPage(staging.image, qEnvironmentVariable("ROCKY_B612_FONT"));

        Message ready;
        ready.kind = Kind::Ready;
        ready.role = Role::Gui;
        std::optional<uint32_t> previous;
        for (;;)
        {
            app.processEvents();
            if (toggleRequested(toggle.fd)) ready.flags ^= pageVisible;
            ready.timeUs = nowUs();
            publish(socket.fd, ready, previous);
        }
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "Qt bench page: %s\n", error.what());
        return 1;
    }
}
