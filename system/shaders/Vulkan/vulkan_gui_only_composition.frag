#version 450

layout(set = 0, binding = 1) uniform sampler2D guiTexture;

layout(push_constant) uniform CompositionPushConstants
{
  vec4 videoRect;
  vec4 sourceRect;
  vec2 videoExtent;
  vec2 outputExtent;
  float guiToWorking[9];
  uint hdrMode;
  float guiWhiteScale;
  uint padding[2];
} pc;

layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 outputColor;

void main()
{
  ivec2 outputPixel = ivec2(texCoord * pc.outputExtent);
  vec4 gui = texelFetch(guiTexture, outputPixel, 0);
  if (pc.hdrMode != 0u)
  {
    vec3 scaledGui = gui.rgb * pc.guiWhiteScale;
    gui.rgb = vec3(dot(vec3(pc.guiToWorking[0], pc.guiToWorking[1], pc.guiToWorking[2]), scaledGui),
                   dot(vec3(pc.guiToWorking[3], pc.guiToWorking[4], pc.guiToWorking[5]), scaledGui),
                   dot(vec3(pc.guiToWorking[6], pc.guiToWorking[7], pc.guiToWorking[8]), scaledGui));
  }
  outputColor = gui;
}
