// SMAA pass 3: neighborhood blending, color + weights -> final image.
#include "smaa.hlsli"

RWTexture2D<unorm float4> xe_smaa_dest : register(u0);
Texture2D<float4> xe_smaa_color : register(t0);
Texture2D<float4> xe_smaa_weights : register(t1);

[numthreads(16, 8, 1)]
void main(uint3 xe_thread_id : SV_DispatchThreadID) {
  [branch] if (any(xe_thread_id.xy >= xe_smaa_size)) {
    return;
  }
  float2 texcoord = XeSmaaTexCoord(xe_thread_id.xy);
  float4 offset;
  SMAANeighborhoodBlendingVS(texcoord, offset);
  // Force alpha to 1 like the FXAA path.
  xe_smaa_dest[xe_thread_id.xy] = float4(
      SMAANeighborhoodBlendingPS(texcoord, offset, xe_smaa_color,
                                 xe_smaa_weights).rgb,
      1.0f);
}
