#version 450

layout(set = 0, binding = 0) uniform sampler2D sourceTexture;

layout(push_constant) uniform SdrOutputPushConstants
{
  vec2 outputExtent;
  uint limitedRange;
  uint padding;
  float bt1886A;
  float bt1886B;
} pc;

layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 outputColor;

void main()
{
  const ivec2 pixel = ivec2(texCoord * pc.outputExtent);
  const vec3 linear = max(texelFetch(sourceTexture, pixel, 0).rgb, vec3(0.0));
  const vec3 encoded = clamp(
      pow(linear / vec3(pc.bt1886A), vec3(1.0 / 2.4)) - vec3(pc.bt1886B),
      vec3(0.0), vec3(1.0));
  const float codeMax = 255.0;
  const float low = pc.limitedRange != 0u ? 16.0 / codeMax : 0.0;
  const float high = pc.limitedRange != 0u ? 235.0 / codeMax : 1.0;
  const vec3 ranged = low + encoded * (high - low);
  const uint phaseIndex = ((uint(pixel.y) & 1u) << 1u) | (uint(pixel.x) & 1u);
  const float phase = phaseIndex == 0u ? -0.5 : phaseIndex == 1u ? 0.0 :
                      phaseIndex == 2u ? 0.25 : -0.25;
  const vec3 dithered = ranged + vec3(phase / codeMax);
  outputColor = vec4(clamp(dithered, vec3(low), vec3(high)), 1.0);
}
