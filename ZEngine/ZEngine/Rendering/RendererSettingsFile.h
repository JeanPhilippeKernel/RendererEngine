#pragma once
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Rendering/RendererSettings.h>

namespace ZEngine::Rendering
{
    // Reads and atomically writes the project-owned Settings/Renderer.json.
    // NotFound means the caller may use defaults; other failures preserve output.
    [[nodiscard]] Core::VFS::VFSResult<void> LoadRendererSettings(Core::VFS::IVFSContext& project, RendererSettings* output);
    // Missing project settings use engine defaults; malformed files still fail.
    [[nodiscard]] Core::VFS::VFSResult<void> LoadRendererSettingsOrDefaults(Core::VFS::IVFSContext& project, RendererSettings* output);
    [[nodiscard]] Core::VFS::VFSResult<void> SaveRendererSettings(Core::VFS::IVFSContext& project, const RendererSettings& settings);
    // The caller retains a publication lease on the project's Settings directory.
    [[nodiscard]] Core::VFS::VFSResult<void> SaveRendererSettings(Core::VFS::VFSPublicationRootLease& settings_root, const RendererSettings& settings);
} // namespace ZEngine::Rendering
