#version 460
#extension GL_GOOGLE_include_directive : require
#include "draw_types.glsl"
layout(set = 0, binding = 1) readonly buffer VertexSB
{
    DrawVertex Data[];
}
VertexBuffer;
layout(set = 0, binding = 2) readonly buffer IndexSB
{
    uint Data[];
}
IndexBuffer;
layout(set = 0, binding = 3) readonly buffer DrawDataSB
{
    DrawData Data[];
}
DrawDataBuffer;
layout(set = 0, binding = 4) readonly buffer TransformSB
{
    mat4 Data[];
}
TransformBuffer;
layout(push_constant) uniform ShadowPushConstants
{
    mat4 LightViewProjection;
}
Push;
layout(location = 0) out vec2 TexCoord;
layout(location = 1) out flat uint MaterialIdx;
void main()
{
    DrawData   draw         = DrawDataBuffer.Data[gl_BaseInstance];
    uint       vertex_index = IndexBuffer.Data[draw.IndexOffset + gl_VertexIndex] + draw.VertexOffset;
    DrawVertex vertex       = VertexBuffer.Data[vertex_index];
    TexCoord                = vec2(vertex.u, vertex.v);
    MaterialIdx             = draw.MaterialIndex;
    gl_Position             = Push.LightViewProjection * TransformBuffer.Data[draw.TransformIndex] * vec4(vertex.x, vertex.y, vertex.z, 1.0);
}
