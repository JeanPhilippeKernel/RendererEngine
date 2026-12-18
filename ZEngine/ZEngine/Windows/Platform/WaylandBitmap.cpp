#include <ZEngine/Windows/Platform/WaylandBitmap.h>

#if defined(__linux__)
#include <GLFW/glfw3.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#undef GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <cassert>
#include <cstring>
#include <limits>
#endif

namespace ZEngine::Windows
{
#if defined(__linux__)
    WaylandBitmap::~WaylandBitmap()
    {
        assert(!m_surface && "WaylandBitmap must be reset before the window is destroyed");
    }

    bool WaylandBitmap::Initialize(GLFWwindow* window)
    {
        if (!window || glfwGetPlatform() != GLFW_PLATFORM_WAYLAND)
        {
            return false;
        }

        auto* surface = glfwGetWaylandWindow(window);
        if (!surface)
        {
            return false;
        }
        static constexpr wl_registry_listener listener = {
            .global        = BindGlobal,
            .global_remove = [](void*, wl_registry*, uint32_t) {},
        };
        auto* registry = wl_display_get_registry(glfwGetWaylandDisplay());
        if (!registry)
        {
            return false;
        }
        wl_registry_add_listener(registry, &listener, this);
        m_registry = registry;
        m_surface  = surface;
        return true;
    }

    void WaylandBitmap::BindGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t)
    {
        auto& bitmap = *static_cast<WaylandBitmap*>(data);
        if (!bitmap.m_shm && std::strcmp(interface, wl_shm_interface.name) == 0)
        {
            bitmap.m_shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
        }
    }

    bool WaylandBitmap::Allocate(Slot& slot, size_t bytes)
    {
        const int fd = memfd_create("ZUI Wayland bitmap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0)
        {
            return false;
        }
        if (posix_fallocate(fd, 0, static_cast<off_t>(bytes)) != 0 || fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0)
        {
            close(fd);
            return false;
        }

        void* mapping = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mapping == MAP_FAILED)
        {
            close(fd);
            return false;
        }

        if (slot.Mapping)
        {
            munmap(slot.Mapping, slot.Capacity);
            close(slot.Fd);
        }
        slot.Mapping  = mapping;
        slot.Capacity = bytes;
        slot.Fd       = fd;
        ++slot.StorageGeneration;
        return true;
    }

    bool WaylandBitmap::CanQueue() const
    {
        for (const auto& slot : m_slots)
        {
            if (slot.Ownership.load(std::memory_order_acquire) == State::Free)
            {
                return true;
            }
        }
        return false;
    }

    bool WaylandBitmap::Queue(const uint8_t* pixels, uint32_t width, uint32_t height)
    {
        const uint64_t limit  = std::numeric_limits<int32_t>::max();
        const uint64_t stride = uint64_t{width} * 4;
        if (!pixels || !width || !height || stride > limit / height)
        {
            return false;
        }

        const auto bytes = static_cast<size_t>(stride * height);
        for (auto& slot : m_slots)
        {
            if (slot.Ownership.load(std::memory_order_acquire) != State::Free)
            {
                continue;
            }
            if (slot.Capacity < bytes && !Allocate(slot, bytes))
            {
                return false;
            }
            if (Helpers::secure_memcpy(slot.Mapping, slot.Capacity, pixels, bytes) != Helpers::MEMORY_OP_SUCCESS)
            {
                return false;
            }
            slot.Width    = width;
            slot.Height   = height;
            slot.Sequence = m_next_sequence++;
            slot.Ownership.store(State::Ready, std::memory_order_release);
            return true;
        }
        return true;
    }

    void WaylandBitmap::ReleaseBuffer(void* data, wl_buffer*)
    {
        auto& slot = *static_cast<Slot*>(data);
        slot.Ownership.store(State::Free, std::memory_order_release);
    }

    bool WaylandBitmap::PrepareBuffer(Slot& slot)
    {
        if (slot.Buffer && slot.BufferGeneration == slot.StorageGeneration && slot.BufferWidth == slot.Width && slot.BufferHeight == slot.Height)
        {
            return true;
        }
        if (slot.Buffer)
        {
            wl_buffer_destroy(slot.Buffer);
            slot.Buffer = nullptr;
        }

        auto* pool = wl_shm_create_pool(m_shm, slot.Fd, static_cast<int32_t>(slot.Capacity));
        if (!pool)
        {
            return false;
        }
        slot.Buffer = wl_shm_pool_create_buffer(pool, 0, static_cast<int32_t>(slot.Width), static_cast<int32_t>(slot.Height), static_cast<int32_t>(slot.Width * 4), WL_SHM_FORMAT_XRGB8888);
        wl_shm_pool_destroy(pool);
        if (!slot.Buffer)
        {
            return false;
        }

        static constexpr wl_buffer_listener listener = {.release = ReleaseBuffer};
        wl_buffer_add_listener(slot.Buffer, &listener, &slot);
        slot.BufferGeneration = slot.StorageGeneration;
        slot.BufferWidth      = slot.Width;
        slot.BufferHeight     = slot.Height;
        return true;
    }

    void WaylandBitmap::PresentPending(uint32_t width, uint32_t height)
    {
        if (!m_surface || !m_shm)
        {
            return;
        }

        Slot* selected = nullptr;
        for (auto& slot : m_slots)
        {
            if (slot.Ownership.load(std::memory_order_acquire) != State::Ready)
            {
                continue;
            }
            if (slot.Width != width || slot.Height != height || (selected && slot.Sequence < selected->Sequence))
            {
                slot.Ownership.store(State::Free, std::memory_order_release);
                continue;
            }
            if (selected)
            {
                selected->Ownership.store(State::Free, std::memory_order_release);
            }
            selected = &slot;
        }
        if (!selected)
        {
            return;
        }
        if (!PrepareBuffer(*selected))
        {
            selected->Ownership.store(State::Free, std::memory_order_release);
            return;
        }

        selected->Ownership.store(State::Attached, std::memory_order_release);
        wl_surface_attach(m_surface, selected->Buffer, 0, 0);
        // GLFW owns buffer scaling and any fractional-scale viewport state.
        // Dirty the entire logical surface regardless of the scale factor.
        constexpr auto full = std::numeric_limits<int32_t>::max();
        wl_surface_damage(m_surface, 0, 0, full, full);
        wl_surface_commit(m_surface);
    }

    void WaylandBitmap::Reset()
    {
        for (auto& slot : m_slots)
        {
            if (slot.Buffer)
            {
                wl_buffer_destroy(slot.Buffer);
                slot.Buffer = nullptr;
            }
            if (slot.Mapping)
            {
                // The compositor owns its mapping until presentation retires.
                // Local storage is released without reusing these bytes.
                munmap(slot.Mapping, slot.Capacity);
                close(slot.Fd);
                slot.Mapping  = nullptr;
                slot.Capacity = 0;
                slot.Fd       = -1;
            }
            slot.Ownership.store(State::Free, std::memory_order_relaxed);
        }
        if (m_shm)
        {
            wl_shm_destroy(m_shm);
            m_shm = nullptr;
        }
        if (m_registry)
        {
            wl_registry_destroy(m_registry);
            m_registry = nullptr;
        }
        m_surface = nullptr;
    }
#else
    WaylandBitmap::~WaylandBitmap() = default;
    bool WaylandBitmap::Initialize(GLFWwindow*)
    {
        return false;
    }
    bool WaylandBitmap::CanQueue() const
    {
        return false;
    }
    bool WaylandBitmap::Queue(const uint8_t*, uint32_t, uint32_t)
    {
        return false;
    }
    void WaylandBitmap::PresentPending(uint32_t, uint32_t) {}
    void WaylandBitmap::Reset() {}
#endif
} // namespace ZEngine::Windows
