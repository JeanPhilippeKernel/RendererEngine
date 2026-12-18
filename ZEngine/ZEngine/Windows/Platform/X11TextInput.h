#pragma once

struct GLFWwindow;

namespace ZEngine::UI
{
    struct ZUIContext;
}

namespace ZEngine::Windows
{
    void InstallX11TextInput();
    void UpdateX11TextInput(GLFWwindow* window, UI::ZUIContext* context);
} // namespace ZEngine::Windows
