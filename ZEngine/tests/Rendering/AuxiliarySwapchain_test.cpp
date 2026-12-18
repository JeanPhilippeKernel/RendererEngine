#include <ZEngine/Hardwares/AuxiliarySwapchain.h>
#include <gtest/gtest.h>

using ZEngine::Hardwares::AuxiliarySwapchain;
using ZEngine::Hardwares::AuxiliarySwapchainResult;

TEST(AuxiliarySwapchainTest, EmptyStateIsSafeAndInvalidCreationDoesNotChangeIt)
{
    AuxiliarySwapchain       swapchain = {};
    const VkSurfaceFormatKHR format    = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    EXPECT_EQ(swapchain.Create(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, format, VK_PRESENT_MODE_FIFO_KHR, {128, 96}), AuxiliarySwapchainResult::InvalidArgument);
    EXPECT_EQ(swapchain.Handle(), VK_NULL_HANDLE);
    EXPECT_EQ(swapchain.ImageCount(), 0u);
    EXPECT_EQ(swapchain.Image(0), VK_NULL_HANDLE);
    EXPECT_EQ(swapchain.ImageView(0), VK_NULL_HANDLE);
    uint32_t index = 99;
    EXPECT_EQ(swapchain.TryAcquire(VK_NULL_HANDLE, &index), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(index, 99u);
    swapchain.ResetAfterPresentationComplete();
}
