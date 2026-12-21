#include <ZEngine/Cook/CookAdapterSupport.h>
#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <algorithm>

namespace ZEngine::Cook
{
    namespace VFS = Core::VFS;

    namespace
    {
        constexpr cstring Format         = "lua-source-v1";
        constexpr cstring ManifestFormat = "lua-gameplay-v1-json";

        template <CookAssetKind Kind>
        VFS::VFSResult<void> CaptureText(const CookAssetInput& input, ICookAllocator& scratch, CookStage stage, CookDiagnostics* diagnostics, CookWorkspace& workspace, Core::Containers::ArrayView<uint8_t>* bytes, Digest256* metadata_key)
        {
            constexpr bool manifest = Kind == CookAssetKind::GameplayManifest;
            const auto     metadata = Detail::ValidateAdapterInput(scratch, input, Kind, stage, diagnostics, metadata_key);
            if (metadata.Failed())
            {
                return metadata;
            }
            if (std::string_view(input.Metadata->Data.ImporterName) != (manifest ? Gameplay::LuaManifestImporter : Gameplay::LuaScriptImporter))
            {
                return Detail::AdapterFailure(input, stage, diagnostics, CookDiagnosticCode::InvalidMetadata, VFS::VFSError::Corrupted, "Lua asset sidecar has the wrong importer.");
            }
            const auto size = input.Artifact->Size();
            if (!size || size > std::min<uint64_t>(input.Limits->MaxEncodedAssetBytes, manifest ? Gameplay::MaxLuaManifestBytes : Gameplay::MaxLuaSourceBytes))
            {
                return Detail::AdapterFailure(input, stage, diagnostics, CookDiagnosticCode::InvalidAsset, VFS::VFSError::SizeLimitExceeded, "Lua source must be nonempty and within the source byte limit.");
            }
            const auto allocated = workspace.Initialize(scratch, static_cast<size_t>(size), CookMemoryCategory::Codecs);
            if (allocated.Failed())
            {
                return allocated;
            }
            *bytes = {static_cast<uint8_t*>(workspace.Arena()->AllocateNoZero(static_cast<size_t>(size), alignof(uint8_t))), static_cast<size_t>(size)};
            if (!bytes->data())
            {
                return VFS::VFSResult<void>::Fail(VFS::VFSError::OutOfMemory);
            }
            const auto read = ReadCookCapturedRange(*input.Artifact, 0, *bytes);
            if (read.Failed())
            {
                return read;
            }
            if (!Gameplay::IsLuaSourceText({reinterpret_cast<const char*>(bytes->data()), bytes->size()}))
            {
                return Detail::AdapterFailure(input, stage, diagnostics, CookDiagnosticCode::InvalidAsset, VFS::VFSError::Corrupted, "Lua source must be UTF-8 text, not bytecode.");
            }
            CookMemoryCharge fixed   = {};
            const auto       charged = scratch.TryCharge(Core::Hash::SHA256::FixedWorkingBytes() + sizeof(Digest256) + sizeof(fixed), CookMemoryCategory::Codecs, &fixed);
            if (charged.Failed())
            {
                return charged;
            }
            Core::Hash::SHA256 hash   = {};
            Digest256          digest = {};
            if (hash.Update({bytes->data(), bytes->size()}).Failed() || hash.Finalize(&digest).Failed() || digest != input.Artifact->Digest())
            {
                return Detail::AdapterFailure(input, stage, diagnostics, CookDiagnosticCode::InvalidAsset, VFS::VFSError::Corrupted, "Lua source does not match its captured digest.");
            }
            return VFS::VFSResult<void>::Ok();
        }

        VFS::VFSResult<void> Inspect(const void*, const CookAssetInput& input, ICookAllocator& scratch, CookAssetInspection* output, CookDiagnostics* diagnostics)
        {
            if (!output)
            {
                return VFS::VFSResult<void>::Fail(VFS::VFSError::InvalidPath);
            }
            CookWorkspace                        workspace    = {};
            Core::Containers::ArrayView<uint8_t> bytes        = {};
            Digest256                            metadata_key = {};
            const auto                           read         = CaptureText<CookAssetKind::LuaScript>(input, scratch, CookStage::Discover, diagnostics, workspace, &bytes, &metadata_key);
            return read.Failed() ? read : output->Assign(Format, input.Artifact->Digest(), metadata_key, {}, scratch);
        }

        VFS::VFSResult<void> Encode(const void*, const CookAssetInput& input, Core::Containers::ArrayView<const CookResolvedDependency> dependencies, CookTarget target, ICookByteSink& sink, ICookAllocator& scratch, CookDiagnostics* diagnostics)
        {
            if (target != CookTarget::DesktopVulkanLE64 || dependencies.size())
            {
                return VFS::VFSResult<void>::Fail(VFS::VFSError::Unsupported);
            }
            CookWorkspace                        workspace    = {};
            Core::Containers::ArrayView<uint8_t> bytes        = {};
            Digest256                            metadata_key = {};
            const auto                           read         = CaptureText<CookAssetKind::LuaScript>(input, scratch, CookStage::Encode, diagnostics, workspace, &bytes, &metadata_key);
            return read.Failed() ? read : sink.Write({bytes.data(), bytes.size()});
        }

        VFS::VFSResult<void> ProcessManifest(const CookAssetInput& input, ICookAllocator& scratch, CookStage stage, CookDiagnostics* diagnostics, CookAssetInspection* inspection, Core::Containers::ArrayView<const CookResolvedDependency> resolved, ICookByteSink* sink)
        {
            CookWorkspace                        workspace = {};
            Core::Containers::ArrayView<uint8_t> bytes     = {};
            Digest256                            metadata  = {};
            const auto                           read      = CaptureText<CookAssetKind::GameplayManifest>(input, scratch, stage, diagnostics, workspace, &bytes, &metadata);
            if (read.Failed())
            {
                return read;
            }
            using Edges             = Core::Containers::FixedArray<CookDependency, Gameplay::MaxLuaBehaviors>;
            CookMemoryCharge fixed  = {};
            const auto       charge = scratch.TryCharge(2 * sizeof(Gameplay::LuaBehaviorManifest) + sizeof(Core::Serialization::JSONReader) + sizeof(Edges) + Gameplay::MaxBehaviorNameBytes + 1 + sizeof(fixed), CookMemoryCategory::Codecs, &fixed);
            if (charge.Failed())
            {
                return charge;
            }
            Gameplay::LuaBehaviorManifest manifest = {};
            if (!Gameplay::ParseLuaBehaviorManifest({bytes.data(), bytes.size()}, manifest) || (!inspection && resolved.size() != manifest.Count))
            {
                return Detail::AdapterFailure(input, stage, diagnostics, CookDiagnosticCode::InvalidAsset, VFS::VFSError::Corrupted, "Invalid Lua gameplay manifest or resolved behavior list.");
            }
            Edges edges = {};
            for (size_t i = 0; i < manifest.Count; ++i)
            {
                const auto& entry = manifest.Behaviors[i];
                edges[i]          = {
                    .Identity = {CookAssetKind::LuaScript, entry.Script},
                      .Slot = entry.Name.data()
                };
                if (!inspection && (resolved[i].Slot != edges[i].Slot || resolved[i].Identity != edges[i].Identity))
                {
                    return Detail::AdapterFailure(input, stage, diagnostics, CookDiagnosticCode::InvalidAsset, VFS::VFSError::Corrupted, "Manifest behavior does not match the resolved Lua asset.");
                }
            }
            return inspection ? inspection->Assign(ManifestFormat, input.Artifact->Digest(), metadata, {edges.data(), manifest.Count}, scratch) : sink->Write({bytes.data(), bytes.size()});
        }

        VFS::VFSResult<void> InspectManifest(const void*, const CookAssetInput& input, ICookAllocator& scratch, CookAssetInspection* output, CookDiagnostics* diagnostics)
        {
            return output ? ProcessManifest(input, scratch, CookStage::Discover, diagnostics, output, {}, nullptr) : VFS::VFSResult<void>::Fail(VFS::VFSError::InvalidPath);
        }

        VFS::VFSResult<void> EncodeManifest(const void*, const CookAssetInput& input, Core::Containers::ArrayView<const CookResolvedDependency> dependencies, CookTarget target, ICookByteSink& sink, ICookAllocator& scratch, CookDiagnostics* diagnostics)
        {
            return target == CookTarget::DesktopVulkanLE64 ? ProcessManifest(input, scratch, CookStage::Encode, diagnostics, nullptr, dependencies, &sink) : VFS::VFSResult<void>::Fail(VFS::VFSError::Unsupported);
        }
    } // namespace

    CookAdapterFns CookLuaScriptAdapter() noexcept
    {
        return {CookAssetKind::LuaScript, 1, nullptr, Inspect, Encode};
    }

    CookAdapterFns CookLuaGameplayManifestAdapter() noexcept
    {
        return {CookAssetKind::GameplayManifest, 1, nullptr, InspectManifest, EncodeManifest};
    }
} // namespace ZEngine::Cook
