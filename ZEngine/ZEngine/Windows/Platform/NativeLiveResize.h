#pragma once

namespace ZEngine::Windows
{
    using LiveResizeCallback = void (*)(void* context);

#if defined(__APPLE__) || defined(_WIN32)
    void SetNativeLiveResizeCallback(void* window, LiveResizeCallback callback, void* context);
#endif
} // namespace ZEngine::Windows
