#version 450

// Diffuse (mask) variant of vulkan_gui_textured.frag. OpenGL's SM_MULTI path
// is texture * diffuse * color in display-referred values; this keeps the
// existing primary/tint linearisation and applies the same decode to the
// diffuse RGB so the product matches. Diffuse alpha modulates coverage.
layout(set = 0, binding = 0) uniform sampler2D primaryTexture;
layout(set = 1, binding = 0) uniform sampler2D diffuseTexture;
layout(location = 0) in vec2 inUv;
layout(location = 1) in vec2 inDiffuseUv;
layout(location = 0) out vec4 outColor;

layout(push_constant) uniform GuiPush
{
  vec4 color;
  vec2 invExtent;
  float depth;
  float padding;
} gui;

vec3 SrgbToLinear(vec3 value)
{
  return mix(value / 12.92, pow((value + 0.055) / 1.055, vec3(2.4)),
             step(vec3(0.04045), value));
}

void main()
{
  vec4 texel = texture(primaryTexture, inUv);
  vec4 mask = texture(diffuseTexture, inDiffuseUv);
  vec3 linear = SrgbToLinear(texel.rgb) * SrgbToLinear(mask.rgb) * SrgbToLinear(gui.color.rgb);
  outColor = vec4(linear, texel.a * mask.a * gui.color.a);
}
