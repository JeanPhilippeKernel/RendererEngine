#pragma once

#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Gameplay/ScriptBackendABI.h>

namespace ZEngine::Gameplay
{
    /// Owns one backend world on its simulation owner thread.
    /// The admitted backend code and host context must outlive the world.
    struct ScriptBackendHost final
    {
        static constexpr size_t MaxInstances                   = 256;
        /// Revalidates a reload request against its source and world lifetime.
        using ReloadValidator                                  = bool (*)(void*, const ZE_ScriptReloadRequest&) noexcept;
        ScriptBackendHost()                                    = default;
        ScriptBackendHost(const ScriptBackendHost&)            = delete;
        ScriptBackendHost& operator=(const ScriptBackendHost&) = delete;
        ~ScriptBackendHost();

        /// Negotiate and validate the backend function table before preparing a world.
        [[nodiscard]] ZE_ScriptStatus Admit(ZE_ScriptBackendQuery query) noexcept;
        /// Create an unpublished world; descriptor data is borrowed for this call.
        [[nodiscard]] ZE_ScriptStatus Prepare(const ZE_ScriptHostAPI& host, const ZE_ScriptWorldDesc& desc, ZE_ScriptDiagnostic* diagnostic = nullptr) noexcept;
        /// Activate the prepared world before its first update.
        [[nodiscard]] ZE_ScriptStatus Activate(ZE_ScriptDiagnostic* diagnostic = nullptr) noexcept;
        /// Run one instance's fixed update; backend failure marks the world failed.
        [[nodiscard]] ZE_ScriptStatus Update(const ZE_ScriptStepDesc& step, ZE_ScriptDiagnostic* diagnostic = nullptr) noexcept;
        /// Run one Actor's variable-rate callback for the current game frame.
        [[nodiscard]] ZE_ScriptStatus Frame(const ZE_ScriptStepDesc& step, ZE_ScriptDiagnostic* diagnostic = nullptr) noexcept;
        /// Retire one active instance while its Actor and components are still alive.
        [[nodiscard]] ZE_ScriptStatus Stop(const ZE_ScriptStepDesc& step, ZE_ScriptDiagnostic* diagnostic = nullptr) noexcept;
        /// Replace affected instances atomically on the owner thread between updates.
        /// The validator checks source, schema, world lifetime and supersession
        /// before and after candidate preparation. Failure keeps old code active.
        [[nodiscard]] ZE_ScriptStatus Reload(const ZE_ScriptReloadRequest& request, ReloadValidator validate, void* context, ZE_ScriptDiagnostic* diagnostic = nullptr) noexcept;
        /// Destroy the world, or defer destruction until an active backend call returns.
        void                          Reset() noexcept;

    private:
        [[nodiscard]] size_t FindActiveInstance(ZE_ScriptInstanceId instance) const noexcept;

        struct InstanceIdentity
        {
            ZE_ScriptInstanceId Id     = 0;
            ZE_ScriptAssetId    Asset  = {};
            bool                Active = false;
        };
        Core::Containers::FixedArray<InstanceIdentity, MaxInstances> m_instances          = {};
        ZE_ScriptBackendAPI                                          m_api                = {};
        ZE_ScriptHostAPI                                             m_host               = {};
        ZE_ScriptBackendWorld*                                       m_world              = nullptr;
        ZE_ScriptWorldId                                             m_world_id           = 0;
        uint64_t                                                     m_request_generation = 0;
        size_t                                                       m_instance_count     = 0;
        bool                                                         m_admitted           = false;
        bool                                                         m_activated          = false;
        bool                                                         m_failed             = false;
        bool                                                         m_busy               = false;
        bool                                                         m_reset_pending      = false;
    };
} // namespace ZEngine::Gameplay
