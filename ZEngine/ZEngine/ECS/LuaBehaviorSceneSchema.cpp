#include <ZEngine/ECS/Components/LuaBehaviorComponent.h>
#include <ZEngine/ECS/Scene.h>
#include <ZEngine/ECS/SceneBinaryValue.h>
#include <ZEngine/ECS/SceneComponentSchemaRegistry.h>
#include <ZEngine/ECS/SceneYamlValue.h>

namespace ZEngine::ECS
{
    namespace
    {
        using Component                                                                                                                           = Components::LuaBehaviorComponent;
        constexpr cstring                                                                                                          ManifestField  = "manifest_uuid";
        constexpr cstring                                                                                                          BehaviorField  = "behavior";
        constexpr size_t                                                                                                           BaseFieldCount = 2;
        constexpr size_t                                                                                                           FieldsPerEntry = 2;
        constexpr size_t                                                                                                           UUIDByteCount  = 16;
        constexpr size_t                                                                                                           NumberOffset   = BaseFieldCount + FieldsPerEntry * Gameplay::MaxLuaEntityReferences;
        constexpr Core::Containers::FixedArray<SceneFieldSchema, NumberOffset + FieldsPerEntry * Gameplay::MaxLuaNumberParameters> Fields         = {
            {
             {ManifestField},
             {BehaviorField},
             {"ref_1_name"},
             {"ref_1_target"},
             {"ref_2_name"},
             {"ref_2_target"},
             {"ref_3_name"},
             {"ref_3_target"},
             {"ref_4_name"},
             {"ref_4_target"},
             {"number_1_name"},
             {"number_1_value"},
             {"number_2_name"},
             {"number_2_value"},
             {"number_3_name"},
             {"number_3_value"},
             {"number_4_name"},
             {"number_4_value"},
             }
        };

        struct BindingView
        {
            uuids::uuid                                                                      Manifest     = {};
            SceneStringValue                                                                 Behavior     = {};
            Core::Containers::FixedArray<SceneStringValue, Gameplay::MaxLuaEntityReferences> Names        = {};
            Core::Containers::FixedArray<uuids::uuid, Gameplay::MaxLuaEntityReferences>      Targets      = {};
            size_t                                                                           Count        = 0;
            Core::Containers::FixedArray<SceneStringValue, Gameplay::MaxLuaNumberParameters> NumberNames  = {};
            Core::Containers::FixedArray<float, Gameplay::MaxLuaNumberParameters>            NumberValues = {};
            size_t                                                                           NumberCount  = 0;
        };

        bool Reject(SceneDiagnostics* diagnostics)
        {
            SceneDiagnosticError(diagnostics, "Invalid Lua behavior binding, entity reference, or number override.");
            return false;
        }

        cstring NameField(size_t slot)
        {
            return Fields[BaseFieldCount + FieldsPerEntry * slot].Key;
        }
        cstring TargetField(size_t slot)
        {
            return Fields[BaseFieldCount + 1 + FieldsPerEntry * slot].Key;
        }
        cstring NumberNameField(size_t slot)
        {
            return Fields[NumberOffset + FieldsPerEntry * slot].Key;
        }
        cstring NumberValueField(size_t slot)
        {
            return Fields[NumberOffset + FieldsPerEntry * slot + 1].Key;
        }

        std::string_view Text(SceneStringValue name)
        {
            return {name.Data ? name.Data : "", name.Data ? name.Size : 0};
        }

        bool Valid(const BindingView& binding)
        {
            if (binding.Manifest.is_nil() || !Gameplay::IsBehaviorName(Text(binding.Behavior)) || binding.Count > binding.Names.size() || binding.NumberCount > binding.NumberNames.size())
            {
                return false;
            }
            for (size_t i = 0; i < binding.Count; ++i)
            {
                if (!Gameplay::IsBehaviorName(Text(binding.Names[i])) || binding.Targets[i].is_nil() || (i && Text(binding.Names[i - 1]) >= Text(binding.Names[i])))
                {
                    return false;
                }
            }
            for (size_t i = 0; i < binding.NumberCount; ++i)
            {
                if (!Gameplay::IsBehaviorName(Text(binding.NumberNames[i])) || !std::isfinite(binding.NumberValues[i]) || (i && Text(binding.NumberNames[i - 1]) >= Text(binding.NumberNames[i])))
                {
                    return false;
                }
            }
            return true;
        }

        bool Read(const SceneValue& payload, BindingView& binding)
        {
            const auto* manifest = payload.Find<uuids::uuid>(ManifestField);
            const auto* behavior = payload.Find<SceneStringValue>(BehaviorField);
            if (!manifest || !behavior)
            {
                return false;
            }
            binding.Manifest   = *manifest;
            binding.Behavior   = *behavior;
            const size_t count = payload.Fields().size();
            if (count < BaseFieldCount || count > Fields.size() || count % FieldsPerEntry)
            {
                return false;
            }
            for (size_t i = 0; i < binding.Names.size(); ++i)
            {
                const auto* name = payload.Find<SceneStringValue>(NameField(i));
                const auto* uuid = payload.Find<uuids::uuid>(TargetField(i));
                if (!name && !uuid)
                {
                    break;
                }
                if (!name || !uuid)
                {
                    return false;
                }
                binding.Names[i]   = *name;
                binding.Targets[i] = *uuid;
                ++binding.Count;
            }
            for (size_t i = 0; i < binding.NumberNames.size(); ++i)
            {
                const auto* name  = payload.Find<SceneStringValue>(NumberNameField(i));
                const auto* value = payload.Find<float>(NumberValueField(i));
                if (!name && !value)
                {
                    break;
                }
                if (!name || !value)
                {
                    return false;
                }
                binding.NumberNames[i]  = *name;
                binding.NumberValues[i] = *value;
                ++binding.NumberCount;
            }
            return count == BaseFieldCount + FieldsPerEntry * (binding.Count + binding.NumberCount) && Valid(binding);
        }

        bool Write(const BindingView& binding, SceneValueWriter* output, SceneDiagnostics* diagnostics)
        {
            if (!Valid(binding) || !output || !output->Empty() || output->Remaining() < BaseFieldCount + FieldsPerEntry * (binding.Count + binding.NumberCount))
            {
                return Reject(diagnostics);
            }
            auto pending = *output;
            if (!pending.Add(ManifestField, binding.Manifest) || !pending.Add(BehaviorField, binding.Behavior))
            {
                return Reject(diagnostics);
            }
            for (size_t i = 0; i < binding.Count; ++i)
            {
                if (!pending.Add(NameField(i), binding.Names[i]) || !pending.Add(TargetField(i), binding.Targets[i]))
                {
                    return Reject(diagnostics);
                }
            }
            for (size_t i = 0; i < binding.NumberCount; ++i)
            {
                if (!pending.Add(NumberNameField(i), binding.NumberNames[i]) || !pending.Add(NumberValueField(i), binding.NumberValues[i]))
                {
                    return Reject(diagnostics);
                }
            }
            *output = pending;
            return true;
        }

        bool Capture(void*, EntityID entity, const Scene& scene, SceneValueWriter* output, SceneDiagnostics* diagnostics)
        {
            const auto* component = scene.GetComponent<Component>(entity);
            if (!component)
            {
                return Reject(diagnostics);
            }
            const auto  view = [](const auto& value) { return SceneStringValue{value.data(), static_cast<uint32_t>(std::find(value.begin(), value.end(), '\0') - value.begin())}; };
            BindingView binding{.Manifest = component->ManifestUUID, .Behavior = view(component->Behavior)};
            for (const auto& ref : component->References)
            {
                if (!ref.Target.is_nil())
                {
                    binding.Names[binding.Count]     = view(ref.Name);
                    binding.Targets[binding.Count++] = ref.Target;
                }
            }
            for (const auto& number : component->Numbers)
            {
                if (number.Name[0])
                {
                    binding.NumberNames[binding.NumberCount]    = view(number.Name);
                    binding.NumberValues[binding.NumberCount++] = number.Value;
                }
            }
            return Write(binding, output, diagnostics);
        }

        bool ReadComponent(const SceneValue& payload, Component& output, SceneDiagnostics* diagnostics)
        {
            BindingView binding   = {};
            Component   component = {};
            if (!Read(payload, binding) || Helpers::secure_memcpy(component.Behavior.data(), component.Behavior.size(), binding.Behavior.Data, binding.Behavior.Size) != Helpers::MEMORY_OP_SUCCESS)
            {
                return Reject(diagnostics);
            }
            component.ManifestUUID = binding.Manifest;
            for (size_t i = 0; i < binding.Count; ++i)
            {
                auto& ref  = component.References[i];
                ref.Target = binding.Targets[i];
                if (Helpers::secure_memcpy(ref.Name.data(), ref.Name.size(), binding.Names[i].Data, binding.Names[i].Size) != Helpers::MEMORY_OP_SUCCESS)
                {
                    return Reject(diagnostics);
                }
            }
            for (size_t i = 0; i < binding.NumberCount; ++i)
            {
                auto& number = component.Numbers[i];
                if (Helpers::secure_memcpy(number.Name.data(), number.Name.size(), binding.NumberNames[i].Data, binding.NumberNames[i].Size) != Helpers::MEMORY_OP_SUCCESS)
                {
                    return Reject(diagnostics);
                }
                number.Value = binding.NumberValues[i];
            }
            output = component;
            return true;
        }

        bool Populate(void*, EntityID entity, Scene& scene, const SceneValue& payload, SceneDiagnostics* diagnostics)
        {
            Component component = {};
            if (!scene.IsAlive(entity) || scene.HasComponent<Component>(entity))
            {
                return Reject(diagnostics);
            }
            if (!ReadComponent(payload, component, diagnostics))
            {
                return false;
            }
            scene.AddComponent(entity, component);
            return true;
        }

        bool Encode(void*, const SceneValue& payload, SceneBinaryWriter* output, SceneDiagnostics* diagnostics)
        {
            BindingView binding = {};
            if (!output || !Read(payload, binding))
            {
                return Reject(diagnostics);
            }
            auto       pending = *output;
            const auto uuid    = [&](const uuids::uuid& value) {
                const auto bytes = value.as_bytes();
                return pending.Bytes({reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()});
            };
            const auto string = [&](SceneStringValue value) { return pending.UInt32(value.Size) && pending.Bytes({reinterpret_cast<const uint8_t*>(value.Data), value.Size}); };
            if (!uuid(binding.Manifest) || !string(binding.Behavior) || ((binding.Count || binding.NumberCount) && !pending.UInt32(static_cast<uint32_t>(binding.Count))))
            {
                return Reject(diagnostics);
            }
            for (size_t i = 0; i < binding.Count; ++i)
            {
                if (!string(binding.Names[i]) || !uuid(binding.Targets[i]))
                {
                    return Reject(diagnostics);
                }
            }
            if (binding.NumberCount && !pending.UInt32(static_cast<uint32_t>(binding.NumberCount)))
            {
                return Reject(diagnostics);
            }
            for (size_t i = 0; i < binding.NumberCount; ++i)
            {
                if (!string(binding.NumberNames[i]) || !pending.Float(binding.NumberValues[i]))
                {
                    return Reject(diagnostics);
                }
            }
            *output = pending;
            return true;
        }

        bool Decode(void*, uint32_t version, SceneBinaryReader* input, SceneValueWriter* output, SceneDiagnostics* diagnostics)
        {
            if (version != 1 || !input)
            {
                return Reject(diagnostics);
            }
            auto       pending = *input;
            const auto uuid    = [&](uuids::uuid& value) {
                std::span<const uint8_t> bytes = {};
                if (!pending.Bytes(UUIDByteCount, bytes))
                {
                    return false;
                }
                value = uuids::uuid(bytes.begin(), bytes.end());
                return true;
            };
            const auto string = [&](SceneStringValue& value) {
                std::span<const uint8_t> bytes = {};
                uint32_t                 size  = 0;
                if (!pending.UInt32(size) || size > Gameplay::MaxBehaviorNameBytes || !pending.Bytes(size, bytes))
                {
                    return false;
                }
                value = {reinterpret_cast<cstring>(bytes.data()), size};
                return true;
            };
            BindingView binding = {};
            uint32_t    count   = 0;
            // V1 without assignments keeps its original wire bytes. An optional
            // bounded tail carries nonempty assignments; the span is component-local.
            if (!uuid(binding.Manifest) || !string(binding.Behavior) || (pending.Remaining() && (!pending.UInt32(count) || count > binding.Names.size() || (!count && !pending.Remaining()))))
            {
                return Reject(diagnostics);
            }
            binding.Count = count;
            for (size_t i = 0; i < binding.Count; ++i)
            {
                if (!string(binding.Names[i]) || !uuid(binding.Targets[i]))
                {
                    return Reject(diagnostics);
                }
            }
            if (pending.Remaining())
            {
                if (!pending.UInt32(count) || !count || count > binding.NumberNames.size())
                {
                    return Reject(diagnostics);
                }
                binding.NumberCount = count;
                for (size_t i = 0; i < binding.NumberCount; ++i)
                {
                    if (!string(binding.NumberNames[i]) || !pending.Float(binding.NumberValues[i]))
                    {
                        return Reject(diagnostics);
                    }
                }
            }
            if (pending.Remaining())
            {
                return Reject(diagnostics);
            }
            if (!Write(binding, output, diagnostics))
            {
                return false;
            }
            *input = pending;
            return true;
        }

        bool EncodeYAML(void*, const SceneValue& payload, SceneYAML::Node* output, SceneDiagnostics* diagnostics)
        {
            BindingView binding = {};
            return Read(payload, binding) ? EncodeSceneValueYAML(payload, output, diagnostics) : Reject(diagnostics);
        }

        bool DecodeYAML(void*, uint32_t version, const SceneYAML::Node& input, SceneValueWriter* output, SceneDiagnostics* diagnostics)
        {
            const size_t count = input.size();
            if (version != 1 || !output || !output->Empty() || count < BaseFieldCount || count > Fields.size() || count % FieldsPerEntry)
            {
                return Reject(diagnostics);
            }
            Core::Containers::FixedArray<SceneValueField, Fields.size()> shape = {};
            shape[0]                                                           = {ManifestField, uuids::uuid{}};
            shape[1]                                                           = {BehaviorField, SceneStringValue{}};
            size_t fields                                                      = BaseFieldCount;
            for (size_t i = 0; i < Gameplay::MaxLuaEntityReferences && FindSceneYAMLField(input, NameField(i)).IsDefined(); ++i)
            {
                shape[fields++] = {NameField(i), SceneStringValue{}};
                shape[fields++] = {TargetField(i), uuids::uuid{}};
            }
            for (size_t i = 0; i < Gameplay::MaxLuaNumberParameters && FindSceneYAMLField(input, NumberNameField(i)).IsDefined(); ++i)
            {
                shape[fields++] = {NumberNameField(i), SceneStringValue{}};
                shape[fields++] = {NumberValueField(i), 0.f};
            }
            auto        pending = *output;
            BindingView binding = {};
            if (fields != count || !DecodeSceneValueYAML(SceneValue({shape.data(), fields}), input, &pending, diagnostics) || !Read(pending.Value(), binding))
            {
                return Reject(diagnostics);
            }
            *output = pending;
            return true;
        }

        bool Enumerate(void*, const SceneValue& payload, SceneReferenceVisitorFn visitor, void* context, SceneDiagnostics* diagnostics)
        {
            BindingView binding = {};
            if (!visitor || !Read(payload, binding))
            {
                return Reject(diagnostics);
            }
            if (!visitor(
                    context,
                    {
                    SceneReferenceKind::Asset, binding.Manifest, ManifestField, "gameplay-manifest", {binding.Behavior.Data, binding.Behavior.Size}
            }))
            {
                return false;
            }
            for (size_t i = 0; i < binding.Count; ++i)
            {
                if (!visitor(context, {SceneReferenceKind::Entity, binding.Targets[i], TargetField(i)}))
                {
                    return false;
                }
            }
            return true;
        }

        bool Remap(void*, const SceneValue& payload, const SceneUUIDRemap& remap, SceneValueWriter* output, SceneDiagnostics* diagnostics)
        {
            BindingView binding = {};
            if (!Read(payload, binding) || !remap.Find || !remap.Find(remap.Context, binding.Manifest, &binding.Manifest))
            {
                return Reject(diagnostics);
            }
            for (size_t i = 0; i < binding.Count; ++i)
            {
                if (!remap.Find(remap.Context, binding.Targets[i], &binding.Targets[i]))
                {
                    return Reject(diagnostics);
                }
            }
            return Write(binding, output, diagnostics);
        }
    } // namespace

    bool ReadLuaBehaviorValue(const SceneValue& payload, Components::LuaBehaviorComponent& output, SceneDiagnostics* diagnostics)
    {
        return ReadComponent(payload, output, diagnostics);
    }

    bool RegisterLuaBehaviorSceneSchema(SceneComponentSchemaRegistry& registry, SceneDiagnostics* diagnostics)
    {
        SceneComponentSchemaDesc desc = {};
        desc.Key                      = "LuaBehaviorComponent";
        desc.Version                  = 1;
        desc.RuntimeType              = ComponentTypeOf<Component>();
        desc.Fields                   = Fields.data();
        desc.FieldCount               = static_cast<uint32_t>(Fields.size());
        desc.Codecs                   = {.Capture = Capture, .PopulateCandidate = Populate, .EncodeBinary = Encode, .DecodeBinary = Decode, .EncodeYAML = EncodeYAML, .DecodeYAML = DecodeYAML, .CandidateMemoryBound = +[](uint32_t count) { return ComponentStorage<Component>::AllocationUpperBound(count, EntityRegistry::MAX_ENTITIES); }};
        desc.References               = {.Enumerate = Enumerate, .Remap = Remap};
        desc.PureCandidateLocal       = true;
        return registry.Register(desc, diagnostics);
    }
} // namespace ZEngine::ECS
