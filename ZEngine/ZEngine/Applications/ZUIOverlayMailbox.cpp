#include <ZEngine/Applications/ZUIOverlayMailbox.h>
#include <atomic>

namespace ZEngine::Applications
{
    bool ZUIOverlayMailbox::Reset()
    {
        for (const auto& slot : m_states)
        {
            const auto state = static_cast<State>(slot.value.load(std::memory_order_acquire));
            if (state == State::Writing || state == State::Reading)
            {
                return false;
            }
        }
        for (uint32_t index = 0; index < SlotCount; ++index)
        {
            m_payloads[index] = {};
            m_states[index].value.store(static_cast<uint32_t>(State::Free), std::memory_order_relaxed);
        }
        m_next_sequence = 1;
        BuildAvailable.value.store(true, std::memory_order_release);
        return true;
    }

    bool ZUIOverlayMailbox::BeginWrite(OverlayPayloadPtr& payload, uint32_t& slot)
    {
        bool expected_token = true;
        if (!BuildAvailable.value.compare_exchange_strong(expected_token, false, std::memory_order_acq_rel, std::memory_order_acquire))
        {
            payload = nullptr;
            slot    = 0;
            return false;
        }
        for (uint32_t index = 0; index < SlotCount; ++index)
        {
            uint32_t expected = static_cast<uint32_t>(State::Free);
            if (m_states[index].value.compare_exchange_strong(expected, static_cast<uint32_t>(State::Writing), std::memory_order_acq_rel, std::memory_order_acquire))
            {
                payload = &m_payloads[index];
                slot    = index;
                return true;
            }
        }
        BuildAvailable.value.store(true, std::memory_order_release);
        payload = nullptr;
        slot    = 0;
        return false;
    }

    bool ZUIOverlayMailbox::Publish(uint32_t slot)
    {
        if (slot >= SlotCount || m_states[slot].value.load(std::memory_order_acquire) != static_cast<uint32_t>(State::Writing))
        {
            return false;
        }
        m_payloads[slot].Sequence = m_next_sequence++;
        m_states[slot].value.store(static_cast<uint32_t>(State::Ready), std::memory_order_release);
        return true;
    }

    bool ZUIOverlayMailbox::CancelWrite(uint32_t slot)
    {
        if (slot >= SlotCount)
        {
            return false;
        }
        uint32_t expected = static_cast<uint32_t>(State::Writing);
        if (!m_states[slot].value.compare_exchange_strong(expected, static_cast<uint32_t>(State::Free), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return false;
        }
        BuildAvailable.value.store(true, std::memory_order_release);
        return true;
    }

    bool ZUIOverlayMailbox::BeginRead(OverlayPayloadPtr& payload, uint32_t& slot)
    {
        for (;;)
        {
            uint32_t newest   = SlotCount;
            uint64_t sequence = 0;
            for (uint32_t index = 0; index < SlotCount; ++index)
            {
                if (m_states[index].value.load(std::memory_order_acquire) == static_cast<uint32_t>(State::Ready) && m_payloads[index].Sequence > sequence)
                {
                    newest   = index;
                    sequence = m_payloads[index].Sequence;
                }
            }
            if (newest == SlotCount)
            {
                payload = nullptr;
                slot    = 0;
                return false;
            }
            uint32_t expected = static_cast<uint32_t>(State::Ready);
            if (!m_states[newest].value.compare_exchange_strong(expected, static_cast<uint32_t>(State::Reading), std::memory_order_acq_rel, std::memory_order_acquire))
            {
                continue;
            }
            // The producer can publish while this consumer selects a frame.
            // Recycle only older frames, preserving a newly published successor.
            for (uint32_t index = 0; index < SlotCount; ++index)
            {
                if (index == newest || m_states[index].value.load(std::memory_order_acquire) != static_cast<uint32_t>(State::Ready) || m_payloads[index].Sequence >= sequence)
                {
                    continue;
                }
                expected = static_cast<uint32_t>(State::Ready);
                m_states[index].value.compare_exchange_strong(expected, static_cast<uint32_t>(State::Free), std::memory_order_acq_rel, std::memory_order_acquire);
            }
            payload = &m_payloads[newest];
            slot    = newest;
            return true;
        }
    }

    bool ZUIOverlayMailbox::EndRead(uint32_t slot)
    {
        if (slot >= SlotCount)
        {
            return false;
        }
        uint32_t expected = static_cast<uint32_t>(State::Reading);
        return m_states[slot].value.compare_exchange_strong(expected, static_cast<uint32_t>(State::Free), std::memory_order_acq_rel, std::memory_order_acquire);
    }

    void ZUIOverlayMailbox::NotifyFrameComplete()
    {
        BuildAvailable.value.store(true, std::memory_order_release);
    }
} // namespace ZEngine::Applications
