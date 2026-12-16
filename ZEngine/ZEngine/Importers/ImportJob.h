#pragma once
#include <ZEngine/Core/VFS/Meta/MetaFileData.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <array>
#include <cstdint>
#include <cstring>

namespace ZEngine::Importers
{
    enum class ImportPriority : uint8_t
    {
        Background = 0, // deferred; runs when frame budget allows
        Normal     = 1, // standard import triggered by VFSScanner
        Immediate  = 2, // user-initiated or FileWatcher::Modified; runs next Tick
    };

    // Callback fired after Flush() applies the import result.
    // Plain fn-ptr + context to avoid std::function heap allocation.
    struct ImportCallback
    {
        void* Context                   = nullptr;
        void (*Fn)(void*, bool success) = nullptr;

        bool IsValid() const
        {
            return Fn != nullptr;
        }
        void Invoke(bool success) const
        {
            if (Fn)
            {
                Fn(Context, success);
            }
        }
    };

    static constexpr uint32_t IMPORT_DIAGNOSTIC_MAX = 256;

    struct ImportJob
    {
        static constexpr uint32_t                    MaxCallbacks                             = 8;
        Core::VFS::VFSPath                           Path                                     = {};
        Core::VFS::MetaFileData                      Meta                                     = {};
        ImportPriority                               Priority                                 = ImportPriority::Normal;
        ImportCallback                               Callback                                 = {};
        std::array<ImportCallback, MaxCallbacks - 1> AdditionalCallbacks                      = {};
        uint32_t                                     AdditionalCallbackCount                  = 0;
        uint32_t                                     RequeueCount                             = 0; // incremented on dependency stall; cap at 3
        char                                         DiagnosticMessage[IMPORT_DIAGNOSTIC_MAX] = {};

        [[nodiscard]] bool                           HasValidCallbacks() const noexcept
        {
            if (AdditionalCallbackCount > AdditionalCallbacks.size() || (!Callback.IsValid() && AdditionalCallbackCount))
            {
                return false;
            }
            for (uint32_t i = 0; i < AdditionalCallbackCount; ++i)
            {
                if (!AdditionalCallbacks[i].IsValid())
                {
                    return false;
                }
            }
            return true;
        }

        [[nodiscard]] bool TryMergeCallbacks(const ImportJob& other) noexcept
        {
            if (!HasValidCallbacks() || !other.HasValidCallbacks())
            {
                return false;
            }
            const uint32_t current  = (Callback.IsValid() ? 1u : 0u) + AdditionalCallbackCount;
            const uint32_t incoming = (other.Callback.IsValid() ? 1u : 0u) + other.AdditionalCallbackCount;
            if (incoming > MaxCallbacks - current)
            {
                return false;
            }
            const auto add = [this](const ImportCallback& callback) {
                if (!Callback.IsValid())
                {
                    Callback = callback;
                }
                else
                {
                    AdditionalCallbacks[AdditionalCallbackCount++] = callback;
                }
            };
            if (other.Callback.IsValid())
            {
                add(other.Callback);
            }
            for (uint32_t i = 0; i < other.AdditionalCallbackCount; ++i)
            {
                add(other.AdditionalCallbacks[i]);
            }
            return true;
        }

        void InvokeCallbacks(bool success) const
        {
            Callback.Invoke(success);
            for (uint32_t i = 0; i < AdditionalCallbackCount; ++i)
            {
                AdditionalCallbacks[i].Invoke(success);
            }
        }
    };
} // namespace ZEngine::Importers
