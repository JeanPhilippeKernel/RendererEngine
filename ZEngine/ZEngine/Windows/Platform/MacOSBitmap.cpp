#include <ZEngine/Windows/Platform/MacOSBitmap.h>

#if !defined(__APPLE__)
namespace ZEngine::Windows
{
    struct MacOSBitmap::Storage : Helpers::RefCounted
    {
    };

    MacOSBitmap::MacOSBitmap() noexcept = default;
    MacOSBitmap::~MacOSBitmap()         = default;
    bool MacOSBitmap::Initialize(GLFWwindow*)
    {
        return false;
    }
    bool MacOSBitmap::CanQueue() const
    {
        return false;
    }
    bool MacOSBitmap::Queue(const uint8_t*, uint32_t, uint32_t)
    {
        return false;
    }
    void MacOSBitmap::PresentPending(uint32_t, uint32_t) {}
    void MacOSBitmap::Reset() {}
} // namespace ZEngine::Windows
#endif
