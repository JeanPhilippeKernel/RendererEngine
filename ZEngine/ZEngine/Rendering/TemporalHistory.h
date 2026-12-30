#pragma once
#include <ZEngine/Rendering/TemporalJitter.h>

namespace ZEngine::Rendering
{
    enum class TemporalMethod : uint32_t
    {
        Taa = 1,
        Taau,
        Upscaler
    };

    // A camera epoch changes for camera switches and cuts, not ordinary motion.
    // ContentEpoch covers discontinuities such as a replaced sky or lighting.
    struct TemporalViewKey
    {
        uint64_t           ViewId                                   = 0;
        uint64_t           SceneGeneration                          = 0;
        uint64_t           CameraEpoch                              = 0;
        uint64_t           ContentEpoch                             = 0;
        uint32_t           RenderWidth                              = 0;
        uint32_t           RenderHeight                             = 0;
        uint32_t           OutputWidth                              = 0;
        uint32_t           OutputHeight                             = 0;
        uint32_t           JitterSamples                            = 0;
        TemporalMethod     Method                                   = TemporalMethod::Taa;
        float              JitterScale                              = 1.f;

        [[nodiscard]] bool operator==(const TemporalViewKey&) const = default;
    };

    struct TemporalFrame
    {
        uint64_t       Ticket         = 0;
        TemporalJitter Jitter         = {};
        TemporalJitter PreviousJitter = {};
        bool           HistoryValid   = false;
    };

    // Render-owner state for one view. A prepared frame advances history only
    // when its history write is recorded and GPU submission is accepted. The caller owns history images and
    // must order their GPU reads/writes independently of this CPU bookkeeping.
    class TemporalHistory
    {
    public:
        [[nodiscard]] bool Prepare(const TemporalViewKey& key, TemporalFrame* output) noexcept;
        [[nodiscard]] bool Commit(uint64_t ticket) noexcept;
        [[nodiscard]] bool Cancel(uint64_t ticket) noexcept;
        void               Invalidate() noexcept;

    private:
        TemporalViewKey m_committed_key    = {};
        TemporalViewKey m_pending_key      = {};
        TemporalJitter  m_committed_jitter = {};
        TemporalJitter  m_pending_jitter   = {};
        uint64_t        m_next_ticket      = 1;
        uint64_t        m_pending_ticket   = 0;
        uint32_t        m_committed_sample = 0;
        uint32_t        m_pending_sample   = 0;
        bool            m_has_history      = false;
    };
} // namespace ZEngine::Rendering
