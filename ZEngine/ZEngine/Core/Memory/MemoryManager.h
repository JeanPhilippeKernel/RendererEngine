#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Profiling/MemoryProfiler.h>

namespace ZEngine::Core::Memory
{

    struct SubArenaConfig
    {
        cstring  Name      = nullptr;
        uint64_t SizeBytes = 0u;
    };

    struct MemoryBudgetConfig
    {
        // Process-lifetime engine/application objects that exist before a subsystem
        // owner is available (window, EngineContext, application state, scheduler).
        SubArenaConfig                   Bootstrap        = {};
        SubArenaConfig                   AudioEngine      = {};
        SubArenaConfig                   AnimationManager = {};
        SubArenaConfig                   AssetManager     = {};
        SubArenaConfig                   ECSScene         = {};
        SubArenaConfig                   Logging          = {};
        SubArenaConfig                   VirtualFS        = {};
        SubArenaConfig                   VulkanDevice     = {};
        SubArenaConfig                   ImportPipeline   = {}; // importers + renderer resource uploads
        SubArenaConfig                   UIContext        = {};
        // Editor-only persistent state: editor scene, viewport tools, and panel layer.
        // This remains zero for game and server profiles.
        SubArenaConfig                   EditorContext    = {};
        // Two independent scene-load slots allow a serializer worker to prepare a
        // replacement scene while the active deserialized scene remains readable.
        SubArenaConfig                   EditorSceneLoadA = {};
        SubArenaConfig                   EditorSceneLoadB = {};
        SubArenaConfig                   Swapchain        = {};
        SubArenaConfig                   ShaderCache      = {};
        SubArenaConfig                   Serializer       = {};
        SubArenaConfig                   Network          = {};
        SubArenaConfig                   Input            = {};

        // Returns the total virtual capacity reserved by all SubArenaConfig entries.
        // Physical pages are committed lazily when an arena allocates from them.
        [[nodiscard]] uint64_t           TotalCapacity() const;

        // Validates that the sum of all SizeBytes fields does not exceed total_available_bytes.
        // Returns false and logs the overage if the budget is exceeded.
        [[nodiscard]] bool               Validate(uint64_t total_available_bytes) const;

        inline static MemoryBudgetConfig Default()
        {
            MemoryBudgetConfig cfg = {};
            cfg.Bootstrap          = {"Bootstrap", ZMega(32ULL)};
            cfg.AudioEngine        = {"AudioEngine", ZMega(128ULL)};
            cfg.AnimationManager   = {"AnimationManager", ZMega(256ULL)};
            cfg.AssetManager       = {"AssetManager", ZGiga(1ULL)};
            cfg.ECSScene           = {"ECSScene", ZMega(512ULL)};
            cfg.Logging            = {"Logging", ZMega(8ULL)};
            cfg.VirtualFS          = {"VirtualFS", ZMega(64ULL)};
            cfg.VulkanDevice       = {"VulkanDevice", ZGiga(1ULL)};
            // 4 GiB covers the persistent importer arenas plus the bounded
            // per-worker CPU decode slabs used to upload imported resources.
            cfg.ImportPipeline     = {"ImportPipeline", ZGiga(4ULL)};
            cfg.UIContext          = {"UIContext", ZMega(64ULL)};
            cfg.Swapchain          = {"Swapchain", ZMega(8ULL)};
            cfg.ShaderCache        = {"ShaderCache", ZMega(64ULL)};
            cfg.Serializer         = {"Serializer", ZMega(256ULL)};
            cfg.Network            = {"Network", ZMega(64ULL)};
            cfg.Input              = {"Input", ZMega(4ULL)};

            return cfg;
        }

        // Returns a reduced budget for dedicated server builds (no GPU, no audio, no UI).
        inline static MemoryBudgetConfig Server()
        {
            auto cfg                   = Default();
            cfg.AudioEngine.SizeBytes  = 0ull;
            cfg.UIContext.SizeBytes    = 0ull;
            cfg.VulkanDevice.SizeBytes = 0ull;
            cfg.Network.SizeBytes      = 0ull;

            return cfg;
        }

        // Returns a calibrated budget for tool / editor builds. The editor does not
        // materialize the legacy animation, swapchain, shader-cache, or serializer
        // roots; their capacity is reassigned to the measured persistent owners.
        inline static MemoryBudgetConfig Editor()
        {
            auto cfg                       = Default();
            cfg.AudioEngine.SizeBytes      = 0ull;
            cfg.Network.SizeBytes          = 0ull;
            cfg.AnimationManager.SizeBytes = 0ull;
            cfg.Swapchain.SizeBytes        = 0ull;
            cfg.ShaderCache.SizeBytes      = 0ull;
            cfg.Serializer.SizeBytes       = 0ull;
            // SampleProject with its atmosphere and both representative meshes
            // peaked at 788.9 MiB. 1.25 GiB leaves approximately 38% headroom.
            cfg.AssetManager.SizeBytes     = ZMega(1280ULL);
            cfg.UIContext.SizeBytes        = ZMega(128ULL);
            // The active editor scene reserves 200 MiB from this owner. Separate
            // scene-load owners below keep replacement deserialization bounded.
            // The same workload peaked at 209.2 MiB; 320 MiB leaves approximately
            // 35% headroom instead of crossing the 80% profiler watermark.
            cfg.EditorContext              = {"EditorContext", ZMega(320ULL)};
            cfg.EditorSceneLoadA           = {"EditorSceneLoadA", ZMega(200ULL)};
            cfg.EditorSceneLoadB           = {"EditorSceneLoadB", ZMega(200ULL)};

            return cfg;
        }
    };

    struct MemoryManager
    {
        struct ReservationSnapshot
        {
            uint64_t UsableBytes   = 0;
            uint64_t ReservedBytes = 0;
            uint64_t TrackingBytes = 0;
            uint32_t Owners        = 0;
        };
        // Configured application runs reserve each named budget independently.
        // MainArena is retained only for unconfigured allocator/unit-test use.
        ArenaAllocator         MainArena      = {};
        // The sole long-lived owner created automatically during Initialize. It is
        // intentionally small and exists before logging, VFS, or device state.
        ArenaAllocator         BootstrapArena = {};
        MemoryBudgetConfig     Budget         = {};

        void                   Initialize(uint64_t buffer_size, const MemoryBudgetConfig& config);
        void                   CreateBudgetedArena(const SubArenaConfig& config, ArenaAllocator* result);
        /// Owner-thread snapshot of independent roots, or the single root in
        /// unconfigured mode. Sub-arenas are already included in their root.
        [[nodiscard]] bool     GetReservationSnapshot(ReservationSnapshot* output) const noexcept;
        /// Sum page-rounded native reservations and tracker storage for every
        /// configured root, including owners not yet materialized.
        [[nodiscard]] bool     GetConfiguredReservationSnapshot(ReservationSnapshot* output) const noexcept;
        /// True when the complete arena range belongs to one tracked root.
        [[nodiscard]] bool     OwnsArena(const ArenaAllocator* arena) const noexcept;
        [[nodiscard]] uint64_t ReservationCeiling() const noexcept
        {
            return m_reservation_ceiling;
        }
        [[nodiscard]] size_t NativePageSize() const noexcept
        {
            return m_page_size;
        }
        void Shutdown();

    private:
        static constexpr uint32_t MaxOwnedArenas = 32;

        void                      RegisterOwnedArena(ArenaAllocator* arena);

        ArenaAllocator*           m_owned_arenas[MaxOwnedArenas] = {};
        uint32_t                  m_owned_arena_count            = 0;
        size_t                    m_page_size                    = 0;
        bool                      m_uses_independent_owners      = false;
        uint64_t                  m_reservation_ceiling          = 0;
    };
} // namespace ZEngine::Core::Memory
