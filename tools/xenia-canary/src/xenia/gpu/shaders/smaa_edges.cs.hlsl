// SMAA pass 1: luma edge detection, color (gamma-corrected guest output) -> edges.
#include "smaa.hlsli"

RWTexture2D<unorm float4> xe_smaa_dest : register(u0);
Texture2D<float4> xe_smaa_color : register(t0);

[numthreads(16, 8, 1)]
void main(uint3 xe_thread_id : SV_DispatchThreadID) {
  [branch] if (any(xe_thread_id.xy >= xe_smaa_size)) {
    return;
  }
  float2 texcoord = XeSmaaTexCoord(xe_thread_id.xy);
  float4 offset[3];
  SMAAEdgeDetectionVS(texcoord, offset);
  xe_smaa_dest[xe_thread_id.xy] =
      float4(SMAALumaEdgeDetectionPS(texcoord, offset, xe_smaa_color), 0.0f,
             0.0f);
}
