#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Core/VFS/Meta/MetaFileData.h>
#include <ZEngine/Core/VFS/Registry/AssetIndex.h>
#include <ZEngine/Rendering/Materials/MaterialShading.h>

namespace Tetragrama::Panels
{
    /// One bounded worker. The VFS remains borrowed until workers have joined.
    class MaterialShadingJob
    {
    public:
        using Submitter = bool (*)(void*, void*, void (*)(void*));
        enum class Result : uint8_t
        {
            Idle,
            Pending,
            Updated,
            Saved,
            SavedReloadRequired,
            Failed
        };
        [[nodiscard]] bool Request(ZEngine::Core::VFS::IVFSContext& vfs, const ZEngine::Core::VFS::VFSPath& path, ZEngine::Rendering::Materials::ShadingModel mode);
        void               SetSubmitter(Submitter submit, void* context = nullptr);
        Result             Poll();
        void               Close();
        void               ShutdownAfterWorkersJoined();

    private:
        static void                                 Run(void* context);
        static void                                 Reload(void* context);
        static bool                                 Submit(void* context, void* work, void (*run)(void*));
        void                                        FinishPublication();
        void                                        RollbackStale();
        PaddedAtomic<bool>                          m_done           = {};
        PaddedAtomic<bool>                          m_cancelled      = {};
        ZEngine::Core::VFS::IVFSContext*            m_vfs            = nullptr;
        ZEngine::Core::VFS::VFSImportPublication    m_publication    = {};
        uint64_t                                    m_hash           = 0;
        Submitter                                   m_submit         = &Submit;
        void*                                       m_submit_context = nullptr;
        ZEngine::Core::Memory::ArenaAllocator       m_scratch        = {};
        ZEngine::Core::VFS::VFSPath                 m_path           = {};
        ZEngine::Core::VFS::AssetRecordSnapshot     m_expected       = {};
        ZEngine::Core::VFS::MetaFileData            m_meta           = {};
        ZEngine::Rendering::Materials::ShadingModel m_mode           = ZEngine::Rendering::Materials::ShadingModel::Lit;
        Result                                      m_result         = Result::Idle;
        bool                                        m_pending        = false;
        bool                                        m_closed         = false;
        bool                                        m_reloading      = false;
    };
} // namespace Tetragrama::Panels
