#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/Rendering/RendererSettingsFile.h>
#include <gtest/gtest.h>
#include <cstring>
#include <limits>

using namespace ZEngine::Rendering;

namespace
{
    constexpr size_t   BufferCapacity       = 512;
    constexpr size_t   UnchangedSize        = 42;
    constexpr uint64_t MemoryMegabytes      = 16;
    constexpr uint32_t MountCapacity        = 4;
    constexpr float    TestEdgeThreshold    = 0.2f;
    constexpr float    TestMinimumThreshold = 0.04f;
    bool               Parse(const char* text, RendererSettings* output)
    {
        return ParseRendererSettings({reinterpret_cast<const uint8_t*>(text), std::strlen(text)}, output);
    }
} // namespace

TEST(RendererSettingsTest, CanonicalSettingsRoundTripAndRetainInactiveFxaaOptions)
{
    for (auto mode : {AntiAliasing::None, AntiAliasing::Fxaa, AntiAliasing::Taa})
    {
        const RendererSettings input = {
            .Fxaa = {TestEdgeThreshold, TestMinimumThreshold},
              .AntiAliasingMode = mode
        };
        ZEngine::Core::Containers::FixedArray<char, BufferCapacity> buffer = {};
        size_t                                                      size   = 0;
        ASSERT_TRUE(SerializeRendererSettings(input, {buffer.data(), buffer.size()}, &size));
        RendererSettings result = {};
        ASSERT_TRUE(ParseRendererSettings({reinterpret_cast<const uint8_t*>(buffer.data()), size}, &result));
        EXPECT_EQ(result.AntiAliasingMode, mode);
        EXPECT_FLOAT_EQ(result.Fxaa.EdgeThreshold, input.Fxaa.EdgeThreshold);
        EXPECT_FLOAT_EQ(result.Fxaa.MinimumEdgeThreshold, input.Fxaa.MinimumEdgeThreshold);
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
    project.Shutdown();
}
