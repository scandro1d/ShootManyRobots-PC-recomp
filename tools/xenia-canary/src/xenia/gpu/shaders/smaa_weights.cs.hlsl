// SMAA pass 2: blending weight calculation, edges + area / search tables -> weights.
#include "smaa.hlsli"

RWTexture2D<unorm float4> xe_smaa_dest : register(u0);
Texture2D<float4> xe_smaa_edges : register(t0);
Texture2D<float4> xe_smaa_area : register(t1);
Texture2D<float4> xe_smaa_search : register(t2);

[numthreads(16, 8, 1)]
void main(uint3 xe_thread_id : SV_DispatchThreadID) {
  [branch] if (any(xe_thread_id.xy >= xe_smaa_size)) {
    return;
  }
  float2 texcoord = XeSmaaTexCoord(xe_thread_id.xy);
  float2 pixcoord;
  float4 offset[3];
  SMAABlendingWeightCalculationVS(texcoord, pixcoord, offset);
  xe_smaa_dest[xe_thread_id.xy] = SMAABlendingWeightCalculationPS(
      texcoord, pixcoord, offset, xe_smaa_edges, xe_smaa_area, xe_smaa_search,
      float4(0.0f, 0.0f, 0.0f, 0.0f));
}
