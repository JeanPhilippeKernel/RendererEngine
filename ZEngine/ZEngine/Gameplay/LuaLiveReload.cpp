#include <ZEngine/Gameplay/LuaWorldBehavior.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Logging/Logger.h>
#include <ZEngine/Profiling/Profiling.h>
#include <chrono>
#include <limits>
#include <string_view>

namespace ZEngine::Gameplay
{
    static constexpr auto LuaReloadRetryDelay = std::chrono::milliseconds(500);

    static bool           SameReferences(const LuaEntityReferenceSchema& left, const LuaEntityReferenceSchema& right) noexcept
    {
        if (left.Count != right.Count)
        {
            return false;
        }
        for (size_t i = 0; i < left.Count; ++i)
        {
            if (left.Names[i] != right.Names[i])
            {
                return false;
            }
        }
        return true;
    }

    static bool SameNumbers(const LuaNumberSchema& left, const LuaNumberSchema& right) noexcept
    {
        if (left.Count != right.Count)
        {
            return false;
        }
        for (size_t i = 0; i < left.Count; ++i)
        {
            const auto& a = left.Entries[i];
            const auto& b = right.Entries[i];
            if (a.Name != b.Name || a.Default != b.Default || a.Min != b.Min || a.Max != b.Max)
            {
                return false;
            }
        }
        return true;
    }

    static bool SameActions(const LuaActionMap& left, const LuaActionMap& right) noexcept
    {
        if (left.Count != right.Count)
        {
            return false;
        }
        for (size_t i = 0; i < left.Count; ++i)
        {
            const auto& a = left.Entries[i];
            const auto& b = right.Entries[i];
            if (a.Name != b.Name || a.Positive != b.Positive || a.Negative != b.Negative)
            {
                return false;
            }
        }
        return true;
    }

    static bool SameManifest(const LuaProjectCatalog& left, const LuaProjectCatalog& right) noexcept
    {
        if (left.Status != LuaProjectStatus::Loaded || right.Status != LuaProjectStatus::Loaded || left.ManifestUUID != right.ManifestUUID || left.Manifest.Count != right.Manifest.Count || !SameActions(left.Manifest.Actions, right.Manifest.Actions))
        {
            return false;
        }
        for (size_t i = 0; i < left.Manifest.Count; ++i)
        {
            const auto& a = left.Manifest.Behaviors[i];
            const auto& b = right.Manifest.Behaviors[i];
            if (a.Name != b.Name || a.Script != b.Script || !SameReferences(a.References, b.References) || !SameNumbers(a.Numbers, b.Numbers))
            {
                return false;
            }
        }
        return true;
    }

    static bool SameAvailability(const LuaProjectCatalog& left, const LuaProjectCatalog& right) noexcept
    {
        for (size_t i = 0; i < left.Manifest.Count; ++i)
        {
            if (left.Scripts[i] != right.Scripts[i])
            {
                return false;
            }
        }
        return true;
    }

    static bool ComponentHeader(std::string_view source, std::string_view& header) noexcept
    {
        constexpr std::string_view prefix = "--[[zengine-component";
        header                            = {};
        if (!source.starts_with(prefix))
        {
            return true;
        }
        const auto end = source.find("]]", prefix.size());
        if (end == source.npos || end > MaxLuaManifestBytes)
        {
            return false;
        }
        header = source.substr(0, end + 2);
        return true;
    }

    namespace Detail
    {
        void CaptureLuaLiveReload(LuaWorldState& state, const LuaProjectSources& project, const LuaWorldBindings& bindings, std::span<const LuaWorldSource> cooked, std::span<const std::string_view> admitted, std::span<const uuids::uuid> scripts) noexcept
        {
            if (project.Catalog.Status != LuaProjectStatus::Loaded || bindings.Count != state.Count || admitted.size() != state.Count || scripts.size() != state.Count || (!cooked.empty() && cooked.size() != state.Count) || !SameActions(state.Actions, project.Catalog.Manifest.Actions))
            {
                return;
            }
            for (size_t i = 0; i < state.Count; ++i)
            {
                const auto& binding     = *bindings.Entries[i].Component;
                const auto* declaration = project.Catalog.Manifest.Find(binding.Behavior.data());
                if (!declaration || project.Catalog.BindingError(binding.ManifestUUID, binding.Behavior.data()) || declaration->Script != scripts[i] || project.Find(binding.ManifestUUID, binding.Behavior.data()) != admitted[i] || !SameReferences(declaration->References, state.ReferenceSchemas[i]) || (!cooked.empty() && !SameNumbers(declaration->Numbers, cooked[i].Numbers)))
                {
                    return;
                }
            }
            auto&            snapshot = state.Reload;
            constexpr size_t capacity = MaxLuaBehaviors * MaxLuaSourceBytes;
            snapshot.Storage.Initialize(capacity, 0, "LuaLiveReloadSources");
            auto* storage = snapshot.Storage.m_memory ? static_cast<char*>(snapshot.Storage.AllocateNoZero(capacity, alignof(char))) : nullptr;
            if (!storage)
            {
                snapshot.Storage.Shutdown();
                return;
            }
            for (size_t i = 0; i < project.Catalog.Manifest.Count; ++i)
            {
                snapshot.Sources[i] = storage + i * MaxLuaSourceBytes;
                const auto text     = project.Text[i];
                if (text.size() > MaxLuaSourceBytes || (text.size() && Helpers::secure_memcpy(snapshot.Sources[i], MaxLuaSourceBytes, text.data(), text.size()) != Helpers::MEMORY_OP_SUCCESS))
                {
                    snapshot.Storage.Shutdown();
                    snapshot.Sources = {};
                    return;
                }
                snapshot.Sizes[i] = text.size();
            }
            snapshot.Catalog  = project.Catalog;
            snapshot.Names    = project.Names;
            snapshot.Captured = true;
        }
    } // namespace Detail

    struct LuaReloadValidation
    {
        const LuaLiveReloadPoll*     Poll     = nullptr;
        const LuaLiveReloadSnapshot* Snapshot = nullptr;
        const LuaWorldState*         State    = nullptr;
        const ECS::Scene*            World    = nullptr;
        uuids::uuid                  Asset    = {};
        std::string_view             Source   = {};
        std::string_view             Name     = {};
    };

    static bool LiveWorldIntact(const LuaWorldState& state, const ECS::Scene& world) noexcept
    {
        if (state.BoundWorld != &world || state.ActiveStep)
        {
            return false;
        }
        for (size_t i = 0; i < state.Count; ++i)
        {
            if (state.Retired[i])
            {
                continue;
            }
            const auto  entity  = state.Targets[i];
            const auto* binding = world.IsAlive(entity) ? world.GetComponent<ECS::Components::LuaBehaviorComponent>(entity) : nullptr;
            if (!binding || binding->ManifestUUID != state.Reload.Catalog.ManifestUUID || binding->Behavior != state.BehaviorNames[i] || world.ComponentLifetime<ECS::Components::LuaBehaviorComponent>(entity) != state.BehaviorLifetimes[i] || world.ComponentLifetime<ECS::Components::TransformComponent>(entity) != state.TransformLifetimes[i])
            {
                return false;
            }
            for (size_t j = 0; j < state.ReferenceSchemas[i].Count; ++j)
            {
                const auto target = state.Tracked[i][j];
                if (world.IsAlive(target) && world.ComponentLifetime<ECS::Components::TransformComponent>(target) != state.ReferenceTransformLifetimes[i][j])
                {
                    return false;
                }
            }
        }
        return true;
    }

    static bool ValidateLuaReload(void* opaque, const ZE_ScriptReloadRequest&) noexcept
    {
        ZENGINE_PROFILE_SCOPE("Gameplay.LuaReload.Validate");
        const auto& validation = *static_cast<const LuaReloadValidation*>(opaque);
        const auto& poll       = *validation.Poll;
        if (!poll.IsCurrent(poll.Context, poll.WatchRevision) || !LiveWorldIntact(*validation.State, *validation.World))
        {
            return false;
        }
        const auto current = ReadLuaProjectSources(*poll.Project.Context, poll.Project.Manifest);
        if (!SameManifest(validation.Snapshot->Catalog, current.Catalog) || !SameAvailability(validation.Snapshot->Catalog, current.Catalog))
        {
            return false;
        }
        for (size_t i = 0; i < current.Catalog.Manifest.Count; ++i)
        {
            if (current.Catalog.Manifest.Behaviors[i].Script == validation.Asset && (current.Text[i] != validation.Source || std::string_view(current.Names[i].CStr(), current.Names[i].Length()) != validation.Name))
            {
                return false;
            }
        }
        return poll.IsCurrent(poll.Context, poll.WatchRevision) && LiveWorldIntact(*validation.State, *validation.World);
    }

    static void ReportLuaReload(LuaLiveReloadSnapshot& snapshot, uint64_t revision, Logging::LogLevel severity, std::string_view message) noexcept
    {
        if (snapshot.ReportedRevision != revision)
        {
            Logging::Logger::Log(Logging::LogChannel::GAME, severity, fmt::format("Lua live reload: {}", message));
            snapshot.ReportedRevision = revision;
        }
    }

    void MaintainLuaWorld(LuaWorldState& state, ECS::Scene& world, const LuaLiveReloadPoll& poll) noexcept
    {
        if (!state.Count)
        {
            return;
        }
        auto& snapshot = state.Reload;
        if (!snapshot.Captured || !poll.Project.Context || !poll.Project.Manifest.IsValid() || !poll.IsCurrent || !poll.WatchCovered || !poll.WatchRevision)
        {
            if (!snapshot.CoverageReported)
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::WARN, "Lua live reload is unavailable: the Play source snapshot or watcher coverage could not be verified.");
                snapshot.CoverageReported = true;
            }
            return;
        }
        snapshot.CoverageReported = false;
        if (poll.WatchRevision == snapshot.SeenRevision || std::chrono::steady_clock::now() < snapshot.RetryAfter || !poll.IsCurrent(poll.Context, poll.WatchRevision))
        {
            return;
        }
        ZENGINE_PROFILE_SCOPE("Gameplay.LuaReload.Maintain");
        if (!LiveWorldIntact(state, world))
        {
            ReportLuaReload(snapshot, poll.WatchRevision, Logging::LogLevel::WARN, "A scripted Actor or component changed; stop and restart Play.");
            snapshot.SeenRevision = poll.WatchRevision;
            return;
        }
        snapshot.RetryAfter = std::chrono::steady_clock::now() + LuaReloadRetryDelay;
        const auto project  = ReadLuaProjectSources(*poll.Project.Context, poll.Project.Manifest);
        if (project.Catalog.Status != LuaProjectStatus::Loaded || !SameAvailability(snapshot.Catalog, project.Catalog))
        {
            ReportLuaReload(snapshot, poll.WatchRevision, Logging::LogLevel::WARN, "Script files or identities are unavailable; the running versions remain active and will be retried.");
            return;
        }
        if (!SameManifest(snapshot.Catalog, project.Catalog))
        {
            ReportLuaReload(snapshot, poll.WatchRevision, Logging::LogLevel::WARN, "Gameplay manifest or field schema changed; stop and restart Play.");
            snapshot.SeenRevision = poll.WatchRevision;
            return;
        }
        if (!poll.IsCurrent(poll.Context, poll.WatchRevision))
        {
            return;
        }
        Core::Containers::FixedArray<uuids::uuid, MaxLuaInstances> processed        = {};
        size_t                                                     processed_count  = 0;
        bool                                                       failed           = false;
        bool                                                       restart_required = false;
        for (size_t i = 0; i < state.Count; ++i)
        {
            if (state.Retired[i])
            {
                continue;
            }
            const auto* declaration = snapshot.Catalog.Manifest.Find(state.BehaviorNames[i].data());
            if (!declaration)
            {
                failed           = true;
                restart_required = true;
                break;
            }
            bool already_processed = false;
            for (size_t j = 0; j < processed_count; ++j)
            {
                already_processed = already_processed || processed[j] == declaration->Script;
            }
            if (already_processed)
            {
                continue;
            }
            processed[processed_count++]  = declaration->Script;
            const size_t           index  = static_cast<size_t>(declaration - snapshot.Catalog.Manifest.Behaviors.data());
            const auto             source = project.Text[index];
            const std::string_view previous{snapshot.Sources[index], snapshot.Sizes[index]};
            const std::string_view name{project.Names[index].CStr(), project.Names[index].Length()};
            const std::string_view previous_name{snapshot.Names[index].CStr(), snapshot.Names[index].Length()};
            if (source == previous && name == previous_name)
            {
                continue;
            }
            std::string_view old_header = {};
            std::string_view new_header = {};
            if (!ComponentHeader(previous, old_header) || !ComponentHeader(source, new_header) || old_header != new_header)
            {
                ReportLuaReload(snapshot, poll.WatchRevision, Logging::LogLevel::WARN, "Script component declarations changed; stop and restart Play.");
                failed           = true;
                restart_required = true;
                break;
            }
            if (!StartLuaWorld(state, world) || snapshot.RequestGeneration == (std::numeric_limits<uint64_t>::max)())
            {
                failed           = true;
                restart_required = true;
                break;
            }
            ZE_ScriptReloadRequest request = {};
            request.struct_size            = sizeof(request);
            request.world                  = state.WorldId;
            request.request_generation     = ++snapshot.RequestGeneration;
            request.source_revision        = poll.WatchRevision;
            const auto bytes               = declaration->Script.as_bytes();
            for (size_t j = 0; j < ZE_SCRIPT_UUID_SIZE; ++j)
            {
                request.asset.bytes[j] = static_cast<uint8_t>(bytes[j]);
            }
            request.code_format                                    = {ZE_LUA_SCRIPT_FORMAT, sizeof(ZE_LUA_SCRIPT_FORMAT) - 1};
            request.code                                           = {reinterpret_cast<const uint8_t*>(source.data()), source.size()};
            request.source_name                                    = {name.data(), name.size()};
            LuaReloadValidation validation                         = {&poll, &snapshot, &state, &world, declaration->Script, source, name};
            char                text[LuaBackendDiagnosticCapacity] = {};
            ZE_ScriptDiagnostic diagnostic                         = {.struct_size = sizeof(diagnostic), .data = text, .capacity = sizeof(text)};
            state.LifecycleLogging                                 = true;
            const auto result                                      = state.Script.Reload(request, ValidateLuaReload, &validation, &diagnostic);
            state.LifecycleLogging                                 = false;
            if (result != ZE_SCRIPT_OK)
            {
                ReportLuaReload(snapshot, poll.WatchRevision, Logging::LogLevel::WARN, fmt::format("Script {}: {} The running version remains active.", declaration->Name.data(), text[0] ? text : "The source changed during preparation."));
                failed           = true;
                restart_required = result == ZE_SCRIPT_RESTART_REQUIRED;
                break;
            }
            for (size_t j = 0; j < snapshot.Catalog.Manifest.Count; ++j)
            {
                if (snapshot.Catalog.Manifest.Behaviors[j].Script == declaration->Script)
                {
                    const auto text_source = project.Text[j];
                    if (text_source.size())
                    {
                        (void) Helpers::secure_memcpy(snapshot.Sources[j], MaxLuaSourceBytes, text_source.data(), text_source.size());
                    }
                    snapshot.Sizes[j] = text_source.size();
                    snapshot.Names[j] = project.Names[j];
                }
            }
            Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::INFO, fmt::format("Lua script {} reloaded; affected script-local state was reset.", declaration->Name.data()));
        }
        if (!failed || restart_required)
        {
            snapshot.SeenRevision = poll.WatchRevision;
        }
    }
} // namespace ZEngine::Gameplay
