#pragma once
#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/Gameplay/LuaProjectSources.h>
#include <string_view>
#include <utility>

namespace ZEngine::Core::VFS
{
    struct IVFSContext;
}

namespace Tetragrama
{
    enum class LuaAuthoringOperation : uint8_t
    {
        CreateBehavior,
        RegisterScript,
        SyncScripts,
        AddReference,
        SetNumber,
        SetAction,
    };

    struct LuaAuthoringEdit
    {
        std::string_view      Behavior    = {};
        std::string_view      Name        = {};
        std::string_view      PositiveKey = {};
        std::string_view      NegativeKey = {};
        float                 Default     = 0.f;
        float                 Min         = 0.f;
        float                 Max         = 1.f;
        LuaAuthoringOperation Operation   = LuaAuthoringOperation::CreateBehavior;
        std::string_view      ScriptPath  = {};
    };

    struct LuaComponentSource
    {
        ZEngine::Core::VFS::VFSPath         Path = {};
        ZEngine::Gameplay::LuaReferenceName Name = {};
    };

    struct LuaComponentSources
    {
        [[nodiscard]] bool Add(LuaComponentSource&& source) noexcept
        {
            if (Count == Entries.size())
            {
                return false;
            }
            Entries[Count++] = std::move(source);
            return true;
        }
        [[nodiscard]] size_t size() const noexcept
        {
            return Count;
        }
        [[nodiscard]] bool empty() const noexcept
        {
            return Count == 0;
        }
        [[nodiscard]] LuaComponentSource* begin() noexcept
        {
            return Entries.data();
        }
        [[nodiscard]] LuaComponentSource* end() noexcept
        {
            return Entries.data() + Count;
        }
        [[nodiscard]] const LuaComponentSource* begin() const noexcept
        {
            return Entries.data();
        }
        [[nodiscard]] const LuaComponentSource* end() const noexcept
        {
            return Entries.data() + Count;
        }
        [[nodiscard]] LuaComponentSource& operator[](size_t index) noexcept
        {
            return Entries[index];
        }
        [[nodiscard]] const LuaComponentSource& operator[](size_t index) const noexcept
        {
            return Entries[index];
        }

    private:
        ZEngine::Core::Containers::FixedArray<LuaComponentSource, ZEngine::Gameplay::MaxLuaProjectEntries> Entries = {};
        size_t                                                                                             Count   = 0;
    };

    /// Discover Lua script assets in the mounted project through the VFS.
    [[nodiscard]] LuaComponentSources DiscoverLuaComponents(ZEngine::Core::VFS::IVFSContext& vfs) noexcept;

    /// Edit the conventional catalog under the project mounted at /.
    /// Returns a null message on success; never executes Lua or edits a scene attachment.
    [[nodiscard]] cstring             ApplyLuaAuthoringEdit(ZEngine::Core::VFS::IVFSContext&, const LuaAuthoringEdit&) noexcept;
} // namespace Tetragrama
