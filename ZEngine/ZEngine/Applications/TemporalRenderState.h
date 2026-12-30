#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Rendering/Cameras/Camera.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/Rendering/TemporalViewHistory.h>

namespace ZEngine::Rendering::Meshes
{
    struct MeshMaterial;
}
namespace ZEngine::Rendering::Scenes
{
    struct LightArrayUBO;
}

namespace ZEngine::Applications
{
    inline void AppendTemporalContent(uint64_t& key, const void* data, size_t size) noexcept
    {
        constexpr uint64_t Prime = 1099511628211ULL;
        const auto*        bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i)
        {
            key = (key ^ bytes[i]) * Prime;
        }
    }
    // Preserve accumulation across continuous edits, but invalidate it for
    // discrete changes that can expose unrelated color history.
    void AppendTemporalLightDiscontinuities(uint64_t& key, const Rendering::Scenes::LightArrayUBO& lights) noexcept;
    void AppendTemporalMaterialDiscontinuities(uint64_t& key, const Rendering::Meshes::MeshMaterial& material) noexcept;
    void AppendTemporalShadowDiscontinuities(uint64_t& key, const Rendering::ShadowSettings& settings) noexcept;

    // Render-thread owner for the CPU side of one temporal viewport. Storage
    // is bounded and remains valid until the render owner has joined.
    class TemporalRenderState
    {
    public:
        [[nodiscard]] bool     Initialize(Core::Memory::ArenaAllocator& parent, uint32_t capacity, uint32_t initial_capacity = 0);
        [[nodiscard]] bool     EnsureCapacity(uint32_t capacity);
        [[nodiscard]] uint32_t Capacity() const noexcept
        {
            return m_capacity;
        }
        void                                                                Shutdown() noexcept;
        [[nodiscard]] bool                                                  Prepare(uint64_t scene_generation, uint64_t content_epoch, uint32_t width, uint32_t height, const Rendering::Cameras::CameraFrameData& camera, Core::Containers::ArrayView<const Rendering::TemporalMotionInstance> instances, Rendering::TemporalViewFrame* output, const Rendering::TaaSettings& settings) noexcept;
        [[nodiscard]] bool                                                  Commit(uint64_t ticket) noexcept;
        [[nodiscard]] bool                                                  Cancel(uint64_t ticket) noexcept;
        void                                                                Invalidate() noexcept;
        // Views are available after a successful Prepare and expire on Commit,
        // Cancel, Invalidate, Shutdown, or the next successful Prepare.
        [[nodiscard]] Core::Containers::ArrayView<const Core::Maths::Mat4f> PreviousTransforms() const noexcept;
        [[nodiscard]] Core::Containers::ArrayView<const uint32_t>           PreviousValidity() const noexcept;
        [[nodiscard]] uint64_t                                              PendingTicket() const noexcept
        {
            return m_pending_ticket;
        }
        [[nodiscard]] bool IsInitialized() const noexcept
        {
            return m_reserved_capacity != 0;
        }

    private:
        friend struct TemporalRenderStateTestAccess;
        Core::Memory::ArenaAllocator        m_arena                  = {};
        Rendering::TemporalViewHistory      m_history                = {};
        Rendering::Cameras::CameraFrameData m_committed_camera       = {};
        Rendering::Cameras::CameraFrameData m_pending_camera         = {};
        Core::Maths::Mat4f*                 m_previous_transforms    = nullptr;
        uint32_t*                           m_previous_validity      = nullptr;
        uint64_t                            m_committed_camera_epoch = 1;
        uint64_t                            m_pending_camera_epoch   = 0;
        uint64_t                            m_pending_ticket         = 0;
        size_t                              m_pending_count          = 0;
        uint32_t                            m_capacity               = 0;
        uint32_t                            m_reserved_capacity      = 0;
        bool                                m_has_committed_camera   = false;
    };

    // Owns a prepared ticket until submission callbacks take responsibility.
    class TemporalFrameGuard
    {
    public:
        explicit TemporalFrameGuard(TemporalRenderState* state) noexcept : m_state(state) {}
        TemporalFrameGuard(const TemporalFrameGuard&)            = delete;
        TemporalFrameGuard& operator=(const TemporalFrameGuard&) = delete;
        ~TemporalFrameGuard()
        {
            if (m_state && m_ticket)
            {
                (void) m_state->Cancel(m_ticket);
            }
        }
        void Arm(uint64_t ticket) noexcept
        {
            m_ticket = ticket;
        }
        void Release() noexcept
        {
            m_ticket = 0;
        }

    private:
        TemporalRenderState* m_state  = nullptr;
        uint64_t             m_ticket = 0;
    };
} // namespace ZEngine::Applications
