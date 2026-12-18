#pragma once
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <atomic>
#include <cstdint>

struct GLFWwindow;

namespace ZEngine::Windows
{
    // The worker prepares immutable Core Graphics images. The AppKit thread
    // publishes them to the window's layer and retires the native target.
    struct MacOSBitmap
    {
        MacOSBitmap() noexcept;
        ~MacOSBitmap();
        MacOSBitmap(const MacOSBitmap&)                  = delete;
        MacOSBitmap&       operator=(const MacOSBitmap&) = delete;

        [[nodiscard]] bool Initialize(GLFWwindow* window);
        [[nodiscard]] bool CanQueue() const;
        [[nodiscard]] bool Queue(const uint8_t* pixels, uint32_t width, uint32_t height);
        void               PresentPending(uint32_t width, uint32_t height);
        void               Reset();

    private:
        struct Storage;
        Helpers::Ref<Storage> m_storage{};
        std::atomic<void*>    m_pending{nullptr};
        void*                 m_window = nullptr;
        void*                 m_layer  = nullptr;
    };
} // namespace ZEngine::Windows
