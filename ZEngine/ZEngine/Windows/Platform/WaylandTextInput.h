#pragma once

struct GLFWwindow;

namespace ZEngine::UI
{
    struct ZUIContext;
}

namespace ZEngine::Windows
{
    void UpdateWaylandTextInput(GLFWwindow* window, UI::ZUIContext* context);
    void ShutdownWaylandTextInput();
} // namespace ZEngine::Windows
