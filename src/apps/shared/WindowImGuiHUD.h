/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#pragma once

#include <rocky/vsg/Application.h>
#include <imgui.h>
#include <cfloat>
#include <functional>

// Application-owned ImGui HUD. The application must outlive this helper.
// Construct/destroy during setup/update or after run(), never during record traversal.
class WindowImGuiHUD
{
public:
    struct State : public vsg::Inherit<vsg::Object, State>
    {
        bool visible = false;
        bool interactive = false;
        ImVec2 mousePosition{ -FLT_MAX, -FLT_MAX };
        struct PointerEvent
        {
            ImVec2 position;
            bool down;
        };
        std::vector<PointerEvent> presses;
        float wheel = 0.0f;
    };

    using DrawFunction = std::function<void(ImGuiContext*, const ImVec2&)>;
    using NativeDrawFunction = std::function<void(vsg::RecordTraversal&, vsg::RenderPass&, vsg::Queue&, VkExtent2D)>;

    //! Attaches a final pass and pointer observer to one managed window with an optional TrueType UI font.
    //! The draw callback runs with this HUD's context current, inside an ImGui frame.
    WindowImGuiHUD(rocky::Application&, const rocky::Window&, DrawFunction, const vsg::Path& font = {});

    //! Detaches callbacks and waits for outstanding GPU work before releasing the HUD.
    ~WindowImGuiHUD();

    WindowImGuiHUD(const WindowImGuiHUD&) = delete;
    WindowImGuiHUD& operator=(const WindowImGuiHUD&) = delete;

    //! Returns the controls shared with the demo UI; change them only in the application's frame loop.
    vsg::ref_ptr<State> state() const { return _state; }

    //! Draws native art into the resolved window pass, immediately before the ImGui controls and overlays.
    void setNativeDraw(NativeDrawFunction);

private:
    class HUDNode;
    class MouseObserver;

    //! Restores final rendering order after a new view is appended during an update.
    void moveToEnd();

    //! Removes this installation; safe to call again after the window has been removed.
    void detach();

    rocky::Application& _app;
    rocky::Window _window;
    vsg::ref_ptr<State> _state;
    vsg::ref_ptr<HUDNode> _node;
    vsg::ref_ptr<MouseObserver> _events;
    rocky::CallbackSubscriptions _subscriptions;
};
