#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderSession.h>
#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderer.h>
#include <gtest/gtest.h>

using ZEngine::Hardwares::AuxiliaryFrame;
using ZEngine::Rendering::Renderers::AuxiliaryZUIBindings;
using ZEngine::Rendering::Renderers::AuxiliaryZUIDescriptorSnapshot;
using ZEngine::Rendering::Renderers::AuxiliaryZUIRenderer;
using ZEngine::Rendering::Renderers::AuxiliaryZUIRenderSession;
using ZEngine::Rendering::Renderers::ZUIRenderPayload;

TEST(AuxiliaryZUIRendererTest, EmptyRendererRejectsWorkWithoutTakingResources)
{
    AuxiliaryZUIRenderer              renderer  = {};
    AuxiliaryFrame                    frame     = {};
    AuxiliaryZUIBindings              bindings  = {};
    ZUIRenderPayload                  payload   = {};
    bool                              submitted = true;
    ZEngine::Hardwares::CommandBuffer commands{};
    EXPECT_EQ(renderer.Initialize(nullptr, VK_NULL_HANDLE, VK_NULL_HANDLE, nullptr, false), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(renderer.TryAcquire(&frame), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(renderer.Record(frame, commands, payload, bindings), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(renderer.SubmitAndPresent(frame, commands, &submitted), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_FALSE(submitted);
    EXPECT_EQ(renderer.Cancel(frame), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(renderer.PollFrame(frame), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(renderer.TryShutdown(), VK_SUCCESS);
}

TEST(AuxiliaryZUIRendererTest, EmptyDescriptorSnapshotCannotPrepareOrRecord)
{
    AuxiliaryZUIDescriptorSnapshot    snapshot = {};
    AuxiliaryZUIRenderer              renderer = {};
    ZEngine::Hardwares::CommandBuffer commands{};
    EXPECT_EQ(snapshot.Initialize(VK_NULL_HANDLE, VK_NULL_HANDLE, 1, 1, false, false), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(snapshot.Prepare({}), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(snapshot.Record(renderer, {}, commands, {}, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, nullptr, nullptr), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(snapshot.DescriptorSet(), VK_NULL_HANDLE);
    EXPECT_EQ(snapshot.Discard(), VK_SUCCESS);
    EXPECT_EQ(snapshot.TryShutdown(), VK_SUCCESS);
}

TEST(AuxiliaryZUIRendererTest, EmptyRenderSessionRejectsWork)
{
    AuxiliaryZUIRenderSession session   = {};
    bool                      submitted = true;
    EXPECT_EQ(session.Initialize({}), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(session.RenderNext({}, nullptr, nullptr, &submitted), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_FALSE(submitted);
    EXPECT_EQ(session.Poll(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(session.TryShutdown(), VK_SUCCESS);
}
