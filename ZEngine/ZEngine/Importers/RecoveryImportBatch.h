#pragma once
#include <ZEngine/Core/Memory/NativePages.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <uuid.h>
#include <cstddef>
#include <cstdint>

namespace ZEngine::Importers
{
    class ImportCoordinator;

    // A bounded group of coordinator imports. Methods other than callbacks are
    // serialized by the owner; Reset may release the owner while callbacks
    // remain, since each accepted callback retains its own state. Coordinator
    // shutdown must deliver callbacks for queued jobs before it is destroyed.
    class RecoveryImportBatch final
    {
    public:
        static constexpr uint32_t MaxImports = 256;
        enum class Status : uint8_t
        {
            Invalid = 0,
            Empty,
            Submitting,
            Pending,
            Succeeded,
            Failed,
            Rejected,
            Unsupported,
            IdentityMismatch,
        };

        RecoveryImportBatch();
        ~RecoveryImportBatch();
        RecoveryImportBatch(const RecoveryImportBatch&)                   = delete;
        RecoveryImportBatch&        operator=(const RecoveryImportBatch&) = delete;

        // Native footprint is known before allocation so recovery can reserve
        // it against its memory budget. No per-import allocation occurs here.
        [[nodiscard]] static size_t RequiredBytes() noexcept;
        [[nodiscard]] bool          Initialize(uint32_t count) noexcept;
        // An accepted import can still fail or resolve a different identity.
        // The importer and source hash work run on the calling thread.
        [[nodiscard]] bool          Submit(uint32_t index, ImportCoordinator&, const Core::VFS::VFSPath&, const uuids::uuid& expected);
        [[nodiscard]] Status        GetStatus(uint32_t index) const noexcept;
        [[nodiscard]] bool          AllComplete() const noexcept;
        // Coordinator callback success does not prove GPU publication or a
        // stable source throughout decoding; those remain separate gates.
        [[nodiscard]] bool          AllSucceeded() const noexcept;
        void                        Reset() noexcept;

    private:
        friend struct RecoveryImportBatchTestAccess;
        struct Shared;
        using SubmitFunction = uuids::uuid (*)(void*, void*, void (*)(void*, bool));
        [[nodiscard]] bool   SubmitUsing(uint32_t, const uuids::uuid&, void*, SubmitFunction);
        static void          OnComplete(void*, bool) noexcept;
        Helpers::Ref<Shared> m_shared;
    };
} // namespace ZEngine::Importers
