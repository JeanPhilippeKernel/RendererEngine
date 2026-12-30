#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/Serialization/CanonicalJSONWriter.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/Rendering/RendererSettingsFile.h>
#include <gtest/gtest.h>
#include <cstring>
#include <limits>
#include <string_view>

using namespace ZEngine::Rendering;

namespace
{
    constexpr size_t   BufferCapacity       = 1024;
    constexpr size_t   UnchangedSize        = 42;
    constexpr uint64_t MemoryMegabytes      = 16;
    constexpr uint32_t MountCapacity        = 4;
    constexpr float    TestEdgeThreshold    = 0.2f;
    constexpr float    TestMinimumThreshold = 0.04f;
    bool               Parse(const char* text, RendererSettings* output)
    {
        return ParseRendererSettings({reinterpret_cast<const uint8_t*>(text), std::strlen(text)}, output);
    }

    struct SettingsSink
    {
        ZEngine::Core::Containers::FixedArray<char, BufferCapacity> Bytes = {};
        size_t                                                      Size  = 0;

        static ZEngine::Core::VFS::VFSResult<void>                  Write(void* context, ZEngine::Core::Containers::ArrayView<const uint8_t> bytes)
        {
            auto& sink = *static_cast<SettingsSink*>(context);
            if (bytes.size() > sink.Bytes.size() - sink.Size)
            {
                return ZEngine::Core::VFS::VFSResult<void>::Fail(ZEngine::Core::VFS::VFSError::SizeLimitExceeded);
            }
            for (uint8_t byte : bytes)
            {
                sink.Bytes[sink.Size++] = static_cast<char>(byte);
            }
            return ZEngine::Core::VFS::VFSResult<void>::Ok();
        }
    };
} // namespace

TEST(RendererSettingsTest, CanonicalSettingsRoundTripAndRetainInactiveFxaaOptions)
{
    for (auto mode : {AntiAliasing::None, AntiAliasing::Fxaa, AntiAliasing::Taa})
    {
        const RendererSettings input = {
            .Fxaa = {TestEdgeThreshold, TestMinimumThreshold, FxaaQuality::High},
              .Taa = {0.75f, 0.5f, 0.25f, 16, 250.f, 90.f},
              .AntiAliasingMode = mode, .Shadows = {600.f, 275.f}
        };
        ZEngine::Core::Containers::FixedArray<char, BufferCapacity> buffer = {};
        size_t                                                      size   = 0;
        ASSERT_TRUE(SerializeRendererSettings(input, {buffer.data(), buffer.size()}, &size));
        RendererSettings result = {};
        ASSERT_TRUE(ParseRendererSettings({reinterpret_cast<const uint8_t*>(buffer.data()), size}, &result));
        EXPECT_EQ(result.AntiAliasingMode, mode);
        EXPECT_FLOAT_EQ(result.Fxaa.EdgeThreshold, input.Fxaa.EdgeThreshold);
        EXPECT_FLOAT_EQ(result.Fxaa.MinimumEdgeThreshold, input.Fxaa.MinimumEdgeThreshold);
        EXPECT_EQ(result, input);
        const ZEngine::Core::Containers::StringView json(buffer.data(), size);
        EXPECT_NE(std::string_view(json.data(), json.size()).find("\n  \"anti_aliasing\": {\n"), std::string_view::npos);
    }
}

TEST(RendererSettingsTest, InvalidOrFutureSettingsPreserveTheCurrentValue)
{
    const char* invalid[] = {
        "{}",
        "{\"version\":2,\"anti_aliasing\":{\"method\":\"fxaa\",\"fxaa\":{\"edge_threshold\":0.2,\"minimum_edge_threshold\":0.04}}}",
        "{\"version\":1,\"anti_aliasing\":{\"method\":\"taau\",\"fxaa\":{\"edge_threshold\":0.2,\"minimum_edge_threshold\":0.04}}}",
        "{\"version\":1,\"version\":1,\"anti_aliasing\":{}}",
        "{\"version\":1,\"anti_aliasing\":{\"method\":\"none\",\"fxaa\":{\"edge_threshold\":-0.1,\"minimum_edge_threshold\":0.04}}}",
        "{\"version\":1,\"anti_aliasing\":{\"method\":\"none\",\"fxaa\":{\"edge_threshold\":0.2,\"minimum_edge_threshold\":0.04}}} trailing"};
    for (const auto* text : invalid)
    {
        SCOPED_TRACE(text);
        RendererSettings result = {.AntiAliasingMode = AntiAliasing::Fxaa};
        EXPECT_FALSE(Parse(text, &result));
        EXPECT_EQ(result.AntiAliasingMode, AntiAliasing::Fxaa);
    }
    RendererSettings invalid_settings                                  = {};
    invalid_settings.Fxaa.EdgeThreshold                                = std::numeric_limits<float>::quiet_NaN();
    ZEngine::Core::Containers::FixedArray<char, BufferCapacity> buffer = {};
    size_t                                                      size   = UnchangedSize;
    EXPECT_FALSE(SerializeRendererSettings(invalid_settings, {buffer.data(), buffer.size()}, &size));
    EXPECT_EQ(size, UnchangedSize);
}

TEST(RendererSettingsTest, ProjectFileRoundTripsAndInvalidSavePreservesPublishedSettings)
{
    using namespace ZEngine::Core;
    Memory::MemoryManager memory;
    memory.Initialize(ZMega(MemoryMegabytes), {});
    VFS::VFSMemoryBackend backend;
    backend.Initialize(&memory.MainArena);
    VFS::VFSContext project;
    project.Initialize(&memory.MainArena, MountCapacity);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());

    RendererSettings loaded = {};
    EXPECT_EQ(LoadRendererSettings(project, &loaded).Error(), VFS::VFSError::NotFound);
    loaded.AntiAliasingMode = AntiAliasing::Taa;
    ASSERT_TRUE(LoadRendererSettingsOrDefaults(project, &loaded).Succeeded());
    EXPECT_EQ(loaded, RendererSettings{});
    RendererSettings authored = {
        .Fxaa = {TestEdgeThreshold, TestMinimumThreshold},
          .AntiAliasingMode = AntiAliasing::Fxaa
    };
    ASSERT_TRUE(SaveRendererSettings(project, authored).Succeeded());
    ASSERT_TRUE(LoadRendererSettings(project, &loaded).Succeeded());
    EXPECT_EQ(loaded.AntiAliasingMode, authored.AntiAliasingMode);
    EXPECT_FLOAT_EQ(loaded.Fxaa.EdgeThreshold, authored.Fxaa.EdgeThreshold);
    EXPECT_FLOAT_EQ(loaded.Fxaa.MinimumEdgeThreshold, authored.Fxaa.MinimumEdgeThreshold);
    authored.Fxaa.EdgeThreshold = -1.f;
    EXPECT_TRUE(SaveRendererSettings(project, authored).Failed());
    ASSERT_TRUE(LoadRendererSettings(project, &loaded).Succeeded());
    EXPECT_FLOAT_EQ(loaded.Fxaa.EdgeThreshold, TestEdgeThreshold);
    ASSERT_TRUE(LoadRendererSettingsOrDefaults(project, &loaded).Succeeded());
    EXPECT_EQ(loaded.AntiAliasingMode, AntiAliasing::Fxaa);
    const auto path = VFS::VFSPath::Parse("/Settings/Renderer.json");
    ASSERT_TRUE(path.Succeeded());
    constexpr char invalid[] = "invalid";
    ASSERT_TRUE(backend.WriteFile(path.Value(), {reinterpret_cast<const uint8_t*>(invalid), sizeof(invalid) - 1}).Succeeded());
    EXPECT_EQ(LoadRendererSettingsOrDefaults(project, &loaded).Error(), VFS::VFSError::Corrupted);
    EXPECT_EQ(loaded.AntiAliasingMode, AntiAliasing::Fxaa);
    project.Shutdown();
}

TEST(RendererSettingsTest, ProjectFileSavesLongValidValues)
{
    using namespace ZEngine::Core;
    Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    VFS::VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena, MountCapacity);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    const RendererSettings authored = {
        .Fxaa = {0.123456791f, 0.987654328f, FxaaQuality::Medium},
          .Taa = {0.987654328f, 0.123456791f, 0.987654328f, TaaSettings::MaximumJitterSamples},
          .AntiAliasingMode = AntiAliasing::Taa, .Shadows = {9999.999f, 9999.999f}
    };
    ASSERT_TRUE(ValidRendererSettings(authored));
    ASSERT_TRUE(SaveRendererSettings(project, authored).Succeeded());
    RendererSettings loaded = {};
    ASSERT_TRUE(LoadRendererSettings(project, &loaded).Succeeded());
    EXPECT_EQ(loaded, authored);
    project.Shutdown();
}

TEST(RendererSettingsTest, LegacySettingsUseDefaultsForNewControls)
{
    RendererSettings settings = {};
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":0.125,\"minimum_edge_threshold\":0.03125}}}", &settings));
    EXPECT_EQ(settings.Fxaa.Quality, FxaaQuality::Medium);
    EXPECT_EQ(settings.Taa, TaaSettings{});
}

TEST(RendererSettingsTest, NewControlsRejectInvalidValuesAndDuplicateFields)
{
    RendererSettings settings  = {};
    const char*      invalid[] = {
        "{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":0.1,\"minimum_edge_threshold\":0.1,\"quality\":\"ultra\"}}}",
        "{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":0.1,\"minimum_edge_threshold\":0.1},\"taa\":{\"history_weight\":0.9,\"jitter_scale\":1,\"jitter_samples\":65,\"sharpness\":0}}}",
        "{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":0.1,\"minimum_edge_threshold\":0.1},\"taa\":{\"history_weight\":0.9,\"history_weight\":0.8,\"jitter_scale\":1,\"jitter_samples\":8,\"sharpness\":0}}}"};
    for (const auto* text : invalid)
    {
        EXPECT_FALSE(Parse(text, &settings));
    }
    settings.Taa.JitterScale = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(ValidRendererSettings(settings));
    settings                   = {};
    settings.Taa.HistoryWeight = 1.f;
    EXPECT_FALSE(ValidRendererSettings(settings));
}

TEST(RendererSettingsTest, PartialTaaUsesDefaultsAndStillRejectsUnknownFields)
{
    RendererSettings settings = {};
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":0.125,\"minimum_edge_threshold\":0.03125},\"taa\":{\"history_weight\":0.5,\"jitter_samples\":16}}}", &settings));
    EXPECT_FLOAT_EQ(settings.Taa.HistoryWeight, 0.5f);
    EXPECT_EQ(settings.Taa.JitterSamples, 16u);
    EXPECT_FLOAT_EQ(settings.Taa.JitterScale, TaaSettings{}.JitterScale);
    EXPECT_FLOAT_EQ(settings.Taa.Sharpness, TaaSettings{}.Sharpness);
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":0.125,\"minimum_edge_threshold\":0.03125},\"taa\":{}}}", &settings));
    EXPECT_EQ(settings.Taa, TaaSettings{});
    const auto before = settings;
    EXPECT_FALSE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":0.125,\"minimum_edge_threshold\":0.03125},\"taa\":{\"unknown\":1}}}", &settings));
    EXPECT_EQ(settings, before);
}

TEST(RendererSettingsTest, MissingFxaaAndTaaObjectsKeepDefaults)
{
    RendererSettings settings = {};
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\"}}", &settings));
    EXPECT_EQ(settings.AntiAliasingMode, AntiAliasing::Taa);
    EXPECT_EQ(settings.Fxaa, FxaaSettings{});
    EXPECT_EQ(settings.Taa, TaaSettings{});
}

TEST(RendererSettingsTest, ShadowSettingsDefaultRoundTripAndRejectInvalidValues)
{
    RendererSettings settings = {};
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\"}}", &settings));
    EXPECT_EQ(settings.Shadows, ShadowSettings{});
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\"},\"shadows\":{\"distance\":600,\"caster_extension\":275}}", &settings));
    EXPECT_FLOAT_EQ(settings.Shadows.Distance, 600.f);
    EXPECT_FLOAT_EQ(settings.Shadows.CasterExtension, 275.f);
    const auto previous = settings;
    EXPECT_FALSE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\"},\"shadows\":{\"distance\":0}}", &settings));
    EXPECT_EQ(settings, previous);
    EXPECT_FALSE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\"},\"shadows\":{\"caster_extension\":-1}}", &settings));
    EXPECT_FALSE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\"},\"shadows\":{\"distance\":2,\"distance\":3}}", &settings));
    EXPECT_EQ(settings, previous);
}

TEST(RendererSettingsTest, PartialFxaaUsesDefaultsAndStillRejectsDuplicateFields)
{
    RendererSettings settings = {};
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"fxaa\",\"fxaa\":{}}}", &settings));
    EXPECT_EQ(settings.Fxaa, FxaaSettings{});
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"fxaa\",\"fxaa\":{\"edge_threshold\":0.5,\"quality\":\"high\"}}}", &settings));
    EXPECT_FLOAT_EQ(settings.Fxaa.EdgeThreshold, 0.5f);
    EXPECT_FLOAT_EQ(settings.Fxaa.MinimumEdgeThreshold, FxaaSettings{}.MinimumEdgeThreshold);
    EXPECT_EQ(settings.Fxaa.Quality, FxaaQuality::High);
    const auto before = settings;
    EXPECT_FALSE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"fxaa\",\"fxaa\":{\"edge_threshold\":0.5,\"edge_threshold\":0.2}}}", &settings));
    EXPECT_EQ(settings, before);
}

TEST(RendererSettingsTest, ExponentsAndPrettyJsonProduceTheSameCanonicalSettings)
{
    constexpr float  TinyValue      = 1e-5f;
    RendererSettings from_exponents = {};
    ASSERT_TRUE(Parse("{\"version\":1,\"anti_aliasing\":{\"method\":\"taa\",\"fxaa\":{\"edge_threshold\":1e-05,\"minimum_edge_threshold\":3.125E-2},\"taa\":{\"history_weight\":9e-1,\"jitter_scale\":1,\"jitter_samples\":8,\"sharpness\":1E-5}}}", &from_exponents));
    EXPECT_FLOAT_EQ(from_exponents.Fxaa.EdgeThreshold, TinyValue);
    EXPECT_FLOAT_EQ(from_exponents.Taa.Sharpness, TinyValue);
    ZEngine::Core::Containers::FixedArray<char, BufferCapacity> pretty = {};
    size_t                                                      size   = 0;
    ASSERT_TRUE(SerializeRendererSettings(from_exponents, {pretty.data(), pretty.size()}, &size));
    const std::string_view pretty_json(pretty.data(), size);
    ASSERT_NE(pretty_json.find("\"jitter_scale\""), std::string_view::npos);
    ASSERT_NE(pretty_json.find("\"jitter_samples\""), std::string_view::npos);
    EXPECT_LT(pretty_json.find("\"jitter_samples\""), pretty_json.find("\"jitter_scale\""));
    RendererSettings from_pretty = {};
    ASSERT_TRUE(ParseRendererSettings({reinterpret_cast<const uint8_t*>(pretty.data()), size}, &from_pretty));
    EXPECT_EQ(from_pretty, from_exponents);
    SettingsSink                                      first = {}, second = {};
    ZEngine::Core::Serialization::CanonicalJSONWriter first_writer(SettingsSink::Write, &first);
    ZEngine::Core::Serialization::CanonicalJSONWriter second_writer(SettingsSink::Write, &second);
    ASSERT_TRUE(WriteRendererSettingsObject(first_writer, from_exponents));
    const std::string_view canonical(first.Bytes.data(), first.Size);
    ASSERT_NE(canonical.find("\"jitter_samples\""), std::string_view::npos);
    ASSERT_NE(canonical.find("\"jitter_scale\""), std::string_view::npos);
    EXPECT_LT(canonical.find("\"jitter_samples\""), canonical.find("\"jitter_scale\""));
    ASSERT_TRUE(WriteRendererSettingsObject(second_writer, from_pretty));
    ASSERT_EQ(first.Size, second.Size);
    EXPECT_EQ(std::memcmp(first.Bytes.data(), second.Bytes.data(), first.Size), 0);
}

TEST(RendererSettingsTest, CanonicalDefaultsPreserveLegacyFieldsWhilePrettyFilesShowControls)
{
    for (const auto mode : {AntiAliasing::None, AntiAliasing::Fxaa, AntiAliasing::Taa})
    {
        RendererSettings                                  settings = {.AntiAliasingMode = mode};
        SettingsSink                                      sink     = {};
        ZEngine::Core::Serialization::CanonicalJSONWriter writer(SettingsSink::Write, &sink);
        ASSERT_TRUE(WriteRendererSettingsObject(writer, settings));
        const std::string_view canonical(sink.Bytes.data(), sink.Size);
        EXPECT_EQ(canonical.find("\"quality\":"), std::string_view::npos);
        EXPECT_EQ(canonical.find("\"taa\":"), std::string_view::npos);
        RendererSettings parsed = {};
        ASSERT_TRUE(ParseRendererSettings({reinterpret_cast<const uint8_t*>(sink.Bytes.data()), sink.Size}, &parsed));
        EXPECT_EQ(parsed, settings);
        ZEngine::Core::Containers::FixedArray<char, BufferCapacity> pretty = {};
        size_t                                                      size   = 0;
        ASSERT_TRUE(SerializeRendererSettings(settings, {pretty.data(), pretty.size()}, &size));
        const std::string_view readable(pretty.data(), size);
        EXPECT_NE(readable.find("\"quality\":"), std::string_view::npos);
        EXPECT_NE(readable.find("\"taa\":"), std::string_view::npos);
    }
    RendererSettings settings                                   = {};
    settings.Taa.JitterSamples                                 += 1;
    SettingsSink                                      taa_sink  = {};
    ZEngine::Core::Serialization::CanonicalJSONWriter taa_writer(SettingsSink::Write, &taa_sink);
    ASSERT_TRUE(WriteRendererSettingsObject(taa_writer, settings));
    const std::string_view taa_json(taa_sink.Bytes.data(), taa_sink.Size);
    EXPECT_EQ(taa_json.find("\"quality\":"), std::string_view::npos);
    EXPECT_NE(taa_json.find("\"taa\":"), std::string_view::npos);
    settings.Taa                                                   = {};
    settings.Fxaa.Quality                                          = FxaaQuality::High;
    SettingsSink                                      quality_sink = {};
    ZEngine::Core::Serialization::CanonicalJSONWriter quality_writer(SettingsSink::Write, &quality_sink);
    ASSERT_TRUE(WriteRendererSettingsObject(quality_writer, settings));
    const std::string_view quality_json(quality_sink.Bytes.data(), quality_sink.Size);
    EXPECT_NE(quality_json.find("\"quality\":"), std::string_view::npos);
    EXPECT_EQ(quality_json.find("\"taa\":"), std::string_view::npos);
}

TEST(RendererSettingsTest, CanonicalManifestSettingsUseSortedObjectKeys)
{
    RendererSettings settings                              = {};
    settings.AntiAliasingMode                              = AntiAliasing::Taa;
    settings.Taa.JitterSamples                             = 16;
    settings.Fxaa.Quality                                  = FxaaQuality::High;
    SettingsSink                                      sink = {};
    ZEngine::Core::Serialization::CanonicalJSONWriter writer(SettingsSink::Write, &sink);
    ASSERT_TRUE(WriteRendererSettingsObject(writer, settings));
    const std::string_view json(sink.Bytes.data(), sink.Size);
    const auto             anti    = json.find("\"anti_aliasing\"");
    const auto             fxaa    = json.find("\"fxaa\"");
    const auto             method  = json.find("\"method\"");
    const auto             taa     = json.find("\"taa\":{");
    const auto             version = json.find("\"version\"");
    ASSERT_NE(version, std::string_view::npos);
    EXPECT_LT(anti, fxaa);
    EXPECT_LT(fxaa, method);
    EXPECT_LT(method, taa);
    EXPECT_LT(taa, version);
    EXPECT_LT(json.find("\"jitter_samples\""), json.find("\"jitter_scale\""));
}
