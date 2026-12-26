#include <ZEngine/Core/Serialization/CanonicalJSONWriter.h>
#include <ZEngine/Core/Serialization/JSONReader.h>
#include <ZEngine/Rendering/RendererSettings.h>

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
            bool                   edge = false, minimum = false;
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
                else
                {
                    return false;
                }
            }
            return edge && minimum && reader.Error() == VFS::VFSError::OK;
        }

        bool ReadAntiAliasing(Serialization::JSONReader& reader, Containers::ArrayView<char> buffer, RendererSettings& settings)
        {
            if (!reader.BeginObject())
            {
                return false;
            }
            bool                   method = false, fxaa = false;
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
                else
                {
                    return false;
                }
            }
            return method && fxaa && reader.Error() == VFS::VFSError::OK;
        }
    } // namespace

    bool ValidRendererSettings(const RendererSettings& settings)
    {
        return (settings.AntiAliasingMode == AntiAliasing::None || settings.AntiAliasingMode == AntiAliasing::Fxaa || settings.AntiAliasingMode == AntiAliasing::Taa) && settings.Fxaa.EdgeThreshold >= 0.f && settings.Fxaa.EdgeThreshold <= 1.f && settings.Fxaa.MinimumEdgeThreshold >= 0.f && settings.Fxaa.MinimumEdgeThreshold <= 1.f;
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
        bool                         version = false, aa = false;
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

    bool WriteRendererSettingsObject(Core::Serialization::CanonicalJSONWriter& writer, const RendererSettings& settings)
    {
        const char* method = settings.AntiAliasingMode == AntiAliasing::Fxaa ? "fxaa" : (settings.AntiAliasingMode == AntiAliasing::Taa ? "taa" : "none");
        return ValidRendererSettings(settings) && writer.Raw("{\"version\":1,\"anti_aliasing\":{\"method\":") && writer.String(method) && writer.Raw(",\"fxaa\":{\"edge_threshold\":") && writer.Float32(settings.Fxaa.EdgeThreshold) && writer.Raw(",\"minimum_edge_threshold\":") && writer.Float32(settings.Fxaa.MinimumEdgeThreshold) && writer.Raw("}}}");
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
        if (!WriteRendererSettingsObject(writer, settings) || !writer.Raw("\n"))
        {
            return false;
        }
        *size = sink.Used;
        return true;
    }
} // namespace ZEngine::Rendering
