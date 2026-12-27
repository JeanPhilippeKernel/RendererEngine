#version 460
#extension GL_GOOGLE_include_directive : require
#include "draw.glsl"

layout(push_constant) uniform TemporalPreviousView
{
    mat4 ViewProjection;
}
PreviousView;
layout(std430, set = 2, binding = 1) readonly buffer TemporalPreviousTransformSB
{
    mat4 Data[];
}
PreviousTransforms;
layout(std430, set = 2, binding = 2) readonly buffer TemporalTransformValiditySB
{
    uint Data[];
}
PreviousTransformValidity;

layout(location = 0) out vec2 TexCoord;
layout(location = 1) out flat uint MaterialIdx;
layout(location = 2) out vec4 CurrentClip;
layout(location = 3) out vec4 PreviousClip;
layout(location = 4) out flat uint PreviousValid;

void main()
{
    const DrawDataView data                  = GetDrawDataView();
    const DrawData     draw                  = FetchDrawData();
    // Match depth_prepass_scene.vert so an equal-depth motion pass rasterizes
    // the same positions despite floating-point rounding.
    const vec4         worldPosition         = data.Transform * data.Vertex;
    const vec4         previousWorldPosition = PreviousTransforms.Data[draw.TransformIndex] * data.Vertex;
    CurrentClip                              = Camera.Projection * Camera.View * worldPosition;
    PreviousClip                             = PreviousView.ViewProjection * previousWorldPosition;
    PreviousValid                            = PreviousTransformValidity.Data[draw.TransformIndex];
    TexCoord                                 = data.TexCoord;
    MaterialIdx                              = data.MaterialId;
    gl_Position                              = CurrentClip;
}
