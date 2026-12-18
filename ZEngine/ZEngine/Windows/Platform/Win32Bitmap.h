#pragma once
#include <cstdint>

struct GLFWwindow;

namespace ZEngine::Windows
{
    [[nodiscard]] void* GetWin32BitmapWindow(GLFWwindow* window);

    // Runs on the presentation worker. The UI owner keeps the window alive
    // until that worker retires.
    [[nodiscard]] bool  PresentWin32Bitmap(void* window, const uint8_t* pixels, uint32_t width, uint32_t height);
} // namespace ZEngine::Windows
