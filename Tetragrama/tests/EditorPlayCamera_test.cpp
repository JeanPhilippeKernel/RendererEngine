#include <Tetragrama/EditorPlayCamera.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/ECS/Components/CameraComponent.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <gtest/gtest.h>

TEST(EditorPlayCameraTest, UsesMainCameraAndPreservesEditorViewWhenUnavailable)
{
    constexpr size_t                     ArenaMegabytes = 32;
    constexpr float                      EditorX        = 9.f;
    constexpr float                      EditorY        = 8.f;
    constexpr float                      EditorZ        = 7.f;
    constexpr float                      SceneY         = 2.f;
    constexpr float                      SceneZ         = 3.f;
    ZEngine::Core::Memory::MemoryManager memory{};
    memory.Initialize(ZMega(ArenaMegabytes), {});
    {
        ZEngine::ECS::Scene scene{};
        scene.Initialize(&memory.MainArena);
        ZEngine::Rendering::Cameras::CameraFrameData frame{};
        frame.Position = {EditorX, EditorY, EditorZ};

        EXPECT_FALSE(Tetragrama::ApplyScenePlayCamera(scene, 1600, 900, frame));
        EXPECT_FLOAT_EQ(frame.Position.x, EditorX);

        const auto                                   entity = scene.CreateEntity();
        ZEngine::ECS::Components::TransformComponent transform{};
        transform.Position = {1.f, SceneY, SceneZ};
        scene.AddComponent<ZEngine::ECS::Components::TransformComponent>(entity, transform);
        ZEngine::ECS::Components::CameraComponent camera{};
        camera.IsMain = true;
        scene.AddComponent<ZEngine::ECS::Components::CameraComponent>(entity, camera);
        scene.SynchronizeHierarchy();
        ASSERT_TRUE(Tetragrama::ApplyScenePlayCamera(scene, 1600, 900, frame));
        EXPECT_FLOAT_EQ(frame.Position.x, 1.f);
        EXPECT_FLOAT_EQ(frame.Position.y, 2.f);
        EXPECT_FLOAT_EQ(frame.Position.z, 3.f);

        const auto other = scene.CreateEntity();
        scene.AddComponent<ZEngine::ECS::Components::TransformComponent>(other, {});
        scene.AddComponent<ZEngine::ECS::Components::CameraComponent>(other, camera);
        scene.SynchronizeHierarchy();
        frame.Position = {EditorX, EditorY, EditorZ};
        EXPECT_FALSE(Tetragrama::ApplyScenePlayCamera(scene, 1600, 900, frame));
        EXPECT_FLOAT_EQ(frame.Position.x, EditorX);
        scene.DestroyEntity(other);

        scene.GetComponent<ZEngine::ECS::Components::CameraComponent>(entity)->IsMain = false;
        frame.Position                                                                = {EditorX, EditorY, EditorZ};
        EXPECT_FALSE(Tetragrama::ApplyScenePlayCamera(scene, 1600, 900, frame));
        EXPECT_FLOAT_EQ(frame.Position.x, EditorX);
        scene.Shutdown();
    }
    memory.Shutdown();
}
