#include <ZEngine/Rendering/TemporalHistory.h>
#include <limits>

namespace ZEngine::Rendering
{
    bool TemporalHistory::Prepare(const TemporalViewKey& key, TemporalFrame* output) noexcept
    {
        if (!output || m_pending_ticket || m_next_ticket == std::numeric_limits<uint64_t>::max() || !key.ViewId || !key.SceneGeneration || !key.CameraEpoch || !key.RenderWidth || !key.RenderHeight || !key.OutputWidth || !key.OutputHeight || !key.JitterSamples || (key.Method != TemporalMethod::Taa && key.Method != TemporalMethod::Taau && key.Method != TemporalMethod::Upscaler))
        {
            return false;
        }
        if ((key.Method == TemporalMethod::Taa && (key.RenderWidth != key.OutputWidth || key.RenderHeight != key.OutputHeight)) || (key.Method != TemporalMethod::Taa && (key.RenderWidth > key.OutputWidth || key.RenderHeight > key.OutputHeight)))
        {
            return false;
        }
        const bool     valid  = m_has_history && key == m_committed_key;
        const uint32_t sample = valid ? (m_committed_sample + 1u) % key.JitterSamples : 0u;
        TemporalJitter jitter = {};
        if (!TemporalJitterSample(sample, key.JitterSamples, &jitter))
        {
            return false;
        }
        m_pending_key    = key;
        m_pending_jitter = jitter;
        m_pending_sample = sample;
        m_pending_ticket = m_next_ticket++;
        *output          = {.Ticket = m_pending_ticket, .Jitter = jitter, .PreviousJitter = valid ? m_committed_jitter : TemporalJitter{}, .HistoryValid = valid};
        return true;
    }

    bool TemporalHistory::Commit(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket)
        {
            return false;
        }
        m_committed_key    = m_pending_key;
        m_committed_jitter = m_pending_jitter;
        m_committed_sample = m_pending_sample;
        m_pending_ticket   = 0;
        m_has_history      = true;
        return true;
    }

    bool TemporalHistory::Cancel(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket)
        {
            return false;
        }
        m_pending_ticket = 0;
        return true;
    }

    void TemporalHistory::Invalidate() noexcept
    {
        m_pending_ticket = 0;
        m_has_history    = false;
    }
} // namespace ZEngine::Rendering
