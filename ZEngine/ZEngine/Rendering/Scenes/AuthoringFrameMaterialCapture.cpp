#include <ZEngine/Profiling/Profiling.h>
#include <ZEngine/Rendering/Scenes/AuthoringFrameMaterialCapture.h>
#include <algorithm>
#include <limits>

namespace ZEngine::Rendering::Scenes
{
    bool AuthoringFrameMaterialCapture::Begin(RenderResourceManager& resources, RenderResourceManager::SceneResourcePreparationId target, uint64_t generation, std::span<const Meshes::RetainedMaterialBinding> expected, uint64_t* ticket)
    {
        if (!ticket || *ticket || !target || !generation || expected.size() > RenderResourceManager::SceneMaterialCapacity)
        {
            return false;
        }
        for (size_t i = 0; i < expected.size(); ++i)
        {
            if (expected[i].UUID.is_nil() || !expected[i].CpuVersion || (i && !(expected[i - 1].UUID < expected[i].UUID)))
            {
                return false;
            }
        }
        std::lock_guard lock(m_mutex);
        if (m_phase != Phase::Free || m_next_serial == std::numeric_limits<uint64_t>::max())
        {
            return false;
        }
        m_resources        = &resources;
        m_target           = target;
        m_scene_generation = generation;
        m_count            = static_cast<uint32_t>(expected.size());
        std::copy(expected.begin(), expected.end(), m_expected);
        m_found               = 0;
        m_quiesced_count      = 0;
        m_transferred         = 0;
        m_cleanup_cursor      = 0;
        m_retry_after_cleanup = false;
        m_invalid             = false;
        m_cancelled           = false;
        m_outcome             = Outcome::Pending;
        m_serial              = ++m_next_serial;
        *ticket               = m_serial;
        m_phase               = Phase::Queued;
        return true;
    }

    bool AuthoringFrameMaterialCapture::Cancel(uint64_t ticket) noexcept
    {
        std::lock_guard lock(m_mutex);
        if (!ticket || m_serial != ticket || (m_phase != Phase::Queued && m_phase != Phase::Recording && m_phase != Phase::AwaitingSubmission && m_phase != Phase::Transferring && m_phase != Phase::Cleaning))
        {
            return false;
        }
        m_cancelled = true;
        if (m_phase == Phase::Cleaning)
        {
            m_retry_after_cleanup = false;
            m_outcome             = Outcome::Cancelled;
        }
        else if (m_phase == Phase::Queued || m_phase == Phase::Transferring)
        {
            Finish(Outcome::Cancelled);
        }
        return true;
    }

    bool AuthoringFrameMaterialCapture::Poll(uint64_t ticket, Outcome* output) noexcept
    {
        if (!ticket || !output)
        {
            return false;
        }
        std::lock_guard lock(m_mutex);
        if (m_phase == Phase::Free || m_phase == Phase::Writing || m_serial != ticket)
        {
            return false;
        }
        if (m_phase == Phase::Cleaning)
        {
            AdvanceCleanup();
        }
        *output = m_phase == Phase::Finished ? m_outcome : Outcome::Pending;
        return true;
    }

    bool AuthoringFrameMaterialCapture::Acknowledge(uint64_t ticket) noexcept
    {
        std::lock_guard lock(m_mutex);
        if (!ticket || m_serial != ticket || m_phase != Phase::Finished)
        {
            return false;
        }
        m_phase = Phase::Free;
        return true;
    }

    bool AuthoringFrameMaterialCapture::Start(uint64_t ticket, uint64_t generation) noexcept
    {
        if (!ticket)
        {
            return false;
        }
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Render.MaterialCaptureStart");
        std::lock_guard lock(m_mutex);
        if (m_serial != ticket || m_scene_generation != generation)
        {
            return false;
        }
        if (m_phase == Phase::Transferring)
        {
            AdvanceTransfer();
            return false;
        }
        if (m_phase != Phase::Queued)
        {
            return false;
        }
        if (!m_resources->TryPauseTextureWriters(&m_writer_pause))
        {
            return false;
        }
        const uint32_t end = std::min(m_count, m_quiesced_count + MaterialSlice);
        while (m_quiesced_count < end)
        {
            const auto index = m_quiesced_count;
            if (!m_resources->CaptureQuiescedMaterialVersion(m_expected[index], &m_quiesced[index]))
            {
                Finish(Outcome::Failed);
                return false;
            }
            ++m_quiesced_count;
        }
        // Captured versions stay pinned between slices, so writers may resume.
        m_writer_pause.Reset();
        if (m_quiesced_count != m_count)
        {
            return false;
        }
        m_found   = 0;
        m_invalid = false;
        m_phase   = Phase::Recording;
        return true;
    }

    void AuthoringFrameMaterialCapture::Observe(const uuids::uuid& uuid, uint32_t frame_index)
    {
        std::lock_guard lock(m_mutex);
        if (m_phase != Phase::Recording || m_invalid || m_cancelled)
        {
            return;
        }
        auto*       end  = m_expected + m_count;
        const auto* item = std::lower_bound(m_expected, end, uuid, [](const auto& value, const uuids::uuid& id) { return value.UUID < id; });
        if (item == end || item->UUID != uuid)
        {
            m_invalid = true;
            return;
        }
        const auto index = static_cast<uint32_t>(item - m_expected);
        if (m_pins[index])
        {
            m_invalid = m_frame_indices[index] != frame_index;
            return;
        }
        if (!m_resources->CaptureRetainedFrameMaterialVersion(frame_index, *item, m_quiesced[index], &m_pins[index]))
        {
            m_invalid = true;
            return;
        }
        m_frame_indices[index] = frame_index;
        ++m_found;
    }

    bool AuthoringFrameMaterialCapture::EndRecording(bool complete_and_recorded)
    {
        std::lock_guard lock(m_mutex);
        if (m_phase != Phase::Recording)
        {
            return false;
        }
        if (m_cancelled)
        {
            Finish(Outcome::Cancelled);
        }
        else if (m_invalid || (complete_and_recorded && m_found != m_count))
        {
            Finish(Outcome::Failed);
        }
        else if (!complete_and_recorded)
        {
            BeginCleanup(Outcome::Pending, true);
        }
        else
        {
            m_phase = Phase::AwaitingSubmission;
            return true;
        }
        return false;
    }

    void AuthoringFrameMaterialCapture::SubmissionAccepted()
    {
        std::lock_guard lock(m_mutex);
        if (m_phase != Phase::AwaitingSubmission)
        {
            return;
        }
        if (m_cancelled)
        {
            Finish(Outcome::Cancelled);
            return;
        }
        m_phase = Phase::Transferring;
        AdvanceTransfer();
    }

    void AuthoringFrameMaterialCapture::AdvanceTransfer() noexcept
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Render.MaterialCaptureTransfer");
        const uint32_t end = std::min(m_count, m_transferred + MaterialSlice);
        while (m_transferred < end)
        {
            const auto index = m_transferred;
            if (!m_resources->AppendCapturedSceneMaterial(m_target, m_expected[index], m_pins[index]))
            {
                Finish(Outcome::Failed);
                return;
            }
            m_pins[index].Reset();
            m_quiesced[index].Reset();
            ++m_transferred;
        }
        if (m_transferred == m_count)
        {
            // Transfer has already released every local pin.
            m_quiesced_count = 0;
            m_transferred    = 0;
            Finish(m_resources->FinishCapturedSceneMaterials(m_target) ? Outcome::Captured : Outcome::Failed);
        }
    }

    void AuthoringFrameMaterialCapture::SubmissionCancelled()
    {
        std::lock_guard lock(m_mutex);
        if (m_phase != Phase::AwaitingSubmission)
        {
            return;
        }
        if (m_cancelled)
        {
            Finish(Outcome::Cancelled);
        }
        else
        {
            BeginCleanup(Outcome::Pending, true);
        }
    }

    void AuthoringFrameMaterialCapture::BeginCleanup(Outcome outcome, bool retry) noexcept
    {
        m_writer_pause.Reset();
        m_outcome             = outcome;
        m_retry_after_cleanup = retry;
        m_cleanup_cursor      = m_transferred;
        m_phase               = Phase::Cleaning;
        AdvanceCleanup();
    }

    void AuthoringFrameMaterialCapture::AdvanceCleanup() noexcept
    {
        // Cleanup can run on either the render thread or the polling owner.
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.MaterialCaptureCleanup");
        const uint32_t end = std::min(m_quiesced_count, m_cleanup_cursor + MaterialSlice);
        while (m_cleanup_cursor < end)
        {
            m_pins[m_cleanup_cursor].Reset();
            m_quiesced[m_cleanup_cursor].Reset();
            ++m_cleanup_cursor;
        }
        if (m_cleanup_cursor == m_quiesced_count)
        {
            m_found               = 0;
            m_quiesced_count      = 0;
            m_transferred         = 0;
            m_cleanup_cursor      = 0;
            m_phase               = m_retry_after_cleanup && !m_cancelled ? Phase::Queued : Phase::Finished;
            m_retry_after_cleanup = false;
        }
    }

    void AuthoringFrameMaterialCapture::ClearPins() noexcept
    {
        const auto begin = m_phase == Phase::Cleaning ? m_cleanup_cursor : m_transferred;
        for (uint32_t i = begin; i < m_quiesced_count; ++i)
        {
            m_pins[i].Reset();
            m_quiesced[i].Reset();
        }
        m_found               = 0;
        m_quiesced_count      = 0;
        m_transferred         = 0;
        m_cleanup_cursor      = 0;
        m_retry_after_cleanup = false;
    }

    void AuthoringFrameMaterialCapture::Finish(Outcome outcome) noexcept
    {
        BeginCleanup(outcome, false);
    }

    void AuthoringFrameMaterialCapture::DrainAfterReadersJoined() noexcept
    {
        std::lock_guard lock(m_mutex);
        if (m_phase != Phase::Free && m_phase != Phase::Finished)
        {
            ClearPins();
            m_writer_pause.Reset();
            m_outcome = Outcome::Cancelled;
            m_phase   = Phase::Finished;
        }
    }
} // namespace ZEngine::Rendering::Scenes
