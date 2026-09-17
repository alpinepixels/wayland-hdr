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
  vec4 texel = texture(primaryTexture, inUv);
  vec3 sourceLinear = mix(texel.rgb / 12.92,
                           pow((texel.rgb + 0.055) / 1.055, vec3(2.4)),
                           step(vec3(0.04045), texel.rgb));
  vec3 tintLinear = mix(gui.color.rgb / 12.92,
                        pow((gui.color.rgb + 0.055) / 1.055, vec3(2.4)),
                        step(vec3(0.04045), gui.color.rgb));
  outColor = vec4(sourceLinear * tintLinear, texel.a * gui.color.a);
}
