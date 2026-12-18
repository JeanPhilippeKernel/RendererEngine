#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Hardwares/SurfaceCompatibility.h>
#include <gtest/gtest.h>

using ZEngine::Core::Containers::FixedArray;

using ZEngine::Hardwares::SelectSurfaceConfiguration;
using ZEngine::Hardwares::SurfaceCompatibilityResult;
using ZEngine::Hardwares::SurfaceConfiguration;

struct SurfaceCompatibilityTest : ::testing::Test
{
    VkSurfaceCapabilitiesKHR Capabilities = {};
    VkSurfaceFormatKHR       Required     = {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    SurfaceConfiguration     Output       = {};

    void                     SetUp() override
    {
        Capabilities.supportedUsageFlags     = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        Capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        Output.Capabilities.minImageCount    = 99;
    }
};

TEST_F(SurfaceCompatibilityTest, SelectsPreferredModeAndRequiredFormat)
{
    const FixedArray formats = {Required};
    const FixedArray modes   = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR};
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, Required, VK_PRESENT_MODE_MAILBOX_KHR, &Output), SurfaceCompatibilityResult::Compatible);
    EXPECT_EQ(Output.Format.format, Required.format);
    EXPECT_EQ(Output.PresentMode, VK_PRESENT_MODE_MAILBOX_KHR);
    EXPECT_EQ(Output.CompositeAlpha, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
}

TEST_F(SurfaceCompatibilityTest, FallsBackToFifoAndSupportedCompositeAlpha)
{
    Capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    const FixedArray formats             = {Required};
    const FixedArray modes               = {VK_PRESENT_MODE_FIFO_KHR};
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, Required, VK_PRESENT_MODE_MAILBOX_KHR, &Output), SurfaceCompatibilityResult::Compatible);
    EXPECT_EQ(Output.PresentMode, VK_PRESENT_MODE_FIFO_KHR);
    EXPECT_EQ(Output.CompositeAlpha, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);
}

TEST_F(SurfaceCompatibilityTest, UndefinedFormatAllowsTheRequestedFormatButNotAnotherColorSpace)
{
    const FixedArray formats = {
        VkSurfaceFormatKHR{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}
    };
    const FixedArray modes = {VK_PRESENT_MODE_FIFO_KHR};
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, Required, VK_PRESENT_MODE_FIFO_KHR, &Output), SurfaceCompatibilityResult::Compatible);
    Required.colorSpace = VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT;
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, Required, VK_PRESENT_MODE_FIFO_KHR, &Output), SurfaceCompatibilityResult::UnsupportedFormat);
}

TEST_F(SurfaceCompatibilityTest, RejectsUnsupportedConfigurationsWithoutChangingOutput)
{
    const FixedArray formats          = {Required};
    const FixedArray modes            = {VK_PRESENT_MODE_FIFO_KHR};
    auto             different_format = Required;
    different_format.format           = VK_FORMAT_R8G8B8A8_UNORM;
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, different_format, VK_PRESENT_MODE_FIFO_KHR, &Output), SurfaceCompatibilityResult::UnsupportedFormat);
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, {}, Required, VK_PRESENT_MODE_FIFO_KHR, &Output), SurfaceCompatibilityResult::UnsupportedPresentMode);
    Capabilities.supportedUsageFlags = 0;
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, Required, VK_PRESENT_MODE_FIFO_KHR, &Output), SurfaceCompatibilityResult::UnsupportedUsage);
    Capabilities.supportedUsageFlags     = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    Capabilities.supportedCompositeAlpha = 0;
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, Required, VK_PRESENT_MODE_FIFO_KHR, &Output), SurfaceCompatibilityResult::UnsupportedCompositeAlpha);
    EXPECT_EQ(Output.Capabilities.minImageCount, 99u);
    EXPECT_EQ(SelectSurfaceConfiguration(Capabilities, formats, modes, Required, VK_PRESENT_MODE_FIFO_KHR, nullptr), SurfaceCompatibilityResult::InvalidArgument);
}

TEST_F(SurfaceCompatibilityTest, QueryRejectsMissingHandlesWithoutCallingVulkan)
{
    EXPECT_EQ(ZEngine::Hardwares::QuerySurfaceCompatibility(VK_NULL_HANDLE, 0, VK_NULL_HANDLE, Required, VK_PRESENT_MODE_FIFO_KHR, &Output), SurfaceCompatibilityResult::InvalidArgument);
    EXPECT_EQ(Output.Capabilities.minImageCount, 99u);
}
