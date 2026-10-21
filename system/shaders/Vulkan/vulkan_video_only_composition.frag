#version 450

layout(set = 0, binding = 0) uniform sampler2D videoTexture;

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
  vec2 outputCenter = vec2(outputPixel) + vec2(0.5);
  if (outputCenter.x < pc.videoRect.x || outputCenter.y < pc.videoRect.y ||
      outputCenter.x >= pc.videoRect.x + pc.videoRect.z ||
      outputCenter.y >= pc.videoRect.y + pc.videoRect.w)
  {
    outputColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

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
  outputColor = vec4(texture(videoTexture, sourcePixel / pc.videoExtent).rgb, 1.0);
}
