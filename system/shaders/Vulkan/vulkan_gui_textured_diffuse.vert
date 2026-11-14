#version 450

// Diffuse (mask) variant of vulkan_gui_textured.vert. The primary and diffuse
// textures carry independent coordinates, exactly as CGUITexture produces them
// for OpenGL's SM_MULTI path.
layout(location = 0) in vec2 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec2 inDiffuseUv;
layout(location = 0) out vec2 outUv;
layout(location = 1) out vec2 outDiffuseUv;

layout(push_constant) uniform GuiPush
{
  vec4 color;
  vec2 invExtent;
  float depth;
  float padding;
} gui;

void main()
{
  gl_Position = vec4(2.0 * inPosition.x * gui.invExtent.x - 1.0,
                     1.0 - 2.0 * inPosition.y * gui.invExtent.y,
                     gui.depth * 0.5 + 0.5, 1.0);
  outUv = inUv;
  outDiffuseUv = inDiffuseUv;
}
