#version 450

layout(set = 0, binding = 0) uniform sampler2D videoTexture;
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
  float bt1886A;
  float bt1886B;
} pc;

float LegacyAppearanceChannel(float value)
{
  if (!(value > 0.0))
    return 0.0;
  if (value >= 1.0)
    return 1.0;
  const float encoded = clamp(pow(value / pc.bt1886A, 1.0 / 2.4) - pc.bt1886B,
                              0.0, 1.0);
  return pow(encoded, 2.2);
}

vec4 ApplyLegacyAppearance(vec4 gui)
{
  if ((pc.hdrMode & 2u) == 0u)
    return gui;
  if (!(gui.a > 0.0) || gui.a > 1.0)
    return vec4(0.0);
  const float alpha = gui.a;
  const vec3 straight = gui.rgb / alpha;
  const vec3 transformed = vec3(LegacyAppearanceChannel(straight.r),
                                LegacyAppearanceChannel(straight.g),
                                LegacyAppearanceChannel(straight.b));
  return vec4(transformed * alpha, alpha);
}

layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 outputColor;

void main()
{
  ivec2 outputPixel = ivec2(texCoord * pc.outputExtent);
  vec4 gui = ApplyLegacyAppearance(texelFetch(guiTexture, outputPixel, 0));
  vec3 guiRgb = gui.rgb;
  if ((pc.hdrMode & 1u) != 0u)
  {
    vec3 scaledGui = gui.rgb * pc.guiWhiteScale;
    guiRgb = vec3(dot(vec3(pc.guiToWorking[0], pc.guiToWorking[1], pc.guiToWorking[2]), scaledGui),
                  dot(vec3(pc.guiToWorking[3], pc.guiToWorking[4], pc.guiToWorking[5]), scaledGui),
                  dot(vec3(pc.guiToWorking[6], pc.guiToWorking[7], pc.guiToWorking[8]), scaledGui));
  }

  vec4 video = vec4(0.0);
  vec2 outputCenter = vec2(outputPixel) + vec2(0.5);
  if (outputCenter.x >= pc.videoRect.x && outputCenter.y >= pc.videoRect.y &&
      outputCenter.x < pc.videoRect.x + pc.videoRect.z &&
      outputCenter.y < pc.videoRect.y + pc.videoRect.w)
  {
    vec2 destinationUv = (outputCenter - pc.videoRect.xy) / pc.videoRect.zw;
    if (pc.padding[0] == 90u)
      destinationUv = vec2(destinationUv.y, 1.0 - destinationUv.x);
    else if (pc.padding[0] == 180u)
      destinationUv = vec2(1.0 - destinationUv.x, 1.0 - destinationUv.y);
    else if (pc.padding[0] == 270u)
      destinationUv = vec2(1.0 - destinationUv.y, destinationUv.x);
    vec2 sourcePixel = pc.sourceRect.xy + destinationUv * pc.sourceRect.zw;
    vec2 firstTexelCenter = ceil(pc.sourceRect.xy - vec2(0.5)) + vec2(0.5);
    vec2 lastTexelCenter = ceil(pc.sourceRect.xy + pc.sourceRect.zw - vec2(0.5)) - vec2(0.5);
    vec2 nearestCropTexel = clamp(floor(pc.sourceRect.xy + pc.sourceRect.zw * 0.5) + vec2(0.5),
                                  vec2(0.5), pc.videoExtent - vec2(0.5));
    bvec2 hasNoInteriorTexel = greaterThan(firstTexelCenter, lastTexelCenter);
    firstTexelCenter = mix(firstTexelCenter, nearestCropTexel, hasNoInteriorTexel);
    lastTexelCenter = mix(lastTexelCenter, nearestCropTexel, hasNoInteriorTexel);
    sourcePixel = clamp(sourcePixel, firstTexelCenter, lastTexelCenter);
    video = vec4(texture(videoTexture, sourcePixel / pc.videoExtent).rgb, 1.0);
  }

  outputColor = vec4(guiRgb + video.rgb * (1.0 - gui.a), gui.a + video.a * (1.0 - gui.a));
}
