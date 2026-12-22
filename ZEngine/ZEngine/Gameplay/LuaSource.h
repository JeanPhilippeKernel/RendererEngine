#pragma once
#include <ZEngine/ECS/EntityID.h>
#include <ZEngine/ECS/RuntimeBehaviorResources.h>
#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <ZEngine/Helpers/UTF8.h>
#include <string_view>

namespace ZEngine::Gameplay
{
    inline constexpr size_t           MaxLuaSourceBytes  = 64 * 1024;
    inline constexpr std::string_view LuaWorldSourceType = "zengine.lua.world.v2";

    struct LuaWorldSource
    {
        ECS::EntityID            Target     = {};
        std::string_view         Source     = {};
        const LuaActionMap*      Actions    = nullptr; // Shared per scene; borrowed for preparation only.
        LuaEntityReferenceSchema References = {};
        LuaNumberSchema          Numbers    = {};
        uuids::uuid              Script     = {};
    };

    [[nodiscard]] inline ECS::RuntimeBehaviorResources LuaResources(std::span<const LuaWorldSource> sources) noexcept
    {
        return sources.empty() ? ECS::RuntimeBehaviorResources{} : ECS::RuntimeBehaviorResources{LuaWorldSourceType, sources.data(), sources.size()};
    }

    [[nodiscard]] inline bool IsLuaSourceText(std::string_view source) noexcept
    {
        return !source.empty() && source.size() <= MaxLuaSourceBytes && source.front() != '\x1b' && Helpers::IsValidUTF8(source.data(), source.size());
    }
} // namespace ZEngine::Gameplay
