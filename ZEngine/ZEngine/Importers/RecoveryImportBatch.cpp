#include <ZEngine/Importers/ImportCoordinator.h>
#include <ZEngine/Importers/RecoveryImportBatch.h>
#include <array>
#include <atomic>
#include <new>

namespace ZEngine::Importers
{
    struct RecoveryImportBatch::Shared final : Helpers::RefCounted, Core::Memory::NativePageObject<Shared>
    {
        struct Slot
        {
            Shared*             Owner    = nullptr;
            uuids::uuid         Expected = {};
            uuids::uuid         Actual   = {};
            std::atomic<Status> Current{Status::Empty};
        };
        std::array<Slot, MaxImports> Slots = {};
        uint32_t                     Count = 0;
    };

    RecoveryImportBatch::RecoveryImportBatch()  = default;
    RecoveryImportBatch::~RecoveryImportBatch() = default;

    size_t RecoveryImportBatch::RequiredBytes() noexcept
    {
        return Shared::NativeStorageBytes();
    }

    bool RecoveryImportBatch::Initialize(uint32_t count) noexcept
    {
        if (m_shared || !count || count > MaxImports)
        {
            return false;
        }
        auto* shared = new (std::nothrow) Shared();
        if (!shared)
        {
            return false;
        }
        shared->Count = count;
        for (uint32_t i = 0; i < count; ++i)
        {
            shared->Slots[i].Owner = shared;
        }
        m_shared = shared;
        return true;
    }

    bool RecoveryImportBatch::Submit(uint32_t index, ImportCoordinator& coordinator, const Core::VFS::VFSPath& path, const uuids::uuid& expected)
    {
        if (!m_shared || index >= m_shared->Count)
        {
            return false;
        }
        auto& slot = m_shared->Slots[index];
        if (slot.Current.load(std::memory_order_acquire) != Status::Empty)
        {
            return false;
        }
        if (!coordinator.SupportsImport(path))
        {
            slot.Current.store(Status::Unsupported, std::memory_order_release);
            return false;
        }
        struct Submission
        {
            ImportCoordinator*        Coordinator = nullptr;
            const Core::VFS::VFSPath* Path        = nullptr;
            const uuids::uuid*        Expected    = nullptr;
        } submission = {&coordinator, &path, &expected};
        return SubmitUsing(index, expected, &submission, [](void* context, void* callback_context, void (*callback)(void*, bool)) {
            const auto&          request    = *static_cast<Submission*>(context);
            const ImportCallback completion = {callback_context, callback};
            return request.Expected->is_nil() ? request.Coordinator->Enqueue(*request.Path, ImportPriority::Normal, completion) : request.Coordinator->EnqueueExpected(*request.Path, *request.Expected, ImportPriority::Normal, completion);
        });
    }

    bool RecoveryImportBatch::SubmitUsing(uint32_t index, const uuids::uuid& expected, void* context, SubmitFunction submit)
    {
        if (!m_shared || index >= m_shared->Count || !submit)
        {
            return false;
        }
        auto& slot = m_shared->Slots[index];
        if (slot.Current.load(std::memory_order_acquire) != Status::Empty)
        {
            return false;
        }
        slot.Expected = expected;
        slot.Current.store(Status::Submitting, std::memory_order_release);
        Shared::IncrementRefCount(m_shared.get());
        const auto actual = submit(context, &slot, &RecoveryImportBatch::OnComplete);
        if (actual.is_nil())
        {
            // Rejected coordinator requests never retain or invoke callbacks.
            slot.Current.store(Status::Rejected, std::memory_order_release);
            Shared::DecrementRefCount(m_shared.get());
            return false;
        }
        slot.Actual    = actual;
        Status pending = Status::Submitting;
        (void) slot.Current.compare_exchange_strong(pending, Status::Pending, std::memory_order_acq_rel);
        return true;
    }

    void RecoveryImportBatch::OnComplete(void* context, bool succeeded) noexcept
    {
        auto* slot  = static_cast<Shared::Slot*>(context);
        auto* owner = slot->Owner;
        slot->Current.store(succeeded ? Status::Succeeded : Status::Failed, std::memory_order_release);
        Shared::DecrementRefCount(owner);
    }

    RecoveryImportBatch::Status RecoveryImportBatch::GetStatus(uint32_t index) const noexcept
    {
        if (!m_shared || index >= m_shared->Count)
        {
            return Status::Invalid;
        }
        const auto& slot   = m_shared->Slots[index];
        const auto  status = slot.Current.load(std::memory_order_acquire);
        if (status == Status::Succeeded && !slot.Expected.is_nil() && slot.Expected != slot.Actual)
        {
            return Status::IdentityMismatch;
        }
        return status;
    }

    bool RecoveryImportBatch::AllComplete() const noexcept
    {
        if (!m_shared)
        {
            return false;
        }
        for (uint32_t i = 0; i < m_shared->Count; ++i)
        {
            const auto status = GetStatus(i);
            if (status == Status::Empty || status == Status::Submitting || status == Status::Pending || status == Status::Invalid)
            {
                return false;
            }
        }
        return true;
    }

    bool RecoveryImportBatch::AllSucceeded() const noexcept
    {
        if (!m_shared)
        {
            return false;
        }
        for (uint32_t i = 0; i < m_shared->Count; ++i)
        {
            if (GetStatus(i) != Status::Succeeded)
            {
                return false;
            }
        }
        return true;
    }

    void RecoveryImportBatch::Reset() noexcept
    {
        m_shared.reset();
    }
} // namespace ZEngine::Importers
