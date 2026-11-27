// SMAA (third_party/smaa/SMAA.hlsl) set up for the swap compute shaders
// (Shoot Many Robots recomp addition). Each pass runs one thread per pixel and does the
// work of SMAA's vertex + pixel shader pair.

cbuffer XeSmaaConstants : register(b0) {
  // 1 / width, 1 / height, width, height.
  float4 xe_smaa_rt_metrics;
  uint2 xe_smaa_size;
};

SamplerState xe_smaa_sampler_linear_clamp : register(s0);
SamplerState xe_smaa_sampler_point_clamp : register(s1);

#define SMAA_RT_METRICS xe_smaa_rt_metrics
#define SMAA_PRESET_HIGH 1
#define SMAA_CUSTOM_SL 1
#define SMAATexture2D(tex) Texture2D<float4> tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, coord) \
  tex.SampleLevel(xe_smaa_sampler_linear_clamp, coord, 0.0f)
#define SMAASampleLevelZeroPoint(tex, coord) \
  tex.SampleLevel(xe_smaa_sampler_point_clamp, coord, 0.0f)
#define SMAASampleLevelZeroOffset(tex, coord, offset) \
  tex.SampleLevel(xe_smaa_sampler_linear_clamp, coord, 0.0f, offset)
#define SMAASample(tex, coord) \
  tex.SampleLevel(xe_smaa_sampler_linear_clamp, coord, 0.0f)
#define SMAASamplePoint(tex, coord) \
  tex.SampleLevel(xe_smaa_sampler_point_clamp, coord, 0.0f)
#define SMAASampleOffset(tex, coord, offset) \
  tex.SampleLevel(xe_smaa_sampler_linear_clamp, coord, 0.0f, offset)
#define SMAA_FLATTEN [flatten]
#define SMAA_BRANCH [branch]
#define SMAAGather(tex, coord) tex.Gather(xe_smaa_sampler_linear_clamp, coord, 0)
// Compute shaders cannot discard: the edge detection functions (the only users, all
// returning float2) report "no edge" instead.
#define discard return float2(0.0f, 0.0f)

#include "../../../../third_party/smaa/SMAA.hlsl"

#undef discard

float2 XeSmaaTexCoord(uint2 pixel) {
  return (float2(pixel) + 0.5f) * xe_smaa_rt_metrics.xy;
}
