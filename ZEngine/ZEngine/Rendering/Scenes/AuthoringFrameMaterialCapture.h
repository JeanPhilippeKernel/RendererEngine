#pragma once
#include <ZEngine/Core/Memory/NativePages.h>
#include <ZEngine/Rendering/RenderResourceManager.h>
#include <mutex>
#include <span>

namespace ZEngine::Rendering::Scenes
{
    /// One bounded producer/render-owner handoff. Its owner and resource manager
    /// outlive every tagged frame and submission callback. The producer must not
    /// release the target request until the capture has reached a terminal result.
    class AuthoringFrameMaterialCapture final : public Core::Memory::NativePageObject<AuthoringFrameMaterialCapture>
    {
    public:
        enum class Outcome : uint8_t
        {
            Pending,
            Captured,
            Failed,
            Cancelled
        };
        AuthoringFrameMaterialCapture()                                                = default;
        AuthoringFrameMaterialCapture(const AuthoringFrameMaterialCapture&)            = delete;
        AuthoringFrameMaterialCapture& operator=(const AuthoringFrameMaterialCapture&) = delete;
        /// Producer only. The target is an isolated collecting scene request;
        /// its instance input must already be complete and held until terminal.
        [[nodiscard]] bool             Begin(RenderResourceManager&, RenderResourceManager::SceneResourcePreparationId, uint64_t scene_generation, std::span<const Meshes::RetainedMaterialBinding>, uint64_t* ticket);
        [[nodiscard]] bool             Cancel(uint64_t ticket) noexcept;
        [[nodiscard]] bool             Poll(uint64_t ticket, Outcome* output) noexcept;
        [[nodiscard]] bool             Acknowledge(uint64_t ticket) noexcept;
        /// Render owner only. A ticket is carried by a post-suspension frame.
        [[nodiscard]] bool             Start(uint64_t ticket, uint64_t scene_generation) noexcept;
        void                           Observe(const uuids::uuid&, uint32_t frame_material_index);
        /// False means no submission callback is needed. Incomplete frames retry.
        [[nodiscard]] bool             EndRecording(bool complete_and_recorded);
        /// Called only by the corresponding render submission callbacks.
        void                           SubmissionAccepted();
        void                           SubmissionCancelled();
        /// After the render owner and its callbacks have joined, before RRM dies.
        void                           DrainAfterReadersJoined() noexcept;

    private:
        enum class Phase : uint8_t
        {
            Free,
            Writing,
            Queued,
            Recording,
            AwaitingSubmission,
            Transferring,
            Cleaning,
            Finished
        };
        static constexpr uint32_t                         MaterialSlice = 32;
        void                                              AdvanceTransfer() noexcept;
        void                                              AdvanceCleanup() noexcept;
        void                                              BeginCleanup(Outcome, bool retry) noexcept;
        void                                              ClearPins() noexcept;
        void                                              Finish(Outcome) noexcept;
        mutable std::mutex                                m_mutex;
        Phase                                             m_phase                                                       = Phase::Free;
        bool                                              m_cancelled                                                   = false;
        Outcome                                           m_outcome                                                     = Outcome::Pending;
        uint64_t                                          m_serial                                                      = 0;
        uint64_t                                          m_next_serial                                                 = 0; // producer only
        uint64_t                                          m_scene_generation                                            = 0;
        RenderResourceManager*                            m_resources                                                   = nullptr;
        RenderResourceManager::TextureWriterPause         m_writer_pause                                                = {};
        RenderResourceManager::SceneResourcePreparationId m_target                                                      = {};
        uint32_t                                          m_count                                                       = 0;
        uint32_t                                          m_found                                                       = 0;
        uint32_t                                          m_quiesced_count                                              = 0;
        uint32_t                                          m_transferred                                                 = 0;
        uint32_t                                          m_cleanup_cursor                                              = 0;
        bool                                              m_retry_after_cleanup                                         = false;
        bool                                              m_invalid                                                     = false;
        Meshes::RetainedMaterialBinding                   m_expected[RenderResourceManager::SceneMaterialCapacity]      = {};
        RenderResourceManager::MaterialVersionPin         m_pins[RenderResourceManager::SceneMaterialCapacity]          = {};
        RenderResourceManager::MaterialVersionPin         m_quiesced[RenderResourceManager::SceneMaterialCapacity]      = {};
        uint32_t                                          m_frame_indices[RenderResourceManager::SceneMaterialCapacity] = {};
    };
} // namespace ZEngine::Rendering::Scenes
