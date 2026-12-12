[shader("vertex")] float4 VSMain(uint v : SV_VertexID) : SV_Position {
  return float4(v, 0, 0, 1);
}
[[vk::post_depth_coverage]][earlydepthstencil][shader("pixel")] float4
PSMain(uint m : SV_Coverage)
    : SV_Target {
  return float4(m, 1, 2, 3);
}
