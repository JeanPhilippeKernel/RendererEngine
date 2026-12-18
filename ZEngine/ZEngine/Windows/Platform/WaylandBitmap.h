#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <atomic>
#include <cstddef>
#include <cstdint>

using ZEngine::Core::Containers::FixedArray;

struct GLFWwindow;
struct wl_buffer;
struct wl_registry;
struct wl_shm;
struct wl_surface;

namespace ZEngine::Windows
{
    // One producer on the presentation worker. The GLFW thread owns the
    // surface, Wayland proxy objects, buffer releases and final reset.
    struct WaylandBitmap
    {
        WaylandBitmap() = default;
        ~WaylandBitmap();
        WaylandBitmap(const WaylandBitmap&)                = delete;
        WaylandBitmap&     operator=(const WaylandBitmap&) = delete;

        [[nodiscard]] bool Initialize(GLFWwindow* window);
        [[nodiscard]] bool CanQueue() const;
        [[nodiscard]] bool Queue(const uint8_t* pixels, uint32_t width, uint32_t height);
        void               PresentPending(uint32_t width, uint32_t height);
        void               Reset();

    private:
        enum class State : uint8_t
        {
            Free = 0,
            Ready,
            Attached
        };

        struct Slot
        {
            void*              Mapping           = nullptr;
            size_t             Capacity          = 0;
            uint64_t           Sequence          = 0;
            uint64_t           StorageGeneration = 0;
            uint64_t           BufferGeneration  = 0;
            wl_buffer*         Buffer            = nullptr;
            uint32_t           Width             = 0;
            uint32_t           Height            = 0;
            uint32_t           BufferWidth       = 0;
            uint32_t           BufferHeight      = 0;
            int                Fd                = -1;
            std::atomic<State> Ownership{State::Free};
        };

        static bool         Allocate(Slot& slot, size_t bytes);
        static void         BindGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version);
        static void         ReleaseBuffer(void* data, wl_buffer* buffer);
        bool                PrepareBuffer(Slot& slot);

        FixedArray<Slot, 2> m_slots         = {};
        wl_surface*         m_surface       = nullptr;
        wl_registry*        m_registry      = nullptr;
        wl_shm*             m_shm           = nullptr;
        uint64_t            m_next_sequence = 1;
    };
} // namespace ZEngine::Windows
