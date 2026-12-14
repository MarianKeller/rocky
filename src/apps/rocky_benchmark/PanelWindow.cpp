#include "ChartTouch.h"

#include <vsg/app/Window.h>
#include <vsg/vk/Instance.h>
#include <vsg/vk/Surface.h>
#include "PanelTouch.h"
#include <bitset>
#include <cstdlib>
#include <stdexcept>

namespace
{
    /// Fixed-size VSG surface. Only the independent supervisor may acquire or program DRM/KMS.
    class PanelWindow final : public vsg::Window, public ChartTouch
    {
    public:
        /// A missing input path explicitly selects view-only operation, e.g. for hardware CI.
        explicit PanelWindow(vsg::ref_ptr<vsg::WindowTraits> traits) :
            vsg::Window(traits), _touch(traits->width, traits->height)
        {
            _extent2D = {traits->width, traits->height};
        }

        /// Lifetime is controlled by the parent process, with no window-system close action.
        bool valid() const override { return true; }

        /// Require the layer's headless surface entry point, without falling back to a desktop window.
        const char* instanceExtensionSurfaceName() const override { return VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME; }

        /// Dispatch only the named touchscreen. Retry removal at a bounded rate and retire held gestures.
        void pollTouch(vsg::UIEvents& events) override
        {
            beginTouchFrame();
            using Input = rocky_panel::PanelTouch;
            _touch.poll([&](const Input::Contact& contact)
            {
                const auto id = contact.slot;
                if (contact.type == Input::Type::Cancel || id >= _held.size())
                {
                    _held.reset();
                    _blocked = false;
                    cancelTouch(this, events);
                    return;
                }
                const bool down = contact.type == Input::Type::Down;
                if (down)
                {
                    // Contacts are shared across the two independent readers. A cockpit press owns
                    // the sequence until every finger lifts, even if a chart finger arrived first.
                    if (_held[id] || (_cockpit && contact.y < int(_extent2D.height / 2)))
                    {
                        _blocked = true;
                        cancelTouch(this, events);
                    }
                    _held.set(id);
                }
                if (!_held[id]) return;
                if (contact.type == Input::Type::Up)
                {
                    if (!_blocked) touch(this, events, Phase::End, id, std::nullopt);
                    _held.reset(id);
                    if (_held.none()) _blocked = false;
                }
                else if (!_blocked)
                    touch(this, events, down ? Phase::Begin : Phase::Update, id, Point(contact.x, contact.y));
            });
        }

    private:
        /// Create a Vulkan surface whose swapchain images are exported by the supervised WSI layer.
        void _initSurface() override
        {
            auto instance = getOrCreateInstance();
            const auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
                vkGetInstanceProcAddr(instance->vk(), "vkCreateHeadlessSurfaceEXT"));
            VkHeadlessSurfaceCreateInfoEXT info{};
            info.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
            VkSurfaceKHR surface = VK_NULL_HANDLE;
            if (!create || create(instance->vk(), &info, nullptr, &surface) != VK_SUCCESS)
                throw std::runtime_error("Cannot create the supervised Vulkan headless surface");
            _surface = vsg::Surface::create(surface, instance.get());
        }

        rocky_panel::PanelTouch _touch;
        std::bitset<16> _held;
        bool _blocked = false;
        const bool _cockpit = std::getenv("ROCKY_COCKPIT_SESSION") != nullptr;
    };
}

/// Preserve the display manager's normal view and device setup with a fixed, headless VSG window.
vsg::ref_ptr<vsg::Window> makePanelWindow(vsg::ref_ptr<vsg::WindowTraits> traits)
{
    return vsg::ref_ptr<PanelWindow>(new PanelWindow(traits));
}
