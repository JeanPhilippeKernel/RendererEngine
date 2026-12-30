#include <ZEngine/Core/Serialization/CanonicalJSONWriter.h>
#include <ZEngine/Core/Serialization/JSONReader.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <charconv>

namespace ZEngine::Rendering
{
    namespace
    {
        using namespace Core;
        constexpr size_t SettingsStringCapacity = 64;
        using Buffer                            = Containers::FixedArray<char, SettingsStringCapacity>;

        bool ReadFxaa(Serialization::JSONReader& reader, Containers::ArrayView<char> buffer, FxaaSettings& fxaa)
        {
            if (!reader.BeginObject())
            {
                return false;
            }
            bool                   edge = false, minimum = false, quality = false;
            Containers::StringView key = {};
            while (reader.Member({buffer.data(), buffer.size()}, &key))
            {
                if (key == "edge_threshold" && !edge)
                {
                    edge = reader.Float32(&fxaa.EdgeThreshold);
                    if (!edge)
                    {
                        return false;
                    }
                }
                else if (key == "minimum_edge_threshold" && !minimum)
                {
                    minimum = reader.Float32(&fxaa.MinimumEdgeThreshold);
                    if (!minimum)
                    {
                        return false;
                    }
                }
                else if (key == "quality" && !quality)
                {
                    Containers::StringView value = {};
                    if (!reader.String({buffer.data(), buffer.size()}, &value))
                    {
                        return false;
                    }
                    if (value == "low")
                    {
                        fxaa.Quality = FxaaQuality::Low;
                    }
                    else if (value == "medium")
                    {
                        fxaa.Quality = FxaaQuality::Medium;
                    }
                    else if (value == "high")
                    {
                        fxaa.Quality = FxaaQuality::High;
                    }
                    else
                    {
                        return false;
                    }
                    quality = true;
                }
                else
                {
                    return false;
                }
            }
            // Omitted controls retain their defaults, as in the TAA object.
            return reader.Error() == VFS::VFSError::OK;
        }

        bool ReadTaa(Serialization::JSONReader& reader, Containers::ArrayView<char> buffer, TaaSettings& taa)
        {
            if (!reader.BeginObject())
            {
                return false;
            }
            bool                   history = false, scale = false, samples = false, sharpness = false, cut_distance = false, cut_rotation = false;
            Containers::StringView key = {};
            while (reader.Member({buffer.data(), buffer.size()}, &key))
            {
                if (key == "cut_distance_near_multiplier" && !cut_distance)
                {
                    cut_distance = reader.Float32(&taa.CutDistanceNearMultiplier);
                    if (!cut_distance)
                        return false;
                }
                else if (key == "cut_rotation_degrees" && !cut_rotation)
                {
                    cut_rotation = reader.Float32(&taa.CutRotationDegrees);
                    if (!cut_rotation)
                        return false;
                }
                else if (key == "history_weight" && !history)
                {
                    if (!reader.Float32(&taa.HistoryWeight))
                    {
                        return false;
                    }
                    history = true;
                }
                else if (key == "jitter_scale" && !scale)
                {
                    if (!reader.Float32(&taa.JitterScale))
                    {
                        return false;
                    }
                    scale = true;
                }
                else if (key == "sharpness" && !sharpness)
                {
                    if (!reader.Float32(&taa.Sharpness))
                    {
                        return false;
                    }
                    sharpness = true;
                }
                else if (key == "jitter_samples" && !samples)
                {
                    uint64_t value = 0;
                    if (!reader.UInt64(&value) || value < 1 || value > TaaSettings::MaximumJitterSamples)
                    {
                        return false;
                    }
                    taa.JitterSamples = static_cast<uint32_t>(value);
                    samples           = true;
                }
                else
                {
                    return false;
                }
            }
            // Missing controls retain defaults for hand-edited and older files.
            // Duplicate and unknown fields are still rejected above.
            return reader.Error() == VFS::VFSError::OK;
        }

        bool ReadShadows(Serialization::JSONReader& reader, Containers::ArrayView<char> buffer, ShadowSettings& shadows)
        {
            if (!reader.BeginObject())
            {
                return false;
            }
            bool                   distance = false, extension = false;
            Containers::StringView key = {};
            while (reader.Member({buffer.data(), buffer.size()}, &key))
            {
                if (key == "distance" && !distance)
                {
                    distance = reader.Float32(&shadows.Distance);
                    if (!distance)
                    {
                        return false;
                    }
                }
                else if (key == "caster_extension" && !extension)
                {
                    extension = reader.Float32(&shadows.CasterExtension);
                    if (!extension)
                    {
                        return false;
                    }
                }
                else
                {
                    return false;
                }
            }
            return reader.Error() == VFS::VFSError::OK;
        }

        bool ReadAntiAliasing(Serialization::JSONReader& reader, Containers::ArrayView<char> buffer, RendererSettings& settings)
        {
            if (!reader.BeginObject())
            {
                return false;
            }
            bool                   method = false, fxaa = false, taa = false;
            Containers::StringView key = {};
            while (reader.Member({buffer.data(), buffer.size()}, &key))
            {
                if (key == "method" && !method)
                {
                    Containers::StringView value = {};
                    if (!reader.String({buffer.data(), buffer.size()}, &value))
                    {
                        return false;
                    }
                    if (value == "none")
                    {
                        settings.AntiAliasingMode = AntiAliasing::None;
                    }
                    else if (value == "fxaa")
                    {
                        settings.AntiAliasingMode = AntiAliasing::Fxaa;
                    }
                    else if (value == "taa")
                    {
                        settings.AntiAliasingMode = AntiAliasing::Taa;
                    }
                    else
                    {
                        return false;
                    }
                    method = true;
                }
                else if (key == "fxaa" && !fxaa)
                {
                    fxaa = ReadFxaa(reader, buffer, settings.Fxaa);
                    if (!fxaa)
                    {
                        return false;
                    }
                }
                else if (key == "taa" && !taa)
                {
                    taa = ReadTaa(reader, buffer, settings.Taa);
                    if (!taa)
                    {
                        return false;
                    }
                }
                else
                {
                    return false;
                }
            }
            return method && reader.Error() == VFS::VFSError::OK;
        }
    } // namespace

    bool ValidRendererSettings(const RendererSettings& settings)
    {
        return (settings.AntiAliasingMode == AntiAliasing::None || settings.AntiAliasingMode == AntiAliasing::Fxaa || settings.AntiAliasingMode == AntiAliasing::Taa) && settings.Fxaa.EdgeThreshold >= 0.f && settings.Fxaa.EdgeThreshold <= 1.f && settings.Fxaa.MinimumEdgeThreshold >= 0.f && settings.Fxaa.MinimumEdgeThreshold <= 1.f && (settings.Fxaa.Quality == FxaaQuality::Low || settings.Fxaa.Quality == FxaaQuality::Medium || settings.Fxaa.Quality == FxaaQuality::High) && settings.Taa.HistoryWeight >= 0.f &&
               settings.Taa.HistoryWeight <= TaaSettings::MaximumHistoryWeight && settings.Taa.JitterScale >= 0.f && settings.Taa.JitterScale <= 1.f && settings.Taa.Sharpness >= 0.f && settings.Taa.Sharpness <= 1.f && settings.Taa.JitterSamples >= 1 && settings.Taa.JitterSamples <= TaaSettings::MaximumJitterSamples && settings.Taa.CutDistanceNearMultiplier >= 1.f && settings.Taa.CutDistanceNearMultiplier <= TaaSettings::MaximumCutDistanceNearMultiplier && settings.Taa.CutRotationDegrees >= 0.f && settings.Taa.CutRotationDegrees <= 180.f &&
               settings.Shadows.Distance >= ShadowSettings::MinimumDistance && settings.Shadows.Distance <= ShadowSettings::MaximumDistance && settings.Shadows.CasterExtension >= 0.f && settings.Shadows.CasterExtension <= ShadowSettings::MaximumCasterExtension;
    }

    bool ParseRendererSettings(Core::Containers::ArrayView<const uint8_t> bytes, RendererSettings* output)
    {
        constexpr size_t MaxSettingsBytes = 4096;
        if (!output || bytes.size() > MaxSettingsBytes)
        {
            return false;
        }
        Core::Serialization::JSONReader reader(bytes);
        Buffer                          buffer    = {};
        RendererSettings                candidate = {};
        if (!ReadRendererSettingsObject(reader, {buffer.data(), buffer.size()}, &candidate) || !reader.Finish())
        {
            return false;
        }
        *output = candidate;
        return true;
    }

    bool ReadRendererSettingsObject(Core::Serialization::JSONReader& reader, Core::Containers::ArrayView<char> buffer, RendererSettings* output)
    {
        if (!output || !buffer.data() || !buffer.size())
        {
            return false;
        }
        Core::Containers::StringView key       = {};
        RendererSettings             candidate = {};
        bool                         version = false, aa = false, shadows = false;
        if (!reader.BeginObject())
        {
            return false;
        }
        while (reader.Member({buffer.data(), buffer.size()}, &key))
        {
            if (key == "version" && !version)
            {
                uint64_t value = 0;
                if (!reader.UInt64(&value) || value != 1)
                {
                    return false;
                }
                version = true;
            }
            else if (key == "anti_aliasing" && !aa)
            {
                aa = ReadAntiAliasing(reader, buffer, candidate);
                if (!aa)
                {
                    return false;
                }
            }
            else if (key == "shadows" && !shadows)
            {
                shadows = ReadShadows(reader, buffer, candidate.Shadows);
                if (!shadows)
                {
                    return false;
                }
            }
            else
            {
                return false;
            }
        }
        if (!version || !aa || reader.Error() != Core::VFS::VFSError::OK || !ValidRendererSettings(candidate))
        {
            return false;
        }
        *output = candidate;
        return true;
    }

    namespace
    {
        // Project JSON favors short readable floats; cooked manifests write the
        // parsed values canonically and do not hash the project file's bytes.
        bool WriteFloat(Core::Serialization::CanonicalJSONWriter& writer, float value, bool pretty)
        {
            if (!pretty)
            {
                return writer.Float32(value);
            }
            Core::Containers::FixedArray<char, SettingsStringCapacity> text   = {};
            const auto                                                 result = std::to_chars(text.data(), text.data() + text.size(), value);
            return result.ec == std::errc{} && writer.Raw({text.data(), static_cast<size_t>(result.ptr - text.data())});
        }

        bool WriteTaaJitter(Core::Serialization::CanonicalJSONWriter& writer, const TaaSettings& taa, bool pretty)
        {
            if (pretty)
            {
                return writer.Raw(",\n      \"jitter_samples\": ") && writer.UInt64(taa.JitterSamples) && writer.Raw(",\n      \"jitter_scale\": ") && WriteFloat(writer, taa.JitterScale, true);
            }
            return writer.Raw(",\"jitter_samples\":") && writer.UInt64(taa.JitterSamples) && writer.Raw(",\"jitter_scale\":") && writer.Float32(taa.JitterScale);
        }

        bool WriteSettings(Core::Serialization::CanonicalJSONWriter& writer, const RendererSettings& settings, bool pretty)
        {
            const char* method  = settings.AntiAliasingMode == AntiAliasing::Fxaa ? "fxaa" : (settings.AntiAliasingMode == AntiAliasing::Taa ? "taa" : "none");
            const char* quality = settings.Fxaa.Quality == FxaaQuality::Low ? "low" : (settings.Fxaa.Quality == FxaaQuality::High ? "high" : "medium");
            if (!ValidRendererSettings(settings))
            {
                return false;
            }
            if (!pretty)
            {
                return writer.Raw("{\"anti_aliasing\":{\"fxaa\":{\"edge_threshold\":") && writer.Float32(settings.Fxaa.EdgeThreshold) && writer.Raw(",\"minimum_edge_threshold\":") && writer.Float32(settings.Fxaa.MinimumEdgeThreshold) && (settings.Fxaa.Quality == FxaaQuality::Medium || (writer.Raw(",\"quality\":") && writer.String(quality))) && writer.Raw("},\"method\":") && writer.String(method) &&
                       (settings.Taa == TaaSettings{} || (writer.Raw(",\"taa\":{") && (settings.Taa.CutDistanceNearMultiplier == TaaSettings::DefaultCutDistanceNearMultiplier || (writer.Raw("\"cut_distance_near_multiplier\":") && writer.Float32(settings.Taa.CutDistanceNearMultiplier) && writer.Raw(","))) && (settings.Taa.CutRotationDegrees == TaaSettings::DefaultCutRotationDegrees || (writer.Raw("\"cut_rotation_degrees\":") && writer.Float32(settings.Taa.CutRotationDegrees) && writer.Raw(","))) && writer.Raw("\"history_weight\":") &&
                                                          writer.Float32(settings.Taa.HistoryWeight) && WriteTaaJitter(writer, settings.Taa, false) && writer.Raw(",\"sharpness\":") && writer.Float32(settings.Taa.Sharpness) && writer.Raw("}"))) &&
                       writer.Raw("}") && (settings.Shadows == ShadowSettings{} || (writer.Raw(",\"shadows\":{\"caster_extension\":") && writer.Float32(settings.Shadows.CasterExtension) && writer.Raw(",\"distance\":") && writer.Float32(settings.Shadows.Distance) && writer.Raw("}"))) && writer.Raw(",\"version\":1}");
            }
            return writer.Raw("{\n  \"version\": 1,\n  \"anti_aliasing\": {\n    \"method\": ") && writer.String(method) && writer.Raw(",\n    \"fxaa\": {\n      \"edge_threshold\": ") && WriteFloat(writer, settings.Fxaa.EdgeThreshold, true) && writer.Raw(",\n      \"minimum_edge_threshold\": ") && WriteFloat(writer, settings.Fxaa.MinimumEdgeThreshold, true) && writer.Raw(",\n      \"quality\": ") && writer.String(quality) && writer.Raw("\n    },\n    \"taa\": {\n      \"cut_distance_near_multiplier\": ") &&
                   WriteFloat(writer, settings.Taa.CutDistanceNearMultiplier, true) && writer.Raw(",\n      \"cut_rotation_degrees\": ") && WriteFloat(writer, settings.Taa.CutRotationDegrees, true) && writer.Raw(",\n      \"history_weight\": ") && WriteFloat(writer, settings.Taa.HistoryWeight, true) && WriteTaaJitter(writer, settings.Taa, true) && writer.Raw(",\n      \"sharpness\": ") && WriteFloat(writer, settings.Taa.Sharpness, true) && writer.Raw("\n    }\n  },\n  \"shadows\": {\n    \"caster_extension\": ") &&
                   WriteFloat(writer, settings.Shadows.CasterExtension, true) && writer.Raw(",\n    \"distance\": ") && WriteFloat(writer, settings.Shadows.Distance, true) && writer.Raw("\n  }\n}");
        }

    } // namespace

    bool WriteRendererSettingsObject(Core::Serialization::CanonicalJSONWriter& writer, const RendererSettings& settings)
    {
        return WriteSettings(writer, settings, false);
    }

    bool SerializeRendererSettings(const RendererSettings& settings, Core::Containers::ArrayView<char> buffer, size_t* size)
    {
        if (!size || !ValidRendererSettings(settings))
        {
            return false;
        }
        struct Sink
        {
            Core::Containers::ArrayView<char> Buffer = {};
            size_t                            Used   = 0;
        } sink           = {buffer};
        const auto write = +[](void* context, Core::Containers::ArrayView<const uint8_t> data) {
            auto& sink = *static_cast<Sink*>(context);
            if (data.size() > sink.Buffer.size() - sink.Used)
            {
                return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::SizeLimitExceeded);
            }
            for (uint8_t byte : data)
            {
                sink.Buffer[sink.Used++] = static_cast<char>(byte);
            }
            return Core::VFS::VFSResult<void>::Ok();
        };
        Core::Serialization::CanonicalJSONWriter writer(write, &sink);
        if (!WriteSettings(writer, settings, true) || !writer.Raw("\n"))
        {
            return false;
        }
        *size = sink.Used;
        return true;
    }
} // namespace ZEngine::Rendering
