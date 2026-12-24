#pragma once

#include <ZEngine/ECS/SceneRuntimeCamera.h>

namespace Tetragrama
{
    /// Prefer the scene's single valid main camera. On failure the caller's
    /// editor camera remains intact and can be used as a Play fallback.
    [[nodiscard]] inline bool ApplyScenePlayCamera(const ZEngine::ECS::Scene& scene, uint32_t width, uint32_t height, ZEngine::Rendering::Cameras::CameraFrameData& camera)
    {
        return ZEngine::ECS::CaptureSceneRuntimeCamera(scene, {}, width, height, &camera, nullptr);
    }
} // namespace Tetragrama
