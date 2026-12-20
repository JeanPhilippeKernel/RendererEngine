#include <ZEngine/Hardwares/VulkanGpuSelection.h>
#include <gtest/gtest.h>

using ZEngine::Hardwares::HasUniqueVulkanGpuId;
using ZEngine::Hardwares::SelectVulkanGpu;
using ZEngine::Hardwares::VulkanGpuCandidate;

TEST(VulkanGpuSelectionTest, SkipsRejectedIntelBeforeLookingForDiscreteGpu)
{
    const VulkanGpuCandidate candidates[] = {
        {.Type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, .Id = "intel", .Rejection = "Unsupported Vulkan driver"},
        {.Type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, .Id = "discrete"},
    };
    EXPECT_EQ(SelectVulkanGpu(candidates), &candidates[1]);
    EXPECT_EQ(SelectVulkanGpu(candidates, "intel"), nullptr);
}

TEST(VulkanGpuSelectionTest, RanksCompatibleHardwareBeforeSoftwareRegardlessOfEnumerationOrder)
{
    const VulkanGpuCandidate candidates[] = {
        {           .Type = VK_PHYSICAL_DEVICE_TYPE_CPU,   .Id = "software"},
        {.Type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, .Id = "integrated"},
        {  .Type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,   .Id = "discrete"},
    };
    EXPECT_EQ(SelectVulkanGpu(candidates), &candidates[2]);
    EXPECT_EQ(SelectVulkanGpu(std::span(candidates).first(2)), &candidates[1]);
    EXPECT_EQ(SelectVulkanGpu(std::span(candidates).first(1)), &candidates[0]);
    EXPECT_EQ(SelectVulkanGpu(candidates, "integrated"), &candidates[1]);
    EXPECT_EQ(SelectVulkanGpu(candidates, "removed"), nullptr);
}

TEST(VulkanGpuSelectionTest, RejectsAmbiguousOverrideButStillAllowsAuto)
{
    const VulkanGpuCandidate candidates[] = {
        {.Type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, .Id = "duplicate", .Rejection = "No presentation support"},
        {.Type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, .Id = "duplicate"},
    };
    EXPECT_FALSE(HasUniqueVulkanGpuId(candidates, "duplicate"));
    EXPECT_FALSE(HasUniqueVulkanGpuId(candidates, ""));
    EXPECT_EQ(SelectVulkanGpu(candidates, "duplicate"), nullptr);
    EXPECT_EQ(SelectVulkanGpu(candidates), &candidates[1]);
    EXPECT_EQ(SelectVulkanGpu(std::span(candidates).first(1)), nullptr);
    EXPECT_EQ(SelectVulkanGpu({}), nullptr);
}
