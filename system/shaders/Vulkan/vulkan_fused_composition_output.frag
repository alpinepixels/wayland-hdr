#version 450

// The same shader source is compiled for the three logical input sets and the two physical
// output encodings. The preprocessor variants remove unused descriptor bindings entirely.
// FUSED_MODE: 0=GUI_ONLY, 1=VIDEO_ONLY, 2=VIDEO_GUI.
// FUSED_OUTPUT: 0=SDR BT.1886, 1=PQ ST.2084, 2=SDR linear FP16,
//               3=HDR linear FP16 (absolute BT.2020, 1.0 = maximumNits = 10000 cd/m2).

#if FUSED_MODE == 0
layout(set = 0, binding = 1) uniform sampler2D guiTexture;
#elif FUSED_MODE == 1
layout(set = 0, binding = 0) uniform sampler2D videoTexture;
#else
layout(set = 0, binding = 0) uniform sampler2D videoTexture;
layout(set = 0, binding = 1) uniform sampler2D guiTexture;
#endif

layout(push_constant) uniform FusedCompositionOutputPushConstants
{
  vec4 videoRect;
  vec4 sourceRect;
  float guiToWorking[9];
  // Bit 0: HDR linear BT.2020; bit 1: classic skin colours.
  uint hdrMode;
  float guiWhiteScale;
  uint rotationDegrees;
  uint limitedRange;
  uint outputWidth;
  float bt1886A;
  float bt1886B;
  float nitsPerWorkingUnit;
  float maximumNits;
  float m1;
  float m2;
  float c1;
  float c2;
  float c3;
  uint outputHeight;
} pc;

layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 outputColor;

#if FUSED_MODE != 1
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

vec4 TransformGui(vec4 gui)
{
  vec4 transformed = ApplyLegacyAppearance(gui);
  if ((pc.hdrMode & 1u) == 0u)
    return transformed;
  const vec3 scaledGui = transformed.rgb * pc.guiWhiteScale;
  transformed.rgb = vec3(
      dot(vec3(pc.guiToWorking[0], pc.guiToWorking[1], pc.guiToWorking[2]), scaledGui),
      dot(vec3(pc.guiToWorking[3], pc.guiToWorking[4], pc.guiToWorking[5]), scaledGui),
      dot(vec3(pc.guiToWorking[6], pc.guiToWorking[7], pc.guiToWorking[8]), scaledGui));
  return transformed;
}
#endif

vec4 HalfRoundTrip(vec4 value)
{
  // The former FP16 composition attachment rounded the linear result before encoding. Preserve
  // that observable precision boundary without allocating or writing a physical intermediate.
  return vec4(unpackHalf2x16(packHalf2x16(value.rg)),
              unpackHalf2x16(packHalf2x16(value.ba)));
}

#if FUSED_MODE != 0
vec3 SampleVideo(ivec2 outputPixel, out bool insideVideo)
{
  const vec2 outputCenter = vec2(outputPixel) + vec2(0.5);
  insideVideo = outputCenter.x >= pc.videoRect.x && outputCenter.y >= pc.videoRect.y &&
                outputCenter.x < pc.videoRect.x + pc.videoRect.z &&
                outputCenter.y < pc.videoRect.y + pc.videoRect.w;
  if (!insideVideo)
    return vec3(0.0);

  vec2 destinationUv = (outputCenter - pc.videoRect.xy) / pc.videoRect.zw;
  if (pc.rotationDegrees == 90u)
    destinationUv = vec2(destinationUv.y, 1.0 - destinationUv.x);
  else if (pc.rotationDegrees == 180u)
    destinationUv = vec2(1.0 - destinationUv.x, 1.0 - destinationUv.y);
  else if (pc.rotationDegrees == 270u)
    destinationUv = vec2(1.0 - destinationUv.y, destinationUv.x);

  const vec2 videoExtent = vec2(textureSize(videoTexture, 0));
  vec2 sourcePixel = pc.sourceRect.xy + destinationUv * pc.sourceRect.zw;
  vec2 firstTexelCenter = ceil(pc.sourceRect.xy - vec2(0.5)) + vec2(0.5);
  vec2 lastTexelCenter = ceil(pc.sourceRect.xy + pc.sourceRect.zw - vec2(0.5)) - vec2(0.5);
  const vec2 nearestCropTexel = clamp(
      floor(pc.sourceRect.xy + pc.sourceRect.zw * 0.5) + vec2(0.5),
      vec2(0.5), videoExtent - vec2(0.5));
  const bvec2 hasNoInteriorTexel = greaterThan(firstTexelCenter, lastTexelCenter);
  firstTexelCenter = mix(firstTexelCenter, nearestCropTexel, hasNoInteriorTexel);
  lastTexelCenter = mix(lastTexelCenter, nearestCropTexel, hasNoInteriorTexel);
  sourcePixel = clamp(sourcePixel, firstTexelCenter, lastTexelCenter);
  return texture(videoTexture, sourcePixel / videoExtent).rgb;
}
#endif

vec3 EncodePq(float workingLinear)
{
  const float nits = max(workingLinear, 0.0) * pc.nitsPerWorkingUnit;
  const float p = pow(nits / pc.maximumNits, pc.m1);
  return vec3(pow((pc.c1 + pc.c2 * p) / (1.0 + pc.c3 * p), pc.m2));
}

void main()
{
  // Both split passes used a negative-height viewport. The encoding pass sampled the
  // composition attachment at encodingPixel; the composition pass had sampled its
  // inputs at the vertically reversed coordinate. Preserve both mappings in one pass.
  const vec2 outputExtent = vec2(float(pc.outputWidth), float(pc.outputHeight));
  const ivec2 encodingPixel = ivec2(texCoord * outputExtent);
  const ivec2 compositionPixel =
      ivec2(encodingPixel.x, int(pc.outputHeight) - 1 - encodingPixel.y);
  vec4 linear;

#if FUSED_MODE == 0
  vec4 gui = texelFetch(guiTexture, compositionPixel, 0);
  linear = TransformGui(gui);
#elif FUSED_MODE == 1
  bool insideVideo;
  const vec3 video = SampleVideo(compositionPixel, insideVideo);
  linear = vec4(insideVideo ? video : vec3(0.0), 1.0);
#else
  vec4 gui = texelFetch(guiTexture, compositionPixel, 0);
  const vec4 transformedGui = TransformGui(gui);
  bool inside;
  const vec3 video = SampleVideo(compositionPixel, inside);
  const float videoAlpha = inside ? 1.0 : 0.0;
  linear = vec4(transformedGui.rgb + video * (1.0 - transformedGui.a),
                transformedGui.a + videoAlpha * (1.0 - transformedGui.a));
#endif

#if FUSED_OUTPUT == 2
  // The native FP16 attachment supplies the only final rounding. No transfer encoding.
  outputColor = vec4(linear.rgb, 1.0);
#elif FUSED_OUTPUT == 3
  // The same absolute signal as the PQ variant, bounded to the PQ signal interval, stored
  // linearly. The FP16 attachment supplies the only rounding; there is no transfer, range
  // or dither stage. Letterbox and transparent GUI pixels remain exactly 0.0.
  const vec3 nits = clamp(linear.rgb * pc.nitsPerWorkingUnit, vec3(0.0), vec3(pc.maximumNits));
  outputColor = vec4(nits / pc.maximumNits, 1.0);
#else
  linear = HalfRoundTrip(linear);
#if FUSED_OUTPUT == 0
  const vec3 clampedLinear = max(linear.rgb, vec3(0.0));
  const vec3 encoded = clamp(
      pow(clampedLinear / vec3(pc.bt1886A), vec3(1.0 / 2.4)) - vec3(pc.bt1886B),
      vec3(0.0), vec3(1.0));
  const float codeMax = 255.0;
  const float low = pc.limitedRange != 0u ? 16.0 / codeMax : 0.0;
  const float high = pc.limitedRange != 0u ? 235.0 / codeMax : 1.0;
  const vec3 ranged = low + encoded * (high - low);
  const uint phaseIndex = ((uint(encodingPixel.y) & 1u) << 1u) | (uint(encodingPixel.x) & 1u);
  const float phase = phaseIndex == 0u ? -0.5 : phaseIndex == 1u ? 0.0 :
                      phaseIndex == 2u ? 0.25 : -0.25;
  const vec3 dithered = ranged + vec3(phase / codeMax);
  outputColor = vec4(clamp(dithered, vec3(low), vec3(high)), 1.0);
#else
  const vec3 encoded = vec3(EncodePq(linear.r).r, EncodePq(linear.g).r, EncodePq(linear.b).r);
  const float codeMax = 1023.0;
  const float low = pc.limitedRange != 0u ? 64.0 / codeMax : 0.0;
  const float high = pc.limitedRange != 0u ? 940.0 / codeMax : 1.0;
  const vec3 ranged = low + encoded * (high - low);
  outputColor = vec4(ranged, 1.0);
#endif
#endif
}
