#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Rendering/Cameras/Camera.h>
#include <ZEngine/Rendering/TemporalViewHistory.h>

namespace ZEngine::Applications
{
    // Render-thread owner for the CPU side of one temporal viewport. Storage
    // is bounded and remains valid until the render owner has joined.
    class TemporalRenderState
    {
    public:
        [[nodiscard]] bool                                                  Initialize(Core::Memory::ArenaAllocator& parent, uint32_t capacity);
        void                                                                Shutdown() noexcept;
        [[nodiscard]] bool                                                  Prepare(uint64_t scene_generation, uint64_t content_epoch, uint32_t width, uint32_t height, const Rendering::Cameras::CameraFrameData& camera, Core::Containers::ArrayView<const Rendering::TemporalMotionInstance> instances, Rendering::TemporalViewFrame* output) noexcept;
        [[nodiscard]] bool                                                  Commit(uint64_t ticket) noexcept;
        [[nodiscard]] bool                                                  Cancel(uint64_t ticket) noexcept;
        void                                                                Invalidate() noexcept;
        [[nodiscard]] Core::Containers::ArrayView<const Core::Maths::Mat4f> PreviousTransforms() const noexcept;
        [[nodiscard]] Core::Containers::ArrayView<const uint32_t>           PreviousValidity() const noexcept;
        [[nodiscard]] uint64_t                                              PendingTicket() const noexcept
        {
            return m_pending_ticket;
        }
        [[nodiscard]] bool IsInitialized() const noexcept
        {
            return m_capacity != 0;
        }

    private:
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
        bool                                m_has_committed_camera   = false;
    };
} // namespace ZEngine::Applications
