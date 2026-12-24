#include <ZEngine/Rendering/Shadows/CascadeShadowData.h>
#include <gtest/gtest.h>
#include <cmath>
#include <limits>

using namespace ZEngine::Core::Maths;
using namespace ZEngine::Rendering;

namespace
{
    constexpr float          NearPlane            = 0.1f;
    constexpr float          OrthoScale           = 0.1f;
    constexpr uint32_t       MatrixDimension      = 4;
    constexpr uint32_t       DepthRow             = 2;
    constexpr uint32_t       HomogeneousRow       = 3;
    constexpr uint32_t       InvalidCountSentinel = 42;

    Cameras::CameraFrameData PerspectiveCamera()
    {
        Cameras::CameraFrameData camera = {};
        camera.ProjectionType           = Cameras::CameraType::PERSPECTIVE;
        constexpr float near_plane      = NearPlane;
        constexpr float far_plane       = 1000.f;
        camera.Projection               = Mat4f(1.f, 0.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f, 0.f, 0.f, far_plane / (near_plane - far_plane), near_plane * far_plane / (near_plane - far_plane), 0.f, 0.f, -1.f, 0.f);
        return camera;
    }
} // namespace

TEST(CascadeShadowDataTest, FitsAllSplitCornersAndIncludesCastersTowardTheLight)
{
    const auto                 camera  = PerspectiveCamera();
    Shadows::CascadeShadowData shadows = {};
    ASSERT_TRUE(Shadows::BuildCascadeShadowData(camera, Vec3f(0.f, -1.f, 0.f), &shadows));
    ASSERT_EQ(shadows.Count, Shadows::CascadeCount);
    float previous = NearPlane;
    for (uint32_t i = 0; i < shadows.Count; ++i)
    {
        ASSERT_GT(shadows.Splits[i], previous);
        for (float depth : {previous, shadows.Splits[i]})
        {
            for (float x : {-1.f, 1.f})
            {
                for (float y : {-1.f, 1.f})
                {
                    const Vec4f clip = shadows.LightViewProjection[i] * Vec4f(x * depth, y * depth, -depth, 1.f);
                    EXPECT_LE(std::abs(clip.x), 1.001f);
                    EXPECT_LE(std::abs(clip.y), 1.001f);
                    EXPECT_GE(clip.z, 0.f);
                    EXPECT_LE(clip.z, 1.f);
                    const Vec4f caster = shadows.LightViewProjection[i] * Vec4f(x * depth, y * depth + 50.f, -depth, 1.f);
                    EXPECT_GE(caster.z, 0.f);
                }
            }
        }
        previous = shadows.Splits[i];
    }
    EXPECT_NEAR(previous, 200.f, 0.01f);
}

TEST(CascadeShadowDataTest, GivesNearbyPerspectiveShadowsEnoughTexelDensity)
{
    Shadows::CascadeShadowData shadows = {};
    ASSERT_TRUE(Shadows::BuildCascadeShadowData(PerspectiveCamera(), Vec3f(0.f, -1.f, 0.f), &shadows));
    // A nearby scene should use a focused first cascade instead of spreading
    // most of its shadow-map pixels over the full 200-unit shadow range.
    constexpr float MaxNearSplitDistance  = 6.f;
    constexpr float MaxWorldUnitsPerTexel = 0.01f;
    ASSERT_LT(shadows.Splits[0], MaxNearSplitDistance);
    const float inverse_radius = Vec3f(shadows.LightViewProjection[0](0, 0), shadows.LightViewProjection[0](0, 1), shadows.LightViewProjection[0](0, 2)).magnitude();
    ASSERT_GT(inverse_radius, 0.f);
    EXPECT_LT(2.f / (inverse_radius * static_cast<float>(Shadows::CascadeResolution)), MaxWorldUnitsPerTexel);
}

TEST(CascadeShadowDataTest, RejectsInvalidInputWithoutPublishingPartialData)
{
    Shadows::CascadeShadowData shadows = {};
    shadows.Count                      = InvalidCountSentinel;
    EXPECT_FALSE(Shadows::BuildCascadeShadowData(PerspectiveCamera(), Vec3f(), &shadows));
    EXPECT_EQ(shadows.Count, InvalidCountSentinel);
    auto camera       = PerspectiveCamera();
    camera.Projection = {};
    EXPECT_FALSE(Shadows::BuildCascadeShadowData(camera, Vec3f(0.f, -1.f, 0.f), &shadows));
    EXPECT_EQ(shadows.Count, InvalidCountSentinel);
    EXPECT_FALSE(Shadows::BuildCascadeShadowData(PerspectiveCamera(), Vec3f(std::numeric_limits<float>::quiet_NaN(), 0.f, 0.f), &shadows));
    EXPECT_EQ(shadows.Count, InvalidCountSentinel);
}

TEST(CascadeShadowDataTest, OrthographicAndReverseDepthCamerasProduceEquivalentSplits)
{
    auto camera                        = PerspectiveCamera();
    camera.ProjectionType              = Cameras::CameraType::ORTHOGRAPHIC;
    constexpr float near_plane         = NearPlane;
    constexpr float far_plane          = 1000.f;
    camera.Projection                  = Mat4f(OrthoScale, 0.f, 0.f, 0.f, 0.f, -OrthoScale, 0.f, 0.f, 0.f, 0.f, 1.f / (near_plane - far_plane), near_plane / (near_plane - far_plane), 0.f, 0.f, 0.f, 1.f);
    Shadows::CascadeShadowData forward = {}, reversed = {};
    ASSERT_TRUE(Shadows::BuildCascadeShadowData(camera, Vec3f(0.1f, -1.f, 0.2f), &forward));
    // Reverse Vulkan depth while leaving X, Y, and W unchanged.
    for (size_t column = 0; column < MatrixDimension; ++column)
    {
        camera.Projection(DepthRow, column) = camera.Projection(HomogeneousRow, column) - camera.Projection(DepthRow, column);
    }
    camera.UsesReverseZ = true;
    ASSERT_TRUE(Shadows::BuildCascadeShadowData(camera, Vec3f(0.1f, -1.f, 0.2f), &reversed));
    for (uint32_t i = 0; i < Shadows::CascadeCount; ++i)
    {
        EXPECT_NEAR(forward.Splits[i], reversed.Splits[i], 0.02f);
        for (uint32_t row = 0; row < MatrixDimension; ++row)
        {
            for (uint32_t column = 0; column < MatrixDimension; ++column)
            {
                EXPECT_NEAR(forward.LightViewProjection[i](row, column), reversed.LightViewProjection[i](row, column), 0.001f);
            }
        }
    }
}
