#version 450

layout(set = 0, binding = 0) uniform sampler2D primaryTexture;
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;

layout(push_constant) uniform GuiPush
{
  vec4 color;
  vec2 invExtent;
  float depth;
  float padding;
} gui;

void main()
{
  outColor = texture(primaryTexture, inUv) * gui.color;
}
