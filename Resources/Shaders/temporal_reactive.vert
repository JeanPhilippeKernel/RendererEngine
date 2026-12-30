#version 460
#extension GL_GOOGLE_include_directive : require
#include "draw.glsl"

layout(location = 0) out vec2 TexCoord;
layout(location = 1) out flat uint MaterialIdx;

void main()
{
    const DrawDataView data          = GetDrawDataView();
    const vec4         worldPosition = data.Transform * data.Vertex;
    TexCoord                         = data.TexCoord;
    MaterialIdx                      = data.MaterialId;
    gl_Position                      = Camera.Projection * Camera.View * worldPosition;
}
