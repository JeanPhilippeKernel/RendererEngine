#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Serialization/JSONReader.h>
#include <ZEngine/Gameplay/LuaActionMap.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/UUID.h>
#include <algorithm>
#include <string_view>

namespace ZEngine::Gameplay
{
    inline constexpr uint64_t LuaManifestStructuredVersion = 3;
    inline constexpr size_t   MaxLuaBehaviors              = 16;
    inline constexpr size_t   MaxLuaManifestBytes          = 16 * 1024;
    inline constexpr cstring  LuaManifestImporter          = "LuaGameplayManifestImporter";
    inline constexpr cstring  LuaScriptImporter            = "LuaScriptImporter";

    [[nodiscard]] inline bool IsBehaviorName(std::string_view name) noexcept
    {
        const auto lower = [](char ch) { return ch >= 'a' && ch <= 'z'; };
        if (name.empty() || name.size() > MaxBehaviorNameBytes || !lower(name.front()))
        {
            return false;
        }
        bool start = false;
        for (char ch : name)
        {
            if (start && !lower(ch))
            {
                return false;
            }
            if (!lower(ch) && !(ch >= '0' && ch <= '9') && ch != '_' && ch != '.')
            {
                return false;
            }
            start = ch == '.';
        }
        return !start;
    }

    inline constexpr size_t MaxLuaEntityReferences = 4;
    inline constexpr size_t MaxLuaNumberParameters = 4;
    using LuaReferenceName                         = Core::Containers::FixedArray<char, MaxBehaviorNameBytes + 1>;

    struct LuaEntityReferenceSchema
    {
        Core::Containers::FixedArray<LuaReferenceName, MaxLuaEntityReferences> Names = {};
        size_t                                                                 Count = 0;
    };

    struct LuaNumberParameter
    {
        LuaReferenceName   Name    = {};
        float              Default = 0.f;
        float              Min     = 0.f;
        float              Max     = 0.f;

        [[nodiscard]] bool Accepts(float value) const noexcept
        {
            return value >= Min && value <= Max;
        }
    };

    struct LuaNumberSchema
    {
        Core::Containers::FixedArray<LuaNumberParameter, MaxLuaNumberParameters> Entries = {};
        size_t                                                                   Count   = 0;
    };

    struct LuaNumberValue
    {
        LuaReferenceName Name                                    = {};
        float            Value                                   = 0.f;

        bool             operator==(const LuaNumberValue&) const = default;
    };

    using LuaNumberValues = Core::Containers::FixedArray<LuaNumberValue, MaxLuaNumberParameters>;

    [[nodiscard]] inline bool ReadLuaNumberSchema(Core::Serialization::JSONReader& reader, LuaNumberSchema& output)
    {
        if (!reader.BeginObject())
        {
            return false;
        }
        LuaReferenceName             scratch = {};
        Core::Containers::StringView key     = {};
        while (reader.Member(scratch, &key))
        {
            if (output.Count == output.Entries.size() || !IsBehaviorName({key.data(), key.size()}) || !reader.BeginObject())
            {
                return false;
            }
            auto& param = output.Entries[output.Count++];
            if (Helpers::secure_memcpy(param.Name.data(), param.Name.size(), key.data(), key.size()) != Helpers::MEMORY_OP_SUCCESS)
            {
                return false;
            }
            bool has_default = false, has_min = false, has_max = false;
            while (reader.Member(scratch, &key))
            {
                if (key == "default" && !has_default)
                {
                    has_default = reader.Float32(&param.Default);
                }
                else if (key == "min" && !has_min)
                {
                    has_min = reader.Float32(&param.Min);
                }
                else if (key == "max" && !has_max)
                {
                    has_max = reader.Float32(&param.Max);
                }
                else
                {
                    return false;
                }
            }
            if (!has_default || !has_min || !has_max || param.Min >= param.Max || !param.Accepts(param.Default))
            {
                return false;
            }
            for (size_t i = 0; i + 1 < output.Count; ++i)
            {
                if (output.Entries[i].Name == param.Name)
                {
                    return false;
                }
            }
        }
        return true;
    }

    struct LuaBehaviorDeclaration
    {
        LuaEntityReferenceSchema                                     References = {};
        LuaNumberSchema                                              Numbers    = {};
        uuids::uuid                                                  Script     = {};
        Core::Containers::FixedArray<char, MaxBehaviorNameBytes + 1> Name       = {};
    };

    struct LuaBehaviorManifest
    {
        Core::Containers::FixedArray<LuaBehaviorDeclaration, MaxLuaBehaviors> Behaviors = {};
        LuaActionMap                                                          Actions   = {};
        size_t                                                                Count     = 0;

        [[nodiscard]] const LuaBehaviorDeclaration*                           Find(std::string_view name) const noexcept
        {
            const auto* end   = Behaviors.begin() + Count;
            const auto* entry = std::lower_bound(Behaviors.begin(), end, name, [](const auto& behavior, std::string_view key) { return std::string_view(behavior.Name.data()) < key; });
            return entry != end && name == entry->Name.data() ? entry : nullptr;
        }
    };

    // Closed JSON v1/v2/v3. No paths, game code or imports; parsing
    // neither executes Lua nor allocates. Failure leaves the caller's manifest intact.
    [[nodiscard]] inline bool ParseLuaBehaviorManifest(Core::Containers::ArrayView<const uint8_t> bytes, LuaBehaviorManifest& output)
    {
        if (!bytes.data() || !bytes.size() || bytes.size() > MaxLuaManifestBytes)
        {
            return false;
        }
        Core::Serialization::JSONReader                              reader(bytes);
        Core::Containers::FixedArray<char, MaxBehaviorNameBytes + 1> buffer         = {};
        Core::Containers::StringView                                 key            = {};
        LuaBehaviorManifest                                          pending        = {};
        uint64_t                                                     version        = 0;
        bool                                                         seen_behaviors = false, seen_actions = false, legacy = false, structured = false;
        if (!reader.BeginObject())
        {
            return false;
        }
        while (reader.Member(buffer, &key))
        {
            if (key == "version" && !version)
            {
                if (!reader.UInt64(&version) || version < 1 || version > LuaManifestStructuredVersion)
                {
                    return false;
                }
            }
            else if (key == "behaviors" && !seen_behaviors)
            {
                seen_behaviors = true;
                if (!reader.BeginObject())
                {
                    return false;
                }
                while (reader.Member(buffer, &key))
                {
                    if (pending.Count == pending.Behaviors.size() || !IsBehaviorName({key.data(), key.size()}))
                    {
                        return false;
                    }
                    auto& declaration = pending.Behaviors[pending.Count++];
                    if (Helpers::secure_memcpy(declaration.Name.data(), declaration.Name.size(), key.data(), key.size()) != Helpers::MEMORY_OP_SUCCESS)
                    {
                        return false;
                    }
                    const auto read_script = [&]() { return reader.String(buffer, &key) && Helpers::ParseCanonicalUUID(key.data(), key.size(), &declaration.Script); };
                    if (reader.PeekValueKind() != Core::Serialization::JSONValueKind::Object)
                    {
                        legacy = true;
                        if (!read_script())
                        {
                            return false;
                        }
                        continue;
                    }
                    structured = true;
                    if (!reader.BeginObject())
                    {
                        return false;
                    }
                    bool  seen_refs = false, seen_numbers = false;
                    auto& refs = declaration.References;
                    while (reader.Member(buffer, &key))
                    {
                        if (key == "script" && declaration.Script.is_nil())
                        {
                            if (!read_script())
                            {
                                return false;
                            }
                        }
                        else if (key == "entity_refs" && !seen_refs && reader.BeginArray())
                        {
                            seen_refs = true;
                            while (reader.Element())
                            {
                                if (refs.Count == refs.Names.size() || !reader.String(buffer, &key) || !IsBehaviorName({key.data(), key.size()}))
                                {
                                    return false;
                                }
                                for (size_t i = 0; i < refs.Count; ++i)
                                {
                                    if (std::string_view(refs.Names[i].data()) == std::string_view(key.data(), key.size()))
                                    {
                                        return false;
                                    }
                                }
                                auto& name = refs.Names[refs.Count++];
                                if (Helpers::secure_memcpy(name.data(), name.size(), key.data(), key.size()) != Helpers::MEMORY_OP_SUCCESS)
                                {
                                    return false;
                                }
                            }
                        }
                        else if (key == "number_params" && !seen_numbers && ReadLuaNumberSchema(reader, declaration.Numbers))
                        {
                            seen_numbers = true;
                        }
                        else
                        {
                            return false;
                        }
                    }
                    if (declaration.Script.is_nil())
                    {
                        return false;
                    }
                }
            }
            else if (key == "actions" && !seen_actions)
            {
                seen_actions = true;
                if (!reader.BeginObject())
                {
                    return false;
                }
                while (reader.Member(buffer, &key))
                {
                    auto& actions = pending.Actions;
                    if (actions.Count == actions.Entries.size() || !IsBehaviorName({key.data(), key.size()}))
                    {
                        return false;
                    }
                    auto& action = actions.Entries[actions.Count++];
                    if (Helpers::secure_memcpy(action.Name.data(), action.Name.size(), key.data(), key.size()) != Helpers::MEMORY_OP_SUCCESS)
                    {
                        return false;
                    }
                    const auto read_key = [&]() { return reader.String(buffer, &key) ? ParseLuaKey({key.data(), key.size()}) : LuaKey::Unbound; };
                    if (reader.PeekValueKind() == Core::Serialization::JSONValueKind::Array)
                    {
                        if (!reader.BeginArray() || !reader.Element() || (action.Negative = read_key()) == LuaKey::Unbound || !reader.Element() || (action.Positive = read_key()) == LuaKey::Unbound || reader.Element() || action.Negative == action.Positive)
                        {
                            return false;
                        }
                    }
                    else if ((action.Positive = read_key()) == LuaKey::Unbound)
                    {
                        return false;
                    }
                }
            }
            else
            {
                return false;
            }
        }
        const bool valid_actions = version == 1 ? !seen_actions : seen_actions && (version == LuaManifestStructuredVersion || pending.Actions.Count != 0);
        if (!version || !seen_behaviors || !pending.Count || !valid_actions || (version == LuaManifestStructuredVersion ? legacy : structured) || !reader.Finish())
        {
            return false;
        }
        std::sort(pending.Behaviors.begin(), pending.Behaviors.begin() + pending.Count, [](const auto& a, const auto& b) { return std::string_view(a.Name.data()) < b.Name.data(); });
        for (size_t i = 1; i < pending.Count; ++i)
        {
            if (pending.Behaviors[i - 1].Name == pending.Behaviors[i].Name)
            {
                return false;
            }
        }
        // Canonical ordering gives both hosts identical action table insertion order.
        auto& actions = pending.Actions;
        std::sort(actions.Entries.begin(), actions.Entries.begin() + actions.Count, [](const auto& a, const auto& b) { return std::string_view(a.Name.data()) < b.Name.data(); });
        for (size_t i = 1; i < actions.Count; ++i)
        {
            if (actions.Entries[i - 1].Name == actions.Entries[i].Name)
            {
                return false;
            }
        }
        output = pending;
        return true;
    }
} // namespace ZEngine::Gameplay
