#version 450

layout(set = 0, binding = 0) uniform sampler2D sourceTexture;

layout(push_constant) uniform PqOutputPushConstants
{
  vec2 outputExtent;
  uint limitedRange;
  uint padding;
  float nitsPerWorkingUnit;
  float maximumNits;
  float m1;
  float m2;
  float c1;
  float c2;
  float c3;
} pc;

layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 outputColor;

float encodePq(float workingLinear)
{
  const float nits = max(workingLinear, 0.0) * pc.nitsPerWorkingUnit;
  const float p = pow(nits / pc.maximumNits, pc.m1);
  return pow((pc.c1 + pc.c2 * p) / (1.0 + pc.c3 * p), pc.m2);
}

void main()
{
  const ivec2 pixel = ivec2(texCoord * pc.outputExtent);
  // texelFetch reads the FP16 working image directly; no UNORM sampling or
  // filtering may clamp HDR values above 1.0 before the OETF.
  const vec3 linearWorking = texelFetch(sourceTexture, pixel, 0).rgb;
  const vec3 encoded = vec3(encodePq(linearWorking.r), encodePq(linearWorking.g),
                            encodePq(linearWorking.b));
  const float codeMax = 1023.0;
  const float low = pc.limitedRange != 0u ? 64.0 / codeMax : 0.0;
  const float high = pc.limitedRange != 0u ? 940.0 / codeMax : 1.0;
  const vec3 ranged = low + encoded * (high - low);
  // Physical display output is opaque. Packed 10-bit UNORM conversion is
  // performed by Vulkan's color-attachment conversion; no shader quantization
  // or dithering is applied.
  outputColor = vec4(ranged, 1.0);
}
